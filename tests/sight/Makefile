# Unit lane: monsters' lines of sight, by themselves (src/p_sight.c).  What
# the packed lines answer is what the walk over the map does, on maps made
# at random whose floors, ceilings and polyobjects move.  No core and no IWAD.
#
#   make -C tests/sight check
#   make -C tests/sight check CC=x86_64-w64-mingw32-gcc RUN=wine
#
# SAN= builds under a sanitizer.

RA     := ../..
CFLAGS ?= -O2 -g
INC    := -w -I$(RA)/src -I$(RA)/libretro -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
INC    += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif
EXE :=
ifneq (,$(findstring mingw,$(CC)))
EXE := .exe
endif

all: sight_test$(EXE)

sight_test$(EXE): sight_test.c $(RA)/src/p_sight.c
	$(CC) $(CFLAGS) $(INC) -o $@ $< -lm

check: all
	$(RUN) ./sight_test$(EXE)

clean:
	rm -f sight_test *.exe

.PHONY: all check clean
