# Tests

- `test_*.c`: unit tests, each a standalone program linked against everything
  in `src/` except `main.c`. They use `CHECK` from `check.h`.
  - `test_node.c`: slot order, binary search, filling a page, holes and
    compaction, internal children.
  - `test_pager.c`: commit and reopen, rollback, spilled pages, recovery from a
    simulated crash, cache hits.
  - `test_btree.c`: the tree against a reference model: sequential and random
    changes, scans, reopening, rollback, size limits; `bt_check` after each.
- `integration.sh` and `integration.py`: drive the real `btree` program with a
  Python dictionary as the reference model, including crashes at measured
  points during a large commit (`BTREE_CRASH_AFTER_WRITES`). The shell script
  takes the program path and, optionally, a command to run it under (for
  example valgrind, which `make valgrind` passes).

```bash
make test                 # all unit tests
make test-one T=pager     # only tests/test_pager.c
make integration-test     # tests/integration.sh
```
