/* run_ahead_test.c: a game played a frame ahead is the game played plainly.
 *
 *   run_ahead_test <core.so> <wad> walk <seed> <frames>
 *   run_ahead_test <core.so> <wad> play|pause <frames>
 *
 * The game is played twice with the same keys.  The second time each frame
 * is followed by a state, a frame nobody sees or hears, and the load of that
 * state: what a frontend running ahead does.  After every frame the state
 * and the sound have to be those of the first time.
 *
 * "walk" goes through the menus and the game by keys drawn from the seed.
 * "play" starts a game and walks and fires in it, with the HUD over the
 * whole screen, and "pause" pauses it for the second half; there the picture
 * has to be the same too, once the game has melted in, and in a pause it has
 * to stand still. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "libretro.h"

#define STARTED 300          /* by then the game is on and has melted in */

typedef struct { uint32_t picture, sound, state; } frame_t;

static enum retro_pixel_format format = RETRO_PIXEL_FORMAT_0RGB1555;
static char        dir[64];
static int         hidden, held = -1, pausing, now, frames;
static uint32_t    picture, sound;

static uint32_t sum(uint32_t h, const void *data, size_t n)
{
   const unsigned char *p = (const unsigned char *)data;
   while (n--)
      h = (h ^ *p++) * 16777619u;
   return h;
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   size_t   row = w * (format == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2);
   unsigned y;
   if (!data || hidden)
      return;
   picture = 2166136261u;
   for (y = 0; y < h; y++)
      picture = sum(picture, (const char *)data + y * pitch, row);
}

static size_t audio_batch(const int16_t *data, size_t n)
{
   if (!hidden)
      sound = sum(sound, data, n * 4);
   return n;
}
static void audio_sample(int16_t l, int16_t r) { int16_t s[2]; s[0] = l; s[1] = r; audio_batch(s, 1); }
static void input_poll(void) { }

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void)index;
   if (port)
      return 0;
   if ((device & RETRO_DEVICE_MASK) == RETRO_DEVICE_KEYBOARD)
      return pausing && id == RETROK_PAUSE;
   if ((device & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD || held < 0)
      return 0;
   return id == RETRO_DEVICE_ID_JOYPAD_MASK ? (int16_t)(1 << held) : id == (unsigned)held;
}

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         format = *(const enum retro_pixel_format *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = dir;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         v->value = strcmp(v->key, "prboom-renderer") ? NULL : "software";
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
         return true;
   }
   return false;
}

/* The key held in this frame */
static void press(const char *mode, unsigned *seed)
{
   /* new game, episode, skill; then on, turning and firing */
   static const struct { int at, id, len; } keys[] = {
      { 100, RETRO_DEVICE_ID_JOYPAD_START, 4 }, { 117, RETRO_DEVICE_ID_JOYPAD_A, 4 },
      { 131, RETRO_DEVICE_ID_JOYPAD_A, 4 },     { 150, RETRO_DEVICE_ID_JOYPAD_A, 4 },
      { 170, RETRO_DEVICE_ID_JOYPAD_A, 4 },     { 250, RETRO_DEVICE_ID_JOYPAD_UP, 40 },
      { 330, RETRO_DEVICE_ID_JOYPAD_LEFT, 20 }, { 360, RETRO_DEVICE_ID_JOYPAD_R2, 30 },
      { 400, RETRO_DEVICE_ID_JOYPAD_DOWN, 40 } };
   static const int any[] = { RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN,
      RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_LEFT,
      RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_A,
      RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_START, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_Y };
   static int next = 100, until;
   size_t k;

   if (now == until)
      held = -1;
   if (!strcmp(mode, "walk"))
   {
      if (now != next)
         return;
      *seed = *seed * 1103515245u + 12345;
      held  = now == 100 ? RETRO_DEVICE_ID_JOYPAD_START
            : any[(*seed >> 16) % (sizeof(any) / sizeof(any[0]))];
      until = now + 4;
      next  = now + 12 + (*seed >> 24) % 8;
      return;
   }
   for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
      if (now == keys[k].at)
      {
         held  = keys[k].id;
         until = now + keys[k].len;
      }
   pausing = !strcmp(mode, "pause") && now >= frames / 2 && now < frames / 2 + 4;
}

