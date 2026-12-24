/*
 * hw_d3d11.c: the Direct3D 11 renderer, on the frontend's device.
 *
 * The shaders are DXBC the tree carries (src/hw/dxbc, made by
 * tools/hw_shaders/compile.sh); nothing is compiled here, at init or at
 * a draw, and no HLSL exists in the core.  Every state object is made in
 * init.  With version 2 of the render interface the frame is one of a
 * texture per sync index, handed over without a copy, and the immediate
 * context is taken only for the frame's own span; on version 1 the frame
 * is left as the shader resource at pixel shader slot 0.
 */
#if defined(HAVE_HW_D3D11) && defined(_WIN32)

#define COBJMACROS
#define CINTERFACE
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <d3d11.h>

#include "libretro.h"
#include "libretro_d3d11.h"
#include "hw_rhi.h"

#include "dxbc/world_vert.h"
#include "dxbc/world_frag.h"
#include "dxbc/world_hdr_frag.h"
#include "dxbc/screen_vert.h"
#include "dxbc/encode_frag.h"
#include "dxbc/light_vert.h"
#include "dxbc/light_frag.h"

/* what is drawn into; with HDR that is encoded into another */
#define DX11_SCENE_FORMAT (hw_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM)

#define DX11_SLOTS 8

typedef struct dx11_tex
{
   ID3D11Texture2D *tex;
   ID3D11ShaderResourceView *srv;
   unsigned w, h, flags;
} dx11_tex_t;

typedef struct dx11_target
{
   ID3D11Texture2D *color, *depth;
   ID3D11RenderTargetView *rtv;
   ID3D11Texture2D *out;                /* with HDR, color encoded */
   ID3D11RenderTargetView *out_rtv;
   ID3D11ShaderResourceView *out_srv;
   ID3D11ShaderResourceView *srv;
   ID3D11DepthStencilView *dsv;
   unsigned w, h;
} dx11_target_t;

static struct
{
   const struct retro_hw_render_interface_d3d11 *iface;
   ID3D11Device *dev;
   ID3D11DeviceContext *ctx;
   int v2, locked;
   ID3D11VertexShader *vs;
   ID3D11PixelShader *ps;
   ID3D11VertexShader *enc_vs;
   ID3D11PixelShader *enc_ps;
   ID3D11VertexShader *light_vs;
   ID3D11PixelShader *light_ps;
   ID3D11InputLayout *layout;
   ID3D11Buffer *cbuf, *vb, *ib;
   ID3D11Buffer *store;                 /* vertices kept from frame to frame */
   ID3D11BlendState *blend[4];          /* opaque, alpha, add, no colour */
   ID3D11DepthStencilState *depth[3];   /* none, test and write, test */
   ID3D11RasterizerState *raster;
   ID3D11SamplerState *sampler[2][2];
   dx11_target_t target[DX11_SLOTS];
   unsigned cur, shown;                 /* shown: the target last handed over */
   dx11_tex_t *tex;
   unsigned ntex, tex_cap;
   dx11_tex_t still[HW_STILLS];
   unsigned cap_v, cap_i;
} dx;

static int dx11_fetch(void)
{
   const struct retro_hw_render_interface_d3d11 *iface = NULL;
   if (!hw_environ || !hw_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
      return 0;
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_D3D11)
      return 0;
   dx.iface = iface;
   dx.dev   = iface->device;
   dx.ctx   = iface->context;
   dx.v2    = iface->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;
   return 1;
}

static void dx11_lock(void)
{
   if (dx.v2 && !dx.locked)
   {
      dx.iface->lock_context(dx.iface->handle);
      dx.locked = 1;
   }
}

static void dx11_unlock(void)
{
   if (dx.v2 && dx.locked)
   {
      dx.locked = 0;
      dx.iface->unlock_context(dx.iface->handle);
   }
}

static void dx11_target_free(dx11_target_t *t)
{
   if (t->rtv)   ID3D11RenderTargetView_Release(t->rtv);
   if (t->srv)   ID3D11ShaderResourceView_Release(t->srv);
   if (t->dsv)   ID3D11DepthStencilView_Release(t->dsv);
   if (t->color) ID3D11Texture2D_Release(t->color);
   if (t->out_rtv) ID3D11RenderTargetView_Release(t->out_rtv);
   if (t->out_srv) ID3D11ShaderResourceView_Release(t->out_srv);
   if (t->out)   ID3D11Texture2D_Release(t->out);
   if (t->depth) ID3D11Texture2D_Release(t->depth);
   memset(t, 0, sizeof(*t));
}

