#include "btree.h"

#include <stdio.h>
#include <string.h>

#define HEADER_MAGIC "BTSTORE1"

/* ---- the file header (page 0) -------------------------------------------- */

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint32_t get32(const uint8_t *p)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        v |= (uint32_t)p[i] << (8 * i);
    }
    return v;
}

static void put64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint64_t get64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v |= (uint64_t)p[i] << (8 * i);
    }
    return v;
}

static int read_header(btree_t *bt)
{
    uint8_t page[BT_PAGE_SIZE];
    if (pager_read(&bt->pager, 0, page) != 0 || memcmp(page, HEADER_MAGIC, 8) != 0 ||
        get32(page + 8) != BT_PAGE_SIZE) {
        return BT_ERROR;
    }
    bt->root = get32(page + 12);
    bt->keys = get64(page + 16);
    return BT_OK;
}

static int write_header(btree_t *bt)
{
    uint8_t page[BT_PAGE_SIZE];
    memset(page, 0, sizeof(page));
    memcpy(page, HEADER_MAGIC, 8);
    put32(page + 8, BT_PAGE_SIZE);
    put32(page + 12, bt->root);
    put64(page + 16, bt->keys);
    return pager_write(&bt->pager, 0, page) == 0 ? BT_OK : BT_ERROR;
}

/* ---- transactions -------------------------------------------------------- */

/* Each change is its own transaction unless the caller opened one. */
static int change_begin(btree_t *bt)
{
    if (bt->explicit_txn) {
        return BT_OK;
    }
    return pager_begin(&bt->pager) == 0 ? BT_OK : BT_ERROR;
}

static int change_end(btree_t *bt, int rc)
{
    if (rc == BT_OK) {
        rc = write_header(bt);
    }
    if (rc != BT_OK) {
        /* A failed change may have left a half-split tree in the cache:
         * undo the whole transaction, including an explicit one. */
        pager_rollback(&bt->pager);
        bt->explicit_txn = false;
        read_header(bt);
        return rc;
    }
    if (bt->explicit_txn) {
        return BT_OK;
    }
    if (pager_commit(&bt->pager) != 0) {
        pager_rollback(&bt->pager);
        read_header(bt);
        return BT_ERROR;
    }
    return BT_OK;
}

int bt_begin(btree_t *bt)
{
    if (bt->explicit_txn || pager_begin(&bt->pager) != 0) {
        return BT_ERROR;
    }
    bt->explicit_txn = true;
    return BT_OK;
}

int bt_commit(btree_t *bt)
{
    if (!bt->explicit_txn) {
        return BT_ERROR;
    }
    bt->explicit_txn = false;
    if (pager_commit(&bt->pager) != 0) {
        pager_rollback(&bt->pager);
        read_header(bt);
        return BT_ERROR;
    }
    return BT_OK;
}

int bt_rollback(btree_t *bt)
{
    if (!bt->explicit_txn) {
        return BT_ERROR;
    }
    bt->explicit_txn = false;
    int rc = pager_rollback(&bt->pager);
    /* The header in memory belongs to the abandoned transaction. */
    return rc == 0 && read_header(bt) == BT_OK ? BT_OK : BT_ERROR;
}

/* ---- opening ------------------------------------------------------------- */

int bt_open(btree_t *bt, const char *path)
{
    memset(bt, 0, sizeof(*bt));
    if (pager_open(&bt->pager, path) != 0) {
        return BT_ERROR;
    }
    if (bt->pager.page_count > 0) {
        if (read_header(bt) != BT_OK) {
            pager_close(&bt->pager);
            return BT_ERROR; /* not a database file, or a different page size */
        }
        return BT_OK;
    }
    /* A new file: the header page, and an empty leaf as the root. */
    if (pager_begin(&bt->pager) != 0 || pager_allocate(&bt->pager) != 0) {
        pager_close(&bt->pager);
        return BT_ERROR;
    }
    uint8_t page[BT_PAGE_SIZE];
    node_init(page, NODE_LEAF);
    bt->root = pager_allocate(&bt->pager);
    if (bt->root == PGNO_INVALID || pager_write(&bt->pager, bt->root, page) != 0 ||
        write_header(bt) != BT_OK || pager_commit(&bt->pager) != 0) {
        pager_close(&bt->pager);
        return BT_ERROR;
    }
    return BT_OK;
}

void bt_close(btree_t *bt)
{
    pager_close(&bt->pager);
}

