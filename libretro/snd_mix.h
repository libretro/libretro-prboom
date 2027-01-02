/* snd_mix.h -- the sound mixer's kernel.
 *
 * Voices are read where their lump has them (unsigned 8 bit, or signed
 * 16 bit), resampled by linear interpolation at a 32.32 step and added
 * to one stereo float accumulator with gains that move a fixed amount a
 * frame.  A value a voice stops on dies away through the step ring, a
 * limiter with a short look ahead keeps the sum under full scale, and
 * the result is handed over as float or as dithered 16 bit.
 *
 * Nothing here knows the game: libretro_sound.c and tests/sound_unit
 * include it.
 */
#ifndef SND_MIX_H
#define SND_MIX_H

#include <stddef.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#if !defined(SNDK_NO_SIMD) && (defined(__SSE2__) || defined(_M_X64) \
      || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#include <emmintrin.h>
#define SNDK_SSE2 1
#endif

#define SNDK_RING      1024   /* step ring, frames (a power of two) */
#define SNDK_FADE_MAX  768    /* longest fade, frames */
#define SNDK_LOOK_MAX  128    /* longest look ahead, frames */
#define SNDK_CEILING   0.98f

/* The top 24 bits of a fraction: all a float holds. */
#define SNDK_FRAC(f) ((float)(int)((f) >> 8) * (1.0f / 16777216.0f))

/* ------------------------------------------------------------------ */
/* Voices                                                              */
/* ------------------------------------------------------------------ */

/* n frames from sample *pidx, fraction *pfrac; the caller sees to it
 * that each starts before the last sample.  Gains start at *pl, *pr and
 * move dl, dr a frame.  Returns the last sample value mixed. */
/* Four frames of one sample pair, a quarter apart. */
#ifdef SNDK_SSE2
#define SNDK_QUARTER(SAMPLE)                                          \
         {                                                            \
            const __m128 k  = _mm_setr_ps(0.0f, 0.25f, 0.5f, 0.75f);  \
            __m128 vl = _mm_add_ps(_mm_set1_ps(l),                    \
                  _mm_mul_ps(_mm_set1_ps(dl * 4.0f), k));             \
            __m128 vr = _mm_add_ps(_mm_set1_ps(r),                    \
                  _mm_mul_ps(_mm_set1_ps(dr * 4.0f), k));             \
            const __m128 vdl = _mm_set1_ps(dl * 4.0f);                \
            const __m128 vdr = _mm_set1_ps(dr * 4.0f);                \
            int i0 = i;                                               \
            for (; i + 4 <= n; i += 4)                                \
            {                                                         \
               float a = b;                                           \
               float *o = out + i * 2;                                \
               __m128 vs, sl, sr;                                     \
               idx++;                                                 \
               b  = (float)SAMPLE(pcm, idx);                          \
               vs = _mm_add_ps(_mm_set1_ps(a),                        \
                     _mm_mul_ps(_mm_set1_ps(b - a), k));              \
               sl = _mm_mul_ps(vs, vl);                               \
               sr = _mm_mul_ps(vs, vr);                               \
               _mm_storeu_ps(o, _mm_add_ps(_mm_loadu_ps(o),           \
                        _mm_unpacklo_ps(sl, sr)));                    \
               _mm_storeu_ps(o + 4, _mm_add_ps(_mm_loadu_ps(o + 4),   \
                        _mm_unpackhi_ps(sl, sr)));                    \
               vl = _mm_add_ps(vl, vdl);                              \
               vr = _mm_add_ps(vr, vdr);                              \
               s  = a + (b - a) * 0.75f;                              \
            }                                                         \
            l += dl * (float)(i - i0);                                \
            r += dr * (float)(i - i0);                                \
         }
