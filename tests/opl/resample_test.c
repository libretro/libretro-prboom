/* resample_test.c: what makes the music chip's sound the frontend's rate.
 * The filter has to add up to the same number, to the last bit, as its taps
 * do in four plain sums; and a song is the same however many frames it is
 * asked for at a time, in floats and, rounded, in 16 bit.
 *
 * src/opl.c is included, for what is static there. */
#include <stdio.h>

#include "opl.c"
#include "lprintf.h"

int mus_opl_gain = 50;

int lprintf(OutputLevels pri, const char *fmt, ...)
{
   (void)pri;
   (void)fmt;
   return 0;
}

#define FRAMES 60000

static float   whole[FRAMES * 2], parts[FRAMES * 2];
static int16_t words[FRAMES * 2];

static uint32_t seed;
static unsigned rnd(unsigned n)
{
   seed = seed * 1103515245u + 12345u;
   return ((seed >> 16) & 0x7fff) % n;
}

static int start(unsigned rate)
{
   static const unsigned char notes[][2] = {
      { 0x20, 0x21 }, { 0x40, 0x10 }, { 0x60, 0xf1 }, { 0x80, 0x33 },
      { 0x23, 0x01 }, { 0x43, 0x00 }, { 0x63, 0xf2 }, { 0x83, 0x24 },
      { 0xc0, 0x06 }, { 0xa0, 0x57 }, { 0xb0, 0x31 },
      { 0x21, 0xe2 }, { 0x41, 0x08 }, { 0x61, 0xf4 }, { 0x81, 0x15 },
      { 0x24, 0x22 }, { 0x44, 0x02 }, { 0x64, 0xc1 }, { 0x84, 0x36 },
      { 0xc1, 0x01 }, { 0xa1, 0x98 }, { 0xb1, 0x2d } };
   unsigned i;
   if (!OPL_Init(rate))
      return 0;
   OPL_FlushResampler();
   for (i = 0; i < sizeof(notes) / sizeof(notes[0]); i++)
   {
      OPL_WritePort(OPL_REGISTER_PORT, notes[i][0]);
      OPL_WritePort(OPL_DATA_PORT, notes[i][1]);
   }
   return 1;
}

static float plain(uint32_t frac)
{
   const float *k = opl_rs_tab[(frac >> OPL_RS_PSHIFT) & (OPL_RS_NP - 1)];
   const float *s = opl_fsrc + opl_nsrc_pos + (int)(frac >> 16);
   float a[4];
   int   t;
   a[0] = a[1] = a[2] = a[3] = 0.0f;
   for (t = 0; t < OPL_RS_NTAPS; t++)
      a[t & 3] += s[t] * k[t];
   return (a[0] + a[1]) + (a[2] + a[3]);
}

int main(void)
{
   static const unsigned rates[] = { 11025, 32000, 44100, 48000, 49716, 96000 };
   unsigned r, i, at, n;

   for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
   {
      float peak = 0.0f;
      seed = r + 1;

      if (!start(rates[r]))
         return 1;
      OPL_Render_Samples_Float(whole, FRAMES);
      for (i = 0; i < FRAMES * 2; i++)
         if (whole[i] > peak)
            peak = whole[i];
      if (peak < 0.01f)
      {
         printf("FAIL: nothing is heard at %u Hz\n", rates[r]);
         return 1;
      }
#if !defined(__i386__) || defined(OPL_SSE2)   /* the x87 adds in more bits */
      for (i = 0; i < 20000; i++)
      {
         uint32_t frac = (rnd(1000) << 16) | (rnd(512) << 7);
         float a = OPL_Filter(frac), b = plain(frac);
         if (memcmp(&a, &b, sizeof(a)))
         {
            printf("FAIL: %u Hz, at %x: %.9g, and its taps add up to %.9g\n",
                  rates[r], (unsigned)frac, a, b);
            return 1;
         }
      }
#endif
      OPL_Shutdown();

      start(rates[r]);
      for (at = 0; at < FRAMES; at += n)
      {
         n = 1 + rnd(rnd(8) ? 900 : 9000);
         if (n > FRAMES - at)
            n = FRAMES - at;
         OPL_Render_Samples_Float(parts + at * 2, n);
      }
      OPL_Shutdown();
      if (memcmp(whole, parts, sizeof(whole)))
      {
         printf("FAIL: %u Hz: in parts it is another song\n", rates[r]);
         return 1;
      }

      start(rates[r]);
      OPL_Render_Samples(words, FRAMES);
      OPL_Shutdown();
      for (i = 0; i < FRAMES * 2; i++)
      {
         float d = whole[i] * 32768.0f - (float)words[i];
         if (d > 1.001f || d < -1.001f)
         {
            printf("FAIL: %u Hz, sample %u: %d, and %.3f as a float\n",
                  rates[r], i, words[i], whole[i] * 32768.0f);
            return 1;
         }
      }
      printf("%u Hz: the same\n", rates[r]);
   }
   return 0;
}
