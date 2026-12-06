/* Unit tests for src/pager.c: the cache and the rollback journal. */
#include "check.h"
#include "pager.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char g_dir[] = "/tmp/btree-pager-XXXXXX";
static char g_path[256];
static char g_journal[300];
static pager_t g_p;

static void fill(uint8_t *page, int value)
{
    memset(page, value, BT_PAGE_SIZE);
}

static bool page_is(pgno_t pgno, int value)
{
    uint8_t page[BT_PAGE_SIZE];
    CHECK(pager_read(&g_p, pgno, page) == 0);
    for (int i = 0; i < BT_PAGE_SIZE; i++) {
        if (page[i] != (uint8_t)value) {
            return false;
        }
    }
    return true;
}

static void test_commit_and_reopen(void)
{
    uint8_t page[BT_PAGE_SIZE];
    fill(page, 0);
    CHECK(pager_open(&g_p, g_path) == 0 && g_p.page_count == 0);
    CHECK(pager_write(&g_p, 0, page) == -1); /* writes need a transaction */
    CHECK(pager_begin(&g_p) == 0);
    for (int i = 0; i < 3; i++) {
        CHECK(pager_allocate(&g_p) == (pgno_t)i);
        fill(page, 'a' + i);
        CHECK(pager_write(&g_p, (pgno_t)i, page) == 0);
    }
    CHECK(pager_commit(&g_p) == 0);
    CHECK(access(g_journal, F_OK) != 0); /* commit deletes the journal */
    pager_close(&g_p);

    CHECK(pager_open(&g_p, g_path) == 0 && g_p.page_count == 3);
    CHECK(page_is(0, 'a') && page_is(1, 'b') && page_is(2, 'c'));
    pager_close(&g_p);
}

static void test_rollback_restores_and_truncates(void)
{
    uint8_t page[BT_PAGE_SIZE];
    CHECK(pager_open(&g_p, g_path) == 0);
    CHECK(pager_begin(&g_p) == 0);
    fill(page, 'X');
    CHECK(pager_write(&g_p, 1, page) == 0);
    CHECK(pager_allocate(&g_p) == 3);
    CHECK(pager_write(&g_p, 3, page) == 0);
    CHECK(page_is(1, 'X')); /* visible inside the transaction */
    CHECK(pager_rollback(&g_p) == 0);
    CHECK(g_p.page_count == 3 && page_is(1, 'b'));
    pager_close(&g_p);
}

static void test_spilled_pages_are_rolled_back(void)
{
    /* Change more pages than the cache holds, so some changed pages are
     * written to the file before commit; rollback must restore them from
     * the journal. */
    uint8_t page[BT_PAGE_SIZE];
    CHECK(pager_open(&g_p, g_path) == 0);
    CHECK(pager_begin(&g_p) == 0);
    for (int i = 0; i < 3 * CACHE_PAGES; i++) {
        CHECK(pager_allocate(&g_p) != PGNO_INVALID);
    }
    CHECK(pager_commit(&g_p) == 0);
    int pages = (int)g_p.page_count;

    CHECK(pager_begin(&g_p) == 0);
    fill(page, 'Z');
    for (int i = 0; i < pages; i++) {
        CHECK(pager_write(&g_p, (pgno_t)i, page) == 0);
    }
    CHECK(g_p.stats.writes > 0);         /* some were spilled */
    CHECK(access(g_journal, F_OK) == 0); /* protected by the journal */
    CHECK(pager_rollback(&g_p) == 0);
    CHECK(page_is(0, 'a') && page_is(2, 'c') && page_is((pgno_t)(pages - 1), 0));
    pager_close(&g_p);
}

static void test_recovery_after_a_crash(void)
{
    /* Simulate a crash in the middle of a commit: the journal exists and the
     * file holds some changed pages. Opening must put the originals back. */
    uint8_t page[BT_PAGE_SIZE];
    CHECK(pager_open(&g_p, g_path) == 0);
    pgno_t pages = g_p.page_count;
    CHECK(pager_begin(&g_p) == 0);
    fill(page, 'C');
    for (pgno_t i = 0; i < pages; i++) {
        CHECK(pager_write(&g_p, i, page) == 0);
    }
    CHECK(pager_allocate(&g_p) == pages);
    /* Write the changed pages but stop before deleting the journal: copy
     * the commit's first steps by hand. */
    for (int i = 0; i < CACHE_PAGES; i++) {
        frame_t *f = &g_p.frames[i];
        if (f->used && f->dirty) {
            CHECK(pwrite(g_p.fd, f->data, BT_PAGE_SIZE, (off_t)f->pgno * BT_PAGE_SIZE) ==
                  BT_PAGE_SIZE);
        }
    }
    CHECK(fsync(g_p.jfd) == 0);
    /* "Crash": abandon the pager without rollback or commit. */
    close(g_p.fd);
    close(g_p.jfd);
    free(g_p.frames);
    free(g_p.saved);

    CHECK(pager_open(&g_p, g_path) == 0);
    CHECK(g_p.stats.recoveries == 1);
    CHECK(access(g_journal, F_OK) != 0);
    CHECK(g_p.page_count == pages); /* the added page is gone */
    CHECK(page_is(0, 'a') && page_is(1, 'b') && page_is(2, 'c'));
    pager_close(&g_p);
}

static void test_cache_hits(void)
{
    CHECK(pager_open(&g_p, g_path) == 0);
    uint8_t page[BT_PAGE_SIZE];
    for (int i = 0; i < 10; i++) {
        CHECK(pager_read(&g_p, 1, page) == 0);
    }
    CHECK(g_p.stats.reads == 1 && g_p.stats.hits == 9);
    pager_close(&g_p);
}

int main(void)
{
    CHECK(mkdtemp(g_dir) != NULL);
    snprintf(g_path, sizeof(g_path), "%s/test.db", g_dir);
    snprintf(g_journal, sizeof(g_journal), "%s-journal", g_path);
    test_commit_and_reopen();
    test_rollback_restores_and_truncates();
    test_spilled_pages_are_rolled_back();
    test_recovery_after_a_crash();
    test_cache_hits();
    unlink(g_path);
    unlink(g_journal);
    CHECK(rmdir(g_dir) == 0);
    printf("pager tests passed\n");
    return 0;
}
