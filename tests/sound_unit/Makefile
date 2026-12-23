# Unit lane: the sound mixer's kernel and the music stream, by
# themselves, with the vector loops and with the plain ones.  No core
# and no IWAD.
#
#   make -C tests/sound_unit check
#   make -C tests/sound_unit check CC=x86_64-w64-mingw32-gcc RUN=wine
#
# SAN= builds under a sanitizer.

RA     := ../..
CFLAGS ?= -O2 -g -Wall -W
INC    := -I$(RA)/libretro -I$(RA)/src
ifneq ($(SAN),)
INC    += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif
EXE :=
ifneq (,$(findstring mingw,$(CC)))
EXE := .exe
endif
HDRS := $(RA)/libretro/snd_mix.h $(RA)/src/snd_stream.h

all: sound_unit_test$(EXE) sound_unit_plain$(EXE)

sound_unit_test$(EXE): sound_unit_test.c $(HDRS)
	$(CC) $(CFLAGS) $(INC) -o $@ $< -lm

sound_unit_plain$(EXE): sound_unit_test.c $(HDRS)
	$(CC) $(CFLAGS) $(INC) -DSNDK_NO_SIMD -o $@ $< -lm

check: all
	$(RUN) ./sound_unit_test$(EXE)
	$(RUN) ./sound_unit_plain$(EXE)

clean:
	rm -f sound_unit_test sound_unit_plain *.exe

.PHONY: all check clean
