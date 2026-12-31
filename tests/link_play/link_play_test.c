/* Link play: several copies of the core in one process, joined by a
 * link bus this host implements from libretro.h.
 *
 *   ./link_play_test core.so iwad.wad [mode] [dir]
 *
 * Each console is its own copy of the core file, so each has its own
 * globals.  The bus here is the simple case the header allows: every
 * port on one clock, every console run one frame per step.  It fails
 * the run if a core ever asks for an advance that a frontend would have
 * to make wait.
 *
 * The host can also be a bad cable: it can hold packets back, drop
 * them, change them in flight, pull the cable, and put packets of its
 * own on the bus as a console that is not there. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include "libretro.h"
#define RANDOM_PAD_ONLY
#include "../random_play/random_pad.h"

#define MAXC       3
#define MAXMSG     4096
#define MAXPAYLOAD 256
#define LOGMAX     16384

struct console
{
   void *h;
   void (*retro_init)(void);
   void (*retro_deinit)(void);
   void (*retro_run)(void);
   size_t (*retro_serialize_size)(void);
   bool (*retro_serialize)(void*, size_t);
   bool (*retro_unserialize)(const void*, size_t);
   bool (*retro_load_game)(const struct retro_game_info*);
   void (*retro_unload_game)(void);
   void (*retro_set_environment)(retro_environment_t);
   void (*retro_set_video_refresh)(retro_video_refresh_t);
   void (*retro_set_audio_sample)(retro_audio_sample_t);
   void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*retro_set_input_poll)(retro_input_poll_t);
   void (*retro_set_input_state)(retro_input_state_t);
   int loaded;
   int offer;          /* the environment call answers */
   int attached;
   int cabled;
   int topo;           /* a membership change to report */
   int in_run;
   uint64_t local, promise, grant;
   int promise_valid;
   int peeked;         /* index of the message lent, or -1 */
   unsigned long frame_hash;
   int pixfmt;
   const void *fb; unsigned fw, fh; size_t fpitch;
   char log[LOGMAX];
   size_t loglen;
   /* what its command packets said */
   long last_tic;
   long cmds;
   uint32_t hash[4096];
   long hash_tic[4096];
};

struct message
{
   int used, from, to;
   uint64_t stamp, seq;
   size_t len;
   unsigned char data[MAXPAYLOAD];
};

static struct console C[MAXC];
static int ncons, cur, frame_no;
static struct message *msgs;
static uint64_t msg_seq;
static const char *shot_dir;
static int verbose;

/* the checks */
static long would_wait, bad_calls, hash_agreed, hash_differ, tic_gaps;
static int failures;

/* the bad cable */
static int hold_from = -1;                /* packets of a console held back */
static uint64_t hold_until;               /* until this tick */
static int drop_from = -1;                /* or dropped */
static int flip_version_from = -1;
static int flip_cmd_from = -1, flip_cmds;
static int fake_peer;                     /* the host is a console itself */
static void (*fake_on_send)(const unsigned char *p, size_t len);

static void fail(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   printf("FAIL: ");
   vprintf(fmt, ap);
   printf("\n");
   va_end(ap);
   failures++;
}

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
   char line[1024];
   va_list ap;
   size_t n;
   va_start(ap, fmt);
   vsnprintf(line, sizeof(line), fmt, ap);
   va_end(ap);
   if (verbose)
      fprintf(stderr, "c%d: %s", cur, line);
   if (level < RETRO_LOG_INFO || strncmp(line, "Link:", 5))
      return;
   if (verbose < 1 && getenv("LINK_LOG"))
      fprintf(stderr, "c%d f%d: %s", cur, frame_no, line);
   n = strlen(line);
   if (cur < 0 || cur >= MAXC)
      return;
   if (C[cur].loglen + n + 1 < LOGMAX)
   {
      memcpy(C[cur].log + C[cur].loglen, line, n + 1);
      C[cur].loglen += n;
   }
}

static int saw(int k, const char *text)
{
   return strstr(C[k].log, text) != NULL;
}

static void forget_logs(void)
{
   int k;
   for (k = 0; k < MAXC; k++)
   {
      C[k].log[0] = 0;
      C[k].loglen = 0;
   }
}

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
   struct console *c = &C[cur];
   unsigned long hsh = 2166136261UL;
   size_t bpp = c->pixfmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
   unsigned y;
   size_t x;
   if (!data)
      return;
   for (y = 0; y < h; y++)
   {
      const unsigned char *p = (const unsigned char*)data + y * pitch;
      for (x = 0; x < w * bpp; x++)
         hsh = (hsh ^ p[x]) * 16777619UL;
   }
   c->frame_hash = hsh & 0xffffffffUL;
   c->fb = data; c->fw = w; c->fh = h; c->fpitch = pitch;
}

static void shot(int k, const char *name)
{
   struct console *c = &C[k];
   char path[1024];
   FILE *f;
   unsigned x, y;
   if (!shot_dir || !c->fb)
      return;
   snprintf(path, sizeof(path), "%s/%s.ppm", shot_dir, name);
   f = fopen(path, "wb");
   if (!f)
      return;
   fprintf(f, "P6\n%u %u\n255\n", c->fw, c->fh);
   for (y = 0; y < c->fh; y++)
   {
      const unsigned char *p = (const unsigned char*)c->fb + y * c->fpitch;
      for (x = 0; x < c->fw; x++)
      {
         unsigned char rgb[3];
         if (c->pixfmt == RETRO_PIXEL_FORMAT_XRGB8888)
         {
            rgb[0] = p[x * 4 + 2]; rgb[1] = p[x * 4 + 1]; rgb[2] = p[x * 4];
         }
         else
         {
            unsigned v = p[x * 2] | (p[x * 2 + 1] << 8);
            rgb[0] = (unsigned char)(((v >> 11) & 31) * 255 / 31);
            rgb[1] = (unsigned char)(((v >> 5) & 63) * 255 / 63);
            rgb[2] = (unsigned char)((v & 31) * 255 / 31);
         }
         fwrite(rgb, 1, 3, f);
      }
   }
   fclose(f);
   printf("  wrote %s\n", path);
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll(void) { }

/* Buttons: a press list per console, and a way of playing once in a game */
struct press { int frame; unsigned id; };
static struct press presses[MAXC][64];
static int npresses[MAXC];
static int playing[MAXC];
/* or a pad of its own for each that no one holds, as in random_play */
static int random_game;
static unsigned pad_seed[MAXC], pad_now[MAXC], pad_held[MAXC];

static void press(int k, int frame, unsigned id)
{
   if (npresses[k] < 64)
   {
      presses[k][npresses[k]].frame = frame;
      presses[k][npresses[k]].id    = id;
      npresses[k]++;
   }
}

static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   int n;
   (void)i;
   if (p != 0 || d != RETRO_DEVICE_JOYPAD)
      return 0;
   for (n = 0; n < npresses[cur]; n++)
      if (presses[cur][n].frame == frame_no && presses[cur][n].id == id)
         return 1;
   if (!playing[cur])
      return 0;
   if (random_game)
      return id < 16 ? (int16_t)((pad_held[cur] >> id) & 1) : 0;
   /* each console moves its own way */
   switch (cur)
   {
      case 0:
         return id == RETRO_DEVICE_ID_JOYPAD_UP
             || (id == RETRO_DEVICE_ID_JOYPAD_LEFT && (frame_no / 50) % 3 == 0)
             || (id == RETRO_DEVICE_ID_JOYPAD_X && (frame_no / 20) % 4 == 0);
      case 1:
         return (id == RETRO_DEVICE_ID_JOYPAD_RIGHT && (frame_no / 30) % 2 == 0)
             || (id == RETRO_DEVICE_ID_JOYPAD_UP && (frame_no / 70) % 2 == 1)
             || (id == RETRO_DEVICE_ID_JOYPAD_R && (frame_no / 40) % 3 == 1)
             || (id == RETRO_DEVICE_ID_JOYPAD_X && (frame_no / 15) % 5 == 0);
      default:
         return (id == RETRO_DEVICE_ID_JOYPAD_DOWN && (frame_no / 45) % 2 == 0)
             || (id == RETRO_DEVICE_ID_JOYPAD_LEFT && (frame_no / 25) % 2 == 1);
   }
}

