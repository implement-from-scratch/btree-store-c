#include "pager.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * The journal file:
 *
 *   header:  "BTJRNL01" | u32 txn_pages | u32 page size
 *   record:  u32 pgno | BT_PAGE_SIZE bytes (the page before the change) | u32 checksum
 *   record:  ...
 *
 * txn_pages is the database size when the transaction began; rolling back
 * truncates the file to it, which removes every page the transaction added.
 */
#define JOURNAL_MAGIC "BTJRNL01"
#define JOURNAL_HEADER 16
#define RECORD_SIZE (4 + BT_PAGE_SIZE + 4)

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* FNV-1a over a journal record's page number and contents: a record cut
 * short by a crash fails the check, and replay stops there. */
static uint32_t checksum(const uint8_t *bytes, size_t len)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= bytes[i];
        h *= 16777619u;
    }
    return h;
}

static int write_all(int fd, const void *buf, size_t len, off_t offset)
{
    const uint8_t *p = buf;
    while (len > 0) {
        ssize_t n = pwrite(fd, p, len, offset);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        p += n;
        len -= (size_t)n;
        offset += n;
    }
    return 0;
}

/* Reads up to len bytes; anything past the end of the file reads as zeros.
 * Returns the bytes actually read, or -1. */
static ssize_t read_full(int fd, void *buf, size_t len, off_t offset)
{
    uint8_t *p = buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, offset + (off_t)done);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            break;
        }
        done += (size_t)n;
    }
    memset(p + done, 0, len - done);
    return (ssize_t)done;
}

/* A rename or unlink is durable only once its directory is synced. */
static void fsync_dir_of(const char *path)
{
    char copy[2048];
    snprintf(copy, sizeof(copy), "%s", path);
    int dfd = open(dirname(copy), O_RDONLY);
    if (dfd >= 0) {
        fsync(dfd);
        close(dfd);
    }
}

/* ---- writing pages to the database file ---------------------------------- */

static int write_page(pager_t *p, pgno_t pgno, const uint8_t *data)
{
    if (write_all(p->fd, data, BT_PAGE_SIZE, (off_t)pgno * BT_PAGE_SIZE) != 0) {
        return -1;
    }
    p->stats.writes++;
    /* Test hook: die abruptly after N page writes, as a power cut would,
     * to check that the journal brings the file back. */
    if (p->crash_after > 0 && (long)p->stats.writes >= p->crash_after) {
        _exit(99);
    }
    return 0;
}

/* The journal must be on disk before any page it protects is overwritten in
 * the database file; otherwise a crash could leave a changed page with no
 * saved original. */
