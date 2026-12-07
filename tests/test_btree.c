/* Unit tests for src/btree.c, against a simple reference model. */
#include "btree.h"
#include "check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define KEYSPACE 5000

static char g_dir[] = "/tmp/btree-test-XXXXXX";
static char g_path[256];
static btree_t g_bt;

/* The model: for key number k, whether it is present and its version. */
static int g_version[KEYSPACE];

static size_t key_of(int k, char *out)
{
    return (size_t)sprintf(out, "key%06d", k);
}

/* Values vary in length (up to MAX_VALUE) so pages split at many points. */
static size_t value_of(int k, int version, char *out)
{
    size_t len = (size_t)((k * 7 + version * 13) % 200) + 1;
    if (k % 97 == 0) {
        len = MAX_VALUE; /* some values as large as allowed */
    }
    for (size_t i = 0; i < len; i++) {
        out[i] = (char)('a' + (k + version + (int)i) % 26);
    }
    return len;
}

static void check_tree(void)
{
    char err[256];
    if (bt_check(&g_bt, err, sizeof(err)) != BT_OK) {
        fprintf(stderr, "bt_check: %s\n", err);
        CHECK(false);
    }
}

static void check_model(void)
{
    char key[32];
    char want[MAX_VALUE];
    uint8_t got[MAX_VALUE];
    uint64_t present = 0;
    for (int k = 0; k < KEYSPACE; k++) {
        size_t klen = key_of(k, key);
        size_t vlen;
        int rc = bt_get(&g_bt, (uint8_t *)key, klen, got, &vlen);
        if (g_version[k] == 0) {
            CHECK(rc == BT_NOT_FOUND);
        } else {
            present++;
            size_t wlen = value_of(k, g_version[k], want);
            CHECK(rc == BT_OK && vlen == wlen && memcmp(got, want, wlen) == 0);
        }
    }
    CHECK(g_bt.keys == present);
    check_tree();
}

static void put(int k)
{
    char key[32];
    char val[MAX_VALUE];
    g_version[k]++;
    size_t klen = key_of(k, key);
    size_t vlen = value_of(k, g_version[k], val);
    CHECK(bt_put(&g_bt, (uint8_t *)key, klen, (uint8_t *)val, vlen) == BT_OK);
}

static void del(int k)
{
    char key[32];
    size_t klen = key_of(k, key);
    int rc = bt_delete(&g_bt, (uint8_t *)key, klen);
    CHECK(rc == (g_version[k] ? BT_OK : BT_NOT_FOUND));
    g_version[k] = 0;
}

static void test_sequential_inserts(void)
{
    CHECK(bt_open(&g_bt, g_path) == BT_OK);
    CHECK(bt_begin(&g_bt) == BT_OK); /* one transaction: fast */
    for (int k = 0; k < KEYSPACE; k++) {
        put(k);
    }
    CHECK(bt_commit(&g_bt) == BT_OK);
    bt_stats_t s;
    CHECK(bt_stats(&g_bt, &s) == BT_OK);
    CHECK(s.depth >= 3 && s.leaves > 100 && s.internals > 1);
    check_model();
}

static void test_random_changes(void)
{
    srand(7);
    CHECK(bt_begin(&g_bt) == BT_OK);
    for (int i = 0; i < 30000; i++) {
        int k = rand() % KEYSPACE;
        if (rand() % 3 == 0) {
            del(k);
        } else {
            put(k); /* insert, or replace with a different length */
        }
    }
    CHECK(bt_commit(&g_bt) == BT_OK);
    check_model();
}

static void test_scan_order(void)
{
    static bt_cursor_t cur;
    char key[32];
    size_t klen = key_of(1234, key);
    int expect = 1234;
    int seen = 0;
    for (bt_seek(&cur, &g_bt, (uint8_t *)key, klen); cur.valid && seen < 500; bt_next(&cur)) {
        while (g_version[expect] == 0) {
            expect++;
        }
        char want[32];
        size_t wlen = key_of(expect, want);
        size_t len;
        const uint8_t *got = bt_cursor_key(&cur, &len);
        CHECK(len == wlen && memcmp(got, want, len) == 0);
        expect++;
        seen++;
    }
    CHECK(seen == 500);
}

static void test_persistence(void)
{
    bt_close(&g_bt);
    CHECK(bt_open(&g_bt, g_path) == BT_OK);
    check_model();
}

