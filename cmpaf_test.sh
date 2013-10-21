#!/bin/sh

rm -rf tst
mkdir -p tst/a tst/b tst/c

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

echo -n "Test 1 ... "
./cmpaf tst > tst_results/cmpaf_1.out
cmp --quiet tst_results/cmpaf_1.out tst_results/cmpaf_1.expected
cmp_rv=$?
if [ $cmp_rv -ne 0 ] ; then
  echo "failed; look at cmpaf_1.*"
else
  echo "ok."
fi

echo -n "Test 2 ... "
./cmpaf tst/a tst/b --partitioned-cmp tst/c > tst_results/cmpaf_2.out
cmp --quiet tst_results/cmpaf_2.out tst_results/cmpaf_2.expected
cmp_rv=$?
if [ $cmp_rv -ne 0 ] ; then
  echo "failed; look at cmpaf_2.*"
else
  echo "ok."
fi
