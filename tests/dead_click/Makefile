# Regression lane: dead, with the RetroKeyboard/Mouse device, a click of
# the left mouse button starts the player again; the button held since
# before the death does not.  dead_click_test.c says how it is told.
#
#   make -C tests/dead_click check IWAD=/abs/path/to/freedoom1.wad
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

all: dead_click_test

dead_click_test: dead_click_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	./dead_click_test $(CORE) $(IWAD)

clean:
	rm -f dead_click_test dead_click.wad dead_click.m3u
	rm -rf dead_click

.PHONY: all check clean