/* ---- the bus ---- */

static int bus_index(int k, unsigned *count)
{
   int i, index = -1;
   unsigned n = 0;
   for (i = 0; i < ncons + fake_peer; i++)
   {
      if (i < ncons && !(C[i].attached && C[i].cabled))
         continue;
      if (i == k)
         index = (int)n;
      n++;
   }
   if (k >= ncons || !(C[k].attached && C[k].cabled) || n < 2)
   {
      index = -1;
      n     = 0;
   }
   if (count)
      *count = n;
   return index;
}

static struct console *port_console(retro_link_port_t *handle)
{
   struct console *c = (struct console*)handle;
   if (c != &C[cur])
   {
      bad_calls++;
      return NULL;
   }
   return c;
}

static retro_link_port_t *RETRO_CALLCONV bus_attach(unsigned port,
      const char *protocol_id, uint64_t clock_rate)
{
   if (port != 0 || !protocol_id || strcmp(protocol_id, "doom-net") || !clock_rate)
   {
      bad_calls++;
      return NULL;
   }
   C[cur].attached = 1;
   C[cur].topo     = 1;
   return (retro_link_port_t*)&C[cur];
}

static void RETRO_CALLCONV bus_detach(retro_link_port_t *handle)
{
   struct console *c = port_console(handle);
   if (c)
      c->attached = 0;
}

static int RETRO_CALLCONV bus_peers(retro_link_port_t *handle, unsigned *count)
{
   if (!port_console(handle))
   {
      if (count)
         *count = 0;
      return -1;
   }
   return bus_index(cur, count);
}

static void bus_queue(int from, int to, uint64_t stamp, const void *buf, size_t len)
{
   int i;
   for (i = 0; i < MAXMSG; i++)
      if (!msgs[i].used)
         break;
   if (i == MAXMSG)
   {
      fail("bus full");
      return;
   }
   msgs[i].used  = 1;
   msgs[i].from  = from;
   msgs[i].to    = to;
   msgs[i].stamp = stamp;
   msgs[i].seq   = msg_seq++;
   msgs[i].len   = len;
   memcpy(msgs[i].data, buf, len);
}

/* What a console's command packets say: tics in order, and the same
 * state hash after a tic on every console */
static void watch(int from, const unsigned char *p, size_t len)
{
   struct console *c = &C[from];
   long tic, ctic;
   uint32_t hash;
   int k;
   if (len != 30 || p[0] != 'D' || p[1] != 'L' || p[3] != 6)
      return;
   tic  = (long)(p[8] | (p[9] << 8) | (p[10] << 16) | ((uint32_t)p[11] << 24));
   ctic = (long)(int32_t)(p[12] | (p[13] << 8) | (p[14] << 16) | ((uint32_t)p[15] << 24));
   hash = p[16] | (p[17] << 8) | (p[18] << 16) | ((uint32_t)p[19] << 24);
   if (tic != 0 && tic != c->last_tic + 1)
      tic_gaps++;
   c->last_tic = tic;
   c->cmds++;
   if (ctic < 0)
      return;
   c->hash[ctic & 4095]     = hash;
   c->hash_tic[ctic & 4095] = ctic;
   for (k = 0; k < ncons; k++)
   {
      if (k == from || C[k].hash_tic[ctic & 4095] != ctic)
         continue;
      if (C[k].hash[ctic & 4095] == hash)
         hash_agreed++;
      else
      {
         if (!hash_differ && getenv("LINK_LOG"))
            fprintf(stderr, "hash differs at tic %ld (frame %d)\n", ctic, frame_no);
         hash_differ++;
      }
   }
}

static bool RETRO_CALLCONV bus_send(retro_link_port_t *handle, uint64_t tick,
      unsigned to, const void *buf, size_t len)
{
   struct console *c = port_console(handle);
   unsigned char tmp[MAXPAYLOAD];
   int k;
   if (!c || !c->attached || len > RETRO_LINK_MAX_PAYLOAD || (!buf && len))
      return false;
   if (!c->in_run || tick < c->local)
      bad_calls++;
   if (tick < c->promise)
      tick = c->promise;
   if (bus_index(cur, NULL) < 0)
      return true;
   if (to != RETRO_LINK_BROADCAST || len > MAXPAYLOAD)
   {
      bad_calls++;
      return false;
   }
   memcpy(tmp, buf, len);
   watch(cur, tmp, len);
   if (fake_on_send)
      fake_on_send(tmp, len);
   if (cur == drop_from)
      return true;
   if (cur == hold_from && tick < hold_until)
      tick = hold_until;
   if (cur == flip_version_from && len > 2)
      tmp[2] ^= 0x40;
   if (cur == flip_cmd_from && len == 30 && tmp[3] == 6 && flip_cmds > 0)
   {
      /* a step, a turn and the use button: one of them moves the player
       * whether it is alive or waiting to be reborn */
      tmp[20] ^= 0x10;
      tmp[23] ^= 0x10;
      tmp[27] ^= 0x02;
      flip_cmds--;
   }
   for (k = 0; k < ncons; k++)
      if (k != cur && C[k].attached && C[k].cabled)
         bus_queue(cur, k, tick, tmp, len);
   return true;
}