/* the frame's size changed: an event */
static int dx11_target_make(dx11_target_t *t, unsigned w, unsigned h)
{
   D3D11_TEXTURE2D_DESC td;

   dx11_target_free(t);
   memset(&td, 0, sizeof(td));
   td.Width = w;
   td.Height = h;
   td.MipLevels = 1;
   td.ArraySize = 1;
   td.Format = DX11_SCENE_FORMAT;
   td.SampleDesc.Count = 1;
   td.Usage = D3D11_USAGE_DEFAULT;
   td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
   if (FAILED(ID3D11Device_CreateTexture2D(dx.dev, &td, NULL, &t->color)))
      return 0;
   if (FAILED(ID3D11Device_CreateRenderTargetView(dx.dev, (ID3D11Resource *)t->color, NULL, &t->rtv)))
      return 0;
   if (FAILED(ID3D11Device_CreateShaderResourceView(dx.dev, (ID3D11Resource *)t->color, NULL, &t->srv)))
      return 0;
   if (hw_hdr)
   {
      td.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
      if (FAILED(ID3D11Device_CreateTexture2D(dx.dev, &td, NULL, &t->out))
            || FAILED(ID3D11Device_CreateRenderTargetView(dx.dev, (ID3D11Resource *)t->out, NULL, &t->out_rtv))
            || FAILED(ID3D11Device_CreateShaderResourceView(dx.dev, (ID3D11Resource *)t->out, NULL, &t->out_srv)))
         return 0;
   }
   td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
   if (FAILED(ID3D11Device_CreateTexture2D(dx.dev, &td, NULL, &t->depth)))
      return 0;
   if (FAILED(ID3D11Device_CreateDepthStencilView(dx.dev, (ID3D11Resource *)t->depth, NULL, &t->dsv)))
      return 0;
   t->w = w;
   t->h = h;
   return 1;
}

static void dx11_streams_free(void)
{
   if (dx.vb) ID3D11Buffer_Release(dx.vb);
   if (dx.ib) ID3D11Buffer_Release(dx.ib);
   if (dx.store) ID3D11Buffer_Release(dx.store);
   dx.vb = dx.ib = dx.store = NULL;
}

static int dx11_set_capacity(unsigned nv, unsigned ni, unsigned ns)
{
   D3D11_BUFFER_DESC bd;
   dx11_streams_free();
   dx.cap_v = nv;
   dx.cap_i = ni;
   memset(&bd, 0, sizeof(bd));
   if (ns)
   {
      bd.Usage = D3D11_USAGE_DEFAULT;
      bd.ByteWidth = ns * (UINT)sizeof(hw_vertex_t);
      bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
      if (FAILED(ID3D11Device_CreateBuffer(dx.dev, &bd, NULL, &dx.store)))
         return 0;
   }
   bd.Usage = D3D11_USAGE_DYNAMIC;
   bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
   bd.ByteWidth = nv * (UINT)sizeof(hw_vertex_t);
   bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
   if (FAILED(ID3D11Device_CreateBuffer(dx.dev, &bd, NULL, &dx.vb)))
      return 0;
   bd.ByteWidth = ni * 4;
   bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
   return SUCCEEDED(ID3D11Device_CreateBuffer(dx.dev, &bd, NULL, &dx.ib));
}

