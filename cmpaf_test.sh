#!/bin/sh
#
# Tests for cmpaf:
#
#     ./cmpaf_test.sh                      # tests ./cmpaf
#     CMPAF=/path/to/cmpaf ./cmpaf_test.sh
#
# Test data (tst/, tst2/, results/, helper programs) is created in a new
# temporary directory under $TMPDIR or /tmp, never in the source tree
# (which may be a synchronised folder, e.g. Dropbox).  It is removed at
# the end, unless a test failed.  Exits with status 0 when all tests
# pass.  A few tests need a C compiler (for LD_PRELOAD helpers, on Linux)
# or a non-root user; they are skipped otherwise.

CMPAF=${CMPAF:-./cmpaf}
# Absolute, as the tests run cmpaf in other directories
case $CMPAF in
  /*) ;;
  */*) CMPAF=$PWD/$CMPAF ;;
esac
CC=${CC:-cc}

# The source directory (cmpaf.c, expected results), and the directory
# the tests run in
SRC=$(cd "$(dirname "$0")" && pwd)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/cmpaf_test.XXXXXX") || exit 1
cleanup () {
  chmod -R u+rwx "$WORK" 2>/dev/null
  if [ "${failed:-0}" -eq 0 ] ; then
    rm -rf "$WORK"
  else
    echo "Test data left in $WORK"
  fi
}
trap cleanup EXIT
# Also when interrupted or killed (the EXIT trap alone doesn't run then)
trap 'exit 1' HUP INT TERM
cd "$WORK" || exit 1

passed=0
failed=0
skipped=0

# Prefix for running cmpaf, e.g. "env LD_PRELOAD=..."; empty by default
RUN_PREFIX=

# run <cmpaf arguments...>: stdout of cmpaf, stderr discarded
run () {
  $RUN_PREFIX "$CMPAF" "$@" 2>/dev/null
}

# run_err <cmpaf arguments...>: stderr of cmpaf, stdout discarded
run_err () {
  $RUN_PREFIX "$CMPAF" "$@" 2>&1 >/dev/null
}

# status <cmpaf arguments...>: exit status of cmpaf
status () {
  $RUN_PREFIX "$CMPAF" "$@" >/dev/null 2>&1
  echo $?
}

# check <name> <expected> <actual>
check () {
  printf "Test %s ... " "$1"
  if [ "$2" = "$3" ] ; then
    echo "ok."
    passed=$((passed + 1))
  else
    echo "FAILED"
    echo "  expected:"
    printf '%s\n' "$2" | sed 's/^/    | /'
    echo "  got:"
    printf '%s\n' "$3" | sed 's/^/    | /'
    failed=$((failed + 1))
  fi
}

skip () {
  echo "Test $1 ... skipped ($2)"
  skipped=$((skipped + 1))
}

# run_test <number> <description> <cmpaf arguments...>
# Compares stdout with $SRC/tst_results/cmpaf_<number>.expected
run_test () {
  nr=$1
  desc=$2
  shift 2
  run "$@" > results/cmpaf_$nr.out
  check "$nr ($desc)" "$(cat "$SRC/tst_results/cmpaf_$nr.expected")" "$(cat results/cmpaf_$nr.out)"
}

# ------------------------------------------------------------------------
# Test data

mkdir -p tst/a tst/b tst/c results

echo "content a1" > tst/a/a_f1
echo "content a2" > tst/a/a_f2
echo "content a3" > tst/a/a_f3

echo "content b1" > tst/b/b_f1
echo "content b2" > tst/b/b_f2

echo "content c1" > tst/c/c_f1
echo "content c2" > tst/c/c_f2

cp tst/a/a_f1 tst/b/
cp tst/a/a_f1 tst/c/
cp tst/a/a_f2 tst/b/

cp tst/b/b_f1 tst/c/

cp tst/c/c_f1 tst/a/

mkdir -p tst2/size tst2/depth/x/y tst2/hl tst2/crc tst2/big tst2/many \
         "tst2/sp ace" tst2/sl tst2/chg tst2/dash/-dir tst2/fm/x \
         tst2/race/sub tst2/elsewhere/deep

# Pairs of equal files of sizes 0, 1, 5 and 10
: > tst2/size/e1
: > tst2/size/e2
printf 'a' > tst2/size/s1a
printf 'a' > tst2/size/s1b
printf '12345' > tst2/size/s5a
printf '12345' > tst2/size/s5b
printf '1234567890' > tst2/size/s10a
printf '1234567890' > tst2/size/s10b

# Equal files at depth 1, 2 and 3
echo same > tst2/depth/f0
echo same > tst2/depth/x/f1
echo same > tst2/depth/x/y/f2

# Two names for the same file
echo hardlink > tst2/hl/1
ln tst2/hl/1 tst2/hl/2

# Same size and same first 8 kB (same CRC), different contents:
# a == c, b differs in the middle, d differs in the last byte
head -c 20000 /dev/zero > tst2/crc/a
cp tst2/crc/a tst2/crc/c
{ head -c 15000 /dev/zero; printf X; head -c 4999 /dev/zero; } > tst2/crc/b
{ head -c 19999 /dev/zero; printf X; } > tst2/crc/d

# Larger than the 1 MiB compare buffer: a == b, c differs in the last byte
head -c 3000000 /dev/zero > tst2/big/a
cp tst2/big/a tst2/big/b
{ head -c 2999999 /dev/zero; printf X; } > tst2/big/c

# 250 equal files (more than the default --max-exec-params)
i=1
while [ $i -le 250 ] ; do
  echo many > tst2/many/$i
  i=$((i + 1))
done

echo space > "tst2/sp ace/f 1"
echo space > "tst2/sp ace/f 2"

# Spaces in directory and file names, for partitions and -v
mkdir -p "tst2/sp part/a 0" "tst2/sp part/b 1" "tst2/dsp"
echo sppart > "tst2/sp part/a 0/f 1"
echo sppart > "tst2/sp part/b 1/f 2"
echo unique > "tst2/sp part/b 1/u nique"
echo dsp > "tst2/dsp/-a b"
echo dsp > "tst2/dsp/c d"

# Prints each argument on a line of its own, in brackets
cat > tst2/showargs <<'SHOWARGS'
#!/bin/sh
for a in "$@" ; do printf '[%s]\n' "$a" ; done
SHOWARGS
chmod +x tst2/showargs
SHOWARGS=$PWD/tst2/showargs