static int bus_next(struct console *c)
{
   int i, best = -1;
   int k = (int)(c - C);
   for (i = 0; i < MAXMSG; i++)
   {
      if (!msgs[i].used || msgs[i].to != k || msgs[i].stamp >= c->grant)
         continue;
      if (best < 0 || msgs[i].stamp < msgs[best].stamp
            || (msgs[i].stamp == msgs[best].stamp
               && (msgs[i].from < msgs[best].from
                  || (msgs[i].from == msgs[best].from
                     && msgs[i].seq < msgs[best].seq))))
         best = i;
   }
   return best;
}

static unsigned from_index(int from)
{
   int i = bus_index(from, NULL);
   return i < 0 ? 0 : (unsigned)i;
}

static const void *RETRO_CALLCONV bus_peek(retro_link_port_t *handle,
      uint64_t *tick, unsigned *from, size_t *len)
{
   struct console *c = port_console(handle);
   int i;
   if (len)
      *len = 0;
   if (!c || !c->in_run)
      return NULL;
   i = bus_next(c);
   c->peeked = i;
   if (i < 0)
      return NULL;
   if (tick)
      *tick = msgs[i].stamp;
   if (from)
      *from = msgs[i].from >= ncons ? (unsigned)ncons : from_index(msgs[i].from);
   if (len)
      *len = msgs[i].len;
   return msgs[i].data;
}

static bool RETRO_CALLCONV bus_recv(retro_link_port_t *handle, uint64_t *tick,
      unsigned *from, void *buf, size_t *len)
{
   struct console *c = port_console(handle);
   int i;
   if (!c || !c->in_run)
   {
      if (len)
         *len = 0;
      return false;
   }
   i = bus_next(c);
   if (!buf)
   {
      if (i < 0)
         return false;
      msgs[i].used = 0;
      c->peeked    = -1;
      return true;
   }
   if (!len)
      return false;
   if (i < 0)
   {
      *len = 0;
      return false;
   }
   if (*len < msgs[i].len)
   {
      *len = msgs[i].len;
      return false;
   }
   memcpy(buf, msgs[i].data, msgs[i].len);
   *len = msgs[i].len;
   if (tick)
      *tick = msgs[i].stamp;
   if (from)
      *from = msgs[i].from >= ncons ? (unsigned)ncons : from_index(msgs[i].from);
   msgs[i].used = 0;
   return true;
}

static uint64_t RETRO_CALLCONV bus_advance(retro_link_port_t *handle,
      uint64_t local_tick, uint64_t safe_tick, uint64_t request_tick,
      uint32_t *wake_flags)
{
   struct console *c = port_console(handle);
   int k;
   if (wake_flags)
      *wake_flags = RETRO_LINK_WAKE_NONE;
   if (!c || !c->attached)
   {
      if (wake_flags)
         *wake_flags = RETRO_LINK_WAKE_DETACHED;
      return RETRO_LINK_UNBOUNDED;
   }
   if (!c->in_run || safe_tick < local_tick || request_tick < local_tick
         || request_tick > safe_tick || local_tick < c->local)
      bad_calls++;
   c->local = local_tick;
   if (!c->promise_valid || safe_tick > c->promise)
      c->promise = safe_tick;
   c->promise_valid = 1;
   if (wake_flags && c->topo)
   {
      *wake_flags = RETRO_LINK_WAKE_TOPOLOGY;
      c->topo     = 0;
   }
   if (bus_index(cur, NULL) < 0)
   {
      c->grant = RETRO_LINK_UNBOUNDED;
      return c->grant;
   }
   /* a frontend would make this advance wait for the peer */
   for (k = 0; k < ncons; k++)
      if (k != cur && C[k].attached && C[k].cabled && C[k].promise_valid
            && request_tick > C[k].promise)
      {
         if (!would_wait && getenv("LINK_LOG"))
            fprintf(stderr, "c%d f%d: asks %llu, c%d promised %llu\n", cur,
                  frame_no, (unsigned long long)request_tick, k,
                  (unsigned long long)C[k].promise);
         would_wait++;
      }
   c->grant = request_tick;
   return c->grant;
}

static void RETRO_CALLCONV bus_advance_multi(struct retro_link_wait *const *w,
      unsigned n)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      uint32_t flags = w[i]->wake_flags;
      w[i]->grant = bus_advance(w[i]->handle, w[i]->local_tick,
            w[i]->safe_tick, w[i]->request_tick, flags ? &flags : NULL);
      w[i]->wake_flags = flags;
   }
}

static void cable(int k, int on)
{
   int i;
   if (C[k].cabled == on)
      return;
   C[k].cabled = on;
   for (i = 0; i < ncons; i++)
      C[i].topo = 1;
   for (i = 0; i < MAXMSG; i++)
      if (msgs[i].used && (msgs[i].to == k || msgs[i].from == k))
         msgs[i].used = 0;
}

/* A directory of the run's own, so no console finds a config file an
 * earlier run left: each would then start at the rate that file names */
static char sysdir[] = "./link_sys";
static char cfg_dir[2][300];

static void sweep_sysdir(const char *iwad)
{
   const char *names[2];
   int i;
   const char *base = strrchr(iwad, '/');
   char stem[256];
   char *dot;
   snprintf(stem, sizeof(stem), "%s", base ? base + 1 : iwad);
   dot = strrchr(stem, '.');
   if (dot)
      *dot = 0;
   names[0] = stem;
   names[1] = "link_other";
   for (i = 0; i < 2; i++)
   {
      char path[640];
      snprintf(cfg_dir[i], sizeof(cfg_dir[i]), "%s/%s", sysdir, names[i]);
      snprintf(path, sizeof(path), "%s/prboom.cfg", cfg_dir[i]);
      remove(path);
      rmdir(cfg_dir[i]);
   }
}

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         C[cur].pixfmt = *(const int*)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char**)data = sysdir;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool*)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         ((struct retro_variable*)data)->value = NULL;
         return false;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_LINK_INTERFACE:
      {
         struct retro_link_interface *li = (struct retro_link_interface*)data;
         if (!C[cur].offer || !li || !li->interface_version)
            return false;
         if (!li->ports || !li->ports[0] || li->ports[1]
               || strcmp(li->ports[0]->protocol_id, "doom-net")
               || !(li->ports[0]->flags & RETRO_LINK_PORT_SHARED_MEDIUM)
               || li->ports[0]->max_ports != 4)
            bad_calls++;
         li->interface_version = RETRO_LINK_INTERFACE_VERSION;
         li->attach        = bus_attach;
         li->detach        = bus_detach;
         li->peers         = bus_peers;
         li->send_msg      = bus_send;
         li->recv_msg      = bus_recv;
         li->advance       = bus_advance;
         li->advance_multi = bus_advance_multi;
         li->peek          = bus_peek;
         return true;
      }
      default:
         break;
   }
   return false;
}

