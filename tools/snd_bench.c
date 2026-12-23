/* snd_bench.c -- the mixer's kernel against the per-sample loop it
 * replaced (int16 sources, 16.16 step, 7 bit volume, clamp per sample).
 *
 *   cc -O2 -Ilibretro -o snd_bench tools/snd_bench.c -lm && ./snd_bench
 *
 * Prints ns per output frame for 1, 8 and 32 voices of 11025 Hz sound in
 * a 44100 Hz mix of 735-frame frames.  Counts loops, reads no clock of
 * the core's: the timing is the host's clock(), in a tool.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include "snd_mix.h"

#define FRAMES 735
#define SRC    11025
#define RUNS   20000

typedef struct
{
   int16_t *cur;
   unsigned frac, step_fx;
   int leftvol, rightvol;
} old_voice;

static int16_t       src16[SRC + 2];
static unsigned char src8[SRC + 2];
static int16_t       out16[FRAMES * 2];
static float         mix[(FRAMES + SNDK_LOOK_MAX) * 2];

static void old_frame(old_voice *v, int n)
{
   int f, j;
   int16_t *out = out16;
   memset(out16, 0, sizeof(out16));
   for (f = 0; f < FRAMES; f++)
   {
      int dl = out[0], dr = out[1];
      for (j = 0; j < n; j++)
      {
         old_voice *c = &v[j];
         int a = c->cur[0];
         int s = a + ((((int)c->cur[1] - a) * (int)(c->frac >> 1)) >> 15);
         c->frac += c->step_fx;
         c->cur  += c->frac >> 16;
         c->frac &= 0xffff;
         dl += (s * c->leftvol) >> 7;
         dr += (s * c->rightvol) >> 7;
      }
      out[0] = (int16_t)(dl > 0x7fff ? 0x7fff : (dl < -0x8000 ? -0x8000 : dl));
      out[1] = (int16_t)(dr > 0x7fff ? 0x7fff : (dr < -0x8000 ? -0x8000 : dr));
      out += 2;
   }
}

int main(void)
{
   static const int counts[] = { 1, 8, 32 };
   static old_voice ov[32];
   static sndk_limit_t lm;
   sndk_dither_t dither;
   unsigned c;
   int i, r, ramp, as_float;
   volatile int sink = 0;

   sndk_dither_init(&dither);
   for (i = 0; i < SRC + 2; i++)
   {
      src8[i]  = (unsigned char)(128 + ((i * 37) % 120) - 60);
      src16[i] = (int16_t)((src8[i] - 128) * 256);
   }
   for (c = 0; c < 3; c++)
   {
      int n = counts[c];
      clock_t t0 = clock();
      double  ns;
      for (r = 0; r < RUNS; r++)
      {
         for (i = 0; i < n; i++)
         {
            ov[i].cur = src16 + i * 16; ov[i].frac = 0;
            ov[i].step_fx = 0x4000; ov[i].leftvol = 5 + i; ov[i].rightvol = 9;
         }
         old_frame(ov, n);
         sink += out16[100];
      }
      ns = (double)(clock() - t0) * 1e9 / CLOCKS_PER_SEC / RUNS / FRAMES;
      printf("old  %2d voices, s16 out          : %6.2f ns/frame\n", n, ns);

      for (ramp = 0; ramp < 2; ramp++)
      {
         for (as_float = 0; as_float < 2; as_float++)
         {
            sndk_limit_init(&lm, 44, 0.0001f);
            memset(mix, 0, sizeof(mix));
            t0 = clock();
            for (r = 0; r < RUNS; r++)
            {
               float *m = mix + 44 * 2;
               memset(m, 0, sizeof(float) * FRAMES * 2);
               for (i = 0; i < n; i++)
               {
                  uint32_t idx = (uint32_t)i * 16, frac = 0;
                  float l = (float)(5 + i) / 16384.0f, rr = 9.0f / 16384.0f;
                  float d = ramp ? 1e-9f : 0.0f;
                  sndk_mix_u8(src8, &idx, &frac, 0, 0x40000000u, m, FRAMES,
                        &l, &rr, d, -d);
               }
               sndk_limit(&lm, mix, FRAMES);
               if (!as_float)
                  sndk_to_s16(mix, out16, FRAMES * 2, &dither);
               sink += (int)(mix[200] * 1000.0f) + out16[100];
               memmove(mix, mix + FRAMES * 2, sizeof(float) * 44 * 2);
            }
            ns = (double)(clock() - t0) * 1e9 / CLOCKS_PER_SEC / RUNS / FRAMES;
            printf("new  %2d voices, %s out, %s: %6.2f ns/frame\n", n,
                  as_float ? "float" : "s16  ", ramp ? "moving gains" : "steady gains", ns);
         }
      }
   }
   return sink == 12345;
}
