/*
 * hw_host: a headless libretro frontend for the hardware renderers.
 *
 * It gives the core the context it asks for - OpenGL of any flavour
 * through EGL on Mesa's software rasterizer, Vulkan on lavapipe - runs a
 * number of frames, writes chosen ones as PPM and prints a hash of each,
 * and reads what the core reports at unload.  With the Renderer option
 * left at software it shows the software frames the same way, which is
 * what a hardware frame is compared with.
 *
 *   hw_host <core> <content> [frames=N] [dump=a,b,c] [out=prefix]
 *           [misses=N] [upscale=WxH] [press=id@frame[+held],...]
 *           [against=prefix] [bar=N] [far=N] [holes=N] [driver=vulkan]
 *           [rows=N] [drawn=N] [kept=N] [held=N] [made=N] [without=function]
 *           [busy=first-last] [again=1] [load=file@frame] [save=file@frame]
 *           [driver=deko3d] [lose=frame]     hw_host_dk, deko3d alone:
 *                               the context goes there and comes again
 *           [driver=metal] [lose=frame]      hw_host_mtl, Metal alone
 *           [option=value ...]
 *
 * busy= has the GPU stay behind for those frames: a fence looked at is
 * not signalled.  Exits 3 when the core lets go of one, which is to
 * write what the GPU still reads, and when it looks without a flush.
 *
 * Exits 3 when the core reports more textures made on the draw path, or
 * more stream spills, than misses= allows.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
/* a Mac has no EGL: Metal is what there is */
#if (defined(HOST_D3D) || defined(__APPLE__)) && !defined(HOST_NO_GL)
#define HOST_NO_GL
#endif
#ifdef HOST_D3D
#include <windows.h>
#define dlopen(path, how) ((void *)LoadLibraryA(path))
#define dlsym(so, name)   ((void *)(uintptr_t)GetProcAddress((HMODULE)(so), name))
#define dlerror()         "hw_host: the core did not load"
#else
#include <dlfcn.h>

#ifndef HOST_NO_GL
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#endif
#endif

#include "libretro.h"
#include "../random_play/random_pad.h"
#ifdef HOST_VULKAN
#include "hw_host_vk.h"
#endif
#ifdef HOST_DEKO3D
#include "hw_host_dk.h"
#endif
#ifdef HOST_D3D
#include "hw_host_d3d.h"
#endif
#ifdef HOST_METAL
#include "hw_host_mtl.h"
#endif

#define MAX_VARS 64

static struct
{
   void (*init)(void);
   void (*deinit)(void);
   void (*set_environment)(retro_environment_t);
   void (*set_video_refresh)(retro_video_refresh_t);
   void (*set_audio_sample)(retro_audio_sample_t);
   void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*set_input_poll)(retro_input_poll_t);
   void (*set_input_state)(retro_input_state_t);
   void (*get_system_av_info)(struct retro_system_av_info *);
   bool (*load_game)(const struct retro_game_info *);
   void (*unload_game)(void);
   void (*run)(void);
   size_t (*serialize_size)(void);
   bool (*serialize)(void *, size_t);
   bool (*unserialize)(const void *, size_t);
   void (*set_controller_port_device)(unsigned, unsigned);
} core;

static const char *var_key[MAX_VARS], *var_val[MAX_VARS];
static int num_vars;
static struct retro_hw_render_callback hw;
static int have_hw;
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static unsigned frame_no, frames = 600;
static int driver_vulkan;
#ifdef HOST_DEKO3D
static int driver_deko3d;
static unsigned lose_at = ~0u;
#endif
#ifdef HOST_METAL
static int driver_metal;
static unsigned lose_at = ~0u;
#endif
/* hdr=1: the frontend takes HDR10, paper white at 200 nits and the peak at
 * 1000 (hdr=<colour boost + 1>).  Frames come back as 8-bit pictures with
 * the peak at 255, near enough what the display shows, to be measured as
 * any other */
static int want_hdr;
static unsigned char hdr_to8[1024];
static void hdr_tables(void)
{
   int i;
   for (i = 0; i < 1024; i++)
   {
      double p = pow(i / 1023.0, 1.0 / 78.84375), n = p - 0.8359375;
      double nits = 10000.0 * pow((n > 0.0 ? n : 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125);
      double v = 255.0 * pow(nits / 1000.0, 1.0 / 2.4) + 0.5;
      hdr_to8[i] = (unsigned char)(v > 255.0 ? 255.0 : v);
   }
}
/* red in the low bits: A2B10G10R10 as Vulkan names it, R10G10B10A2 to
 * Direct3D, GL_UNSIGNED_INT_2_10_10_10_REV */
void host_hdr_row(unsigned char *rgb, const void *row, unsigned w)
{
   unsigned x;
   for (x = 0; x < w; x++)
   {
      uint32_t p;
      memcpy(&p, (const char *)row + x * 4u, 4);
      rgb[x * 3]     = hdr_to8[p & 1023];
      rgb[x * 3 + 1] = hdr_to8[(p >> 10) & 1023];
      rgb[x * 3 + 2] = hdr_to8[(p >> 20) & 1023];
   }
}
static unsigned dumps[128], num_dumps;
static const char *out_prefix = "frame";
static unsigned reported_misses, reported_spills;
/* rows=N: the most rows of the 2D layer the core may send per frame, on
 * average, before the run fails */
static unsigned rows_sent, rows_frames, rows_allowed = ~0u;
/* drawn=N: the most rows of the 2D layer the core may have the GPU draw
 * per frame, on average: a view with nothing over it is not blended over */
static unsigned rows_drawn = ~0u, drawn_allowed = ~0u;
/* kept=N: the fewest subsectors the core must draw from the renderer's
 * store per frame, on average */
static unsigned kept_drawn, kept_wanted;
/* held=N: of a hundred frames that are not plain play, the fewest the core
 * must find to be the last one's 2D layer again */
static unsigned lists, lists_held, held_wanted;
/* made=N: the most times the core may make a level for the renderer: a
 * state that is loaded finds the one it is of as it is */
static unsigned levels_made, made_allowed = ~0u;
static int saw_report;
/* texels=<KiB>: what the textures may take, ~0 for no report */
static unsigned long texels = ~0ul, texels_allowed;
/* a level whose floor mesh did not close: fails a run given misses= */
static int saw_open_mesh;
static unsigned up_w, up_h;

#ifndef HOST_NO_GL
/* GL */
static EGLDisplay dpy;
static EGLContext ctx;
static GLuint fbo, fbo_tex, fbo_depth;
static unsigned fbo_w, fbo_h;
static void (*pglGenFramebuffers)(GLsizei, GLuint *);
static void (*pglBindFramebuffer)(GLenum, GLuint);
static void (*pglFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
static void (*pglGenRenderbuffers)(GLsizei, GLuint *);
static void (*pglBindRenderbuffer)(GLenum, GLuint);
static void (*pglRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
static void (*pglFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
static GLenum (*pglCheckFramebufferStatus)(GLenum);
static void (*pglGenTextures)(GLsizei, GLuint *);
static void (*pglBindTexture)(GLenum, GLuint);
static void (*pglTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
static void (*pglTexParameteri)(GLenum, GLenum, GLint);
static void (*pglReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
static void (*pglPixelStorei)(GLenum, GLint);
static GLenum (*pglGetError)(void);
static void (*pglFinish)(void);     /* set where there is a GL context */
static unsigned gl_errors;
#endif

static void core_log(enum retro_log_level level, const char *fmt, ...)
{
   char buf[1024];
   va_list ap;
   const char *p;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);
   if ((p = strstr(buf, "textures made on the draw path ")) != NULL)
   {
      saw_report = 1;
      sscanf(p, "textures made on the draw path %u, stream spills %u",
            &reported_misses, &reported_spills);
   }
   if ((p = strstr(buf, "store: ")) != NULL)
      sscanf(p, "store: %u subsectors drawn", &kept_drawn);
   if ((p = strstr(buf, "2D lists: ")) != NULL)
      sscanf(p, "2D lists: %u frames, %u of", &lists, &lists_held);
   if ((p = strstr(buf, "levels: ")) != NULL)
      sscanf(p, "levels: %u made", &levels_made);
   if ((p = strstr(buf, "texels: ")) != NULL)
      sscanf(p, "texels: %lu KiB", &texels);
   if (strstr(buf, "floor mesh: "))
      saw_open_mesh = 1;
   if ((p = strstr(buf, "2D layer: ")) != NULL)
      sscanf(p, "2D layer: %u rows sent in %u frames, %u rows drawn",
            &rows_sent, &rows_frames, &rows_drawn);
   if (level >= RETRO_LOG_WARN || strstr(buf, "prboom:") || getenv("HOST_VERBOSE"))
      fputs(buf, stderr);
}

#ifndef HOST_NO_GL
static uintptr_t get_fbo(void) { return fbo; }
/* without=<function>: one the context is to be without */
static const char *without;
/* busy=<first>-<last>: the frames in which no fence has signalled */
static unsigned busy_first = ~0u, busy_last, busy_seen, busy_lost, busy_unflushed;
static GLsync busy_sync[16];
static PFNGLCLIENTWAITSYNCPROC real_wait_sync;
static PFNGLDELETESYNCPROC real_delete_sync;

static GLenum APIENTRY host_wait_sync(GLsync sync, GLbitfield flags, GLuint64 timeout)
{
   unsigned i;
   if (!(flags & GL_SYNC_FLUSH_COMMANDS_BIT))
      busy_unflushed++;
   for (i = 0; i < 16 && busy_sync[i] != sync; i++);
   if (frame_no < busy_first || frame_no > busy_last)
   {
      if (i < 16)
         busy_sync[i] = NULL;
      return real_wait_sync(sync, flags, timeout);
   }
   busy_seen++;
   if (i == 16)
      for (i = 0; i < 15 && busy_sync[i]; i++);
   busy_sync[i] = sync;
   return GL_TIMEOUT_EXPIRED;
}

static void APIENTRY host_delete_sync(GLsync sync)
{
   unsigned i;
   for (i = 0; sync && i < 16; i++)
      if (busy_sync[i] == sync)
      {
         busy_sync[i] = NULL;
         busy_lost++;
      }
   real_delete_sync(sync);
}

static retro_proc_address_t get_proc(const char *sym)
{
   if (without && !strcmp(sym, without))
      return NULL;
   if (busy_first != ~0u && !strcmp(sym, "glClientWaitSync"))
   {
      real_wait_sync = (PFNGLCLIENTWAITSYNCPROC)eglGetProcAddress(sym);
      return (retro_proc_address_t)host_wait_sync;
   }
   if (busy_first != ~0u && !strcmp(sym, "glDeleteSync"))
   {
      real_delete_sync = (PFNGLDELETESYNCPROC)eglGetProcAddress(sym);
      return (retro_proc_address_t)host_delete_sync;
   }
   return (retro_proc_address_t)eglGetProcAddress(sym);
}
#endif

/* random=<seed>: from frame 260 on the pad is pressed at random, and a state
 * is saved and loaded now and then, as random_play_test does; with
 * RANDOM_PLAY_MEDDLE set it goes through the menus and the options as well */
#define RANDOM_AT 260
static int random_play, random_inventory, random_meddle, random_told, random_quit, random_stick[4];
static unsigned random_held;

static bool environment(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback *)data)->log = core_log;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         pixfmt = *(const enum retro_pixel_format *)data;
         return pixfmt == RETRO_PIXEL_FORMAT_RGB565 || pixfmt == RETRO_PIXEL_FORMAT_XRGB8888
            || (want_hdr && pixfmt == RETRO_PIXEL_FORMAT_HDR10_2101010);
      case RETRO_ENVIRONMENT_GET_HDR_METADATA:
      {
         struct retro_hdr_metadata *m = (struct retro_hdr_metadata *)data;
         if (!want_hdr || m->version != 1 || m->size < sizeof(*m))
            return false;
         m->output_mode      = 1;
         m->source_formats   = RETRO_HDR_SOURCE_FORMAT_HDR10_2101010;
         m->paper_white_nits = 200.0f;
         m->max_nits         = 1000.0f;
         m->expand_gamut     = (unsigned)(want_hdr - 1);
         m->passthrough      = true;
         return true;
      }
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = ".";
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         struct retro_variable *v = (struct retro_variable *)data;
         int i;
         for (i = 0; i < num_vars; i++)
            if (!strncmp(var_key[i], v->key, strlen(v->key)) && var_key[i][strlen(v->key)] == '=')
            {
               v->value = var_val[i];
               return true;
            }
         v->value = random_meddle ? random_option(v->key) : NULL;
         return v->value != NULL;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = random_told != 0;
         random_told = 0;
         return true;
      case RETRO_ENVIRONMENT_SHUTDOWN:
         random_quit = 1;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      {
         struct retro_hw_render_callback *cb = (struct retro_hw_render_callback *)data;
#ifdef HOST_METAL
         if (cb->context_type == RETRO_HW_CONTEXT_METAL)
         {
            hw = *cb;
            have_hw = 1;
            return true;
         }
         if (driver_metal)
            return false;
#endif
#ifdef HOST_DEKO3D
         if (cb->context_type == RETRO_HW_CONTEXT_DEKO3D)
         {
            hw = *cb;
            have_hw = 1;
            return true;
         }
         if (driver_deko3d)
            return false;
#endif
#ifdef HOST_VULKAN
         if (cb->context_type == RETRO_HW_CONTEXT_VULKAN)
         {
            hw = *cb;
            have_hw = 1;
            return true;
         }
#endif
#ifdef HOST_D3D
         if (cb->context_type != RETRO_HW_CONTEXT_D3D9 && cb->context_type != RETRO_HW_CONTEXT_D3D11
               && cb->context_type != RETRO_HW_CONTEXT_D3D12)
            return false;
         hw = *cb;
         have_hw = 1;
         return true;
#elif defined(HOST_NO_GL)
         return false;
#else
         if (driver_vulkan)
            return false;
         if (cb->context_type != RETRO_HW_CONTEXT_OPENGL
               && cb->context_type != RETRO_HW_CONTEXT_OPENGL_CORE
               && cb->context_type != RETRO_HW_CONTEXT_OPENGLES2
               && cb->context_type != RETRO_HW_CONTEXT_OPENGLES3
               && cb->context_type != RETRO_HW_CONTEXT_OPENGLES_VERSION)
            return false;
         cb->get_current_framebuffer = get_fbo;
         cb->get_proc_address        = get_proc;
         hw = *cb;
         have_hw = 1;
         return true;
#endif
      }
#ifdef HOST_D3D
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
         ((struct retro_hw_render_context_negotiation_interface *)data)->interface_version = 1;
         return true;
      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
         host_d3d_negotiate(data);
         return true;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!have_hw)
            return false;
         *(const struct retro_hw_render_interface **)data = host_d3d_interface();
         return *(void **)data != NULL;
#endif
      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         /* driver=vulkan: RetroArch on its Vulkan driver with driver
          * switching off, which names the driver and returns false */
         *(unsigned *)data = driver_vulkan ? RETRO_HW_CONTEXT_VULKAN : RETRO_HW_CONTEXT_OPENGL_CORE;
#ifdef HOST_METAL
         if (driver_metal)
         {
            *(unsigned *)data = RETRO_HW_CONTEXT_METAL;
            return false;
         }
#endif
#ifdef HOST_DEKO3D
         if (driver_deko3d)
         {
            *(unsigned *)data = RETRO_HW_CONTEXT_DEKO3D;
            return false;
         }
#endif
         return !driver_vulkan;
#ifdef HOST_METAL
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!have_hw || hw.context_type != RETRO_HW_CONTEXT_METAL)
            return false;
         *(const struct retro_hw_render_interface **)data = host_mtl_interface();
         return *(void **)data != NULL;
#endif
#ifdef HOST_DEKO3D
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (!have_hw || hw.context_type != RETRO_HW_CONTEXT_DEKO3D)
            return false;
         *(const struct retro_hw_render_interface **)data = host_dk_interface();
         return *(void **)data != NULL;
#endif
#ifdef HOST_VULKAN
      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
         if (have_hw && hw.context_type == RETRO_HW_CONTEXT_VULKAN)
         {
            *(const struct retro_hw_render_interface **)data = host_vk_interface();
            return *(void **)data != NULL;
         }
         return false;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
      {
         const struct retro_core_option_display *d = (const struct retro_core_option_display *)data;
         if (d && d->key)
            printf("option %s %s\n", d->key, d->visible ? "shown" : "hidden");
         return true;
      }
      case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
         if (up_w && have_hw && hw.context_type == RETRO_HW_CONTEXT_VULKAN)
         {
            *(const struct retro_hw_render_upscaler_interface **)data = host_vk_upscaler(up_w, up_h);
            return *(void **)data != NULL;
         }
         return false;
#endif
      default:
         break;
   }
   return false;
}

