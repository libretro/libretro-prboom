/* Where the main menu puts the game's title, M_DOOM.
 *
 * A PWAD brings a title of one color and a black title page, the menu is
 * opened, and a row through the title tells its first and last column.
 *
 *   plain    260 wide and no left offset: in the middle of the page
 *   offset   292 wide with a left offset of 80, drawn for vanilla's x=94:
 *            from 94 - 80 on
 *   stock    the size of Doom's own, no left offset: in the middle */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <unistd.h>
#include <dlfcn.h>
#include <sys/wait.h>
#include <libretro.h>

#define FRAMES     140
#define LOOK_AT    130
#define TITLE_H    40
#define ROW        20           /* the title is drawn from row 2 on */
#define COLOR      112          /* a green the black page has none of */

static int      frame_no;
static int      edge[2];        /* first and last column of the title */
static enum retro_pixel_format pix_fmt = RETRO_PIXEL_FORMAT_RGB565;
static char     sysdir[PATH_MAX];

static void log_cb(enum retro_log_level l, const char *f, ...) { (void)l; (void)f; }

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const unsigned char *p = (const unsigned char*)data;
   unsigned bpp = pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
   unsigned x, i, lit;
   if (!p || frame_no != LOOK_AT || w != 320 || h != 200)
      return;
   p += ROW * pitch;
   for (x = 0; x < w; x++)
   {
      for (lit = 0, i = 0; i < bpp && i < 3; i++)
         lit += p[x * bpp + i];
      if (!lit)
         continue;
      if (edge[0] < 0)
         edge[0] = (int)x;
      edge[1] = (int)x;
   }
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll(void) { }

static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   (void)i;
   return !p && d == RETRO_DEVICE_KEYBOARD && id == RETROK_ESCAPE
      && frame_no >= 100 && frame_no < 104;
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

/* A picture of one color; returns how long it is */
static size_t make_patch(unsigned char *p, int w, int h, int left, int color)
{
   size_t at = 8 + (size_t)w * 4;
   int x, y, run;
   put16(p, (unsigned)w);
   put16(p + 2, (unsigned)h);
   put16(p + 4, (unsigned)left);
   put16(p + 6, 0);
   for (x = 0; x < w; x++)
   {
      put32(p + 8 + x * 4, (uint32_t)at);
      for (y = 0; y < h; y += run)
      {
         run     = h - y > 100 ? 100 : h - y;
         p[at++] = (unsigned char)y;
         p[at++] = (unsigned char)run;
         memset(p + at, color, (size_t)run + 2);
         at     += (size_t)run + 2;
      }
      p[at++] = 255;
   }
   return at;
}

static int write_wad(const char *path, int w, int left)
{
   static const char *const names[2] = { "M_DOOM", "TITLEPIC" };
   static unsigned char lump[2][100000];
   unsigned char hdr[12], ent[16];
   size_t len[2];
   uint32_t pos = 12;
   int i;
   FILE *f;

   len[0] = make_patch(lump[0], w, TITLE_H, left, COLOR);
   len[1] = make_patch(lump[1], 320, 200, 0, 0);
   f = fopen(path, "wb");
   if (!f)
      return 0;
   memcpy(hdr, "PWAD", 4);
   put32(hdr + 4, 2);
   put32(hdr + 8, (uint32_t)(12 + len[0] + len[1]));
   fwrite(hdr, 1, 12, f);
   for (i = 0; i < 2; i++)
      fwrite(lump[i], 1, len[i], f);
   for (i = 0; i < 2; i++)
   {
      memset(ent, 0, sizeof(ent));
      put32(ent, pos);
      put32(ent + 4, (uint32_t)len[i]);
      memcpy(ent + 8, names[i], strlen(names[i]));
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
   if (write(fd, edge, sizeof(edge)) != (ssize_t)sizeof(edge))
      return 2;
   return 0;
}

int main(int argc, char **argv)
{
   static const struct { const char *name; int w, left, first; } titles[3] = {
      { "plain",  260,  0, 30 },
      { "offset", 292, 80, 14 },
      { "stock",  124,  0, 98 }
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
   f = fopen("menu_title.m3u", "w");
   if (!f)
      return 2;
   fprintf(f, "%s\nmenu_title.wad\n", iwad);
   fclose(f);
   snprintf(m3u, sizeof(m3u), "%s/menu_title.m3u", cwd);

   for (s = 0; s < 3; s++)
   {
      int last = titles[s].first + titles[s].w - 1;
      int fds[2], got[2], status;
      pid_t pid;
      if (!write_wad("menu_title.wad", titles[s].w, titles[s].left) || pipe(fds))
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
         printf("FAIL: %s gave no frame\n", titles[s].name);
         return 1;
      }
      close(fds[0]);
      waitpid(pid, &status, 0);
      if (!WIFEXITED(status) || WEXITSTATUS(status))
      {
         printf("FAIL: %s did not end cleanly\n", titles[s].name);
         return 1;
      }
      printf("%-6s columns %d to %d, should be %d to %d\n", titles[s].name,
            got[0], got[1], titles[s].first, last);
      if (got[0] != titles[s].first || got[1] != last)
         bad = 1;
   }
   if (bad)
   {
      printf("FAIL: the menu's title is not where it belongs\n");
      return 1;
   }
   printf("menu_title: the menu's title is where it belongs\n");
   return 0;
}
