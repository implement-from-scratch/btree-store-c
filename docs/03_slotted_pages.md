# Chapter 03: Slotted Pages

A node holds a variable number of keys and values, each of a different length, inside one fixed 4 KiB page. It must find a key quickly, insert in order, and delete, without moving most of the page's bytes each time. The standard solution, used by SQLite, PostgreSQL, and nearly every other database, is the **slotted page**.

## The layout

```text
0         12            12 + 2n          content           4096
| header  | slot 0..n-1 | free space ...  | cells (any order) |
            (sorted by key)               <- grows down
```

- A 12-byte **header**: the node type, the number of cells, where the cell area starts, and a link to another page.
- An array of 2-byte **slots**, growing up from the header. Slot *i* holds the offset of cell *i*, and the slots are kept in key order.
- The **cells**, growing down from the end of the page, in whatever order they were written.

```text
leaf cell:      u16 key length | u16 value length | key | value
internal cell:  u32 child page | u16 key length | key
```

Inserting a key writes its cell at the bottom of the free space and inserts a 2-byte slot in the right place, moving only the slots after it. The cells never move on insert.

## Finding a key

Because the slots are in key order, a binary search over them finds a key in about log2(n) comparisons:

```c
int node_search(const uint8_t *page, const uint8_t *key, size_t len, bool *found)
{
    int lo = 0;
    int hi = node_count(page);
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        size_t mlen;
        const uint8_t *mkey = node_key(page, mid, &mlen);
        if (key_compare(mkey, mlen, key, len) < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    ...
}
```

It returns the position of the first key that is not smaller than the one searched for, which is both where the key is if present and where to insert it if not.

Keys are byte strings compared with `memcmp`, and a prefix sorts before a longer key:

```c
int key_compare(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
    int c = memcmp(a, b, alen < blen ? alen : blen);
    if (c != 0) {
        return c;
    }
    return alen < blen ? -1 : alen > blen ? 1 : 0;
}
```

That is plain byte order, not alphabetical order in any language, and not numeric order: `"10"` sorts before `"9"`. Applications that store numbers as keys encode them big-endian with fixed width so that byte order matches numeric order.

## Inserting

```c
bool node_insert(uint8_t *page, int i, const uint8_t *cell, size_t size)
{
    int n = node_count(page);
    size_t slots_end = NODE_HEADER + 2 * (size_t)(n + 1);
    if (node_free(page) < size + 2) {
        return false;
    }
    /* Enough space in total, but maybe not in one piece: squeeze out the
     * holes left by deletes first. */
    if (content_start(page) < slots_end + size) {
        node_compact(page);
    }
    size_t off = content_start(page) - size;
    memcpy(page + off, cell, size);
    set_content_start(page, off);
    memmove(page + NODE_HEADER + 2 * (i + 1), page + NODE_HEADER + 2 * i, 2 * (size_t)(n - i));
    put16(page + NODE_HEADER + 2 * i, (uint16_t)off);
    put16(page + OFF_COUNT, (uint16_t)(n + 1));
    return true;
}
```

If the node cannot hold the cell, `node_insert` returns false and the tree splits the node (chapter 5).

## Deleting, and the holes it leaves

Deleting removes the slot, nothing more:

```c
void node_delete(uint8_t *page, int i)
{
    int n = node_count(page);
    memmove(page + NODE_HEADER + 2 * i, page + NODE_HEADER + 2 * (i + 1), 2 * (size_t)(n - i - 1));
    put16(page + OFF_COUNT, (uint16_t)(n - 1));
}
```

The cell's bytes stay where they were, now a **hole** no slot points to. `node_free` counts holes as free, because it adds up the cells that are still referenced:

```c
size_t node_free(const uint8_t *page)
{
    size_t used = NODE_HEADER + 2 * (size_t)node_count(page);
    for (int i = 0; i < node_count(page); i++) {
        used += cell_size_at(page, slot(page, i));
    }
    return BT_PAGE_SIZE - used;
}
```

When an insert needs the space, `node_compact` rewrites the live cells together at the end of the page and the holes disappear. Compacting only when needed means a delete costs a few bytes of `memmove`, and the full rewrite happens rarely. SQLite keeps a list of freed blocks inside the page to reuse them without compacting; this engine trades that for simplicity.

## Integers on disk

```c
static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}
```

Every integer in a page is written byte by byte in little-endian order. Casting a page offset to `uint16_t *` would be shorter, but it could be a misaligned access, and it would make the file format depend on the machine's byte order. A file written on one machine must read correctly on any other.

## One detail: storing 4096

An empty node's cell area starts at offset 4096, the end of the page, which does not fit in 16 bits. It is stored as 0, which can never be a real cell offset since the header is there:

```c
static size_t content_start(const uint8_t *page)
{
    uint16_t c = get16(page + OFF_CONTENT);
    return c == 0 ? BT_PAGE_SIZE : c;
}
```

SQLite uses the same trick for 65536-byte pages.
