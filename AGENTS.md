# AGENTS.md

Instructions for anyone, human or agent, changing libretro-prboom.
Read the section that covers the code you touch before touching it.

## Ground rules

- **C89 that Visual C++ 2005 compiles, in every file.** The buildbot
  builds with it, and one line it does not know stops the whole build.
  That is any `.c` or `.h`, old ones too, and any change however small:
  - every declaration at the top of its block, before the first
    statement. A `const int n = ...;` after an `if` is an error there and
    not a word from gcc: put it above, or open a block for it;
  - no declaration in a `for`, no `{ .field = x }` or `(type){ x }`, no
    array of variable length, no `__func__`; `INLINE`, not `inline`;
  - no variable named `near`, `far` or `small`, which windows.h defines;
  - `/* */` comments in new code.
  Run `tools/msvc_c89.sh` before every commit, and again with
  `CC=i686-w64-mingw32-gcc`. It compiles all that build compiles, takes
  seconds, and fails on these; CI runs it first. gcc's own build passing
  says nothing about this.
- **No locks, no sleeps.** Threads hand work over through retro_atomic,
  SPSC rings and eventcount park/wake. No mutex, no spinning, no sleep
  or wall-clock poll: a thread waits on a real event.
- **No clock.** Time is the frames the frontend runs: the tic counter
  and `tic_vars`. Nothing reads the host's clock, seeds from it, stamps
  a file with it or bounds a wait by it; `tools/no_wall_clock.sh` fails
  a build that does. The render profiler (`RENDER_PROFILE=1`) is the one
  exception and is absent from a normal build.
- **No lock, no stop, no print.** Threads hand over with atomics, rings
  and the eventcount; nothing takes a mutex or waits on a condition.
  Nothing calls `abort`/`exit` or writes to `stdout`/`stderr`: an error
  is logged through `lprintf` and the code carries on.
  `tools/no_locks_no_abort.sh` fails a build that does either.
- **Zero-copy.** Content is read in place where it already is - a
  mapping, a decoder's buffer - and lent rather than copied. Every copy
  on a data path is one to remove.
- **Nothing allocated during play.** Buffers are sized and allocated at
  load or on a resolution change, never per frame.
- **Self-contained build.** The core builds from this tree with no
  system development packages; what it needs is in the tree.
- **Every fix ships with its test**, which fails on the broken code and
  passes on the fix.
- **Both toolchains.** A change is built on Linux and cross-compiled for
  Windows with mingw-w64 before it goes in.

## Hardware renderers (src/hw)

The Renderer option's hardware entries draw the 3D view on the GPU; the
software screen (status bar, HUD, menus) is laid over it as one
texture. `hw_rhi.h` is the line: the builder (`hw_main.c`, `hw_scene.c`,
`hw_tex.c`) knows Doom and writes a vertex stream, an index stream and a
list of batches; a renderer (`hw_gl.c`, `hw_vk.c`, `hw_d3d9.c`,
`hw_d3d11.c`, `hw_d3d12.c`, `hw_deko3d.c`, `hw_metal.c`) knows its API
and nothing of Doom.

- **Nothing is compiled or made on the draw path.** Every pipeline,
  program and state object is made when the context comes up. A level's
  textures are made when it loads (`HW_TexLevel`), with every frame of its
  animations, Hexen's too, and the walls its scripts have the names of; one first asked for at
  a draw is made there so the frame is whole, and counted
  (`hw_tex_misses`). The streams are sized at a load
  (`HW_LevelLoaded`); a frame that outgrows them drops what does not fit
  and counts it (`hw_stream_spills`). The core reports both at unload
  and `tests/hw_host` fails unless they are 0.
- **A new state, pass or shader is made in init, in every renderer, in
  the same change.** `enum hw_state` is the whole key.
- **One shader source.** `src/hw/shaders` is Vulkan GLSL;
  `tools/hw_shaders/compile.sh` makes the SPIR-V, DXBC, DXIL, Direct3D 9,
  deko3d (DKSH) and Metal (AIR) bytecode the tree carries, and
  `tools/hw_shaders/check.sh` fails a tree whose bytecode is older than
  its source. Direct3D 9's is made twice, for shader model 3 (`d3dbc`)
  and for 2 (`d3dbc2`), and a device gets one whole set by its
  capabilities (`dx9_init`). Model 2 has 64 arithmetic instructions to a
  pixel, no loop and no `textureLod`: `light.frag` takes 61 there, with
  its four lights side by side in the constants (`COLUMNS`,
  `dx9_light_columns`), so what is added to it has to be paid for. No HLSL and no Metal source is written into the tree, the
  core links no shader compiler, and `hw_gl.c`'s GLSL and ARB programs
  are kept equal to `world.vert`/`world.frag` by hand: a change to one is
  a change to all three. The AIR is made from the SPIR-V itself
  (`tools/hw_shaders/gen_air.py`): an instruction a shader newly uses has
  to be taught to it, and a function of Metal's it newly calls to
  `tests/hw_host/metal/air_native.py`.
- **No graphics library or header from the system.** OpenGL is declared
  in `hw_gl.c` and resolved through the frontend, Vulkan through the
  frontend's device with the headers in `src/hw/vulkan-headers`, and the
  Direct3D renderers use the frontend's device and import nothing. deko3d
  is the Switch SDK's header and the frontend's library: every call is
  weak (`#pragma weak`, `dk_linked`), so the core links into a frontend
  without it, and a call the frontend's own driver does not make may not
  be there. Metal has no C interface: `hw_metal.c` is C89 that sends
  Metal's objects their messages through the Objective-C runtime
  (`objc_msgSend`, cast to what the method is), names Metal's constants
  itself, and links to the runtime alone. A message that returns a struct
  is not sent: it goes another way on x86-64.
