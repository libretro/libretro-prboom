/*
 * hw_main.c: a frame of a hardware renderer.
 *
 * The game draws as it always has, except that the 3D view is left to
 * this file: HW_RenderPlayerView marks the view's pixels in the software
 * screen as untouched and builds the scene as triangles, and
 * HW_FinishFrame lays the software screen - status bar, HUD, menus -
 * over it as one texture.  Vertices and indices are written
 * straight into the memory the renderer lends for the frame.
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "libretro.h"

#include "hw_local.h"

#include "../doomstat.h"
#include "../r_main.h"
#include "../r_state.h"
#include "../r_draw.h"
#include "../r_drawcmd.h"
#include "../r_rendermt.h"
#include "../v_video.h"
#include "../st_stuff.h"
#include "../vid_mode.h"
#include "../w_wad.h"
#include "../d_player.h"
#include "../config.h"
#include "../p_sectorportal.h"
#include "../p_lineportal.h"
#include "../p_ffloor.h"
#include "../p_slope.h"
#include "../u_voxel.h"
#include "../u_dynlight.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define HW_MAX_SLICES (HW_KEEP_CTX - 1)
#define HW_FAR  65536.0f
/* the software screen's "nothing drawn here" */
#define HW_KEY32 V_KEY32
#define HW_KEY16 V_KEY16

/* r_main.c, v_video.c */
void R_HWSetupFrame(player_t *player);
void R_HWFinishFrame(void);
extern fixed_t focallength;
int  V_GetPaletteIndex(void);
int  V_GetPaletteBlend(int *pal1, int *pal2, fixed_t *t);

int hw_active;
int hw_hdr;
const hw_backend_t *hw_be;
unsigned hw_caps;
unsigned hw_sources;
hw_view_t hw_view;
unsigned hw_stream_spills;
const struct retro_hw_render_upscaler_interface *hw_upscaler;
static int hw_upscaling;   /* the last frame's size was the upscaler's */

static enum hw_renderer renderer = HW_R_SOFTWARE;
static int context_up, level_pending, level_built, scene_ready;
static unsigned levels_made;
static int hw_scale = 1;
static unsigned cap_v, cap_i, cap_store;
static unsigned cap_things;     /* of cap_v, what is there for the things alone */
static hw_ctx_t ctx[HW_KEEP_CTX];     /* 0: things, sky, 2D */
static hw_prim_t *prim_store;
static const hw_prim_t **prim_sorted, **prim_merge;
static unsigned prim_cap;
static hw_batch_t *batches;
static unsigned batch_cap;
static hw_vertex_t *frame_v;
static unsigned *frame_i;
static int frame_started, frame_ok;
static hw_frame_t frame;
static unsigned overlay_tex, overlay_w, overlay_h;
static unsigned char *overlay_held;     /* the software screen's rows overlay_rgba was made of */
static unsigned overlay_bytes;
static unsigned char overlay_row[MAX_SCREENHEIGHT];   /* 0: not held, else HW_ROW_HELD, _DRAWN */
static uint32_t *overlay_rgba;     /* the texture's texels, bytes R,G,B,A */
/* a 16-bit pixel's channels as the bytes of a texel */
static uint32_t overlay_r5[32], overlay_g6[64], overlay_b5[32];
/* reported at unload: tests/hw_host holds plain play to a few rows a frame */
static unsigned overlay_rows_sent, overlay_rows_drawn, overlay_frames;
/* view rows the 2D layer drew on since they were last set to the key */
static unsigned char overlay_unkeyed[MAX_SCREENHEIGHT + 1];
/* The melt.  Its stills are the renderer's; what they are of is here. */
static unsigned still_w, still_h;  /* the size they were made for */
static int still_ok;               /* and whether they could be */
static int still_have;             /* bit 0, bit 1: which hold a picture */
static int still_start;            /* the first is what the next melt starts from */
static unsigned shown_w, shown_h;  /* the last frame handed over, 0: none */
static int grab_start, wipe_ending, wipe_cut;
static const int *wipe_y;
static int wipe_n, wipe_layer, wipe_last;
static float prev_vp[16];
static int have_prev, reset_pending = 1;
static unsigned frame_count;
static unsigned jitter_phase = 8;

enum hw_renderer HW_Renderer(void) { return renderer; }

const hw_backend_t *HW_Select(enum hw_renderer r)
{
   renderer = r;
   hw_be    = NULL;
   switch (r)
   {
      case HW_R_GL1: case HW_R_ARB2: case HW_R_ES2: case HW_R_ES3: case HW_R_ES31:
#ifdef HAVE_HW_GL
         hw_be = &hw_backend_gl;
#endif
         break;
      case HW_R_VULKAN:
#ifdef HAVE_HW_VULKAN
         hw_be = &hw_backend_vk;
#endif
         break;
      case HW_R_D3D9:
#ifdef HAVE_HW_D3D9
         hw_be = &hw_backend_d3d9;
#endif
         break;
      case HW_R_D3D11:
#ifdef HAVE_HW_D3D11
         hw_be = &hw_backend_d3d11;
#endif
         break;
      case HW_R_D3D12:
#ifdef HAVE_HW_D3D12
         hw_be = &hw_backend_d3d12;
#endif
         break;
      case HW_R_DEKO3D:
#ifdef HAVE_HW_DEKO3D
         hw_be = &hw_backend_deko3d;
#endif
         break;
      case HW_R_METAL:
#ifdef HAVE_HW_METAL
         hw_be = &hw_backend_metal;
#endif
         break;
      default:
         break;
   }
   if (!hw_be)
      renderer = HW_R_SOFTWARE;
   hw_active = 0;
   return hw_be;
}

int HW_Upscaling(void)
{
   return hw_upscaling;
}

void HW_SetScale(int scale)
{
   hw_scale = scale < 1 ? 1 : scale > 16 ? 16 : scale;
}

void HW_Reset(void) { reset_pending = 1; }

/* Doom's light: sixteen sector levels, each falling off with distance
 * through the 32 colormaps */
float HW_LightFactor(int light, float dist)
{
   float level;
   if (dist < 1.0f)
      dist = 1.0f;
   if (light < 0)   light = 0;
   light = (light + 3) & ~3;
   if (light > 255) light = 255;
   level = 60.5f - (float)light * 0.25f - 1280.0f / dist;
   if (level < 0.0f)  level = 0.0f;
   if (level > 31.0f) level = 31.0f;
   return 1.0f - level * (1.0f / 32.0f);
}

hw_vertex_t *HW_Alloc(hw_ctx_t *c, unsigned texref, int state, int view,
      unsigned nverts, float order)
{
   hw_prim_t *p;
   hw_vertex_t *v;
   if (c->keeping)
   {
      hw_kprim_t *k;
      if (c->vcount + nverts > c->vcap || c->nkp == c->kpcap || nverts >= HW_QUADS)
      {
         c->keep_failed = 1;
         return NULL;
      }
      k = &c->kp[c->nkp++];
      *k = c->face;
      k->texref = texref;
      k->first  = c->vbase + c->vcount;
      k->count  = (unsigned short)nverts;
      k->state  = (unsigned char)state;
      v = c->v + c->vcount;
      c->vcount += nverts;
      return v;
   }
   if (c->vcount + nverts > c->vcap || c->nprims == c->pcap || nverts >= HW_QUADS)
   {
      c->spills++;
      return NULL;
   }
   p = &c->prims[c->nprims++];
   p->texref = texref;
   p->first  = c->vbase + c->vcount;
   p->count  = (unsigned short)nverts;
   p->state  = (unsigned char)state;
   p->view   = (unsigned char)view;
   p->order  = order;
   v = c->v + c->vcount;
   c->vcount += nverts;
   return v;
}

/* --- capacity: an event ------------------------------------------------ */

static int hw_set_capacity(unsigned nv, unsigned nstore)
{
   unsigned ni = nv * 3u;
   if (nv == cap_v && nstore == cap_store && prim_store)
      return 1;
   if (!hw_be->set_capacity(nv, ni, nstore))
      return 0;
   cap_v = nv;
   cap_store = nstore;
   cap_i = ni;
   free(prim_store);
   free((void *)prim_sorted);
   free((void *)prim_merge);
   free(batches);
   prim_cap    = nv / 3;
   prim_store  = (hw_prim_t *)malloc(sizeof(hw_prim_t) * prim_cap);
   prim_sorted = (const hw_prim_t **)malloc(sizeof(hw_prim_t *) * prim_cap);
   prim_merge  = (const hw_prim_t **)malloc(sizeof(hw_prim_t *) * prim_cap);
   batch_cap   = prim_cap;
   batches     = (hw_batch_t *)malloc(sizeof(hw_batch_t) * batch_cap);
   return prim_store && prim_sorted && prim_merge && batches;
}

/* What is half over the scene, by pixel of the software screen: how solid,
 * and the colour the pixel had for it.  With another there now something
 * else was drawn since, and that is solid. */
static uint32_t *overlay_cover;
static int cover_wanted;
static unsigned char cover_row[MAX_SCREENHEIGHT + 1];    /* there are some on the row */
static unsigned char cover_look[MAX_SCREENHEIGHT + 1];   /* its texels are to be made again */

static void hw_cover_make(void)
{
   free(overlay_cover);
   overlay_cover = NULL;
   memset(cover_row, 0, sizeof(cover_row));
   if (cover_wanted && overlay_w && overlay_h)
      overlay_cover = (uint32_t *)calloc((size_t)overlay_w * overlay_h, sizeof(uint32_t));
}

void HW_BlendRoom(void)
{
   if (cover_wanted)
      return;
   cover_wanted = 1;
   hw_cover_make();
}

static void hw_overlay_free(void)
{
   free(overlay_cover);
   overlay_cover = NULL;
   free(overlay_rgba);
   free(overlay_held);
   overlay_held = NULL;
   overlay_rgba = NULL;
   overlay_tex  = 0;
   overlay_w = overlay_h = 0;
}

