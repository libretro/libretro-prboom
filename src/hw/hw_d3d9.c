/*
 * hw_d3d9.c: the Direct3D 9 renderer, on the frontend's device.
 *
 * Shader model 3: the vertex and pixel shader are bytecode the tree
 * carries (src/hw/d3dbc, made by tools/hw_shaders/compile.sh), so the
 * frontend's D3DCompile is never asked and nothing is compiled.  The
 * device is the frontend's and is used only between lock_context and
 * unlock_context, creating and releasing included; the frame is one of a
 * render target texture per sync index, handed over without a copy.
 * Everything is in D3DPOOL_DEFAULT, so it works on a Direct3D9Ex device,
 * and all of it is released in deinit, which is what a device reset
 * needs.
 */
#if defined(HAVE_HW_D3D9) && defined(_WIN32)

#define COBJMACROS
#define CINTERFACE
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <d3d9.h>

#include "libretro.h"
#include "libretro_d3d9.h"
#include "hw_rhi.h"

#include "d3dbc/world_vert.h"
#include "d3dbc/world_frag.h"
#include "d3dbc/light_vert.h"
#include "d3dbc/light_frag.h"

#define DX9_SLOTS 8

typedef struct dx9_tex
{
   IDirect3DTexture9 *tex;
   unsigned w, h, flags;
} dx9_tex_t;

static struct
{
   const struct retro_hw_render_interface_d3d9 *iface;
   IDirect3DDevice9 *dev;
   IDirect3DVertexShader9 *vs, *light_vs;
   IDirect3DPixelShader9 *ps, *light_ps;
   IDirect3DVertexDeclaration9 *decl;
   IDirect3DVertexBuffer9 *vb;
   IDirect3DIndexBuffer9 *ib;
   IDirect3DTexture9 *target[DX9_SLOTS];
   IDirect3DSurface9 *depth;
   IDirect3DTexture9 *still[HW_STILLS];
   unsigned still_w, still_h;
   unsigned tw[DX9_SLOTS], th[DX9_SLOTS], dw, dh;
   unsigned cur, shown;    /* shown: the target last handed over */
   dx9_tex_t *tex;
   unsigned ntex, tex_cap;
   unsigned cap_v, cap_i;
   int in_frame;
} dx;

static int dx9_fetch(void)
{
   const struct retro_hw_render_interface_d3d9 *iface = NULL;
   if (!hw_environ || !hw_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
      return 0;
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_D3D9 || iface->interface_version < 1)
      return 0;
   dx.iface = iface;
   dx.dev   = iface->device;
   return 1;
}

#define DX9_LOCK()   dx.iface->lock_context(dx.iface->handle)
#define DX9_UNLOCK() dx.iface->unlock_context(dx.iface->handle)