static int dx11_init(void)
{
   static const D3D11_INPUT_ELEMENT_DESC elems[4] =
   {
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 3, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 }
   };
   D3D11_BUFFER_DESC bd;
   D3D11_BLEND_DESC bl;
   D3D11_DEPTH_STENCIL_DESC ds;
   D3D11_RASTERIZER_DESC rs;
   D3D11_SAMPLER_DESC sd;
   int i, j;

   memset(&dx, 0, sizeof(dx));
   if (!dx11_fetch())
      return 0;
   if (FAILED(ID3D11Device_CreateVertexShader(dx.dev, dxbc_world_vert, sizeof(dxbc_world_vert), NULL, &dx.vs))
         || FAILED(ID3D11Device_CreatePixelShader(dx.dev, hw_hdr ? dxbc_world_hdr_frag : dxbc_world_frag,
               hw_hdr ? sizeof(dxbc_world_hdr_frag) : sizeof(dxbc_world_frag), NULL, &dx.ps))
         || (hw_hdr && (FAILED(ID3D11Device_CreateVertexShader(dx.dev, dxbc_screen_vert, sizeof(dxbc_screen_vert), NULL, &dx.enc_vs))
               || FAILED(ID3D11Device_CreatePixelShader(dx.dev, dxbc_encode_frag, sizeof(dxbc_encode_frag), NULL, &dx.enc_ps))))
         || FAILED(ID3D11Device_CreateVertexShader(dx.dev, dxbc_light_vert, sizeof(dxbc_light_vert), NULL, &dx.light_vs))
         || FAILED(ID3D11Device_CreatePixelShader(dx.dev, dxbc_light_frag, sizeof(dxbc_light_frag), NULL, &dx.light_ps))
         || FAILED(ID3D11Device_CreateInputLayout(dx.dev, elems, 4, dxbc_world_vert, sizeof(dxbc_world_vert), &dx.layout)))
   {
      hw_log("prboom: Direct3D 11 would not take the shaders\n");
      return 0;
   }
   memset(&bd, 0, sizeof(bd));
   bd.ByteWidth = 96 + sizeof(hw_light_t);
   bd.Usage = D3D11_USAGE_DYNAMIC;
   bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
   bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
   if (FAILED(ID3D11Device_CreateBuffer(dx.dev, &bd, NULL, &dx.cbuf)))
      return 0;

   for (i = 0; i < 4; i++)
   {
      memset(&bl, 0, sizeof(bl));
      bl.RenderTarget[0].RenderTargetWriteMask = i == 3 ? 0 : D3D11_COLOR_WRITE_ENABLE_ALL;
      bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
      bl.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
      bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
      bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
      bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
      bl.RenderTarget[0].BlendOpAlpha = hw_hdr ? D3D11_BLEND_OP_MAX : D3D11_BLEND_OP_ADD;   /* what glows stays marked */
      if (i == 1 || i == 2)
      {
         bl.RenderTarget[0].BlendEnable = TRUE;
         bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
         bl.RenderTarget[0].DestBlend = i == 2 ? D3D11_BLEND_ONE : D3D11_BLEND_INV_SRC_ALPHA;
      }
      if (FAILED(ID3D11Device_CreateBlendState(dx.dev, &bl, &dx.blend[i])))
         return 0;
   }
   for (i = 0; i < 3; i++)
   {
      memset(&ds, 0, sizeof(ds));
      ds.DepthEnable = i != 0;
      ds.DepthWriteMask = i == 1 ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
      ds.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
      if (FAILED(ID3D11Device_CreateDepthStencilState(dx.dev, &ds, &dx.depth[i])))
         return 0;
   }
   memset(&rs, 0, sizeof(rs));
   rs.FillMode = D3D11_FILL_SOLID;
   rs.CullMode = D3D11_CULL_NONE;
   rs.DepthClipEnable = TRUE;
   if (FAILED(ID3D11Device_CreateRasterizerState(dx.dev, &rs, &dx.raster)))
      return 0;
   for (i = 0; i < 2; i++)
      for (j = 0; j < 2; j++)
      {
         memset(&sd, 0, sizeof(sd));
         sd.Filter = i ? D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_POINT;
         sd.AddressU = sd.AddressV = sd.AddressW =
            j ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_CLAMP;
         sd.MaxLOD = D3D11_FLOAT32_MAX;
         sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
         if (FAILED(ID3D11Device_CreateSamplerState(dx.dev, &sd, &dx.sampler[i][j])))
            return 0;
      }
   hw_log("prboom: Direct3D 11 renderer, render interface version %u\n", dx.iface->interface_version);
   return 1;
}

static void dx11_tex_reset(void)
{
   unsigned i;
   for (i = 0; i < dx.ntex; i++)
   {
      if (dx.tex[i].srv) ID3D11ShaderResourceView_Release(dx.tex[i].srv);
      if (dx.tex[i].tex) ID3D11Texture2D_Release(dx.tex[i].tex);
   }
   dx.ntex = 0;
}