# Kills itself
printf '#!/bin/sh\nkill -TERM $$\n' > tst2/killself
chmod +x tst2/killself

echo symlinked > tst2/sl/target
ln -s target tst2/sl/link


head -c 100000 /dev/zero > tst2/chg/1
head -c 100000 /dev/zero > tst2/chg/2

echo uniq > tst2/lone

# Partition 1 has two copies of a file in partition 0
mkdir -p tst2/px/p0 tst2/px/p1
echo px > tst2/px/p0/a
echo px > tst2/px/p1/b
echo px > tst2/px/p1/c


# A name with a newline
mkdir -p tst2/nl
echo nl > "tst2/nl/a
b"
echo nl > tst2/nl/c

# Names starting with '-'
echo dash > tst2/dash/-n
echo dash > tst2/dash/other
echo dash > tst2/dash/-dir/f

echo fm > tst2/fm/a_f1
echo fm > tst2/fm/x/a_f1
echo fm > tst2/fm/b_f1

# tst2/race/sub is replaced by a symbolic link to ../elsewhere/deep
# while cmpaf runs (see swapdir.c below)
echo race > tst2/race/g
echo race > tst2/race/sub/f
echo race > tst2/elsewhere/deep/h

# ------------------------------------------------------------------------
# Basic output (expected output in tst_results/)

run_test 1 "equal files" tst
run_test 2 "partitioned" tst/a tst/b --partitioned-cmp tst/c
run_test 3 "invert" -v tst
run_test 4 "invert, partitioned" -v tst/a tst/b --partitioned-cmp tst/c

# ------------------------------------------------------------------------
# File selection

check "default skips empty files" \
"0 tst2/size/s1a
1 tst2/size/s1b
0 tst2/size/s5a
1 tst2/size/s5b
0 tst2/size/s10a
1 tst2/size/s10b" "$(run tst2/size)"

check "--min-file-size 0" \
"0 tst2/size/e1
1 tst2/size/e2
0 tst2/size/s1a
1 tst2/size/s1b
0 tst2/size/s5a
1 tst2/size/s5b
0 tst2/size/s10a
1 tst2/size/s10b" "$(run --min-file-size 0 tst2/size)"

check "--min-file-size/--max-file-size" \
"0 tst2/size/s5a
1 tst2/size/s5b" "$(run --min-file-size 2 --max-file-size 9 tst2/size)"

check "--file-match" \
"0 tst2/size/s1a
1 tst2/size/s1b
0 tst2/size/s5a
1 tst2/size/s5b" "$(run --file-match '^s(1|5)[ab]$' tst2/size)"

check "--file-match, last one counts" \
"0 tst2/size/s5a
1 tst2/size/s5b" "$(run --file-match '^s1' --file-match '^s5' tst2/size)"

check "--file-match on file arguments uses the file name only" \
"0 tst2/fm/a_f1
1 tst2/fm/x/a_f1" "$(run --file-match '^a_f1$' tst2/fm/a_f1 tst2/fm/x/a_f1 tst2/fm/b_f1)"

check "-v ignores files excluded by --file-match" \
"tst2/size/s1a
tst2/size/s5a
tst2/size/s10a" "$(run -v --file-match 'a$' tst2/size)"

check "--max-depth 1" "" "$(run --max-depth 1 tst2/depth)"

check "--max-depth 2" \
"0 tst2/depth/f0
1 tst2/depth/x/f1" "$(run --max-depth 2 tst2/depth)"
mkdir -p tst2/depth2/dir/sub
echo depth2 > tst2/depth2/dir/sub/a
echo depth2 > tst2/depth2/dir/sub/b
check "--max-depth: a directory beyond it, given again as an argument" \
"0 tst2/depth2/dir/sub/a
1 tst2/depth2/dir/sub/b" "$(run --max-depth 1 tst2/depth2/dir tst2/depth2/dir/sub)"
mkdir -p tst2/depth3/a/b/c
echo depth3 > tst2/depth3/a/g1
echo depth3 > tst2/depth3/a/b/c/f1
check "--max-depth: a directory given again with more levels left" \
"0 tst2/depth3/a/g1
1 tst2/depth3/a/b/c/f1" "$(run --max-depth 2 tst2/depth3/a tst2/depth3/a/b)"
check "--max-depth: the same in the other order" \
"0 tst2/depth3/a/g1
1 tst2/depth3/a/b/c/f1" "$(run --max-depth 2 tst2/depth3/a/b tst2/depth3/a)"

check "unlimited depth" \
"0 tst2/depth/f0
1 tst2/depth/x/f1
2 tst2/depth/x/y/f2" "$(run tst2/depth)"

check "directory with trailing slash" "$(run tst2/depth)" "$(run tst2/depth/)"

check "files as arguments" \
"0 tst/a/a_f1
1 tst/b/a_f1" "$(run tst/a/a_f1 tst/b/a_f1 tst/a/a_f2)"

check "same directory twice" "$(run tst)" "$(run tst tst)"
check "nested arguments" "$(run tst)" "$(run tst tst/a tst/c/a_f1)"

check "hard links are one file" "" "$(run tst2/hl)"
check "hard links with -v" "1" "$(run -v tst2/hl | wc -l | tr -d ' ')"
check "hard links with -p" "1" "$(run -p tst2/hl | grep -c '^hf ')"

check "symbolic links are not followed" "" "$(run tst2/sl)"
check "symbolic link argument is reported" "yes" \
  "$(run_err tst2/sl/link | grep -q 'Skipping' && echo yes)"

check "names with spaces" \
"0 tst2/sp ace/f 1
1 tst2/sp ace/f 2" "$(run 'tst2/sp ace')"

check "names with spaces as file arguments" \
"0 tst2/sp ace/f 1
1 tst2/sp ace/f 2" "$(run 'tst2/sp ace/f 2' 'tst2/sp ace/f 1')"

check "names with spaces, -v" "tst2/sp part/b 1/u nique" "$(run -v 'tst2/sp part')"

check "names with spaces, --file-match with a space" \
"0 tst2/sp part/a 0/f 1
1 tst2/sp part/b 1/f 2" "$(run --file-match '^f [12]$' 'tst2/sp part')"

check "names with spaces, -0" \
"0 tst2/sp ace/f 1|1 tst2/sp ace/f 2|" "$(run -0 'tst2/sp ace' | tr '\0' '|')"

check "names with spaces, partitioned" \
"tst2/sp part/b 1/f 2" "$(run 'tst2/sp part/a 0' --partitioned-cmp 'tst2/sp part/b 1')"

