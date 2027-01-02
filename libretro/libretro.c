#ifndef PSX
#include <sys/stat.h>
#else
#include <psx.h>
#endif

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#include <errno.h>
#include <stdarg.h>

#include <libretro.h>
#include <encodings/crc32.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <vfs/vfs_hybrid.h>
#include <vfs/vfs_implementation.h>
#include <retro_dirent.h>
#include <array/rbuf.h>
#include <compat/strl.h>

#if _MSC_VER
#include <compat/msvc.h>
#endif

#ifdef _WIN32
   #define DIR_SLASH '\\'
#else
   #define DIR_SLASH '/'
#endif

#include "r_drawcmd.h"
#include <features/features_cpu.h>
#include "libretro_core_options.h"
#include "../src/vid_mode.h"
#include "../src/hw/hw_rhi.h"

/* Hardware Internal Resolution: a hardware frame is the software size
 * times this */
static int hw_scale_option = 1;

/* prboom includes */

#include "../src/d_main.h"
#include "../src/dsda_hacked.h"
#include "../src/m_fixed.h"
#include "../src/m_argv.h"
#include "../src/i_system.h"
#include "../src/i_sound.h"
#include "../src/s_sound.h"
#include "../src/v_video.h"
#include "../src/st_stuff.h"
#include "../src/hu_stuff.h"
#include "../src/f_wipe.h"
#include "../src/p_setup.h"
#include "../src/m_random.h"
#include "../src/p_saveg.h"
#include "../src/w_wad.h"
#include "../src/w_disc.h"
#include "../src/r_draw.h"
#include "../src/r_main.h"
#include "../src/doomdef.h"
#include "../src/r_filter.h"
#include "../src/r_fps.h"
#include "../src/lprintf.h"
#include "../src/doomstat.h"
#include "../src/m_cheat.h"
#include "../src/g_game.h"
#include "../src/f_finale.h"
#include "../src/wi_stuff.h"
#include "../src/p_tick.h"
#include "../src/z_zone.h"
#include "../src/d_link.h"
#include "libretro_link.h"

/* Don't include file_stream_transforms.h but instead
just forward declare the prototype */
int64_t rfread(void* buffer,
   size_t elem_size, size_t elem_count, RFILE* stream);
char *rfgets(char *buffer, int maxCount, RFILE *stream);

/* i_system */
int ms_to_next_tick;
int mus_opl_gain = 250; /* fine tune OPL output level */

int SCREENPITCH;
int SCREENWIDTH  = 320;
int SCREENHEIGHT = 200;
/* Width a 4:3 buffer of the current height would have.  Set whenever
 * the resolution option is parsed; the aspect-ratio selector scales
 * SCREENWIDTH relative to this so the vertical FOV stays vanilla. */
static int base_width_43 = 320;

/* Geometry cap last reported to the frontend through av_info.  Frontends
 * size their video path from max_width/max_height, so I_ApplyAspectRatio
 * has to know whether a widened SCREENWIDTH still fits inside what the
 * frontend was told, or whether it needs a full av_info renegotiation. */
static unsigned advertised_max_width  = 320;
static unsigned advertised_max_height = 200;

/* i_video */
static unsigned char *screen_buf = NULL;
static bool have_sw_fb           = false;
static bool sw_fb_checked        = false;

/* Direct-render state.  When the frontend's framebuffer pitch
 * matches our renderer's stride (SCREENWIDTH*SURFACE_PIXEL_DEPTH),
 * I_StartDisplay points screens[0].data at the frontend buffer so
 * the column drawers write directly into it.  This eliminates the
 * per-frame memcpy(fb.data, screen_buf, ...) of ~125 KB at
 * 320x200 RGB565, scaling linearly with resolution.
 *
 * direct_fb_data is non-NULL only between I_StartDisplay (or the
 * wipe-reentry equivalent) and I_FinishUpdate of the same frame. */
static unsigned char *direct_fb_data  = NULL;
static unsigned int   direct_fb_pitch = 0;

/* Wipe source state.  A melt reads the previously presented frame, which
 * under direct render lives in a frontend buffer we no longer own, so it
 * is snapshotted into screen_buf -- a whole-frame read out of memory the
 * frontend picked, 16 MB a frame at 2560x1600 in a 32-bit format.  Taking
 * it only when a melt can actually follow keeps the direct path's point,
 * which is that the frame is never copied at all.
 *
 * wipe_src_hold frames of snapshotting are armed by anything that can
 * lead to a gamestate change; wipe_src_valid says whether screen_buf
 * currently holds the last presented frame, and D_Display asks before it
 * starts a melt. */
static int            wipe_src_hold   = 0;
static int            wipe_src_valid  = 0;

/* True only while we are inside retro_run.  Drawing and every
 * frontend video call belong to retro_run and to nothing else: a
 * frontend is free to keep its video driver torn down for the whole
 * of retro_load_game, so both the software-framebuffer request and
 * the refresh callback are gated on this. */
static bool in_retro_run = false;

/* Set by the in-game Aspect Ratio menu item; consumed at a safe
 * point in retro_run (see I_SetAspectRatio / I_ApplyAspectRatio). */
static bool aspect_change_pending = false;

/* libretro */
static char g_wad_dir[1024];
static char g_basename[1024];
static char g_save_dir[1024];

/* Cheat handling */
static bool cheats_enabled = false;
static bool cheats_pending = false;
static char **cheats_pending_list = NULL;

/* forward decls */
bool D_DoomMainSetup(void);
void D_DoomLoop(void);
void M_QuitDOOM(int choice);
void D_DoomDeinit(void);
void I_SetRes(void);
void I_SetAspectRatio(void);
static void I_ApplyAspectRatio(void);
int  I_MaxAspectWidth(void);
void I_UpdateSound(void);
void M_EndGame(int choice);

retro_log_printf_t log_cb;
#ifdef PRBOOM_RENDER_PROFILE
static retro_perf_get_time_usec_t perf_get_time_usec_cb = NULL;
#endif
/* Optional raw-MIDI output interface from the frontend, used by the
 * "libretro" MIDI Hardware option (see I_LibretroMidi* in libretro_midiout.c).
 * NULL when the frontend exposes no MIDI interface or MIDI output is
 * disabled, in which case that music player declines to register. */
static struct retro_midi_interface midi_iface;
static bool                        midi_iface_valid = false;
static retro_video_refresh_t video_cb;
retro_audio_sample_batch_t audio_batch_cb;

/* Float audio output, negotiated once in retro_load_game via
 * RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT. use_float_output stays 0
 * (and audio_batch_cb_float NULL) on any frontend that doesn't support it,
 * leaving the int16 path byte-identical. Read by the mixer in
 * libretro_sound.c. */
retro_audio_sample_batch_float_t audio_batch_cb_float = NULL;
int use_float_output = 0;
static retro_environment_t environ_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;

/* prboom's music is synthesised in real time, so the core can output at
 * whichever of its supported rates best fits the host instead of a fixed
 * 44100.  The chosen rate (set from the "Sound Samplerate (Hint)" core
 * option, resolved against the frontend's target rate when "Auto") feeds
 * info.timing.sample_rate and the sound layer's snd_samplerate_output. */
#ifndef RETRO_ENVIRONMENT_GET_TARGET_SAMPLE_RATE
/* Added to libretro.h after the copy bundled here; data is unsigned* (Hz).
 * Guarded so this still builds against the in-tree header and any newer
 * one that already defines it. */
#define RETRO_ENVIRONMENT_GET_TARGET_SAMPLE_RATE (81 | RETRO_ENVIRONMENT_EXPERIMENTAL)
#endif

/* Resolved output rate currently advertised to the frontend (Hz).  Kept in
 * sync with snd_samplerate_output; compared in R_InitInterpolation to
 * decide whether timing changed enough to warrant SET_SYSTEM_AV_INFO. */
static int audio_sample_rate = 44100;

static void process_input(void);

/* Backing storage for the const char **myargv that prboom's argv
 * machinery reads.  We populate this in retro_load_game and free
 * each heap-allocated slot in retro_unload_game (see
 * free_load_argv below).  Every populated slot is heap-allocated
 * so the cleanup is uniform.
 *
 * Sizing: an m3u playlist load (see issue #196) expands to
 * `prboom -iwad <path> -file <p1> <p2> ... -deh <d1> ... -baseconfig <c>`,
 * so the slot count grows with the playlist length.  64 covers up
 * to ~55 entries which is well past any realistic mod stack. */
static char *load_argv[64];

static void free_load_argv(void)
{
   unsigned i;
   for (i = 0; i < sizeof(load_argv)/sizeof(load_argv[0]); i++)
   {
      free(load_argv[i]);
      load_argv[i] = NULL;
   }
}

#define MAX_PADS 1
static unsigned doom_devices[1];

/* Whether mouse active when using Gamepad */
dbool   mouse_on;
extern int autorun;
extern int wall_decals_enabled;   /* src/r_decal.c -- frontend toggle */
extern int dynlight_wall_falloff; /* src/r_dynlight.c -- frontend toggle */
/* Whether to search for IWADs on parent folders recursively */
dbool   find_recursive_on;
/* Core option "prboom-mmap_wads" (default off): memory-map WAD files in
 * W_AddFile instead of reading them fully into RAM.  Read by src/w_wad.c,
 * where the actual mapping is compiled in only when HAVE_MMAP is defined;
 * on other builds the option is present but inert. */
int     prboom_mmap_wads = 0;

// System analog stick range is -0x8000 to 0x8000
#define ANALOG_RANGE 0x8000
// This is scaled by in-game 'mouse sensitivity' option, so just choose a value
// that has acceptable performance at the default sensitivity value
// (i.e. user can easily change mouse speed, so absolute value here is not critical)
#define ANALOG_MOUSE_SPEED 128
/* Default deadzone: 15% */
static int analog_deadzone = (int)(0.15f * ANALOG_RANGE);

#define RETROPAD_CLASSIC RETRO_DEVICE_JOYPAD
#define RETROPAD_MODERN  RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2)

// (number of gamepad buttons) + 1
#define MAX_BUTTON_BINDS 17

typedef struct {
	int* gamekey;
	int* menukey;
} action_lut_t;

typedef struct {
	struct retro_input_descriptor desc[MAX_BUTTON_BINDS+4];
	action_lut_t action_lut[MAX_BUTTON_BINDS];
	unsigned num_buttons;
} gamepad_layout_t;

