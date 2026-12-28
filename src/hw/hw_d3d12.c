/*
 * hw_d3d12.c: the Direct3D 12 renderer, on the frontend's device and
 * queue.
 *
 * The shaders are DXIL the tree carries (src/hw/dxil, made by
 * tools/hw_shaders/compile.sh): no HLSL exists in the core and nothing
 * is compiled.  Every pipeline state is made in init, never at a draw.
 * A frame's allocator, command list, streams, constants and target
 * belong to a slot, and a slot is written again only once the fence
 * value of its last frame has completed; the frontend's sync index,
 * which stands still while it skips frames, is not asked.  The frame is
 * handed over behind that fence, without a copy; what is retired waits
 * in a grave list until the fence has passed it.  The streams are upload
 * heaps the builder writes in place.
 *
 * For the frontend's temporal upscaler it also hands over the frame's
 * depth and a motion vector image made from that depth.
 */
#if defined(HAVE_HW_D3D12) && defined(_WIN32)

#define COBJMACROS
#define CINTERFACE
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <d3d12.h>

#include "libretro.h"
#include "libretro_d3d12.h"
#include "hw_rhi.h"

#include "dxil/world_vert.h"
#include "dxil/world_frag.h"
#include "dxil/screen_vert.h"
#include "dxil/mv_frag.h"
#include "dxil/world_hdr_frag.h"
#include "dxil/encode_frag.h"
#include "dxil/light_vert.h"
#include "dxil/light_frag.h"

/* the interface ids, here so that no import library is needed for them */
static const GUID dx12_IID_ID3D12Heap =
   { 0x6b3b2502, 0x6e51, 0x45b3, { 0x90, 0xee, 0x98, 0x84, 0x26, 0x5e, 0x8d, 0xf3 } };
static const GUID dx12_IID_ID3D12Fence =
   { 0x0a753dcf, 0xc4d8, 0x4b91, { 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76 } };
static const GUID dx12_IID_ID3D12RootSignature =
   { 0xc54a6b66, 0x72df, 0x4ee8, { 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14 } };
static const GUID dx12_IID_ID3D12GraphicsCommandList =
   { 0x5b160d0f, 0xac1b, 0x4185, { 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55 } };
static const GUID dx12_IID_ID3D12CommandAllocator =
   { 0x6102dee4, 0xaf59, 0x4b09, { 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24 } };
static const GUID dx12_IID_ID3D12DescriptorHeap =
   { 0x8efb471d, 0x616c, 0x4f49, { 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51 } };
static const GUID dx12_IID_ID3D12PipelineState =
   { 0x765a30f3, 0xf624, 0x4c6f, { 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45 } };
static const GUID dx12_IID_ID3D12Resource =
   { 0x696442be, 0xa72e, 0x4059, { 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad } };

#define DX12_SLOTS       8
#define DX12_CB_STRIDE   256
#define DX12_CB_LIGHTS   (HW_ST_COUNT * HW_VIEW_COUNT + 2)
#define DX12_CB_LIGHT    512    /* what a light's block takes */
#define DX12_CB_SIZE     (DX12_CB_LIGHTS * DX12_CB_STRIDE + HW_LIGHTS * DX12_CB_LIGHT)
#define DX12_PSO_MV      HW_ST_COUNT
#define DX12_PSO_ENC     (HW_ST_COUNT + 1)
/* what is drawn into, and with HDR what is handed over */
#define DX12_SCENE_FORMAT (hw_hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM)
#define DX12_HDR_FORMAT  DXGI_FORMAT_R10G10B10A2_UNORM
#define DX12_MAX_TEX     32768
/* past the textures in the SRV heap: a depth buffer a slot, then the
 * stills, seen by each slot through views of its own */
#define DX12_SRV_DEPTH(slot)    (DX12_MAX_TEX + (slot))
#define DX12_SRV_STILL(slot, i) (DX12_MAX_TEX + DX12_SLOTS + (slot) * HW_STILLS + (i))
#define DX12_SRV_SCENE(slot)    (DX12_SRV_STILL(DX12_SLOTS, 0) + (slot))
#define DX12_SRV_COUNT          DX12_SRV_SCENE(DX12_SLOTS)
/* each slot's in the RTV heap: the colour, the motion, the encoded */
#define DX12_RTV(slot, i)       ((slot) * 3 + (i))
#define DX12_STAGE_SIZE  (8u * 1024u * 1024u)
#define DX12_HEAP_SIZE   (64u * 1024u * 1024u)

extern const struct retro_hw_render_upscaler_interface *hw_upscaler;

typedef struct dx12_buf
{
   ID3D12Resource *res;
   void *map;
   UINT64 size;
} dx12_buf_t;

typedef struct dx12_tex
{
   ID3D12Resource *res;
   unsigned w, h, flags;
   int uploaded;
} dx12_tex_t;

typedef struct dx12_stage
{
   dx12_buf_t b;
   UINT64 used;
   int state;      /* -1 free, -2 filling, -3 full, else the slot it flew with */
} dx12_stage_t;

typedef struct dx12_copy
{
   unsigned tex;
   ID3D12Resource *src;
   UINT64 offset;
   unsigned y0, rows;
} dx12_copy_t;

typedef struct dx12_grave
{
   IUnknown *obj;
   UINT64 fence_value;     /* the last frame that may still use it */
} dx12_grave_t;

typedef struct dx12_slot
{
   int made;
   ID3D12CommandAllocator *alloc;
   ID3D12GraphicsCommandList *list;
   dx12_buf_t vb, ib, cb;
   ID3D12Resource *color, *depth, *mv, *out;    /* out: with HDR, color encoded */
   unsigned still_gen;     /* the stills its views are of */
   unsigned w, h;
   UINT64 fence_value;
} dx12_slot_t;

static struct
{
   const struct retro_hw_render_interface_d3d12 *iface;
   ID3D12Device *dev;
   ID3D12CommandQueue *queue;
   int v2;
   ID3D12RootSignature *root;
   ID3D12PipelineState *pso[HW_ST_COUNT + 2];
   ID3D12DescriptorHeap *srv_heap, *samp_heap, *rtv_heap, *dsv_heap;
   UINT srv_size, samp_size, rtv_size, dsv_size;
   ID3D12Fence *fence;
   UINT64 fence_next;
   dx12_slot_t slot[DX12_SLOTS];
   unsigned cur, nslots, frame;
   unsigned shown;            /* the slot last handed over */
   unsigned cap_v, cap_i, cap_s;
   ID3D12Resource *store;     /* vertices kept from frame to frame */
   ID3D12Resource *still[HW_STILLS];
   unsigned still_w, still_h, still_gen;
   dx12_tex_t *tex;
   unsigned ntex, tex_cap;
   ID3D12Heap **heaps;
   unsigned num_heaps, heap_cap;
   UINT64 heap_used;
   dx12_stage_t *stages;
   unsigned num_stages, stage_cap;
   int filling;
   dx12_copy_t *copies;
   unsigned num_copies, copy_cap;
   dx12_grave_t *graves;
   unsigned num_graves, grave_cap;
   struct retro_hw_upscaler_inputs inputs;
} dx;

