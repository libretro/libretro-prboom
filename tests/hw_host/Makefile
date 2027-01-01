# Regression lane: the hardware renderers draw, and draw without making
# anything on the draw path.
#
# hw_host is a headless frontend: OpenGL of every flavour through EGL on
# Mesa's software rasterizer, Vulkan on lavapipe.  check runs the IWAD's
# demo on each OpenGL mode and on Vulkan and fails on a renderer that
# falls back to software, raises a GL error, makes a texture at a draw or
# spills its streams; the three GLSL modes must draw the same frame, and
# so must two runs of one mode.  The Vulkan run also stands in for the
# frontend's temporal upscaler and fails on a frame handed over without
# its depth and motion vectors.  Auto must pick Vulkan on a frontend
# whose driver is Vulkan and that will not change drivers.  A WAD with no patch names (Hexen's
# Deathkings loaded without its base game) must be refused, not crash.
# Last, every renderer plays the demos beside the software renderer and
# is held up against it frame for frame: the status bar must match to the
# pixel (a renderer that disturbs the game sends the demo another way),
# no part of the view may be missing, and no background may show through
# between polygons, and the 2D layer may send only a few rows a frame, not
# the whole screen, and have only the rows something is on drawn over the
# view.  A scripted run then opens and shuts the menu and the
# automap and is compared the same way.
#
#   make -C tests/hw_host check IWAD=/abs/path/to/freedoom1.wad
#
# Needs Mesa's EGL and Vulkan software drivers (libegl1-mesa-dev,
# mesa-vulkan-drivers, libvulkan-dev).  SAN= builds the host under a
# sanitizer, to be paired with a core built the same way.

CORE   ?= ../../prboom_libretro.so
IWAD   ?= freedoom1.wad
FRAMES ?= 420
DUMP   ?= 400
CFLAGS ?= -O1 -g -Wall -W -Wno-unused-parameter
CFLAGS += -I../../libretro/libretro-common/include -DHOST_VULKAN
ifneq ($(SAN),)
CFLAGS += -fsanitize=$(SAN) -fno-omit-frame-pointer
endif
# what the IWAD's textures may take, in KiB: two bytes a texel where a
# renderer can show such, and four where it cannot
TEXELS ?= 15000
WIDE_TEXELS ?= 30000
LVP    ?= /usr/share/vulkan/icd.d/lvp_icd.json
# the run held up against software: far enough into the demos for doors
# and lifts to have moved, at a wide view
LONG      ?= 2032
LONG_DUMP ?= 1260,1400,1540,1890,2030
# with a light on the player, the monsters and their shots: without the
# lights drawn the frames are 105 and 155 per mille away from software's,
# with their hue put through a sprite's own texture 66, as OpenGL 1.x
# still does, and with it flat over the sprite 8 at most
LIGHT_FAR     ?= 12
LIGHT_FAR_GL1 ?= 85
# with floors, ceilings and wall textures that glow: without the glow
# drawn the first frame is 85 per mille away from software's, with it 3
# at most.  A pool on a ledge seen edge-on is a row of bright pixels
# software's spans leave out, which the count of holes takes for cracks.
# Where pools meet, a pass for each of them and not one for their sum is
# 23.  OpenGL 1.x has them cut up on the CPU.
GLOW_ARGS     ?= far=6 holes=10
GLOW_ARGS_GL1 ?= far=10 holes=24
# with a voxel model in place of the commoner monsters and pickups:
# drawn as sprites the frames are up to 75 per mille away from
# software's, as the model 8.  The software run is a check of its own:
# it used to write outside the picture for a model off the centre.
VOX_FAR    ?= 20
# a room whose floor is two windows onto rooms of their own (stacked
# sector things), with a wall that is a line portal and a ceiling that
# is a skybox portal, entered from the menu: with the wall and the
# ceiling drawn as themselves the frame is 5 per mille away from
# software's, with them as windows 0.  Software's own faults there were
# 171 solid blocks: a window over its neighbour's floor, the barrel in a
# room two windows show, and holes where a window's sprites had been.
PORTAL_FAR   ?= 2
# The same with two walls more: with only four windows in a view the
# frame had 1252 solid blocks unlike software's.
# and with planes run to the horizon in place of rooms, through a wall and
# both halves of the floor: drawn as the wall and the floor they are the
# frame had 4100 solid blocks unlike software's, now none.  Software has
# to end one half's window where the other's begins.
HORIZON_ARGS ?= bar=0 far=2 holes=40 solid=5
# two windows under the sky, and rooms behind the first of them: with those
# rooms drawn, and the first window's scene left in the second's sky, the
# frame had 533 solid blocks unlike software's, now 2; and software left the
# horizon's row undrawn, a line of one colour 204 long
# and with a skybox over it, which no portal shows, and a portal that turns the
# view: its sky turned with it, and the skybox over its window: 1874, now 2
# and with a skybox only one half of the room has, which software lost beside
# the level's own, or drew over what stands before it: 3876, now 2
HIDDEN_ARGS  ?= bar=0 far=6 holes=8 solid=10
HIDDEN_LINE  ?= 40
# a step between two sky floors with nothing on it, which software left
# undrawn; a pickup's flash, which was a frame late in software's view; an
# eye one unit off the floor, which the near plane cut; a hanging thing that
# software gave up for being over the view, and a tree put behind a pillar
# for a step one unit high: 3433, 7858, 2715 and 2565, now 4
# and feet that hang over a ledge one unit under the eye and not over one that
# is above it; water under a sky, whose floor is over the view; and a room given
# another's planes for a wall in a subsector by itself: 39, 3074 and 171, now 1
# And a grate a tenth of a unit from the eye, at one of its holes.  Software
# had it over all of the view, by rows too far off to count: 10734.
STEP_ARGS    ?= bar=0 far=12 holes=8 solid=4
STEP_FRAMES  ?= frames=422 dump=398,400,401,402,403,410,420 press=3@100,8@140,8@180,8@220,4@400+25
PORTAL_PRESS ?= 3@100,8@140,8@180,8@220
# more bodies than there used to be room for: what comes after them, the
# weapon and the status bar, is there all the same.  Bodies as near to each
# other as these differ from software's in which is in front, here and there
CROWD_FAR  ?= 20
# and it is the same however many threads share the work: there are more
# bodies than one set of sprites holds, and sunk into the floor they are in
# more parts
CROWD_DUMP ?= 300,330,360,390,400
# black drawn over the view, in 16 bits and at the gamma level that makes it
# the colour the renderers had for "show the scene here": Hexen's bar had
# holes that way at any
BLACK_ARGS ?= press=$(PORTAL_PRESS),3@300 "prboom-color_format=16bits" prboom-resolution=640x400
# a yard under the sky, with what software draws in ways of its own: a
# sector shut below its neighbour's sky, whose top shows over a wall hung
# from its own ceiling, a tall building behind a low wall, which hides it,
# and steps and lintels with no texture, where the flat behind spreads
# into the gap; and its far end has a sky of its own.  A floor is a wall
# texture, which had a picture from past the end of the table, some walls
# are 72 wide, which software cut at 64, and a barrel is in a frame it has
# no picture for, for which software drew another thing's, or crashed.
# The frame had 1652 solid blocks unlike software's, now 0.
YARD_ARGS  ?= far=8 holes=12 solid=5
# Shots leave marks on a wall behind a body: over it, far is above 20.
MARKS_ARGS  ?= frames=500 dump=345,400,498 prboom-wall_decals=enabled
MARKS_PRESS ?= $(PORTAL_PRESS),9@300+100
# Shoots, uses and walks into the wall of a room, in a map as small as it is
# and in one 40000 wide: the same is to come of it.
FAR_ARGS    ?= frames=640 dump=$(shell seq -s, 280 20 620) prboom-wall_decals=enabled
FAR_PRESS   ?= $(PORTAL_PRESS),9@300+60,8@400,4@420+120,9@560+40
# The same with a light that flashes at the far end: its sky ends at the line
# before it only while the light is another than the yard's.
YARD2_ARGS ?= frames=482 dump=$(shell seq -s, 300 6 480)
# and a court: a pool whose lines have it on both sides, which is not to be
# seen, a gate that is the middle of a line onto a sector nearly shut, a
# sector that is shut but seen with another's heights, a tall wall behind a
# lower sky in another light, the sky for a floor, a wall half seen through
# and two things on one spot.  The frame had 1483 solid blocks unlike
# software's, now 0.  The second has blocks over the view, one past another,
# with nothing drawn on their sides, and a pit by another sector's heights.
COURT_ARGS ?= far=8 holes=12 solid=5
# software draws nothing where a block is against an outer wall, which is 334
# of them; it was 2022
COURT2_ARGS ?= far=12 holes=12 solid=360
# and a field with walls further off than 8192 both ways, which software had
# in the wrong place and at half their height: 296 blocks, now 7.  GL 1 is
# left out, as it shades such a wall by its corners.
FIELD_ARGS ?= far=8 holes=16 solid=20
# still, then on the way and arrived: a 3D floor down, deep water up over
# the view
SLAB_PRESS ?= $(PORTAL_PRESS),8@400
SLAB_DUMP  ?= 390,412,420,480
# a new game, then the menu opened and shut and the automap opened and
# shut: the 2D layer must follow, and the automap must have the lines the
# view saw.  Nine in ten of the frames of a title, a menu and a map stood
# still on are the one before again, and their 2D layer is left as it is:
# each was drawn, converted and compared whole, 2 to 4 ms at 2560x1600.
UI_FRAMES ?= 610
UI_HELD   ?= 80
# and a map that never stands still: its lines are the renderer's to draw,
# where software has them, and the 2D layer over them is left as it is.
# Drawn on that, 72 of a hundred frames were held and 25 rows sent for each,
# where it is 95 and 4.
MAP_ARGS  ?= frames=500 dump=315,345,375,405,455,495 \
	press=3@100,8@140,8@180,8@220,2@300,4@310+20,5@332+40,4@374+20,6@396+20,7@418+40,6@460+20,4@482+8,5@492+8
MAP_HELD  ?= 90
# a room that a lintel and a step hide is not on the automap: the renderers'
# walk knows only what walls hide, and showed it
LOFT_ARGS ?= frames=452 dump=450 press=3@100,8@140,8@180,8@220,2@320,7@330+100
# play at random, with states loaded, by seed
RANDOM_ARGS ?= frames=1400
# a script's picture that fades in and out over the view, and its text that
# stays: the picture was blended with the black under the 2D layer's holes,
# and had 70 solid blocks unlike software's, now 0; and with either up every
# row of the layer was drawn and compared each frame.
FADE_ARGS ?= frames=600 dump=270,300,340,400,480 press=3@100,8@140,8@180,8@220 prboom-resolution=640x400
FADE_HELD ?= 60
MAP_ROWS  ?= 20
# a stretch of the demo with pickups and hits in it: the flashes are a
# tint the renderer draws, so the status bar is not drawn and sent again
# for each frame of one.  Sent again it was 4 rows a frame over the run.
# The bar takes the tint whole, in software as well.
FLASH_FRAMES ?= 1100
FLASH_DUMP   ?= 1018,1022
FLASH_FAR    ?= 14
# walls and planes come from vertices the renderer keeps while nothing
# about them changes: the same frames, to the pixel, as from a context
# with no way to keep them, through doors, lifts, switches and lights.  A
# frame of the demos has some 60 subsectors in view that hold still.
STORE_FRAMES ?= 1700
STORE_DUMP   ?= $(shell seq -s, 260 50 1690)
STORE_KEPT   ?= 40
# and the same of a switch as it is pressed and springs back, and of a wall
# that scrolls: a wall is looked at once a tic, or at each frame where it
# moves between two.  At 120 frames a second (11 of the menu's list), or a
# tic has too few to tell; with either left out some of these are another's.
# From 880 on the view is still and into more subsectors than there are
# sectors, so the level is not walked again: the light must flash there too.
SWITCH_ARGS  ?= frames=1240 \
	dump=600,650,670,680,690,700,710,730,760,790,820,861,862,863,864,$(shell seq -s, 900 5 1235) \
	press=3@200+8,8@280+8,8@360+8,8@440+8,6@480+20,8@660+8,6@800+80
