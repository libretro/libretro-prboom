#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "libretro.h"

#include <formats/rwav.h>
#include <formats/rvorbis.h>

/* Whole-lump Ogg Vorbis decode to interleaved s16 -- the contract the
 * old stb_vorbis_decode_memory call had: returns the frame count per
 * channel and a malloc'd interleaved int16 buffer, or a negative count
 * on error.  Decodes with libretro-common's rvorbis. */
static int I_OggDecodeMemory(const unsigned char *mem, int len,
                             int *channels, int *sample_rate,
                             short **output)
{
   rvorbis      *v;
   rvorbis_info  info;
   int           err = 0;
   unsigned int  total;
   size_t        cap_frames, have = 0;
   int16_t      *pcm;

   *output = NULL;
   v = rvorbis_open_memory(mem, len, &err, NULL);
   if (!v)
      return -1;
   info         = rvorbis_get_info(v);
   *channels    = info.channels;
   *sample_rate = (int)info.sample_rate;
   if (info.channels < 1)
   {
      rvorbis_close(v);
      return -1;
   }

   /* A well-formed Ogg states its length on the last page's granule;
    * allocate exactly, falling back to grow-by-doubling when the stream
    * does not say. */
   total      = rvorbis_stream_length_in_samples(v);
   cap_frames = total ? (size_t)total : 4096;
   pcm        = malloc(cap_frames * (size_t)info.channels * sizeof(int16_t));
   if (!pcm)
   {
      rvorbis_close(v);
      return -1;
   }

   for (;;)
   {
      int got;
      if (have == cap_frames)
      {
         int16_t *np;
         cap_frames *= 2;
         np = realloc(pcm, cap_frames * (size_t)info.channels * sizeof(int16_t));
         if (!np)
         {
            free(pcm);
            rvorbis_close(v);
            return -1;
         }
         pcm = np;
      }
      got = rvorbis_get_samples_s16_interleaved(v, info.channels,
            pcm + have * (size_t)info.channels,
            (int)((cap_frames - have) * (size_t)info.channels));
      if (got <= 0)
         break;
      have += (size_t)got;
   }
   rvorbis_close(v);
   if (!have)
   {
      free(pcm);
      return -1;
   }
   *output = (short *)pcm;
   return (int)have;
}


#include "../src/i_sound.h"
#include "../src/doomstat.h"
#include "../src/dsda_hacked.h"
#include "../src/musicplayer.h"
#include "../src/flplayer.h"
#include "../src/oplplayer.h"
#include "../src/madplayer.h"
#include "../src/modplayer.h"
#include "../src/oggplayer.h"
#include "../src/libretro_midiout.h"
#include "../src/sc55player.h"

#include "../src/lprintf.h"
#include "../src/doomdef.h"
#include "../src/r_fps.h"
#include "../src/m_misc.h"
#include "../src/m_swap.h"
#include "../src/w_wad.h"
#include "../src/z_zone.h"

#include "../src/mus2mid.h"

/* The output rate is a core option (32000, 44100, 48000 or 96000 Hz);
 * snd_samplerate_output holds the one in force. */
#define SND_SAMPLERATE_32K      32000
#define SND_SAMPLERATE_44K      44100
#define SND_SAMPLERATE_48K      48000
#define SND_SAMPLERATE_96K      96000
#define SND_SAMPLERATE_MAX      SND_SAMPLERATE_96K
#define SND_SAMPLERATE_DEFAULT  SND_SAMPLERATE_44K

int snd_samplerate_output = SND_SAMPLERATE_DEFAULT;
#define SAMPLERATE      (snd_samplerate_output)

#include "snd_mix.h"

/* The most frames one retro_run asks for: the highest rate at the
 * lowest frame rate, and one for the carried remainder. */
#define SND_MAX_FRAMES  (SND_SAMPLERATE_MAX / TICRATE + 2)
#define NUM_VOICES      32   /* sounds the game has playing */
#define NUM_FADING      32   /* sounds it stopped, fading out */

static const void *music_handle;
static void *song_data;

/* Frames rendered since the current song started: what a save state
 * records for a player that cannot save its own position. */
static uint64_t music_samples_played;
static int music_last_looping;

/* What the player last gave, kept so that a load a little way back
 * needs nothing of the player.
 *
 * A frontend running frames ahead loads a state after every frame, and
 * the state is a frame or two behind where the player has got to.  No
 * player takes kindly to being sent back that often: a decoder seeks
 * and loses its place between samples, a synth keys its notes again.
 * So the player is left where it is, the frames it gave from the
 * state's position on are played from here, and it is asked for more
 * only when they run out.  That holds while the player has played on
 * unbroken since the state was saved: mus_epoch says so, and mus_saved
 * which state was saved in which.  The state itself says nothing of
 * either, or two machines at the same place would save different
 * bytes. */
#define MUS_RING 16384   /* frames, a power of two: a third of a second at 48 kHz */
static float    mus_ring[MUS_RING * 2];
static uint64_t mus_made;      /* frames the player has given since it started */
static uint64_t mus_ring_from; /* the first of them the ring can stand for */
static uint32_t mus_epoch;     /* one more each time the player's course breaks */
static uint32_t mus_song;      /* which song, by its data */

/* The states saved last, more of them than the ring has frames of video.
 * A player that keeps no more than a place in the song has it here, for
 * a state saved at the same point again while the player is ahead. */
#define MUS_SAVED 256
#define MUS_PLACE 64
typedef struct
{
   uint64_t at;
   uint32_t sum, epoch;
   uint32_t size;
   uint8_t  place[MUS_PLACE];
} mus_saved_t;
static mus_saved_t mus_saved[MUS_SAVED];
static unsigned    mus_saved_next;

/* The whole state of a player that has one, where such a load put the
 * music, while it is ahead of that: one saved before it is caught up
 * starts here. */
static uint8_t *mus_back;
static size_t   mus_back_cap, mus_back_size;
static uint64_t mus_back_at;

static uint32_t I_MusicSum(uint32_t sum, const uint8_t *p, size_t n)
{
   uint32_t w;
   for (; n >= 4; n -= 4, p += 4)
   {
      memcpy(&w, p, 4);
      sum  = (sum ^ w) * 16777619u;
      sum ^= sum >> 15;
   }
   for (; n; n--)
      sum = (sum ^ *p++) * 16777619u;
   return sum;
}

/* The same for a state, which is asked for with every frame that is run
 * ahead: four sums side by side, as none has to wait for another.  It is not
 * in a state, so it may be any. */
static uint32_t I_MusicStateSum(const uint8_t *p, size_t n)
{
   const uint64_t k = ((uint64_t)0x9E3779B9u << 32) | 0x7F4A7C15u;
   uint64_t s[4], w[4];
   uint32_t rest;
   int      i;

   s[0] = n; s[1] = 1; s[2] = 2; s[3] = 3;
   for (; n >= 32; n -= 32, p += 32)
   {
      memcpy(w, p, 32);
      s[0] = (s[0] ^ w[0]) * k;  s[0] ^= s[0] >> 32;
      s[1] = (s[1] ^ w[1]) * k;  s[1] ^= s[1] >> 32;
      s[2] = (s[2] ^ w[2]) * k;  s[2] ^= s[2] >> 32;
      s[3] = (s[3] ^ w[3]) * k;  s[3] ^= s[3] >> 32;
   }
   rest = I_MusicSum(0, p, n);
   for (i = 0; i < 4; i++)
   {
      rest = (rest ^ (uint32_t)s[i]) * 16777619u;
      rest = (rest ^ (uint32_t)(s[i] >> 32)) * 16777619u;
   }
   return rest;
}

/* The player's course breaks here: it starts, stops, pauses or is sent
 * elsewhere.  What was kept is no use past this, and what was still
 * to be played from it is let go. */
static void I_MusicBreak(void)
{
   mus_epoch++;
   mus_back_size        = 0;
   mus_ring_from        = mus_made;
   music_samples_played = mus_made;
}

