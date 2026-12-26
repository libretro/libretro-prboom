/* hw_host_d3d.c: see hw_host_d3d.h. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "libretro.h"
#include "libretro_d3d9.h"
#include "libretro_d3d11.h"
#include "libretro_d3d12.h"
#include "hw_host_d3d.h"

#define SYNCS 3

static enum retro_hw_context_type kind;
static unsigned sync_index, want_version = 1;
static int held, faults;

static void fault(const char *what, long hr)
{
   if (faults++ < 8)
      fprintf(stderr, "hw_host: Direct3D: %s (0x%lx)\n", what, (unsigned long)hr);
}

static unsigned get_sync_index(void *h) { (void)h; return sync_index; }
static unsigned get_sync_index_mask(void *h) { (void)h; return (1u << SYNCS) - 1u; }
static bool lock_context(void *h) { (void)h; held++; return true; }
static void unlock_context(void *h)
{
   (void)h;
   if (--held < 0)
      fault("context released more often than it was taken", 0);
}
static void wait_nothing(void *h)
{
   (void)h;
   if (held)
      fault("waited for the frontend with the context held", 0);
}

/* --- Direct3D 9 -------------------------------------------------------- */

static IDirect3D9 *d9;
static IDirect3DDevice9 *dev9;
static LPDIRECT3DTEXTURE9 tex9;
static HWND window;
static void set_texture9(void *h, LPDIRECT3DTEXTURE9 t) { (void)h; tex9 = t; }
static struct retro_hw_render_interface_d3d9 iface9;

/* HOST_D3D9_SM2: the device is one of shader model 2 and holds the core to
 * it.  Its capabilities say so, and what such a device would refuse is a
 * fault: a shader of model 3 or longer than 64 arithmetic and 32 texture
 * instructions, UBYTE4N, 32-bit indices, and a texture of odd size that
 * repeats.  HOST_D3D9_SM2=mixed: its vertex shaders are 3.0, as where the
 * CPU does the vertices.  With or without it, a draw whose two shaders are
 * of two models is one. */
static IDirect3DDevice9Vtbl real9, held9;
static const char *sm2;
static struct { const void *shader; int model; } made9[16];
static unsigned made9_n;
static int model_vs, model_ps;
static unsigned draws9;

/* a shader is of model 2 at most, and a pixel's of 64 + 32 instructions */
static int fits_sm2(const DWORD *code, int pixel)
{
   unsigned alu = 0, tex = 0;
   const DWORD *at = code + 1;
   if ((*code & 0xffffu) > 0x0200u)
      return 0;
   for (; (*at & 0xffffu) != D3DSIO_END; at++)
   {
      DWORD op = *at & D3DSI_OPCODE_MASK;
      if (op == D3DSIO_COMMENT)
      {
         at += (*at & D3DSI_COMMENTSIZE_MASK) >> D3DSI_COMMENTSIZE_SHIFT;
         continue;
      }
      if (op == D3DSIO_TEX)
         tex++;
      else if (op == D3DSIO_LRP || op == D3DSIO_POW || op == D3DSIO_DP2ADD)
         alu += op == D3DSIO_POW ? 3 : 2;
      else if (op == D3DSIO_NRM || op == D3DSIO_CRS || op == D3DSIO_M3x3)
         alu += op == D3DSIO_CRS ? 2 : 3;
      else if (op == D3DSIO_SINCOS)
         alu += 8;
      else if (op != D3DSIO_DCL && op != D3DSIO_DEF && op != D3DSIO_NOP)
         alu++;
      at += (*at & D3DSI_INSTLENGTH_MASK) >> D3DSI_INSTLENGTH_SHIFT;
   }
   if (pixel)
      fprintf(stderr, "hw_host: a ps_2_0 of %u + %u instructions\n", alu, tex);
   return !pixel || (alu <= 64 && tex <= 32);
}

static HRESULT made(const DWORD *code, const void *shader, HRESULT hr)
{
   if (SUCCEEDED(hr) && made9_n < sizeof(made9) / sizeof(made9[0]))
   {
      made9[made9_n].shader  = shader;
      made9[made9_n++].model = (int)(*code >> 8 & 0xff);
   }
   return hr;
}
static int model_of(const void *shader)
{
   unsigned i = made9_n;
   while (i--)
      if (made9[i].shader == shader)
         return made9[i].model;
   return 0;
}

