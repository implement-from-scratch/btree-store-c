#ifndef NODE_H
#define NODE_H

#include "pager.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * A B+tree node is one page in "slotted page" layout:
 *
 *   0         12            12 + 2n          content           BT_PAGE_SIZE
 *   | header  | slot 0..n-1 | free space ...  | cells (any order) |
 *               (sorted by key)               <- grows down
 *
 *   header: u8 type | u8 unused | u16 ncells | u16 content | u16 unused | u32 link
 *
 * Each slot is the offset of one cell. Slots are kept in key order, so a
 * binary search over them finds a key; the cells themselves can be
 * anywhere in the content area. Inserting a cell moves 2-byte slots, never
 * the cells.
 *
 *   leaf cell:      u16 key length | u16 value length | key | value
 *   internal cell:  u32 child page | u16 key length | key
 *
 * In a leaf, link is the next leaf (0 for the last), so a scan can walk
 * the leaves in key order. In an internal node, link is the rightmost
 * child: the subtree for keys at or above the last cell's key. Cell i's
 * child holds the keys below cell i's key.
 */

#define NODE_LEAF 1
#define NODE_INTERNAL 2
#define NODE_FREE 3 /* on the free list; link is the next free page */
#define NODE_HEADER 12

/* Limits that guarantee at least four cells fit in any node, so a split
 * always leaves both halves non-empty and within one page. */
#define MAX_KEY 255
#define MAX_VALUE 760

void node_init(uint8_t *page, int type);
int node_type(const uint8_t *page);
int node_count(const uint8_t *page);
pgno_t node_link(const uint8_t *page);
void node_set_link(uint8_t *page, pgno_t link);

/* Cell i: its key, and for a leaf its value, for an internal node its child. */
const uint8_t *node_key(const uint8_t *page, int i, size_t *len);
const uint8_t *node_value(const uint8_t *page, int i, size_t *len);
pgno_t node_child(const uint8_t *page, int i); /* i == count: the link */
void node_set_child(uint8_t *page, int i, pgno_t child);

/* Raw cell bytes and size, for moving cells between nodes. */
const uint8_t *node_cell(const uint8_t *page, int i, size_t *size);

/* The key inside a raw cell of a node of the given type, and (internal
 * cells only) its child page. */
const uint8_t *cell_key(int type, const uint8_t *cell, size_t *len);
pgno_t cell_child(const uint8_t *cell);

/* Compares two keys as byte strings; a prefix sorts first. */
int key_compare(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen);

/* The first cell whose key is >= key (count if none). Sets *found when that
 * cell's key equals key. */
int node_search(const uint8_t *page, const uint8_t *key, size_t len, bool *found);

/* Builds a cell into out (which must hold the result) and returns its size. */
size_t leaf_cell(uint8_t *out, const uint8_t *key, size_t klen, const uint8_t *val, size_t vlen);
size_t internal_cell(uint8_t *out, pgno_t child, const uint8_t *key, size_t klen);

/* Inserts a cell as slot i. Returns false if the node is full. */
bool node_insert(uint8_t *page, int i, const uint8_t *cell, size_t size);

/* Removes slot i. Its bytes become a hole, reclaimed by node_compact. */
void node_delete(uint8_t *page, int i);

/* Bytes free for new cells and slots, counting holes left by deletes. */
size_t node_free(const uint8_t *page);

/* Rewrites the cells contiguously at the end of the page, removing holes. */
void node_compact(uint8_t *page);

#endif /* NODE_H */