check "names with spaces, partitioned -0" \
"tst2/sp part/b 1/f 2|" "$(run -0 'tst2/sp part/a 0' --partitioned-cmp 'tst2/sp part/b 1' | tr '\0' '|')"

check "names with spaces, partitioned -v" \
"tst2/sp part/b 1/u nique" "$(run -v 'tst2/sp part/a 0' --partitioned-cmp 'tst2/sp part/b 1')"

check "names with spaces, --exec gets each name as one argument" \
"[tst2/sp ace/f 1]
[tst2/sp ace/f 2]" "$(run -x "$SHOWARGS" 'tst2/sp ace')"

check "names with spaces, partitioned --exec" \
"[tst2/sp part/b 1/f 2]" "$(run -x "$SHOWARGS" 'tst2/sp part/a 0' --partitioned-cmp 'tst2/sp part/b 1')"

check "names with spaces and a leading '-', --exec" \
"[./-a b]
[c d]" "$(cd tst2/dsp && run -x "$SHOWARGS" -- '-a b' 'c d')"

# The removal pipeline from the help text (GNU grep/sed -z), with
# showargs instead of rm: names with spaces and newlines must survive
if printf 'a\0' | grep -zq a 2>/dev/null && [ "$(printf 'a\0' | sed -z 's/a/b/' 2>/dev/null | tr '\0' '|')" = "b|" ] ; then
  check "help text removal pipeline, spaces and newlines" \
"[tst2/nl/c]
[tst2/sp ace/f 2]" "$(run -0 tst2/nl 'tst2/sp ace' | grep -zv '^0 ' | sed -z 's/^[0-9]* //' | xargs -0 "$SHOWARGS")"
else
  skip "help text removal pipeline" "needs GNU grep and sed (-z)"
fi

# ------------------------------------------------------------------------
# Comparison

check "same CRC, different contents" \
"0 tst2/crc/a
1 tst2/crc/c" "$(run tst2/crc)"

check "same CRC, different contents, -v" \
"tst2/crc/b
tst2/crc/d" "$(run -v tst2/crc)"

check "files larger than the compare buffer" \
"0 tst2/big/a
1 tst2/big/b" "$(run tst2/big)"

check "files larger than the compare buffer, -v" "tst2/big/c" "$(run -v tst2/big)"

check "group larger than --max-exec-params is printed in full" "250" \
  "$(run tst2/many | wc -l | tr -d ' ')"

check "-v with a file argument and two-file groups" \
"tst2/lone
tst/a/a_f3
tst/a/a_f2" "$(run -v tst2/lone tst/a tst/b/a_f1 tst/c/c_f1)"

# ------------------------------------------------------------------------
# --partitioned-cmp

check "partitioned, partitions overlap" "" "$(run tst --partitioned-cmp tst/c)"

check "partitioned, reversed" \
"tst/b/b_f1
tst/a/c_f1
tst/a/a_f1
tst/b/a_f1" "$(run tst/c --partitioned-cmp tst)"

check "partitioned with -0" \
"tst/c/b_f1|tst/c/c_f1|tst/c/a_f1|" \
  "$(run -0 tst/a tst/b --partitioned-cmp tst/c | tr '\0' '|')"

check "-0 keeps group indexes" \
"0 tst/b/b_f1|1 tst/c/b_f1|0 tst/a/c_f1|1 tst/c/c_f1|0 tst/a/a_f1|1 tst/b/a_f1|2 tst/c/a_f1|0 tst/a/a_f2|1 tst/b/a_f2|" \
  "$(run -0 tst | tr '\0' '|')"

check "-0 with a newline in a name" \
"0 tst2/nl/a
b|1 tst2/nl/c|" "$(run -0 tst2/nl | tr '\0' '|')"

check "-0: records without index 0, as for removing copies" \
"tst/c/b_f1|tst/c/c_f1|tst/b/a_f1|tst/c/a_f1|tst/b/a_f2|" \
  "$(run -0 tst | tr '\0\n' '\n\0' | grep -v '^0 ' | sed 's/^[0-9]* //' | tr '\n\0' '|\n')"

check "-v with -0" \
"tst/a/a_f3|tst/c/c_f2|tst/b/b_f2|" "$(run -v -0 tst | tr '\0' '|')"

# ------------------------------------------------------------------------
# --exec

check "--exec" \
"tst/b/b_f1 tst/c/b_f1
tst/a/c_f1 tst/c/c_f1
tst/a/a_f1 tst/b/a_f1 tst/c/a_f1
tst/a/a_f2 tst/b/a_f2" "$(run -x echo tst)"

check "--exec, more equal files than --max-exec-params: stops before that group" \
"tst/b/b_f1 tst/c/b_f1
tst/a/c_f1 tst/c/c_f1" "$(run -x echo --max-exec-params 3 tst)"

check "--exec, more equal files than --max-exec-params: exit status 22" "22" \
  "$(status -x echo --max-exec-params 3 tst)"

check "--exec, more equal files than --max-exec-params: reported" "yes" \
  "$(run_err -x echo --max-exec-params 10 tst2/many | grep -q 'max-exec-params' && echo yes)"

check "--exec, equal files exactly fill --max-exec-params" "0" \
  "$(status -x true --max-exec-params 4 tst)"

check "--exec, program succeeds: exit status 0" "0" "$(status -x true tst)"
check "--exec, program fails: exit status 21" "21" "$(status -x false tst)"
check "--exec, program fails: all groups still handled" "4" \
  "$(run_err -x false tst | grep -c 'exited with status')"
check "--exec, program killed by a signal: exit status 21" "21" "$(status -x "$PWD/tst2/killself" tst)"
check "--exec, program killed by a signal: cmpaf stops at once" "1" \
  "$(run_err -x "$PWD/tst2/killself" tst | grep -c 'killed by signal')"
check "--exec, program can't be started: exit status 21" "21" "$(status -x ./no-such-program tst)"

check "--exec, partitioned" \
"tst/c/b_f1
tst/c/c_f1
tst/c/a_f1" "$(run -x echo tst/a tst/b --partitioned-cmp tst/c)"

check "--exec: names starting with '-' get a './' prefix" \
"./-n other" "$(cd tst2/dash && run -x echo -- -n other)"

check "names starting with '-' in output" \
"0 ./-dir/f
1 ./-n
2 other" "$(cd tst2/dash && run -- -dir -n other)"