#define SYM(f) do { *(void **)&f = dlsym(core, #f); \
   if (!f) { printf("FAIL: no " #f "\n"); return 2; } } while (0)

static int play(const char *so, const char *wad, const char *mode,
      unsigned seed, int ahead, const char *result)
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
   void (*retro_set_controller_port_device)(unsigned, unsigned);
   size_t (*retro_serialize_size)(void);
   bool (*retro_serialize)(void *, size_t);
   bool (*retro_unserialize)(const void *, size_t);
   struct retro_game_info info;
   void  *core = dlopen(so, RTLD_NOW);
   FILE  *out  = fopen(result, "wb");
   char  *state;
   size_t size;

   if (!core || !out)
   {
      printf("FAIL: %s\n", core ? result : dlerror());
      return 2;
   }
   SYM(retro_set_environment); SYM(retro_set_video_refresh);
   SYM(retro_set_audio_sample); SYM(retro_set_audio_sample_batch);
   SYM(retro_set_input_poll); SYM(retro_set_input_state);
   SYM(retro_init); SYM(retro_deinit); SYM(retro_load_game);
   SYM(retro_unload_game); SYM(retro_run); SYM(retro_set_controller_port_device);
   SYM(retro_serialize_size); SYM(retro_serialize); SYM(retro_unserialize);

   retro_set_environment(environ_cb);
   retro_set_video_refresh(video);
   retro_set_audio_sample(audio_sample);
   retro_set_audio_sample_batch(audio_batch);
   retro_set_input_poll(input_poll);
   retro_set_input_state(input_state);
   retro_init();
   memset(&info, 0, sizeof(info));
   info.path = wad;
   if (!retro_load_game(&info))
   {
      printf("FAIL: %s did not load\n", wad);
      return 2;
   }
   size  = retro_serialize_size();
   state = (char *)malloc(size);
   for (now = 0; now < frames; now++)
   {
      frame_t f;

      /* the menus by gamepad, the pause by its key */
      if (now == frames / 2 && !strcmp(mode, "pause"))
         retro_set_controller_port_device(0, RETRO_DEVICE_KEYBOARD);
      press(mode, &seed);
      sound = 2166136261u;
      retro_run();
      if (!now)
         continue;
      memset(state, 0, size);
      if (!retro_serialize(state, size))
      {
         printf("FAIL: no state after frame %d\n", now);
         return 1;
      }
      f.picture = picture;
      f.sound   = sound;
      f.state   = sum(2166136261u, state, size);
      fwrite(&f, sizeof(f), 1, out);
      if (!ahead)
         continue;
      hidden = 1;
      retro_run();
      hidden = 0;
      if (!retro_unserialize(state, size))
      {
         printf("FAIL: the state after frame %d did not load\n", now);
         return 1;
      }
   }
   fclose(out);
   free(state);
   retro_unload_game();
   retro_deinit();
   return 0;
}

int main(int argc, char **argv)
{
   const char *mode = argc > 3 ? argv[3] : "";
   int         walk = !strcmp(mode, "walk"), a, i, bad = 0;
   unsigned    seed = walk && argc > 4 ? (unsigned)atoi(argv[4]) : 0;
   frame_t    *was[2];

   if (argc < (walk ? 6 : 5) || (!walk && strcmp(mode, "play") && strcmp(mode, "pause")))
   {
      printf("usage: see the top of run_ahead_test.c\n");
      return 2;
   }
   frames = atoi(argv[walk ? 5 : 4]);
   for (a = 0; a < 2; a++)
   {
      /* each in a process and with settings of its own */
      char  result[96], cmd[128], cfg[256], base[96];
      const char *slash = strrchr(argv[2], '/');
      FILE *in;
      int   status;
      pid_t pid;

      snprintf(dir, sizeof(dir), "run_ahead_%d", a);
      snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
      if (system(cmd) || mkdir(dir, 0777))
         return 2;
      snprintf(result, sizeof(result), "%s/frames.bin", dir);
      if (!walk)
      {
         snprintf(base, sizeof(base), "%s", slash ? slash + 1 : argv[2]);
         if (strrchr(base, '.'))
            *strrchr(base, '.') = 0;
         snprintf(cfg, sizeof(cfg), "%s/%s", dir, base);
         mkdir(cfg, 0777);
         snprintf(cfg, sizeof(cfg), "%s/%s/prboom.cfg", dir, base);
         if (!(in = fopen(cfg, "w")))
            return 2;
         fprintf(in, "screenblocks 1\nhud_mode 1\n");
         fclose(in);
      }
      fflush(stdout);
      if (!(pid = fork()))
         exit(play(argv[1], argv[2], mode, seed, a, result));
      if (pid < 0 || waitpid(pid, &status, 0) != pid || status)
      {
         printf("FAIL: %s %s %u: the game played %s ended with %d\n",
               argv[2], mode, seed, a ? "ahead" : "plainly", status);
         return 1;
      }
      was[a] = (frame_t *)calloc((size_t)frames, sizeof(frame_t));
      if (!(in = fopen(result, "rb"))
            || fread(was[a] + 1, sizeof(frame_t), (size_t)frames - 1, in) != (size_t)frames - 1)
         return 2;
      fclose(in);
   }
   for (i = 1; i < frames && !bad; i++)
   {
      const char *what = NULL;
      if (was[0][i].state != was[1][i].state)
         what = "state";
      else if (was[0][i].sound != was[1][i].sound)
         what = "sound";
      else if (!walk && i > STARTED && was[0][i].picture != was[1][i].picture)
         what = "picture";
      if (what)
      {
         printf("FAIL: %s %s %u: the %s is another one from frame %d on\n",
               argv[2], mode, seed, what, i);
         bad = 1;
      }
      /* the key is seen within a few frames */
      if (!strcmp(mode, "pause") && i > frames / 2 + 8
            && was[1][i].picture != was[1][i - 1].picture)
      {
         printf("FAIL: %s: frame %d is not the one before it, in a pause\n", argv[2], i);
         bad = 1;
      }
   }
   if (!bad)
      printf("%s %s %u: %d frames, the same ahead as not\n", argv[2], mode, seed, frames);
   free(was[0]);
   free(was[1]);
   return bad;
}