#else
#define SNDK_QUARTER(SAMPLE)                                          \
         for (; i + 4 <= n; i += 4)                                   \
         {                                                            \
            float a = b, d, s1, s2;                                   \
            float *o = out + i * 2;                                   \
            idx++;                                                    \
            b  = (float)SAMPLE(pcm, idx);                             \
            d  = (b - a) * 0.25f;                                     \
            s1 = a + d; s2 = s1 + d; s = s2 + d;                      \
            o[0] += a  * l; o[1] += a  * r; l += dl; r += dr;         \
            o[2] += s1 * l; o[3] += s1 * r; l += dl; r += dr;         \
            o[4] += s2 * l; o[5] += s2 * r; l += dl; r += dr;         \
            o[6] += s  * l; o[7] += s  * r; l += dl; r += dr;         \
         }
#endif

/* Four frames at any step: each pair of samples is read where it lies, and
 * the rest is done for all four.  The same sums as the loop after it has,
 * but that a gain that moves is stepped four frames at a time. */
#ifdef SNDK_SSE2
static __m128 sndk_pairs_u8(const unsigned char *pcm, uint64_t pos,
      uint64_t step, __m128 *next)
{
   uint16_t p0, p1, p2, p3;
   __m128i  v;
   memcpy(&p0, pcm + (size_t)(pos >> 32), 2); pos += step;
   memcpy(&p1, pcm + (size_t)(pos >> 32), 2); pos += step;
   memcpy(&p2, pcm + (size_t)(pos >> 32), 2); pos += step;
   memcpy(&p3, pcm + (size_t)(pos >> 32), 2);
   v = _mm_unpacklo_epi64(
         _mm_unpacklo_epi32(_mm_cvtsi32_si128(p0), _mm_cvtsi32_si128(p1)),
         _mm_unpacklo_epi32(_mm_cvtsi32_si128(p2), _mm_cvtsi32_si128(p3)));
   *next = _mm_cvtepi32_ps(_mm_sub_epi32(_mm_srli_epi32(v, 8),
            _mm_set1_epi32(128)));
   return _mm_cvtepi32_ps(_mm_sub_epi32(
            _mm_and_si128(v, _mm_set1_epi32(255)), _mm_set1_epi32(128)));
}

static __m128 sndk_pairs_s16(const int16_t *pcm, uint64_t pos,
      uint64_t step, __m128 *next)
{
   int     p0, p1, p2, p3;
   __m128i v;
   memcpy(&p0, pcm + (size_t)(pos >> 32), 4); pos += step;
   memcpy(&p1, pcm + (size_t)(pos >> 32), 4); pos += step;
   memcpy(&p2, pcm + (size_t)(pos >> 32), 4); pos += step;
   memcpy(&p3, pcm + (size_t)(pos >> 32), 4);
   v = _mm_unpacklo_epi64(
         _mm_unpacklo_epi32(_mm_cvtsi32_si128(p0), _mm_cvtsi32_si128(p1)),
         _mm_unpacklo_epi32(_mm_cvtsi32_si128(p2), _mm_cvtsi32_si128(p3)));
   *next = _mm_cvtepi32_ps(_mm_srai_epi32(v, 16));
   return _mm_cvtepi32_ps(_mm_srai_epi32(_mm_slli_epi32(v, 16), 16));
}

