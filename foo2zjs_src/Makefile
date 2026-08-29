# Minimal Makefile for just the foo2xqx encoder + its bundled JBIG library.
# This is a trimmed-down extract from the full foo2zjs Makefile -- verified
# to compile clean with -Wall on gcc; expected to work unmodified with
# clang on macOS/arm64 since the code has no platform-specific calls.

CC ?= cc
CFLAGS ?= -O2 -Wall
LIBS = -lm

all: foo2xqx

foo2xqx: foo2xqx.o jbig.o jbig_ar.o
	$(CC) $(CFLAGS) -o $@ foo2xqx.o jbig.o jbig_ar.o $(LIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c $<

clean:
	rm -f *.o foo2xqx

.PHONY: all clean