/* --- small things ------------------------------------------------------ */

static void *dx12_grow(void *p, unsigned *cap, unsigned need, size_t elem)
{
   if (need <= *cap)
      return p;
   *cap = need * 2 + 16;
   return realloc(p, elem * (size_t)*cap);
}

static void dx12_bury(void *obj)
{
   if (!obj)
      return;
   dx.graves = (dx12_grave_t *)dx12_grow(dx.graves, &dx.grave_cap, dx.num_graves + 1, sizeof(dx12_grave_t));
   dx.graves[dx.num_graves].obj   = (IUnknown *)obj;
   dx.graves[dx.num_graves].fence_value = dx.fence_next + 1;
   dx.num_graves++;
}

/* what was retired is unused once the frame it could last have flown
 * with is done, by the fence */
static void dx12_graves_sweep(int all)
{
   unsigned i, n = 0;
   UINT64 done = dx.fence ? ID3D12Fence_GetCompletedValue(dx.fence) : 0;
   for (i = 0; i < dx.num_graves; i++)
   {
      if (all || done >= dx.graves[i].fence_value)
         IUnknown_Release(dx.graves[i].obj);
      else
         dx.graves[n++] = dx.graves[i];
   }
   dx.num_graves = n;
}

static D3D12_CPU_DESCRIPTOR_HANDLE dx12_cpu(ID3D12DescriptorHeap *heap, UINT size, unsigned index)
{
   D3D12_CPU_DESCRIPTOR_HANDLE h;
   /* a method that returns a struct takes it as a hidden second
    * argument; the C declarations do not all say so, hence the cast */
   ((void (STDMETHODCALLTYPE *)(ID3D12DescriptorHeap *, D3D12_CPU_DESCRIPTOR_HANDLE *))
      (void (*)(void))heap->lpVtbl->GetCPUDescriptorHandleForHeapStart)(heap, &h);
   h.ptr += (SIZE_T)size * index;
   return h;
}

static D3D12_GPU_DESCRIPTOR_HANDLE dx12_gpu(ID3D12DescriptorHeap *heap, UINT size, unsigned index)
{
   D3D12_GPU_DESCRIPTOR_HANDLE h;
   ((void (STDMETHODCALLTYPE *)(ID3D12DescriptorHeap *, D3D12_GPU_DESCRIPTOR_HANDLE *))
      (void (*)(void))heap->lpVtbl->GetGPUDescriptorHandleForHeapStart)(heap, &h);
   h.ptr += (UINT64)size * index;
   return h;
}

static void dx12_alloc_info(D3D12_RESOURCE_ALLOCATION_INFO *info, const D3D12_RESOURCE_DESC *rd)
{
   ((void (STDMETHODCALLTYPE *)(ID3D12Device *, D3D12_RESOURCE_ALLOCATION_INFO *, UINT, UINT,
         const D3D12_RESOURCE_DESC *))
      (void (*)(void))dx.dev->lpVtbl->GetResourceAllocationInfo)(dx.dev, info, 0, 1, rd);
}

static void dx12_buffer_desc(D3D12_RESOURCE_DESC *d, UINT64 size)
{
   memset(d, 0, sizeof(*d));
   d->Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
   d->Width = size;
   d->Height = 1;
   d->DepthOrArraySize = 1;
   d->MipLevels = 1;
   d->SampleDesc.Count = 1;
   d->Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
}

/* an upload heap buffer, mapped for its whole life */
static int dx12_buf_make(dx12_buf_t *b, UINT64 size)
{
   D3D12_HEAP_PROPERTIES hp;
   D3D12_RESOURCE_DESC rd;
   D3D12_RANGE none;

   memset(b, 0, sizeof(*b));
   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_UPLOAD;
   dx12_buffer_desc(&rd, size);
   if (FAILED(ID3D12Device_CreateCommittedResource(dx.dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
               D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &dx12_IID_ID3D12Resource, (void **)&b->res)))
      return 0;
   none.Begin = none.End = 0;
   if (FAILED(ID3D12Resource_Map(b->res, 0, &none, &b->map)))
      return 0;
   b->size = size;
   return 1;
}

static void dx12_buf_bury(dx12_buf_t *b)
{
   dx12_bury(b->res);
   memset(b, 0, sizeof(*b));
}

static void dx12_transition(ID3D12GraphicsCommandList *list, ID3D12Resource *res,
      D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
   D3D12_RESOURCE_BARRIER b;
   if (from == to)
      return;
   memset(&b, 0, sizeof(b));
   b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource = res;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = from;
   b.Transition.StateAfter = to;
   ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
}

static void dx12_tex2d_desc(D3D12_RESOURCE_DESC *d, unsigned w, unsigned h, DXGI_FORMAT fmt,
      D3D12_RESOURCE_FLAGS flags)
{
   memset(d, 0, sizeof(*d));
   d->Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   d->Width = w;
   d->Height = h;
   d->DepthOrArraySize = 1;
   d->MipLevels = 1;
   d->Format = fmt;
   d->SampleDesc.Count = 1;
   d->Flags = flags;
}

/* --- pipeline states: all of them, at init ----------------------------- */

static int dx12_pso(int which)
{
   static const D3D12_INPUT_ELEMENT_DESC elems[4] =
   {
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 2, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 3, DXGI_FORMAT_R8G8B8A8_UNORM,  0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
   };
   D3D12_GRAPHICS_PIPELINE_STATE_DESC d;
   int enc = which == DX12_PSO_ENC;
   int mv = which == DX12_PSO_MV || enc;     /* the one triangle of screen.vert */
   int depth = !mv && which != HW_ST_SKYBG && which != HW_ST_2D;
   int write = which == HW_ST_SKYMASK || which == HW_ST_OPAQUE || which == HW_ST_MASKED;
   int added = which == HW_ST_ADD || which == HW_ST_LIGHT;
   int blend = which == HW_ST_TRANS || which == HW_ST_2D || added;

   memset(&d, 0, sizeof(d));
   d.pRootSignature = dx.root;
   if (mv)
   {
      d.VS.pShaderBytecode = dxil_screen_vert; d.VS.BytecodeLength = sizeof(dxil_screen_vert);
      d.PS.pShaderBytecode = enc ? dxil_encode_frag : dxil_mv_frag;
      d.PS.BytecodeLength  = enc ? sizeof(dxil_encode_frag) : sizeof(dxil_mv_frag);
      d.RTVFormats[0] = enc ? DX12_HDR_FORMAT : DXGI_FORMAT_R16G16_FLOAT;
   }
   else
   {
      d.VS.pShaderBytecode = dxil_world_vert;  d.VS.BytecodeLength = sizeof(dxil_world_vert);
      d.PS.pShaderBytecode = hw_hdr ? dxil_world_hdr_frag : dxil_world_frag;
      d.PS.BytecodeLength  = hw_hdr ? sizeof(dxil_world_hdr_frag) : sizeof(dxil_world_frag);
      if (which == HW_ST_LIGHT)
      {
         d.VS.pShaderBytecode = dxil_light_vert;  d.VS.BytecodeLength = sizeof(dxil_light_vert);
         d.PS.pShaderBytecode = dxil_light_frag;  d.PS.BytecodeLength = sizeof(dxil_light_frag);
      }
      d.InputLayout.pInputElementDescs = elems;
      d.InputLayout.NumElements = 4;
      d.RTVFormats[0] = DX12_SCENE_FORMAT;
      d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
   }
   d.BlendState.RenderTarget[0].RenderTargetWriteMask =
      which == HW_ST_SKYMASK ? 0 : D3D12_COLOR_WRITE_ENABLE_ALL;
   d.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
   d.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ZERO;
   d.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
   d.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
   d.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
   d.BlendState.RenderTarget[0].BlendOpAlpha = hw_hdr ? D3D12_BLEND_OP_MAX : D3D12_BLEND_OP_ADD;   /* what glows stays marked */
   d.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
   if (blend)
   {
      d.BlendState.RenderTarget[0].BlendEnable = TRUE;
      d.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
      d.BlendState.RenderTarget[0].DestBlend =
         added ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
   }
   d.SampleMask = 0xffffffffu;
   d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
   d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
   d.RasterizerState.DepthClipEnable = TRUE;
   d.DepthStencilState.DepthEnable = depth;
   d.DepthStencilState.DepthWriteMask = write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
   d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
   d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   d.NumRenderTargets = 1;
   d.SampleDesc.Count = 1;
   return SUCCEEDED(ID3D12Device_CreateGraphicsPipelineState(dx.dev, &d,
            &dx12_IID_ID3D12PipelineState, (void **)&dx.pso[which]));
}