check "--exec, partitioned, --max-exec-params 3: program and two files" \
"[tst2/px/p1/b]
[tst2/px/p1/c]" "$(run -x "$SHOWARGS" --max-exec-params 3 tst2/px/p0 --partitioned-cmp tst2/px/p1)"

check "--exec of a missing program: one error per group" "4" \
  "$(run_err -x ./no-such-program tst | grep -c 'execvp')"

check "--exec of a missing program: no output" "" "$(run -x ./no-such-program tst)"

# ------------------------------------------------------------------------
# Unreadable and changing files

# (Like all test data, outside the source tree: synchronised folders,
# e.g. Dropbox, may undo 'chmod 000' at once)
PERM_DIR=$WORK/perm
mkdir -p "$PERM_DIR/ur" "$PERM_DIR/urd/sub" "$PERM_DIR/md/sub"
echo unreadable > "$PERM_DIR/ur/1"
echo unreadable > "$PERM_DIR/ur/2"
echo unreadable > "$PERM_DIR/ur/3"
echo unreadable > "$PERM_DIR/urd/sub/f"
echo md > "$PERM_DIR/md/a"
echo md > "$PERM_DIR/md/b"
chmod 000 "$PERM_DIR/ur/1" "$PERM_DIR/urd/sub" "$PERM_DIR/md/sub"

# run_perm <cmpaf arguments...>: like run, in $PERM_DIR
run_perm () {
  (cd "$PERM_DIR" && run "$@")
}
status_perm () {
  (cd "$PERM_DIR" && status "$@")
}
run_err_perm () {
  (cd "$PERM_DIR" && run_err "$@")
}

# File systems whose inode numbers can't be trusted are refused (FAT and
# exFAT on Cygwin).  Tested with a build that treats tmpfs that way, if
# the temporary directory is on tmpfs and the source tree (only read, as
# a file system that works) isn't
OTHER_FS=$SRC/tst_results
if [ "$(stat -f -c %T "$PERM_DIR" 2>/dev/null)" = tmpfs ] && [ -f "$SRC/cmpaf.c" ] &&
   [ "$(stat -f -c %T "$OTHER_FS" 2>/dev/null)" != tmpfs ] &&
   $CC -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -DNOW='"test"' -DUNRELIABLE_INODE_FS='"tmpfs"' \
       -o tst2/cmpaf-fscheck "$SRC/cmpaf.c" 2>/dev/null ; then
  mkdir -p "$PERM_DIR/fs"
  echo fs > "$PERM_DIR/fs/a"
  echo fs > "$PERM_DIR/fs/b"
  check "unreliable inode numbers: refused, exit status 23" "23" \
    "$(tst2/cmpaf-fscheck "$PERM_DIR/fs" >/dev/null 2>&1; echo $?)"
  check "unreliable inode numbers: no output" "" "$(tst2/cmpaf-fscheck "$PERM_DIR/fs" 2>/dev/null)"
  check "unreliable inode numbers: reported" "yes" \
    "$(tst2/cmpaf-fscheck "$OTHER_FS" "$PERM_DIR/fs/a" 2>&1 >/dev/null | grep -q 'Not supported' && echo yes)"
  check "unreliable inode numbers: other file systems work" "$(run "$OTHER_FS")" \
    "$(tst2/cmpaf-fscheck "$OTHER_FS" 2>/dev/null)"
  check "--allow-unreliable-fs: runs" \
"0 $PERM_DIR/fs/a
1 $PERM_DIR/fs/b" "$(tst2/cmpaf-fscheck --allow-unreliable-fs "$PERM_DIR/fs" 2>/dev/null)"
  check "--allow-unreliable-fs: exit status 0" "0" \
    "$(tst2/cmpaf-fscheck --allow-unreliable-fs "$PERM_DIR/fs" >/dev/null 2>&1; echo $?)"
  check "--allow-unreliable-fs: warns once per file system" "1" \
    "$(tst2/cmpaf-fscheck --allow-unreliable-fs "$PERM_DIR/fs" "$PERM_DIR/fs/a" 2>&1 >/dev/null | grep -c 'Warning')"
else
  skip "unreliable inode numbers" "needs a C compiler, cmpaf.c, a tmpfs temporary directory and the source tree elsewhere"
fi

if [ -r "$PERM_DIR/ur/1" ] || [ -r "$PERM_DIR/urd/sub" ] ; then
  why="files stay readable after chmod 000 (root, or $PERM_DIR ignores permissions)"
  skip "unreadable file" "$why"
  skip "unreadable directory" "$why"
  skip "directories beyond --max-depth" "$why"
else
  check "unreadable file" \
"0 ur/2
1 ur/3" "$(run_perm ur)"
  check "unreadable file, -v" "" "$(run_perm -v ur)"
  check "unreadable file: exit status 15" "15" "$(status_perm ur)"
  check "unreadable file, --dont-print-open-error: exit status 15" "15" \
    "$(status_perm --dont-print-open-error ur)"
  check "unreadable file, --dont-print-open-error: no message" "" \
    "$(run_err_perm --dont-print-open-error ur)"
  check "unreadable directory: exit status 15" "15" "$(status_perm urd)"
  check "unreadable directory: message names its path" "yes" \
    "$(run_err_perm urd | grep -q "Couldn't open directory 'urd/sub'" && echo yes)"
  check "directory beyond --max-depth is not opened" "0" "$(status_perm --max-depth 1 md)"
  check "--max-depth 0 opens no directory" "0" "$(status_perm --max-depth 0 md/sub)"
  # ur/1 can't be read, but no file in partition 1 has its size
  check "--partitioned-cmp: no file opened without a same-size one in the other partition" "0" \
    "$(status_perm ur --partitioned-cmp md/a)"
fi

# Paths longer than PATH_MAX (collecting uses relative names, comparing
# opens them in pieces), and nesting deeper than the stack size allows
# (STACK_BYTES_PER_LEVEL in cmpaf.c is 2048: 'ulimit -s 256' allows 128
# levels).  In $PERM_DIR, outside the source tree.
long_name=$(printf '%0200d' 0 | tr 0 n)
mkdir "$PERM_DIR/long" "$PERM_DIR/deep"
# Built bottom-up ('cd' in some shells fails beyond PATH_MAX)
if (cd "$PERM_DIR/long" && mkdir c && echo long > c/f1 && echo long > c/f2 && i=0 &&
    while [ $i -lt 25 ] ; do mkdir t && mv c "t/$long_name" && mv t c || exit 1 ; i=$((i + 1)) ; done) 2>/dev/null ; then
  check "path longer than PATH_MAX: compared" "2" "$(run_perm long | wc -l | tr -d ' ')"
  check "path longer than PATH_MAX: exit status 0" "0" "$(status_perm long)"