# and where there are dynamic lights or things that glow, which used to
# turn the store off for the whole frame, some 65
LIT_KEPT     ?= 40
# a new game from the menu, which melts in, with the menu opened and shut
# again while it does; and the same as a frontend with run-ahead goes
# about it.  Drawn with no melt the frames are 80 per mille away from
# software's and the bar is all wrong, with it 2.
MELT_FRAMES ?= 290
MELT_DUMP   ?= 222,226,230,236,240,244,250,254,258,264,280
MELT_PRESS  ?= 3@100,8@140,8@180,8@220,3@232,3@246
MELT_FAR    ?= 5
# every sprite 14 lower than it was, so that things reach below the floor
# they stand on, and 24 to the left, so that they reach into walls: cut
# off at the floor, with the sky at the wrong scale and with fireballs
# see-through, the frames without a wall by had up to 950 solid blocks
# unlike software's.  Cut off at walls, 985 and 995 had 11 and 21; with a
# far one's pulled part over a near one, 1190 had 26; with what software
# leaves out for being far to the side, 1245 had 8924.  None has over 2.
SINK_DUMP   ?= 985,995,1190,1227,1245,1497,1524,1632,1767,1810
SINK_SOLID  ?= 5
# every sector dim, where a colormap more or less shows most: with the
# floors lit for where they are and not for the next 16 units, the weapon
# as if held far off and walls in 16 light levels, the frames had 40 to
# 280 solid blocks unlike software's and 112 to 194 blocks of the view
# lighter or darker.  Now 0, and 55 at most.
DIM_ARGS    ?= dump=420,600,800,950,1260,1400 solid=5 shade=75
# invulnerability, and a Boom colormap that turns the palette end to end:
# through the light table they are software's to a few blocks; as a tint
# and a greyscale they had 223 to 538 and 5760 to 9249 unlike it.  GL 1.x
# has no table and sits both out.  The colormap changes nothing the store
# keeps: without that, 27 subsectors a frame came from it and not 74.
INVULN_ARGS ?= dump=800,1000,1200,1400 solid=5 shade=40
INVULN_KEPT ?= 60
CMAP_ARGS   ?= dump=600,800,1200,1400 solid=40
# a state loaded as the game starts, at 120 frames a second, where a
# frame is drawn before the first tic: the status bar must be whole
HZ_PRESS    ?= 3@200,8@280,8@360,8@440
UI_DUMP   ?= 430,470,530,600
UI_PRESS  ?= 3@100,8@140,8@180,8@220,8@260,3@400,3@440,2@500,2@560
SAME      := "prboom-color_format=24bits (truecolor)" prboom-resolution=640x400
# HDR10 frames, with a muzzle flash in the second, beside software's own:
# with the glow at 2x for 8x it had 101 solid blocks unlike them, and with
# the gamut a step off 5700 pixels of the status bar.  Software used to
# draw the flash in stripes, and a floor half see-through before a portal
# as noise.  A renderer that cannot start leaves software to draw HDR, and
# one with no HDR in it draws the 24-bit frame it always did.
HDR       := "prboom-color_format=30bits (HDR)" prboom-resolution=640x400
HDR_ARGS  ?= frames=1262 dump=700,900,1018,1260 hdr=4 prboom-hdr_emissive=8x
HDR_FAR   ?= 5
# the GPU behind for a while, over a pickup's message: ES3.1 used to write
# the stream it was still reading.  A frame with no stream free is not
# drawn, and the first one after, 1022, is the one a run with no stall
# draws: it used to have the message over the one before it.
BUSY       ?= 1000-1021
BUSY_DUMP  ?= 1022,1040

all: hw_host

hw_host: hw_host.c hw_host_vk.c hw_host_vk.h ../random_play/random_pad.h
	$(CC) $(CFLAGS) -o $@ hw_host.c hw_host_vk.c -ldl -lEGL -lvulkan -lm

