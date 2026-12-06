# Chapter 06: Deleting

Deleting a key is the reverse of the easy case of inserting: find the leaf, remove the cell, write the page back.

```c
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
    return pager_write(&bt->pager, leaf, page) == 0 ? BT_OK : BT_ERROR;
}
```

That is all this engine does. Nodes are never merged or rebalanced, so after many deletes a leaf can be nearly empty, or completely empty, and the tree stays as tall as it was. Searches still work: an empty leaf simply contains nothing, and scans skip it (chapter 7). `bt_check` allows empty leaves and still verifies everything else.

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

## What a textbook B-tree does instead

The classic B-tree keeps every node at least half full. When a delete leaves a node underfull, it either:

- **borrows** a key from a sibling that has spare keys, adjusting the separator in the parent, or
- **merges** with a sibling into one node, removing a separator from the parent, which may in turn become underfull and merge with its own sibling, up to the root. When the root is left with a single child, that child becomes the new root and the tree loses a level.

```text
before:  parent [ ... f ... ]          after merge:  parent [ ... ... ]
                /        \                                    |
          [ c d ]      [ g ]  (underfull)             [ c d f g ]
```

This is the mirror image of splitting, and it is where most of the complexity of a B-tree implementation lives: each case must update separators correctly, keep the leaf chain linked, and free the page that disappears.

## Why skipping it is common

Many real databases do not rebalance eagerly either. Under a typical workload, inserts outnumber deletes, and a node emptied by deletes is soon filled again by inserts into the same key range. PostgreSQL's B-tree indexes never merge non-empty pages; they only remove pages that become completely empty, and leave the rest for `REINDEX`. SQLite's `VACUUM` rebuilds the whole file to reclaim space.

The costs of not merging are space and, in extreme cases, a taller tree than necessary. Space in this engine is not reused at all: pages are never freed, because without merging no page ever becomes unreachable. A full implementation would add a **free list**: a chain of unused pages, recorded in the header, that `pager_allocate` takes from before growing the file.

## Exercise: merging empty leaves

The simplest useful step is to remove a leaf that becomes completely empty:

1. The path from `descend` gives the parent and which pointer leads to the leaf.
2. Remove that pointer from the parent (the cell, or the link if the leaf was the rightmost child, in which case the last cell's child becomes the link).
3. The previous leaf's link must skip the removed leaf. Finding the previous leaf means descending to the key just below the removed one, which is why many implementations also keep a "previous leaf" pointer.
4. Put the page on a free list.

The unit tests compare the tree against a reference model after thousands of random deletes, and `bt_check` verifies the invariants, so they make a good harness for trying this.
