# Chapter 08: Transactions and the Journal

An insert that splits a leaf changes three pages, sometimes more, and the header. If the process dies after writing two of them, the file holds a tree that points into nowhere. A storage engine must make each change **atomic**: after a crash, either all of it happened or none of it did. This engine does that with a **rollback journal**, the same technique SQLite uses by default.

## The idea

Before a page is changed for the first time in a transaction, save its original contents to a separate file, `FILE-journal`. If the transaction completes, delete the journal. If the process dies first, the journal is still there; the next time the database is opened, copy every saved page back and the file is exactly as it was before the transaction began.

```text
begin:      database: [A][B][C]          journal: (none)
change B:   database: [A][B][C]          journal: [header][B original]
change C:   database: [A][B][C]          journal: [header][B][C original]
commit:     database: [A][B'][C'][D]     journal: deleted   <- the commit point
```

## Saving originals

```c
int pager_write(pager_t *p, pgno_t pgno, const uint8_t *data)
{
    if (!p->in_txn) {
        return -1;
    }
    /* First change to a page that existed before the transaction: save the
     * original. Pages the transaction added need no saving; rolling back
     * cuts them off the end of the file. */
    if (pgno < p->txn_pages && !(p->saved[pgno / 8] & (1u << (pgno % 8)))) {
        frame_t *f = load_frame(p, pgno);
        if (f == NULL || journal_append(p, pgno, f->data) != 0) {
            return -1;
        }
        p->saved[pgno / 8] |= (uint8_t)(1u << (pgno % 8));
    }
    ...
}
```

A bitmap records which pages are already saved, so each page is journaled once per transaction no matter how often it changes. Pages added by the transaction are not journaled at all: the journal header records how many pages the file had when the transaction began, and rolling back truncates the file to that size.

```text
journal header:  "BTJRNL01" | u32 pages before the transaction | u32 page size
journal record:  u32 page number | 4096 bytes of the original | u32 checksum
```

## The order of writes

The whole scheme depends on doing things in the right order, with `fsync` between the steps that must not be reordered. `fsync` waits until data has actually reached the disk; without it, the operating system may write blocks in any order, and after a power cut the later write may be on disk while the earlier one is not.

```c
int pager_commit(pager_t *p)
{
    if (!p->in_txn) {
        return -1;
    }
    /* 1. The journal is on disk (journal_ensure_synced, via flush_frame). */
    /* 2. Every changed page goes to the database file. */
    for (int i = 0; i < CACHE_PAGES; i++) {
        if (flush_frame(p, &p->frames[i]) != 0) {
            return -1;
        }
    }
    /* 3. Those pages are on disk. */
    if (fsync(p->fd) != 0) {
        return -1;
    }
    /* 4. Deleting the journal commits: from now on there is nothing to roll
     *    back to. */
    if (p->jfd >= 0) {
        close(p->jfd);
        p->jfd = -1;
        if (unlink(p->jpath) != 0) {
            return -1;
        }
        fsync_dir_of(p->jpath);
    }
    end_txn(p);
    return 0;
}
```

1. **The journal is synced before any database page is overwritten.** Otherwise a crash could leave a changed page in the database whose original was never safely saved.
2. **The changed pages are written** to the database file.
3. **The database is synced.** Every change is now on disk.
4. **The journal is deleted, and its directory synced.** Deleting a file is a change to its directory, and only a synced directory makes the deletion permanent. This step is the commit: before it, a crash rolls back; after it, there is nothing to roll back.

A crash between any two steps leaves a state that recovery handles (chapter 9). The integration test proves it by crashing at measured points throughout a commit.

## The guard before every database write

```c
static int journal_ensure_synced(pager_t *p)
{
    if (!p->in_txn) {
        return 0;
    }
    if (p->jfd < 0) {
        p->jfd = open(p->jpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        ...
        fsync_dir_of(p->jpath); /* the journal's name must survive a crash too */
    }
    if (!p->journal_synced) {
        if (fsync(p->jfd) != 0) {
            return -1;
        }
        p->journal_synced = true;
    }
    return 0;
}
```

Every write to the database file goes through this check, so rule 1 holds even when a page is written before commit.

## Spills: writing before commit

A transaction can change more pages than the cache holds. When the cache must evict a dirty page, that page is written to the database file before the transaction commits, a **spill**. It is safe for the same reason commit is: the page's original is already in the synced journal, so a rollback can still undo it. The pager test changes three times as many pages as the cache holds and checks that rollback restores them all.

## Transactions in the API

Each `bt_put` and `bt_delete` is its own transaction unless the caller opens one:

```c
static int change_begin(btree_t *bt)
{
    if (bt->explicit_txn) {
        return BT_OK;
    }
    return pager_begin(&bt->pager) == 0 ? BT_OK : BT_ERROR;
}
```

A single-command transaction pays for at least three `fsync` calls. Loading many keys one transaction at a time is therefore slow, and grouping them in `begin` ... `commit` is far faster: one set of syncs for the whole group. The unit tests load 5,000 keys in one transaction for exactly that reason.

If any step of a change fails partway (a write error during a split, say), the whole transaction is rolled back, including an explicit one, because a half-split tree in the cache must never be committed.

## The other way: write-ahead logging

A rollback journal saves the old version of a page and writes the new version in place. A **write-ahead log** (WAL) does the opposite: it appends the new versions to a log and leaves the database file alone until a later checkpoint copies them in. Commits then need only one sequential append and one `fsync`, and readers can keep reading the old pages while a writer works. SQLite offers WAL as an option, and PostgreSQL, MySQL, and most other databases are built around one. [kv-store-c](https://github.com/implement-from-scratch/kv-store-c)'s append-only file is a log of the same family, at the level of whole commands rather than pages.