check: all
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@set -e; for r in gl1 arb2 es2 es3 es31; do \
	   ./hw_host $(CORE) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_$$r \
	      prboom-renderer=$$r prboom-render_threads=4 misses=0 2>check.log | tee check_$$r.txt \
	      || { cat check.log; echo "FAILED: $$r"; exit 1; }; \
	   grep -q '^frame' check_$$r.txt || { echo "FAILED: $$r drew no frame"; exit 1; }; \
	done; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   k=$(TEXELS); [ $$r != gl1 ] || k=$(WIDE_TEXELS); \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(FRAMES) prboom-renderer=$$r texels=$$k \
	      >check_cmp.txt 2>check.log || { cat check.log; echo "FAILED: $$r, its textures"; exit 1; }; \
	done; \
	cmp check_es2.txt check_es3.txt  || { echo "FAILED: ES2 and ES3 frames differ"; exit 1; }; \
	cmp check_es3.txt check_es31.txt || { echo "FAILED: ES3 and ES3.1 frames differ"; exit 1; }; \
	./hw_host $(CORE) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_again \
	   prboom-renderer=es3 prboom-render_threads=4 misses=0 2>check.log > check_again.txt; \
	cmp check_es3.txt check_again.txt || { echo "FAILED: two runs of ES3 differ"; exit 1; }; \
	./hw_host $(CORE) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_scale \
	   prboom-renderer=es3 prboom-hw_scale=3 misses=0 2>check.log | grep -q '^frame' \
	   || { cat check.log; echo "FAILED: ES3 at 3x"; exit 1; }; \
	VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_vk \
	   prboom-renderer=vulkan prboom-render_threads=4 misses=0 2>check.log | tee check_vk.txt \
	   || { cat check.log; echo "FAILED: vulkan"; exit 1; }; \
	grep -q '^frame' check_vk.txt || { echo "FAILED: vulkan drew no frame"; exit 1; }; \
	VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(FRAMES) out=check_up \
	   prboom-renderer=vulkan misses=0 upscale=480x300 2>check.log | tee check_up.txt \
	   || { cat check.log; echo "FAILED: vulkan under the upscaler"; exit 1; }; \
	grep -q '^option prboom-hw_scale hidden' check_up.txt \
	   || { echo "FAILED: the scale option stayed on show under the upscaler"; exit 1; }; \
	grep -q '^option prboom-hw_scale shown' check_vk.txt \
	   || { echo "FAILED: the scale option is not on show without the upscaler"; exit 1; }; \
	grep -q '^upscaler: $(FRAMES) frames with inputs, 0 ' check_up.txt \
	   || { echo "FAILED: frames reached the upscaler without their inputs"; exit 1; }; \
	VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(FRAMES) driver=vulkan misses=0 \
	   2>&1 | grep -q 'prboom: Vulkan renderer:' \
	   || { echo "FAILED: Auto on a Vulkan frontend that will not change drivers did not draw with Vulkan"; exit 1; }; \
	for skip in 1 4 50; do \
	   HOST_VK_VALIDATE=1 HOST_VK_SKIP=$$skip VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) \
	      frames=$(FRAMES) prboom-renderer=vulkan misses=0 >check_skip.txt 2>&1 \
	      || { cat check_skip.txt | tail -8; \
	           echo "FAILED: Vulkan with the sync index held for $$skip frames (fast-forward)"; exit 1; }; \
	done; \
	./hw_host mkwad=check_nopnames.wad; \
	rc=0; ./hw_host $(CORE) check_nopnames.wad frames=2 2>check.log >/dev/null || rc=$$?; \
	[ $$rc = 2 ] || { cat check.log; echo "FAILED: a WAD with no PNAMES must fail to load, not crash (exit $$rc)"; exit 1; }; \
	./hw_host $(CORE) $(IWAD) frames=$(LONG) dump=$(LONG_DUMP) out=check_sw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(LONG) dump=$(LONG_DUMP) out=check_cmp \
	      $(SAME) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_sw bar=0 far=5 holes=6 rows=40 drawn=160 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^5$$' || { echo "FAILED: $$r compared too few frames"; exit 1; }; \
	done; \
	for w in store nostore; do \
	   x="kept=$(STORE_KEPT)"; [ $$w = store ] || x="without=glCopyBufferSubData"; \
	   ./hw_host $(CORE) $(IWAD) frames=$(STORE_FRAMES) dump=$(STORE_DUMP) out=check_$$w $(SAME) \
	      prboom-renderer=es3 prboom-render_threads=4 misses=0 $$x 2>check.log >check_$$w.txt \
	      || { cat check.log; echo "FAILED: ES3, $$w"; exit 1; }; \
	done; \
	grep -q '^prboom: store:' check.log && { echo "FAILED: the run without a store had one"; exit 1; }; \
	cmp check_store.txt check_nostore.txt || { echo "FAILED: frames drawn from the store are not those drawn without it"; exit 1; }; \
	./hw_host mkswitch=check_switch.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_switch.wad > check_switch.m3u; \
	mkdir -p check_switch; echo 'uncapped_framerate 11' > check_switch/prboom.cfg; \
	for w in store nostore; do \
	   x=; [ $$w = store ] || x="without=glCopyBufferSubData"; \
	   ./hw_host $(CORE) check_switch.m3u $(SWITCH_ARGS) out=check_$$w $(SAME) \
	      prboom-renderer=es3 misses=0 $$x 2>check.log >check_$$w.txt \
	      || { cat check.log; echo "FAILED: a switch and a wall that scrolls, $$w"; exit 1; }; \
	done; \
	cmp check_store.txt check_nostore.txt || { echo "FAILED: a switch or a wall that scrolls is drawn as it was"; exit 1; }; \
	./hw_host mkmarks=check_marks.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_marks.wad > check_marks.m3u; \
	./hw_host $(CORE) check_marks.m3u $(MARKS_ARGS) out=check_msw $(SAME) press=$(MARKS_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, marks behind a body"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_marks.m3u $(MARKS_ARGS) out=check_mcmp \
	      $(SAME) press=$(MARKS_PRESS) prboom-renderer=$$r misses=0 against=check_msw \
	      bar=0 far=10 holes=0 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, marks behind a body"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^3$$' || { echo "FAILED: $$r compared too few frames"; exit 1; }; \
	done; \
	for m in near far; do \
	   ./hw_host mk$$m=check_$$m.wad; \
	   printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$m.wad > check_$$m.m3u; \
	   ./hw_host $(CORE) check_$$m.m3u $(FAR_ARGS) out=check_$$m $(SAME) press=$(FAR_PRESS) \
	      prboom-renderer=software 2>check.log | grep '^frame' >check_$$m.txt; \
	   grep -c . check_$$m.txt | grep -q '^18$$' || { cat check.log; echo "FAILED: a room far to the east, $$m"; exit 1; }; \
	done; \
	cmp check_near.txt check_far.txt || { echo "FAILED: walls far from the west of the map stop nothing"; exit 1; }; \
	./hw_host mkyard2=check_yard2.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_yard2.wad > check_yard2.m3u; \
	for w in store nostore; do \
	   x=; [ $$w = store ] || x="without=glCopyBufferSubData"; \
	   ./hw_host $(CORE) check_yard2.m3u $(YARD2_ARGS) out=check_$$w $(SAME) press=$(PORTAL_PRESS) \
	      prboom-renderer=es3 misses=0 $$x 2>check.log >check_$$w.txt \
	      || { cat check.log; echo "FAILED: a light that flashes under another sky, $$w"; exit 1; }; \
	done; \
	cmp check_store.txt check_nostore.txt || { echo "FAILED: a sky ends where it did before a light flashed"; exit 1; }; \
	for r in arb2 es2 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=900 $(SAME) prboom-renderer=$$r \
	      misses=0 kept=$(STORE_KEPT) 2>check.log >/dev/null \
	      || { cat check.log; echo "FAILED: $$r drew too little from the store"; exit 1; }; \
	done; \
	./hw_host mklights=check_lights.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_lights.wad > check_lights.m3u; \
	./hw_host $(CORE) check_lights.m3u frames=$(LONG) dump=$(LONG_DUMP) out=check_lsw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, dynamic lights"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   [ $$r = gl1 ] && x="far=$(LIGHT_FAR_GL1)" || x="far=$(LIGHT_FAR) kept=$(LIT_KEPT)"; \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_lights.m3u frames=$(LONG) dump=$(LONG_DUMP) out=check_lcmp \
	      $(SAME) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_lsw bar=0 $$x holes=8 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, dynamic lights"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^5$$' || { echo "FAILED: $$r compared too few frames"; exit 1; }; \
	done; \
	./hw_host mksink=$(IWAD)=check_sink.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_sink.wad > check_sink.m3u; \
	./hw_host $(CORE) check_sink.m3u frames=1812 dump=$(SINK_DUMP) out=check_ssw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, sunk sprites"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_sink.m3u frames=1812 dump=$(SINK_DUMP) out=check_scmp \
	      $(SAME) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_ssw bar=0 far=16 solid=$(SINK_SOLID) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, sunk sprites"; exit 1; }; \
	done; \
	for m in dim invuln cmap; do \
	   ./hw_host mk$$m=$(IWAD)=check_$$m.wad; \
	   printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$m.wad > check_$$m.m3u; \
	   case $$m in dim) x="$(DIM_ARGS)";; invuln) x="$(INVULN_ARGS)";; *) x="$(CMAP_ARGS)";; esac; \
	   ./hw_host $(CORE) check_$$m.m3u frames=1402 $$x out=check_isw $(SAME) \
	      prboom-renderer=software >/dev/null 2>check.log \
	      || { cat check.log; echo "FAILED: software reference, $$m"; exit 1; }; \
	   for r in gl1 arb2 es2 es3 es31 vulkan; do \
	      k=; [ $$m$$r = invulnvulkan ] && k="kept=$(INVULN_KEPT)"; \
	      [ $$m$$r = invulngl1 ] || [ $$m$$r = cmapgl1 ] && continue; \
	      VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_$$m.m3u frames=1402 $$x out=check_icmp \
	         $(SAME) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	         against=check_isw bar=0 $$k 2>check.log >check_cmp.txt \
	         || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, $$m"; exit 1; }; \
	   done; \
	done; \
	for b in none $(BUSY); do \
	   x="busy=$$b"; [ $$b = none ] && x=; \
	   ./hw_host $(CORE) $(IWAD) frames=1042 dump=$(BUSY_DUMP) out=check_busy $(SAME) \
	      prboom-renderer=es31 misses=0 $$x 2>check.log >check_cmp.txt \
	      || { cat check.log; echo "FAILED: ES3.1, frames the GPU is behind for: $$b"; exit 1; }; \
	   [ $$b = none ] && mv check_cmp.txt check_a.txt; \
	done; \
	cmp check_a.txt check_cmp.txt || { echo "FAILED: frames after the GPU was behind are not those without"; exit 1; }; \
	./hw_host $(CORE) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_nocore $(SAME) \
	   prboom-renderer=software 2>check.log >check_cmp.txt \
	   || { cat check.log; echo "FAILED: software reference, a context ES3 cannot use"; exit 1; }; \
	grep '^frame' check_cmp.txt > check_a.txt; \
	for r in es3 es31; do \
	   ./hw_host $(CORE) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_nocore $(SAME) \
	      prboom-renderer=$$r without=glMapBufferRange 2>check.log >check_cmp.txt \
	      || { cat check.log; echo "FAILED: $$r on a core context it cannot use"; exit 1; }; \
	   grep '^frame' check_cmp.txt | cmp - check_a.txt \
	      || { echo "FAILED: $$r on a core context it cannot use does not leave software to draw"; exit 1; }; \
	done; \
	mkdir -p check_hz; echo "uncapped_framerate 11" > check_hz/prboom.cfg; \
	printf '%s\n' "$(abspath $(IWAD))" > check_hz.m3u; \
	./hw_host $(CORE) check_hz.m3u frames=700 save=check_hz.state@690 press=$(HZ_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: a state at 120 Hz"; exit 1; }; \
	./hw_host $(CORE) check_hz.m3u frames=60 dump=50 load=check_hz.state@5 out=check_hsw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, a loaded state"; exit 1; }; \
	for r in gl1 es3 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_hz.m3u frames=60 dump=50 load=check_hz.state@5 out=check_hcmp \
	      $(SAME) prboom-renderer=$$r against=check_hsw bar=0 far=5 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, a loaded state at 120 Hz"; exit 1; }; \
	done; \
	./hw_host mkglow=check_glow.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_glow.wad > check_glow.m3u; \
	./hw_host $(CORE) check_glow.m3u frames=$(LONG) dump=$(LONG_DUMP) out=check_gsw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, glowing flats and walls"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   [ $$r = gl1 ] && x="$(GLOW_ARGS_GL1)" || x="$(GLOW_ARGS) kept=$(LIT_KEPT)"; \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_glow.m3u frames=$(LONG) dump=$(LONG_DUMP) out=check_gcmp \
	      $(SAME) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_gsw bar=0 $$x 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, glowing flats and walls"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^5$$' || { echo "FAILED: $$r compared too few frames"; exit 1; }; \
	done; \
	./hw_host mkvoxel=check_vox.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_vox.wad > check_vox.m3u; \
	./hw_host $(CORE) check_vox.m3u frames=$(LONG) dump=$(LONG_DUMP) out=check_vsw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, voxel models"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_vox.m3u frames=$(LONG) dump=$(LONG_DUMP) out=check_vcmp \
	      $(SAME) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_vsw bar=0 far=$(VOX_FAR) holes=8 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, voxel models"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^5$$' || { echo "FAILED: $$r compared too few frames"; exit 1; }; \
	done; \
	./hw_host mkslope=check_slope.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_slope.wad > check_slope.m3u; \
	./hw_host $(CORE) check_slope.m3u frames=402 dump=400 out=check_ssw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, slopes"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_slope.m3u frames=402 dump=400 out=check_scmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r misses=0 against=check_ssw \
	      bar=0 far=1 holes=3 solid=2 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, slopes"; exit 1; }; \
	   [ $$r = gl1 ] || awk '/store: /{ n = $$3 } END { exit n < 200 }' check.log \
	      || { cat check.log; echo "FAILED: $$r does not keep slopes in the store"; exit 1; }; \
	done; \
	for m in slab water; do \
	   ./hw_host mk$$m=check_$$m.wad; \
	   printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$m.wad > check_$$m.m3u; \
	   ./hw_host $(CORE) check_$$m.m3u frames=482 dump=$(SLAB_DUMP) out=check_bsw $(SAME) press=$(SLAB_PRESS) \
	      prboom-renderer=software >/dev/null 2>check.log \
	      || { cat check.log; echo "FAILED: software reference, $$m"; exit 1; }; \
	   for r in gl1 arb2 es2 es3 es31 vulkan; do \
	      VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_$$m.m3u frames=482 dump=$(SLAB_DUMP) out=check_bcmp \
	         $(SAME) press=$(SLAB_PRESS) prboom-renderer=$$r misses=0 against=check_bsw \
	         bar=0 far=3 holes=3 solid=2 2>check.log >check_cmp.txt \
	         || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, $$m"; exit 1; }; \
	      grep -c '^against' check_cmp.txt | grep -q '^4$$' || { echo "FAILED: $$r compared too few frames"; exit 1; }; \
	      [ $$r = gl1 ] || awk '/store: /{ n = $$3 } END { exit n < 250 }' check.log \
	         || { cat check.log; echo "FAILED: $$r does not keep $$m in the store"; exit 1; }; \
	   done; \
	done; \
	for w in 1 2 3; do \
	   rm -rf check_slab; mkdir check_slab; echo "filter_wall $$w" > check_slab/prboom.cfg; \
	   ./hw_host $(CORE) check_slab.m3u frames=482 dump=$(SLAB_DUMP) out=check_bsw $(SAME) press=$(SLAB_PRESS) \
	      prboom-renderer=software >/dev/null 2>check.log \
	      || { cat check.log; echo "FAILED: a 3D floor, walls smoothed"; exit 1; }; \
	done; rm -rf check_slab; \
	./hw_host mkblack=check_black.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_black.wad > check_black.m3u; \
	echo "usegamma 2" > check_black.prboom.cfg; \
	./hw_host $(CORE) check_black.m3u frames=332 dump=330 out=check_ksw $(BLACK_ARGS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, black over the view"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_black.m3u frames=332 dump=330 out=check_kcmp \
	      $(BLACK_ARGS) prboom-renderer=$$r misses=0 against=check_ksw \
	      far=5 holes=6 solid=20 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, black over the view"; exit 1; }; \
	done; \
	./hw_host mkcrowd=check_crowd.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_crowd.wad > check_crowd.m3u; \
	./hw_host $(CORE) check_crowd.m3u frames=402 dump=400 out=check_bsw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, a crowd"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_crowd.m3u frames=402 dump=400 out=check_bcmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r misses=0 against=check_bsw \
	      bar=0 far=$(CROWD_FAR) holes=6 solid=400 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, a crowd"; exit 1; }; \
	done; \
	printf '%s\n%s\n%s\n' "$(abspath $(IWAD))" check_sink.wad check_crowd.wad > check_horde.m3u; \
	for t in 1 2 4; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_horde.m3u frames=402 dump=$(CROWD_DUMP) out=check_bcmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=vulkan prboom-render_threads=$$t 2>check.log \
	      | grep '^frame' > check_horde_$$t.txt; \
	   cmp check_horde_1.txt check_horde_$$t.txt \
	      || { echo "FAILED: a crowd is drawn another way with $$t threads"; exit 1; }; \
	done; \
	grep -c . check_horde_4.txt | grep -q '^5$$' || { echo "FAILED: a crowd drew too few frames"; exit 1; }; \
	awk '/sprites: /{ n = $$3; m = $$7 } END { exit n < 2 || m < 1 }' check.log \
	   || { cat check.log; echo "FAILED: a crowd is not enough of one to be shared out"; exit 1; }; \
	./hw_host mkyard=check_yard.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_yard.wad > check_yard.m3u; \
	./hw_host $(CORE) check_yard.m3u frames=402 dump=400 out=check_ysw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, a yard"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_yard.m3u frames=402 dump=400 out=check_ycmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r misses=0 against=check_ysw \
	      bar=0 $(YARD_ARGS) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, a yard"; exit 1; }; \
	done; \
	./hw_host mkcourt=check_court.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_court.wad > check_court.m3u; \
	./hw_host $(CORE) check_court.m3u frames=402 dump=400 out=check_usw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, a court"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_court.m3u frames=402 dump=400 out=check_ucmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r misses=0 against=check_usw \
	      bar=0 $(COURT_ARGS) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, a court"; exit 1; }; \
	done; \
	./hw_host mkcourt2=check_court2.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_court2.wad > check_court2.m3u; \
	./hw_host $(CORE) check_court2.m3u frames=402 dump=400 out=check_usw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, a second court"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_court2.m3u frames=402 dump=400 out=check_ucmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r misses=0 against=check_usw \
	      bar=0 $(COURT2_ARGS) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, a second court"; exit 1; }; \
	   [ $$r = gl1 ] || [ $$r = arb2 ] || awk '/store: /{ n = $$3; m = $$8 } END { exit n < 1000 || m > 40 }' check.log \
	      || { cat check.log; echo "FAILED: $$r makes the store again for an animation"; exit 1; }; \
	done; \
	./hw_host mkfield=check_field.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_field.wad > check_field.m3u; \
	./hw_host $(CORE) check_field.m3u frames=402 dump=400 out=check_usw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, a field"; exit 1; }; \
	for r in arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_field.m3u frames=402 dump=400 out=check_ucmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r misses=0 against=check_usw \
	      bar=0 $(FIELD_ARGS) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, a field"; exit 1; }; \
	done; \
	./hw_host mkportal=check_portal.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_portal.wad > check_portal.m3u; \
	./hw_host $(CORE) check_portal.m3u frames=402 dump=400 out=check_psw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, sector portals"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_portal.m3u frames=402 dump=400 out=check_pcmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_psw bar=0 far=$(PORTAL_FAR) holes=8 solid=5 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, sector portals"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^1$$' || { echo "FAILED: $$r compared no frame"; exit 1; }; \
	done; \
	./hw_host mkportals=check_portals.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_portals.wad > check_portals.m3u; \
	./hw_host $(CORE) check_portals.m3u frames=402 dump=400 out=check_psw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, sector portals, six of them"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_portals.m3u frames=402 dump=400 out=check_pcmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_psw bar=0 far=$(PORTAL_FAR) holes=8 solid=5 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, sector portals, six of them"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^1$$' || { echo "FAILED: $$r compared no frame, six of them"; exit 1; }; \
	done; \
	for w in open open2; do \
	   ./hw_host mk$$w=check_$$w.wad; \
	   printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$w.wad > check_$$w.m3u; \
	   ./hw_host $(CORE) check_$$w.m3u frames=402 dump=400 out=check_psw_$$w $(SAME) press=$(PORTAL_PRESS) \
	      prboom-renderer=software >/dev/null 2>check.log \
	      || { cat check.log; echo "FAILED: software reference, windows under the sky"; exit 1; }; \
	done; \
	if ./hw_host $(CORE) check_open.m3u frames=402 dump=400 out=check_pcmp $(SAME) press=$(PORTAL_PRESS) \
	      prboom-renderer=software against=check_psw_open2 bar=0 solid=100 >/dev/null 2>&1; then \
	   echo "FAILED: a room under a window looks as deep however deep it is"; exit 1; fi; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_open.m3u frames=402 dump=400 out=check_pcmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_psw_open bar=0 far=$(PORTAL_FAR) holes=8 solid=5 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, windows under the sky"; exit 1; }; \
	done; \
	./hw_host mkhorizon=check_horizon.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_horizon.wad > check_horizon.m3u; \
	./hw_host $(CORE) check_horizon.m3u frames=402 dump=400 out=check_osw $(SAME) press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, horizons"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_horizon.m3u frames=402 dump=400 out=check_ocmp \
	      $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	      against=check_osw $(HORIZON_ARGS) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, horizons"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^1$$' || { echo "FAILED: $$r compared no frame"; exit 1; }; \
	done; \
	for m in hidden skies boxes boxes2 boxes3; do \
	   ./hw_host mk$$m=check_$$m.wad; \
	   printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$m.wad > check_$$m.m3u; \
	   ./hw_host $(CORE) check_$$m.m3u frames=402 dump=400 out=check_isw $(SAME) press=$(PORTAL_PRESS) \
	      prboom-renderer=software line=$(HIDDEN_LINE) >check_cmp.txt 2>check.log \
	      || { grep '^line' check_cmp.txt; cat check.log; echo "FAILED: software, two windows, $$m"; exit 1; }; \
	   for r in gl1 arb2 es2 es3 es31 vulkan; do \
	      VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_$$m.m3u frames=402 dump=400 out=check_icmp \
	         $(SAME) press=$(PORTAL_PRESS) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	         against=check_isw $(HIDDEN_ARGS) line=$(HIDDEN_LINE) 2>check.log >check_cmp.txt \
	         || { grep '^against\|^line' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, two windows, $$m"; exit 1; }; \
	      grep -c '^against' check_cmp.txt | grep -q '^1$$' || { echo "FAILED: $$r compared no frame"; exit 1; }; \
	   done; \
	done; \
	for m in step low tree ledge sunk void bars; do \
	   ./hw_host mk$$m=check_$$m.wad; \
	   printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$m.wad > check_$$m.m3u; \
	   ./hw_host $(CORE) check_$$m.m3u $(STEP_FRAMES) out=check_isw $(SAME) \
	      prboom-renderer=software >check_cmp.txt 2>check.log \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: software, the $$m map"; exit 1; }; \
	   for r in gl1 arb2 es2 es3 es31 vulkan; do \
	      VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_$$m.m3u $(STEP_FRAMES) out=check_icmp \
	         $(SAME) prboom-renderer=$$r prboom-render_threads=4 misses=0 \
	         against=check_isw $(STEP_ARGS) 2>check.log >check_cmp.txt \
	         || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, the $$m map"; exit 1; }; \
	      grep -c '^against' check_cmp.txt | grep -q '^7$$' || { echo "FAILED: $$r compared too few frames"; exit 1; }; \
	   done; \
	done; \
	./hw_host $(CORE) $(IWAD) frames=$(FLASH_FRAMES) dump=$(FLASH_DUMP) out=check_fsw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, palette flashes"; exit 1; }; \
	for r in gl1 es3 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(FLASH_FRAMES) dump=$(FLASH_DUMP) out=check_fcmp \
	      $(SAME) prboom-renderer=$$r misses=0 rows=1 \
	      against=check_fsw bar=0 far=$(FLASH_FAR) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, palette flashes"; exit 1; }; \
	done; \
	for a in 0 1; do \
	   ./hw_host $(CORE) $(IWAD) frames=$(MELT_FRAMES) dump=$(MELT_DUMP) out=check_msw $(SAME) press=$(MELT_PRESS) \
	      again=$$a prboom-renderer=software >/dev/null 2>check.log \
	      || { cat check.log; echo "FAILED: software reference, the melt (run-ahead $$a)"; exit 1; }; \
	   for r in gl1 arb2 es2 es3 es31 vulkan; do \
	      VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(MELT_FRAMES) dump=$(MELT_DUMP) out=check_mcmp \
	         $(SAME) press=$(MELT_PRESS) again=$$a prboom-renderer=$$r prboom-render_threads=4 misses=0 made=4 \
	         against=check_msw bar=0 far=$(MELT_FAR) 2>check.log >check_cmp.txt \
	         || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, the melt (run-ahead $$a)"; exit 1; }; \
	   done; \
	done; \
	./hw_host $(CORE) $(IWAD) frames=$(UI_FRAMES) dump=$(UI_DUMP) out=check_uisw $(SAME) press=$(UI_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference for the menu and automap"; exit 1; }; \
	for r in gl1 es3 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(UI_FRAMES) dump=$(UI_DUMP) out=check_ui \
	      $(SAME) press=$(UI_PRESS) prboom-renderer=$$r misses=0 held=$(UI_HELD) against=check_uisw far=4 2>check.log >check_ui.txt \
	      || { grep '^against' check_ui.txt; cat check.log; echo "FAILED: $$r with the menu and the automap"; exit 1; }; \
	done; \
	./hw_host $(CORE) $(IWAD) $(MAP_ARGS) out=check_uisw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference for a moving automap"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) $(MAP_ARGS) out=check_ui $(SAME) \
	      prboom-renderer=$$r misses=0 held=$(MAP_HELD) rows=$(MAP_ROWS) against=check_uisw bar=0 far=1 2>check.log >check_ui.txt \
	      || { grep '^against' check_ui.txt; cat check.log; echo "FAILED: $$r with a moving automap"; exit 1; }; \
	done; \
	rm -f check_set.st; ./hw_host $(CORE) $(IWAD) frames=480 press=$(PORTAL_PRESS),3@300,5@310,8@320,8@420 \
	   save=check_set.st@470 prboom-renderer=software >/dev/null 2>check.log \
	   && for r in software vulkan; do VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=300 press=$(PORTAL_PRESS) \
	      load=check_set.st@280 prboom-renderer=$$r >/dev/null 2>check.log || exit 1; done \
	   || { cat check.log; echo "FAILED: a state of a settings screen, loaded by another process"; exit 1; }; \
	./hw_host mkloft=check_loft.wad; printf '%s\n%s\n' "$(abspath $(IWAD))" check_loft.wad > check_loft.m3u; \
	./hw_host $(CORE) check_loft.m3u $(LOFT_ARGS) out=check_uisw $(SAME) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference for a hidden room"; exit 1; }; \
	for r in gl1 arb2 es2 es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_loft.m3u $(LOFT_ARGS) out=check_ui $(SAME) \
	      prboom-renderer=$$r misses=0 against=check_uisw bar=0 far=0 shade=0 2>check.log >check_ui.txt \
	      || { grep '^against' check_ui.txt; cat check.log; echo "FAILED: $$r has a hidden room on the automap"; exit 1; }; \
	   grep -q '^against' check_ui.txt || { echo "FAILED: $$r compared no frame"; exit 1; }; \
	   for s in 1 2; do \
	      VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) $(RANDOM_ARGS) random=$$s press=$(PORTAL_PRESS) \
	         prboom-renderer=$$r prboom-render_threads=4 misses=0 2>check.log >/dev/null \
	         || { cat check.log; echo "FAILED: $$r, random play $$s"; exit 1; }; \
	   done; \
	done; \
	./hw_host mkfade=check_fade.wad; printf '%s\n%s\n' "$(abspath $(IWAD))" check_fade.wad > check_fade.m3u; \
	for c in "24bits (truecolor)" 16bits; do \
	   ./hw_host $(CORE) check_fade.m3u $(FADE_ARGS) "prboom-color_format=$$c" out=check_uisw \
	      prboom-renderer=software >/dev/null 2>check.log \
	      || { cat check.log; echo "FAILED: software reference for a fading picture, $$c"; exit 1; }; \
	   for r in gl1 arb2 es2 es3 es31 vulkan; do \
	      VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_fade.m3u $(FADE_ARGS) "prboom-color_format=$$c" out=check_ui \
	         prboom-renderer=$$r misses=0 held=$(FADE_HELD) against=check_uisw bar=0 far=2 holes=8 solid=5 2>check.log >check_ui.txt \
	         || { grep '^against' check_ui.txt; cat check.log; echo "FAILED: $$r with a fading picture, $$c"; exit 1; }; \
	   done; \
	done; \
	./hw_host $(CORE) $(IWAD) $(HDR_ARGS) out=check_hsw $(HDR) \
	   prboom-renderer=software >check_hsw.txt 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, HDR"; exit 1; }; \
	./hw_host $(CORE) check_horizon.m3u frames=402 dump=400 out=check_hosw $(HDR) hdr=1 press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, HDR and horizons"; exit 1; }; \
	./hw_host $(CORE) check_skies.m3u frames=402 dump=400 out=check_hisw $(HDR) hdr=1 press=$(PORTAL_PRESS) \
	   prboom-renderer=software >/dev/null 2>check.log \
	   || { cat check.log; echo "FAILED: software reference, HDR and two windows"; exit 1; }; \
	for r in es3 es31 vulkan; do \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_skies.m3u frames=402 dump=400 out=check_hcmp \
	      $(HDR) hdr=1 press=$(PORTAL_PRESS) prboom-renderer=$$r misses=0 against=check_hisw \
	      $(HIDDEN_ARGS) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, HDR and two windows under the sky"; exit 1; }; \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) $(HDR_ARGS) out=check_hcmp $(HDR) \
	      prboom-renderer=$$r prboom-render_threads=4 misses=0 against=check_hsw \
	      bar=0 far=$(HDR_FAR) holes=16 solid=5 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, HDR"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^4$$' || { echo "FAILED: $$r compared too few HDR frames"; exit 1; }; \
	   VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_horizon.m3u frames=402 dump=400 out=check_hcmp \
	      $(HDR) hdr=1 press=$(PORTAL_PRESS) prboom-renderer=$$r misses=0 against=check_hosw \
	      $(HORIZON_ARGS) 2>check.log >check_cmp.txt \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, HDR and horizons"; exit 1; }; \
	done; \
	VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) $(IWAD) frames=$(FRAMES) out=check_hup $(HDR) hdr=1 \
	   prboom-renderer=vulkan misses=0 upscale=480x300 2>check.log >check_up.txt \
	   || { cat check.log; echo "FAILED: vulkan under the upscaler, HDR"; exit 1; }; \
	grep -q '^upscaler: $(FRAMES) frames with inputs, 0 ' check_up.txt \
	   || { echo "FAILED: HDR frames reached the upscaler without their inputs"; exit 1; }; \
	./hw_host $(CORE) $(IWAD) $(HDR_ARGS) out=check_hno $(HDR) prboom-renderer=es3 without=glDrawElements \
	   2>check.log >check_cmp.txt || { cat check.log; echo "FAILED: HDR, no renderer"; exit 1; }; \
	grep '^frame' check_hsw.txt > check_a.txt; grep '^frame' check_cmp.txt > check_b.txt; \
	cmp check_a.txt check_b.txt || { echo "FAILED: HDR with no renderer is not software's"; exit 1; }; \
	./hw_host $(CORE) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_hno $(HDR) hdr=1 prboom-renderer=es2 \
	   2>check.log | grep '^frame' > check_a.txt; \
	./hw_host $(CORE) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_hno $(SAME) prboom-renderer=es2 \
	   2>check.log | grep '^frame' > check_b.txt; \
	cmp check_a.txt check_b.txt || { echo "FAILED: ES2, which has no HDR, does not draw its 24-bit frame"; exit 1; }; \
	echo "hw_host: all renderers passed"

