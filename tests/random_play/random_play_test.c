/* Plays at random, for the sanitizers to watch: a run forward for the most
 * part, turns, shots, doors, the map and its markers, other weapons, death
 * and what comes after it, and a savegame loaded into another moment of play
 * now and then. What it plays is told by a seed, and is the same each time.
 * RANDOM_PLAY_STATE names a file: a state in it, as another process left it,
 * is loaded first, and it is written at the end. RANDOM_PLAY_INVENTORY has the
 * shoulder buttons pressed as well.
 *
 * hardy is 1 for a player that nothing hurts.
 *
 * random_play_test core.so content seed [frames] [episode] [skill] [hardy]
 *
 * The core is to be built with -fsanitize=address,undefined: by itself this
 * only tells that nothing crashed or hung. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "libretro.h"

#define PLAYS_AT 260
#define TOO_LONG 60 /* seconds for one frame, under a sanitizer */
#define PRESSED(id) (1u << RETRO_DEVICE_ID_JOYPAD_##id)

static int inventory;
static unsigned frame_no, seed, held, episode, skill = 2;
static int stick[4], hardy;
static char dir[512];

static unsigned any(unsigned n)
{
   seed = seed * 1103515245u + 12345u;
   return ((seed >> 16) & 0x7fff) % n;
}

static int any_tilt(void) { return ((int)any(3) - 1) * 0x7fff; }

static void on_video(const void *d, unsigned w, unsigned h, size_t p)
{ (void)d; (void)w; (void)h; (void)p; }
static void on_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t on_audio(const int16_t *d, size_t n) { (void)d; return n; }
static void on_poll(void) {}

static int16_t on_input(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
   if (port)
      return 0;
   if (dev == RETRO_DEVICE_JOYPAD)
      return id < 16 ? (int16_t)((held >> id) & 1) : 0;
   if (dev == RETRO_DEVICE_ANALOG && idx < 2 && id < 2)
      return (int16_t)stick[idx * 2 + id];
   return 0;
}

static bool on_env(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = dir;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         v->value = !strcmp(v->key, "prboom-renderer") ? "software"
               : hardy && !strcmp(v->key, "prboom-invulnerability") ? "enabled" : NULL;
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
   }
   return false;
}

/* start, new game, the episode, the skill */
static void menu(unsigned f)
{
   held = 0;
   if (f >= 100 && f < 103)
      held = PRESSED(START);
   else if ((f >= 120 && f < 123) || (f >= 170 && f < 173) || (f >= 230 && f < 233))
      held = PRESSED(A);
   else if (f >= 140 && f < 140 + 6 * episode && (f - 140) % 6 < 3)
      held = PRESSED(DOWN);
   else if (f >= 190 && skill < 2 && f < 190 + 6 * (2 - skill) && (f - 190) % 6 < 3)
      held = PRESSED(UP);
   else if (f >= 190 && skill > 2 && f < 190 + 6 * (skill - 2) && (f - 190) % 6 < 3)
      held = PRESSED(DOWN);
}

static void play(void)
{
   static const unsigned some[] = {
      RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B,
      RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_Y,
      RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2,
      RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN,
      RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT,
      /* the inventory of Heretic and Hexen; a quick save in Doom, whose menu
       * would have the rest of the run */
      RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R };
   static const unsigned count = sizeof(some) / sizeof(some[0]);
   static unsigned now;
   unsigned i;

   if (frame_no % 11 == 0)
   {
      now = 0;
      for (i = 0; i < (inventory ? count : count - 2); i++)
         if (any(6) == 0)
            now |= 1u << some[i];
      if (any(40) == 0)
         now |= PRESSED(SELECT);
      stick[0] = any_tilt() / 2;
      stick[1] = any(4) ? -0x7fff : any_tilt();
      stick[2] = any(2) ? 0 : any_tilt() / 2;
      stick[3] = any(3) ? 0 : any_tilt() / 2;
   }
   held = frame_no % 11 < 8 ? now : 0;
}

