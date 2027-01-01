/* Plays at random, for the sanitizers to watch: a run forward for the most
 * part, turns, shots, doors, the map and its markers, other weapons, death
 * and what comes after it, and a savegame loaded into another moment of play
 * now and then. What it plays is told by a seed, and is the same each time.
 * RANDOM_PLAY_STATE names a file: a state in it, as another process left it,
 * is loaded first, and it is written at the end. With RANDOM_PLAY_OTHER that
 * may be one of the map as it was before it was changed, which is declined, or
 * loaded when nothing of it is different. RANDOM_PLAY_INVENTORY has the
 * shoulder buttons pressed as well.
 *
 * RANDOM_PLAY_MEDDLE has more to it than play: the game's menus gone through
 * and what they set set to something else, the core's options changed as the
 * frontend lets one, the game reset, and loaded again when it was quit.
 * RANDOM_PLAY_NEXT is another game to load in the first one's place, and the
 * other way about, each 1500 frames.
 *
 * RANDOM_PLAY_WATCH leaves the pad alone: the demos play.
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
#include "random_pad.h"

#define PLAYS_AT 260
#define TOO_LONG 60 /* seconds for one frame, under a sanitizer */
#define PRESSED(id) (1u << RETRO_DEVICE_ID_JOYPAD_##id)

static int inventory, meddle, told, quit, watch;
static unsigned began;                 /* the frame this session did */
static unsigned frame_no, held, episode, skill = 2;
static int stick[4], hardy;
static char dir[512];

static unsigned long seen;
static void on_video(const void *d, unsigned w, unsigned h, size_t p)
{
   /* all of it is read: it has to be there */
   unsigned x, y;
   if (d && d != RETRO_HW_FRAME_BUFFER_VALID)
      for (y = 0; y < h; y++)
         for (x = 0; x < w * 2; x += 2)
            seen += ((const unsigned char *)d)[y * p + x];
}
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
      case RETRO_ENVIRONMENT_SHUTDOWN:
         quit = 1;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         if (meddle && (v->value = random_option(v->key)) != NULL)
            return true;
         v->value = !strcmp(v->key, "prboom-renderer") ? "software"
               : hardy && !strcmp(v->key, "prboom-invulnerability") ? "enabled" : NULL;
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = told != 0;
         told = 0;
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
   random_pad(frame_no, inventory, &held, stick);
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
   void (*retro_reset)(void);
   size_t (*retro_serialize_size)(void);
   bool (*retro_serialize)(void *, size_t);
   bool (*retro_unserialize)(const void *, size_t);
   struct retro_game_info game;
   const char *kept = getenv("RANDOM_PLAY_STATE"), *next = getenv("RANDOM_PLAY_NEXT");
   FILE *f;
   unsigned frames = 3000;
   void *h, *state = NULL;
   size_t state_size = 0;

   if (argc < 4 || !getcwd(dir, sizeof(dir)))
   {
      fprintf(stderr, "usage: %s core content seed [frames] [episode] [skill] [hardy]\n", argv[0]);
      return 2;
   }
   random_seed = (unsigned)strtoul(argv[3], NULL, 0);
   meddle = getenv("RANDOM_PLAY_MEDDLE") != NULL;
   inventory = getenv("RANDOM_PLAY_INVENTORY") != NULL;
   watch     = getenv("RANDOM_PLAY_WATCH") != NULL;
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
   SYM(h, retro_reset);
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
      if (next && frame_no && frame_no % 1500 == 0)
         quit = 1;
      if (quit)
      {
         const char *was = game.path;
         quit = 0;
         if (next)
         {
            game.path = next;
            next      = was;
            /* no state of the one is the other's */
            free(state);
            state      = NULL;
            state_size = 0;
         }
         retro_unload_game();
         retro_deinit();
         retro_init();
         if (!retro_load_game(&game))
         {
            fprintf(stderr, "FAIL: not loaded again at frame %u\n", frame_no);
            return 1;
         }
         began = frame_no;
      }
      if (frame_no - began == PLAYS_AT)
         retro_set_controller_port_device(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2));
      if (watch)
         held = 0;
      else if (frame_no - began < PLAYS_AT)
         menu(frame_no - began);
      else if (meddle && RANDOM_IN_MENU(frame_no))
         random_menu(frame_no, &held, stick);
      else
         play();
      if (meddle && frame_no >= PLAYS_AT && frame_no % 97 == 0)
      {
         random_change();
         told = 1;
      }
      if (meddle && frame_no >= PLAYS_AT && random_below(2500) == 0)
         retro_reset();

      if (frame_no == 600 && kept && (f = fopen(kept, "rb")))
      {
         state_size = retro_serialize_size() * 2;
         state      = calloc(1, state_size);
         state_size = state ? fread(state, 1, state_size, f) : 0;
         fclose(f);
         if (state_size && retro_unserialize(state, state_size))
            ;
         else if (getenv("RANDOM_PLAY_OTHER"))
            state_size = 0;
         else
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
