# Chapter 01: Why B-Trees

[kv-store-c](https://github.com/implement-from-scratch/kv-store-c) keeps every key in memory and writes a log to disk. That works until the data no longer fits in memory. A store whose data lives on disk needs a structure designed for the way disks work, and for fifty years that structure has been the **B-tree**: SQLite, PostgreSQL, MySQL's InnoDB, and most file systems use one.

This guide builds a B+tree storage engine in about 1,800 lines of C, comments included: a file of pages, a page cache, a tree with splits and range scans, and a rollback journal that survives crashes.

```bash
make build
./btree data.db
put apple red
put banana yellow
put cherry dark red
get banana
scan a c
check
```

## Disks read pages

Memory can read any byte about as fast as any other. A disk, or an SSD, reads and writes in blocks: 4 KiB is typical, and reading one byte costs as much as reading the whole block. Worse, each read that has to go to the device costs tens of microseconds on an SSD and milliseconds on a spinning disk, thousands of times slower than memory.

So a disk-based structure should do two things:

- **Touch as few pages as possible** per lookup.
- **Use the whole page** each time it reads one.

A binary search tree does neither. Each node holds one key, so a lookup in a million keys follows about 20 pointers, each potentially a separate disk read, and each read brings in 4 KiB to use a few bytes.

## Wide nodes

A B-tree node is a whole page, and holds as many keys as fit: dozens to hundreds. Each internal node routes a search to one of that many children:

```text
                         [ g        p ]                      <- root: one page
                        /      |       \
           [ b  d ]       [ i  l  n ]      [ r  t  w ]       <- internal pages
           /  |  \         ...               ...
  [a] [b c] [d e f]                                          <- leaves: the data
```

With 100 keys per node, three levels hold a million keys and four hold a hundred million. A lookup reads three or four pages, and the top levels are almost always in the cache, so in practice it costs one or two disk reads.

## B+tree: values only in the leaves

This engine is a **B+tree**, the variant almost every database uses:

- **All values live in leaves.** Internal nodes hold only keys, used as signposts, so more of them fit per page and the tree stays shallower.
- **Leaves are linked** left to right. A range scan finds its first key with one descent, then walks along the leaves without going back up.

## How the code is laid out

```text
+------------+     +-------------+     +-------------+     +------------+
| main.c     | --> | btree.c     | --> | node.c      |     | pager.c    |
| commands   |     | search,     |     | one page:   |     | file,      |
| on stdin   |     | split, scan,|     | cells and   |     | cache,     |
|            |     | check       | --> | slots       | --> | journal    |
+------------+     +-------------+     +-------------+     +------------+
```

| File | Responsibility | Chapter |
| :--- | :--- | :--- |
| `src/pager.c` | reading and writing pages, the cache | 2 |
| `src/node.c` | the layout of one node inside a page | 3 |
| `src/btree.c` | searching, inserting, splitting, deleting, scanning | 4 to 7 |
| `src/pager.c` | transactions and the rollback journal | 8, 9 |
| `src/main.c` | the `btree` command | 10 |

## The commands

`./btree FILE` reads commands, one per line, from standard input:

| Command | Effect |
| :--- | :--- |
| `put KEY VALUE` | store VALUE (the rest of the line) under KEY |
| `get KEY` | print the value, or `(not found)` |
| `del KEY` | remove KEY |
| `scan [FROM [TO]]` | print keys in `[FROM, TO)` with their values, in order |
| `count` | print the number of keys |
| `begin`, `commit`, `rollback` | group changes into one transaction |
| `check` | verify every invariant of the tree |
| `stats` | depth, page counts, cache and journal figures |

Keys are 1 to 255 bytes and values up to 760. The limits keep at least four cells in every node, which chapter 5 relies on.