extern retro_audio_sample_batch_t audio_batch_cb;
extern retro_log_printf_t log_cb;
extern int gametic;
extern int snd_SfxVolume;
extern int snd_MusicVolume;
extern int use_float_output;
extern retro_audio_sample_batch_float_t audio_batch_cb_float;

int snd_card = 1;
int mus_card = 0;

/* A sound's samples, where they are.  A DMX lump and a mono PCM .wav
 * are played from the lump itself, which stays locked; anything else is
 * decoded once, when the sounds are loaded. */
#define SFX_U8   1
#define SFX_S16  2
typedef struct
{
   const void *pcm;
   void       *owned;  /* what to free, if pcm is not lump memory */
   uint32_t    len;    /* samples */
   uint32_t    rate;
   int         lump;   /* the locked lump, or -1 */
   int         fmt;
} sfx_data_t;

static sfx_data_t *sfx_tab;
static int         sfx_tab_size;

typedef struct
{
   const void *pcm;        /* NULL: free */
   uint32_t    len, idx, frac, step_i, step_f;
   uint32_t    rate;
   double      pitch;      /* rate multiplier */
   int         fmt;
   int         handle;     /* 0 once the game let go of it */
   int         sfxid;
   unsigned    starttic;
   float       l, r;       /* gains now */
   float       tl, tr;     /* where they are going */
   int         ramp;       /* frames to get there */
   int         release;    /* over when the ramp is */
   int         mixed;      /* has put out a sample */
   float       last;       /* the last sample value it put out */
} voice_t;

static voice_t voices[NUM_VOICES + NUM_FADING];

/* The mix: the frames the limiter keeps back, then the frame's. */
static float        snd_buf[(SND_MAX_FRAMES + SNDK_LOOK_MAX) * 2];
static int16_t      snd_out16[SND_MAX_FRAMES * 2];
static sndk_steps_t snd_steps;
static sndk_limit_t snd_limit;
static sndk_dither_t snd_dither;
static float        snd_kept;         /* peak of the frame before */
static int          snd_mixer_rate;   /* rate the mixer is set up for */
static int          snd_tic_frames;   /* frames a gain takes to move */
static unsigned     snd_frame_acc;    /* samples owed, in 1/fps */
static unsigned     snd_frame_fps;

/* Music as the mixer sees it. */
static float mus_last[2];     /* its last frame */
static int   mus_cut;         /* it stopped, started or jumped */
static int   mus_exact;       /* a load put the player back exactly */
static int   mus_fade;        /* frames of fade-in left */
static float mus_gain_now = 1.0f, mus_gain_to = 1.0f;

/* Rate multiplier per vanilla pitch value: 2^((p-128)/64). */
static double pitch_ratio[256];

// list of possible music players
static const music_player_t *music_players[] =
{ // until some ui work is done, the order these appear is the autodetect order.
 #ifdef HAVE_LIBFLUIDSYNTH
  &fl_player, // flplayer.h
#endif
  &opl_synth_player, // oplplayer.h
  &sc55_player, // sc55player.h (Roland SC-55 emulation)
  &sc88_player, // sc55player.h (Roland SC-88 family emulation)
  &libretro_midi_player, // libretro_midiout.h (raw MIDI to the frontend)
  &mp_player, // madplayer.h (MP3 via rmp3)
  &mod_player, // modplayer.h (MOD/S3M/XM via rmodtracker)
  &ogg_player, // oggplayer.h (Ogg Vorbis via rvorbis)
  NULL
};
#define NUM_MUS_PLAYERS ((int)(sizeof (music_players) / sizeof (music_player_t *) - 1))

/* Music player currently used */
music_player_t* current_player = NULL;

/* True once I_InitMusic has brought the synth backends up; gates the music
 * re-init path in I_SetSoundRate so a rate set before I_InitMusic (the
 * normal startup order: update_variables runs before I_Init) doesn't
 * shutdown/init backends that haven't been initialised yet, nor
 * double-initialise them ahead of I_InitMusic's own init pass. */
static int music_system_up = 0;

/* i_sound */

static void I_MixerSetup(void)
{
   int rate = SAMPLERATE;
   int look = (rate + 500) / 1000;

   memset(voices, 0, sizeof(voices));
   memset(snd_buf, 0, sizeof(snd_buf));
   sndk_steps_init(&snd_steps, (int)(((int64_t)rate * 256 + 22050) / 44100));
   /* The limiter's gain is back in about a third of a second. */
   sndk_limit_init(&snd_limit, look,
         (float)(1.0 - exp(-20.0 / (double)rate)));
   sndk_dither_init(&snd_dither);
   snd_tic_frames = rate / TICRATE;
   snd_frame_acc  = 0;
   snd_frame_fps  = 0;
   snd_mixer_rate = rate;
   snd_kept       = 0.0f;
   mus_last[0]    = mus_last[1] = 0.0f;
   mus_cut        = 0;
   mus_fade       = 0;
   mus_gain_now   = mus_gain_to;
}

static uint32_t rd32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* A mono PCM .wav whose samples can be played where they lie, or, of 16
 * bits and at an odd address, as they are. */
static int I_WavInPlace(const uint8_t *d, size_t len, sfx_data_t *out)
{
   static const uint16_t one = 1;
   size_t   p = 12;
   unsigned fmt = 0, ch = 0, bits = 0;
   uint32_t rate = 0;

   if (len < 12 || memcmp(d + 8, "WAVE", 4))
      return 0;
   while (p + 8 <= len)
   {
      uint32_t       sz   = rd32(d + p + 4);
      const uint8_t *body = d + p + 8;
      size_t         left = len - p - 8;

      if (!memcmp(d + p, "fmt ", 4))
      {
         if (sz < 16 || left < 16)
            return 0;
         fmt  = body[0] | (body[1] << 8);
         ch   = body[2] | (body[3] << 8);
         rate = rd32(body + 4);
         bits = body[14] | (body[15] << 8);
      }
      else if (!memcmp(d + p, "data", 4))
      {
         if (fmt != 1 || ch != 1)
            return 0;
         if (sz > left)
            sz = (uint32_t)left;
         if (bits == 8 && sz >= 1)
         {
            out->fmt = SFX_U8;
            out->len = sz;
         }
         else if (bits == 16 && sz >= 2 && *(const uint8_t*)&one)
         {
            if ((size_t)body & 1)
            {
               if (!(out->owned = (int16_t*)malloc(sz & ~(uint32_t)1)))
                  return 0;
               memcpy(out->owned, body, sz & ~(uint32_t)1);
               body = (const uint8_t*)out->owned;
            }
            out->fmt = SFX_S16;
            out->len = sz / 2;
         }
         else
            return 0;
         out->pcm  = body;
         out->rate = rate ? rate : 11025;
         return 1;
      }
      if (sz > left)
         return 0;
      p += 8 + (size_t)sz + (sz & 1);
   }
   return 0;
}

/* Loads sound `sfxname` into *out; out->pcm stays NULL if there is no
 * such sound.  Runs when the sounds are loaded, never during play. */
