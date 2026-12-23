/* Minimal libretro host for the sound path.  It plays the IWAD's demo
 * with every sound effect replaced by a low tone, takes the audio the
 * core hands the frontend and checks it:
 *
 *   click   no sample-to-sample step larger than the tones themselves
 *           can make, and no sample at full scale, at each output rate
 *           and at 35, 60, 120 and 240 fps, as 16 bit and as float:
 *           a voice that is cut, stolen or runs out, a gain that jumps
 *           and a sum that is clamped all show as a step.
 *   pads    the same with the 16 padding bytes at each end of a lump
 *           holding zeros, which DMX never played.
 *   rate    frames delivered over N runs are rate * N / fps to within
 *           one, at each rate and frame rate.
 *   same    two runs deliver the same audio.
 *   music   the OPL player is heard, under full scale, with effects.
 *   stats   prints peak, RMS, largest step and clipped samples for the
 *           content given (no check): to compare two builds.
 *
 *   ./sound_test ./prboom_libretro.so /path/to/freedoom1.wad <mode>
 *
 * Each run is a process of its own.  Writes its content files in the
 * working directory.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <limits.h>
#include <math.h>
#include <unistd.h>
#include <sys/wait.h>
#include <dlfcn.h>

#include "libretro.h"

typedef struct
{
   int rate;       /* output rate asked for */
   int fps_index;  /* uncapped_framerate: 0 = 35, 3 = 60, 11 = 120, 21 = 240 */
   int fps;
   int midi;       /* midi_player: 0 off, 1 OPL */
   int use_float;
   int frames;     /* retro_run calls */
   int skip;       /* runs before the checks begin */
} run_cfg;

typedef struct
{
   uint64_t total;     /* frames delivered */
   uint64_t counted;   /* frames after `skip` */
   double   sumsq;
   int      peak;
   int      maxstep;
   int      clipped;
   uint32_t hash;
   int      failed;
} run_stats;

static run_cfg   cfg;
static run_stats st;
static int       run_no;
static int       last_l, last_r, have_last;
static FILE     *dump;
static char      sysdir[] = ".";
static char      rate_str[16];
static enum retro_pixel_format pix_fmt;

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
   (void)level; (void)fmt;
}

static void video_refresh(const void *d, unsigned w, unsigned h, size_t p)
{
   (void)d; (void)w; (void)h; (void)p;
}

static void take(int l, int r)
{
   int16_t s[2];
   st.total++;
   st.hash = (st.hash ^ (uint32_t)(l & 0xffff)) * 16777619u;
   st.hash = (st.hash ^ (uint32_t)(r & 0xffff)) * 16777619u;
   if (dump)
   {
      s[0] = (int16_t)l; s[1] = (int16_t)r;
      fwrite(s, 2, 2, dump);
   }
   if (run_no >= cfg.skip)
   {
      int dl = abs(l - last_l), dr = abs(r - last_r);
      if (have_last)
      {
         if (dl > st.maxstep) st.maxstep = dl;
         if (dr > st.maxstep) st.maxstep = dr;
      }
      if (abs(l) > st.peak) st.peak = abs(l);
      if (abs(r) > st.peak) st.peak = abs(r);
      if (l >= 32767 || l <= -32768) st.clipped++;
      if (r >= 32767 || r <= -32768) st.clipped++;
      st.sumsq += (double)l * l + (double)r * r;
      st.counted++;
      have_last = 1;
   }
   last_l = l;
   last_r = r;
}

static void audio_sample(int16_t l, int16_t r) { take(l, r); }

static size_t audio_batch(const int16_t *d, size_t f)
{
   size_t i;
   for (i = 0; i < f; i++)
      take(d[i * 2], d[i * 2 + 1]);
   return f;
}

static size_t audio_batch_float(const float *d, size_t f)
{
   size_t i;
   for (i = 0; i < f; i++)
   {
      float l = d[i * 2] * 32768.0f, r = d[i * 2 + 1] * 32768.0f;
      if (l != l || r != r || l > 32768.0f || l < -32768.0f
            || r > 32768.0f || r < -32768.0f)
         st.failed = 1;   /* outside [-1, 1] */
      take((int)floor(l + 0.5), (int)floor(r + 0.5));
   }
   return f;
}