# Direct3D: the Windows core under Wine, on Mesa's software rasterizers,
# held up against the software renderer as the others are.  Direct3D 12
# is vkd3d-proton's, whose two DLLs are looked for beside the host: what
# Wine 9 has of its own does not take DXIL.
#
#   make platform=win CC=x86_64-w64-mingw32-gcc
#   make -C tests/hw_host check-d3d IWAD=freedoom1.wad VKD3D=/path/to/x64
MINGW  ?= x86_64-w64-mingw32-gcc
DLL    ?= ../../prboom_libretro.dll
VKD3D  ?= .
WINE   ?= env -i HOME="$$HOME" PATH="$$PATH" DISPLAY="$$DISPLAY" XAUTHORITY="$$XAUTHORITY" WINEPREFIX="$(abspath .)/check_wine" \
	WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=;d3d12,d3d12core=n,b" VK_ICD_FILENAMES=$(LVP)
D3D_FRAMES ?= 1550
D3D_DUMP   ?= 1260,1400,1540
# d3d9sm2 is Direct3D 9 on a device of shader model 2, which the host makes
# of Wine's and holds the core to (hw_host_d3d.c)
D3DS       ?= d3d9 d3d9sm2 d3d11 d3d12
# and its frames are held up against those of shader model 3, which were
# against software's: a channel was 1 away at most, in 25 of 256000 pixels
D3DSM2_ARGS ?= far=0 holes=0 solid=0 shade=0
D3DWINE     = $(WINE) $$e wine hw_host_d3d.exe $(DLL) $(IWAD) $(SAME)
D3DHOST     = $(D3DWINE) frames=$(D3D_FRAMES) dump=$(D3D_DUMP)
# the light of a dim room and a colormap, which each renderer has a shader
# of its own for
D3DLIGHT    = $(WINE) $$e wine hw_host_d3d.exe $(DLL)
D3DDIM_ARGS  ?= check_dim.m3u frames=602 dump=420,600 solid=5 shade=75
D3DCMAP_ARGS ?= check_cmap.m3u frames=802 dump=600,800 solid=40
D3DLIGHTS_ARGS ?= check_lights.m3u frames=2032 dump=1890,2030 far=$(LIGHT_FAR)
D3DGLOW_ARGS ?= check_glow.m3u frames=1892 dump=1260,1890 $(GLOW_ARGS)
D3DHIDDEN_ARGS ?= check_$$m.m3u frames=402 dump=400 press=$(PORTAL_PRESS) $(HIDDEN_ARGS)
D3DSTEP_ARGS ?= check_$$m.m3u $(STEP_FRAMES) $(STEP_ARGS)
D3DHDR_ARGS  ?= frames=902 dump=700,900 hdr=4 prboom-hdr_emissive=8x
D3DMELT     = $(D3DWINE) frames=$(MELT_FRAMES) dump=$(MELT_DUMP) press=$(MELT_PRESS)