static gamepad_layout_t gp_classic = { // Based on PS1 Doom Port!
	{
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,   "D-Pad Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP,     "D-Pad Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,   "D-Pad Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT,  "D-Pad Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,      "Strafe" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,      "Use" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,      "Fire" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,      "Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,      "Strafe Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,      "Strafe Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2,     "Previous Weapon" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2,     "Next Weapon" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3,     "Toggle Run" }, // added in case anyone want to use toggle run instead of press to run with classic layout
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3,     "180 Turn" }, // added in case anyone want it in classic layout
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Show/Hide Map" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START,  "Show/Hide Menu" },
		{ 0 },
	},
	{	// gamekey,             menukey
		{ &key_strafe,          &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_B
		{ &key_speed,           &key_menu_backspace }, // RETRO DEVICE_ID_JOYPAD_Y
		{ &key_map,             &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_SELECT
		{ &key_menu_escape,     &key_menu_escape },    // RETRO_DEVICE_ID_JOYPAD_START
		{ &key_up,              &key_menu_up },        // RETRO_DEVICE_ID_JOYPAD_UP
		{ &key_down,            &key_menu_down },      // RETRO_DEVICE_ID_JOYPAD_DOWN
		{ &key_left,            &key_menu_left },      // RETRO_DEVICE_ID_JOYPAD_LEFT
		{ &key_right,           &key_menu_right },     // RETRO_DEVICE_ID_JOYPAD_RIGHT
		{ &key_use,             &key_menu_enter },     // RETRO_DEVICE_ID_JOYPAD_A
		{ &key_fire,            &key_menu_enter },     // RETRO_DEVICE_ID_JOYPAD_X
		{ &key_strafeleft,      &key_menu_left },      // RETRO_DEVICE_ID_JOYPAD_L1
		{ &key_straferight,     &key_menu_right },     // RETRO_DEVICE_ID_JOYPAD_R1
		{ &key_weaponcycledown, &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_L2
		{ &key_weaponcycleup,   &key_menu_enter },     // RETRO_DEVICE_ID_JOYPAD_R2
		{ &key_autorun,         &key_menu_enter },     // RETRO_DEVICE_ID_JOYPAD_L3
		{ &key_reverse,         &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_R3
	},
	16,
};

static gamepad_layout_t gp_modern = { // Based on Original XBOX Doom 3 Collection
	{
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,   "D-Pad Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP,     "D-Pad Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,   "D-Pad Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT,  "D-Pad Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,      "Show Last Message" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,      "Next Weapon" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,      "Previous Weapon" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,      "Use" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,      "Quick Load" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,      "Quick Save" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2,     "Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2,     "Fire" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3,     "Toggle Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3,     "180 Turn" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Show/Hide Map" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START,  "Show/Hide Menu" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Strafe" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Move" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Turn" },
		{ 0 },
	},
	{	// gamekey,             menukey
		{ &key_enter,           &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_B
		{ &key_use,             &key_menu_enter },     // RETRO DEVICE_ID_JOYPAD_Y
		{ &key_map,             &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_SELECT
		{ &key_menu_escape,     &key_menu_escape },    // RETRO_DEVICE_ID_JOYPAD_START
		{ &key_map_up,          &key_menu_up },        // RETRO_DEVICE_ID_JOYPAD_UP
		{ &key_map_down,        &key_menu_down },      // RETRO_DEVICE_ID_JOYPAD_DOWN
		{ &key_map_left,        &key_menu_left },      // RETRO_DEVICE_ID_JOYPAD_LEFT
		{ &key_map_right,       &key_menu_right },     // RETRO_DEVICE_ID_JOYPAD_RIGHT
		{ &key_weaponcycleup,   &key_menu_enter },     // RETRO_DEVICE_ID_JOYPAD_A
		{ &key_weaponcycledown, &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_X
		{ &key_quickload,       &key_menu_left },      // RETRO_DEVICE_ID_JOYPAD_L1
		{ &key_quicksave,       &key_menu_right },     // RETRO_DEVICE_ID_JOYPAD_R1
		{ &key_speed,           &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_L2
		{ &key_fire,            &key_menu_enter },     // RETRO_DEVICE_ID_JOYPAD_R2
		{ &key_autorun,         &key_menu_enter },     // RETRO_DEVICE_ID_JOYPAD_L3
		{ &key_reverse,         &key_menu_backspace }, // RETRO_DEVICE_ID_JOYPAD_R3
	},
	16,
};

/* Heretic "Gamepad Modern" layout.
 *
 * Heretic adds inventory and look controls on top of the Doom action set.
 * The engine bindings the core currently exposes are the shared movement /
 * fire / use / weapon-cycle / map / menu keys, so the inventory and look
 * actions are labelled per the intended Heretic scheme and mapped to the
 * nearest available engine action until dedicated Heretic binds
 * (key_invleft / key_invright / key_useartifact / key_lookcenter / jump)
 * are plumbed through. Movement / aim are on the analog sticks.
 *
 *   Left stick : Move / Strafe
 *   Right stick: Aim / Look (turn)
 *   R2         : Fire
 *   L2         : Use / activate selected inventory item
 *   R1 / L1    : Cycle inventory (right / left)
 *   X (Cross)  : Jump / confirm
 *   Square     : Interact / open doors
 *   Circle     : Run / alt-fire
 *   Triangle   : Look center
 *   Select     : Automap
 *   Start      : Pause menu
 */
static gamepad_layout_t gp_heretic_modern = {
	{
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,   "D-Pad Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP,     "D-Pad Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,   "D-Pad Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT,  "D-Pad Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,      "Run / Alt-Fire" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,      "Jump / Confirm" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,      "Interact / Open Door" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,      "Look Center" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,      "Cycle Inventory Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,      "Cycle Inventory Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2,     "Use Inventory Item" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2,     "Fire" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3,     "Toggle Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3,     "180 Turn" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Automap" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START,  "Pause Menu" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Strafe" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Move" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Look" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "Look Up/Down" },
		{ 0 },
	},
	{	// gamekey,             menukey      (indexed by RETRO_DEVICE_ID_JOYPAD)
		{ &key_speed,           &key_menu_backspace }, // 0  B  : Run / Alt-Fire
		{ &key_use,             &key_menu_enter },     // 1  Y  : Look Center (stand-in: use)
		{ &key_map,             &key_menu_backspace }, // 2  SELECT: Automap
		{ &key_menu_escape,     &key_menu_escape },    // 3  START : Pause Menu
		{ &key_map_up,          &key_menu_up },        // 4  UP
		{ &key_map_down,        &key_menu_down },      // 5  DOWN
		{ &key_map_left,        &key_menu_left },      // 6  LEFT
		{ &key_map_right,       &key_menu_right },     // 7  RIGHT
		{ &key_menu_enter,      &key_menu_enter },     // 8  A  : Jump / Confirm (stand-in)
		{ &key_use,             &key_menu_backspace }, // 9  X  : Interact / Open Door
		{ &key_weaponcycledown, &key_menu_left },      // 10 L1 : Cycle Inventory Left
		{ &key_weaponcycleup,   &key_menu_right },     // 11 R1 : Cycle Inventory Right
		{ &key_use,             &key_menu_backspace }, // 12 L2 : Use Inventory Item (stand-in: use)
		{ &key_fire,            &key_menu_enter },     // 13 R2 : Fire
		{ &key_autorun,         &key_menu_enter },     // 14 L3 : Toggle Run
		{ &key_reverse,         &key_menu_backspace }, // 15 R3 : 180 Turn
	},
	16,
};

/* Heretic "Gamepad Classic" layout: the PS1-style Doom classic mapping
 * with Heretic-appropriate labels (the shoulder weapon-cycle buttons
 * double as inventory cycling). Same engine binds as Doom classic. */
static gamepad_layout_t gp_heretic_classic = {
	{
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,   "D-Pad Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP,     "D-Pad Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,   "D-Pad Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT,  "D-Pad Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,      "Strafe" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,      "Use / Open Door" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,      "Fire" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,      "Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,      "Strafe Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,      "Strafe Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2,     "Cycle Inventory Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2,     "Cycle Inventory Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3,     "Toggle Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3,     "180 Turn" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Automap" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START,  "Pause Menu" },
		{ 0 },
	},
	{	// gamekey,             menukey      (indexed by RETRO_DEVICE_ID_JOYPAD)
		{ &key_strafe,          &key_menu_backspace }, // 0  B
		{ &key_speed,           &key_menu_backspace }, // 1  Y
		{ &key_map,             &key_menu_backspace }, // 2  SELECT
		{ &key_menu_escape,     &key_menu_escape },    // 3  START
		{ &key_up,              &key_menu_up },        // 4  UP
		{ &key_down,            &key_menu_down },      // 5  DOWN
		{ &key_left,            &key_menu_left },      // 6  LEFT
		{ &key_right,           &key_menu_right },     // 7  RIGHT
		{ &key_use,             &key_menu_enter },     // 8  A
		{ &key_fire,            &key_menu_enter },     // 9  X
		{ &key_strafeleft,      &key_menu_left },      // 10 L1
		{ &key_straferight,     &key_menu_right },     // 11 R1
		{ &key_weaponcycledown, &key_menu_backspace }, // 12 L2 : Cycle Inventory Left
		{ &key_weaponcycleup,   &key_menu_enter },     // 13 R2 : Cycle Inventory Right
		{ &key_autorun,         &key_menu_enter },     // 14 L3
		{ &key_reverse,         &key_menu_backspace }, // 15 R3
	},
	16,
};

/* "Hexen Gamepad Modern" layout.
 *
 * Hexen on a modern pad: sticks move and turn, triggers run and fire, and
 * the Hexen-specific actions sit on real engine binds (key_jump,
 * key_use_artifact, key_inv_left / key_inv_right, key_fly_up /
 * key_fly_down) rather than stand-ins.  With only four weapons per class
 * the weapon cycle moves to the d-pad, freeing the shoulders for the
 * inventory and the face buttons for Jump and the artifact.
 *
 *   Left stick : Move / Strafe        Right stick: Turn
 *   R2 / L2    : Fire / Run           L1 / R1    : Cycle inventory
 *   A          : Jump                 Y          : Use / open door
 *   X          : Use inventory item   B          : Show last message
 *   D-pad Up/Down   : Fly up / down (with the Wings of Wrath)
 *   D-pad Left/Right: Previous / next weapon
 */
static gamepad_layout_t gp_hexen_modern = {
	{
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,   "Previous Weapon" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP,     "Fly Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,   "Fly Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT,  "Next Weapon" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,      "Show Last Message" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,      "Jump" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,      "Use Inventory Item" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,      "Use / Open Door" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,      "Cycle Inventory Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,      "Cycle Inventory Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2,     "Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2,     "Fire" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3,     "Toggle Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3,     "180 Turn" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Automap" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START,  "Pause Menu" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Strafe" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Move" },
		{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Turn" },
		{ 0 },
	},
	{	// gamekey,             menukey      (indexed by RETRO_DEVICE_ID_JOYPAD)
		{ &key_enter,           &key_menu_backspace }, // 0  B  : Show Last Message
		{ &key_use,             &key_menu_enter },     // 1  Y  : Use / Open Door
		{ &key_map,             &key_menu_backspace }, // 2  SELECT: Automap
		{ &key_menu_escape,     &key_menu_escape },    // 3  START : Pause Menu
		{ &key_fly_up,          &key_menu_up },        // 4  UP : Fly Up
		{ &key_fly_down,        &key_menu_down },      // 5  DOWN : Fly Down
		{ &key_weaponcycledown, &key_menu_left },      // 6  LEFT : Previous Weapon
		{ &key_weaponcycleup,   &key_menu_right },     // 7  RIGHT: Next Weapon
		{ &key_jump,            &key_menu_enter },     // 8  A  : Jump
		{ &key_use_artifact,    &key_menu_backspace }, // 9  X  : Use Inventory Item
		{ &key_inv_left,        &key_menu_left },      // 10 L1 : Cycle Inventory Left
		{ &key_inv_right,       &key_menu_right },     // 11 R1 : Cycle Inventory Right
		{ &key_speed,           &key_menu_backspace }, // 12 L2 : Run
		{ &key_fire,            &key_menu_enter },     // 13 R2 : Fire
		{ &key_autorun,         &key_menu_enter },     // 14 L3 : Toggle Run
		{ &key_reverse,         &key_menu_backspace }, // 15 R3 : 180 Turn
	},
	16,
};

/* "Hexen Gamepad Classic" layout: the PS1-style classic mapping with the
 * Hexen actions on real binds.  Run becomes the L3 toggle so that Jump can
 * take the Y face button; the shoulders cycle the inventory, the triggers
 * cycle the four weapons, and the right stick click uses the selected
 * artifact. */
static gamepad_layout_t gp_hexen_classic = {
	{
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,   "D-Pad Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP,     "D-Pad Up" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,   "D-Pad Down" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT,  "D-Pad Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,      "Strafe" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,      "Use / Open Door" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,      "Fire" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,      "Jump" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,      "Cycle Inventory Left" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,      "Cycle Inventory Right" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2,     "Previous Weapon" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2,     "Next Weapon" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3,     "Toggle Run" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3,     "Use Inventory Item" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Automap" },
		{ 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START,  "Pause Menu" },
		{ 0 },
	},
	{	// gamekey,             menukey      (indexed by RETRO_DEVICE_ID_JOYPAD)
		{ &key_strafe,          &key_menu_backspace }, // 0  B  : Strafe
		{ &key_jump,            &key_menu_backspace }, // 1  Y  : Jump
		{ &key_map,             &key_menu_backspace }, // 2  SELECT: Automap
		{ &key_menu_escape,     &key_menu_escape },    // 3  START : Pause Menu
		{ &key_up,              &key_menu_up },        // 4  UP
		{ &key_down,            &key_menu_down },      // 5  DOWN
		{ &key_left,            &key_menu_left },      // 6  LEFT
		{ &key_right,           &key_menu_right },     // 7  RIGHT
		{ &key_use,             &key_menu_enter },     // 8  A  : Use / Open Door
		{ &key_fire,            &key_menu_enter },     // 9  X  : Fire
		{ &key_inv_left,        &key_menu_left },      // 10 L1 : Cycle Inventory Left
		{ &key_inv_right,       &key_menu_right },     // 11 R1 : Cycle Inventory Right
		{ &key_weaponcycledown, &key_menu_backspace }, // 12 L2 : Previous Weapon
		{ &key_weaponcycleup,   &key_menu_enter },     // 13 R2 : Next Weapon
		{ &key_autorun,         &key_menu_enter },     // 14 L3 : Toggle Run
		{ &key_use_artifact,    &key_menu_backspace }, // 15 R3 : Use Inventory Item
	},
	16,
};

/* Keyboard / mouse descriptors.  Unlike the gamepad layouts these document
 * the keyboard keys the Raven games bind: movement / fire / use plus the
 * inventory and flight keys.  Heretic uses spacebar for Use; Hexen reserves
 * spacebar for Jump (added separately) and uses E for Use. */
static const struct retro_input_descriptor kbd_heretic_desc[] = {
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_UP,       "Move Forward" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_DOWN,     "Move Backward" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_LEFT,     "Turn Left" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_RIGHT,    "Turn Right" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_LCTRL,    "Fire" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_SPACE,    "Use / Open Door" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_e,        "Use / Open Door" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_LSHIFT,   "Run" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_LALT,     "Strafe" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_q,        "Use Inventory Item" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_c,        "Previous Inventory Item" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_v,        "Next Inventory Item" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_x,        "Fly Up" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_z,        "Fly Down" },
	{ 0 },
};

static const struct retro_input_descriptor kbd_hexen_desc[] = {
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_UP,       "Move Forward" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_DOWN,     "Move Backward" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_LEFT,     "Turn Left" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_RIGHT,    "Turn Right" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_LCTRL,    "Fire" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_e,        "Use / Open Door" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_SPACE,    "Jump" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_LSHIFT,   "Run" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_LALT,     "Strafe" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_q,        "Use Inventory Item" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_c,        "Previous Inventory Item" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_v,        "Next Inventory Item" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_x,        "Fly Up" },
	{ 0, RETRO_DEVICE_KEYBOARD, 0, RETROK_z,        "Fly Down" },
	{ 0 },
};

static struct retro_rumble_interface rumble = {0};
static bool rumble_enabled                  = false;
static uint16_t rumble_damage_strength      = 0;
static int16_t rumble_damage_counter        = -1;
static uint16_t rumble_touch_strength       = 0;
static int16_t rumble_touch_counter         = -1;

void retro_set_rumble_damage(int damage, float duration)
{
   /* Rumble scales linearly from 0xFFF to 0xFFFF
    * as damage increases from 1 to 80 */
   int capped_damage = (damage < 80) ? damage : 80;
   uint16_t strength = 0;

   if (!rumble.set_rumble_state ||
       (!rumble_enabled && (capped_damage > 0)))
      return;

   if ((capped_damage > 0) && (duration > 0.0f))
   {
      strength = 0xFFF + (capped_damage * 0x300);
      rumble_damage_counter = (int16_t)((duration * (float)tic_vars.fps / 1000.0f) + 1.0f);
   }

   /* Return early if:
    * - strength and last set value are both zero
    * - strength is greater than zero but less than
    *   (or equal to) last set value */
   if (((strength == 0) && (rumble_damage_strength == 0)) ||
       ((strength > 0) && (strength <= rumble_damage_strength)))
      return;

   rumble.set_rumble_state(0, RETRO_RUMBLE_STRONG, strength);
   rumble_damage_strength = strength;
}

void retro_set_rumble_touch(unsigned intensity, float duration)
{
   /* Rumble scales linearly from 0x1FE to 0xFFFF
    * as intensity increases from 1 to 20 */
   unsigned capped_intensity = (intensity < 20) ? intensity : 20;
   uint16_t strength         = 0;

   if (!rumble.set_rumble_state ||
       (!rumble_enabled && (capped_intensity > 0)))
      return;

   if ((capped_intensity > 0) && (duration > 0.0f))
   {
      strength             = 0x1FE + (capped_intensity * 0xCB3);
      rumble_touch_counter = (int16_t)((duration * (float)tic_vars.fps / 1000.0f) + 1.0f);
   }

   /* Return early if strength matches last
    * set value */
   if (strength == rumble_touch_strength)
      return;

   rumble.set_rumble_state(0, RETRO_RUMBLE_WEAK, strength);
   rumble_touch_strength = strength;
}

/**
 * FindFileInDir
 **
 * Checks if directory contains a file with given name and extension.
 * returns the path to the file if it exists and is readable or NULL otherwise
 *
 * On case-sensitive filesystems (Linux, *BSD, macOS HFS+ case-sensitive,
 * etc.) the literal-name path_is_valid() check fails when the on-disk
 * file uses different letter case than the caller asked for.  This
 * affects users a lot in practice: many distributions of the original
 * IWADs ship the file as DOOM.WAD / DOOM2.WAD / etc., while the
 * engine consistently asks lowercase -- standard_iwads[] entries are
 * all lowercase, hu_stuff and elsewhere look up "prboom.wad" in
 * lowercase, and the basename copied to -iwad from the libretro
 * frontend preserves whatever case the user-selected file had.  See
 * issues #186 ("WAD detection should not be case sensitive") and
 * #188 ("Doom1.wad megawads don't work" -- same root cause, exposed
 * via the IWAD-not-found path when a Doom 1 PWAD is loaded next to
 * an uppercase DOOM.WAD).
 *
 * So `dir` is listed, once a game, via the libretro VFS dirent API, and
 * searched for the literal name and then for an entry whose name matches `wfname`
 * (+ optional ext) case-insensitively.  On a hit we rebuild the
 * result path with the actual on-disk filename so subsequent
 * filestream_open calls see a path that resolves.
 *
 * On Windows the literal-name path_is_valid() succeeds regardless
 * of casing (NTFS / FAT are case-insensitive at the OS layer), so
 * the fallback never fires there.
 *
 * The walk goes through retro_dirent, not the local implementation
 * behind it.  vfs_hybrid installs itself over dirent at
 * retro_set_environment, and on a sandboxed platform the content the
 * user picked is reachable only through the frontend's VFS -- called
 * directly, the local implementation opens nothing there and this
 * fallback silently does not happen on exactly the platform whose
 * users need it.  Plain paths still go local-first through the hybrid,
 * so desktop behaviour and cost are unchanged. */
/* What is in the directories that are searched, each read once a game.
 * The song a level plays is looked for by name in all of them, and with
 * this that touches no disk while the game runs. */
typedef struct
{
   char  *dir;
   char  *names;     /* one after the other, a NUL after each */
   size_t size;
} dir_list_t;

static dir_list_t *dir_lists;
static int         num_dir_lists;

static void dir_lists_free(void)
{
   while (num_dir_lists > 0)
   {
      num_dir_lists--;
      free(dir_lists[num_dir_lists].dir);
      free(dir_lists[num_dir_lists].names);
   }
   free(dir_lists);
   dir_lists = NULL;
}

/* NULL for one that cannot be read, and none is kept of it */
static const dir_list_t *dir_list(const char *dir)
{
   struct RDIR *dh;
   dir_list_t  *grown, *l;
   size_t       room = 0;
   int          i;

   for (i = 0; i < num_dir_lists; i++)
      if (!strcmp(dir_lists[i].dir, dir))
         return dir_lists[i].names ? &dir_lists[i] : NULL;
   grown = (dir_list_t *)realloc(dir_lists,
         (num_dir_lists + 1) * sizeof(*dir_lists));
   if (!grown)
      return NULL;
   dir_lists = grown;
   l         = &dir_lists[num_dir_lists];
   memset(l, 0, sizeof(*l));
   if (!(l->dir = strdup(dir)))
      return NULL;
   num_dir_lists++;
   dh = retro_opendir(dir);
   /* one that is not there has nothing in it */
   if (!dh && path_is_directory(dir))
      return NULL;
   l->names = (char *)malloc(room = 4096);
   while (l->names && dh && retro_readdir(dh))
   {
      const char *name = retro_dirent_get_name(dh);
      size_t      len  = name ? strlen(name) + 1 : 0;

      if (l->size + len > room)
      {
         char *more = (char *)realloc(l->names, room = (l->size + len) * 2);
         if (!more)
         {
            free(l->names);
            l->names = NULL;
            break;
         }
         l->names = more;
      }
      if (len)
         memcpy(l->names + l->size, name, len);
      l->size += len;
   }
   if (dh)
      retro_closedir(dh);
   return l->names ? l : NULL;
}

/* The entry called `wfname`, or else one that is but for the case. */
static char *find_in_dir_list(const dir_list_t *l, const char *wfname,
                              const char *ext)
{
   const size_t stem  = strlen(wfname);
   const char  *found = NULL;
   char        *match;
   size_t       at;

   if (!ext)
      ext = "";
   for (at = 0; at < l->size; at += strlen(l->names + at) + 1)
   {
      const char *name = l->names + at;
      if (strncasecmp(name, wfname, stem) || strcasecmp(name + stem, ext))
         continue;
      if (!found)
         found = name;
      if (!strncmp(name, wfname, stem) && !strcmp(name + stem, ext))
      {
         found = name;
         break;
      }
   }
   if (!found)
      return NULL;
   match = (char *)malloc(strlen(l->dir) + 1 + strlen(found) + 1);
   if (match)
      sprintf(match, "%s%c%s", l->dir, DIR_SLASH, found);
   return match;
}

static char *find_in_dir_case_insensitive(const char *dir,
                                          const char *wfname,
                                          const char *ext)
{
   const dir_list_t *l = dir && wfname ? dir_list(dir) : NULL;
   return l ? find_in_dir_list(l, wfname, ext) : NULL;
}

/* Given an absolute or already-prefixed file path, return a strdup'd
 * version with the correct on-disk case for the final component,
 * even if the supplied case doesn't match.  Returns NULL if no
 * matching entry is in the directory.  Useful for resolving entries
 * a user typed into an m3u playlist (`doom2.wad`) when the on-disk
 * file is `DOOM2.WAD`: filestream_open won't tolerate the mismatch
 * on case-sensitive filesystems.
 *
 * If the supplied path already resolves verbatim, returns a plain
 * strdup of it -- no directory scan, no allocation churn beyond
 * the dup.  Only the case-mismatch path triggers an opendir + scan.
 *
 * Only the final component is case-folded; the directory portion
 * is taken as-is.  In practice the directory is one the frontend
 * handed us (already correctly cased) and only the basename came
 * from user-typed input. */
static char *canonicalize_path_casefold(const char *path)
{
   char *sep;
   char *dir;
   char *match;

   if (!path || !*path)
      return NULL;
   if (path_is_valid(path))
      return strdup(path);

   /* Split into dir + basename. */
   sep = strrchr(path, '/');
   if (!sep)
      sep = strrchr(path, '\\');
   if (!sep)
      return NULL;  /* no directory component to scan */

   dir = malloc((sep - path) + 1);
   if (!dir)
      return NULL;
   memcpy(dir, path, sep - path);
   dir[sep - path] = '\0';

   match = find_in_dir_case_insensitive(dir, sep + 1, NULL);
   free(dir);
   return match;
}

static char *FindFileInDir(const char* dir, const char* wfname, const char* ext)
{
   char * p;
   const dir_list_t *l = dir && !strpbrk(wfname, "/\\") ? dir_list(dir) : NULL;
   /* Precalculate a length we will need in the loop */
   size_t pl = strlen(wfname) + (ext ? strlen(ext) : 0) + 4;

   if(!dir)
   {
      if (!(p = malloc(pl)))
         return NULL;
      strcpy(p, wfname);
   }
   else
   {
     if (!(p = malloc(strlen(dir) + pl)))
        return NULL;
     sprintf(p, "%s%c%s", dir, DIR_SLASH, wfname);
   }

   if (ext && ext[0] != '\0')
      strcat(p, ext);

   /* the directory is known already: no need to go to the disk */
   if (l)
   {
      free(p);
      p = find_in_dir_list(l, wfname, ext);
      if (log_cb)
         log_cb(RETRO_LOG_DEBUG, "FindFileInDir: %s %s%s in %s\n",
                p ? "found" : "not found", wfname, ext ? ext : "", dir);
      return p;
   }

   if (path_is_valid(p))
   {
      if (log_cb)
         log_cb(RETRO_LOG_DEBUG, "FindFileInDir: found %s\n", p);
      return p;
   }

   /* Case-insensitive fallback for case-sensitive filesystems.  See
    * the comment on find_in_dir_case_insensitive() above.  Only
    * attempted when a real directory was supplied (the no-dir branch
    * above is for callers passing already-prefixed paths). */
   if (dir)
   {
      char *cif = find_in_dir_case_insensitive(dir, wfname, ext);
      if (cif)
      {
         free(p);
         if (log_cb)
            log_cb(RETRO_LOG_DEBUG,
                   "FindFileInDir: case-insensitive match %s for %s\n",
                   cif, wfname);
         return cif;
      }
   }

   if (log_cb)
      /* an optional file that is not there is no error */
      log_cb(RETRO_LOG_DEBUG, "FindFileInDir: not found %s in %s\n", wfname, dir);

   free(p);
   return NULL;
}


static bool libretro_supports_bitmasks = false;

#ifdef PRBOOM_RENDER_PROFILE
/* The profiler's clock: the frontend's perf interface.  Built only with
 * RENDER_PROFILE=1; a normal build reads no clock at all. */
double I_RenderProfileUsec(void)
{
   if (perf_get_time_usec_cb)
      return (double)perf_get_time_usec_cb();
   return 0.0;
}
#endif

/* Raw-MIDI output bridge for the "libretro" MIDI Hardware player
 * (libretro_midiout.c).  These thin wrappers hide the frontend
 * retro_midi_interface so the player TU does not need libretro.h
 * globals.  I_LibretroMidiAvailable reports whether the frontend
 * gave us a usable, output-enabled MIDI interface; the player's
 * init/registersong decline when it returns 0. */
int I_LibretroMidiAvailable(void)
{
   if (!midi_iface_valid)
      return 0;
   /* output_enabled may be NULL on a partial interface, and may
    * toggle at runtime; treat a missing query as "no". */
   if (!midi_iface.write || !midi_iface.output_enabled)
      return 0;
   return midi_iface.output_enabled() ? 1 : 0;
}

/* Write one MIDI byte to the frontend.  delta_us is microseconds since
 * the previous write (the frontend uses it for output scheduling).
 * Returns 1 on success. */
int I_LibretroMidiWrite(unsigned char byte, unsigned delta_us)
{
   if (!midi_iface_valid || !midi_iface.write)
      return 0;
   return midi_iface.write(byte, (uint32_t)delta_us) ? 1 : 0;
}

/* Flush any buffered MIDI output.  Called once per rendered music
 * chunk after the player has emitted that chunk's events. */
void I_LibretroMidiFlush(void)
{
   if (midi_iface_valid && midi_iface.flush)
      midi_iface.flush();
}

/* Bounds for frontend-driven zone-cache sizing via
 * RETRO_ENVIRONMENT_GET_MEMORY_STATUS. The lump cache lives on top of the
 * WAD image (which is loaded separately with malloc), so we take only a
 * quarter of reported free memory, cap it at 1 GB -- ample for even the
 * largest PWADs, some of which exceed 600 MB -- and never drop below a
 * small floor. Non-MEMORY_LOW builds otherwise default to 0 (unlimited). */
#define ZONE_CAP_BYTES   (1024ULL * 1024ULL * 1024ULL)  /* 1 GB ceiling */
#define ZONE_FLOOR_BYTES (16ULL   * 1024ULL * 1024ULL)  /* sane minimum */

/* for a frontend that keeps no log: what logs need not ask */
static void RETRO_CALLCONV log_nowhere(enum retro_log_level level, const char *fmt, ...)
{
   (void)level;
   (void)fmt;
}

void retro_init(void)
{
   struct retro_log_callback log;
   unsigned level = 4;
   SCREENPITCH    = (SCREENWIDTH * SURFACE_PIXEL_DEPTH);

   Z_Init(); /* 1/18/98 killough: start up memory stuff first */

   if(environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
      log_cb = log.log;
   else
      log_cb = log_nowhere;

#ifndef MEMORY_LOW
   {
      /* Size the zone-cache limit to the host machine when the frontend can
       * report its memory, rather than leaving it unbounded. A value of 0
       * (the compile-time default here) means "no limit"; any positive value
       * is the size at which Z_Malloc starts purging PU_CACHE. Frontends that
       * do not implement the query leave that default in place. */
      struct retro_memory_status memstat;
      memstat.free = memstat.total = 0;
      if (environ_cb(RETRO_ENVIRONMENT_GET_MEMORY_STATUS, &memstat) && memstat.free)
      {
         unsigned long long budget = memstat.free / 4;
         if (budget > ZONE_CAP_BYTES)
            budget = ZONE_CAP_BYTES;
         if (budget < ZONE_FLOOR_BYTES)
            budget = ZONE_FLOOR_BYTES;
         Z_SetHeapCap((int)budget);
         if (log_cb)
            log_cb(RETRO_LOG_INFO,
                   "Frontend reports %llu MB free; capping Doom zone cache at %llu MB.\n",
                   (unsigned long long)(memstat.free >> 20),
                   (unsigned long long)(budget >> 20));
      }
      else if (log_cb)
         log_cb(RETRO_LOG_INFO,
                "No memory-status query; Doom zone cache left unlimited (default).\n");
   }
#endif

#ifdef PRBOOM_RENDER_PROFILE
   {
      /* the render profiler's timer */
      struct retro_perf_callback perf;
      if (environ_cb(RETRO_ENVIRONMENT_GET_PERF_INTERFACE, &perf))
         perf_get_time_usec_cb = perf.get_time_usec;
      else
         perf_get_time_usec_cb = NULL;
   }
#endif

   {
      /* Optional: raw-MIDI output interface for the "libretro" MIDI
       * Hardware option.  The frontend routes the bytes we write to a
       * real or virtual MIDI device.  Absent on most setups, in which
       * case the libretro MIDI player simply declines and the user
       * gets Adlib/Fluidsynth as before. */
      if (environ_cb(RETRO_ENVIRONMENT_GET_MIDI_INTERFACE, &midi_iface))
         midi_iface_valid = true;
      else
         midi_iface_valid = false;
   }

   /* Pixel format is negotiated in retro_load_game, once the "Color
    * Format" core option has been read -- it must be settled before any
    * surface, palette or lookup table is built, and retro_init runs before
    * the frontend can answer GET_VARIABLE. */

   if (environ_cb(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, NULL))
      libretro_supports_bitmasks = true;

   environ_cb(RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL, &level);
}

void retro_deinit(void)
{
   /* Joins and releases the wall-replay workers, if any were started. */
   R_WallReplayShutdown();

   libretro_supports_bitmasks = false;
   have_sw_fb                 = false;
   sw_fb_checked              = false;

   retro_set_rumble_damage(0, 0.0f);
   retro_set_rumble_touch(0, 0.0f);

   memset(&rumble, 0, sizeof(struct retro_rumble_interface));
   rumble_enabled         = false;
   rumble_damage_strength = 0;
   rumble_damage_counter  = -1;
   rumble_touch_strength  = 0;
   rumble_touch_counter   = -1;

   /* Free the dsdhacked growable tables and reset their globals to the
    * static seeds before the zone is torn down, so a subsequent content
    * load re-seeds cleanly instead of dangling. */
   dsda_FreeTables();

   /* Z_Close() must be the very last
    * function that is called, since
    * z_zone.h overrides malloc()/free()/etc.
    * (i.e. anything that calls free()
    * after Z_Close() will likely segfault) */
   Z_Close();
}

unsigned retro_api_version(void)
{
   return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "PrBoom";
#ifndef GIT_VERSION
#define GIT_VERSION ""
#endif
   info->library_version  = "v2.5.0" GIT_VERSION;
   info->need_fullpath    = true;
   info->valid_extensions = "wad|iwad|pwad|lmp|m3u|pk3|ipk3|zip|7z|rar|iso|img|cue|ccd";
   /* An archive comes as it is: it is a mod's, or has the game's whole
    * directory in it.  The frontend would hand over the first file in it
    * whose name it liked. */
   info->block_extract    = true;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
  switch(movement_smooth)
  {
    case 0:
      info->timing.fps = 35.0;
      break;
    case 1:
      info->timing.fps = 40.0;
      break;
    case 2:
      info->timing.fps = 50.0;
      break;
    case 3:
      info->timing.fps = 60.0;
      break;
    case 4:
      info->timing.fps = 70.0;
      break;
    case 5:
      info->timing.fps = 72.0;
      break;
    case 6:
      info->timing.fps = 75.0;
      break;
    case 7:
      info->timing.fps = 90.0;
      break;
    case 8:
      info->timing.fps = 100.0;
      break;
    case 9:
      info->timing.fps = 105.0;
      break;
    case 10:
      info->timing.fps = 119.0;
      break;
    case 11:
      info->timing.fps = 120.0;
      break;
    case 12:
      info->timing.fps = 140.0;
      break;
    case 13:
      info->timing.fps = 144.0;
      break;
    case 14:
      info->timing.fps = 155.0;
      break;
    case 15:
      info->timing.fps = 160.0;
      break;
    case 16:
      info->timing.fps = 165.0;
      break;
    case 17:
      info->timing.fps = 175.0;
      break;
    case 18:
      info->timing.fps = 180.0;
      break;
    case 19:
      info->timing.fps = 200.0;
      break;
    case 20:
      info->timing.fps = 210.0;
      break;
    case 21:
      info->timing.fps = 240.0;
      break;
    case 22:
      info->timing.fps = 244.0;
      break;
    case 23:
      info->timing.fps = 245.0;
      break;
    case 24:
      info->timing.fps = 280.0;
      break;
    case 25:
      info->timing.fps = 300.0;
      break;
    case 26:
      info->timing.fps = 315.0;
      break;
    case 27:
      info->timing.fps = 320.0;
      break;
    case 28:
      info->timing.fps = 350.0;
      break;
    case 29:
      info->timing.fps = 360.0;
      break;
    case 30:
      info->timing.fps = 385.0;
      break;
    case 31:
      info->timing.fps = 420.0;
      break;
    case 32:
      info->timing.fps = 455.0;
      break;
    case 33:
      info->timing.fps = 480.0;
      break;
    case 34:
      info->timing.fps = 490.0;
      break;
    case 35:
      info->timing.fps = 540.0;
      break;
    default:
      info->timing.fps = TICRATE;
      break;
  }
  info->timing.sample_rate    = (double)audio_sample_rate;
  info->geometry.base_width   = SCREENWIDTH;
  info->geometry.base_height  = SCREENHEIGHT;
  /* Report the geometry we actually render, not the compile-time ceiling.
   * Frontends size their video path from the cap and nothing else:
   * RetroArch takes next_pow2(MAX(max_width, max_height)) / 256 as its GL
   * input-texture scale, so MAX_SCREENWIDTH/HEIGHT here asks for a
   * 4096x4096 texture at every internal resolution, 320x200 included.
   * That is over GL_MAX_TEXTURE_SIZE on GLES2 parts such as the Raspberry
   * Pi's VC4 (2048), where glTexImage2D returns GL_INVALID_VALUE and video
   * driver init aborts; where it does fit it still costs ~128MB of
   * frontend-side staging buffers to carry a 320x200 frame.
   *
   * The aspect selector can widen SCREENWIDTH past this cap at runtime;
   * I_ApplyAspectRatio renegotiates via SET_SYSTEM_AV_INFO when it does. */
  info->geometry.max_width    = SCREENWIDTH;
  info->geometry.max_height   = SCREENHEIGHT;
  if (HW_Renderer() != HW_R_SOFTWARE)
  {
    /* a hardware frame is the software size times the scale */
    info->geometry.base_width  *= hw_scale_option;
    info->geometry.base_height *= hw_scale_option;
    info->geometry.max_width   *= hw_scale_option;
    info->geometry.max_height  *= hw_scale_option;
  }
  advertised_max_width        = SCREENWIDTH;
  advertised_max_height       = SCREENHEIGHT;
  switch (render_aspect)
  {
    case 1:  info->geometry.aspect_ratio = 16.0 / 9.0;  break;
    case 2:  info->geometry.aspect_ratio = 16.0 / 10.0; break;
    case 3:  info->geometry.aspect_ratio = 32.0 / 9.0;  break;
    case 4:  info->geometry.aspect_ratio = 64.0 / 27.0; break;
    default: info->geometry.aspect_ratio = 4.0 / 3.0;   break;
  }
}


void retro_set_environment(retro_environment_t cb)
{
   static bool libretro_supports_option_categories = false;
   static const struct retro_controller_description port[] = {
		{ "Doom Gamepad Modern (OG Xbox Doom 3)", RETROPAD_MODERN },
		{ "Doom Gamepad Classic (PS1)", RETROPAD_CLASSIC },
		{ "Doom RetroKeyboard/Mouse", RETRO_DEVICE_KEYBOARD },
		{ 0 },
   };

	static const struct retro_controller_info ports[] = {
		{ port, 3 },
		{ NULL, 0 },
	};

	environ_cb = cb;

   libretro_set_core_options(environ_cb,
         &libretro_supports_option_categories);

	cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports);

#ifndef STATIC_LINKING
   /*
      Hybrid VFS replaces the wholesale v1 adoption. What changes:
      desktop drops the per-operation frontend indirection this core
      has paid on every read since the original VFS conversion (the
      local implementation serves plain paths directly); sandboxed
      platforms keep frontend reachability for content, and GAIN
      stat/dirent coverage the old v1-only wiring never had - path and
      dirent ops now route through the same hybrid instead of always
      going local. log_cb is not yet set at set_environment time;
      the hybrid treats NULL as no-log.

      Statically linked builds skip this on purpose: frontend and core
      share one libretro-common, so the "frontend VFS" and the local
      implementation are the same code, and rerouting the shared global
      filestream state through the environment callback would only
      re-add the indirection the hybrid exists to remove (it is also
      what forced our file_stream.o into the frontend link - see
      Makefile.common).
   */
   vfs_hybrid_init(cb, log_cb);
#endif
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
	if (port)
		return;

	switch (device)
	{
		case RETROPAD_CLASSIC:
			doom_devices[port] = RETROPAD_CLASSIC;
			{
				extern dbool heretic, hexen;
				environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
				           hexen   ? gp_hexen_classic.desc :
				           heretic ? gp_heretic_classic.desc : gp_classic.desc);
			}
			break;
		case RETROPAD_MODERN:
			doom_devices[port] = RETROPAD_MODERN;
			{
				extern dbool heretic, hexen;
				environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
				           hexen   ? gp_hexen_modern.desc :
				           heretic ? gp_heretic_modern.desc : gp_modern.desc);
			}
			break;
		case RETRO_DEVICE_KEYBOARD:
			doom_devices[port] = RETRO_DEVICE_KEYBOARD;
			{
				extern dbool heretic, hexen;
				if (hexen)
					environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
					           (void *)kbd_hexen_desc);
				else if (heretic)
					environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
					           (void *)kbd_heretic_desc);
				else
					environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
					           gp_classic.desc);
			}
			break;
		default:
			if (log_cb)
				log_cb(RETRO_LOG_ERROR, "Invalid libretro controller device, using default: RETROPAD_CLASSIC\n");
			doom_devices[port] = RETROPAD_CLASSIC;
			{
				extern dbool heretic, hexen;
				environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
				           hexen   ? gp_hexen_classic.desc :
				           heretic ? gp_heretic_classic.desc : gp_classic.desc);
			}
	}
}

void retro_set_audio_sample(retro_audio_sample_t cb)
{
   /* Stubbed -- this core uses retro_set_audio_sample_batch instead.
    * The libretro frontend always calls this setter, so we keep the
    * symbol but ignore the callback. */
   (void)cb;
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
   audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb)
{
   input_poll_cb = cb;
}

void retro_set_input_state(retro_input_state_t cb)
{
   input_state_cb = cb;
}

void retro_set_video_refresh(retro_video_refresh_t cb)
{
   video_cb = cb;
}

void retro_reset(void)
{
   M_EndGame(0);
}

extern dbool   quit_pressed;

/* Snap an arbitrary host rate to the nearest rate prboom renders at. */
static int prboom_nearest_supported_rate(unsigned host_rate)
{
   if      (host_rate <= (32000u + 44100u) / 2) return 32000;
   else if (host_rate <= (44100u + 48000u) / 2) return 44100;
   else if (host_rate <= (48000u + 96000u) / 2) return 48000;
   return 96000;
}

/* Resolve the "Sound Samplerate (Hint)" core option to a concrete rate and
 * apply it.  "auto" asks the frontend for its target rate via
 * RETRO_ENVIRONMENT_GET_TARGET_SAMPLE_RATE and snaps to the nearest
 * supported value (falling back to 44100 if the frontend doesn't implement
 * the call).  Updates audio_sample_rate and, when the sound system is
 * already up, retunes it through I_SetSoundRate.  The AV-info side effects
 * (timing.sample_rate, SET_SYSTEM_AV_INFO) are handled by
 * R_InitInterpolation, which the caller invokes after content is loaded. */
static void update_audio_samplerate(void)
{
   struct retro_variable var;
   int chosen = 44100;

   var.key   = "prboom-sound_samplerate";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "auto"))
      {
         unsigned host_rate = 0;
         if (environ_cb(RETRO_ENVIRONMENT_GET_TARGET_SAMPLE_RATE, &host_rate)
               && host_rate > 0)
            chosen = prboom_nearest_supported_rate(host_rate);
         else
            chosen = 44100;  /* frontend can't tell us; safe default */
      }
      else
         chosen = atoi(var.value);  /* "32000".."96000" */
   }

   audio_sample_rate = chosen;

   /* If the sound system is already running (option toggled in-game), apply
    * immediately; otherwise this just primes snd_samplerate_output for the
    * upcoming I_InitSound/I_InitMusic.  I_SetSoundRate clamps, no-ops when
    * unchanged, and re-tunes SFX + music as needed. */
   I_SetSoundRate(chosen);
}

/* Version-1 HDR presentation block.  The caller-zeroed, versioned struct
 * is the contract, so every field is set before the call. */
static void I_InitHDRMetadata(struct retro_hdr_metadata *m)
{
   unsigned i;
   m->version           = 1;
   m->size              = sizeof(*m);
   m->output_mode       = 0;
   m->source_formats    = 0;
   m->paper_white_nits  = 0.0f;
   m->max_nits          = 0.0f;
   m->min_nits          = 0.0f;
   m->expand_gamut      = 0;
   m->max_cll           = 0.0f;
   m->max_fall          = 0.0f;
   m->color_primaries   = 0;
   m->transfer_function = 0;
   m->passthrough       = false;
   m->tonemap_operator  = 0;
   for (i = 0; i < sizeof(m->reserved) / sizeof(m->reserved[0]); i++)
      m->reserved[i] = 0;
}

static bool I_QueryHDRMetadata(struct retro_hdr_metadata *m)
{
   I_InitHDRMetadata(m);
   return environ_cb
       && environ_cb(RETRO_ENVIRONMENT_GET_HDR_METADATA, m);
}

/* Internal resolution that fills the display: the panel's native size from
 * GET_DISPLAY_METADATA, mapped onto the 320x200 grid in steps of 32x20.
 * A 320x200 frame is shown 4:3, so n steps cover 32n x 24n panel pixels;
 * the larger n that fits both panel axes wins, and the aspect-ratio
 * selector widens from that 4:3 reference as for any listed size.  False
 * when the frontend does not report the geometry. */
