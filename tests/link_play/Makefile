# Regression lane: link play.  Two and three copies of the core in one
# process, joined by a link bus the host implements, play cooperative
# and deathmatch games started from the Link Play menu.  Every console
# has to have the same state after every tic; a late, silent or
# unplugged peer, another version, other WADs and a changed command
# each have to end as their status says, with no retro_run waiting;
# and a console alone has to draw the frames it draws with no bus.
# The fuzz pass puts malformed packets on the bus.
#
#   make -C tests/link_play check IWAD=/abs/path/to/freedoom1.wad
#
# SAN= builds the host under a sanitizer, to be paired with a core built
# the same way (make CC="cc -fsanitize=address,undefined -g").
#
# Screens of the menu and a game, as PPM:
#
#   ./link_play_test ../../prboom_libretro.so freedoom1.wad shots DIR doom

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
FUZZ   ?= 12
RA     := ../..
CFLAGS ?= -O1 -g -Wall -W
CFLAGS += -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

all: link_play_test

link_play_test: link_play_test.c ../random_play/random_pad.h
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	./link_play_test $(CORE) $(IWAD) all $(FUZZ)

clean:
	rm -f link_play_test link_core_*.so link_other.wad
	rm -rf link_sys

.PHONY: all check clean