void HW_LevelLoaded(void)
{
   unsigned nv;
   if (!hw_be)
      return;
   if (!context_up)
   {
      level_pending = 1;
      return;
   }
   level_pending = 0;
   HW_TexLevel();
   /* HW_TexLevel may have dropped every texture */
   overlay_tex = 0;
   HW_SceneLevel();
   if (hw_mesh_open)
      hw_log("prboom: floor mesh: %d open edges\n", hw_mesh_open);
   nv = (unsigned)numsegs * 16u + (unsigned)numsubsectors * 12u + 131072u;
   if (nv > 4u * 1024u * 1024u)
      nv = 4u * 1024u * 1024u;
   /* a sprite is six quads or so where it reaches into the floor */
   cap_things = HW_LevelThings() * 24u;
   if (cap_things > 2u * 1024u * 1024u)
      cap_things = 2u * 1024u * 1024u;
   nv += cap_things;
   hw_set_capacity(nv, (hw_caps & HW_CAP_STORE) ? HW_KeepSize() : 0);
   reset_pending = 1;
   level_built   = 1;
   levels_made++;
}

/* All that was made of the level is of what does not change in play, or is
 * held against what it was made of before it is drawn: a state, which starts
 * its level each time, finds it as it is. */
void HW_LevelAgain(void)
{
   if (!hw_be || !context_up || level_pending || !level_built)
   {
      HW_LevelLoaded();
      return;
   }
   HW_SceneAgain();
   reset_pending = 1;
}

int HW_CanHDR(void)
{
   switch (HW_Renderer())
   {
      case HW_R_VULKAN:
      case HW_R_D3D11:
      case HW_R_D3D12:
      case HW_R_METAL:
         return 1;
#ifdef HAVE_HW_GL
      case HW_R_ES3:
      case HW_R_ES31:
         return !hw_gl_is_gles;     /* half floats to draw into are a matter of extensions there */
#endif
      default:
         break;
   }
   return 0;
}

/* What the software renderer's surface holds while the frontend takes
 * HDR10: 24-bit colour as the renderer's 2D layer, and the frames
 * themselves should it have to draw them after all. */
static void hw_surface(int frames)
{
   int mode = frames ? VID_MODEHDR10 : VID_MODE8888;
   if (!hw_hdr || vid_mode == mode)
      return;
   vid_mode = mode;
   if (frames)
      VID_BuildHDRTables();
   if (W_CheckNumForName("PLAYPAL") >= 0)
      V_UpdateTrueColorPalette();
}

void HW_ContextReset(void)
{
   if (!hw_be)
      return;
   hw_upscaler = NULL;
   if (!hw_be->init())
   {
      hw_log("prboom: the %s renderer could not start\n", hw_be->name);
      context_up = 0;
      hw_active  = 0;
      hw_surface(1);
      V_PaletteRefresh();
      ST_Redraw();
      return;
   }
   context_up  = 1;
   level_built = 0;
   hw_active   = 1;
   hw_surface(0);
   still_w = still_h = 0;
   still_have = still_start = wipe_cut = 0;
   shown_w = shown_h = 0;
   /* the palette's flashes are this renderer's now, and the bar drawn
    * with one baked in is drawn again */
   V_PaletteRefresh();
   ST_Redraw();
   hw_caps    = hw_be->caps | (hw_be->get_caps ? hw_be->get_caps() : 0);
   cap_v = 0;
   hw_overlay_free();
   HW_TexInit();
   cap_things = 0;
   hw_set_capacity(131072u, 0);
   hw_sources = (hw_caps & HW_CAP_LIGHT2) ? 2 : (hw_caps & HW_CAP_LIGHT4) ? 4 : HW_SOURCES;
   if ((hw_caps & HW_CAP_UPSCALER) && hw_environ)
   {
      const struct retro_hw_render_upscaler_interface *up = NULL;
      if (hw_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, &up) && up
            && up->interface_version >= 1)
         hw_upscaler = up;
   }
   if (gamestate == GS_LEVEL && numsubsectors > 0)
      HW_LevelLoaded();
   reset_pending = 1;
}

void HW_ContextDestroy(void)
{
   if (hw_be && context_up)
      hw_be->deinit();
   context_up  = 0;
   hw_upscaler = NULL;
   hw_upscaling = 0;
   hw_overlay_free();
   cap_v = 0;
   if (gamestate == GS_LEVEL)
      level_pending = 1;
}

void HW_Shutdown(void)
{
   if (hw_be && (hw_tex_misses || hw_stream_spills))
      hw_log("prboom: %s renderer: textures made on the draw path %u, stream spills %u\n",
            hw_be->name, hw_tex_misses, hw_stream_spills);
   else if (hw_be)
      hw_log("prboom: %s renderer: textures made on the draw path 0, stream spills 0\n",
            hw_be->name);
   if (hw_be)
      hw_log("prboom: sprites: %u sets at once, %u times one was full\n", hw_sprite_sets, hw_sprite_full);
   if (hw_be && (hw_caps & HW_CAP_STORE))
      hw_log("prboom: store: %u subsectors drawn from it, %u made for it\n",
            hw_keep_drawn, hw_keep_made);
   if (hw_be)
   {
      hw_log("prboom: levels: %u made\n", levels_made);
      hw_log("prboom: texels: %lu KiB\n", HW_TexBytes() >> 10);
   }
   levels_made = 0;
   if (hw_be)
      hw_log("prboom: 2D layer: %u rows sent in %u frames, %u rows drawn\n",
            overlay_rows_sent, overlay_frames, overlay_rows_drawn);
   if (hw_be && v_list_frames)
      hw_log("prboom: 2D lists: %u frames, %u of them held\n", v_list_frames, v_list_held);
   v_list_frames = v_list_held = 0;
   HW_ContextDestroy();
   HW_SceneFree();
   level_built = 0;
   HW_TexFree();
   free(prim_store);            prim_store = NULL;
   free((void *)prim_sorted);   prim_sorted = NULL;
   free((void *)prim_merge);    prim_merge = NULL;
   free(batches);               batches = NULL;
   level_pending = 0;
   hw_active = 0;
}

/* --- matrices, column-major -------------------------------------------- */

static void mat_mul(float *out, const float *a, const float *b)
{
   float r[16];
   int c, row, k;
   for (c = 0; c < 4; c++)
      for (row = 0; row < 4; row++)
      {
         float s = 0.0f;
         for (k = 0; k < 4; k++)
            s += a[k * 4 + row] * b[c * 4 + k];
         r[c * 4 + row] = s;
      }
   memcpy(out, r, sizeof(r));
}

static int mat_invert(float *out, const float *m)
{
   double a[4][8];
   int i, j, k;
   for (i = 0; i < 4; i++)
      for (j = 0; j < 4; j++)
      {
         a[i][j]     = m[j * 4 + i];
         a[i][j + 4] = i == j ? 1.0 : 0.0;
      }
   for (i = 0; i < 4; i++)
   {
      int piv = i;
      double d;
      for (k = i + 1; k < 4; k++)
         if (fabs(a[k][i]) > fabs(a[piv][i]))
            piv = k;
      if (fabs(a[piv][i]) < 1e-12)
         return 0;
      if (piv != i)
         for (j = 0; j < 8; j++)
         {
            double t = a[i][j]; a[i][j] = a[piv][j]; a[piv][j] = t;
         }
      d = a[i][i];
      for (j = 0; j < 8; j++)
         a[i][j] /= d;
      for (k = 0; k < 4; k++)
         if (k != i)
         {
            double f = a[k][i];
            for (j = 0; j < 8; j++)
               a[k][j] -= f * a[i][j];
         }
   }
   for (i = 0; i < 4; i++)
      for (j = 0; j < 4; j++)
         out[j * 4 + i] = (float)a[i][j + 4];
   return 1;
}

/* The near plane, HW_VIEW_NEAR off but where a floor or a ceiling is as
 * close to the eye: there it would cut a hole in it at the screen's edge.
 * What is at h over or under the eye is no nearer than half of that along
 * the view, even in the corners of a wide one. */
#define HW_VIEW_NEAREST 0.25f
static float view_near = HW_VIEW_NEAR;

static float hw_near_plane(fixed_t height, float at)
{
   float h = 0.5f * (float)fabs(HW_F(height) - hw_view.z);
   return h < at ? h : at;
}

static void hw_set_near(const mobj_t *mo)
{
   const sector_t *sec = R_PointInSubsector(viewx, viewy)->sector;
   const ffloor_t *ff;
   float at = HW_VIEW_NEAR;
   at = hw_near_plane(P_FloorZAtPoint(sec, viewx, viewy), at);
   at = hw_near_plane(P_CeilingZAtPoint(sec, viewx, viewy), at);
   if (mo)
   {
      at = hw_near_plane(mo->floorz, at);
      at = hw_near_plane(mo->ceilingz, at);
   }
   if (sec->heightsec != -1)
   {
      at = hw_near_plane(sectors[sec->heightsec].floorheight, at);
      at = hw_near_plane(sectors[sec->heightsec].ceilingheight, at);
   }
   for (ff = sec->ffloors; ff; ff = ff->next)
   {
      at = hw_near_plane(ff->model->floorheight, at);
      at = hw_near_plane(ff->model->ceilingheight, at);
   }
   view_near = at < HW_VIEW_NEAREST ? HW_VIEW_NEAREST : at;
}

/* world to clip, with a sub-pixel shift of (jx, jy) pixels */
static void hw_view_matrix(float *m, float jx, float jy, float vw, float vh)
{
   const hw_view_t *v = &hw_view;
   float cp = (float)cos(v->pitch), sp = (float)sin(v->pitch);
   float cy = (float)cos(v->yaw),   sy = (float)sin(v->yaw);
   float f[3], r[3], u[3], row[4][4];
   float ysign = (hw_caps & HW_CAP_CLIP_Y_DOWN) ? -1.0f : 1.0f;
   float a, b;
   int i;

   f[0] = cp * cy; f[1] = cp * sy; f[2] = sp;
   r[0] = sy;      r[1] = -cy;     r[2] = 0.0f;
   u[0] = -sp * cy; u[1] = -sp * sy; u[2] = cp;
   if (hw_caps & HW_CAP_DEPTH_ZERO_ONE)
   {
      a = HW_FAR / (HW_FAR - view_near);
      b = -HW_FAR * view_near / (HW_FAR - view_near);
   }
   else
   {
      a = (HW_FAR + view_near) / (HW_FAR - view_near);
      b = -2.0f * HW_FAR * view_near / (HW_FAR - view_near);
   }
   for (i = 0; i < 3; i++)
   {
      row[0][i] = r[i] / v->tan_h;
      row[1][i] = ysign * u[i] / v->tan_v;
      row[2][i] = a * f[i];
      row[3][i] = f[i];
   }
   row[0][3] = -(r[0] * v->x + r[1] * v->y + r[2] * v->z) / v->tan_h;
   row[1][3] = -ysign * (u[0] * v->x + u[1] * v->y + u[2] * v->z) / v->tan_v;
   row[3][3] = -(f[0] * v->x + f[1] * v->y + f[2] * v->z);
   row[2][3] = a * row[3][3] + b;
   /* the shift, in clip space: +y of the image is down */
   for (i = 0; i < 4; i++)
   {
      row[0][i] += row[3][i] * (2.0f * jx / vw);
      row[1][i] += row[3][i] * (-ysign * 2.0f * jy / vh);
   }
   for (i = 0; i < 4; i++)
   {
      m[i * 4 + 0] = row[0][i];
      m[i * 4 + 1] = row[1][i];
      m[i * 4 + 2] = row[2][i];
      m[i * 4 + 3] = row[3][i];
   }
}