static bool I_AutoResolution(unsigned *w, unsigned *h)
{
   struct retro_display_metadata d;
   unsigned i, n;

   d.version              = 1;
   d.size                 = sizeof(d);
   d.geo.native_width     = 0;
   d.geo.native_height    = 0;
   d.geo.width_mm         = 0;
   d.geo.height_mm        = 0;
   d.geo.refresh_min_mHz  = 0;
   d.geo.refresh_max_mHz  = 0;
   I_InitHDRMetadata(&d.hdr);
   d.caps.peak_nits          = 0.0f;
   d.caps.min_nits           = 0.0f;
   d.caps.max_frame_avg_nits = 0.0f;
   for (i = 0; i < sizeof(d.caps.primaries_xy) / sizeof(d.caps.primaries_xy[0]); i++)
      d.caps.primaries_xy[i] = 0;
   d.caps.supported_eotf_mask = 0;
   d.caps.edid_gamma_x100     = 0;
   d.caps.capability_source   = 0;

   if (!environ_cb
         || !environ_cb(RETRO_ENVIRONMENT_GET_DISPLAY_METADATA, &d)
         || !d.geo.native_width || !d.geo.native_height)
      return false;

   n = d.geo.native_height / 24;
   if (d.geo.native_width / 32 < n)
      n = d.geo.native_width / 32;
   if (n < 10)
      n = 10;
   *w = 32 * n;
   *h = 20 * n;
   return true;
}

/*
 * I_NegotiatePixelFormat
 *
 * Settle the output pixel format for the whole session, from the "Color
 * Format" core option.  Must run before update_variables() computes
 * SCREENPITCH and before any surface, palette or lookup table is built --
 * SURFACE_PIXEL_DEPTH is derived from the result.
 *
 * The 30-bit path is gated on the HDR10 bit of source_formats from
 * RETRO_ENVIRONMENT_GET_HDR_METADATA rather than on SET_PIXEL_FORMAT alone.  SET_PIXEL_FORMAT accepts
 * XRGB2101010 unconditionally and the frontend silently narrows the frame
 * to 8 bits when the active video driver cannot present a 10-bit surface,
 * so acceptance says nothing about what reaches the display.  Worse, that
 * narrowing truncates, while our own XRGB8888 path rounds -- so on a
 * non-capable driver the 10-bit renderer is not merely wasted work, it is
 * measurably worse output than just rendering 24-bit.  Query the real
 * capability and drop to 24-bit when it is not there.
 *
 * A frontend that does not recognise the call returns false, which is
 * treated as "no guarantee of native 10-bit" -- the safe default, and the
 * same branch we take for a non-capable driver.
 */

/* --- hardware renderers (src/hw) ---------------------------------------
 * The Renderer option picks one; the context is asked for here, before
 * the game starts, and the renderer comes up in context_reset. */
#ifdef HAVE_HW_RENDER
hw_environ_t hw_environ;
struct retro_hw_render_callback hw_render_cb;

void hw_log(const char *fmt, ...)
{
   char buf[512];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);
   buf[sizeof(buf) - 1] = 0;
   if (log_cb)
      log_cb(RETRO_LOG_INFO, "%s", buf);
}

static int hw_environ_wrap(unsigned cmd, void *data)
{
   return environ_cb && environ_cb(cmd, data) ? 1 : 0;
}

static void hw_context_reset(void)   { HW_ContextReset(); }
static void hw_context_destroy(void) { HW_ContextDestroy(); }

#if defined(_WIN32) && defined(HAVE_HW_D3D11)
static struct retro_hw_render_context_negotiation_interface_d3d11_min
{
   enum retro_hw_render_context_negotiation_interface_type interface_type;
   unsigned interface_version;
   unsigned max_render_interface_version;
} hw_d3d11_negotiation = { RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11, 1, 2 };
#endif
#if defined(_WIN32) && defined(HAVE_HW_D3D12)
static struct retro_hw_render_context_negotiation_interface_d3d12_min
{
   enum retro_hw_render_context_negotiation_interface_type interface_type;
   unsigned interface_version;
   unsigned max_render_interface_version;
} hw_d3d12_negotiation = { RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12, 1, 2 };
#endif

static int hw_try(enum hw_renderer r)
{
   if (!HW_Select(r))
      return 0;
   memset(&hw_render_cb, 0, sizeof(hw_render_cb));
   hw_render_cb.context_reset      = hw_context_reset;
   hw_render_cb.context_destroy    = hw_context_destroy;
   hw_render_cb.depth              = true;
   hw_render_cb.bottom_left_origin = true;
   switch (r)
   {
      case HW_R_GL1:
      case HW_R_ARB2:
      case HW_R_ES2:
#ifdef HAVE_OPENGLES
         if (r != HW_R_ES2)
            goto fail;
         hw_render_cb.context_type = RETRO_HW_CONTEXT_OPENGLES2;
#else
         hw_render_cb.context_type = RETRO_HW_CONTEXT_OPENGL;
#endif
         break;
      case HW_R_ES3:
#ifdef HAVE_OPENGLES
         hw_render_cb.context_type = RETRO_HW_CONTEXT_OPENGLES3;
#else
         hw_render_cb.context_type  = RETRO_HW_CONTEXT_OPENGL_CORE;
         hw_render_cb.version_major = 3;
         hw_render_cb.version_minor = 3;
#endif
         break;
      case HW_R_ES31:
#ifdef HAVE_OPENGLES
         hw_render_cb.context_type  = RETRO_HW_CONTEXT_OPENGLES_VERSION;
         hw_render_cb.version_major = 3;
         hw_render_cb.version_minor = 1;
#else
         hw_render_cb.context_type  = RETRO_HW_CONTEXT_OPENGL_CORE;
         hw_render_cb.version_major = 4;
         hw_render_cb.version_minor = 3;
#endif
         break;
      case HW_R_VULKAN:
         hw_render_cb.context_type  = RETRO_HW_CONTEXT_VULKAN;
         hw_render_cb.version_major = (1u << 22);   /* Vulkan 1.0 */
         break;
      case HW_R_D3D9:
         hw_render_cb.context_type  = RETRO_HW_CONTEXT_D3D9;
         hw_render_cb.version_major = 9;
         break;
      case HW_R_D3D11:
         hw_render_cb.context_type  = RETRO_HW_CONTEXT_D3D11;
         hw_render_cb.version_major = 11;
         break;
      case HW_R_D3D12:
         hw_render_cb.context_type  = RETRO_HW_CONTEXT_D3D12;
         hw_render_cb.version_major = 12;
         break;
      case HW_R_DEKO3D:
         hw_render_cb.context_type       = RETRO_HW_CONTEXT_DEKO3D;
         hw_render_cb.bottom_left_origin = false;   /* the image's first row is the top */
         break;
      case HW_R_METAL:
         hw_render_cb.context_type       = RETRO_HW_CONTEXT_METAL;
         hw_render_cb.bottom_left_origin = false;
         /* everything stays loaded when the frontend restarts its video:
          * it keeps the device and the queue */
         hw_render_cb.cache_context      = true;
         break;
      default:
         goto fail;
   }
#ifdef HAVE_HW_GL
   hw_gl_mode = r;
#endif
   if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw_render_cb))
      goto fail;
   hw_environ = hw_environ_wrap;
   /* the frame handed over without a copy, where the frontend has that */
   {
      struct retro_hw_render_context_negotiation_interface probe;
      memset(&probe, 0, sizeof(probe));
#if defined(_WIN32) && defined(HAVE_HW_D3D11)
      if (r == HW_R_D3D11)
      {
         probe.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11;
         if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe)
               && probe.interface_version >= 1)
            environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, &hw_d3d11_negotiation);
      }
#endif
#if defined(_WIN32) && defined(HAVE_HW_D3D12)
      if (r == HW_R_D3D12)
      {
         probe.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
         if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe)
               && probe.interface_version >= 1)
            environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, &hw_d3d12_negotiation);
      }
#endif
      (void)probe;
   }
   /* tells the frontend to make the context for its temporal upscaler */
   if (r == HW_R_VULKAN || r == HW_R_D3D12)
   {
      const struct retro_hw_render_upscaler_interface *up = NULL;
      environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, &up);
   }
   return 1;
fail:
   HW_Select(HW_R_SOFTWARE);
   return 0;
}

static void hw_negotiate(void)
{
   struct retro_variable var;
   enum hw_renderer want = HW_R_SOFTWARE;
   static const enum hw_renderer gl_chain[] =
      { HW_R_ES31, HW_R_ES3, HW_R_ES2, HW_R_ARB2, HW_R_GL1 };
   const char *name = "auto";
   int is_auto;
   unsigned i;

   var.key   = "prboom-renderer";
   var.value = NULL;
   HW_Select(HW_R_SOFTWARE);
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      name = var.value;
   is_auto = !strcmp(name, "auto");
   if      (!strcmp(name, "software")) return;
   else if (!strcmp(name, "gl1"))    want = HW_R_GL1;
   else if (!strcmp(name, "arb2"))   want = HW_R_ARB2;
   else if (!strcmp(name, "es2"))    want = HW_R_ES2;
   else if (!strcmp(name, "es3"))    want = HW_R_ES3;
   else if (!strcmp(name, "es31"))   want = HW_R_ES31;
   else if (!strcmp(name, "vulkan")) want = HW_R_VULKAN;
   else if (!strcmp(name, "d3d9"))   want = HW_R_D3D9;
   else if (!strcmp(name, "d3d11"))  want = HW_R_D3D11;
   else if (!strcmp(name, "d3d12"))  want = HW_R_D3D12;
   else if (!strcmp(name, "deko3d")) want = HW_R_DEKO3D;
   else if (!strcmp(name, "metal"))  want = HW_R_METAL;
   else if (is_auto)
   {
      /* the one that matches the frontend's video driver; asking for any
       * other could make the frontend change drivers.  A frontend that
       * does not answer at all is offered OpenGL, newest first. */
      unsigned pref = RETRO_HW_CONTEXT_DUMMY;
      /* the answer counts whatever the call returns: a frontend that
       * will not change drivers names its driver and returns false */
      environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &pref);
      if (pref == RETRO_HW_CONTEXT_DUMMY)
         pref = RETRO_HW_CONTEXT_OPENGL_CORE;
      switch (pref)
      {
         case RETRO_HW_CONTEXT_VULKAN:      want = HW_R_VULKAN; break;
         case RETRO_HW_CONTEXT_D3D9:        want = HW_R_D3D9;   break;
         case RETRO_HW_CONTEXT_D3D11:       want = HW_R_D3D11;  break;
         case RETRO_HW_CONTEXT_D3D12:       want = HW_R_D3D12;  break;
         case RETRO_HW_CONTEXT_DEKO3D:      want = HW_R_DEKO3D; break;
         case RETRO_HW_CONTEXT_METAL:       want = HW_R_METAL;  break;
         case RETRO_HW_CONTEXT_OPENGL_CORE: want = HW_R_ES31;   break;
         case RETRO_HW_CONTEXT_OPENGL:      want = HW_R_ES2;    break;
         case RETRO_HW_CONTEXT_OPENGLES2:   want = HW_R_ES2;    break;
         case RETRO_HW_CONTEXT_OPENGLES3:
         case RETRO_HW_CONTEXT_OPENGLES_VERSION: want = HW_R_ES3; break;
         default: break;
      }
#if defined(HAVE_HW_DEKO3D) && defined(__SWITCH__)
      /* the one there is: a frontend that keeps another driver says no */
      want = HW_R_DEKO3D;
#endif
   }
   if (want != HW_R_SOFTWARE)
   {
      if (hw_try(want))
         return;
      /* a GL mode the frontend has no context for steps down the list */
      for (i = 0; i < sizeof(gl_chain) / sizeof(gl_chain[0]); i++)
         if (want >= HW_R_GL1 && want <= HW_R_ES31 && gl_chain[i] < want && hw_try(gl_chain[i]))
            return;
   }
   /* software is the last resort, and for Auto not worth a warning */
   if (log_cb)
   {
      if (is_auto)
         log_cb(RETRO_LOG_INFO, "Renderer: no hardware renderer for this video driver; drawing in software.\n");
      else
         log_cb(RETRO_LOG_WARN, "Renderer '%s' is not available here; drawing in software.\n", name);
   }
}
#else
static void hw_negotiate(void) { }
#endif /* HAVE_HW_RENDER */

static void I_NegotiatePixelFormat(void)
{
   struct retro_variable var;
   enum retro_pixel_format fmt;
   int want = VID_MODE565;

   var.key   = "prboom-color_format";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "24bits (truecolor)"))
         want = VID_MODE8888;
      else if (!strcmp(var.value, "30bits (HDR)"))
         want = VID_MODEHDR10;
   }
#ifdef HAVE_HW_RENDER
   hw_hdr = 0;
   if (want == VID_MODEHDR10 && HW_Renderer() != HW_R_SOFTWARE && !HW_CanHDR())
      want = VID_MODE8888;
#endif

   if (want == VID_MODEHDR10)
   {
      /* HDR10 output is only worth attempting when the frontend can present
       * a 10-bit source end to end; PQ samples narrowed to 8 bits, or shown
       * on an SDR path, look badly wrong rather than merely coarse. */
      struct retro_hdr_metadata hdr;
      if (!I_QueryHDRMetadata(&hdr)
            || !(hdr.source_formats & RETRO_HDR_SOURCE_FORMAT_HDR10_2101010))
      {
         want = VID_MODE8888;
         if (log_cb)
            log_cb(RETRO_LOG_INFO,
                   "Color Format: HDR10 requested, but the frontend does "
                   "not present a 10-bit source natively -- using 24-bit "
                   "truecolor instead.\n");
      }
      else
      {
         /* Absolute luminance means the core has to know where the user
          * puts SDR white; everything ordinary is mapped there. */
         vid_paper_white_nits = (hdr.paper_white_nits > 0.0f)
                              ? hdr.paper_white_nits : 200.0f;
         vid_expand_gamut     = (int)hdr.expand_gamut;
         vid_max_nits         = (hdr.max_nits > 0.0f) ? hdr.max_nits : 0.0f;

         var.key   = "prboom-hdr_emissive";
         var.value = NULL;
         vid_emit_class = VID_EMIT_2X;
         if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
         {
            if      (!strcmp(var.value, "off")) vid_emit_class = VID_EMIT_NONE;
            else if (!strcmp(var.value, "4x"))  vid_emit_class = VID_EMIT_4X;
            else if (!strcmp(var.value, "8x"))  vid_emit_class = VID_EMIT_8X;
            else if (!strcmp(var.value, "auto")) vid_emit_class = VID_EMIT_AUTO;
            else                                vid_emit_class = VID_EMIT_2X;
         }
         if (log_cb)
         {
            static const char *gamut_name[4] =
               { "Accurate", "Expanded", "Wide", "Super" };
            /* Name the colour boost explicitly: getting it wrong desaturates
             * the image by ~40% against the SDR formats, and without it in
             * the log there is no way to tell a core that read the setting
             * from one built before the setting existed. */
            log_cb(RETRO_LOG_INFO,
                   "Color Format: HDR10, paper white %.0f nits, peak %.0f "
                   "nits, emissive %.1fx, colour boost %s.\n",
                   vid_paper_white_nits, vid_max_nits, VID_EmitScale(),
                   gamut_name[vid_expand_gamut & 3]);
         }
      }
   }

   /* Ask for the chosen format, degrading if the frontend refuses it. */
   for (;;)
   {
      if (want == VID_MODEHDR10)
         fmt = RETRO_PIXEL_FORMAT_HDR10_2101010;
      else if (want == VID_MODE8888)
         fmt = RETRO_PIXEL_FORMAT_XRGB8888;
      else
         fmt = RETRO_PIXEL_FORMAT_RGB565;

      if (environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
         break;

      if (want == VID_MODEHDR10)
      {
         want = VID_MODE8888;
         if (log_cb)
            log_cb(RETRO_LOG_WARN,
                   "Frontend rejected HDR10; falling back to XRGB8888.\n");
      }
      else if (want == VID_MODE8888)
      {
         want = VID_MODE565;
         if (log_cb)
            log_cb(RETRO_LOG_WARN,
                   "Frontend rejected XRGB8888; falling back to RGB565.\n");
      }
      else
      {
         /* RGB565 refused: the renderer cannot produce anything else that
          * is guaranteed, so log loudly rather than emitting pixels in an
          * unspecified format (wrong channel widths, smeared alpha). */
         if (log_cb)
            log_cb(RETRO_LOG_ERROR,
                   "Frontend rejected RGB565 pixel format -- this core "
                   "requires it.  Update RetroArch or your frontend to a "
                   "build that supports RGB565.\n");
         break;
      }
   }

   if (log_cb)
      log_cb(RETRO_LOG_INFO, "Color Format: %s (%d bytes/pixel).\n",
             (want == VID_MODEHDR10) ? "HDR10 (PQ Rec.2020, 10bpc)"
             : (want == VID_MODE8888)  ? "24-bit XRGB8888"
                                       : "16-bit RGB565",
             (want == VID_MODE565) ? 2 : 4);

#ifdef HAVE_HW_RENDER
   /* a hardware renderer encodes the frame itself, and takes the software
    * 2D layer as 8-bit colour */
   if (want == VID_MODEHDR10 && HW_Renderer() != HW_R_SOFTWARE)
   {
      hw_hdr = 1;
      want   = VID_MODE8888;
   }
#endif

   vid_mode       = want;
   vid_pixelbytes = (want == VID_MODE565) ? 2 : 4;

   /* The PQ <-> gamma tables the blend kernels use depend on paper white,
    * so build them once the format and that value are both settled. */
   if (want == VID_MODEHDR10)
      VID_BuildHDRTables();

}

static void update_variables(bool startup)
{
   struct retro_variable var;

   {
      struct retro_variable hv;
      hv.key   = "prboom-hw_scale";
      hv.value = NULL;
      if (startup && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &hv) && hv.value)
      {
         hw_scale_option = atoi(hv.value);
         if (hw_scale_option < 1) hw_scale_option = 1;
         if (hw_scale_option > 8) hw_scale_option = 8;
         HW_SetScale(hw_scale_option);
      }
   }

   /* Threaded wall rasterization.  Live-changeable: the replay reads the
    * worker count once per frame and the pool is only rebuilt when the
    * count actually changes. */
   var.key   = "prboom-render_threads";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      int nthreads;
      if (!strcmp(var.value, "OFF"))
         nthreads = 1;
      else if (!strcmp(var.value, "Auto"))
      {
         /* Four, not the core count.  Measured on a 16-core 9950X3D at
          * 2560x1600 over several samples per setting, medians were 902us at
          * four threads, 946us at eight and 960us at Auto-as-eight, so four
          * was simply the fastest configuration -- and far the steadiest, at
          * 3.2% spread against 9.7-15%.  The eight-thread samples were not
          * scattered around a mean but split into two clusters about 91us
          * apart, which is what thread placement across two CCDs looks like;
          * four threads fit on one and do not show it.  Eight and the rest
          * remain selectable explicitly. */
         nthreads = (int)cpu_features_get_core_amount();
         if (nthreads < 1)
            nthreads = 1;
         if (nthreads > 4)
            nthreads = 4;
      }
      else
         nthreads = atoi(var.value);
      R_SetRenderThreads(nthreads);
   }
   else
      R_SetRenderThreads(1);

   var.key   = "prboom-mmap_wads";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      prboom_mmap_wads = !strcmp(var.value, "enabled");

   if (startup)
   {
      var.key = "prboom-resolution";
      var.value = NULL;

      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value
            && !strcmp(var.value, "auto"))
      {
         unsigned aw = 320, ah = 200;
         if (I_AutoResolution(&aw, &ah))
         {
            if (log_cb)
               log_cb(RETRO_LOG_INFO, "Resolution: auto, %ux%u from the "
                     "display.\n", aw, ah);
         }
         else if (log_cb)
            log_cb(RETRO_LOG_INFO, "Resolution: auto, display size not "
                  "reported, using 320x200.\n");
         SCREENWIDTH  = aw;
         SCREENHEIGHT = ah;
      }
      else if (var.value)
      {
         char str[100];
         char *sep;
         strlcpy(str, var.value, sizeof(str));

         /* Parse "WIDTHxHEIGHT" without strtok: split on the first 'x'. */
         sep = strchr(str, 'x');
         if (sep)
            *sep = '\0';
#ifdef PSX
          {
             SCREENWIDTH = (unsigned long)strtol(str, NULL, 0);
	     SCREENPITCH = (SCREENWIDTH * SURFACE_PIXEL_DEPTH);
          }
          if (sep)
             SCREENHEIGHT = (unsigned long)strtol(sep + 1, NULL, 0);
#else
         {
            SCREENWIDTH = strtoul(str, NULL, 0);
	    SCREENPITCH = (SCREENWIDTH * SURFACE_PIXEL_DEPTH);
         }
         if (sep)
            SCREENHEIGHT = strtoul(sep + 1, NULL, 0);
#endif
      }

      if (var.value)
      {
         /* The menu only offers sizes the renderer supports, but an options
          * file can hold anything.  Above MAX_SCREENWIDTH x MAX_SCREENHEIGHT
          * the renderer's fixed-size tables overflow (3840x2160 crashed on
          * load), so scale an oversized request down to fit, keeping its
          * shape; anything unreadable or below 320x200 gets 320x200. */
         if (SCREENWIDTH < 320 || SCREENHEIGHT < 200)
         {
            if (log_cb)
               log_cb(RETRO_LOG_WARN, "Resolution \"%s\" not usable, using 320x200.\n", var.value);
            SCREENWIDTH  = 320;
            SCREENHEIGHT = 200;
         }
         else if (SCREENWIDTH > MAX_SCREENWIDTH || SCREENHEIGHT > MAX_SCREENHEIGHT)
         {
            unsigned long w = SCREENWIDTH, h = SCREENHEIGHT;
            /* the tighter of the two limits decides the scale */
            if ((unsigned long)MAX_SCREENWIDTH * h <= (unsigned long)MAX_SCREENHEIGHT * w)
            {
               SCREENWIDTH  = MAX_SCREENWIDTH;
               SCREENHEIGHT = (int)((h * MAX_SCREENWIDTH / w) & ~1UL);
            }
            else
            {
               SCREENHEIGHT = MAX_SCREENHEIGHT;
               SCREENWIDTH  = (int)((w * MAX_SCREENHEIGHT / h) & ~1UL);
            }
            if (SCREENWIDTH < 320)
               SCREENWIDTH = 320;
            if (SCREENHEIGHT < 200)
               SCREENHEIGHT = 200;
            if (log_cb)
               log_cb(RETRO_LOG_WARN, "Resolution \"%s\" is above the %dx%d maximum, using %ux%u.\n",
                     var.value, MAX_SCREENWIDTH, MAX_SCREENHEIGHT, SCREENWIDTH, SCREENHEIGHT);
         }
         SCREENPITCH = (SCREENWIDTH * SURFACE_PIXEL_DEPTH);

         if (log_cb)
            log_cb(RETRO_LOG_DEBUG, "Got size: %u x %u.\n", SCREENWIDTH, SCREENHEIGHT);
      }
      else
      {
         SCREENWIDTH  = 320;
         SCREENHEIGHT = 200;
	 SCREENPITCH  = (SCREENWIDTH * SURFACE_PIXEL_DEPTH);
      }

      /* The parsed width is the 4:3 reference for this height; the
       * aspect-ratio selector widens SCREENWIDTH relative to it.
       * render_aspect isn't known until the config is loaded, so the
       * initial widen happens later in retro_load_game. */
      base_width_43 = SCREENWIDTH;
   }

   var.key = "prboom-mouse_on";
   var.value = NULL;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "enabled"))
         mouse_on = true;
      else
         mouse_on = false;
   }

   var.key = "prboom-wall_decals";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      wall_decals_enabled = !strcmp(var.value, "enabled") ? 1 : 0;

   var.key = "prboom-dynlight_wall_falloff";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      dynlight_wall_falloff = !strcmp(var.value, "enabled") ? 1 : 0;

   var.key = "prboom-find_recursive_on";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      if (!strcmp(var.value, "enabled"))
         find_recursive_on = true;
      else
         find_recursive_on = false;
   }

   var.key = "prboom-rumble";
   var.value = NULL;
   rumble_enabled = false;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      if (!strcmp(var.value, "enabled"))
         rumble_enabled = true;

   if (!rumble_enabled)
   {
      retro_set_rumble_damage(0, 0.0f);
      retro_set_rumble_touch(0, 0.0f);
   }

   var.key = "prboom-analog_deadzone";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      analog_deadzone = (int)(atoi(var.value) * 0.01f * ANALOG_RANGE);

#if defined(MEMORY_LOW)
   var.key = "prboom-purge_limit";
   var.value = NULL;
   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
   {
      int purge_limit = atoi(var.value) * 1024 * 1024;
      Z_SetPurgeLimit(purge_limit);
   }
#endif

   /* Resolve and apply the audio output rate.  At startup this primes
    * snd_samplerate_output before I_InitSound/I_InitMusic.  When toggled
    * in-game, I_SetSoundRate retunes the live SFX pipeline and re-inits the
    * synth backends at the new rate; S_RestartMusic then re-registers the
    * current track so each backend rebuilds its per-song, rate-derived state
    * (tempo/clock scaling, resampler steps) correctly.  R_InitInterpolation
    * notices timing.sample_rate changed and pushes SET_SYSTEM_AV_INFO so the
    * frontend resampler retargets the new rate. */
   {
      int prev_rate = audio_sample_rate;
      update_audio_samplerate();
      if (!startup && audio_sample_rate != prev_rate)
      {
         S_RestartMusic();
         R_InitInterpolation();
      }
   }
}

void I_SafeExit(int rc);

/* Paper white is a frontend setting, not a core option, so no variable-update
 * notification arrives when the user moves it.  Poll it instead -- the env
 * call is cheap and once a second is far finer than anyone can drag a slider
 * -- and rebuild the colour tables when it actually changes.  Without this an
 * HDR session keeps encoding to whatever the value was at load, so the whole
 * image sits at the wrong brightness until the core is reloaded. */
#ifdef HAVE_HW_RENDER
#define I_HW_HDR hw_hdr
#else
#define I_HW_HDR 0
#endif
static void I_PollHDRPaperWhite(void)
{
   static unsigned counter = 0;
   struct retro_hdr_metadata hdr;
   int      dirty = 0;

   if (!VID_HDR && !I_HW_HDR)
      return;
   if (++counter < 35)          /* ~1s at 35Hz */
      return;
   counter = 0;

   if (!I_QueryHDRMetadata(&hdr))
      return;

   if (hdr.paper_white_nits > 0.0f
         && hdr.paper_white_nits != vid_paper_white_nits)
   {
      if (log_cb)
         log_cb(RETRO_LOG_INFO,
                "HDR paper white changed: %.0f -> %.0f nits; rebuilding "
                "colour tables.\n", vid_paper_white_nits,
                hdr.paper_white_nits);
      vid_paper_white_nits = hdr.paper_white_nits;
      dirty = 1;
   }

   if (hdr.max_nits > 0.0f && hdr.max_nits != vid_max_nits)
   {
      if (log_cb)
         log_cb(RETRO_LOG_INFO,
                "HDR peak changed: %.0f -> %.0f nits; rebuilding colour "
                "tables.\n", vid_max_nits, hdr.max_nits);
      vid_max_nits = hdr.max_nits;
      dirty = 1;
   }

   if ((int)hdr.expand_gamut != vid_expand_gamut)
   {
      if (log_cb)
         log_cb(RETRO_LOG_INFO,
                "HDR colour boost changed: %d -> %u; rebuilding colour "
                "tables.\n", vid_expand_gamut, hdr.expand_gamut);
      vid_expand_gamut = (int)hdr.expand_gamut;
      dirty = 1;
   }

   /* a hardware renderer reads them each frame */
   if (!dirty || !VID_HDR)
      return;

   VID_BuildHDRTables();
   /* Re-derives the palette at the new luminance; the freed/realloc'd table
    * moves V_PaletteTC, which invalidates the composed-LUT caches. */
   if (W_CheckNumForName("PLAYPAL") >= 0)
      V_UpdateTrueColorPalette();
}

