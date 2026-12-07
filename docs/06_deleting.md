# Chapter 06: Deleting

Deleting a key starts like the easy case of inserting: find the leaf, remove the cell, write the page back. Then comes the part that makes deletion the hardest operation in a B-tree: the leaf may now be nearly empty, and an index full of nearly empty pages is slow to search and wastes the file.

```c
/* Removes the key from its leaf, then rebalances from the leaf up. */
static int del(btree_t *bt, const uint8_t *key, size_t klen)
{
    uint8_t page[BT_PAGE_SIZE];
    step_t path[BT_MAX_DEPTH];
    int depth;
    pgno_t leaf = descend(bt, key, klen, path, &depth, page);
    if (leaf == PGNO_INVALID) {
        return BT_ERROR;
    }
    bool found;
    int pos = node_search(page, key, klen, &found);
    if (!found) {
        return BT_NOT_FOUND;
    }
    node_delete(page, pos);
    bt->keys--;
    if (pager_write(&bt->pager, leaf, page) != 0) {
        return BT_ERROR;
    }
    return rebalance(bt, path, depth);
}
```

A delete of a missing key changes nothing, so it ends its transaction without writing anything:

```c
    int rc = del(bt, key, klen);
    if (rc == BT_NOT_FOUND) {
        /* Nothing changed: end our own transaction without writing. */
        if (!bt->explicit_txn) {
            pager_rollback(&bt->pager);
        }
        return BT_NOT_FOUND;
    }
```

## When is a node too empty?

A textbook B-tree of order *m* keeps every node except the root at least half full, counted in keys. That rule assumes keys of one size. Here cells range from 5 bytes to over 1,000, so a node may hold three large cells and be "full", and its sibling two hundred small ones. Counting keys means nothing, and even counting bytes, no rule like "at least half full" can always be met: two nodes of 45% each might not fit in one page if one cell is large.

So the rule is looser. A node below a quarter of its capacity, or with no cells at all, is *underfull*, and something is done about it:

```c
/* A node below a quarter full is underfull, and is merged with or refilled
 * from a sibling. (With variable-size cells the classic "at least half
 * full" cannot be guaranteed: a node may hold a few large cells.) */
#define NODE_CAPACITY (BT_PAGE_SIZE - NODE_HEADER)
#define MIN_FILL (NODE_CAPACITY / 4)
```

## Merge or redistribute

An underfull node is paired with a sibling: the one to its left if it has one, otherwise the one to its right. The two are adjacent children of the same parent, separated by one cell of the parent. Then there are two cases.

**They fit in one page: merge.** Everything moves into the left node, the right node's page is freed, and the separator between them leaves the parent.

```text
before:      parent [ ... f  m ... ]            after:   parent [ ... m ... ]
                        /   \                                     |
               [ c d ] [ f g ]  (underfull)              [ c d f g ]   page of [f g] is free
```

For leaves, the separator simply disappears: every key is in a leaf, and the separator was only a signpost. For internal nodes it must come down into the merged node, because it separates the left node's last child from the right node's first. The code builds the list of cells to keep with `gather`, which handles both:

```c
/*
 * Collects the cells of two sibling nodes, in key order, into cells. For
 * internal nodes the separator between them comes down from the parent as
 * a cell of its own, pointing at the left node's rightmost child:
 *
 *   leaves:    [ left's cells ] [ right's cells ]
 *   internal:  [ left's cells ] [ sep -> left's link ] [ right's cells ]
 *
 * Returns the number of cells and their total size, slots included.
 */
```

```c
        if (total <= NODE_CAPACITY) {
            /* Merge into left; left inherits right's link (the next leaf, or
             * right's rightmost child). */
            if (!fill(out_left, type, cells, 0, n)) {
                return BT_ERROR;
            }
            node_set_link(out_left, node_link(right));
            if (pager_write(&bt->pager, left_pgno, out_left) != 0 ||
                free_page(bt, right_pgno) != BT_OK) {
                return BT_ERROR;
            }
            /* The pointer to right now leads to the merged node, and the
             * separator cell (which pointed to left) goes. */
            node_set_child(parent, li + 1, left_pgno);
            node_delete(parent, li);
            if (pager_write(&bt->pager, step->pgno, parent) != 0) {
                return BT_ERROR;
            }
            continue; /* the parent lost a cell: check it next */
        }
```

The leaf chain stays intact for free: the left leaf's link pointed at the right leaf, and now takes over the right leaf's link to the one after it.

**They do not fit: redistribute.** The sibling has plenty, so the cells of both are shared out evenly between them, splitting where the left half holds half the bytes, as a split does. The separator in the parent must change: for leaves it becomes the right node's new first key, and for internal nodes the cell at the split point moves *up* into the parent, while the old separator came *down* into the list. This is the "rotation" of textbook B-trees, done for any number of cells at once.