static HRESULT WINAPI caps9(IDirect3DDevice9 *d, D3DCAPS9 *caps)
{
   HRESULT hr = real9.GetDeviceCaps(d, caps);
   if (sm2)
   {
      if (strcmp(sm2, "mixed"))
         caps->VertexShaderVersion = D3DVS_VERSION(2, 0);
      caps->PixelShaderVersion   = D3DPS_VERSION(2, 0);
      caps->MaxVertexShaderConst = 256;
      caps->DeclTypes           &= ~(DWORD)D3DDTCAPS_UBYTE4N;
      caps->MaxVertexIndex       = 0xffff;
      caps->MaxPrimitiveCount    = 0xffff;
      caps->TextureCaps         |= D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL;
   }
   return hr;
}
static HRESULT WINAPI vs9(IDirect3DDevice9 *d, const DWORD *code, IDirect3DVertexShader9 **to)
{
   HRESULT hr;
   if (sm2 && !fits_sm2(code, 0))
      fault("a vertex shader a shader model 2 device does not take", 0);
   hr = real9.CreateVertexShader(d, code, to);
   return made(code, *to, hr);
}
static HRESULT WINAPI ps9(IDirect3DDevice9 *d, const DWORD *code, IDirect3DPixelShader9 **to)
{
   HRESULT hr;
   if (sm2 && !fits_sm2(code, 1))
      fault("a pixel shader a shader model 2 device does not take", 0);
   hr = real9.CreatePixelShader(d, code, to);
   return made(code, *to, hr);
}
static HRESULT WINAPI set_vs9(IDirect3DDevice9 *d, IDirect3DVertexShader9 *s)
{
   model_vs = model_of(s);
   return real9.SetVertexShader(d, s);
}
static HRESULT WINAPI set_ps9(IDirect3DDevice9 *d, IDirect3DPixelShader9 *s)
{
   model_ps = model_of(s);
   return real9.SetPixelShader(d, s);
}
static HRESULT WINAPI decl9(IDirect3DDevice9 *d, const D3DVERTEXELEMENT9 *e, IDirect3DVertexDeclaration9 **to)
{
   const D3DVERTEXELEMENT9 *at;
   for (at = e; sm2 && at->Stream != 0xff; at++)
      if (at->Type > D3DDECLTYPE_SHORT4)
         fault("a vertex format a shader model 2 device may not have", at->Type);
   return real9.CreateVertexDeclaration(d, e, to);
}
static HRESULT WINAPI ib9(IDirect3DDevice9 *d, UINT size, DWORD usage, D3DFORMAT fmt, D3DPOOL pool,
      IDirect3DIndexBuffer9 **to, HANDLE *share)
{
   if (sm2 && fmt == D3DFMT_INDEX32)
      fault("32-bit indices on a device without", 0);
   return real9.CreateIndexBuffer(d, size, usage, fmt, pool, to, share);
}
static HRESULT WINAPI draw9(IDirect3DDevice9 *d, D3DPRIMITIVETYPE type, INT base, UINT lowest,
      UINT nv, UINT first, UINT n)
{
   draws9++;
   if (!model_vs || model_vs != model_ps)
      fault("a draw with shaders of two models", model_vs << 4 | model_ps);
   if (sm2)
   {
      IDirect3DBaseTexture9 *t = NULL;
      D3DSURFACE_DESC sd;
      DWORD u = 0, v = 0;
      if (lowest + nv > 0xffff || n > 0xffff)
         fault("a draw longer than the device takes", (long)n);
      if (SUCCEEDED(IDirect3DDevice9_GetTexture(d, 0, &t)) && t)
      {
         IDirect3DDevice9_GetSamplerState(d, 0, D3DSAMP_ADDRESSU, &u);
         IDirect3DDevice9_GetSamplerState(d, 0, D3DSAMP_ADDRESSV, &v);
         IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9 *)t, 0, &sd);
         if ((u != D3DTADDRESS_CLAMP || v != D3DTADDRESS_CLAMP)
               && ((sd.Width & (sd.Width - 1)) || (sd.Height & (sd.Height - 1))))
            fault("a texture of odd size repeats", (long)(sd.Width << 16 | sd.Height));
         IDirect3DBaseTexture9_Release(t);
      }
   }
   return real9.DrawIndexedPrimitive(d, type, base, lowest, nv, first, n);
}