/* The root signature:
 *   0: constant buffer view b0, all stages
 *   1: table of one shader resource view t0, pixel
 *   2: table of one sampler s0, pixel
 * serialized by d3d12.dll's own D3D12SerializeRootSignature, resolved at
 * run time from the module the frontend made the device with, so the
 * core imports nothing. */
typedef HRESULT (WINAPI *dx12_serialize_t)(const D3D12_ROOT_SIGNATURE_DESC *,
      D3D_ROOT_SIGNATURE_VERSION, ID3DBlob **, ID3DBlob **);

static int dx12_root_serialized(void)
{
   D3D12_ROOT_PARAMETER params[4];
   D3D12_DESCRIPTOR_RANGE srv, samp, map;
   D3D12_STATIC_SAMPLER_DESC linear;
   D3D12_ROOT_SIGNATURE_DESC rd;
   ID3DBlob *blob = NULL, *err = NULL;
   HMODULE d3d12;
   dx12_serialize_t serialize;
   int ok;

   d3d12 = GetModuleHandleA("d3d12.dll");
   if (!d3d12)
      return 0;
   {
      FARPROC proc = GetProcAddress(d3d12, "D3D12SerializeRootSignature");
      if (!proc)
         return 0;
      serialize = NULL;
      memcpy(&serialize, &proc, sizeof(proc));
   }
   memset(params, 0, sizeof(params));
   memset(&srv, 0, sizeof(srv));
   memset(&samp, 0, sizeof(samp));
   params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
   params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
   srv.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
   srv.NumDescriptors = 1;
   srv.RegisterSpace  = 1;     /* the texture is in the shaders' set 1 */
   params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[1].DescriptorTable.NumDescriptorRanges = 1;
   params[1].DescriptorTable.pDescriptorRanges = &srv;
   params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
   samp.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
   samp.NumDescriptors = 1;
   samp.RegisterSpace  = 1;
   params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[2].DescriptorTable.NumDescriptorRanges = 1;
   params[2].DescriptorTable.pDescriptorRanges = &samp;
   params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
   /* the light table: t1 and s1 of the shaders' set 2 */
   map = srv;
   map.BaseShaderRegister = 1;
   map.RegisterSpace      = 2;
   params[3] = params[1];
   params[3].DescriptorTable.pDescriptorRanges = &map;
   memset(&linear, 0, sizeof(linear));
   linear.Filter   = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
   linear.AddressU = linear.AddressV = linear.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   linear.ComparisonFunc   = D3D12_COMPARISON_FUNC_NEVER;
   linear.MaxLOD           = D3D12_FLOAT32_MAX;
   linear.ShaderRegister   = 1;
   linear.RegisterSpace    = 2;
   linear.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
   memset(&rd, 0, sizeof(rd));
   rd.NumParameters = 4;
   rd.pParameters = params;
   rd.NumStaticSamplers = 1;
   rd.pStaticSamplers = &linear;
   rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
   if (FAILED(serialize(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err)) || !blob)
   {
      if (err)
         err->lpVtbl->Release(err);
      return 0;
   }
   ok = SUCCEEDED(ID3D12Device_CreateRootSignature(dx.dev, 0,
            blob->lpVtbl->GetBufferPointer(blob), blob->lpVtbl->GetBufferSize(blob),
            &dx12_IID_ID3D12RootSignature, (void **)&dx.root));
   blob->lpVtbl->Release(blob);
   return ok;
}

/* --- per sync index ---------------------------------------------------- */

static void dx12_target_bury(dx12_slot_t *s)
{
   dx12_bury(s->color);
   dx12_bury(s->depth);
   dx12_bury(s->mv);
   dx12_bury(s->out);
   s->color = s->depth = s->mv = s->out = NULL;
   s->w = s->h = 0;
}