static void test_rollback(void)
{
    int saved[KEYSPACE];
    memcpy(saved, g_version, sizeof(saved));
    CHECK(bt_begin(&g_bt) == BT_OK);
    for (int k = 0; k < KEYSPACE; k += 2) {
        put(k);
    }
    for (int k = 1; k < KEYSPACE; k += 4) {
        del(k);
    }
    CHECK(bt_rollback(&g_bt) == BT_OK);
    memcpy(g_version, saved, sizeof(saved));
    check_model();
}

static void test_limits(void)
{
    uint8_t big[MAX_VALUE + 1];
    memset(big, 'x', sizeof(big));
    CHECK(bt_put(&g_bt, big, MAX_KEY + 1, big, 1) == BT_TOO_LARGE);
    CHECK(bt_put(&g_bt, big, 1, big, MAX_VALUE + 1) == BT_TOO_LARGE);
    CHECK(bt_put(&g_bt, big, 0, big, 1) == BT_TOO_LARGE);
    CHECK(bt_put(&g_bt, big, MAX_KEY, big, MAX_VALUE) == BT_OK);
    uint8_t out[MAX_VALUE];
    size_t vlen;
    CHECK(bt_get(&g_bt, big, MAX_KEY, out, &vlen) == BT_OK && vlen == MAX_VALUE);
    CHECK(bt_delete(&g_bt, big, MAX_KEY) == BT_OK);
    check_model();
}

static void test_not_a_database(void)
{
    char other[300];
    snprintf(other, sizeof(other), "%s/other", g_dir);
    FILE *f = fopen(other, "w");
    CHECK(f != NULL);
    for (int i = 0; i < 2 * BT_PAGE_SIZE; i++) {
        fputc('?', f);
    }
    fclose(f);
    btree_t bt;
    CHECK(bt_open(&bt, other) == BT_ERROR);
    unlink(other);
}

/* Deleting everything shrinks the tree back to one leaf and puts every
 * other page on the free list; inserting again reuses them before the file
 * grows. */
static void test_delete_all_and_reuse(void)
{
    bt_stats_t full;
    CHECK(bt_stats(&g_bt, &full) == BT_OK);
    CHECK(bt_begin(&g_bt) == BT_OK);
    for (int k = 0; k < KEYSPACE; k++) {
        if (g_version[k]) {
            del(k);
        }
        if (k % 500 == 0) {
            check_tree(); /* every invariant, part way through */
        }
    }
    CHECK(bt_commit(&g_bt) == BT_OK);
    check_model();
    bt_stats_t empty;
    CHECK(bt_stats(&g_bt, &empty) == BT_OK);
    CHECK(empty.depth == 1 && empty.leaves == 1 && empty.internals == 0);
    CHECK(empty.pages == full.pages && empty.free == empty.pages - 2); /* header, root */

    CHECK(bt_begin(&g_bt) == BT_OK);
    for (int k = 0; k < KEYSPACE; k++) {
        put(k);
    }
    CHECK(bt_commit(&g_bt) == BT_OK);
    check_model();
    bt_stats_t again;
    CHECK(bt_stats(&g_bt, &again) == BT_OK);
    CHECK(again.pages == full.pages); /* no new pages: all came from the free list */
}

/* Deleting every other key leaves nodes that are about half full; deleting
 * a whole range empties a stretch of leaves in the middle. Both exercise
 * merging and redistribution at every level. */
static void test_delete_patterns(void)
{
    CHECK(bt_begin(&g_bt) == BT_OK);
    for (int k = 0; k < KEYSPACE; k += 2) {
        del(k);
    }
    check_tree();
    for (int k = 1000; k < 4000; k++) {
        if (g_version[k]) {
            del(k);
        }
    }
    CHECK(bt_commit(&g_bt) == BT_OK);
    check_model();
    bt_stats_t s;
    CHECK(bt_stats(&g_bt, &s) == BT_OK);
    CHECK(s.free > 0 && s.fill > 0.25);
    /* Persisted, free list included. */
    bt_close(&g_bt);
    CHECK(bt_open(&g_bt, g_path) == BT_OK);
    check_model();
}

int main(void)
{
    CHECK(mkdtemp(g_dir) != NULL);
    snprintf(g_path, sizeof(g_path), "%s/test.db", g_dir);
    test_sequential_inserts();
    test_random_changes();
    test_scan_order();
    test_persistence();
    test_rollback();
    test_limits();
    test_delete_all_and_reuse();
    test_delete_patterns();
    bt_close(&g_bt);
    test_not_a_database();
    unlink(g_path);
    CHECK(rmdir(g_dir) == 0);
    printf("btree tests passed\n");
    return 0;
}