/* ---- consoles ---- */

#define SYM(c, n) do { \
   *(void**)(&(c)->n) = dlsym((c)->h, #n); \
   if (!(c)->n) { fprintf(stderr, "missing %s\n", #n); exit(2); } \
} while (0)

static int copy_file(const char *from, const char *to)
{
   FILE *in = fopen(from, "rb"), *out;
   char buf[65536];
   size_t n;
   if (!in)
      return 0;
   out = fopen(to, "wb");
   if (!out)
   {
      fclose(in);
      return 0;
   }
   while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
      fwrite(buf, 1, n, out);
   fclose(in);
   fclose(out);
   return 1;
}

static void open_console(int k, const char *core)
{
   struct console *c = &C[k];
   static int copies;
   char path[64];
   /* a name of its own each time: the loader gives one copy per file, and
    * a copy stays loaded so a sanitizer can name what it finds in it */
   snprintf(path, sizeof(path), "./link_core_%d.so", copies++);
   if (!copy_file(core, path))
   {
      fprintf(stderr, "cannot copy %s\n", core);
      exit(2);
   }
   c->h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
   remove(path);
   if (!c->h)
   {
      fprintf(stderr, "dlopen: %s\n", dlerror());
      exit(2);
   }
   SYM(c, retro_init); SYM(c, retro_deinit); SYM(c, retro_run);
   SYM(c, retro_serialize_size); SYM(c, retro_serialize);
   SYM(c, retro_unserialize); SYM(c, retro_load_game);
   SYM(c, retro_unload_game); SYM(c, retro_set_environment);
   SYM(c, retro_set_video_refresh); SYM(c, retro_set_audio_sample);
   SYM(c, retro_set_audio_sample_batch); SYM(c, retro_set_input_poll);
   SYM(c, retro_set_input_state);
   cur = k;
   c->retro_set_environment(environ_cb);
   c->retro_set_video_refresh(video_refresh);
   c->retro_set_audio_sample(audio_sample);
   c->retro_set_audio_sample_batch(audio_batch);
   c->retro_set_input_poll(input_poll);
   c->retro_set_input_state(input_state);
   c->retro_init();
}

static void load_console(int k, const char *content, int offer)
{
   struct console *c = &C[k];
   struct retro_game_info info;
   memset(&info, 0, sizeof(info));
   info.path = content;
   cur          = k;
   c->offer     = offer;
   c->attached  = 0;
   c->cabled    = 1;
   c->promise_valid = 0;
   c->local = c->promise = c->grant = 0;
   c->last_tic  = -1;
   c->cmds      = 0;
   memset(c->hash_tic, 0xff, sizeof(c->hash_tic));
   if (!c->retro_load_game(&info))
   {
      fprintf(stderr, "console %d: load failed\n", k);
      exit(2);
   }
   c->loaded = 1;
}

static void unload_all(void)
{
   int k;
   for (k = 0; k < MAXC; k++)
      if (C[k].loaded)
      {
         cur = k;
         C[k].retro_unload_game();
         C[k].loaded = 0;
      }
   memset(msgs, 0, sizeof(*msgs) * MAXMSG);
   memset(npresses, 0, sizeof(npresses));
   memset(playing, 0, sizeof(playing));
   forget_logs();
   hold_from = drop_from = flip_version_from = flip_cmd_from = -1;
   fake_peer    = 0;
   fake_on_send = NULL;
   frame_no     = 0;
}

static const char *swept_iwad;

static void close_all(void)
{
   int k;
   unload_all();
   for (k = 0; k < MAXC; k++)
      if (C[k].h)
      {
         cur = k;
         C[k].retro_deinit();
         C[k].h = NULL;
      }
   if (swept_iwad)
      sweep_sysdir(swept_iwad);
}

static void run_console(int k)
{
   if (random_game && playing[k])
   {
      int stick[4];
      random_seed = pad_seed[k];
      random_now  = pad_now[k];
      random_pad((unsigned)frame_no, getenv("RANDOM_PLAY_INVENTORY") != NULL, &pad_held[k], stick);
      pad_seed[k] = random_seed;
      pad_now[k]  = random_now;
   }
   cur = k;
   C[k].in_run = 1;
   C[k].retro_run();
   C[k].in_run = 0;
}

static void step(void)
{
   int k;
   for (k = 0; k < ncons; k++)
      if (C[k].loaded)
         run_console(k);
   frame_no++;
}

static void steps(int n)
{
   while (n-- > 0)
      step();
}

/* Runs until every console's log has the text, or the frames run out */
static int until(const char *text, int limit)
{
   int k;
   while (limit-- > 0)
   {
      for (k = 0; k < ncons; k++)
         if (!saw(k, text))
            break;
      if (k == ncons)
         return 1;
      step();
   }
   return 0;
}

static void reset_checks(void)
{
   int k;
   would_wait = bad_calls = hash_agreed = hash_differ = tic_gaps = 0;
   for (k = 0; k < MAXC; k++)
   {
      C[k].last_tic = -1;
      C[k].cmds     = 0;
      memset(C[k].hash_tic, 0xff, sizeof(C[k].hash_tic));
   }
}

static void expect(int ok, const char *what)
{
   if (!ok)
      fail("%s (frame %d)", what, frame_no);
   else if (getenv("LINK_LOG"))
      printf("  ok: %s\n", what);
}

/* Console k opens the menu, goes to Link Play and starts a game */
static void menu_start(int k, int at, int deathmatch)
{
   int f = at;
   press(k, f, RETRO_DEVICE_ID_JOYPAD_START); f += 8;
   press(k, f, RETRO_DEVICE_ID_JOYPAD_DOWN);  f += 8;  /* Link Play */
   press(k, f, RETRO_DEVICE_ID_JOYPAD_A);     f += 8;  /* cursor on Start */
   if (deathmatch)
   {
      /* the menu wraps: Game is the row after Start, whatever rows the
       * game has between them */
      press(k, f, RETRO_DEVICE_ID_JOYPAD_DOWN);  f += 8;
      press(k, f, RETRO_DEVICE_ID_JOYPAD_RIGHT); f += 8;
      press(k, f, RETRO_DEVICE_ID_JOYPAD_UP);    f += 8;
   }
   press(k, f + 16, RETRO_DEVICE_ID_JOYPAD_A);
}

static void set_playing(int on)
{
   int k;
   for (k = 0; k < MAXC; k++)
      playing[k] = on;
}

static void open_consoles(const char *core, int n)
{
   int k;
   ncons = n;
   for (k = 0; k < n; k++)
      if (!C[k].h)
         open_console(k, core);
}

static void load_all(const char *iwad)
{
   int k;
   for (k = 0; k < ncons; k++)
      load_console(k, iwad, 1);
}

/* Plays n frames of a game and checks that it stayed one game */
static void play(int n, const char *what)
{
   long before[MAXC];
   int k;
   long least = 0x7fffffff;
   for (k = 0; k < ncons; k++)
      before[k] = C[k].last_tic;
   set_playing(1);
   steps(n);
   set_playing(0);
   for (k = 0; k < ncons; k++)
      if (C[k].last_tic - before[k] < least)
         least = C[k].last_tic - before[k];
   printf("  %s: %d frames, %ld tics, %ld state hashes agreed, %ld differed\n",
         what, n, least, hash_agreed, hash_differ);
   expect(least > n / 4, "the game advanced on every console");
   expect(hash_agreed > n / 4, "the consoles compared states");
   expect(hash_differ == 0, "every console had the same state after every tic");
   expect(tic_gaps == 0, "commands came in tic order");
}

static void common_checks(void)
{
   expect(would_wait == 0, "no advance would have waited");
   expect(bad_calls == 0, "every link call was well formed");
}

/* A whole game of one mode, then the faults that end one */
/* the IWAD is Hexen's: its link games carry a class a player */
static int iwad_hexen;
static int hexen_game;

static void test_game(const char *core, const char *iwad, int n, int deathmatch)
{
   const char *began = deathmatch ? "Link: deathmatch" : "Link: cooperative";
   int k;

   printf("%d consoles, %s\n", n, deathmatch ? "deathmatch" : "cooperative");
   open_consoles(core, n);
   load_all(iwad);
   reset_checks();
   steps(40);
   expect(until("Link: PEER READY", 60), "every console saw its peers ready");
   /* Hexen: the last console picks another class in its own menu, and
    * every console must come to play with the same classes */
   if (iwad_hexen)
   {
      int f = frame_no + 2;
      press(n - 1, f, RETRO_DEVICE_ID_JOYPAD_START); f += 8;
      press(n - 1, f, RETRO_DEVICE_ID_JOYPAD_DOWN);  f += 8;
      press(n - 1, f, RETRO_DEVICE_ID_JOYPAD_A);     f += 8;
      press(n - 1, f, RETRO_DEVICE_ID_JOYPAD_UP);    f += 8;  /* Class */
      press(n - 1, f, RETRO_DEVICE_ID_JOYPAD_RIGHT);
      steps(48);
      hexen_game = 1;
   }
   menu_start(0, frame_no + 2, deathmatch);
   expect(until(began, 200), "the game began on every console");
   if (hexen_game)
   {
      char want[48];
      snprintf(want, sizeof(want), n == 2 ? "Link: classes 1 2"
            : "Link: classes 1 1 2");
      for (k = 0; k < n; k++)
         expect(saw(k, want), "every console has the classes picked");
   }
   for (k = 0; k < n; k++)
   {
      char who[48];
      snprintf(who, sizeof(who), "player %d of %d", k + 1, n);
      expect(saw(k, who), "each console is its own player");
   }
   /* LINK_SOAK=frames plays longer than the lane does */
   play(getenv("LINK_SOAK") ? atoi(getenv("LINK_SOAK")) : 500, "play");

   if (n == 2 && deathmatch)
   {
      /* a peer whose packets come late: nothing waits, nothing advances */
      long a = C[0].last_tic, b = C[1].last_tic;
      hold_from  = 1;
      hold_until = C[1].promise + 30 * (C[1].promise - C[1].local);
      set_playing(1);
      steps(30);
      /* each console may make the commands its window has room for */
      expect(C[0].last_tic - a <= 2 && C[1].last_tic - b <= 4,
            "a late peer does not let the game advance");
      printf("  late peer: 30 frames ran, console 0 made %ld tics, console 1 %ld\n",
            C[0].last_tic - a, C[1].last_tic - b);
      steps(60);
      hold_from = -1;
      set_playing(0);
      expect(C[0].last_tic - a > 20, "and the game goes on when it catches up");
      expect(hash_differ == 0, "still one game after the delay");
   }

   if (n == 2 && !deathmatch)
   {
      /* a session state: every console's state and the bus's packets */
      size_t size[MAXC];
      void *state[MAXC];
      struct message *kept = (struct message*)malloc(sizeof(*msgs) * MAXMSG);
      long tic[MAXC];
      unsigned long first[MAXC], again[MAXC];
      int at = frame_no;
      for (k = 0; k < n; k++)
      {
         cur      = k;
         size[k]  = C[k].retro_serialize_size();
         state[k] = malloc(size[k]);
         expect(C[k].retro_serialize(state[k], size[k]), "state saved");
         tic[k]     = C[k].last_tic;
      }
      memcpy(kept, msgs, sizeof(*msgs) * MAXMSG);
      set_playing(1);
      steps(100);
      for (k = 0; k < n; k++)
         first[k] = C[k].frame_hash;
      for (k = 0; k < n; k++)
      {
         /* from any address: a frontend packs a session's states together */
         char *odd = (char*)malloc(size[k] + 1);
         memcpy(odd + 1, state[k], size[k]);
         cur = k;
         expect(C[k].retro_unserialize(odd + 1, size[k]), "state loaded");
         free(odd);
         C[k].last_tic = tic[k];
      }
      memcpy(msgs, kept, sizeof(*msgs) * MAXMSG);
      frame_no = at;
      steps(100);
      set_playing(0);
      for (k = 0; k < n; k++)
         again[k] = C[k].frame_hash;
      expect(hash_differ == 0 && tic_gaps == 0,
            "one game again after the session state was loaded");
      expect(C[0].last_tic - tic[0] > 25, "and it advanced");
      printf("  session state: replayed 100 frames, frames %s\n",
            (first[0] == again[0] && first[1] == again[1]) ? "identical"
            : "differ (interpolation, as tests/sessions says)");
      for (k = 0; k < n; k++)
         free(state[k]);
      free(kept);
   }

   /* console 1 leaves from its menu */
   forget_logs();
   press(n - 1, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_START);
   /* the main menu comes up where it was left: on Link Play already,
    * where this console picked its class */
   if (!hexen_game)
      press(n - 1, frame_no + 10, RETRO_DEVICE_ID_JOYPAD_DOWN);
   press(n - 1, frame_no + 18, RETRO_DEVICE_ID_JOYPAD_A);
   press(n - 1, frame_no + 34, RETRO_DEVICE_ID_JOYPAD_A);
   steps(80);
   expect(saw(n - 1, "game over") && saw(n - 1, "LEFT"), "the leaver's game ended");
   expect(saw(0, "game over") && saw(0, "PEER LEFT"), "its peer was told");
   steps(120);
   common_checks();
   close_all();
}

/* Faults on a running two-console deathmatch: each ends the game */
/* What the seed makes of it: two or three consoles, of one mode, that each
 * play at random, and are to have the same state all the way. */
static void test_random(const char *core, const char *iwad, unsigned seed, int frames)
{
   const int n = seed % 3 == 2 ? 3 : 2, deathmatch = seed & 1;
   int k;
   printf("random play %u: %d consoles, %s\n", seed, n, deathmatch ? "deathmatch" : "cooperative");
   open_consoles(core, n);
   load_all(iwad);
   reset_checks();
   steps(40);
   expect(until("Link: PEER READY", 60), "every console saw its peers ready");
   menu_start(0, frame_no + 2, deathmatch);
   expect(until(deathmatch ? "Link: deathmatch" : "Link: cooperative", 200),
         "the game began on every console");
   random_game = 1;
   for (k = 0; k < n; k++)
      pad_seed[k] = seed * 7919u + (unsigned)k * 104729u;
   if (!failures)
      play(frames, "random play");
   random_game = 0;
   common_checks();
   close_all();
}

static void test_fault(const char *core, const char *iwad, const char *which)
{
   printf("fault: %s\n", which);
   open_consoles(core, 2);
   load_all(iwad);
   reset_checks();
   steps(40);
   if (!strcmp(which, "version"))
   {
      /* console 1's packets claim another version */
      flip_version_from = 1;
      forget_logs();
      steps(120);
      expect(saw(0, "Link: VERSION MISMATCH"), "a peer of another version is named");
      menu_start(0, frame_no + 2, 1);
      steps(160);
      expect(!saw(0, "Link: deathmatch") && !saw(1, "Link: deathmatch"),
            "and no game starts with it");
      shot(0, "doom_version_mismatch");
      common_checks();
      close_all();
      return;
   }
   menu_start(0, frame_no + 2, 1);
   expect(until("Link: deathmatch", 200), "the game began");
   play(120, "play");
   forget_logs();
   set_playing(1);
   if (!strcmp(which, "unplug"))
   {
      cable(1, 0);
      steps(20);
      set_playing(0);
      expect(saw(0, "game over") && saw(0, "LINK LOST"), "console 0 ended: link lost");
      expect(saw(1, "game over") && saw(1, "LINK LOST"), "console 1 ended: link lost");
      shot(0, "doom_link_lost");
      steps(200);
      /* and plugged back in, they find each other again */
      forget_logs();
      cable(1, 1);
      steps(120);
      expect(saw(0, "Link: PEER READY") && saw(1, "Link: PEER READY"),
            "plugged back in, the peers are ready again");
   }
   else if (!strcmp(which, "silent"))
   {
      long a = C[0].last_tic;
      int f;
      drop_from = 1;
      /* nothing blocks: every retro_run returns, and the game holds */
      for (f = 0; f < 2000 && !saw(0, "game over"); f++)
         step();
      set_playing(0);
      printf("  silent peer: console 0 gave up after %d frames, having made %ld tics\n",
            f, C[0].last_tic - a);
      expect(saw(0, "game over") && saw(0, "LINK LOST"),
            "a silent peer is given up on after a count of frames");
      expect(C[0].last_tic - a <= 2, "and the game did not advance meanwhile");
      expect(f > 100, "not at once");
      drop_from = -1;
      steps(40);
      expect(saw(1, "game over"), "the peer's game ended too");
   }
   else if (!strcmp(which, "desync"))
   {
      flip_cmd_from = 1;
      flip_cmds     = 5;
      steps(60);
      set_playing(0);
      expect(saw(0, "OUT OF SYNC") && saw(1, "OUT OF SYNC"),
            "a changed command is caught as out of sync on both consoles");
      expect(saw(0, "game over") && saw(1, "game over"), "and ends the game");
      shot(0, "doom_out_of_sync");
      hash_differ = 0;
   }
   set_playing(0);
   steps(60);
   common_checks();
   close_all();
}

/* Writes a copy of the IWAD with its DEMO3 renamed: another WAD */
static const char *other_wad(const char *iwad)
{
   static char path[] = "./link_other.wad";   /* its config: link_other/ */
   unsigned char hdr[12];
   long n, ofs;
   FILE *f;
   if (!copy_file(iwad, path))
      return NULL;
   f = fopen(path, "r+b");
   if (!f || fread(hdr, 1, 12, f) != 12)
      return NULL;
   n   = hdr[4] | (hdr[5] << 8) | (hdr[6] << 16) | ((long)hdr[7] << 24);
   ofs = hdr[8] | (hdr[9] << 8) | (hdr[10] << 16) | ((long)hdr[11] << 24);
   while (n-- > 0)
   {
      unsigned char ent[16];
      fseek(f, ofs + n * 16, SEEK_SET);
      if (fread(ent, 1, 16, f) != 16)
         break;
      if (!memcmp(ent + 8, "DEMO3\0\0\0", 8))
      {
         fseek(f, ofs + n * 16 + 8, SEEK_SET);
         fwrite("LINKTEST", 1, 8, f);
         fclose(f);
         return path;
      }
   }
   fclose(f);
   return NULL;
}

static void test_wad(const char *core, const char *iwad)
{
   const char *other = other_wad(iwad);
   printf("WAD mismatch\n");
   if (!other)
   {
      fail("could not write a second WAD");
      return;
   }
   open_consoles(core, 2);
   load_console(0, iwad, 1);
   load_console(1, other, 1);
   reset_checks();
   steps(120);
   expect(saw(0, "Link: WAD MISMATCH") && saw(1, "Link: WAD MISMATCH"),
         "both consoles name the mismatch");
   menu_start(0, frame_no + 2, 1);
   steps(160);
   expect(!saw(0, "Link: deathmatch") && !saw(1, "Link: deathmatch"),
         "and no game starts");
   expect(C[0].cmds == 0 && C[1].cmds == 0, "no command was sent");
   shot(0, "doom_wad_mismatch");
   common_checks();
   close_all();
   remove(other);
}

/* A console alone plays the same frames with no bus, with a bus and
 * nothing on it, and with an idle peer on it */
static void test_solo(const char *core, const char *iwad)
{
   static unsigned long ref[400];
   int pass, f, differ[3] = { 0, 0, 0 };
   printf("single player\n");
   for (pass = 0; pass < 3; pass++)
   {
      open_consoles(core, pass == 2 ? 2 : 1);
      load_console(0, iwad, pass > 0);
      if (pass == 2)
         load_console(1, iwad, 1);
      reset_checks();
      /* a game from the menu: New Game, episode, skill */
      press(0, 30, RETRO_DEVICE_ID_JOYPAD_START);
      press(0, 40, RETRO_DEVICE_ID_JOYPAD_A);
      press(0, 50, RETRO_DEVICE_ID_JOYPAD_A);
      /* LINK_SOLO_DOWN=n moves down the skills first: 2 is the hardest */
      for (f = 0; getenv("LINK_SOLO_DOWN") && f < atoi(getenv("LINK_SOLO_DOWN")); f++)
         press(0, 56 + f * 4, RETRO_DEVICE_ID_JOYPAD_DOWN);
      press(0, 72, RETRO_DEVICE_ID_JOYPAD_A);
      for (f = 0; f < 400; f++)
      {
         playing[0] = f > 120;
         step();
         if (!pass)
            ref[f] = C[0].frame_hash;
         else if (ref[f] != C[0].frame_hash && !(f >= 30 && f <= 45))
            differ[pass]++;
      }
      /* LINK_SOAK=frames plays on, for a look at a skill or a game */
      for (f = 0; !pass && getenv("LINK_SOAK") && f < atoi(getenv("LINK_SOAK")); f++)
         step();
      if (!pass && getenv("LINK_SOLO_SHOT"))
         shot(0, getenv("LINK_SOLO_SHOT"));
      expect(C[0].cmds == 0, "a single-player game sends no command");
      common_checks();
      close_all();
   }
   printf("  400 frames: %d differ with an empty bus, %d with an idle peer"
         " (the main menu, which has one more entry, left out)\n",
         differ[1], differ[2]);
   expect(differ[1] == 0, "a bus with nothing on it changes no frame");
   expect(differ[2] == 0, "an idle peer changes no frame");
}

/* ---- the host as a console: packets of its own ---- */

static unsigned long rng_state = 12345;
static unsigned rnd(void)
{
   rng_state = rng_state * 1103515245UL + 12345UL;
   return (unsigned)((rng_state >> 16) & 0x7fff);
}

static unsigned char fake_nonce[2], fake_sum[4];
static int fake_ack;
static long fake_next_tic;
static uint64_t fake_stamp;

static void fake_send(const unsigned char *p, size_t len)
{
   bus_queue(ncons, 0, fake_stamp, p, len);
}

static void fake_header(unsigned char *p, int type)
{
   p[0] = 'D'; p[1] = 'L'; p[2] = 1; p[3] = (unsigned char)type;
   p[4] = fake_nonce[0]; p[5] = fake_nonce[1]; p[6] = 0; p[7] = 0;
}

/* The host hears console 0 as a peer would */
static void fake_watch(const unsigned char *p, size_t len)
{
   if (len < 8 || p[0] != 'D' || p[1] != 'L')
      return;
   if (p[3] == 1 && len == 16)   /* its hello: the checksum to say back */
      memcpy(fake_sum, p + 8, 4);
   if (p[3] == 3 && len == 8 && p[4] == fake_nonce[0] && p[5] == fake_nonce[1])
      fake_ack = p[6] == 0 ? 1 : -1;   /* its answer to the host's start */
}

/* The host as console 0's peer: it proposes a game, plays it with empty
 * commands, and puts malformed packets among them */
static void test_fuzz(const char *core, const char *iwad, int rounds)
{
   unsigned char p[MAXPAYLOAD];
   int round, f, i;
   long games = 0, sent = 0;

   printf("fuzz: %d rounds\n", rounds);
   open_consoles(core, 1);
   load_console(0, iwad, 1);
   reset_checks();
   fake_peer    = 1;
   fake_on_send = fake_watch;
   C[0].topo    = 1;
   steps(20);

   for (round = 0; round < rounds; round++)
   {
      int began = 0;
      fake_ack = 0;
      fake_nonce[0] = (unsigned char)(round + 1);
      fake_nonce[1] = 0x5a;
      forget_logs();
      for (f = 0; f < 300 && !began; f++)
      {
         fake_stamp = C[0].local;
         if (f % 8 == 0)
         {
            fake_header(p, 1);
            memcpy(p + 8, fake_sum, 4);
            memset(p + 12, 0, 4);
            p[12] = 1;
            fake_send(p, 16);
         }
         if (f % 60 == 20)
         {
            /* a start: mode, skill, episode, map, players */
            fake_header(p, 2);
            memcpy(p + 8, fake_sum, 4);
            memset(p + 12, 0, 8);
            p[12] = (unsigned char)(round & 1);
            p[13] = (unsigned char)(round % 5);
            p[14] = 1;
            p[15] = (unsigned char)(1 + round % 9);
            p[16] = 2;
            /* Hexen: the host's class */
            p[17] = (unsigned char)(iwad_hexen ? 1 : 0);
            fake_send(p, 20);
         }
         if (fake_ack > 0)
         {
            /* the go: a compatibility level and the options, some of them
             * whatever comes */
            fake_header(p, 4);
            memset(p + 8, 0, 68);
            p[8] = (unsigned char)(round % 3 == 2 ? rnd() % 24 : 9);
            /* Hexen: both players' classes */
            p[9] = (unsigned char)(iwad_hexen ? 5 : 0);
            if (round % 4 == 3)
               for (i = 12; i < 76; i++)
                  p[i] = (unsigned char)rnd();
            fake_send(p, 76);
            fake_ack      = 0;
            fake_next_tic = 0;
            began         = 1;
         }
         step();
      }
      if (!began)
         continue;
      steps(2);
      if (saw(0, "player 1 of 2"))
         games++;
      for (f = 0; f < 150; f++)
      {
         int n   = (int)(rnd() % 4);
         int on  = saw(0, "player 1 of 2") && !saw(0, "game over");
         fake_stamp = C[0].local;
         playing[0] = on;
         if (on && C[0].last_tic + 2 >= fake_next_tic)
         {
            fake_header(p, 6);
            memset(p + 8, 0, 22);
            p[8]  = (unsigned char)fake_next_tic;
            p[9]  = (unsigned char)(fake_next_tic >> 8);
            p[10] = (unsigned char)(fake_next_tic >> 16);
            p[12] = p[13] = p[14] = p[15] = 0xff;   /* no state to compare */
            /* in order and well formed, with anything for a command */
            if (f > 30 && rnd() % 3 == 0)
               for (i = 20; i < 30; i++)
                  p[i] = (unsigned char)rnd();
            fake_send(p, 30);
            fake_next_tic++;
         }
         while (n-- > 0 && f > 40 + (int)(rnd() % 100))
         {
            size_t len = rnd() % (MAXPAYLOAD + 1);
            for (i = 0; i < (int)len; i++)
               p[i] = (unsigned char)rnd();
            switch (rnd() % 6)
            {
               case 0:           /* noise */
                  break;
               case 1:           /* a good header, any kind, any length */
                  fake_header(p, (int)(rnd() % 12));
                  break;
               case 2:           /* a kind at its own length, noise inside */
               {
                  static const size_t lens[8] = { 16, 20, 8, 76, 8, 30, 8, 8 };
                  int k = (int)(rnd() % 8);
                  fake_header(p, k + 1);
                  if (rnd() % 2)
                  {
                     p[4] = (unsigned char)rnd();
                     p[5] = (unsigned char)rnd();
                  }
                  len = lens[k];
                  break;
               }
               case 3:           /* a command for a far tic */
                  fake_header(p, 6);
                  len = 30;
                  break;
               case 4:           /* cut short */
                  fake_header(p, 1 + (int)(rnd() % 8));
                  len = rnd() % 9;
                  break;
               default:          /* another version */
                  fake_header(p, (int)(rnd() % 9));
                  p[2] = (unsigned char)rnd();
                  break;
            }
            fake_send(p, len);
            sent++;
         }
         step();
      }
      playing[0] = 0;
      /* the peer gone, and back */
      if (round % 3 == 2)
      {
         C[0].topo = 1;
         fake_peer = 0;
         steps(30);
         fake_peer = 1;
         C[0].topo = 1;
      }
      steps(90);
   }
   printf("  %ld games begun against the host, %ld malformed packets sent\n",
         games, sent);
   expect(games >= rounds / 2, "console 0 played games with the host as its peer");
   expect(bad_calls == 0, "every link call was well formed");
   close_all();
}

static void test_shots(const char *core, const char *iwad, const char *tag)
{
   char name[64];
   printf("screens: %s\n", tag);
   open_consoles(core, 2);
   load_all(iwad);
   reset_checks();
   steps(60);
   press(0, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_START);
   press(0, frame_no + 10, RETRO_DEVICE_ID_JOYPAD_DOWN);
   steps(24);
   snprintf(name, sizeof(name), "%s_main_menu", tag); shot(0, name);
   press(0, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_A);
   steps(16);
   snprintf(name, sizeof(name), "%s_link_coop", tag); shot(0, name);
   press(0, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_DOWN);
   press(0, frame_no + 10, RETRO_DEVICE_ID_JOYPAD_RIGHT);
   steps(48);
   snprintf(name, sizeof(name), "%s_link_deathmatch", tag); shot(0, name);
   press(0, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_UP);
   press(0, frame_no + 40, RETRO_DEVICE_ID_JOYPAD_A);
   expect(until("Link: deathmatch", 200), "the game began");
   play(260, "play");
   snprintf(name, sizeof(name), "%s_game_console0", tag); shot(0, name);
   snprintf(name, sizeof(name), "%s_game_console1", tag); shot(1, name);
   press(0, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_SELECT);
   steps(12);
   snprintf(name, sizeof(name), "%s_automap", tag); shot(0, name);
   /* the main menu comes back with its cursor on Link Play */
   press(0, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_SELECT);
   press(0, frame_no + 10, RETRO_DEVICE_ID_JOYPAD_START);
   press(0, frame_no + 26, RETRO_DEVICE_ID_JOYPAD_A);
   steps(40);
   snprintf(name, sizeof(name), "%s_link_in_game", tag); shot(0, name);
   cable(1, 0);
   steps(12);
   snprintf(name, sizeof(name), "%s_link_lost", tag); shot(0, name);
   close_all();

   /* the menu with no peer on the bus */
   open_consoles(core, 1);
   load_all(iwad);
   steps(40);
   press(0, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_START);
   press(0, frame_no + 10, RETRO_DEVICE_ID_JOYPAD_DOWN);
   press(0, frame_no + 18, RETRO_DEVICE_ID_JOYPAD_A);
   steps(40);
   snprintf(name, sizeof(name), "%s_link_no_cable", tag); shot(0, name);
   /* the longest skill name */
   press(0, frame_no + 2, RETRO_DEVICE_ID_JOYPAD_DOWN);
   press(0, frame_no + 10, RETRO_DEVICE_ID_JOYPAD_DOWN);
   press(0, frame_no + 28, RETRO_DEVICE_ID_JOYPAD_RIGHT);
   press(0, frame_no + 36, RETRO_DEVICE_ID_JOYPAD_RIGHT);
   steps(48);
   snprintf(name, sizeof(name), "%s_link_nightmare", tag); shot(0, name);
   unload_all();
}

int main(int argc, char **argv)
{
   const char *mode = argc > 3 ? argv[3] : "all";
   int all;

   if (argc < 3)
   {
      fprintf(stderr, "usage: %s core.so iwad.wad [mode] [dir]\n", argv[0]);
      return 2;
   }
   if (getenv("PRB_VERBOSE"))
      verbose = 1;
   setvbuf(stdout, NULL, _IOLBF, 0);
   msgs = (struct message*)calloc(MAXMSG, sizeof(*msgs));
   if (!msgs)
      return 2;
   all = !strcmp(mode, "all");
   mkdir(sysdir, 0777);
   swept_iwad = argv[2];
   iwad_hexen = strstr(argv[2], "hexen") || strstr(argv[2], "HEXEN");
   sweep_sysdir(argv[2]);

   if (all || !strcmp(mode, "coop"))
      test_game(argv[1], argv[2], 2, 0);
   if (all || !strcmp(mode, "dm"))
      test_game(argv[1], argv[2], 2, 1);
   if (all || !strcmp(mode, "three"))
      test_game(argv[1], argv[2], 3, 0);
   if (all || !strcmp(mode, "faults"))
   {
      test_fault(argv[1], argv[2], "unplug");
      test_fault(argv[1], argv[2], "silent");
      test_fault(argv[1], argv[2], "desync");
      test_fault(argv[1], argv[2], "version");
      test_wad(argv[1], argv[2]);
   }
   if (all || !strcmp(mode, "solo"))
      test_solo(argv[1], argv[2]);
   if (all || !strcmp(mode, "fuzz"))
      test_fuzz(argv[1], argv[2], argc > 4 ? atoi(argv[4]) : 12);
   if (all || !strcmp(mode, "random"))
   {
      /* random [seed] [frames]: one seed, or the lane's */
      const int one = !all && argc > 4;
      unsigned seed;
      for (seed = one ? (unsigned)atoi(argv[4]) : 1; seed; seed = one || seed == 3 ? 0 : seed + 1)
         test_random(argv[1], argv[2], seed, !all && argc > 5 ? atoi(argv[5]) : 3000);
   }
   if (!strcmp(mode, "shots"))
   {
      shot_dir = argc > 4 ? argv[4] : ".";
      test_shots(argv[1], argv[2], argc > 5 ? argv[5] : "doom");
   }
   close_all();
   rmdir(sysdir);
   free(msgs);

   if (failures)
   {
      printf("link play: %d checks FAILED\n", failures);
      return 1;
   }
   printf("link play: ok\n");
   return 0;
}
