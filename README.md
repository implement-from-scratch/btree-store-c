# B+Tree Storage Engine in C

A disk-based key-value store built from scratch: a file of 4 KiB pages, a page cache, a B+tree with node splits and linked leaves for range scans, and a rollback journal that makes every change atomic, so a crash at any moment leaves either the old data or the new, never a mix. It is an educational implementation, not meant for production use.

```text
$ ./btree data.db
put apple red
put banana yellow
get banana
yellow
scan a c
apple red
banana yellow
check
ok
```

## Architecture Overview

```text
+------------+     +-------------+     +-------------+     +------------+
| main.c     | --> | btree.c     | --> | node.c      |     | pager.c    |
| commands   |     | search,     |     | one page:   |     | file,      |
| on stdin   |     | split, scan,|     | cells and   |     | cache,     |
|            |     | check       | --> | slots       | --> | journal    |
+------------+     +-------------+     +-------------+     +------------+
```

- **`src/pager.c`**: reads and writes fixed-size pages through a 64-page LRU cache. Inside a transaction, the original of every page is saved to `FILE-journal` before its first change; commit syncs the journal, writes and syncs the pages, then deletes the journal. Opening a file with a journal rolls it back.
- **`src/node.c`**: the slotted-page layout of one node: sorted 2-byte slots pointing to variable-length cells, binary search, insert, delete, compaction.
- **`src/btree.c`**: descent through separators, leaf and internal splits that propagate up to a new root, deletes that merge or redistribute underfull nodes up to the root, a free list of emptied pages, cursors over the linked leaves, statistics, and a checker for every invariant.
- **`src/main.c`**: the `btree` command: `put`, `get`, `del`, `scan`, `count`, `begin`/`commit`/`rollback`, `check`, `stats`.

## Memory Layout

The file is an array of pages; page 0 is the header, every other page a node:

```text
file:   | page 0: header | page 1 | page 2 | ... |
header: "BTSTORE1" | u32 page size | u32 root page | u64 key count
        | u32 first free page | u32 free pages

one node (4096 bytes):
0          12              12 + 2n            content            4096
+----------+---------------+------------------+------------------+
| header   | slot 0..n-1   |   free space     | cells, any order |
+----------+---------------+------------------+------------------+
  u8 type      u16 offsets,    holes from          leaf:     u16 klen | u16 vlen | key | value
  u16 count    sorted by key   deletes count       internal: u32 child | u16 klen | key
  u16 content                  as free
  u32 link  (leaf: next leaf; internal: rightmost child)

the tree:
                      [ g        p ]                 internal: separators and children
                     /       |       \
        [a b c d] --> [g h i l] --> [p q r] --> 0    leaves: keys and values, linked in order
```

A page freed by a delete becomes a node of type `NODE_FREE` whose link is the next free page, so the free list is a chain through the file starting at the header's first free page:

```text
header: first free = 17, free pages = 2
page 17: [ type FREE | link 9 ]  ->  page 9: [ type FREE | link 0 ]
```

In memory, the pager holds 64 frames of `{page number, dirty flag, last use, 4096 bytes}`. The tree code works on copies of pages in its own stack buffers and hands them back to the pager, so no pointer into the cache ever escapes.

## How it Works

1. **Open**: if `FILE-journal` exists, copy its saved pages back and truncate the file; read the header.
2. **Search**: descend from the root, binary-searching each node's slots; record the path.
3. **Insert**: put the cell in its leaf; if it is full, split it by bytes, copy the first right key up as the separator, and repeat up the path; a root split adds a new root. New pages come from the free list first.
4. **Delete**: remove the cell; a node left below a quarter full merges with a sibling (freeing a page and removing a separator, perhaps up to the root) or shares cells with it.
5. **Scan**: seek to the first key, then follow leaf links.
6. **Commit**: sync the journal, write and sync the changed pages, delete the journal and sync its directory.

## Building and Testing

Requires a C11 compiler, `make`, and Python 3 for the integration test.

```bash
make build                     # ./btree
./btree data.db < commands.txt
make test                      # unit tests (node, pager, btree)
make test-one T=btree          # one unit test
make integration-test          # the program against a reference model, with simulated crashes
make check                     # format-check, cppcheck, docs-check, unit and integration tests
make sanitize                  # everything under ASan and UBSan
make valgrind                  # everything under valgrind
make docker-check              # check and sanitize inside the Dockerfile's image
```

`BTREE_CRASH_AFTER_WRITES=N` makes the program exit abruptly after its Nth page write, for crash tests.

Formatting uses clang-format 18.1.8 (`pipx install clang-format==18.1.8`), the version CI pins.

## Documentation

The guide in [docs/](docs/README.md) explains the code chapter by chapter:

1. [Why B-Trees](docs/01_why_b_trees.md)
2. [The Pager](docs/02_the_pager.md)
3. [Slotted Pages](docs/03_slotted_pages.md)
4. [Searching](docs/04_searching.md)
5. [Inserting and Splitting](docs/05_inserting_and_splitting.md)
6. [Deleting](docs/06_deleting.md)
7. [Range Scans](docs/07_range_scans.md)
8. [Transactions and the Journal](docs/08_transactions_and_the_journal.md)
9. [Crash Recovery](docs/09_crash_recovery.md)
10. [Testing](docs/10_testing.md)

## Limitations

Keys up to 255 bytes and values up to 760. Freed pages are reused but the file never shrinks (no vacuum). One process at a time (no file locking). No page checksums.

## License

MIT. See [LICENSE](LICENSE).
