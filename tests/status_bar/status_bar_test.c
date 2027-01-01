/* Where a status bar wider than the page is drawn.
 *
 * A PWAD brings a STBAR that is green where the numbers go and black at the
 * sides of that, a game is begun, and the lowest row of the bar tells the
 * first and last column of the green.  That has to be all of the page.
 *
 *   usual    320 wide
 *   offset   426 wide with a left offset of 53, as id's own wide ones
 *   plain    426 wide and no left offset */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <unistd.h>
#include <dlfcn.h>
#include <sys/wait.h>
#include <libretro.h>

#define FRAMES     410
#define LOOK_AT    400          /* the game is begun by here */
#define PAGE_W     320
#define BAR_H      32
#define ROW        199
#define COLOR      112          /* green */

static int      frame_no;
static int      edge[2];        /* first and last column of the green */
static enum retro_pixel_format pix_fmt = RETRO_PIXEL_FORMAT_RGB565;
static char     sysdir[PATH_MAX];

static void log_cb(enum retro_log_level l, const char *f, ...) { (void)l; (void)f; }

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const unsigned char *p = (const unsigned char*)data;
   unsigned x, r, g, b;
   if (!p || frame_no != LOOK_AT || w != PAGE_W || h != 200)
      return;
   p += ROW * pitch;
   for (x = 0; x < w; x++)
   {
      if (pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888)
      {
         uint32_t v = ((const uint32_t*)p)[x];
         r = (v >> 16) & 255; g = (v >> 8) & 255; b = v & 255;
      }
      else
      {
         unsigned v = ((const uint16_t*)p)[x];
         r = (v >> 11) << 3; g = ((v >> 5) & 63) << 2; b = (v & 31) << 3;
      }
      if (g < r + 64 || g < b + 64)
         continue;
      if (edge[0] < 0)
         edge[0] = (int)x;
      edge[1] = (int)x;
   }
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll(void) { }

static int down(int from)
{
   return frame_no >= from && frame_no < from + 4;
}

static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   (void)i;
   if (p || d != RETRO_DEVICE_KEYBOARD)
      return 0;
   /* the menu, then New Game, the episode and the skill */
   if (id == RETROK_ESCAPE)
      return down(100);
   if (id == RETROK_RETURN)
      return down(140) || down(180) || down(220) || down(260);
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

/* The status bar, green in the middle PAGE_W columns; returns how long it is */
static size_t make_bar(unsigned char *p, int w, int left)
{
   size_t at = 8 + (size_t)w * 4;
   const int side = (w - PAGE_W) / 2;
   int x;
   put16(p, (unsigned)w);
   put16(p + 2, BAR_H);
   put16(p + 4, (unsigned)left);
   put16(p + 6, 0);
   for (x = 0; x < w; x++)
   {
      put32(p + 8 + x * 4, (uint32_t)at);
      p[at++] = 0;
      p[at++] = BAR_H;
      memset(p + at, x < side || x >= side + PAGE_W ? 0 : COLOR, BAR_H + 2);
      at     += BAR_H + 2;
      p[at++] = 255;
   }
   return at;
}

static int write_wad(const char *path, int w, int left)
{
   static unsigned char lump[32000];
   unsigned char hdr[12], ent[16];
   const size_t len = make_bar(lump, w, left);
   FILE *f          = fopen(path, "wb");

   if (!f)
      return 0;
   memcpy(hdr, "PWAD", 4);
   put32(hdr + 4, 1);
   put32(hdr + 8, (uint32_t)(12 + len));
   memset(ent, 0, sizeof(ent));
   put32(ent, 12);
   put32(ent + 4, (uint32_t)len);
   memcpy(ent + 8, "STBAR", 5);
   fwrite(hdr, 1, 12, f);
   fwrite(lump, 1, len, f);
   fwrite(ent, 1, 16, f);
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
   if (write(fd, edge, sizeof(edge)) != (ssize_t)sizeof(edge))
      return 2;
   return 0;
}

int main(int argc, char **argv)
{
   static const struct { const char *name; int w, left; } bars[3] = {
      { "usual",  320,  0 },
      { "offset", 426, 53 },
      { "plain",  426,  0 }
   };
   char cwd[PATH_MAX], iwad[PATH_MAX], m3u[PATH_MAX + 32];
   int s, bad = 0;
   FILE *f;

   if (argc < 3)
   {
      fprintf(stderr, "usage: %s <core.so> <doom iwad>\n", argv[0]);
      return 2;
   }
   if (!realpath(".", cwd) || !realpath(argv[2], iwad))
      return 2;
   snprintf(sysdir, sizeof(sysdir), "%s", cwd);
   f = fopen("status_bar.m3u", "w");
   if (!f)
      return 2;
   fprintf(f, "%s\nstatus_bar.wad\n", iwad);
   fclose(f);
   snprintf(m3u, sizeof(m3u), "%s/status_bar.m3u", cwd);

   for (s = 0; s < 3; s++)
   {
      int fds[2], got[2], status;
      pid_t pid;
      if (!write_wad("status_bar.wad", bars[s].w, bars[s].left) || pipe(fds))
         return 2;
      pid = fork();
      if (pid < 0)
         return 2;
      if (!pid)
      {
         close(fds[0]);
         edge[0] = edge[1] = -1;
         _exit(run_session(argv[1], m3u, fds[1]));
      }
      close(fds[1]);
      if (read(fds[0], got, sizeof(got)) != (ssize_t)sizeof(got))
      {
         printf("FAIL: %s gave no frame\n", bars[s].name);
         return 1;
      }
      close(fds[0]);
      waitpid(pid, &status, 0);
      if (!WIFEXITED(status) || WEXITSTATUS(status))
      {
         printf("FAIL: %s did not end cleanly\n", bars[s].name);
         return 1;
      }
      printf("%-6s columns %d to %d, should be 0 to %d\n", bars[s].name,
            got[0], got[1], PAGE_W - 1);
      if (got[0] != 0 || got[1] != PAGE_W - 1)
         bad = 1;
   }
   if (bad)
   {
      printf("FAIL: a status bar is not where its numbers are\n");
      return 1;
   }
   printf("status_bar: each is where its numbers are\n");
   return 0;
}