/* against=<prefix>: each dumped frame is held up against the one another
 * run dumped under that prefix (the software renderer's, as a rule).
 *   bar   pixels of the status bar that differ by more than a blend's
 *         rounding (a flash is a tint the renderer mixes in, where
 *         software has it in the palette): it is the same software
 *         drawing in every renderer, so a difference is the game itself
 *         having gone another way
 *   far   per mille of the view that is nowhere near the other frame:
 *         missing geometry, or a view from somewhere else
 *   holes pixels far brighter than all eight around them and than the
 *         other frame there: the background showing through a crack
 *         between polygons
 *   solid 4 by 4 blocks of the view that differ all over: a piece of
 *         something missing, or drawn another way, and not the texel to
 *         one side that edges and far walls are full of
 *   shade blocks of the view, 8 by 8, a good deal lighter or darker
 *         than the other frame has them, whatever their texels
 * bar=, far=, holes=, solid= and shade= are the most each may be before
 * the run fails.  line= is the longest run of one colour a row of the view
 * may have where the rows over and under it have none a quarter as long: a
 * row nothing drew.  It takes no other frame. */
static const char *against;
static unsigned max_bar = ~0u, max_far = ~0u, max_holes = ~0u, max_solid = ~0u, max_shade = ~0u, max_line = ~0u;
static int measure_failed;

/* the longest run of one colour in a row */
static unsigned one_colour(const unsigned char *row, unsigned w)
{
   unsigned x, run = 1, most = 1;
   for (x = 1; x < w; x++)
   {
      run = memcmp(row + x * 3, row + x * 3 - 3, 3) ? 1 : run + 1;
      if (run > most)
         most = run;
   }
   return most;
}

static void measure_lines(const unsigned char *rgb, unsigned w, unsigned h)
{
   unsigned y, most = 0;
   for (y = 1; y + 1 < h; y++)
   {
      unsigned at = one_colour(rgb + (size_t)y * w * 3, w);
      if (at > most && one_colour(rgb + (size_t)(y - 1) * w * 3, w) * 4 < at
            && one_colour(rgb + (size_t)(y + 1) * w * 3, w) * 4 < at)
         most = at;
   }
   printf("line %u: %u\n", frame_no, most);
   if (most > max_line)
      measure_failed = 1;
}

static void measure(const unsigned char *rgb, unsigned w, unsigned h)
{
   unsigned view_h = h * 160 / 200, bar_y = h - h * 30 / 200;
   unsigned x, y, rw = 0, rh = 0, bar = 0, astray = 0, holes = 0, solid = 0, shade = 0;
   unsigned char *ref = NULL;
   char name[512];
   FILE *f;

   if (max_line != ~0u)
      measure_lines(rgb, w, view_h);
   if (!against)
      return;
   sprintf(name, "%.480s_%04u.ppm", against, frame_no);
   f = fopen(name, "rb");
   if (f && fscanf(f, "P6 %u %u 255", &rw, &rh) == 2 && rw == w && rh == h && fgetc(f) != EOF)
   {
      ref = (unsigned char *)malloc((size_t)w * h * 3);
      if (fread(ref, 3, (size_t)w * h, f) != (size_t)w * h)
      {
         free(ref);
         ref = NULL;
      }
   }
   if (f)
      fclose(f);
   if (!ref)
   {
      printf("against %u: no frame of that size at %s\n", frame_no, name);
      measure_failed = 1;
      return;
   }
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         const unsigned char *p = rgb + ((size_t)y * w + x) * 3;
         const unsigned char *q = ref + ((size_t)y * w + x) * 3;
         int c = p[0] + p[1] + p[2];
         int d = abs(p[0] - q[0]) + abs(p[1] - q[1]) + abs(p[2] - q[2]);
         if (y >= bar_y && d > 6)
            bar++;
         if (y < view_h && d > 240)
            astray++;
         if (y > 0 && y + 1 < view_h && x > 0 && x + 1 < w
               && c - (q[0] + q[1] + q[2]) > 150)
         {
            int m = 0, dx, dy;
            for (dy = -1; dy <= 1; dy++)
               for (dx = -1; dx <= 1; dx++)
                  if (dx || dy)
                  {
                     const unsigned char *n = p + (dy * (int)w + dx) * 3;
                     int v = n[0] + n[1] + n[2];
                     if (v > m)
                        m = v;
                  }
            if (c - m > 150)
               holes++;
         }
      }
   astray = (unsigned)((uint64_t)astray * 1000u / ((uint64_t)w * view_h));
   for (y = 0; y + 4 <= view_h; y += 4)
      for (x = 0; x + 4 <= w; x += 4)
      {
         unsigned n = 0, i;
         for (i = 0; i < 16; i++)
         {
            size_t at = ((size_t)(y + i / 4) * w + x + i % 4) * 3;
            n += abs(rgb[at] - ref[at]) + abs(rgb[at + 1] - ref[at + 1])
               + abs(rgb[at + 2] - ref[at + 2]) > 60;
         }
         solid += n == 16;
      }
   for (y = 0; y + 8 <= view_h; y += 8)
      for (x = 0; x + 8 <= w; x += 8)
      {
         int sum = 0;
         unsigned i;
         for (i = 0; i < 64 * 3; i++)
         {
            size_t at = ((size_t)(y + i / 24) * w + x) * 3 + i % 24;
            sum += rgb[at] - ref[at];
         }
         shade += abs(sum) > 12 * 64 * 3;
      }
   printf("against %u bar %u far %u holes %u solid %u shade %u\n",
         frame_no, bar, astray, holes, solid, shade);
   free(ref);
   if (bar > max_bar || astray > max_far || holes > max_holes || solid > max_solid || shade > max_shade)
      measure_failed = 1;
}

/* again=1: every frame is run, taken back with a save state and run
 * again, as a frontend's run-ahead does; the second is the one looked at */
static int again, rehearsal, state_failed;
static char *load_path, *save_path;
static unsigned load_at, save_at;

static uint32_t fnv(const unsigned char *p, size_t n, uint32_t h)
{
   while (n--)
   {
      h ^= *p++;
      h *= 16777619u;
   }
   return h;
}

static int want_dump(void)
{
   unsigned i;
   if (rehearsal)
      return 0;
   for (i = 0; i < num_dumps; i++)
      if (dumps[i] == frame_no)
         return 1;
   return 0;
}

static void write_ppm(const unsigned char *rgb, unsigned w, unsigned h)
{
   char name[512];
   FILE *f;
   snprintf(name, sizeof(name), "%s_%04u.ppm", out_prefix, frame_no);
   f = fopen(name, "wb");
   if (!f)
      return;
   fprintf(f, "P6\n%u %u\n255\n", w, h);
   fwrite(rgb, 3, (size_t)w * h, f);
   fclose(f);
}

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
   unsigned char *rgb;
   unsigned x, y;
   uint32_t hash;

#ifdef HOST_METAL
   if (have_hw && hw.context_type == RETRO_HW_CONTEXT_METAL && (!data || !want_dump()))
   {
      host_mtl_show(NULL, w, h);     /* no picture is the last one, shown again */
      return;
   }
#endif
#ifdef HOST_DEKO3D
   if (have_hw && hw.context_type == RETRO_HW_CONTEXT_DEKO3D && (!data || !want_dump()))
   {
      host_dk_show(NULL, w, h);      /* no picture is the last one, shown again */
      return;
   }
#endif
#ifndef HOST_NO_GL
   if (data == RETRO_HW_FRAME_BUFFER_VALID && pglFinish && !want_dump())
   {
      /* a frame nobody looks at is waited for and not read: the core drops a
       * frame when the GPU is behind, and here it is behind only when told */
      pglFinish();
      while (pglGetError() != GL_NO_ERROR)
         gl_errors++;
      return;
   }
#endif
   if (!data || !w || !h)
      return;
   rgb = (unsigned char *)malloc((size_t)w * h * 3);
   if (data == RETRO_HW_FRAME_BUFFER_VALID)
   {
#ifdef HOST_D3D
      if (!host_d3d_read(want_dump() ? rgb : NULL, w, h) || !want_dump())
      {
         free(rgb);
         return;
      }
#else
#ifdef HOST_DEKO3D
      if (hw.context_type == RETRO_HW_CONTEXT_DEKO3D)
      {
         if (!host_dk_show(rgb, w, h))
         {
            free(rgb);
            return;
         }
      }
      else
#endif
#ifdef HOST_VULKAN
      if (hw.context_type == RETRO_HW_CONTEXT_VULKAN)
      {
         if (!host_vk_read(rgb, w, h))
         {
            free(rgb);
            return;
         }
      }
      else
#endif
#ifdef HOST_METAL
      if (hw.context_type == RETRO_HW_CONTEXT_METAL)
      {
         if (!host_mtl_show(rgb, w, h))
         {
            free(rgb);
            return;
         }
      }
      else
#endif
#ifdef HOST_NO_GL
      {
         free(rgb);
         return;
      }
#else
      {
         unsigned char *tmp = (unsigned char *)malloc((size_t)w * h * 4);
         pglBindFramebuffer(GL_FRAMEBUFFER, fbo);
         pglPixelStorei(GL_PACK_ALIGNMENT, 1);
         pglReadPixels(0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, pixfmt == RETRO_PIXEL_FORMAT_HDR10_2101010
               ? 0x8368 /* GL_UNSIGNED_INT_2_10_10_10_REV */ : GL_UNSIGNED_BYTE, tmp);
         for (y = 0; y < h && pixfmt == RETRO_PIXEL_FORMAT_HDR10_2101010; y++)
            host_hdr_row(rgb + (size_t)y * w * 3, tmp + (size_t)(hw.bottom_left_origin ? h - 1 - y : y) * w * 4, w);
         for (y = 0; y < h && pixfmt != RETRO_PIXEL_FORMAT_HDR10_2101010; y++)
            for (x = 0; x < w; x++)
               memcpy(rgb + ((size_t)y * w + x) * 3,
                     tmp + ((size_t)(hw.bottom_left_origin ? h - 1 - y : y) * w + x) * 4, 3);
         free(tmp);
         while (pglGetError() != GL_NO_ERROR)
            gl_errors++;
      }
#endif
#endif
   }
   else
   {
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
         {
            unsigned char *d = rgb + ((size_t)y * w + x) * 3;
            if (pixfmt == RETRO_PIXEL_FORMAT_XRGB8888)
            {
               uint32_t p = ((const uint32_t *)((const char *)data + y * pitch))[x];
               d[0] = (unsigned char)(p >> 16); d[1] = (unsigned char)(p >> 8); d[2] = (unsigned char)p;
            }
            else if (pixfmt == RETRO_PIXEL_FORMAT_HDR10_2101010)
            {
               uint32_t p = ((const uint32_t *)((const char *)data + y * pitch))[x];
               d[0] = hdr_to8[(p >> 20) & 1023]; d[1] = hdr_to8[(p >> 10) & 1023]; d[2] = hdr_to8[p & 1023];
            }
            else
            {
               unsigned p = ((const uint16_t *)((const char *)data + y * pitch))[x];
               d[0] = (unsigned char)(((p >> 11) & 31) * 255 / 31);
               d[1] = (unsigned char)(((p >> 5) & 63) * 255 / 63);
               d[2] = (unsigned char)((p & 31) * 255 / 31);
            }
         }
   }
   hash = fnv(rgb, (size_t)w * h * 3, 2166136261u);
   if (want_dump())
   {
      write_ppm(rgb, w, h);
      printf("frame %u %ux%u %08x\n", frame_no, w, h, hash);
      measure(rgb, w, h);
   }
   free(rgb);
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t n) { (void)d; return n; }
static void input_poll(void) { }
/* press=<joypad id>@<frame>[+<frames held>]: held for four frames unless told */
static unsigned press_id[64], press_at[64], press_len[64], num_press;
static int16_t input_state(unsigned port, unsigned dev, unsigned idx, unsigned id)
{
   unsigned i;
   if (port != 0)
      return 0;
   if (random_play && frame_no >= RANDOM_AT)
   {
      if (dev == RETRO_DEVICE_ANALOG && idx < 2 && id < 2)
         return (int16_t)random_stick[idx * 2 + id];
      return dev == RETRO_DEVICE_JOYPAD && id < 16 ? (int16_t)((random_held >> id) & 1) : 0;
   }
   if (dev != RETRO_DEVICE_JOYPAD)
      return 0;
   for (i = 0; i < num_press; i++)
      if (press_id[i] == id && frame_no >= press_at[i] && frame_no < press_at[i] + press_len[i])
         return 1;
   return 0;
}

#ifndef HOST_NO_GL
static int gl_start(unsigned w, unsigned h)
{
   EGLint cfg_attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
   EGLint ctx_attr[16];
   EGLConfig cfg;
   EGLint n = 0;
   int i = 0, es = 0;

   dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL))
   {
      fprintf(stderr, "hw_host: no EGL display\n");
      return 0;
   }
   switch (hw.context_type)
   {
      case RETRO_HW_CONTEXT_OPENGLES2:
         es = 1; ctx_attr[i++] = EGL_CONTEXT_MAJOR_VERSION; ctx_attr[i++] = 2;
         cfg_attr[3] = EGL_OPENGL_ES2_BIT;
         break;
      case RETRO_HW_CONTEXT_OPENGLES3:
         es = 1; ctx_attr[i++] = EGL_CONTEXT_MAJOR_VERSION; ctx_attr[i++] = 3;
         cfg_attr[3] = EGL_OPENGL_ES3_BIT;
         break;
      case RETRO_HW_CONTEXT_OPENGLES_VERSION:
         es = 1;
         ctx_attr[i++] = EGL_CONTEXT_MAJOR_VERSION; ctx_attr[i++] = (EGLint)hw.version_major;
         ctx_attr[i++] = EGL_CONTEXT_MINOR_VERSION; ctx_attr[i++] = (EGLint)hw.version_minor;
         cfg_attr[3] = EGL_OPENGL_ES3_BIT;
         break;
      case RETRO_HW_CONTEXT_OPENGL_CORE:
         ctx_attr[i++] = EGL_CONTEXT_MAJOR_VERSION; ctx_attr[i++] = (EGLint)hw.version_major;
         ctx_attr[i++] = EGL_CONTEXT_MINOR_VERSION; ctx_attr[i++] = (EGLint)hw.version_minor;
         ctx_attr[i++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
         ctx_attr[i++] = EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT;
         break;
      default:
         ctx_attr[i++] = EGL_CONTEXT_OPENGL_PROFILE_MASK;
         ctx_attr[i++] = EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT;
         break;
   }
   ctx_attr[i] = EGL_NONE;
   eglBindAPI(es ? EGL_OPENGL_ES_API : EGL_OPENGL_API);
   if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1)
   {
      fprintf(stderr, "hw_host: no EGL config\n");
      return 0;
   }
   ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
   if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
   {
      fprintf(stderr, "hw_host: no context of the kind asked for (0x%x)\n", (unsigned)eglGetError());
      return 0;
   }
