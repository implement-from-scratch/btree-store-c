#ifndef BTREE_H
#define BTREE_H

#include "node.h"
#include "pager.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * A B+tree of byte-string keys and values stored in one file.
 *
 *   page 0:   file header: "BTSTORE1" | u32 page size | u32 root page | u64 key count
 *             | u32 first free page | u32 free pages
 *   page 1..: tree nodes (see node.h), or free pages
 *
 * A page that a delete empties goes on the free list, a chain linked
 * through the pages themselves; new pages are taken from it before the
 * file grows.
 *
 * Keys are kept in order. Every value lives in a leaf, and the leaves are
 * linked left to right, so a range scan finds its first key with one
 * descent and then walks the leaves.
 *
 * Each put or delete is its own transaction unless bt_begin started one,
 * in which case nothing is permanent until bt_commit.
 */

#define BT_MAX_DEPTH 32

typedef struct {
    pager_t pager;
    pgno_t root;
    uint64_t keys;
    pgno_t free_head;    /* first page of the free list, 0 if empty */
    uint32_t free_count; /* pages on the free list */
    bool explicit_txn;   /* inside bt_begin ... bt_commit */
} btree_t;

/* Return values. */
#define BT_OK 0
#define BT_NOT_FOUND 1
#define BT_ERROR (-1)
#define BT_TOO_LARGE (-2)

int bt_open(btree_t *bt, const char *path);
void bt_close(btree_t *bt); /* rolls back an open transaction */

/* Inserts key, or replaces its value. */
int bt_put(btree_t *bt, const uint8_t *key, size_t klen, const uint8_t *val, size_t vlen);

/* Copies the value (at most MAX_VALUE bytes) into out and its length into
 * *vlen. Returns BT_OK or BT_NOT_FOUND. */
int bt_get(btree_t *bt, const uint8_t *key, size_t klen, uint8_t *out, size_t *vlen);

/* Returns BT_OK or BT_NOT_FOUND. */
int bt_delete(btree_t *bt, const uint8_t *key, size_t klen);

int bt_begin(btree_t *bt);
int bt_commit(btree_t *bt);
int bt_rollback(btree_t *bt);

/* A position in the leaves, for scans. */
typedef struct {
    btree_t *bt;
    uint8_t page[BT_PAGE_SIZE];
    pgno_t leaf;
    int index;
    bool valid;
} bt_cursor_t;

/* Positions the cursor at the first key >= key (klen 0: the first key). */
int bt_seek(bt_cursor_t *c, btree_t *bt, const uint8_t *key, size_t klen);
/* Moves to the next key; c->valid becomes false after the last one. */
int bt_next(bt_cursor_t *c);
const uint8_t *bt_cursor_key(const bt_cursor_t *c, size_t *len);
const uint8_t *bt_cursor_value(const bt_cursor_t *c, size_t *len);

typedef struct {
    int depth;
    size_t leaves;
    size_t internals;
    size_t pages; /* in the file, header included */
    size_t free;  /* of which on the free list */
    uint64_t keys;
    double fill; /* average share of each node's bytes in use */
} bt_stats_t;

int bt_stats(btree_t *bt, bt_stats_t *out);

/* Verifies every invariant of the tree. Returns BT_OK, or BT_ERROR with a
 * description in err. */
int bt_check(btree_t *bt, char *err, size_t errlen);

#endif /* BTREE_H */
