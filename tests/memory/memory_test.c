/* memory_test.c: what a game takes of memory and of the disk.
 *
 *   memory_test <core.so> same <frames> <file>...
 * Each plays as the first does, picture and sound, read into memory and
 * mapped (prboom-mmap_wads): mapped, writing to a lump is a crash.
 *
 *   memory_test <core.so> cost <file>
 * It takes little more memory than it is large, few reads load it, and none
 * at all is made while it plays.
 *
 *   memory_test <core.so> again <file>
 * Of a state's level only what the game changes is made again by the second
 * load of it: that takes a quarter of the memory of the first at most, and
 * what is saved after it is what was loaded.  A hundred more leave the core
 * with the memory it had.
 *
 *   memory_test <core.so> after <file> <file>...
 * All are played one after another, and the last then plays as it does in a
 * process of its own.  Under a sanitizer none leaves anything.
 *
 *   memory_test <core.so> fails <file>
 * A map that cannot be loaded is not tried again each tic. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <dirent.h>
#include <dlfcn.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "libretro.h"

/* The core finds these before the C library's. */
static int disk;
#define REAL(ret, name, args) \
   static ret (*real) args; \
   if (!real) *(void **)&real = dlsym(RTLD_NEXT, #name); \
   disk++
DIR *opendir(const char *dir)
{ REAL(DIR *, opendir, (const char *)); return real(dir); }
FILE *fopen(const char *path, const char *mode)
{ REAL(FILE *, fopen, (const char *, const char *)); return real(path, mode); }
FILE *fopen64(const char *path, const char *mode)
{ REAL(FILE *, fopen64, (const char *, const char *)); return real(path, mode); }
int stat(const char *path, struct stat *st)
{ REAL(int, stat, (const char *, struct stat *)); return real(path, st); }

/* what is asked of the C library, but for a sanitizer's */
static size_t taken;
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
#define COUNTS_MEMORY
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
void *malloc(size_t size)
{ taken += size; return __libc_malloc(size); }
void *calloc(size_t n, size_t size)
{ taken += n * size; return __libc_calloc(n, size); }
#endif

static uint32_t    hash;
static int         frame, failures;
static const char *mapped;
static enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_0RGB1555;

static void add(const void *data, size_t n)
{
   const unsigned char *p = (const unsigned char *)data;
   for (; n; n--)
      hash = (hash ^ *p++) * 16777619u;
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const size_t row = w * (fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4u : 2u);
   unsigned y;
   for (y = 0; data && y < h; y++)
      add((const char *)data + y * pitch, row);
}
static size_t audio_batch(const int16_t *d, size_t frames)
{ add(d, frames * 4); return frames; }
static void audio_sample(int16_t l, int16_t r)
{ int16_t s[2]; s[0] = l; s[1] = r; add(s, 4); }
static void input_poll(void) { }

/* a new game, and then a walk about */
static int16_t input_state(unsigned port, unsigned dev, unsigned i, unsigned id)
{
   const int at = frame % 110;
   (void)i;
   if (port || dev != RETRO_DEVICE_JOYPAD)
      return 0;
   if (frame < 150)
      return id == RETRO_DEVICE_ID_JOYPAD_START ? frame >= 30 && frame < 33
           : id == RETRO_DEVICE_ID_JOYPAD_A
             && frame >= 50 && frame < 113 && (frame - 50) % 20 < 3;
   return id == RETRO_DEVICE_ID_JOYPAD_UP    ? at < 60
        : id == RETRO_DEVICE_ID_JOYPAD_RIGHT ? at >= 70 && at < 90
        : id == RETRO_DEVICE_ID_JOYPAD_B     ? at > 95 : 0;
}

static void message(enum retro_log_level level, const char *text, ...)
{
   char    line[1024];
   va_list args;
   (void)level;
   va_start(args, text);
   vsnprintf(line, sizeof(line), text, args);
   va_end(args);
   if (strstr(line, "ZNODES format unsupported"))
      failures++;
}

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         fmt = *(const enum retro_pixel_format *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = "memory_out";
         return true;
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = message;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *var = (struct retro_variable *)data;
         if (mapped && !strcmp(var->key, "prboom-mmap_wads"))
         {
            var->value = mapped;
            return true;
         }
         break;
      }
      default:
         break;
   }
   return false;
}

/* a line of a file of /proc that begins with this, or 0 */
static long proc(const char *file, const char *key)
{
   char  line[256];
   long  value = 0;
   FILE *f = fopen(file, "r");
   while (f && fgets(line, sizeof(line), f))
      if (!strncmp(line, key, strlen(key)))
         value = atol(line + strlen(key));
   if (f)
      fclose(f);
   return value;
}

