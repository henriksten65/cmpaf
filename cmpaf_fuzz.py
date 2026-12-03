#!/usr/bin/env python3
"""
Random-tree test for cmpaf: builds random directory trees and compares
cmpaf's output with a simple reference implementation.

    ./cmpaf_fuzz.py [ --cmpaf ./cmpaf ] [ --trees 200 ] [ --seed 0 ]

The trees have few distinct file contents, sizes around the 8 kB CRC
window, hard links, symbolic links, empty files, and names with spaces,
newlines and leading '-'.  Checked: equal groups, -v, --partitioned-cmp
and --partitioned-cmp -v, all with -0 so any name can be parsed.
Exits with status 0 when cmpaf agrees with the reference on all trees.
"""

import argparse
import os
import random
import shutil
import subprocess
import sys

NAME_PARTS = ["f", "a b", "x", "-d", "sp ace", "new\nline", "q"]


def random_name(rng, i):
    # Unique (via i), with spaces, newlines or a leading '-' now and then
    return rng.choice(NAME_PARTS) + " %d" % i if rng.random() < 0.5 else "%s%d" % (rng.choice(NAME_PARTS), i)


def make_contents(rng):
    out = []
    for _ in range(rng.randint(2, 6)):
        size = rng.choice([0, 1, 2, 7, 100, 8191, 8192, 8193, 9000, 20000])
        data = bytearray(size)
        if size and rng.random() < 0.7:
            data[rng.randrange(size)] = rng.randint(1, 255)
        out.append(bytes(data))
    return out


def make_tree(rng, root):
    shutil.rmtree(root, ignore_errors=True)
    os.makedirs(root)
    contents = make_contents(rng)
    dirs = [root]
    files = []
    for i in range(rng.randint(1, 5)):
        d = os.path.join(rng.choice(dirs), random_name(rng, i))
        os.makedirs(d)
        dirs.append(d)
    for i in range(rng.randint(1, 25)):
        p = os.path.join(rng.choice(dirs), random_name(rng, 100 + i))
        if files and rng.random() < 0.1:
            os.link(rng.choice(files), p)
        elif files and rng.random() < 0.05:
            os.symlink(os.path.abspath(rng.choice(files)), p)
            continue
        else:
            with open(p, "wb") as f:
                f.write(rng.choice(contents))
        files.append(p)
    return dirs


def regular_files(top):
    """{inode: content} of the regular files below 'top' (not following symlinks)"""
    res = {}
    for dp, _, fn in os.walk(top):
        for n in fn:
            p = os.path.join(dp, n)
            if not os.path.islink(p):
                with open(p, "rb") as f:
                    res.setdefault(os.lstat(p).st_ino, f.read())
    return res


class Checker:
    def __init__(self, cmpaf, workdir):
        self.cmpaf = cmpaf
        self.workdir = workdir

    def run(self, args):
        r = subprocess.run([self.cmpaf, "-0"] + args, capture_output=True, cwd=self.workdir)
        if r.returncode != 0 or r.stderr:
            raise AssertionError("cmpaf %r: status %d, stderr %r" % (args, r.returncode, r.stderr))
        out = r.stdout.decode()
        assert out == "" or out.endswith("\0"), ("record not NUL-terminated", out)
        return out.split("\0")[:-1]

    def ino(self, name):
        return os.lstat(os.path.join(self.workdir, name)).st_ino

    def check_plain(self, root, min_size):
        by_content = {}
        for i, c in regular_files(os.path.join(self.workdir, root)).items():
            if len(c) >= min_size:
                by_content.setdefault(c, set()).add(i)
        exp_groups = sorted(sorted(g) for g in by_content.values() if len(g) > 1)
        exp_unique = sorted(next(iter(g)) for g in by_content.values() if len(g) == 1)
        args = ["--min-file-size", str(min_size), "--", root]
        groups = []
        for rec in self.run(args):
            idx, name = rec.split(" ", 1)
            if idx == "0":
                groups.append([])
            assert int(idx) == len(groups[-1]), ("index", rec)
            groups[-1].append(self.ino(name))
        assert sorted(sorted(g) for g in groups) == exp_groups, ("groups", groups, exp_groups)
        got_unique = sorted(self.ino(n) for n in self.run(["-v"] + args))
        assert got_unique == exp_unique, ("-v", got_unique, exp_unique)

    def check_partitioned(self, rng, root, dirs):
        top = [os.path.relpath(d, self.workdir) for d in dirs if os.path.dirname(d) == os.path.join(self.workdir, root)]
        if len(top) < 2:
            return
        rng.shuffle(top)
        k = rng.randint(1, len(top) - 1)
        p0, p1 = top[:k], top[k:]
        f0 = {}
        for d in p0:
            f0.update(regular_files(os.path.join(self.workdir, d)))
        f1 = {}
        for d in p1:
            for i, c in regular_files(os.path.join(self.workdir, d)).items():
                if i not in f0:
                    f1[i] = c
        c0 = {c for c in f0.values() if c}
        exp = sorted(i for i, c in f1.items() if c and c in c0)
        exp_v = sorted(i for i, c in f1.items() if c and c not in c0)
        args = ["--"] + p0 + ["--partitioned-cmp"] + p1
        got = sorted(self.ino(n) for n in self.run(args))
        assert got == exp, ("partitioned", args, got, exp)
        got_v = sorted(self.ino(n) for n in self.run(["-v"] + args))
        assert got_v == exp_v, ("partitioned -v", args, got_v, exp_v)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--cmpaf", default="./cmpaf")
    ap.add_argument("--trees", type=int, default=200)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--workdir", default="tst_fuzz")
    a = ap.parse_args()

    workdir = os.path.abspath(a.workdir)
    checker = Checker(os.path.abspath(a.cmpaf), workdir)
    root = "tree"
    for seed in range(a.seed, a.seed + a.trees):
        rng = random.Random(seed)
        dirs = make_tree(rng, os.path.join(workdir, root))
        try:
            checker.check_plain(root, 1)
            checker.check_plain(root, 0)
            checker.check_partitioned(rng, root, dirs)
        except AssertionError as e:
            print("Tree %d FAILED (rerun with --seed %d --trees 1; tree left in %s):\n  %s"
                  % (seed, seed, os.path.join(workdir, root), e))
            return 1
    shutil.rmtree(workdir, ignore_errors=True)
    print("%d random trees ok." % a.trees)
    return 0


if __name__ == "__main__":
    sys.exit(main())
