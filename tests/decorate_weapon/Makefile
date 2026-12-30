# Regression lane: weapons that a DECORATE lump makes fire and are ready again
# after, whatever their states do, and leave a wad's MBF21 DEHACKED its own.
# decorate_weapon_test.c says how it is told.
#
#   make -C tests/decorate_weapon check IWAD=/abs/path/to/freedoom1.wad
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

all: decorate_weapon_test

decorate_weapon_test: decorate_weapon_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	./decorate_weapon_test $(CORE) $(IWAD)

clean:
	rm -f decorate_weapon_test decorate_weapon.wad decorate_weapon.m3u decorate_weapon.state
	rm -rf decorate_weapon

.PHONY: all check clean