#define SYM(h, s) do { *(void **)&s = dlsym(h, #s); \
   if (!s) { fprintf(stderr, "no %s\n", #s); return 2; } } while (0)

int main(int argc, char **argv)
{
   void (*retro_set_environment)(retro_environment_t);
   void (*retro_set_video_refresh)(retro_video_refresh_t);
   void (*retro_set_audio_sample)(retro_audio_sample_t);
   void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*retro_set_input_poll)(retro_input_poll_t);
   void (*retro_set_input_state)(retro_input_state_t);
   void (*retro_set_controller_port_device)(unsigned, unsigned);
   void (*retro_init)(void);
   void (*retro_deinit)(void);
   bool (*retro_load_game)(const struct retro_game_info *);
   void (*retro_unload_game)(void);
   void (*retro_run)(void);
   size_t (*retro_serialize_size)(void);
   bool (*retro_serialize)(void *, size_t);
   bool (*retro_unserialize)(const void *, size_t);
   struct retro_game_info game;
   const char *kept = getenv("RANDOM_PLAY_STATE");
   FILE *f;
   unsigned frames = 3000;
   void *h, *state = NULL;
   size_t state_size = 0;

   if (argc < 4 || !getcwd(dir, sizeof(dir)))
   {
      fprintf(stderr, "usage: %s core content seed [frames] [episode] [skill] [hardy]\n", argv[0]);
      return 2;
   }
   seed = (unsigned)strtoul(argv[3], NULL, 0);
   inventory = getenv("RANDOM_PLAY_INVENTORY") != NULL;
   if (argc > 4) frames  = (unsigned)strtoul(argv[4], NULL, 0);
   if (argc > 5) episode = (unsigned)strtoul(argv[5], NULL, 0);
   if (argc > 6) skill   = (unsigned)strtoul(argv[6], NULL, 0);
   if (argc > 7) hardy   = atoi(argv[7]);

   h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
   if (!h)
   {
      fprintf(stderr, "%s\n", dlerror());
      return 2;
   }
   SYM(h, retro_set_environment);
   SYM(h, retro_set_video_refresh);
   SYM(h, retro_set_audio_sample);
   SYM(h, retro_set_audio_sample_batch);
   SYM(h, retro_set_input_poll);
   SYM(h, retro_set_input_state);
   SYM(h, retro_set_controller_port_device);
   SYM(h, retro_init);
   SYM(h, retro_deinit);
   SYM(h, retro_load_game);
   SYM(h, retro_unload_game);
   SYM(h, retro_run);
   SYM(h, retro_serialize_size);
   SYM(h, retro_serialize);
   SYM(h, retro_unserialize);

   retro_set_environment(on_env);
   retro_set_video_refresh(on_video);
   retro_set_audio_sample(on_sample);
   retro_set_audio_sample_batch(on_audio);
   retro_set_input_poll(on_poll);
   retro_set_input_state(on_input);
   retro_init();
   memset(&game, 0, sizeof(game));
   game.path = argv[2];
   if (!retro_load_game(&game))
   {
      fprintf(stderr, "%s did not load\n", argv[2]);
      return 2;
   }

   for (frame_no = 0; frame_no < frames; frame_no++)
   {
      alarm(TOO_LONG);
      if (frame_no == PLAYS_AT)
         retro_set_controller_port_device(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2));
      if (frame_no < PLAYS_AT)
         menu(frame_no);
      else
         play();

      if (frame_no == 600 && kept && (f = fopen(kept, "rb")))
      {
         state_size = retro_serialize_size() * 2;
         state      = calloc(1, state_size);
         state_size = state ? fread(state, 1, state_size, f) : 0;
         fclose(f);
         if (!state_size || !retro_unserialize(state, state_size))
         {
            fprintf(stderr, "FAIL: the state in %s did not load\n", kept);
            return 1;
         }
      }
      if (frame_no > 600 && (frame_no % 997 == 0 || frame_no == frames - 1))
      {
         const size_t size = retro_serialize_size();
         if (size > state_size)
         {
            free(state);
            state      = malloc(size);
            state_size = size;
         }
         if (!state || !retro_serialize(state, state_size))
         {
            fprintf(stderr, "FAIL: no state at frame %u\n", frame_no);
            return 1;
         }
      }
      if (state && frame_no % 997 == 300 && !retro_unserialize(state, state_size))
      {
         fprintf(stderr, "FAIL: a state did not load at frame %u\n", frame_no);
         return 1;
      }
      retro_run();
   }
   alarm(0);
   if (kept && state && (f = fopen(kept, "wb")))
   {
      fwrite(state, 1, state_size, f);
      fclose(f);
   }
   retro_unload_game();
   retro_deinit();
   free(state);
   /* the core stays: it keeps what it grew, which is no leak */
   return 0;
}