- **A frame's resources are free when their fence says so.** On Vulkan
  everything a frame writes belongs to a slot with its own fence, and a
  slot is written again only once that fence has signalled. The sync
  index is not a sign of it: the frontend holds it still while it skips
  frames (fast-forward), and its `wait_sync_index` does not wait. With
  no slot free the frame is not drawn; what the 2D layer had written for
  it stays marked for the next. OpenGL's persistent stream (ES3.1) goes
  by the same rule (`busy=` in the lane). The lane holds the index for 4
  and 50 frames under the validation layer. Direct3D 12 does the same
  with its fence's completed value. Direct3D 9 and 11 take the context
  lock. deko3d goes by its fences for what a frame writes, but its images
  are read on the frontend's own queue: one is free when the sync index
  has gone round since another took its place (`dk_target_pick`). deko3d
  ends the process on an error, so nothing is asked of it that can fail:
  memory is allocated here and command memory is counted
  (`DK_WORDS_*`). Nothing waits on the GPU outside
  teardown; what is retired goes to a grave list. Metal has no fence: the
  frontend draws from the picture on the queue the frame was drawn on, in
  the order things were committed. What the CPU writes belongs to a slot
  that is free when its command buffer's `status` says it completed,
  asked and never waited for; a picture is drawn into again once the
  frontend's sync index has gone all the way round since another took
  its place, and never while it is the one handed over
  (`mtl_target_pick`). Command buffers keep what they use, so what is
  retired is released at once, and a call that hands out an object it
  still owns is made inside an autorelease pool.
- **The scene is built by as many threads as Threaded Rendering asks
  for.** The BSP walk is the main thread's; a worker reads the map and
  writes only its own slice of the streams (`HW_SceneSubsectors`). A
  worker never touches the patch cache, a texture table or the renderer.
- **A frame leaves the game as it found it.** `R_HWSetupFrame` puts the
  moving sectors at their in-between heights for the picture, as the
  software renderer's setup does; `R_HWFinishFrame` gives the game its
  own back on every way out of `HW_RenderPlayerView`. A frame that keeps
  them slows every door and lift and sends demos another way.
- **What is drawn last always has room.** The streams are sized at a
  level's load, for its walls and for its things (`HW_LevelThings`), and
  the things leave `HW_LAST_VERTS` of their slice for the weapon, the 2D
  layer and a tint. Work on sprites grows with how many there are and not
  with how many pairs: they are compared by distance (`by_dist`) and
  where they are on the screen (`hw_sprites_by_strip`).
- **The 2D layer costs what changed.** The software screen is the 2D
  layer's texture; only rows written since the last frame are converted,
  and only those whose pixels differ are uploaded. The `V_` functions mark
  the rows they write (`V_MarkRows`); a frame that is neither
  plain play (`hw_plain_frame`: no menu, pause or automap) nor on a list
  (`v_listed`) is taken to have changed every row. Anything that writes
  `screens[0]` directly during plain play must call `V_MarkAll`, or its
  pixels never reach the screen. Any other frame is written down first: between `V_ListBegin` and
  `V_ListEnd` the `V_` functions put what they are asked for on a list, and
  it is drawn only when it is not the last frame's. So a new function there
  that draws goes on the list (`V_ListAdd`, `V_ListPlay`); one outside that
  writes to `screens[0]` calls `V_MarkAll` before it does, which draws what
  is on the list and the rest of the frame as it comes; and a picture kept
  in memory of its own is drawn inside `V_ListAside` and shown with
  `V_DrawKept`, with a new number when it is made again. `held=` in the
  lane counts. A drawer outside `v_video.c` goes on it as a function and its
  numbers (`V_ListCall`), as those of a script's messages do. On plain play
  the HUD is on the list and the status bar goes through it
  (`V_ListThrough`), as it has rows of its own.
  What is half over the scene goes through `HW_BlendPixel`: the software
  screen has a colour where the scene shows and nothing to blend with there,
  so how solid such a pixel is is kept beside it (`overlay_cover`, made at
  the load of a level with scripts) and is its texel's alpha.
  The automap's ground and lines are not on it: they are the renderer's,
  drawn anew each frame as quads under the 2D layer (`HW_MapGround`,
  `HW_MapLine`), whose rows there show the scene (`V_ListKey`). A line
  covers the pixels `V_DrawLine` sets, bar one it passes just between two
  of, and is as fine as the frame at a higher internal resolution. The status bar is drawn by its delta path on plain frames,
  and Heretic's and Hexen's are left as they are when the calls they would
  draw with add up to what they did (`ST_HeldFrom`, `V_TallyStart`): a
  drawer that can be asked that way changes nothing but the screen.
  `V_KEY16` and `V_KEY32` are "show the scene here" in it, and no palette
  has a colour that is one of them.
  A row is first compared as the software screen has it
  (`hw_overlay_look`), and only the part that differs is made into texels
  (`hw_overlay_row`); the layer is drawn over the frame only where a
  row has something on it (`hw_overlay_draw`): a view with nothing over
  it costs the GPU no blended pixel. The core reports the rows drawn and
  `tests/hw_host` holds them down (`drawn=`).
- **A palette flash is a tint the renderer draws** (`hw_frame_tint`),
  over the whole frame after the 2D layer. With a hardware renderer
  active the drawing palette stays palette 0 (`V_SetPalette`,
  `V_SetPaletteBlend` only record what is in force), so nothing on the
  2D layer is redrawn or sent again for a flash. `V_PaletteRefresh`
  hands the palette over when the renderer changes. The lane holds the
  rows sent through a stretch with flashes to 1 a frame.
- **The melt is drawn by the renderer** between two stills it keeps
  (`HW_TEX_STILL`). `f_wipe.c` works out where the columns are and
  copies no pixels (`HW_WipeEnd`, `HW_WipeStep`): the new scene is drawn
  once unseen and kept, and a step is a run of quads. What it melts from
  is the last frame handed over, whose slot is not drawn to until the
  next one is (`HW_CAP_SHOWN`); OpenGL's framebuffer is the frontend's,
  so there the frame is copied when a melt may follow. The first still
  stands until the melt ends, for a load that takes the melt back.
  The tics between two Hexen maps with no text show the last frame again
  (`I_RepeatFrame`), so that there is one melt.