hw_host_d3d.exe: hw_host.c hw_host_d3d.c hw_host_d3d.h
	$(MINGW) -O1 -g -Wall -W -Wno-unused-parameter -DHOST_D3D -I../../libretro/libretro-common/include \
	   -o $@ hw_host.c hw_host_d3d.c -ld3d9 -ld3d11 -ld3d12 -ldxguid -static-libgcc

# Going from one Hexen map to another: HEXEN=<its IWAD>, which is not free and
# not in the CI.  Where neither has a text to end with there were two melts,
# the first to a picture nothing had drawn: 2846 solid blocks unlike software's,
# which melted the old one into itself.  And in the first picture of the new map
# the eye was on its way there from the height it had in the old one: 1474.
# The melt's edge goes over the status bar, a pixel off here and there.
HEXEN      ?=
HUB_FRAMES ?= frames=402 press=3@100,8@140,8@180,8@220,4@250+230
check-hexen: hw_host
	@test -f "$(HEXEN)" || { echo "pass HEXEN=<path of hexen.wad>"; exit 2; }
	@set -e; for m in hub hub2; do \
	   if test $$m = hub; then d=310,320,330,340,350,360,400; n=7; b=9000; else d=286,288,290,291,292,293,294,295; n=8; b=0; fi; \
	   ./hw_host mk$$m=check_$$m.wad; \
	   printf '%s\n%s\n' "$(abspath $(HEXEN))" check_$$m.wad > check_$$m.m3u; \
	   ./hw_host $(CORE) check_$$m.m3u $(HUB_FRAMES) dump=$$d out=check_isw $(SAME) \
	      prboom-renderer=software >/dev/null 2>check.log \
	      || { cat check.log; echo "FAILED: software, $$m"; exit 1; }; \
	   for r in gl1 arb2 es2 es3 es31 vulkan; do \
	      VK_ICD_FILENAMES=$(LVP) ./hw_host $(CORE) check_$$m.m3u $(HUB_FRAMES) dump=$$d out=check_icmp \
	         $(SAME) prboom-renderer=$$r misses=0 against=check_isw bar=$$b far=2 holes=2 solid=20 2>check.log >check_cmp.txt \
	         || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r against the software renderer, $$m"; exit 1; }; \
	      test "$$(grep -c '^against' check_cmp.txt)" = $$n || { echo "FAILED: $$r compared too few frames"; exit 1; }; \
	   done; \
	done; echo "OK: from one Hexen map to another"