#define SNDK_FOURS(PAIRS)                                             \
   if (i + 4 <= n)                                                    \
   {                                                                  \
      const uint64_t step = ((uint64_t)step_i << 32) | step_f;        \
      uint64_t pos  = ((uint64_t)idx << 32) | frac;                   \
      __m128i  f4   = _mm_setr_epi32((int)frac,                       \
            (int)(frac + step_f), (int)(frac + step_f * 2u),          \
            (int)(frac + step_f * 3u));                               \
      const __m128i df4 = _mm_set1_epi32((int)(step_f * 4u));         \
      const __m128  k4  = _mm_setr_ps(0.0f, 1.0f, 2.0f, 3.0f);        \
      const __m128  vdl = _mm_set1_ps(dl * 4.0f);                     \
      const __m128  vdr = _mm_set1_ps(dr * 4.0f);                     \
      __m128 vl = _mm_add_ps(_mm_set1_ps(l),                          \
            _mm_mul_ps(_mm_set1_ps(dl), k4));                         \
      __m128 vr = _mm_add_ps(_mm_set1_ps(r),                          \
            _mm_mul_ps(_mm_set1_ps(dr), k4));                         \
      const int i4 = i;                                               \
      const __m128  one = _mm_set1_ps(1.0f / 16777216.0f);            \
      __m128 vs = _mm_setzero_ps();                                   \
      for (; i + 4 <= n; i += 4)                                      \
      {                                                               \
         float *o = out + i * 2;                                      \
         __m128 b, a = PAIRS(pcm, pos, step, &b), sl, sr;             \
         vs  = _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, a),             \
                  _mm_mul_ps(_mm_cvtepi32_ps(_mm_srli_epi32(f4, 8)),  \
                     one)));                                          \
         sl  = _mm_mul_ps(vs, vl);                                    \
         sr  = _mm_mul_ps(vs, vr);                                    \
         _mm_storeu_ps(o, _mm_add_ps(_mm_loadu_ps(o),                 \
                  _mm_unpacklo_ps(sl, sr)));                          \
         _mm_storeu_ps(o + 4, _mm_add_ps(_mm_loadu_ps(o + 4),         \
                  _mm_unpackhi_ps(sl, sr)));                          \
         f4   = _mm_add_epi32(f4, df4);                               \
         vl   = _mm_add_ps(vl, vdl);                                  \
         vr   = _mm_add_ps(vr, vdr);                                  \
         pos += step * 4u;                                            \
      }                                                               \
      s    = _mm_cvtss_f32(_mm_shuffle_ps(vs, vs,                     \
               _MM_SHUFFLE(3, 3, 3, 3)));                             \
      idx  = (uint32_t)(pos >> 32);                                   \
      frac = (uint32_t)pos;                                           \
      l   += dl * (float)(i - i4);                                    \
      r   += dr * (float)(i - i4);                                    \
   }
#else
#define SNDK_FOURS(PAIRS)
#endif

#define SNDK_LOOP(SAMPLE, PAIRS)                                      \
   uint32_t idx = *pidx, frac = *pfrac;                               \
   float l = *pl, r = *pr, s = 0.0f;                                  \
   int i = 0;                                                         \
   if (!step_i && (step_f == 0x40000000u || step_f == 0x80000000u)    \
         && !(frac & (step_f - 1u)))                                  \
   {                                                                  \
      /* A quarter or a half step (11025 or 22050 Hz in a 44100 Hz    \
       * mix): up to the first frame that starts a sample, then four  \
       * or two frames to a sample. */                                \
      while (i < n && frac)                                           \
      {                                                               \
         float a = (float)SAMPLE(pcm, idx);                           \
         uint32_t f = frac;                                           \
         s = a + ((float)SAMPLE(pcm, idx + 1) - a) * SNDK_FRAC(f);    \
         out[i * 2]     += s * l;                                     \
         out[i * 2 + 1] += s * r;                                     \
         l += dl;                                                     \
         r += dr;                                                     \
         frac += step_f;                                              \
         idx  += (frac < f);                                          \
         i++;                                                         \
      }                                                               \
      if (step_f == 0x40000000u)                                      \
      {                                                               \
         float b = (float)SAMPLE(pcm, idx);                           \
         SNDK_QUARTER(SAMPLE)                                         \
      }                                                               \
      else                                                            \
      {                                                               \
         float b = (float)SAMPLE(pcm, idx);                           \
         for (; i + 2 <= n; i += 2)                                   \
         {                                                            \
            float a = b;                                              \
            float *o = out + i * 2;                                   \
            idx++;                                                    \
            b = (float)SAMPLE(pcm, idx);                              \
            s = (a + b) * 0.5f;                                       \
            o[0] += a * l; o[1] += a * r; l += dl; r += dr;           \
            o[2] += s * l; o[3] += s * r; l += dl; r += dr;           \
         }                                                            \
      }                                                               \
   }                                                                  \
   SNDK_FOURS(PAIRS)                                                  \
   for (; i < n; i++)                                                 \
   {                                                                  \
      float a = (float)SAMPLE(pcm, idx);                              \
      uint32_t f = frac;                                              \
      s = a + ((float)SAMPLE(pcm, idx + 1) - a) * SNDK_FRAC(f);       \
      out[i * 2]     += s * l;                                        \
      out[i * 2 + 1] += s * r;                                        \
      l += dl;                                                        \
      r += dr;                                                        \
      frac += step_f;                                                 \
      idx  += step_i + (frac < f);                                    \
   }                                                                  \
   *pidx = idx; *pfrac = frac; *pl = l; *pr = r;                      \
   return s

