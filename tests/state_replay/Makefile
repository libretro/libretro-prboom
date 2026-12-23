# Regression lane: a save state that is loaded plays on as the run it
# was saved from did.  Rewind, run-ahead and link play all rest on it.
#
#   make -C tests/state_replay check IWAD=/abs/path/to/freedoom1.wad
#
# Each run saves at a point of the title sequence, plays on, loads the
# state and plays the same span again.  The picture and the sound must
# be the same frame for frame.  The run-ahead runs then do what a
# frontend running a frame ahead does: after every frame they save, run
# a frame nobody sees or hears, and load, and what was seen and heard
# must be what a plain run gave.  What the state's own bytes do is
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

# frames run before the save: the title page, points in the first demo,
# and one near its end, whose load lands after the demo is over
POINTS ?= 150 400 1000 1500 12300
# run-ahead: over the melt into the first demo, inside it, and over its end
AHEAD  ?= 150 1000 12300
SPAN   ?= 300

all: state_replay_test

state_replay_test: state_replay_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@for p in $(POINTS); do \
	   echo "saved at frame $$p"; \
	   ./state_replay_test $(CORE) $(IWAD) $$p $(SPAN) sound || exit 1; \
	done
	@for p in $(AHEAD); do \
	   echo "run-ahead from frame $$p"; \
	   ./state_replay_test $(CORE) $(IWAD) $$p $(SPAN) runahead || exit 1; \
	done
	@# its config is one empty line, which the config reader once
	@# read for ever
	@echo "run-ahead from frame 1000, a module for music"
	@STATE_REPLAY_MOD=1 \
	   ./state_replay_test $(CORE) $(IWAD) 1000 $(SPAN) runahead
	@echo "saved at frame 1000, four render threads"
	@STATE_REPLAY_OPT=prboom-render_threads=4 \
	   ./state_replay_test $(CORE) $(IWAD) 1000 $(SPAN) sound

clean:
	rm -f state_replay_test replay_pass0.ppm replay_pass1.ppm \
	   replay_pass0.raw replay_pass1.raw replay_run.m3u replay_run.prboom.cfg \
	   replay_mod.wad

.PHONY: all check clean