static void I_SndLoadSample(const char *sfxname, sfx_data_t *out)
{
   extern dbool   raven;   /* doomstat.h: heretic||hexen */
   int            lump, len;
   char           name[20];
   const uint8_t *d;

   memset(out, 0, sizeof(*out));
   out->lump = -1;

   /* Doom's lumps are DS<name>, Raven's the bare name; a ZDoom mod's
    * SNDINFO may name a lump without the DS. */
   if (raven)
      snprintf(name, sizeof(name), "%s", sfxname);
   else
      snprintf(name, sizeof(name), "DS%s", sfxname);
   lump = W_CheckNumForName(name);
   if (lump == -1 && !raven)
   {
      snprintf(name, sizeof(name), "%s", sfxname);
      lump = W_CheckNumForName(name);
   }
   if (lump == -1)
      return;
   len = W_LumpLength(lump);
   if (len < 9)
      return;
   d = (const uint8_t*)W_CacheLumpBytes(lump);

   if (len >= 12 && !memcmp(d, "RIFF", 4))
   {
      rwav_t   wav;
      size_t   n;
      int16_t *pcm;

      if (I_WavInPlace(d, (size_t)len, out))
      {
         out->lump = lump;
         return;
      }
      /* Not mono PCM in place: decoded and mixed down to mono. */
      if (rwav_load(&wav, d, (size_t)len) == RWAV_ITERATE_DONE)
      {
         if (wav.numsamples && wav.numchannels
               && (pcm = (int16_t*)malloc(wav.numsamples * sizeof(int16_t))))
         {
            unsigned ch = wav.numchannels, c;
            int      h  = (int)ch / 2;
            for (n = 0; n < wav.numsamples; n++)
            {
               int acc = 0;
               if (wav.bitspersample == 8)
                  for (c = 0; c < ch; c++)
                     acc += ((int)((const uint8_t*)wav.samples)[n * ch + c]
                           - 128) * 256;
               else
                  for (c = 0; c < ch; c++)
                     acc += ((const int16_t*)wav.samples)[n * ch + c];
               pcm[n] = (int16_t)((acc >= 0 ? acc + h : acc - h) / (int)ch);
            }
            out->pcm   = out->owned = pcm;
            out->fmt   = SFX_S16;
            out->len   = (uint32_t)wav.numsamples;
            out->rate  = wav.samplerate ? wav.samplerate : 11025;
         }
         rwav_free(&wav);
      }
      W_UnlockLumpBytes(lump);
      return;
   }

   if (!memcmp(d, "OggS", 4))
   {
      short *pcm = NULL;
      int    channels = 0, rate = 0;
      int    samples  = I_OggDecodeMemory(d, len, &channels, &rate, &pcm);

      if (samples > 0 && pcm && channels >= 1)
      {
         /* Mixed down to mono where it was decoded. */
         if (channels > 1)
         {
            int i, c;
            for (i = 0; i < samples; i++)
            {
               int acc = 0;
               for (c = 0; c < channels; c++)
                  acc += pcm[i * channels + c];
               pcm[i] = (short)(acc / channels);
            }
         }
         out->pcm  = out->owned = pcm;
         out->fmt  = SFX_S16;
         out->len  = (uint32_t)samples;
         out->rate = rate ? (uint32_t)rate : 11025;
      }
      else
         free(pcm);
      W_UnlockLumpBytes(lump);
      return;
   }

   /* DMX: type 3, rate, sample count, then unsigned 8 bit samples.  The
    * first and last 16 are padding DMX does not play; tools leave
    * anything there. */
   {
      uint32_t rate = d[2] | (d[3] << 8);
      uint32_t n    = rd32(d + 4);
      const uint8_t *pcm = d + 8;

      if (n > (uint32_t)len - 8 || !n)
         n = (uint32_t)len - 8;
      if (n > 32 && d[0] == 3 && d[1] == 0)
      {
         pcm += 16;
         n   -= 32;
      }
      out->pcm  = pcm;
      out->fmt  = SFX_U8;
      out->len  = n;
      out->rate = rate ? rate : 11025;
      out->lump = lump;   /* stays locked: it is what plays */
   }
}

void I_SetChannels(void)
{
   int p;
   double base = 1.0;
   const double ratio = 1.0108892860517005; /* 2^(1/64) */

   pitch_ratio[128] = 1.0;
   for (p = 129; p < 256; p++)
   {
      base *= ratio;
      pitch_ratio[p] = base;
   }
   base = 1.0;
   for (p = 127; p >= 0; p--)
   {
      base /= ratio;
      pitch_ratio[p] = base;
   }
}

void I_SetSfxVolume(int volume)
{
   snd_SfxVolume = volume;
}

/* Retrieve the raw data lump index
 * for a given SFX name. */
int I_GetSfxLumpNum(sfxinfo_t* sfx)
{
    extern dbool raven;   /* doomstat.h: heretic||hexen */
    char namebuf[9];
    int  n;

    if (raven)
        snprintf(namebuf, sizeof(namebuf), "%s", sfx->name);
    else
        snprintf(namebuf, sizeof(namebuf), "ds%s", sfx->name);

    n = W_CheckNumForName(namebuf);
    if (n < 0 && !raven)
    {
        /* The bare-name fallback I_SndLoadSample has. */
        snprintf(namebuf, sizeof(namebuf), "%s", sfx->name);
        n = W_CheckNumForName(namebuf);
    }
    return n;
}

static void I_VoiceStep(voice_t *v)
{
   uint64_t step;
   if (v->pitch == 1.0)
      step = ((uint64_t)v->rate << 32) / (uint64_t)SAMPLERATE;
   else
      step = (uint64_t)((double)v->rate * v->pitch * 4294967296.0
            / (double)SAMPLERATE);
   if (!step)
      step = 1;
   v->step_i = (uint32_t)(step >> 32);
   v->step_f = (uint32_t)step;
}

/* The game is done with this voice.  Its sound is not cut: it goes on
 * under a short fade in a slot of its own, or, when none is free, the
 * value it was on dies away through the step ring. */
static void I_VoiceLetGo(voice_t *v)
{
   int i;
   if (v->mixed && (v->l != 0.0f || v->r != 0.0f))
   {
      for (i = NUM_VOICES; i < NUM_VOICES + NUM_FADING; i++)
      {
         if (!voices[i].pcm)
         {
            voices[i]         = *v;
            voices[i].handle  = 0;
            voices[i].release = 1;
            voices[i].tl      = voices[i].tr = 0.0f;
            voices[i].ramp    = snd_steps.fade;
            break;
         }
      }
      if (i == NUM_VOICES + NUM_FADING)
         sndk_steps_add(&snd_steps, NULL, 0, 0, v->last * v->l,
               v->last * v->r);
   }
   memset(v, 0, sizeof(*v));
}

void I_StopSound (int handle)
{
   int i;
   if (handle <= 0)
      return;
   for (i = 0; i < NUM_VOICES; i++)
   {
      if (voices[i].pcm && voices[i].handle == handle)
      {
         I_VoiceLetGo(&voices[i]);
         return;
      }
   }
}

/* vol is 0..127 and sep 0..255, both with 8 more bits below the point.
 * Left and right follow vanilla's x^2 separation. */
static void I_VoiceGains(const voice_t *v, int vol, int sep,
      float *l, float *r)
{
   float fv, sl, sr;
   if (vol < 0)
      vol = 0;
   if (vol > 127 * 256)
      vol = 127 * 256;
   if (sep < 0)
      sep = 0;
   if (sep > 255 * 256)
      sep = 255 * 256;
   fv  = (float)vol * (1.0f / (256.0f * 128.0f))
       * (v->fmt == SFX_U8 ? 1.0f / 128.0f : 1.0f / 32768.0f);
   sl  = (float)sep * (1.0f / 256.0f) + 1.0f;
   sr  = sl - 257.0f;
   *l  = fv * (1.0f - sl * sl * (1.0f / 65536.0f));
   *r  = fv * (1.0f - sr * sr * (1.0f / 65536.0f));
}

static int currenthandle = 0;

int I_StartSound (int id, int channel, int vol, int sep, int pitch, int priority)
{
   int         i, slot = -1, oldest = 0;
   unsigned    oldesttics = (unsigned)gametic;
   voice_t    *v;
   sfx_data_t *s;

   (void)channel;
   (void)priority;

   if (id < 0 || id >= sfx_tab_size || !sfx_tab[id].pcm)
      return -1;
   if (snd_mixer_rate != SAMPLERATE)
      I_MixerSetup();
   s = &sfx_tab[id];

   for (i = 0; i < NUM_VOICES; i++)
   {
      if (!voices[i].pcm)
      {
         slot = i;
         break;
      }
      if (voices[i].starttic < oldesttics)
      {
         oldesttics = voices[i].starttic;
         oldest     = i;
      }
   }
   /* None free: the oldest makes way. */
   if (slot == -1)
   {
      slot = oldest;
      I_VoiceLetGo(&voices[slot]);
   }

   v           = &voices[slot];
   memset(v, 0, sizeof(*v));
   v->pcm      = s->pcm;
   v->len      = s->len;
   v->fmt      = s->fmt;
   v->rate     = s->rate;
   /* Raven's games always vary a sound's pitch; Doom when the v1.1
    * pitch effects are on.  The game draws the pitch either way. */
   v->pitch    = (raven || pitched_sounds) ? pitch_ratio[pitch & 0xff] : 1.0;
   v->sfxid    = id;
   v->starttic = (unsigned)gametic;
   v->handle   = ++currenthandle;
   if (currenthandle == 0x7fffffff)
      currenthandle = 0;
   I_VoiceStep(v);
   I_VoiceGains(v, vol, sep, &v->l, &v->r);
   v->tl       = v->l;
   v->tr       = v->r;
   return v->handle;
}