static void hold9(void)
{
   sm2 = getenv("HOST_D3D9_SM2");
   real9 = held9 = *dev9->lpVtbl;
   held9.GetDeviceCaps           = caps9;
   held9.CreateVertexShader      = vs9;
   held9.CreatePixelShader       = ps9;
   held9.SetVertexShader         = set_vs9;
   held9.SetPixelShader          = set_ps9;
   held9.CreateVertexDeclaration = decl9;
   held9.CreateIndexBuffer       = ib9;
   held9.DrawIndexedPrimitive    = draw9;
   dev9->lpVtbl = &held9;
}

static int start9(void)
{
   D3DPRESENT_PARAMETERS pp;
   HRESULT hr;
   window = CreateWindowA("STATIC", "hw_host", WS_OVERLAPPEDWINDOW, 0, 0, 320, 240, NULL, NULL, NULL, NULL);
   d9 = Direct3DCreate9(D3D_SDK_VERSION);
   if (!d9)
      return 0;
   memset(&pp, 0, sizeof(pp));
   pp.Windowed = TRUE;
   pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
   pp.hDeviceWindow = window;
   pp.BackBufferWidth = 320;
   pp.BackBufferHeight = 240;
   pp.BackBufferFormat = D3DFMT_X8R8G8B8;
   hr = IDirect3D9_CreateDevice(d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
         D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED | D3DCREATE_FPU_PRESERVE,
         &pp, &dev9);
   if (FAILED(hr))
   {
      fault("no Direct3D 9 device", hr);
      return 0;
   }
   hold9();
   iface9.interface_type      = RETRO_HW_RENDER_INTERFACE_D3D9;
   iface9.interface_version   = RETRO_HW_RENDER_INTERFACE_D3D9_VERSION;
   iface9.device              = dev9;
   iface9.lock_context        = lock_context;
   iface9.unlock_context      = unlock_context;
   iface9.set_texture         = set_texture9;
   iface9.get_sync_index      = get_sync_index;
   iface9.get_sync_index_mask = get_sync_index_mask;
   iface9.wait_sync_index     = wait_nothing;
   return 1;
}

static int read9(unsigned char *rgb, unsigned w, unsigned h)
{
   IDirect3DSurface9 *from = NULL, *to = NULL;
   D3DSURFACE_DESC sd;
   D3DLOCKED_RECT lr;
   unsigned x, y;
   int ok = 0;
   HRESULT hr;
   if (!tex9 || FAILED(IDirect3DTexture9_GetSurfaceLevel(tex9, 0, &from)))
      return 0;
   IDirect3DSurface9_GetDesc(from, &sd);
   if (SUCCEEDED(hr = IDirect3DDevice9_CreateOffscreenPlainSurface(dev9, sd.Width, sd.Height,
               sd.Format, D3DPOOL_SYSTEMMEM, &to, NULL))
         && SUCCEEDED(hr = IDirect3DDevice9_GetRenderTargetData(dev9, from, to))
         && SUCCEEDED(hr = IDirect3DSurface9_LockRect(to, &lr, NULL, D3DLOCK_READONLY)))
   {
      for (y = 0; y < h && y < sd.Height; y++)
         for (x = 0; x < w && x < sd.Width; x++)
         {
            DWORD p = ((const DWORD *)((const char *)lr.pBits + (size_t)y * lr.Pitch))[x];
            unsigned char *d = rgb + ((size_t)y * w + x) * 3;
            d[0] = (unsigned char)(p >> 16); d[1] = (unsigned char)(p >> 8); d[2] = (unsigned char)p;
         }
      IDirect3DSurface9_UnlockRect(to);
      ok = 1;
   }
   else
      fault("the frame could not be read back", hr);
   if (to)
      IDirect3DSurface9_Release(to);
   IDirect3DSurface9_Release(from);
   return ok;
}