- **A frame's list is put in order in storage sized with the streams**
  (`hw_prim_sort`). The C library's `qsort` may allocate. Prims that do
  not blend are strung together by key first (`hw_prim_string`), and a
  string sorts as one.
- **Walls and planes that hold still are drawn from the store**, vertices
  the renderer keeps from frame to frame (`HW_CAP_STORE`). A subsector is
  made once, both sides of each surface, on the second frame it is found
  unchanged, and drawn from there until a count of what it was made from
  moves on (`keep_visit`: its sectors' shape and look; `keep_sides`: its
  segs). **Anything new that `hw_seg`, `hw_wall` or `hw_plane` reads must
  be in those counts**, or turn the store off (`HW_KeepBegin`) or the
  subsector away (`odd`), as portals,
  polyobjects and colormaps do. The sides are looked at once a tic
  (`keep_tic`, `keep_walls`), as one changes in a tic or as a state is
  loaded, and at each frame where the texture moves between two
  (`R_NextMovingSide`); a line's looks only as a level is set up. One that
  is another than it was tells its subsectors (`keep_tell`). Anything new
  that changes a side, a line or a wall's texture elsewhere moves
  `keep_tic` on. With much of the level in view the sectors are gone
  through first and tell theirs the same way (`keep_ahead`, `near_sub`). A
  frame writes the store only by copies from its own stream, made on the
  GPU after its draws, so no frame in flight sees it change and nothing
  waits. The lane draws the demos with and without it and the frames must
  be the same.
- **A sprite is not cut by its own floor or ceiling.** Software clips a
  thing by what stands in front of it alone. The part of a sprite beyond
  the plane is drawn where the line of sight meets the plane
  (`hw_sprite_rows`): the same pixels, at a depth that shows. The part
  past a wall the thing stands before goes the same way
  (`hw_sprite_cols`), and a nearer sprite such a part would cover is
  drawn nearer still (`hw_sprites_order`). The walls are held
  against it from copies made with the level (`line_box`, `line_run`), in
  four columns at once where there is SSE2: change both ways alike. A
  part is put behind a line only where the line hides some of it
  (`hw_line_hides`): behind a low step it would be behind all else there.
  Feet over a ledge that is hardly under the eye come only to before what
  hides them (`hw_sprite_lip`), not to the view. The floors on the way there
  are found by cutting the line of sight up by the nodes, once; near a
  partition `R_PointOnSide` is asked, which rounds to whole units. A node
  has the lowest and highest its floors have been (`lip_tell`), told of
  those that moved on the main thread before the sprites are cut.
  See-through things on one spot are blended in the order the others are
  drawn over each other (`order`, not `dist`).
- **Water with a sky for a ceiling in its control sector has a floor over
  the view**, which software draws as far under it, and past the walls
  (`hw_sunk`).
- **A subsector is given another sector's planes by what it is open to**
  (`sub_planes`). What is behind a wall, or where no polygon is, has no
  part in that (`line_at`, `sub_is_at`).
- **The near plane comes closer where the eye is at a floor or a ceiling**
  (`hw_set_near`); `HW_VIEW_NEAR` is the most it is, and the least a sprite
  is drawn at.
- **Where another sky ends is looked up, not asked each frame.**
  `hw_sky_segs` has the segs of a subsector that may have a sky over them
  (`hw_marks`) for as long as its sectors' counts and `walls` stand. What
  `hw_marks` comes to ask of must be in those. `walls` is counted by
  `keep_tell` alone, as other threads count `sides`.
- **Never read the frame's vertices back.** They may be mapped GPU
  memory. What needs a second look is worked out in plain memory, and
  each vertex is written once and in order, as sprites are
  (`hw_sprites_write`).
- **A frame does not depend on the number of threads.** Sprites are
  worked on in sets of `SPR_THINGS`, the same ones with one thread as
  with sixteen. `hw_sprites_cut` and `hw_sprites_write` run on any thread
  and touch their own set alone; textures are made and room in the frame
  is given out on the main one, in order. So does `hw_thing_look` with no
  context, for more things than a set takes: what it would have to make
  something for it leaves (`THING_LATER`) to the main thread. Where there
  is SSE2 a strip is made and written by it (`hw_sprite_sunk`,
  `hw_sprite_quad`): change both ways alike.
- **Light goes through the game's own table.** World textures hold
  palette numbers, and the shader looks each up in a texture of every
  colormap's 32 rows and inverse row (`hw_make_map`), so a dark blue goes
  black where software's does and a Boom colormap, invulnerability and
  the torch are the row they start at (`HW_MapAt`), nothing the vertices
  know of. A gun's flash is a parameter too, so the store holds through
  all of them. A vertex says its texture is numbers (`mapped`); the 2D
  layer, the stills and plain white are colours. GL 1.x has no table: it
  has textures of colours, light baked in the vertices, and a colormap
  as a tint.
- **A texture is two bytes a texel,** its palette number and how solid it is
  (`hw_scratch`), and goes up so where the renderer can show the number in
  all three colours (`HW_CAP_PAIRS`: a swizzle, or luminance and alpha).
  `hw_upload` alone makes four of them, for Direct3D 11, Metal and GL 1.x.
  Sprites come straight from their lumps (`R_DecodePatch`), not by way of
  software's columns. `texels=` in the lane holds what they take.
- **One light formula.** `world.frag` (and its bytecode), the GLSL and
  the ARB program in `hw_gl.c`, `HW_LightFactor` and `light_dark` must
  say the same. It is software's average: 64 levels on walls and
  sprites, 16 on planes, half a row darker for the fractions software
  drops, and a plane lit as 8 units further away than it is
  (`hw_vertex_t.further`), since software rounds its distance up to the
  next 16.
