"""Integration tests for the btree program.

A dictionary is the reference model. Each test feeds commands to the real
program, computes the output the model predicts, and compares.

Usage: python3 tests/integration.py ./btree [wrapper...]
"""
import os
import random
import shutil
import subprocess
import sys
import tempfile

APP = sys.argv[1]
WRAPPER = sys.argv[2:]
failures = []
work = tempfile.mkdtemp(prefix="btree-it-")
DB = os.path.join(work, "data.db")


def check(name, ok, detail=""):
    print(("ok:   " if ok else "FAIL: ") + name + ("" if ok else f"  ({detail})"))
    if not ok:
        failures.append(name)


def run(commands, env=None, db=DB):
    full_env = dict(os.environ)
    if env:
        full_env.update(env)
    p = subprocess.run(WRAPPER + [APP, db], input="\n".join(commands) + "\n",
                       capture_output=True, text=True, env=full_env, timeout=600)
    return p.returncode, p.stdout, p.stderr


def scan_lines(model, lo=None, hi=None):
    return [f"{k} {model[k]}" for k in sorted(model)
            if (lo is None or k >= lo) and (hi is None or k < hi)]


def value(rng):
    return "".join(rng.choice("abcdefghij ") for _ in range(rng.randint(0, 120))).strip() or "v"


model = {}

# 1. Random puts, replacements, deletes, gets, and scans, mostly inside
#    explicit transactions, with a few hundred single-command commits.
rng = random.Random(42)
commands, expected = [], []
keys = [f"k{rng.randint(0, 2000):05d}" for _ in range(3000)]
for block in range(6):
    commands.append("begin")
    for _ in range(1000):
        k = rng.choice(keys)
        r = rng.random()
        if r < 0.55:
            v = value(rng)
            commands.append(f"put {k} {v}")
            model[k] = v
        elif r < 0.75:
            commands.append(f"del {k}")
            if k in model:
                del model[k]
            else:
                expected.append("(not found)")
        else:
            commands.append(f"get {k}")
            expected.append(model.get(k, "(not found)"))
    commands.append("commit")
for _ in range(300):
    k = rng.choice(keys)
    v = value(rng)
    commands.append(f"put {k} {v}")
    model[k] = v
commands += ["scan k00500 k00700", "count", "check"]
expected += scan_lines(model, "k00500", "k00700") + [str(len(model)), "ok"]
rc, out, err = run(commands)
check("random operations match the model", rc == 0 and out.splitlines() == expected,
      f"rc={rc} err={err[:200]}")

# 2. Everything is still there after the program exits.
rc, out, _ = run(["count", "scan", "check"])
check("data survives a restart",
      rc == 0 and out.splitlines() == [str(len(model))] + scan_lines(model) + ["ok"])

# 3. Explicit rollback leaves nothing behind.
rc, out, _ = run(["begin", "put zzz new", "del " + sorted(model)[0], "rollback", "count", "get zzz"])
check("rollback discards the transaction", rc == 0 and out.splitlines() == [str(len(model)), "(not found)"])

# 4. Crashes in the middle of a large commit, at several points. The
#    transaction changes far more pages than the cache holds, so changed
#    pages also reach the file before commit (spills).
big_txn = ["begin"] + [f"put new{i:05d} {'x' * 150}" for i in range(4000)] + \
          [f"del {k}" for k in sorted(model)[:200]] + ["commit"]
