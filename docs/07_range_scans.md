# Chapter 07: Range Scans

A hash table finds one key fast but knows nothing about order. A B+tree keeps keys sorted, so it can also answer "every key from `apple` to `cherry`" by finding the first one and reading forward. This is what makes B-trees the default index structure for databases: `WHERE name BETWEEN ...`, `ORDER BY`, and prefix searches all become range scans.

```text
scan b d
```

## Linked leaves

Every leaf's link points to the next leaf in key order (chapter 5 keeps the links correct through splits):

```text
            [ g          p ]
           /       |        \
  [a b c d] --> [g h i l] --> [p q r] --> 0
```

A scan descends once, to the leaf holding the first key, and then follows the links. It never goes back up the tree. Reading *k* keys from a scan costs one descent plus about *k* / (keys per leaf) page reads, close to the minimum possible.

## The cursor

```c
typedef struct {
    btree_t *bt;
    uint8_t page[BT_PAGE_SIZE];
    pgno_t leaf;
    int index;
    bool valid;
} bt_cursor_t;
```

A cursor holds a copy of the current leaf and a position in it.

```c
int bt_seek(bt_cursor_t *c, btree_t *bt, const uint8_t *key, size_t klen)
{
    step_t path[BT_MAX_DEPTH];
    int depth;
    c->bt = bt;
    c->leaf = descend(bt, key, klen, path, &depth, c->page);
    if (c->leaf == PGNO_INVALID) {
        c->valid = false;
        return BT_ERROR;
    }
    bool found;
    c->index = node_search(c->page, key, klen, &found);
    return skip_to_key(c);
}
```

`bt_seek` lands on the first key that is not smaller than the one given, whether or not that exact key exists. Seeking with an empty key lands on the very first key in the tree.

```c
static int skip_to_key(bt_cursor_t *c)
{
    while (c->index >= node_count(c->page)) {
        pgno_t next = node_link(c->page);
        if (next == 0) {
            c->valid = false;
            return BT_OK;
        }
        if (pager_read(&c->bt->pager, next, c->page) != 0) {
            c->valid = false;
            return BT_ERROR;
        }
        c->leaf = next;
        c->index = 0;
    }
    c->valid = true;
    return BT_OK;
}
```

`skip_to_key` handles running off the end of a leaf, including an empty root leaf (the only leaf that can be empty, chapter 6): it keeps following links until it finds a key or reaches the last leaf. `bt_next` moves one position and calls it again.

## Using it

The `scan` command prints keys in `[FROM, TO)`:

```c
    for (; cur.valid; bt_next(&cur)) {
        size_t klen;
        size_t vlen;
        const uint8_t *key = bt_cursor_key(&cur, &klen);
        if (to && key_compare(key, klen, (const uint8_t *)to, strlen(to)) >= 0) {
            break;
        }
        const uint8_t *val = bt_cursor_value(&cur, &vlen);
        printf("%.*s %.*s\n", (int)klen, (const char *)key, (int)vlen, (const char *)val);
    }
```

The upper bound is checked by the caller, so the cursor itself needs only "seek" and "next". That is the same split SQL engines use: the index provides an ordered stream, and the query decides when to stop.

## A cursor is a snapshot of one page

The cursor copies its leaf, so it does not see changes made to that leaf after it was read, and a split that moves keys to a new leaf could make a cursor skip or repeat keys. This engine runs one command at a time, so nothing changes during a scan. A database that allows changes while a cursor is open must handle this, for example by re-finding the cursor's position from its last key after any change, which is what SQLite does.