/* squeezes a matrix's depth into part of the range: z' = a * z + b * w */
static void mat_depth_range(float *m, float a, float b)
{
   int c;
   for (c = 0; c < 4; c++)
      m[c * 4 + 2] = a * m[c * 4 + 2] + b * m[c * 4 + 3];
}

#define HW_SKY_DEPTH (1.0f / 16.0f)   /* the far end of the depth range, for the skybox scene */
#define HW_PORTAL_DEPTH (1.0f / 4.0f) /* and when portals' scenes share it */

/* a transform's depth, 0 to 1 of the window's range, into lo to hi of it */
static void hw_depth_slice(float *m, float lo, float hi)
{
   if (hw_caps & HW_CAP_DEPTH_ZERO_ONE)
      mat_depth_range(m, hi - lo, lo);
   else
      mat_depth_range(m, hi - lo, lo + hi - 1.0f);
}

static void hw_ortho(float *m, float w, float h)
{
   float ysign = (hw_caps & HW_CAP_CLIP_Y_DOWN) ? 1.0f : -1.0f;
   memset(m, 0, sizeof(float) * 16);
   m[0]  = 2.0f / w;
   m[5]  = ysign * 2.0f / h;
   m[10] = 0.0f;
   m[12] = -1.0f;
   m[13] = -ysign;
   m[14] = 0.5f;
   m[15] = 1.0f;
}

static float hw_halton(unsigned i, unsigned base)
{
   float f = 1.0f, r = 0.0f;
   while (i)
   {
      f /= (float)base;
      r += f * (float)(i % base);
      i /= base;
   }
   return r;
}

/* --- the frame --------------------------------------------------------- */

static void hw_frame_start(void)
{
   unsigned w = (unsigned)(SCREENWIDTH * hw_scale);
   unsigned h = (unsigned)(SCREENHEIGHT * hw_scale);
   unsigned i, slices, per;

   if (frame_started)
      return;
   frame_started = 1;
   frame_ok = 0;
   memset(&frame, 0, sizeof(frame));
   if (!context_up || !hw_be || !prim_store || !prim_sorted || !prim_merge || !batches)
      return;
   if (level_pending && gamestate == GS_LEVEL)
      HW_LevelLoaded();

   hw_upscaling = 0;
   if (hw_upscaler)
   {
      struct retro_hw_upscaler_request req;
      memset(&req, 0, sizeof(req));
      if (hw_upscaler->get_request(hw_upscaler->handle, &req)
            && req.render_width && req.render_height)
      {
         float ratio = (float)req.output_width / (float)req.render_width;
         w = req.render_width;
         h = req.render_height;
         frame.upscale = 1;
         hw_upscaling  = 1;
         /* a longer jitter sequence the further the output is from the
          * render size, as parallel-dc does: 8 * ratio^2, 8 to 64 */
         jitter_phase = (unsigned)ceil(8.0f * ratio * ratio);
         if (jitter_phase < 8)  jitter_phase = 8;
         if (jitter_phase > 64) jitter_phase = 64;
      }
   }
   /* the stills are the frame's size; not touched while they are melted
    * between */
   if ((still_w != w || still_h != h) && !wipe_y && !wipe_ending)
   {
      still_ok = hw_be->set_stills(w, h);
      still_w  = w;
      still_h  = h;
      still_have = still_start = 0;
   }
   if (!hw_be->frame_begin(w, h, &frame_v, &frame_i))
      return;
   frame.width  = w;
   frame.height = h;
   frame_ok = 1;

   /* the streams, shared out: a quarter to the main thread's things, sky
    * and 2D, the rest to the slices that build walls and planes */
   slices = (unsigned)R_GetRenderThreads();
   if (slices < 1) slices = 1;
   if (slices > HW_MAX_SLICES) slices = HW_MAX_SLICES;
   ctx[0].v = frame_v;
   ctx[0].vbase = 0;
   ctx[0].vcap  = (cap_v - cap_things) / 4 + cap_things;
   ctx[0].prims = prim_store;
   ctx[0].pcap  = ctx[0].vcap / 3;
   per = (cap_v - ctx[0].vcap) / slices;
   for (i = 1; i <= slices; i++)
   {
      ctx[i].vbase = ctx[0].vcap + (i - 1) * per;
      ctx[i].v     = frame_v + ctx[i].vbase;
      ctx[i].vcap  = per;
      ctx[i].prims = prim_store + ctx[0].pcap + (i - 1) * ((prim_cap - ctx[0].pcap) / slices);
      ctx[i].pcap  = (prim_cap - ctx[0].pcap) / slices;
   }
   for (i = 0; i <= HW_MAX_SLICES; i++)
   {
      ctx[i].vcount = 0;
      ctx[i].nprims = 0;
      ctx[i].nsets  = 0;
      ctx[i].spills = 0;
      ctx[i].seq    = 0.0f;
      ctx[i].view   = HW_VIEW_3D;
   }
   scene_ready = 0;
}

typedef struct hw_job
{
   int index, count;
} hw_job_t;

static int sky_scenes;     /* the frame's portals that are skyboxes of some sectors */

/* The sky behind the view and its skybox: under all there is, or over the
 * scenes there are before it. */
static void hw_view_sky(int skies, float depth)
{
   if (skies)
      HW_SceneSkyBehind(&ctx[0], HW_PORTAL_VIEWS, 1, 0, depth, (float)frame.vp_w, (float)frame.vp_h);
   else
      HW_SceneSky(&ctx[0], 0.0f, 0.0f, (float)frame.vp_w, (float)frame.vp_h);
}

static void hw_job_run(void *arg)
{
   const hw_job_t *job = (const hw_job_t *)arg;
   HW_SceneSubsectors(&ctx[1 + job->index], job->index, hw_num_vis_subs, job->count);
}

/* a row of the software screen, or the start of it, to "see the scene" */
static void hw_key_row(int y, int w)
{
   static uint32_t key[MAX_SCREENWIDTH];
   static int key_bytes;
   if (key_bytes != vid_pixelbytes)
   {
      int x;
      key_bytes = vid_pixelbytes;
      for (x = 0; x < MAX_SCREENWIDTH; x++)
         key[x] = key_bytes == 2 ? HW_KEY16 << 16 | HW_KEY16 : HW_KEY32;
   }
   if (cover_row[y])
   {
      cover_row[y]  = 0;
      cover_look[y] = 1;
      if (overlay_cover)
         memset(overlay_cover + (size_t)y * overlay_w, 0, overlay_w * sizeof(uint32_t));
   }
   overlay_unkeyed[y] = 0;
   v_row_marks[y]     = 1;
   memcpy(screens[0].data + (size_t)y * SCREENPITCH, key, (size_t)w * key_bytes);
}

/* the pixels there belong to the scene: rows something was drawn on
 * since they were last cleared go back to the key.  A frame that was
 * not drawn had its rows marked and never looked at. */
void HW_KeyArea(int w, int h)
{
   int y;
   for (y = 0; y < h && y < hw_held_from && y < MAX_SCREENHEIGHT; y++)
   {
      if (!overlay_unkeyed[y] && !v_row_marks[y])
         continue;
      hw_key_row(y, w);
   }
}