#define SNDK_U8(p, i)  ((int)(p)[i] - 128)
#define SNDK_S16(p, i) ((int)(p)[i])

static float sndk_mix_u8(const unsigned char *pcm, uint32_t *pidx,
      uint32_t *pfrac, uint32_t step_i, uint32_t step_f, float *out,
      int n, float *pl, float *pr, float dl, float dr)
{
   SNDK_LOOP(SNDK_U8, sndk_pairs_u8);
}

static float sndk_mix_s16(const int16_t *pcm, uint32_t *pidx,
      uint32_t *pfrac, uint32_t step_i, uint32_t step_f, float *out,
      int n, float *pl, float *pr, float dl, float dr)
{
   SNDK_LOOP(SNDK_S16, sndk_pairs_s16);
}

/* One value held for n frames. */
static void sndk_mix_hold(float s, float *out, int n,
      float *pl, float *pr, float dl, float dr)
{
   float l = *pl, r = *pr;
   int i;
   for (i = 0; i < n; i++)
   {
      out[i * 2]     += s * l;
      out[i * 2 + 1] += s * r;
      l += dl;
      r += dr;
   }
   *pl = l; *pr = r;
}

/* Frames a voice at idx.frac plays before it reaches sample `end`. */
static int sndk_frames_to(uint32_t idx, uint32_t frac, uint32_t step_i,
      uint32_t step_f, uint32_t end, int max)
{
   uint64_t pos  = ((uint64_t)idx << 32) | frac;
   uint64_t lim  = (uint64_t)end << 32;
   uint64_t step = ((uint64_t)step_i << 32) | step_f;
   uint64_t n;
   if (pos >= lim)
      return 0;
   n = (lim - pos + step - 1) / step;
   return n > (uint64_t)max ? max : (int)n;
}

/* ------------------------------------------------------------------ */
/* The step ring                                                       */
/* ------------------------------------------------------------------ */

/* A voice that ends, or is cut, leaves the value it was on.  That value
 * is taken to zero along half a cosine: what falls inside the frame
 * being mixed is added to it, the rest waits in the ring. */
typedef struct
{
   float ring[SNDK_RING * 2];
   float win[SNDK_FADE_MAX];
   int   fade;     /* frames a step takes to die */
   int   rpos;     /* ring position of the next frame's first sample */
   int   pending;  /* frames of the ring that hold something */
} sndk_steps_t;

static void sndk_steps_init(sndk_steps_t *st, int fade)
{
   int i;
   if (fade < 8)
      fade = 8;
   if (fade > SNDK_FADE_MAX)
      fade = SNDK_FADE_MAX;
   memset(st, 0, sizeof(*st));
   st->fade = fade;
   for (i = 0; i < fade; i++)
      st->win[i] = (float)(0.5 * (1.0 + cos(3.14159265358979323846
                  * (double)(i + 1) / (double)(fade + 1))));
}

