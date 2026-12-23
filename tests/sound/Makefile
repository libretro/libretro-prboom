# Regression lane: the sound the core hands the frontend.  The demo is
# played with every effect replaced by a low tone, so that a voice cut
# dead, a gain that jumps or a sum that is clamped shows as a step; see
# sound_test.c for what each mode checks.
#
#   make -C tests/sound check IWAD=/abs/path/to/freedoom1.wad
#
# A Doom 1 IWAD is needed; CI fetches Freedoom.  SAN= builds the harness
# under a sanitizer, to be paired with a core built the same way.

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
RA     := ../..
CFLAGS ?= -O1 -g -Wall -W
INC    := -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
INC    += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

all: sound_test

sound_test: sound_test.c
	$(CC) $(CFLAGS) $(INC) -o $@ $< -ldl -lm

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	./sound_test $(CORE) $(IWAD) click
	./sound_test $(CORE) $(IWAD) pads
	./sound_test $(CORE) $(IWAD) rate
	./sound_test $(CORE) $(IWAD) same
	./sound_test $(CORE) $(IWAD) music

clean:
	rm -rf sound_test snd_*.wad snd_*.m3u snd_*.cfg snd_run prboom.cfg

.PHONY: all check clean