- **What the view sees goes on the automap, and no more.** The walk knows
  what walls hide, not what a ledge or a low ceiling does: where it finds a
  line that is not on the map, `look_around` follows columns of the view
  through the BSP until they close, as software's do, so many a tic, and
  only those that go the way of such a line (`look_ways`).
- **The floor is one mesh, and the walls stand on it.** A subsector's
  polygon comes from the BSP's partitions, but walls stand on the map's
  vertices, which a node builder rounds, and a WAD's node boxes hold the
  segs alone. `sub_finish` welds the polygons' corners, pulls them onto
  the map's vertices, gives an edge every corner that lies on it and
  stores each polygon as a fan around its middle; `sub_close` then checks
  that every edge is answered by a neighbour's or lies along a one-sided
  wall, zips up what is not (two corners a step apart taken for one, an
  edge sent round by a corner the mesh already goes round by) and closes
  what is left with fans of its own. Walls stand where the mesh has their
  ends (`vert_xy`), not where the map's vertex table has them. A wall is drawn through the
  mesh's corners along its seg (`seg_split`) and has a vertex at every
  height the sectors at its ends have (`hw_heights`), so no surface has a
  vertex in the middle of another's edge. The walk tests boxes made from
  the polygons (`walk_part`), never `node->bbox`. The angles it goes by hold
  while the view stays where it is (`ang_stamp`), and it is left out for a
  view that has not moved over a level that has not (`walk_same`): what the
  walk comes to go by later is asked about there. A round of closing
  it goes over what the last one moved and no more, and one that finds
  nothing new to do is the last: a fix made before is not a new one
  (`force_a`). A change for speed there leaves the mesh the same to the bit:
  hold it up against the old one on many maps. A level whose mesh still
  has an open edge is logged (`floor mesh: N open edges`) and fails
  `tests/hw_host`.
- **The gate.** Any change under `src/hw`, or to the glue in
  `libretro/libretro.c`: `make -C tests/hw_host check IWAD=...` on Mesa's
  software drivers (it also plays the demos on every renderer beside the
  software one and fails on a status bar that differs, a part of the
  view that is missing or background showing between polygons), the C89
  lane over the renderer files with gcc and
  mingw-w64, and the Windows build. The Direct3D renderers run on Linux
  too: `make -C tests/hw_host check-d3d IWAD=... VKD3D=...` plays the
  demos with the Windows core under Wine, with vkd3d-proton for Direct3D
  12, and holds each up against the software renderer. Direct3D 9 runs
  twice, the second time (`d3d9sm2`) on a device the host makes one of
  shader model 2 with 16-bit indices, no UBYTE4N and textures of a power
  of two where they repeat; anything it does not have is a fault. deko3d has no
  software driver: `make -C tests/hw_host check-deko3d IWAD=...`, with a
  core built with `HAVE_HW_DEKO3D=1 DEKO3D_HEADERS=tests/hw_host/deko3d`,
  runs the renderer on a stand-in for the library (`deko3d/dksim.h`) that
  holds it to deko3d's rules and draws by running the shaders' Switch
  machine code. What a call newly used there asks of its caller is taken
  from deko3d's source and goes into the stand-in with it. Metal has
  none either: `make -C tests/hw_host check-metal IWAD=...`, with a core
  built with `HAVE_HW_METAL=1 METAL_HEADERS=tests/hw_host/metal`, runs the
  renderer on a stand-in for Metal and the Objective-C runtime
  (`metal/mtlsim.h`, x86-64) that holds it to Metal's rules and draws by
  running the AIR in `src/hw/air` as this machine's code. A message newly
  sent there goes into the stand-in with what Metal asks of its caller.
  That Apple's Metal takes the AIR, and draws the same with it, only a Mac
  shows: `make -C tests/hw_host check-metal-mac IWAD=...` there, which
  `.github/workflows/metal.yml` runs under Metal's API validation.

Dynamic lights are the renderers' (`light.vert`, `light.frag`): the
builder lists what adds light to a wall or a plane (`hw_src_lights`) and
draws it once more from the same vertices, the store's too, in
`HW_ST_LIGHT`, with the whole list (`hw_light_t`). The shader adds up
their falloff at each pixel, then what the raised light level is worth in
the light table, and their hues. A pass for each light would look the
table up for each and come out too bright where they meet; past
`hw_sources` of them there is no way round it. Only OpenGL 1.x, which has
no shader, gets patches cut up on the CPU with the light in their colours
(`hw_light_poly`); do not send others that way, nor turn the store off
for a light. A sprite takes the boost, and the hue as one flat colour
over all of it (`HW_SHAPE`: the texture's holes and the vertex's colour),
but for a full-bright one, as in software. OpenGL 1.x has no such thing
and puts the hue through the texture.

GLDEFS glow is in the same list: a glowing flat's fade up the walls of
its sector (`hw_src_flats`) and a glowing wall's pool on the planes
beside it (`hw_src_lines`). OpenGL 1.x has patches for it too
(`hw_glow_wall`, `hw_glow_plane`). The glowing surface itself is drawn at
full brightness. The glow tables are made
in `HW_SceneLevel` and only read while drawing, from any thread
(`R_GlowLinesAt`, `R_GlowLineGet`). What glow adds is scaled to the
output's channels (`VID_CMAX_*`) in software, so 16-bit, 24-bit and
the hardware renderers show the same strength.

