# Regression lane: a save state that is loaded plays on as the run it
# was saved from did.  Rewind, run-ahead and link play all rest on it.
#
#   make -C tests/state_replay check IWAD=/abs/path/to/freedoom1.wad
#
# Each run saves at a point of the title sequence, plays on, loads the
# state and plays the same span again.  The picture must be the same
# frame for frame.  What the sound and the state's own bytes do is
# printed; "strict" as a fifth argument makes those count too.
#
# SAN= builds the harness under a sanitizer, to be paired with a core
# built the same way.

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
RA     := ../..
CFLAGS ?= -O1 -g -Wall -W
CFLAGS += -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

# frames run before the save: the title page, then points in each demo
POINTS ?= 150 400 1000 1500
SPAN   ?= 300

all: state_replay_test

state_replay_test: state_replay_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@for p in $(POINTS); do \
	   echo "saved at frame $$p"; \
	   ./state_replay_test $(CORE) $(IWAD) $$p $(SPAN) || exit 1; \
	done

clean:
	rm -f state_replay_test replay_pass0.ppm replay_pass1.ppm

.PHONY: all check clean