/* ---- finding a key ------------------------------------------------------- */

typedef struct {
    pgno_t pgno;
    int index; /* which child the descent took; count means the link */
} step_t;

/*
 * Walks from the root to the leaf where key belongs, reading the leaf into
 * page. path records each internal node passed and the child taken, so a
 * split can work its way back up. Returns the leaf's page number, or
 * PGNO_INVALID.
 */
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

/* ---- splitting ----------------------------------------------------------- */

typedef struct {
    const uint8_t *bytes;
    size_t size;
} cell_ref_t;

/*
 * page (number pgno) is full and cell must go in at position pos. Splits
 * the cells, the new one included, into two nodes: the left half stays in
 * pgno, the right half goes to a new page. Returns the new page's number,
 * and in sep the key that separates the halves, which the caller inserts
 * into the parent.
 *
 *   leaf:      left = cells[0, m)     right = cells[m, n)      sep = key of cells[m]
 *   internal:  left = cells[0, m)     right = cells[m+1, n)    sep = key of cells[m]
 *              left's link = child of cells[m]; right's link = the old link
 *
 * In a leaf the separator stays in the right half (every key must remain
 * in a leaf); in an internal node it moves up to the parent.
 */
static pgno_t split(btree_t *bt,
                    const uint8_t *page,
                    pgno_t pgno,
                    int pos,
                    const uint8_t *cell,
                    size_t size,
                    uint8_t *sep,
                    size_t *seplen)
{
    int type = node_type(page);
    int n = node_count(page) + 1;
    cell_ref_t cells[BT_PAGE_SIZE / 4];
    size_t total = 0;
    for (int i = 0, j = 0; i < n; i++) {
        if (i == pos) {
            cells[i].bytes = cell;
            cells[i].size = size;
        } else {
            cells[i].bytes = node_cell(page, j++, &cells[i].size);
        }
        total += cells[i].size + 2;
    }

    /* Split where the left half first holds half the bytes, so both pages
     * end up about equally full. */
    int m = 0;
    size_t left_bytes = 0;
    while (m < n && left_bytes < total / 2) {
        left_bytes += cells[m++].size + 2;
    }
    int lowest = 1;
    int highest = type == NODE_LEAF ? n - 1 : n - 2; /* internal: a cell must remain right */
    m = m < lowest ? lowest : m > highest ? highest : m;

    pgno_t right_pgno = pager_allocate(&bt->pager);
    if (right_pgno == PGNO_INVALID) {
        return PGNO_INVALID;
    }
    uint8_t left[BT_PAGE_SIZE];
    uint8_t right[BT_PAGE_SIZE];
    node_init(left, type);
    node_init(right, type);
    int right_from = type == NODE_LEAF ? m : m + 1;
    for (int i = 0; i < m; i++) {
        if (!node_insert(left, node_count(left), cells[i].bytes, cells[i].size)) {
            return PGNO_INVALID;
        }
    }
    for (int i = right_from; i < n; i++) {
        if (!node_insert(right, node_count(right), cells[i].bytes, cells[i].size)) {
            return PGNO_INVALID;
        }
    }
    const uint8_t *key = cell_key(type, cells[m].bytes, seplen);
    memcpy(sep, key, *seplen);
    if (type == NODE_LEAF) {
        node_set_link(right, node_link(page)); /* keep the leaf chain in order */
        node_set_link(left, right_pgno);
    } else {
        node_set_link(left, cell_child(cells[m].bytes));
        node_set_link(right, node_link(page));
    }
    if (pager_write(&bt->pager, pgno, left) != 0 ||
        pager_write(&bt->pager, right_pgno, right) != 0) {
        return PGNO_INVALID;
    }
    return right_pgno;
}

/*
 * A child at path[depth - 1] split into left_pgno and right_pgno with sep
 * between them. Adds the separator to the parent, splitting parents as
 * needed, and grows a new root when the old root splits.
 */