A thing whose sprite a VOXELDEF binds to a KVX model is drawn as the
model's faces (`hw_voxel`): a run of voxels is up to four upright quads
and two caps, textured with the run's own column of the model's
texture (`HW_TK_VOXEL`, made with the level's other textures), and
KVX's face flags and the side seen from leave most of them out.

Portals are scenes of their own (`HW_VIEW_PORTAL`), up to four a
frame, each the level again from the portal's camera: the view's moved
by a displacement (stacked sector things, Sector_SetPortal types 0 and
1), a skybox camera where it stands, turning with the view
(Sector_SetPortal type 2), or the view carried from a portal line's
frame into its partner's (Line_SetPortal). A horizon (types 3 and 4,
Line_Horizon) is one of them with two endless planes about the view for
a scene (`HW_SceneHorizon`). `HW_ScenePortals` lists the
cameras in view, and two portals with one camera share a scene. They
are drawn after the view's opaque part and behind all of it, a slice
of the far end of the depth range each, so a scene shows only where
the view drew nothing: the view leaves a portal's window out, a plane
or a line's wall. Once a scene is in, its window is drawn to the depth
alone (`HW_VIEW_SEAL`), which keeps the next scene out of it. Outside it
the scene's leftovers stay, so before the next one the sky is drawn over
them (`HW_SceneSkyBehind`, by `HW_VIEW_BEHIND`). Neither a portal's scene
nor a skybox's shows a skybox, as in software: behind each is the plain
sky its own sectors have, turned with its own camera. A skybox that only
some sectors in view have is a portal too (`hw_sky_group`), but its scene
and window go before the view and the sky, the window at the far end of the
view's depth. A
window is in no depth while the view is drawn, so nothing behind one may
be: `walk_seen_sub` leaves such subsectors out, as the walk's boxes are
wider than what is in them. No
renderer knows of any of this beyond the count of views. Changing
`HW_VIEW_COUNT` or anything else in `hw_rhi.h` needs the renderers'
objects rebuilt: the Makefile tracks no headers.

HDR10 (`hw_hdr`, set as the pixel format is negotiated and only for a
renderer `HW_CanHDR` names): the scene is drawn in the same gamma-coded
colour as ever, but into half floats, where 1 is paper white and what
glows goes above it (`HW_GLOWS`: a vertex lit so is multiplied by
`hw_frame_t.glow`). It leaves an alpha a little above 1, which blending
keeps (its alpha takes the greater), and all else ends at paper white,
however many lights fall on it. One pass over the finished frame, `encode.frag`, is
software's `VID_EncodeHDR10`: colour boost, roll-off, PQ. The frontend is
handed that pass's 10-bit image. The 2D layer stays 24-bit, so
`vid_mode` is `VID_MODE8888` while such a renderer draws; `hw_surface`
turns it to HDR10 if software has to take over. The upscaler gets the
encoded image and no `RETRO_HW_UPSCALER_HDR`, which means linear light.
With HDR off the renderers use the shaders and formats they always did.
Direct3D 9, OpenGL 1.x, ARB2, ES2 and deko3d have no HDR and draw 24-bit.
Metal has HDR and no upscaler: the frontend has none for it.

The temporal upscaler's motion vectors are previous position minus
current, in pixels, unjittered, and the jitter sequence is Halton (2,3)
of 8 * (output / render)^2 steps, 8 to 64: what parallel-dc hands the
same frontend.

## Wide maps

A map may be up to 65536 units across, twice what a `fixed_t` holds, so
the distance between two places on it may not fit one. The block a place
is in comes from `P_BlockX`/`P_BlockY` (`p_maputl.h`), which subtract in
64 bits, never from `(x - bmaporgx) >> MAPBLOCKSHIFT`. `mkfar=` in
`tests/hw_host` makes such a map.

## Crowds (p_enemy.c, p_map.c, p_tick.c)

A map can have ten thousand monsters awake (nuts.wad), so nothing a
monster does each tic may walk a list that grows with how many there are.

- **Faster is the same game.** The same random numbers in the same order,
  the same thinker and list order, the same state byte for byte.
- **A hurt monster stays hurt until told.** `hurt_run` (`p_tick.h`) marks
  the run of monsters below half health at the head of the enemies' list,
  which every awake monster would else walk. Code that gives a monster
  health back without `P_UpdateThinker` calls `P_ForgetHurtRun`, code that
  unlinks one from its class goes through `P_UnlinkThinkerClass`, and code
  that makes one a friend without `P_UpdateThinker` sets `stray_friends`.

- **A line of sight is asked of packed lines** (`P_InitSight`): the lines
  that can block one, by subsector, and the nodes without the branches that
  have none. They are made at a level's load, of what does not change in
  play; the lines a polyobject moves are marked (`P_SightPolyobjs`) and looked
  up each time, as those of anything new that moves a wall must be; one
  that turns two-sided or gets other sectors has no place there. What shut
  a monster's sight the last time is tried first (`sight_hint`) and counts
  only where the walk would have come to it, so it is never the reason for
  an answer. `tests/sight` holds the answers against the walk's.

## Sound (libretro/libretro_sound.c, libretro/snd_mix.h)

One frame of sound is mixed into one float accumulator and written once
into what the frontend is handed, as float or as 16 bit. `snd_mix.h` is
the kernel and knows nothing of the game; `src/snd_stream.h` brings a
music decoder's output to the mixer's rate.

- **Nothing is cut.** A voice the game stops, replaces or steals goes on
  under a 256-sample fade (`I_VoiceLetGo`); one that runs out leaves its
  last value to the step ring. A gain moves to its new value over a tic,
  never at once. A song that stops, starts or pauses is faded the same
  way (`mus_cut`).
- **One sum, one stage that bounds it.** Music is rendered into the
  accumulator before the voices; a music player does not clamp. The
  limiter (`sndk_limit`) is the only thing that holds the sum under full
  scale and leaves what is under it untouched. No clamp per voice, per
  player or per sample is put back.
- **Sounds play where they lie.** A DMX lump and a mono PCM `.wav` are
  read from the locked lump, at the rate they have; anything else is
  decoded once in `I_InitSound`. Nothing is loaded, converted or
  allocated while the game plays, and a decoder writes into the buffer
  it is resampled from.