static int dx9_init(void)
{
   static const D3DVERTEXELEMENT9 elems[5] =
   {
      { 0, 0,  D3DDECLTYPE_FLOAT3,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
      { 0, 12, D3DDECLTYPE_FLOAT2,  D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
      { 0, 20, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
      { 0, 24, D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 },
      D3DDECL_END()
   };
   D3DCAPS9 caps;
   int ok;

   memset(&dx, 0, sizeof(dx));
   if (!dx9_fetch())
      return 0;
   DX9_LOCK();
   memset(&caps, 0, sizeof(caps));
   IDirect3DDevice9_GetDeviceCaps(dx.dev, &caps);
   ok = caps.VertexShaderVersion >= D3DVS_VERSION(3, 0)
      && caps.PixelShaderVersion >= D3DPS_VERSION(3, 0)
      && caps.MaxVertexIndex > 0xffff
      && (caps.DeclTypes & D3DDTCAPS_UBYTE4N);
   if (!ok)
      hw_log("prboom: the Direct3D 9 renderer needs shader model 3 and 32-bit indices\n");
   ok = ok
      && SUCCEEDED(IDirect3DDevice9_CreateVertexShader(dx.dev, (const DWORD *)(const void *)d3dbc_world_vert, &dx.vs))
      && SUCCEEDED(IDirect3DDevice9_CreatePixelShader(dx.dev, (const DWORD *)(const void *)d3dbc_world_frag, &dx.ps))
      && SUCCEEDED(IDirect3DDevice9_CreateVertexShader(dx.dev, (const DWORD *)(const void *)d3dbc_light_vert, &dx.light_vs))
      && SUCCEEDED(IDirect3DDevice9_CreatePixelShader(dx.dev, (const DWORD *)(const void *)d3dbc_light_frag, &dx.light_ps))
      && SUCCEEDED(IDirect3DDevice9_CreateVertexDeclaration(dx.dev, elems, &dx.decl));
   DX9_UNLOCK();
   if (ok)
      hw_log("prboom: Direct3D 9 renderer\n");
   return ok;
}

static void dx9_tex_reset(void)
{
   unsigned i;
   if (!dx.iface)
      return;
   DX9_LOCK();
   for (i = 0; i < dx.ntex; i++)
      if (dx.tex[i].tex)
         IDirect3DTexture9_Release(dx.tex[i].tex);
   DX9_UNLOCK();
   dx.ntex = 0;
}

static void dx9_streams_free(void)
{
   if (dx.vb) IDirect3DVertexBuffer9_Release(dx.vb);
   if (dx.ib) IDirect3DIndexBuffer9_Release(dx.ib);
   dx.vb = NULL;
   dx.ib = NULL;
}

static void dx9_stills_free(void)
{
   int i;
   for (i = 0; i < HW_STILLS; i++)
   {
      if (dx.still[i])
         IDirect3DTexture9_Release(dx.still[i]);
      dx.still[i] = NULL;
   }
   dx.still_w = dx.still_h = 0;
}

static int dx9_set_stills(unsigned w, unsigned h)
{
   int i, ok = 1;
   DX9_LOCK();
   dx9_stills_free();
   /* a copy on the device goes only from one render target to another */
   for (i = 0; i < HW_STILLS && ok; i++)
      ok = SUCCEEDED(IDirect3DDevice9_CreateTexture(dx.dev, w, h, 1, D3DUSAGE_RENDERTARGET,
               D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &dx.still[i], NULL));
   if (ok)
   {
      dx.still_w = w;
      dx.still_h = h;
   }
   else
      dx9_stills_free();
   DX9_UNLOCK();
   return ok;
}

static void dx9_deinit(void)
{
   unsigned i;
   if (!dx.iface)
      return;
   dx9_tex_reset();
   free(dx.tex);
   DX9_LOCK();
   dx9_streams_free();
   dx9_stills_free();
   for (i = 0; i < DX9_SLOTS; i++)
      if (dx.target[i])
         IDirect3DTexture9_Release(dx.target[i]);
   if (dx.depth) IDirect3DSurface9_Release(dx.depth);
   if (dx.decl)  IDirect3DVertexDeclaration9_Release(dx.decl);
   if (dx.vs)    IDirect3DVertexShader9_Release(dx.vs);
   if (dx.ps)    IDirect3DPixelShader9_Release(dx.ps);
   if (dx.light_vs) IDirect3DVertexShader9_Release(dx.light_vs);
   if (dx.light_ps) IDirect3DPixelShader9_Release(dx.light_ps);
   DX9_UNLOCK();
   memset(&dx, 0, sizeof(dx));
}

/* pixels go up as B,G,R,A */
static void dx9_fill(dx9_tex_t *t, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   D3DLOCKED_RECT lr;
   RECT rc;
   unsigned x, y;
   int whole = y0 == 0 && rows == t->h;
   if (y0 >= t->h || rows > t->h - y0)
      return;
   rc.left = 0;        rc.right  = (LONG)t->w;
   rc.top  = (LONG)y0; rc.bottom = (LONG)(y0 + rows);
   if (FAILED(IDirect3DTexture9_LockRect(t->tex, 0, &lr, whole ? NULL : &rc,
               whole ? D3DLOCK_DISCARD : 0)))
      return;
   for (y = 0; y < rows; y++)
   {
      unsigned char *d = (unsigned char *)lr.pBits + (size_t)y * (size_t)lr.Pitch;
      const unsigned char *s = rgba + (size_t)y * t->w * 4;
      for (x = 0; x < t->w; x++, d += 4, s += 4)
      {
         d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
      }
   }
   IDirect3DTexture9_UnlockRect(t->tex, 0);
}

static unsigned dx9_tex_create(unsigned w, unsigned h, const unsigned char *rgba, unsigned flags)
{
   dx9_tex_t *t;
   HRESULT hr;

   if (dx.ntex == dx.tex_cap)
   {
      dx.tex_cap = dx.tex_cap ? dx.tex_cap * 2 : 4096;
      dx.tex = (dx9_tex_t *)realloc(dx.tex, sizeof(dx9_tex_t) * dx.tex_cap);
      if (!dx.tex)
         return 0;
   }
   t = &dx.tex[dx.ntex];
   memset(t, 0, sizeof(*t));
   t->w = w;
   t->h = h;
   t->flags = flags;
   DX9_LOCK();
   /* dynamic and in the default pool: lockable on a Direct3D9Ex device too */
   hr = IDirect3DDevice9_CreateTexture(dx.dev, w, h, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8,
         D3DPOOL_DEFAULT, &t->tex, NULL);
   if (SUCCEEDED(hr) && rgba)
      dx9_fill(t, rgba, 0, t->h);
   DX9_UNLOCK();
   if (FAILED(hr))
      return 0;
   return ++dx.ntex;
}

static void dx9_tex_update(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   if (!tex || tex > dx.ntex)
      return;
   DX9_LOCK();
   dx9_fill(&dx.tex[tex - 1], rgba, y0, rows);
   DX9_UNLOCK();
}

/* no store: Direct3D 9 has no copy from one vertex buffer to another */
static int dx9_set_capacity(unsigned nv, unsigned ni, unsigned ns)
{
   int ok;
   DX9_LOCK();
   dx9_streams_free();
   dx.cap_v = nv;
   dx.cap_i = ni;
   ok = SUCCEEDED(IDirect3DDevice9_CreateVertexBuffer(dx.dev, nv * (UINT)sizeof(hw_vertex_t),
               D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &dx.vb, NULL))
      && SUCCEEDED(IDirect3DDevice9_CreateIndexBuffer(dx.dev, ni * 4,
               D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, D3DFMT_INDEX32, D3DPOOL_DEFAULT, &dx.ib, NULL));
   DX9_UNLOCK();
   return ok;
}

static int dx9_frame_begin(unsigned width, unsigned height,
      hw_vertex_t **vertices, unsigned **indices)
{
   void *pv = NULL, *pi = NULL;

   if (!dx9_fetch() || !dx.vb || !dx.ib)
      return 0;
   dx.cur = dx.iface->get_sync_index(dx.iface->handle) % DX9_SLOTS;
   /* not with the device held: the frontend needs it to finish */
   dx.iface->wait_sync_index(dx.iface->handle);
   DX9_LOCK();
   /* the frame's size changed: an event */
   if (!dx.target[dx.cur] || dx.tw[dx.cur] != width || dx.th[dx.cur] != height)
   {
      if (dx.target[dx.cur])
         IDirect3DTexture9_Release(dx.target[dx.cur]);
      dx.target[dx.cur] = NULL;
      if (FAILED(IDirect3DDevice9_CreateTexture(dx.dev, width, height, 1, D3DUSAGE_RENDERTARGET,
                  D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &dx.target[dx.cur], NULL)))
         goto fail;
      dx.tw[dx.cur] = width;
      dx.th[dx.cur] = height;
   }
   if (!dx.depth || dx.dw != width || dx.dh != height)
   {
      if (dx.depth)
         IDirect3DSurface9_Release(dx.depth);
      dx.depth = NULL;
      if (FAILED(IDirect3DDevice9_CreateDepthStencilSurface(dx.dev, width, height, D3DFMT_D24S8,
                  D3DMULTISAMPLE_NONE, 0, TRUE, &dx.depth, NULL)))
         goto fail;
      dx.dw = width;
      dx.dh = height;
   }
   if (FAILED(IDirect3DVertexBuffer9_Lock(dx.vb, 0, 0, &pv, D3DLOCK_DISCARD)))
      goto fail;
   if (FAILED(IDirect3DIndexBuffer9_Lock(dx.ib, 0, 0, &pi, D3DLOCK_DISCARD)))
   {
      IDirect3DVertexBuffer9_Unlock(dx.vb);
      goto fail;
   }
   *vertices = (hw_vertex_t *)pv;
   *indices  = (unsigned *)pi;
   dx.in_frame = 1;
   return 1;
fail:
   DX9_UNLOCK();
   return 0;
}

static void dx9_set_state(int state)
{
   int depth = state != HW_ST_SKYBG && state != HW_ST_2D;
   int write = state == HW_ST_SKYMASK || state == HW_ST_OPAQUE || state == HW_ST_MASKED;
   int added = state == HW_ST_ADD || state == HW_ST_LIGHT;
   int blend = state == HW_ST_TRANS || state == HW_ST_2D || added;

   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_ZENABLE, depth ? D3DZB_TRUE : D3DZB_FALSE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_ZWRITEENABLE, write);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_COLORWRITEENABLE, state == HW_ST_SKYMASK ? 0 : 0xf);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_ALPHABLENDENABLE, blend);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_DESTBLEND,
         added ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
}

