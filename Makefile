CFLAGS = -Wall -W -g
#CFLAGS = -Wall -W
DEFS1 = -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64
DEFINES=$(DEFS1) $(SYSDEF)
CC = gcc $(CFLAGS) $(DEFINES)
LD = gcc
OBJ=$(OBJROOT)/src/filesys/cmpaf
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
	rm -f $(OBJ)/cmpaf.o $(OBJ)/cmpaf '#Makefile#' $(OBJ)/cmpaf.exe *~

test:
	echo NOW = $(NOW)
