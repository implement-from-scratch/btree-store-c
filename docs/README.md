# btree-store-c Documentation

This guide builds a disk-based B+tree storage engine: a file of pages, a page cache, a tree with splits and range scans, and a rollback journal that makes every change atomic. It follows [kv-store-c](https://github.com/implement-from-scratch/kv-store-c), which keeps its data in memory. Read the chapters in order; each one explains one part of the code and names the file it lives in.

## Part 1: Pages

1. [Why B-Trees](./01_why_b_trees.md): disks read pages, wide nodes, and the B+tree variant.
2. [The Pager](./02_the_pager.md): a file of pages and a least-recently-used cache (`src/pager.c`).
3. [Slotted Pages](./03_slotted_pages.md): variable-length cells in a fixed page, binary search, holes and compaction (`src/node.c`).

## Part 2: The Tree

4. [Searching](./04_searching.md): the header page, routing through separators, and the descent (`src/btree.c`).
5. [Inserting and Splitting](./05_inserting_and_splitting.md): leaf splits, internal splits, and growing a new root (`src/btree.c`).
6. [Deleting](./06_deleting.md): merging and redistributing underfull nodes, losing a level, and the free list (`src/btree.c`).
7. [Range Scans](./07_range_scans.md): linked leaves and cursors (`src/btree.c`).

## Part 3: Not Losing Data

8. [Transactions and the Journal](./08_transactions_and_the_journal.md): saving originals, the order of writes, and spills (`src/pager.c`).
9. [Crash Recovery](./09_crash_recovery.md): rolling back on open, torn records, and testing crashes (`src/pager.c`).

## Part 4: Proving It Works

10. [Testing](./10_testing.md): invariant checks, a reference model, and crash tests (`tests/`).
