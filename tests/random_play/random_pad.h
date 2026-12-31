/* A gamepad with two sticks in the hands of no one: what random_play_test and
 * hw_host's random= press. The same seed presses the same. */
#ifndef RANDOM_PAD_H
#define RANDOM_PAD_H

#include <stdint.h>
#include <string.h>
#include "libretro.h"

static unsigned random_seed;
static unsigned random_now;             /* what is held: of a pad, as the seed is */

static unsigned random_below(unsigned n)
{
   random_seed = random_seed * 1103515245u + 12345u;
   return ((random_seed >> 16) & 0x7fff) % n;
}

static int random_tilt(void) { return ((int)random_below(3) - 1) * 0x7fff; }

/* to be asked for each frame in turn; stick is the left one's x and y, then
 * the right one's */
static void random_pad(unsigned frame, int inventory, unsigned *held, int stick[4])
{
   static const unsigned some[] = {
      RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y,
      RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2,
      RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN,
      RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
      /* the inventory of Heretic and Hexen; a quick save in Doom, whose menu
       * would have the rest of the run */
      RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R };
   static const unsigned count = sizeof(some) / sizeof(some[0]);
   unsigned i;

   if (frame % 11 == 0)
   {
      random_now = 0;
      for (i = 0; i < (inventory ? count : count - 2); i++)
         if (random_below(6) == 0)
            random_now |= 1u << some[i];
      if (random_below(40) == 0)
         random_now |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
      stick[0] = random_tilt() / 2;
      stick[1] = random_below(4) ? -0x7fff : random_tilt();
      stick[2] = random_below(2) ? 0 : random_tilt() / 2;
      stick[3] = random_below(3) ? 0 : random_tilt() / 2;
   }
   *held = frame % 11 < 8 ? random_now : 0;
}

#ifndef RANDOM_PAD_ONLY
/* the core's options that count while it runs, with what they may be */
static struct { const char *key, *value[7]; unsigned now; } random_options[] = {
   /* these two for the next game that is loaded */
   { "prboom-color_format", { "16bits", "24bits (truecolor)", "30bits (HDR)" }, 0 },
   { "prboom-resolution", { "320x200", "640x400", "960x600" }, 0 },
   { "prboom-render_threads", { "OFF", "2", "4", "8" }, 0 },
   { "prboom-mouse_on", { "disabled", "enabled" }, 0 },
   { "prboom-wall_decals", { "enabled", "disabled" }, 0 },
   { "prboom-dynlight_wall_falloff", { "enabled", "disabled" }, 0 },
   { "prboom-rumble", { "disabled", "enabled" }, 0 },
   { "prboom-analog_deadzone", { "15", "0", "30" }, 0 },
   { "prboom-sound_samplerate", { "44100", "auto", "32000", "48000", "96000" }, 0 } };
#define RANDOM_OPTIONS (sizeof(random_options) / sizeof(random_options[0]))

/* what one is now, NULL for another */
static const char *random_option(const char *key)
{
   unsigned i;
   for (i = 0; i < RANDOM_OPTIONS; i++)
      if (!strcmp(key, random_options[i].key))
         return random_options[i].value[random_options[i].now];
   return NULL;
}

static void random_change(void)
{
   const unsigned i = random_below(RANDOM_OPTIONS);
   unsigned n = 0;
   while (n < 7 && random_options[i].value[n])
      n++;
   random_options[i].now = random_below(n);
}

/* The frames that are for the game's menus, and a press at a time as they
 * take them. */
#define RANDOM_IN_MENU(frame) ((frame) % 600 >= 300 && (frame) % 600 < 540)
#define RANDOM_PRESS(id) (1u << RETRO_DEVICE_ID_JOYPAD_##id)
static void random_menu(unsigned frame, unsigned *held, int stick[4])
{
   static const unsigned way[] = { RANDOM_PRESS(UP), RANDOM_PRESS(DOWN), RANDOM_PRESS(DOWN), RANDOM_PRESS(DOWN),
      RANDOM_PRESS(LEFT), RANDOM_PRESS(RIGHT), RANDOM_PRESS(RIGHT), RANDOM_PRESS(A), RANDOM_PRESS(A), RANDOM_PRESS(A), RANDOM_PRESS(B) };
   static unsigned now;
   const unsigned at = frame % 600 - 300;
   /* a new game every other time, as one may have been ended; and out of the
    * menus again at the end */
   if (at % 6 == 0)
      now = at == 0 ? RANDOM_PRESS(START) : at >= 180 ? RANDOM_PRESS(B)
         : at < 24 && frame / 600 % 2 ? RANDOM_PRESS(A) : way[random_below(sizeof(way) / sizeof(way[0]))];
   *held = at % 6 < 3 ? now : 0;
   memset(stick, 0, 4 * sizeof(*stick));
}

#endif

#endif
