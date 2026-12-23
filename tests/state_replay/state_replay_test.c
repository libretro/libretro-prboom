/* state_replay_test.c: a state that is loaded plays on exactly as the
 * run it was saved from did, and saves again as the same bytes.
 *
 *   state_replay_test <core.so> <iwad> [warm] [span] [sound|runahead|strict]
 *
 * Runs <warm> frames, saves, runs <span> frames noting each frame's
 * picture and sound; loads the state, saves again, runs <span> frames
 * and compares.  Rewind, run-ahead and link play all rest on this.
 *
 * The picture must match.  The sound and the state's bytes are reported,
 * and count as well when "strict" is given. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <dlfcn.h>
#include "libretro.h"

#define MAXSPAN 2048

static uint32_t vhash[2][MAXSPAN], ahash[2][MAXSPAN];
static int pass = -1, at;
/* a frame run ahead of the one shown: not seen, not heard */
static int ahead;
static uint32_t acc_a;
static enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_0RGB1555;
static char sysdir[1024] = ".";

/* STATE_REPLAY_LOG=1 lets the core's log through */
static void log_cb(enum retro_log_level l, const char *f, ...)
{
   va_list ap;
   (void)l;
   if (!getenv("STATE_REPLAY_LOG"))
      return;
   va_start(ap, f);
   vfprintf(stderr, f, ap);
   va_end(ap);
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const unsigned char *p = (const unsigned char *)data;
   unsigned bpp = fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2, x, y;
   uint32_t hash = 2166136261u;
   if (pass < 0 || at >= MAXSPAN || ahead)
      return;
   if (p)
      for (y = 0; y < h; y++)
         for (x = 0; x < w * bpp; x++)
            hash = (hash ^ p[y * pitch + x]) * 16777619u;
   vhash[pass][at] = hash;
   /* STATE_REPLAY_DUMP=n writes frame n of each pass, to look at */
   if (p && getenv("STATE_REPLAY_DUMP") && at == atoi(getenv("STATE_REPLAY_DUMP")))
   {
      char name[64];
      FILE *f;
      sprintf(name, "replay_pass%d.ppm", pass);
      f = fopen(name, "wb");
      if (f)
      {
         fprintf(f, "P6\n%u %u\n255\n", w, h);
         for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
            {
               unsigned char rgb[3];
               if (bpp == 4)
               {
                  const unsigned char *q = p + y * pitch + x * 4;
                  rgb[0] = q[2]; rgb[1] = q[1]; rgb[2] = q[0];
               }
               else
               {
                  unsigned v = p[y * pitch + x * 2] | (p[y * pitch + x * 2 + 1] << 8);
                  rgb[0] = (unsigned char)((v >> 11) << 3);
                  rgb[1] = (unsigned char)(((v >> 5) & 63) << 2);
                  rgb[2] = (unsigned char)((v & 31) << 3);
               }
               fwrite(rgb, 1, 3, f);
            }
         fclose(f);
      }
   }
}

/* STATE_REPLAY_AUDIO=1 writes each pass's sound to replay_pass<n>.raw */
static FILE *audio_out;
static size_t audio_batch(const int16_t *d, size_t frames)
{
   size_t i;
   if (ahead)
      return frames;
   if (audio_out)
      fwrite(d, 4, frames, audio_out);
   for (i = 0; i < frames * 2; i++)
      acc_a = (acc_a ^ (uint16_t)d[i]) * 16777619u;
   return frames;
}
static void audio_sample(int16_t l, int16_t r) { int16_t s[2]; s[0] = l; s[1] = r; audio_batch(s, 1); }
static void input_poll(void) { }
static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{ (void)p; (void)d; (void)i; (void)id; return 0; }

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         fmt = *(const enum retro_pixel_format *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = sysdir;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         /* STATE_REPLAY_OPT="key=value,key=value" sets core options */
         struct retro_variable *var = (struct retro_variable *)data;
         const char *opt = getenv("STATE_REPLAY_OPT");
         static char val[8][64];
         static int  slot;
         size_t klen = var->key ? strlen(var->key) : 0;

         var->value = NULL;
         while (opt && klen)
         {
            if (!strncmp(opt, var->key, klen) && opt[klen] == '=')
            {
               size_t n = strcspn(opt + klen + 1, ",");
               char *out = val[slot++ & 7];
               if (n > 63)
                  n = 63;
               memcpy(out, opt + klen + 1, n);
               out[n] = 0;
               var->value = out;
               return true;
            }
            opt = strchr(opt, ',');
            if (opt)
               opt++;
         }
         return false;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      default:
         break;
   }
   return false;
}

