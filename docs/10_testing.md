# Chapter 10: Testing

A storage engine fails in ways that are invisible until much later: a separator in the wrong place sends one search in a thousand to the wrong leaf, a missed journal record loses data only after a crash. The tests here are built to catch exactly those.

```bash
make test                 # unit tests: node, pager, btree
make test-one T=btree     # one of them
make integration-test     # the btree program against a reference model, with crashes
make sanitize             # all of it under AddressSanitizer and UBSan
make valgrind             # all of it under valgrind
```

## Checking every invariant

`bt_check` walks the entire tree and verifies everything the other code assumes:

```c
        if ((lo && key_compare(key, len, lo, lolen) < 0) ||
            (hi && key_compare(key, len, hi, hilen) >= 0)) {
            FAIL("page %u: key %d is outside its parent's range", (unsigned)pgno, i);
        }
```

- Every page number is inside the file, and every node has a known type.
- Keys within each node are strictly increasing.
- Every key in a subtree lies within the range its parent's separators allow. This catches a separator placed wrongly by a split, the hardest B-tree bug to see any other way.
- Every leaf is at the same depth.
- Internal nodes have at least one key, and no node below the root is empty (deletes merge them away).
- Every page except the header is reached exactly once, either in the tree or on the free list, and every page on the free list is marked free. A page that a bug forgot to free, or freed while still in use, fails this.
- The number of keys in the leaves matches the count in the header.
- Following the leaf links from the first leaf visits every key exactly once, in order.

The unit tests call it after every phase, and the `check` command runs it from the command line.

## A reference model

`tests/test_btree.c` keeps the expected state in a plain array: for each of 5,000 possible keys, whether it is present and which version of its value it holds. After each phase it reads every key back from the tree and compares:

```c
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
            ...
        }
    }
    CHECK(g_bt.keys == present);
    check_tree();
}
```

The phases: 5,000 sequential inserts (which split the rightmost leaf over and over), 30,000 random inserts, replacements, and deletes with values from 1 to 760 bytes (which split at every position), a scan of 500 keys from the middle, closing and reopening, a rolled-back transaction, the size limits, deleting every key (with a full check every 500 deletes) and inserting them again, deleting every other key and then a whole range, and a file that is not a database. After deleting everything the tree must be a single leaf with every other page on the free list, and after inserting again the file must not have grown.

The value lengths vary on purpose. If every value had the same size, every split would happen at the same cell count, and a bug at a different split point would never show.

## The pager on its own

`tests/test_pager.c` tests commit and reopen, rollback of both changed and added pages, a transaction larger than the cache (so pages spill to the file before commit), recovery from a journal left by a simulated crash, and cache hits.

## The real program, with crashes

`tests/integration.py` drives the `btree` program through a pipe, with a Python dictionary as the reference model:

- 6,000 random operations in explicit transactions plus 300 single-command commits; every `get`, every `(not found)`, a range scan, the count, and `check` must match what the model predicts.
- Reopening must show the same data.
- An explicit `rollback` must leave nothing behind.
- A transaction of 4,000 inserts and 200 deletes is crashed at five measured points with `BTREE_CRASH_AFTER_WRITES` (chapter 9). After each crash, reopening must report recovery and show exactly the data from before the transaction, and `check` must pass. Then the same transaction must commit fully when left alone.
- A single `put` crashed after its first page write must leave no trace.
- Bad commands are rejected with an error and do not change anything.

All of it also runs under ASan, UBSan, and valgrind, which checks the C code's memory use while the tree is being split and recovered.

## What the tests cannot see

The crash tests stop the process; they do not cut power, so they rely on `fsync` doing what it promises. They also run one process at a time: the engine has no locking, and two programs opening the same file at once would corrupt it. SQLite solves that with file locks on the database and journal; adding `fcntl` locks to `pager_open` is a good next exercise.