static void input_poll(void) { }
static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   (void)p; (void)d; (void)i; (void)id; return 0;
}

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         pix_fmt = *(const enum retro_pixel_format*)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char**)data = sysdir;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool*)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable*)data;
         if (v->key && !strcmp(v->key, "prboom-sound_samplerate"))
         {
            v->value = rate_str;
            return true;
         }
         if (v->key && !strcmp(v->key, "prboom-renderer"))
         {
            v->value = "software";
            return true;
         }
         v->value = NULL;
         return false;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = false;
         return true;
      case RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT:
         if (!cfg.use_float)
            return false;
         ((struct retro_audio_sample_float_callback*)data)->batch
            = audio_batch_float;
         return true;
      default:
         break;
   }
   return false;
}

static void put32(unsigned char *p, uint32_t v)
{
   p[0] = (unsigned char)v;         p[1] = (unsigned char)(v >> 8);
   p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static uint32_t get32(const unsigned char *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

#define TONE_AMP   90
#define TONE_MAXHZ 120
#define MAX_TONES  256
#define TONES      "snd_tones.wad"
#define PADS       "snd_pads.wad"

/* A PWAD with a tone for every DMX sound in the IWAD: 60 to 120 Hz at
 * 11025 Hz, starting on zero and ending near a crest, so a sound that
 * runs out has a step to hide.  `zero_pads` leaves zeros in the padding
 * instead of the edge samples. */
static int write_tones(const char *iwad, const char *path, int zero_pads)
{
   static unsigned char lump[MAX_TONES][8 + 16 + 8000 + 16];
   static char   names[MAX_TONES][8];
   static size_t lens[MAX_TONES];
   unsigned char hdr[12], ent[16];
   FILE    *f = fopen(iwad, "rb"), *o;
   uint32_t n, dir, i, pos;
   int      count = 0, k;

   if (!f || fread(hdr, 1, 12, f) != 12)
      return 0;
   n   = get32(hdr + 4);
   dir = get32(hdr + 8);
   for (i = 0; i < n && count < MAX_TONES; i++)
   {
      unsigned char h[4];
      fseek(f, (long)(dir + i * 16), SEEK_SET);
      if (fread(ent, 1, 16, f) != 16)
         break;
      if (ent[8] != 'D' || ent[9] != 'S' || get32(ent + 4) < 40)
         continue;
      fseek(f, (long)get32(ent), SEEK_SET);
      if (fread(h, 1, 4, f) != 4 || h[0] != 3 || h[1] != 0)
         continue;
      {
         unsigned char *l = lump[count];
         double hz  = 60.0 + (double)((count * 7) % 61);
         int    len = 3000 + (count * 37) % 3000, s;
         /* on to a sample near a crest */
         while (fabs(sin(2.0 * M_PI * hz * (double)(len - 1) / 11025.0)) < 0.9)
            len++;
         l[0] = 3; l[1] = 0; l[2] = 11025 & 0xff; l[3] = 11025 >> 8;
         put32(l + 4, (uint32_t)(len + 32));
         for (s = 0; s < len; s++)
            l[24 + s] = (unsigned char)(128.5 + TONE_AMP
                  * sin(2.0 * M_PI * hz * (double)s / 11025.0));
         for (k = 0; k < 16; k++)
         {
            l[8 + k]        = zero_pads ? 0 : l[24];
            l[24 + len + k] = zero_pads ? 0 : l[24 + len - 1];
         }
         lens[count] = (size_t)(8 + 16 + len + 16);
         memcpy(names[count], ent + 8, 8);
         count++;
      }
   }
   fclose(f);
   if (!count || !(o = fopen(path, "wb")))
      return 0;
   pos = 12;
   for (k = 0; k < count; k++)
      pos += (uint32_t)lens[k];
   memcpy(hdr, "PWAD", 4);
   put32(hdr + 4, (uint32_t)count);
   put32(hdr + 8, pos);
   fwrite(hdr, 1, 12, o);
   for (k = 0; k < count; k++)
      fwrite(lump[k], 1, lens[k], o);
   pos = 12;
   for (k = 0; k < count; k++)
   {
      put32(ent, pos);
      put32(ent + 4, (uint32_t)lens[k]);
      memcpy(ent + 8, names[k], 8);
      fwrite(ent, 1, 16, o);
      pos += (uint32_t)lens[k];
   }
   fclose(o);
   return count;
}

/* <name>.m3u and <name>.prboom.cfg in the working directory. */
static int write_content(char *out, size_t out_len, const char *name,
      const char *iwad, const char *second)
{
   char cwd[PATH_MAX], iwad_abs[PATH_MAX], file[PATH_MAX];
   FILE *f;

   if (!realpath(".", cwd) || !realpath(iwad, iwad_abs))
      return 0;
   snprintf(file, sizeof(file), "%s.prboom.cfg", name);
   if (!(f = fopen(file, "w")))
      return 0;
   fprintf(f, "uncapped_framerate %d\nmidi_player %d\n"
         "sfx_volume %d\nmusic_volume 15\n", cfg.fps_index, cfg.midi,
         getenv("SOUND_SFXVOL") ? atoi(getenv("SOUND_SFXVOL")) : 15);
   fclose(f);
   snprintf(file, sizeof(file), "%s.m3u", name);
   if (!(f = fopen(file, "w")))
      return 0;
   fprintf(f, "%s\n", iwad_abs);
   if (second)
      fprintf(f, "%s/%s\n", cwd, second);
   fclose(f);
   snprintf(out, out_len, "%s/%s.m3u", cwd, name);
   return 1;
}

static int run_session(const char *core, const char *path)
{
   void *h = dlopen(core, RTLD_NOW | RTLD_LOCAL);
   void (*retro_set_environment)(retro_environment_t);
   void (*retro_set_video_refresh)(retro_video_refresh_t);
   void (*retro_set_audio_sample)(retro_audio_sample_t);
   void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*retro_set_input_poll)(retro_input_poll_t);
   void (*retro_set_input_state)(retro_input_state_t);
   void (*retro_init)(void);
   void (*retro_deinit)(void);
   bool (*retro_load_game)(const struct retro_game_info*);
   void (*retro_unload_game)(void);
   void (*retro_run)(void);
   void (*retro_get_system_av_info)(struct retro_system_av_info*);
   struct retro_game_info info;
   struct retro_system_av_info av;

   if (!h)
   {
      fprintf(stderr, "dlopen: %s\n", dlerror());
      return 0;
   }
#define SYM(x) do { *(void**)&x = dlsym(h, #x); if (!x) return 0; } while (0)
   SYM(retro_set_environment);  SYM(retro_set_video_refresh);
   SYM(retro_set_audio_sample); SYM(retro_set_audio_sample_batch);
   SYM(retro_set_input_poll);   SYM(retro_set_input_state);
   SYM(retro_init);             SYM(retro_deinit);
   SYM(retro_load_game);        SYM(retro_unload_game);
   SYM(retro_run);              SYM(retro_get_system_av_info);
#undef SYM

   snprintf(rate_str, sizeof(rate_str), "%d", cfg.rate);
   st.hash = 2166136261u;
   retro_set_environment(environ_cb);
   retro_set_video_refresh(video_refresh);
   retro_set_audio_sample(audio_sample);
   retro_set_audio_sample_batch(audio_batch);
   retro_set_input_poll(input_poll);
   retro_set_input_state(input_state);
   retro_init();
   memset(&info, 0, sizeof(info));
   info.path = path;
   if (!retro_load_game(&info))
   {
      fprintf(stderr, "retro_load_game failed for %s\n", path);
      return 0;
   }
   retro_get_system_av_info(&av);
   if ((int)(av.timing.sample_rate + 0.5) != cfg.rate
         || (int)(av.timing.fps + 0.5) != cfg.fps)
   {
      fprintf(stderr, "asked for %d Hz at %d fps, core reports %.0f at %.0f\n",
            cfg.rate, cfg.fps, av.timing.sample_rate, av.timing.fps);
      return 0;
   }
   for (run_no = 0; run_no < cfg.frames; run_no++)
      retro_run();
   retro_unload_game();
   retro_deinit();
   return 1;
}

/* One run in a process of its own. */
static int run(const char *core, const char *iwad, const char *second,
      const run_cfg *c, run_stats *out)
{
   char  path[PATH_MAX];
   int   fd[2], status;
   pid_t pid;

   if (pipe(fd))
      return 0;
   fflush(stdout);
   pid = fork();
   if (pid < 0)
      return 0;
   if (!pid)
   {
      const char *d = getenv("SOUND_DUMP");
      close(fd[0]);
      cfg = *c;
      memset(&st, 0, sizeof(st));
      if (d)
         dump = fopen(d, "wb");
      if (!write_content(path, sizeof(path), "snd_run", iwad, second)
            || !run_session(core, path))
         st.failed = 1;
      if (dump)
         fclose(dump);
      if (write(fd[1], &st, sizeof(st)) != (ssize_t)sizeof(st))
         _exit(3);
      _exit(0);
   }
   close(fd[1]);
   memset(out, 0, sizeof(*out));
   if (read(fd[0], out, sizeof(*out)) != (ssize_t)sizeof(*out))
      out->failed = 1;
   close(fd[0]);
   waitpid(pid, &status, 0);
   if (!WIFEXITED(status) || WEXITSTATUS(status))
      out->failed = 1;
   return !out->failed;
}

static const int rates[]  = { 32000, 44100, 48000, 96000 };
static const int fps_ix[] = { 0, 3, 11, 21 };
static const int fps_hz[] = { 35, 60, 120, 240 };

static void set_cfg(run_cfg *c, int rate, int f, int midi, int flt, int secs)
{
   c->rate      = rate;
   c->fps_index = fps_ix[f];
   c->fps       = fps_hz[f];
   c->midi      = midi;
   c->use_float = flt;
   c->frames    = fps_hz[f] * secs;
   c->skip      = 0;
}

/* The largest step the tones can make between two samples: all of full
 * scale moving at the highest tone's rate, and half as much again for
 * the fades. */
static int step_bound(int rate)
{
   return (int)(32768.0 * 2.0 * M_PI * TONE_MAXHZ / (double)rate * 1.5) + 2;
}

static void print_stats(const char *what, const run_cfg *c, const run_stats *s)
{
   printf("%-6s %5d Hz %3d fps %s: frames %llu peak %5d rms %7.1f "
         "step %5d clipped %d\n", what, c->rate, c->fps,
         c->use_float ? "float" : "s16  ", (unsigned long long)s->total,
         s->peak, s->counted ? sqrt(s->sumsq / (2.0 * (double)s->counted)) : 0.0,
         s->maxstep, s->clipped);
}

/* Seconds of the title and first demo a click run plays. */
#define CLICK_SECS 20

static int check_click(const char *core, const char *iwad,
      const char *wad, const char *what)
{
   int rc = 0, r, f, flt;
   for (r = 0; r < 4; r++)
   {
      for (f = 0; f < 4; f++)
      {
         /* every rate at 60 fps, every frame rate at 44100 Hz */
         if (r != 1 && f != 1)
            continue;
         for (flt = 0; flt < 2; flt++)
         {
            run_cfg   c;
            run_stats s;
            if (flt && (r != 1 || f != 1))
               continue;
            set_cfg(&c, rates[r], f, 0, flt, CLICK_SECS);
            if (!run(core, iwad, wad, &c, &s))
            {
               printf("FAIL: %s run failed\n", what);
               return 1;
            }
            print_stats(what, &c, &s);
            if (s.peak < 2000)
            {
               printf("FAIL: nothing was heard\n");
               rc = 1;
            }
            if (s.maxstep > step_bound(c.rate))
            {
               printf("FAIL: a step of %d, over %d\n", s.maxstep,
                     step_bound(c.rate));
               rc = 1;
            }
            if (s.clipped)
            {
               printf("FAIL: %d samples at full scale\n", s.clipped);
               rc = 1;
            }
         }
      }
   }
   return rc;
}

static int check_rate(const char *core, const char *iwad)
{
   int rc = 0, r, f;
   for (r = 0; r < 4; r++)
   {
      for (f = 0; f < 4; f++)
      {
         run_cfg   c;
         run_stats s;
         uint64_t  want;
         set_cfg(&c, rates[r], f, 0, 0, 1);
         c.frames = 1001;   /* not a whole number of seconds */
         if (!run(core, iwad, TONES, &c, &s))
         {
            printf("FAIL: rate run failed\n");
            return 1;
         }
         want = (uint64_t)c.rate * (uint64_t)c.frames / (uint64_t)c.fps;
         printf("rate   %5d Hz %3d fps: %llu frames in %d runs, exact %llu\n",
               c.rate, c.fps, (unsigned long long)s.total, c.frames,
               (unsigned long long)want);
         if (s.total != want)
         {
            printf("FAIL: not the exact count\n");
            rc = 1;
         }
      }
   }
   return rc;
}

static int check_same(const char *core, const char *iwad)
{
   run_cfg   c;
   run_stats a, b;
   set_cfg(&c, 44100, 1, 1, 0, CLICK_SECS);
   if (!run(core, iwad, TONES, &c, &a) || !run(core, iwad, TONES, &c, &b))
   {
      printf("FAIL: run failed\n");
      return 1;
   }
   printf("same   hash %08x and %08x over %llu frames\n", a.hash, b.hash,
         (unsigned long long)a.total);
   if (a.hash != b.hash || a.total != b.total || a.peak < 2000)
   {
      printf("FAIL: two runs differ\n");
      return 1;
   }
   return 0;
}

static int check_music(const char *core, const char *iwad)
{
   run_cfg   c;
   run_stats s, t;
   int       rc = 0;
   /* the title: music alone */
   set_cfg(&c, 44100, 1, 1, 0, 3);
   c.skip = 30;
   if (!run(core, iwad, TONES, &c, &s))
      return 1;
   print_stats("music", &c, &s);
   if (s.peak < 500)
   {
      printf("FAIL: no music was heard\n");
      rc = 1;
   }
   /* and into the demo, with the effects over it */
   set_cfg(&c, 44100, 1, 1, 0, CLICK_SECS);
   if (!run(core, iwad, TONES, &c, &t))
      return 1;
   print_stats("music", &c, &t);
   if (t.clipped)
   {
      printf("FAIL: %d samples at full scale\n", t.clipped);
      rc = 1;
   }
   return rc;
}

int main(int argc, char **argv)
{
   const char *mode;
   int         rc;

   if (argc < 4)
   {
      fprintf(stderr, "usage: %s core.so iwad click|pads|rate|same|music|stats\n",
            argv[0]);
      return 2;
   }
   mode = argv[3];

   if (!strcmp(mode, "stats"))
   {
      /* stats [seconds] [midi_player] [second file]: the content as it
       * is, no tones */
      run_cfg   c;
      run_stats s;
      set_cfg(&c, 44100, 1, argc > 5 ? atoi(argv[5]) : 0, 0,
            argc > 4 ? atoi(argv[4]) : 20);
      if (!run(argv[1], argv[2], argc > 6 ? argv[6] : NULL, &c, &s))
         return 1;
      print_stats("stats", &c, &s);
      return 0;
   }

   if (!write_tones(argv[2], TONES, 0) || !write_tones(argv[2], PADS, 1))
   {
      fprintf(stderr, "could not write the tone WADs\n");
      return 2;
   }
   if (!strcmp(mode, "click"))
      rc = check_click(argv[1], argv[2], TONES, "click");
   else if (!strcmp(mode, "pads"))
      rc = check_click(argv[1], argv[2], PADS, "pads");
   else if (!strcmp(mode, "rate"))
      rc = check_rate(argv[1], argv[2]);
   else if (!strcmp(mode, "same"))
      rc = check_same(argv[1], argv[2]);
   else if (!strcmp(mode, "music"))
      rc = check_music(argv[1], argv[2]);
   else
      return 2;
   printf(rc ? "FAIL (%s)\n" : "PASS (%s)\n", mode);
   return rc;
}
