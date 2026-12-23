/* Dead, a click of the left mouse button starts the player again.
 *
 * The map is one room whose floor takes a fifth of the player's health
 * every second, so he is dead a few seconds after the game starts, and
 * the game is started from the menu with the keyboard: the port is set
 * to RetroKeyboard/Mouse.  Three sessions, each in a process of its own,
 * give the same input up to the click:
 *
 *   quiet   nothing more; the view stays on the floor
 *   click   the left button, once the player is dead
 *   held    the left button from before the death and on
 *
 * The frame just before the click has to be the same in quiet and click
 * (or nothing below means anything) and a frame after it different (the
 * level began again).  Quiet and held have to show, after it, just what
 * they showed before: a dead player's view from the floor is still. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <unistd.h>
#include <dlfcn.h>
#include <sys/wait.h>
#include <libretro.h>

#define FRAMES     1000
#define GAME_AT    300          /* the last menu key is down by here */
#define HELD_FROM  330          /* alive still */
#define CLICK_AT   800          /* dead for certain: 100 health, 20 a second */
#define BEFORE     (CLICK_AT - 2)
#define AFTER      (CLICK_AT + 120)

static int      mode;           /* 0 quiet, 1 click, 2 held */
static int      frame_no;
static uint32_t out[2];         /* the frame before, and the one after */
static enum retro_pixel_format pix_fmt = RETRO_PIXEL_FORMAT_RGB565;
static char     sysdir[PATH_MAX];

static void log_cb(enum retro_log_level l, const char *f, ...) { (void)l; (void)f; }

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const unsigned char *p = (const unsigned char*)data;
   unsigned bpp = pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
   uint32_t hash = 2166136261u;
   unsigned x, y;
   if (!p || (frame_no != BEFORE && frame_no != AFTER))
      return;
   for (y = 0; y < h; y++)
      for (x = 0; x < w * bpp; x++)
         hash = (hash ^ p[y * pitch + x]) * 16777619u;
   out[frame_no == AFTER] = hash;
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll(void) { }

static int down(int from, int len)
{
   return frame_no >= from && frame_no < from + len;
}

static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   (void)i;
   if (p)
      return 0;
   if (d == RETRO_DEVICE_KEYBOARD)
   {
      /* the menu, then New Game, the episode and the skill */
      if (id == RETROK_ESCAPE)
         return down(100, 4);
      if (id == RETROK_RETURN)
         return down(140, 4) || down(180, 4) || down(220, 4) || down(260, 4);
      return 0;
   }
   if (d == RETRO_DEVICE_MOUSE && id == RETRO_DEVICE_ID_MOUSE_LEFT)
   {
      if (mode == 1)
         return down(CLICK_AT, 4);
      if (mode == 2)
         return frame_no >= HELD_FROM;
   }
   return 0;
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
         ((struct retro_variable*)data)->value = NULL;
         return false;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = false;
         return true;
      default:
         break;
   }
   return false;
}

static void put16(unsigned char *p, unsigned v)
{
   p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
}

static void put32(unsigned char *p, uint32_t v)
{
   put16(p, v & 0xffffu); put16(p + 2, v >> 16);
}

