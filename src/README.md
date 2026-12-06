# Source Code

`main.c` holds `main`; every other file here is linked into the unit tests as well.

| File | What it does |
| :--- | :--- |
| `pager.c` | pages in a file, a 64-page LRU cache, transactions, the rollback journal, recovery |
| `node.c` | the slotted-page layout of one B+tree node |
| `btree.c` | search, insert with splits, delete, cursors, statistics, invariant checks |
| `main.c` | the `btree` command, reading commands from standard input |
