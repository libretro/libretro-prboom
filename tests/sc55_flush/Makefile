# The SC-55/SC-88 player's flush: a song change never waits for the
# worker, and no event of the new song is lost to it.  A stand-in unit
# is driven through src/sc55player.c, so no ROMs are needed; see
# sc55_flush_test.c.  Built with the worker thread and inline.
#
#   make -C tests/sc55_flush check
#
# SAN= builds it under a sanitizer (address,undefined or thread).

RA     := ../..
LC     := $(RA)/libretro/libretro-common
CFLAGS := -O1 -std=c99 -D_POSIX_C_SOURCE=199309L -D_DEFAULT_SOURCE \
          -DINLINE=inline -DRETRO_EVENTCOUNT_FIXED_SPIN=256 \
          -I$(RA)/src -I$(RA) -I$(LC)/include
ifneq ($(SAN),)
CFLAGS += -g -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

OBJS := sc55.o sc88.o midifile.o
SRC  := sc55_flush_test.c $(RA)/src/sc55player.c

all: sc55_flush_mt sc55_flush_st

%.o: $(RA)/src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

sc55_flush_mt: $(SRC) $(OBJS)
	$(CC) $(CFLAGS) -DHAVE_THREADS -o $@ sc55_flush_test.c $(OBJS) \
	   $(LC)/rthreads/rthreads.c $(LC)/rthreads/retro_eventcount.c -lm -lpthread

sc55_flush_st: $(SRC) $(OBJS)
	$(CC) $(CFLAGS) -DSC55_NO_THREAD -o $@ sc55_flush_test.c $(OBJS) -lm

check: all
	./sc55_flush_st
	./sc55_flush_mt

clean:
	rm -f sc55_flush_mt sc55_flush_st *.o

.PHONY: all check clean
