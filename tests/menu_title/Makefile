# Regression lane: the main menu's title goes where its left offset says,
# or in the middle of the page if it has none.  menu_title_test.c says how
# it is told.
#
#   make -C tests/menu_title check IWAD=/abs/path/to/freedoom1.wad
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

all: menu_title_test

menu_title_test: menu_title_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	./menu_title_test $(CORE) $(IWAD)

clean:
	rm -f menu_title_test menu_title.wad menu_title.m3u
	rm -rf menu_title

.PHONY: all check clean