/* --- Direct3D 11 ------------------------------------------------------- */

static ID3D11Device *dev11;
static ID3D11DeviceContext *ctx11;
static ID3D11Texture2D *tex11;
static struct retro_hw_render_interface_d3d11 iface11;
static void set_texture11(void *h, ID3D11Texture2D *t)
{
   (void)h;
   if (!held)
      fault("a texture handed over without the context", 0);
   tex11 = t;
}

static int start11(void)
{
   HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
         D3D11_SDK_VERSION, &dev11, &iface11.featureLevel, &ctx11);
   if (FAILED(hr))
   {
      fault("no Direct3D 11 device", hr);
      return 0;
   }
   iface11.interface_type      = RETRO_HW_RENDER_INTERFACE_D3D11;
   iface11.interface_version   = want_version;
   iface11.device              = dev11;
   iface11.context             = ctx11;
   iface11.lock_context        = lock_context;
   iface11.unlock_context      = unlock_context;
   iface11.set_texture         = set_texture11;
   iface11.get_sync_index      = get_sync_index;
   iface11.get_sync_index_mask = get_sync_index_mask;
   iface11.wait_sync_index     = wait_nothing;
   return 1;
}

static int read11(unsigned char *rgb, unsigned w, unsigned h)
{
   ID3D11Texture2D *from = tex11, *to = NULL;
   ID3D11ShaderResourceView *srv = NULL;
   D3D11_TEXTURE2D_DESC td;
   D3D11_MAPPED_SUBRESOURCE m;
   unsigned x, y;
   HRESULT hr;
   int ok = 0;
   if (want_version < 2)
   {
      /* the frame is what is left bound at slot 0 */
      ID3D11DeviceContext_PSGetShaderResources(ctx11, 0, 1, &srv);
      if (!srv)
         return 0;
      ID3D11ShaderResourceView_GetResource(srv, (ID3D11Resource **)&from);
   }
   if (!from)
      return 0;
   ID3D11Texture2D_GetDesc(from, &td);
   td.Usage = D3D11_USAGE_STAGING;
   td.BindFlags = 0;
   td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   if (SUCCEEDED(hr = ID3D11Device_CreateTexture2D(dev11, &td, NULL, &to)))
   {
      ID3D11DeviceContext_CopyResource(ctx11, (ID3D11Resource *)to, (ID3D11Resource *)from);
      if (SUCCEEDED(hr = ID3D11DeviceContext_Map(ctx11, (ID3D11Resource *)to, 0, D3D11_MAP_READ, 0, &m)))
      {
         for (y = 0; y < h && y < td.Height && td.Format == DXGI_FORMAT_R10G10B10A2_UNORM; y++)
            host_hdr_row(rgb + (size_t)y * w * 3, (const char *)m.pData + (size_t)y * m.RowPitch, w);
         for (y = 0; y < h && y < td.Height && td.Format != DXGI_FORMAT_R10G10B10A2_UNORM; y++)
            for (x = 0; x < w && x < td.Width; x++)
               memcpy(rgb + ((size_t)y * w + x) * 3,
                     (const char *)m.pData + (size_t)y * m.RowPitch + x * 4u, 3);
         ID3D11DeviceContext_Unmap(ctx11, (ID3D11Resource *)to, 0);
         ok = 1;
      }
      ID3D11Texture2D_Release(to);
   }
   if (!ok)
      fault("the frame could not be read back", hr);
   if (srv)
   {
      ID3D11Texture2D_Release(from);
      ID3D11ShaderResourceView_Release(srv);
   }
   /* the frontend has had the context: nothing is as the core left it */
   ID3D11DeviceContext_ClearState(ctx11);
   return ok;
}

/* --- Direct3D 12 ------------------------------------------------------- */

static ID3D12Device *dev12;
static ID3D12CommandQueue *queue12;
static ID3D12CommandAllocator *alloc12;
static ID3D12GraphicsCommandList *list12;
static ID3D12Fence *fence12;
static UINT64 fence12_value;
static ID3D12Resource *tex12;
static DXGI_FORMAT fmt12;
static struct retro_hw_render_interface_d3d12 iface12;