static void dx9_still_copy(int still, unsigned target)
{
   IDirect3DSurface9 *from = NULL, *to = NULL;
   if (!dx.still[still] || !dx.target[target]
         || dx.tw[target] != dx.still_w || dx.th[target] != dx.still_h)
      return;
   if (SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(dx.target[target], 0, &from))
         && SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(dx.still[still], 0, &to)))
      IDirect3DDevice9_StretchRect(dx.dev, from, NULL, to, NULL, D3DTEXF_NONE);
   if (from) IDirect3DSurface9_Release(from);
   if (to)   IDirect3DSurface9_Release(to);
}

static void dx9_frame_end(const hw_frame_t *f)
{
   IDirect3DSurface9 *surf = NULL;
   D3DVIEWPORT9 vp;
   unsigned i;
   int last_state = -1, last_view = -1, last_light = 0;
   unsigned last_tex = 0;

   if (!dx.in_frame)
      return;
   dx.in_frame = 0;
   IDirect3DVertexBuffer9_Unlock(dx.vb);
   IDirect3DIndexBuffer9_Unlock(dx.ib);

   if (FAILED(IDirect3DTexture9_GetSurfaceLevel(dx.target[dx.cur], 0, &surf)))
   {
      DX9_UNLOCK();
      return;
   }
   /* before anything is drawn: with one target it is this one */
   if (f->take_shown)
      dx9_still_copy(0, dx.shown);
   /* the frontend has had the device: every state is set again */
   IDirect3DDevice9_SetRenderTarget(dx.dev, 0, surf);
   IDirect3DDevice9_SetDepthStencilSurface(dx.dev, dx.depth);
   vp.X = vp.Y = 0;
   vp.Width = f->width;
   vp.Height = f->height;
   vp.MinZ = 0.0f;
   vp.MaxZ = 1.0f;
   IDirect3DDevice9_SetViewport(dx.dev, &vp);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_SCISSORTESTENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_ZWRITEENABLE, TRUE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_COLORWRITEENABLE, 0xf);
   IDirect3DDevice9_Clear(dx.dev, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
   if (FAILED(IDirect3DDevice9_BeginScene(dx.dev)))
   {
      IDirect3DSurface9_Release(surf);
      DX9_UNLOCK();
      return;
   }
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_CULLMODE, D3DCULL_NONE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_ALPHATESTENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_STENCILENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_FOGENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_LIGHTING, FALSE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_FILLMODE, D3DFILL_SOLID);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_SRGBWRITEENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
   IDirect3DDevice9_SetRenderState(dx.dev, D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
   IDirect3DDevice9_SetVertexDeclaration(dx.dev, dx.decl);
   IDirect3DDevice9_SetStreamSource(dx.dev, 0, dx.vb, 0, sizeof(hw_vertex_t));
   IDirect3DDevice9_SetIndices(dx.dev, dx.ib);
   IDirect3DDevice9_SetVertexShader(dx.dev, dx.vs);
   IDirect3DDevice9_SetPixelShader(dx.dev, dx.ps);
   IDirect3DDevice9_SetSamplerState(dx.dev, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
   IDirect3DDevice9_SetSamplerState(dx.dev, 0, D3DSAMP_SRGBTEXTURE, FALSE);
   IDirect3DDevice9_SetTexture(dx.dev, 1, (IDirect3DBaseTexture9 *)
         (f->map && f->map <= dx.ntex ? dx.tex[f->map - 1].tex : NULL));
   IDirect3DDevice9_SetSamplerState(dx.dev, 1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
   IDirect3DDevice9_SetSamplerState(dx.dev, 1, D3DSAMP_SRGBTEXTURE, FALSE);
   IDirect3DDevice9_SetSamplerState(dx.dev, 1, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
   IDirect3DDevice9_SetSamplerState(dx.dev, 1, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
   IDirect3DDevice9_SetSamplerState(dx.dev, 1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
   IDirect3DDevice9_SetSamplerState(dx.dev, 1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
   /* vertex constants: c0-c3 the matrix by columns, c4 the light plane,
    * c5 half a pixel in clip space; pixel constant c0 the parameters.  For
    * a light the vertex's c5 is where it is and c6 the half pixel, and the
    * pixel's c1 and c2 are the light */

   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      if (b->state != last_state || b->view != last_view || b->light != last_light)
      {
         float p[4], hp[4];
         p[0] = b->state == HW_ST_MASKED ? 0.5f
            : (b->state == HW_ST_TRANS || b->state == HW_ST_ADD || b->state == HW_ST_2D) ? 1.0f / 255.0f : 0.0f;
         HW_FRAME_LIGHT(f, b->state, b->view, p + 1);
         if (b->view != HW_VIEW_2D)
         {
            vp.X = (DWORD)f->vp_x; vp.Y = (DWORD)f->vp_y;
            vp.Width = (DWORD)f->vp_w; vp.Height = (DWORD)f->vp_h;
         }
         else
         {
            vp.X = vp.Y = 0;
            vp.Width = f->width; vp.Height = f->height;
         }
         if (b->view != last_view)
            IDirect3DDevice9_SetViewport(dx.dev, &vp);
         hp[0] = 1.0f / (float)vp.Width;
         hp[1] = 1.0f / (float)vp.Height;
         hp[2] = hp[3] = 0.0f;
         dx9_set_state(b->state);
         IDirect3DDevice9_SetVertexShaderConstantF(dx.dev, 0, f->mvp[b->view], 4);
         IDirect3DDevice9_SetVertexShaderConstantF(dx.dev, 4, f->lightplane[b->view], 1);
         if ((b->state == HW_ST_LIGHT) != (last_state == HW_ST_LIGHT))
         {
            IDirect3DDevice9_SetVertexShader(dx.dev, b->state == HW_ST_LIGHT ? dx.light_vs : dx.vs);
            IDirect3DDevice9_SetPixelShader(dx.dev, b->state == HW_ST_LIGHT ? dx.light_ps : dx.ps);
         }
         if (b->state == HW_ST_LIGHT)
         {
            const hw_light_t *l = &f->lights[b->light];
            IDirect3DDevice9_SetVertexShaderConstantF(dx.dev, 5, l->at, 1);
            IDirect3DDevice9_SetPixelShaderConstantF(dx.dev, 1, l->at, 1);
            IDirect3DDevice9_SetPixelShaderConstantF(dx.dev, 2, l->hue, 1);
         }
         IDirect3DDevice9_SetVertexShaderConstantF(dx.dev, b->state == HW_ST_LIGHT ? 6 : 5, hp, 1);
         IDirect3DDevice9_SetPixelShaderConstantF(dx.dev, 0, p, 1);
         last_state = b->state;
         last_light = b->light;
         last_view  = b->view;
      }
      if (b->tex != last_tex && b->tex && (b->tex <= dx.ntex || b->tex >= HW_TEX_STILL))
      {
         int still = b->tex >= HW_TEX_STILL;
         unsigned flags = still ? 0 : dx.tex[b->tex - 1].flags;
         DWORD filter = (flags & HW_TEX_LINEAR) ? D3DTEXF_LINEAR : D3DTEXF_POINT;
         DWORD addr   = (flags & HW_TEX_REPEAT) ? D3DTADDRESS_WRAP : D3DTADDRESS_CLAMP;
         IDirect3DDevice9_SetTexture(dx.dev, 0, (IDirect3DBaseTexture9 *)
               (still ? dx.still[b->tex - HW_TEX_STILL] : dx.tex[b->tex - 1].tex));
         IDirect3DDevice9_SetSamplerState(dx.dev, 0, D3DSAMP_MINFILTER, filter);
         IDirect3DDevice9_SetSamplerState(dx.dev, 0, D3DSAMP_MAGFILTER, filter);
         IDirect3DDevice9_SetSamplerState(dx.dev, 0, D3DSAMP_ADDRESSU, addr);
         IDirect3DDevice9_SetSamplerState(dx.dev, 0, D3DSAMP_ADDRESSV, addr);
         last_tex = b->tex;
      }
      if (last_tex)
         IDirect3DDevice9_DrawIndexedPrimitive(dx.dev, D3DPT_TRIANGLELIST, 0, 0, f->num_vertices,
               b->first_index, b->num_indices / 3);
   }
   IDirect3DDevice9_EndScene(dx.dev);
   IDirect3DDevice9_SetTexture(dx.dev, 0, NULL);
   IDirect3DDevice9_SetTexture(dx.dev, 1, NULL);
   if (f->grab)
      dx9_still_copy(f->grab - 1, dx.cur);
   IDirect3DSurface9_Release(surf);
   if (!f->unseen)
   {
      dx.iface->set_texture(dx.iface->handle, dx.target[dx.cur]);
      dx.shown = dx.cur;
   }
   DX9_UNLOCK();
}

static unsigned dx9_caps(void)
{
   D3DCAPS9 caps;
   unsigned c = 0;
   memset(&caps, 0, sizeof(caps));
   DX9_LOCK();
   IDirect3DDevice9_GetDeviceCaps(dx.dev, &caps);
   DX9_UNLOCK();
   /* any size repeats unless the device is power-of-two only */
   if (!(caps.TextureCaps & D3DPTEXTURECAPS_POW2))
      c |= HW_CAP_NPOT_REPEAT;
   return c;
}

const hw_backend_t hw_backend_d3d9 =
{
   "Direct3D 9",
   HW_CAP_DEPTH_ZERO_ONE | HW_CAP_SHOWN,
   dx9_init,
   dx9_deinit,
   dx9_tex_create,
   dx9_tex_update,
   dx9_tex_reset,
   dx9_set_capacity,
   dx9_set_stills,
   dx9_frame_begin,
   dx9_frame_end,
   dx9_caps
};

#endif /* HAVE_HW_D3D9 && _WIN32 */