else
  skip "path longer than PATH_MAX" "couldn't create it"
fi
(cd "$PERM_DIR/deep" && i=0 &&
 while [ $i -lt 200 ] ; do mkdir d && cd d || exit 1 ; i=$((i + 1)) ; done &&
 echo deep > f1 && echo deep > f2)
check "nesting within the stack size: compared" "2" "$(run_perm deep | wc -l | tr -d ' ')"
if [ "$( (ulimit -s 256 && ulimit -s) 2>/dev/null)" = 256 ] ; then
  check "nesting deeper than the stack allows: exit status 15" "15" "$(ulimit -s 256 && status_perm deep)"
  check "nesting deeper than the stack allows: reported" "yes" \
    "$( (ulimit -s 256 && run_err_perm deep) | grep -q 'levels deep' && echo yes)"
  deep_128=deep$(printf '/d%.0s' $(seq 128))
  check "nesting too deep, its directory given again as an argument: compared" "2" \
    "$( (ulimit -s 256 && run_perm deep "$deep_128") | wc -l | tr -d ' ')"
  # 130 levels: too deep from deep130, not from deep130/d/d/d (127 levels)
  (mkdir "$PERM_DIR/deep130" && cd "$PERM_DIR/deep130" && i=0 &&
   while [ $i -lt 130 ] ; do mkdir d && cd d || exit 1 ; i=$((i + 1)) ; done &&
   echo deep > f1 && echo deep > f2)
  check "nesting too deep, an ancestor given again as an argument: compared" "2" \
    "$( (ulimit -s 256 && run_perm deep130 deep130/d/d/d) | wc -l | tr -d ' ')"
else
  skip "nesting deeper than the stack allows" "'ulimit -s 256' not possible here"
fi
# A descriptor is open per level: 'ulimit -n 64' allows 48 levels
if [ "$( (ulimit -n 64 && ulimit -n) 2>/dev/null)" = 64 ] ; then
  check "nesting deeper than the open files allow: reported as such" "yes" \
    "$( (ulimit -n 64 && run_err_perm deep) | grep -q 'levels deep' && echo yes)"
  check "nesting deeper than the open files allow: no open errors" "no" \
    "$( (ulimit -n 64 && run_err_perm deep) | grep -q 'Too many open files' && echo yes || echo no)"
else
  skip "nesting deeper than the open files allow" "'ulimit -n 64' not possible here"
fi

# LD_PRELOAD helpers: one makes mmap() fail, so the read()-based fallback
# code is used; one truncates a file after it has been collected
shims=no
if [ "$(uname -s)" = Linux ] ; then
  cat > tst2/nommap.c <<'EOF'
#define _GNU_SOURCE
#include <sys/mman.h>
#include <errno.h>
void *mmap64(void *a, size_t l, int p, int f, int fd, off_t o)
{ (void)a; (void)l; (void)p; (void)f; (void)fd; (void)o; errno = ENODEV; return MAP_FAILED; }
void *mmap(void *a, size_t l, int p, int f, int fd, off_t o)
{ return mmap64(a, l, p, f, fd, o); }
EOF
  cat > tst2/shrink.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>
#include <unistd.h>
/* Truncate tst2/chg/2 when it is first opened (cmpaf only opens files to compare them) */
int open(const char *p, int f, ...)
{
  static int done;
  int (*real_open)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
  if (!done && strcmp(p, "tst2/chg/2") == 0) { done = 1; if (truncate(p, 10) != 0) return -1; }
  return real_open(p, f);
}
int open64(const char *p, int f, ...) { return open(p, f); }
EOF
  cat > tst2/rderr.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <dirent.h>
#include <errno.h>
/* readdir() fails with EIO after two entries */
static int n;
struct dirent64 *readdir64(DIR *d)
{
  struct dirent64 *(*real)(DIR *) = (struct dirent64 *(*)(DIR *))dlsym(RTLD_NEXT, "readdir64");
  if (++n > 2) { errno = EIO; return 0; }
  return real(d);
}
struct dirent *readdir(DIR *d)
{
  struct dirent *(*real)(DIR *) = (struct dirent *(*)(DIR *))dlsym(RTLD_NEXT, "readdir");
  if (++n > 2) { errno = EIO; return 0; }
  return real(d);
}
EOF
  cat > tst2/rename.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Rename the starting directory ($OD to $OD2) once cmpaf opens directory "d" */
int open(const char *p, int f, ...)
{
  static int done;
  int (*real_open)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
  int fd = real_open(p, f);
  if (!done && strcmp(p, "d") == 0) { done = 1; rename(getenv("OD"), getenv("OD2")); }
  return fd;
}
int open64(const char *p, int f, ...) { return open(p, f); }
EOF
  cat > tst2/showfds.c <<'EOF'
#include <fcntl.h>
#include <stdio.h>
/* Prints the open file descriptors above 2, or "none" */
int main(void)
{
  int fd, any = 0;
  for (fd = 3; fd < 1024; ++fd)
    if (fcntl(fd, F_GETFD) != -1) { printf("%s%d", any ? " " : "", fd); any = 1; }
  printf("%s\n", any ? "" : "none");
  return 0;
}
EOF
  cat > tst2/readerr.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
/* read() fails with EIO on files whose name ends in "rerr/b" */
static int bad_fd = -1;
int open(const char *p, int f, ...)
{
  int (*real_open)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
  size_t n = strlen(p);
  int fd = real_open(p, f);
  if (n >= 6 && strcmp(p + n - 6, "rerr/b") == 0) bad_fd = fd;
  return fd;
}
int open64(const char *p, int f, ...) { return open(p, f); }
int close(int fd)
{
  int (*real_close)(int) = (int (*)(int))dlsym(RTLD_NEXT, "close");
  if (fd == bad_fd) bad_fd = -1;
  return real_close(fd);
}
ssize_t read(int fd, void *buf, size_t len)
{
  ssize_t (*real_read)(int, void *, size_t) = (ssize_t (*)(int, void *, size_t))dlsym(RTLD_NEXT, "read");
  if (fd != -1 && fd == bad_fd) { errno = EIO; return -1; }
  return real_read(fd, buf, len);
}
EOF
  cat > tst2/swapfile.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