dbool   I_SoundIsPlaying (int handle)
{
   int i;
   if (handle <= 0)
      return 0;
   for (i = 0; i < NUM_VOICES; i++)
      if (voices[i].pcm && voices[i].handle == handle)
         return 1;
   return 0;
}

void I_UpdateSoundParams (int handle, int vol, int sep, int pitch)
{
   int i;
   (void)pitch;
   if (handle <= 0)
      return;
   for (i = 0; i < NUM_VOICES; i++)
   {
      voice_t *v = &voices[i];
      if (v->pcm && v->handle == handle)
      {
         float l, r;
         I_VoiceGains(v, vol, sep, &l, &r);
         if (!v->mixed)
         {
            v->l = v->tl = l;
            v->r = v->tr = r;
         }
         else if (l != v->tl || r != v->tr)
         {
            /* The gain goes there over a tic, not at once. */
            v->tl   = l;
            v->tr   = r;
            v->ramp = snd_tic_frames;
         }
         return;
      }
   }
}

/* `frames` of voice v into out.  A voice that ends is freed. */
static void I_VoiceMix(voice_t *v, float *out, int frames)
{
   int at = 0;
   while (at < frames)
   {
      int   n = frames - at, m;
      float dl = 0.0f, dr = 0.0f;

      if (v->ramp > 0)
      {
         if (n > v->ramp)
            n = v->ramp;
         dl = (v->tl - v->l) / (float)v->ramp;
         dr = (v->tr - v->r) / (float)v->ramp;
      }
      if (v->idx + 1 < v->len)
      {
         m = sndk_frames_to(v->idx, v->frac, v->step_i, v->step_f,
               v->len - 1, n);
         if (v->fmt == SFX_U8)
            v->last = sndk_mix_u8((const unsigned char*)v->pcm, &v->idx,
                  &v->frac, v->step_i, v->step_f, out + at * 2, m,
                  &v->l, &v->r, dl, dr);
         else
            v->last = sndk_mix_s16((const int16_t*)v->pcm, &v->idx,
                  &v->frac, v->step_i, v->step_f, out + at * 2, m,
                  &v->l, &v->r, dl, dr);
      }
      else if (v->idx < v->len)
      {
         /* The last sample has no neighbour: it is held. */
         uint64_t pos;
         m = sndk_frames_to(v->idx, v->frac, v->step_i, v->step_f,
               v->len, n);
         v->last = v->fmt == SFX_U8
            ? (float)SNDK_U8((const unsigned char*)v->pcm, v->len - 1)
            : (float)SNDK_S16((const int16_t*)v->pcm, v->len - 1);
         sndk_mix_hold(v->last, out + at * 2, m, &v->l, &v->r, dl, dr);
         pos = (((uint64_t)v->idx << 32) | v->frac)
             + (((uint64_t)v->step_i << 32) | v->step_f) * (uint64_t)m;
         v->idx  = (uint32_t)(pos >> 32);
         v->frac = (uint32_t)pos;
      }
      else
      {
         /* Over: the value it stopped on dies away from here. */
         sndk_steps_add(&snd_steps, out, frames, at, v->last * v->l,
               v->last * v->r);
         memset(v, 0, sizeof(*v));
         return;
      }
      v->mixed = 1;
      at += m;
      if (v->ramp > 0)
      {
         v->ramp -= m;
         if (v->ramp <= 0)
         {
            v->ramp = 0;
            v->l    = v->tl;
            v->r    = v->tr;
            if (v->release)
            {
               memset(v, 0, sizeof(*v));
               return;
            }
         }
      }
   }
}

/* Frames this retro_run owes: rate / fps, the remainder carried, so
 * the long run is exact. */
static int I_FrameCount(void)
{
   unsigned fps = tic_vars.fps ? tic_vars.fps : TICRATE;
   unsigned n;
   if (fps != snd_frame_fps)
   {
      snd_frame_fps = fps;
      snd_frame_acc = 0;
   }
   snd_frame_acc += (unsigned)SAMPLERATE;
   n              = snd_frame_acc / fps;
   snd_frame_acc -= n * fps;
   if (n > SND_MAX_FRAMES)
      n = SND_MAX_FRAMES;
   return (int)n;
}

static int I_MusicGainInMixer(const music_player_t *p)
{
   return p == &mp_player || p == &mod_player || p == &ogg_player;
}

static void I_MusicVolume(int volume)
{
   if (!current_player)
      return;
   if (I_MusicGainInMixer(current_player))
   {
      current_player->setvolume(15);
      mus_gain_to = (float)volume * (1.0f / 15.0f);
   }
   else
   {
      /* a synth's own lowest volume is not silence: none at 0 */
      current_player->setvolume(volume);
      mus_gain_to = volume > 0 ? 1.0f : 0.0f;
   }
}

/* Music into the frame, which nothing has been written to yet. */
static void I_MixMusic(float *mix, int frames)
{
   float was_l = mus_last[0], was_r = mus_last[1];
   int   i, cut;

   if (music_handle && current_player)
   {
      /* first what the player gave already, past where a load put the
       * music; then more from the player, kept in its turn */
      int    have = 0, k, run;
      size_t at;

      if (music_samples_played < mus_made)
      {
         uint64_t lag = mus_made - music_samples_played;
         have = lag < (uint64_t)frames ? (int)lag : frames;
         for (k = 0; k < have; k += run)
         {
            at  = (size_t)((music_samples_played + (uint64_t)k) & (MUS_RING - 1));
            run = have - k < (int)(MUS_RING - at) ? have - k : (int)(MUS_RING - at);
            memcpy(mix + k * 2, mus_ring + at * 2, (size_t)run * 2 * sizeof(float));
         }
      }
      if (have < frames)
      {
         float *more = mix + have * 2;
         int    n    = frames - have;

         if (current_player->render_float)
            current_player->render_float(more, (unsigned)n);
         else
         {
            current_player->render(snd_out16, (unsigned)n);
            for (i = 0; i < n * 2; i++)
               more[i] = (float)snd_out16[i] * (1.0f / 32768.0f);
         }
         for (k = 0; k < n; k += run)
         {
            at  = (size_t)((mus_made + (uint64_t)k) & (MUS_RING - 1));
            run = n - k < (int)(MUS_RING - at) ? n - k : (int)(MUS_RING - at);
            memcpy(mus_ring + at * 2, more + k * 2, (size_t)run * 2 * sizeof(float));
         }
         mus_made += (uint64_t)n;
         if (mus_made - mus_ring_from > MUS_RING)
            mus_ring_from = mus_made - MUS_RING;
      }
      music_samples_played += (uint64_t)frames;

      if (mus_cut)
         mus_gain_now = mus_gain_to;
      if (mus_gain_now != 1.0f || mus_gain_to != 1.0f)
      {
         float g = mus_gain_now;
         float d = (mus_gain_to - g) / (float)frames;
         for (i = 0; i < frames; i++, g += d)
         {
            mix[i * 2]     *= g;
            mix[i * 2 + 1] *= g;
         }
         mus_gain_now = mus_gain_to;
      }
   }
   else
      memset(mix, 0, (size_t)frames * 2 * sizeof(float));

   /* A song that stops, starts or jumps: what was playing dies away
    * and what follows comes in under it. */
   cut = mus_cut;
   if (cut)
   {
      mus_cut  = 0;
      mus_fade = snd_steps.fade;
   }
   if (mus_fade > 0)
   {
      int n   = mus_fade < frames ? mus_fade : frames;
      int off = snd_steps.fade - mus_fade;
      for (i = 0; i < n; i++)
      {
         float w = 1.0f - snd_steps.win[off + i];
         mix[i * 2]     *= w;
         mix[i * 2 + 1] *= w;
      }
      mus_fade -= n;
   }
   mus_last[0] = mix[(frames - 1) * 2];
   mus_last[1] = mix[(frames - 1) * 2 + 1];
   if (cut)
      sndk_steps_add(&snd_steps, mix, frames, 0, was_l, was_r);
}

