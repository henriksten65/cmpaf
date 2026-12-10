CFLAGS = -Wall -W -g
#CFLAGS = -Wall -W
DEFS1 = -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64
DEFINES=$(DEFS1) $(SYSDEF)
CC = gcc $(CFLAGS) $(DEFINES)
LD = gcc
# Without OBJROOT, build in the current directory (not in /src/...)
ifdef OBJROOT
OBJ=$(OBJROOT)/src/filesys/cmpaf
else
OBJ=.
endif
NOW=`date '+%Y-%m-%d %H:%M:%S'`

all:	$(OBJ)/cmpaf $(OBJ)/cmpaf-dbg

$(OBJ)/cmpaf:	$(OBJ)/cmpaf.o
	$(LD) -o $(OBJ)/cmpaf $(OBJ)/cmpaf.o

$(OBJ)/cmpaf.o: cmpaf.c cmpaf.h Makefile
	 $(CC) -c cmpaf.c -o $(OBJ)/cmpaf.o -DNOW="$(NOW)"

$(OBJ)/cmpaf-dbg:	$(OBJ)/cmpaf-dbg.o
	$(LD) -o $(OBJ)/cmpaf-dbg $(OBJ)/cmpaf-dbg.o

$(OBJ)/cmpaf-dbg.o: cmpaf.c cmpaf.h Makefile
	 $(CC) -c cmpaf.c -o $(OBJ)/cmpaf-dbg.o -DNOW="$(NOW)" -DPRINT_DBG_MSGS=1

$(OBJ)/cmpaf-1.exe:	$(OBJ)/cmpaf-1.o
	$(LD) -g -o $(OBJ)/cmpaf-1.exe $(OBJ)/cmpaf-1.o

$(OBJ)/cmpaf-1.o: cmpaf-1.c cmpaf.h Makefile
	 $(CC) -g -c cmpaf-1.c -o $(OBJ)/cmpaf-1.o -DNOW="$(NOW)"

clean:
	rm -f $(OBJ)/cmpaf-valgrind $(OBJ)/cmpaf.o $(OBJ)/cmpaf $(OBJ)/cmpaf-dbg.o $(OBJ)/cmpaf-dbg '#Makefile#' $(OBJ)/cmpaf.exe $(OBJ)/cmpaf-1.o $(OBJ)/cmpaf-1.exe *~

test:
	echo NOW = $(NOW)

# Run the test suite, and the random-tree test if python3 is available
run_tests:	$(OBJ)/cmpaf
	CMPAF=$(OBJ)/cmpaf ./cmpaf_test.sh
	@if command -v python3 >/dev/null 2>&1 ; then \
	  python3 ./cmpaf_fuzz.py --cmpaf $(OBJ)/cmpaf ; \
	else \
	  echo "python3 not found: random-tree test (cmpaf_fuzz.py) skipped" ; \
	fi

# Run the test suite (and a few random trees) with cmpaf under valgrind:
# a memory error or leak makes cmpaf exit with status 99, failing the test.
# The wrapper script goes with the binaries (in $(OBJ)); the tests and
# the random trees make their data in temporary directories
VALGRIND = valgrind -q --error-exitcode=99 --leak-check=full \
	--errors-for-leak-kinds=definite,indirect --track-fds=no

run_valgrind_tests:	$(OBJ)/cmpaf
	@command -v valgrind >/dev/null 2>&1 || { echo "valgrind not found" ; exit 1 ; }
	printf '#!/bin/sh\nexec $(VALGRIND) "%s" "$$@"\n' "$(abspath $(OBJ))/cmpaf" > $(OBJ)/cmpaf-valgrind
	chmod +x $(OBJ)/cmpaf-valgrind
	CMPAF=$(abspath $(OBJ))/cmpaf-valgrind ./cmpaf_test.sh
	@if command -v python3 >/dev/null 2>&1 ; then \
	  python3 ./cmpaf_fuzz.py --cmpaf $(abspath $(OBJ))/cmpaf-valgrind --trees 20 ; \
	fi

.PHONY:	all clean test run_tests run_valgrind_tests