static void set_texture12(void *h, ID3D12Resource *t, DXGI_FORMAT f)
{
   (void)h;
   tex12 = t;
   fmt12 = f;
}
static void set_texture12_fenced(void *h, ID3D12Resource *t, DXGI_FORMAT f,
      ID3D12Fence *fence, UINT64 value)
{
   (void)h;
   tex12 = t;
   fmt12 = f;
   if (fence)
      ID3D12CommandQueue_Wait(queue12, fence, value);
}

static int start12(void)
{
   D3D12_COMMAND_QUEUE_DESC qd;
   HRESULT hr = D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev12);
   if (FAILED(hr))
   {
      fault("no Direct3D 12 device", hr);
      return 0;
   }
   memset(&qd, 0, sizeof(qd));
   if (FAILED(hr = ID3D12Device_CreateCommandQueue(dev12, &qd, &IID_ID3D12CommandQueue, (void **)&queue12))
         || FAILED(hr = ID3D12Device_CreateCommandAllocator(dev12, D3D12_COMMAND_LIST_TYPE_DIRECT,
               &IID_ID3D12CommandAllocator, (void **)&alloc12))
         || FAILED(hr = ID3D12Device_CreateCommandList(dev12, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc12,
               NULL, &IID_ID3D12GraphicsCommandList, (void **)&list12))
         || FAILED(hr = ID3D12Device_CreateFence(dev12, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
               (void **)&fence12)))
   {
      fault("no Direct3D 12 queue", hr);
      return 0;
   }
   ID3D12GraphicsCommandList_Close(list12);
   iface12.interface_type      = RETRO_HW_RENDER_INTERFACE_D3D12;
   iface12.interface_version   = want_version;
   iface12.device              = dev12;
   iface12.queue               = queue12;
   iface12.required_state      = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   iface12.set_texture         = set_texture12;
   iface12.get_sync_index      = get_sync_index;
   iface12.get_sync_index_mask = get_sync_index_mask;
   iface12.wait_sync_index     = wait_nothing;
   iface12.set_texture_fenced  = set_texture12_fenced;
   return 1;
}

static void barrier12(D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
   D3D12_RESOURCE_BARRIER b;
   memset(&b, 0, sizeof(b));
   b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource   = tex12;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = from;
   b.Transition.StateAfter  = to;
   ID3D12GraphicsCommandList_ResourceBarrier(list12, 1, &b);
}