/* E1M1 as one square room on a floor that hurts */
static int write_map(const char *path)
{
   static const char *const names[11] = { "E1M1", "THINGS", "LINEDEFS",
      "SIDEDEFS", "VERTEXES", "SEGS", "SSECTORS", "NODES", "SECTORS",
      "REJECT", "BLOCKMAP" };
   /* clockwise, so that the lines face into the room */
   static const short vx[4][2] = { {0,0}, {0,256}, {256,256}, {256,0} };
   static unsigned char things[10], lines[4 * 14], sides[4 * 30], verts[16];
   static unsigned char nodes[128], sectors[26], reject[1];
   const unsigned char *data[11];
   size_t len[11];
   unsigned char hdr[12], ent[16];
   uint32_t pos = 12;
   int i, nlen = 0;
   FILE *f;

   put16(things, 160); put16(things + 2, 96);
   put16(things + 4, 90); put16(things + 6, 1); put16(things + 8, 7);
   for (i = 0; i < 4; i++)
   {
      put16(verts + i * 4, (unsigned)vx[i][0]);
      put16(verts + i * 4 + 2, (unsigned)vx[i][1]);
      put16(lines + i * 14, (unsigned)i);
      put16(lines + i * 14 + 2, (unsigned)((i + 1) & 3));
      put16(lines + i * 14 + 4, 1);
      put16(lines + i * 14 + 10, (unsigned)i);
      put16(lines + i * 14 + 12, 0xFFFF);
      sides[i * 30 + 4] = sides[i * 30 + 12] = '-';
      memcpy(sides + i * 30 + 20, "STARTAN2", 8);
   }
   put16(sectors, 0);
   put16(sectors + 2, 128);
   memcpy(sectors + 4, "FLOOR4_8", 8);
   memcpy(sectors + 12, "CEIL3_5", 7);
   put16(sectors + 20, 160);
   put16(sectors + 22, 16);            /* 20% damage */
   /* extended nodes: the room cut along its diagonal */
   memcpy(nodes, "XNOD", 4);            nlen = 4;
   put32(nodes + nlen, 4);              nlen += 4;
   put32(nodes + nlen, 0);              nlen += 4;
   put32(nodes + nlen, 2);              nlen += 4;
   put32(nodes + nlen, 2);              nlen += 4;
   put32(nodes + nlen, 2);              nlen += 4;
   put32(nodes + nlen, 4);              nlen += 4;
   for (i = 0; i < 4; i++)
   {
      put32(nodes + nlen, (uint32_t)i);             nlen += 4;
      put32(nodes + nlen, (uint32_t)((i + 1) & 3)); nlen += 4;
      put16(nodes + nlen, (unsigned)i);             nlen += 2;
      nodes[nlen++] = 0;
   }
   put32(nodes + nlen, 1);              nlen += 4;
   put16(nodes + nlen, 0);              nlen += 2;
   put16(nodes + nlen, 0);              nlen += 2;
   put16(nodes + nlen, 256);            nlen += 2;
   put16(nodes + nlen, 256);            nlen += 2;
   for (i = 0; i < 2; i++)
   {
      put16(nodes + nlen, 256);         nlen += 2;   /* top */
      put16(nodes + nlen, 0);           nlen += 2;   /* bottom */
      put16(nodes + nlen, 0);           nlen += 2;   /* left */
      put16(nodes + nlen, 256);         nlen += 2;   /* right */
   }
   /* right of the diagonal the last two lines, left of it the first */
   put32(nodes + nlen, 0x80000001UL);   nlen += 4;
   put32(nodes + nlen, 0x80000000UL);   nlen += 4;

   data[0] = hdr;      len[0] = 0;
   data[1] = things;   len[1] = sizeof(things);
   data[2] = lines;    len[2] = sizeof(lines);
   data[3] = sides;    len[3] = sizeof(sides);
   data[4] = verts;    len[4] = sizeof(verts);
   data[5] = hdr;      len[5] = 0;
   data[6] = hdr;      len[6] = 0;
   data[7] = nodes;    len[7] = (size_t)nlen;
   data[8] = sectors;  len[8] = sizeof(sectors);
   data[9] = reject;   len[9] = sizeof(reject);
   data[10] = hdr;     len[10] = 0;   /* the core makes the blockmap */

   f = fopen(path, "wb");
   if (!f)
      return 0;
   for (i = 0; i < 11; i++)
      pos += (uint32_t)len[i];
   memcpy(hdr, "PWAD", 4);
   put32(hdr + 4, 11);
   put32(hdr + 8, pos);
   fwrite(hdr, 1, 12, f);
   for (i = 0; i < 11; i++)
      fwrite(data[i], 1, len[i], f);
   pos = 12;
   for (i = 0; i < 11; i++)
   {
      memset(ent, 0, sizeof(ent));
      put32(ent, pos);
      put32(ent + 4, (uint32_t)len[i]);
      strncpy((char*)ent + 8, names[i], 8);
      fwrite(ent, 1, 16, f);
      pos += (uint32_t)len[i];
   }
   return fclose(f) == 0;
}