#define SYM(h, name) do { *(void **)&name = dlsym(h, #name); \
   if (!name) { printf("FAIL: no %s\n", #name); return 2; } } while (0)


/* STATE_REPLAY_MOD=1: a WAD whose every song is one small four-channel
 * module, written here, so that a player which can only seek is run
 * without a file of its own in the tree. */
static void put32(FILE *o, unsigned long v)
{
   fputc((int)(v & 255), o); fputc((int)((v >> 8) & 255), o);
   fputc((int)((v >> 16) & 255), o); fputc((int)((v >> 24) & 255), o);
}

static int write_mod_wad(const char *path)
{
   static const char *const more[] = {
      "D_INTRO", "D_INTROA", "D_INTER", "D_VICTOR", "D_BUNNY", "D_RUNNIN",
      "D_STALKS", "D_COUNTD", "D_BETWEE", "D_DOOM", "D_THE_DA", "D_SHAWN",
      "D_DDTBLU", "D_IN_CIT", "D_DEAD", "D_STLKS2", "D_THEDA2", "D_DOOM2",
      "D_DDTBL2", "D_RUNNI2", "D_DEAD2", "D_STLKS3", "D_ROMERO", "D_SHAWN2",
      "D_MESSAG", "D_COUNT2", "D_DDTBL3", "D_AMPIE", "D_THEDA3", "D_ADRIAN",
      "D_MESSG2", "D_ROMER2", "D_TENSE", "D_SHAWN3", "D_OPENIN", "D_EVIL",
      "D_ULTIMA", "D_READ_M", "D_DM2TTL", "D_DM2INT" };
   static const int periods[8] = { 428, 381, 339, 320, 285, 254, 226, 214 };
   static unsigned char mod[1084 + 2 * 1024 + 4096];
   char names[36 + 40][9];
   unsigned char *m = mod;
   int count = 0, e, l, i, pat, row, ch;
   unsigned long len;
   FILE *o;

   for (e = 1; e <= 4; e++)
      for (l = 1; l <= 9; l++)
         sprintf(names[count++], "D_E%dM%d", e, l);
   for (i = 0; i < (int)(sizeof(more) / sizeof(more[0])); i++)
      strcpy(names[count++], more[i]);

   memset(mod, 0, sizeof(mod));
   memcpy(m, "replay test", 11);
   m += 20;
   memcpy(m, "saw", 3);                 /* the one sample: 4096 bytes */
   m[22] = 0x08; m[23] = 0x00;          /* length in words, big-endian */
   m[25] = 64;                          /* volume */
   m[28] = 0x08; m[29] = 0x00;          /* it loops over its whole length */
   m += 30;
   for (i = 1; i < 31; i++, m += 30)
      m[29] = 1;
   *m++ = 4;                            /* four positions */
   *m++ = 127;
   m[1] = 1; m[3] = 1;                  /* patterns 0 1 0 1 */
   m += 128;
   memcpy(m, "M.K.", 4);
   m += 4;
   for (pat = 0; pat < 2; pat++)
      for (row = 0; row < 64; row++)
         for (ch = 0; ch < 4; ch++, m += 4)
            if (row % 4 == ch && (row / 4 + pat) % 2 == 0)
            {
               int per = periods[(row / 2 + ch * 2 + pat * 3) % 8];
               m[0] = (unsigned char)((per >> 8) & 15);
               m[1] = (unsigned char)(per & 255);
               m[2] = 0x10;
            }
   for (i = 0; i < 4096; i++)
      m[i] = (unsigned char)(int)(60.0 * ((i % 64) / 32.0 - 1.0));
   len = (unsigned long)(m + 4096 - mod);

   if (!(o = fopen(path, "wb")))
      return 0;
   fwrite("PWAD", 1, 4, o);
   put32(o, (unsigned long)count);
   put32(o, 12 + len);
   fwrite(mod, 1, len, o);
   for (i = 0; i < count; i++)
   {
      char name[8];
      memset(name, 0, sizeof(name));
      memcpy(name, names[i], strlen(names[i]));
      put32(o, 12);
      put32(o, len);
      fwrite(name, 1, 8, o);
   }
   fclose(o);
   return 1;
}

int main(int argc, char **argv)
{
   void (*retro_set_environment)(retro_environment_t);
   void (*retro_set_video_refresh)(retro_video_refresh_t);
   void (*retro_set_audio_sample)(retro_audio_sample_t);
   void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*retro_set_input_poll)(retro_input_poll_t);
   void (*retro_set_input_state)(retro_input_state_t);
   void (*retro_init)(void);
   void (*retro_deinit)(void);
   bool (*retro_load_game)(const struct retro_game_info *);
   void (*retro_unload_game)(void);
   void (*retro_run)(void);
   size_t (*retro_serialize_size)(void);
   bool (*retro_serialize)(void *, size_t);
   bool (*retro_unserialize)(const void *, size_t);
   struct retro_game_info info;
   unsigned char *s1, *s2;
   size_t size, i;
   int warm = argc > 3 ? atoi(argv[3]) : 400, span = argc > 4 ? atoi(argv[4]) : 300;
   int f, bad_v = -1, bad_a = -1, rc = 0;
   int strict = argc > 5 && !strcmp(argv[5], "strict");
   int runahead = argc > 5 && !strcmp(argv[5], "runahead");
   int sound = runahead || (argc > 5 && !strcmp(argv[5], "sound"));
   long first = -1, differ = 0;
   void *h;
   char *slash;

   if (argc < 3)
      return 2;
   if (span > MAXSPAN)
      span = MAXSPAN;
   h = dlopen(argv[1], RTLD_NOW);
   if (!h) { printf("FAIL: %s\n", dlerror()); return 2; }
   SYM(h, retro_set_environment); SYM(h, retro_set_video_refresh);
   SYM(h, retro_set_audio_sample); SYM(h, retro_set_audio_sample_batch);
   SYM(h, retro_set_input_poll); SYM(h, retro_set_input_state);
   SYM(h, retro_init); SYM(h, retro_deinit); SYM(h, retro_load_game);
   SYM(h, retro_unload_game); SYM(h, retro_run);
   SYM(h, retro_serialize_size); SYM(h, retro_serialize); SYM(h, retro_unserialize);

   strncpy(sysdir, argv[2], sizeof(sysdir) - 1);
   slash = strrchr(sysdir, '/');
   if (slash) *slash = 0; else strcpy(sysdir, ".");

   retro_set_environment(environ_cb);
   retro_set_video_refresh(video);
   retro_set_audio_sample(audio_sample);
   retro_set_audio_sample_batch(audio_batch);
   retro_set_input_poll(input_poll);
   retro_set_input_state(input_state);
   retro_init();
   memset(&info, 0, sizeof(info));
   info.path = argv[2];
   /* STATE_REPLAY_CFG="music_volume 0;sfx_volume 15" runs the game from
    * a playlist with those lines as its config, in the working
    * directory; STATE_REPLAY_PWAD=<path> adds a WAD to the playlist */
   if (getenv("STATE_REPLAY_CFG") || getenv("STATE_REPLAY_PWAD")
         || getenv("STATE_REPLAY_MOD"))
   {
      static char list[4096 + 32];
      char cwd[4096], iwad[4096];
      const char *c = getenv("STATE_REPLAY_CFG");
      const char *w = getenv("STATE_REPLAY_PWAD");
      FILE *o;
      if (!c)
         c = "";
      if (getenv("STATE_REPLAY_MOD"))
      {
         if (!write_mod_wad("replay_mod.wad"))
            return 2;
         w = "replay_mod.wad";
      }
      if (!realpath(".", cwd) || !realpath(argv[2], iwad))
         return 2;
      if (!(o = fopen("replay_run.prboom.cfg", "w")))
         return 2;
      for (; *c; c++)
         fputc(*c == ';' ? '\n' : *c, o);
      fputc('\n', o);
      fclose(o);
      if (!(o = fopen("replay_run.m3u", "w")))
         return 2;
      fprintf(o, "%s\n", iwad);
      if (w)
      {
         char pwad[4096];
         if (!realpath(w, pwad))
            return 2;
         fprintf(o, "%s\n", pwad);
      }
      fclose(o);
      snprintf(list, sizeof(list), "%s/replay_run.m3u", cwd);
      info.path = list;
   }
   if (!retro_load_game(&info)) { printf("FAIL: load\n"); return 2; }

   for (f = 0; f < warm; f++)
      retro_run();
   size = retro_serialize_size();
   s1 = (unsigned char *)calloc(1, size);
   s2 = (unsigned char *)calloc(1, size);
   if (!size || !retro_serialize(s1, size)) { printf("FAIL: save\n"); return 2; }
   for (pass = 0; pass < 2; pass++)
   {
      /* "runahead": the plain run starts from a load too, and one from
       * as far on as the other run's, so that the two differ by the
       * running ahead and nothing else; what a load alone does is the
       * "sound" runs' to hold */
      if (pass == 0 && runahead)
      {
         ahead = 1;
         for (at = 0; at < span; at++)
            retro_run();
         ahead = 0;
         if (!retro_unserialize(s1, size))
         {
            printf("FAIL: load state\n");
            return 2;
         }
      }
      if (pass == 1)
      {
         if (!retro_unserialize(s1, size)) { printf("FAIL: load state\n"); return 2; }
         if (!retro_serialize(s2, size)) { printf("FAIL: save after load\n"); return 2; }
      }
      if (getenv("STATE_REPLAY_AUDIO"))
      {
         char name[32];
         if (audio_out)
            fclose(audio_out);
         sprintf(name, "replay_pass%d.raw", pass);
         audio_out = fopen(name, "wb");
      }
      for (at = 0; at < span; at++)
      {
         acc_a = 2166136261u;
         retro_run();
         ahash[pass][at] = acc_a;
         /* "runahead": as a frontend running one frame ahead does, the
          * second pass saves after every frame, runs a frame nobody
          * sees or hears, and loads */
         if (pass == 1 && runahead)
         {
            /* a state's size goes with the level */
            static unsigned char *s3;
            static size_t size3;
            if (retro_serialize_size() > size3)
            {
               size3 = retro_serialize_size();
               s3    = (unsigned char *)realloc(s3, size3);
            }
            if (!s3 || !retro_serialize(s3, size3)) { printf("FAIL: save\n"); return 2; }
            ahead = 1;
            retro_run();
            ahead = 0;
            if (!retro_unserialize(s3, size3)) { printf("FAIL: load state\n"); return 2; }
         }
         /* STATE_REPLAY_SNAP=n: the state after frame n of each pass */
         if (getenv("STATE_REPLAY_SNAP") && at == atoi(getenv("STATE_REPLAY_SNAP")))
         {
            static unsigned char *snap[2];
            size_t zs = retro_serialize_size(), k, runs = 0;
            snap[pass] = (unsigned char *)calloc(1, zs);
            retro_serialize(snap[pass], zs);
            if (pass == 1)
               for (k = 0; k < zs && runs < 40; k++)
                  if (snap[0][k] != snap[1][k])
                  {
                     size_t j = k;
                     while (j < zs && (snap[0][j] != snap[1][j] || (j + 8 < zs && memcmp(snap[0] + j, snap[1] + j, 8))))
                        j++;
                     printf("  snap %d: bytes %lu..%lu differ: %02x %02x -> %02x %02x (from %lu)\n", at, (unsigned long)k, (unsigned long)(j - 1),
                           snap[0][k & ~(size_t)1], snap[0][k | 1], snap[1][k & ~(size_t)1], snap[1][k | 1], (unsigned long)(k & ~(size_t)1));
                     runs++;
                     k = j;
                  }
         }
      }
   }
   for (i = 0; i < size; i++)
      if (s1[i] != s2[i])
      {
         if (first < 0) first = (long)i;
         differ++;
      }
   /* where: the first few runs of bytes that differ */
   {
      int runs = 0;
      for (i = 0; i < size && runs < 12; i++)
         if (s1[i] != s2[i])
         {
            size_t j = i;
            while (j < size && (s1[j] != s2[j] || (j + 8 < size && memcmp(s1 + j, s2 + j, 8))))
               j++;
            printf("  bytes %lu..%lu differ", (unsigned long)i, (unsigned long)(j - 1));
            if (j - i <= 8)
            {
               size_t q;
               printf(":");
               for (q = i; q < j; q++) printf(" %02x", s1[q]);
               printf(" ->");
               for (q = i; q < j; q++) printf(" %02x", s2[q]);
            }
            printf("\n");
            runs++;
            i = j;
         }
   }
   {
      int nv = 0, na = 0, lv = -1, la = -1;
      for (f = 0; f < span; f++)
      {
         if (vhash[0][f] != vhash[1][f]) { if (bad_v < 0) bad_v = f; nv++; lv = f; }
         if (ahash[0][f] != ahash[1][f]) { if (bad_a < 0) bad_a = f; na++; la = f; }
      }
      if (getenv("STATE_REPLAY_LIST"))
         for (f = 0; f < span; f++)
            if (vhash[0][f] != vhash[1][f])
            {
               int g, same = -1;
               /* is it another frame of the saved run, shown early or late? */
               for (g = f - 4; g <= f + 4; g++)
                  if (g >= 0 && g < span && vhash[0][g] == vhash[1][f])
                     same = g;
               if (same >= 0) printf("%d(=%d) ", f, same); else printf("%d ", f);
            }
      if (nv || na)
         printf("  picture: %d frames differ, the last %d; sound: %d, the last %d\n", nv, lv, na, la);
   }
   printf("state %lu bytes; saved again after a load: %ld differ", (unsigned long)size, differ);
   if (first >= 0) printf(" (first at %ld)", first);
   printf("\n%d frames after the load: picture ", span);
   if (bad_v < 0) printf("the same"); else printf("differs from frame %d", bad_v);
   printf(", sound ");
   if (bad_a < 0) printf("the same\n"); else printf("differs from frame %d\n", bad_a);
   /* the picture always counts; the sound and the bytes with "strict" */
   if (bad_v >= 0 || (sound && bad_a >= 0) || (strict && (differ || bad_a >= 0)))
   {
      printf("FAIL\n");
      rc = 1;
   }
   else
      printf("state replay: ok\n");
   retro_unload_game();
   retro_deinit();
   free(s1); free(s2);
   return rc;
}