static int read12(unsigned char *rgb, unsigned w, unsigned h)
{
   D3D12_HEAP_PROPERTIES hp;
   D3D12_RESOURCE_DESC rd;
   D3D12_TEXTURE_COPY_LOCATION dst, src;
   ID3D12Resource *to = NULL;
   ID3D12CommandList *lists[1];
   unsigned pitch = (w * 4 + 255) & ~255u, x, y;
   void *map = NULL;
   HRESULT hr;
   int ok = 0;
   if (!tex12)
      return 0;
   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_READBACK;
   memset(&rd, 0, sizeof(rd));
   rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
   rd.Width = (UINT64)pitch * h;
   rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
   rd.SampleDesc.Count = 1;
   rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   if (FAILED(hr = ID3D12Device_CreateCommittedResource(dev12, &hp, D3D12_HEAP_FLAG_NONE, &rd,
               D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&to)))
   {
      fault("no memory to read the frame back to", hr);
      return 0;
   }
   ID3D12CommandAllocator_Reset(alloc12);
   ID3D12GraphicsCommandList_Reset(list12, alloc12, NULL);
   barrier12(iface12.required_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
   memset(&dst, 0, sizeof(dst));
   memset(&src, 0, sizeof(src));
   dst.pResource = to;
   dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   dst.PlacedFootprint.Footprint.Format   = fmt12;
   dst.PlacedFootprint.Footprint.Width    = w;
   dst.PlacedFootprint.Footprint.Height   = h;
   dst.PlacedFootprint.Footprint.Depth    = 1;
   dst.PlacedFootprint.Footprint.RowPitch = pitch;
   src.pResource = tex12;
   src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   ID3D12GraphicsCommandList_CopyTextureRegion(list12, &dst, 0, 0, 0, &src, NULL);
   barrier12(D3D12_RESOURCE_STATE_COPY_SOURCE, iface12.required_state);
   hr = ID3D12GraphicsCommandList_Close(list12);
   if (SUCCEEDED(hr))
   {
      lists[0] = (ID3D12CommandList *)list12;
      ID3D12CommandQueue_ExecuteCommandLists(queue12, 1, lists);
      ID3D12CommandQueue_Signal(queue12, fence12, ++fence12_value);
      ID3D12Fence_SetEventOnCompletion(fence12, fence12_value, NULL);
      hr = ID3D12Resource_Map(to, 0, NULL, &map);
   }
   if (SUCCEEDED(hr) && map)
   {
      for (y = 0; y < h && fmt12 == DXGI_FORMAT_R10G10B10A2_UNORM; y++)
         host_hdr_row(rgb + (size_t)y * w * 3, (const char *)map + (size_t)y * pitch, w);
      for (y = 0; y < h && fmt12 != DXGI_FORMAT_R10G10B10A2_UNORM; y++)
         for (x = 0; x < w; x++)
            memcpy(rgb + ((size_t)y * w + x) * 3, (const char *)map + (size_t)y * pitch + x * 4u, 3);
      ID3D12Resource_Unmap(to, 0, NULL);
      ok = 1;
   }
   else
      fault("the frame could not be read back", hr);
   ID3D12Resource_Release(to);
   return ok;
}

/* ----------------------------------------------------------------------- */

void host_d3d_negotiate(const void *negotiation)
{
   const struct retro_hw_render_context_negotiation_interface_d3d12 *n =
      (const struct retro_hw_render_context_negotiation_interface_d3d12 *)negotiation;
   /* HOST_D3D_V1: a frontend that has only the first version */
   want_version = n && !getenv("HOST_D3D_V1") && n->max_render_interface_version >= 2 ? 2 : 1;
}

int host_d3d_start(enum retro_hw_context_type type)
{
   kind = type;
   switch (type)
   {
      case RETRO_HW_CONTEXT_D3D9:  return start9();
      case RETRO_HW_CONTEXT_D3D11: return start11();
      case RETRO_HW_CONTEXT_D3D12: return start12();
      default:                     return 0;
   }
}

const struct retro_hw_render_interface *host_d3d_interface(void)
{
   switch (kind)
   {
      case RETRO_HW_CONTEXT_D3D9:  return (const struct retro_hw_render_interface *)&iface9;
      case RETRO_HW_CONTEXT_D3D11: return (const struct retro_hw_render_interface *)&iface11;
      case RETRO_HW_CONTEXT_D3D12: return (const struct retro_hw_render_interface *)&iface12;
      default:                     return NULL;
   }
}

/* also the end of the frame: the sync index moves on */
int host_d3d_read(unsigned char *rgb, unsigned w, unsigned h)
{
   int ok = 1;
   if (held)
      fault("video_refresh with the context held", 0);
   if (rgb)
      ok = kind == RETRO_HW_CONTEXT_D3D9 ? read9(rgb, w, h)
         : kind == RETRO_HW_CONTEXT_D3D11 ? read11(rgb, w, h) : read12(rgb, w, h);
   else if (kind == RETRO_HW_CONTEXT_D3D12)
   {
      /* the core skips a frame while the GPU is behind; the rasterizer
       * is given the time, so that every run draws every frame */
      ID3D12CommandQueue_Signal(queue12, fence12, ++fence12_value);
      ID3D12Fence_SetEventOnCompletion(fence12, fence12_value, NULL);
   }
   sync_index = (sync_index + 1) % SYNCS;
   return ok;
}

int host_d3d_stop(void)
{
   HRESULT hr = S_OK;
   if (dev11)
      hr = ID3D11Device_GetDeviceRemovedReason(dev11);
   if (dev12)
      hr = ID3D12Device_GetDeviceRemovedReason(dev12);
   if (dev9)
      fprintf(stderr, "hw_host: Direct3D 9: %u draws\n", draws9);
   if (dev9)
      hr = IDirect3DDevice9_TestCooperativeLevel(dev9);
   if (FAILED(hr))
      fault("the device was lost", hr);
   return !faults;
}
