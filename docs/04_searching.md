# Chapter 04: Searching

Every operation on the tree starts the same way: walk from the root down to the leaf where a key belongs. This chapter covers the file header that says where the root is, the rule internal nodes use to route a search, and `bt_get`.

## The header page

```c
static int read_header(btree_t *bt)
{
    uint8_t page[BT_PAGE_SIZE];
    if (pager_read(&bt->pager, 0, page) != 0 || memcmp(page, HEADER_MAGIC, 8) != 0 ||
        get32(page + 8) != BT_PAGE_SIZE) {
        return BT_ERROR;
    }
    bt->root = get32(page + 12);
    bt->keys = get64(page + 16);
    bt->free_head = get32(page + 24);
    bt->free_count = get32(page + 28);
    return BT_OK;
}
```

```text
page 0:  "BTSTORE1" | u32 page size | u32 root page | u64 key count
         | u32 first free page | u32 free pages | (zeros)
```

The **magic number** `BTSTORE1` lets `bt_open` refuse a file that is not a database instead of interpreting arbitrary bytes as tree nodes; the integration test checks that. The root's page number is stored rather than fixed, because the root changes whenever the tree grows a level (chapter 5) or loses one (chapter 6). The last two fields describe the free list of pages that deletes have emptied (chapter 6).

A new file gets the header page and an empty leaf as its root, in one transaction:

```c
    /* A new file: the header page, and an empty leaf as the root. */
    if (pager_begin(&bt->pager) != 0 || pager_allocate(&bt->pager) != 0) {
        pager_close(&bt->pager);
        return BT_ERROR;
    }
```

## Routing in an internal node

An internal node with *n* keys has *n* + 1 children:

```text
              [ k0 ]   [ k1 ]   [ k2 ]       link
             /        /        /              \
   keys < k0   k0 <= keys < k1   ...      keys >= k2
```

Each internal cell holds a key and the child for keys **below** that key; the node's link holds the child for keys at or above the last key. A key equal to a separator lives to its right. That rule comes from how leaves split (chapter 5): the separator is copied up from the first key of the right half.

## Descending

```c
static pgno_t
descend(btree_t *bt, const uint8_t *key, size_t klen, step_t *path, int *depth, uint8_t *page)
{
    pgno_t pgno = bt->root;
    *depth = 0;
    for (;;) {
        if (pager_read(&bt->pager, pgno, page) != 0) {
            return PGNO_INVALID;
        }
        if (node_type(page) == NODE_LEAF) {
            return pgno;
        }
        if (node_type(page) != NODE_INTERNAL || *depth == BT_MAX_DEPTH) {
            return PGNO_INVALID; /* a damaged file */
        }
        bool found;
        int i = node_search(page, key, klen, &found);
        if (found) {
            i++; /* keys equal to a separator live to its right */
        }
        path[*depth].pgno = pgno;
        path[*depth].index = i;
        (*depth)++;
        pgno = node_child(page, i);
    }
}
```

At each internal node, the binary search from chapter 3 finds the first key not smaller than the search key; if it is equal, the search moves one to the right. `node_child(page, i)` returns cell *i*'s child, or the link when *i* is the number of cells.

`descend` also records the **path**: every internal node passed and which child it took. Lookups ignore it. Inserts need it, because a split must add a key to the parent, and nodes do not store pointers to their parents. Keeping parent pointers in the pages would mean rewriting every child's page whenever a node splits and its children move.

The depth limit guards against a damaged file whose child pointers form a loop. Real trees are far shallower: with 100 keys per node, five levels already hold ten billion keys.

## Getting a value

```c
int bt_get(btree_t *bt, const uint8_t *key, size_t klen, uint8_t *out, size_t *vlen)
{
    uint8_t page[BT_PAGE_SIZE];
    step_t path[BT_MAX_DEPTH];
    int depth;
    if (descend(bt, key, klen, path, &depth, page) == PGNO_INVALID) {
        return BT_ERROR;
    }
    bool found;
    int i = node_search(page, key, klen, &found);
    if (!found) {
        return BT_NOT_FOUND;
    }
    const uint8_t *val = node_value(page, i, vlen);
    memcpy(out, val, *vlen);
    return BT_OK;
}
```

A lookup reads one page per level, `depth` pages in all, and does a binary search in each. Reads need no transaction: they see the last committed state plus the current transaction's changes, since both live in the pager's cache and file.