void HW_RenderPlayerView(player_t *player)
{
   float sx, sy, jx = 0.0f, jy = 0.0f, unjit[16];
   fixed_t sky_x = 0, sky_y = 0, sky_z = 0;
   unsigned sky_angle = 0;
   int has_sky, num_portals, num_skies, back_n;
   float back_depth, back_slice;
   static int portals_was;
   hw_portal_cam_t portal_cam[HW_PORTAL_VIEWS];
   static int sky_was;
   int slices, threads, i;
   hw_job_t jobs[HW_MAX_SLICES];

   R_HWSetupFrame(player);

   if (!V_ListKey(viewwidth, viewheight))
      HW_KeyArea(viewwidth, viewheight);

   hw_frame_start();
   if (!frame_ok || level_pending)
   {
      R_HWFinishFrame();
      return;
   }

   hw_view.x = HW_F(viewx);
   hw_view.y = HW_F(viewy);
   hw_view.z = HW_F(viewz);
   hw_view.yaw   = (float)((double)viewangle * (2.0 * M_PI / 4294967296.0));
   hw_view.pitch = -(float)((double)(int)viewpitch * (2.0 * M_PI / 4294967296.0));
   hw_view.tan_h = (float)centerx / HW_F(focallength);
   hw_view.tan_v = ((float)viewheight * 0.5f) / HW_F(projectiony);
   hw_set_near(player ? player->mo : NULL);
   hw_view.fx = (float)cos(hw_view.yaw);
   hw_view.fy = (float)sin(hw_view.yaw);
   hw_view.fz = 0.0f;
   hw_view.rx = (float)sin(hw_view.yaw);
   hw_view.ry = -(float)cos(hw_view.yaw);
   frame.lightplane[HW_VIEW_3D][0] = hw_view.fx;
   frame.lightplane[HW_VIEW_3D][1] = hw_view.fy;
   frame.lightplane[HW_VIEW_3D][2] = 0.0f;
   frame.lightplane[HW_VIEW_3D][3] = -(hw_view.fx * hw_view.x + hw_view.fy * hw_view.y);
   hw_view.fullbright = fixedcolormap != NULL;
   hw_view.bake = (hw_caps & HW_CAP_VERTEX_LIGHT) != 0;
   /* a gun's flash lights everything alike: the renderer's to add, where
    * it does light */
   hw_view.extralight = hw_view.bake ? extralight : 0;
   hw_view.flash      = hw_view.bake ? 0 : extralight << 4;
   frame.light[2]     = (float)hw_view.flash;
   memset(frame.lightplane[HW_VIEW_2D], 0, sizeof(frame.lightplane[0]));
   frame.lightplane[HW_VIEW_2D][3] = HW_PSP_AHEAD;
   frame.map = HW_TexMap();
   /* a Boom colormap the view is in (deep water, a tinted sector) */
   hw_view.cm[0] = hw_view.cm[1] = hw_view.cm[2] = 255;
   if (!HW_MapAt(fullcolormap, fixedcolormap, frame.light)
         && !fixedcolormap && fullcolormap && colormaps && fullcolormap != colormaps[0])
      HW_ColormapTint(fullcolormap, hw_view.cm);
   {
      float at[2];
      /* the sky keeps out of invulnerability, as in Doom */
      HW_MapAt(fullcolormap, comp[comp_skymap] ? NULL : fixedcolormap, at);
      frame.light_sky = at[0];
   }

   sx = (float)frame.width  / (float)SCREENWIDTH;
   sy = (float)frame.height / (float)SCREENHEIGHT;
   frame.vp_x = 0;
   frame.vp_y = 0;
   frame.vp_w = (int)((float)viewwidth * sx + 0.5f);
   frame.vp_h = (int)((float)viewheight * sy + 0.5f);

   if (frame.upscale)
   {
      unsigned n = frame_count % jitter_phase;
      jx = hw_halton(n, 2) - 0.5f;
      jy = hw_halton(n, 3) - 0.5f;
   }
   hw_view_matrix(unjit, 0.0f, 0.0f, (float)frame.vp_w, (float)frame.vp_h);
   hw_view_matrix(frame.mvp[HW_VIEW_3D], jx, jy, (float)frame.vp_w, (float)frame.vp_h);
   frame.jitter_x = jx;
   frame.jitter_y = jy;
   {
      /* a teleport is a cut: nothing of the last frame is where it was */
      static float px, py, pz;
      float dx = hw_view.x - px, dy = hw_view.y - py, dz = hw_view.z - pz;
      if (dx * dx + dy * dy + dz * dz > 96.0f * 96.0f)
         reset_pending = 1;
      px = hw_view.x; py = hw_view.y; pz = hw_view.z;
   }
   /* Walls and planes come from the renderer's store while nothing about
    * the view itself is in their vertices. */
   HW_KeepBegin(ctx, HW_KEEP_CTX, cap_store && !hw_view.bake && hw_view.cm[0] == 255 && hw_view.cm[1] == 255
         && hw_view.cm[2] == 255);
   HW_SceneCollect();

   /* A 3D skybox in view: the view keeps to the near part of the depth
    * range and the skybox scene, built below, to the far end, so the one
    * draws over the other without a clear in between. */
   has_sky = HW_SceneSkyCamera(&sky_x, &sky_y, &sky_z, &sky_angle);
   num_portals = HW_ScenePortals(portal_cam, HW_PORTAL_VIEWS, &num_skies);
   sky_scenes  = num_skies;
   /* the far end is cut into a slice a scene: the portals' nearest
    * first in the order they are drawn last, the skybox behind them, and
    * those only some sectors have, whose windows go before it, behind that */
   back_n     = num_portals + (has_sky || num_skies ? 1 : 0);
   back_depth = num_portals ? HW_PORTAL_DEPTH : HW_SKY_DEPTH;
   back_slice = back_n ? back_depth / (float)back_n : 0.0f;
   if (back_n)
   {
      hw_depth_slice(unjit, 0.0f, 1.0f - back_depth);
      hw_depth_slice(frame.mvp[HW_VIEW_3D], 0.0f, 1.0f - back_depth);
   }
   if (num_portals != portals_was)
      reset_pending = 1;
   portals_was = num_portals;
   if (has_sky)
   {
      if (!sky_was)
         reset_pending = 1;
   }
   else if (sky_was)
      reset_pending = 1;
   sky_was = has_sky;
   if (frame.upscale)
   {
      float inv[16];
      if (have_prev && !reset_pending && mat_invert(inv, unjit))
         mat_mul(frame.reproj, prev_vp, inv);
      else
      {
         memset(frame.reproj, 0, sizeof(frame.reproj));
         frame.reproj[0] = frame.reproj[5] = frame.reproj[10] = frame.reproj[15] = 1.0f;
         frame.upscale_reset = 1;
      }
   }
   memcpy(prev_vp, unjit, sizeof(prev_vp));
   have_prev = 1;
   reset_pending = 0;

   slices = R_GetRenderThreads();
   if (slices < 1) slices = 1;
   if (slices > HW_MAX_SLICES) slices = HW_MAX_SLICES;
   threads = slices > 1 && R_RenderMTEnsure(slices - 1) ? slices : 1;
   slices  = hw_num_vis_subs < 64 ? 1 : threads;
   for (i = 0; i < slices; i++)
   {
      jobs[i].index = i;
      jobs[i].count = slices;
   }
   if (slices > 1)
   {
      R_RenderMTRun(hw_job_run, jobs, sizeof(jobs[0]), slices - 1);
      hw_job_run(&jobs[slices - 1]);
      if (!has_sky)
         hw_view_sky(num_skies, 1.0f - back_slice * (float)num_skies);
      HW_SceneThings(&ctx[0], threads);
      HW_SceneDecals(&ctx[0]);
      R_RenderMTWait();
   }
   else
   {
      for (i = 0; i < slices; i++)
         hw_job_run(&jobs[i]);
      if (!has_sky)
         hw_view_sky(num_skies, 1.0f - back_slice * (float)num_skies);
      HW_SceneThings(&ctx[0], threads);
      HW_SceneDecals(&ctx[0]);
   }
   if (has_sky)
   {
      /* the skybox scene, from its own camera turned with the view */
      hw_view_t keep = hw_view;
      fixed_t kx = viewx, ky = viewy, kz = viewz;
      angle_t ka = viewangle;
      viewx = sky_x; viewy = sky_y; viewz = sky_z;
      viewangle = ka + (angle_t)sky_angle;
      hw_view.x = HW_F(viewx);
      hw_view.y = HW_F(viewy);
      hw_view.z = HW_F(viewz);
      hw_view.yaw = (float)((double)viewangle * (2.0 * M_PI / 4294967296.0));
      hw_view.fx = (float)cos(hw_view.yaw);
      hw_view.fy = (float)sin(hw_view.yaw);
      hw_view.rx = (float)sin(hw_view.yaw);
      hw_view.ry = -(float)cos(hw_view.yaw);
      hw_view_matrix(frame.mvp[HW_VIEW_SKY], jx, jy, (float)frame.vp_w, (float)frame.vp_h);
      hw_depth_slice(frame.mvp[HW_VIEW_SKY], 1.0f - back_slice * (float)(num_skies + 1),
            1.0f - back_slice * (float)num_skies);
      frame.lightplane[HW_VIEW_SKY][0] = hw_view.fx;
      frame.lightplane[HW_VIEW_SKY][1] = hw_view.fy;
      frame.lightplane[HW_VIEW_SKY][2] = 0.0f;
      frame.lightplane[HW_VIEW_SKY][3] = -(hw_view.fx * hw_view.x + hw_view.fy * hw_view.y);
      hw_scene_skybox = 1;
      HW_SceneCollect();
      hw_scene_skybox = 0;
      hw_view_sky(num_skies, 1.0f - back_slice * (float)num_skies);
      ctx[0].view = HW_VIEW_SKY;
      HW_SceneSubsectors(&ctx[0], 0, hw_num_vis_subs, 1);
      HW_SceneThings(&ctx[0], threads);
      ctx[0].view = HW_VIEW_3D;
      viewx = kx; viewy = ky; viewz = kz; viewangle = ka;
      hw_view = keep;
   }
   if (num_portals)
   {
      float *m = frame.mvp[HW_VIEW_BEHIND];
      hw_ortho(m, (float)frame.vp_w, (float)frame.vp_h);
      m[10] = (hw_caps & HW_CAP_DEPTH_ZERO_ONE) ? 1.0f : 2.0f;
      m[14] = (hw_caps & HW_CAP_DEPTH_ZERO_ONE) ? 0.0f : -1.0f;
      memset(frame.lightplane[HW_VIEW_BEHIND], 0, sizeof(frame.lightplane[0]));
   }
   for (i = 0; i < num_portals; i++)
   {
      /* what a portal shows: the level again from the portal's camera,
       * behind all of the view */
      hw_view_t keep = hw_view;
      fixed_t kx = viewx, ky = viewy, kz = viewz;
      angle_t ka = viewangle;
      int view = HW_VIEW_PORTAL + i;
      const float lo = i < num_skies ? 1.0f - back_slice * (float)(i + 1)
         : 1.0f - back_depth + back_slice * (float)(num_portals - 1 - i);
      viewx = portal_cam[i].x;
      viewy = portal_cam[i].y;
      viewz = portal_cam[i].z;
      viewangle = ka + (angle_t)portal_cam[i].turn;
      hw_view.x = HW_F(viewx);
      hw_view.y = HW_F(viewy);
      hw_view.z = HW_F(viewz);
      hw_view.yaw = (float)((double)viewangle * (2.0 * M_PI / 4294967296.0));
      hw_view.fx = (float)cos(hw_view.yaw);
      hw_view.fy = (float)sin(hw_view.yaw);
      hw_view.rx = (float)sin(hw_view.yaw);
      hw_view.ry = -(float)cos(hw_view.yaw);
      hw_view_matrix(frame.mvp[view], jx, jy, (float)frame.vp_w, (float)frame.vp_h);
      if (portal_cam[i].horizon)
      {
         /* one depth for all of it: nothing there is in front of anything,
          * and no far plane cuts it off */
         float *m = frame.mvp[view];
         int col;
         for (col = 0; col < 4; col++)
            m[col * 4 + 2] = m[col * 4 + 3] * 0.5f;
      }
      hw_depth_slice(frame.mvp[view], lo, lo + back_slice);
      /* and the view's own transform, for the window's seal */
      memcpy(frame.mvp[HW_VIEW_SEAL + i], frame.mvp[HW_VIEW_3D], sizeof(frame.mvp[0]));
      /* that of a scene before the view behind all of it, as what is taller
       * than the sky it is under is before that sky */
      if (i < num_skies)
         hw_depth_slice(frame.mvp[HW_VIEW_SEAL + i], 1.0f - back_depth, 1.0f - back_depth);
      memcpy(frame.lightplane[HW_VIEW_SEAL + i], frame.lightplane[HW_VIEW_3D],
            sizeof(frame.lightplane[0]));
      frame.lightplane[view][0] = hw_view.fx;
      frame.lightplane[view][1] = hw_view.fy;
      frame.lightplane[view][2] = 0.0f;
      frame.lightplane[view][3] = -(hw_view.fx * hw_view.x + hw_view.fy * hw_view.y);
      ctx[0].view = view;
      if (portal_cam[i].horizon)
         HW_SceneHorizonSky(&portal_cam[i]);
      else
      {
         hw_scene_skybox = 1;
         HW_SceneCollect();
         hw_scene_skybox = 0;
      }
      HW_SceneSkyBehind(&ctx[0], i, i != num_skies, has_sky || portal_cam[i].turn, lo + back_slice,
            (float)frame.vp_w, (float)frame.vp_h);
      if (portal_cam[i].horizon)
         HW_SceneHorizon(&ctx[0], &portal_cam[i]);
      else
      {
         HW_SceneSubsectors(&ctx[0], 0, hw_num_vis_subs, 1);
         HW_SceneThings(&ctx[0], threads);
      }
      ctx[0].view = HW_VIEW_3D;
      viewx = kx; viewy = ky; viewz = kz; viewangle = ka;
      hw_view = keep;
   }
   frame.num_keeps = HW_KeepGather(ctx, HW_KEEP_CTX, &frame.keeps);
   ctx[0].seq = 1000.0f;
   HW_ScenePSprites(&ctx[0], 0.0f, 0.0f, (float)frame.vp_w, (float)frame.vp_h);
   scene_ready = 1;
   /* the scene is in the streams; the sectors go back to the game's heights */
   R_HWFinishFrame();
}