static int dx11_set_stills(unsigned w, unsigned h)
{
   D3D11_TEXTURE2D_DESC td;
   int i;
   for (i = 0; i < HW_STILLS; i++)
   {
      if (dx.still[i].srv) ID3D11ShaderResourceView_Release(dx.still[i].srv);
      if (dx.still[i].tex) ID3D11Texture2D_Release(dx.still[i].tex);
   }
   memset(dx.still, 0, sizeof(dx.still));
   memset(&td, 0, sizeof(td));
   td.Width = w;
   td.Height = h;
   td.MipLevels = 1;
   td.ArraySize = 1;
   td.Format = DX11_SCENE_FORMAT;
   td.SampleDesc.Count = 1;
   td.Usage = D3D11_USAGE_DEFAULT;
   td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
   for (i = 0; i < HW_STILLS && w; i++)
   {
      if (FAILED(ID3D11Device_CreateTexture2D(dx.dev, &td, NULL, &dx.still[i].tex))
            || FAILED(ID3D11Device_CreateShaderResourceView(dx.dev,
                  (ID3D11Resource *)dx.still[i].tex, NULL, &dx.still[i].srv)))
         return 0;
      dx.still[i].w = w;
      dx.still[i].h = h;
   }
   return 1;
}

static void dx11_deinit(void)
{
   int i, j;
   if (!dx.dev)
      return;
   dx11_tex_reset();
   dx11_set_stills(0, 0);
   free(dx.tex);
   dx11_streams_free();
   for (i = 0; i < DX11_SLOTS; i++)
      dx11_target_free(&dx.target[i]);
   for (i = 0; i < 4; i++)
      if (dx.blend[i]) ID3D11BlendState_Release(dx.blend[i]);
   for (i = 0; i < 3; i++)
      if (dx.depth[i]) ID3D11DepthStencilState_Release(dx.depth[i]);
   for (i = 0; i < 2; i++)
      for (j = 0; j < 2; j++)
         if (dx.sampler[i][j]) ID3D11SamplerState_Release(dx.sampler[i][j]);
   if (dx.raster) ID3D11RasterizerState_Release(dx.raster);
   if (dx.cbuf)   ID3D11Buffer_Release(dx.cbuf);
   if (dx.layout) ID3D11InputLayout_Release(dx.layout);
   if (dx.vs)     ID3D11VertexShader_Release(dx.vs);
   if (dx.ps)     ID3D11PixelShader_Release(dx.ps);
   if (dx.enc_vs) ID3D11VertexShader_Release(dx.enc_vs);
   if (dx.enc_ps) ID3D11PixelShader_Release(dx.enc_ps);
   if (dx.light_vs) ID3D11VertexShader_Release(dx.light_vs);
   if (dx.light_ps) ID3D11PixelShader_Release(dx.light_ps);
   memset(&dx, 0, sizeof(dx));
}

static unsigned dx11_tex_create(unsigned w, unsigned h, const unsigned char *rgba, unsigned flags)
{
   D3D11_TEXTURE2D_DESC td;
   D3D11_SUBRESOURCE_DATA init;
   dx11_tex_t *t;

   if (dx.ntex == dx.tex_cap)
   {
      dx.tex_cap = dx.tex_cap ? dx.tex_cap * 2 : 4096;
      dx.tex = (dx11_tex_t *)realloc(dx.tex, sizeof(dx11_tex_t) * dx.tex_cap);
      if (!dx.tex)
         return 0;
   }
   t = &dx.tex[dx.ntex];
   memset(t, 0, sizeof(*t));
   memset(&td, 0, sizeof(td));
   td.Width = w;
   td.Height = h;
   td.MipLevels = 1;
   td.ArraySize = 1;
   td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   td.SampleDesc.Count = 1;
   td.Usage = D3D11_USAGE_DEFAULT;
   td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
   init.pSysMem = rgba;
   init.SysMemPitch = w * 4;
   init.SysMemSlicePitch = 0;
   /* device calls are free-threaded: no context is needed here */
   if (FAILED(ID3D11Device_CreateTexture2D(dx.dev, &td, rgba ? &init : NULL, &t->tex)))
      return 0;
   if (FAILED(ID3D11Device_CreateShaderResourceView(dx.dev, (ID3D11Resource *)t->tex, NULL, &t->srv)))
   {
      ID3D11Texture2D_Release(t->tex);
      return 0;
   }
   t->w = w;
   t->h = h;
   t->flags = flags;
   return ++dx.ntex;
}

