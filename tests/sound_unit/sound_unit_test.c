/* Unit tests for the sound mixer's kernel (libretro/snd_mix.h) and the
 * music stream (src/snd_stream.h): no core, no IWAD.
 *
 *   resample  a voice's position is exact however the frames are split,
 *             and the quarter and half step loops give what the plain
 *             one does.
 *   steps     a value a voice stops on falls to zero with no jump,
 *             whatever the frame length.
 *   limit     nothing leaves over the ceiling, what is under it is not
 *             touched, the gain never jumps and comes back to rest.
 *   output    16 bit material and silence pass untouched, the rest is
 *             dithered without bias, full scale saturates.
 *   stream    a decoder's bursts come out as one stream at the output
 *             rate, the same however it is asked for.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include "snd_mix.h"
#include "snd_stream.h"

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); fails++; } } while (0)

static uint32_t rng_state = 12345;
static uint32_t rng(void)
{
   rng_state ^= rng_state << 13;
   rng_state ^= rng_state >> 17;
   rng_state ^= rng_state << 5;
   return rng_state;
}

/* ---- resample ---------------------------------------------------- */

#define PCM_LEN 60000
static int16_t       pcm16[PCM_LEN];
static unsigned char pcm8[PCM_LEN];
static float         out_a[200000 * 2], out_b[200000 * 2];

static void test_resample(void)
{
   static const uint64_t steps[] = {
      ((uint64_t)11025 << 32) / 44100, ((uint64_t)22050 << 32) / 44100,
      ((uint64_t)11025 << 32) / 48000, ((uint64_t)11025 << 32) / 32000,
      ((uint64_t)44100 << 32) / 44100, ((uint64_t)48000 << 32) / 44100,
      ((uint64_t)11025 << 32) / 96000, ((uint64_t)17990 << 32) / 44100
   };
   unsigned t;
   int i;

   for (i = 0; i < PCM_LEN; i++)
   {
      pcm16[i] = (int16_t)(20000.0 * sin((double)i * 0.01));
      pcm8[i]  = (unsigned char)(128.0 + 100.0 * sin((double)i * 0.013));
   }

   /* a held value takes the same moving gains */
   {
      float l = 0.0f, r = 1.0f;
      memset(out_a, 0, sizeof(float) * 200);
      sndk_mix_hold(10.0f, out_a, 100, &l, &r, 0.01f, -0.01f);
      CHECK(fabs(out_a[50 * 2] - 5.0f) < 1e-3f
            && fabs(out_a[50 * 2 + 1] - 5.0f) < 1e-3f
            && fabs(l - 1.0f) < 1e-4f, "held value is off");
   }

   for (t = 0; t < sizeof(steps) / sizeof(steps[0]); t++)
   {
      uint32_t si = (uint32_t)(steps[t] >> 32), sf = (uint32_t)steps[t];
      uint32_t idx = 0, frac = 0, idx2 = 0, frac2 = 0;
      float    l = 0.25f, r = 0.5f, l2 = 0.25f, r2 = 0.5f;
      int      total = sndk_frames_to(0, 0, si, sf, PCM_LEN - 1, 150000);
      int      done = 0, k;
      double   worst = 0.0;

      /* frames_to: the last frame starts before the end, the next not */
      {
         uint64_t last = steps[t] * (uint64_t)(total - 1);
         CHECK(total == 150000 || (last >> 32) < PCM_LEN - 1, "frames_to runs past the end");
         CHECK(total == 150000 || ((last + steps[t]) >> 32) >= PCM_LEN - 1, "frames_to stops early");
      }

      memset(out_a, 0, sizeof(float) * (size_t)total * 2);
      memset(out_b, 0, sizeof(float) * (size_t)total * 2);
      sndk_mix_s16(pcm16, &idx, &frac, si, sf, out_a, total, &l, &r, 0.0f, 0.0f);
      while (done < total)
      {
         int n = 1 + (int)(rng() % 700);
         if (n > total - done)
            n = total - done;
         sndk_mix_s16(pcm16, &idx2, &frac2, si, sf, out_b + done * 2, n,
               &l2, &r2, 0.0f, 0.0f);
         done += n;
      }
      CHECK(idx == idx2 && frac == frac2, "position depends on how frames are split");
      CHECK((((uint64_t)idx << 32) | frac) == steps[t] * (uint64_t)total,
            "position is not step * frames");
      /* against the interpolation worked out in double */
      for (k = 0; k < total; k++)
      {
         uint64_t pos = steps[t] * (uint64_t)k;
         uint32_t p   = (uint32_t)(pos >> 32);
         double   f   = (double)(uint32_t)pos / 4294967296.0;
         double   s   = pcm16[p] + (pcm16[p + 1] - pcm16[p]) * f;
         double   e1  = fabs(out_a[k * 2] - s * 0.25);
         double   e2  = fabs(out_b[k * 2 + 1] - s * 0.5);
         if (e1 > worst) worst = e1;
         if (e2 > worst) worst = e2;
      }
      CHECK(worst < 0.01, "resampled value is off");

      /* 8 bit, with gains on the move, started part way into a sample */
      idx = idx2 = 3; frac = frac2 = (uint32_t)(rng() | 1);
      l = l2 = 0.0f; r = r2 = 1.0f;
      total = 20000;
      memset(out_a, 0, sizeof(float) * (size_t)total * 2);
      sndk_mix_u8(pcm8, &idx, &frac, si, sf, out_a, total, &l, &r,
            1.0f / 20000.0f, -1.0f / 20000.0f);
      worst = 0.0;
      for (k = 0; k < total; k++)
      {
         uint64_t pos = (((uint64_t)3 << 32) | frac2) + steps[t] * (uint64_t)k;
         uint32_t p   = (uint32_t)(pos >> 32);
         double   f   = (double)(uint32_t)pos / 4294967296.0;
         double   s   = (pcm8[p] - 128) + (pcm8[p + 1] - pcm8[p]) * f;
         double   e1  = fabs(out_a[k * 2] - s * ((double)k / 20000.0));
         double   e2  = fabs(out_a[k * 2 + 1] - s * (1.0 - (double)k / 20000.0));
         if (e1 > worst) worst = e1;
         if (e2 > worst) worst = e2;
      }
      CHECK(worst < 0.05, "8 bit voice with moving gains is off");
   }
}

