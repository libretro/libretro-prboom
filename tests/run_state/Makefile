# Regression lane: Always Run is one setting, in the game's menu and its
# configuration file.  Gamepad and keyboard move alike under it, the
# toggle button changes it and is kept, and neither a save state nor
# the old "autorun" line of a configuration file changes it behind the
# player.  run_state_test.c says how each is told.
#
#   make -C tests/run_state check IWAD=/abs/path/to/freedoom1.wad
#
# A Doom 1 IWAD is needed; CI fetches Freedoom.  SAN= builds the harness
# under a sanitizer, to be paired with a core built the same way.

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
RA     := ../..
CFLAGS ?= -O1 -g -Wall -W
CFLAGS += -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

all: run_state_test

run_state_test: run_state_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	./run_state_test $(CORE) $(IWAD)

clean:
	rm -f run_state_test run_state.wad run_state.m3u
	rm -rf run_state

.PHONY: all check clean