static int journal_ensure_synced(pager_t *p)
{
    if (!p->in_txn) {
        return 0;
    }
    if (p->jfd < 0) {
        p->jfd = open(p->jpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (p->jfd < 0) {
            return -1;
        }
        uint8_t header[JOURNAL_HEADER];
        memcpy(header, JOURNAL_MAGIC, 8);
        put32(header + 8, p->txn_pages);
        put32(header + 12, BT_PAGE_SIZE);
        if (write_all(p->jfd, header, sizeof(header), 0) != 0) {
            return -1;
        }
        p->journal_synced = false;
        fsync_dir_of(p->jpath); /* the journal's name must survive a crash too */
    }
    if (!p->journal_synced) {
        if (fsync(p->jfd) != 0) {
            return -1;
        }
        p->journal_synced = true;
    }
    return 0;
}

static int journal_append(pager_t *p, pgno_t pgno, const uint8_t *original)
{
    if (p->jfd < 0 && journal_ensure_synced(p) != 0) {
        return -1;
    }
    static uint8_t record[RECORD_SIZE];
    put32(record, pgno);
    memcpy(record + 4, original, BT_PAGE_SIZE);
    put32(record + 4 + BT_PAGE_SIZE, checksum(record, 4 + BT_PAGE_SIZE));
    off_t end = lseek(p->jfd, 0, SEEK_END);
    if (end < 0 || write_all(p->jfd, record, sizeof(record), end) != 0) {
        return -1;
    }
    p->journal_synced = false;
    p->stats.journaled++;
    return 0;
}

/* ---- the cache ----------------------------------------------------------- */

static frame_t *find_frame(pager_t *p, pgno_t pgno)
{
    for (int i = 0; i < CACHE_PAGES; i++) {
        if (p->frames[i].used && p->frames[i].pgno == pgno) {
            return &p->frames[i];
        }
    }
    return NULL;
}

static int flush_frame(pager_t *p, frame_t *f)
{
    if (!f->dirty) {
        return 0;
    }
    if (journal_ensure_synced(p) != 0 || write_page(p, f->pgno, f->data) != 0) {
        return -1;
    }
    f->dirty = false;
    return 0;
}

/* A free frame, or the least recently used one after writing it out if it
 * holds changes. Writing a changed page early (a "spill") is safe because
 * its original is already in the synced journal. */
static frame_t *take_frame(pager_t *p)
{
    frame_t *victim = &p->frames[0];
    for (int i = 0; i < CACHE_PAGES; i++) {
        frame_t *f = &p->frames[i];
        if (!f->used) {
            return f;
        }
        if (f->last_used < victim->last_used) {
            victim = f;
        }
    }
    if (flush_frame(p, victim) != 0) {
        return NULL;
    }
    victim->used = false;
    return victim;
}

static frame_t *load_frame(pager_t *p, pgno_t pgno)
{
    frame_t *f = find_frame(p, pgno);
    if (f) {
        p->stats.hits++;
    } else {
        f = take_frame(p);
        if (f == NULL || read_full(p->fd, f->data, BT_PAGE_SIZE, (off_t)pgno * BT_PAGE_SIZE) < 0) {
            return NULL;
        }
        f->used = true;
        f->dirty = false;
        f->pgno = pgno;
        p->stats.reads++;
    }
    f->last_used = ++p->clock;
    return f;
}

static void drop_cache(pager_t *p)
{
    for (int i = 0; i < CACHE_PAGES; i++) {
        p->frames[i].used = false;
        p->frames[i].dirty = false;
    }
}

/* ---- recovery ------------------------------------------------------------ */

/*
 * Copies every original page in the journal back into the database, cuts
 * the file to its size before the transaction, and deletes the journal. A
 * journal whose header is incomplete was never synced, so no page it would
 * protect was written: it is simply deleted.
 */
static int restore_journal(pager_t *p)
{
    int jfd = open(p->jpath, O_RDONLY);
    if (jfd < 0) {
        return errno == ENOENT ? 0 : -1;
    }
    uint8_t header[JOURNAL_HEADER];
    bool valid = read_full(jfd, header, sizeof(header), 0) == (ssize_t)sizeof(header) &&
                 memcmp(header, JOURNAL_MAGIC, 8) == 0 && get32(header + 12) == BT_PAGE_SIZE;
    int result = 0;
    if (valid) {
        static uint8_t record[RECORD_SIZE];
        off_t offset = JOURNAL_HEADER;
        while (read_full(jfd, record, sizeof(record), offset) == (ssize_t)sizeof(record) &&
               get32(record + 4 + BT_PAGE_SIZE) == checksum(record, 4 + BT_PAGE_SIZE)) {
            if (write_all(p->fd, record + 4, BT_PAGE_SIZE, (off_t)get32(record) * BT_PAGE_SIZE) !=
                0) {
                result = -1;
                break;
            }
            offset += RECORD_SIZE;
        }
        if (result == 0 &&
            (ftruncate(p->fd, (off_t)get32(header + 8) * BT_PAGE_SIZE) != 0 || fsync(p->fd) != 0)) {
            result = -1;
        }
    }
    close(jfd);
    if (result == 0) {
        unlink(p->jpath);
        fsync_dir_of(p->jpath);
    }
    return result;
}

/* ---- public interface ---------------------------------------------------- */

int pager_open(pager_t *p, const char *path)
{
    memset(p, 0, sizeof(*p));
    p->fd = -1;
    p->jfd = -1;
    if (snprintf(p->path, sizeof(p->path), "%s", path) >= (int)sizeof(p->path)) {
        return -1;
    }
    snprintf(p->jpath, sizeof(p->jpath), "%s-journal", path);
    p->frames = calloc(CACHE_PAGES, sizeof(frame_t));
    if (p->frames == NULL) {
        return -1;
    }
    const char *crash = getenv("BTREE_CRASH_AFTER_WRITES");
    p->crash_after = crash ? strtol(crash, NULL, 10) : 0;

    p->fd = open(path, O_RDWR | O_CREAT, 0644);
    if (p->fd < 0) {
        pager_close(p);
        return -1;
    }
    if (access(p->jpath, F_OK) == 0) {
        if (restore_journal(p) != 0) {
            pager_close(p);
            return -1;
        }
        p->stats.recoveries++;
    }
    struct stat st;
    if (fstat(p->fd, &st) != 0) {
        pager_close(p);
        return -1;
    }
    p->page_count = (pgno_t)(st.st_size / BT_PAGE_SIZE);
    return 0;
}

void pager_close(pager_t *p)
{
    if (p->in_txn) {
        pager_rollback(p);
    }
    if (p->fd >= 0) {
        close(p->fd);
    }
    free(p->frames);
    free(p->saved);
    p->frames = NULL;
    p->saved = NULL;
    p->fd = -1;
}

int pager_read(pager_t *p, pgno_t pgno, uint8_t *out)
{
    frame_t *f = load_frame(p, pgno);
    if (f == NULL) {
        return -1;
    }
    memcpy(out, f->data, BT_PAGE_SIZE);
    return 0;
}

int pager_write(pager_t *p, pgno_t pgno, const uint8_t *data)
{
    if (!p->in_txn) {
        return -1;
    }
    /* First change to a page that existed before the transaction: save the
     * original. Pages the transaction added need no saving; rolling back
     * cuts them off the end of the file. */
    if (pgno < p->txn_pages && !(p->saved[pgno / 8] & (1u << (pgno % 8)))) {
        frame_t *f = load_frame(p, pgno);
        if (f == NULL || journal_append(p, pgno, f->data) != 0) {
            return -1;
        }
        p->saved[pgno / 8] |= (uint8_t)(1u << (pgno % 8));
    }
    frame_t *f = load_frame(p, pgno);
    if (f == NULL) {
        return -1;
    }
    memcpy(f->data, data, BT_PAGE_SIZE);
    f->dirty = true;
    return 0;
}

pgno_t pager_allocate(pager_t *p)
{
    if (!p->in_txn || p->page_count == PGNO_INVALID - 1) {
        return PGNO_INVALID;
    }
    frame_t *f = take_frame(p);
    if (f == NULL) {
        return PGNO_INVALID;
    }
    f->used = true;
    f->dirty = true;
    f->pgno = p->page_count++;
    f->last_used = ++p->clock;
    memset(f->data, 0, BT_PAGE_SIZE);
    return f->pgno;
}

int pager_begin(pager_t *p)
{
    if (p->in_txn) {
        return -1;
    }
    p->saved = calloc((size_t)p->page_count / 8 + 1, 1);
    if (p->saved == NULL) {
        return -1;
    }
    p->in_txn = true;
    p->txn_pages = p->page_count;
    p->jfd = -1;
    p->journal_synced = false;
    return 0;
}

static void end_txn(pager_t *p)
{
    free(p->saved);
    p->saved = NULL;
    p->in_txn = false;
}

int pager_commit(pager_t *p)
{
    if (!p->in_txn) {
        return -1;
    }
    /* 1. The journal is on disk (journal_ensure_synced, via flush_frame). */
    /* 2. Every changed page goes to the database file. */
    for (int i = 0; i < CACHE_PAGES; i++) {
        if (flush_frame(p, &p->frames[i]) != 0) {
            return -1;
        }
    }
    /* 3. Those pages are on disk. */
    if (fsync(p->fd) != 0) {
        return -1;
    }
    /* 4. Deleting the journal commits: from now on there is nothing to roll
     *    back to. */
    if (p->jfd >= 0) {
        close(p->jfd);
        p->jfd = -1;
        if (unlink(p->jpath) != 0) {
            return -1;
        }
        fsync_dir_of(p->jpath);
    }
    end_txn(p);
    return 0;
}

int pager_rollback(pager_t *p)
{
    if (!p->in_txn) {
        return -1;
    }
    drop_cache(p); /* changes still in memory simply vanish */
    int result = 0;
    if (p->jfd >= 0) {
        close(p->jfd);
        p->jfd = -1;
        result = restore_journal(p); /* changes already in the file are undone */
    }
    p->page_count = p->txn_pages;
    end_txn(p);
    return result;
}
