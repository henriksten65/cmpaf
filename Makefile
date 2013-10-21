CFLAGS = -Wall -W -g
#CFLAGS = -Wall -W
DEFS1 = -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64
DEFINES=$(DEFS1) $(SYSDEF)
CC = gcc $(CFLAGS) $(DEFINES)
LD = gcc
OBJ=$(OBJROOT)/src/filesys
NOW=`date '+%Y-%m-%d %H:%M:%S'`

all:	$(OBJ)/cmpaf

$(OBJ)/cmpaf:	$(OBJ)/cmpaf.o
	$(LD) -o $(OBJ)/cmpaf $(OBJ)/cmpaf.o

$(OBJ)/cmpaf.o: cmpaf.c cmpaf.h Makefile
	 $(CC) -c cmpaf.c -o $(OBJ)/cmpaf.o -DNOW="$(NOW)"

clean:
	rm -f $(OBJ)/cmpaf.o $(OBJ)/cmpaf '#Makefile#' $(OBJ)/cmpaf.exe *~

test:
	echo NOW = $(NOW)