static int insert_into_parent(btree_t *bt,
                              step_t *path,
                              int depth,
                              pgno_t left_pgno,
                              const uint8_t *sep_in,
                              size_t seplen,
                              pgno_t right_pgno)
{
    uint8_t sep[MAX_KEY];
    memcpy(sep, sep_in, seplen);
    uint8_t page[BT_PAGE_SIZE];
    uint8_t cell[6 + MAX_KEY];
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
        uint8_t up[MAX_KEY];
        size_t uplen;
        pgno_t new_right = split(bt, page, step->pgno, step->index, cell, size, up, &uplen);
        if (new_right == PGNO_INVALID) {
            return BT_ERROR;
        }
        left_pgno = step->pgno;
        right_pgno = new_right;
        memcpy(sep, up, uplen);
        seplen = uplen;
    }
    /* The root itself split: a new root with one separator above both
     * halves. This is the only way the tree gets deeper, so every leaf
     * stays at the same depth. */
    pgno_t root = pager_allocate(&bt->pager);
    if (root == PGNO_INVALID) {
        return BT_ERROR;
    }
    node_init(page, NODE_INTERNAL);
    size_t size = internal_cell(cell, left_pgno, sep, seplen);
    node_insert(page, 0, cell, size);
    node_set_link(page, right_pgno);
    if (pager_write(&bt->pager, root, page) != 0) {
        return BT_ERROR;
    }
    bt->root = root;
    return BT_OK;
}

/* ---- changing keys ------------------------------------------------------- */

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
    uint8_t sep[MAX_KEY];
    size_t seplen;
    pgno_t right = split(bt, page, leaf, pos, cell, size, sep, &seplen);
    if (right == PGNO_INVALID) {
        return BT_ERROR;
    }
    return insert_into_parent(bt, path, depth, leaf, sep, seplen, right);
}

int bt_put(btree_t *bt, const uint8_t *key, size_t klen, const uint8_t *val, size_t vlen)
{
    if (klen == 0 || klen > MAX_KEY || vlen > MAX_VALUE) {
        return BT_TOO_LARGE;
    }
    if (change_begin(bt) != BT_OK) {
        return BT_ERROR;
    }
    return change_end(bt, put(bt, key, klen, val, vlen));
}

/*
 * Removes the key from its leaf. Nodes are never merged or rebalanced, so
 * a leaf can become empty; lookups and scans simply find nothing there.
 * Real engines merge underfull nodes; chapter 6 explains what that takes.
 */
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

int bt_delete(btree_t *bt, const uint8_t *key, size_t klen)
{
    if (klen == 0 || klen > MAX_KEY) {
        return BT_NOT_FOUND;
    }
    if (change_begin(bt) != BT_OK) {
        return BT_ERROR;
    }
    int rc = del(bt, key, klen);
    if (rc == BT_NOT_FOUND) {
        /* Nothing changed: end our own transaction without writing. */
        if (!bt->explicit_txn) {
            pager_rollback(&bt->pager);
        }
        return BT_NOT_FOUND;
    }
    return change_end(bt, rc);
}

/* ---- cursors ------------------------------------------------------------- */

/* Moves past the end of a leaf to the next non-empty one. */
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

int bt_next(bt_cursor_t *c)
{
    if (!c->valid) {
        return BT_OK;
    }
    c->index++;
    return skip_to_key(c);
}

const uint8_t *bt_cursor_key(const bt_cursor_t *c, size_t *len)
{
    return node_key(c->page, c->index, len);
}

const uint8_t *bt_cursor_value(const bt_cursor_t *c, size_t *len)
{
    return node_value(c->page, c->index, len);
}

/* ---- statistics and checking --------------------------------------------- */

static int walk_stats(btree_t *bt, pgno_t pgno, int depth, bt_stats_t *s, double *fill_sum)
{
    uint8_t page[BT_PAGE_SIZE];
    if (depth > BT_MAX_DEPTH || pager_read(&bt->pager, pgno, page) != 0) {
        return BT_ERROR;
    }
    if (depth > s->depth) {
        s->depth = depth;
    }
    *fill_sum += 1.0 - (double)node_free(page) / (double)(BT_PAGE_SIZE - NODE_HEADER);
    if (node_type(page) == NODE_LEAF) {
        s->leaves++;
        return BT_OK;
    }
    s->internals++;
    for (int i = 0; i <= node_count(page); i++) {
        if (walk_stats(bt, node_child(page, i), depth + 1, s, fill_sum) != BT_OK) {
            return BT_ERROR;
        }
    }
    return BT_OK;
}

int bt_stats(btree_t *bt, bt_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    double fill_sum = 0;
    if (walk_stats(bt, bt->root, 1, out, &fill_sum) != BT_OK) {
        return BT_ERROR;
    }
    out->pages = bt->pager.page_count;
    out->keys = bt->keys;
    out->fill = fill_sum / (double)(out->leaves + out->internals);
    return BT_OK;
}