The new separator may be longer than the old one, and the parent may have no room for it. Rather than handle that case separately, `rebalance` removes the old separator and inserts the new one exactly as if the two nodes had just split, so the parent splits if it must:

```c
        /* Replace the separator: remove the old cell (the pointer after it,
         * to right, moves into its place), then insert the new one as if
         * left and right had just split, which also handles a parent too
         * full for a longer key. */
        node_delete(parent, li);
        if (pager_write(&bt->pager, step->pgno, parent) != 0) {
            return BT_ERROR;
        }
        step->index = li;
        return insert_into_parent(bt, path, depth, left_pgno, new_sep, new_seplen, right_pgno);
```

Redistribution does not change how many cells the parent has, so it ends the rebalancing. A merge removes one, so the parent may now be underfull itself, and the loop moves one level up the path that `descend` recorded, exactly as a split moves up.

## Losing a level

The loop can climb all the way to the root. A merge of the root's last two children leaves the root with no keys and a single child (its link). Such a root is useless: it routes every search to the same place. So the child becomes the root, and the tree is a level shorter:

```c
    if (node_type(root) == NODE_INTERNAL && node_count(root) == 0) {
        pgno_t old = bt->root;
        bt->root = node_link(root);
        return free_page(bt, old);
    }
```

This is the mirror of growing a new root on insert, and like it, it changes the depth of every leaf at once, so all leaves stay at the same depth. A tree whose keys are all deleted ends as it began: a single empty leaf.

## The free list

Merging and collapsing make pages unreachable. A file can only shrink from its end, and a freed page could be anywhere in the middle, so instead of returning pages to the file system, the tree keeps them for reuse:

```c
/*
 * Pages that a delete empties are not given back to the file system: a
 * file shrinks only from its end, and the empty page could be anywhere.
 * They go on a free list instead, a chain linked through the pages
 * themselves, with its head in the file header:
 *
 *   header: free_head = 17
 *   page 17: NODE_FREE, link = 9  ->  page 9: NODE_FREE, link = 0
 *
 * New pages come from the list first, and only then from the end of the
 * file. Every change goes through pager_write, so the list is journaled
 * and rolled back like the tree.
 */
```

A free page is a node of type `NODE_FREE` whose link is the next free page, so freeing and allocating are a push and a pop on a linked list:

```c
static pgno_t alloc_page(btree_t *bt)
{
    if (bt->free_head == 0) {
        return pager_allocate(&bt->pager);
    }
    uint8_t page[BT_PAGE_SIZE];
    pgno_t pgno = bt->free_head;
    if (pager_read(&bt->pager, pgno, page) != 0 || node_type(page) != NODE_FREE) {
        return PGNO_INVALID; /* a damaged free list */
    }
    bt->free_head = node_link(page);
    bt->free_count--;
    return pgno; /* the caller overwrites the whole page */
}
```

`split` and the new-root code call `alloc_page` instead of `pager_allocate`. Because the list lives in ordinary pages and the header, a transaction that frees pages and then crashes is rolled back with them: the journal restores the pages as they were, and the header with the old list head.

Marking free pages with their own type is what lets `bt_check` prove that no page is lost. It walks the tree and the free list, marking every page it reaches, and fails if a page is reached twice, if a page on the list is not marked free, or if any page is reached by neither:

```c
    for (pgno_t p = 1; p < bt->pager.page_count; p++) {
        if (!ck->seen[p]) {
            FAIL("page %u: neither in the tree nor free (leaked)", (unsigned)p);
        }
    }
```

## In numbers

The integration test fills a fresh file with 3,000 keys, deletes them all, and fills it again. From CI:

```text
                 3000 keys   all deleted   3000 again
depth                2            1             2
leaves             157            1           157
internal             1            0             1
pages              159          159           159
free                 0          157             0
fill               52%           0%           52%
```

Deleting everything merges the leaves one into another until the root has a single child, which then becomes the root: one leaf, and the other 157 pages (156 leaves and the old root) on the free list. The file stays 159 pages long, since nothing at its end was freed. Filling it again takes all 157 pages back from the list, and the file does not grow at all.

## What real engines do

Engines differ more in deletion than in anything else. SQLite rebalances eagerly, much like this chapter, and keeps a free list of whole pages ("freelist trunk" pages hold many free page numbers each, rather than one link per page); `VACUUM` rebuilds the file to give the space back to the file system. PostgreSQL's B-tree indexes never merge pages that still hold keys: they remove only pages that become completely empty, and leave the rest to later inserts and `REINDEX`, because merging under concurrent access needs careful locking. Many log-structured engines (LevelDB, RocksDB) do not delete in place at all; they write a *tombstone* and drop the key when files are compacted.