/* Replace ff/b by a FIFO (SWAP=fifo) or a symbolic link to ../other
 * (SWAP=link) just before cmpaf opens it for comparing */
int open(const char *p, int f, ...)
{
  static int done;
  int (*real_open)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
  if (!done && strcmp(p, "ff/b") == 0) {
    done = 1;
    rename("ff/b", "ff/b.old");
    if (strcmp(getenv("SWAP"), "link") == 0) { if (symlink("../other", "ff/b") != 0) return -1; }
    else if (mkfifo("ff/b", 0644) != 0) return -1;
  }
  return real_open(p, f);
}
int open64(const char *p, int f, ...) { return open(p, f); }
EOF
  cat > tst2/swapdir.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
/* Replace directory "sub" by a symbolic link just before cmpaf opens it */
int open(const char *p, int f, ...)
{
  static int done;
  int (*real_open)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
  if (!done && strcmp(p, "sub") == 0) {
    done = 1;
    if (rename("sub", "sub.old") != 0 || symlink("../elsewhere/deep", "sub") != 0) return -1;
  }
  return real_open(p, f);
}
int open64(const char *p, int f, ...) { return open(p, f); }
EOF
  cat > tst2/openfds.c <<'EOF'
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
/* Run a program with N more descriptors open (as inherited from a parent) */
int main(int argc, char *argv[])
{
  int i, n = atoi(argv[1]);
  (void)argc;
  for (i = 0; i < n; ++i)
    if (open("/dev/null", O_RDONLY) == -1) return 126;
  execvp(argv[2], argv + 2);
  return 127;
}
EOF
  cat > tst2/ignchld.c <<'EOF'
#include <signal.h>
#include <unistd.h>
/* Run a program with SIGCHLD ignored (as a parent may leave it) */
int main(int argc, char *argv[])
{
  (void)argc;
  signal(SIGCHLD, SIG_IGN);
  execvp(argv[1], argv + 1);
  return 127;
}
EOF
  cat > tst2/swapparent.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
/* Replace directory dir2 by a symbolic link to dir1 just before cmpaf
 * opens dir2/f for comparing (dir2/f would then be dir1/f) */
int open(const char *p, int f, ...)
{
  static int done;
  int (*real_open)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
  if (!done && strcmp(p, "dir2/f") == 0) {
    done = 1;
    if (rename("dir2", "dir2.old") != 0 || symlink("dir1", "dir2") != 0) return -1;
  }
  return real_open(p, f);
}
int open64(const char *p, int f, ...) { return open(p, f); }
EOF
  cat > tst2/truncmap.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
/* Empty the file behind the first mmap() of $TRUNC_LEN bytes right after
 * it is mapped: reading the mapping then raises SIGBUS.  (mmap() may be
 * called before the environment is set up, e.g. by sanitizers) */
void *mmap(void *a, size_t l, int p, int f, int fd, off_t o)
{
  static int done;
  void *(*real)(void *, size_t, int, int, int, off_t) =
    (void *(*)(void *, size_t, int, int, int, off_t))dlsym(RTLD_NEXT, "mmap");
  void *r = real(a, l, p, f, fd, o);
  const char *len = getenv("TRUNC_LEN");
  if (!done && len != 0 && r != MAP_FAILED && l == (size_t)atol(len)) {
    char path[64];
    done = 1;
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    if (truncate(path, 0) != 0) return MAP_FAILED;
  }
  return r;
}
void *mmap64(void *a, size_t l, int p, int f, int fd, off_t o) { return mmap(a, l, p, f, fd, o); }
EOF
  cat > tst2/readerrlate.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
/* read() fails with EIO from the fourth read on, on files whose name ends
 * in "late/a": crc (1), compared with late/b (2, 3), then with late/c */
static int bad_fd = -1, reads;
int open(const char *p, int f, ...)
{
  int (*real_open)(const char *, int, ...) = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
  size_t n = strlen(p);
  int fd = real_open(p, f);
  if (n >= 6 && strcmp(p + n - 6, "late/a") == 0) bad_fd = fd;
  return fd;
}
int open64(const char *p, int f, ...) { return open(p, f); }
int close(int fd)
{
  int (*real_close)(int) = (int (*)(int))dlsym(RTLD_NEXT, "close");
  if (fd == bad_fd) bad_fd = -1;
  return real_close(fd);
}
ssize_t read(int fd, void *buf, size_t len)
{
  ssize_t (*real_read)(int, void *, size_t) = (ssize_t (*)(int, void *, size_t))dlsym(RTLD_NEXT, "read");
  if (fd != -1 && fd == bad_fd && ++reads >= 4) { errno = EIO; return -1; }
  return real_read(fd, buf, len);
}
EOF
  if $CC -shared -fPIC -o tst2/nommap.so tst2/nommap.c 2>/dev/null &&
     $CC -shared -fPIC -o tst2/swapparent.so tst2/swapparent.c -ldl 2>/dev/null &&
     $CC -shared -fPIC -o tst2/truncmap.so tst2/truncmap.c -ldl 2>/dev/null &&
     $CC -shared -fPIC -o tst2/readerrlate.so tst2/readerrlate.c -ldl 2>/dev/null &&
     $CC -shared -fPIC -o tst2/shrink.so tst2/shrink.c -ldl 2>/dev/null &&
     $CC -shared -fPIC -o tst2/swapdir.so tst2/swapdir.c -ldl 2>/dev/null &&
     $CC -shared -fPIC -o tst2/rderr.so tst2/rderr.c -ldl 2>/dev/null &&
     $CC -shared -fPIC -o tst2/rename.so tst2/rename.c -ldl 2>/dev/null &&
     $CC -shared -fPIC -o tst2/readerr.so tst2/readerr.c -ldl 2>/dev/null &&
     $CC -shared -fPIC -o tst2/swapfile.so tst2/swapfile.c -ldl 2>/dev/null &&
     $CC -o tst2/showfds tst2/showfds.c 2>/dev/null &&
     $CC -o tst2/ignchld tst2/ignchld.c 2>/dev/null &&
     $CC -o tst2/openfds tst2/openfds.c 2>/dev/null ; then
    shims=yes
  fi
fi

if [ $shims = yes ] ; then
  RUN_PREFIX="env LD_PRELOAD=$PWD/tst2/nommap.so"
  check "without mmap: equal files" "$(cat "$SRC/tst_results/cmpaf_1.expected")" "$(run tst)"
  check "without mmap: -v" "$(cat "$SRC/tst_results/cmpaf_3.expected")" "$(run -v tst)"
  check "without mmap: same CRC, different contents" \