/* called inside the frame, with the context held */
static void dx11_tex_update(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   dx11_tex_t *t;
   D3D11_BOX box;
   if (!tex || tex > dx.ntex)
      return;
   t = &dx.tex[tex - 1];
   if (y0 >= t->h || rows > t->h - y0)
      return;
   box.left = 0;  box.right  = t->w;
   box.top  = y0; box.bottom = y0 + rows;
   box.front = 0; box.back   = 1;
   ID3D11DeviceContext_UpdateSubresource(dx.ctx, (ID3D11Resource *)t->tex, 0, &box, rgba, t->w * 4, 0);
}

static int dx11_frame_begin(unsigned width, unsigned height,
      hw_vertex_t **vertices, unsigned **indices)
{
   D3D11_MAPPED_SUBRESOURCE mv, mi;
   dx11_target_t *t;

   if (!dx11_fetch() || !dx.vb || !dx.ib)
      return 0;
   dx.cur = 0;
   if (dx.v2)
   {
      dx.cur = dx.iface->get_sync_index(dx.iface->handle) % DX11_SLOTS;
      dx.iface->wait_sync_index(dx.iface->handle);
   }
   t = &dx.target[dx.cur];
   if (t->w != width || t->h != height)
      if (!dx11_target_make(t, width, height))
         return 0;
   dx11_lock();
   if (FAILED(ID3D11DeviceContext_Map(dx.ctx, (ID3D11Resource *)dx.vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mv)))
   {
      dx11_unlock();
      return 0;
   }
   if (FAILED(ID3D11DeviceContext_Map(dx.ctx, (ID3D11Resource *)dx.ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &mi)))
   {
      ID3D11DeviceContext_Unmap(dx.ctx, (ID3D11Resource *)dx.vb, 0);
      dx11_unlock();
      return 0;
   }
   *vertices = (hw_vertex_t *)mv.pData;
   *indices  = (unsigned *)mi.pData;
   return 1;
}