/* The frame being mixed is out[0..frames); the step starts at `at`. */
static void sndk_steps_add(sndk_steps_t *st, float *out, int frames,
      int at, float vl, float vr)
{
   int i = 0, in = frames - at;
   if (vl == 0.0f && vr == 0.0f)
      return;
   if (in > st->fade)
      in = st->fade;
   for (; i < in; i++)
   {
      out[(at + i) * 2]     += vl * st->win[i];
      out[(at + i) * 2 + 1] += vr * st->win[i];
   }
   if (i < st->fade)
   {
      int k = st->rpos + (at + i - frames);
      if (st->pending < at + st->fade - frames)
         st->pending = at + st->fade - frames;
      for (; i < st->fade; i++, k++)
      {
         st->ring[(k & (SNDK_RING - 1)) * 2]     += vl * st->win[i];
         st->ring[(k & (SNDK_RING - 1)) * 2 + 1] += vr * st->win[i];
      }
   }
}

/* What waits in the ring for this frame goes into it. */
static void sndk_steps_begin(sndk_steps_t *st, float *out, int frames)
{
   int n = st->pending < frames ? st->pending : frames, i;
   for (i = 0; i < n; i++)
   {
      float *p = st->ring + ((st->rpos + i) & (SNDK_RING - 1)) * 2;
      out[i * 2]     += p[0];
      out[i * 2 + 1] += p[1];
      p[0] = p[1] = 0.0f;
   }
   st->pending -= n;
   st->rpos     = (st->rpos + n) & (SNDK_RING - 1);
   if (!st->pending)
      st->rpos = 0;
}

/* ------------------------------------------------------------------ */
/* The limiter                                                         */
/* ------------------------------------------------------------------ */

/* The sum can pass full scale, where a clamp would cut the top off
 * every cycle and crackle.  Each sample has a gain that would bring it
 * to the ceiling; that need recovers slowly once a peak is past.  The
 * gain put on a sample is the mean, over `look` frames, of the lowest
 * need within `look` frames: it is never above the sample's own need,
 * it moves by 1/look a frame at most, and it is down before the peak
 * arrives because the output runs `look` frames behind the mix.  While
 * nothing passes the ceiling the samples are not touched. */
typedef struct
{
   float    need;                     /* recovering need, 1 when at rest */
   float    rise;                     /* share of the way back, a frame */
   int      look;
   int      idle;                     /* every stored need is 1 */
   int      quiet;                    /* frames in a row at rest */
   unsigned n;                        /* frames taken in */
   /* lowest need of the last look+1 frames: a monotonic queue */
   float    qv[SNDK_LOOK_MAX * 2];
   unsigned qi[SNDK_LOOK_MAX * 2];
   unsigned qh, qt;
   /* the last `look` of those minima, and their sum */
   float    box[SNDK_LOOK_MAX];
   double   sum;
   int      bp;
} sndk_limit_t;

static void sndk_limit_rest(sndk_limit_t *lm)
{
   int i;
   lm->need  = 1.0f;
   lm->idle  = 1;
   lm->quiet = 0;
   lm->n     = 0;
   lm->qh    = lm->qt = 0;
   lm->bp    = 0;
   for (i = 0; i < lm->look; i++)
      lm->box[i] = 1.0f;
   lm->sum   = (double)lm->look;
}

static void sndk_limit_init(sndk_limit_t *lm, int look, float rise)
{
   if (look < 4)
      look = 4;
   if (look > SNDK_LOOK_MAX)
      look = SNDK_LOOK_MAX;
   memset(lm, 0, sizeof(*lm));
   lm->look = look;
   lm->rise = rise;
   sndk_limit_rest(lm);
}