before = scan_lines(model)
# Measure how many page writes the whole transaction makes, on a copy, so
# the crash points below fall at the start, in the middle, and at the very
# end of it.
scratch = os.path.join(work, "scratch.db")
shutil.copy(DB, scratch)
_, out, _ = run(big_txn + ["stats"], db=scratch)
writes = next((int(line.split()[-1]) for line in out.splitlines() if line.startswith("page writes ")), 0)
os.remove(scratch)
check(f"the large transaction writes many pages ({writes})", writes > 100)
for n in sorted({1, 3, writes // 4, writes // 2, writes - 1}):
    rc, _, _ = run(big_txn, env={"BTREE_CRASH_AFTER_WRITES": str(n)})
    crashed = rc == 99
    rc2, out, err = run(["count", "check", "scan"])
    lines = out.splitlines()
    check(f"crash after {n} page writes is rolled back",
          crashed and rc2 == 0 and "recovered" in err and lines[0] == str(len(model)) and
          lines[1] == "ok" and lines[2:] == before,
          f"crashed={crashed} rc2={rc2} err={err.strip()[:120]} first={lines[:2]}")

# The same transaction, allowed to finish, is fully applied.
rc, _, _ = run(big_txn)
for i in range(4000):
    model[f"new{i:05d}"] = "x" * 150
for k in before[:200]:
    del model[k.split(" ", 1)[0]]
rc2, out, _ = run(["count", "check"])
check("the same transaction commits when not interrupted",
      rc == 0 and out.splitlines() == [str(len(model)), "ok"])

# A crash during a single put leaves the key out.
rc, _, _ = run(["put lonely value"], env={"BTREE_CRASH_AFTER_WRITES": "1"})
rc2, out, _ = run(["get lonely", "check"])
check("a crash during a single put leaves no trace",
      rc == 99 and out.splitlines() == ["(not found)", "ok"])

# 5. Errors are reported and do not damage anything.
rc, out, _ = run(["put " + "k" * 300 + " v", "frobnicate", "get", "check"])
lines = out.splitlines()
check("bad commands are rejected",
      rc == 1 and lines[0].startswith("error: keys hold") and
      lines[1] == "error: unknown command 'frobnicate'" and lines[-1] == "ok")

rc, out, _ = run(["stats"])
stats = dict(line.split(" ", 1) for line in out.splitlines() if " " in line)
check("stats report a multi-level tree", rc == 0 and int(stats.get("depth", "0")) >= 2,
      out[:200])

# 6. Deleting shrinks the tree and frees pages; inserting reuses them.
fresh = os.path.join(work, "fresh.db")
fill = ["begin"] + [f"put d{i:05d} {'v' * 100}" for i in range(3000)] + ["commit"]
empty = ["begin"] + [f"del d{i:05d}" for i in range(3000)] + ["commit"]


def stats_of(out):
    return dict(line.rsplit(" ", 1) for line in out.splitlines() if " " in line)


_, out1, _ = run(fill + ["stats"], db=fresh)
_, out2, _ = run(empty + ["stats", "check"], db=fresh)
_, out3, _ = run(fill + ["stats", "check"], db=fresh)
s1, s2, s3 = stats_of(out1), stats_of(out2), stats_of(out3)
check("deleting every key leaves one leaf and frees the other pages",
      s2.get("depth") == "1" and s2.get("leaves") == "1" and
      int(s2.get("free", "0")) == int(s2.get("pages", "0")) - 2 and out2.rstrip().endswith("ok"),
      out2[:300])
check("inserting again reuses the freed pages", s3.get("pages") == s1.get("pages") and
      s3.get("free") == "0" and out3.rstrip().endswith("ok"), out1[:200] + out3[:300])
for title, out in (("3000 keys", out1), ("all deleted", out2), ("3000 again", out3)):
    print(f"---- stats, {title} ----")
    print("\n".join(line for line in out.splitlines()[:7]))
print("---- end of samples ----")

with open(os.path.join(work, "junk"), "w") as f:
    f.write("?" * 9000)
p = subprocess.run(WRAPPER + [APP, os.path.join(work, "junk")], input="count\n",
                   capture_output=True, text=True)
check("a file that is not a database is refused", p.returncode == 3)

shutil.rmtree(work)
if failures:
    print(f"{len(failures)} integration test(s) failed.")
    sys.exit(1)
print("All integration tests passed.")