#define SYM(name) do { *(void **)&name = dlsym(h, #name); \
   if (!name) { printf("FAIL: no %s\n", #name); return 2; } } while (0)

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
   const char *mode;
   uint32_t want = 0;
   int i, first, frames = 500, bad = 0, alone = 0, told = -1;
   void *h;

   if (argc < 4)
      return 2;
   setvbuf(stdout, NULL, _IONBF, 0);
   mode  = argv[2];
   first = 3;
   if (!strcmp(mode, "same"))
      frames = atoi(argv[first++]);
   if (!(h = dlopen(argv[1], RTLD_NOW))) { printf("FAIL: %s\n", dlerror()); return 2; }
   SYM(retro_set_environment); SYM(retro_set_video_refresh);
   SYM(retro_set_audio_sample); SYM(retro_set_audio_sample_batch);
   SYM(retro_set_input_poll); SYM(retro_set_input_state);
   SYM(retro_init); SYM(retro_deinit);
   SYM(retro_load_game); SYM(retro_unload_game); SYM(retro_run);
   SYM(retro_serialize_size); SYM(retro_serialize); SYM(retro_unserialize);
   if (!strcmp(mode, "after"))
   {
      /* the last alone, by a child */
      int   out[2];
      pid_t child;
      if (pipe(out) || (child = fork()) < 0)
         return 2;
      alone = !child;
      if (alone)
         first = argc - 1;
      else if (read(out[0], &want, sizeof(want)) != sizeof(want))
         return 2;
      told = out[1];
   }
   for (i = first * 2; i < argc * 2; i++)
   {
      const char *file = argv[i / 2];
      struct retro_game_info info;
      struct stat st;
      long peak, reads;

      if (i % 2 && strcmp(mode, "same"))
         continue;
      mapped = i % 2 ? "enabled" : "disabled";
      retro_set_environment(environ_cb);
      retro_set_video_refresh(video);
      retro_set_audio_sample(audio_sample);
      retro_set_audio_sample_batch(audio_batch);
      retro_set_input_poll(input_poll);
      retro_set_input_state(input_state);
      retro_init();
      memset(&info, 0, sizeof(info));
      info.path = file;
      hash  = 2166136261u;
      peak  = proc("/proc/self/status", "VmHWM:");
      reads = proc("/proc/self/io", "syscr:");
      if (!retro_load_game(&info))
      {
         printf("FAIL: %s did not load\n", file);
         return 1;
      }
      reads = proc("/proc/self/io", "syscr:") - reads;
      disk  = 0;
      for (frame = 0; frame < frames; frame++)
         retro_run();
      if (!strcmp(mode, "cost"))
      {
         const int during = disk;
         long      most;
         peak = proc("/proc/self/status", "VmHWM:") - peak;
         if (stat(file, &st))
            return 2;
         most = (long)(st.st_size / 1024) * 5 / 4 + 12 * 1024;
         printf("%s: %ld KB large, %ld KB taken (at most %ld), %ld reads to "
                "load (at most 100), %d in play\n", file,
                (long)(st.st_size / 1024), peak, most, reads, during);
         if (peak > most || reads > 100 || during)
         {
            printf("FAIL: that is too much\n");
            bad++;
         }
      }
      else if (!strcmp(mode, "again"))
      {
         const size_t size = retro_serialize_size();
         char  *state = (char *)calloc(1, size), *now = (char *)calloc(1, size);
         size_t took[4];
#ifdef COUNTS_MEMORY
         size_t grown = 0;
#endif
         int    k, ok = state && now && retro_serialize(state, size);

         for (k = 0; ok && k < 4; k++)
         {
            taken   = 0;
            ok      = retro_unserialize(state, size);
            took[k] = taken;
            memset(now, 0, size);
            ok = ok && retro_serialize(now, size) && !memcmp(state, now, size);
            /* on, and back again */
            for (frame = 500; ok && frame < 520; frame++)
               retro_run();
         }
#ifdef COUNTS_MEMORY
         if (ok)
         {
            size_t held = mallinfo2().uordblks;
            for (k = 0; k < 100; k++)
               retro_unserialize(state, size);
            grown = mallinfo2().uordblks - held;
         }
#endif
         free(state);
         free(now);
         printf("%s: ", file);
         if (!ok)
            printf("FAIL: load %d was not of the state\n", k);
         else
            printf("loads took %lu, %lu, %lu and %lu KB\n",
                   (unsigned long)(took[0] / 1024), (unsigned long)(took[1] / 1024),
                   (unsigned long)(took[2] / 1024), (unsigned long)(took[3] / 1024));
#ifdef COUNTS_MEMORY
         if (ok && (long)grown > 0)
         {
            printf("FAIL: a hundred loads kept %ld bytes\n", (long)grown);
            ok = 0;
         }
         if (ok && took[3] > took[0] / 4)
         {
            printf("FAIL: the level is made again each time\n");
            ok = 0;
         }
#endif
         bad += !ok;
      }
      else if (!strcmp(mode, "fails"))
      {
         printf("%s: tried %d times in %d frames\n", file, failures, frames);
         if (failures < 1 || failures > 10)
         {
            printf("FAIL: once is enough, and each start of a game is one\n");
            bad++;
         }
      }
      else if (!strcmp(mode, "after"))
      {
         if (alone)
         {
            retro_unload_game();
            retro_deinit();
            return write(told, &hash, sizeof(hash)) != sizeof(hash);
         }
         if (i / 2 != argc - 1)
            printf("%s: played\n", file);
         else
         {
            printf("%s: %s\n", file, hash == want ? "the same"
                   : "FAIL: plays differently after the others");
            bad += hash != want;
         }
      }
      else
      {
         if (i == first * 2)
            want = hash;
         if (hash != want)
            bad++;
         printf("%s%s: %s\n", file, i % 2 ? ", mapped" : "",
                hash == want ? "the same" : "FAIL: plays differently");
      }
      retro_unload_game();
      retro_deinit();
   }
   return bad ? 1 : 0;
}