#define HW_MAP_ORDER 2000.0f      /* over the view, under the 2D layer's 3000 */
static void hw_quad2d(unsigned texref, float x0, float y0, float x1, float y1,
      const float *rgba)
{
   hw_ctx_t *c = &ctx[0];
   hw_vertex_t *v = HW_Alloc(c, texref, HW_ST_2D, HW_VIEW_2D, 4, c->seq);
   int i;
   static const float uv[4][2] = { {0, 0}, {0, 1}, {1, 1}, {1, 0} };
   if (!v)
      return;
   c->seq += 1.0f;
   for (i = 0; i < 4; i++)
   {
      v[i].x = uv[i][0] != 0.0f ? x1 : x0;
      v[i].y = uv[i][1] != 0.0f ? y1 : y0;
      v[i].z = 0.0f;
      v[i].u = uv[i][0];
      v[i].v = uv[i][1];
      v[i].r = (unsigned char)(rgba[0] * 255.0f);
      v[i].g = (unsigned char)(rgba[1] * 255.0f);
      v[i].b = (unsigned char)(rgba[2] * 255.0f);
      v[i].a = (unsigned char)(rgba[3] * 255.0f);
      v[i].light = 255; v[i].bright = 255; v[i].further = v[i].mapped = 0;
   }
}

/* The automap's quads, all of one prim as long as they follow one another. */
static void hw_map_quad(const float (*at)[2], int color)
{
   hw_ctx_t *c = &ctx[0];
   hw_prim_t *p = c->nprims ? &c->prims[c->nprims - 1] : NULL;
   float sx = (float)frame.width / (float)SCREENWIDTH, sy = (float)frame.height / (float)SCREENHEIGHT;
   unsigned char r, g, b;
   hw_vertex_t *v;
   int i;
   if (p && p->order == HW_MAP_ORDER && p->texref == HW_TEX_WHITE && p->state == HW_ST_2D
         && c->vcount + 4 <= c->vcap && (p->count & ~HW_QUADS) + 4u < HW_QUADS)
   {
      v = c->v + c->vcount;
      c->vcount += 4;
      p->count   = (unsigned short)(p->count + 4u);
   }
   else
   {
      if (!(v = HW_Alloc(c, HW_TEX_WHITE, HW_ST_2D, HW_VIEW_2D, 4, HW_MAP_ORDER)))
         return;
      c->prims[c->nprims - 1].count = (unsigned short)(4u | HW_QUADS);
   }
   color &= 255;
   if (vid_pixelbytes == 2)
   {
      unsigned t = VID_PAL16(color, VID_COLORWEIGHTMASK);
      r = (unsigned char)((t >> 11 & 31) * 255 / 31);
      g = (unsigned char)((t >> 5 & 63) * 255 / 63);
      b = (unsigned char)((t & 31) * 255 / 31);
   }
   else
   {
      unsigned t = VID_PALTC(color, VID_COLORWEIGHTMASK);
      r = (unsigned char)(t >> 16);
      g = (unsigned char)(t >> 8);
      b = (unsigned char)t;
   }
   for (i = 0; i < 4; i++)
   {
      v[i].x = at[i][0] * sx;
      v[i].y = at[i][1] * sy;
      v[i].z = 0.0f;
      v[i].u = v[i].v = 0.5f;
      v[i].r = r; v[i].g = g; v[i].b = b; v[i].a = 255;
      v[i].light = 255; v[i].bright = 255; v[i].further = v[i].mapped = 0;
   }
}

void HW_MapGround(int h, int color)
{
   float at[4][2];
   hw_frame_start();
   if (!frame_ok)
      return;
   at[0][0] = at[1][0] = 0.0f;
   at[2][0] = at[3][0] = (float)SCREENWIDTH;
   at[0][1] = at[3][1] = 0.0f;
   at[1][1] = at[2][1] = (float)h;
   hw_map_quad((const float (*)[2])at, color);
}

/* As wide as a pixel of the software screen, or as one of the frame's if
 * those are larger, across the way it runs least; a pixel whose middle is
 * in it is one that V_DrawLine sets. */
void HW_MapLine(int x0, int y0, int x1, int y1, int color)
{
   float at[4][2];
   int down = abs(x1 - x0) <= abs(y1 - y0);     /* it runs down more than across */
   int a0 = down ? y0 : x0, a1 = down ? y1 : x1, b0 = down ? x0 : y0, b1 = down ? x1 : y1;
   float lo, hi, mid, slope, half;
   int i;
   hw_frame_start();
   if (!frame_ok)
      return;
   half  = 0.5f * (down ? (float)SCREENWIDTH / (float)frame.width : (float)SCREENHEIGHT / (float)frame.height);
   half  = half > 0.5f ? half : 0.5f;
   slope = a1 != a0 ? (float)(b1 - b0) / (float)(a1 - a0) : 0.0f;
   lo    = (float)(a0 < a1 ? a0 : a1);
   hi    = (float)(a0 < a1 ? a1 : a0) + 1.0f;
   /* half way between two pixels V_DrawLine takes the one further on */
   mid   = (float)b0 + 0.5f + (b1 > b0 ? 1.0f / 128.0f : 0.0f);
   for (i = 0; i < 4; i++)
   {
      /* round the way hw_quad2d goes: down on the left, up on the right */
      int right = i >= 2, low = i == 1 || i == 2;
      float along  = (down ? low : right) ? hi : lo;
      float across = mid + slope * (along - ((float)a0 + 0.5f)) + ((down ? right : low) ? half : -half);
      at[i][0] = down ? across : along;
      at[i][1] = down ? along : across;
   }
   hw_map_quad((const float (*)[2])at, color);
}

/* a texel from its bytes, whichever way round the machine keeps a word */
#ifdef MSB_FIRST
#define HW_TEXEL(r, g, b, a) (((uint32_t)(r) << 24) | ((uint32_t)(g) << 16) \
      | ((uint32_t)(b) << 8) | (uint32_t)(a))
#else
#define HW_TEXEL(r, g, b, a) ((uint32_t)(r) | ((uint32_t)(g) << 8) \
      | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))
#endif
#define HW_ROW_DRAWN   1u   /* something but the key is on the row */
#define HW_ROW_CHANGED 2u   /* its texels are not what they were */
#define HW_ROW_HELD    4u

static void hw_overlay_tables(void)
{
   unsigned i;
   for (i = 0; i < 32; i++)
   {
      overlay_r5[i] = HW_TEXEL(i * 255 / 31, 0, 0, 0);
      overlay_b5[i] = HW_TEXEL(0, 0, i * 255 / 31, 0);
   }
   for (i = 0; i < 64; i++)
      overlay_g6[i] = HW_TEXEL(0, i * 255 / 63, 0, 0);
}

/* One row of the software screen into its row of the texture, in one
 * pass: the key becomes "see the scene", and the texels are compared
 * with what the row held as they are written over it. */
static unsigned hw_overlay_row(uint32_t *d, const void *src, unsigned w, const uint32_t *cover)
{
   const uint32_t opaque = HW_TEXEL(0, 0, 0, 255);
   uint32_t drawn = 0, diff = 0;
   unsigned x;
   if (vid_pixelbytes == 2)
   {
      const unsigned short *s = (const unsigned short *)src;
      for (x = 0; x < w; x++)
      {
         unsigned p = s[x];
         uint32_t a = p == HW_KEY16 ? 0 : opaque, t;
         if (cover && cover[x] && (cover[x] & 0xffffffu) == p)
            a = HW_TEXEL(0, 0, 0, cover[x] >> 24);
         t = overlay_r5[(p >> 11) & 31] | overlay_g6[(p >> 5) & 63]
            | overlay_b5[p & 31] | a;
         drawn |= a;
         diff  |= t ^ d[x];
         d[x]   = t;
      }
   }
   else
   {
      const unsigned int *s = (const unsigned int *)src;
      for (x = 0; x < w; x++)
      {
         uint32_t p = s[x] & 0x00ffffffu;
         uint32_t a = p == HW_KEY32 ? 0 : opaque, t;
         if (cover && cover[x] && (cover[x] & 0xffffffu) == p)
            a = HW_TEXEL(0, 0, 0, cover[x] >> 24);
         t = HW_TEXEL((p >> 16) & 255, (p >> 8) & 255, p & 255, 0) | a;
         drawn |= a;
         diff  |= t ^ d[x];
         d[x]   = t;
      }
   }
   return (drawn ? HW_ROW_DRAWN : 0) | (diff ? HW_ROW_CHANGED : 0);
}

/* A row that may have been written.  Most were with what was there
 * before, a status bar above all: those are found by their own pixels,
 * and of the others only the part that differs is made again. */