"0 tst2/crc/a
1 tst2/crc/c" "$(run tst2/crc)"
  check "without mmap: larger than the compare buffer" \
"0 tst2/big/a
1 tst2/big/b" "$(run tst2/big)"
  check "without mmap: larger than the compare buffer, -v" "tst2/big/c" "$(run -v tst2/big)"
  check "without mmap: empty files" \
"0 tst2/size/e1
1 tst2/size/e2" "$(run --min-file-size 0 --max-file-size 0 tst2/size)"

  # read() fails for rerr/b (with mmap() off, so files are read)
  mkdir -p tst2/rerr
  echo rerr > tst2/rerr/a
  echo rerr > tst2/rerr/b
  echo rerr > tst2/rerr/c
  RUN_PREFIX="env LD_PRELOAD=$PWD/tst2/nommap.so:$PWD/tst2/readerr.so"
  check "read error: the file is left out" \
"0 tst2/rerr/a
1 tst2/rerr/c" "$(run tst2/rerr)"
  check "read error: exit status 15" "15" "$(status tst2/rerr)"
  check "read error, -v: the file is not unique" "" "$(run -v tst2/rerr)"
  rm tst2/rerr/c
  check "read error, -v: its copy has no readable copy" "tst2/rerr/a" "$(run -v tst2/rerr)"

  # A file replaced by a FIFO or a symbolic link before it is compared
  # ('timeout', if available, so a hang fails the test instead of the run)
  TIMEOUT=
  command -v timeout >/dev/null 2>&1 && TIMEOUT="timeout 20"
  mkdir -p tst2/swap/ff
  echo swap > tst2/swap/other
  for kind in fifo link ; do
    rm -f tst2/swap/ff/a tst2/swap/ff/b tst2/swap/ff/b.old
    echo swap > tst2/swap/ff/a
    echo swap > tst2/swap/ff/b
    RUN_PREFIX="$TIMEOUT env SWAP=$kind LD_PRELOAD=$PWD/tst2/swapfile.so"
    check "file replaced by a $kind before comparing: skipped, exit status 15" "15" \
      "$(cd tst2/swap && status ff)"
  done

  RUN_PREFIX="env LD_PRELOAD=$PWD/tst2/shrink.so"
  check "file shrinks while running: no crash, exit status 15" "15" "$(status tst2/chg)"
  head -c 100000 /dev/zero > tst2/chg/2
  check "file shrinks while running: reported" "yes" \
    "$(run_err tst2/chg | grep -q 'changed while' && echo yes)"

  RUN_PREFIX="env LD_PRELOAD=$PWD/tst2/swapdir.so"
  check "directory replaced by a symbolic link is not followed" "" "$(run tst2/race)"

  # A directory in a file's path replaced by a symbolic link to another
  # directory: the file there must not be compared with itself
  rm -rf tst2/sp1
  mkdir -p tst2/sp1/dir1 tst2/sp1/dir2
  printf AAAA > tst2/sp1/dir1/f
  printf BBBB > tst2/sp1/dir2/f
  RUN_PREFIX="env LD_PRELOAD=$PWD/tst2/swapparent.so"
  check "directory in the path replaced by a link: no group" "" "$(cd tst2/sp1 && run dir1 dir2)"
  rm -rf tst2/sp1/dir2 ; mv tst2/sp1/dir2.old tst2/sp1/dir2
  check "directory in the path replaced by a link: exit status 15" "15" "$(cd tst2/sp1 && status dir1 dir2)"

  # A file that shrinks while it is mapped: no SIGBUS
  mkdir -p tst2/bus tst2/bus3
  RUN_PREFIX="env TRUNC_LEN=300000 LD_PRELOAD=$PWD/tst2/truncmap.so"
  head -c 300000 /dev/zero > tst2/bus/a ; cp tst2/bus/a tst2/bus/b
  check "file shrinks while mapped (compare): no crash, exit status 15" "15" "$(status tst2/bus)"
  head -c 300000 /dev/zero > tst2/bus/a ; cp tst2/bus/a tst2/bus/b
  check "file shrinks while mapped (compare): no group" "" "$(run tst2/bus)"
  RUN_PREFIX="env TRUNC_LEN=8192 LD_PRELOAD=$PWD/tst2/truncmap.so"
  for f in a b c ; do head -c 30000 /dev/zero > tst2/bus3/$f ; done
  check "file shrinks while mapped (CRC): the others are compared" \
"0 tst2/bus3/b
1 tst2/bus3/c" "$(run tst2/bus3)"

  # A read error in the middle of the first file of a group: the files
  # found equal to it so far still form a group (with the file not yet
  # compared), and the failing file is in no group
  mkdir -p tst2/late
  head -c 1100000 /dev/zero > tst2/late/a
  cp tst2/late/a tst2/late/b
  cp tst2/late/a tst2/late/c
  RUN_PREFIX="env LD_PRELOAD=$PWD/tst2/nommap.so:$PWD/tst2/readerrlate.so"
  check "read error in the middle of a group's first file: the others are a group" \
"0 tst2/late/b
1 tst2/late/c" "$(run tst2/late)"
  check "read error in the middle of a group's first file: -v" "" "$(run -v tst2/late)"

  RUN_PREFIX=
  # The same descriptors as without cmpaf in between (the test itself
  # may have inherited some)
  check "--exec programs inherit no extra descriptors" "$(tst2/showfds)" \
    "$(run -x "$PWD/tst2/showfds" tst/a/a_f1 tst/b/a_f1)"
  RUN_PREFIX="$PWD/tst2/ignchld"
  check "--exec with SIGCHLD ignored (inherited): exit status 0" "0" "$(status -x true tst/a/a_f1 tst/b/a_f1)"
  # 20 inherited descriptors count against 'ulimit -n' too ($PERM_DIR/deep
  # is 200 levels deep)
  RUN_PREFIX="$PWD/tst2/openfds 20"
  if [ "$( (ulimit -n 64 && ulimit -n) 2>/dev/null)" = 64 ] ; then
    check "nesting deeper than the open files allow, inherited descriptors: no open errors" "no" \
      "$( (ulimit -n 64 && run_err_perm deep) | grep -q 'Too many open files' && echo yes || echo no)"
  else
    skip "nesting deeper than the open files allow, inherited descriptors" "'ulimit -n 64' not possible here"
  fi
  RUN_PREFIX=

  RUN_PREFIX="env LD_PRELOAD=$PWD/tst2/rderr.so"
  check "readdir() error: exit status 15" "15" "$(status tst)"
  check "readdir() error: reported" "yes" "$(run_err tst | grep -q 'read all of directory' && echo yes)"

  mkdir -p tst2/od/w/d
  echo od > tst2/od/w/d/a
  echo od > tst2/od/w/d/b
  RUN_PREFIX="env LD_PRELOAD=$PWD/tst2/rename.so OD=$PWD/tst2/od/w OD2=$PWD/tst2/od/w2"
  check "starting directory renamed while running" \