/* The largest magnitude among n samples, 1e30 if one is not a number. */
static float sndk_peak(const float *p, int n)
{
   float peak = 0.0f;
   int i = 0, bad = 0;
#ifdef SNDK_SSE2
   if (n >= 4)
   {
      const __m128 sign = _mm_set1_ps(-0.0f);
      __m128 m = _mm_setzero_ps(), u = _mm_setzero_ps();
      float  t[4];
      for (; i + 4 <= n; i += 4)
      {
         __m128 x = _mm_loadu_ps(p + i);
         u = _mm_or_ps(u, _mm_cmpunord_ps(x, x));
         m = _mm_max_ps(m, _mm_andnot_ps(sign, x));
      }
      bad = _mm_movemask_ps(u);
      _mm_storeu_ps(t, m);
      peak = t[0] > t[1] ? t[0] : t[1];
      if (t[2] > peak) peak = t[2];
      if (t[3] > peak) peak = t[3];
   }
#endif
   for (; i < n; i++)
   {
      float a = p[i] < 0.0f ? -p[i] : p[i];
      bad  |= (p[i] != p[i]);
      peak  = a > peak ? a : peak;
   }
   return bad ? 1e30f : peak;
}

/* buf holds `look` frames kept back and then the `frames` just mixed.
 * The first `frames` of that are finished; the caller moves the last
 * `look` to the front before the next call.  Returns the peak of what
 * was mixed. */
static float sndk_limit(sndk_limit_t *lm, float *buf, int frames)
{
   const int   look = lm->look;
   float      *in   = buf + look * 2;
   float       peak = sndk_peak(in, frames * 2);
   int         j;

   if (!(peak < 1e6f))
   {
      /* A NaN or an infinity got in. */
      memset(in, 0, (size_t)frames * 2 * sizeof(float));
      peak = 0.0f;
   }
   if (lm->idle && peak <= SNDK_CEILING)
      return peak;

   if (lm->idle)
   {
      lm->idle = 0;
      lm->qh   = lm->qt = 0;
      lm->n    = 0;
      /* The frames kept back needed no gain. */
      lm->qv[0] = 1.0f;
      lm->qi[0] = 0;
      lm->qt    = 1;
      lm->n     = 1;
   }

   {
      /* kept at hand: the samples written are no less floats than these */
      const unsigned mask = SNDK_LOOK_MAX * 2 - 1;
      const float  rise = lm->rise;
      const double of   = (double)look;
      float        need = lm->need, low = lm->qv[lm->qh & mask];
      unsigned     n = lm->n, qh = lm->qh, qt = lm->qt;
      double       sum = lm->sum;
      int          quiet = lm->quiet, bp = lm->bp;

      for (j = 0; j < frames; j++)
      {
         float a = in[j * 2] < 0.0f ? -in[j * 2] : in[j * 2];
         float b = in[j * 2 + 1] < 0.0f ? -in[j * 2 + 1] : in[j * 2 + 1];
         float p = a > b ? a : b;
         float v = need + (1.0f - need) * rise;
         float g;

         if (v > 0.999f)
            v = 1.0f;
         if (p > SNDK_CEILING && SNDK_CEILING / p < v)
            v = SNDK_CEILING / p;
         need  = v;
         quiet = (v == 1.0f) ? quiet + 1 : 0;

         while (qt != qh && lm->qv[(qt - 1) & mask] >= v)
            qt--;
         if (qt == qh)
            low = v;
         lm->qv[qt & mask] = v;
         lm->qi[qt & mask] = n;
         qt++;
         /* one a frame at most is too old: each has a frame of its own */
         if (n - lm->qi[qh & mask] > (unsigned)look)
            low = lm->qv[++qh & mask];
         n++;

         sum += (double)low - (double)lm->box[bp];
         lm->box[bp] = low;
         if (++bp == look)
            bp = 0;
         g = (float)(sum / of);
         buf[j * 2]     *= g;
         buf[j * 2 + 1] *= g;
      }
      lm->need  = need;
      lm->n     = n;
      lm->qh    = qh;
      lm->qt    = qt;
      lm->sum   = sum;
      lm->quiet = quiet;
      lm->bp    = bp;
   }
   if (lm->quiet > look * 2 + 2)
      sndk_limit_rest(lm);
   return peak;
}

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */

