# Chapter 02: The Pager

The tree never touches the file directly. It asks the **pager** for page number *n*, changes the bytes, and hands them back. The pager decides when to actually read and write the file, and (chapter 8) how to make changes atomic.

```c
int pager_read(pager_t *p, pgno_t pgno, uint8_t *out);
...
int pager_write(pager_t *p, pgno_t pgno, const uint8_t *data);
...
pgno_t pager_allocate(pager_t *p);
```

## A file of pages

The database file is an array of 4096-byte pages. Page *n* starts at byte `n * 4096`:

```text
file:  | page 0 (header) | page 1 | page 2 | page 3 | ...
byte:  0                 4096     8192     12288
```

Page 0 is the file header (chapter 4); every other page is a tree node. The page size matches the size the operating system and most storage devices use, so reading a page is one device operation. Reads use `pread`, which takes the offset directly and does not move a shared file position.

```c
static ssize_t read_full(int fd, void *buf, size_t len, off_t offset)
{
    uint8_t *p = buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, offset + (off_t)done);
        ...
    }
    memset(p + done, 0, len - done);
    return (ssize_t)done;
}
```

A page past the end of the file reads as zeros, so a new page needs no special case.

## Copies, not pointers

`pager_read` copies the page into the caller's buffer, and `pager_write` copies it back. The alternative, handing out pointers into the cache, is faster, but then the cache cannot evict a page while anyone holds a pointer to it, and every caller must "pin" and "unpin" pages correctly. One forgotten unpin leaks a cache slot; one early unpin leaves a pointer into a page that has been replaced. Copying 4 KiB costs about as much as a cache miss in the CPU, far less than one disk read, and it removes that whole class of bugs. SQLite and PostgreSQL use pinned pointers; a teaching engine can afford the copy.

## The cache

```c
typedef struct {
    bool used;
    bool dirty;
    pgno_t pgno;
    uint64_t last_used; /* for least-recently-used eviction */
    uint8_t data[BT_PAGE_SIZE];
} frame_t;
```

The pager keeps the 64 most recently used pages in **frames**. A read first looks for the page in a frame:

```c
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
```

A write changes the frame and marks it **dirty**; nothing goes to the file yet. When every frame is in use, `take_frame` evicts the one used least recently, writing it to the file first if it is dirty:

```c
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
    ...
}
```

The root and the upper levels of the tree are used by every lookup, so least-recently-used eviction keeps them in the cache, and a lookup typically reads only the leaf from the file. The `cache hits` and `page reads` lines of `stats` show how often a request was served from memory versus the file. The search for the least recently used frame is a linear scan of 64 entries, which is cheap next to a disk read; a larger cache would keep the frames in a linked list ordered by use.

## Growing the file

```c
pgno_t pager_allocate(pager_t *p)
{
    if (!p->in_txn || p->page_count == PGNO_INVALID - 1) {
        return PGNO_INVALID;
    }
    frame_t *f = take_frame(p);
    ...
    f->pgno = p->page_count++;
    f->last_used = ++p->clock;
    memset(f->data, 0, BT_PAGE_SIZE);
    return f->pgno;
}
```

A new page is a zeroed, dirty frame numbered one past the end. The file grows when the frame is eventually written. The pager itself never frees a page. Reusing pages that deletes have emptied is the tree's job: it keeps them on a free list (chapter 6) and calls `pager_allocate` only when that list is empty.