/* the frame's size changed: an event */
static int dx12_target_make(dx12_slot_t *s, unsigned index, unsigned w, unsigned h)
{
   D3D12_HEAP_PROPERTIES hp;
   D3D12_RESOURCE_DESC rd;
   D3D12_CLEAR_VALUE cv;
   D3D12_DEPTH_STENCIL_VIEW_DESC dsv;
   D3D12_SHADER_RESOURCE_VIEW_DESC srv;

   dx12_target_bury(s);
   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_DEFAULT;
   memset(&cv, 0, sizeof(cv));
   cv.Format = DX12_SCENE_FORMAT;
   cv.Color[3] = 1.0f;
   dx12_tex2d_desc(&rd, w, h, DX12_SCENE_FORMAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
   if (FAILED(ID3D12Device_CreateCommittedResource(dx.dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
               dx.iface->required_state, &cv, &dx12_IID_ID3D12Resource, (void **)&s->color)))
      return 0;
   memset(&cv, 0, sizeof(cv));
   cv.Format = DXGI_FORMAT_R16G16_FLOAT;
   dx12_tex2d_desc(&rd, w, h, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
   if (FAILED(ID3D12Device_CreateCommittedResource(dx.dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv, &dx12_IID_ID3D12Resource, (void **)&s->mv)))
      return 0;
   memset(&cv, 0, sizeof(cv));
   cv.Format = DXGI_FORMAT_D32_FLOAT;
   cv.DepthStencil.Depth = 1.0f;
   dx12_tex2d_desc(&rd, w, h, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
   if (FAILED(ID3D12Device_CreateCommittedResource(dx.dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &cv, &dx12_IID_ID3D12Resource, (void **)&s->depth)))
      return 0;
   /* views: colour and motion in the RTV heap, depth in the DSV heap and,
    * as something to sample, past the textures in the SRV heap */
   ID3D12Device_CreateRenderTargetView(dx.dev, s->color, NULL, dx12_cpu(dx.rtv_heap, dx.rtv_size, DX12_RTV(index, 0)));
   ID3D12Device_CreateRenderTargetView(dx.dev, s->mv, NULL, dx12_cpu(dx.rtv_heap, dx.rtv_size, DX12_RTV(index, 1)));
   if (hw_hdr)
   {
      memset(&cv, 0, sizeof(cv));
      cv.Format = DX12_HDR_FORMAT;
      dx12_tex2d_desc(&rd, w, h, DX12_HDR_FORMAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
      if (FAILED(ID3D12Device_CreateCommittedResource(dx.dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
                  dx.iface->required_state, &cv, &dx12_IID_ID3D12Resource, (void **)&s->out)))
         return 0;
      ID3D12Device_CreateRenderTargetView(dx.dev, s->out, NULL, dx12_cpu(dx.rtv_heap, dx.rtv_size, DX12_RTV(index, 2)));
      ID3D12Device_CreateShaderResourceView(dx.dev, s->color, NULL,
            dx12_cpu(dx.srv_heap, dx.srv_size, DX12_SRV_SCENE(index)));
   }
   memset(&dsv, 0, sizeof(dsv));
   dsv.Format = DXGI_FORMAT_D32_FLOAT;
   dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
   ID3D12Device_CreateDepthStencilView(dx.dev, s->depth, &dsv, dx12_cpu(dx.dsv_heap, dx.dsv_size, index));
   memset(&srv, 0, sizeof(srv));
   srv.Format = DXGI_FORMAT_R32_FLOAT;
   srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
   srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   srv.Texture2D.MipLevels = 1;
   ID3D12Device_CreateShaderResourceView(dx.dev, s->depth, &srv,
         dx12_cpu(dx.srv_heap, dx.srv_size, DX12_SRV_DEPTH(index)));
   s->w = w;
   s->h = h;
   return 1;
}

static int dx12_slot_streams(dx12_slot_t *s)
{
   if (s->vb.res) dx12_buf_bury(&s->vb);
   if (s->ib.res) dx12_buf_bury(&s->ib);
   return dx12_buf_make(&s->vb, (UINT64)dx.cap_v * sizeof(hw_vertex_t))
       && dx12_buf_make(&s->ib, (UINT64)dx.cap_i * 4);
}

static int dx12_slot_make(dx12_slot_t *s)
{
   if (FAILED(ID3D12Device_CreateCommandAllocator(dx.dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
               &dx12_IID_ID3D12CommandAllocator, (void **)&s->alloc)))
      return 0;
   if (FAILED(ID3D12Device_CreateCommandList(dx.dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, s->alloc, NULL,
               &dx12_IID_ID3D12GraphicsCommandList, (void **)&s->list)))
      return 0;
   ID3D12GraphicsCommandList_Close(s->list);
   if (!dx12_buf_make(&s->cb, DX12_CB_SIZE))
      return 0;
   if (dx.cap_v && !dx12_slot_streams(s))
      return 0;
   s->made = 1;
   dx.nslots++;
   return 1;
}

/* --- init -------------------------------------------------------------- */

static int dx12_fetch(void)
{
   const struct retro_hw_render_interface_d3d12 *iface = NULL;
   if (!hw_environ || !hw_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
      return 0;
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_D3D12)
      return 0;
   dx.iface = iface;
   dx.dev   = iface->device;
   dx.queue = iface->queue;
   dx.v2    = iface->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
   return 1;
}

static int dx12_heap(D3D12_DESCRIPTOR_HEAP_TYPE type, unsigned count, int visible,
      ID3D12DescriptorHeap **heap, UINT *size)
{
   D3D12_DESCRIPTOR_HEAP_DESC hd;
   memset(&hd, 0, sizeof(hd));
   hd.Type = type;
   hd.NumDescriptors = count;
   hd.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
   if (FAILED(ID3D12Device_CreateDescriptorHeap(dx.dev, &hd, &dx12_IID_ID3D12DescriptorHeap, (void **)heap)))
      return 0;
   *size = ID3D12Device_GetDescriptorHandleIncrementSize(dx.dev, type);
   return 1;
}

static int dx12_init(void)
{
   int i, j;

   memset(&dx, 0, sizeof(dx));
   dx.filling = -1;
   if (!dx12_fetch())
      return 0;
   if (!dx12_root_serialized())
   {
      hw_log("prboom: Direct3D 12 root signature could not be made\n");
      return 0;
   }
   for (i = 0; i <= (hw_hdr ? DX12_PSO_ENC : DX12_PSO_MV); i++)
      if (!dx12_pso(i))
      {
         hw_log("prboom: Direct3D 12 would not take pipeline state %d\n", i);
         return 0;
      }
   if (!dx12_heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, DX12_SRV_COUNT, 1, &dx.srv_heap, &dx.srv_size)
         || !dx12_heap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, 4, 1, &dx.samp_heap, &dx.samp_size)
         || !dx12_heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, DX12_RTV(DX12_SLOTS, 0), 0, &dx.rtv_heap, &dx.rtv_size)
         || !dx12_heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, DX12_SLOTS, 0, &dx.dsv_heap, &dx.dsv_size))
      return 0;
   for (i = 0; i < 2; i++)
      for (j = 0; j < 2; j++)
      {
         D3D12_SAMPLER_DESC sd;
         memset(&sd, 0, sizeof(sd));
         sd.Filter = i ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
         sd.AddressU = sd.AddressV = sd.AddressW =
            j ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
         sd.MaxLOD = D3D12_FLOAT32_MAX;
         sd.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
         ID3D12Device_CreateSampler(dx.dev, &sd, dx12_cpu(dx.samp_heap, dx.samp_size, (unsigned)(i * 2 + j)));
      }
   if (FAILED(ID3D12Device_CreateFence(dx.dev, 0, D3D12_FENCE_FLAG_NONE, &dx12_IID_ID3D12Fence, (void **)&dx.fence)))
      return 0;
   if (dx.v2)
   {
      unsigned mask = dx.iface->get_sync_index_mask(dx.iface->handle);
      int extra = 1;
      /* one more than the frontend has sync indices: the slot whose
       * texture it holds is never the one recorded into */
      for (i = 0; i < DX12_SLOTS; i++)
      {
         if (!(mask & (1u << i)))
         {
            if (!extra)
               continue;
            extra = 0;
         }
         if (!dx12_slot_make(&dx.slot[i]))
            return 0;
      }
   }
   else
   {
      /* no sync index to follow: three of its own, a fence on each */
      for (i = 0; i < 3; i++)
         if (!dx12_slot_make(&dx.slot[i]))
            return 0;
   }
   hw_log("prboom: Direct3D 12 renderer, render interface version %u, %u frame slots\n",
         dx.iface->interface_version, dx.nslots);
   return 1;
}