void retro_run(void)
{
   bool updated = false;

   I_PollHDRPaperWhite();

#ifdef ACS_SELFTEST
  /* Fire once the world is actually in play, so a real player actor exists for
   * the conversation trigger to act on (players[0].mo is NULL before that). */
  { static int acs_st_done = 0;
    extern int ZACS_ConversationSelfTest(void);
    if (!acs_st_done && gamestate == GS_LEVEL && players[0].mo)
    { acs_st_done = 1; ZACS_ConversationSelfTest(); }
  }
#endif

   in_retro_run = true;

   if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated)
      update_variables(false);

   /* Apply a deferred aspect-ratio change here, before any rendering
    * this frame, so the framebuffer rebuild never races an in-flight
    * render or the menu draw that requested it. */
   if (aspect_change_pending)
      I_ApplyAspectRatio();

   /* Check for pending cheats */
   if (cheats_pending && (gamestate == GS_LEVEL) && !demoplayback)
   {
      unsigned i, j;
      for (i = 0; i < RBUF_LEN(cheats_pending_list); i++)
      {
         const char *cheat_code = cheats_pending_list[i];
         if (cheat_code)
         {
            for (j = 0; cheat_code[j] != '\0'; j++)
               M_FindCheats(cheat_code[j]);

            free(cheats_pending_list[i]);
            cheats_pending_list[i] = NULL;
         }
      }
      RBUF_FREE(cheats_pending_list);
      cheats_pending = false;
   }

   if (quit_pressed)
   {
      environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
      I_SafeExit(1);
      return;
   }
   D_DoomLoop();
   I_UpdateSound();

   if (rumble_damage_counter > -1)
   {
      rumble_damage_counter--;

      if (rumble_damage_counter == 0)
         retro_set_rumble_damage(0, 0.0f);
   }

   if (rumble_touch_counter > -1)
   {
      rumble_touch_counter--;

      if (rumble_touch_counter == 0)
         retro_set_rumble_touch(0, 0.0f);
   }

   /* the scale option does nothing while the frontend's upscaler sets
    * the size: it is hidden for as long */
   {
      static int scale_hidden = -1;
      int hide = HW_Upscaling();
      if (hide != scale_hidden)
      {
         struct retro_core_option_display display;
         display.key     = "prboom-hw_scale";
         display.visible = !hide;
         environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &display);
         scale_hidden = hide;
      }
   }

   in_retro_run = false;
}

static void extract_basename(char *buf, const char *path, size_t size)
{
   const char *base = strrchr(path, '/');
   if (!base)
      base = strrchr(path, '\\');
   if (!base)
      base = path;

   if (*base == '\\' || *base == '/')
      base++;

   strncpy(buf, base, size - 1);
   buf[size - 1] = '\0';
}

static void extract_directory(char *buf, const char *path, size_t size)
{
   char *base;
   strncpy(buf, path, size - 1);
   buf[size - 1] = '\0';

   base = strrchr(buf, '/');
   if (!base)
      base = strrchr(buf, '\\');

   if (base)
      *base = '\0';
   else
   {
      buf[0] = '.';
      buf[1] = '\0';
   }
}

static char* remove_extension(char *buf, const char *path, size_t size)
{
  char *base;
  strlcpy(buf, path, size);

  base = strrchr(buf, '.');

  /* An extensionless name keeps buf intact and reports an empty
   * extension, so the caller's comparisons fall through to
   * header probing. */
  if (!base)
     return buf + strlen(buf);

  *base = '\0';
  return base + 1;
}

/* Reads the wad header, and reports the file's size through *size so the
 * caller can hold the header's claims against it.  I_Error only reports,
 * so a short read has to leave a zeroed header behind rather than the
 * stack it started on: the caller's "identification[0] == 0" test reads
 * uninitialised bytes otherwise, and passes on most of them. */
static wadinfo_t get_wadinfo(const char *path, int64_t *size)
{
   wadinfo_t header;
   RFILE* fp = filestream_open(path,
		   RETRO_VFS_FILE_ACCESS_READ,
		   RETRO_VFS_FILE_ACCESS_HINT_NONE);

   memset(&header, 0, sizeof(header));
   if (size)
      *size = 0;

   if (fp)
   {
      if (size)
         *size = filestream_get_size(fp);
      if(rfread(&header, sizeof(header), 1, fp) != 1)
      {
         I_Error("get_wadinfo: error reading file header");
         memset(&header, 0, sizeof(header));
      }
      filestream_close(fp);
   }
   return header;
}

/* Does the lump directory the header describes lie inside the file?
 * Rejecting a malformed one at load time matters because W_AddFile runs
 * after the wad has been paired with an IWAD: left to it, the broken
 * file contributes no lumps, the paired IWAD supplies everything, and
 * the core reports success for content it never read. */
static bool wad_directory_fits(const wadinfo_t *header, int64_t size)
{
   int numlumps    = LONG(header->numlumps);
   int infotableofs = LONG(header->infotableofs);

   if (numlumps < 0 || infotableofs < (int)sizeof(*header))
      return false;
   return (int64_t)infotableofs
        + (int64_t)numlumps * (int64_t)sizeof(filelump_t) <= size;
}

/* The wad's directory, in one read; or NULL. */
static filelump_t *read_directory(const char *path, const wadinfo_t *header,
                                  int *count)
{
   int     numlumps     = LONG(header->numlumps);
   int     infotableofs = LONG(header->infotableofs);
   int     length       = 0;
   int64_t size;
   RFILE  *fp           = NULL;
   filelump_t *lumps;
   /* out of an archive: in memory, its directory gone through already */
   const unsigned char *image = W_DiscWad(path, &length);

   *count = 0;
   if (numlumps <= 0 || infotableofs <= 0)
      return NULL;
   if (!image && !(fp = filestream_open(path,
         RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return NULL;
   /* one that is cut short is read as far as it goes */
   size = (image ? (int64_t)length : filestream_get_size(fp)) - infotableofs;
   if (size / (int64_t)sizeof(*lumps) < numlumps)
      numlumps = size > 0 ? (int)(size / (int64_t)sizeof(*lumps)) : 0;
   size  = (int64_t)numlumps * (int64_t)sizeof(*lumps);
   lumps = numlumps ? (filelump_t *)malloc((size_t)size) : NULL;
   if (lumps && image)
      memcpy(lumps, image + infotableofs, (size_t)size);
   else if (lumps && (filestream_seek(fp, infotableofs, SEEK_SET) != 0
         || filestream_read(fp, lumps, size) != size))
   {
      free(lumps);
      lumps = NULL;
   }
   if (fp)
      filestream_close(fp);
   if (lumps)
      *count = numlumps;
   return lumps;
}

/* True if the WAD at `path` contains a PLAYPAL lump.  PLAYPAL is the
 * master palette every playable Doom WAD needs; its presence in a
 * PWAD-headered file is a strong signal that the file is intended as
 * a standalone game.  chex.wad is the motivating case: it ships with
 * PWAD magic but contains its own complete lump set (palette,
 * colormap, textures, sprites, sounds, maps).  Without this
 * detection the libretro path routes chex.wad as -file, then
 * IdentifyVersion runs and errors out with "IWAD not found" because
 * no doom.wad is present alongside.  Reads only the lump directory
 * header, not lump data. */
static bool wad_contains_playpal(const char *path, const wadinfo_t *header)
{
   bool found = false;
   int i, count;
   filelump_t *lumps = read_directory(path, header, &count);

   for (i = 0; i < count && !found; i++)
      /* PLAYPAL is exactly 7 chars; byte 7 of the 8-byte name slot
       * is either NUL or a trailing space-pad depending on the
       * authoring tool, so don't require either. */
      found = !strncmp(lumps[i].name, "PLAYPAL", 7);
   free(lumps);
   return found;
}

/* PWAD "map kind": which IWAD generation the PWAD's maps target.
 * The libretro front-end hands us a single file via retro_load_game.
 * For a genuine add-on PWAD we emit -file <path> and let the engine's
 * FindIWADFile pick an IWAD by iterating standard_iwads[] in d_main.c.
 * That list probes doom2.wad / doom2f.wad / plutonia.wad / tnt.wad /
 * freedoom2.wad BEFORE doom.wad / doomu.wad / freedoom1.wad / ..., so
 * a directory with both DOOM 1 and DOOM 2 IWADs side-by-side always
 * picks the commercial one.  When the user picks an episode-5 add-on
 * like SIGIL.WAD with a doom2.wad next to it, the engine boots in
 * commercial mode (MAP01 plays at game start, SIGIL's E5Mx maps are
 * unreachable, and SIGIL's missing textures cause render glitches /
 * crashes once any unmapped texture is referenced).
 *
 * Peek at the PWAD's lump directory: ExMy markers (E1..E5 maps) mean
 * "DOOM 1 add-on", MAPxx markers mean "DOOM 2 add-on".  When both
 * are present (rare, but some compatibility shims do it), prefer the
 * DOOM 2 reading; the commercial map set is the more permissive
 * gamemode and standalone E maps in a Doom 2 mod usually exist for
 * UMAPINFO override purposes rather than as the primary content. */
typedef enum
{
   PWAD_MAP_NONE,        /* no map markers (graphics / sound / DEH-only PWAD) */
   PWAD_MAP_DOOM1,       /* ExMy markers found */
   PWAD_MAP_DOOM2,       /* MAPxx markers found */
   PWAD_MAP_HERETIC      /* ExMy markers + a Heretic signature (see below) */
} pwad_map_kind_t;

static pwad_map_kind_t scan_pwad_map_kind(const char *path,
                                          const wadinfo_t *header)
{
   int i, count;
   bool saw_exmy    = false;
   bool saw_mapxx   = false;
   bool saw_heretic = false;
   filelump_t *lumps = read_directory(path, header, &count);

   for (i = 0; i < count; i++)
   {
      const char *n = lumps[i].name;
      /* "ExMy": e.g. E1M1..E4M9 plus the SIGIL E5Mx extension.  The
       * 8-byte lump name slot is NUL- or space-padded after the
       * 4 significant characters. */
      if ((n[0] == 'E' || n[0] == 'e') &&
          n[1] >= '1' && n[1] <= '9' &&
          (n[2] == 'M' || n[2] == 'm') &&
          n[3] >= '0' && n[3] <= '9' &&
          (n[4] == '\0' || n[4] == ' '))
         saw_exmy = true;
      /* "MAPxx": MAP01..MAP99 (and a few mods exceeding that). */
      else if ((n[0] == 'M' || n[0] == 'm') &&
               (n[1] == 'A' || n[1] == 'a') &&
               (n[2] == 'P' || n[2] == 'p') &&
               n[3] >= '0' && n[3] <= '9' &&
               n[4] >= '0' && n[4] <= '9' &&
               (n[5] == '\0' || n[5] == ' '))
         saw_mapxx = true;
      /* Raven-engine content signatures.  DOOM stores per-level music as
       * "D_ExMy"; Heretic names it "MUS_ExMy" (MUS_E1M1, ...).  "M_HTIC"
       * is Heretic's menu title graphic.  Either lump reliably marks a
       * Heretic-targeted PWAD, even a pure map-replacement pack that
       * carries no PLAYPAL.  Episode number is deliberately NOT used as a
       * signal: DOOM's SIGIL (E5) and SIGIL II (E6) live in the ExMy
       * namespace too, so keying off E5/E6 would mis-route them. */
      if (n[0] == 'M' && n[1] == 'U' && n[2] == 'S' && n[3] == '_' &&
          (n[4] == 'E' || n[4] == 'e'))
         saw_heretic = true;
      else if (!strncmp(n, "M_HTIC", 6) && (n[6] == '\0' || n[6] == ' '))
         saw_heretic = true;
   }
   free(lumps);
   /* Heretic maps live in the ExMy namespace, so require an ExMy marker
    * before honouring the Heretic signature -- a stray MUS_ lump in an
    * otherwise MAPxx (Hexen/DOOM 2) PWAD must not be mis-routed here. */
   if (saw_exmy && saw_heretic)
      return PWAD_MAP_HERETIC;
   if (saw_mapxx)
      return PWAD_MAP_DOOM2;
   if (saw_exmy)
      return PWAD_MAP_DOOM1;
   return PWAD_MAP_NONE;
}

/* One of these IWADs on a disc image beside the content, or in an archive
 * that is called as the IWAD is (there may be any number of others). */
static char *find_iwad_on_disc(const char *const *list, int count)
{
   struct RDIR *dh = retro_opendir(g_wad_dir);
   char *hit = NULL;

   while (dh && !hit && retro_readdir(dh))
   {
      const char *name = retro_dirent_get_name(dh);
      const char *ext  = name ? strrchr(name, '.') : NULL;
      const char *game;
      char *path;
      int i = 0;

      if (!ext)
         continue;
      if (!strcasecmp(ext, ".zip") || !strcasecmp(ext, ".rar")
            || !strcasecmp(ext, ".7z"))
      {
         while (i < count && (strlen(list[i]) - 4 != (size_t)(ext - name)
                  || strncasecmp(list[i], name, (size_t)(ext - name) + 1)))
            i++;
      }
      else if (strcasecmp(ext, ".iso") && strcasecmp(ext, ".cue")
            && strcasecmp(ext, ".ccd"))
         i = count;
      if (i == count || !(path = malloc(strlen(g_wad_dir) + strlen(name) + 2)))
         continue;
      sprintf(path, "%s%c%s", g_wad_dir, DIR_SLASH, name);
      if ((game = W_OpenDisc(path, list, count)))
         hit = strdup(game);
      free(path);
   }
   if (dh)
      retro_closedir(dh);
   return hit;
}

/* Probe the wad-dir / system-dir / system-dir/prboom hierarchy for an
 * IWAD that matches the requested map kind.  Returns a heap-allocated
 * absolute path on first hit, NULL otherwise.  Uses the case-
 * insensitive helper so a DOOM.WAD on a Linux ext4 matches the
 * lowercase candidate name.
 *
 * Candidate order within each kind mirrors d_main.c's standard_iwads[]
 * preference: official releases before freedoom fallbacks, common
 * names before rare ones. */
static char *find_iwad_for_kind(pwad_map_kind_t kind)
{
   static const char *const doom1_candidates[] = {
      "doom.wad", "doomu.wad", "freedoom1.wad", "freedoom.wad", "doom1.wad"
   };
   static const char *const doom2_candidates[] = {
      "doom2.wad", "doom2f.wad", "plutonia.wad", "tnt.wad", "freedoom2.wad"
   };
   /* Heretic IWAD filenames: the full "Shadow of the Serpent Riders"
    * / registered release is heretic.wad; the E1-only shareware IWAD
    * ships as heretic1.wad.  blasphem.wad is the Freedoom-style free
    * Heretic-compatible IWAD. */
   static const char *const heretic_candidates[] = {
      "heretic.wad", "heretic1.wad", "blasphem.wad"
   };
   const char *const *list;
   size_t list_n;
   size_t i;
   char *system_dir = NULL;
   char *prboom_subdir = NULL;
   char *hit;

   if (kind == PWAD_MAP_DOOM1)
   {
      list   = doom1_candidates;
      list_n = sizeof(doom1_candidates)/sizeof(doom1_candidates[0]);
   }
   else if (kind == PWAD_MAP_DOOM2)
   {
      list   = doom2_candidates;
      list_n = sizeof(doom2_candidates)/sizeof(doom2_candidates[0]);
   }
   else if (kind == PWAD_MAP_HERETIC)
   {
      list   = heretic_candidates;
      list_n = sizeof(heretic_candidates)/sizeof(heretic_candidates[0]);
   }
   else
      return NULL;

   environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_dir);
   if (system_dir && *system_dir)
   {
      prboom_subdir = malloc(strlen(system_dir) + 8);
      if (prboom_subdir)
         sprintf(prboom_subdir, "%s%c%s", system_dir, DIR_SLASH, "prboom");
   }

   for (i = 0; i < list_n; i++)
   {
      /* wad dir first -- the user-visible "load location" */
      if ((hit = FindFileInDir(g_wad_dir, list[i], NULL)))
         goto done;
      /* system_dir/prboom -- the canonical libretro IWAD stash */
      if (prboom_subdir && (hit = FindFileInDir(prboom_subdir, list[i], NULL)))
         goto done;
      /* system_dir directly -- some users drop IWADs here */
      if (system_dir && *system_dir && (hit = FindFileInDir(system_dir, list[i], NULL)))
         goto done;
   }
   hit = find_iwad_on_disc(list, (int)list_n);
done:
   free(prboom_subdir);
   return hit;
}

/* Look for a ZDoom base-resource archive (gzdoom.pk3, then zdoom.pk3) in
 * the same places find_iwad_for_kind searches: next to the loaded content,
 * then system_dir/prboom, then system_dir.  ZDoom-targeted pk3s name stock
 * assets (decal graphics, sounds, the TEXTURES base, ...) that live in this
 * archive; pairing it in lets those resolve without the user wiring up an
 * autoload slot.  Returns a heap path (caller frees) or NULL if none found. */
static char *find_base_resource(void)
{
   static const char *const candidates[] = { "gzdoom.pk3", "zdoom.pk3" };
   size_t i;
   char *system_dir = NULL;
   char *prboom_subdir = NULL;
   char *hit;

   environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_dir);
   if (system_dir && *system_dir)
   {
      prboom_subdir = malloc(strlen(system_dir) + 8);
      if (prboom_subdir)
         sprintf(prboom_subdir, "%s%c%s", system_dir, DIR_SLASH, "prboom");
   }

   for (i = 0; i < sizeof(candidates)/sizeof(candidates[0]); i++)
   {
      if ((hit = FindFileInDir(g_wad_dir, candidates[i], NULL)))
         goto done;
      if (prboom_subdir &&
          (hit = FindFileInDir(prboom_subdir, candidates[i], NULL)))
         goto done;
      if (system_dir && *system_dir &&
          (hit = FindFileInDir(system_dir, candidates[i], NULL)))
         goto done;
   }
   hit = NULL;
done:
   free(prboom_subdir);
   return hit;
}


/* A RAR or a 7z, by its first bytes. */
static bool is_packed(const wadinfo_t *header)
{
   return !memcmp(header->identification, "Rar!", 4)
       || !memcmp(header->identification, "7z\xbc\xaf", 4);
}

/* Classification of a single playlist entry.  Used by the m3u
 * loader (issue #196) so each line of the playlist is routed to
 * the correct argv chunk (-iwad / -file / -deh).  Same rules the
 * single-file retro_load_game path uses, just factored out. */
typedef enum
{
   ENTRY_INVALID,
   ENTRY_IWAD,    /* primary IWAD: header == "IWAD", or "PWAD" + PLAYPAL */
   ENTRY_PWAD,    /* genuine add-on PWAD */
   ENTRY_PK3,     /* PK3/ZIP archive add-on */
   ENTRY_DEH      /* DeHackEd / BEX patch */
} entry_kind_t;

static entry_kind_t classify_entry(const char *path)
{
   const char *ext;
   wadinfo_t header;

   ext = strrchr(path, '.');
   if (ext)
   {
      ext++;
      if (!strcasecmp(ext, "deh") || !strcasecmp(ext, "bex"))
         return ENTRY_DEH;
   }
   header = get_wadinfo(path, NULL);
   if (header.identification[0] == 0)
      return ENTRY_INVALID;
   if (header.identification[0] == 'P' && header.identification[1] == 'K' &&
       header.identification[2] == 0x03 && header.identification[3] == 0x04)
      return ENTRY_PK3;   /* PK3/ZIP add-on archive */
   if (!strncmp(header.identification, "IWAD", 4))
      return ENTRY_IWAD;
   if (!strncmp(header.identification, "PWAD", 4))
   {
      if (wad_contains_playpal(path, &header))
         return ENTRY_IWAD;
      return ENTRY_PWAD;
   }
   return ENTRY_INVALID;
}

/* Parse an m3u playlist of WAD / DEH / BEX entries.  One path per
 * line; blank lines and lines beginning with '#' are skipped.  Each
 * entry is resolved relative to the playlist's own directory unless
 * the line is an absolute path (leading '/' on POSIX, or 'X:' drive
 * prefix on Windows).
 *
 * On return, `paths[]` holds strdup'd resolved paths the caller
 * must free, `kinds[]` the corresponding classification, and the
 * function value is the number of entries kept (>= 0) or -1 if the
 * playlist could not be opened.  Unloadable / unrecognised lines
 * are logged and skipped, not failed.
 *
 * Motivating use case (issue #196): users want to stack mods like
 *   SCYTHE.WAD
 *   D4V.WAD
 *   D4V.deh
 * and have them load in the listed order.  The single-WAD libretro
 * entry point has no way to express this; an m3u playlist is the
 * standard libretro mechanism for multi-file content and keeps the
 * load order explicit and editable. */
static int parse_m3u_playlist(const char *m3u_path,
                              char **paths, entry_kind_t *kinds,
                              int max_entries)
{
   char m3u_dir[PATH_MAX + 1];
   char line[PATH_MAX + 16];
   /* `m3u_dir` (up to PATH_MAX) + separator + `line` text (up to
    * PATH_MAX + 15) gives a worst-case concatenation around
    * 2 * PATH_MAX.  Size with that headroom so the compiler can
    * see the snprintf below is non-truncating. */
   char resolved[2 * (PATH_MAX + 1) + 32];
   int n = 0;
   RFILE *fp;

   extract_directory(m3u_dir, m3u_path, sizeof(m3u_dir));
   fp = filestream_open(m3u_path,
         RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!fp)
      return -1;

   while (rfgets(line, sizeof(line), fp) && n < max_entries)
   {
      char *p = line;
      size_t L;
      entry_kind_t k;

      /* Trim leading whitespace. */
      while (*p == ' ' || *p == '\t') p++;
      /* Trim trailing whitespace and line terminators. */
      L = strlen(p);
      while (L > 0 &&
             (p[L-1] == '\n' || p[L-1] == '\r' ||
              p[L-1] == ' '  || p[L-1] == '\t'))
         p[--L] = 0;
      if (L == 0 || *p == '#') continue;  /* blank or comment */

      /* Resolve relative to m3u dir.  Absolute paths pass through. */
      if (p[0] == '/' || p[0] == '\\' ||
          (p[0] && p[1] == ':'))  /* POSIX abs or DOS-style drive */
         snprintf(resolved, sizeof(resolved), "%s", p);
      else
         snprintf(resolved, sizeof(resolved), "%s%c%s",
                  m3u_dir, DIR_SLASH, p);

      /* Canonicalise letter case for the final component.  Many real
       * IWAD distributions ship DOOM.WAD / DOOM2.WAD uppercase, but
       * a user's m3u line might say `doom2.wad` -- on case-sensitive
       * filesystems filestream_open won't find the uppercase file
       * from the lowercase path.  See issues #186 / #188. */
      {
         char *fixed = canonicalize_path_casefold(resolved);
         if (fixed)
         {
            strncpy(resolved, fixed, sizeof(resolved) - 1);
            resolved[sizeof(resolved) - 1] = '\0';
            free(fixed);
         }
      }

      /* a disc or an archive with a game in it is that game's IWAD, and one
       * of a mod's wad that wad */
      {
         wadinfo_t   header = get_wadinfo(resolved, NULL);
         const char *wad    = NULL;
         k = ENTRY_IWAD;
         if (   strncmp(header.identification, "IWAD", 4)
             && strncmp(header.identification, "PWAD", 4))
            wad = W_OpenDisc(resolved, NULL, 0);
         if (!wad)
         {
            if (is_packed(&header))
               wad = W_OpenPackedMod(resolved);
            k = ENTRY_PWAD;
         }
         if (wad)
         {
            paths[n] = strdup(wad);
            kinds[n] = k;
            n++;
            continue;
         }
      }
      k = classify_entry(resolved);
      if (k == ENTRY_INVALID)
      {
         if (log_cb)
            log_cb(RETRO_LOG_WARN,
                   "m3u: skipping unrecognised / unreadable entry '%s'\n",
                   resolved);
         continue;
      }
      paths[n] = strdup(resolved);
      kinds[n] = k;
      n++;
   }
   filestream_close(fp);
   return n;
}

static void state_measure(void);

bool retro_load_game(const struct retro_game_info *info)
{
   int argc = 0;
   char **argv = load_argv;

   dir_lists_free();

   /* Free any leftover heap pointers from a previous session.
    * Belt-and-braces: retro_unload_game also frees, but if a
    * frontend re-calls retro_load_game without an intervening
    * unload (unusual but legal), we'd otherwise leak. */
   free_load_argv();

   if (environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble))
   {
      if (log_cb)
         log_cb(RETRO_LOG_INFO, "Rumble environment supported.\n");
   }
   else if (log_cb)
      log_cb(RETRO_LOG_INFO, "Rumble environment not supported.\n");

   /* Settle the pixel format first: update_variables() derives SCREENPITCH
    * from SURFACE_PIXEL_DEPTH, and everything allocated below is sized by
    * it. */
   hw_negotiate();
   I_NegotiatePixelFormat();

   update_variables(true);

   argv[argc++] = strdup("prboom");

   /* Compatibility level: if the user picked a specific complevel in the
    * core options, pass it as -complevel so it overrides the config and the
    * engine's automatic choice.  "-1" means "Default (Auto)" -> don't force.
    * This is how MBF21 WADs (complevel 21) get the MBF21 feature gate. */
   {
      struct retro_variable cvar;
      cvar.key = "prboom-complevel";
      cvar.value = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &cvar) && cvar.value &&
          strcmp(cvar.value, "-1") != 0)
      {
         argv[argc++] = strdup("-complevel");
         argv[argc++] = strdup(cvar.value);
      }
   }

   if (info && info->path)
   {
      wadinfo_t header;
      int64_t wad_size = 0;
      char *deh, *extension, *baseconfig;

      char name_without_ext[1023];
      bool use_external_savedir = false;
      const char *base_save_dir = NULL;

      extract_directory(g_wad_dir, info->path, sizeof(g_wad_dir));
      extract_basename(g_basename, info->path, sizeof(g_basename));
      extension = remove_extension(name_without_ext, g_basename, sizeof(name_without_ext));

#ifdef PSX
       if(strcmp(extension,"lmp") == 0)
#else
      if(strcasecmp(extension,"lmp") == 0)
#endif
      {
        // Play as a demo file lump
        argv[argc++] = strdup("-playdemo");
        argv[argc++] = strdup(info->path);
      }
      else if (strcasecmp(extension, "m3u") == 0)
      {
         /* M3U playlist: the user listed WAD / DEH / BEX files in
          * load order.  Parse them, find the IWAD, and stage the
          * rest as -file / -deh (issue #196).  The g_wad_dir was
          * already set to the m3u's directory so I_FindFile picks
          * up sibling lumps / configs from the same folder. */
         enum { M3U_MAX_ENTRIES = 32 };
         char *paths[M3U_MAX_ENTRIES];
         entry_kind_t kinds[M3U_MAX_ENTRIES];
         int n = parse_m3u_playlist(info->path, paths, kinds, M3U_MAX_ENTRIES);
         int j, iwad_idx = -1, file_emitted = 0, deh_emitted = 0;
         if (n < 0)
         {
            I_Error("retro_load_game: couldn't open m3u playlist '%s'",
                    info->path);
            goto failed;
         }
         for (j = 0; j < n; j++)
            if (kinds[j] == ENTRY_IWAD) { iwad_idx = j; break; }
         if (iwad_idx < 0)
         {
            for (j = 0; j < n; j++) free(paths[j]);
            I_Error("retro_load_game: m3u '%s' has no IWAD entry",
                    info->path);
            goto failed;
         }
         /* -iwad goes first.  Pass the full resolved path so the
          * engine doesn't fall through to standard_iwads[]; the
          * basename alone would be ambiguous when the playlist
          * points at a custom location. */
         argv[argc++] = strdup("-iwad");
         argv[argc++] = strdup(paths[iwad_idx]);
         /* Then -file with every PWAD, PK3/ZIP archive (and any extra
          * IWAD-shape entries beyond the first) in playlist order.  Before
          * the first archive, a ZDoom base resource (gzdoom.pk3/zdoom.pk3),
          * if findable, loads first so stock ZDoom assets resolve -- the
          * same ordering the single-content pk3 path uses. */
         {
            int base_emitted = 0;
            for (j = 0; j < n; j++)
            {
               if (j == iwad_idx) continue;
               if (kinds[j] == ENTRY_PWAD || kinds[j] == ENTRY_IWAD ||
                   kinds[j] == ENTRY_PK3)
               {
                  if (!file_emitted)
                  {
                     argv[argc++] = strdup("-file");
                     file_emitted = 1;
                  }
                  if (kinds[j] == ENTRY_PK3 && !base_emitted)
                  {
                     char *base = find_base_resource();
                     if (base)
                        argv[argc++] = base;  /* heap from FindFileInDir */
                     base_emitted = 1;
                  }
                  argv[argc++] = strdup(paths[j]);
               }
            }
         }
         /* Then -deh with every DEH/BEX patch.  D_DoomMainSetup's
          * dehs[] collector picks them up after wad loading. */
         for (j = 0; j < n; j++)
         {
            if (kinds[j] == ENTRY_DEH)
            {
               if (!deh_emitted)
               {
                  argv[argc++] = strdup("-deh");
                  deh_emitted = 1;
               }
               argv[argc++] = strdup(paths[j]);
            }
         }
         /* baseconfig lookup still runs against the m3u dir, mirroring
          * the single-WAD path: a per-playlist <name>.prboom.cfg
          * takes priority, otherwise a generic prboom.cfg. */
         if((baseconfig = FindFileInDir(g_wad_dir, name_without_ext, ".prboom.cfg"))
               || (baseconfig = I_FindFile("prboom.cfg", NULL)))
         {
            argv[argc++] = strdup("-baseconfig");
            argv[argc++] = baseconfig;
         }
         for (j = 0; j < n; j++) free(paths[j]);
      }
      else
      {
         const char *game    = NULL;
         const char *content = info->path;
         const char *wad     = g_basename;   /* as the IWAD is looked for */

         /* a wad by its first bytes is neither a disc nor an archive */
         header = get_wadinfo(info->path, &wad_size);
         if (   strncmp(header.identification, "IWAD", 4)
             && strncmp(header.identification, "PWAD", 4))
         {
            game = W_OpenDisc(info->path, NULL, 0);
            if (!game && W_IsDisc(info->path))
            {
               I_Error("retro_load_game: there is no IWAD on the disc '%s'",
                       info->path);
               goto failed;
            }
         }
         if (game)
         {
            memset(&header, 0, sizeof(header));
            memcpy(header.identification, "DISC", 4);
         }
         if (is_packed(&header))
         {
            /* A RAR or 7z without a game: a mod, for the game it is of */
            const char *mod = W_OpenPackedMod(info->path);
            int length      = 0;
            if (!mod)
            {
               I_Error("retro_load_game: there is no wad that can be read in '%s'",
                       info->path);
               goto failed;
            }
            memcpy(&header, W_DiscWad(mod, &length), sizeof(header));
            wad_size = length;
            content  = wad = mod;
         }
         // header.identification is static array, always non-NULL, but it might be empty if it couldn't be read
         if(header.identification[0] == 0)
         {
            I_Error("retro_load_game: couldn't read WAD header from '%s'", info->path);
            goto failed;
         }
         if((!strncmp(header.identification, "IWAD", 4)
          || !strncmp(header.identification, "PWAD", 4))
          && !wad_directory_fits(&header, wad_size))
         {
            I_Error("retro_load_game: '%s' claims %d lumps at offset %d, "
                    "which its %lld bytes cannot hold", info->path,
                    LONG(header.numlumps), LONG(header.infotableofs),
                    (long long)wad_size);
            goto failed;
         }
         if (game)
         {
            /* A CD image, or a ZIP of the game's directory: the IWAD in it.
             * The wads beside it there are the port's own as often as not
             * (FastDoom's video modes), so they are left; a playlist adds
             * what is wanted. */
            argv[argc++] = strdup("-iwad");
            argv[argc++] = strdup(game);
         }
         else if(!strncmp(header.identification, "IWAD", 4))
         {
            argv[argc++] = strdup("-iwad");
            argv[argc++] = strdup(wad);
         }
         else if(!strncmp(header.identification, "PWAD", 4))
         {
            /* Decide whether this PWAD is a genuine add-on (needs an
             * external IWAD) or a standalone game shipped with PWAD magic
             * but a complete lump set (chex.wad is the canonical example).
             *
             * A PLAYPAL lump alone is NOT sufficient to call something a
             * standalone IWAD: many add-on PWADs (notably DSDHacked total
             * conversions like Dwelling / vesper) bundle a custom PLAYPAL
             * while still depending on a real IWAD for the status bar,
             * textures, flats and sprites.  If we mis-route those to
             * -iwad, the engine never loads doom2.wad and dies later on a
             * missing IWAD lump (STKEYS*, STF*, MFLR8_4, ...).
             *
             * So: if the PWAD carries map markers AND we can actually find
             * an IWAD of the matching generation nearby, treat it as an
             * add-on and steer it onto that IWAD -- this takes priority
             * over the PLAYPAL heuristic.  Only when no suitable IWAD can
             * be found do we fall back to treating a PLAYPAL-bearing PWAD
             * as a standalone IWAD (preserving the chex.wad-with-no-doom
             * case). */
            pwad_map_kind_t kind = scan_pwad_map_kind(content, &header);
            char *iwad_match = (kind != PWAD_MAP_NONE)
                               ? find_iwad_for_kind(kind) : NULL;

            if (log_cb)
               log_cb(RETRO_LOG_INFO,
                      "retro_load_game: PWAD '%s' map kind=%s, "
                      "matching IWAD=%s\n", g_basename,
                      kind == PWAD_MAP_DOOM1   ? "ExMy(DOOM1)"   :
                      kind == PWAD_MAP_DOOM2   ? "MAPxx(DOOM2)"  :
                      kind == PWAD_MAP_HERETIC ? "ExMy(HERETIC)" : "none",
                      iwad_match ? iwad_match : "(none found)");

            /* If the matching-generation probe missed, try the other
             * generation too: a MAPxx probe can miss when only a Doom 1
             * IWAD is present and vice versa, and a kind==none scan (some
             * WADs hide their maps behind UMAPINFO or non-standard markers)
             * still needs a real IWAD if one exists.  Only fall back to the
             * PLAYPAL standalone-IWAD path when NO standard IWAD is findable
             * anywhere -- that is the genuine chex.wad case.
             *
             * A confirmed Heretic PWAD is excluded from this cross-probe:
             * its actors, sprites and textures come from heretic.wad, and
             * pairing it with a DOOM IWAD boots the wrong game and crashes
             * on the first missing Heretic lump.  If heretic.wad is not
             * present we fail cleanly with a Heretic-specific message
             * rather than silently mis-routing to DOOM. */
            if (!iwad_match && kind != PWAD_MAP_HERETIC)
            {
               iwad_match = find_iwad_for_kind(PWAD_MAP_DOOM2);
               if (!iwad_match)
                  iwad_match = find_iwad_for_kind(PWAD_MAP_DOOM1);
            }

            if (iwad_match)
            {
               /* Add-on PWAD with a real IWAD available: pair them. */
               if (log_cb)
                  log_cb(RETRO_LOG_INFO,
                         "retro_load_game: steering PWAD '%s' toward "
                         "IWAD '%s'\n", g_basename, iwad_match);
               argv[argc++] = strdup("-iwad");
               argv[argc++] = iwad_match;  /* already heap from FindFileInDir */
               argv[argc++] = strdup("-file");
               argv[argc++] = strdup(content);
            }
            else if (wad_contains_playpal(content, &header))
            {
               /* No standard IWAD found anywhere, but the PWAD carries its
                * own palette: a genuine standalone game shipped with PWAD
                * magic (chex.wad and friends).  CheckIWAD accepts PWAD
                * magic, so -iwad routing works. */
               if (log_cb)
                  log_cb(RETRO_LOG_INFO,
                         "retro_load_game: no external IWAD found for '%s'; "
                         "it has a PLAYPAL, treating it as a standalone "
                         "IWAD\n", g_basename);
               argv[argc++] = strdup("-iwad");
               argv[argc++] = strdup(wad);
            }
            else
            {
               /* No IWAD found and no own palette.  Let the engine's
                * FindIWADFile auto-detect try; warn for the Doom 1 case. */
               if (kind == PWAD_MAP_HERETIC && log_cb)
                  log_cb(RETRO_LOG_WARN,
                         "retro_load_game: PWAD '%s' is a Heretic add-on "
                         "(ExMy maps with a Heretic signature) but no "
                         "heretic.wad / heretic1.wad / blasphem.wad found "
                         "near the PWAD or in the system directory.  Place "
                         "the Heretic IWAD next to '%s' or use an m3u "
                         "playlist to name it explicitly.\n",
                         g_basename, g_basename);
               else if (kind == PWAD_MAP_DOOM1 && log_cb)
                  log_cb(RETRO_LOG_WARN,
                         "retro_load_game: PWAD '%s' has DOOM 1 (ExMy) "
                         "maps but no doom.wad / doomu.wad / freedoom1.wad / "
                         "freedoom.wad / doom1.wad found near the PWAD "
                         "or in the system directory.  Place a DOOM 1 "
                         "IWAD next to '%s' or use an m3u playlist to "
                         "name the IWAD explicitly.\n",
                         g_basename, g_basename);
               argv[argc++] = strdup("-file");
               argv[argc++] = strdup(content);
            }
         }
         else if(header.identification[0] == 'P' &&
                 header.identification[1] == 'K' &&
                 header.identification[2] == 0x03 &&
                 header.identification[3] == 0x04)
         {
            /* PK3/ZIP archive.  These are add-ons (no PLAYPAL routing
             * heuristic applies: standalone archives are ipk3 games this
             * core does not support yet), so pair them with whatever IWAD
             * is findable.  ZDoom-targeted archives overwhelmingly assume
             * doom2.wad, so prefer the DOOM2 generation. */
            char *iwad_match = NULL;
            /* A .zip of a wad and its text file says by its maps which */
            const char *mod  = W_OpenPackedMod(info->path);
            if (mod)
            {
               pwad_map_kind_t kind;
               memcpy(&header, W_DiscWad(mod, NULL), sizeof(header));
               kind = scan_pwad_map_kind(mod, &header);
               if (kind != PWAD_MAP_NONE)
                  iwad_match = find_iwad_for_kind(kind);
               W_CloseDisc(mod);
            }
            if (!iwad_match)
               iwad_match = find_iwad_for_kind(PWAD_MAP_DOOM2);
            if (!iwad_match)
               iwad_match = find_iwad_for_kind(PWAD_MAP_DOOM1);
            if (iwad_match)
            {
               if (log_cb)
                  log_cb(RETRO_LOG_INFO,
                         "retro_load_game: steering archive '%s' toward "
                         "IWAD '%s'\n", g_basename, iwad_match);
               argv[argc++] = strdup("-iwad");
               argv[argc++] = iwad_match;  /* heap from FindFileInDir */
               argv[argc++] = strdup("-file");
               /* A ZDoom base resource (gzdoom.pk3 / zdoom.pk3), if present
                * nearby, loads BEFORE the mod so its stock assets resolve;
                * the mod follows and overrides any it redefines (Doom load
                * order: later wins). */
               {
                  char *base = find_base_resource();
                  if (base)
                  {
                     if (log_cb)
                        log_cb(RETRO_LOG_INFO,
                               "retro_load_game: pairing base resource "
                               "'%s' with archive '%s'\n", base, g_basename);
                     argv[argc++] = base;  /* heap from FindFileInDir */
                  }
               }
               argv[argc++] = strdup(info->path);
            }
            else
            {
               if (log_cb)
                  log_cb(RETRO_LOG_WARN,
                         "retro_load_game: archive '%s' loaded with no "
                         "IWAD found nearby; the engine's auto-detect "
                         "will try, but a doom2.wad next to the archive "
                         "is the expected setup.\n", g_basename);
               argv[argc++] = strdup("-file");
               {
                  char *base = find_base_resource();
                  if (base)
                  {
                     if (log_cb)
                        log_cb(RETRO_LOG_INFO,
                               "retro_load_game: pairing base resource "
                               "'%s' with archive '%s'\n", base, g_basename);
                     argv[argc++] = base;  /* heap from FindFileInDir */
                  }
               }
               argv[argc++] = strdup(info->path);
            }
         }
         else
         {
            I_Error("retro_load_game: invalid WAD header '%.*s'", 4, header.identification);
            goto failed;
         }

         /* Check for DEH or BEX files */
         if((deh = FindFileInDir(g_wad_dir, name_without_ext, ".deh"))
               || (deh = FindFileInDir(g_wad_dir, name_without_ext, ".bex")))
         {
            /* strdup so every argv[] slot is uniformly heap-owned;
             * see retro_unload_game cleanup. */
            argv[argc++] = strdup("-deh");
            argv[argc++] = deh;  /* already heap from FindFileInDir */
         }

         if((baseconfig = FindFileInDir(g_wad_dir, name_without_ext, ".prboom.cfg"))
               || (baseconfig = I_FindFile("prboom.cfg", NULL)))
         {
            argv[argc++] = strdup("-baseconfig");
            argv[argc++] = baseconfig;  /* already heap */
         }
      }

      /* Get save directory */
      /* environ_cb takes void*, and handing it a const char** drops the
       * qualifier: MSVC reports that as C4090.  The cast is explicit so the
       * intent is visible and the warning does not fire. */
      if (environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, (void *)&base_save_dir) &&
          base_save_dir)
      {
         if (base_save_dir && strlen(base_save_dir) > 0)
         {
            // > Build save path
            snprintf(g_save_dir, sizeof(g_save_dir), "%s%c%s", base_save_dir, DIR_SLASH, name_without_ext);
            use_external_savedir = true;

            // > Create save directory, if required
            if (!path_is_directory(g_save_dir))
               use_external_savedir = path_mkdir(g_save_dir);
         }
      }

       // > Use WAD directory fallback...
       if (!use_external_savedir)
          strlcpy(g_save_dir, g_wad_dir, sizeof(g_save_dir));
   }