#define P(name) *(void **)&p##name = (void *)eglGetProcAddress(#name)
   P(glGenFramebuffers); P(glBindFramebuffer); P(glFramebufferTexture2D);
   P(glGenRenderbuffers); P(glBindRenderbuffer); P(glRenderbufferStorage);
   P(glFramebufferRenderbuffer); P(glCheckFramebufferStatus);
   P(glGenTextures); P(glBindTexture); P(glTexImage2D); P(glTexParameteri);
   P(glReadPixels); P(glPixelStorei); P(glGetError); P(glFinish);
#undef P
   fbo_w = w;
   fbo_h = h;
   pglGenTextures(1, &fbo_tex);
   pglBindTexture(GL_TEXTURE_2D, fbo_tex);
   pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   pglTexImage2D(GL_TEXTURE_2D, 0, pixfmt == RETRO_PIXEL_FORMAT_HDR10_2101010 ? 0x8059 /* GL_RGB10_A2 */ : GL_RGBA,
         (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   pglBindTexture(GL_TEXTURE_2D, 0);
   pglGenFramebuffers(1, &fbo);
   pglBindFramebuffer(GL_FRAMEBUFFER, fbo);
   pglFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbo_tex, 0);
   pglGenRenderbuffers(1, &fbo_depth);
   pglBindRenderbuffer(GL_RENDERBUFFER, fbo_depth);
   pglRenderbufferStorage(GL_RENDERBUFFER, es ? GL_DEPTH_COMPONENT16 : GL_DEPTH_COMPONENT24, (GLsizei)w, (GLsizei)h);
   pglFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, fbo_depth);
   if (pglCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
   {
      fprintf(stderr, "hw_host: framebuffer incomplete\n");
      return 0;
   }
   while (pglGetError() != GL_NO_ERROR)
      ;
   return 1;
}
#endif

