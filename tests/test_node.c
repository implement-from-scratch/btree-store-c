/* Unit tests for src/node.c: the slotted page. */
#include "check.h"
#include "node.h"

#include <stdio.h>
#include <string.h>

static uint8_t page[BT_PAGE_SIZE];

static void put(int i, const char *key, const char *val)
{
    uint8_t cell[4 + MAX_KEY + MAX_VALUE];
    size_t size =
        leaf_cell(cell, (const uint8_t *)key, strlen(key), (const uint8_t *)val, strlen(val));
    CHECK(node_insert(page, i, cell, size));
}

static bool key_is(int i, const char *key)
{
    size_t len;
    const uint8_t *k = node_key(page, i, &len);
    return len == strlen(key) && memcmp(k, key, len) == 0;
}

static void test_insert_keeps_slots_sorted(void)
{
    node_init(page, NODE_LEAF);
    CHECK(node_count(page) == 0 && node_type(page) == NODE_LEAF);
    put(0, "m", "middle");
    put(0, "a", "first");
    put(2, "z", "last");
    put(2, "q", "between");
    CHECK(node_count(page) == 4);
    CHECK(key_is(0, "a") && key_is(1, "m") && key_is(2, "q") && key_is(3, "z"));
    size_t vlen;
    const uint8_t *v = node_value(page, 2, &vlen);
    CHECK(vlen == 7 && memcmp(v, "between", 7) == 0);
}

static void test_search(void)
{
    bool found;
    CHECK(node_search(page, (const uint8_t *)"m", 1, &found) == 1 && found);
    CHECK(node_search(page, (const uint8_t *)"n", 1, &found) == 2 && !found);
    CHECK(node_search(page, (const uint8_t *)"", 0, &found) == 0 && !found);
    CHECK(node_search(page, (const uint8_t *)"zz", 2, &found) == 4 && !found);
    /* A prefix sorts before the longer key. */
    CHECK(key_compare((const uint8_t *)"ab", 2, (const uint8_t *)"abc", 3) < 0);
    CHECK(key_compare((const uint8_t *)"b", 1, (const uint8_t *)"abc", 3) > 0);
}

static void test_fill_delete_and_compact(void)
{
    node_init(page, NODE_LEAF);
    char key[16];
    char val[64];
    memset(val, 'v', sizeof(val) - 1);
    val[sizeof(val) - 1] = '\0';
    int n = 0;
    for (;; n++) {
        snprintf(key, sizeof(key), "k%04d", n);
        uint8_t cell[128];
        size_t size = leaf_cell(cell, (uint8_t *)key, strlen(key), (uint8_t *)val, strlen(val));
        if (!node_insert(page, n, cell, size)) {
            break;
        }
    }
    CHECK(n > 40 && node_free(page) < 80); /* full */
    /* Deleting leaves holes; an insert that needs them compacts the page. */
    size_t before = node_free(page);
    for (int i = 0; i < n; i += 2) {
        node_delete(page, i / 2);
    }
    CHECK(node_free(page) > before + 1000);
    for (int i = 0; i < n / 2; i++) {
        snprintf(key, sizeof(key), "x%04d", i);
        uint8_t cell[128];
        size_t size = leaf_cell(cell, (uint8_t *)key, strlen(key), (uint8_t *)val, strlen(val));
        CHECK(node_insert(page, node_count(page), cell, size));
    }
    /* Every remaining original key is intact after compaction. */
    for (int i = 0; i < n / 2; i++) {
        snprintf(key, sizeof(key), "k%04d", 2 * i + 1);
        CHECK(key_is(i, key));
    }
}

static void test_internal_children(void)
{
    node_init(page, NODE_INTERNAL);
    uint8_t cell[6 + MAX_KEY];
    size_t size = internal_cell(cell, 7, (const uint8_t *)"m", 1);
    CHECK(node_insert(page, 0, cell, size));
    node_set_link(page, 9);
    CHECK(node_child(page, 0) == 7 && node_child(page, 1) == 9);
    node_set_child(page, 0, 11);
    node_set_child(page, 1, 12);
    CHECK(node_child(page, 0) == 11 && node_link(page) == 12);
    size_t len;
    CHECK(cell_child(node_cell(page, 0, &len)) == 11 && len == 7);
}

int main(void)
{
    test_insert_keeps_slots_sorted();
    test_search();
    test_fill_delete_and_compact();
    test_internal_children();
    printf("node tests passed\n");
    return 0;
}
