/* Ogg Vorbis music player backend.
 *
 * Many modern mods ship their music as Ogg Vorbis (.ogg) lumps under music/
 * rather than MIDI/MUS, MP3 or tracker modules.  This wraps libretro-common's
 * rvorbis decoder (libretro/libretro-common/formats/vorbis/rvorbis.c) in the
 * engine's music_player_t interface, so an Ogg lump autodetects and plays
 * alongside the other backends.
 *
 * rvorbis decodes interleaved signed-16 stereo at the stream's own sample
 * rate; the engine mixer wants interleaved signed-16 stereo at the rate passed
 * to init().  render() pulls a burst of source frames and linearly resamples
 * them to the output rate (a 16.16 fractional step, the same scheme the sfx
 * loader uses), so any Ogg sample rate plays at the correct pitch.  Looping
 * seeks the decoder back to the start. */

#include <stdlib.h>
#include <string.h>

#include "lprintf.h"
#include "musicplayer.h"

#include <formats/rvorbis.h>

#include "snd_stream.h"

static rvorbis     *ogg_v;
static const void  *ogg_data;       /* the lump (owned by the caller) */
static int          ogg_len;
static int          ogg_rate;       /* engine output rate */
static int          ogg_src_rate;   /* stream's native rate */
static int          ogg_channels;
static int          ogg_volume;     /* 0..15 */
static int          ogg_looping;
static int          ogg_playing;
static int          ogg_paused;

/* The decoder writes into this; it is read at the output rate. */
static snd_stream_t ogg_stream;
/* Frames the decoder has delivered since the last (re)start or seek --
 * the decoder-side position rvorbis has no getter for.  Serialized so a
 * save state can re-seek to the same spot (accuracy within one decode
 * burst, matching what stb_vorbis's get_sample_offset used to give). */
static unsigned     ogg_decode_pos;

static const char *ogg_name(void)
{
  return "rvorbis Ogg player";
}

static int ogg_init(int samplerate)
{
  ogg_rate = samplerate;
  return 1;
}

static void ogg_close_stream(void)
{
  if (ogg_v)
  {
    rvorbis_close(ogg_v);
    ogg_v = NULL;
  }
}

static void ogg_shutdown(void)
{
  ogg_close_stream();
  ogg_data    = NULL;
  ogg_playing = 0;
}

static void ogg_setvolume(int v)
{
  ogg_volume = v;
}

static void ogg_pause(void)
{
  ogg_paused = 1;
}

static void ogg_resume(void)
{
  ogg_paused = 0;
}

static const void *ogg_registersong(const void *data, unsigned len)
{
  const unsigned char *d = (const unsigned char *)data;
  rvorbis_info info;
  int err = 0;

  /* Ogg streams start with the "OggS" capture pattern. */
  if (len < 4 || d[0] != 'O' || d[1] != 'g' || d[2] != 'g' || d[3] != 'S')
    return NULL;

  ogg_close_stream();
  ogg_v = rvorbis_open_memory(d, (int)len, &err, NULL);
  if (!ogg_v)
    return NULL;

  info         = rvorbis_get_info(ogg_v);
  ogg_src_rate = info.sample_rate ? (int)info.sample_rate : ogg_rate;
  ogg_channels = info.channels > 0 ? info.channels : 2;
  ogg_data     = data;
  ogg_len      = (int)len;
  ogg_playing  = 0;
  ogg_paused   = 0;
  snds_reset(&ogg_stream, (unsigned)ogg_src_rate, (unsigned)ogg_rate);
  ogg_decode_pos = 0;
  return data;
}

static void ogg_unregistersong(const void *handle)
{
  (void)handle;
  ogg_close_stream();
  ogg_data    = NULL;
  ogg_playing = 0;
}

static void ogg_play(const void *handle, int looping)
{
  (void)handle;
  ogg_looping = looping;
  ogg_playing = 1;
  ogg_paused  = 0;
  if (ogg_v)
    rvorbis_seek_start(ogg_v);
  snds_reset(&ogg_stream, (unsigned)ogg_src_rate, (unsigned)ogg_rate);
  ogg_decode_pos = 0;
}

static void ogg_stop(void)
{
  ogg_playing = 0;
}

