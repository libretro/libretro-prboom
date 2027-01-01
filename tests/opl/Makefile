# The music chip's fast path against its template: opl_test.c.  Its way to
# the frontend's rate: resample_test.c.  No core and no content.  SAN= builds it under a sanitizer.
RA     := ../..
CFLAGS ?= -O2 -g -Wall
CFLAGS += -I$(RA)/src -I$(RA) -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

all: opl_test resample_test

opl_test: opl_test.c $(RA)/src/dbopl.c $(RA)/src/dbopl.h
	$(CC) $(CFLAGS) -o $@ opl_test.c -lm

resample_test: resample_test.c $(RA)/src/opl.c $(RA)/src/dbopl.c $(RA)/src/opl_queue.c
	$(CC) $(CFLAGS) -o $@ resample_test.c $(RA)/src/dbopl.c $(RA)/src/opl_queue.c -lm

check: all
	./opl_test
	./resample_test

clean:
	rm -f opl_test opl_test.exe resample_test resample_test.exe

.PHONY: all check clean