/* ---- steps ------------------------------------------------------- */

static void test_steps(void)
{
   static const int frame_len[] = { 1, 7, 133, 400, 735, 2743 };
   static sndk_steps_t st;
   static float line[8192 * 2];
   unsigned t;

   for (t = 0; t < sizeof(frame_len) / sizeof(frame_len[0]); t++)
   {
      int F = frame_len[t], at = F / 3, pos = 0, i, fade = 256 + (int)t * 60;
      float prev = 1000.0f;

      sndk_steps_init(&st, fade);
      CHECK(st.fade == fade, "fade length");
      memset(line, 0, sizeof(line));
      /* frame 0: a voice stops on 1000 / -500 at `at` */
      sndk_steps_begin(&st, line, F);
      sndk_steps_add(&st, line, F, at, 1000.0f, -500.0f);
      pos = F;
      while (pos < at + fade + 2 * F && pos + F < 8192)
      {
         sndk_steps_begin(&st, line + pos * 2, F);
         pos += F;
      }
      for (i = 0; i < at; i++)
         CHECK(line[i * 2] == 0.0f, "step before its time");
      for (i = at; i < at + fade; i++)
      {
         float v = line[i * 2];
         CHECK(v < prev && v > 0.0f, "step does not fall steadily");
         CHECK(prev - v < 1000.0f * 3.2f / (float)fade, "step falls with a jump");
         CHECK(fabs(line[i * 2 + 1] + v * 0.5f) < 1e-3f, "right is not left's share");
         prev = v;
      }
      CHECK(prev < 1000.0f * 0.001f, "step does not end at zero");
      for (i = at + fade; i < pos; i++)
         CHECK(line[i * 2] == 0.0f && line[i * 2 + 1] == 0.0f, "step outlives its fade");
      CHECK(st.pending == 0, "ring not drained");
      for (i = 0; i < SNDK_RING * 2; i++)
         CHECK(st.ring[i] == 0.0f, "ring holds a remainder");
   }
}

/* ---- limit ------------------------------------------------------- */

#define LIM_FRAMES 300000
static float lim_in[LIM_FRAMES * 2], lim_out[LIM_FRAMES * 2];