#if DEBUG
   argv[argc++] = strdup("-dehout");
   argv[argc++] = strdup("-");
#endif

   myargc = argc;
   myargv = (const char **) argv;

   /* cphipps - call to video specific startup code.
    * Allocate the framebuffer at this session's worst-case widescreen
    * size -- the widest the Aspect Ratio selector can reach for the
    * chosen internal resolution -- so the selector can widen
    * SCREENWIDTH at runtime without ever reallocating.  update_variables
    * (true) has already run, so base_width_43 and SCREENHEIGHT are
    * settled.  Sizing this at MAX_SCREENWIDTH*MAX_SCREENHEIGHT instead
    * would charge every session for a resolution it did not pick: 16MB
    * at 32bpp to hold a 320x200 frame that needs 273KB. */
   screen_buf = (unsigned char*)calloc(1, SURFACE_PIXEL_DEPTH * I_MaxAspectWidth() * SCREENHEIGHT);
   if (!screen_buf)
      goto failed;

   /* before the menus are built: they show Link Play only on a bus */
   I_LinkOpen(environ_cb);

   if (!D_DoomMainSetup())
      goto failed;
   D_LinkInit();

   /* Game type (Doom vs Heretic vs Hexen) is now known. The controller
    * info was registered with Doom device names in retro_set_environment
    * (before any game was loaded); for the Raven games, re-register with
    * game-appropriate names so the frontend's device list reflects the
    * Heretic / Hexen control schemes. */
   {
      extern dbool heretic, hexen;
      if (hexen)
      {
         static const struct retro_controller_description hexen_port[] = {
            { "Hexen Gamepad Modern", RETROPAD_MODERN },
            { "Hexen Gamepad Classic", RETROPAD_CLASSIC },
            { "Hexen RetroKeyboard/Mouse", RETRO_DEVICE_KEYBOARD },
            { 0 },
         };
         static const struct retro_controller_info hexen_ports[] = {
            { hexen_port, 3 },
            { NULL, 0 },
         };
         environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)hexen_ports);
         /* Refresh the active descriptors for the current device. */
         retro_set_controller_port_device(0, doom_devices[0]);
      }
      else if (heretic)
      {
         static const struct retro_controller_description heretic_port[] = {
            { "Heretic Gamepad Modern", RETROPAD_MODERN },
            { "Heretic Gamepad Classic", RETROPAD_CLASSIC },
            { "Heretic RetroKeyboard/Mouse", RETRO_DEVICE_KEYBOARD },
            { 0 },
         };
         static const struct retro_controller_info heretic_ports[] = {
            { heretic_port, 3 },
            { NULL, 0 },
         };
         environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)heretic_ports);
         /* Refresh the active descriptors for the current device. */
         retro_set_controller_port_device(0, doom_devices[0]);
      }
   }

   /* Config is now loaded, so render_aspect is valid.  Apply the
    * saved aspect ratio directly here: this runs before the main
    * loop starts, so there is no in-flight render to race -- widen
    * the buffer (no-op for 4:3) and rebuild the video mode before
    * the first frame is presented. */
   I_ApplyAspectRatio();

   cheats_enabled      = true;
   cheats_pending      = false;
   cheats_pending_list = NULL;

   /* Negotiate float audio output once, now that the game is loaded and
    * the audio path is up. If the frontend supports it we commit to float
    * for this game's lifetime; otherwise the int16 path is used unchanged.
    * (Contract: do this once per loaded game, never mix formats.) */
   use_float_output     = 0;
   audio_batch_cb_float = NULL;
   {
      struct retro_audio_sample_float_callback fcb;
      fcb.batch = NULL;
      if (environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT, &fcb)
            && fcb.batch)
      {
         audio_batch_cb_float = fcb.batch;
         use_float_output     = 1;
      }
   }

   state_measure();
   /* the directories a song is looked for in are read now, not in play */
   free(I_FindFile("music.mp3", NULL));
   return true;

failed:
   dir_lists_free();
   {
      struct retro_message msg;
      char msg_local[256];

      strlcpy(msg_local, "ROM loading failed...", sizeof(msg_local));
      msg.msg    = msg_local;
      msg.frames = 360;
      if (environ_cb)
         environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, (void*)&msg);
   }
   if (screen_buf)
   {
      free(screen_buf);
      screen_buf = NULL;
   }
   wipe_src_valid = 0;
   wipe_src_hold  = 0;
   /* Roll back any partial init D_DoomMainSetup did before
    * failing.  Critically: if IdentifyVersion ran (D_AddFile
    * appended an entry to wadfiles[]) but a later step failed,
    * the next retro_load_game would otherwise see the stale
    * wadfile entry, re-open it on top of the new IWAD, and
    * load both lump tables concatenated -- the same bug
    * W_ReleaseAllWads in D_DoomDeinit was added to prevent for
    * the success path.
    *
    * D_DoomDeinit's chain is null-safe in every step: P_Deinit's
    * Z_Free(NULL) is a no-op, the R_, V_, and S_ shutdowns guard
    * their pointers, M_SaveDefaults guards a NULL defaultfile,
    * and W_ReleaseAllWads handles wadfiles==NULL /
    * numwadfiles==0 gracefully.  Safe to call even if
    * D_DoomMainSetup failed before reaching M_LoadDefaults. */
   D_DoomDeinit();
   /* Release the strdup'd argv slots populated above before we
    * return false.  RetroArch does not call retro_unload_game
    * after retro_load_game returns false (nothing succeeded to
    * unload), so without this each failed load leaks ~6-12
    * strdups -- "prboom" plus -iwad/-file/-playdemo plus their
    * paths plus optional -deh/-baseconfig and their paths. */
   free_load_argv();
   myargc = 0;
   myargv = NULL;
   I_SafeExit(-1);
   return false;
}

/* A savegame pads its records by the address they are read at, so it
 * loads only from memory aligned as the buffer it was written in.  A
 * frontend that keeps several consoles' states in one block hands over
 * any address: such a state is loaded from this copy. */
static void  *state_aligned;
static size_t state_aligned_size;

/* room to sort the thinkers of a state in, kept for the next */
static thinker_t **state_order_scratch;
static size_t      state_order_cap;

static void I_ForgetInput(void);

void retro_unload_game(void)
{
   I_LinkClose();
   dir_lists_free();
   I_ForgetInput();
   free(state_aligned);
   state_aligned      = NULL;
   state_aligned_size = 0;
   G_FreeSaveBuffer();
   free(state_order_scratch);
   state_order_scratch = NULL;
   state_order_cap     = 0;
   HW_Shutdown();

   D_DoomDeinit();

   /* Drop the float-output negotiation; the frontend's batch pointer is
    * only valid until here, and the next game re-negotiates. */
   use_float_output     = 0;
   audio_batch_cb_float = NULL;

   cheats_enabled = false;
   cheats_pending = false;
   if (cheats_pending_list)
   {
      unsigned i;
      for (i = 0; i < RBUF_LEN(cheats_pending_list); i++)
      {
         if (cheats_pending_list[i])
            free(cheats_pending_list[i]);
         cheats_pending_list[i] = NULL;
      }
      RBUF_FREE(cheats_pending_list);
   }

   if (screen_buf)
      free(screen_buf);
   screen_buf = NULL;

   /* The latch describes screen_buf's contents, so it has to go down
    * with the buffer: the next session allocates a fresh screen_buf
    * holding no frame anyone has seen, and its opening gamestate
    * differs from the wipegamestate D_DoomDeinit resets to, so
    * D_Display asks on the very first frame whether a melt source
    * exists.  Left set, the answer is yes and the session melts from
    * whatever the new allocation happens to contain. */
   wipe_src_valid = 0;
   wipe_src_hold  = 0;

   /* Release the strdup'd argv slots from retro_load_game.
    * Without this, every content load leaks ~8-12 strdups
    * (prboom, -iwad/-file, the path, optionally -deh/-baseconfig
    * with their paths). */
   free_load_argv();

   myargc     = 0;
   myargv     = NULL;
}

unsigned retro_get_region(void)
{
   return RETRO_REGION_NTSC;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num)
{
   (void)type;
   (void)info;
   (void)num;
   return false;
}

extern short itemOn;
extern short skullAnimCounter;
extern short whichSkull;
extern int set_menu_itemon;
extern enum menuactive_e menuactive;
typedef struct menu_s menu_t;

extern menu_t* currentMenu;
void M_SetupLoaded(const menu_t *was, int item);

extern menu_t NewDef;
extern menu_t LinkDef;
extern menu_t MainDef;
extern menu_t HelpDef;
extern menu_t ExtHelpDef;
extern menu_t SoundDef;
extern menu_t ReadDef1;
extern menu_t ReadDef2;
extern menu_t EpiDef;
extern menu_t LoadDef;
extern menu_t SaveDef;
extern menu_t OptionsDef;
extern menu_t MouseDef;
extern menu_t KeybndDef;
extern menu_t WeaponDef;
extern menu_t StatusHUDDef;
extern menu_t AutoMapDef;
extern menu_t EnemyDef;
extern menu_t GeneralDef;
extern menu_t CompatDef;
extern menu_t MessageDef;
extern menu_t ChatStrDef;
extern menu_t SetupDef;
extern menu_t RavenMainDef;
extern menu_t RavenFilesDef;
extern menu_t ClassDef;

static menu_t *menus[] = {
		   &MainDef,
		   &HelpDef,
		   &SoundDef,
		   &ExtHelpDef,
		   &ReadDef1,
		   &ReadDef2,
		   &NewDef,
		   &EpiDef,
		   &LoadDef,
		   &SaveDef,
		   &OptionsDef,
		   &MouseDef,
		   &KeybndDef,
		   &WeaponDef,
		   &StatusHUDDef,
		   &AutoMapDef,
		   &EnemyDef,
		   &GeneralDef,
		   &CompatDef,
		   &MessageDef,
		   &ChatStrDef,
		   &SetupDef,
		   &LinkDef,
		   &RavenMainDef,
		   &RavenFilesDef,
		   &ClassDef
};

#define NUMKEYS 512
extern dbool   gamekeydown[NUMKEYS];
static bool old_input[MAX_BUTTON_BINDS];
static bool old_input_analog_l[4];
static int  analog_l_modulation_state[4];
static bool old_input_kb[117];
static bool old_input_mw[2];

/* What was held when a game was left is not let go in the next one. */
static void I_ForgetInput(void)
{
   extern void G_ForgetInput(void);

   memset(old_input, 0, sizeof(old_input));
   memset(old_input_analog_l, 0, sizeof(old_input_analog_l));
   memset(analog_l_modulation_state, 0, sizeof(analog_l_modulation_state));
   memset(old_input_kb, 0, sizeof(old_input_kb));
   memset(old_input_mw, 0, sizeof(old_input_mw));
   G_ForgetInput();
}

/* The music player's state: after the sounds, this much at most. */
#define STATE_MUSIC_MAX 0x8000

/* hexen/p_anim.c */
#define STATE_HEXEN_WORDS 160
#define STATE_BUTTON_WORDS (MAXPLAYERS * 4 * 4)
#define STATE_INTERP_WORDS 4
int  P_HexenAnimStateSave(int *out, int cap);
void P_HexenAnimStateLoad(const int *in, int count);
/* hexen/p_lightning.c */
int  P_LightningStateCount(void);
int  P_LightningStateGet(int i);
void P_LightningStatePut(int i, int level);
void P_LightningStateSky(void);