"0 d/a
1 d/b" "$(cd tst2/od/w && run d)"
  RUN_PREFIX=
else
  skip "without mmap" "needs Linux and a C compiler (CC=$CC)"
  skip "file shrinks while running" "needs Linux and a C compiler (CC=$CC)"
  skip "directory replaced by a symbolic link" "needs Linux and a C compiler (CC=$CC)"
  skip "readdir() error" "needs Linux and a C compiler (CC=$CC)"
  skip "read error" "needs Linux and a C compiler (CC=$CC)"
  skip "file replaced by a FIFO or link" "needs Linux and a C compiler (CC=$CC)"
  skip "--exec programs inherit no extra descriptors" "needs Linux and a C compiler (CC=$CC)"
  skip "--exec with SIGCHLD ignored" "needs Linux and a C compiler (CC=$CC)"
  skip "nesting deeper than the open files allow, inherited descriptors" "needs Linux and a C compiler (CC=$CC)"
  skip "starting directory renamed while running" "needs Linux and a C compiler (CC=$CC)"
  skip "directory in the path replaced by a link" "needs Linux and a C compiler (CC=$CC)"
  skip "file shrinks while mapped" "needs Linux and a C compiler (CC=$CC)"
  skip "read error in the middle of a group's first file" "needs Linux and a C compiler (CC=$CC)"
fi

# ------------------------------------------------------------------------
# Command line errors (exit status)

check "--help exits with 0" "0" "$(status --help)"
check "successful run exits with 0" "0" "$(status tst)"
check "missing argument file: exit status 15" "15" "$(status tst tst2/no-such-file)"
check "--print-summary: not implemented warning" "yes" \
  "$(run_err --print-summary tst | grep -q 'not implemented yet' && echo yes)"
check "--print-summary: output unchanged" "$(run tst)" "$(run --print-summary tst)"
check "--print-summary: exit status 0" "0" "$(status --print-summary tst)"
check "unknown option" "19" "$(status --no-such-option)"
check "--max-depth without argument" "1" "$(status --max-depth)"
check "--max-depth not a number" "1" "$(status --max-depth x tst)"
check "--min-file-size empty" "5" "$(status --min-file-size '' tst)"
check "--min-file-size negative" "5" "$(status --min-file-size -1 tst)"
check "--max-file-size trailing garbage" "6" "$(status --max-file-size 12k tst)"
check "--max-exec-params too small" "2" "$(status --max-exec-params 2 tst)"
check "--file-match bad regex" "7" "$(status --file-match '(' tst)"
check "-v with --exec" "3" "$(status -v -x echo tst)"
check "--partitioned-cmp before any entry" "16" "$(status --partitioned-cmp tst)"
check "--partitioned-cmp with nothing after it" "16" "$(status tst --partitioned-cmp)"
check "--partitioned-cmp with nothing before it (after --)" "16" "$(status -- --partitioned-cmp tst)"
check "--partitioned-cmp twice" "16" "$(status tst/a --partitioned-cmp tst/b --partitioned-cmp tst/c)"
check "--partitioned-cmp twice: no output" "" "$(run tst/a --partitioned-cmp tst/b --partitioned-cmp tst/c)"
VERSION=$(sed -n 's/^#define CMPAF_VERSION "\(.*\)"$/\1/p' "$SRC/cmpaf.c" 2>/dev/null)
if [ -n "$VERSION" ] ; then
  check "--version" "cmpaf $VERSION" "$($CMPAF --version)"
  check "-V" "cmpaf $VERSION" "$($CMPAF -V)"
  check "-s shows the version" "Version: $VERSION" "$($CMPAF -s | head -1)"
else
  skip "--version" "needs cmpaf.c to know the expected version"
fi
check "-s shows --exec and -0" "yes" \
  "$($CMPAF -0 -x echo -s | grep -q 'exec): echo' && $CMPAF -0 -s | grep -q 'NUL' && echo yes)"
check "-- ends options" "$(run tst)" "$(run -- tst)"
check "option after the files: refused" "19" "$(status tst -v)"
check "option after the files: no output" "" "$(run tst/a --partitioned-cmp tst/c -x echo)"
check "file name starting with '-' after '--' and other files" "0" "$(cd tst2/dash && status -- other -n)"
check "--print-progress and --print-comments lines start with '#'" "" \
  "$(run --print-progress --print-comments tst | grep -v '^#' | grep -v '^[0-9]* tst/')"
check "-s shows options given after it" "yes" \
  "$(run -s --max-depth 3 | grep -q 'limited to depth 3' && echo yes)"
# (Which name is seen first, 'H', depends on the directory order)
check "-p: no double slash" \
"tst2/hl/1
tst2/hl/2" "$(run -p tst2/hl/ | grep -i '^h' | sed 's/^[Hh]f //' | sort)"
if [ -w /dev/full ] ; then
  check "write error (full disk): exit status 20" "20" "$($RUN_PREFIX "$CMPAF" tst > /dev/full 2>/dev/null; echo $?)"
  check "write error, --help: exit status 20" "20" "$($RUN_PREFIX "$CMPAF" --help > /dev/full 2>/dev/null; echo $?)"
  check "write error, -s: exit status 20" "20" "$($RUN_PREFIX "$CMPAF" -s > /dev/full 2>/dev/null; echo $?)"
else
  skip "write error" "no /dev/full"
fi
check "--allow-unreliable-fs accepted where nothing is refused" "$(run tst)" "$(run --allow-unreliable-fs tst)"
check "-s shows the settings given" "yes" \
  "$(run --max-file-size 5 --file-match 'x$' -s | grep -q 'Only file names matching: x\$' && echo yes)"


# ------------------------------------------------------------------------

echo
echo "$passed passed, $failed failed, $skipped skipped."
[ $failed -eq 0 ]
