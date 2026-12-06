# Chapter 09: Crash Recovery

Chapter 8 arranged the writes so that a crash at any moment leaves something recoverable. This chapter is the recovery itself, and the test that proves it works.

## On open: is there a journal?

```c
    if (access(p->jpath, F_OK) == 0) {
        if (restore_journal(p) != 0) {
            pager_close(p);
            return -1;
        }
        p->stats.recoveries++;
    }
```

A journal that still exists when the database is opened belongs to a transaction that never committed, because committing deletes it. So `pager_open` rolls it back before anything else reads the file. The `btree` command reports it:

```text
recovered: rolled back an unfinished transaction
```

## Rolling back

```c
static int restore_journal(pager_t *p)
{
    int jfd = open(p->jpath, O_RDONLY);
    if (jfd < 0) {
        return errno == ENOENT ? 0 : -1;
    }
    uint8_t header[JOURNAL_HEADER];
    bool valid = read_full(jfd, header, sizeof(header), 0) == (ssize_t)sizeof(header) &&
                 memcmp(header, JOURNAL_MAGIC, 8) == 0 && get32(header + 12) == BT_PAGE_SIZE;
    int result = 0;
    if (valid) {
        static uint8_t record[RECORD_SIZE];
        off_t offset = JOURNAL_HEADER;
        while (read_full(jfd, record, sizeof(record), offset) == (ssize_t)sizeof(record) &&
               get32(record + 4 + BT_PAGE_SIZE) == checksum(record, 4 + BT_PAGE_SIZE)) {
            if (write_all(p->fd, record + 4, BT_PAGE_SIZE, (off_t)get32(record) * BT_PAGE_SIZE) !=
                0) {
                result = -1;
                break;
            }
            offset += RECORD_SIZE;
        }
        ...
    }
    ...
}
```

For every complete record, the original page goes back to its place. Then the file is truncated to its size before the transaction, which removes any pages the transaction added, the database is synced, and the journal is deleted.

## The cases a crash can leave

| Crash during | State found at open | Recovery |
| :--- | :--- | :--- |
| changes in memory only | no journal | nothing to do: the file was never touched |
| writing the journal header | journal with an incomplete header | delete it: it was never synced, so no database page was overwritten |
| appending journal records | last record cut short | replay up to the bad checksum: that page was not yet overwritten either |
| writing database pages | complete journal, some pages changed | copy originals back, truncate |
| after the journal is deleted | no journal | nothing to do: the transaction committed |

The second and third rows rely on rule 1 from chapter 8: the journal is synced before any database write. So an incomplete journal means no database page depends on it.

The checksum on each record is what detects a record cut short:

```c
static uint32_t checksum(const uint8_t *bytes, size_t len)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= bytes[i];
        h *= 16777619u;
    }
    return h;
}
```

A torn record could otherwise contain part of a page and copy garbage into the database during recovery.

## Rolling back on purpose

`rollback` uses the same machinery, after throwing away the changes still in the cache:

```c
int pager_rollback(pager_t *p)
{
    if (!p->in_txn) {
        return -1;
    }
    drop_cache(p); /* changes still in memory simply vanish */
    int result = 0;
    if (p->jfd >= 0) {
        close(p->jfd);
        p->jfd = -1;
        result = restore_journal(p); /* changes already in the file are undone */
    }
    p->page_count = p->txn_pages;
    end_txn(p);
    return result;
}
```

Changes still in memory are dropped; changes already spilled to the file (chapter 8) are undone from the journal. There is one recovery path for both cases, which means the deliberate rollback, exercised by every test that calls it, also tests the crash path.

## Testing crashes without crashing

A test cannot pull the power cord, but it can stop the process abruptly at a chosen point. The pager has a hook for that:

```c
static int write_page(pager_t *p, pgno_t pgno, const uint8_t *data)
{
    if (write_all(p->fd, data, BT_PAGE_SIZE, (off_t)pgno * BT_PAGE_SIZE) != 0) {
        return -1;
    }
    p->stats.writes++;
    /* Test hook: die abruptly after N page writes, as a power cut would,
     * to check that the journal brings the file back. */
    if (p->crash_after > 0 && (long)p->stats.writes >= p->crash_after) {
        _exit(99);
    }
    return 0;
}
```

With `BTREE_CRASH_AFTER_WRITES=N` in the environment, the program exits immediately after its *N*th page write, without running any cleanup. `_exit` rather than `exit`, so no buffered output is flushed and no `atexit` handler runs: the process simply stops, as it would if killed.

The integration test first measures how many page writes a large transaction makes (4,000 inserts and 200 deletes: 319 writes in CI), then crashes it after 1, 3, a quarter, half, and all but one of them. After each crash it reopens the database and checks that recovery ran, that the key count and every key and value are exactly what they were before the transaction, and that `check` passes. Finally it runs the same transaction to completion and checks that all of it took effect.

## What this does not protect against

A process crash is fully covered. A power cut is covered too, provided the disk honors `fsync`: some consumer drives acknowledge writes they have only cached, and then no software can be safe. Damage to the database file itself (a bad sector, a stray write by another program) is not detected; databases that care add a checksum to every page and verify it on read.