struct extra_serialize {
  uint32_t extra_size;
  uint32_t gametic;
  fixed_t  gameticfrac;
  uint32_t gameaction;
  uint32_t turnheld;
  uint32_t gamestate;
  uint32_t FinaleStage;
  uint32_t FinaleCount;
  uint32_t set_menu_itemon;
  struct wi_state wi_state;
  short itemOn;
  short whichSkull;
  short currentMenu;
  uint8_t  autorun;
  uint8_t  gameless;
  uint8_t  menuactive;
  fixed_t  prevx;
  fixed_t  prevy;
  fixed_t  prevz;
  angle_t  prevangle;
  angle_t  prevpitch;
  uint8_t  old_input[MAX_BUTTON_BINDS];
  uint8_t  gamekeydown[NUMKEYS];
  uint32_t music_state_size;
  /* How far the demo has been read, when one is playing.  Without it a
   * load restores the world and leaves the read head alone, so playback
   * resumes from the wrong place. */
  uint32_t demo_offset;
  /* The link game's state, between this struct and the savegame */
  uint32_t link_size;
  /* What is drawn but is no part of a savegame: the status bar face,
   * and where each weapon sprite was a tic ago */
  int32_t  st_face[ST_FACE_WORDS];
  struct
  {
     fixed_t sx, sy;
     int32_t state;      /* index into states[], -1 for none */
  } psp_old[MAXPLAYERS][NUMPSPRITES];
  /* For each map object, in thinker order: where it was a tic ago, and
   * its place in its sector's list and in its blockmap cell's (-1 when
   * in none), and in the friends' (even) or the enemies' (odd), which a
   * monster looking for another goes through.  Six words apiece, between the link state and the
   * savegame.  A load links the objects in afresh, and those lists'
   * order decides which of two sprites is drawn in front and which of
   * two things is struck first. */
  uint32_t prev_count;
  /* The tic the level began at.  A savegame keeps only its low byte's
   * worth, and works it out from the tic counter of the moment. */
  int32_t  basetic;
  /* Where the title sequence stands */
  int32_t  page_seq, page_tic, page_advance;
  char     page_name[16];
  /* The state the last melt led to: one differing from gamestate means
   * a melt is due, so a load must not leave the later run's here */
  int32_t  wipegamestate;
  /* The message at the top of the screen */
  uint8_t  hu_message[HU_MESSAGE_STATE];
  /* The order the thinkers ran in, a byte apiece (1 for a map object),
   * after the previous positions.  A savegame brings the objects back
   * first and the rest after, and the order decides who draws which
   * random number. */
  uint32_t order_count;
  /* Where the fuzz effect is in its table, in each drawer */
  int32_t  fuzz[2];
  /* Whether a melt was running */
  int32_t  melting;
  /* The random numbers' place, for a state with no savegame in it: the
   * title sequence draws on them too (a melt's columns) */
  uint8_t  rng[sizeof(rng_t)];
  /* Each player's attacker, rainmakers and poisoner, as entries of the
   * object table (-1 for none): a savegame drops them */
  int32_t  player_refs[MAXPLAYERS][4];
  /* Hexen: animated flats, sky scroll and lightning */
  /* the demo playing, if one is: 0 in a state from before this */
  int32_t  demo_state[G_DEMO_STATE_WORDS];
  char     demo_name[8];
  int32_t  hexen_count;
  /* movers being smoothed and where each was a tic ago: a table of
   * this many entries after the thinker order */
  uint32_t interp_count;
  /* Hexen: the light each sector lit by a flash goes back to, one word
   * a sector, after that table */
  uint32_t flash_count;
  /* the sounds playing: the game's channels, STATE_CHAN_WORDS words
   * each, then the mixer's own state, after that table */
  uint32_t chan_count;
  uint32_t sound_size;
  /* the song playing: S_MusicStateSave */
  /* a melt under way: which one, and a word a column after the music */
  int32_t  shown_state;   /* D_ShownState */
  uint32_t melt_serial;
  uint32_t melt_count;
  int32_t  music_which;
  char     music_name[8];
  int32_t  hexen_anim[STATE_HEXEN_WORDS];
  /* the switches that are to come back out: P_ButtonsSave */
  int32_t  buttons[STATE_BUTTON_WORDS];
  /* asked for between tics, for the next one's command: G_StagedSave */
  int32_t  staged[2];
  /* what the next game's random numbers start from */
  uint32_t rngseed;
  /* P_RestSave's words, after the light of the sectors */
  uint32_t rest_count;
  /* The bytes of the state that are used, and their CRC-32 with this one as
   * 0: the rest of a load takes what it finds for true.  Both are 0 in a
   * state that never leaves the frontend's memory (run-ahead, netplay). */
  uint32_t used;
  uint32_t crc;
};
/* so many bytes of nothing after a state that is not cleared to its end */
#define STATE_TAIL 256
/* one from before those two */
#define STATE_HEAD_UNCHECKED offsetof(struct extra_serialize, used)

#define STATE_MOBJ_WORDS 6
/* a channel's five words, then what its sound comes from: 0 nothing,
 * 1 an object (its table entry), 2 a sector, 3 a polyobject, 4 a line
 * (a switch pressed), 5 a switch coming back out, 6 something in the level
 * that has ended */
#define STATE_CHAN_WORDS (S_CHANNEL_WORDS + 2)

static void state_put(void *table, size_t entry, int word, int32_t v)
{
   memcpy((char *)table + (entry * STATE_MOBJ_WORDS + (size_t)word) * sizeof(int32_t), &v, sizeof(v));
}

static int32_t state_get(const void *table, size_t entry, int word)
{
   int32_t v;
   memcpy(&v, (const char *)table + (entry * STATE_MOBJ_WORDS + (size_t)word) * sizeof(int32_t), sizeof(v));
   return v;
}

/* p_spec.h cannot be had here: it names a door type close */
void P_AnimatePics(void);
void P_ButtonsSave(int *out, int cap);
void P_ButtonsLoad(const int *in, int count);
mobj_t *P_ButtonOrigin(int i);

void P_UnsetThingPosition(mobj_t *thing);
void P_SetThingPosition(mobj_t *thing);

static dbool state_is_mobj(const thinker_t *th)
{
   return th->function.arg1 == (void (*)(void *))P_MobjThinker;
}

/* a thinker a savegame carries: not one on its way out */
static dbool state_is_live(const thinker_t *th)
{
   return th->function.arg1
      && th->function.arg1 != (void (*)(void *))P_RemoveThinkerDelayed;
}

/* Puts the loaded thinkers back in the order the bytes at order[] give.
 * Left as they are when the two do not tally. */

static void state_restore_order(const unsigned char *order, uint32_t count)
{
   thinker_t *th, *prev;
   size_t n = 0, mobjs = 0, others = 0, want_mobjs = 0, im, io, i;

   for (th = thinkercap.next; th != &thinkercap; th = th->next)
   {
      if (!state_is_live(th))
         return;
      n++;
      if (state_is_mobj(th))
         mobjs++;
   }
   for (i = 0; i < count; i++)
      if (order[i])
         want_mobjs++;
   if (n != count || mobjs != want_mobjs || !n)
      return;
   if (n > state_order_cap)
   {
      thinker_t **grown = (thinker_t **)realloc(state_order_scratch, n * sizeof(*grown));
      if (!grown)
         return;
      state_order_scratch = grown;
      state_order_cap     = n;
   }
   /* objects from the front, the rest from the back of the scratch */
   others = n - mobjs;
   im = 0;
   io = mobjs;
   for (th = thinkercap.next; th != &thinkercap; th = th->next)
      state_order_scratch[state_is_mobj(th) ? im++ : io++] = th;
   (void)others;
   im   = 0;
   io   = mobjs;
   prev = &thinkercap;
   for (i = 0; i < n; i++)
   {
      th = state_order_scratch[order[i] ? im++ : io++];
      prev->next = th;
      th->prev   = prev;
      prev       = th;
   }
   prev->next      = &thinkercap;
   thinkercap.prev = prev;
}


static void state_name_origin(void *origin, int level, int32_t *out)
{
   thinker_t *th;

   out[0] = out[1] = 0;
   if (!origin)
      return;
   if (!level)
   {
      out[0] = 6;
      return;
   }
   if (sectors && (char *)origin >= (char *)sectors
         && (char *)origin < (char *)(sectors + numsectors))
   {
      size_t k = (size_t)((char *)origin - (char *)sectors) / sizeof(sector_t);
      if (origin == (void *)&sectors[k].soundorg)
      {
         out[0] = 2;
         out[1] = (int32_t)k;
      }
      return;
   }
   if (hexen && polyobjs && (char *)origin >= (char *)polyobjs
         && (char *)origin < (char *)(polyobjs + po_NumPolyobjs))
   {
      size_t k = (size_t)((char *)origin - (char *)polyobjs) / sizeof(polyobj_t);
      if (origin == (void *)&polyobjs[k].startSpot)
      {
         out[0] = 3;
         out[1] = (int32_t)k;
      }
      return;
   }
   if (line_org && (char *)origin >= (char *)line_org
         && (char *)origin < (char *)(line_org + numlines))
   {
      size_t k = (size_t)((char *)origin - (char *)line_org) / sizeof(*line_org);
      if (origin == (void *)&line_org[k])
      {
         out[0] = 4;
         out[1] = (int32_t)k;
      }
      return;
   }
   {
      int k;
      for (k = 0; P_ButtonOrigin(k); k++)
         if (origin == (void *)P_ButtonOrigin(k))
         {
            out[0] = 5;
            out[1] = k;
            return;
         }
   }
   if (thinkercap.next)
      for (th = thinkercap.next; th != &thinkercap; th = th->next)
         if ((void *)th == origin && state_is_mobj(th))
         {
            out[0] = 1;
            out[1] = ((mobj_t *)th)->archiveNum;
            return;
         }
}

static void *state_find_origin(int32_t kind, int32_t idx, int level)
{
   static degenmobj_t gone;
   thinker_t *th;

   if (kind == 6)
      return &gone;
   if (!level || idx < 0)
      return NULL;
   if (kind == 2 && sectors && idx < numsectors)
      return &sectors[idx].soundorg;
   if (kind == 3 && hexen && polyobjs && idx < po_NumPolyobjs)
      return &polyobjs[idx].startSpot;
   if (kind == 4 && line_org && idx < numlines)
      return &line_org[idx];
   if (kind == 5)
      return P_ButtonOrigin(idx);
   if (kind == 1 && thinkercap.next)
      for (th = thinkercap.next; th != &thinkercap; th = th->next)
         if (state_is_mobj(th) && ((mobj_t *)th)->archiveNum == idx)
            return th;
   return NULL;
}

/* What a savegame may come to, a thing, a line and a sector at a time.
 * Mobj thinkers dominate it, and half as many again as the map holds
 * leaves room for what is spawned later (lost souls, resurrections, the
 * icon of sin). */
#define STATE_PER_THING  ((sizeof(mobj_t) + 64) * 3 / 2)
#define STATE_PER_LINE   64
#define STATE_PER_SECTOR 128

/* Of the largest map there is; worked out when the game is loaded. */
static size_t state_need;

/* A frontend takes the size once, when the game is loaded, for the
 * buffers it rewinds, runs ahead and plays over a network from, and a
 * state that has grown since is refused by all three: so it is that of
 * the largest map from the start. */
static void state_measure(void)
{
  /* Hexen savegames are much larger than Doom/Heretic ones: the maps carry
   * far more mobjs plus the ACS/polyobj/sound-sequence world state, and the
   * save now also embeds the hub map archives -- a retail map at skill 4
   * needs ~390KB on its own and a fully explored hub several times that. */
  size_t least = hexen ? 0x400000 : 0x30000;

  state_need = 0x10000
     + P_LargestMap(STATE_PER_THING, STATE_PER_LINE, STATE_PER_SECTOR);
  if (state_need < least)
    state_need = least;
}

size_t retro_serialize_size(void)
{
  /* A world that has outgrown even that (scripts that spawn without end)
   * is still saved whole, for a frontend that asks again. */
  if (thinkercap.next != NULL)
  {
    size_t      live = 0x10000 + (size_t)numsectors * STATE_PER_SECTOR
                     + (size_t)numlines * STATE_PER_LINE;
    thinker_t  *th;
    for (th = thinkercap.next; th != &thinkercap; th = th->next)
      live += sizeof(mobj_t) + 64;
    if (live > state_need)
      state_need = live + live / 2;
  }

  return sizeof(struct extra_serialize) + D_LinkStateSize()
     + I_SoundStateSize() + 8192 + 32 * STATE_CHAN_WORDS * sizeof(int32_t)
     + STATE_MUSIC_MAX + MAX_SCREENWIDTH * sizeof(int32_t)
     + state_need;
}

/* Each sector's and each blockmap cell's list of objects, put back in
 * the order the table gives (archiveNum is the object's entry). */
static const void *state_rank_table;
static int         state_rank_word;

static int state_rank_cmp(const void *a, const void *b)
{
   const mobj_t *ma = *(const mobj_t *const *)a, *mb = *(const mobj_t *const *)b;
   int32_t ra = state_get(state_rank_table, (size_t)ma->archiveNum, state_rank_word);
   int32_t rb = state_get(state_rank_table, (size_t)mb->archiveNum, state_rank_word);
   return (ra > rb) - (ra < rb);
}

static void state_restore_lists(const void *table, size_t n)
{
   int k, pass;
   if (n > state_order_cap)
   {
      thinker_t **grown = (thinker_t **)realloc(state_order_scratch, n * sizeof(*grown));
      if (!grown)
         return;
      state_order_scratch = grown;
      state_order_cap     = n;
   }
   state_rank_table = table;
   /* An object is in a list or out of it as it was, whatever its flags
    * say now: one that changed them while linked stayed linked. */
   {
      thinker_t *th;
      for (th = thinkercap.next; th != &thinkercap; th = th->next)
      {
         mobj_t *mo = (mobj_t *)th;
         int in_s, in_b, want_s, want_b;
         uint64_t flags;
         if (!state_is_mobj(th) || (size_t)mo->archiveNum >= n)
            continue;
         in_s   = mo->sprev != NULL;
         in_b   = mo->bprev != NULL;
         want_s = state_get(table, (size_t)mo->archiveNum, 3) >= 0;
         want_b = state_get(table, (size_t)mo->archiveNum, 4) >= 0;
         if (in_s == want_s && in_b == want_b)
            continue;
         flags = mo->flags;
         mo->flags = (flags & ~(uint64_t)(MF_NOSECTOR | MF_NOBLOCKMAP))
            | (in_s ? 0 : MF_NOSECTOR) | (in_b ? 0 : MF_NOBLOCKMAP);
         P_UnsetThingPosition(mo);
         mo->flags = (flags & ~(uint64_t)(MF_NOSECTOR | MF_NOBLOCKMAP))
            | (want_s ? 0 : MF_NOSECTOR) | (want_b ? 0 : MF_NOBLOCKMAP);
         P_SetThingPosition(mo);
         if (!want_s) mo->sprev = NULL;
         if (!want_b) mo->bprev = NULL;
         mo->flags = flags;
      }
   }
   for (pass = 0; pass < 2; pass++)
   {
      int lists = pass ? (blocklinks ? bmapwidth * bmapheight : 0) : numsectors;
      state_rank_word = pass ? 4 : 3;
      for (k = 0; k < lists; k++)
      {
         mobj_t **head = pass ? &blocklinks[k] : &sectors[k].thinglist;
         mobj_t **scratch = (mobj_t **)state_order_scratch;
         mobj_t *mo, **link;
         size_t count = 0, i;
         int sorted = 1;
         int32_t last = -1;
         for (mo = *head; mo && count < n; mo = pass ? mo->bnext : mo->snext)
         {
            int32_t r;
            if (!state_is_mobj(&mo->thinker) || (size_t)mo->archiveNum >= n)
               break;
            r = state_get(table, (size_t)mo->archiveNum, state_rank_word);
            if (r < last)
               sorted = 0;
            last = r;
            scratch[count++] = mo;
         }
         /* one it does not know, or nothing to do: left as it is */
         if (mo || sorted || count < 2)
            continue;
         qsort(scratch, count, sizeof(*scratch), state_rank_cmp);
         link = head;
         for (i = 0; i < count; i++)
         {
            mo = scratch[i];
            *link = mo;
            if (pass)
            {
               mo->bprev = link;
               link = &mo->bnext;
            }
            else
            {
               mo->sprev = link;
               link = &mo->snext;
            }
         }
         *link = NULL;
      }
   }
}

/* The friends and the enemies go back to the lists they were in, in the
 * order of then.  What a thing is now does not say which it was in: one just
 * killed is still in it.  The scratch has room for every thinker: enemies go
 * in from its start and friends from its end. */
static void state_restore_classes(const void *table, size_t n)
{
   const size_t cap = state_order_cap;
   size_t       enemies = 0, friends = 0, i;
   thinker_t   *th;

   for (i = 0; i < cap; i++)
      state_order_scratch[i] = NULL;
   for (th = thinkercap.next; th != &thinkercap; th = th->next)
   {
      int32_t rank;
      size_t  at;
      if (!state_is_mobj(th) || (size_t)((mobj_t *)th)->archiveNum >= n)
         continue;
      rank = state_get(table, (size_t)((mobj_t *)th)->archiveNum, 5);
      at   = (size_t)(rank >> 1);
      if (rank < 0)
         P_LinkThinkerClass(th, th_misc);
      else if (at >= cap)
         continue;
      else if (rank & 1)
      {
         state_order_scratch[at] = th;
         if (enemies <= at)
            enemies = at + 1;
      }
      else
      {
         state_order_scratch[cap - 1 - at] = th;
         if (friends <= at)
            friends = at + 1;
      }
   }
   for (i = 0; i < friends; i++)
      if (state_order_scratch[cap - 1 - i])
         P_LinkThinkerClass(state_order_scratch[cap - 1 - i], th_friends);
   for (i = 0; i < enemies; i++)
      if (state_order_scratch[i])
         P_LinkThinkerClass(state_order_scratch[i], th_enemies);
   P_ForgetHurtRun();
}

bool retro_serialize(void *data_, size_t size)
{
  unsigned i;
  /* written from a copy, as it is read: the state may be at any address */
  struct extra_serialize header;
  struct extra_serialize *extra = &header;
  size_t head = sizeof(*extra) + D_LinkStateSize(), used;
  uint32_t prevs = 0;
  int context = RETRO_SAVESTATE_CONTEXT_NORMAL;

  if (size < head)
     return false;
  /* the same game gives the same bytes: no field or padding left over */
  memset(extra, 0, sizeof(*extra));
  extra->link_size = (uint32_t)D_LinkStateSize();
  D_LinkStateSave((char *) data_ + sizeof(*extra));

  if (gamestate == GS_LEVEL && thinkercap.next)
  {
     thinker_t *th;
     char *out;
     size_t entry = 0;
     for (th = thinkercap.next; th != &thinkercap; th = th->next)
        if (state_is_mobj(th))
           prevs++;
     if (size < head + (size_t)prevs * STATE_MOBJ_WORDS * sizeof(fixed_t))
        return false;
     out = (char *) data_ + head;
     for (th = thinkercap.next; th != &thinkercap; th = th->next)
        if (state_is_mobj(th))
        {
           mobj_t *mo = (mobj_t *)th;
           mo->archiveNum = (int)entry;
           state_put(out, entry, 0, mo->PrevX);
           state_put(out, entry, 1, mo->PrevY);
           state_put(out, entry, 2, mo->PrevZ);
           state_put(out, entry, 3, -1);
           state_put(out, entry, 4, -1);
           state_put(out, entry, 5, -1);
           entry++;
        }
     {
        int p, r;
        for (p = 0; p < MAXPLAYERS; p++)
        {
           const mobj_t *ref[4];
           ref[0] = players[p].attacker; ref[1] = players[p].rain1;
           ref[2] = players[p].rain2;    ref[3] = players[p].poisoner;
           for (r = 0; r < 4; r++)
              extra->player_refs[p][r] = (playeringame[p] && ref[r]
                    && state_is_mobj(&ref[r]->thinker)) ? ref[r]->archiveNum : -1;
        }
     }
     {
        int k;
        for (k = 0; k < numsectors; k++)
        {
           mobj_t *mo;
           int32_t rank = 0;
           for (mo = sectors[k].thinglist; mo; mo = mo->snext)
              if (state_is_mobj(&mo->thinker))
                 state_put(out, (size_t)mo->archiveNum, 3, rank++);
        }
        if (blocklinks)
           for (k = 0; k < bmapwidth * bmapheight; k++)
           {
              mobj_t *mo;
              int32_t rank = 0;
              for (mo = blocklinks[k]; mo; mo = mo->bnext)
                 if (state_is_mobj(&mo->thinker))
                    state_put(out, (size_t)mo->archiveNum, 4, rank++);
           }
        for (k = 0; k < 2; k++)
        {
           thinker_t *cap = &thinkerclasscap[k ? th_enemies : th_friends];
           int32_t rank = k;
           for (th = cap->cnext; th != cap; th = th->cnext)
              if (state_is_mobj(th))
              {
                 state_put(out, (size_t)((mobj_t *)th)->archiveNum, 5, rank);
                 rank += 2;
              }
        }
     }
     head += (size_t)prevs * STATE_MOBJ_WORDS * sizeof(fixed_t);
     {
        unsigned char *order = (unsigned char *) data_ + head;
        uint32_t count = 0;
        for (th = thinkercap.next; th != &thinkercap; th = th->next)
           if (state_is_live(th))
              count++;
        if (size < head + count)
           return false;
        count = 0;
        for (th = thinkercap.next; th != &thinkercap; th = th->next)
           if (state_is_live(th))
              order[count++] = state_is_mobj(th) ? 1 : 0;
        extra->order_count = count;
        head += count;
     }
     {
        /* left out when there is no room: those movers are then drawn
         * unsmoothed until the next tic */
        unsigned char *out = (unsigned char *) data_ + head;
        uint32_t count = (uint32_t)R_InterpolationsCount(), k;
        if ((size_t)count * STATE_INTERP_WORDS * sizeof(int32_t) > (size - head) / 4)
           count = 0;
        for (k = 0; k < count; k++)
        {
           int32_t e[STATE_INTERP_WORDS];
           R_InterpolationGet((int)k, e);
           memcpy(out + (size_t)k * sizeof(e), e, sizeof(e));
        }
        extra->interp_count = count;
        head += (size_t)count * sizeof(int32_t) * STATE_INTERP_WORDS;
     }
     if (hexen)
     {
        unsigned char *out = (unsigned char *) data_ + head;
        uint32_t count = (uint32_t)P_LightningStateCount(), k;
        if ((size_t)count * sizeof(int32_t) > (size - head) / 4)
           return false;
        for (k = 0; k < count; k++)
        {
           int32_t level = P_LightningStateGet((int)k);
           memcpy(out + (size_t)k * sizeof(level), &level, sizeof(level));
        }
        extra->flash_count = count;
        head += (size_t)count * sizeof(int32_t);
     }
  }
  extra->prev_count = prevs;

  if (size - head < (size_t)P_RestCount() * sizeof(int32_t))
     return false;
  extra->rest_count = (uint32_t)P_RestSave((unsigned char *) data_ + head);
  head += (size_t)extra->rest_count * sizeof(int32_t);

  {
     /* before the savegame is written: Hexen's uses archiveNum too */
     unsigned char *out = (unsigned char *) data_ + head;
     uint32_t count = (uint32_t)S_ChannelCount(), k;
     size_t   n;
     if (size - head < (size_t)count * STATE_CHAN_WORDS * sizeof(int32_t)
           + I_SoundStateSize())
        return false;
     for (k = 0; k < count; k++)
     {
        int32_t w[STATE_CHAN_WORDS];
        void *origin = S_ChannelSave((int)k, w);
        state_name_origin(origin, gamestate == GS_LEVEL && prevs > 0,
              w + S_CHANNEL_WORDS);
        memcpy(out + (size_t)k * sizeof(w), w, sizeof(w));
     }
     extra->chan_count = count;
     head += (size_t)count * STATE_CHAN_WORDS * sizeof(int32_t);
     n     = I_SoundStateSave((unsigned char *) data_ + head, size - head);
     extra->sound_size = (uint32_t)n;
     head += n;
     if (size - head < STATE_MUSIC_MAX)
        return false;
     extra->music_which = S_MusicStateSave(extra->music_name);
     n = I_MusicSerialize((unsigned char *) data_ + head, STATE_MUSIC_MAX);
     extra->music_state_size = (uint32_t)n;
     head += n;
     if (D_MeltRunning())
     {
        uint32_t cols = (uint32_t)wipe_StateCount();
        if (size - head < (size_t)cols * sizeof(int32_t))
           return false;
        for (k = 0; k < cols; k++)
        {
           int32_t y = wipe_StateGet((int)k);
           memcpy((unsigned char *) data_ + head + (size_t)k * sizeof(y),
                 &y, sizeof(y));
        }
        extra->melt_serial = wipe_Serial();
        extra->melt_count  = cols;
        head += (size_t)cols * sizeof(int32_t);
     }
  }

  /* the savegame starts where it can be read in place */
  while ((head & 15) && head < size)
     ((unsigned char *) data_)[head++] = 0;

  if (gamestate == GS_LEVEL)
  {
     int ret = G_DoSaveGameToBuffer((char *) data_ + head, size - head);
     if (!ret)
        return false;
     head += (size_t)ret;
     used  = head;

     if (players[displayplayer].mo)
     {
        extra->prevx = players[displayplayer].mo->PrevX;
        extra->prevy = players[displayplayer].mo->PrevY;
        extra->prevz = players[displayplayer].prev_viewz;
        extra->prevangle = players[displayplayer].prev_viewangle;
        extra->prevpitch = players[displayplayer].prev_viewpitch;
     }
  }

  else
  {
     used = head;
     head += (size_t)G_SaveBetween((char *) data_ + head, size - head);
     if (head > used)
        used = head;
  }

  /* Nor is the rest what the frontend's memory held, but in one made to run
   * ahead, which is read back at once: enough there that what comes last is
   * seen to, and that nothing of an older state is taken for more of it. */
  if (!environ_cb(RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &context))
     context = RETRO_SAVESTATE_CONTEXT_NORMAL;
  memset((char *) data_ + head, 0,
        context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
        && size - head > STATE_TAIL ? STATE_TAIL : size - head);

  extra->gametic     = gametic;
  extra->basetic     = basetic;
  extra->wipegamestate = (int32_t)wipegamestate;
  HU_MessageSave(extra->hu_message);
  extra->melting = D_MeltRunning();
  extra->shown_state = D_ShownState(0, 0);
  /* the animations go on from one level into the next */
  if (hexen)
  {
     int words[STATE_HEXEN_WORDS], n, k;
     n = P_HexenAnimStateSave(words, STATE_HEXEN_WORDS);
     for (k = 0; k < n; k++)
        extra->hexen_anim[k] = words[k];
     extra->hexen_count = n;
  }
  if (gamestate == GS_LEVEL)
  {
     int words[STATE_BUTTON_WORDS], k;
     P_ButtonsSave(words, STATE_BUTTON_WORDS);
     for (k = 0; k < STATE_BUTTON_WORDS; k++)
        extra->buttons[k] = words[k];
  }
  {
     int words[2];
     G_StagedSave(words);
     extra->staged[0] = words[0];
     extra->staged[1] = words[1];
  }
  extra->rngseed = (uint32_t)rngseed;
  memcpy(extra->rng, &rng, sizeof(rng));
  extra->fuzz[0] = R_FuzzPos(-1);
  extra->fuzz[1] = R_FuzzPosTC(-1);
  {
     int seq, tic, adv;
     D_PageSave(&seq, &tic, &adv, extra->page_name);
     extra->page_seq = seq; extra->page_tic = tic; extra->page_advance = adv;
  }
  extra->gameticfrac = tic_vars.frac;
  extra->gameaction  = gameaction;
  extra->turnheld    = turnheld;
  extra->extra_size  = sizeof(*extra);
  extra->autorun     = autorun;
  extra->gamestate   = gamestate;
  extra->FinaleStage = FinaleStage;
  extra->FinaleCount = FinaleCount;
  extra->itemOn      = itemOn;
  extra->whichSkull  = whichSkull;
  extra->currentMenu = 0;
  extra->set_menu_itemon = set_menu_itemon;
  extra->menuactive = menuactive;
  for (i = 0; i < sizeof (menus) / sizeof(menus[0]); i++)
    if (menus[i] == currentMenu)
      extra->currentMenu = i;
  for (i = 0; i < NUMKEYS; i++)
    extra->gamekeydown[i] = gamekeydown[i];
  for (i = 0; i < MAX_BUTTON_BINDS; i++)
	extra->old_input[i] = old_input[i];
  /* what an earlier intermission left is no part of a level's */
  if (gamestate == GS_INTERMISSION)
     WI_Save(&extra->wi_state);

  extra->demo_offset = G_DemoReadOffset();
  G_DemoStateSave(extra->demo_state, extra->demo_name);
  {
     int face[ST_FACE_WORDS], p, n;
     ST_FaceSave(face);
     for (n = 0; n < ST_FACE_WORDS; n++)
        extra->st_face[n] = face[n];
     for (p = 0; p < MAXPLAYERS; p++)
        for (n = 0; n < NUMPSPRITES; n++)
        {
           extra->psp_old[p][n].sx    = psp_oldpos[p][n].sx;
           extra->psp_old[p][n].sy    = psp_oldpos[p][n].sy;
           extra->psp_old[p][n].state = psp_oldpos[p][n].state
              ? (int32_t)(psp_oldpos[p][n].state - states) : -1;
        }
  }
  if (context == RETRO_SAVESTATE_CONTEXT_NORMAL)
  {
     uint32_t crc;
     extra->used = (uint32_t)used;
     memcpy(data_, extra, sizeof(*extra));
     crc = encoding_crc32(0, (const uint8_t *) data_, used);
     extra->crc = crc;
  }
  memcpy(data_, extra, sizeof(*extra));
  return true;
}

