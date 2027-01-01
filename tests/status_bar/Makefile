# Regression lane: a status bar wider than the page is in the middle of it,
# with a left offset or without.  status_bar_test.c says how it is told.
#
#   make -C tests/status_bar check IWAD=/abs/path/to/freedoom1.wad
#
# Any Doom IWAD will do; CI fetches Freedoom.  SAN= builds the harness
# under a sanitizer, to be paired with a core built the same way.

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
RA     := ../..
CFLAGS ?= -O1 -g -Wall -W
CFLAGS += -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

all: status_bar_test

status_bar_test: status_bar_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	./status_bar_test $(CORE) $(IWAD)

clean:
	rm -f status_bar_test status_bar.wad status_bar.m3u
	rm -rf status_bar

.PHONY: all check clean
