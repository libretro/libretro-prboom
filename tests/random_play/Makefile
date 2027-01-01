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

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@for e in 0 1 2 3; do rm -f random_play.state; for s in $(SEEDS); do \
	   echo "episode $$((e + 1)), seed $$s"; \
	   RANDOM_PLAY_STATE=random_play.state \
	   ./random_play_test $(CORE) $(IWAD) $$s $(FRAMES) $$e $$((s % 5)) $(HARDY) || exit 1; \
	done; done
	@for s in $(MEDDLES); do \
	   echo "menus, options, quit and begun again, seed $$s"; rm -rf freedoom1; \
	   RANDOM_PLAY_MEDDLE=1 ./random_play_test $(CORE) $(IWAD) $$s 12000 0 $$((s % 5)) $$((s % 2)) || exit 1; \
	   rm -rf freedoom1; \
	   RANDOM_PLAY_MEDDLE=1 RANDOM_PLAY_NEXT=$(NEXT) RANDOM_PLAY_STATE=random_play.state \
	   ./random_play_test $(CORE) $(IWAD) $$s 6450 0 $$((s % 5)) || exit 1; \
	done

# (2 is a game that did not load, as a broken one may)
check-damaged: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@for s in $(DAMAGED); do e=$$((s % 4)); echo "damaged map, seed $$s"; \
	   python3 damage.py $(IWAD) damaged.wad $$s E$$((e + 1))M1 || exit 1; \
	   printf '%s\n%s\n' $(abspath $(IWAD)) $(CURDIR)/damaged.wad > damaged.m3u; \
	   ./random_play_test $(CORE) damaged.m3u $$s 500 $$e || exit 1; \
	done
	@rm -f damaged.state; RANDOM_PLAY_STATE=damaged.state \
	   ./random_play_test $(CORE) $(IWAD) 1 700 || exit 1
	@for s in $(CHANGED); do echo "a state into the map as changed, seed $$s"; \
	   python3 damage.py $(IWAD) damaged.wad $$s E1M1 || exit 1; \
	   printf '%s\n%s\n' $(abspath $(IWAD)) $(CURDIR)/damaged.wad > damaged.m3u; \
	   cp damaged.state changed.state; \
	   RANDOM_PLAY_OTHER=1 RANDOM_PLAY_STATE=changed.state \
	   ./random_play_test $(CORE) damaged.m3u $$s 800 || exit 1; \
	done
	@for s in $(BROKEN); do echo "damaged game, seed $$s"; \
	   python3 damage.py $(IWAD) damaged.wad $$s || exit 1; \
	   ./random_play_test $(CORE) damaged.wad $$s 500; \
	   case $$? in 0|2) ;; *) exit 1;; esac; \
	done
	@for s in $(MODS); do echo "damaged mod, seed $$s"; \
	   python3 damage.py --mod damaged.wad $$s || exit 1; \
	   printf '%s\n%s\n' $(abspath $(IWAD)) $(CURDIR)/damaged.wad > damaged.m3u; \
	   ./random_play_test $(CORE) damaged.m3u $$s 450; \
	   case $$? in 0|2) ;; *) exit 1;; esac; \
	done
	@for g in $(IWAD) $(HEXEN); do for s in $(DEMOS); do echo "damaged demos, seed $$s"; \
	   python3 damage.py --demo $$g damaged.wad $$s || exit 1; \
	   printf '%s\n%s\n' $$(realpath $$g) $(CURDIR)/damaged.wad > damaged.m3u; \
	   RANDOM_PLAY_WATCH=1 ./random_play_test $(CORE) damaged.m3u $$s 1200 || exit 1; \
	done; done
	@test -z "$(HEXEN)" || for s in $(HUBS); do rm -f damaged.state; \
	   for c in "" changed; do echo "a hub $$c, seed $$s"; \
	   python3 damage.py --hub $(HEXEN) damaged.wad $$s $$c || exit 1; \
	   printf '%s\n%s\n' $(HEXEN) $(CURDIR)/damaged.wad > damaged.m3u; \
	   RANDOM_PLAY_OTHER=1 RANDOM_PLAY_STATE=damaged.state \
	   ./random_play_test $(CORE) damaged.m3u $$s 4000 0 2 1 || exit 1; \
	done; done
	@rm -rf damaged.wad damaged.m3u damaged.state changed.state damaged

check-one: all
	@rm -f random_play.state; for s in $(SEEDS); do \
	   echo "$(CONTENT), seed $$s"; \
	   RANDOM_PLAY_STATE=random_play.state \
	   ./random_play_test $(CORE) $(CONTENT) $$s $(FRAMES) 0 $$((s % 5)) $(HARDY) || exit 1; \
	done

clean:
	rm -f random_play_test random_play.state damaged.wad damaged.m3u damaged.state changed.state
	rm -rf freedoom1 damaged

.PHONY: all check check-damaged check-one clean
