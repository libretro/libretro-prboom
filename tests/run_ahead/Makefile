# Regression lane: run-ahead changes nothing.  Under it every frame ends in
# the load of a state, so whatever the game or its menus keep and a state
# leaves out is lost, or happens twice.
#
#   make -C tests/run_ahead check IWAD=/abs/path/to/freedoom1.wad
#
# With Hexen's or Heretic's IWAD as IWAD the walks go through their menus.
# menus.sh asks no IWAD: each menu there is has to be one a state can name.
#
# SAN= builds the harness under a sanitizer, to be paired with a core
# built the same way.

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
PYTHON ?= python3
RA     := ../..
CFLAGS ?= -O1 -g -Wall -W
CFLAGS += -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

# walks that each came to something a state had left out
SEEDS  ?= 5 6 8 9 10 24 26 27
FRAMES ?= 1700

run_ahead_test: run_ahead_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

check: run_ahead_test
	./menus.sh
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@for s in $(SEEDS); do \
	   ./run_ahead_test $(CORE) $(IWAD) walk $$s $(FRAMES) || exit 1; \
	done
	./run_ahead_test $(CORE) $(IWAD) play 500
	./run_ahead_test $(CORE) $(IWAD) pause 700
	$(PYTHON) make_wad.py $(IWAD) run_ahead_mod.wad
	@cp $(IWAD) freedoom1.wad 2>/dev/null || true
	./run_ahead_test $(CORE) run_ahead_mod.wad play 500
	$(PYTHON) make_wad.py $(IWAD) run_ahead_exit.wad exit
	./run_ahead_test $(CORE) run_ahead_exit.wad play 500

clean:
	rm -rf run_ahead_test run_ahead_0 run_ahead_1 run_ahead_mod.wad run_ahead_exit.wad

.PHONY: check clean
