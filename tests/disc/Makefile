# Regression lane: a game's CD image (.iso, or the .cue or .ccd sheet of
# one) and a ZIP, RAR or 7z of its directory or its image play as its IWAD does, picture and sound.
#
#   make -C tests/disc check IWAD=/abs/path/to/freedoom1.wad
#
# make_discs.py makes them of the IWAD.  One with no game on it, or a
# damaged one, is refused.  disc_fuzz then goes over small ones that are
# damaged at random; build it with SAN=address,undefined for that to tell
# (the core has to be built the same way).

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
FRAMES ?= 400
ROUNDS ?= 3000
PYTHON ?= python3
RA     := ../..
LC     := $(RA)/libretro/libretro-common
CFLAGS ?= -O1 -g -Wall -W
CFLAGS += -I$(LC)/include -I$(RA)/src -I$(RA) -D_DEFAULT_SOURCE
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

O := disc_out
CFLAGS += -DHAVE_RAR -DHAVE_7ZIP
FUZZ_SRC := disc_fuzz.c $(RA)/src/w_disc.c $(RA)/src/w_pk3.c $(RA)/src/i_cpu_features.c \
   $(LC)/streams/file_stream.c $(LC)/vfs/vfs_implementation.c \
   $(LC)/encodings/encoding_deflate.c $(LC)/encodings/encoding_crc32.c \
   $(LC)/compat/compat_strl.c $(LC)/compat/compat_posix_string.c \
   $(LC)/compat/fopen_utf8.c $(LC)/encodings/encoding_utf.c \
   $(LC)/string/stdstring.c $(LC)/string/rstrtod.c $(LC)/time/rtime.c \
   $(wildcard $(LC)/formats/rar/*.c $(LC)/formats/7z/*.c) \
   $(LC)/file/file_path.c $(LC)/file/file_path_io.c

all: disc_test disc_fuzz

disc_test: disc_test.c
	$(CC) $(CFLAGS) -o $@ $< -ldl

disc_fuzz: $(FUZZ_SRC) $(RA)/src/w_disc.h
	$(CC) $(CFLAGS) -w -o $@ $(FUZZ_SRC)

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@rm -rf $(O)
	$(PYTHON) make_discs.py $(IWAD) $(O)
	@cp $(IWAD) $(O)/doom_plain.wad
	./disc_test $(CORE) $(FRAMES) $(O)/doom_plain.wad $(O)/plain.iso $(O)/raw.iso \
	   $(O)/mode1.cue $(O)/mode2.cue $(O)/music.cue $(O)/arc/deflated.zip \
	   $(O)/arc/stored.zip $(O)/arc/stored.rar $(O)/arc/packed.7z $(O)/arc/image.zip \
	   $(O)/arc/image.rar $(O)/arc/image.7z $(O)/clone.ccd $(O)/clone.img $(O)/chex.iso \
	   $(O)/list.m3u $(O)/packed.m3u $(O)/mod/mod.wad $(O)/mod/mod.zip \
	   $(O)/mod/mod.rar $(O)/mod/mod.7z "$(O)/plain.iso#doom.wad" \
	   - $(O)/none.iso $(O)/none.cue $(O)/short.iso $(O)/hurt.iso \
	   + $(O)/doom_plain.wad $(O)/plain.iso
	@rm -rf $(O)
	$(PYTHON) make_small.py small.wad
	$(PYTHON) make_discs.py small.wad $(O)
	./disc_fuzz $(ROUNDS) $(O)/plain.iso $(O)/mode1.bin $(O)/arc/deflated.zip $(O)/arc/stored.zip \
	   $(O)/arc/stored.rar $(O)/arc/packed.7z $(O)/arc/image.rar $(O)/arc/image.7z

clean:
	rm -rf $(O) disc_test disc_fuzz small.wad disc_fuzz_tmp.*

.PHONY: all check clean