check-d3d: hw_host_d3d.exe
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@set -e; e=; for f in d3d12.dll d3d12core.dll; do \
	   [ $(VKD3D)/$$f -ef $$f ] || cp $(VKD3D)/$$f .; \
	done; \
	$(D3DHOST) out=check_dsw prboom-renderer=software >check_cmp.txt 2>check.log \
	   || { cat check.log; echo "FAILED: software reference under Wine"; exit 1; }; \
	$(D3DMELT) out=check_dmsw prboom-renderer=software >check_cmp.txt 2>check.log \
	   || { cat check.log; echo "FAILED: software reference under Wine, the melt"; exit 1; }; \
	for m in dim cmap lights glow hidden skies boxes boxes2 boxes3 step low tree ledge sunk void bars; do \
	   case $$m in lights|glow|hidden|skies|boxes*|step|low|tree|ledge|sunk|void|bars) x=check_$$m.wad;; *) x=$(IWAD)=check_$$m.wad;; esac; \
	   $(WINE) wine hw_host_d3d.exe mk$$m=$$x 2>check.log; \
	   printf '%s\n%s\n' "$(IWAD)" check_$$m.wad > check_$$m.m3u; \
	   case $$m in dim) x="$(D3DDIM_ARGS)";; cmap) x="$(D3DCMAP_ARGS)";; glow) x="$(D3DGLOW_ARGS)";; hidden|skies|boxes*) x="$(D3DHIDDEN_ARGS)";; step|low|tree|ledge|sunk|void|bars) x="$(D3DSTEP_ARGS)";; *) x="$(D3DLIGHTS_ARGS)";; esac; \
	   $(D3DLIGHT) $$x $(SAME) out=check_d$$m prboom-renderer=software >check_cmp.txt 2>check.log \
	      || { cat check.log; echo "FAILED: software reference under Wine, $$m"; exit 1; }; \
	done; \
	$(D3DLIGHT) $(IWAD) $(D3DHDR_ARGS) $(HDR) out=check_dhsw prboom-renderer=software >check_cmp.txt 2>check.log \
	   || { cat check.log; echo "FAILED: software reference under Wine, HDR"; exit 1; }; \
	for r in $(filter-out d3d9%,$(D3DS)); do \
	   $(D3DLIGHT) $(IWAD) $(D3DHDR_ARGS) $(HDR) out=check_dhcmp prboom-renderer=$$r misses=0 against=check_dhsw \
	      bar=0 far=$(HDR_FAR) holes=16 solid=5 >check_cmp.txt 2>check.log \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, HDR"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^2$$' || { cat check.log; echo "FAILED: $$r compared too few HDR frames"; exit 1; }; \
	done; \
	for r in $(D3DS); do \
	   k="kept=$(STORE_KEPT)"; e=; d=$$r; t=$(TEXELS); [ $$r != d3d11 ] || t=$(WIDE_TEXELS); \
	   case $$r in d3d9) k=;; d3d9sm2) k=; e=HOST_D3D9_SM2=1; d=d3d9;; esac; \
	   $(D3DHOST) out=check_dcmp prboom-renderer=$$d prboom-render_threads=4 \
	      misses=0 against=check_dsw bar=0 far=5 holes=6 rows=40 drawn=160 texels=$$t $$k >check_cmp.txt 2>check.log \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r"; exit 1; }; \
	   grep -c '^against' check_cmp.txt | grep -q '^3$$' || { cat check.log; echo "FAILED: $$r compared too few frames"; exit 1; }; \
	   [ $$r != d3d9sm2 ] || grep -q 'shader model 2' check.log || { cat check.log; echo "FAILED: $$r is not of shader model 2"; exit 1; }; \
	   [ $$r != d3d9 ] || grep -q 'shader model 3' check.log || { cat check.log; echo "FAILED: $$r is not of shader model 3"; exit 1; }; \
	   grep 'renderer, ' check.log || true; grep '^against' check_cmp.txt; \
	   $(D3DMELT) out=check_dmcmp prboom-renderer=$$d misses=0 against=check_dmsw bar=0 far=$(MELT_FAR) \
	      >check_cmp.txt 2>check.log \
	      || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, the melt"; exit 1; }; \
	   for m in dim cmap lights glow hidden skies boxes boxes2 boxes3 step low tree ledge sunk void bars; do \
	      case $$m in dim) x="$(D3DDIM_ARGS)";; cmap) x="$(D3DCMAP_ARGS)";; glow) x="$(D3DGLOW_ARGS)";; hidden|skies|boxes*) x="$(D3DHIDDEN_ARGS)";; step|low|tree|ledge|sunk|void|bars) x="$(D3DSTEP_ARGS)";; *) x="$(D3DLIGHTS_ARGS)";; esac; \
	      o=check_dicmp; a=check_d$$m; [ $$r = d3d9 ] && o=check_d9$$m; \
	      [ $${r}+$(filter d3d9,$(D3DS)) = d3d9sm2+d3d9 ] && a=check_d9$$m && x="$$x $(D3DSM2_ARGS)"; \
	      $(D3DLIGHT) $$x $(SAME) out=$$o prboom-renderer=$$d misses=0 against=$$a bar=0 \
	         >check_cmp.txt 2>check.log \
	         || { grep '^against' check_cmp.txt; cat check.log; echo "FAILED: $$r, $$m"; exit 1; }; \
	   done; \
	done; \
	echo "hw_host: Direct3D passed"

# deko3d: there is no Switch here, so the library is a stand-in
# (deko3d/dksim.h) that holds the renderer to deko3d's rules, runs the
# shaders' own Switch machine code and draws what comes of it, for a
# frontend that goes about frames as RetroArch's deko3d driver does.  The
# frames are held up against the software renderer as the others are.
#
#   make HAVE_HW_DEKO3D=1 DEKO3D_HEADERS=tests/hw_host/deko3d
#   make -C tests/hw_host check-deko3d IWAD=freedoom1.wad
DK        = ./hw_host_dk $(CORE)
DKREN     = prboom-renderer=deko3d misses=0
# where the index stands still for a fast-forward, frames are shown again,
# there are one to four of them in flight and the GPU is late, or later
# than the renderer has slots for: nothing is written that is still read
DK_PACES ?= FRAMES=1 FRAMES=3 FRAMES=4 SKIP=4 SKIP=50 DUPE=1 DUPE=2 LAG=0 LAG=9 \
	"FRAMES=3 HOST_DK_SKIP=5 HOST_DK_LAG=3" "SKIP=3 HOST_DK_DUPE=1" "SKIP=50 HOST_DK_DUPE=1" \
	"DUPE=8 HOST_DK_FRAMES=3" TURN=1 "TURN=1 HOST_DK_DUPE=2" "TURN=1 HOST_DK_FRAMES=4 HOST_DK_LAG=9" \
	"TURN=1 HOST_DK_SKIP=3 HOST_DK_DUPE=1"

hw_host_dk: hw_host.c hw_host_dk.c hw_host_dk.h deko3d/dksim.c deko3d/dksim.h deko3d/maxwell.c deko3d/maxwell.h
	$(CC) $(filter-out -DHOST_VULKAN,$(CFLAGS)) -O3 -DHOST_DEKO3D -Ideko3d -rdynamic -o $@ \
	   hw_host.c hw_host_dk.c deko3d/dksim.c deko3d/maxwell.c -ldl -lEGL -lm

check-deko3d: hw_host_dk
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@set -e; DK="$(DK)"; \
	pair() { \
	   what=$$1; vars=$$2; content=$$3; limits=$$4; shift 4; \
	   env $$vars $$DK $$content "$$@" out=check_ksw $(SAME) prboom-renderer=software >check_a.txt 2>check.log \
	      || { cat check.log; echo "FAILED: software reference, $$what"; exit 1; }; \
	   env $$vars $$DK $$content "$$@" out=check_kcmp $(SAME) $(DKREN) prboom-render_threads=4 \
	      against=check_ksw $$limits >check_cmp.txt 2>check.log \
	      || { grep '^against\|^deko3d' check_cmp.txt; cat check.log; echo "FAILED: deko3d, $$what"; exit 1; }; \
	   [ $$(grep -c '^against' check_cmp.txt) = $$(grep -c '^frame' check_a.txt) ] \
	      || { echo "FAILED: deko3d compared too few frames, $$what"; exit 1; }; \
	   grep '^deko3d' check_cmp.txt | sed "s|^deko3d|deko3d, $$what|"; \
	}; \
	pair "the demos" A= $(IWAD) "bar=0 far=5 holes=6 rows=40 drawn=160 texels=$(TEXELS) kept=$(STORE_KEPT)" frames=$(LONG) dump=$(LONG_DUMP); \
	for a in 0 1; do \
	   pair "the melt (run-ahead $$a)" HOST_DK_ALL=200 $(IWAD) "bar=0 far=$(MELT_FAR)" \
	      frames=$(MELT_FRAMES) dump=$(MELT_DUMP) press=$(MELT_PRESS) again=$$a; \
	done; \
	pair "the menu and the automap" A= $(IWAD) far=4 frames=$(UI_FRAMES) dump=$(UI_DUMP) press=$(UI_PRESS); \
	pair "palette flashes" A= $(IWAD) "bar=0 far=$(FLASH_FAR) rows=1" frames=$(FLASH_FRAMES) dump=$(FLASH_DUMP); \
	$(DK) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_kscale $(DKREN) prboom-hw_scale=3 2>check.log \
	   | grep -q '^frame' || { cat check.log; echo "FAILED: deko3d at 3x"; exit 1; }; \
	./hw_host_dk mklights=check_lights.wad; ./hw_host_dk mkglow=check_glow.wad; \
	./hw_host_dk mkvoxel=check_vox.wad; ./hw_host_dk mkportal=check_portal.wad; \
	./hw_host_dk mkhorizon=check_horizon.wad; ./hw_host_dk mkhidden=check_hidden.wad; ./hw_host_dk mkskies=check_skies.wad; \
	for m in boxes boxes2 boxes3 step low tree ledge sunk void bars; do ./hw_host_dk mk$$m=check_$$m.wad; done; \
	for m in dim invuln cmap; do ./hw_host_dk mk$$m=$(IWAD)=check_$$m.wad; done; \
	for m in lights glow vox portal horizon hidden skies boxes boxes2 boxes3 step low tree ledge sunk void bars dim invuln cmap; do \
	   printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$m.wad > check_$$m.m3u; \
	done; \
	pair "dynamic lights" A= check_lights.m3u "bar=0 far=$(LIGHT_FAR) holes=8 kept=$(LIT_KEPT)" frames=$(LONG) dump=$(LONG_DUMP); \
	pair "glowing flats and walls" A= check_glow.m3u "bar=0 $(GLOW_ARGS) kept=$(LIT_KEPT)" \
	   frames=$(LONG) dump=$(LONG_DUMP); \
	pair "voxel models" A= check_vox.m3u "bar=0 far=$(VOX_FAR) holes=8" frames=$(LONG) dump=$(LONG_DUMP); \
	pair "sector portals" A= check_portal.m3u "bar=0 far=$(PORTAL_FAR) holes=8 solid=5" frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "horizons" A= check_horizon.m3u "bar=0 $(HORIZON_ARGS)" frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "two windows under the sky" A= check_hidden.m3u "$(HIDDEN_ARGS)" frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "two windows under a skybox" A= check_skies.m3u "$(HIDDEN_ARGS)" frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for the far half" A= check_boxes.m3u "$(HIDDEN_ARGS)" frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for the near half" A= check_boxes2.m3u "$(HIDDEN_ARGS)" frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for a low near half" A= check_boxes3.m3u "$(HIDDEN_ARGS)" frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a sky step and a flash" A= check_step.m3u "$(STEP_ARGS)" $(STEP_FRAMES); \
	pair "an eye at the floor" A= check_low.m3u "$(STEP_ARGS)" $(STEP_FRAMES); \
	pair "a leg and a tree" A= check_tree.m3u "$(STEP_ARGS)" $(STEP_FRAMES); \
	pair "feet over a ledge" A= check_ledge.m3u "$(STEP_ARGS)" $(STEP_FRAMES); \
	pair "water under the sky" A= check_sunk.m3u "$(STEP_ARGS)" $(STEP_FRAMES); \
	pair "a wall by itself" A= check_void.m3u "$(STEP_ARGS)" $(STEP_FRAMES); \
	pair "a grate at the eye" A= check_bars.m3u "$(STEP_ARGS)" $(STEP_FRAMES); \
	pair "a dim room" A= check_dim.m3u bar=0 frames=1402 $(DIM_ARGS); \
	pair "invulnerability" A= check_invuln.m3u "bar=0 kept=$(INVULN_KEPT)" frames=1402 $(INVULN_ARGS); \
	pair "a colormap" A= check_cmap.m3u bar=0 frames=1402 $(CMAP_ARGS); \
	for p in $(DK_PACES); do \
	   pair "HOST_DK_$$p" "HOST_DK_$$p" $(IWAD) "bar=0 far=5" frames=1402 dump=1260,1400; \
	done; \
	HOST_DK_SKIP=4 HOST_DK_LAG=9 $(DK) $(IWAD) frames=900 $(SAME) $(DKREN) >check_cmp.txt 2>check.log \
	   || { cat check.log; echo "FAILED: deko3d with the GPU far behind"; exit 1; }; \
	pair "the context lost" A= $(IWAD) "bar=0 far=5" frames=1402 dump=1260,1400 lose=1200; \
	$(DK) $(IWAD) frames=$(FRAMES) driver=deko3d misses=0 2>&1 | grep -q 'prboom: deko3d renderer:' \
	   || { echo "FAILED: Auto on a deko3d frontend did not draw with deko3d"; exit 1; }; \
	HOST_DK_NONE=1 $(DK) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_kno $(SAME) prboom-renderer=deko3d \
	   2>check.log | grep '^frame' > check_a.txt; \
	$(DK) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_kno $(SAME) prboom-renderer=software \
	   2>check.log | grep '^frame' > check_b.txt; \
	cmp check_a.txt check_b.txt || { echo "FAILED: deko3d that cannot start does not leave software to draw"; exit 1; }; \
	echo "hw_host: deko3d passed"