- **Positions are exact.** A voice steps in 32.32, a stream in whole
  frames and 1/rate, and the frames a `retro_run` owes carry their
  remainder (`I_FrameCount`). No per-call rounding, no restart at a join.
- **16 bit is dithered**, except samples that are whole steps already,
  so silence stays silence.
- **The game decides what plays.** `s_sound.c`'s whole-number volume
  still says whether a sound is heard; `s_fine_vol`/`s_fine_sep` only
  give the mixer more bits. The sound code draws nothing from `P_Random`.
- **Time it, do not count it.** With a hardware renderer sound is the most
  an ordinary map costs the processor, and its loops wait on themselves: an
  OPL operator is fed back what it gave, so three channels are made side by
  side (`Modulator__Generate`) in the time of one, with no fewer
  instructions. `tests/opl` holds them to the template, sample for sample.
- **The gate.** `make -C tests/sound_unit check` (the kernel, with and
  without the vector loops) and `make -C tests/sound check IWAD=...`
  (steps, full-scale samples, frame count, two runs alike, music), then
  `same_frames` and `sessions`. `tools/snd_bench.c` times the kernel.

## libretro-common: RetroArch first

`libretro/libretro-common/` is a copy of RetroArch's `libretro-common/`
(https://github.com/libretro/RetroArch), file for file. No file there is
ever edited in this core.

- **Upstream first.** Anything the core needs changed in libretro-common
  - a fix, a new function, a new mode of an existing one - is made in
  RetroArch's `libretro-common/` first, as a patch against RetroArch,
  with its test under `libretro-common/samples/`. Once RetroArch has it,
  the core takes it by a resync. A core adaptation that is not a
  libretro-common change goes in the core's own files.
- **A resync is a copy, never a merge.** Every file here that RetroArch
  has is replaced by RetroArch's, so a change made only here is deleted
  by the next resync. Before one, compare the two: anything this copy has
  that RetroArch's lacks goes upstream first.
- **Bring in what the new files need.** A synced file that now needs
  another (a new source, a new header) brings it along, and the new
  source is added to every build that lists its neighbour: the
  Makefiles, the Android and CMake builds, the test scripts.
- **Follow moved declarations.** Where a function moved to another
  header, every call site includes the new one. A clean build of the
  core has no implicit-declaration warning: GCC 14 makes it an error, and
  older compilers cut the returned pointer to an int.

## DECORATE and DEHACKED (src/u_decorate.c)

- **Where a wad has an MBF21 DEHACKED lump as well, its weapons and
  monsters are that one's** (`decorate_yields`): DECORATE is there for
  ZDoom, and what is made of it here is only near it.
- **A savegame says which tables it is of** (`U_DecorateTables`, after the
  wads' names). The states and types made here are numbers past the wad's
  own, and another build may make others: such a savegame is mended as it is
  read (`P_MendPsprites`, `P_MendThing`), and no number in one is trusted.
- **No states a mod writes may stop the game.** A weapon's block always goes
  somewhere (`weapon_goes_to`), and states that go round in no time end the
  tic (`PSPR_STEPS`, and the cycle check in `P_SetMobjState`). So with
  scripts: one that goes round with no delay is ended.

## Discs and archives (src/w_disc.c)

- **The IWAD off a CD image or out of an archive is a memory image** that
  `W_AddFile` takes as it takes the baked-in wads (`embedded_data`), under
  a name like `doom2.iso#DOOM2.WAD`. Nothing is written to disk, and the
  frontend's file system is not wrapped.
- **`block_extract` is true:** the core gets an archive whole. So what a
  frontend could unpack, a mod's wad in a `.7z` or `.rar`, is ours to.
- **Only a game is taken by itself.** The other wads on a disc are its
  port's or a demo's; a playlist names them. Chex Quest's PWAD is the one
  PWAD that is a game.
- RAR and 7z are libretro-common's, left out with `HAVE_LOW_MEMORY`.

## Lumps and memory (src/w_wad.c, src/w_memcache.c)

- **A wad is in memory once.** `W_CacheLumpNum` hands a lump out where it
  lies in the wad, so what it returns is never written to
  (`prboom-mmap_wads` makes that a crash) and has no zero after it. One
  that lies at an odd address is copied, for those who read numbers out of
  it; code that goes by the byte uses `W_CacheLumpBytes`, which never is,
  and unlocks with `W_UnlockLumpBytes`. One look at a lump's first bytes is
  `W_ReadLumpHead`: a low-memory build then reads those and no more.
- **No file or directory is touched during play.** The directories songs
  are looked for in are listed when the game loads (`dir_list`).
- **A table goes by what there is**, not by the most there may be: a
  visplane is as wide as the screen, a DECORATE actor has its own frames,
  and the blocks of `states` nothing asked for are not written.

## Save states

- **A loaded state plays on as the saved run did.** Rewind, run-ahead
  and link play rest on it. Whatever a frame is drawn from goes into the
  state, in `struct extra_serialize` when a savegame has no place for
  it: the status bar face and the palette it last set, the message on
  show, where each object, weapon sprite and smoothed mover was a tic
  ago, the title sequence's place, the demo playing (which lump, how
  far read), `basetic`, the fuzz effect's place in its table, the order
  the thinkers ran in, each object's place in its sector's and blockmap
  cell's lists, and Hexen's animated flats, sky scroll and lightning.
  A static that outlives a load is a bug waiting for one.
- **So are the menus, a pause and what was asked for between tics.** What
  a savegame has no place for goes into `P_RestSave` (p_saveg.c), a menu
  into `menus[]` (libretro.c). Under run-ahead what is left out there is
  undone by the load, or happens twice. A counter, flag or list that
  outlives a tic belongs there; what the next picture shows is made from
  what is in the state, never only every other tic. `make -C
  tests/run_ahead check IWAD=...` plays the same keys plainly and a frame
  ahead, and every state, sound and picture has to be the same.
- **The same world is the same bytes,** in any process, after any
  history, and saved again after a load. Netplay compares states by
  their checksum. No address, no padding (`PADSAVEOUT`, a struct cleared
  before it is filled), nothing a load works out again, nothing left by
  the game before (`D_DoomDeinit`), no counter that
  only this process has had, and the rest of the buffer cleared. In a
  state made to run ahead only the first `STATE_TAIL` bytes of that rest
  are: a loader reads no further than what was written, and some nothing.
- **A savegame is of one map.** `P_MapSum` of the map's lines, sides,
  sectors and scripts is in it, and one of the map as it was before it was
  changed is declined before anything of the game is: its numbers are of
  lines and sectors that are others now.
- **What a ZDoom map adds comes last in a savegame** (`P_ArchiveZDoom`):
  the scripts that run and every variable and array of theirs
  (`Z_ACSArchive`), things' ids, specials and DECORATE variables, the
  polyobjects, the lines a script gave other arguments (Hexen's too, which
  is all it writes there). What a script can change goes in, and a line's
  arguments are marked (`args_changed`). Numbers of lengths and places are
  checked as they are read. `STATE_REPLAY_PLAY=3` is a map that has them.
- **What a frame leaves for the next tic is in a state too:** the
  command being put together, an artifact or a special staged. Under
  run-ahead every frame ends in a load, and what is not there is lost.
- **Between two levels there is no savegame,** so what the next level begins
  with comes after the rest of a state (`G_SaveBetween`): the players, the
  map that was left and the one ahead, the options, a hub's maps, scripts'
  world variables, and the statics of the picture shown (`WI_SaveMore`,
  `IN_Save`, `F_Save`). No address: a `mapentry_t` is looked up again. A
  screen is drawn whole every frame from these, and counted by tics, not by
  drawing. `STATE_REPLAY_PLAY=4` and `5` go through one, also in a process
  that has played nothing (`STATE_REPLAY_FROM`).
- **A wall texture used as a flat has a number for the level only,** given
  as the level names it (`R_StartSyntheticFlats`), and a savegame has their
  names (`P_ArchiveFlats`). A renderer keeps its picture by
  `R_SyntheticPicture`.
- **`retro_serialize_size` says at load what the largest map needs.** A
  frontend makes its rewind and run-ahead buffers once, then.
- **A load finds its level as it is.** A state is loaded into its level
  as that starts, and rewind and run-ahead load one each frame. What the
  lumps make is kept from the first load on (`P_KeepMap`, `PU_MAP`), and
  what the game changes of it is put back from a copy: a loader that
  writes anything else the game then changes has to be in that copy, and
  whatever a loader goes by in `P_SameSetup`. Of a line only what is
  before `v1` in `line_t` is put back, unless the map can have polyobjects:
  a field the game changes goes there, and both halves stay 64 bytes. Polyobjects keep their own
  segs (`PO_KeepMap`), a UDMF map its things. Nothing after the label may
  look through a whole map for each thing or line. Whatever comes after the
  `spawn` label is done each time. A renderer keeps what it made too
  (`HW_LevelAgain`). `tests/memory` (`again`) and the lane (`made=`)
  fail when either is made anew.
- **A load looks at what is special, not at every line.** The lines with a
  special are listed when the map is made (`EACH_SPECIAL_LINE`), the last
  load's things are put back into the sectors they were in then if they
  have not moved (`P_PlaceThing`), and the map's own things are only
  counted: by the first load, which notes the few that are more than that
  (`things_todo`), and whatever `P_SpawnMapThing` goes by is in
  `P_SameSetup` or there. A line that is given other arguments is told to
  `P_NoteLineArgs`. The savegame is written into the frontend's buffer,
  and a struct is patched there, not in a copy that is copied out again.
- **What is made from the palette is keyed on `V_PaletteSerial`,**
  never on the palette's address: the blended palette's two blocks
  come round again with other contents.
- **What is heard after a load is what was heard after the save.** The
  mixer's whole state is in a state (every voice, the frames the
  limiter keeps back, the dither, the steps dying away), with the
  game's channels and what each sound comes from, the song playing,
  and the OPL player exactly: chip, clock, callbacks, voices. A music
  player that can only seek to a position is heard to jump on a load
  from far off; say so when adding one.