/* n float samples in [-1, 1] to signed 16 bit, rounded with triangular
 * dither of one step either way.  A sample that is a whole number of
 * steps already is passed as it is, so silence stays silence and 16 bit
 * material comes through untouched.  The generator has four words, none
 * zero; sample i steps word i & 3, so the vector loop and the plain one
 * draw the same numbers however the samples are split over calls. */
typedef struct
{
   uint32_t x[4];
   unsigned at;   /* samples converted so far, low two bits */
} sndk_dither_t;

static void sndk_dither_init(sndk_dither_t *d)
{
   memset(d, 0, sizeof(*d));
   d->x[0] = 0x9E3779B9u; d->x[1] = 0x7F4A7C15u;
   d->x[2] = 0xF39CC060u; d->x[3] = 0x5CEDC834u;
   d->at   = 0;
}

static void sndk_to_s16(const float *in, int16_t *out, int n,
      sndk_dither_t *st)
{
   int i = 0;
   for (;;)
   {
      /* one at a time up to a multiple of four, and what is left */
      for (; i < n && ((st->at & 3) || n - i < 4
#ifndef SNDK_SSE2
               || 1
#endif
               ); i++)
      {
         uint32_t x = st->x[st->at & 3];
         float    v = in[i] * 32768.0f;
         int      q;
         x ^= x << 13;
         x ^= x >> 17;
         x ^= x << 5;
         st->x[st->at & 3] = x;
         st->at++;
         if (v > 32767.0f)
            v = 32767.0f;
         else if (v < -32768.0f)
            v = -32768.0f;
         q = (int)v;
         if ((float)q != v)
         {
            float d = (float)((int)(x & 0xFFFF) - (int)(x >> 16))
                    * (1.0f / 65536.0f);
            q = (int)(v + d + 32768.5f) - 32768;
            if (q > 32767)
               q = 32767;
            else if (q < -32768)
               q = -32768;
         }
         out[i] = (int16_t)q;
      }
      if (i >= n)
         break;
#ifdef SNDK_SSE2
      {
         const __m128  scale = _mm_set1_ps(32768.0f);
         const __m128  hi    = _mm_set1_ps(32767.0f);
         const __m128  lo    = _mm_set1_ps(-32768.0f);
         const __m128  bias  = _mm_set1_ps(32768.5f);
         const __m128  unit  = _mm_set1_ps(1.0f / 65536.0f);
         const __m128i low16 = _mm_set1_epi32(0xFFFF);
         const __m128i back  = _mm_set1_epi32(32768);
         __m128i x = _mm_loadu_si128((const __m128i*)st->x);
         for (; i + 4 <= n; i += 4)
         {
            __m128  v, d, whole;
            __m128i q, qd;
            x  = _mm_xor_si128(x, _mm_slli_epi32(x, 13));
            x  = _mm_xor_si128(x, _mm_srli_epi32(x, 17));
            x  = _mm_xor_si128(x, _mm_slli_epi32(x, 5));
            v  = _mm_mul_ps(_mm_loadu_ps(in + i), scale);
            v  = _mm_max_ps(_mm_min_ps(v, hi), lo);
            q  = _mm_cvttps_epi32(v);
            whole = _mm_cmpeq_ps(_mm_cvtepi32_ps(q), v);
            d  = _mm_mul_ps(_mm_cvtepi32_ps(_mm_sub_epi32(
                        _mm_and_si128(x, low16), _mm_srli_epi32(x, 16))),
                  unit);
            qd = _mm_sub_epi32(_mm_cvttps_epi32(
                     _mm_add_ps(_mm_add_ps(v, d), bias)), back);
            q  = _mm_or_si128(_mm_and_si128(_mm_castps_si128(whole), q),
                  _mm_andnot_si128(_mm_castps_si128(whole), qd));
            _mm_storel_epi64((__m128i*)(out + i), _mm_packs_epi32(q, q));
         }
         _mm_storeu_si128((__m128i*)st->x, x);
      }
#endif
   }
}

#endif /* SND_MIX_H */