# Metal: there is no Mac here, so Metal and the Objective-C runtime are a
# stand-in (metal/mtlsim.h) that holds the renderer to Metal's rules and
# draws by running the shaders: metal/air_native.py makes this machine's
# code of the AIR in src/hw/air, the bytes the core hands to Metal.  The
# frontend goes about frames as RetroArch's Metal driver does, and the
# frames are held up against the software renderer as the others are.
# x86-64 only; needs clang and llvm-dis.  On a Mac the same host runs on
# Metal itself: check-metal-mac.
#
#   make HAVE_HW_METAL=1 METAL_HEADERS=tests/hw_host/metal
#   make -C tests/hw_host check-metal IWAD=freedoom1.wad
CLANG    ?= clang
MTL       = ./hw_host_mtl $(CORE)
MTLREN    = prboom-renderer=metal misses=0
AIR_SRC   = $(wildcard ../../src/hw/air/*.h)
AIR_OBJ   = $(patsubst ../../src/hw/air/%.h,metal/native/%.o,$(AIR_SRC))
# where the index stands still for a fast-forward, the frontend has one to
# four indices, and the GPU is late, or later than the renderer has slots
# for: nothing is written that is still read
MTL_PACES ?= FRAMES=1 FRAMES=2 FRAMES=4 SKIP=4 SKIP=50 LAG=0 LAG=3 LAG=9 "SKIP=3 HOST_MTL_LAG=9"
# and where the frontend draws from a picture only when its index has come
# round again: it has to be the picture that was handed over.  Every
# frame is drawn and looked at for these, so they are short
MTL_LATE  ?= LATE=1 "LATE=1 HOST_MTL_FRAMES=1" "LATE=1 HOST_MTL_FRAMES=4 HOST_MTL_SKIP=3"

metal/native/air_native.c: metal/air_native.py $(AIR_SRC)
	@mkdir -p metal/native
	python3 metal/air_native.py metal/native $(AIR_SRC)

metal/native/%.o: metal/native/air_native.c
	$(CLANG) -O2 -w -c -x ir metal/native/$*.ll -o $@

hw_host_mtl: hw_host.c hw_host_mtl.c hw_host_mtl.h metal/mtlsim.c metal/mtlsim.h metal/native/air_native.c $(AIR_OBJ)
	$(CC) $(filter-out -DHOST_VULKAN,$(CFLAGS)) -O3 -DHOST_METAL -DHOST_MTLSIM -isystem metal -Imetal -rdynamic -o $@ \
	   hw_host.c hw_host_mtl.c metal/mtlsim.c metal/native/air_native.c $(AIR_OBJ) -ldl -lEGL -lm

check-metal: hw_host_mtl
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@set -e; MTL="$(MTL)"; \
	pair() { \
	   what=$$1; vars=$$2; content=$$3; limits=$$4; mode=$$5; shift 5; \
	   if [ $$mode = hdr ]; then set -- "$$@" $(HDR); else set -- "$$@" $(SAME); fi; \
	   env $$vars $$MTL $$content "$$@" out=check_msw prboom-renderer=software >check_a.txt 2>check.log \
	      || { cat check.log; echo "FAILED: software reference, $$what"; exit 1; }; \
	   env $$vars $$MTL $$content "$$@" out=check_mcmp $(MTLREN) prboom-render_threads=4 \
	      against=check_msw $$limits >check_cmp.txt 2>check.log \
	      || { grep '^against\|^metal' check_cmp.txt; cat check.log; echo "FAILED: Metal, $$what"; exit 1; }; \
	   [ $$(grep -c '^against' check_cmp.txt) = $$(grep -c '^frame' check_a.txt) ] \
	      || { echo "FAILED: Metal compared too few frames, $$what"; exit 1; }; \
	   grep '^metal' check_cmp.txt | sed "s|^metal|Metal, $$what|"; \
	}; \
	pair "the demos" A= $(IWAD) "bar=0 far=5 holes=6 rows=40 drawn=160 kept=$(STORE_KEPT)" same frames=$(LONG) dump=$(LONG_DUMP); \
	pair "a slow GPU the frontend waits for" "HOST_MTL_THROTTLE=1 HOST_MTL_LAG=9" $(IWAD) \
	   "bar=0 far=5 holes=6 kept=$(STORE_KEPT)" same frames=1402 dump=1260,1400; \
	pair "the demos, depth not in tile memory" MTLSIM_TILED=0 $(IWAD) "bar=0 far=5 holes=6" same frames=1402 dump=1260,1400; \
	for a in 0 1; do \
	   pair "the melt (run-ahead $$a)" HOST_MTL_ALL=200 $(IWAD) "bar=0 far=$(MELT_FAR)" same \
	      frames=$(MELT_FRAMES) dump=$(MELT_DUMP) press=$(MELT_PRESS) again=$$a; \
	done; \
	pair "the menu and the automap" A= $(IWAD) far=4 same frames=$(UI_FRAMES) dump=$(UI_DUMP) press=$(UI_PRESS); \
	pair "palette flashes" A= $(IWAD) "bar=0 far=$(FLASH_FAR) rows=1" same frames=$(FLASH_FRAMES) dump=$(FLASH_DUMP); \
	$(MTL) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_mscale $(MTLREN) prboom-hw_scale=3 2>check.log \
	   | grep -q '^frame' || { cat check.log; echo "FAILED: Metal at 3x"; exit 1; }; \
	./hw_host_mtl mklights=check_lights.wad; ./hw_host_mtl mkglow=check_glow.wad; \
	./hw_host_mtl mkvoxel=check_vox.wad; ./hw_host_mtl mkportal=check_portal.wad; \
	./hw_host_mtl mkhorizon=check_horizon.wad; ./hw_host_mtl mkhidden=check_hidden.wad; ./hw_host_mtl mkskies=check_skies.wad; \
	for m in boxes boxes2 boxes3 step low tree ledge sunk void bars; do ./hw_host_mtl mk$$m=check_$$m.wad; done; \
	for m in dim invuln cmap; do ./hw_host_mtl mk$$m=$(IWAD)=check_$$m.wad; done; \
	for m in lights glow vox portal horizon hidden skies boxes boxes2 boxes3 step low tree ledge sunk void bars dim invuln cmap; do \
	   printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$m.wad > check_$$m.m3u; \
	done; \
	pair "dynamic lights" A= check_lights.m3u "bar=0 far=$(LIGHT_FAR) holes=8 kept=$(LIT_KEPT)" same frames=$(LONG) dump=$(LONG_DUMP); \
	pair "glowing flats and walls" A= check_glow.m3u "bar=0 $(GLOW_ARGS) kept=$(LIT_KEPT)" same \
	   frames=$(LONG) dump=$(LONG_DUMP); \
	pair "voxel models" A= check_vox.m3u "bar=0 far=$(VOX_FAR) holes=8" same frames=$(LONG) dump=$(LONG_DUMP); \
	pair "sector portals" A= check_portal.m3u "bar=0 far=$(PORTAL_FAR) holes=8 solid=5" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "horizons" A= check_horizon.m3u "bar=0 $(HORIZON_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "two windows under the sky" A= check_hidden.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "two windows under a skybox" A= check_skies.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for the far half" A= check_boxes.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for the near half" A= check_boxes2.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for a low near half" A= check_boxes3.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a sky step and a flash" A= check_step.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "an eye at the floor" A= check_low.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "a leg and a tree" A= check_tree.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "feet over a ledge" A= check_ledge.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "water under the sky" A= check_sunk.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "a wall by itself" A= check_void.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "a grate at the eye" A= check_bars.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "a dim room" A= check_dim.m3u bar=0 same frames=1402 $(DIM_ARGS); \
	pair "invulnerability" A= check_invuln.m3u "bar=0 kept=$(INVULN_KEPT)" same frames=1402 $(INVULN_ARGS); \
	pair "a colormap" A= check_cmap.m3u bar=0 same frames=1402 $(CMAP_ARGS); \
	pair "HDR" A= $(IWAD) "bar=0 far=$(HDR_FAR) holes=16 solid=5" hdr $(HDR_ARGS); \
	pair "HDR and horizons" A= check_horizon.m3u "$(HORIZON_ARGS)" hdr frames=402 dump=400 hdr=1 press=$(PORTAL_PRESS); \
	pair "HDR and a melt" HOST_MTL_ALL=200 $(IWAD) "bar=0 far=$(MELT_FAR)" hdr hdr=1 \
	   frames=$(MELT_FRAMES) dump=$(MELT_DUMP) press=$(MELT_PRESS); \
	for p in $(MTL_PACES); do \
	   pair "HOST_MTL_$$p" "HOST_MTL_$$p" $(IWAD) "bar=0 far=5" same frames=1402 dump=1260,1400; \
	done; \
	for p in $(MTL_LATE); do \
	   pair "HOST_MTL_$$p" "HOST_MTL_$$p" $(IWAD) "bar=0 far=20 holes=30" same frames=422 dump=400,420; \
	   grep -q ' [1-9][0-9]* pictures held' check_cmp.txt \
	      || { echo "FAILED: Metal, HOST_MTL_$$p held no picture to what it was"; exit 1; }; \
	done; \
	pair "HDR, HOST_MTL_LATE=1" HOST_MTL_LATE=1 $(IWAD) "bar=0 far=20 holes=30" hdr frames=422 dump=400,420 hdr=1; \
	HOST_MTL_SKIP=4 HOST_MTL_LAG=9 $(MTL) $(IWAD) frames=900 $(SAME) $(MTLREN) >check_cmp.txt 2>check.log \
	   || { cat check.log; echo "FAILED: Metal with the GPU far behind"; exit 1; }; \
	pair "the context lost" A= $(IWAD) "bar=0 far=5" same frames=1402 dump=1260,1400 lose=1200; \
	$(MTL) $(IWAD) frames=$(FRAMES) driver=metal misses=0 2>&1 | grep -q 'prboom: Metal renderer:' \
	   || { echo "FAILED: Auto on a Metal frontend did not draw with Metal"; exit 1; }; \
	HOST_MTL_NONE=1 $(MTL) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_mno $(SAME) prboom-renderer=metal \
	   2>check.log | grep '^frame' > check_a.txt; \
	$(MTL) $(IWAD) frames=$(FRAMES) dump=$(DUMP) out=check_mno $(SAME) prboom-renderer=software \
	   2>check.log | grep '^frame' > check_b.txt; \
	cmp check_a.txt check_b.txt || { echo "FAILED: Metal that cannot start does not leave software to draw"; exit 1; }; \
	echo "hw_host: Metal passed"

# On a Mac: the same host on Metal itself, with its API validation on,
# which ends the run where the renderer breaks a rule.  This is where it
# shows whether Apple's Metal takes the AIR.  77: the machine has no
# Metal device, and nothing was drawn.
# Every pair is run and those that failed are named at the end: a turn on
# a Mac is waited for.
#
#   make platform=osx
#   make -C tests/hw_host check-metal-mac IWAD=freedoom1.wad
CORE_MAC ?= ../../prboom_libretro.dylib
MTLMAC    = env MTL_DEBUG_LAYER=1 ./hw_host_mtl_mac $(CORE_MAC)

hw_host_mtl_mac: hw_host.c hw_host_mtl.c hw_host_mtl.h
	$(CC) $(filter-out -DHOST_VULKAN,$(CFLAGS)) -DHOST_METAL -o $@ hw_host.c hw_host_mtl.c \
	   -framework Metal -framework Foundation -lobjc -lm

check-metal-mac: hw_host_mtl_mac
	@test -f $(IWAD) || { echo "no IWAD at $(IWAD); pass IWAD=<path>"; exit 2; }
	@set -e; MTL="$(MTLMAC)"; bad=; \
	pair() { \
	   what=$$1; vars=$$2; content=$$3; limits=$$4; mode=$$5; shift 5; \
	   if [ $$mode = hdr ]; then set -- "$$@" $(HDR); else set -- "$$@" $(SAME); fi; \
	   env $$vars $$MTL $$content "$$@" out=check_msw prboom-renderer=software >check_a.txt 2>check.log \
	      || { tail -8 check.log; echo "FAILED: software reference, $$what"; bad="$$bad [$$what]"; return 0; }; \
	   rc=0; env $$vars $$MTL $$content "$$@" out=check_mcmp $(MTLREN) prboom-render_threads=4 \
	      against=check_msw $$limits >check_cmp.txt 2>check.log || rc=$$?; \
	   if [ $$rc = 77 ]; then echo "no Metal device here: nothing was drawn"; exit 77; fi; \
	   [ $$rc = 0 ] || { grep '^against\|^metal' check_cmp.txt; tail -8 check.log; \
	      echo "FAILED: Metal, $$what"; bad="$$bad [$$what]"; return 0; }; \
	   [ $$(grep -c '^against' check_cmp.txt) = $$(grep -c '^frame' check_a.txt) ] \
	      || { tail -8 check.log; echo "FAILED: Metal compared too few frames, $$what"; bad="$$bad [$$what]"; return 0; }; \
	   grep '^metal' check_cmp.txt | sed "s|^metal|Metal, $$what|"; \
	}; \
	pair "the demos" A= $(IWAD) "bar=0 far=5 holes=6 rows=40 drawn=160 kept=$(STORE_KEPT)" same frames=$(LONG) dump=$(LONG_DUMP); \
	pair "the melt" A= $(IWAD) "bar=0 far=$(MELT_FAR)" same frames=$(MELT_FRAMES) dump=$(MELT_DUMP) press=$(MELT_PRESS); \
	pair "the menu and the automap" A= $(IWAD) far=4 same frames=$(UI_FRAMES) dump=$(UI_DUMP) press=$(UI_PRESS); \
	./hw_host_mtl_mac mklights=check_lights.wad; ./hw_host_mtl_mac mkhorizon=check_horizon.wad; \
	./hw_host_mtl_mac mkhidden=check_hidden.wad; ./hw_host_mtl_mac mkskies=check_skies.wad; \
	for m in boxes boxes2 boxes3 step low tree ledge sunk void bars; do ./hw_host_mtl_mac mk$$m=check_$$m.wad; done; \
	for m in lights horizon hidden skies boxes boxes2 boxes3 step low tree ledge sunk void bars; do printf '%s\n%s\n' "$(abspath $(IWAD))" check_$$m.wad > check_$$m.m3u; done; \
	pair "dynamic lights" A= check_lights.m3u "bar=0 far=$(LIGHT_FAR) holes=8 kept=$(LIT_KEPT)" same frames=$(LONG) dump=$(LONG_DUMP); \
	pair "horizons" A= check_horizon.m3u "bar=0 $(HORIZON_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "two windows under the sky" A= check_hidden.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "two windows under a skybox" A= check_skies.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for the far half" A= check_boxes.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for the near half" A= check_boxes2.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a skybox for a low near half" A= check_boxes3.m3u "$(HIDDEN_ARGS)" same frames=402 dump=400 press=$(PORTAL_PRESS); \
	pair "a sky step and a flash" A= check_step.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "an eye at the floor" A= check_low.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "a leg and a tree" A= check_tree.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "feet over a ledge" A= check_ledge.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "water under the sky" A= check_sunk.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "a wall by itself" A= check_void.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "a grate at the eye" A= check_bars.m3u "$(STEP_ARGS)" same $(STEP_FRAMES); \
	pair "HDR" A= $(IWAD) "bar=0 far=$(HDR_FAR) holes=16 solid=5" hdr $(HDR_ARGS); \
	pair "HDR and a melt" A= $(IWAD) "bar=0 far=$(MELT_FAR)" hdr hdr=1 \
	   frames=$(MELT_FRAMES) dump=$(MELT_DUMP) press=$(MELT_PRESS); \
	for p in SKIP=4 LATE=1 "LATE=1 HOST_MTL_FRAMES=1"; do \
	   pair "HOST_MTL_$$p" "HOST_MTL_$$p" $(IWAD) "bar=0 far=5" same frames=1402 dump=1260,1400; \
	done; \
	pair "the context lost" A= $(IWAD) "bar=0 far=5" same frames=1402 dump=1260,1400 lose=1200; \
	[ -z "$$bad" ] || { echo "FAILED on Metal:$$bad"; exit 1; }; \
	echo "hw_host: Metal passed, on Metal"

# the same under a sanitizer, with a core built the same way
check-metal-san:
	@rm -f hw_host_mtl; $(MAKE) hw_host_mtl SAN=$(SAN) IWAD=$(IWAD)
	@set -e; ./hw_host_mtl mklights=check_lights.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_lights.wad > check_lights.m3u; \
	for x in "HOST_MTL_LAG=2 $(MTL) check_lights.m3u frames=1262 dump=1260 lose=700" \
	   "HOST_MTL_ALL=200 $(MTL) $(IWAD) frames=242 dump=240 press=$(MELT_PRESS)"; do \
	   $(SAN_ENV) $$x out=check_msan $(SAME) $(MTLREN) prboom-render_threads=4 \
	      >check_cmp.txt 2>check.log || { tail -40 check.log; echo "FAILED: Metal, $(SAN)"; exit 1; }; \
	done; rm -f hw_host_mtl; \
	echo "hw_host: Metal passed, $(SAN)"

# the same under a sanitizer, with a core built the same way: the demos
# with their lights, a melt, and a context that goes and comes back
SAN_ENV ?= env ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
check-deko3d-san:
	@rm -f hw_host_dk; $(MAKE) hw_host_dk SAN=$(SAN) IWAD=$(IWAD)
	@set -e; ./hw_host_dk mklights=check_lights.wad; \
	printf '%s\n%s\n' "$(abspath $(IWAD))" check_lights.wad > check_lights.m3u; \
	for x in "HOST_DK_LAG=2 $(DK) check_lights.m3u frames=1262 dump=1260 lose=700" \
	   "HOST_DK_ALL=200 $(DK) $(IWAD) frames=242 dump=240 press=$(MELT_PRESS)"; do \
	   $(SAN_ENV) $$x out=check_ksan $(SAME) $(DKREN) prboom-render_threads=4 \
	      >check_cmp.txt 2>check.log || { tail -40 check.log; echo "FAILED: deko3d, $(SAN)"; exit 1; }; \
	done; rm -f hw_host_dk; \
	echo "hw_host: deko3d passed, $(SAN)"

clean:
	rm -rf metal/native
	rm -f hw_host hw_host_dk hw_host_mtl hw_host_mtl_mac hw_host_d3d.exe d3d12.dll d3d12core.dll check_*.ppm check_*.txt check.log check_nopnames.wad \
	   check_sink.wad check_sink.m3u check_dim.wad check_dim.m3u \
	   check_invuln.wad check_invuln.m3u check_cmap.wad check_cmap.m3u check_hz.m3u check_hz.state \
	   check_lights.wad check_lights.m3u check_glow.wad check_glow.m3u \
	   check_fade.wad check_fade.m3u check_vox.wad check_vox.m3u check_portal.wad check_portal.m3u check_slope.wad check_slope.m3u \
	   check_switch.wad check_switch.m3u check_slab.wad check_slab.m3u check_water.wad check_water.m3u \
	   check_crowd.wad check_crowd.m3u check_horde.m3u check_black.wad check_black.m3u check_black.prboom.cfg check_yard.wad check_yard.m3u check_yard2.wad check_yard2.m3u check_marks.wad check_marks.m3u check_near.wad check_near.m3u check_far.wad check_far.m3u check_court.wad check_court.m3u check_court2.wad check_court2.m3u check_field.wad check_field.m3u check_open.wad check_open.m3u check_open2.wad check_open2.m3u \
	   check_portals.wad check_portals.m3u \
	   check_horizon.wad check_horizon.m3u check_hidden.wad check_hidden.m3u check_skies.wad check_skies.m3u check_boxes*.wad check_boxes*.m3u check_step.wad check_step.m3u check_low.wad check_low.m3u check_tree.wad check_tree.m3u check_ledge.wad check_ledge.m3u check_sunk.wad check_sunk.m3u check_void.wad check_void.m3u check_bars.wad check_bars.m3u check_loft.wad check_loft.m3u check_set.st check_hub.wad check_hub.m3u check_hub2.wad check_hub2.m3u
	rm -rf check_wine check_switch check_fade check_sink check_dim check_invuln check_cmap check_hz check_nopnames check_lights check_glow check_vox check_portal check_horizon check_slope check_slab check_water check_crowd check_yard check_yard2 check_marks check_near check_far check_court check_court2 check_field check_open check_open2 check_portals check_hidden check_skies check_boxes check_boxes2 check_boxes3 check_step check_low check_tree check_ledge check_sunk check_void check_bars check_loft

.PHONY: all check check-hexen check-d3d check-deko3d check-deko3d-san check-metal check-metal-san check-metal-mac clean
