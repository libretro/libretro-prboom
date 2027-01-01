# Regression lane: random play, for ASan and UBSan to watch. random_play_test.c
# says what it does.
#
#   make -C tests/random_play check SAN=address,undefined \
#        IWAD=/abs/path/to/freedoom1.wad
#
# SAN= builds the harness under a sanitizer, to be paired with a core built
# the same way.  check-one CONTENT= plays any wad or .m3u: one of Hexen's or
# Heretic's maps, which no free IWAD has, or a mod's.  HARDY=1 has nothing hurt
# the player.  check-damaged plays maps and games that are broken.

CORE    ?= ../../prboom_libretro.so
IWAD    ?= freedoom1.wad
CONTENT ?= $(IWAD)
SEEDS   ?= 1 2 3 4
FRAMES  ?= 3000
HARDY   ?=
# These found something each: a palette, a player's message and an edit left
# over from a game that was closed.  NEXT= another IWAD goes from game to game.
MEDDLES ?= 8 12 23 36
NEXT    ?= $(IWAD)
# Maps as damage.py leaves them.  Of these some went round and round in
# their nodes, and some wrote past what there is room for.  BROKEN: the game.
# MODS: one with the texts ZDoom reads, which are.
DAMAGED ?= $(shell seq 1 100) 186 202
BROKEN  ?= $(shell seq 1 100)
MODS    ?= $(shell seq 1 120)
CHANGED ?= $(shell seq 1 40)
DEMOS   ?= $(shell seq 1 60)
# Hexen, when there is one: its hubs, left and come back to.
HEXEN   ?=
HUBS    ?= $(shell seq 1 12)
RA      := ../..
CFLAGS  ?= -O1 -g -Wall -W
CFLAGS  += -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
CFLAGS  += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

all: random_play_test

random_play_test: random_play_test.c random_pad.h Makefile
	$(CC) $(CFLAGS) -o $@ $< -ldl

# a thing that sanitizers only say is made an error
export UBSAN_OPTIONS ?= halt_on_error=1:print_stacktrace=1

# As many at once as there are processors; JOBS=1 for one after another.
JOBS ?= $(shell nproc 2>/dev/null || echo 2)
RUN   = CORE="$(abspath $(CORE))" IWAD="$(abspath $(IWAD))" NEXT="$(abspath $(NEXT))" \
        HEXEN="$(abspath $(HEXEN))" SEEDS="$(SEEDS)" FRAMES="$(FRAMES)" HARDY="$(HARDY)" \
        xargs -r -n 2 -P $(JOBS) ./one.sh
# $(call runs,KIND,SEEDS)
runs  = $(foreach s,$(2),$(1) $(s))

ready: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@rm -rf run

check: ready
	@echo $(call runs,episode,0 1 2 3) $(call runs,menus,$(MEDDLES)) | $(RUN)
	@echo $(call runs,games,$(MEDDLES)) | $(RUN)
	@rm -rf run

check-damaged: ready
	@echo state 1 | $(RUN)
	@echo $(call runs,map,$(DAMAGED)) $(call runs,changed,$(CHANGED)) \
	   $(call runs,game,$(BROKEN)) $(call runs,mod,$(MODS)) $(call runs,demo,$(DEMOS)) \
	   $(if $(HEXEN),$(call runs,hexen-demo,$(DEMOS)) $(call runs,hub,$(HUBS))) | $(RUN)
	@rm -rf run

check-one: all
	@rm -f random_play.state; for s in $(SEEDS); do \
	   echo "$(CONTENT), seed $$s"; \
	   RANDOM_PLAY_STATE=random_play.state \
	   ./random_play_test $(CORE) $(CONTENT) $$s $(FRAMES) 0 $$((s % 5)) $(HARDY) || exit 1; \
	done

clean:
	rm -f random_play_test random_play.state
	rm -rf run

.PHONY: all ready check check-damaged check-one clean