static unsigned hw_overlay_look(unsigned y, const unsigned char *src)
{
   size_t bytes = (size_t)overlay_w * overlay_bytes;
   unsigned char *held = overlay_held + (size_t)y * bytes;
   uint32_t *d = overlay_rgba + (size_t)y * overlay_w;
   size_t lo = 0, hi = bytes;
   const uint32_t *cover = cover_row[y] && overlay_cover ? overlay_cover + (size_t)y * overlay_w : NULL;
   unsigned x, got;
   if (cover_look[y])
      cover_look[y] = 0;
   else if (overlay_row[y])
   {
      if (!memcmp(held, src, bytes))
         return overlay_row[y] & HW_ROW_DRAWN;
      while (lo + 64 < hi && !memcmp(held + lo, src + lo, 64))
         lo += 64;
      while (hi > lo + 64 && !memcmp(held + hi - 64, src + hi - 64, 64))
         hi -= 64;
      /* the ends are whole pixels: hi may be off 64, but never off one */
   }
   memcpy(held + lo, src + lo, hi - lo);
   x   = (unsigned)(lo / overlay_bytes);
   got = hw_overlay_row(d + x, src + lo, (unsigned)((hi - lo) / overlay_bytes),
         cover ? cover + x : NULL);
   if (!(got & HW_ROW_DRAWN) && hi - lo < bytes)
      got |= hw_overlay_row(d, src, overlay_w, cover) & HW_ROW_DRAWN;
   overlay_row[y] = (unsigned char)(HW_ROW_HELD | (got & HW_ROW_DRAWN));
   return got;
}