static void dx12_tex_reset(void)
{
   unsigned i;
   for (i = 0; i < dx.ntex; i++)
      dx12_bury(dx.tex[i].res);
   for (i = 0; i < dx.num_heaps; i++)
      dx12_bury(dx.heaps[i]);
   dx.ntex = 0;
   dx.num_heaps = 0;
   dx.heap_used = 0;
   dx.num_copies = 0;
}

static void dx12_stills_bury(void)
{
   int i;
   for (i = 0; i < HW_STILLS; i++)
      dx12_bury(dx.still[i]);
   memset(dx.still, 0, sizeof(dx.still));
}

static int dx12_set_stills(unsigned w, unsigned h)
{
   D3D12_HEAP_PROPERTIES hp;
   D3D12_RESOURCE_DESC rd;
   int i;
   dx12_stills_bury();
   dx.still_gen++;
   dx.still_w = w;
   dx.still_h = h;
   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_DEFAULT;
   dx12_tex2d_desc(&rd, w, h, DX12_SCENE_FORMAT, D3D12_RESOURCE_FLAG_NONE);
   for (i = 0; i < HW_STILLS; i++)
      if (FAILED(ID3D12Device_CreateCommittedResource(dx.dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
                  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL, &dx12_IID_ID3D12Resource,
                  (void **)&dx.still[i])))
      {
         dx12_stills_bury();
         return 0;
      }
   return 1;
}

static void dx12_deinit(void)
{
   unsigned i;
   if (!dx.dev)
      return;
   /* teardown is the one place the GPU is waited for */
   if (dx.fence && dx.queue)
   {
      UINT64 v = ++dx.fence_next;
      if (SUCCEEDED(ID3D12CommandQueue_Signal(dx.queue, dx.fence, v)))
         ID3D12Fence_SetEventOnCompletion(dx.fence, v, NULL);
   }
   dx12_tex_reset();
   dx12_bury(dx.store);
   dx12_stills_bury();
   for (i = 0; i < DX12_SLOTS; i++)
   {
      dx12_slot_t *s = &dx.slot[i];
      if (!s->made)
         continue;
      dx12_target_bury(s);
      dx12_buf_bury(&s->vb);
      dx12_buf_bury(&s->ib);
      dx12_buf_bury(&s->cb);
      dx12_bury(s->list);
      dx12_bury(s->alloc);
   }
   for (i = 0; i < dx.num_stages; i++)
      dx12_buf_bury(&dx.stages[i].b);
   for (i = 0; i <= DX12_PSO_ENC; i++)
      dx12_bury(dx.pso[i]);
   dx12_bury(dx.root);
   dx12_bury(dx.srv_heap);
   dx12_bury(dx.samp_heap);
   dx12_bury(dx.rtv_heap);
   dx12_bury(dx.dsv_heap);
   dx12_bury(dx.fence);
   dx12_graves_sweep(1);
   free(dx.tex); free(dx.heaps); free(dx.stages); free(dx.copies); free(dx.graves);
   memset(&dx, 0, sizeof(dx));
}

/* --- textures ---------------------------------------------------------- */

static void *dx12_stage_alloc(UINT64 size, ID3D12Resource **res, UINT64 *offset)
{
   dx12_stage_t *st = dx.filling >= 0 ? &dx.stages[dx.filling] : NULL;
   unsigned i;

   if (!st || st->used + size > st->b.size)
   {
      if (st)
         st->state = -3;
      st = NULL;
      for (i = 0; i < dx.num_stages && !st; i++)
         if (dx.stages[i].state == -1 && dx.stages[i].b.size >= size)
            st = &dx.stages[i];
      if (!st)
      {
         dx.stages = (dx12_stage_t *)dx12_grow(dx.stages, &dx.stage_cap, dx.num_stages + 1, sizeof(dx12_stage_t));
         st = &dx.stages[dx.num_stages];
         if (!dx12_buf_make(&st->b, size > DX12_STAGE_SIZE ? size : DX12_STAGE_SIZE))
            return NULL;
         dx.num_stages++;
      }
      st->used  = 0;
      st->state = -2;
      dx.filling = (int)(st - dx.stages);
   }
   *res    = st->b.res;
   *offset = st->used;
   st->used += (size + 511) & ~(UINT64)511;
   return (char *)st->b.map + *offset;
}

/* rows go up at the pitch the copy wants: a multiple of 256 bytes */
static void dx12_queue_copy(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   dx12_tex_t *t = &dx.tex[tex - 1];
   UINT64 row = (UINT64)t->w * (t->flags & HW_TEX_PAIRS ? 2 : 4), pitch = (row + 255) & ~(UINT64)255;
   ID3D12Resource *res;
   UINT64 off;
   unsigned y;
   char *dst;
   if (y0 >= t->h || rows > t->h - y0)
      return;
   dst = (char *)dx12_stage_alloc(pitch * rows, &res, &off);
   if (!dst)
      return;
   for (y = 0; y < rows; y++)
      memcpy(dst + pitch * y, rgba + (size_t)y * (size_t)row, (size_t)row);
   dx.copies = (dx12_copy_t *)dx12_grow(dx.copies, &dx.copy_cap, dx.num_copies + 1, sizeof(dx12_copy_t));
   dx.copies[dx.num_copies].tex    = tex;
   dx.copies[dx.num_copies].src    = res;
   dx.copies[dx.num_copies].offset = off;
   dx.copies[dx.num_copies].y0     = y0;
   dx.copies[dx.num_copies].rows   = rows;
   dx.num_copies++;
}