- **A load a little way back leaves the music player alone.** What
  the player last gave is kept (`mus_ring`), and a state from within
  it on the player's unbroken course is played from there. That is
  every load a frontend running frames ahead makes, for every player.
- **A melt is carried on, never begun, by a load.** Its two screens
  are in no state but are kept until the next melt, so the melt a
  state was saved in is taken up again while it is the last one run.
- `make -C tests/state_replay check IWAD=...` saves at points of the
  title sequence, one of them just before the first demo ends, loads,
  and compares picture and sound frame for frame; then it runs a frame
  ahead of every frame, as a frontend's run-ahead does, and compares
  with a plain run.
  The state's bytes are compared after every frame, rolled back and
  forth as well, and between two processes.
  Not held to it: music from players other than OPL after a load from
  far off. A savegame is read by
  the compatibility level it was written at, not the one the game is
  then run at.

## Tests

Each directory under `tests/` builds a headless host and runs it against
`prboom_libretro.so` with `make -C tests/<name> check`. The ones that
load a game need an IWAD: `IWAD=<path to freedoom1.wad>`.

- `same_frames`, `load_no_frame`, `auto_resolution` - frame output and
  the first frame after load.
- `sessions` - repeated load/unload, demo playback, reinit, PWAD node
  loading and save games, compared session to session; and a demo of
  three players, one of whom starts again where another began.
- `dead_click` - the left mouse button starting a dead player again on
  the RetroKeyboard/Mouse device, in a map the test writes.
- `decorate_weapon` - weapons a DECORATE lump makes fire and are ready
  again after, whatever their states do, in wads the test writes.