/* One frame of sound: music and every voice into one accumulator, the
 * limiter over it, and one write into what the frontend is handed. */
void I_UpdateSound(void)
{
   int    frames, look, i;
   float *mix, peak;

   if (snd_mixer_rate != SAMPLERATE)
      I_MixerSetup();
   frames = I_FrameCount();
   if (frames <= 0)
      return;
   look = snd_limit.look;
   mix  = snd_buf + look * 2;

   I_MixMusic(mix, frames);
   sndk_steps_begin(&snd_steps, mix, frames);
   for (i = 0; i < NUM_VOICES + NUM_FADING; i++)
      if (voices[i].pcm)
         I_VoiceMix(&voices[i], mix, frames);
   peak = sndk_limit(&snd_limit, snd_buf, frames);

   if (use_float_output)
      audio_batch_cb_float(snd_buf, (size_t)frames);
   else
   {
      /* Nothing mixed and nothing kept back: silence, as it is. */
      if (peak == 0.0f && snd_kept == 0.0f)
         memset(snd_out16, 0, (size_t)frames * 2 * sizeof(int16_t));
      else
         sndk_to_s16(snd_buf, snd_out16, frames * 2, &snd_dither);
      audio_batch_cb(snd_out16, (size_t)frames);
   }
   snd_kept = peak;
   /* The frames kept back come to the front. */
   memmove(snd_buf, snd_buf + (size_t)frames * 2,
         (size_t)look * 2 * sizeof(float));
}

void I_ShutdownSound(void)
{
   int i;

   memset(voices, 0, sizeof(voices));
   for (i = 0; i < sfx_tab_size; i++)
   {
      free(sfx_tab[i].owned);
      if (sfx_tab[i].lump >= 0)
         W_UnlockLumpBytes(sfx_tab[i].lump);
   }
   for (i = 0; i < num_sfx; i++)
      S_sfx[i].data = NULL;
   free(sfx_tab);
   sfx_tab        = NULL;
   sfx_tab_size   = 0;
   snd_mixer_rate = 0;
   currenthandle  = 0;
}

void I_InitSound(void)
{
  int i;

  /* Hexen names its lumps through SNDINFO, which has to be read before
   * the sounds are loaded by name. */
  {
    extern dbool hexen;          /* doomstat.h */
    extern void  S_HexenLoadSndInfo(void); /* s_sound.h */
    extern void  U_ZDoomLoadSndInfo(void); /* u_zsndinfo.h */
    if (hexen)
      S_HexenLoadSndInfo();
    else
      U_ZDoomLoadSndInfo();
  }

  /* Every sound is loaded here, so none is during play. */
  I_ShutdownSound();
  sfx_tab = (sfx_data_t*)calloc(num_sfx > 0 ? num_sfx : 1, sizeof(sfx_data_t));
  if (!sfx_tab)
     return;
  sfx_tab_size = num_sfx;
  for (i = 0; i < num_sfx; i++)
     sfx_tab[i].lump = -1;

  for (i = 1; i < num_sfx; i++)
  {
     if (!S_sfx[i].link)
        I_SndLoadSample(S_sfx[i].name, &sfx_tab[i]);
     else
     {
        /* An alias (the chaingun is the pistol): the same samples. */
        sfx_tab[i]       = sfx_tab[S_sfx[i].link - S_sfx];
        sfx_tab[i].owned = NULL;
        sfx_tab[i].lump  = -1;
     }
     S_sfx[i].data = (void*)sfx_tab[i].pcm;
  }

  I_SetChannels();
  I_MixerSetup();

  if (log_cb)
    log_cb(RETRO_LOG_INFO, "I_InitSound: \n");
}

/* MUSIC API */

void I_SetMusicVolume(int volume)
{
   snd_MusicVolume = volume;
   I_MusicVolume(volume);
}


static int	looping=0;
static int	musicdies=-1;

void I_PlaySong(int handle, int looping)
{
  (void)handle;
  musicdies              = gametic + TICRATE * 30;
  music_last_looping     = looping;
  mus_made               = 0;
  I_MusicBreak();

  if (current_player)
  {
     size_t need;

     current_player->play(music_handle, looping);
     I_MusicVolume(snd_MusicVolume);
     mus_cut = 1;
     /* its state's size is known now that it plays */
     need = current_player->serialize ? current_player->serialize(NULL, 0) : 0;
     if (need > mus_back_cap)
     {
        free(mus_back);
        mus_back     = (uint8_t*)malloc(need);
        mus_back_cap = mus_back ? need : 0;
     }
  }
}

/* The player goes back to where the music is: from the state it was
 * loaded with, over the same frames again. */
static void I_MusicCatchUp(void)
{
   if (music_samples_played >= mus_made || !mus_back_size
         || !current_player->render_float)
      return;
   if (current_player->unserialize(mus_back, mus_back_size) == 2)
   {
      mus_made = mus_back_at;
      while (mus_made < music_samples_played)
      {
         size_t at = (size_t)(mus_made & (MUS_RING - 1));
         size_t n  = (size_t)(music_samples_played - mus_made);
         if (n > MUS_RING - at)
            n = MUS_RING - at;
         if (n > SND_MAX_FRAMES)
            n = SND_MAX_FRAMES;
         current_player->render_float(mus_ring + at * 2, (unsigned)n);
         mus_made += n;
      }
   }
   mus_back_size = 0;
}

void I_PauseSong (int handle)
{
   (void)handle;
   I_MusicCatchUp();
   if (current_player)
      current_player->pause();
   I_MusicBreak();
   mus_cut = 1;
}

void I_ResumeSong (int handle)
{
   if (current_player)
      current_player->resume();
   I_MusicBreak();
   mus_cut = 1;
}

void I_StopSong(int handle)
{
   (void)handle;

   looping   = 0;
   musicdies = 0;

   /* the next song starts on the chip as this one leaves it */
   I_MusicCatchUp();
   if (current_player)
      current_player->stop();
   I_MusicBreak();
   mus_cut = 1;
}

void I_UnRegisterSong(int handle)
{
  if (current_player)
  {
    current_player->stop();
    /* Release the backend's parsed song, not just the playback state.
     * stop() only halts playback and frees per-iteration state (e.g. OPL's
     * track iterators); the song parse itself -- OPL's MIDI_LoadFileSpecial
     * handle, the libretro MIDI player's lm_midifile/lm_events -- is owned
     * by registersong() and must be released here.  Omitting this (as the
     * code did after the c62e559 refactor) leaks the parse on every
     * re-registration AND leaves the previous MIDI backend holding stale
     * song state, so an on-the-fly "MIDI Hardware" change
     * (M_ChangeMidiPlayer -> S_RestartMusic -> S_StopMusic -> here ->
     * I_RegisterSong) never cleanly takes effect.  music_handle is the
     * value registersong() returned, which is what unregistersong() expects. */
    if (music_handle)
      current_player->unregistersong(music_handle);
  }

   free(song_data);
   free(mus_back);
   mus_back     = NULL;
   mus_back_cap = 0;
   I_MusicBreak();
   mus_cut      = 1;
   music_handle = NULL;
   song_data    = NULL;
}