int HW_BlendPixel(void *pixel, int r, int g, int b, int a)
{
   size_t at  = (size_t)((unsigned char *)pixel - (unsigned char *)screens[0].data);
   unsigned y = (unsigned)(at / SCREENPITCH);
   unsigned x = (unsigned)(at % SCREENPITCH) / (unsigned)vid_pixelbytes;
   int under = 0, solid;           /* of 256 */
   uint32_t p, *cover;
   if (!overlay_cover || overlay_bytes != (unsigned)vid_pixelbytes || x >= overlay_w || y >= overlay_h
         || y >= MAX_SCREENHEIGHT)
      return 0;
   cover = overlay_cover + (size_t)y * overlay_w + x;
   p     = vid_pixelbytes == 2 ? *(unsigned short *)pixel : *(unsigned int *)pixel & 0xffffffu;
   if (p != (vid_pixelbytes == 2 ? HW_KEY16 : HW_KEY32))
   {
      if (!*cover || (*cover & 0xffffffu) != p)
         return 0;
      under = (int)(*cover >> 24) + 1;
   }
   if (a > 256)
      a = 256;
   under = under * (256 - a) >> 8;         /* what is left of it to see */
   solid = a + under;
   if (solid <= 0)
      return 1;
   if (under)
   {
      int pr = vid_pixelbytes == 2 ? (int)(p >> 11 & 31) * 255 / 31 : (int)(p >> 16 & 255);
      int pg = vid_pixelbytes == 2 ? (int)(p >> 5 & 63) * 255 / 63 : (int)(p >> 8 & 255);
      int pb = vid_pixelbytes == 2 ? (int)(p & 31) * 255 / 31 : (int)(p & 255);
      r = (r * a + pr * under) / solid;
      g = (g * a + pg * under) / solid;
      b = (b * a + pb * under) / solid;
   }
   if (vid_pixelbytes == 2)
   {
      p = (uint32_t)(r >> 3) << 11 | (uint32_t)(g >> 2) << 5 | (uint32_t)(b >> 3);
      p = p == HW_KEY16 ? 0 : p;
      *(unsigned short *)pixel = (unsigned short)p;
   }
   else
   {
      p = (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
      p = p == HW_KEY32 ? p ^ 1u : p;
      *(unsigned int *)pixel = p;
   }
   *cover        = solid >= 255 ? 0 : (uint32_t)solid << 24 | p;
   cover_row[y]  = 1;
   cover_look[y] = 1;
   return 1;
}

/* The software screen as a texture.  Only the rows written since the last
 * frame are looked at (v_row_marks), and of those only the ones whose
 * pixels came out different are sent to the renderer; a frame of plain
 * play touches a few rows of status bar or none at all. */
static void hw_overlay_update(const void *screen, unsigned w, unsigned h, unsigned pitch)
{
   unsigned y, run0 = 0, run = 0;
   if (!overlay_tex || overlay_w != w || overlay_h != h || overlay_bytes != (unsigned)vid_pixelbytes)
   {
      hw_overlay_tables();
      free(overlay_rgba);
      overlay_rgba = (uint32_t *)calloc((size_t)w * h, sizeof(uint32_t));
      free(overlay_held);
      overlay_bytes = (unsigned)vid_pixelbytes;
      overlay_held  = (unsigned char *)malloc((size_t)w * h * overlay_bytes);
      memset(overlay_row, 0, sizeof(overlay_row));
      overlay_w = w;
      overlay_h = h;
      hw_cover_make();
      overlay_tex = overlay_rgba && overlay_held
         ? hw_be->tex_create(w, h, (const unsigned char *)overlay_rgba, 0) : 0;
      memset(overlay_unkeyed, 1, sizeof(overlay_unkeyed));
      V_MarkAll();
   }
   if (!overlay_tex)
      return;
   if (!hw_plain_frame && !v_listed)
      V_MarkAll();
   for (y = 0; y < h && y < MAX_SCREENHEIGHT; y++)
   {
      unsigned got = 0;
      if (v_row_marks[y])
      {
         v_row_marks[y]     = 0;
         got = hw_overlay_look(y, (const unsigned char *)screen + (size_t)y * pitch);
         overlay_unkeyed[y] = (unsigned char)(got & HW_ROW_DRAWN);
      }
      if (got & HW_ROW_CHANGED)
      {
         if (!run)
            run0 = y;
         run++;
      }
      else if (run)
      {
         hw_be->tex_update(overlay_tex,
               (const unsigned char *)(overlay_rgba + (size_t)run0 * w), run0, run);
         overlay_rows_sent += run;
         run = 0;
      }
   }
   if (run)
   {
      hw_be->tex_update(overlay_tex,
            (const unsigned char *)(overlay_rgba + (size_t)run0 * w), run0, run);
      overlay_rows_sent += run;
   }
   overlay_frames++;
}

/* a portal's scene: those of sky_scenes come before the view, its sky and
 * its skybox, which take three ranks, and the rest after */
static int hw_scene_rank(int i)
{
   return i < sky_scenes ? 1 + 3 * i : 4 + 3 * i;
}

static int hw_prim_rank(const hw_prim_t *p)
{
   if (p->state == HW_ST_SKYBG)
      return 0;
   if (p->view == HW_VIEW_SKY)
      return 2 + 3 * sky_scenes;
   if (p->view == HW_VIEW_BEHIND)
   {
      int i = (int)p->order / HW_SKY_BEHIND;
      return i == HW_PORTAL_VIEWS ? 1 + 3 * sky_scenes : hw_scene_rank(i);
   }
   if (p->view >= HW_VIEW_SEAL)
      return 2 + hw_scene_rank((int)(p->view - HW_VIEW_SEAL));
   if (p->view >= HW_VIEW_PORTAL)
      return 1 + hw_scene_rank((int)(p->view - HW_VIEW_PORTAL));
   if (p->view == HW_VIEW_2D)
      return 101;
   return (p->state == HW_ST_TRANS || p->state == HW_ST_ADD) ? 100 : 3 + 3 * sky_scenes;
}

/* The 2D layer over the frame, as the rows of it something is drawn on:
 * a row that is all key is a row of pixels the GPU need not blend.  The
 * runs are one batch. */
#define HW_OVERLAY_RUNS 16
static void hw_overlay_draw(void)
{
   hw_ctx_t *c = &ctx[0];
   unsigned h = overlay_h < MAX_SCREENHEIGHT ? overlay_h : MAX_SCREENHEIGHT;
   unsigned y = 0, runs = 0;
   float sy;
   if (!h)
      return;
   sy = (float)frame.height / (float)overlay_h;
   while (y < h)
   {
      unsigned y0, y1;
      hw_vertex_t *v;
      int i;
      while (y < h && !overlay_unkeyed[y])
         y++;
      if (y == h)
         break;
      y0 = y;
      if (++runs == HW_OVERLAY_RUNS)
      {
         /* the last one takes what is left, keyed rows and all */
         y = h;
         while (!overlay_unkeyed[y - 1])
            y--;
      }
      else
         while (y < h && overlay_unkeyed[y])
            y++;
      y1 = y == h ? overlay_h : y;
      v = HW_Alloc(c, HW_TEX_OVERLAY, HW_ST_2D, HW_VIEW_2D, 4, c->seq);
      if (!v)
         return;
      c->seq += 1.0f;
      overlay_rows_drawn += y1 - y0;
      for (i = 0; i < 4; i++)
      {
         unsigned row = (i == 1 || i == 2) ? y1 : y0;
         v[i].x = i >= 2 ? (float)frame.width : 0.0f;
         v[i].y = (float)row * sy;
         v[i].z = 0.0f;
         v[i].u = i >= 2 ? 1.0f : 0.0f;
         v[i].v = (float)row / (float)overlay_h;
         v[i].r = v[i].g = v[i].b = v[i].a = 255;
         v[i].light = 255; v[i].bright = 255; v[i].further = v[i].mapped = 0;
      }
   }
}

/* The frame's prims into the order they draw in: a merge sort, in
 * storage sized with the streams.  The C library's may allocate. */
static int hw_prim_cmp(const void *pa, const void *pb);
static void hw_prim_sort(const hw_prim_t **list, const hw_prim_t **spare, unsigned n)
{
   const hw_prim_t **from = list, **to = spare;
   unsigned i, width;
   for (i = 0; i < n; i += 8)
   {
      unsigned end = i + 8 < n ? i + 8 : n, j;
      for (j = i + 1; j < end; j++)
      {
         const hw_prim_t *p = from[j];
         unsigned k = j;
         while (k > i && hw_prim_cmp(&from[k - 1], &p) > 0)
         {
            from[k] = from[k - 1];
            k--;
         }
         from[k] = p;
      }
   }
   for (width = 8; width < n; width *= 2)
   {
      const hw_prim_t **swap;
      for (i = 0; i < n; i += 2 * width)
      {
         unsigned mid = i + width < n ? i + width : n;
         unsigned end = i + 2 * width < n ? i + 2 * width : n;
         unsigned a = i, b = mid, o = i;
         while (a < mid && b < end)
         {
            if (hw_prim_cmp(&from[b], &from[a]) < 0)
               to[o++] = from[b++];
            else
               to[o++] = from[a++];
         }
         while (a < mid)
            to[o++] = from[a++];
         while (b < end)
            to[o++] = from[b++];
      }
      swap = from; from = to; to = swap;
   }
   if (from != list)
      memcpy((void *)list, (const void *)from, sizeof(list[0]) * n);
}

/* A float as a word that sorts as it does. */
static unsigned hw_order_bits(float order)
{
   union { float f; unsigned u; } w;
   w.f = order + 0.0f;        /* -0 is 0 */
   return (w.u & 0x80000000u) ? ~w.u : w.u | 0x80000000u;
}

/* Where a prim sorts, in two words: the skyboxes only some sectors have,
 * each a scene and its window, and then the sky, then the skybox
 * scene whole, then the view's opaque part, each portal's scene and its
 * window's seal, what the view blends over them all, and the 2D layer;
 * in each of those by state, and then what is blended from the back,
 * the 2D layer and the sky as they were drawn, and the rest by view,
 * where its vertices are, and texture.  1 when the key is one that many
 * prims share.  `was`: one of those already, and no light's. */
static int hw_prim_key(hw_prim_t *p, const hw_prim_t *was)
{
   unsigned hi;
   if (was && was->state == p->state && was->view == p->view && !((was->first ^ p->first) & HW_IN_STORE))
   {
      /* the one before it, whose key many share, differs in its texture */
      p->key_hi = was->key_hi;
      p->key_lo = p->texref;
      return 1;
   }
   hi = ((unsigned)hw_prim_rank(p) << 24) | ((unsigned)p->state << 20);
   switch (p->state)
   {
      case HW_ST_TRANS:
      case HW_ST_ADD:
         p->key_lo = ~hw_order_bits(p->order);
         break;
      case HW_ST_2D:
      case HW_ST_SKYBG:
         p->key_lo = hw_order_bits(p->order);
         break;
      case HW_ST_LIGHT:
         hi |= (unsigned)p->order << 8;        /* the frame's light by now */
         /* fall through */
      default:
         if (p->view == HW_VIEW_BEHIND)
         {
            /* a sky over another at the one depth */
            p->key_lo = hw_order_bits(p->order);
            break;
         }
         p->key_hi = hi | p->view | ((p->first & HW_IN_STORE) ? 0x80u : 0u);
         p->key_lo = p->texref;
         return 1;
   }
   p->key_hi = hi;
   return 0;
}

/* What is not blended draws in any order within its key, so prims of one
 * key are strung together as they come and sorted as one.  The table
 * finds the string a key has; with no place in it for a new one a prim
 * is sorted by itself. */
#define HW_STRINGS 4096u          /* a power of two */
static struct
{
   unsigned frame;
   hw_prim_t *first, *last;
} prim_string[HW_STRINGS];
static unsigned string_frame, string_count;

/* The frame's lights: the sets the slices made, those that are the same
 * as one, by what is in them. */
static hw_light_t frame_lights[HW_LIGHTS];
#define LIGHT_SLOTS (HW_LIGHTS * 2u)
static struct
{
   unsigned frame;
   hw_srcset_t *set;
} light_slot[LIGHT_SLOTS];

static void hw_source_make(hw_source_t *l, unsigned what, float at)
{
   unsigned num = what & 0x0fffffffu;
   float reach, strength, rgb[3], lo = 0.0f;
   int i;
   if (what >= HW_SRC_FLAT)
   {
      /* software adds half the colour at the flat, with 176 levels */
      const void *gd = U_GlowForFlat((int)num);
      int col  = U_GlowColor(gd);
      reach    = (float)U_GlowHeight(gd);
      strength = 176.0f;
      rgb[0]   = (float)((col >> 16) & 0xff) * (128.0f / 255.0f / 176.0f);
      rgb[1]   = (float)((col >> 8) & 0xff) * (128.0f / 255.0f / 176.0f);
      rgb[2]   = (float)(col & 0xff) * (128.0f / 255.0f / 176.0f);
      l->at[2]   = at;
      l->axis[3] = 2.0f;
   }
   else if (what >= HW_SRC_LINE)
   {
      float seg[4], dx, dy, len;
      R_GlowLineGet((int)num, seg, &reach, &strength, rgb);
      dx  = seg[2] - seg[0];
      dy  = seg[3] - seg[1];
      len = (float)sqrt(dx * dx + dy * dy);
      l->at[0]   = seg[0];
      l->at[1]   = seg[1];
      l->at[2]   = at;
      l->axis[0] = dx / len;
      l->axis[1] = dy / len;
      l->axis[2] = len;
      l->axis[3] = 1.0f;
   }
   else
   {
      R_DynLightGet((int)num, l->at, &reach, &strength, rgb);
      reach *= reach;
      /* the colour's hue over the grey every light adds */
      lo = rgb[0] < rgb[1] ? rgb[0] : rgb[1];
      lo = rgb[2] < lo ? rgb[2] : lo;
   }
   l->at[3] = 1.0f / reach;
   for (i = 0; i < 3; i++)
      l->hue[i] = (rgb[i] - lo) * strength * (float)hw_view.cm[i] * (1.0f / (256.0f * 255.0f));
   l->hue[3] = strength;
}

/* -1: there are more than the renderer takes */
static int hw_frame_light(hw_srcset_t *set)
{
   unsigned h = set->view, k;
   if (set->slot)
      return set->slot - 1;
   for (k = 0; k < set->n; k++)
      h = (h ^ set->src[k].what ^ hw_order_bits(set->src[k].at)) * 2654435761u;
   h ^= h >> 15;
   for (;; h++)
   {
      const hw_srcset_t *o;
      h &= LIGHT_SLOTS - 1u;
      if (light_slot[h].frame != string_frame)
         break;
      o = light_slot[h].set;
      if (o->n != set->n || o->view != set->view)
         continue;
      for (k = 0; k < set->n; k++)
         if (o->src[k].what != set->src[k].what || o->src[k].at != set->src[k].at)
            break;
      if (k == set->n)
      {
         set->slot = o->slot;
         return set->slot - 1;
      }
   }
   if (frame.num_lights == HW_LIGHTS)
      return -1;
   {
      hw_light_t *l = &frame_lights[frame.num_lights];
      memset(l, 0, sizeof(*l));
      l->count[0] = (float)set->n;
      for (k = 0; k < set->n; k++)
         hw_source_make(&l->src[k], set->src[k].what, set->src[k].at);
   }
   frame.lights = frame_lights;
   set->slot = (short)++frame.num_lights;
   light_slot[h].frame = string_frame;
   light_slot[h].set   = set;
   return set->slot - 1;
}

/* 1 when the prim starts a string, or is one */
static int hw_prim_string(hw_prim_t *p)
{
   unsigned h = (p->key_lo * 2654435761u) ^ (p->key_hi * 40503u);
   h ^= h >> 15;
   for (;; h++)
   {
      h &= HW_STRINGS - 1u;
      if (prim_string[h].frame != string_frame)
      {
         if (string_count == HW_STRINGS / 2u)
            return 1;
         string_count++;
         prim_string[h].frame = string_frame;
         prim_string[h].first = prim_string[h].last = p;
         return 1;
      }
      if (prim_string[h].first->key_lo == p->key_lo && prim_string[h].first->key_hi == p->key_hi)
      {
         prim_string[h].last->next = p;
         prim_string[h].last       = p;
         return 0;
      }
   }
}

static int hw_prim_cmp(const void *pa, const void *pb)
{
   const hw_prim_t *a = *(const hw_prim_t * const *)pa;
   const hw_prim_t *b = *(const hw_prim_t * const *)pb;
   if (a->key_hi != b->key_hi)
      return a->key_hi < b->key_hi ? -1 : 1;
   if (a->key_lo != b->key_lo)
      return a->key_lo < b->key_lo ? -1 : 1;
   return a->first < b->first ? -1 : a->first > b->first ? 1 : 0;
}

void HW_GrabStart(int on) { grab_start = on; }
int  HW_WipeHeld(void)    { return still_have == 3; }

/* 1 when the renderer itself still has the last frame shown */
static int hw_shown_ready(void)
{
   return (hw_caps & HW_CAP_SHOWN) && still_ok && shown_w
      && shown_w == still_w && shown_h == still_h;
}

int HW_WipeReady(void)
{
   return still_start || hw_shown_ready();
}

void HW_WipeStep(const int *y, int n, int layer, int last)
{
   wipe_y     = y;
   wipe_n     = n;
   wipe_layer = layer;
   wipe_last  = last;
   if (layer)
   {
      /* the menu alone goes over the melt; the frame after it draws the
       * status bar and all else anew */
      int r;
      for (r = 0; r < SCREENHEIGHT && r < MAX_SCREENHEIGHT; r++)
         hw_key_row(r, SCREENWIDTH);
      hw_plain_frame = 0;
      v_listed       = 0;
      V_ListForget();
   }
}

void HW_WipeEnd(const void *screen, unsigned width, unsigned height, unsigned pitch)
{
   unsigned w, h;
   still_have = 0;
   /* nothing to melt from after all: the frame is shown as it is */
   if (!HW_WipeReady() || (frame_started
            && (!frame_ok || frame.width != still_w || frame.height != still_h)))
      return;
   wipe_ending = 1;
   if (!HW_FinishFrame(screen, width, height, pitch, &w, &h))
   {
      /* the frame is lost, and there is none to show in its place */
      still_have = still_start = scene_ready = 0;
      wipe_cut   = 1;
   }
   wipe_ending = 0;
}

static void hw_still_quad(unsigned texref, float x0, float y0, float x1, float y1,
      float u0, float v0, float u1, float v1)
{
   hw_ctx_t *c = &ctx[0];
   hw_vertex_t *v = HW_Alloc(c, texref, HW_ST_SKYBG, HW_VIEW_2D, 4, c->seq);
   int i;
   if (!v)
      return;
   c->seq += 1.0f;
   if (hw_caps & HW_CAP_STILL_FLIP)
   {
      v0 = 1.0f - v0;
      v1 = 1.0f - v1;
   }
   for (i = 0; i < 4; i++)
   {
      int right = i >= 2, low = i == 1 || i == 2;
      v[i].x = right ? x1 : x0;
      v[i].y = low ? y1 : y0;
      v[i].z = 0.0f;
      v[i].u = right ? u1 : u0;
      v[i].v = low ? v1 : v0;
      v[i].r = v[i].g = v[i].b = v[i].a = 255;
      v[i].light = 255; v[i].bright = 255; v[i].further = v[i].mapped = 0;
   }
}

/* A step of the melt: the picture it ends in, and over it the one it
 * starts from in columns, each as far down as it has come. */
static void hw_wipe_draw(void)
{
   float w = (float)frame.width, h = (float)frame.height;
   int x = 0;
   ctx[0].seq = 0.0f;
   hw_still_quad(HW_TEX_END, 0.0f, 0.0f, w, h, 0.0f, 0.0f, 1.0f, 1.0f);
   while (x < wipe_n)
   {
      int x0 = x, y = wipe_y[x] > 0 ? wipe_y[x] : 0;
      while (x < wipe_n && (wipe_y[x] > 0 ? wipe_y[x] : 0) == y)
         x++;
      if (y < SCREENHEIGHT)
      {
         float u0 = (float)x0 / (float)wipe_n, u1 = (float)x / (float)wipe_n;
         float at = (float)y / (float)SCREENHEIGHT;
         hw_still_quad(HW_TEX_START, u0 * w, at * h, u1 * w, h, u0, 0.0f, u1, 1.0f - at);
      }
   }
}

/* How encode.frag is to take the frame: VID_EncodeHDR10's numbers, which
 * the frontend's sliders move. */
static void hw_frame_grade(void)
{
   float *g = frame.grade;
   double pw = vid_paper_white_nits, m = vid_max_nits;
   int i;
   for (i = 0; i < 3; i++)
   {
      double r = i == 0, gr = i == 1, b = i == 2;
      VID_709To2020(&r, &gr, &b);
      g[i * 4 + 0] = (float)r;
      g[i * 4 + 1] = (float)gr;
      g[i * 4 + 2] = (float)b;
   }
   g[3] = (float)pw;
   if (m > pw)
   {
      g[7]  = (float)(0.5 * (pw + m));
      g[11] = (float)(m - 0.5 * (pw + m));
   }
   else
   {
      /* no headroom, or none known: no roll-off */
      g[7]  = 1.0e6f;
      g[11] = 1.0f;
   }
   /* a power-up's or a torch's colormap is what the view is seen through */
   frame.glow = hw_view.fullbright ? 1.0f : (float)VID_LinearToSRGB(VID_EmitScale());
}

static void hw_frame_tint(void)
{
   float tint[4];
   int p1, p2;
   fixed_t pt;
   if (V_GetPaletteBlend(&p1, &p2, &pt))
   {
      /* a fade between two palettes: the tints, mixed as premultiplied */
      float t1[4], t2[4], f = (float)pt / 65536.0f;
      int c;
      HW_TintForPalette(p1, t1);
      HW_TintForPalette(p2, t2);
      tint[3] = t1[3] + (t2[3] - t1[3]) * f;
      for (c = 0; c < 3; c++)
      {
         float v = t1[c] * t1[3] + (t2[c] * t2[3] - t1[c] * t1[3]) * f;
         tint[c] = tint[3] > 0.0f ? v / tint[3] : 0.0f;
      }
   }
   else
      HW_TintForPalette(V_GetPaletteIndex(), tint);
   if (tint[3] > 0.0f)
      hw_quad2d(HW_TEX_WHITE, 0.0f, 0.0f, (float)frame.width, (float)frame.height, tint);
}

int HW_FinishFrame(const void *screen, unsigned width, unsigned height,
      unsigned pitch, unsigned *out_w, unsigned *out_h)
{
   unsigned i, n = 0, ni = 0, nb = 0, nv = 0, slices;
   unsigned last_tex, last_ref;
   const hw_prim_t *p;

   if (wipe_cut)
   {
      wipe_cut = 0;
      return 0;
   }
   hw_frame_start();
   frame_started = 0;
   if (!frame_ok)
   {
      /* the next frame has this one's rows to look at as well */
      if (!hw_plain_frame && !v_listed)
         V_MarkAll();
      /* the melt goes on from its next step; what was shown last is not
       * what was to be kept */
      wipe_y = NULL;
      return 0;
   }

   if (!scene_ready)
   {
      /* no view this frame: the software screen is the whole picture */
      frame.vp_x = frame.vp_y = 0;
      frame.vp_w = (int)frame.width;
      frame.vp_h = (int)frame.height;
      memset(frame.mvp[HW_VIEW_3D], 0, sizeof(frame.mvp[0]));
      memset(frame.reproj, 0, sizeof(frame.reproj));
      frame.reproj[0] = frame.reproj[5] = frame.reproj[10] = frame.reproj[15] = 1.0f;
      frame.upscale_reset = 1;
      reset_pending = 1;
   }
   hw_ortho(frame.mvp[HW_VIEW_2D], (float)frame.width, (float)frame.height);

   if (wipe_y)
      hw_wipe_draw();
   if (!wipe_y || wipe_layer)
   {
      hw_overlay_update(screen, width, height, pitch);
      ctx[0].seq = 3000.0f;
      hw_overlay_draw();
   }
   /* The palette in force, as a tint over the whole frame: the view,
    * the status bar and whatever else is on the 2D layer, all of which
    * were drawn in the base palette.  The stills have it already. */
   ctx[0].seq = 4000.0f;
   if (!wipe_y)
      hw_frame_tint();
   if (wipe_ending)
   {
      frame.grab       = 2;
      frame.unseen     = 1;
      frame.take_shown = !still_start;
      still_start      = 1;
      still_have       = 3;
   }
   else
   {
      /* the picture a melt starts from is the last one shown, or, for a
       * melt a load took back, the one it started from: that stands
       * until the melt has run its course */
      if (!wipe_y || wipe_last)
      {
         still_start = 0;
         if (grab_start && !(hw_caps & HW_CAP_SHOWN) && still_ok
               && still_w == frame.width && still_h == frame.height)
         {
            frame.grab  = 1;
            still_start = 1;
            still_have  = 0;
         }
      }
      shown_w = frame.width;
      shown_h = frame.height;
   }
   wipe_y = NULL;

   /* one list, in the order it draws */
   slices = HW_MAX_SLICES;
   string_frame++;
   string_count = 0;
   for (i = 0; i <= slices; i++)
   {
      const hw_prim_t *was = NULL;
      unsigned k;
      for (k = 0; k < ctx[i].nprims; k++)
      {
         hw_prim_t *p = &ctx[i].prims[k];
         p->next = NULL;
         if (p->state == HW_ST_LIGHT)
         {
            int light = hw_frame_light(&ctx[i].sets[(int)p->order]);
            if (light < 0)
               continue;
            p->order = (float)light;
         }
         if (!hw_prim_key(p, was))
            prim_sorted[n++] = p;
         else
         {
            was = p->state == HW_ST_LIGHT ? NULL : p;
            if (hw_prim_string(p))
               prim_sorted[n++] = p;
         }
      }
      hw_stream_spills += ctx[i].spills;
      if (ctx[i].vcount)
      {
         frame.range_first[frame.num_ranges] = ctx[i].vbase;
         frame.range_count[frame.num_ranges] = ctx[i].vcount;
         frame.num_ranges++;
         if (ctx[i].vbase + ctx[i].vcount > nv)
            nv = ctx[i].vbase + ctx[i].vcount;
      }
   }
   hw_prim_sort(prim_sorted, prim_merge, n);

   last_tex = 0;
   last_ref = ~0u;
   frame.views = 0;
   for (i = 0, p = n ? prim_sorted[i++] : NULL; p;
         p = p->next ? p->next : i < n ? prim_sorted[i++] : NULL)
   {
      hw_batch_t *b = nb ? &batches[nb - 1] : NULL;
      unsigned cnt, first, store;
      int light = 0;

      cnt   = p->count & HW_QUADS ? (p->count & ~HW_QUADS) / 4u * 6u : ((unsigned)p->count - 2u) * 3u;
      first = p->first & ~HW_IN_STORE;
      store = p->first >> 31;
      if (p->state == HW_ST_LIGHT)
      {
         /* it draws vertices the scene has drawn: the indices are more
          * than the stream's vertices ask for */
         light = (int)p->order;
         if (ni + cnt > cap_i - cap_i / 4)
            continue;
      }
      if (ni + cnt > cap_i)
      {
         hw_stream_spills++;
         break;
      }
      if (!b || b->state != p->state || b->view != p->view || b->store != store
            || last_ref != p->texref || b->light != (unsigned)light)
      {
         if (nb == batch_cap)
            break;
         last_ref = p->texref;
         if (p->texref == HW_TEX_OVERLAY)
            last_tex = overlay_tex;
         else if (p->texref == HW_TEX_START || p->texref == HW_TEX_END)
            last_tex = HW_TEX_STILL + (p->texref - HW_TEX_START);
         else if (p->texref == HW_TEX_WHITE)
            last_tex = HW_TexHandle(HW_TEXREF(HW_TK_SPECIAL, 0));
         else
            last_tex = HW_TexHandle(p->texref);
         b = &batches[nb++];
         frame.views |= 1u << p->view;
         b->tex   = last_tex;
         b->state = p->state;
         b->view  = p->view;
         b->store = (unsigned char)store;
         b->light = (unsigned short)light;
         b->first_index = ni;
         b->num_indices = 0;
      }
      if (p->count & HW_QUADS)
      {
         unsigned *to = frame_i + ni, *end = to + cnt;
         for (; to != end; to += 6, first += 4)
         {
            to[0] = first; to[1] = first + 1; to[2] = first + 2;
            to[3] = first; to[4] = first + 2; to[5] = first + 3;
         }
         ni += cnt;
      }
      else
      {
         unsigned *to = frame_i + ni, *end = to + cnt, t = first + 1;
         for (; to != end; to += 3, t++)
         {
            to[0] = first; to[1] = t; to[2] = t + 1;
         }
         ni += cnt;
      }
      b->num_indices += cnt;
   }

   frame.batches      = batches;
   frame.num_batches  = nb;
   frame.num_vertices = nv;
   frame.num_indices  = ni;
   if (hw_hdr)
      hw_frame_grade();
   hw_be->frame_end(&frame);
   frame_count++;
   scene_ready = 0;
   *out_w = frame.width;
   *out_h = frame.height;
   return 1;
}