static unsigned dx12_tex_create(unsigned w, unsigned h, const unsigned char *rgba, unsigned flags)
{
   D3D12_RESOURCE_DESC rd;
   D3D12_RESOURCE_ALLOCATION_INFO info;
   D3D12_SHADER_RESOURCE_VIEW_DESC srv;
   UINT64 at;
   dx12_tex_t *t;

   if (dx.ntex >= DX12_MAX_TEX)
      return 0;
   dx.tex = (dx12_tex_t *)dx12_grow(dx.tex, &dx.tex_cap, dx.ntex + 1, sizeof(dx12_tex_t));
   if (!dx.tex)
      return 0;
   t = &dx.tex[dx.ntex];
   memset(t, 0, sizeof(*t));
   dx12_tex2d_desc(&rd, w, h, flags & HW_TEX_PAIRS ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM,
         D3D12_RESOURCE_FLAG_NONE);
   /* small textures pack at 4 KiB where the device allows it */
   rd.Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
   dx12_alloc_info(&info, &rd);
   if (info.SizeInBytes == ~(UINT64)0 || info.Alignment != D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT)
   {
      rd.Alignment = 0;
      dx12_alloc_info(&info, &rd);
   }
   if (info.SizeInBytes == ~(UINT64)0 || !info.Alignment)
      return 0;
   at = (dx.heap_used + info.Alignment - 1) & ~(info.Alignment - 1);
   if (!dx.num_heaps || at + info.SizeInBytes > DX12_HEAP_SIZE || info.SizeInBytes > DX12_HEAP_SIZE)
   {
      D3D12_HEAP_DESC hd;
      ID3D12Heap *heap = NULL;
      memset(&hd, 0, sizeof(hd));
      hd.SizeInBytes = info.SizeInBytes > DX12_HEAP_SIZE
         ? ((info.SizeInBytes + 65535) & ~(UINT64)65535) : DX12_HEAP_SIZE;
      hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
      hd.Flags = D3D12_HEAP_FLAG_DENY_BUFFERS | D3D12_HEAP_FLAG_DENY_RT_DS_TEXTURES;
      if (FAILED(ID3D12Device_CreateHeap(dx.dev, &hd, &dx12_IID_ID3D12Heap, (void **)&heap)))
         return 0;
      dx.heaps = (ID3D12Heap **)dx12_grow(dx.heaps, &dx.heap_cap, dx.num_heaps + 1, sizeof(ID3D12Heap *));
      dx.heaps[dx.num_heaps++] = heap;
      at = 0;
      /* an oversized texture has a heap to itself: the next starts a new one */
      dx.heap_used = info.SizeInBytes > DX12_HEAP_SIZE ? DX12_HEAP_SIZE : 0;
   }
   if (FAILED(ID3D12Device_CreatePlacedResource(dx.dev, dx.heaps[dx.num_heaps - 1], at, &rd,
               D3D12_RESOURCE_STATE_COPY_DEST, NULL, &dx12_IID_ID3D12Resource, (void **)&t->res)))
      return 0;
   if (info.SizeInBytes <= DX12_HEAP_SIZE)
      dx.heap_used = at + info.SizeInBytes;
   memset(&srv, 0, sizeof(srv));
   srv.Format = rd.Format;
   srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
   srv.Shader4ComponentMapping = flags & HW_TEX_PAIRS
      ? D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(0, 0, 0, 1)
      : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   srv.Texture2D.MipLevels = 1;
   ID3D12Device_CreateShaderResourceView(dx.dev, t->res, &srv, dx12_cpu(dx.srv_heap, dx.srv_size, dx.ntex));
   t->w = w;
   t->h = h;
   t->flags = flags;
   dx.ntex++;
   if (rgba)
      dx12_queue_copy(dx.ntex, rgba, 0, h);
   return dx.ntex;
}

static void dx12_tex_update(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   if (tex && tex <= dx.ntex)
      dx12_queue_copy(tex, rgba, y0, rows);
}

static int dx12_set_capacity(unsigned nv, unsigned ni, unsigned ns)
{
   unsigned i;
   dx.cap_v = nv;
   dx.cap_i = ni;
   dx.cap_s = ns;
   dx12_bury(dx.store);
   dx.store = NULL;
   if (ns)
   {
      D3D12_HEAP_PROPERTIES hp;
      D3D12_RESOURCE_DESC rd;
      memset(&hp, 0, sizeof(hp));
      hp.Type = D3D12_HEAP_TYPE_DEFAULT;
      dx12_buffer_desc(&rd, (UINT64)ns * sizeof(hw_vertex_t));
      if (FAILED(ID3D12Device_CreateCommittedResource(dx.dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
                  D3D12_RESOURCE_STATE_COMMON, NULL, &dx12_IID_ID3D12Resource, (void **)&dx.store)))
         return 0;
   }
   for (i = 0; i < DX12_SLOTS; i++)
      if (dx.slot[i].made && !dx12_slot_streams(&dx.slot[i]))
         return 0;
   return 1;
}

/* --- the frame --------------------------------------------------------- */

static int dx12_frame_begin(unsigned width, unsigned height,
      hw_vertex_t **vertices, unsigned **indices)
{
   dx12_slot_t *s;
   unsigned i;

   if (!dx12_fetch())
      return 0;
   /* The frame is recorded into a slot the GPU has finished with, by
    * the fence.  The frontend's sync index does not say: it stands still
    * while the frontend skips frames, as in fast-forward.  The slot last
    * handed over is left alone; with every other one still on the GPU
    * the frame is not drawn, and nothing is waited for. */
   {
      UINT64 done = ID3D12Fence_GetCompletedValue(dx.fence);
      s = NULL;
      for (i = 1; i < DX12_SLOTS && !s; i++)
      {
         dx12_slot_t *t = &dx.slot[(dx.cur + i) % DX12_SLOTS];
         if (t->made && t != &dx.slot[dx.shown] && done >= t->fence_value)
            s = t;
      }
      if (!s)
         return 0;
      dx.cur = (unsigned)(s - dx.slot);
   }
   dx.frame++;
   dx12_graves_sweep(0);
   for (i = 0; i < dx.num_stages; i++)
      if (dx.stages[i].state == (int)dx.cur)
         dx.stages[i].state = -1;
   if (s->w != width || s->h != height)
      if (!dx12_target_make(s, dx.cur, width, height))
         return 0;
   /* the slot is off the GPU, and so are its views */
   if (s->still_gen != dx.still_gen && dx.still[0])
   {
      for (i = 0; i < HW_STILLS; i++)
         ID3D12Device_CreateShaderResourceView(dx.dev, dx.still[i], NULL,
               dx12_cpu(dx.srv_heap, dx.srv_size, DX12_SRV_STILL(dx.cur, i)));
      s->still_gen = dx.still_gen;
   }
   *vertices = (hw_vertex_t *)s->vb.map;
   *indices  = (unsigned *)s->ib.map;
   return s->vb.map && s->ib.map;
}

static float dx12_alpha_ref(int state)
{
   switch (state)
   {
      case HW_ST_MASKED: return 0.5f;
      case HW_ST_TRANS:
      case HW_ST_ADD:
      case HW_ST_2D:     return 1.0f / 255.0f;
      default:           break;
   }
   return 0.0f;
}