/* ------------------------------------------------------------------ */
/* Save-state hooks for music position.                               */
/*                                                                    */
/* Each music backend may optionally implement serialize/unserialize  */
/* on its music_player_t vtable.  These wrappers dispatch to whichever*/
/* backend is currently active and return 0 when no playback is in    */
/* progress or the backend doesn't implement state save.  The libretro*/
/* layer treats a 0 result as "no music state to record" -- a save    */
/* state with zero music payload restores to "music keeps running"    */
/* (status quo behaviour before this hook existed), so absence is     */
/* safe.                                                              */

/* Generic music-state wire format -- the cross-backend layer.
 *
 * Every save written by this wrapper starts with a fixed 16-byte
 * GMUS header that records only the cross-backend-meaningful state:
 * the rendered-sample count since I_PlaySong.  Any backend-specific
 * fast-path payload (e.g. 'OPLS' track positions, 'FLPS' eventpos)
 * is appended after the header.  Layout:
 *
 *   uint32_t  magic    = 'GMUS'
 *   uint32_t  version  = 1
 *   uint64_t  samples_played
 *   [optional backend payload, variable length]
 *
 * The GMUS prefix is what makes cross-backend save/load work: a
 * state written while the OPL backend was active still carries the
 * same opening header as a state written while MP3 was active, so
 * the reader can always extract the sample count.  The reader tries
 * the active backend's fast path on the appended payload first and
 * only falls through to render-replay (stop, restart, render() into
 * a throwaway buffer until samples_played catches up) if either:
 *
 *   - the active backend has no unserialize (e.g. mp_player), or
 *   - the active backend rejected the appended payload because it
 *     was written by a different backend (OPLS appended payload,
 *     read while fl_player or mp_player is active, or vice versa).
 *
 * Same-backend save/load is unchanged from the pre-wrapper world:
 * 16 bytes of GMUS overhead, then the backend's existing fast-path
 * unserialize takes over.  Cross-backend save/load is slower (the
 * render-replay walk is O(samples_played)) but correct -- the song
 * resumes at the right position instead of drifting past it.  The
 * cross-backend path is also the only available option for backends
 * whose internal state cannot be event-replayed, MP3 being the
 * motivating case (the decoder's bit-reservoir state is not
 * addressable, so re-decoding from the start to the saved sample
 * count is the only way to resume cleanly).
 */
#define MUSIC_GENERIC_MAGIC     0x474D5553u   /* 'GMUS' */
#define MUSIC_GENERIC_VERSION   2u
/* magic, version, the position, then mus_song and four bytes of 0 */
#define MUSIC_GENERIC_HDR_SIZE  24u

size_t I_MusicSerializeMaxSize(void)
{
   size_t total = MUSIC_GENERIC_HDR_SIZE;
   if (current_player && current_player->serialize)
   {
      size_t n = current_player->serialize(NULL, 0);
      if (n > 0)
         total += n;
   }
   return total;
}

size_t I_MusicSerialize(void *dest, size_t cap)
{
   uint8_t *p = (uint8_t*)dest;
   uint32_t magic;
   uint32_t version;
   size_t   total = MUSIC_GENERIC_HDR_SIZE;

   if (!music_handle || !current_player)
      return 0;
   if (cap < total)
      return 0;
   I_MusicCatchUp();

   /* GMUS header first -- the cross-backend portion every reader
    * can extract regardless of which backend was active at save
    * time.  16 bytes. */
   magic   = MUSIC_GENERIC_MAGIC;
   version = MUSIC_GENERIC_VERSION;
   memcpy(p + 0, &magic,                4);
   memcpy(p + 4, &version,              4);
   memcpy(p + 8, &music_samples_played, 8);
   memcpy(p + 16, &mus_song,            4);
   memset(p + 20, 0,                    4);

   /* Then the backend's fast-path payload, if any.  It writes into
    * the buffer immediately after the GMUS header; on load the
    * wrapper hands the backend exactly this slice.  A backend that
    * declines (no song active, no fast-path implemented, or its
    * payload wouldn't fit in the remaining cap) leaves the result
    * at just the 16-byte GMUS header -- a valid state on its own,
    * restored via render-replay. */
   if (current_player->serialize)
   {
      mus_saved_t *s = NULL;
      size_t       n = 0;
      int          i;

      for (i = 0; i < MUS_SAVED && music_samples_played < mus_made; i++)
         if (mus_saved[i].epoch == mus_epoch && mus_saved[i].size
               && mus_saved[i].at == music_samples_played)
            s = &mus_saved[i];
      if (s && s->size <= cap - total)
         memcpy(p + total, s->place, n = s->size);
      else
         n = current_player->serialize(p + total, cap - total);
      if (n > 0)
         total += n;
   }
   {
      mus_saved_t *s = &mus_saved[mus_saved_next++ % MUS_SAVED];
      size_t       n = total - MUSIC_GENERIC_HDR_SIZE;
      s->at          = music_samples_played;
      s->sum         = I_MusicStateSum(p, total);
      s->epoch       = mus_epoch;
      s->size        = n <= MUS_PLACE ? (uint32_t)n : 0;
      memcpy(s->place, p + MUSIC_GENERIC_HDR_SIZE, s->size);
   }
   return total;
}

int I_MusicUnserialize(const void *src, size_t size)
{
   mus_exact = 0;
   if (size == 0)
      return 1;  /* nothing to restore is success */

   {
      const uint8_t *p = (const uint8_t*)src;
      uint32_t magic;
      uint32_t version;
      uint64_t target;
      float    tmpbuf[1024];   /* 512 stereo frames per replay chunk */

      if (!music_handle || !current_player)
         return 0;
      if (size < MUSIC_GENERIC_HDR_SIZE)
         return 0;

      /* GMUS header is mandatory: any save written by this wrapper
       * carries it regardless of which backend was active.  Reading
       * it gives us the sample count we'll need if the backend's
       * fast path declines (cross-backend save/load, or a backend
       * with no unserialize at all). */
      memcpy(&magic,   p + 0, 4);
      memcpy(&version, p + 4, 4);
      memcpy(&target,  p + 8, 8);
      if (magic   != MUSIC_GENERIC_MAGIC)   return 0;
      if (version != MUSIC_GENERIC_VERSION) return 0;

      /* A little way back on the player's unbroken course: it is left
       * alone and what it gave from there on is played again. */
      if (target <= mus_made && target >= mus_ring_from)
      {
         uint32_t sum = I_MusicStateSum(p, size);
         int      i;
         for (i = 0; i < MUS_SAVED; i++)
         {
            const mus_saved_t *s = &mus_saved[i];
            if (s->epoch != mus_epoch || s->at != target || s->sum != sum)
               continue;
            music_samples_played = target;
            mus_exact            = 1;
            mus_back_size        = 0;
            size                -= MUSIC_GENERIC_HDR_SIZE;
            if (target < mus_made && size > MUS_PLACE && size <= mus_back_cap)
            {
               memcpy(mus_back, p + MUSIC_GENERIC_HDR_SIZE, size);
               mus_back_size = size;
               mus_back_at   = target;
            }
            return 1;
         }
      }
      /* anywhere else is a break in it */
      I_MusicBreak();

      /* Try the backend's fast path on the appended payload.  Same-
       * backend save/load lands here and event-replays in a few ms,
       * unchanged from the pre-wrapper world.  Cross-backend save/
       * load (e.g. OPLS payload, fl_player active) gets a rejection
       * from the backend's magic check and falls through below. */
      if (current_player->unserialize && size > MUSIC_GENERIC_HDR_SIZE)
      {
         int got = current_player->unserialize(p + MUSIC_GENERIC_HDR_SIZE,
               size - MUSIC_GENERIC_HDR_SIZE);
         /* 2: the player is exactly where it was, so the music's place
          * in the mix is whatever the saved mixer says it was */
         if (got == 2)
         {
            mus_made = mus_ring_from = music_samples_played = target;
            mus_exact = 1;
            return 1;
         }
         if (got == 1)
         {
            mus_made = mus_ring_from = music_samples_played = target;
            return 1;
         }
      }

      /* Render-replay fallback using the GMUS sample count.  This
       * is the cross-backend path and the only path for backends
       * with no unserialize (mp_player).  Runahead's common case
       * (save and restore at the same sample position) short-circuits
       * here as a no-op, preserving the in-flight synth state. */
      if (target == music_samples_played)
         return 1;

      current_player->stop();
      current_player->play(music_handle, music_last_looping);
      music_samples_played = 0;
      mus_made             = 0;
      mus_ring_from        = 0;
      mus_cut              = 1;

      while (music_samples_played < target)
      {
         uint64_t want  = target - music_samples_played;
         unsigned chunk = (want > 512) ? 512u : (unsigned)want;
         if (current_player->render_float)
            current_player->render_float(tmpbuf, chunk);
         else
            current_player->render(tmpbuf, chunk);
         music_samples_played += chunk;
      }
      mus_made = mus_ring_from = music_samples_played;
      return 1;
   }
}

