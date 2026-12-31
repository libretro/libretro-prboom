/* A gamepad with two sticks in the hands of no one: what random_play_test and
 * hw_host's random= press. The same seed presses the same. */
#ifndef RANDOM_PAD_H
#define RANDOM_PAD_H

#include <stdint.h>
#include "libretro.h"

static unsigned random_seed;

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
   static unsigned now;
   unsigned i;

   if (frame % 11 == 0)
   {
      now = 0;
      for (i = 0; i < (inventory ? count : count - 2); i++)
         if (random_below(6) == 0)
            now |= 1u << some[i];
      if (random_below(40) == 0)
         now |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
      stick[0] = random_tilt() / 2;
      stick[1] = random_below(4) ? -0x7fff : random_tilt();
      stick[2] = random_below(2) ? 0 : random_tilt() / 2;
      stick[3] = random_below(3) ? 0 : random_tilt() / 2;
   }
   *held = frame % 11 < 8 ? now : 0;
}

#endif