typedef struct {
    int leaf_depth; /* depth of the first leaf found; every leaf must match */
    uint64_t keys;
    char *err;
    size_t errlen;
} check_t;

#define FAIL(...)                                   \
    do {                                            \
        snprintf(ck->err, ck->errlen, __VA_ARGS__); \
        return BT_ERROR;                            \
    } while (0)

/* Keys in pgno's subtree must be >= lo and < hi (NULL: no bound). */
static int check_node(btree_t *bt,
                      check_t *ck,
                      pgno_t pgno,
                      int depth,
                      const uint8_t *lo,
                      size_t lolen,
                      const uint8_t *hi,
                      size_t hilen)
{
    uint8_t page[BT_PAGE_SIZE];
    if (depth > BT_MAX_DEPTH) {
        FAIL("tree deeper than %d levels", BT_MAX_DEPTH);
    }
    if (pgno == 0 || pgno >= bt->pager.page_count || pager_read(&bt->pager, pgno, page) != 0) {
        FAIL("page %u: not a valid page number", (unsigned)pgno);
    }
    int type = node_type(page);
    int n = node_count(page);
    if (type != NODE_LEAF && type != NODE_INTERNAL) {
        FAIL("page %u: unknown node type %d", (unsigned)pgno, type);
    }
    for (int i = 0; i < n; i++) {
        size_t len;
        const uint8_t *key = node_key(page, i, &len);
        if (i > 0) {
            size_t plen;
            const uint8_t *prev = node_key(page, i - 1, &plen);
            if (key_compare(prev, plen, key, len) >= 0) {
                FAIL("page %u: keys %d and %d are out of order", (unsigned)pgno, i - 1, i);
            }
        }
        if ((lo && key_compare(key, len, lo, lolen) < 0) ||
            (hi && key_compare(key, len, hi, hilen) >= 0)) {
            FAIL("page %u: key %d is outside its parent's range", (unsigned)pgno, i);
        }
    }
    if (type == NODE_LEAF) {
        if (ck->leaf_depth == 0) {
            ck->leaf_depth = depth;
        } else if (ck->leaf_depth != depth) {
            FAIL("page %u: leaf at depth %d, others at %d", (unsigned)pgno, depth, ck->leaf_depth);
        }
        ck->keys += (uint64_t)n;
        return BT_OK;
    }
    if (n == 0) {
        FAIL("page %u: internal node with no keys", (unsigned)pgno);
    }
    /* Child i covers [key i-1, key i); the link covers [last key, hi). */
    for (int i = 0; i <= n; i++) {
        size_t clolen = lolen;
        size_t chilen = hilen;
        const uint8_t *clo = i == 0 ? lo : node_key(page, i - 1, &clolen);
        const uint8_t *chi = i == n ? hi : node_key(page, i, &chilen);
        if (check_node(bt, ck, node_child(page, i), depth + 1, clo, clolen, chi, chilen) != BT_OK) {
            return BT_ERROR;
        }
    }
    return BT_OK;
}

int bt_check(btree_t *bt, char *err, size_t errlen)
{
    check_t state = {.leaf_depth = 0, .keys = 0, .err = err, .errlen = errlen};
    check_t *ck = &state;
    if (check_node(bt, ck, bt->root, 1, NULL, 0, NULL, 0) != BT_OK) {
        return BT_ERROR;
    }
    if (ck->keys != bt->keys) {
        FAIL("tree holds %llu keys, header says %llu",
             (unsigned long long)ck->keys,
             (unsigned long long)bt->keys);
    }
    /* The leaf chain must visit every key, in order. */
    static bt_cursor_t cur;
    uint8_t prev[MAX_KEY] = {0};
    size_t prevlen = 0;
    uint64_t seen = 0;
    for (bt_seek(&cur, bt, (const uint8_t *)"", 0); cur.valid; bt_next(&cur)) {
        size_t len;
        const uint8_t *key = bt_cursor_key(&cur, &len);
        if (seen > 0 && key_compare(prev, prevlen, key, len) >= 0) {
            FAIL("leaf chain is out of order after %llu keys", (unsigned long long)seen);
        }
        memcpy(prev, key, len);
        prevlen = len;
        seen++;
    }
    if (seen != bt->keys) {
        FAIL("leaf chain visits %llu keys, tree holds %llu",
             (unsigned long long)seen,
             (unsigned long long)bt->keys);
    }
    return BT_OK;
}