#define SYM(h, n) do { \
   *(void**)(&n) = dlsym(h, #n); \
   if (!n) { fprintf(stderr, "missing %s\n", #n); return 2; } \
} while (0)

static int run_session(const char *core, const char *path, int fd)
{
   void *h;
   struct retro_game_info info;
   void (*retro_init)(void);
   void (*retro_deinit)(void);
   void (*retro_run)(void);
   bool (*retro_load_game)(const struct retro_game_info*);
   void (*retro_unload_game)(void);
   void (*retro_set_controller_port_device)(unsigned, unsigned);
   void (*retro_set_environment)(retro_environment_t);
   void (*retro_set_video_refresh)(retro_video_refresh_t);
   void (*retro_set_audio_sample)(retro_audio_sample_t);
   void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*retro_set_input_poll)(retro_input_poll_t);
   void (*retro_set_input_state)(retro_input_state_t);

   h = dlopen(core, RTLD_NOW);
   if (!h) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
   SYM(h, retro_init);
   SYM(h, retro_deinit);
   SYM(h, retro_run);
   SYM(h, retro_load_game);
   SYM(h, retro_unload_game);
   SYM(h, retro_set_controller_port_device);
   SYM(h, retro_set_environment);
   SYM(h, retro_set_video_refresh);
   SYM(h, retro_set_audio_sample);
   SYM(h, retro_set_audio_sample_batch);
   SYM(h, retro_set_input_poll);
   SYM(h, retro_set_input_state);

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
      return 2;
   }
   retro_set_controller_port_device(0, RETRO_DEVICE_KEYBOARD);
   for (frame_no = 0; frame_no < FRAMES; frame_no++)
      retro_run();
   retro_unload_game();
   retro_deinit();
   if (write(fd, out, sizeof(out)) != (ssize_t)sizeof(out))
      return 2;
   return 0;
}

int main(int argc, char **argv)
{
   static const char *const what[3] = { "quiet", "click", "held" };
   uint32_t got[3][2];
   char cwd[PATH_MAX], iwad[PATH_MAX], m3u[PATH_MAX + 32];
   FILE *f;
   int s;

   if (argc < 3)
   {
      fprintf(stderr, "usage: %s <core.so> <doom1 iwad>\n", argv[0]);
      return 2;
   }
   if (!realpath(".", cwd) || !realpath(argv[2], iwad)
         || !write_map("dead_click.wad"))
      return 2;
   snprintf(sysdir, sizeof(sysdir), "%s", cwd);
   f = fopen("dead_click.m3u", "w");
   if (!f)
      return 2;
   fprintf(f, "%s\ndead_click.wad\n", iwad);
   fclose(f);
   snprintf(m3u, sizeof(m3u), "%s/dead_click.m3u", cwd);

   for (s = 0; s < 3; s++)
   {
      int fds[2], status;
      pid_t pid;
      if (pipe(fds))
         return 2;
      pid = fork();
      if (pid < 0)
         return 2;
      if (!pid)
      {
         close(fds[0]);
         mode = s;
         _exit(run_session(argv[1], m3u, fds[1]));
      }
      close(fds[1]);
      if (read(fds[0], got[s], sizeof(got[s])) != (ssize_t)sizeof(got[s]))
      {
         printf("FAIL: the %s session gave no frames\n", what[s]);
         return 1;
      }
      close(fds[0]);
      waitpid(pid, &status, 0);
      if (!WIFEXITED(status) || WEXITSTATUS(status))
      {
         printf("FAIL: the %s session did not end cleanly\n", what[s]);
         return 1;
      }
      printf("%-5s before %08x after %08x\n", what[s],
            (unsigned)got[s][0], (unsigned)got[s][1]);
   }
   if (!got[0][0] || got[0][0] != got[0][1] || got[0][0] != got[1][0])
   {
      printf("FAIL: the sessions differ before the click\n");
      return 1;
   }
   if (got[0][1] == got[1][1])
   {
      printf("FAIL: a click of the left button did not start a dead player again\n");
      return 1;
   }
   if (got[2][0] != got[2][1])
   {
      printf("FAIL: the button held through the death started the player again\n");
      return 1;
   }
   printf("dead_click: a click starts a dead player again, a held button does not\n");
   return 0;
}