static int is_map_part(const char *n)
{
   static const char *const parts[] = { "THINGS", "LINEDEFS", "SIDEDEFS", "VERTEXES", "SEGS",
      "SSECTORS", "NODES", "SECTORS", "REJECT", "BLOCKMAP" };
   size_t i;
   for (i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
      if (!strncmp(n, parts[i], 8))
         return 1;
   return (n[0] == 'E' && n[2] == 'M' && !n[4]) || !strncmp(n, "MAP", 3);
}

static void put16(unsigned char *at, int v)
{
   at[0] = (unsigned char)v;
   at[1] = (unsigned char)(v >> 8);
}

/* gives each sector of a map, by a two-sided line with nothing in its
 * middle, itself for its deep water (242), with the colormap MYMAP: seen
 * through that and otherwise as it was.  dir is the map's LINEDEFS in the directory. */
static void map_through(unsigned char *wad, const unsigned char *dir)
{
   uint32_t lp, ln, sp, sn, cp, cn, i, k;
   memcpy(&lp, dir, 4);           memcpy(&ln, dir + 4, 4);
   memcpy(&sp, dir + 16, 4);      memcpy(&sn, dir + 20, 4);
   memcpy(&cp, dir + 16 * 6, 4);  memcpy(&cn, dir + 16 * 6 + 4, 4);
   for (k = 0; k < cn / 26; k++)
      for (i = 0; i + 14 <= ln; i += 14)
      {
         unsigned char *l = wad + lp + i, *s;
         unsigned side = l[10] | (unsigned)l[11] << 8;
         if (l[6] || l[7] || (l[12] & l[13]) == 0xff || (side + 1) * 30 > sn)
            continue;
         s = wad + sp + side * 30;
         if ((s[28] | (unsigned)s[29] << 8) != k || s[20] != '-')
            continue;
         put16(l + 6, 242);
         put16(l + 8, 5000 + (int)k);
         put16(wad + cp + k * 26 + 24, 5000 + (int)k);
         memcpy(s + 20, "MYMAP\0\0", 8);
         break;
      }
}

/* a PWAD of an IWAD's sprites or maps, changed (mksink= and the rest in
 * main); arg is <iwad>=<path> */
static int wad_from(char *arg, int maps)
{
   char *out = strrchr(arg, '=');
   FILE *in, *f;
   unsigned char *wad, *dir;
   uint32_t size, n, dirp, k, put = 0, at = 12;
   int inside = 0;
   *out++ = 0;
   in = fopen(arg, "rb");
   f  = fopen(out, "wb");
   if (!in || !f)
      return 2;
   fseek(in, 0, SEEK_END);
   size = (uint32_t)ftell(in);
   fseek(in, 0, SEEK_SET);
   wad = (unsigned char *)malloc(size);
   if (!wad || fread(wad, 1, size, in) != size)
      return 2;
   memcpy(&n, wad + 4, 4);
   memcpy(&dirp, wad + 8, 4);
   dir = (unsigned char *)calloc(n + 3, 16);
   fseek(f, 12, SEEK_SET);
   for (k = 0; k < n; k++)
   {
      unsigned char *e = wad + dirp + k * 16;
      char name[9];
      uint32_t pos, len, i;
      int16_t v;
      memcpy(&pos, e, 4);
      memcpy(&len, e + 4, 4);
      memcpy(name, e + 8, 8);
      name[8] = 0;
      if (!strcmp(name, "S_START"))
         inside = 1;
      if (maps ? !is_map_part(name) : !inside)
         continue;
      memcpy(dir + put * 16, &at, 4);
      memcpy(dir + put * 16 + 4, &len, 4);
      memcpy(dir + put * 16 + 8, e + 8, 8);
      put++;
      if (!maps && len > 8)
      {
         memcpy(&v, wad + pos + 4, 2);
         v = (int16_t)(v + 24);
         memcpy(wad + pos + 4, &v, 2);
         memcpy(&v, wad + pos + 6, 2);
         v = (int16_t)(v - 14);
         memcpy(wad + pos + 6, &v, 2);
      }
      if (maps == 2 && !strcmp(name, "THINGS"))
         for (i = 0; i + 10 <= len; i += 10)
         {
            unsigned char *t = wad + pos + i + 6;
            int type = t[0] | t[1] << 8;
            if (type == 2007 || type == 2008 || type == 2014 || type == 2015)
               put16(t, 2022);
         }
      if (maps == 3 && !strcmp(name, "LINEDEFS"))
         map_through(wad, e);
      if (maps == 1 && !strcmp(name, "SECTORS"))
         for (i = 0; i + 26 <= len; i += 26)
         {
            v = 104;
            memcpy(wad + pos + i + 20, &v, 2);
         }
      fwrite(wad + pos, 1, len, f);
      at += len;
      if (!strcmp(name, "S_END"))
         break;
   }
   for (k = 0; maps == 3 && k < n; k++)
   {
      /* the game's light table, with the palette end to end, as MYMAP */
      static const char names[3][9] = { "C_START", "MYMAP", "C_END" };
      unsigned char *e = wad + dirp + k * 16;
      uint32_t pos, len, i;
      if (memcmp(e + 8, "COLORMAP", 8))
         continue;
      memcpy(&pos, e, 4);
      memcpy(&len, e + 4, 4);
      for (i = 0; i < 3; i++, put++)
      {
         uint32_t some = i == 1 ? len : 0;
         memcpy(dir + put * 16, &at, 4);
         memcpy(dir + put * 16 + 4, &some, 4);
         memcpy(dir + put * 16 + 8, names[i], 8);
         if (some)
            for (; some; some--, at++)
               fputc(wad[pos + ((len - some) ^ 255u)], f);
      }
      break;
   }
   fwrite(dir, 16, put, f);
   fseek(f, 0, SEEK_SET);
   fwrite("PWAD", 1, 4, f);
   fwrite(&put, 4, 1, f);
   fwrite(&at, 4, 1, f);
   fclose(f);
   fclose(in);
   free(wad);
   free(dir);
   return 0;
}

/* mkyard=<path>: writes a PWAD whose E1M1 is a yard under the sky, seen
 * from its west end, made of cells of a grid.  Around it are what
 * software draws in ways of its own: to the south a hedge, a sector shut
 * at 24 whose top is seen over an unpegged wall; next to it a wall as low
 * as the sky with a tall building behind, which it hides; and to the
 * north a niche with neither a step nor a lintel of texture.  The far
 * end has a sky of its own, a line's upper texture (271).  The niche's
 * floor is a wall texture, its walls one 72 wide, and a barrel before it
 * is in a frame it has no picture for.
 * mkyard2=<path>: and the light of the far end flashes. */
#define YARD_X 4
#define YARD_Y 4
static const short yard_xs[4][YARD_X + 1] = { { 0, 256, 384, 512, 640 }, { 0, 256, 384, 640, 1024 },
   { 0, 128, 256, 384, 640 }, { 0, 4000, 9000, 12000, 15000 } };
static const short yard_ys[4][YARD_Y + 1] = { { 0, 96, 192, 288, 384 }, { 0, 128, 256, 384, 512 },
   { 0, 128, 256, 384, 512 }, { 0, 3000, 5000, 9000, 12000 } };
/* each cell's sector: 0 the yard, 1 the hedge, 2 the building, 3 the niche,
 * 4 the far end */
static const signed char yard_cells[4][YARD_X][YARD_Y] = {
   { { 0, 0, 0, 0 }, { 1, -1, 0, 3 }, { -1, 2, 0, -1 }, { -1, -1, 4, -1 } },
/* and in the court: 0 the court, 1 a pool with its lines' both sides its
 * own, 2 shut behind a gate drawn as a middle, 3 shut but seen with the
 * heights of 4, which is by itself, 5 a lower sky in another light, 6 the
 * tall wall it hides, 7 the sky for a floor and 8 a floor under it, 9 and
 * 10 raised over the view with nothing drawn on their sides; in the second
 * court 3 is a pit by the heights of 4, and the floor is animated */
   { { 0, 0, 1, 0 }, { 0, 0, 0, 0 }, { 2, 7, 5, 3 }, { 4, 8, 6, 0 } },
   { { 0, 0, 0, 0 }, { 3, 0, 9, 9 }, { 0, 0, 10, 9 }, { 4, 0, 9, 0 } },
/* the field: high walls that are further off than 8192 both ways, and a
 * block before some of them */
   { { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, -1, 0, 0 }, { 0, 0, 0, 0 } } };
#define COURT_POOL    1
#define COURT_CONTROL 4
static const short *yard_x, *yard_y;
static const signed char (*yard_cell)[YARD_Y];
static struct
{
   unsigned char node[4096];
   int n, nodes, subs, leaf[YARD_X * YARD_Y], seg[YARD_X][YARD_Y];
} yard;

static void yard_put(uint32_t v, int bytes)
{
   memcpy(yard.node + yard.n, &v, (size_t)bytes);
   yard.n += bytes;
}

/* The cells of a rectangle as a tree: -1 it has none, a subsector (made
 * when `make` is 0) with the top bit set, or a node. */
static int64_t yard_tree(int x0, int y0, int x1, int y1, int make)
{
   int64_t a, b;
   int across = x1 - x0 >= y1 - y0, at = across ? (x0 + x1) / 2 : (y0 + y1) / 2, i;
   if (x1 - x0 == 1 && y1 - y0 == 1)
   {
      if (yard_cell[x0][y0] < 0)
         return -1;
      if (!make)
      {
         yard.leaf[yard.subs]  = x0 * YARD_Y + y0;
         yard.seg[x0][y0]      = yard.subs++ * 4;
      }
      return 0x80000000u | (uint32_t)(yard.seg[x0][y0] / 4);
   }
   /* the right of a line going north is east, of one going east south */
   a = across ? yard_tree(at, y0, x1, y1, make) : yard_tree(x0, y0, x1, at, make);
   b = across ? yard_tree(x0, y0, at, y1, make) : yard_tree(x0, at, x1, y1, make);
   if (a < 0 || b < 0)
      return a < 0 ? b : a;
   if (make)
   {
      yard_put((uint32_t)(across ? yard_x[at] : 0), 2);
      yard_put((uint32_t)(across ? 0 : yard_y[at]), 2);
      yard_put((uint32_t)(across ? 0 : 640), 2);
      yard_put((uint32_t)(across ? 384 : 0), 2);
      for (i = 0; i < 2; i++)
      {
         yard_put((uint32_t)yard_y[across || i ? y1 : at], 2);
         yard_put((uint32_t)yard_y[!across && i ? at : y0], 2);
         yard_put((uint32_t)yard_x[across && !i ? at : x0], 2);
         yard_put((uint32_t)yard_x[across && i ? at : x1], 2);
      }
      yard_put((uint32_t)a, 4);
      yard_put((uint32_t)b, 4);
   }
   return yard.nodes++;
}

/* mkswitch=<path>: a room of one sector in two halves, the player before a
 * switch on its east wall (138, which no sector answers to: the texture is
 * all that changes, and changes back); in the half behind a wall scrolls.
 * The light flashes, a second dark and a seventh of one bright.
 * mkmarks=<path>: a body hangs before the east wall instead, in a steady
 * light, and shots go through it and leave marks (DECALDEF).
 * mknear=, mkfar=<path>: that room far to the east, and the same with its west
 * wall as far to the west: farther from the other than a fixed_t goes. */
#define FAR_X 20000
static int make_switch(const char *path, int marks)
{
   static const char *const names[12] = { "E1M1", "THINGS", "LINEDEFS", "SIDEDEFS", "VERTEXES", "SEGS",
      "SSECTORS", "NODES", "SECTORS", "REJECT", "BLOCKMAP", "DECALDEF" };
   static const char mark[] = "decal BulletChip\n{\n   pic STCFN065\n   x-scale 3.0\n   y-scale 3.0\n}\n";
   short vert[8][2] = { {0, 0}, {0, 256}, {128, 256}, {256, 256}, {256, 0}, {128, 0} };
   unsigned short thing[10] = { 200, 128, 0, 1, 7, 232, 128, 0, 59, 7 };
   unsigned short sub[2][2] = { {3, 0}, {3, 3} };
   unsigned short node[14] = { 128, 0, 0, 256, 256, 0, 128, 256, 256, 0, 0, 128, 0x8000, 0x8001 };
   unsigned short line[8][7], seg[8][6];
   unsigned char side[8][30], sector[26], ent[16];
   uint32_t len[12], pos = 12, v;
   const void *lump[12];
   int i, n = 6, lumps = marks ? 12 : 11;
   FILE *f = fopen(path, "wb");
   if (!f)
      return 2;
   if (marks > 1)
   {
      const int west = marks == 2 ? FAR_X : -FAR_X;
      for (i = 0; i < 6; i++)
         vert[i][0] = (short)(vert[i][0] ? vert[i][0] + FAR_X : west);
      thing[0] += FAR_X;
      thing[5] += FAR_X;
      node[0]  += FAR_X;
      node[6]  += FAR_X;
      node[7]  += FAR_X;
      node[10]  = (unsigned short)west;
      node[11] += FAR_X;
      if (marks == 3)
      {
         /* no wall is longer than a fixed_t goes either */
         memmove(vert[3], vert[2], sizeof(vert[0]) * 4);
         vert[2][0] = vert[7][0] = vert[7][1] = 0;
         vert[2][1] = 256;
         sub[1][0]  = 5;
         n = 8;
      }
   }
   memset(side, 0, sizeof(side));
   memset(sector, 0, sizeof(sector));
   for (i = 0; i < n; i++)
   {
      /* the lines, by subsector */
      int l = (i + n / 2 - 1) % n, dx = vert[(l + 1) % n][0] - vert[l][0], dy = vert[(l + 1) % n][1] - vert[l][1];
      line[i][0] = (unsigned short)i;
      line[i][1] = (unsigned short)((i + 1) % n);
      line[i][2] = 1;
      line[i][3] = i == 1 ? 48 : i == n / 2 ? 138 : 0;
      line[i][4] = i == n / 2 ? 9 : 0;
      line[i][5] = (unsigned short)i;
      line[i][6] = 0xffff;
      memcpy(side[i] + 4, "-", 1);
      memcpy(side[i] + 12, "-", 1);
      memcpy(side[i] + 20, i == n / 2 ? "SW1BROWN" : "STARTAN2", 8);
      seg[i][0] = (unsigned short)l;
      seg[i][1] = (unsigned short)((l + 1) % n);
      seg[i][2] = dx > 0 ? 0 : dx < 0 ? 0x8000 : dy > 0 ? 0x4000 : 0xc000;
      seg[i][3] = (unsigned short)l;
      seg[i][4] = seg[i][5] = 0;
   }
   sector[2] = marks ? 96 : 128;
   memcpy(sector + 4, "FLOOR4_8", 8);
   memcpy(sector + 12, "CEIL3_5", 7);
   sector[20] = 200;
   sector[22] = marks ? 0 : 3;
   lump[0] = NULL;   len[0] = 0;
   lump[1] = thing;  len[1] = marks ? sizeof(thing) : sizeof(thing) / 2;
   lump[2] = line;   len[2] = (uint32_t)(sizeof(line[0]) * n);
   lump[3] = side;   len[3] = (uint32_t)(sizeof(side[0]) * n);
   lump[4] = vert;   len[4] = (uint32_t)(sizeof(vert[0]) * n);
   lump[5] = seg;    len[5] = (uint32_t)(sizeof(seg[0]) * n);
   lump[6] = sub;    len[6] = sizeof(sub);
   lump[7] = node;   len[7] = sizeof(node);
   lump[8] = sector; len[8] = sizeof(sector);
   lump[9] = lump[10] = NULL;
   len[9]  = len[10] = 0;
   lump[11] = mark;  len[11] = sizeof(mark) - 1;
   for (v = 12, i = 0; i < lumps; i++)
      v += len[i];
   fwrite("PWAD", 1, 4, f);
   i = lumps;
   fwrite(&i, 4, 1, f);
   fwrite(&v, 4, 1, f);
   for (i = 1; i < lumps; i++)
      if (len[i])
         fwrite(lump[i], 1, len[i], f);
   for (i = 0; i < lumps; i++)
   {
      memset(ent, 0, sizeof(ent));
      memcpy(ent, &pos, 4);
      memcpy(ent + 4, &len[i], 4);
      memcpy(ent + 8, names[i], strlen(names[i]));
      fwrite(ent, 1, sizeof(ent), f);
      pos += len[i];
   }
   fclose(f);
   return 0;
}

/* Two maps for Hexen's IWAD, a room each, the first's walls all leading to
 * the second when walked into, whose floor is far over the first's.  They are
 * of two clusters, neither with a text to leave it with, or of the same,
 * and then with a script that goes round for good. */
static int make_hub(const char *path, int same)
{
   static const char *const names[12] = { "", "THINGS", "LINEDEFS", "SIDEDEFS", "VERTEXES", "SEGS",
      "SSECTORS", "NODES", "SECTORS", "REJECT", "BLOCKMAP", "BEHAVIOR" };
   char info[] =
      "map 1 \"ONE\"\ncluster 6\nwarptrans 1\nnext 2\nsky1 SKY1 0\n"
      "map 2 \"TWO\"\ncluster 7\nwarptrans 2\nnext 1\nsky1 SKY1 0\n";
   static const short corner[4][2] = { { 0, 0 }, { 0, 512 }, { 512, 512 }, { 512, 0 } };
   static const short way[4] = { 0x4000, 0, -0x4000, -0x8000 };
   unsigned char lump[512], dir[25 * 16];
   uint32_t pos = 12, v;
   int map, i, k, n, ents = 0;
   FILE *f = fopen(path, "wb");
   if (!f)
      return 2;
   if (same)
      *strchr(info, '7') = '6';
#define B16(x) do { lump[n++] = (unsigned char)(x); lump[n++] = (unsigned char)((unsigned)(x) >> 8); } while (0)
   memset(dir, 0, sizeof(dir));
   fwrite("PWAD            ", 1, 12, f);
   for (map = 1; map <= 2; map++)
      for (i = 0; i < 12; i++)
      {
         n = 0;
         memset(lump, 0, sizeof(lump));
         if (i == 1)
         {
            const int thing[7] = { 0, 256, 256, 0, 0, 1, 0x7e7 };
            for (k = 0; k < 7; k++)
               B16(thing[k]);
            n += 6;
         }
         for (k = 0; k < 4; k++)
         {
            if (i == 2)
            {
               B16(k); B16((k + 1) & 3); B16(map == 1 ? 1 | 4 << 10 : 1);
               lump[n++] = map == 1 ? 74 : 0; lump[n++] = map == 1 ? 2 : 0; n += 4;
               B16(k); B16(-1);
            }
            else if (i == 3)
            {
               n += 4;
               memcpy(lump + n, "-", 1);          n += 8;
               memcpy(lump + n, "-", 1);          n += 8;
               memcpy(lump + n, map == 1 ? "FOREST01" : "X_SWMP1\0", 8); n += 8;
               B16(0);
            }
            else if (i == 4)
            {
               B16(corner[k][0]); B16(corner[k][1]);
            }
            else if (i == 5)
            {
               B16(k); B16((k + 1) & 3); B16(way[k]); B16(k); B16(0); B16(0);
            }
         }
         if (i == 6)
         {
            B16(4); B16(0);
         }
         else if (i == 8)
         {
            B16(map == 1 ? 0 : 512); B16(map == 1 ? 128 : 640);
            memcpy(lump + n, map == 1 ? "F_001" : "F_010", 5); n += 8;
            memcpy(lump + n, "F_011", 5); n += 8;
            B16(200); B16(0); B16(0);
         }
         else if (i == 11)
         {
            memcpy(lump, "ACS", 3);
            lump[4] = 8;
            n = 16;
            if (same)
            {
               /* a script the map starts with, that is one "goto" to itself */
               lump[4] = 16; lump[8] = 52; lump[12] = 8;
               lump[16] = 1; lump[20] = 1001 & 255; lump[21] = 1001 >> 8; lump[24] = 8;
               n = 36;
            }
         }
         fwrite(lump, 1, (size_t)n, f);
         memcpy(dir + ents * 16, &pos, 4);
         v = (uint32_t)n;
         memcpy(dir + ents * 16 + 4, &v, 4);
         if (i)
            memcpy(dir + ents * 16 + 8, names[i], strlen(names[i]));
         else
            memcpy(dir + ents * 16 + 8, map == 1 ? "MAP01" : "MAP02", 5);
         pos += v;
         ents++;
      }
#undef B16
   v = (uint32_t)sizeof(info) - 1;
   fwrite(info, 1, v, f);
   memcpy(dir + ents * 16, &pos, 4);
   memcpy(dir + ents * 16 + 4, &v, 4);
   memcpy(dir + ents * 16 + 8, "MAPINFO", 7);
   pos += v;
   ents++;
   fwrite(dir, 16, (size_t)ents, f);
   fseek(f, 4, SEEK_SET);
   v = (uint32_t)ents;
   fwrite(&v, 4, 1, f);
   fwrite(&pos, 4, 1, f);
   return fclose(f) ? 2 : 0;
}

static int make_yard(const char *path, int court, int flash)
{
   static const char *const names[5] = { "E1M1", "TEXTMAP", "ZNODES", "ENDMAP", "DEHACKED" };
   static const char deh[] = "Patch File for DeHackEd v3.0\n\nDoom version = 19\nPatch format = 6\n\n"
      "Frame 806\nSprite subnumber = 7\n\nFrame 807\nSprite subnumber = 7\n";
   /* a cell's sides clockwise from the west: the neighbour, the corners */
   static const int dir[4][6] = {
      { -1, 0, 0, 0, 0, 1 }, { 0, 1, 0, 1, 1, 1 }, { 1, 0, 1, 1, 1, 0 }, { 0, -1, 1, 0, 0, 0 } };
   static char map[32768];
   int side[YARD_X * YARD_Y * 4], line[YARD_X * YARD_Y * 4], lines = 0, sides = 0, m = 0, i, k, lumps = court ? 4 : 5;
   uint32_t len[5], pos = 12, v;
   unsigned char ent[16];
   FILE *f = fopen(path, "wb");
   if (!f)
      return 2;
   memset(&yard, 0, sizeof(yard));
   yard_x    = yard_xs[court];
   yard_y    = yard_ys[court];
   yard_cell = yard_cells[court];
   yard_tree(0, 0, YARD_X, YARD_Y, 0);
   k = yard.nodes;
   yard.nodes = 0;
   if (court)
   {
      static const short sec[11][3] = { { 0, 128, 200 }, { -24, 128, 200 }, { 0, 1, 200 }, { 0, 0, 200 },
         { 0, 128, 200 }, { 0, 96, 144 }, { 0, 400, 200 }, { 0, 128, 200 },
         { -64, 128, 200 }, { 64, 128, 200 }, { 56, 128, 200 } };
      static const short thing[5][3] = { { 48, 192, 1 }, { 208, 176, 2035 }, { 208, 176, 2028 },
         { 200, 510, 2035 }, { 330, 96, 2028 } };
      m += sprintf(map + m, "namespace = \"doom\";\n");
      for (i = 0; i < 5; i++)
         m += sprintf(map + m, "thing { x = %d.0; y = %d.0; angle = 0; type = %d; skill1 = true; skill2 = true; "
               "skill3 = true; skill4 = true; skill5 = true; single = true; }\n", thing[i][0], thing[i][1], thing[i][2]);
      for (i = 0; i < 11; i++)
         m += sprintf(map + m, "sector { heightfloor = %d; heightceiling = %d; texturefloor = \"%s\"; "
               "textureceiling = \"%s\"; lightlevel = %d;%s }\n",
               court == 2 && i == COURT_CONTROL ? -48 : sec[i][0],
               court == 3 ? 6000 : court == 2 && i == 3 ? 128 : sec[i][1],
               i == 7 ? "F_SKY1" : i == 1 ? "FLAT5_4" : court == 2 && !i ? "NUKAGE1" : "FLOOR4_8", i == 2 || (court == 1 && (i == 3 || i == COURT_CONTROL)) ? "CEIL3_5" : "F_SKY1",
               sec[i][2], i == 3 ? " id = 8;" : "");
   }
   else
   m += sprintf(map + m, "namespace = \"doom\";\n"
         "thing { x = 48.0; y = 240.0; angle = 0; type = 1; skill1 = true; skill2 = true; "
         "skill3 = true; skill4 = true; skill5 = true; single = true; }\n"
         "thing { x = 200.0; y = 300.0; angle = 0; type = 2035; skill1 = true; skill2 = true; "
         "skill3 = true; skill4 = true; skill5 = true; single = true; }\n"
         "sector { heightfloor = 0; heightceiling = 88; texturefloor = \"FLOOR4_8\"; "
         "textureceiling = \"F_SKY1\"; lightlevel = 200; }\n"
         "sector { heightfloor = 24; heightceiling = 24; texturefloor = \"FLOOR5_2\"; "
         "textureceiling = \"F_SKY1\"; lightlevel = 200; }\n"
         "sector { heightfloor = 0; heightceiling = 512; texturefloor = \"FLOOR4_8\"; "
         "textureceiling = \"F_SKY1\"; lightlevel = 200; }\n"
         "sector { heightfloor = 24; heightceiling = 72; texturefloor = \"STARTAN2\"; "
         "textureceiling = \"CEIL3_5\"; lightlevel = 200; }\n"
         "sector { heightfloor = 0; heightceiling = 88; texturefloor = \"FLOOR4_8\"; "
         "textureceiling = \"F_SKY1\"; lightlevel = 200; id = 9;%s }\n", flash ? " special = 3;" : "");
   for (i = 0; i <= YARD_X; i++)
   {
      int j;
      for (j = 0; j <= YARD_Y; j++)
         m += sprintf(map + m, "vertex { x = %d.0; y = %d.0; }\n", yard_x[i], yard_y[j]);
   }
   memcpy(yard.node, "XGLN", 4);
   yard.n = 4;
   yard_put((YARD_X + 1) * (YARD_Y + 1), 4);
   yard_put(0, 4);
   yard_put((uint32_t)yard.subs, 4);
   for (i = 0; i < yard.subs; i++)
      yard_put(4, 4);
   yard_put((uint32_t)yard.subs * 4, 4);
   for (i = 0; i < yard.subs * 4; i++)
   {
      int x = yard.leaf[i / 4] / YARD_Y, y = yard.leaf[i / 4] % YARD_Y, sec = yard_cell[x][y];
      /* what is east of the pool begins with another side than the pool's */
      int turn = court == 1 && x == 1, at = (i + turn) & 3, own = sec;
      const int *d = dir[at];
      int nx = x + d[0], ny = y + d[1], back = -1, other = -1;
      int v1 = (x + d[2]) * (YARD_Y + 1) + y + d[3], v2 = (x + d[4]) * (YARD_Y + 1) + y + d[5];
      if (nx >= 0 && nx < YARD_X && ny >= 0 && ny < YARD_Y && yard_cell[nx][ny] >= 0
            && !(court && (sec == COURT_CONTROL || yard_cell[nx][ny] == COURT_CONTROL)))
      {
         back  = yard_cell[nx][ny];
         other = yard.seg[nx][ny] + ((at + 2 - (court == 1 && nx == 1)) & 3);
         if (court && back == COURT_POOL)
            own = back;
      }
      side[i] = sides++;
      if (court)
         m += sprintf(map + m, "sidedef { sector = %d;%s }\n", own,
               back < 0 ? sec == 6 ? " texturemiddle = \"BROWN96\";" : " texturemiddle = \"STARTAN2\";"
               : sec == COURT_POOL || own == COURT_POOL ? "" : back == 2 ? " texturemiddle = \"BROWN96\"; offsety = 128;"
               : back == 3 && court == 1 ? " texturemiddle = \"BROWN96\"; offsety = 128;"
               : court == 1 && x == 0 && y == 3 && at == 2 ? " texturemiddle = \"BROWN96\";" : "");
      else
      m += sprintf(map + m, "sidedef { sector = %d;%s%s%s }\n", sec, i ? "" : " texturetop = \"STARTAN2\";",
            back < 0 ? sec == 2 ? " texturemiddle = \"BROWN96\";" : sec == 3 ? " texturemiddle = \"SAW2\";" : " texturemiddle = \"STARTAN2\";" : "",
            back == 1 ? " texturebottom = \"STARTAN2\";" : "");
      if (other >= 0 && other < i)
         line[i] = line[other];
      else
         line[i] = lines++;
      yard_put((uint32_t)v1, 4);
      yard_put((uint32_t)other, 4);
      yard_put((uint32_t)line[i], 2);
      yard_put(other >= 0 && other < i, 1);
      if (line[i] == lines - 1 && !(other >= 0 && other < i))
      {
         m += sprintf(map + m, "linedef { v1 = %d; v2 = %d; sidefront = %d; ", v1, v2, side[i]);
         if (other >= 0)
            m += sprintf(map + m, "sideback = %d; twosided = true;%s }\n", other,
                  !court ? " dontpegbottom = true;" : court == 1 && x == 0 && y == 3 && at == 2 ? " special = 260;" : "");
         else
            m += sprintf(map + m, "blocking = true;%s }\n",
                  court ? sec == COURT_CONTROL && !at ? " special = 242; id = 8;" : "" : i ? "" : " special = 271; id = 9;");
      }
   }
   yard_put((uint32_t)k, 4);
   yard_tree(0, 0, YARD_X, YARD_Y, 1);
   len[0] = 0; len[1] = (uint32_t)m; len[2] = (uint32_t)yard.n; len[3] = 0;
   len[4] = court ? 0 : (uint32_t)sizeof(deh) - 1;
   fwrite("PWAD", 1, 4, f);
   v = (uint32_t)lumps;          fwrite(&v, 4, 1, f);
   v = 12 + len[1] + len[2] + len[4]; fwrite(&v, 4, 1, f);
   fwrite(map, 1, len[1], f);
   fwrite(yard.node, 1, len[2], f);
   fwrite(deh, 1, len[4], f);
   for (k = 0; k < lumps; k++)
   {
      memset(ent, 0, sizeof(ent));
      memcpy(ent, &pos, 4);
      memcpy(ent + 4, &len[k], 4);
      memcpy(ent + 8, names[k], strlen(names[k]));
      fwrite(ent, 1, sizeof(ent), f);
      pos += len[k];
   }
   fclose(f);
   return 0;
}

int main(int argc, char **argv)
{
   void *so;
   struct retro_game_info info;
   struct retro_system_av_info av;
   unsigned misses_allowed = ~0u;
   int i, rc = 0;

   /* mkwad=<path>: writes an IWAD that has a palette and nothing to build
    * textures from, for the "this is not a game on its own" load */
   if (argc == 2 && !strncmp(argv[1], "mkwad=", 6))
   {
      FILE *f = fopen(argv[1] + 6, "wb");
      static unsigned char zero[768 * 14];
      unsigned char dir[32];
      uint32_t v;
      if (!f)
         return 2;
      fwrite("IWAD", 1, 4, f);
      v = 2;                          fwrite(&v, 4, 1, f);
      v = 12 + sizeof(zero) + 8704;   fwrite(&v, 4, 1, f);
      fwrite(zero, 1, sizeof(zero), f);
      fwrite(zero, 1, 8704, f);
      memset(dir, 0, sizeof(dir));
      v = 12;               memcpy(dir, &v, 4);
      v = sizeof(zero);     memcpy(dir + 4, &v, 4);
      memcpy(dir + 8, "PLAYPAL", 7);
      v = 12 + sizeof(zero); memcpy(dir + 16, &v, 4);
      v = 8704;             memcpy(dir + 20, &v, 4);
      memcpy(dir + 24, "COLORMAP", 8);
      fwrite(dir, 1, sizeof(dir), f);
      fclose(f);
      return 0;
   }
   /* mklights=<path>: writes a PWAD whose GLDEFS gives the player, the
    * commoner monsters, their shots and the lamps a coloured light, for
    * the run with dynamic lights */
   if (argc == 2 && !strncmp(argv[1], "mklights=", 9))
   {
      static const char *const sprites[] = {
         "PLAY", "POSS", "SPOS", "TROO", "BAL1", "PUFF", "MISL", "BAR1",
         "CAND", "CBRA", "COLU", "TLMP", "TLP2", "TBLU", "TGRN", "TRED",
         "PISF", "SHTF" };
      static char text[8192];
      size_t len = 0, k;
      unsigned char dir[16];
      uint32_t v;
      int fr;
      FILE *f = fopen(argv[1] + 9, "wb");
      if (!f)
         return 2;
      len += (size_t)sprintf(text + len,
            "pointlight L1 { color 1.0 0.3 0.1 size 96 }\n"
            "pointlight L2 { color 0.2 0.4 1.0 size 128 }\n");
      for (k = 0; k < sizeof(sprites) / sizeof(sprites[0]); k++)
         for (fr = 0; fr < 8; fr++)
            len += (size_t)sprintf(text + len,
                  "object X%s { frame %s%c { light L%d } }\n", sprites[k],
                  sprites[k], 'A' + fr, 1 + (fr & 1));
      fwrite("PWAD", 1, 4, f);
      v = 1;                    fwrite(&v, 4, 1, f);
      v = 12 + (uint32_t)len;   fwrite(&v, 4, 1, f);
      fwrite(text, 1, len, f);
      memset(dir, 0, sizeof(dir));
      v = 12;                   memcpy(dir, &v, 4);
      v = (uint32_t)len;        memcpy(dir + 4, &v, 4);
      memcpy(dir + 8, "GLDEFS", 6);
      fwrite(dir, 1, sizeof(dir), f);
      fclose(f);
      return 0;
   }
   /* mksink=<iwad>=<path>: writes a PWAD of the IWAD's sprites, each 14
    * lower than it was and 24 to the left, so that what stands on a
    * floor reaches well below it, as some WADs' pickups do, and what is
    * by a wall into the wall.
    * mkdim=<iwad>=<path>: one of its maps, every sector at light 104.
    * mkinvuln=<iwad>=<path>: with clips, shells and bonuses turned to
    * invulnerability.
    * mkcmap=<iwad>=<path>: with every sector seen through a Boom colormap
    * that turns the palette end to end */
   if (argc == 2 && !strncmp(argv[1], "mksink=", 7) && strrchr(argv[1] + 7, '='))
      return wad_from(argv[1] + 7, 0);
   if (argc == 2 && !strncmp(argv[1], "mkdim=", 6) && strrchr(argv[1] + 6, '='))
      return wad_from(argv[1] + 6, 1);
   if (argc == 2 && !strncmp(argv[1], "mkinvuln=", 9) && strrchr(argv[1] + 9, '='))
      return wad_from(argv[1] + 9, 2);
   if (argc == 2 && !strncmp(argv[1], "mkcmap=", 7) && strrchr(argv[1] + 7, '='))
      return wad_from(argv[1] + 7, 3);
   /* mkglow=<path>: writes a PWAD whose GLDEFS makes common floors,
    * ceilings and wall textures of the first episode glow, for the run
    * with glowing flats and walls */
   if (argc == 2 && !strncmp(argv[1], "mkglow=", 7))
   {
      static const char text[] =
         "glow\n{\n"
         "  flats { FLOOR4_8 FLAT19 NUKAGE1 }\n"
         "  walls { STARTAN2 BROWN96 DOORSTOP }\n"
         "  texture \"FLOOR5_2\", \"ff6020\", 96\n"
         "  texture \"CEIL5_1\", \"2040ff\", 48\n"
         "}\n";
      uint32_t len = (uint32_t)(sizeof(text) - 1);
      unsigned char dir[16];
      uint32_t v;
      FILE *f = fopen(argv[1] + 7, "wb");
      if (!f)
         return 2;
      fwrite("PWAD", 1, 4, f);
      v = 1;          fwrite(&v, 4, 1, f);
      v = 12 + len;   fwrite(&v, 4, 1, f);
      fwrite(text, 1, len, f);
      memset(dir, 0, sizeof(dir));
      v = 12;         memcpy(dir, &v, 4);
      memcpy(dir + 4, &len, 4);
      memcpy(dir + 8, "GLDEFS", 6);
      fwrite(dir, 1, sizeof(dir), f);
      fclose(f);
      return 0;
   }
   /* mkblack=<path>: the menu's picture as a block of palette colour 0, to
    * be drawn over the view: a black that is 0x0020 at gamma level 2 */
   if (argc == 2 && !strncmp(argv[1], "mkblack=", 8))
   {
      enum { W = 160, H = 100, COL = H + 5, SIZE = 8 + W * 4 + COL };
      static unsigned char wad[12 + SIZE + 16];
      unsigned char *p = wad + 12;
      uint32_t v;
      int x;
      FILE *f = fopen(argv[1] + 8, "wb");
      if (!f)
         return 2;
      memcpy(wad, "PWAD", 4);
      v = 1;         memcpy(wad + 4, &v, 4);
      v = 12 + SIZE; memcpy(wad + 8, &v, 4);
      p[0] = W; p[2] = H;           /* a patch, all its columns the same one */
      for (x = 0; x < W; x++)
      {
         v = 8 + W * 4;
         memcpy(p + 8 + x * 4, &v, 4);
      }
      p += 8 + W * 4;
      p[1] = H;
      p[H + 4] = 255;
      p += COL;
      v = 12;   memcpy(p, &v, 4);
      v = SIZE; memcpy(p + 4, &v, 4);
      memcpy(p + 8, "M_DOOM", 6);
      fwrite(wad, 1, sizeof(wad), f);
      fclose(f);
      return 0;
   }
   /* mkfade=<path>: writes a PWAD whose script fades the game's title in
    * and out over the view, with a line of text that stays */
   if (argc == 2 && !strncmp(argv[1], "mkfade=", 7))
   {
      enum { NUMBER = 3, SETFONT = 166, BEGIN = 85, STRING = 87, MORE = 159, OPTION = 160, END = 161 };
      static const int code[] = {
         SETFONT, 0, BEGIN, NUMBER, 2, STRING, MORE, NUMBER, 3, NUMBER, 5, NUMBER, 6,
         NUMBER, 160 << 16, NUMBER, 80 << 16, NUMBER, 1 << 16, OPTION,
         NUMBER, 4 << 16, NUMBER, 4 << 16, END,
         SETFONT, 1, BEGIN, NUMBER, 2, STRING, MORE, NUMBER, 0, NUMBER, 6, NUMBER, 6,
         NUMBER, 20 << 16, NUMBER, 30 << 16, NUMBER, 60 << 16, OPTION, END, 1 };
      static const char text[] = "M_DOOM\0SMALLFONT\0STAY A WHILE";
      static const char lib[]  = "FADEACS\n";
      enum { WORDS = sizeof(code) / sizeof(code[0]) };
      /* the code, one script, number 1 and open, and three strings */
      int acs[2 + WORDS + 4 + 4], n = 2 + WORDS, at, i;
      uint32_t v;
      FILE *f = fopen(argv[1] + 7, "wb");
      if (!f)
         return 2;
      memcpy(acs, "ACS", 4);
      acs[1] = n * 4;
      memcpy(acs + 2, code, sizeof(code));
      acs[n++] = 1;
      acs[n++] = 1001;
      acs[n++] = 8;
      acs[n++] = 0;
      acs[n++] = 3;
      at = (int)sizeof(acs);
      acs[n++] = at;
      acs[n++] = at + 7;
      acs[n++] = at + 17;
      fwrite("PWAD", 1, 4, f);
      v = 2;                                   fwrite(&v, 4, 1, f);
      v = 12 + sizeof(acs) + sizeof(text) + 8; fwrite(&v, 4, 1, f);
      fwrite(acs, 1, sizeof(acs), f);
      fwrite(text, 1, sizeof(text), f);
      fwrite(lib, 1, 8, f);
      for (i = 0; i < 2; i++)
      {
         char name[9] = "FADEACS";
         v = i ? 12 + sizeof(acs) + sizeof(text) : 12; fwrite(&v, 4, 1, f);
         v = i ? 8 : sizeof(acs) + sizeof(text);       fwrite(&v, 4, 1, f);
         if (i)
            strcpy(name, "LOADACS");
         fwrite(name, 1, 8, f);
      }
      fclose(f);
      return 0;
   }
   /* mkvoxel=<path>: writes a PWAD with a voxel model, a striped box 16
    * by 12 by 40 with a hole through it, and a VOXELDEF that gives it to
    * the commoner monsters, pickups and lamps */
   if (argc == 2 && !strncmp(argv[1], "mkvoxel=", 8))
   {
      static const char def[] =
         "VXBOX = \"POSS\"\nVXBOX = \"SPOS\"\nVXBOX = \"TROO\"\n"
         "VXBOX = \"SARG\"\nVXBOX = \"HEAD\"\nVXBOX = \"SKUL\"\n"
         "VXBOX = \"BAR1\"\nVXBOX = \"CLIP\"\nVXBOX = \"STIM\"\n"
         "VXBOX = \"MEDI\"\nVXBOX = \"SHEL\"\nVXBOX = \"AMMO\"\n"
         "VXBOX = \"BON1\"\nVXBOX = \"BON2\"\nVXBOX = \"ARM1\"\n"
         "VXBOX = \"COLU\"\nVXBOX = \"TLMP\"\nVXBOX = \"CAND\"\n";
      enum { XS = 16, YS = 12, ZS = 40 };
      static unsigned char kvx[65536], dir[32];
      unsigned char *xoff, *xyoff, *vox, *p;
      uint32_t v, deflen = (uint32_t)(sizeof(def) - 1), kvxlen;
      int x, y, z, i;
      FILE *f = fopen(argv[1] + 8, "wb");
      if (!f)
         return 2;
      v = XS; memcpy(kvx + 4, &v, 4);
      v = YS; memcpy(kvx + 8, &v, 4);
      v = ZS; memcpy(kvx + 12, &v, 4);
      v = (XS / 2) << 8; memcpy(kvx + 16, &v, 4);
      v = (YS / 2) << 8; memcpy(kvx + 20, &v, 4);
      v = ZS << 8;       memcpy(kvx + 24, &v, 4);
      xoff  = kvx + 28;
      xyoff = xoff + 4 * (XS + 1);
      vox   = xyoff + 2 * XS * (YS + 1);
      p     = vox;
      for (x = 0; x < XS; x++)
      {
         unsigned char *plane = p;
         v = (uint32_t)(p - vox) + 1000u;    /* only differences count */
         memcpy(xoff + 4 * x, &v, 4);
         for (y = 0; y < YS; y++)
         {
            int edge = x == 0 || x == XS - 1 || y == 0 || y == YS - 1;
            /* a hole from z 12 to 20 through the middle columns */
            int hole = x >= 5 && x < 11;
            int flags = (x == 0 ? 1 : 0) | (x == XS - 1 ? 2 : 0)
                      | (y == 0 ? 4 : 0) | (y == YS - 1 ? 8 : 0);
            uint16_t o = (uint16_t)(p - plane);
            memcpy(xyoff + 2 * (x * (YS + 1) + y), &o, 2);
            for (i = 0; i < 2; i++)
            {
               int z0 = i ? (hole ? 20 : ZS) : 0;
               int z1 = i ? ZS : (hole ? 12 : ZS);
               int sides = flags | ((hole && x == 5) ? 1 : 0) | ((hole && x == 10) ? 2 : 0);
               if (z0 >= z1)
                  continue;
               if (edge || (hole && (x == 5 || x == 10)))
               {
                  *p++ = (unsigned char)z0;
                  *p++ = (unsigned char)(z1 - z0);
                  *p++ = (unsigned char)(sides | (z0 == 0 || hole ? 16 : 0)
                        | (z1 == ZS || hole ? 32 : 0));
                  for (z = z0; z < z1; z++)
                     *p++ = (unsigned char)(1 + ((z / 4 + x / 4) % 3));
               }
               else
               {
                  /* inside, only what is seen from above and below */
                  *p++ = (unsigned char)z0; *p++ = 1; *p++ = 16;
                  *p++ = 4;
                  *p++ = (unsigned char)(z1 - 1); *p++ = 1; *p++ = 32;
                  *p++ = 4;
               }
            }
         }
         {
            uint16_t o = (uint16_t)(p - plane);
            memcpy(xyoff + 2 * (x * (YS + 1) + YS), &o, 2);
         }
      }
      v = (uint32_t)(p - vox) + 1000u;
      memcpy(xoff + 4 * XS, &v, 4);
      /* the palette, six bits a channel: red, green, blue, yellow */
      memset(p, 0, 768);
      p[3] = 63; p[7] = 63; p[11] = 63; p[12] = 63; p[13] = 63;
      p += 768;
      kvxlen = (uint32_t)(p - kvx);
      v = kvxlen - 4; memcpy(kvx, &v, 4);
      fwrite("PWAD", 1, 4, f);
      v = 2;                       fwrite(&v, 4, 1, f);
      v = 12 + deflen + kvxlen;    fwrite(&v, 4, 1, f);
      fwrite(def, 1, deflen, f);
      fwrite(kvx, 1, kvxlen, f);
      memset(dir, 0, sizeof(dir));
      v = 12;           memcpy(dir, &v, 4);
      memcpy(dir + 4, &deflen, 4);
      memcpy(dir + 8, "VOXELDEF", 8);
      v = 12 + deflen;  memcpy(dir + 16, &v, 4);
      memcpy(dir + 20, &kvxlen, 4);
      memcpy(dir + 24, "VXBOX", 5);
      fwrite(dir, 1, sizeof(dir), f);
      fclose(f);
      return 0;
   }
   if (argc == 2 && !strncmp(argv[1], "mkswitch=", 9))
      return make_switch(argv[1] + 9, 0);
   if (argc == 2 && !strncmp(argv[1], "mkmarks=", 8))
      return make_switch(argv[1] + 8, 1);
   if (argc == 2 && !strncmp(argv[1], "mknear=", 7))
      return make_switch(argv[1] + 7, 2);
   if (argc == 2 && !strncmp(argv[1], "mkfar=", 6))
      return make_switch(argv[1] + 6, 3);
   if (argc == 2 && !strncmp(argv[1], "mkhub=", 6))
      return make_hub(argv[1] + 6, 0);
   if (argc == 2 && !strncmp(argv[1], "mkhub2=", 7))
      return make_hub(argv[1] + 7, 1);
   if (argc == 2 && !strncmp(argv[1], "mkyard=", 7))
      return make_yard(argv[1] + 7, 0, 0);
   if (argc == 2 && !strncmp(argv[1], "mkyard2=", 8))
      return make_yard(argv[1] + 8, 0, 1);
   if (argc == 2 && !strncmp(argv[1], "mkcourt=", 8))
      return make_yard(argv[1] + 8, 1, 0);
   if (argc == 2 && !strncmp(argv[1], "mkcourt2=", 9))
      return make_yard(argv[1] + 9, 2, 0);
   if (argc == 2 && !strncmp(argv[1], "mkfield=", 8))
      return make_yard(argv[1] + 8, 3, 0);
   /* mkportals=<path>: mkportal's, with two more walls that are line portals.
    * mkportal=<path>: writes a PWAD whose E1M1 is a room with its floor
    * in two halves, each a window by a pair of stacked-sector things
    * onto a room of its own elsewhere, one of its walls a line portal
    * onto a wall of the second, and its ceiling a skybox portal with
    * the camera in the first: four portals in view at once.
    * mkhorizon=<path>: the same rooms with the planes of the two others
    * run to the horizon in the halves of the floor, one at its own height
    * (Sector_SetPortal 4) and one under the view (3) with the floor half
    * showing, and a wall that is a Line_Horizon.
    * mkslope=<path>: the first two rooms alone, the floor and the
    * ceiling of the one the player is in sloped to meet the other's.
    * mkslab=<path>: those two, and in the second a 3D floor to be
    * seen through and over it a solid one, which the line between the
    * rooms lowers when used.
    * mkwater=<path>: those two under deep water, which the line between
    * them raises over the view when used.
    * mkcrowd=<path>: those two, the second full of bodies, which lie into
    * the floor and into each other.
    * mkhidden=<path>: one room under the sky, parted by a slanting line;
    * behind the wall that is a line portal onto a room elsewhere, wider
    * than it, there are two others, which the walk of the nodes comes to
    * and which are not to be seen, and beside it a wall is a Line_Horizon, under the sky.
    * mkskies=<path>: that, with a skybox for the sky, whose camera is in
    * one of the hidden rooms and turned, and the room elsewhere under the
    * sky and the other way about.
    * mkboxes=<path>: that, and the farther half of the first room has a
    * skybox of its own, its camera in the room elsewhere.  mkboxes2=: the
    * nearer half has it, there is none for the level, and a pillar stands
    * before the sky.  mkboxes3=: and that half's sky is the lower.
    * mkstep=<path>: the first room alone, with the sky for a floor too, and
    * the farther half shut, up a step with nothing on it; health bonuses on the
    * way there.  mklow=: that room five units high, the eye one off the floor.
    * mktree=: a step one unit high there, a tree close behind it and before a pillar, and one of
    * the hanging legs, the most of which is under where it is, overhead.
    * mkledge=: with the farther half a ledge one unit under the eye, and
    * bodies on it, whose feet hang over its edge.
    * mksunk=<path>: mkwater's, under water from the start, with the sky over
    * the control sector.
    * mkvoid=<path>: mkslope's two rooms, level, the second up a step and with
    * one of its walls in a subsector of its own that is all behind the wall.
    * mkbars=<path>: two rooms, a grate from the ceiling between them, and the
    * player a tenth of a unit before it at one of its holes.
    * mkopen=<path>: mkportal's windows alone, under the sky; mkopen2: with
    * the rooms they show not as deep */
   if (argc == 2 && (!strncmp(argv[1], "mkportal=", 9) || !strncmp(argv[1], "mkportals=", 10) || !strncmp(argv[1], "mkhorizon=", 10)
            || !strncmp(argv[1], "mkslope=", 8) || !strncmp(argv[1], "mkslab=", 7)
            || !strncmp(argv[1], "mkwater=", 8) || !strncmp(argv[1], "mkcrowd=", 8)
            || !strncmp(argv[1], "mkopen=", 7) || !strncmp(argv[1], "mkopen2=", 8)
            || !strncmp(argv[1], "mkhidden=", 9) || !strncmp(argv[1], "mkskies=", 8)
            || !strncmp(argv[1], "mkboxes=", 8) || !strncmp(argv[1], "mkboxes2=", 9) || !strncmp(argv[1], "mkboxes3=", 9)
            || !strncmp(argv[1], "mkstep=", 7) || !strncmp(argv[1], "mklow=", 6)
            || !strncmp(argv[1], "mktree=", 7) || !strncmp(argv[1], "mkledge=", 8)
            || !strncmp(argv[1], "mksunk=", 7) || !strncmp(argv[1], "mkvoid=", 7)
            || !strncmp(argv[1], "mkbars=", 7)))
   {
      int boxes = !strncmp(argv[1], "mkboxes", 7), low = !strncmp(argv[1], "mkboxes3", 8),
          box2 = low || !strncmp(argv[1], "mkboxes2", 8),
          step = !strncmp(argv[1], "mkstep", 6), tree = !strncmp(argv[1], "mktree", 6),
          ledge = !strncmp(argv[1], "mkledge", 7), sunk = !strncmp(argv[1], "mksunk", 6),
          hollow = !strncmp(argv[1], "mkvoid", 6), bars = !strncmp(argv[1], "mkbars", 6),
          five = tree || !strncmp(argv[1], "mklow", 5), skies = boxes || !strncmp(argv[1], "mkskies", 7),
          hid = skies || step || five || ledge || !strncmp(argv[1], "mkhidden", 8), hor = argv[1][2] == 'h' && !hid, slo = !strncmp(argv[1], "mkslope", 7), slab = !strncmp(argv[1], "mkslab", 6);
      int wet = sunk || !strncmp(argv[1], "mkwater", 7), crowd = !strncmp(argv[1], "mkcrowd", 7);
      int many = !strncmp(argv[1], "mkportals", 9), under = !strncmp(argv[1], "mkopen", 6);
      int deep = under && argv[1][6] == '2' ? 32 : 160;
      static const short hid_vert[18][2] = {
         {0, 0}, {0, 256}, {160, 256}, {96, 0}, {512, 256}, {512, 0},
         {8, 264}, {8, 400}, {120, 400}, {120, 264},
         {2048, 0}, {1800, 256}, {2700, 256}, {2208, 0},
         {100, 450}, {100, 500}, {190, 500}, {190, 450} };
      const int nv = hid ? 18 : 14, nl = hid ? 19 : 15, ns = hid ? 20 : hollow ? 18 : 16, nn = hid || hollow ? 4 : 3;
      static const short vert[14][2] = {
         {0, 0}, {0, 256}, {128, 256}, {128, 0}, {256, 256}, {256, 0},
         {1024, 0}, {1024, 256}, {1280, 256}, {1280, 0},
         {2048, 0}, {2048, 256}, {2304, 256}, {2304, 0} };
      /* a line: its ends and its sector; the third is the two-sided one */
      static const unsigned char line[19][3] = {
         {0, 1, 0}, {1, 2, 0}, {2, 3, 0}, {3, 0, 0},
         {2, 4, 1}, {4, 5, 1}, {5, 3, 1},
         {6, 7, 2}, {7, 8, 2}, {8, 9, 2}, {9, 6, 2},
         {10, 11, 3}, {11, 12, 3}, {12, 13, 3}, {13, 10, 3},
         {14, 15, 2}, {15, 16, 2}, {16, 17, 2}, {17, 14, 2} };
      /* a seg: where it starts, its partner, its line and its side */
      static const int seg[20][4] = {
         {0, -1, 0, 0}, {1, -1, 1, 0}, {2, 4, 2, 0}, {3, -1, 3, 0},
         {3, 2, 2, 1}, {2, -1, 4, 0}, {4, -1, 5, 0}, {5, -1, 6, 0},
         {6, -1, 7, 0}, {7, -1, 8, 0}, {8, -1, 9, 0}, {9, -1, 10, 0},
         {10, -1, 11, 0}, {11, -1, 12, 0}, {12, -1, 13, 0}, {13, -1, 14, 0},
         {14, -1, 15, 0}, {15, -1, 16, 0}, {16, -1, 17, 0}, {17, -1, 18, 0} };
      /* a node: the line that parts it, then top bottom left right of
       * its right and its left side, and the two children */
      static const int node[3][14] = {
         {128, 0, 0, 256,    256, 0, 128, 256,     256, 0, 0, 128,      -2, -1},
         {1664, 0, 0, 256,   256, 0, 2048, 2304,   256, 0, 1024, 1280,  -4, -3},
         {640, 0, 0, 256,    256, 0, 1024, 2304,   256, 0, 0, 256,       1, 0} };
      static const int hid_node[4][14] = {
         {0, 260, 128, 0,    256, 0, 0, 160,       500, 264, 8, 190,    -1, 2},
         {1664, 0, 0, 256,   256, 0, 1800, 2700,   256, 0, 96, 512,     -4, -2},
         {0, 425, 128, 0,    400, 264, 8, 120,     500, 450, 100, 190,  -3, -5},
         {96, 0, 64, 256,    256, 0, 96, 2700,     500, 0, 0, 190,       1, 0} };
      /* the second room without one of its walls, and that one by itself */
      static const int void_seg[18][4] = {
         {0, -1, 0, 0}, {1, -1, 1, 0}, {2, 4, 2, 0}, {3, -1, 3, 0},
         {3, 2, 2, 1}, {2, -1, -1, 0}, {4, -1, 5, 0}, {5, -1, 6, 0},
         {6, -1, 7, 0}, {7, -1, 8, 0}, {8, -1, 9, 0}, {9, -1, 10, 0},
         {10, -1, 11, 0}, {11, -1, 12, 0}, {12, -1, 13, 0}, {13, -1, 14, 0},
         {2, -1, 4, 0}, {4, -1, -1, 0} };
      static const int void_node[4][14] = {
         {128, 256, 128, 0,  256, 0, 128, 256,     256, 256, 128, 256,  -2, -5},
         {1664, 600, 0, 256, 856, 600, 2048, 2304, 856, 600, 1024, 1280, -4, -3},
         {128, 0, 0, 256,    256, 0, 128, 256,     256, 0, 0, 128,      0, -1},
         {640, 0, 0, 256,    856, 600, 1024, 2304, 256, 0, 0, 256,      1, 2} };
      static const char *const flat[4] = { "FLOOR4_8", "FLOOR4_8", "FLOOR5_2", "FLAT5_4" };
      static const char *const wall[4] = { "STARTAN2", "STARTAN2", "BROWN96", "STONE" };
      static const char *const names[4] = { "E1M1", "TEXTMAP", "ZNODES", "ENDMAP" };
      static const int thing[7][4] = {     /* x, y, type, tid */
         {32, 32, 1, 0}, {64, 128, 9077, 1}, {1088, 128, 9078, 1},
         {192, 128, 9077, 2}, {2240, 128, 9078, 2}, {1100, 200, 2035, 0},
         {1060, 40, 9083, 0} };
      static char map[524288];
      unsigned char nodes[640], dir[16];
      uint32_t len[4], pos = 12, v;
      int n = 0, k, m = 0;
      FILE *f = fopen(strchr(argv[1], '=') + 1, "wb");
      if (!f)
         return 2;
      m += sprintf(map + m, "namespace = \"%s\";\n", wet || crowd ? "doom" : "zdoom");
      for (k = 0; k < nv; k++)
         m += sprintf(map + m, "vertex { x = %d.%d; y = %d.0; }\n",
               hid ? hid_vert[k][0] : vert[k][0], bars && (k == 2 || k == 3) ? 1 : 0, hid ? hid_vert[k][1] : vert[k][1] + (hollow && k > 5 ? 600 : 0));
      for (k = 0; k < 4 && hid; k++)
         m += sprintf(map + m, "sector { heightfloor = %d; heightceiling = %d; "
               "texturefloor = \"%s\"; textureceiling = \"%s\"; lightlevel = %d; }\n",
               k == 2 ? 50 : k == 1 && step ? 56 : k == 1 && tree ? 1 : k == 1 && ledge ? 40 : 0, k < 2 && five ? tree ? 110 : 5 : k == 2 ? 120 : k == 1 && step ? 56 : k == 3 && skies ? 72 : k == 0 && low ? 60 : 128,
               k < 2 && step ? "F_SKY1" : flat[k],
               k < 2 || skies ? "F_SKY1" : "CEIL3_5", 255);
      for (k = 0; k < 4 && slab; k++)
         m += sprintf(map + m, "sector { heightfloor = %d; heightceiling = %d; "
               "texturefloor = \"%s\"; textureceiling = \"%s\"; lightlevel = %d;%s }\n",
               k < 2 ? 0 : k == 2 ? 72 : 16, k < 2 ? 128 : k == 2 ? 80 : 24, flat[k],
               k == 2 ? "FLAT5_4" : "CEIL3_5", k < 2 ? 160 : 224,
               k == 1 ? " id = 7;" : k == 2 ? " id = 8;" : " special = 65;");
      for (k = 0; k < 4 && wet; k++)
         m += sprintf(map + m, "sector { heightfloor = %d; heightceiling = %d; "
               "texturefloor = \"%s\"; textureceiling = \"%s\"; lightlevel = %d;%s }\n",
               k < 2 ? 0 : sunk ? 60 : 24, k == 1 ? 112 : 128, k == 2 ? "FWATER1" : flat[k],
               k == 2 ? sunk ? "F_SKY1" : "FLAT5_4" : "CEIL3_5", k < 2 ? 160 : 224,
               k < 2 ? " id = 7;" : k == 2 ? " id = 8;" : "");
      for (k = 0; k < 4 && !slab && !wet && !hid; k++)
         m += sprintf(map + m, "sector { heightfloor = %d; heightceiling = %d; "
               "texturefloor = \"%s\"; textureceiling = \"%s\"; lightlevel = %d;%s }\n",
               slo && k == 1 ? 40 : hollow && k == 1 ? 24 : k < 2 ? 0 : -deep, slo && k == 1 ? 104 : k < 2 || under ? 128 : 0, (k == 2 && hor) || (k == 1 && hollow) ? "NUKAGE1" : flat[k],
               under && k < 2 ? "F_SKY1" : "CEIL3_5", k < 2 ? 160 : 255,
               k == 1 && hor ? " id = 6;" : k < 2 ? " id = 5;" : "");
      for (k = 0; k < nl; k++)
         m += sprintf(map + m, "sidedef { sector = %d; texturemiddle = \"%s\";%s }\n",
               line[k][2], k == 2 ? bars ? "MIDGRATE" : "-" : wall[line[k][2]],
               k == 2 && (ledge || hollow) ? " texturebottom = \"BROWN96\"; texturetop = \"BROWN96\";" : "");
      m += sprintf(map + m, "sidedef { sector = 1; }\n");
      for (k = 0; k < nl; k++)
         m += sprintf(map + m, "linedef { v1 = %d; v2 = %d; sidefront = %d; %s%s }\n",
               line[k][0], line[k][1], k,
               k == 2 ? hid ? "sideback = 19; twosided = true;" : "sideback = 15; twosided = true;" : "blocking = true;",
               crowd || under || hollow || bars ? "" : step || five || ledge ? "" : hid ? k == 1 ? " id = 10; special = 156; arg0 = 11; arg3 = 1;"
                  : k == (skies ? 12 : 14) ? " id = 11; special = 156; arg0 = 10; arg3 = 1;" : k == 4 ? " special = 9;" : "" : wet ? k == 2 ? " special = 161; id = 8;" : k == 7 ? " special = 242; id = 7;" : ""
               : slab ? k == 2 ? " special = 20; arg0 = 8; arg1 = 8; arg2 = 24; playeruse = true; repeatspecial = true;"
                  : k == 7 ? " special = 160; arg0 = 7; arg1 = 1; arg3 = 255;"
                  : k == 11 ? " special = 160; arg0 = 7; arg1 = 3; arg3 = 128;" : ""
               : slo ? k == 2 ? " special = 181; arg0 = 1; arg1 = 1;" : ""
               : hor ? k == 5 ? " special = 9;"
                  : k == 7 ? " special = 57; arg0 = 5; arg1 = 4; arg2 = 0;"
                  : k == 11 ? " special = 57; arg0 = 6; arg1 = 3; arg2 = 0; arg4 = 96;" : ""
               /* a wall of the first room is a line portal onto a wall
                * of the last */
               : k == 4 ? " id = 10; special = 156; arg0 = 11; arg3 = 1;"
               : k == 12 ? " id = 11; special = 156; arg0 = 10; arg3 = 1;"
               : many && k == 5 ? " id = 12; special = 156; arg0 = 13; arg3 = 1;"
               : many && k == 13 ? " id = 13; special = 156; arg0 = 12; arg3 = 1;"
               : many && k == 1 ? " id = 14; special = 156; arg0 = 15; arg3 = 1;"
               : many && k == 14 ? " id = 15; special = 156; arg0 = 14; arg3 = 1;"
               /* and its ceiling a skybox portal: the camera stands in
                * the second room */
               : k == 7 ? " special = 57; arg0 = 5; arg1 = 2; arg2 = 1;" : "");
      for (k = 0; k < (hor || hid || slo || slab || wet || crowd || hollow || bars ? 1 : 7); k++)
         m += sprintf(map + m, "thing { x = %d.0; y = %d.0; angle = %d; type = %d; id = %d; "
               "skill1 = true; skill2 = true; skill3 = true; skill4 = true; "
               "skill5 = true; single = true; }\n",
               slab || wet || crowd ? 80 : bars ? 128 : thing[k][0],
               slab || wet || crowd ? 128 : bars ? 112 : thing[k][1], slab || wet || crowd || bars ? 0 : 45, thing[k][2], thing[k][3]);
      for (k = 0; k < 3 && tree; k++)
         m += sprintf(map + m, "thing { x = %d.0; y = %d.0; angle = 0; type = %d; "
               "skill1 = true; skill2 = true; skill3 = true; skill4 = true; "
               "skill5 = true; single = true; }\n", k == 2 ? 129 : k ? 48 : 150,
               k == 2 ? 142 : k ? 36 : 110, k == 2 ? 48 : k ? 62 : 54);
      for (k = 0; k < 2 && ledge; k++)
         m += sprintf(map + m, "thing { x = %d.0; y = %d.0; angle = 0; type = %d; "
               "skill1 = true; skill2 = true; skill3 = true; skill4 = true; "
               "skill5 = true; single = true; }\n", k ? 134 : 126, k ? 66 : 96, k ? 15 : 21);
      /* so many at once that the flash is a strong one */
      for (k = 0; k < 4 && step; k++)
         m += sprintf(map + m, "thing { x = 70.0; y = 70.0; angle = 0; type = 2014; "
               "skill1 = true; skill2 = true; skill3 = true; skill4 = true; "
               "skill5 = true; single = true; }\n");
      if (skies)
         m += sprintf(map + m, "thing { x = %d.0; y = %d.0; angle = 135; type = %d; "
               "skill1 = true; skill2 = true; skill3 = true; skill4 = true; "
               "skill5 = true; single = true; }\n", box2 ? 62 : 64, box2 ? 104 : 330, box2 ? 48 : 9080);
      for (k = 0; k < 2 && boxes; k++)
         m += sprintf(map + m, "thing { x = %d.0; y = %d.0; angle = 90; type = %d; id = %d; arg0 = %d; "
               "skill1 = true; skill2 = true; skill3 = true; skill4 = true; "
               "skill5 = true; single = true; }\n", k ? box2 ? 64 : 2128 : box2 ? 64 : 300,
               k && box2 ? 330 : 100,
               k ? 9080 : 9081, k ? 7 : 0, k ? 0 : 7);
      /* rows of them, none quite behind the last */
      for (k = 0; k < 2500 && crowd; k++)
      {
         static const int body[6] = { 20, 18, 21, 15, 10, 2035 };
         int at = k / 50 * 2400;
         m += sprintf(map + m, "thing { x = %d.%03d; y = %d.0; angle = %d; type = %d; "
               "skill1 = true; skill2 = true; skill3 = true; skill4 = true; "
               "skill5 = true; single = true; }\n",
               132 + at / 1000, at % 1000, 4 + k % 50 * 5, k * 45 % 360, body[k % 6]);
      }
#define P32(x) do { v = (uint32_t)(x); memcpy(nodes + n, &v, 4); n += 4; } while (0)
#define P16(x) do { uint16_t w16 = (uint16_t)(x); memcpy(nodes + n, &w16, 2); n += 2; } while (0)
      memcpy(nodes, "XGLN", 4); n = 4;
      P32(nv); P32(0);                /* the map's vertices, none added */
      P32((ns + 3) / 4);
      for (k = 0; k < ns; k += 4)
         P32(ns - k < 4 ? ns - k : 4);
      P32(ns);
      for (k = 0; k < ns; k++)
      {
         const int *sg = hollow ? void_seg[k] : seg[k];
         P32(sg[0]);
         P32(sg[1] < 0 ? 0xFFFFFFFFu : (uint32_t)sg[1]);
         P16(sg[2]);
         nodes[n++] = (unsigned char)sg[3];
      }
      P32(nn);
      for (k = 0; k < nn; k++)
      {
         const int *nd = hid ? hid_node[k] : hollow ? void_node[k] : node[k];
         int q;
         for (q = 0; q < 12; q++)
            P16(nd[q]);
         for (q = 12; q < 14; q++)
         {
            int to = nd[q];
            P32(to < 0 ? (0x80000000u | (uint32_t)(-to - 1)) : (uint32_t)to);
         }
      }
#undef P32
#undef P16
      len[0] = 0; len[1] = (uint32_t)m; len[2] = (uint32_t)n; len[3] = 0;
      fwrite("PWAD", 1, 4, f);
      v = 4;                        fwrite(&v, 4, 1, f);
      v = 12 + len[1] + len[2];     fwrite(&v, 4, 1, f);
      fwrite(map, 1, len[1], f);
      fwrite(nodes, 1, len[2], f);
      for (k = 0; k < 4; k++)
      {
         memset(dir, 0, sizeof(dir));
         memcpy(dir, &pos, 4);
         memcpy(dir + 4, &len[k], 4);
         strncpy((char *)dir + 8, names[k], 8);
         fwrite(dir, 1, sizeof(dir), f);
         pos += len[k];
      }
      fclose(f);
      return 0;
   }
   /* mkloft=<path>: five rooms in a row, in the first of which the player
    * stands: a lintel, and a step after it that is as high as all that is
    * seen under the lintel, so that the last room is not */
   if (argc == 2 && !strncmp(argv[1], "mkloft=", 7))
   {
      enum { ROOMS = 5 };
      static const int at[ROOMS + 1] = { 0, 110, 118, 140, 148, 200 };
      static const int low[ROOMS] = { 0, 0, 0, 100, 0 }, high[ROOMS] = { 128, 64, 128, 128, 128 };
      static char map[16384];
      unsigned char nodes[1024], dir[16];
      static const char *const names[4] = { "E1M1", "TEXTMAP", "ZNODES", "ENDMAP" };
      uint32_t len[4], pos = 12, v;
      int k, j, m = 0, n = 0;
      FILE *f = fopen(argv[1] + 7, "wb");
      if (!f)
         return 2;
      m += sprintf(map + m, "namespace = \"zdoom\";\n");
      /* two vertices for each place, the lower one first */
      for (k = 0; k <= ROOMS; k++)
         m += sprintf(map + m, "vertex { x = %d.0; y = 0.0; }\nvertex { x = %d.0; y = 96.0; }\n", at[k], at[k]);
      for (k = 0; k < ROOMS; k++)
         m += sprintf(map + m, "sector { heightfloor = %d; heightceiling = %d; texturefloor = \"FLOOR4_8\"; "
               "textureceiling = \"CEIL3_5\"; lightlevel = 192; }\n", low[k], high[k]);
      /* a room's north and south walls, then the lines between the rooms and
       * at the ends, each with its front to the west, and their other sides */
      for (k = 0; k < ROOMS; k++)
         for (j = 0; j < 2; j++)
            m += sprintf(map + m, "sidedef { sector = %d; texturemiddle = \"STARTAN2\"; }\n"
                  "linedef { v1 = %d; v2 = %d; sidefront = %d; blocking = true; }\n", k,
                  j ? k * 2 + 2 : k * 2 + 1, j ? k * 2 : k * 2 + 3, k * 2 + j);
      for (k = 1; k < ROOMS; k++)
         m += sprintf(map + m, "sidedef { sector = %d; texturetop = \"BROWN96\"; texturebottom = \"BROWN96\"; }\n"
               "sidedef { sector = %d; texturetop = \"BROWN96\"; texturebottom = \"BROWN96\"; }\n"
               "linedef { v1 = %d; v2 = %d; sidefront = %d; sideback = %d; twosided = true; }\n",
               k - 1, k, k * 2 + 1, k * 2, ROOMS * 2 + k * 2 - 2, ROOMS * 2 + k * 2 - 1);
      m += sprintf(map + m, "sidedef { sector = 0; texturemiddle = \"STARTAN2\"; }\n"
            "linedef { v1 = 0; v2 = 1; sidefront = %d; blocking = true; }\n"
            "sidedef { sector = %d; texturemiddle = \"STARTAN2\"; }\n"
            "linedef { v1 = %d; v2 = %d; sidefront = %d; blocking = true; }\n",
            ROOMS * 4 - 2, ROOMS - 1, ROOMS * 2 + 1, ROOMS * 2, ROOMS * 4 - 1);
      m += sprintf(map + m, "thing { x = 60.0; y = 48.0; angle = 0; type = 1; skill1 = true; skill2 = true; "
            "skill3 = true; skill4 = true; skill5 = true; single = true; }\n");
#define P32(x) do { v = (uint32_t)(x); memcpy(nodes + n, &v, 4); n += 4; } while (0)
#define P16(x) do { uint16_t w16 = (uint16_t)(x); memcpy(nodes + n, &w16, 2); n += 2; } while (0)
      memcpy(nodes, "XGLN", 4); n = 4;
      P32(ROOMS * 2 + 2); P32(0);
      P32(ROOMS);
      for (k = 0; k < ROOMS; k++)
         P32(4);
      P32(ROOMS * 4);
      /* round each room: west, north, east, south */
      for (k = 0; k < ROOMS; k++)
         for (j = 0; j < 4; j++)
         {
            static const int from[4] = { 0, 1, 3, 2 };
            const int two = j == 0 ? k > 0 : j == 2 ? k < ROOMS - 1 : 0;
            P32(k * 2 + from[j]);
            P32(!two ? 0xFFFFFFFFu : (uint32_t)(j ? k * 4 + 4 : k * 4 - 2));
            P16(j == 1 ? k * 2 : j == 3 ? k * 2 + 1
                  : two ? ROOMS * 2 + (j ? k : k - 1) : ROOMS * 3 - 1 + (j ? 1 : 0));
            nodes[n++] = (unsigned char)(j == 0 && two);
         }
      /* the last two rooms parted, then the one before from them, and on */
      P32(ROOMS - 1);
      for (k = ROOMS - 1; k > 0; k--)
      {
         P16(at[k]); P16(0); P16(0); P16(96);
         P16(96); P16(0); P16(at[k]); P16(at[ROOMS]);
         P16(96); P16(0); P16(at[k - 1]); P16(at[k]);
         P32(k == ROOMS - 1 ? 0x80000000u | (uint32_t)k : (uint32_t)(ROOMS - 2 - k));
         P32(0x80000000u | (uint32_t)(k - 1));
      }
#undef P32
#undef P16
      len[0] = 0; len[1] = (uint32_t)m; len[2] = (uint32_t)n; len[3] = 0;
      fwrite("PWAD", 1, 4, f);
      v = 4;                        fwrite(&v, 4, 1, f);
      v = 12 + len[1] + len[2];     fwrite(&v, 4, 1, f);
      fwrite(map, 1, len[1], f);
      fwrite(nodes, 1, len[2], f);
      for (k = 0; k < 4; k++)
      {
         memset(dir, 0, sizeof(dir));
         memcpy(dir, &pos, 4);
         memcpy(dir + 4, &len[k], 4);
         strncpy((char *)dir + 8, names[k], 8);
         fwrite(dir, 1, sizeof(dir), f);
         pos += len[k];
      }
      fclose(f);
      return 0;
   }
   if (argc < 3)
   {
      fprintf(stderr, "usage: hw_host <core> <content> [frames=N] [dump=a,b] [out=prefix] [option=value]\n");
      return 2;
   }
   for (i = 3; i < argc; i++)
   {
      if (!strncmp(argv[i], "frames=", 7))
         frames = (unsigned)atoi(argv[i] + 7);
      else if (!strncmp(argv[i], "out=", 4))
         out_prefix = argv[i] + 4;
      else if (!strncmp(argv[i], "random=", 7))
      {
         random_play      = 1;
         random_seed      = (unsigned)strtoul(argv[i] + 7, NULL, 0);
         random_inventory = getenv("RANDOM_PLAY_INVENTORY") != NULL;
         random_meddle    = getenv("RANDOM_PLAY_MEDDLE") != NULL;
      }
      else if (!strncmp(argv[i], "misses=", 7))
         misses_allowed = (unsigned)atoi(argv[i] + 7);
      else if (!strncmp(argv[i], "rows=", 5))
         rows_allowed = (unsigned)strtoul(argv[i] + 5, NULL, 10);
      else if (!strncmp(argv[i], "drawn=", 6))
         drawn_allowed = (unsigned)strtoul(argv[i] + 6, NULL, 10);
      else if ((!strncmp(argv[i], "load=", 5) || !strncmp(argv[i], "save=", 5)) && strrchr(argv[i], '@'))
      {
         char *at = strrchr(argv[i], '@');
         *at = 0;
         if (argv[i][0] == 'l')
         {
            load_path = argv[i] + 5;
            load_at   = (unsigned)atoi(at + 1);
         }
         else
         {
            save_path = argv[i] + 5;
            save_at   = (unsigned)atoi(at + 1);
         }
      }
      else if (!strncmp(argv[i], "again=", 6))
         again = atoi(argv[i] + 6);
      else if (!strncmp(argv[i], "made=", 5))
         made_allowed = (unsigned)strtoul(argv[i] + 5, NULL, 10);
      else if (!strncmp(argv[i], "texels=", 7))
         texels_allowed = strtoul(argv[i] + 7, NULL, 10);
      else if (!strncmp(argv[i], "kept=", 5))
         kept_wanted = (unsigned)strtoul(argv[i] + 5, NULL, 10);
      else if (!strncmp(argv[i], "held=", 5))
         held_wanted = (unsigned)strtoul(argv[i] + 5, NULL, 10);
#ifndef HOST_NO_GL
      else if (!strncmp(argv[i], "without=", 8))
         without = argv[i] + 8;
      else if (!strncmp(argv[i], "busy=", 5))
         sscanf(argv[i] + 5, "%u-%u", &busy_first, &busy_last);
#endif
      else if (!strcmp(argv[i], "driver=vulkan"))
         driver_vulkan = 1;
#ifdef HOST_METAL
      else if (!strcmp(argv[i], "driver=metal"))
         driver_metal = 1;
      else if (!strncmp(argv[i], "lose=", 5))
         lose_at = (unsigned)atoi(argv[i] + 5);
#endif
#ifdef HOST_DEKO3D
      else if (!strcmp(argv[i], "driver=deko3d"))
         driver_deko3d = 1;
      else if (!strncmp(argv[i], "lose=", 5))
         lose_at = (unsigned)atoi(argv[i] + 5);
#endif
      else if (!strncmp(argv[i], "against=", 8))
         against = argv[i] + 8;
      else if (!strncmp(argv[i], "bar=", 4))
         max_bar = (unsigned)strtoul(argv[i] + 4, NULL, 10);
      else if (!strncmp(argv[i], "far=", 4))
         max_far = (unsigned)strtoul(argv[i] + 4, NULL, 10);
      else if (!strncmp(argv[i], "hdr=", 4))
         want_hdr = atoi(argv[i] + 4);
      else if (!strncmp(argv[i], "shade=", 6))
         max_shade = (unsigned)strtoul(argv[i] + 6, NULL, 10);
      else if (!strncmp(argv[i], "line=", 5))
         max_line = (unsigned)strtoul(argv[i] + 5, NULL, 10);
      else if (!strncmp(argv[i], "solid=", 6))
         max_solid = (unsigned)strtoul(argv[i] + 6, NULL, 10);
      else if (!strncmp(argv[i], "holes=", 6))
         max_holes = (unsigned)strtoul(argv[i] + 6, NULL, 10);
      else if (!strncmp(argv[i], "upscale=", 8))
         sscanf(argv[i] + 8, "%ux%u", &up_w, &up_h);
      else if (!strncmp(argv[i], "press=", 6))
      {
         char *p = argv[i] + 6;
         while (*p && num_press < 64)
         {
            press_id[num_press] = (unsigned)strtoul(p, &p, 10);
            if (*p == '@')
               p++;
            press_at[num_press]  = (unsigned)strtoul(p, &p, 10);
            press_len[num_press] = 4;
            if (*p == '+')
               press_len[num_press] = (unsigned)strtoul(p + 1, &p, 10);
            num_press++;
            if (*p == ',')
               p++;
         }
      }
      else if (!strncmp(argv[i], "dump=", 5))
      {
         char *p = argv[i] + 5;
         while (*p && num_dumps < sizeof(dumps) / sizeof(dumps[0]))
         {
            dumps[num_dumps++] = (unsigned)strtoul(p, &p, 10);
            if (*p == ',')
               p++;
         }
      }
      else if (strchr(argv[i], '=') && num_vars < MAX_VARS)
      {
         var_key[num_vars] = argv[i];
         var_val[num_vars] = strchr(argv[i], '=') + 1;
         num_vars++;
      }
   }
   so = dlopen(argv[1], RTLD_NOW);
   if (!so)
   {
      fprintf(stderr, "%s\n", dlerror());
      return 2;
   }
#define S(n) *(void **)&core.n = dlsym(so, "retro_" #n)
   S(init); S(deinit); S(set_environment); S(set_video_refresh); S(set_audio_sample);
   S(set_audio_sample_batch); S(set_input_poll); S(set_input_state);
   S(get_system_av_info); S(load_game); S(unload_game); S(run);
   S(serialize_size); S(serialize); S(unserialize);
   S(set_controller_port_device);
#undef S
   core.set_environment(environment);
   core.set_video_refresh(video_refresh);
   core.set_audio_sample(audio_sample);
   core.set_audio_sample_batch(audio_batch);
   core.set_input_poll(input_poll);
   core.set_input_state(input_state);
   if (want_hdr)
      hdr_tables();
   core.init();
   memset(&info, 0, sizeof(info));
   info.path = argv[2];
   if (!core.load_game(&info))
   {
      fprintf(stderr, "hw_host: load_game failed\n");
      return 2;
   }
   core.get_system_av_info(&av);
   if (have_hw)
   {
#ifdef HOST_D3D
      if (!host_d3d_start(hw.context_type))
         return 2;
#else
#ifdef HOST_DEKO3D
      if (hw.context_type == RETRO_HW_CONTEXT_DEKO3D)
      {
         if (!host_dk_start(hw.bottom_left_origin))
            return 2;
      }
      else
#endif
#ifdef HOST_VULKAN
      if (hw.context_type == RETRO_HW_CONTEXT_VULKAN)
      {
         if (!host_vk_start())
            return 2;
      }
      else
#endif
#ifdef HOST_METAL
      if (hw.context_type == RETRO_HW_CONTEXT_METAL)
      {
         int up = host_mtl_start();
         if (up <= 0)
            return up ? 77 : 2;     /* 77: this machine has no Metal device */
      }
      else
#endif
#ifdef HOST_NO_GL
         return 2;
#else
      if (!gl_start(av.geometry.max_width, av.geometry.max_height))
         return 2;
#endif
#endif
      hw.context_reset();
   }
   for (frame_no = 0; frame_no < frames; frame_no++)
   {
#ifdef HOST_DEKO3D
      if (have_hw && frame_no == lose_at)
      {
         host_dk_leave();
         hw.context_destroy();
         if (!host_dk_stop() || !host_dk_start(hw.bottom_left_origin))
            rc = 3;
         hw.context_reset();
      }
      host_dk_draw(want_dump());
#endif
#ifdef HOST_METAL
      if (have_hw && frame_no == lose_at)
      {
         /* the video comes back on another device: with the same one a
          * core that keeps its context is told nothing */
         host_mtl_leave();
         hw.context_destroy();
         if (!host_mtl_stop() || host_mtl_start() <= 0)
            rc = 3;
         hw.context_reset();
      }
      host_mtl_draw(want_dump());
#endif
      /* before the first there is nothing to save */
      if (again && frame_no)
      {
         size_t size = core.serialize_size();
         void *state = malloc(size);
         int saved = state && core.serialize(state, size);
         rehearsal = 1;
         core.run();
         rehearsal = 0;
         if (!saved || !core.unserialize(state, size))
         {
            fprintf(stderr, "hw_host: frame %u: the state could not be %s\n",
                  frame_no, saved ? "loaded" : "saved");
            state_failed = 1;
         }
         free(state);
      }
      if (random_play && frame_no >= RANDOM_AT)
      {
         static void *state;
         static size_t state_size;
         if (frame_no == RANDOM_AT)
            core.set_controller_port_device(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2));
         if (random_meddle && RANDOM_IN_MENU(frame_no))
            random_menu(frame_no, &random_held, random_stick);
         else
            random_pad(frame_no, random_inventory, &random_held, random_stick);
         if (random_meddle && frame_no % 97 == 0)
         {
            random_change();
            random_told = 1;
         }
         /* its Quit Game: that is all, then */
         if (random_quit)
            break;
         if (frame_no > 600 && frame_no % 997 == 0)
         {
            state_size = core.serialize_size();
            free(state);
            state = malloc(state_size);
            if (!state || !core.serialize(state, state_size))
               state_failed = 1;
         }
         if (state && frame_no % 997 == 300 && !core.unserialize(state, state_size))
            state_failed = 1;
      }
      if (load_path && frame_no == load_at)
      {
         /* load=<file>@<frame>: a state as the core wrote it */
         FILE *f = fopen(load_path, "rb");
         static unsigned char state[8u << 20];
         size_t n = f ? fread(state, 1, sizeof(state), f) : 0;
         if (f)
            fclose(f);
         if (!n || !core.unserialize(state, n))
         {
            fprintf(stderr, "hw_host: %s did not load\n", load_path);
            state_failed = 1;
         }
      }
      if (save_path && frame_no == save_at)
      {
         /* save=<file>@<frame> */
         size_t n = core.serialize_size();
         void *state = malloc(n);
         FILE *f = fopen(save_path, "wb");
         if (!state || !f || !core.serialize(state, n) || fwrite(state, 1, n, f) != n)
            state_failed = 1;
         if (f)
            fclose(f);
         free(state);
      }
      core.run();
   }
#ifdef HOST_DEKO3D
   host_dk_leave();
#endif
#ifdef HOST_METAL
   if (have_hw)
      host_mtl_leave();
#endif
   if (have_hw && hw.context_destroy)
      hw.context_destroy();
   core.unload_game();
   core.deinit();
#ifdef HOST_D3D
   if (have_hw && !host_d3d_stop())
      rc = 3;
#else
#ifdef HOST_DEKO3D
   if (have_hw && hw.context_type == RETRO_HW_CONTEXT_DEKO3D && !host_dk_stop())
      rc = 3;
#endif
#ifdef HOST_METAL
   if (have_hw && hw.context_type == RETRO_HW_CONTEXT_METAL && !host_mtl_stop())
      rc = 3;
#endif
#ifndef HOST_NO_GL
   if (have_hw && hw.context_type != RETRO_HW_CONTEXT_VULKAN && gl_errors)
   {
      fprintf(stderr, "hw_host: %u GL errors\n", gl_errors);
      rc = 3;
   }
   if (busy_first != ~0u && (!busy_seen || busy_lost || busy_unflushed))
   {
      fprintf(stderr, "hw_host: fences looked at while busy %u, let go of unsignalled %u, looked at with no flush %u\n",
            busy_seen, busy_lost, busy_unflushed);
      rc = 3;
   }
#endif
#endif
#ifdef HOST_VULKAN
   if (have_hw && hw.context_type == RETRO_HW_CONTEXT_VULKAN && !host_vk_stop())
      rc = 3;
#endif
   if (have_hw && rows_allowed != ~0u
         && (!rows_frames || rows_sent / rows_frames > rows_allowed))
   {
      fprintf(stderr, "hw_host: %u rows of the 2D layer sent in %u frames (allowed %u a frame)\n",
            rows_sent, rows_frames, rows_allowed);
      rc = 3;
   }
   if (have_hw && drawn_allowed != ~0u
         && (!rows_frames || rows_drawn == ~0u || rows_drawn / rows_frames > drawn_allowed))
   {
      if (rows_drawn == ~0u)
         fprintf(stderr, "hw_host: the core did not say how many rows of the 2D layer it drew\n");
      else
         fprintf(stderr, "hw_host: %u rows of the 2D layer drawn in %u frames (allowed %u a frame)\n",
               rows_drawn, rows_frames, drawn_allowed);
      rc = 3;
   }
   if (levels_made > made_allowed)
   {
      fprintf(stderr, "hw_host: a level was made %u times, more than the %u it may\n",
            levels_made, made_allowed);
      rc = 3;
   }
   if (texels_allowed && (!texels || texels > texels_allowed))
   {
      fprintf(stderr, "hw_host: the textures take %lu KiB (wanted some, and at most %lu)\n",
            texels, texels_allowed);
      rc = 3;
   }
   if (held_wanted && (!lists || lists_held * 100u / lists < held_wanted))
   {
      fprintf(stderr, "hw_host: the 2D layer was held in %u of %u frames (wanted %u of 100)\n",
            lists_held, lists, held_wanted);
      rc = 3;
   }
   if (kept_drawn / (frames ? frames : 1) < kept_wanted)
   {
      fprintf(stderr, "hw_host: %u subsectors drawn from the store in %u frames (wanted %u a frame)\n",
            kept_drawn, frames, kept_wanted);
      rc = 3;
   }
   if (have_hw && misses_allowed != ~0u && saw_open_mesh)
   {
      fprintf(stderr, "hw_host: a level's floor mesh has open edges\n");
      rc = 3;
   }
   if (state_failed)
      rc = 3;
   if (measure_failed)
   {
      fprintf(stderr, "hw_host: a frame measured past its limit\n");
      rc = 3;
   }
   if (!have_hw && misses_allowed != ~0u)
   {
      fprintf(stderr, "hw_host: the core drew in software\n");
      rc = 3;
   }
   if (have_hw && misses_allowed != ~0u)
   {
      if (!saw_report)
      {
         fprintf(stderr, "hw_host: the core reported no draw-path counts\n");
         rc = 3;
      }
      else if (reported_misses > misses_allowed || reported_spills)
      {
         fprintf(stderr, "hw_host: textures made on the draw path %u (allowed %u), spills %u\n",
               reported_misses, misses_allowed, reported_spills);
         rc = 3;
      }
   }
#ifdef HOST_D3D
   /* Wine now and then kills a process it is taking Direct3D down in,
    * and the exit code goes with it: this ends it without that */
   fflush(NULL);
   TerminateProcess(GetCurrentProcess(), (UINT)rc);
#endif
   return rc;
}