bool retro_unserialize(const void *data_, size_t size)
{
  /* read through a copy: the state may be at any address */
  struct extra_serialize header;
  const struct extra_serialize *extra = &header;
  char *save;
  int gameless = 0;
  const menu_t *was_up;
  size_t head, prev_at = 0, order_at = 0, interp_at = 0, flash_at = 0, rest_at = 0, chan_at = 0, sound_at = 0, music_at = 0, melt_at = 0, link_at = 0;
  if (size < sizeof(header))
    return false;
  memcpy(&header, data_, sizeof(header));
  head = extra->extra_size;
  if (head == STATE_HEAD_UNCHECKED)
  {
    header.extra_size = sizeof(header);
    header.used = header.crc = 0;
  }
  if (header.used || header.crc)
  {
    /* a damaged one is declined before anything of the game is changed */
    const uint32_t crc = header.crc;
    if (header.used < sizeof(header) || header.used > size)
      return false;
    header.crc = 0;
    if (encoding_crc32(encoding_crc32(0, (const uint8_t *) &header, sizeof(header)),
             (const uint8_t *) data_ + sizeof(header), header.used - sizeof(header)) != crc)
    {
      if (log_cb)
        log_cb(RETRO_LOG_ERROR, "The save state is damaged, and not loaded.\n");
      return false;
    }
  }
  if (extra->extra_size == sizeof(*extra))
  {
    gameless = (extra->gamestate != GS_LEVEL);
    link_at = head;
    if (extra->link_size != D_LinkStateSize() || size < head + extra->link_size)
      return false;
    head += extra->link_size;
    if (extra->prev_count > (size - head) / (STATE_MOBJ_WORDS * sizeof(fixed_t)))
      return false;
    prev_at = head;
    head   += (size_t)extra->prev_count * STATE_MOBJ_WORDS * sizeof(fixed_t);
    if (extra->order_count > size - head)
      return false;
    order_at = head;
    head    += extra->order_count;
    if (extra->interp_count > (size - head) / (STATE_INTERP_WORDS * sizeof(int32_t)))
      return false;
    interp_at = head;
    head     += (size_t)extra->interp_count * STATE_INTERP_WORDS * sizeof(int32_t);
    if (extra->flash_count > (size - head) / sizeof(int32_t))
      return false;
    flash_at = head;
    head    += (size_t)extra->flash_count * sizeof(int32_t);
    if (extra->rest_count > (size - head) / sizeof(int32_t))
      return false;
    rest_at = head;
    head   += (size_t)extra->rest_count * sizeof(int32_t);
    if (extra->chan_count > (size - head) / (STATE_CHAN_WORDS * sizeof(int32_t)))
      return false;
    chan_at = head;
    head   += (size_t)extra->chan_count * STATE_CHAN_WORDS * sizeof(int32_t);
    if (extra->sound_size > size - head)
      return false;
    sound_at = head;
    head    += extra->sound_size;
    if (extra->music_state_size > size - head)
      return false;
    music_at = head;
    head    += extra->music_state_size;
    if (extra->melt_count > (size - head) / sizeof(int32_t))
      return false;
    melt_at = head;
    head   += (size_t)extra->melt_count * sizeof(int32_t);
    head    = (head + 15) & ~(size_t)15;
  }
  if (size < head)
    return false;
  save = (char *) data_ + head;
  if (((uintptr_t)save & 15) && (!gameless || extra->used != head))
  {
     if (state_aligned_size < size - head)
     {
        free(state_aligned);
        state_aligned      = malloc(size - head);
        state_aligned_size = state_aligned ? size - head : 0;
     }
     if (!state_aligned)
        return false;
     memcpy(state_aligned, save, size - head);
     save = (char *)state_aligned;
  }
  if (!gameless)
  {
     int ret;
     ret = G_DoLoadGameFromBuffer(save, size - head);
     if (!ret)
        return false;

     /* animated flats and textures show what they did at the last tic */
     if (leveltime > 0)
     {
        leveltime--;
        P_AnimatePics();
        leveltime++;
     }

     if (order_at && thinkercap.next)
        state_restore_order((const unsigned char *) data_ + order_at,
              extra->order_count);

     /* the objects come back in the order they were saved in: each is
      * drawn from where it was, as the saved run drew it */
     if (prev_at && thinkercap.next)
     {
        thinker_t *th;
        uint32_t n = 0;
        size_t entry = 0;
        const char *in = (const char *) data_ + prev_at;
        for (th = thinkercap.next; th != &thinkercap; th = th->next)
           if (state_is_mobj(th))
              n++;
        if (n == extra->prev_count)
           for (th = thinkercap.next; th != &thinkercap; th = th->next)
              if (state_is_mobj(th))
              {
                 mobj_t *mo = (mobj_t *)th;
                 mo->archiveNum = (int)entry;
                 mo->PrevX = state_get(in, entry, 0);
                 mo->PrevY = state_get(in, entry, 1);
                 mo->PrevZ = state_get(in, entry, 2);
                 {
                    int p;
                    for (p = 0; p < MAXPLAYERS; p++)
                    {
                       if (!playeringame[p])
                          continue;
                       if (extra->player_refs[p][0] == (int32_t)entry) players[p].attacker = mo;
                       if (extra->player_refs[p][1] == (int32_t)entry) players[p].rain1    = mo;
                       if (extra->player_refs[p][2] == (int32_t)entry) players[p].rain2    = mo;
                       if (extra->player_refs[p][3] == (int32_t)entry) players[p].poisoner = mo;
                    }
                 }
                 entry++;
              }
        if (n == extra->prev_count)
        {
           state_restore_lists(in, n);
           state_restore_classes(in, n);
        }
     }

     if (players[displayplayer].mo)
     {
        players[displayplayer].mo->PrevX = extra->prevx;
        players[displayplayer].mo->PrevY = extra->prevy;
        players[displayplayer].prev_viewz = extra->prevz;
        players[displayplayer].prev_viewangle = extra->prevangle;
        players[displayplayer].prev_viewpitch = extra->prevpitch;
     }
  }

  if (extra->extra_size == sizeof(*extra))
  {
     unsigned i;
     gametic = maketic = extra->gametic;
     basetic = extra->basetic;
     wipegamestate = (gamestate_t)extra->wipegamestate;
     D_ShownState(1, extra->shown_state);
     HU_MessageLoad(extra->hu_message);
     /* the melt that is running is carried on from where the state
      * has it; any other is over, its screens being in no state */
     if (extra->melting && melt_at && D_MeltResume(extra->melt_serial)
           && extra->melt_count == (uint32_t)wipe_StateCount())
     {
        const unsigned char *in = (const unsigned char *) data_ + melt_at;
        uint32_t x;
        for (x = 0; x < extra->melt_count; x++)
        {
           int32_t y;
           memcpy(&y, in + (size_t)x * sizeof(y), sizeof(y));
           wipe_StatePut((int)x, y);
        }
     }
     else
        D_MeltEnd();
     if (!gameless && gamestate == GS_LEVEL && interp_at)
     {
        const unsigned char *in = (const unsigned char *) data_ + interp_at;
        uint32_t k;
        R_StopAllInterpolations();
        for (k = 0; k < extra->interp_count; k++)
        {
           int32_t e[STATE_INTERP_WORDS];
           memcpy(e, in + (size_t)k * sizeof(e), sizeof(e));
           R_InterpolationPut(e);
        }
     }
     if (hexen && extra->hexen_count > 0
           && extra->hexen_count <= STATE_HEXEN_WORDS)
     {
        int words[STATE_HEXEN_WORDS], k;
        for (k = 0; k < extra->hexen_count; k++)
           words[k] = extra->hexen_anim[k];
        P_HexenAnimStateLoad(words, extra->hexen_count);
        if (flash_at && !gameless)
        {
           const unsigned char *in = (const unsigned char *) data_ + flash_at;
           uint32_t n;
           for (n = 0; n < extra->flash_count; n++)
           {
              int32_t level;
              memcpy(&level, in + (size_t)n * sizeof(level), sizeof(level));
              P_LightningStatePut((int)n, level);
           }
        }
        if (!gameless)
           P_LightningStateSky();
     }
     if (gameless)
     {
        memcpy(&rng, extra->rng, sizeof(rng));
        /* no length is given in one made to run ahead; it has a mark */
        if (extra->used > head || !extra->used)
           G_LoadBetween(save, (extra->used ? extra->used : size) - head, extra->gamestate);
        if (extra->gamestate == GS_FINALE)
           F_LoadNone();
     }
     else
     {
        int words[STATE_BUTTON_WORDS], k;
        for (k = 0; k < STATE_BUTTON_WORDS; k++)
           words[k] = extra->buttons[k];
        P_ButtonsLoad(words, STATE_BUTTON_WORDS);
     }
     {
        int words[2];
        words[0] = extra->staged[0];
        words[1] = extra->staged[1];
        G_StagedLoad(words);
     }
     if (extra->extra_size == sizeof(*extra))
        rngseed = extra->rngseed;
     D_InvalidateFrozenView();   /* the picture behind a menu is another's */
     if (rest_at)
        P_RestLoad((const unsigned char *) data_ + rest_at,
              (int)extra->rest_count);
     if (extra->fuzz[0] >= 0) R_FuzzPos(extra->fuzz[0]);
     if (extra->fuzz[1] >= 0) R_FuzzPosTC(extra->fuzz[1]);
     D_PageLoad(extra->page_seq, extra->page_tic, extra->page_advance, extra->page_name);
     gameaction = extra->gameaction;
     turnheld = extra->turnheld;
     gamestate = extra->gamestate;
     FinaleStage = extra->FinaleStage;
     FinaleCount = extra->FinaleCount;
     if (gamestate == GS_INTERMISSION)
        WI_Load(&extra->wi_state);
     itemOn = extra->itemOn;
     whichSkull = extra->whichSkull;
     was_up = currentMenu;
     currentMenu = menus[extra->currentMenu < sizeof(menus) / sizeof(menus[0]) ? extra->currentMenu : 0];
     for (i = 0; i < NUMKEYS; i++)
        gamekeydown[i] = extra->gamekeydown[i];
     for (i = 0; i < MAX_BUTTON_BINDS; i++)
        old_input[i] = extra->old_input[i];
     menuactive = extra->menuactive;
     M_SetupLoaded(was_up, extra->set_menu_itemon);
     tic_vars.frac = extra->gameticfrac;

     /* Restore music backend's playback position.  Soft-fail: if the
      * backend can't restore (different song loaded, version mismatch,
      * or doesn't implement state restore), we just leave music
      * playing as-is -- the pre-hook behaviour. */
     S_MusicStateLoad(extra->music_name, extra->music_which);
     if (music_at && extra->music_state_size > 0)
        (void)I_MusicUnserialize((const unsigned char *) data_ + music_at,
              extra->music_state_size);

     /* the sounds: a load stopped them all, as a level starting does */
     if (sound_at && extra->sound_size)
     {
        const unsigned char *in = (const unsigned char *) data_ + chan_at;
        uint32_t k;
        S_ChannelsDrop();
        if (I_SoundStateLoad((const unsigned char *) data_ + sound_at,
                 extra->sound_size))
           for (k = 0; k < extra->chan_count; k++)
           {
              int32_t w[STATE_CHAN_WORDS];
              memcpy(w, in + (size_t)k * sizeof(w), sizeof(w));
              S_ChannelLoad((int)k, w, state_find_origin(w[S_CHANNEL_WORDS],
                       w[S_CHANNEL_WORDS + 1], !gameless && prev_at));
           }
     }

     if (extra->demo_state[0])
        G_DemoStateLoad(extra->demo_state, extra->demo_name);
     else
        G_SetDemoReadOffset(extra->demo_offset);
     {
        int face[ST_FACE_WORDS], p, n;
        for (n = 0; n < ST_FACE_WORDS; n++)
           face[n] = extra->st_face[n];
        ST_FaceLoad(face);
        for (p = 0; p < MAXPLAYERS; p++)
           for (n = 0; n < NUMPSPRITES; n++)
           {
              int32_t st = extra->psp_old[p][n].state;
              psp_oldpos[p][n].sx    = extra->psp_old[p][n].sx;
              psp_oldpos[p][n].sy    = extra->psp_old[p][n].sy;
              psp_oldpos[p][n].state = (st >= 0 && st < num_states) ? &states[st] : NULL;
           }
     }

     if (!D_LinkStateLoad((const char *) data_ + link_at,
              extra->link_size))
        return false;
  }

  return true;
}

void *retro_get_memory_data(unsigned id) { return NULL; }
size_t retro_get_memory_size(unsigned id) { return 0; }
void retro_cheat_reset(void) { }

void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
   unsigned i;
   (void)index;(void)enabled;

   if (!code || !cheats_enabled)
      return;

   /* Note: it is not currently possible to disable
    * cheats once active... */

   /* Check if cheat can be applied now */
   if ((gamestate == GS_LEVEL) && !demoplayback)
   {
      for (i = 0; code[i] != '\0'; i++)
         M_FindCheats(code[i]);
   }
   /* Current game state does not support cheat
    * activation - add code to pending list */
   else
   {
      bool code_found = false;

      for (i = 0; i < RBUF_LEN(cheats_pending_list); i++)
      {
         const char *existing_code = cheats_pending_list[i];
         if (existing_code && !strcmp(existing_code, code))
         {
            code_found = true;
            break;
         }
      }

      if (!code_found)
      {
         RBUF_PUSH(cheats_pending_list, strdup(code));
         cheats_pending = true;
      }
   }
}

static action_lut_t left_analog_lut[] = {
   { &key_straferight, &key_menu_right }, /* RETRO_DEVICE_INDEX_ANALOG_LEFT +X */
   { &key_strafeleft,  &key_menu_left },  /* RETRO_DEVICE_INDEX_ANALOG_LEFT -X */
   { &key_down,        &key_menu_down },  /* RETRO_DEVICE_INDEX_ANALOG_LEFT +Y */
   { &key_up,          &key_menu_up },    /* RETRO_DEVICE_INDEX_ANALOG_LEFT -Y */
};

static action_lut_t mw_lut[] = {
   { &key_weaponcycleup,   &key_menu_up },   /* RETRO_DEVICE_ID_MOUSE_WHEELUP */
   { &key_weaponcycledown, &key_menu_down }, /* RETRO_DEVICE_ID_MOUSE_WHEELDOWN */
};

static int keyboard_lut[117][2] = {
   {RETROK_BACKSPACE      ,KEYD_BACKSPACE},
   {RETROK_TAB            ,KEYD_TAB},
   {RETROK_CLEAR          ,},
   {RETROK_RETURN         ,KEYD_ENTER},
   {RETROK_PAUSE          ,KEYD_PAUSE},
   {RETROK_ESCAPE         ,KEYD_ESCAPE},
   {RETROK_SPACE          ,KEYD_SPACEBAR},
   {RETROK_EXCLAIM        ,'!'},
   {RETROK_QUOTEDBL       ,'"'},
   {RETROK_HASH           ,'#'},
   {RETROK_DOLLAR         ,'$'},
   {RETROK_AMPERSAND      ,'&'},
   {RETROK_QUOTE          ,'\''},
   {RETROK_LEFTPAREN      ,'('},
   {RETROK_RIGHTPAREN     ,')'},
   {RETROK_ASTERISK       ,'*'},
   {RETROK_PLUS           ,'+'},
   {RETROK_COMMA          ,','},
   {RETROK_MINUS          ,KEYD_MINUS},
   {RETROK_PERIOD         ,'.'},
   {RETROK_SLASH          ,'/'},
   {RETROK_0              ,'0'},
   {RETROK_1              ,'1'},
   {RETROK_2              ,'2'},
   {RETROK_3              ,'3'},
   {RETROK_4              ,'4'},
   {RETROK_5              ,'5'},
   {RETROK_6              ,'6'},
   {RETROK_7              ,'7'},
   {RETROK_8              ,'8'},
   {RETROK_9              ,'9'},
   {RETROK_COLON          ,':'},
   {RETROK_SEMICOLON      ,';'},
   {RETROK_LESS           ,'<'},
   {RETROK_EQUALS         ,KEYD_EQUALS},
   {RETROK_GREATER        ,'>'},
   {RETROK_QUESTION       ,'?'},
   {RETROK_AT             ,'@'},
   {RETROK_LEFTBRACKET    ,'['},
   {RETROK_BACKSLASH      ,'\\'},
   {RETROK_RIGHTBRACKET   ,']'},
   {RETROK_CARET          ,'^'},
   {RETROK_UNDERSCORE     ,'_'},
   {RETROK_BACKQUOTE      ,'`'},
   {RETROK_a              ,'a'},
   {RETROK_b              ,'b'},
   {RETROK_c              ,'c'},
   {RETROK_d              ,'d'},
   {RETROK_e              ,'e'},
   {RETROK_f              ,'f'},
   {RETROK_g              ,'g'},
   {RETROK_h              ,'h'},
   {RETROK_i              ,'i'},
   {RETROK_j              ,'j'},
   {RETROK_k              ,'k'},
   {RETROK_l              ,'l'},
   {RETROK_m              ,'m'},
   {RETROK_n              ,'n'},
   {RETROK_o              ,'o'},
   {RETROK_p              ,'p'},
   {RETROK_q              ,'q'},
   {RETROK_r              ,'r'},
   {RETROK_s              ,'s'},
   {RETROK_t              ,'t'},
   {RETROK_u              ,'u'},
   {RETROK_v              ,'v'},
   {RETROK_w              ,'w'},
   {RETROK_x              ,'x'},
   {RETROK_y              ,'y'},
   {RETROK_z              ,'z'},
   {RETROK_DELETE         ,KEYD_DEL},

   {RETROK_KP0            ,KEYD_KEYPAD0},
   {RETROK_KP1            ,KEYD_KEYPAD1},
   {RETROK_KP2            ,KEYD_KEYPAD2},
   {RETROK_KP3            ,KEYD_KEYPAD3},
   {RETROK_KP4            ,KEYD_KEYPAD4},
   {RETROK_KP5            ,KEYD_KEYPAD5},
   {RETROK_KP6            ,KEYD_KEYPAD6},
   {RETROK_KP7            ,KEYD_KEYPAD7},
   {RETROK_KP8            ,KEYD_KEYPAD8},
   {RETROK_KP9            ,KEYD_KEYPAD9},
   {RETROK_KP_PERIOD      ,KEYD_KEYPADPERIOD},
   {RETROK_KP_DIVIDE      ,KEYD_KEYPADDIVIDE},
   {RETROK_KP_MULTIPLY    ,KEYD_KEYPADMULTIPLY},
   {RETROK_KP_MINUS       ,KEYD_KEYPADMINUS},
   {RETROK_KP_PLUS        ,KEYD_KEYPADPLUS},
   {RETROK_KP_ENTER       ,KEYD_KEYPADENTER},

   {RETROK_UP             ,KEYD_UPARROW},
   {RETROK_DOWN           ,KEYD_DOWNARROW},
   {RETROK_RIGHT          ,KEYD_RIGHTARROW},
   {RETROK_LEFT           ,KEYD_LEFTARROW},
   {RETROK_INSERT         ,KEYD_INSERT},
   {RETROK_HOME           ,KEYD_HOME},
   {RETROK_END            ,KEYD_END},
   {RETROK_PAGEUP         ,KEYD_PAGEUP},
   {RETROK_PAGEDOWN       ,KEYD_PAGEDOWN},

   {RETROK_F1             ,KEYD_F1},
   {RETROK_F2             ,KEYD_F2},
   {RETROK_F3             ,KEYD_F3},
   {RETROK_F4             ,KEYD_F4},
   {RETROK_F5             ,KEYD_F5},
   {RETROK_F6             ,KEYD_F6},
   {RETROK_F7             ,KEYD_F7},
   {RETROK_F8             ,KEYD_F8},
   {RETROK_F9             ,KEYD_F9},
   {RETROK_F10            ,KEYD_F10},
   {RETROK_F11            ,KEYD_F11},
   {RETROK_F12            ,KEYD_F12},

   {RETROK_NUMLOCK        ,KEYD_NUMLOCK},
   {RETROK_CAPSLOCK       ,KEYD_CAPSLOCK},
   {RETROK_SCROLLOCK      ,KEYD_SCROLLLOCK},
   {RETROK_RSHIFT         ,KEYD_RSHIFT},
   {RETROK_LSHIFT         ,KEYD_RSHIFT},
   {RETROK_RCTRL          ,KEYD_RCTRL},
   {RETROK_LCTRL          ,KEYD_RCTRL},
   {RETROK_RALT           ,KEYD_RALT},
   {RETROK_LALT           ,KEYD_LALT}
};

// Produces a pulse train with average on-time fraction amplitude/pwm_period.
// (https://www.embeddedrelated.com/showarticle/107.php)
// > Now that we process input once per game tic, the period here must
//   match the internal tic rate (corresponding to default 35fps)
static const int pwm_period = TICRATE;

static bool synthetic_pwm(int amplitude, int* modulation_state)
{
   *modulation_state += amplitude;
   if (*modulation_state < pwm_period)
      return false;
   *modulation_state -= pwm_period;
   return true;
}

static void process_gamepad_buttons(int16_t ret, unsigned num_buttons, action_lut_t action_lut[])
{
   unsigned i;
   bool new_input[MAX_BUTTON_BINDS];

   for (i = 0; i < num_buttons; i++)
   {
      event_t event = {0};
      new_input[i]  = ret & (1 << i);

      if(new_input[i] && !old_input[i])
      {
         event.type = ev_keydown;
         event.data1 = *((menuactive)? action_lut[i].menukey : action_lut[i].gamekey);
      }

      if(!new_input[i] && old_input[i])
      {
         event.type = ev_keyup;
         event.data1 = *((menuactive)? action_lut[i].menukey : action_lut[i].gamekey);
      }

      if(event.type == ev_keydown || event.type == ev_keyup)
         D_PostEvent(&event);

      old_input[i] = new_input[i];
   }
}

static void process_gamepad_left_analog(void)
{
   unsigned i;
   bool new_input_analog_l[4];
   int analog_l_amplitude[4];
   int lsx, lsy, analog_range;

   // Only run once per game tic
   if (tic_vars.frac < FRACUNIT)
      return;
   // Increase range on menu
   analog_range = (menuactive)? ANALOG_RANGE*8 : ANALOG_RANGE;

   lsx = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
   lsy = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);

   // Get movement 'amplitude' on each axis
   // > x-axis
   analog_l_amplitude[0] = 0;
   analog_l_amplitude[1] = 0;

   // Add '1' to deal with float->int rounding accuracy loss...
   // (Similarly, subtract '1' when lsx is negative...)
   if (lsx > analog_deadzone)
      analog_l_amplitude[0] = 1 + pwm_period * (lsx - analog_deadzone) / (analog_range - analog_deadzone);

   if (lsx < -analog_deadzone)
      analog_l_amplitude[1] = -1 * (-1 + pwm_period * (lsx + analog_deadzone) / (analog_range - analog_deadzone));
   // > y-axis
   analog_l_amplitude[2] = 0;
   analog_l_amplitude[3] = 0;
   if (lsy > analog_deadzone)
      analog_l_amplitude[2] = 1 + pwm_period * (lsy - analog_deadzone) / (analog_range - analog_deadzone);
   if (lsy < -analog_deadzone)
      analog_l_amplitude[3] = -1 * (-1 + pwm_period * (lsy + analog_deadzone) / (analog_range - analog_deadzone));

   for (i = 0; i < 4; i++)
   {
      event_t event = {0};

      new_input_analog_l[i] = synthetic_pwm(analog_l_amplitude[i], &analog_l_modulation_state[i]);

      if(new_input_analog_l[i] && !old_input_analog_l[i])
      {
         event.type  = ev_keydown;
         event.data1 = *((menuactive)? left_analog_lut[i].menukey : left_analog_lut[i].gamekey);
      }

      if(!new_input_analog_l[i] && old_input_analog_l[i])
      {
         event.type  = ev_keyup;
         event.data1 = *((menuactive)? left_analog_lut[i].menukey : left_analog_lut[i].gamekey);;
      }

      if(      event.type == ev_keydown 
            || event.type == ev_keyup)
         D_PostEvent(&event);

      old_input_analog_l[i] = new_input_analog_l[i];
   }
}

static void process_gamepad_right_analog(bool pressed_y, bool pressed_l2)
{
	int rsx               = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
	int rsy               = input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
	bool run_key          = false;
	int analog_turn_speed = 0;
	event_t event_mouse   = {0};

	/* retrieve run key status */
	if (doom_devices[0] == RETROPAD_CLASSIC)
		run_key            = pressed_y;
	else if (doom_devices[0] == RETROPAD_MODERN)
		run_key            = pressed_l2;

	/* make the run key invert autorun behavior if both are active */
	if ((autorun && !run_key) || (!autorun && run_key))
		analog_turn_speed = 2;
	else
		analog_turn_speed = 1;

	if (rsx < -analog_deadzone || rsx > analog_deadzone)
	{
		if (rsx > analog_deadzone)
			rsx = rsx - analog_deadzone;
		if (rsx < -analog_deadzone)
			rsx = rsx + analog_deadzone;
		event_mouse.type = ev_mouse;
		event_mouse.data2 = ANALOG_MOUSE_SPEED * rsx / (ANALOG_RANGE - analog_deadzone)
                         * analog_turn_speed * TICRATE / (float)tic_vars.fps;
	}

	if (rsy < -analog_deadzone || rsy > analog_deadzone)
	{
		extern dbool raven;
		extern dbool movement_mouselook;
		extern int gamepad_lookdelta;

		if (rsy > analog_deadzone)
			rsy = rsy - analog_deadzone;
		if (rsy < -analog_deadzone)
			rsy = rsy + analog_deadzone;

		if (raven && !movement_mouselook)
		{
			/* Heretic keyboard-look path: stage a per-tic look step from
			 * the stick deflection.  Stick up (rsy < 0) looks up, so negate
			 * to match lookdir's +up convention.  Magnitude is 1 inside the
			 * deadzone-adjusted range and 2 near full deflection, mirroring
			 * the vanilla slow/fast look speeds. */
			int mag = (abs(rsy) > (ANALOG_RANGE - analog_deadzone) / 2) ? 2 : 1;
			gamepad_lookdelta = (rsy < 0) ? mag : -mag;
		}
		else
		{
			event_mouse.type = ev_mouse;
			event_mouse.data3 = ANALOG_MOUSE_SPEED * rsy / (ANALOG_RANGE - analog_deadzone)
                         * analog_turn_speed * TICRATE / (float)tic_vars.fps;
		}
	}

	if(event_mouse.type == ev_mouse)
		D_PostEvent(&event_mouse);
}