static void test_limit(void)
{
   static const int looks[] = { 32, 44, 48, 96 };
   static sndk_limit_t lm;
   static float buf[(2800 + SNDK_LOOK_MAX) * 2];
   unsigned t;
   int i;

   for (t = 0; t < 4; t++)
   {
      int   look = looks[t], pos = 0, loud_end = 150000, pi = 0;
      float worst_peak = 0.0f, worst_slope = 0.0f, pg = 1.0f;
      int   touched = 0;

      /* a tone that swells past full scale in bursts, with clicks, then
       * a quiet stretch */
      for (i = 0; i < LIM_FRAMES; i++)
      {
         double env = i < loud_end
            ? 0.6 + 2.4 * fabs(sin((double)i * 0.00021)) : 0.5;
         float  v   = (float)(env * sin((double)i * 0.031));
         if (i < loud_end && rng() % 5000 == 0)
            v += 3.0f;
         lim_in[i * 2]     = v;
         lim_in[i * 2 + 1] = v * 0.7f;
      }
      sndk_limit_init(&lm, look, (float)(1.0 - exp(-4.0 / 44100.0)));
      memset(buf, 0, sizeof(buf));
      while (pos < LIM_FRAMES)
      {
         int n = 1 + (int)(rng() % 2743);
         if (n > LIM_FRAMES - pos)
            n = LIM_FRAMES - pos;
         memcpy(buf + look * 2, lim_in + pos * 2, sizeof(float) * (size_t)n * 2);
         sndk_limit(&lm, buf, n);
         memcpy(lim_out + pos * 2, buf, sizeof(float) * (size_t)n * 2);
         memmove(buf, buf + n * 2, sizeof(float) * (size_t)look * 2);
         pos += n;
      }
      /* out[i] is in[i - look] times a gain */
      for (i = look; i < LIM_FRAMES; i++)
      {
         float in = lim_in[(i - look) * 2], out = lim_out[i * 2];
         float a  = (float)fabs(out), b = (float)fabs(lim_out[i * 2 + 1]);
         if (a > worst_peak) worst_peak = a;
         if (b > worst_peak) worst_peak = b;
         if (fabs(in) > 0.05f)
         {
            float g = out / in;
            float d = (float)fabs(g - pg) / (float)(i - pi);
            if (d > worst_slope)
               worst_slope = d;
            pg = g;
            pi = i;
         }
         if (i - look > loud_end + 44100 * 5 / 2 && out != in)
            touched++;
      }
      CHECK(worst_peak <= SNDK_CEILING * 1.0001f, "limiter let a peak through");
      CHECK(worst_peak > 0.9f, "limiter test was never loud");
      CHECK(worst_slope <= 1.05f / (float)look, "limiter gain jumps");
      CHECK(touched == 0, "limiter touches what is under the ceiling");
      CHECK(lm.idle, "limiter did not come to rest");
   }

   /* never over the ceiling: untouched, bit for bit */
   {
      int look = 44, pos = 0, same = 1;
      for (i = 0; i < 50000; i++)
         lim_in[i * 2] = lim_in[i * 2 + 1] = 0.97f * (float)sin((double)i * 0.05);
      sndk_limit_init(&lm, look, 0.0001f);
      memset(buf, 0, sizeof(buf));
      while (pos < 50000)
      {
         int n = 735;
         if (n > 50000 - pos)
            n = 50000 - pos;
         memcpy(buf + look * 2, lim_in + pos * 2, sizeof(float) * (size_t)n * 2);
         sndk_limit(&lm, buf, n);
         memcpy(lim_out + pos * 2, buf, sizeof(float) * (size_t)n * 2);
         memmove(buf, buf + n * 2, sizeof(float) * (size_t)look * 2);
         pos += n;
      }
      for (i = look; i < 50000; i++)
         if (lim_out[i * 2] != lim_in[(i - look) * 2])
            same = 0;
      CHECK(same, "limiter changed a mix that never passed the ceiling");
   }

   /* a NaN does not get out */
   {
      sndk_limit_init(&lm, 44, 0.0001f);
      memset(buf, 0, sizeof(buf));
      buf[44 * 2 + 10] = (float)sqrt(-1.0);
      sndk_limit(&lm, buf, 100);
      for (i = 0; i < (100 + 44) * 2; i++)
         CHECK(buf[i] == buf[i], "a NaN got through");
   }
}

/* ---- output ------------------------------------------------------ */

static void test_output(void)
{
   static float   in[65536];
   static int16_t out[65536], out2[65536];
   sndk_dither_t state, state2;
   int i, k;

   /* every 16 bit value, as float, comes back as itself */
   sndk_dither_init(&state);
   for (i = 0; i < 65536; i++)
      in[i] = (float)(i - 32768) / 32768.0f;
   sndk_to_s16(in, out, 65536, &state);
   for (i = 0; i < 65536; i++)
      CHECK(out[i] == (int16_t)(i - 32768), "16 bit material is changed");

   memset(in, 0, sizeof(in));
   sndk_to_s16(in, out, 65536, &state);
   for (i = 0; i < 65536; i++)
      CHECK(out[i] == 0, "silence is not silence");

   in[0] = 1.0f; in[1] = -1.0f; in[2] = 5.0f; in[3] = -5.0f;
   sndk_to_s16(in, out, 4, &state);
   CHECK(out[0] == 32767 && out[1] == -32768 && out[2] == 32767
         && out[3] == -32768, "full scale does not saturate");

   /* between two steps: either neighbour (or the next out), and the
    * mean is the value */
   for (k = 1; k < 8; k++)
   {
      double want = 100.0 + (double)k / 8.0, sum = 0.0;
      for (i = 0; i < 65536; i++)
         in[i] = (float)(want / 32768.0);
      sndk_to_s16(in, out, 65536, &state);
      for (i = 0; i < 65536; i++)
      {
         CHECK(out[i] >= 99 && out[i] <= 102, "dither wider than a step either way");
         sum += out[i];
      }
      CHECK(fabs(sum / 65536.0 - want) < 0.02, "dither has a bias");
   }

   /* the same state gives the same samples */
   for (i = 0; i < 65536; i++)
      in[i] = (float)sin((double)i * 0.001) * 0.3f;
   sndk_dither_init(&state);
   sndk_dither_init(&state2);
   sndk_to_s16(in, out, 65536, &state);
   sndk_to_s16(in, out2, 30001, &state2);
   sndk_to_s16(in + 30001, out2 + 30001, 7, &state2);
   sndk_to_s16(in + 30008, out2 + 30008, 35528, &state2);
   CHECK(!memcmp(out, out2, sizeof(out)), "output depends on how it is split");
}