- `random_play` - play at random from a seed, with states loaded, for the
  sanitizers to watch. `check-one CONTENT=` does any wad or `.m3u`: run it
  on Heretic, Hexen and the mods after work on play, which CI cannot. It
  also goes through the menus, changes options, quits and loads again
  (`RANDOM_PLAY_MEDDLE`), and goes from one game to another (`NEXT=`).
  `check-damaged` plays maps, games, mods and demos that `damage.py` broke by
  a seed: they are refused or played, and never crash or hang. `HEXEN=` adds
  that game's demos, and its hubs left and come back to. `I_Error`
  comes back, so what follows it has to leave, or go on with something
  that holds; and what reads a text ends where the text does.
- `run_state` - Always Run: gamepad and keyboard moving alike, the toggle
  kept as the menu's setting, and save states leaving it alone.
- `hdr_negotiate`, `hdr_rolloff` - HDR negotiation and tone mapping.
- `opl` - the music chip's fast path makes the samples its template does.
- `sound`, `sound_unit` - the audio handed to the frontend, and the
  mixer's kernel by itself.
- `sc55`, `sc88` - the SC-55 and SC-88 MIDI synths.
- `sc55_flush` - the synth player's song change, which never waits for
  its worker; a stand-in unit, so no ROMs.
- `hw_host` - the hardware renderers, on Mesa's software OpenGL and
  Vulkan drivers: every OpenGL mode and Vulkan draw the demo, nothing is
  made on the draw path, and the upscaler's inputs arrive; and deko3d and
  Metal on stand-ins for them. `check-hexen HEXEN=<its IWAD>` goes from one
  Hexen map to another; the CI has no such IWAD.
- `memory` - a wad is in memory once, and nothing is read in play; and mods
  laid out in the ways that went wrong play as they should.
- `disc` - CD images and archives of an IWAD, which it makes, play as the
  IWAD does; and damaged ones, by the thousand.
- `link_play` - link play: two and three copies of the core on a link
  bus the host implements, and a fuzz pass of malformed packets.

## Link play (src/d_link.c, libretro/libretro_link.c)

A lockstep netgame, cooperative or deathmatch, between two to four core
instances on the frontend's link bus
(`RETRO_ENVIRONMENT_GET_LINK_INTERFACE`). The port is `doom-net`, a
shared medium, so the consoles of a session are joined with no cabling
step. Doom, Doom II, Heretic and Hexen. In Hexen each console picks its
class in the Link Play menu; the start's answers carry the classes to
the host and its go carries them to everyone, and a cooperative game
spawns what any class being played finds. Travel between a hub's maps
has not been run over a link.

- **The transport follows libretro.h to the letter.** One frame-start
  advance and one frame-end publish every `retro_run`, sends and
  receives only between them. The port promises one frame ahead and
  stamps what it sends at its frame's end, so with equal frame rates no
  advance waits, and a packet is read by its peers one frame later.
  RetroArch's `samples/link/harness` runs the core against the real bus
  (`make proof`, runs `first again reversed shuffled`) and counts every
  call the bus had to repair: all zero. Its `from` and `rewound` runs
  compare a state byte for byte after a load, which this core's states
  do not pass yet (music position, interpolation origins).
- **Nothing waits for a peer.** A due tic is played only when every
  player's command for it is here. Until then the clock holds at the
  tic's edge, the frame is shown again and `retro_run` returns. Timeouts
  are counts of frames; a silent peer ends the game as LINK LOST.
- **A packet is untrusted input.** Length, version, kind, sender, game
  number and tic are checked before any field is used; a command is
  taken only in tic order and only into the ring's unplayed room. A
  peer's command cannot save or load a game. What is refused is counted
  and dropped, or ends the game; nothing is fixed up.
- **Every console checks every tic.** Each command carries a hash of its
  sender's state after its last tic (the game's random numbers and every
  player's body). A difference ends the game on every console as OUT OF
  SYNC. Anything the simulation reads has to be in the commands or in
  the options the host sends at the start: an input that changes the
  game outside the ticcmd (as Heretic's artifact use did) splits it.
- **A change to a packet takes a new `LINK_VERSION`**, and a change to
  what the port sends a new protocol id; consoles of two versions name
  the mismatch and do not play.
- **The save state holds the link game** (`D_LinkStateSave`), so a
  session's state loads back into one game. A state is loaded from any
  address. A state loaded on one console alone ends the game as LINK
  LOST: its commands no longer come in tic order.
- **No behaviour without a peer.** With no bus, or alone on one, a
  console draws the frames it always drew; the main menu has the entry
  only on a bus.
- **The gate.** `make -C tests/link_play check IWAD=...`, plain and with
  `SAN=address,undefined` against a core built the same way. For Heretic,
  which CI has no IWAD of: `./link_play_test <core> heretic.wad all 60`.
  `<core> <iwad or .m3u> random [seed] [frames]` has each console play at
  random (deathmatch when the seed is odd): run it on every game's maps.

Wire format, version 1, little-endian. Header, 8 bytes: `'D' 'L'`,
version, kind, game number (2), argument, 0.

| Kind | Bytes after the header |
| --- | --- |
| 1 HELLO | WAD checksum (4), state: 0 busy, 1 ready, 2 playing (1), 0 (3) |
| 2 START | WAD checksum (4), mode, skill, episode, map, players, 0 (3) |
| 3 ACK | none; argument 0 yes, 1 other WADs, 2 busy, 3 bad game |
| 4 GO | compatibility level, 0 (3), `G_WriteOptions` block (64) |
| 5 ABORT, 7 BYE, 8 DESYNC | none |
| 6 CMD | tic (4), last tic played (4), state hash after it (4), ticcmd (10) |

A console proposes a game with START; each peer answers ACK; with every
answer in, the proposer sends GO and all begin at tic 0 as the player
their index on the bus names. Two STARTs that cross: the lower index
hosts.