static void dx11_block(const hw_frame_t *f, int state, int view, unsigned light)
{
   D3D11_MAPPED_SUBRESOURCE m;
   float ref = 0.0f;
   if (state == HW_ST_MASKED)
      ref = 0.5f;
   else if (state == HW_ST_TRANS || state == HW_ST_ADD || state == HW_ST_2D)
      ref = 1.0f / 255.0f;
   if (SUCCEEDED(ID3D11DeviceContext_Map(dx.ctx, (ID3D11Resource *)dx.cbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
   {
      float *blk = (float *)m.pData;
      memcpy(blk, f->mvp[view], sizeof(float) * 16);
      memcpy(blk + 16, f->lightplane[view], sizeof(float) * 4);
      blk[20] = ref;
      HW_FRAME_LIGHT(f, state, view, blk + 21);
      if (state == HW_ST_LIGHT)
         memcpy(blk + 24, &f->lights[light], sizeof(hw_light_t));
      else
         blk[24] = f->glow;
      ID3D11DeviceContext_Unmap(dx.ctx, (ID3D11Resource *)dx.cbuf, 0);
   }
}

/* the frame as HDR10, from what was drawn */
static void dx11_encode(const hw_frame_t *f, dx11_target_t *t)
{
   static const float factor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
   D3D11_MAPPED_SUBRESOURCE m;
   D3D11_VIEWPORT vp;
   ID3D11DeviceContext_OMSetRenderTargets(dx.ctx, 1, &t->out_rtv, NULL);
   if (SUCCEEDED(ID3D11DeviceContext_Map(dx.ctx, (ID3D11Resource *)dx.cbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
   {
      float *blk = (float *)m.pData;
      memcpy(blk, f->grade, sizeof(float) * 16);
      blk[16] = 2.0f; blk[17] = -2.0f; blk[18] = -1.0f; blk[19] = 1.0f;
      ID3D11DeviceContext_Unmap(dx.ctx, (ID3D11Resource *)dx.cbuf, 0);
   }
   vp.TopLeftX = vp.TopLeftY = 0.0f;
   vp.Width = (float)f->width; vp.Height = (float)f->height;
   vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
   ID3D11DeviceContext_RSSetViewports(dx.ctx, 1, &vp);
   ID3D11DeviceContext_IASetInputLayout(dx.ctx, NULL);
   ID3D11DeviceContext_VSSetShader(dx.ctx, dx.enc_vs, NULL, 0);
   ID3D11DeviceContext_PSSetShader(dx.ctx, dx.enc_ps, NULL, 0);
   ID3D11DeviceContext_OMSetBlendState(dx.ctx, dx.blend[0], factor, 0xffffffffu);
   ID3D11DeviceContext_OMSetDepthStencilState(dx.ctx, dx.depth[0], 0);
   ID3D11DeviceContext_PSSetShaderResources(dx.ctx, 0, 1, &t->srv);
   ID3D11DeviceContext_Draw(dx.ctx, 3, 0);
   ID3D11DeviceContext_OMSetRenderTargets(dx.ctx, 0, NULL, NULL);
}

static void dx11_still_copy(const dx11_tex_t *to, const dx11_target_t *from)
{
   if (to->srv && from->color && to->w == from->w && to->h == from->h)
      ID3D11DeviceContext_CopyResource(dx.ctx, (ID3D11Resource *)to->tex, (ID3D11Resource *)from->color);
}

static void dx11_frame_end(const hw_frame_t *f)
{
   dx11_target_t *t = &dx.target[dx.cur];
   static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   static const float factor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
   ID3D11ShaderResourceView *none = NULL;
   D3D11_VIEWPORT vp;
   UINT stride = sizeof(hw_vertex_t), offset = 0;
   unsigned i;
   int last_state = -1, last_view = -1, last_store = 0, last_light = 0;
   unsigned last_tex = 0;

   ID3D11DeviceContext_Unmap(dx.ctx, (ID3D11Resource *)dx.vb, 0);
   ID3D11DeviceContext_Unmap(dx.ctx, (ID3D11Resource *)dx.ib, 0);

   /* the frontend has had the context: everything is set again */
   ID3D11DeviceContext_PSSetShaderResources(dx.ctx, 0, 1, &none);
   /* before anything is drawn: with one target it is this one */
   if (f->take_shown)
   {
      ID3D11DeviceContext_OMSetRenderTargets(dx.ctx, 0, NULL, NULL);
      dx11_still_copy(&dx.still[0], &dx.target[dx.shown]);
   }
   ID3D11DeviceContext_OMSetRenderTargets(dx.ctx, 1, &t->rtv, t->dsv);
   ID3D11DeviceContext_ClearRenderTargetView(dx.ctx, t->rtv, black);
   ID3D11DeviceContext_ClearDepthStencilView(dx.ctx, t->dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
   ID3D11DeviceContext_IASetInputLayout(dx.ctx, dx.layout);
   ID3D11DeviceContext_IASetPrimitiveTopology(dx.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   ID3D11DeviceContext_IASetVertexBuffers(dx.ctx, 0, 1, &dx.vb, &stride, &offset);
   ID3D11DeviceContext_IASetIndexBuffer(dx.ctx, dx.ib, DXGI_FORMAT_R32_UINT, 0);
   ID3D11DeviceContext_VSSetShader(dx.ctx, dx.vs, NULL, 0);
   ID3D11DeviceContext_PSSetShader(dx.ctx, dx.ps, NULL, 0);
   ID3D11DeviceContext_GSSetShader(dx.ctx, NULL, NULL, 0);
   ID3D11DeviceContext_HSSetShader(dx.ctx, NULL, NULL, 0);
   ID3D11DeviceContext_DSSetShader(dx.ctx, NULL, NULL, 0);
   ID3D11DeviceContext_VSSetConstantBuffers(dx.ctx, 0, 1, &dx.cbuf);
   ID3D11DeviceContext_PSSetConstantBuffers(dx.ctx, 0, 1, &dx.cbuf);
   ID3D11DeviceContext_RSSetState(dx.ctx, dx.raster);
   if (f->map && f->map <= dx.ntex)
      ID3D11DeviceContext_PSSetShaderResources(dx.ctx, 1, 1, &dx.tex[f->map - 1].srv);
   ID3D11DeviceContext_PSSetSamplers(dx.ctx, 1, 1, &dx.sampler[1][0]);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;

   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      if (b->state != last_state || b->view != last_view || b->light != last_light)
      {
         int st = b->state;
         int depth = (st == HW_ST_SKYBG || st == HW_ST_2D) ? 0
            : (st == HW_ST_TRANS || st == HW_ST_ADD || st == HW_ST_LIGHT) ? 2 : 1;
         int blend = st == HW_ST_SKYMASK ? 3 : (st == HW_ST_ADD || st == HW_ST_LIGHT) ? 2
            : (st == HW_ST_TRANS || st == HW_ST_2D) ? 1 : 0;
         if (b->view != last_view)
         {
            if (b->view != HW_VIEW_2D)
            {
               vp.TopLeftX = (float)f->vp_x; vp.TopLeftY = (float)f->vp_y;
               vp.Width = (float)f->vp_w;    vp.Height = (float)f->vp_h;
            }
            else
            {
               vp.TopLeftX = vp.TopLeftY = 0.0f;
               vp.Width = (float)f->width;   vp.Height = (float)f->height;
            }
            ID3D11DeviceContext_RSSetViewports(dx.ctx, 1, &vp);
         }
         ID3D11DeviceContext_OMSetBlendState(dx.ctx, dx.blend[blend], factor, 0xffffffffu);
         ID3D11DeviceContext_OMSetDepthStencilState(dx.ctx, dx.depth[depth], 0);
         if ((st == HW_ST_LIGHT) != (last_state == HW_ST_LIGHT))
         {
            ID3D11DeviceContext_VSSetShader(dx.ctx, st == HW_ST_LIGHT ? dx.light_vs : dx.vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(dx.ctx, st == HW_ST_LIGHT ? dx.light_ps : dx.ps, NULL, 0);
         }
         dx11_block(f, b->state, b->view, b->light);
         last_state = b->state;
         last_light = b->light;
         last_view  = b->view;
      }
      if (b->tex != last_tex && b->tex && (b->tex <= dx.ntex || b->tex >= HW_TEX_STILL))
      {
         const dx11_tex_t *tx = b->tex >= HW_TEX_STILL ? &dx.still[b->tex - HW_TEX_STILL]
            : &dx.tex[b->tex - 1];
         ID3D11DeviceContext_PSSetShaderResources(dx.ctx, 0, 1, (ID3D11ShaderResourceView **)&tx->srv);
         ID3D11DeviceContext_PSSetSamplers(dx.ctx, 0, 1,
               &dx.sampler[(tx->flags & HW_TEX_LINEAR) ? 1 : 0][(tx->flags & HW_TEX_REPEAT) ? 1 : 0]);
         last_tex = b->tex;
      }
      if (b->store != last_store)
      {
         ID3D11DeviceContext_IASetVertexBuffers(dx.ctx, 0, 1, b->store ? &dx.store : &dx.vb,
               &stride, &offset);
         last_store = b->store;
      }
      if (last_tex)
         ID3D11DeviceContext_DrawIndexed(dx.ctx, b->num_indices, b->first_index, 0);
   }

   /* what the frame leaves in the store, from its stream */
   for (i = 0; i < f->num_keeps; i++)
   {
      const hw_keep_t *k = &f->keeps[i];
      D3D11_BOX box;
      box.left   = k->from * stride;
      box.right  = (k->from + k->count) * stride;
      box.top    = box.front = 0;
      box.bottom = box.back = 1;
      ID3D11DeviceContext_CopySubresourceRegion(dx.ctx, (ID3D11Resource *)dx.store, 0,
            k->to * stride, 0, 0, (ID3D11Resource *)dx.vb, 0, &box);
   }

   /* the target stops being one before it is read */
   ID3D11DeviceContext_OMSetRenderTargets(dx.ctx, 0, NULL, NULL);
   ID3D11DeviceContext_PSSetShaderResources(dx.ctx, 0, 1, &none);
   if (f->grab)
      dx11_still_copy(&dx.still[f->grab - 1], t);
   if (hw_hdr && !f->unseen)
   {
      dx11_encode(f, t);
      ID3D11DeviceContext_PSSetShaderResources(dx.ctx, 0, 1, &none);
   }
   if (!f->unseen)
      dx.shown = dx.cur;
   if (dx.v2)
   {
      if (!f->unseen)
         dx.iface->set_texture(dx.iface->handle, hw_hdr ? t->out : t->color);
      dx11_unlock();
   }
   else
      ID3D11DeviceContext_PSSetShaderResources(dx.ctx, 0, 1, hw_hdr ? &t->out_srv : &t->srv);
}

const hw_backend_t hw_backend_d3d11 =
{
   "Direct3D 11",
   HW_CAP_DEPTH_ZERO_ONE | HW_CAP_NPOT_REPEAT | HW_CAP_STORE | HW_CAP_SHOWN,
   dx11_init,
   dx11_deinit,
   dx11_tex_create,
   dx11_tex_update,
   dx11_tex_reset,
   dx11_set_capacity,
   dx11_set_stills,
   dx11_frame_begin,
   dx11_frame_end,
   NULL
};

#endif /* HAVE_HW_D3D11 && _WIN32 */