int I_RegisterSong(const void* data, size_t len)
{
  music_player_t *chosen_midi = NULL;
  music_handle = NULL;
  mus_song     = I_MusicSum((uint32_t)len, (const uint8_t*)data,
        len < 65536 ? len : 65536);

  /* Pick the MIDI player according to the user's "MIDI Hardware"
   * menu setting (defaults table in m_misc.c, midi_player_opts in
   * m_menu.c).  Non-MIDI inputs (e.g. MP3 lumps via mp_player)
   * are unaffected -- they go through the autodetect loop below
   * regardless of the MIDI choice. */
  switch (midi_player)
  {
     case MIDI_PLAYER_OFF:
        chosen_midi = NULL;
        break;
     case MIDI_PLAYER_ADLIB:
        chosen_midi = (music_player_t *)&opl_synth_player;
        break;
     case MIDI_PLAYER_SC55:
        /* No ROM set, no SC-55: Adlib stands in so the choice (or a
         * config written before SC55 took this number) is not silence. */
        chosen_midi = I_SC55Available()
                    ? (music_player_t *)&sc55_player
                    : (music_player_t *)&opl_synth_player;
        break;
     case MIDI_PLAYER_SC88:
        chosen_midi = I_SC88Available()
                    ? (music_player_t *)&sc88_player
                    : (music_player_t *)&opl_synth_player;
        break;
#ifdef HAVE_LIBFLUIDSYNTH
     case MIDI_PLAYER_FLUID:
        chosen_midi = (music_player_t *)&fl_player;
        break;
#endif
     case MIDI_PLAYER_LIBRETRO: /* raw MIDI out to the frontend */
        chosen_midi = (music_player_t *)&libretro_midi_player;
        break;
     default:
        chosen_midi = (music_player_t *)&opl_synth_player;
        break;
  }

  /* Now you can hear title music in deca.wad
   * http://www.doomworld.com/idgames/index.php?id=8808
   * Ability to use mp3 and ogg as inwad lump */

  if (!data || len < 4)       /* nothing to play */
     chosen_midi = NULL;
  else if (len > 4 && memcmp(data, "MUS", 3) != 0)
  {
     /* The header has no MUS signature
      * Let's try to load this song with the music players */
     int i;
     for (i = 0; i < NUM_MUS_PLAYERS; i++)
     {
        const music_player_t *p = music_players[i];

        /* Skip MIDI players the user did not select.  Non-MIDI
         * players (e.g. mp_player) are not in this skip set, so
         * MP3-as-music streams keep working under any midi_player
         * value -- including "Off". */
        if (p == &opl_synth_player && chosen_midi != (music_player_t *)&opl_synth_player)
           continue;
#ifdef HAVE_LIBFLUIDSYNTH
        if (p == &fl_player && chosen_midi != (music_player_t *)&fl_player)
           continue;
#endif
        if (p == &libretro_midi_player && chosen_midi != (music_player_t *)&libretro_midi_player)
           continue;
        if (p == &sc55_player && chosen_midi != (music_player_t *)&sc55_player)
           continue;
        if (p == &sc88_player && chosen_midi != (music_player_t *)&sc88_player)
           continue;

        music_handle = p->registersong(data, len);
        if (music_handle)
        {
           current_player = (music_player_t *)p;
           break;
        }
     }
  }

  /* e6y: from Chocolate-Doom
   * Assume a MUS file and try to convert -- but only if the user
   * has a MIDI player selected.  Under "Off", we skip the whole
   * mus2mid path; the song fails to load and I_PlaySong's
   * current_player guard turns playback into a no-op. */
  if (!music_handle && chosen_midi)
  {
     int result;
     MEMFILE *instream  = mem_fopen_read(data, len);
     MEMFILE *outstream = mem_fopen_write();

     /* e6y: from chocolate-doom
      * New mus -> mid conversion code thanks to Ben Ryves <benryves@benryves.com>
      * This plays back a lot of music closer to Vanilla Doom - eg. tnt.wad map02 */
     result = mus2mid(instream, outstream);

     if (result != 0)
     {
        size_t muslen = len;
        const unsigned char *musptr = data;

        // haleyjd 04/04/10: scan forward for a MUS header. Evidently DMX was
        // capable of doing this, and would skip over any intervening data. That,
        // or DMX doesn't use the MUS header at all somehow.
        while (muslen > sizeof(musheader))
        {
           // if we found a likely header start, reset the mus pointer to that location,
           // otherwise just leave it alone and pray.
           if (!strncmp((const char*)musptr, "MUS\x1a", 4))
           {
              mem_fclose(instream);
              instream = mem_fopen_read(musptr, muslen);
              result   = mus2mid(instream, outstream);
              break;
           }

           musptr++;
           muslen--;
        }
     }

     if (result == 0)
     {
        void *outbuf;
        size_t outbuf_len;
        mem_get_buf(outstream, &outbuf, &outbuf_len);
        music_handle = chosen_midi->registersong(outbuf, outbuf_len);
        if(music_handle)
           current_player = chosen_midi;
     }

     mem_fclose(instream);
     mem_fclose(outstream);
  }

  /* Failed to load */
  if (!music_handle)
     lprintf(LO_ERROR, "I_RegisterSong: couldn't load music song.\n");

  return !!music_handle;
}

// Is the song playing?
int I_QrySongPlaying(int handle)
{
  handle = 0;
  (void)handle;
  return looping || musicdies > gametic;
}

/* Is the currently registered music being decoded by mp_player
 * (an MP3 stream)?  Used by S_RestartMusic to decide whether a
 * MIDI-hardware change should trigger a restart -- mp_player is
 * not a MIDI player and is unaffected by the midi_player setting,
 * so its tracks must not be torn down. */
int I_MusicIsMP3(void)
{
   return current_player == (music_player_t *)&mp_player;
}

/* The libretro raw-MIDI player declines to register a song while the
 * frontend's MIDI output is not yet available (e.g. the MIDI driver is
 * still coming up during the first frames after load).  That is exactly
 * when the very first track -- the title music -- is registered, so it
 * would stay silent forever: S_ChangeMusic latches mus_playing and never
 * retries.  This reports whether the user has the libretro MIDI player
 * selected and that output is now available, so the per-frame music
 * update can re-register a track that was deferred.  Returns 0 unless
 * the libretro player is the chosen MIDI backend and it is ready now. */
int I_MidiLibretroReady(void)
{
   int is_libretro_selected = (midi_player == MIDI_PLAYER_LIBRETRO);
   if (is_libretro_selected)
      return I_LibretroMidiAvailable();
   return 0;
}

// try register external music file (not in WAD)
int I_RegisterMusicFile( const char* filename, musicinfo_t *song )
{
  int len = M_ReadFile(filename, (uint8_t**) &song_data);
  if (len == -1)
  {
     if (log_cb)
        log_cb(RETRO_LOG_WARN, "Couldn't read %s\n", filename);
     return 1;
  }

  if (!I_RegisterSong(song_data, len))
  {
     free(song_data);
     song_data = NULL;
     if (log_cb)
        log_cb(RETRO_LOG_WARN, "Couldn't load music from %s\n", filename);
     return 1;
  }

  song->data    = 0;
  song->handle  = 0;
  song->lumpnum = 0;
  return 0;
}

