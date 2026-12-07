# Chapter 05: Inserting and Splitting

Inserting is a search followed by putting a cell into the leaf. The interesting case is when the leaf is full. Then it **splits** into two leaves, and a new separator key goes into the parent, which may itself split. This is the operation that keeps a B-tree balanced: it grows at the root, never at the leaves, so every leaf is always at the same depth.

## The easy case

```c
static int put(btree_t *bt, const uint8_t *key, size_t klen, const uint8_t *val, size_t vlen)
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
    if (found) {
        node_delete(page, pos); /* replace: the new cell takes its place */
    } else {
        bt->keys++;
    }
    uint8_t cell[4 + MAX_KEY + MAX_VALUE];
    size_t size = leaf_cell(cell, key, klen, val, vlen);
    if (node_insert(page, pos, cell, size)) {
        return pager_write(&bt->pager, leaf, page) == 0 ? BT_OK : BT_ERROR;
    }
    ...
}
```

Replacing a value deletes the old cell and inserts the new one at the same position, because the new value may have a different length.

## Splitting a leaf

When `node_insert` fails, `split` divides the leaf's cells, the new one included, into two halves of about equal bytes:

```text
before:  leaf 7: [ a b c d e f g h ]  (full; "e2" must go in)

after:   leaf 7: [ a b c d ]   leaf 12: [ e e2 f g h ]
                         separator: "e"
```

```c
    /* Split where the left half first holds half the bytes, so both pages
     * end up about equally full. */
    int m = 0;
    size_t left_bytes = 0;
    while (m < n && left_bytes < total / 2) {
        left_bytes += cells[m++].size + 2;
    }
```

Splitting by bytes rather than by count matters when values differ in size: half the cells could be most of the bytes.

The left half stays in the old page; the right half goes to a newly allocated page. Their **separator** is the first key of the right half. In a leaf, that key stays in the right leaf (every key must remain in a leaf, where its value is) and a copy goes up to the parent.

The leaves stay linked in order:

```c
    if (type == NODE_LEAF) {
        node_set_link(right, node_link(page)); /* keep the leaf chain in order */
        node_set_link(left, right_pgno);
    } else {
```

## Splitting an internal node

An internal node splits the same way, with one difference: the middle key moves up instead of being copied.

```text
before:  [ c  f  j  m  q ] (full)        after:  [ c  f ]   [ m  q ]
                                                       ^ j goes up to the parent
         left's link = j's child
```

```c
        node_set_link(left, cell_child(cells[m].bytes));
        node_set_link(right, node_link(page));
```

The middle cell's child becomes the left node's link (the subtree for keys between `f` and `j`), and the old link becomes the right node's link. An internal node keeps keys only as signposts, so `j` does not need to stay at this level: the parent's new separator routes searches correctly.

The size limits on keys and values guarantee at least four cells per node, so both halves of any split are non-empty and fit in a page.

## Telling the parent

```c
    while (depth > 0) {
        step_t *step = &path[--depth];
        if (pager_read(&bt->pager, step->pgno, page) != 0) {
            return BT_ERROR;
        }
        /* The pointer that led to the old node now leads to its right half;
         * the new cell, placed just before it, leads to the left half. */
        node_set_child(page, step->index, right_pgno);
        size_t size = internal_cell(cell, left_pgno, sep, seplen);
        if (node_insert(page, step->index, cell, size)) {
            return pager_write(&bt->pager, step->pgno, page) == 0 ? BT_OK : BT_ERROR;
        }
        ...
    }
```

The path from `descend` says which parent pointer led to the node that split. That pointer now leads to the right half, and a new cell (left half, separator) goes in just before it. Search for a key below the separator finds the new cell first and goes left; anything else continues to the right half, exactly as the routing rule in chapter 4 requires.

If the parent has no room, it splits too, and its middle key goes up one more level. The loop continues up the path.

## Growing a new root

```c
    /* The root itself split: a new root with one separator above both
     * halves. This is the only way the tree gets deeper, so every leaf
     * stays at the same depth. */
    pgno_t root = alloc_page(bt);
    ...
    node_init(page, NODE_INTERNAL);
    size_t size = internal_cell(cell, left_pgno, sep, seplen);
    node_insert(page, 0, cell, size);
    node_set_link(page, right_pgno);
```

`alloc_page` takes a page from the free list if there is one, and otherwise adds one at the end of the file (chapter 6); `split` gets its new pages the same way. When the split reaches the root, a new root is created with a single separator and the two halves as its children, and the header records its page number. The tree is now one level deeper everywhere at once, which is why B-trees stay perfectly balanced without ever rebalancing on insert.

## Cost

A split writes three pages (both halves and the parent), occasionally more if parents split too. But a split leaves both halves half full, so the next many inserts into either half are cheap. Averaged over many inserts, the extra work per insert is a small constant. The unit test inserts 5,000 keys with values from 1 to 760 bytes and checks the result after every phase with `bt_check` (chapter 10).
