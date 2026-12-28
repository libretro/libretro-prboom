# Regression lane: a save state that is loaded plays on as the run it
# was saved from did.  Rewind, run-ahead and link play all rest on it.
#
#   make -C tests/state_replay check IWAD=/abs/path/to/freedoom1.wad
#
# Each run saves at a point of the title sequence, plays on, loads the
# state and plays the same span again.  The picture, the sound and the
# bytes of the state must be the same frame for frame.  The run-ahead
# runs then do what a frontend running a frame ahead does: after every
# frame they save, run a frame nobody sees or hears, and load, and what
# was seen and heard must be what a plain run gave.  The rollback runs
# go back seven frames in every eight, as play over a network does.  The
# same is done in a game played by hand, and last, two processes with
# their memory filled in two ways must save the same state.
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
SPAN   ?= 304
# by hand: before the switch is pressed, while it is in, turning about
HAND   ?= 220 270 340
# the exit has been pressed: the figures being counted, all there, going on
LEAVE  ?= 290 320 400
TEXT   ?= 320 480 510
# the same, and in the next level
FRESH  ?= 290 400 500 680
TWICE  ?= 150 1000 1500 5000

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
	@for p in $(AHEAD); do \
	   echo "rolled back from frame $$p"; \
	   ./state_replay_test $(CORE) $(IWAD) $$p $(SPAN) rollback || exit 1; \
	done
	@for m in sound runahead rollback; do for p in $(HAND); do \
	   echo "played by hand, $$m from frame $$p"; \
	   STATE_REPLAY_PLAY=1 \
	   ./state_replay_test $(CORE) $(IWAD) $$p 200 $$m || exit 1; \
	done; done
	@for m in sound runahead rollback; do for p in $(HAND); do \
	   echo "a ZDoom map with a script, $$m from frame $$p"; \
	   STATE_REPLAY_PLAY=3 \
	   ./state_replay_test $(CORE) $(IWAD) $$p 200 $$m || exit 1; \
	done; done
	@# the level has ended: what the next begins with is in the state
	@for m in sound runahead rollback; do for p in $(LEAVE); do \
	   echo "between two levels, $$m from frame $$p"; \
	   STATE_REPLAY_PLAY=4 \
	   ./state_replay_test $(CORE) $(IWAD) $$p 400 $$m || exit 1; \
	done; done
	@for m in sound runahead rollback; do for p in $(TEXT); do \
	   echo "a text between two levels, $$m from frame $$p"; \
	   STATE_REPLAY_PLAY=5 \
	   ./state_replay_test $(CORE) $(IWAD) $$p 400 $$m || exit 1; \
	done; done
	@for p in $(FRESH); do \
	   echo "loaded by another process, frame $$p"; \
	   STATE_REPLAY_PLAY=5 STATE_REPLAY_KEEP=replay_a.bin \
	   ./state_replay_test $(CORE) $(IWAD) $$p 200 sound || exit 1; \
	   STATE_REPLAY_PLAY=5 STATE_REPLAY_FROM=replay_a.bin \
	   ./state_replay_test $(CORE) $(IWAD) $$p 200 sound || exit 1; \
	done
	@echo "a level with no start for the player"
	@STATE_REPLAY_PLAY=2 \
	   ./state_replay_test $(CORE) $(IWAD) 200 50 sound
	@for p in $(TWICE); do \
	   echo "two processes, frame $$p"; \
	   MALLOC_PERTURB_=85 STATE_REPLAY_WRITE=replay_a.bin \
	   ./state_replay_test $(CORE) $(IWAD) $$p || exit 1; \
	   MALLOC_PERTURB_=170 STATE_REPLAY_WRITE=replay_b.bin STATE_REPLAY_NOLOG=1 \
	   ./state_replay_test $(CORE) $(IWAD) $$p || exit 1; \
	   cmp replay_a.bin replay_b.bin || exit 1; \
	done
	@# its config is one empty line, which the config reader once
	@# read for ever
	@echo "run-ahead from frame 1000, a module for music"
	@STATE_REPLAY_MOD=1 \
	   ./state_replay_test $(CORE) $(IWAD) 1000 $(SPAN) runahead
	@STATE_REPLAY_MOD=1 \
	   ./state_replay_test $(CORE) $(IWAD) 1000 $(SPAN) rollback
	@echo "saved at frame 1000, four render threads"
	@STATE_REPLAY_OPT=prboom-render_threads=4 \
	   ./state_replay_test $(CORE) $(IWAD) 1000 $(SPAN) sound

clean:
	rm -f state_replay_test replay_pass0.ppm replay_pass1.ppm \
	   replay_pass0.raw replay_pass1.raw replay_run.m3u replay_run.prboom.cfg \
	   replay_mod.wad replay_room.wad replay_a.bin replay_b.bin

.PHONY: all check clean
