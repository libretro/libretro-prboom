/* snd_stream.h -- a decoder's output brought to the mixer's rate.
 *
 * The decoder writes float stereo frames straight into the stream's
 * buffer; the stream reads them by linear interpolation at a position
 * kept as a whole frame and a count of 1/out_rate, so it never drifts,
 * and the frame a burst ends on is carried into the next: one unbroken
 * stream, whatever sizes it is asked for in.  Where the rates are equal
 * the decoder writes into the caller's buffer and nothing is kept.
 */
#ifndef SND_STREAM_H
#define SND_STREAM_H

#include <string.h>

#define SNDS_FRAMES 2048

/* Writes up to `frames` stereo frames at dst and returns how many; 0 is
 * the end. */
typedef int (*snds_fill_t)(float *dst, int frames);

typedef struct
{
   float    buf[(SNDS_FRAMES + 1) * 2];
   int      have;      /* frames in buf */
   int      pos;       /* frame to the left of the read position */
   unsigned phase;     /* past it, in 1/out_rate of a frame */
   unsigned in_rate, out_rate;
   int      ended;
} snd_stream_t;

static void snds_reset(snd_stream_t *s, unsigned in_rate, unsigned out_rate)
{
   s->have     = 0;
   s->pos      = 0;
   s->phase    = 0;
   s->in_rate  = in_rate  ? in_rate  : 44100;
   s->out_rate = out_rate ? out_rate : 44100;
   s->ended    = 0;
}

/* n frames to out.  Returns the frames that hold sound; what follows
 * them, once the decoder has ended, is zero. */
static int snds_render(snd_stream_t *s, float *out, int n, snds_fill_t fill)
{
   int done = 0;

   if (s->in_rate == s->out_rate)
   {
      while (done < n && !s->ended)
      {
         int got = fill(out + done * 2, n - done);
         if (got <= 0)
            s->ended = 1;
         else
            done += got;
      }
   }
   else
   {
      const float inv = 1.0f / (float)s->out_rate;
      while (done < n)
      {
         /* The frame to the right has to be there. */
         if (s->pos + 1 >= s->have)
         {
            int kept = 0, got;
            if (s->ended)
               break;
            if (s->pos < s->have)
            {
               s->buf[0] = s->buf[s->pos * 2];
               s->buf[1] = s->buf[s->pos * 2 + 1];
               kept = 1;
            }
            got = fill(s->buf + kept * 2, SNDS_FRAMES);
            if (got <= 0)
            {
               s->ended = 1;
               break;
            }
            s->pos  = 0;
            s->have = kept + got;
            continue;
         }
         {
            const float *p = s->buf + s->pos * 2;
            float t = (float)s->phase * inv;
            out[done * 2]     = p[0] + (p[2] - p[0]) * t;
            out[done * 2 + 1] = p[1] + (p[3] - p[1]) * t;
            done++;
            s->phase += s->in_rate;
            while (s->phase >= s->out_rate)
            {
               s->phase -= s->out_rate;
               s->pos++;
            }
         }
      }
   }
   if (done < n)
      memset(out + done * 2, 0, (size_t)(n - done) * 2 * sizeof(float));
   return done;
}

#endif /* SND_STREAM_H */
