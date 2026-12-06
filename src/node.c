#include "node.h"

#include <string.h>

/* Little-endian integers, written byte by byte, so the file format does
 * not depend on the machine. */
static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

#define OFF_TYPE 0
#define OFF_COUNT 2
#define OFF_CONTENT 4
#define OFF_LINK 8

void node_init(uint8_t *page, int type)
{
    memset(page, 0, BT_PAGE_SIZE);
    page[OFF_TYPE] = (uint8_t)type;
    /* An empty content area starts at the end of the page. The value
     * BT_PAGE_SIZE does not fit in 16 bits, so it is stored as 0. */
    put16(page + OFF_CONTENT, 0);
}

int node_type(const uint8_t *page)
{
    return page[OFF_TYPE];
}

int node_count(const uint8_t *page)
{
    return get16(page + OFF_COUNT);
}

static size_t content_start(const uint8_t *page)
{
    uint16_t c = get16(page + OFF_CONTENT);
    return c == 0 ? BT_PAGE_SIZE : c;
}

static void set_content_start(uint8_t *page, size_t offset)
{
    put16(page + OFF_CONTENT, (uint16_t)(offset == BT_PAGE_SIZE ? 0 : offset));
}

pgno_t node_link(const uint8_t *page)
{
    return get32(page + OFF_LINK);
}

void node_set_link(uint8_t *page, pgno_t link)
{
    put32(page + OFF_LINK, link);
}

static size_t slot(const uint8_t *page, int i)
{
    return get16(page + NODE_HEADER + 2 * i);
}

static size_t cell_size_at(const uint8_t *page, size_t off)
{
    if (node_type(page) == NODE_LEAF) {
        return 4 + get16(page + off) + get16(page + off + 2);
    }
    return 6 + get16(page + off + 4);
}

const uint8_t *node_cell(const uint8_t *page, int i, size_t *size)
{
    size_t off = slot(page, i);
    *size = cell_size_at(page, off);
    return page + off;
}

const uint8_t *cell_key(int type, const uint8_t *cell, size_t *len)
{
    if (type == NODE_LEAF) {
        *len = get16(cell);
        return cell + 4;
    }
    *len = get16(cell + 4);
    return cell + 6;
}

pgno_t cell_child(const uint8_t *cell)
{
    return get32(cell);
}

const uint8_t *node_key(const uint8_t *page, int i, size_t *len)
{
    const uint8_t *cell = page + slot(page, i);
    if (node_type(page) == NODE_LEAF) {
        *len = get16(cell);
        return cell + 4;
    }
    *len = get16(cell + 4);
    return cell + 6;
}

const uint8_t *node_value(const uint8_t *page, int i, size_t *len)
{
    const uint8_t *cell = page + slot(page, i);
    *len = get16(cell + 2);
    return cell + 4 + get16(cell);
}

pgno_t node_child(const uint8_t *page, int i)
{
    if (i == node_count(page)) {
        return node_link(page);
    }
    return get32(page + slot(page, i));
}

void node_set_child(uint8_t *page, int i, pgno_t child)
{
    if (i == node_count(page)) {
        node_set_link(page, child);
    } else {
        put32(page + slot(page, i), child);
    }
}

int key_compare(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
    int c = memcmp(a, b, alen < blen ? alen : blen);
    if (c != 0) {
        return c;
    }
    return alen < blen ? -1 : alen > blen ? 1 : 0;
}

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
    *found = false;
    if (lo < node_count(page)) {
        size_t flen;
        const uint8_t *fkey = node_key(page, lo, &flen);
        *found = key_compare(fkey, flen, key, len) == 0;
    }
    return lo;
}

size_t leaf_cell(uint8_t *out, const uint8_t *key, size_t klen, const uint8_t *val, size_t vlen)
{
    put16(out, (uint16_t)klen);
    put16(out + 2, (uint16_t)vlen);
    memcpy(out + 4, key, klen);
    memcpy(out + 4 + klen, val, vlen);
    return 4 + klen + vlen;
}

size_t internal_cell(uint8_t *out, pgno_t child, const uint8_t *key, size_t klen)
{
    put32(out, child);
    put16(out + 4, (uint16_t)klen);
    memcpy(out + 6, key, klen);
    return 6 + klen;
}

size_t node_free(const uint8_t *page)
{
    size_t used = NODE_HEADER + 2 * (size_t)node_count(page);
    for (int i = 0; i < node_count(page); i++) {
        used += cell_size_at(page, slot(page, i));
    }
    return BT_PAGE_SIZE - used;
}

void node_compact(uint8_t *page)
{
    uint8_t copy[BT_PAGE_SIZE];
    memcpy(copy, page, BT_PAGE_SIZE);
    size_t end = BT_PAGE_SIZE;
    for (int i = 0; i < node_count(copy); i++) {
        size_t off = slot(copy, i);
        size_t size = cell_size_at(copy, off);
        end -= size;
        memcpy(page + end, copy + off, size);
        put16(page + NODE_HEADER + 2 * i, (uint16_t)end);
    }
    set_content_start(page, end);
}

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

void node_delete(uint8_t *page, int i)
{
    int n = node_count(page);
    memmove(page + NODE_HEADER + 2 * i, page + NODE_HEADER + 2 * (i + 1), 2 * (size_t)(n - i - 1));
    put16(page + OFF_COUNT, (uint16_t)(n - 1));
}