/* ---- stream ------------------------------------------------------ */

static int   src_pos, src_end, fill_calls;
static float *fill_last_dst;

/* The source is a ramp: frame i holds i and -i / 2. */
static int ramp_fill(float *dst, int frames)
{
   int n = 1 + (int)(rng() % 1152), i;
   if (n > frames)
      n = frames;
   if (n > src_end - src_pos)
      n = src_end - src_pos;
   for (i = 0; i < n; i++)
   {
      dst[i * 2]     = (float)(src_pos + i) / 16.0f;
      dst[i * 2 + 1] = (float)(src_pos + i) / -32.0f;
   }
   src_pos += n;
   fill_calls++;
   fill_last_dst = dst;
   return n;
}

static void test_stream(void)
{
   static const unsigned pairs[][2] = {
      { 44100, 48000 }, { 32000, 44100 }, { 48000, 44100 },
      { 22050, 96000 }, { 11025, 32000 }
   };
   static snd_stream_t s;
   static float out[70000 * 2];
   unsigned t;
   int i;

   for (t = 0; t < sizeof(pairs) / sizeof(pairs[0]); t++)
   {
      unsigned in = pairs[t][0], outr = pairs[t][1];
      int      total = 60000, done = 0;
      double   worst = 0.0;

      snds_reset(&s, in, outr);
      src_pos = 0;
      src_end = 1 << 30;
      while (done < total)
      {
         int n = 1 + (int)(rng() % 2743);
         if (n > total - done)
            n = total - done;
         CHECK(snds_render(&s, out + done * 2, n, ramp_fill) == n, "stream came up short");
         done += n;
      }
      /* frame k is the source at k * in / out, exactly */
      for (i = 0; i < total; i++)
      {
         double p = (double)i * (double)in / (double)outr;
         double e = fabs(out[i * 2] - p / 16.0);
         double f = fabs(out[i * 2 + 1] + p / 32.0);
         if (e > worst) worst = e;
         if (f > worst) worst = f;
      }
      CHECK(worst < 0.002, "stream is not at k * in / out");
      CHECK((uint64_t)s.phase < outr, "stream phase out of range");
   }

   /* the end: short, zero after, and it stays ended */
   snds_reset(&s, 32000, 44100);
   src_pos = 0;
   src_end = 3200;
   i = snds_render(&s, out, 8000, ramp_fill);
   CHECK(i >= 4407 && i <= 4410, "stream end is in the wrong place");
   CHECK(s.ended, "stream did not end");
   CHECK(out[(i - 1) * 2] > 190.0f && out[i * 2] == 0.0f
         && out[7999 * 2 + 1] == 0.0f, "stream end is not followed by zeros");
   CHECK(snds_render(&s, out, 100, ramp_fill) == 0, "ended stream gives frames");

   /* equal rates: the decoder writes where the caller reads */
   snds_reset(&s, 44100, 44100);
   src_pos = 0;
   src_end = 1 << 30;
   fill_calls = 0;
   CHECK(snds_render(&s, out, 5000, ramp_fill) == 5000, "bypass came up short");
   CHECK(fill_last_dst >= out && fill_last_dst < out + 5000 * 2, "bypass copies");
   CHECK(s.have == 0, "bypass buffers");
   for (i = 0; i < 5000; i++)
      CHECK(out[i * 2] == (float)i / 16.0f, "bypass changes the samples");
}

int main(void)
{
   test_resample();
   test_steps();
   test_limit();
   test_output();
   test_stream();
   printf(fails ? "FAIL: %d checks\n" : "PASS (sound_unit)\n", fails);
   return fails ? 1 : 0;
}
