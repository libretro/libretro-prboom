/* disc_test.c: a game played from its CD image, or from an archive of
 * its directory or of that, is the game played from its IWAD.
 *
 *   disc_test <core.so> <frames> <iwad> <file>...
 *
 * Plays each and holds every frame's picture and sound against the
 * IWAD's.  The files after "-" have to be refused, and those after a "+"
 * play again. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include "libretro.h"

static uint32_t hash;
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
static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{ (void)p; (void)d; (void)i; (void)id; return 0; }

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         fmt = *(const enum retro_pixel_format *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = "disc_out";
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      default:
         break;
   }
   return false;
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
   void (*retro_get_system_info)(struct retro_system_info *);
   bool (*retro_load_game)(const struct retro_game_info *);
   void (*retro_unload_game)(void);
   void (*retro_run)(void);
   struct retro_system_info sys;
   uint32_t want = 0;
   int i, f, frames, refuse = 0, bad = 0;
   void *h;

   if (argc < 4)
      return 2;
   setvbuf(stdout, NULL, _IONBF, 0);
   frames = atoi(argv[2]);
   if (!(h = dlopen(argv[1], RTLD_NOW))) { printf("FAIL: %s\n", dlerror()); return 2; }
   SYM(retro_set_environment); SYM(retro_set_video_refresh);
   SYM(retro_set_audio_sample); SYM(retro_set_audio_sample_batch);
   SYM(retro_set_input_poll); SYM(retro_set_input_state);
   SYM(retro_init); SYM(retro_deinit); SYM(retro_get_system_info);
   SYM(retro_load_game); SYM(retro_unload_game); SYM(retro_run);
   /* the frontend has to hand over the archive, and not a file in it */
   memset(&sys, 0, sizeof(sys));
   retro_get_system_info(&sys);
   if (!sys.block_extract || !sys.need_fullpath || !strstr(sys.valid_extensions, "zip")
         || !strstr(sys.valid_extensions, "iso") || !strstr(sys.valid_extensions, "cue")
         || !strstr(sys.valid_extensions, "rar") || !strstr(sys.valid_extensions, "7z"))
   {
      printf("FAIL: \"%s\", block_extract %d\n", sys.valid_extensions, sys.block_extract);
      bad++;
   }
   for (i = 3; i < argc; i++)
   {
      struct retro_game_info info;
      bool ok;

      if (!strcmp(argv[i], "-") || !strcmp(argv[i], "+"))
      {
         refuse = argv[i][0] == '-';
         continue;
      }
      retro_set_environment(environ_cb);
      retro_set_video_refresh(video);
      retro_set_audio_sample(audio_sample);
      retro_set_audio_sample_batch(audio_batch);
      retro_set_input_poll(input_poll);
      retro_set_input_state(input_state);
      retro_init();
      memset(&info, 0, sizeof(info));
      info.path = argv[i];
      hash = 2166136261u;
      ok   = retro_load_game(&info);
      if (ok)
      {
         for (f = 0; f < frames; f++)
            retro_run();
         retro_unload_game();
      }
      retro_deinit();
      if (i == 3)
         want = hash;
      if (refuse ? ok : !ok || hash != want)
      {
         printf("FAIL: %s %s\n", argv[i], refuse ? "was taken" : ok
               ? "plays differently" : "did not load");
         bad++;
      }
      else
         printf("%s: %s\n", argv[i], refuse ? "refused" : "the same");
   }
   return bad ? 1 : 0;
}