static void
process_input(void)
{
   int port;
   unsigned i;
   int mx, my;
   bool new_input_kb[117];
   int16_t ret = 0;

   for (port = 0; port < MAX_PADS; port++)
   {
      if (!input_state_cb)
         break;

      switch (doom_devices[port])
      {
		case RETROPAD_CLASSIC:
         if (libretro_supports_bitmasks)
            ret = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
         else
         {
            unsigned i;
            for (i = 0; i < gp_classic.num_buttons; i++)
               if (input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, i))
                  ret |= (1 << i);
         }
         {
            extern dbool heretic, hexen;
            gamepad_layout_t *gp = hexen   ? &gp_hexen_classic :
                                   heretic ? &gp_heretic_classic : &gp_classic;
            process_gamepad_buttons(ret, gp->num_buttons, gp->action_lut);
         }
			break;
		case RETROPAD_MODERN:
         if (libretro_supports_bitmasks)
            ret = input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
         else
         {
            unsigned i;
            for (i = 0; i < gp_modern.num_buttons; i++)
               if (input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, i))
                  ret |= (1 << i);
         }
         {
            extern dbool heretic, hexen;
            gamepad_layout_t *gp = hexen   ? &gp_hexen_modern :
                                   heretic ? &gp_heretic_modern : &gp_modern;
            process_gamepad_buttons(ret, gp->num_buttons, gp->action_lut);
         }
			process_gamepad_left_analog();
			process_gamepad_right_analog(ret & (1 << RETRO_DEVICE_ID_JOYPAD_Y), ret & (1 << RETRO_DEVICE_ID_JOYPAD_L2));
			break;
      case RETRO_DEVICE_KEYBOARD:
         {
            /* Keyboard Input */

            for(i = 0; i < 117; i++)
            {
               event_t event = {0};
               new_input_kb[i] = input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, keyboard_lut[i][0]);

               if(new_input_kb[i] && !old_input_kb[i])
               {
                  event.type = ev_keydown;
                  event.data1 = keyboard_lut[i][1];
               }

               if(!new_input_kb[i] && old_input_kb[i])
               {
                  event.type = ev_keyup;
                  event.data1 = keyboard_lut[i][1];
               }

               if(event.type == ev_keydown || event.type == ev_keyup)
               {
                  D_PostEvent(&event);

                  /* WASD movement: in addition to posting the primary
                   * letter event (which keeps 'w' / 'a' / 's' / 'd'
                   * usable for cheat-string entry and other text-input
                   * paths), emit a second event for these four keys
                   * that targets the configured movement bindings.
                   *
                   *   W -> key_up           (move forward, like Up)
                   *   S -> key_down         (move back,    like Down)
                   *   A -> key_strafeleft   (strafe left,  like ',')
                   *   D -> key_straferight  (strafe right, like '.')
                   *
                   * Targeting key_up / key_down / key_strafeleft /
                   * key_straferight rather than the hard-coded
                   * KEYD_UPARROW etc. means rebound movement keys
                   * continue to receive the WASD events.  Arrow-key
                   * defaults stay wired up through their own
                   * keyboard_lut entries, so both schemes work
                   * simultaneously without one suppressing the
                   * other. */
                  {
                     int sec = 0;
                     switch (keyboard_lut[i][0])
                     {
                        case RETROK_w: sec = key_up;          break;
                        case RETROK_s: sec = key_down;        break;
                        case RETROK_a: sec = key_strafeleft;  break;
                        case RETROK_d: sec = key_straferight; break;
                        default: break;
                     }
                     if (sec)
                     {
                        event_t e2;
                        e2.type  = event.type;
                        e2.data1 = sec;
                        e2.data2 = 0;
                        e2.data3 = 0;
                        D_PostEvent(&e2);
                     }
                  }
               }

               old_input_kb[i] = new_input_kb[i];
            }
         }
         break;
      }
   }

   if (mouse_on || doom_devices[0] == RETRO_DEVICE_KEYBOARD)
   {
      /* Mouse Input */
      static bool new_input_mw[2];

      event_t event_mouse = {0};
      event_mouse.type = ev_mouse;

      mx = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
      my = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);

      if (mx || my)
      {
         event_mouse.data2 = mx * 4;
         event_mouse.data3 = my * 4;
      }

      if (input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT))
         event_mouse.data1 = 1;
      if (input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT))
         event_mouse.data1 = 2;
      if (input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT) &&
            input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT))
         event_mouse.data1 = 3;

      D_PostEvent(&event_mouse);

      /* Mouse Wheel */

      for (i = 0; i < 2; i++)
      {
         event_t event_mw = {0};
         if (i == 0)
            new_input_mw[i] = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELUP);
         if (i == 1)
            new_input_mw[i] = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_WHEELDOWN);

         if (new_input_mw[i] && !old_input_mw[i])
         {
            event_mw.type = ev_keydown;
            event_mw.data1 = *((menuactive)? mw_lut[i].menukey : mw_lut[i].gamekey);
         }

         if (!new_input_mw[i] && old_input_mw[i])
         {
            event_mw.type = ev_keyup;
            event_mw.data1 = *((menuactive)? mw_lut[i].menukey : mw_lut[i].gamekey);
         }

         if (event_mw.type == ev_keydown || event_mw.type == ev_keyup)
            D_PostEvent(&event_mw);

         old_input_mw[i] = new_input_mw[i];
      }

   }
}

void I_StartTic(void)
{
   if (!input_poll_cb)
      return;
   input_poll_cb();
   process_input();
}

/* Map render_aspect (0=4:3 1=16:9 2=16:10 3=32:9) to a buffer width
 * for the current 4:3 base width.  Width scales as ratio/(4:3) and is
 * rounded DOWN to a multiple of 4, then clamped to MAX_SCREENWIDTH.
 * The multiple-of-4 requirement is hard: the software column drawer
 * batches four columns and quad-flushes them (R_FlushQuad16 writes
 * dest[0..3] per row), so a viewwidth that isn't a multiple of 4
 * makes the final batch write past the view edge and corrupts memory.
 * Every stock 4:3 resolution width is already a multiple of 4, so the
 * widened width must preserve that.  At 4:3 this returns
 * base_width_43 unchanged. */
static int I_AspectWidthFor(int idx)
{
   /* ratio = num/den, expressed against a 4:3 reference. */
   static const int num[5] = { 4, 16, 16, 32, 64 };
   static const int den[5] = { 3,  9, 10,  9, 27 };
   int w;

   if (idx < 0 || idx > 4)
      idx = 0;

   /* base_width_43 corresponds to 4:3, i.e. (height*4/3).  Scale to
    * the target ratio: w = base_width_43 * (num/den) / (4/3). */
   w = (int)(((int64_t)base_width_43 * num[idx] * 3) / (den[idx] * 4));

   w &= ~3; /* MUST be a multiple of 4 for the quad-column drawer */

   if (w < base_width_43)
      w = base_width_43;
   if (w > MAX_SCREENWIDTH)
      w = MAX_SCREENWIDTH;

   return w;
}

static int I_AspectWidth(void)
{
   return I_AspectWidthFor(render_aspect);
}

/* Widest buffer width the Aspect Ratio selector can reach this session.
 * The resolution option is restart-only, so base_width_43 is fixed once
 * update_variables(true) has run and only render_aspect moves at
 * runtime -- this bounds every width I_AspectWidth can return. */
int I_MaxAspectWidth(void)
{
   int i;
   int max = base_width_43;

   for (i = 0; i < 5; i++)
   {
      int w = I_AspectWidthFor(i);
      if (w > max)
         max = w;
   }

   return max;
}

static void I_UpdateVideoMode(void)
{
   R_FilterInit();
   V_DestroyTrueColorPalette();
   V_FreeScreens();

   I_SetRes();

   screens[0].not_on_heap = true;
   screens[0].data = (unsigned char *)screen_buf;

   V_AllocScreens();

   /* The screens are new memory, so anything caching what was drawn
    * into them has to stretch again. */
   ST_InvalidateBackground();

   R_InitBuffer(SCREENWIDTH, SCREENHEIGHT);
}

/* Is a melt close enough to be worth carrying a start screen for?
 *
 * TryRunTics steps at most one G_Ticker per retro_run, so the gamestate
 * flip that makes the next frame melt is processed from a gameaction that
 * is already pending by the time this frame finishes -- or from the
 * advancedemo step, which sets one before the ticker runs.  Reading those
 * here therefore sees every transition one frame ahead of the melt that
 * follows it, which is exactly the frame whose pixels the melt wants.
 *
 * A few frames of hold follow each trigger so a transition that settles
 * over more than one ticker still finds its source, and I_WipeSourceValid
 * keeps a miss from melting stale pixels.  Snapshotting a frame nothing
 * ends up asking for costs one copy; that is the cheap direction. */
static int I_WipeSnapshotWanted(void)
{
   if (   gameaction != ga_nothing
       || advancedemo
       || gamestate  != wipegamestate
         /* its text can end, and with it the drawing, on any tic */
       || (hexen && gamestate == GS_INTERMISSION))
      wipe_src_hold = 3;
   else if (wipe_src_hold > 0)
      wipe_src_hold--;

   return wipe_src_hold > 0;
}

/* Does screen_buf hold the last presented frame?  Always true while the
 * renderer draws into it; under direct render, true only on the frames
 * the snapshot above was taken.  D_Display asks before starting a melt
 * and draws the transition plainly when the answer is no, which is the
 * right failure: a missing melt reads as a cut, melting from a frame the
 * player never saw reads as corruption. */
dbool I_WipeSourceValid(void)
{
   if (hw_active)
      return HW_WipeReady() ? true : false;
   return wipe_src_valid ? true : false;
}

void I_RepeatFrame(void)
{
   bool dupes = false;
   if (!video_cb || !in_retro_run)
      return;
   if (hw_active)
      video_cb(NULL, SCREENWIDTH * hw_scale_option, SCREENHEIGHT * hw_scale_option, 0);
   else if (environ_cb(RETRO_ENVIRONMENT_GET_CAN_DUPE, &dupes) && dupes)
      video_cb(NULL, SCREENWIDTH, SCREENHEIGHT, SCREENPITCH);
   else
      video_cb(screen_buf, SCREENWIDTH, SCREENHEIGHT, SCREENPITCH);
}

void I_FinishUpdate (void)
{
   /* The refresh callback belongs to retro_run.  Startup advances
    * tics without drawing, so nothing should reach here outside a
    * run; the gate keeps that true for any path that grows a
    * D_Display call later. */
   if (!video_cb || !in_retro_run)
     return;

   if (hw_active)
   {
      unsigned w = 0, h = 0;
      /* only OpenGL copies for this, and there a copy more in a menu or
       * between levels is no loss: under run-ahead a transition begun
       * there can come with no frame's notice */
      HW_GrabStart(I_WipeSnapshotWanted() || menuactive != mnact_inactive
            || gamestate != GS_LEVEL);
      if (HW_FinishFrame(screen_buf, SCREENWIDTH, SCREENHEIGHT, SCREENPITCH, &w, &h))
         video_cb(RETRO_HW_FRAME_BUFFER_VALID, w, h, 0);
      else
         video_cb(NULL, SCREENWIDTH * hw_scale_option, SCREENHEIGHT * hw_scale_option, 0);
      return;
   }

   if (direct_fb_data)
   {
      /* Issue #183: the melt's start screen is the previously presented
       * frame, and under direct render the renderer wrote that frame into
       * a frontend buffer which is invalid once retro_run returns, so it
       * is snapshotted into the persistent screen_buf.  D_Display's
       * wipe_StartScreen runs BEFORE the next I_StartDisplay rebinds
       * screens[0] to a fresh frontend FB; at that point screens[0].data
       * is screen_buf, so capturing from there gives the melt the right
       * source.
       *
       * The snapshot MUST happen before video_cb.  Here the mapping is
       * provably live (the renderer just wrote the frame through it);
       * after video_cb it may not be.  RetroArch's Vulkan driver services
       * deferred swapchain work inside the frame call (vulkan_frame ->
       * vulkan_check_swapchain -> vulkan_deinit_textures), which unmaps
       * and frees the per-frame staging texture backing this very pointer
       * whenever a resize / swapchain invalidation is pending (rotation,
       * split view, menu driver churn).  Desktop drivers typically keep
       * the freed suballocation's pages resident so a stale read only
       * returns garbage, but MoltenVK backs each VkDeviceMemory with its
       * own MTLBuffer and vkFreeMemory really unmaps: reading
       * direct_fb_data after video_cb segfaults inside memcpy on iOS
       * (five identical TestFlight crash reports, _platform_memmove
       * reading SCREENPITCH*SCREENHEIGHT = 0x1f400 bytes from an unmapped
       * source under retro_run).
       *
       * Cost when taken: one read + one write of SCREENPITCH*SCREENHEIGHT
       * bytes, 128 KB at 320x200 RGB565 and 16 MB at 2560x1600 in a
       * 32-bit format, and the read side comes out of whatever memory the
       * frontend handed back.  I_WipeSnapshotWanted keeps that off the
       * frames where no melt can follow. */
      if (I_WipeSnapshotWanted())
      {
         memcpy(screen_buf, direct_fb_data,
                SCREENPITCH * SCREENHEIGHT);
         wipe_src_valid = 1;
      }
      else
         wipe_src_valid = 0;
      /* Direct-render: the renderer wrote pixels straight into
       * the frontend's buffer in place; just hand it back.  Per
       * libretro.h the pointer must match exactly what
       * GET_CURRENT_SOFTWARE_FRAMEBUFFER returned, hence the
       * stored pitch / pointer rather than recomputing.  This is
       * the last touch of direct_fb_data this frame. */
      video_cb(direct_fb_data, SCREENWIDTH, SCREENHEIGHT,
               direct_fb_pitch);
      direct_fb_data  = NULL;
      direct_fb_pitch = 0;
      /* Restore screens[0] / drawvars to the heap fallback so any
       * code path that touches screens[0] outside retro_run sees a
       * stable buffer (the libretro contract is that the SW FB
       * pointer is invalid after retro_run returns). */
      screens[0].data        = (unsigned char *)screen_buf;
      drawvars.short_topleft = (unsigned short *)screen_buf;
      drawvars.int_topleft   = (unsigned int   *)screen_buf;
      return;
   }

   /* Fallback path: frontend doesn't support the SW FB API, or
    * returned a non-RGB565 buffer or a mismatched pitch this
    * frame.  Hand video_cb our heap buffer; the frontend will
    * copy/convert internally.  screen_buf is the render target
    * here, so it holds this frame the moment it is presented and
    * a melt starting next frame needs no snapshot at all. */
   wipe_src_valid = 1;
   video_cb(screen_buf, SCREENWIDTH, SCREENHEIGHT, SCREENPITCH);
}

void I_SetPalette(int pal) { }

/* Guards the one-time video mode setup.  V_FreeScreens and
 * V_DestroyTrueColorPalette run at session teardown, so the flag is
 * cleared there and each session builds its own screens and palette. */
static int graphics_initialized = 0;

void I_InitGraphicsShutdown(void)
{
   graphics_initialized = 0;
}

void I_InitGraphics(void)
{
   if (!graphics_initialized)
   {
      graphics_initialized = 1;

      /* Set the video mode */
      I_UpdateVideoMode();
   }
}


void I_SetRes(void)
{
   int i;

   for (i=0; i<3; i++)
      screens[i].height = SCREENHEIGHT;

   /* The BG offscreen screen caches the status-bar background. The Doom bar
    * is ST_HEIGHT (32) rows; the Heretic bar is taller (42 rows, y 158..199),
    * so size BG for the larger of the two scaled heights. */
   screens[4].height = (ST_SCALED_HEIGHT+1);
   {
      int heretic_bar_scaled = (42 * SCREENHEIGHT) / 200 + 1;
      if (heretic_bar_scaled > screens[4].height)
         screens[4].height = heretic_bar_scaled;
   }
}

/* Aspect-ratio changes must NOT rebuild the framebuffer from inside
 * the menu callback: that path runs in the middle of D_DoomLoop, so
 * freeing/reallocating screens[] there leaves the renderer's cached
 * topleft pointers dangling and corrupts the very next frame (the
 * BSP traversal reads trampled seg data and segfaults).  Instead the
 * menu just flags the change; retro_run applies it at a safe point
 * before D_DoomLoop, when no render is in flight. */

void I_SetAspectRatio(void)
{
   aspect_change_pending = true;
}

/* Perform the deferred aspect-ratio change.  Called only from a safe
 * point in retro_run (no active render, no live cached pointers).
 * screen_buf is allocated once at the session's worst-case widescreen
 * size so widening never reallocates it.  We update SCREENWIDTH /
 * SCREENPITCH, rebuild the video mode, request a view-size recalc (the
 * renderer derives the widened FOV from the new dimensions) and push
 * the new geometry to the frontend -- softly when it still fits the
 * advertised cap, via a full av_info renegotiation when it does not. */
static void I_ApplyAspectRatio(void)
{
   extern int screenblocks;
   int new_width;

   aspect_change_pending = false;

   new_width = I_AspectWidth();
   if (new_width == SCREENWIDTH)
      return;

   SCREENWIDTH = new_width;
   SCREENPITCH = (SCREENWIDTH * SURFACE_PIXEL_DEPTH);

   I_UpdateVideoMode();
   R_SetViewSize(screenblocks);

   /* I_UpdateVideoMode -> V_DestroyTrueColorPalette frees the 16-bit
    * palette and leaves V_Palette16 NULL.  At startup the subsequent
    * V_SetPalette rebuilds it, but on a runtime aspect change nothing
    * else does, so the next R_RenderPlayerView dereferences a NULL
    * V_Palette16 in the column/span drawers.  Rebuild it here from the
    * current palette index. */
   if (W_CheckNumForName("PLAYPAL") >= 0)
      V_UpdateTrueColorPalette();

   /* Both SET_GEOMETRY and SET_SYSTEM_AV_INFO may only be called from
    * within retro_run().  At load (before the main loop) we skip both:
    * retro_get_system_av_info already reports the correct geometry. */
   if (environ_cb && in_retro_run)
   {
      if ((unsigned)SCREENWIDTH > advertised_max_width)
      {
         /* Widening past the cap the frontend was given.  SET_GEOMETRY
          * cannot raise max_width -- libretro.h defines it as the soft
          * variant that leaves the video driver alone, which is exactly
          * why it cannot resize buffers the driver sized from the cap.
          * Renegotiate the whole av_info instead; retro_get_system_av_info
          * republishes the cap at the new width. */
         struct retro_system_av_info info;
         retro_get_system_av_info(&info);
         environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);
      }
      else
      {
         /* Narrowing, or widening within the cap: the soft path, no video
          * driver reinit. */
         struct retro_game_geometry geom;
         geom.base_width   = SCREENWIDTH;
         geom.base_height  = SCREENHEIGHT;
         geom.max_width    = advertised_max_width;
         geom.max_height   = advertised_max_height;
         switch (render_aspect)
         {
            case 1:  geom.aspect_ratio = 16.0f / 9.0f;  break;
            case 2:  geom.aspect_ratio = 16.0f / 10.0f; break;
            case 3:  geom.aspect_ratio = 32.0f / 9.0f;  break;
            case 4:  geom.aspect_ratio = 64.0f / 27.0f; break;
            default: geom.aspect_ratio = 4.0f / 3.0f;   break;
         }
         environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geom);
      }
   }
}

/* i_system - i_main */

static dbool   InDisplay = false;

dbool   I_StartDisplay(void)
{
   struct retro_framebuffer fb;

   if (InDisplay)
      return false;

   InDisplay = true;

   /* Direct-render acquisition.  libretro.h: the buffer returned
    * from GET_CURRENT_SOFTWARE_FRAMEBUFFER is valid only until
    * retro_run returns, so do this once per frame and unbind in
    * I_FinishUpdate.  The in_retro_run gate keeps the request
    * inside the window where the frontend guarantees a buffer. */
   direct_fb_data  = NULL;
   direct_fb_pitch = 0;

   if (in_retro_run && environ_cb && !hw_active)
   {
      fb.data         = NULL;
      fb.width        = SCREENWIDTH;
      fb.height       = SCREENHEIGHT;
      fb.pitch        = 0;
      fb.format       = (vid_mode == VID_MODEHDR10)
                        ? RETRO_PIXEL_FORMAT_HDR10_2101010
                        : (vid_mode == VID_MODE8888)
                          ? RETRO_PIXEL_FORMAT_XRGB8888
                          : RETRO_PIXEL_FORMAT_RGB565;
      /* WRITE for the renderer, READ for the wipe snapshot in
       * I_FinishUpdate (memcpy back into screen_buf).  Frontends
       * may use the READ bit to prefer host-cached memory. */
      fb.access_flags = RETRO_MEMORY_ACCESS_WRITE
                      | RETRO_MEMORY_ACCESS_READ;
      fb.memory_flags = 0;

      {
      const enum retro_pixel_format want_fmt = fb.format;
      if (environ_cb(RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER,
                     &fb)
            && fb.data
            && fb.format == want_fmt
            && fb.pitch  == (size_t)SCREENPITCH)
      {
         /* Repoint screens[0] and the renderer's cached top-left
          * pointers (latched at R_InitBuffer time) at the
          * frontend buffer.  Every column/span drawer reads
          * drawvars.short_topleft, so without re-latching here
          * the renderer would keep writing to screen_buf and we
          * would gain nothing.
          *
          * Pitch must match exactly -- the renderer treats
          * SURFACE_SHORT_PITCH (= SCREENWIDTH) as a global
          * constant, so a mismatched-pitch buffer cannot be
          * direct-rendered without a much larger refactor.  When
          * pitch differs we fall through to the heap path, and
          * I_FinishUpdate hands the frontend screen_buf for it
          * to copy into the differently-strided destination
          * itself.
          *
          * Format must match the one we negotiated -- frontends
          * are allowed to return a different format than
          * SET_PIXEL_FORMAT settled on, e.g. when running with a
          * HW backend that needs an internal conversion stage.
          * We can only direct-render when the formats agree. */
         direct_fb_data         = (unsigned char *)fb.data;
         direct_fb_pitch        = (unsigned int)fb.pitch;
         screens[0].data        = direct_fb_data;
         drawvars.short_topleft = (unsigned short *)direct_fb_data;
         drawvars.int_topleft   = (unsigned int   *)direct_fb_data;

         if (!sw_fb_checked && log_cb)
         {
            log_cb(RETRO_LOG_INFO,
                  "Software framebuffer acquired"
                  " (pitch: %u, direct render).\n",
                  (unsigned)fb.pitch);
            sw_fb_checked = true;
            have_sw_fb    = true;
         }
      }
      }
   }

   return true;
}

void I_EndDisplay(void)
{
   InDisplay = false;
}

#ifdef PRBOOM_SERVER

/* cphipps - I_SigString
* Returns a string describing a signal number
*/
const char* I_SigString(char* buf, size_t sz, int signum)
{
   snprintf(buf,sz,"signal %d",signum);
   return buf;
}

#else

const char *I_DoomExeDir(void)
{
   return g_save_dir;
}

/*
* HasTrailingSlash
*
* cphipps - simple test for trailing slash on dir names
*/
dbool HasTrailingSlash(const char* dn)
{
  size_t dn_len = dn ? strlen(dn) : 0;
  if (!dn_len)
     return false;
  return (dn[dn_len - 1] == '/') || (dn[dn_len - 1] == '\\');
}

/*
 * I_FindFile
 **
 * Given a file name, search for it in g_wad_dir first, then the system folder
 * and then scan the parent folders of g_wad_dir.
 */
int I_SearchDir(int index, char *out, size_t len)
{
   const char *system_dir = NULL;

   if (index == 0)
   {
      if (!g_wad_dir[0] || strlen(g_wad_dir) + 1 > len)
         return 0;
      strcpy(out, g_wad_dir);
      return 1;
   }
   if (index > 2
         || !environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_dir)
         || !system_dir || !system_dir[0]
         || strlen(system_dir) + 8 > len)
      return 0;
   if (index == 1)
      sprintf(out, "%s%c%s", system_dir, DIR_SLASH, "prboom");
   else
      strcpy(out, system_dir);
   return 1;
}

char* I_FindFile(const char* wfname, const char* ext)
{
   char *p, *dir, *system_dir, *prboom_system_dir;
   int i;

   /* If the caller hands us an already-absolute path, don't prepend
    * a search dir to it.  FindFileInDir would otherwise stitch
    * `g_wad_dir + '/' + '/abs/path/to/file'` and the result wouldn't
    * exist.  This matters for m3u playlist support (issue #196):
    * the playlist parser resolves each entry to an absolute path
    * relative to the m3u file's directory and hands those paths to
    * the engine via -iwad / -file, and the engine's FindIWADFile
    * routes them through I_FindFile when it locates the IWAD.
    * Mirror what FindFileInDir does with the optional extension:
    * append `ext` if supplied. */
   /* The same holds for a relative path that already names its folder
    * ("nerve/doom2.wad" when content was loaded as nerve/nerve.wad from
    * the command line): it is relative to the working directory, and
    * prefixing g_wad_dir ("nerve") doubles the folder. */
   if (W_DiscWad(wfname, NULL))
      return strdup(wfname);
   if (wfname && (wfname[0] == '/' || wfname[0] == '\\' ||
                  (wfname[0] && wfname[1] == ':') ||
                  strchr(wfname, '/') || strchr(wfname, '\\')))
   {
      size_t need = strlen(wfname) + (ext ? strlen(ext) : 0) + 1;
      char *abs = malloc(need);
      if (abs)
      {
         strcpy(abs, wfname);
         if (ext && ext[0] != '\0')
            strcat(abs, ext);
         if (path_is_valid(abs))
         {
            if (log_cb)
               log_cb(RETRO_LOG_DEBUG, "I_FindFile: using path as given %s\n", abs);
            return abs;
         }
         free(abs);
      }
      /* Absolute path didn't resolve; fall through to the relative
       * search.  Almost certain to fail too, but symmetry with the
       * existing not-found behaviour keeps the diagnostics
       * unsurprising. */
   }

   // First, check on WAD directory
   if ((p = FindFileInDir(g_wad_dir, wfname, ext)) == NULL)
   {
     // Then check on system dir (both under prboom subfolder and directly)
     environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_dir);
     if (system_dir && (prboom_system_dir = malloc(strlen(system_dir) + 8)))
     {
        sprintf(prboom_system_dir, "%s%c%s", system_dir, DIR_SLASH, "prboom");
        p = FindFileInDir(prboom_system_dir, wfname, ext);
        free(prboom_system_dir);
        prboom_system_dir = NULL;
        if (!p)
           p = FindFileInDir(system_dir, wfname, ext);
     }

     // If not found, check on parent folders recursively (if configured to do so)
     if (!p && find_recursive_on)
     {
        if ((dir = malloc(strlen(g_wad_dir) + 1)) != NULL)
        {
           strcpy(dir, g_wad_dir);
           for (i = strlen(dir)-1; i > 1; dir[i--] = '\0')
           {
              if((dir[i] == '/' || dir[i] == '\\')
                    && dir[i-1] != dir[i])
              {
                 dir[i] = '\0'; // remove leading slash
                 p = FindFileInDir(dir, wfname, ext);
                 if(p != NULL)
                    break;
              }
           }
           free(dir);
        }
     }
   }
   return p;
}

#endif


void I_Init(void)
{
   int i;

   if (!nosfxparm)
      I_InitSound();

   if (!nomusicparm)
     I_InitMusic();

   for (i = 0; i < MAX_PADS; i++)
      doom_devices[i] = RETRO_DEVICE_JOYPAD;

   R_InitInterpolation();
}

void R_InitInterpolation(void)
{
  /* Remembers the rate last reported so a sample-rate-only change
   * (fps unchanged) still pushes SET_SYSTEM_AV_INFO.  Initialised to 0 so the first call always
   * takes the update path. */
  static double last_sample_rate = 0.0;
  struct retro_system_av_info info;
  retro_get_system_av_info(&info);
  if(tic_vars.fps != info.timing.fps || last_sample_rate != info.timing.sample_rate)
  {
     // Only update av_info if changed and it's not the first run
     if(tic_vars.fps)
        environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &info);

     tic_vars.fps = info.timing.fps;
     tic_vars.frac_step = FRACUNIT * TICRATE / tic_vars.fps;
     last_sample_rate = info.timing.sample_rate;

     if (log_cb)
        log_cb(RETRO_LOG_DEBUG, "R_InitInterpolation: Framerate set to %.2f FPS\n", info.timing.fps);
  }
  tic_vars.frac = FRACUNIT;
}

int lprintf(OutputLevels pri, const char *s, ...)
{
  va_list v;
  char msg[MAX_LOG_MESSAGE_SIZE];

  if (!log_cb)
     return 0;

  va_start(v,s);
#ifdef HAVE_VSNPRINTF
  vsnprintf(msg,sizeof(msg),s,v);
#else
  vsprintf(msg,s,v);
#endif
  va_end(v);

  if (log_cb)
  {
     enum retro_log_level lvl;
     switch(pri)
     {
        case LO_DEBUG:   
           lvl = RETRO_LOG_DEBUG;
           break;
        case LO_CONFIRM:
        case LO_INFO:
           lvl = RETRO_LOG_INFO;
           break;
        case LO_WARN:
           lvl = RETRO_LOG_WARN;
           break;
        case LO_ERROR:
        case LO_FATAL:
        default:
           lvl = RETRO_LOG_ERROR;
           break;
     }

     log_cb(lvl, "%s", msg);
  }

  return 0;
}