void I_InitMusic(void)
{
   int i;
   for (i = 0; music_players[i]; i++)
      music_players[i]->init (SAMPLERATE);
   music_system_up = 1;
}

void I_ShutdownMusic(void)
{
   int i;
   for (i = 0; music_players[i]; i++)
      music_players[i]->shutdown ();
   music_system_up = 0;
}

/* Sets the output rate, snapped to one the core renders at.  Sounds
 * that are playing go on at the new rate; the music players are brought
 * up again at it, and the caller restarts the song (S_RestartMusic), as
 * a player's per-song state is derived from the rate. */
int I_SetSoundRate(int rate)
{
   int old_rate = snd_samplerate_output;

   if      (rate <= (SND_SAMPLERATE_32K + SND_SAMPLERATE_44K) / 2)
      rate = SND_SAMPLERATE_32K;
   else if (rate <= (SND_SAMPLERATE_44K + SND_SAMPLERATE_48K) / 2)
      rate = SND_SAMPLERATE_44K;
   else if (rate <= (SND_SAMPLERATE_48K + SND_SAMPLERATE_96K) / 2)
      rate = SND_SAMPLERATE_48K;
   else
      rate = SND_SAMPLERATE_96K;

   if (rate == old_rate)
      return old_rate;

   snd_samplerate_output = rate;

   if (snd_mixer_rate)
   {
      static voice_t keep[NUM_VOICES + NUM_FADING];
      int i;
      memcpy(keep, voices, sizeof(keep));
      I_MixerSetup();
      memcpy(voices, keep, sizeof(keep));
      for (i = 0; i < NUM_VOICES + NUM_FADING; i++)
         if (voices[i].pcm)
            I_VoiceStep(&voices[i]);
      mus_cut = 1;
   }

   if (music_system_up)
   {
      int i;
      for (i = 0; music_players[i]; i++)
      {
         music_players[i]->shutdown();
         music_players[i]->init(SAMPLERATE);
      }
   }

   if (log_cb)
      log_cb(RETRO_LOG_INFO, "I_SetSoundRate: output rate %d Hz\n", rate);

   return rate;
}

/* ------------------------------------------------------------------ */
/* The mixer in a save state                                           */
/* ------------------------------------------------------------------ */

/* Every sound playing and fading, the frames the limiter keeps back,
 * the limiter, the dither and the steps still dying away: a load puts
 * all of it back, so what is heard after it is what was heard after
 * the save.  The bytes are this build's own structs. */
#define SND_STATE_MAGIC 0x31444e53u   /* "SND1" */

typedef struct
{
   uint32_t magic;
   int32_t  rate;
   int32_t  look;
   int32_t  pending;
   int32_t  handle;
   uint32_t frame_acc, frame_fps;
   float    kept;
   float    mus_last[2];
   int32_t  mus_cut, mus_fade;
   float    mus_gain_now, mus_gain_to;
} snd_state_t;

size_t I_SoundStateSize(void)
{
   return sizeof(snd_state_t) + sizeof(voices) + sizeof(snd_limit)
        + sizeof(snd_dither) + SNDK_LOOK_MAX * 2 * sizeof(float)
        + SNDK_RING * 2 * sizeof(float);
}

size_t I_SoundStateSave(void *dest, size_t cap)
{
   unsigned char *p = (unsigned char *)dest;
   snd_state_t    h;
   int            i;

   if (!snd_mixer_rate || cap < I_SoundStateSize())
      return 0;
   memset(&h, 0, sizeof(h));
   h.magic        = SND_STATE_MAGIC;
   h.rate         = snd_mixer_rate;
   h.look         = snd_limit.look;
   h.pending      = snd_steps.pending;
   h.handle       = currenthandle;
   h.frame_acc    = snd_frame_acc;
   h.frame_fps    = snd_frame_fps;
   h.kept         = snd_kept;
   h.mus_last[0]  = mus_last[0];
   h.mus_last[1]  = mus_last[1];
   h.mus_cut      = mus_cut;
   h.mus_fade     = mus_fade;
   h.mus_gain_now = mus_gain_now;
   h.mus_gain_to  = mus_gain_to;
   memcpy(p, &h, sizeof(h));                       p += sizeof(h);
   memcpy(p, voices, sizeof(voices));
   /* where a sound's samples are is found again from which sound it is */
   for (i = 0; i < NUM_VOICES + NUM_FADING; i++)
   {
      unsigned char *at = p + (size_t)i * sizeof(voice_t)
                        + offsetof(voice_t, pcm);
      memset(at, voices[i].pcm ? 0xff : 0, sizeof(voices[i].pcm));
   }
   p += sizeof(voices);
   memcpy(p, &snd_limit, sizeof(snd_limit));       p += sizeof(snd_limit);
   memcpy(p, &snd_dither, sizeof(snd_dither));     p += sizeof(snd_dither);
   memcpy(p, snd_buf, (size_t)h.look * 2 * sizeof(float));
   p += (size_t)h.look * 2 * sizeof(float);
   for (i = 0; i < h.pending; i++)
   {
      memcpy(p, snd_steps.ring + ((snd_steps.rpos + i) & (SNDK_RING - 1)) * 2,
            2 * sizeof(float));
      p += 2 * sizeof(float);
   }
   return (size_t)(p - (unsigned char *)dest);
}

int I_SoundStateLoad(const void *src, size_t size)
{
   const unsigned char *p = (const unsigned char *)src;
   snd_state_t          h;
   size_t               need;
   int                  i;

   if (size < sizeof(h))
      return 0;
   memcpy(&h, p, sizeof(h));
   p += sizeof(h);
   if (h.magic != SND_STATE_MAGIC)
      return 0;
   if (snd_mixer_rate != SAMPLERATE)
      I_MixerSetup();
   /* saved at another output rate: the sounds stop, as a level's do */
   if (h.rate != snd_mixer_rate || h.look != snd_limit.look
         || h.pending < 0 || h.pending > SNDK_RING)
   {
      I_MixerSetup();
      return 0;
   }
   need = sizeof(h) + sizeof(voices) + sizeof(snd_limit) + sizeof(snd_dither)
        + ((size_t)h.look + (size_t)h.pending) * 2 * sizeof(float);
   if (size < need)
      return 0;

   memcpy(voices, p, sizeof(voices));              p += sizeof(voices);
   for (i = 0; i < NUM_VOICES + NUM_FADING; i++)
   {
      voice_t *v = &voices[i];
      if (!v->pcm)
         continue;
      if (v->sfxid < 0 || v->sfxid >= sfx_tab_size || !sfx_tab[v->sfxid].pcm
            || sfx_tab[v->sfxid].len != v->len
            || sfx_tab[v->sfxid].fmt != v->fmt || v->idx >= v->len)
         memset(v, 0, sizeof(*v));
      else
         v->pcm = sfx_tab[v->sfxid].pcm;
   }
   memcpy(&snd_limit, p, sizeof(snd_limit));       p += sizeof(snd_limit);
   memcpy(&snd_dither, p, sizeof(snd_dither));     p += sizeof(snd_dither);
   memcpy(snd_buf, p, (size_t)h.look * 2 * sizeof(float));
   p += (size_t)h.look * 2 * sizeof(float);
   memset(snd_steps.ring, 0, sizeof(snd_steps.ring));
   snd_steps.rpos    = 0;
   snd_steps.pending = h.pending;
   memcpy(snd_steps.ring, p, (size_t)h.pending * 2 * sizeof(float));

   currenthandle = h.handle;
   snd_frame_acc = h.frame_acc;
   snd_frame_fps = h.frame_fps;
   snd_kept      = h.kept;
   mus_last[0]   = h.mus_last[0];
   mus_last[1]   = h.mus_last[1];
   /* a song the load moved comes in under what was playing; one put
    * back exactly carries on */
   mus_cut       = mus_exact ? h.mus_cut : (h.mus_cut | mus_cut);
   mus_exact     = 0;
   mus_fade      = h.mus_fade;
   mus_gain_now  = h.mus_gain_now;
   mus_gain_to   = h.mus_gain_to;
   return 1;
}
