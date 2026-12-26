# Regression lane: a wad is in memory once and read off the disk at once,
# with nothing read while it plays, and its lumps are used where they lie:
# at any offset, never written to, and never past the end of the file.  A
# PK3 larger than its archive loads, a UDMF map uses only its own lumps, and
# the nodes of DeePBSP and ZDBSP's compressed ones are read.  A state of the
# level that is loaded does not have its lumps read again, but for UDMF.  What
# a mod names (sounds, sprites, episodes, skills, texts) or sets goes when it
# does, and all of it is there again the next time.
#
#   make -C tests/memory check IWAD=/abs/path/to/freedoom1.wad
#
# With SAN, for a core built the same way, the memory taken is not looked at.

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
FRAMES ?= 500
PYTHON ?= python3
RA     := ../..
CFLAGS ?= -O1 -g -Wall -W
CFLAGS += -I$(RA)/libretro/libretro-common/include
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif

O := memory_out

memory_test: memory_test.c
	$(CC) $(CFLAGS) -rdynamic -o $@ $< -ldl

check: memory_test
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@rm -rf $(O)
	$(PYTHON) make_mods.py $(IWAD) $(O)
	@mkdir $(O)/arc $(O)/iwad && mv $(O)/straight.wad $(O)/askew.wad $(O)/iwad
	@cp $(IWAD) $(O)/freedoom1.wad
	./memory_test $(CORE) same $(FRAMES) $(O)/iwad/straight.wad $(O)/iwad/askew.wad
	./memory_test $(CORE) same $(FRAMES) $(O)/mod.wad $(O)/mod_askew.wad \
	   $(O)/mod_cut.wad $(O)/mod_deep.wad $(O)/mod.pk3 $(O)/mod_stored.pk3
	./memory_test $(CORE) same $(FRAMES) $(O)/xnod.wad $(O)/znod.wad
	./memory_test $(CORE) same $(FRAMES) $(O)/room.wad $(O)/room_fill.wad
	./memory_test $(CORE) fails $(O)/room_bad.wad $(O)/gone.wad
	./memory_test $(CORE) again $(O)/names.wad $(O)/mod.wad $(O)/song.wad $(O)/iwad/straight.wad
	./memory_test $(CORE) after $(O)/names.wad $(O)/names.wad $(O)/freedoom1.wad
	./memory_test $(CORE) after $(O)/freedoom1.wad $(O)/names.wad
	./memory_test $(CORE) after $(O)/names.wad $(O)/names.wad
ifeq ($(SAN),)
	./memory_test $(CORE) cost $(O)/iwad/straight.wad
	./memory_test $(CORE) cost $(O)/iwad/askew.wad
endif

clean:
	rm -rf $(O) memory_test

.PHONY: check clean
