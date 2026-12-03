#!/bin/sh

# The program to test; override with e.g. "CMPAF=/path/to/cmpaf ./cmpaf_test.sh"
CMPAF=${CMPAF:-./cmpaf}

rm -rf tst
mkdir -p tst/a tst/b tst/c tst_results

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

failed=0

# run_test <number> <description> <cmpaf arguments...>
run_test () {
  nr=$1
  shift
  printf "Test %s (%s) ... " "$nr" "$1"
  shift
  "$CMPAF" "$@" > tst_results/cmpaf_$nr.out
  if cmp --quiet tst_results/cmpaf_$nr.out tst_results/cmpaf_$nr.expected ; then
    echo "ok."
  else
    echo "failed; look at tst_results/cmpaf_$nr.*"
    failed=1
  fi
}

run_test 1 "equal files" tst
run_test 2 "partitioned" tst/a tst/b --partitioned-cmp tst/c
run_test 3 "invert" -v tst
run_test 4 "invert, partitioned" -v tst/a tst/b --partitioned-cmp tst/c

exit $failed
