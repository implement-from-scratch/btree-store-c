#ifndef PAGER_H
#define PAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The pager: the only code that touches the database file. It reads and
 * writes fixed-size pages, keeps recently used ones in a small cache, and
 * makes changes atomic with a rollback journal.
 *
 * Every change happens inside a transaction. Before a page is first
 * modified, its original contents are appended to FILE-journal. Committing
 * syncs the journal, writes the changed pages, syncs the database, and then
 * deletes the journal; deleting it is the moment the transaction becomes
 * permanent. If the process dies before that, the next pager_open finds the
 * journal and copies the original pages back.
 */

#define BT_PAGE_SIZE 4096
#define CACHE_PAGES 64

typedef uint32_t pgno_t;

typedef struct {
    bool used;
    bool dirty;
    pgno_t pgno;
    uint64_t last_used; /* for least-recently-used eviction */
    uint8_t data[BT_PAGE_SIZE];
} frame_t;

typedef struct {
    size_t reads;      /* pages read from the file */
    size_t writes;     /* pages written to the file */
    size_t hits;       /* page requests served by the cache */
    size_t journaled;  /* original pages saved to the journal */
    size_t recoveries; /* journals rolled back by pager_open */
} pager_stats_t;

typedef struct {
    int fd;
    int jfd; /* the journal, open during a transaction that changed a page */
    char path[2048];
    char jpath[2048 + 16];
    pgno_t page_count; /* pages in the database, including ones not yet written */
    frame_t *frames;   /* CACHE_PAGES of them */
    uint64_t clock;
    bool in_txn;
    pgno_t txn_pages; /* page_count when the transaction began */
    uint8_t *saved;   /* bit per page below txn_pages: already in the journal */
    bool journal_synced;
    long crash_after; /* test hook: exit after this many page writes (0: off) */
    pager_stats_t stats;
} pager_t;

/* Opens or creates path, rolling back a journal left by a crash. Returns 0
 * or -1. */
int pager_open(pager_t *p, const char *path);

/* Rolls back an open transaction, then closes. */
void pager_close(pager_t *p);

/* Copies page pgno into out. Pages past the end read as zeros. */
int pager_read(pager_t *p, pgno_t pgno, uint8_t *out);

/* Replaces page pgno with data. Must be inside a transaction. */
int pager_write(pager_t *p, pgno_t pgno, const uint8_t *data);

#define PGNO_INVALID UINT32_MAX

/* Adds a zero-filled page at the end of the file and returns its number,
 * or PGNO_INVALID if the file cannot grow. Must be inside a transaction. */
pgno_t pager_allocate(pager_t *p);

int pager_begin(pager_t *p);
int pager_commit(pager_t *p);
int pager_rollback(pager_t *p);

#endif /* PAGER_H */