static void dx12_still_copy(ID3D12GraphicsCommandList *list, ID3D12Resource *from,
      D3D12_RESOURCE_STATES state, ID3D12Resource *to)
{
   dx12_transition(list, from, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
   dx12_transition(list, to, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
   ID3D12GraphicsCommandList_CopyResource(list, to, from);
   dx12_transition(list, to, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   dx12_transition(list, from, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
}

static void dx12_frame_end(const hw_frame_t *f)
{
   dx12_slot_t *s = &dx.slot[dx.cur];
   ID3D12GraphicsCommandList *list = s->list;
   ID3D12DescriptorHeap *heaps[2];
   D3D12_CPU_DESCRIPTOR_HANDLE rtv = dx12_cpu(dx.rtv_heap, dx.rtv_size, DX12_RTV(dx.cur, 0));
   D3D12_CPU_DESCRIPTOR_HANDLE mvv = dx12_cpu(dx.rtv_heap, dx.rtv_size, DX12_RTV(dx.cur, 1));
   D3D12_CPU_DESCRIPTOR_HANDLE outv = dx12_cpu(dx.rtv_heap, dx.rtv_size, DX12_RTV(dx.cur, 2));
   D3D12_CPU_DESCRIPTOR_HANDLE dsv = dx12_cpu(dx.dsv_heap, dx.dsv_size, dx.cur);
   D3D12_VERTEX_BUFFER_VIEW vbv, sbv;
   D3D12_INDEX_BUFFER_VIEW ibv;
   D3D12_VIEWPORT vp;
   D3D12_RECT sc;
   static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   static const float zero[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
   D3D12_GPU_VIRTUAL_ADDRESS cb = ID3D12Resource_GetGPUVirtualAddress(s->cb.res);
   ID3D12CommandList *lists[1];
   unsigned i;
   int last_state = -1, last_view = -1, last_store = 0, last_light = 0, st, view, done;
   unsigned last_tex = 0;
   int upscale = f->upscale && hw_upscaler && !f->unseen;

   ID3D12CommandAllocator_Reset(s->alloc);
   ID3D12GraphicsCommandList_Reset(list, s->alloc, NULL);

   /* pixels on their way to textures */
   for (i = 0; i < dx.num_copies; i++)
   {
      dx12_tex_t *t;
      D3D12_TEXTURE_COPY_LOCATION dst, src;
      if (dx.copies[i].tex > dx.ntex)
         continue;
      t = &dx.tex[dx.copies[i].tex - 1];
      if (t->uploaded)
         dx12_transition(list, t->res, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
      memset(&dst, 0, sizeof(dst));
      dst.pResource = t->res;
      dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      memset(&src, 0, sizeof(src));
      src.pResource = dx.copies[i].src;
      src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      src.PlacedFootprint.Offset = dx.copies[i].offset;
      src.PlacedFootprint.Footprint.Format = t->flags & HW_TEX_PAIRS ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
      src.PlacedFootprint.Footprint.Width = t->w;
      src.PlacedFootprint.Footprint.Height = dx.copies[i].rows;
      src.PlacedFootprint.Footprint.Depth = 1;
      src.PlacedFootprint.Footprint.RowPitch = (t->w * (t->flags & HW_TEX_PAIRS ? 2 : 4) + 255) & ~255u;
      ID3D12GraphicsCommandList_CopyTextureRegion(list, &dst, 0, dx.copies[i].y0, 0, &src, NULL);
      dx12_transition(list, t->res, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      t->uploaded = 1;
   }
   dx.num_copies = 0;
   for (i = 0; i < dx.num_stages; i++)
      if (dx.stages[i].state == -2 || dx.stages[i].state == -3)
         dx.stages[i].state = (int)dx.cur;
   dx.filling = -1;

   if (f->take_shown && dx.still[0])
   {
      const dx12_slot_t *t = &dx.slot[dx.shown];
      if (t->color && t->w == dx.still_w && t->h == dx.still_h)
         dx12_still_copy(list, t->color, dx.iface->required_state, dx.still[0]);
   }

   for (st = 0; st < HW_ST_COUNT; st++)
      for (view = 0; view < HW_VIEW_COUNT; view++)
      {
         float *blk;
         if (!(f->views & (1u << view)))
            continue;
         blk = (float *)((char *)s->cb.map + (st * HW_VIEW_COUNT + view) * DX12_CB_STRIDE);
         memcpy(blk, f->mvp[view], sizeof(float) * 16);
         memcpy(blk + 16, f->lightplane[view], sizeof(float) * 4);
         blk[20] = dx12_alpha_ref(st);
         HW_FRAME_LIGHT(f, st, view, blk + 21);
         blk[24] = f->glow;
      }
   /* and one a light, for the view it is drawn in */
   done = -1;
   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      float *blk;
      if (b->state != HW_ST_LIGHT || (int)b->light == done)
         continue;
      done = b->light;
      blk = (float *)((char *)s->cb.map + DX12_CB_LIGHTS * DX12_CB_STRIDE + b->light * DX12_CB_LIGHT);
      memcpy(blk, f->mvp[b->view], sizeof(float) * 16);
      memcpy(blk + 16, f->lightplane[b->view], sizeof(float) * 4);
      blk[20] = 0.0f;
      HW_FRAME_LIGHT(f, b->state, b->view, blk + 21);
      memcpy(blk + 24, &f->lights[b->light], sizeof(hw_light_t));
   }

   dx12_transition(list, s->color, dx.iface->required_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
   dx12_transition(list, s->depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
   ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &rtv, FALSE, &dsv);
   ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, black, 0, NULL);
   ID3D12GraphicsCommandList_ClearDepthStencilView(list, dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, NULL);
   ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, dx.root);
   heaps[0] = dx.srv_heap;
   heaps[1] = dx.samp_heap;
   ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 2, heaps);
   ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   vbv.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(s->vb.res);
   vbv.SizeInBytes = dx.cap_v * (UINT)sizeof(hw_vertex_t);
   vbv.StrideInBytes = sizeof(hw_vertex_t);
   ibv.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(s->ib.res);
   ibv.SizeInBytes = dx.cap_i * 4;
   ibv.Format = DXGI_FORMAT_R32_UINT;
   ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 1, &vbv);
   memset(&sbv, 0, sizeof(sbv));
   if (dx.store)
   {
      /* a buffer is back in the common state at the start of a list */
      dx12_transition(list, dx.store, D3D12_RESOURCE_STATE_COMMON,
            D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
      sbv.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(dx.store);
      sbv.SizeInBytes    = dx.cap_s * (UINT)sizeof(hw_vertex_t);
      sbv.StrideInBytes  = sizeof(hw_vertex_t);
   }
   ID3D12GraphicsCommandList_IASetIndexBuffer(list, &ibv);
   sc.left = sc.top = 0;
   sc.right = (LONG)f->width;
   sc.bottom = (LONG)f->height;
   ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &sc);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;
   if (dx.ntex)
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 3,
            dx12_gpu(dx.srv_heap, dx.srv_size, f->map && f->map <= dx.ntex ? f->map - 1 : 0));

   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      if (b->state != last_state || b->view != last_view || b->light != last_light)
      {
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
            ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
         }
         if (b->state != last_state)
            ID3D12GraphicsCommandList_SetPipelineState(list, dx.pso[b->state]);
         ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(list, 0,
               cb + (UINT64)(b->state == HW_ST_LIGHT
                     ? DX12_CB_LIGHTS * DX12_CB_STRIDE + b->light * DX12_CB_LIGHT
                     : (b->state * HW_VIEW_COUNT + b->view) * DX12_CB_STRIDE));
         last_state = b->state;
         last_light = b->light;
         last_view  = b->view;
      }
      if (b->tex != last_tex && b->tex && (b->tex <= dx.ntex || b->tex >= HW_TEX_STILL))
      {
         int still = b->tex >= HW_TEX_STILL;
         unsigned flags = still ? 0 : dx.tex[b->tex - 1].flags;
         ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 1,
               dx12_gpu(dx.srv_heap, dx.srv_size,
                  still ? DX12_SRV_STILL(dx.cur, b->tex - HW_TEX_STILL) : b->tex - 1));
         ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 2,
               dx12_gpu(dx.samp_heap, dx.samp_size,
                  (unsigned)(((flags & HW_TEX_LINEAR) ? 2 : 0) + ((flags & HW_TEX_REPEAT) ? 1 : 0))));
         last_tex = b->tex;
      }
      if (b->store != last_store)
      {
         ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 1, b->store ? &sbv : &vbv);
         last_store = b->store;
      }
      if (last_tex)
         ID3D12GraphicsCommandList_DrawIndexedInstanced(list, b->num_indices, 1, b->first_index, 0, 0);
   }

   if (f->num_keeps && dx.store)
   {
      /* what the frame leaves in the store, from its stream */
      dx12_transition(list, dx.store, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
            D3D12_RESOURCE_STATE_COPY_DEST);
      for (i = 0; i < f->num_keeps; i++)
         ID3D12GraphicsCommandList_CopyBufferRegion(list, dx.store,
               (UINT64)f->keeps[i].to * sizeof(hw_vertex_t), s->vb.res,
               (UINT64)f->keeps[i].from * sizeof(hw_vertex_t),
               (UINT64)f->keeps[i].count * sizeof(hw_vertex_t));
   }

   if (f->grab && dx.still[f->grab - 1] && dx.still_w == f->width && dx.still_h == f->height)
      dx12_still_copy(list, s->color, D3D12_RESOURCE_STATE_RENDER_TARGET, dx.still[f->grab - 1]);

   dx12_transition(list, s->color, D3D12_RESOURCE_STATE_RENDER_TARGET, dx.iface->required_state);
   dx12_transition(list, s->depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

   if (upscale)
   {
      /* motion vectors, from the depth the pass above left */
      float *blk = (float *)((char *)s->cb.map + (HW_ST_COUNT * HW_VIEW_COUNT) * DX12_CB_STRIDE);
      memcpy(blk, f->reproj, sizeof(float) * 16);
      blk[16] = 2.0f; blk[17] = -2.0f; blk[18] = -1.0f; blk[19] = 1.0f;
      blk[20] = (float)f->vp_w / (float)f->width;
      blk[21] = (float)f->vp_h / (float)f->height;
      blk[22] = (float)f->vp_x / (float)f->width;
      blk[23] = (float)f->vp_y / (float)f->height;
      blk[24] = (float)f->vp_w; blk[25] = (float)f->vp_h; blk[26] = blk[27] = 0.0f;
      dx12_transition(list, s->mv, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
      ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &mvv, FALSE, NULL);
      ID3D12GraphicsCommandList_ClearRenderTargetView(list, mvv, zero, 0, NULL);
      vp.TopLeftX = (float)f->vp_x; vp.TopLeftY = (float)f->vp_y;
      vp.Width = (float)f->vp_w;    vp.Height = (float)f->vp_h;
      ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
      ID3D12GraphicsCommandList_SetPipelineState(list, dx.pso[DX12_PSO_MV]);
      ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(list, 0,
            cb + (UINT64)((HW_ST_COUNT * HW_VIEW_COUNT) * DX12_CB_STRIDE));
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 1,
            dx12_gpu(dx.srv_heap, dx.srv_size, DX12_SRV_DEPTH(dx.cur)));
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 2,
            dx12_gpu(dx.samp_heap, dx.samp_size, 0));
      ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
      dx12_transition(list, s->mv, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

      memset(&dx.inputs, 0, sizeof(dx.inputs));
      /* the motion is measured in image space, +y down, as the interface
       * wants it; clip space +y is up here, which the block's ndc scale
       * of -2 has already turned over */
      dx.inputs.flags = f->upscale_reset ? RETRO_HW_UPSCALER_RESET : 0;
      dx.inputs.motion_vectors.image  = (uint64_t)(uintptr_t)s->mv;
      dx.inputs.motion_vectors.format = DXGI_FORMAT_R16G16_FLOAT;
      dx.inputs.motion_vectors.state  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      dx.inputs.motion_vectors.width  = f->width;
      dx.inputs.motion_vectors.height = f->height;
      dx.inputs.depth.image  = (uint64_t)(uintptr_t)s->depth;
      dx.inputs.depth.format = DXGI_FORMAT_R32_FLOAT;
      dx.inputs.depth.state  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      dx.inputs.depth.width  = f->width;
      dx.inputs.depth.height = f->height;
      dx.inputs.jitter_x = f->jitter_x;
      dx.inputs.jitter_y = f->jitter_y;
      dx.inputs.mv_scale_x = dx.inputs.mv_scale_y = 1.0f;
      hw_upscaler->set_inputs(hw_upscaler->handle, &dx.inputs);
   }

   if (hw_hdr && !f->unseen)
   {
      /* the frame as HDR10, from what was drawn */
      float *blk = (float *)((char *)s->cb.map + (HW_ST_COUNT * HW_VIEW_COUNT + 1) * DX12_CB_STRIDE);
      memcpy(blk, f->grade, sizeof(float) * 16);
      blk[16] = 2.0f; blk[17] = -2.0f; blk[18] = -1.0f; blk[19] = 1.0f;
      dx12_transition(list, s->color, dx.iface->required_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      dx12_transition(list, s->out, dx.iface->required_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
      ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &outv, FALSE, NULL);
      vp.TopLeftX = vp.TopLeftY = 0.0f;
      vp.Width = (float)f->width; vp.Height = (float)f->height;
      ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
      ID3D12GraphicsCommandList_SetPipelineState(list, dx.pso[DX12_PSO_ENC]);
      ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(list, 0,
            cb + (UINT64)((HW_ST_COUNT * HW_VIEW_COUNT + 1) * DX12_CB_STRIDE));
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 1,
            dx12_gpu(dx.srv_heap, dx.srv_size, DX12_SRV_SCENE(dx.cur)));
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 2,
            dx12_gpu(dx.samp_heap, dx.samp_size, 0));
      ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
      dx12_transition(list, s->out, D3D12_RESOURCE_STATE_RENDER_TARGET, dx.iface->required_state);
      dx12_transition(list, s->color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, dx.iface->required_state);
   }

   ID3D12GraphicsCommandList_Close(list);
   lists[0] = (ID3D12CommandList *)list;
   ID3D12CommandQueue_ExecuteCommandLists(dx.queue, 1, lists);
   s->fence_value = ++dx.fence_next;
   ID3D12CommandQueue_Signal(dx.queue, dx.fence, s->fence_value);
   if (f->unseen)
      return;
   dx.shown = dx.cur;
   if (dx.v2)
      dx.iface->set_texture_fenced(dx.iface->handle, hw_hdr ? s->out : s->color,
            hw_hdr ? DX12_HDR_FORMAT : DXGI_FORMAT_R8G8B8A8_UNORM,
            dx.fence, s->fence_value);
   else
      dx.iface->set_texture(dx.iface->handle, hw_hdr ? s->out : s->color,
            hw_hdr ? DX12_HDR_FORMAT : DXGI_FORMAT_R8G8B8A8_UNORM);
}

const hw_backend_t hw_backend_d3d12 =
{
   "Direct3D 12",
   HW_CAP_DEPTH_ZERO_ONE | HW_CAP_NPOT_REPEAT | HW_CAP_UPSCALER | HW_CAP_STORE
      | HW_CAP_SHOWN | HW_CAP_PAIRS,
   dx12_init,
   dx12_deinit,
   dx12_tex_create,
   dx12_tex_update,
   dx12_tex_reset,
   dx12_set_capacity,
   dx12_set_stills,
   dx12_frame_begin,
   dx12_frame_end,
   NULL
};

#endif /* HAVE_HW_D3D12 && _WIN32 */