/* Decodes up to `frames` stereo frames straight into dst; 0 at the end
 * of a stream that does not loop. */
static int ogg_fill(float *dst, int frames)
{
  int got = rvorbis_get_samples_float_interleaved(ogg_v, 2, dst, frames * 2);
  if (got <= 0 && ogg_looping)
  {
    rvorbis_seek_start(ogg_v);
    ogg_decode_pos = 0;
    got = rvorbis_get_samples_float_interleaved(ogg_v, 2, dst, frames * 2);
  }
  if (got <= 0)
    return 0;
  ogg_decode_pos += (unsigned)got;
  return got;
}

static void ogg_render_float(void *dest, unsigned nsamp)
{
  if (!ogg_playing || ogg_paused || !ogg_v)
  {
    memset(dest, 0, nsamp * 8);   /* float stereo: 8 bytes per frame */
    return;
  }
  snds_render(&ogg_stream, (float *)dest, (int)nsamp, ogg_fill);
  if (ogg_stream.ended)
    ogg_playing = 0;
}

/* Save/restore playback position so a save state (and, importantly, runahead
 * and rewind, which save and restore every frame) resumes the music at the
 * right spot instead of forcing the generic layer's render-replay -- which for
 * an Ogg stream would re-decode from the start every restore.  The fast path
 * records the decoder's current sample offset; restore re-seeks the same
 * stream there.  Accuracy is to within one decode burst (sub-100ms), which is
 * inaudible, and avoids the O(position) replay walk entirely.
 *
 * Wire format (little-endian-host, matching the other backends):
 *   uint32_t magic   = 'OGGS'
 *   uint32_t version = 1
 *   uint32_t looping
 *   int32_t  sample_offset   (decoder position; <0 = unknown -> defer) */
#define OGG_STATE_MAGIC   0x4F474753u  /* 'OGGS' */
#define OGG_STATE_VERSION 1u

static size_t ogg_serialize(void *dest, size_t cap)
{
  unsigned int hdr[3];
  int          off;
  size_t       need = sizeof hdr + sizeof off;

  if (!ogg_v || !ogg_playing)
    return 0;                 /* nothing playing -> no state to record */
  off = (int)ogg_decode_pos;
  if (off < 0)
    return 0;                 /* implausible position -> let the generic layer cope */
  if (!dest)
    return need;              /* size-query mode */
  if (cap < need)
    return 0;
  hdr[0] = OGG_STATE_MAGIC;
  hdr[1] = OGG_STATE_VERSION;
  hdr[2] = (unsigned int)(ogg_looping ? 1 : 0);
  memcpy(dest, hdr, sizeof hdr);
  memcpy((unsigned char *)dest + sizeof hdr, &off, sizeof off);
  return need;
}

static int ogg_unserialize(const void *src, size_t size)
{
  unsigned int hdr[3];
  int          off;

  if (!ogg_v)                                       return 0;
  if (size < sizeof hdr + sizeof off)               return 0;
  memcpy(hdr, src, sizeof hdr);
  if (hdr[0] != OGG_STATE_MAGIC)                    return 0;
  if (hdr[1] != OGG_STATE_VERSION)                  return 0;
  memcpy(&off, (const unsigned char *)src + sizeof hdr, sizeof off);
  if (off < 0)                                      return 0;

  ogg_looping = (hdr[2] != 0);
  if (!rvorbis_seek(ogg_v, (unsigned)off))
    return 0;                 /* seek failed -> defer to render-replay */
  ogg_decode_pos = (unsigned)off;
  /* drop the resampler buffer so render() refills from the sought position */
  snds_reset(&ogg_stream, (unsigned)ogg_src_rate, (unsigned)ogg_rate);
  ogg_playing  = 1;
  ogg_paused   = 0;
  return 1;
}

const music_player_t ogg_player =
{
  ogg_name,
  ogg_init,
  ogg_shutdown,
  ogg_setvolume,
  ogg_pause,
  ogg_resume,
  ogg_registersong,
  ogg_unregistersong,
  ogg_play,
  ogg_stop,
  NULL,   /* float only */
  ogg_serialize,
  ogg_unserialize,
  ogg_render_float
};
