#!/usr/bin/env python3
"""
Random-tree test for cmpaf: builds random directory trees and compares
cmpaf's output with a simple reference implementation.

    ./cmpaf_fuzz.py [ --cmpaf ./cmpaf ] [ --trees 200 ] [ --seed 0 ] [ --workdir dir ]

The trees are built in --workdir, by default a new temporary directory
(under $TMPDIR or /tmp), which is removed when all trees pass.

The trees have few distinct file contents, sizes around the 8 kB CRC
window, hard links, symbolic links, empty files, and names with spaces,
newlines and leading '-'.  Checked: equal groups, -v, --partitioned-cmp
and --partitioned-cmp -v, all with -0 so any name can be parsed, with
random --max-depth, --min-file-size, --max-file-size and --file-match,
and with overlapping arguments (a directory and one below it, in any
order, in the same or in different partitions).
Exits with status 0 when cmpaf agrees with the reference on all trees.
"""

import argparse
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile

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


class Filter:
    """Random --max-depth, --min-file-size, --max-file-size and --file-match"""

    PATTERNS = ["^f", " ", "[0-9]$", "^-", "a|x", "\n"]

    def __init__(self, rng):
        self.max_depth = rng.choice([None, None, 1, 2, 3])
        self.min_size = rng.choice([0, 1, 1, 2, 8192])
        self.max_size = rng.choice([None, None, 100, 8192, 9000])
        self.pattern = rng.choice([None, None] + self.PATTERNS)

    @classmethod
    def defaults(cls):
        """cmpaf's defaults: only --min-file-size 1"""
        flt = cls(random.Random(0))
        flt.max_depth, flt.min_size, flt.max_size, flt.pattern = None, 1, None, None
        return flt

    def args(self):
        a = ["--min-file-size", str(self.min_size)]
        if self.max_depth is not None:
            a += ["--max-depth", str(self.max_depth)]
        if self.max_size is not None:
            a += ["--max-file-size", str(self.max_size)]
        if self.pattern is not None:
            a += ["--file-match", self.pattern]
        return a

    def wants(self, name, depth, size):
        if self.max_depth is not None and depth > self.max_depth:
            return False
        if size < self.min_size or (self.max_size is not None and size > self.max_size):
            return False
        return self.pattern is None or re.search(self.pattern, name) is not None


def regular_files(top, flt):
    """
    {inode: content} of the regular files below 'top' (not following
    symlinks) that cmpaf collects: an inode is collected if any of its
    names passes the filter (depth counted from 'top')
    """
    res = {}
    for dp, _, fn in os.walk(top):
        depth = 1 if dp == top else len(os.path.relpath(dp, top).split(os.sep)) + 1
        for n in fn:
            p = os.path.join(dp, n)
            if not os.path.islink(p):
                st = os.lstat(p)
                if flt.wants(n, depth, st.st_size):
                    with open(p, "rb") as f:
                        res.setdefault(st.st_ino, f.read())
    return res


def collected(workdir, tops, flt):
    """
    {inode: content} that cmpaf collects for the directory arguments
    'tops': the union over the arguments, the depth counted from each one
    """
    res = {}
    for t in tops:
        for i, c in regular_files(os.path.join(workdir, t), flt).items():
            res.setdefault(i, c)
    return res


def overlapping(rng, tops, dirs, workdir):
    """'tops', sometimes with a directory at or below one of them added"""
    if rng.random() < 0.5:
        return tops
    tops = list(tops)
    tops.insert(rng.randint(0, len(tops)), os.path.relpath(rng.choice(dirs), workdir))
    return tops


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

    def check_plain(self, tops, flt):
        by_content = {}
        for i, c in collected(self.workdir, tops, flt).items():
            by_content.setdefault(c, set()).add(i)
        exp_groups = sorted(sorted(g) for g in by_content.values() if len(g) > 1)
        exp_unique = sorted(next(iter(g)) for g in by_content.values() if len(g) == 1)
        args = flt.args() + ["--"] + tops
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

    def check_partitioned(self, rng, root, dirs, flt):
        top = [os.path.relpath(d, self.workdir) for d in dirs if os.path.dirname(d) == os.path.join(self.workdir, root)]
        if len(top) < 2:
            return
        rng.shuffle(top)
        k = rng.randint(1, len(top) - 1)
        # Sometimes overlapping: also a directory at or below one of the
        # others, possibly in the other partition.  Files collected in
        # partition 0 stay there (all of it is collected first)
        p0 = overlapping(rng, top[:k], dirs, self.workdir)
        p1 = overlapping(rng, top[k:], dirs, self.workdir)
        f0 = collected(self.workdir, p0, flt)
        f1 = {i: c for i, c in collected(self.workdir, p1, flt).items() if i not in f0}
        c0 = set(f0.values())
        exp = sorted(i for i, c in f1.items() if c in c0)
        exp_v = sorted(i for i, c in f1.items() if c not in c0)
        args = flt.args() + ["--"] + p0 + ["--partitioned-cmp"] + p1
        got = sorted(self.ino(n) for n in self.run(args))
        assert got == exp, ("partitioned", args, got, exp)
        got_v = sorted(self.ino(n) for n in self.run(["-v"] + args))
        assert got_v == exp_v, ("partitioned -v", args, got_v, exp_v)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--cmpaf", default="./cmpaf")
    ap.add_argument("--trees", type=int, default=200)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--workdir", default=None)
    a = ap.parse_args()

    workdir = os.path.abspath(a.workdir) if a.workdir else tempfile.mkdtemp(prefix="cmpaf_fuzz.")
    checker = Checker(os.path.abspath(a.cmpaf), workdir)
    root = "tree"
    for seed in range(a.seed, a.seed + a.trees):
        rng = random.Random(seed)
        dirs = make_tree(rng, os.path.join(workdir, root))
        try:
            checker.check_plain([root], Filter.defaults())
            for _ in range(3):
                flt = Filter(rng)
                checker.check_plain(overlapping(rng, [root], dirs, workdir), flt)
                checker.check_partitioned(rng, root, dirs, flt)
        except AssertionError as e:
            print("Tree %d FAILED (rerun with --seed %d --trees 1; tree left in %s):\n  %s"
                  % (seed, seed, os.path.join(workdir, root), e))
            return 1
    shutil.rmtree(workdir, ignore_errors=True)
    print("%d random trees ok." % a.trees)
    return 0


if __name__ == "__main__":
    sys.exit(main())
