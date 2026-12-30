/*
 * hw_metal.c: the Metal renderer, for macOS, iOS and tvOS, on the
 * frontend's device and command queue.
 *
 * Metal has no C interface: this sends its objects their messages through
 * the Objective-C runtime, and links to that alone.  The shaders are AIR
 * the tree carries (src/hw/air, made by tools/hw_shaders/compile.sh): no
 * Metal source exists in the core and nothing is compiled.  Every
 * pipeline state is made in init, never at a draw.
 *
 * What the CPU writes for a frame - its streams, its uniforms - belongs
 * to a slot, and a slot is written again only once the command buffer of
 * its last frame has completed, which is asked and never waited for.  The
 * picture is one of a ring of textures of its own.  The frontend draws
 * from it on the queue the frame was drawn on, where work runs in the
 * order it was committed, so there is no fence: a texture is drawn into
 * again when the frontend's sync index says its frames with it are
 * committed (mtl_target_pick).  The frame is handed over without a copy.
 * Command buffers keep what they use, so what is retired is released at
 * once.  The streams are shared memory the builder writes in place, and
 * depth lives in tile memory where the GPU has that.
 */
#ifdef HAVE_HW_METAL

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <TargetConditionals.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include "libretro.h"
#include "libretro_metal.h"
#include "hw_rhi.h"

#include "air/world_vert.h"
#include "air/world_frag.h"
#include "air/world_hdr_frag.h"
#include "air/light_vert.h"
#include "air/light_frag.h"
#include "air/screen_vert.h"
#include "air/encode_frag.h"

/* dispatch_data_create, of libdispatch.  Its header has this only where
 * the compiler has blocks, and with types of its own, and others of the
 * system's may include it: here it has another name.  Without a
 * destructor the data is copied. */
#define HW_MTL_STR2(s) #s
#define HW_MTL_STR(s)  HW_MTL_STR2(s)
extern id hw_mtl_data_create(const void *buffer, size_t size, void *queue,
      void *destructor)
      __asm__(HW_MTL_STR(__USER_LABEL_PREFIX__) "dispatch_data_create");

typedef unsigned long mtl_uint;   /* NSUInteger */

/* From Metal's headers */
#define MTL_FORMAT_RGBA8          70
#define MTL_FORMAT_RGB10A2        90
#define MTL_FORMAT_RGBA16F        115
#define MTL_FORMAT_DEPTH32        252
#define MTL_STORAGE_SHARED        0
#define MTL_STORAGE_PRIVATE       2
#define MTL_STORAGE_MEMORYLESS    3
#define MTL_RESOURCE_STORAGE(m)   ((mtl_uint)(m) << 4)
#define MTL_USAGE_SHADER_READ     1
#define MTL_USAGE_RENDER_TARGET   4
#define MTL_VERTEX_UCHAR4_NORM    9
#define MTL_VERTEX_FLOAT2         29
#define MTL_VERTEX_FLOAT3         30
#define MTL_BLEND_ONE             1
#define MTL_BLEND_SRC_ALPHA       4
#define MTL_BLEND_INV_SRC_ALPHA   5
#define MTL_BLEND_OP_MAX          4
#define MTL_COMPARE_LESS_EQUAL    3
#define MTL_COMPARE_ALWAYS        7
#define MTL_FILTER_LINEAR         1
#define MTL_ADDRESS_REPEAT        2
#define MTL_PRIMITIVE_TRIANGLE    3
#define MTL_INDEX_UINT32          1
#define MTL_LOAD_DONT_CARE        0
#define MTL_LOAD_CLEAR            2
#define MTL_STORE_DONT_CARE       0
#define MTL_STORE                 1
#define MTL_STATUS_COMPLETED      4
#define MTL_GPU_FAMILY_APPLE1     1001

typedef struct { mtl_uint width, height, depth; } mtl_size_t;
typedef struct { mtl_uint x, y, z; } mtl_origin_t;
typedef struct { double red, green, blue, alpha; } mtl_color_t;
typedef struct { double x, y, width, height, znear, zfar; } mtl_viewport_t;

/* where the shaders have them (tools/hw_shaders/gen_air.py) */
#define MTL_VB_STREAM    0     /* vertex function: the vertices */
#define MTL_VB_BLOCK     1     /* and its uniforms */
#define MTL_FB_BLOCK     0     /* fragment function: its uniforms */
#define MTL_TEX          0
#define MTL_TEX_MAP      1     /* the light table */

#define MTL_SLOTS        8
#define MTL_TARGETS      8
#define MTL_CB_STRIDE    256
#define MTL_CB_LIGHTS    (HW_ST_COUNT * HW_VIEW_COUNT + 1)
#define MTL_CB_ENC       (HW_ST_COUNT * HW_VIEW_COUNT)
#define MTL_CB_LIGHT     512   /* what a light's block takes */
#define MTL_CB_SIZE      (MTL_CB_LIGHTS * MTL_CB_STRIDE + HW_LIGHTS * MTL_CB_LIGHT)
#define MTL_PSO_ENC      HW_ST_COUNT
#define MTL_STAGE_SIZE   (8u * 1024u * 1024u)
/* what is drawn into, and with HDR what is handed over */
#define MTL_SCENE_FORMAT (hw_hdr ? MTL_FORMAT_RGBA16F : MTL_FORMAT_RGBA8)

typedef struct mtl_tex
{
   id tex;
   unsigned w, h, flags;
} mtl_tex_t;

typedef struct mtl_stage
{
   id buf;
   char *map;
   mtl_uint size, used;
   int state;      /* -1 free, -2 filling, -3 full, else the slot it flew with */
} mtl_stage_t;

typedef struct mtl_copy
{
   unsigned tex;
   id src;
   mtl_uint offset;
   unsigned y0, rows;
} mtl_copy_t;

typedef struct mtl_slot
{
   id vb, ib, cb;
   void *vb_map, *ib_map;
   char *cb_map;
   id flown;       /* the command buffer of its last frame, kept */
} mtl_slot_t;

/* a picture: given is the turn it was handed over in, taken the one in
 * which another took its place */
typedef struct mtl_target
{
   id color, out;  /* out: with HDR, color encoded */
   unsigned w, h;
   unsigned given, taken, order;
   int lent;
} mtl_target_t;

static struct
{
   const struct retro_hw_render_interface_metal *iface;
   id dev, queue;
   int tiled;                 /* depth can live in tile memory alone */
   id pso[HW_ST_COUNT + 1];
   id depth_state[3];         /* none; test; test and write */
   id sampler[4];             /* linear * 2 + repeat */
   mtl_slot_t slot[MTL_SLOTS];
   mtl_target_t target[MTL_TARGETS];
   unsigned nslots, ntargets, cur;
   int drawn, shown;          /* targets: this frame's, the one handed over */
   unsigned indices, index, turn, order;
   id depth;
   unsigned depth_w, depth_h;
   unsigned cap_v, cap_i, cap_s;
   id store;                  /* vertices kept from frame to frame */
   id still[HW_STILLS];
   unsigned still_w, still_h;
   mtl_tex_t *tex;
   unsigned ntex, tex_cap;
   mtl_stage_t *stages;
   unsigned num_stages, stage_cap;
   int filling;
   mtl_copy_t *copies;
   unsigned num_copies, copy_cap;
   /* what every draw sends */
   SEL set_pipeline, set_depth, set_viewport, set_vertex_buffer;
   SEL set_vertex_offset, set_fragment_offset;
   SEL set_fragment_texture, set_fragment_sampler, draw_indexed;
} mtl;

/* --- messages, by what they take and return ---------------------------- */

/* objc_msgSend() goes on to the method with the arguments as they are:
 * it has to be called as what the method is, never as what it is
 * declared. */
static void (*mtl_message)(void) = (void (*)(void))objc_msgSend;

#define MTL_SEL(name) sel_registerName(name)

static id mtl_send(id object, const char *name)
{
   return ((id (*)(id, SEL))mtl_message)(object, MTL_SEL(name));
}

static id mtl_send_uint(id object, const char *name, mtl_uint value)
{
   return ((id (*)(id, SEL, mtl_uint))mtl_message)(object, MTL_SEL(name), value);
}

static id mtl_send_id(id object, const char *name, id value)
{
   return ((id (*)(id, SEL, id))mtl_message)(object, MTL_SEL(name), value);
}

static void mtl_set(id object, const char *name, mtl_uint value)
{
   ((void (*)(id, SEL, mtl_uint))mtl_message)(object, MTL_SEL(name), value);
}

static void mtl_set_bool(id object, const char *name, int value)
{
   ((void (*)(id, SEL, BOOL))mtl_message)(object, MTL_SEL(name), value ? 1 : 0);
}

static void mtl_set_id(id object, const char *name, id value)
{
   ((void (*)(id, SEL, id))mtl_message)(object, MTL_SEL(name), value);
}

static void mtl_buffer_at(id object, SEL sel, id buffer, mtl_uint offset, mtl_uint index)
{
   ((void (*)(id, SEL, id, mtl_uint, mtl_uint))mtl_message)(object, sel, buffer, offset, index);
}

static void mtl_offset_at(id object, SEL sel, mtl_uint offset, mtl_uint index)
{
   ((void (*)(id, SEL, mtl_uint, mtl_uint))mtl_message)(object, sel, offset, index);
}

static void mtl_id_at(id object, SEL sel, id value, mtl_uint index)
{
   ((void (*)(id, SEL, id, mtl_uint))mtl_message)(object, sel, value, index);
}

/* the caller's to release */
static id mtl_new(const char *name)
{
   return mtl_send((id)objc_getClass(name), "new");
}

static void mtl_release(id *object)
{
   if (*object)
      mtl_send(*object, "release");
   *object = NULL;
}

/* What the calls hand out without a reference goes with this.  Every
 * entry that can meet such an object has one. */
static id mtl_pool_new(void)
{
   return mtl_new("NSAutoreleasePool");
}

static void mtl_pool_drain(id pool)
{
   mtl_send(pool, "drain");
}

static void mtl_log_error(const char *what, id error)
{
   id text = error ? mtl_send(error, "localizedDescription") : NULL;
   hw_log("prboom: Metal: %s: %s\n", what,
         text ? (const char *)mtl_send(text, "UTF8String") : "no reason given");
}

static void *mtl_grow(void *p, unsigned *cap, unsigned need, size_t elem)
{
   if (need <= *cap)
      return p;
   *cap = need * 2 + 16;
   return realloc(p, elem * (size_t)*cap);
}

/* --- buffers and textures ---------------------------------------------- */

static id mtl_buffer_new(mtl_uint size, mtl_uint storage)
{
   return ((id (*)(id, SEL, mtl_uint, mtl_uint))mtl_message)(mtl.dev,
         MTL_SEL("newBufferWithLength:options:"), size, MTL_RESOURCE_STORAGE(storage));
}

static id mtl_texture_new(mtl_uint format, unsigned w, unsigned h,
      mtl_uint storage, mtl_uint usage)
{
   id tex;
   id desc = mtl_new("MTLTextureDescriptor");
   mtl_set(desc, "setPixelFormat:", format);
   mtl_set(desc, "setWidth:", w);
   mtl_set(desc, "setHeight:", h);
   mtl_set(desc, "setStorageMode:", storage);
   mtl_set(desc, "setUsage:", usage);
   tex = mtl_send_id(mtl.dev, "newTextureWithDescriptor:", desc);
   mtl_release(&desc);
   return tex;
}

/* --- pipeline states: all of them, at init ----------------------------- */

static id mtl_function(const unsigned char *air, size_t size, const char *name)
{
   id error = NULL, function = NULL;
   id data  = hw_mtl_data_create(air, size, NULL, NULL);
   id lib   = ((id (*)(id, SEL, id, id *))mtl_message)(mtl.dev,
         MTL_SEL("newLibraryWithData:error:"), data, &error);
   mtl_release(&data);
   if (!lib)
   {
      mtl_log_error(name, error);
      return NULL;
   }
   function = mtl_send_id(lib, "newFunctionWithName:",
         ((id (*)(id, SEL, const char *))mtl_message)((id)objc_getClass("NSString"),
            MTL_SEL("stringWithUTF8String:"), name));
   mtl_release(&lib);
   if (!function)
      hw_log("prboom: Metal: no function %s in its library\n", name);
   return function;
}

static void mtl_attribute(id desc, unsigned location, mtl_uint format, mtl_uint offset)
{
   id a = mtl_send_uint(mtl_send(desc, "attributes"), "objectAtIndexedSubscript:", location);
   mtl_set(a, "setFormat:", format);
   mtl_set(a, "setOffset:", offset);
   mtl_set(a, "setBufferIndex:", MTL_VB_STREAM);
}

static int mtl_pso(int which, id vs, id fs, id layout)
{
   id error = NULL, color;
   id desc  = mtl_new("MTLRenderPipelineDescriptor");
   int enc   = which == MTL_PSO_ENC;
   int added = which == HW_ST_ADD || which == HW_ST_LIGHT;
   int blend = which == HW_ST_TRANS || which == HW_ST_2D || added;

   mtl_set_id(desc, "setVertexFunction:", vs);
   mtl_set_id(desc, "setFragmentFunction:", fs);
   color = mtl_send_uint(mtl_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
   if (enc)
      mtl_set(color, "setPixelFormat:", MTL_FORMAT_RGB10A2);
   else
   {
      mtl_set_id(desc, "setVertexDescriptor:", layout);
      mtl_set(desc, "setDepthAttachmentPixelFormat:", MTL_FORMAT_DEPTH32);
      mtl_set(color, "setPixelFormat:", MTL_SCENE_FORMAT);
   }
   if (which == HW_ST_SKYMASK)
      mtl_set(color, "setWriteMask:", 0);
   if (blend)
   {
      mtl_set_bool(color, "setBlendingEnabled:", 1);
      mtl_set(color, "setSourceRGBBlendFactor:", MTL_BLEND_SRC_ALPHA);
      mtl_set(color, "setDestinationRGBBlendFactor:",
            added ? MTL_BLEND_ONE : MTL_BLEND_INV_SRC_ALPHA);
      mtl_set(color, "setSourceAlphaBlendFactor:", MTL_BLEND_ONE);
      mtl_set(color, "setDestinationAlphaBlendFactor:", MTL_BLEND_ONE);
      if (hw_hdr)      /* what glows stays marked */
         mtl_set(color, "setAlphaBlendOperation:", MTL_BLEND_OP_MAX);
   }
   mtl.pso[which] = ((id (*)(id, SEL, id, id *))mtl_message)(mtl.dev,
         MTL_SEL("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
   mtl_release(&desc);
   if (!mtl.pso[which])
   {
      mtl_log_error("a pipeline state", error);
      hw_log("prboom: Metal would not take pipeline state %d\n", which);
   }
   return mtl.pso[which] != NULL;
}

static int mtl_init_pipelines(void)
{
   id layout, l0;
   id world_vs = mtl_function(air_world_vert, sizeof(air_world_vert), "world_vert");
   id world_fs = hw_hdr
      ? mtl_function(air_world_hdr_frag, sizeof(air_world_hdr_frag), "world_hdr_frag")
      : mtl_function(air_world_frag, sizeof(air_world_frag), "world_frag");
   id light_vs = mtl_function(air_light_vert, sizeof(air_light_vert), "light_vert");
   id light_fs = mtl_function(air_light_frag, sizeof(air_light_frag), "light_frag");
   id enc_vs   = NULL, enc_fs = NULL;
   int i, ok   = world_vs && world_fs && light_vs && light_fs;

   layout = mtl_send((id)objc_getClass("MTLVertexDescriptor"), "vertexDescriptor");
   mtl_attribute(layout, 0, MTL_VERTEX_FLOAT3, offsetof(hw_vertex_t, x));
   mtl_attribute(layout, 1, MTL_VERTEX_FLOAT2, offsetof(hw_vertex_t, u));
   mtl_attribute(layout, 2, MTL_VERTEX_UCHAR4_NORM, offsetof(hw_vertex_t, r));
   mtl_attribute(layout, 3, MTL_VERTEX_UCHAR4_NORM, offsetof(hw_vertex_t, light));
   l0 = mtl_send_uint(mtl_send(layout, "layouts"), "objectAtIndexedSubscript:", MTL_VB_STREAM);
   mtl_set(l0, "setStride:", sizeof(hw_vertex_t));

   for (i = 0; ok && i < HW_ST_COUNT; i++)
      ok = i == HW_ST_LIGHT ? mtl_pso(i, light_vs, light_fs, layout)
                            : mtl_pso(i, world_vs, world_fs, layout);
   if (ok && hw_hdr)
   {
      enc_vs = mtl_function(air_screen_vert, sizeof(air_screen_vert), "screen_vert");
      enc_fs = mtl_function(air_encode_frag, sizeof(air_encode_frag), "encode_frag");
      ok = enc_vs && enc_fs && mtl_pso(MTL_PSO_ENC, enc_vs, enc_fs, NULL);
   }
   mtl_release(&world_vs); mtl_release(&world_fs);
   mtl_release(&light_vs); mtl_release(&light_fs);
   mtl_release(&enc_vs);   mtl_release(&enc_fs);
   return ok;
}

static int mtl_init_states(void)
{
   int i;
   for (i = 0; i < 3; i++)
   {
      id desc = mtl_new("MTLDepthStencilDescriptor");
      mtl_set(desc, "setDepthCompareFunction:", i ? MTL_COMPARE_LESS_EQUAL : MTL_COMPARE_ALWAYS);
      mtl_set_bool(desc, "setDepthWriteEnabled:", i == 2);
      mtl.depth_state[i] = mtl_send_id(mtl.dev, "newDepthStencilStateWithDescriptor:", desc);
      mtl_release(&desc);
      if (!mtl.depth_state[i])
         return 0;
   }
   for (i = 0; i < 4; i++)
   {
      id desc = mtl_new("MTLSamplerDescriptor");
      if (i & 2)
      {
         mtl_set(desc, "setMinFilter:", MTL_FILTER_LINEAR);
         mtl_set(desc, "setMagFilter:", MTL_FILTER_LINEAR);
      }
      if (i & 1)
      {
         mtl_set(desc, "setSAddressMode:", MTL_ADDRESS_REPEAT);
         mtl_set(desc, "setTAddressMode:", MTL_ADDRESS_REPEAT);
      }
      mtl.sampler[i] = mtl_send_id(mtl.dev, "newSamplerStateWithDescriptor:", desc);
      mtl_release(&desc);
      if (!mtl.sampler[i])
         return 0;
   }
   mtl.set_pipeline         = MTL_SEL("setRenderPipelineState:");
   mtl.set_depth            = MTL_SEL("setDepthStencilState:");
   mtl.set_viewport         = MTL_SEL("setViewport:");
   mtl.set_vertex_buffer    = MTL_SEL("setVertexBuffer:offset:atIndex:");
   mtl.set_vertex_offset    = MTL_SEL("setVertexBufferOffset:atIndex:");
   mtl.set_fragment_offset  = MTL_SEL("setFragmentBufferOffset:atIndex:");
   mtl.set_fragment_texture = MTL_SEL("setFragmentTexture:atIndex:");
   mtl.set_fragment_sampler = MTL_SEL("setFragmentSamplerState:atIndex:");
   mtl.draw_indexed         = MTL_SEL("drawIndexedPrimitives:indexCount:indexType:"
         "indexBuffer:indexBufferOffset:");
   return 1;
}

/* --- per slot ---------------------------------------------------------- */

static int mtl_slot_streams(mtl_slot_t *s)
{
   mtl_release(&s->vb);
   mtl_release(&s->ib);
   s->vb_map = s->ib_map = NULL;
   if (     !(s->vb = mtl_buffer_new((mtl_uint)mtl.cap_v * sizeof(hw_vertex_t), MTL_STORAGE_SHARED))
         || !(s->ib = mtl_buffer_new((mtl_uint)mtl.cap_i * 4, MTL_STORAGE_SHARED)))
      return 0;
   s->vb_map = (void *)mtl_send(s->vb, "contents");
   s->ib_map = (void *)mtl_send(s->ib, "contents");
   return s->vb_map && s->ib_map;
}

static int mtl_slot_make(mtl_slot_t *s)
{
   if (!(s->cb = mtl_buffer_new(MTL_CB_SIZE, MTL_STORAGE_SHARED)))
      return 0;
   s->cb_map = (char *)mtl_send(s->cb, "contents");
   return s->cb_map && (!mtl.cap_v || mtl_slot_streams(s));
}

/* the GPU has read all the slot's frame gave it; asked, never waited for */
static int mtl_slot_done(mtl_slot_t *s)
{
   if (!s->flown)
      return 1;
   if (((mtl_uint (*)(id, SEL))mtl_message)(s->flown, MTL_SEL("status")) < MTL_STATUS_COMPLETED)
      return 0;
   mtl_release(&s->flown);
   return 1;
}

/* --- the pictures ------------------------------------------------------ */

/* How far the frontend's sync index has gone round since it was last
 * looked at: no less than this.  It stands still while the frontend
 * skips frames. */
static void mtl_turn(void)
{
   unsigned now = mtl.iface->get_sync_index(mtl.iface->handle);
   if (now >= mtl.indices)
      return;
   mtl.turn += (now + mtl.indices - mtl.index) % mtl.indices;
   mtl.index = now;
}

/* A target no frame of the frontend's still to be committed reads.  When
 * its index comes to a value, the frontend has committed what it drew
 * from the picture handed over under it, and it draws from a picture
 * until the next takes its place: so one is free once the index has gone
 * all the way round since that.  One replaced in the very turn it was
 * given in was never drawn from at all.  The one handed over last is the
 * frontend's, and a melt's (HW_CAP_SHOWN).  With none there is no
 * frame. */
static int mtl_target_pick(void)
{
   unsigned i;
   int sure = -1, skipped = -1;
#define MTL_OLDER(t, than) ((than) < 0 || (int)((t)->order - mtl.target[than].order) < 0)
   for (i = 0; i < mtl.ntargets; i++)
   {
      mtl_target_t *t = &mtl.target[i];
      if ((int)i == mtl.shown)
         continue;
      if (!t->lent || mtl.turn - t->taken >= mtl.indices)
      {
         t->lent = 0;
         if (MTL_OLDER(t, sure))
            sure = (int)i;
      }
      else if (t->given == t->taken && MTL_OLDER(t, skipped))
         skipped = (int)i;
   }
#undef MTL_OLDER
   return sure >= 0 ? sure : skipped;
}

/* the frame's size changed: an event */
static int mtl_target_size(mtl_target_t *t, unsigned w, unsigned h)
{
   if (t->w != w || t->h != h)
   {
      mtl_release(&t->color);
      mtl_release(&t->out);
      t->w = t->h = 0;
      if (!(t->color = mtl_texture_new(MTL_SCENE_FORMAT, w, h, MTL_STORAGE_PRIVATE,
                  MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ)))
         return 0;
      if (hw_hdr && !(t->out = mtl_texture_new(MTL_FORMAT_RGB10A2, w, h, MTL_STORAGE_PRIVATE,
                  MTL_USAGE_RENDER_TARGET | MTL_USAGE_SHADER_READ)))
         return 0;
      t->w = w;
      t->h = h;
   }
   if (mtl.depth_w != w || mtl.depth_h != h)
   {
      mtl_release(&mtl.depth);
      mtl.depth_w = mtl.depth_h = 0;
      if (!(mtl.depth = mtl_texture_new(MTL_FORMAT_DEPTH32, w, h,
                  mtl.tiled ? MTL_STORAGE_MEMORYLESS : MTL_STORAGE_PRIVATE,
                  MTL_USAGE_RENDER_TARGET)))
         return 0;
      mtl.depth_w = w;
      mtl.depth_h = h;
   }
   return 1;
}

/* --- init -------------------------------------------------------------- */

static int mtl_fetch(void)
{
   const struct retro_hw_render_interface_metal *iface = NULL;
   if (!hw_environ || !hw_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
      return 0;
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_METAL
         || iface->interface_version < RETRO_HW_RENDER_INTERFACE_METAL_VERSION
         || !iface->device || !iface->command_queue)
      return 0;
   /* a context that was kept goes on with the device it has */
   if (mtl.dev && (mtl.dev != (id)iface->device || mtl.queue != (id)iface->command_queue))
      return 0;
   mtl.iface = iface;
   mtl.dev   = (id)iface->device;
   mtl.queue = (id)iface->command_queue;
   return 1;
}

/* what the device can do */
static void mtl_init_device(void)
{
#if TARGET_OS_IPHONE
   /* of iOS 10, like textures in tile memory alone */
   mtl.tiled = objc_getClass("MTLHeapDescriptor") != NULL;
#else
   SEL family = MTL_SEL("supportsFamily:");
   mtl.tiled  = ((BOOL (*)(id, SEL, SEL))mtl_message)(mtl.dev,
         MTL_SEL("respondsToSelector:"), family)
      && ((BOOL (*)(id, SEL, long))mtl_message)(mtl.dev, family, MTL_GPU_FAMILY_APPLE1);
#endif
}

static void mtl_deinit(void);

static int mtl_init(void)
{
   id pool;
   unsigned i, mask;
   int ok;

   memset(&mtl, 0, sizeof(mtl));
   mtl.filling = -1;
   mtl.shown   = -1;
   if (!mtl_fetch())
   {
      hw_log("prboom: Metal: the frontend has no render interface for it\n");
      return 0;
   }
   pool = mtl_pool_new();
   mtl_init_device();
   ok = mtl_init_pipelines() && mtl_init_states();
   mask = mtl.iface->get_sync_index_mask(mtl.iface->handle);
   for (i = 0; i < 32; i++)
      if (mask & (1u << i))
         mtl.indices = i + 1;
   if (!mtl.indices)
      mtl.indices = 1;
   /* one more slot than the frontend has frames in flight, and two more
    * pictures: the one it holds, and one for the turn round */
   if (mtl.indices > MTL_TARGETS - 2)
      mtl.indices = MTL_TARGETS - 2;
   mtl.nslots   = mtl.indices + 1;
   mtl.ntargets = mtl.indices + 2;
   for (i = 0; ok && i < mtl.nslots; i++)
      ok = mtl_slot_make(&mtl.slot[i]);
   mtl.index = mtl.iface->get_sync_index(mtl.iface->handle);
   if (mtl.index >= mtl.indices)
      mtl.index = 0;
   mtl_pool_drain(pool);
   if (!ok)
   {
      mtl_deinit();
      return 0;
   }
   hw_log("prboom: Metal renderer, %u frame slots, %u pictures%s\n", mtl.nslots, mtl.ntargets,
         mtl.tiled ? ", depth in tile memory" : "");
   return 1;
}

static void mtl_tex_reset(void)
{
   unsigned i;
   for (i = 0; i < mtl.ntex; i++)
      mtl_release(&mtl.tex[i].tex);
   mtl.ntex = 0;
   mtl.num_copies = 0;
}

static void mtl_stills_free(void)
{
   int i;
   for (i = 0; i < HW_STILLS; i++)
      mtl_release(&mtl.still[i]);
   mtl.still_w = mtl.still_h = 0;
}

static int mtl_set_stills(unsigned w, unsigned h)
{
   int i;
   mtl_stills_free();
   for (i = 0; i < HW_STILLS; i++)
      if (!(mtl.still[i] = mtl_texture_new(MTL_SCENE_FORMAT, w, h, MTL_STORAGE_PRIVATE,
                  MTL_USAGE_SHADER_READ)))
      {
         mtl_stills_free();
         return 0;
      }
   mtl.still_w = w;
   mtl.still_h = h;
   return 1;
}

/* Nothing is waited for: the command buffers in flight keep what they
 * use until they are done. */
static void mtl_deinit(void)
{
   unsigned i;
   if (!mtl.dev)
      return;
   if (mtl.iface)
      mtl.iface->set_texture(mtl.iface->handle, NULL);
   mtl_tex_reset();
   mtl_stills_free();
   mtl_release(&mtl.store);
   mtl_release(&mtl.depth);
   for (i = 0; i < MTL_SLOTS; i++)
   {
      mtl_slot_t *s = &mtl.slot[i];
      mtl_release(&s->vb);
      mtl_release(&s->ib);
      mtl_release(&s->cb);
      mtl_release(&s->flown);
   }
   for (i = 0; i < MTL_TARGETS; i++)
   {
      mtl_release(&mtl.target[i].color);
      mtl_release(&mtl.target[i].out);
   }
   for (i = 0; i < mtl.num_stages; i++)
      mtl_release(&mtl.stages[i].buf);
   for (i = 0; i <= MTL_PSO_ENC; i++)
      mtl_release(&mtl.pso[i]);
   for (i = 0; i < 3; i++)
      mtl_release(&mtl.depth_state[i]);
   for (i = 0; i < 4; i++)
      mtl_release(&mtl.sampler[i]);
   free(mtl.tex); free(mtl.stages); free(mtl.copies);
   memset(&mtl, 0, sizeof(mtl));
}

/* --- textures ---------------------------------------------------------- */

static char *mtl_stage_alloc(mtl_uint size, id *buf, mtl_uint *offset)
{
   mtl_stage_t *st = mtl.filling >= 0 ? &mtl.stages[mtl.filling] : NULL;
   unsigned i;

   if (!st || st->used + size > st->size)
   {
      if (st)
         st->state = -3;
      st = NULL;
      for (i = 0; i < mtl.num_stages && !st; i++)
         if (mtl.stages[i].state == -1 && mtl.stages[i].size >= size)
            st = &mtl.stages[i];
      if (!st)
      {
         mtl_stage_t *grown = (mtl_stage_t *)mtl_grow(mtl.stages, &mtl.stage_cap,
               mtl.num_stages + 1, sizeof(mtl_stage_t));
         if (!grown)
            return NULL;
         mtl.stages = grown;
         st = &mtl.stages[mtl.num_stages];
         st->size = size > MTL_STAGE_SIZE ? size : MTL_STAGE_SIZE;
         if (!(st->buf = mtl_buffer_new(st->size, MTL_STORAGE_SHARED)))
            return NULL;
         st->map = (char *)mtl_send(st->buf, "contents");
         mtl.num_stages++;
      }
      st->used  = 0;
      st->state = -2;
      mtl.filling = (int)(st - mtl.stages);
   }
   *buf    = st->buf;
   *offset = st->used;
   st->used += (size + 15) & ~(mtl_uint)15;
   return st->map + *offset;
}

/* the rows as they are: the copy takes any pitch */
static void mtl_queue_copy(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   mtl_tex_t *t = &mtl.tex[tex - 1];
   mtl_uint size = (mtl_uint)t->w * 4 * rows, off;
   mtl_copy_t *grown;
   id buf;
   char *dst;
   if (!rows || y0 >= t->h || rows > t->h - y0)
      return;
   grown = (mtl_copy_t *)mtl_grow(mtl.copies, &mtl.copy_cap, mtl.num_copies + 1, sizeof(mtl_copy_t));
   if (!grown)
      return;
   mtl.copies = grown;
   if (!(dst = mtl_stage_alloc(size, &buf, &off)))
      return;
   memcpy(dst, rgba, (size_t)size);
   mtl.copies[mtl.num_copies].tex    = tex;
   mtl.copies[mtl.num_copies].src    = buf;
   mtl.copies[mtl.num_copies].offset = off;
   mtl.copies[mtl.num_copies].y0     = y0;
   mtl.copies[mtl.num_copies].rows   = rows;
   mtl.num_copies++;
}

static unsigned mtl_tex_create(unsigned w, unsigned h, const unsigned char *rgba, unsigned flags)
{
   mtl_tex_t *t, *grown;

   if (!mtl.dev || !w || !h)
      return 0;
   grown = (mtl_tex_t *)mtl_grow(mtl.tex, &mtl.tex_cap, mtl.ntex + 1, sizeof(mtl_tex_t));
   if (!grown)
      return 0;
   mtl.tex = grown;
   t = &mtl.tex[mtl.ntex];
   memset(t, 0, sizeof(*t));
   if (!(t->tex = mtl_texture_new(MTL_FORMAT_RGBA8, w, h, MTL_STORAGE_PRIVATE, MTL_USAGE_SHADER_READ)))
      return 0;
   t->w = w;
   t->h = h;
   t->flags = flags;
   mtl.ntex++;
   if (rgba)
      mtl_queue_copy(mtl.ntex, rgba, 0, h);
   return mtl.ntex;
}

static void mtl_tex_update(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   if (tex && tex <= mtl.ntex)
      mtl_queue_copy(tex, rgba, y0, rows);
}

static int mtl_set_capacity(unsigned nv, unsigned ni, unsigned ns)
{
   unsigned i;
   mtl.cap_v = nv;
   mtl.cap_i = ni;
   mtl.cap_s = ns;
   mtl_release(&mtl.store);
   if (ns && !(mtl.store = mtl_buffer_new((mtl_uint)ns * sizeof(hw_vertex_t), MTL_STORAGE_PRIVATE)))
      return 0;
   for (i = 0; i < mtl.nslots; i++)
      if (!mtl_slot_streams(&mtl.slot[i]))
         return 0;
   return 1;
}

/* --- the frame --------------------------------------------------------- */

static int mtl_frame_begin(unsigned width, unsigned height,
      hw_vertex_t **vertices, unsigned **indices)
{
   mtl_slot_t *s = NULL;
   unsigned i;
   int target;

   if (!mtl.cap_v || !mtl_fetch())
      return 0;
   /* The frame is written into a slot the GPU has finished with, and
    * drawn into a picture the frontend has: with none of either the
    * frame is not drawn, and nothing is waited for. */
   mtl_turn();
   for (i = 1; i <= mtl.nslots && !s; i++)
      if (mtl_slot_done(&mtl.slot[(mtl.cur + i) % mtl.nslots]))
         s = &mtl.slot[(mtl.cur + i) % mtl.nslots];
   if (!s || !s->vb_map || !s->ib_map || (target = mtl_target_pick()) < 0)
      return 0;
   mtl.cur = (unsigned)(s - mtl.slot);
   for (i = 0; i < mtl.num_stages; i++)
      if (mtl.stages[i].state == (int)mtl.cur)
         mtl.stages[i].state = -1;
   if (!mtl_target_size(&mtl.target[target], width, height))
      return 0;
   mtl.drawn = target;
   *vertices = (hw_vertex_t *)s->vb_map;
   *indices  = (unsigned *)s->ib_map;
   return 1;
}

static float mtl_alpha_ref(int state)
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

static void mtl_copy_texture(id blit, id from, id to, unsigned w, unsigned h)
{
   mtl_origin_t zero;
   mtl_size_t size;
   memset(&zero, 0, sizeof(zero));
   size.width  = w;
   size.height = h;
   size.depth  = 1;
   ((void (*)(id, SEL, id, mtl_uint, mtl_uint, mtl_origin_t, mtl_size_t, id,
         mtl_uint, mtl_uint, mtl_origin_t))mtl_message)(blit,
         MTL_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
         from, 0, 0, zero, size, to, 0, 0, zero);
}

/* pixels on their way to textures, and the picture a melt starts from */
static void mtl_frame_copies(id cmd, const hw_frame_t *f)
{
   const mtl_target_t *shown = mtl.shown >= 0 ? &mtl.target[mtl.shown] : NULL;
   int take = f->take_shown && mtl.still[0] && shown && shown->color
      && shown->w == mtl.still_w && shown->h == mtl.still_h;
   unsigned i;
   id blit;

   if (mtl.num_copies || take)
   {
      blit = mtl_send(cmd, "blitCommandEncoder");
      for (i = 0; i < mtl.num_copies; i++)
      {
         const mtl_copy_t *c = &mtl.copies[i];
         const mtl_tex_t *t;
         mtl_origin_t at;
         mtl_size_t size;
         if (c->tex > mtl.ntex)
            continue;
         t = &mtl.tex[c->tex - 1];
         at.x = 0;
         at.y = c->y0;
         at.z = 0;
         size.width  = t->w;
         size.height = c->rows;
         size.depth  = 1;
         ((void (*)(id, SEL, id, mtl_uint, mtl_uint, mtl_uint, mtl_size_t, id,
               mtl_uint, mtl_uint, mtl_origin_t))mtl_message)(blit,
               MTL_SEL("copyFromBuffer:sourceOffset:sourceBytesPerRow:"
                  "sourceBytesPerImage:sourceSize:toTexture:destinationSlice:"
                  "destinationLevel:destinationOrigin:"),
               c->src, c->offset, (mtl_uint)t->w * 4, (mtl_uint)t->w * 4 * c->rows,
               size, t->tex, 0, 0, at);
      }
      if (take)
         mtl_copy_texture(blit, shown->color, mtl.still[0], shown->w, shown->h);
      mtl_send(blit, "endEncoding");
   }
   mtl.num_copies = 0;
   for (i = 0; i < mtl.num_stages; i++)
      if (mtl.stages[i].state == -2 || mtl.stages[i].state == -3)
         mtl.stages[i].state = (int)mtl.cur;
   mtl.filling = -1;
}

static void mtl_uniforms(const mtl_slot_t *s, const hw_frame_t *f)
{
   unsigned i;
   int st, view, done = -1;

   for (st = 0; st < HW_ST_COUNT; st++)
      for (view = 0; view < HW_VIEW_COUNT; view++)
      {
         float *blk;
         if (!(f->views & (1u << view)))
            continue;
         blk = (float *)(s->cb_map + (st * HW_VIEW_COUNT + view) * MTL_CB_STRIDE);
         memcpy(blk, f->mvp[view], sizeof(float) * 16);
         memcpy(blk + 16, f->lightplane[view], sizeof(float) * 4);
         blk[20] = mtl_alpha_ref(st);
         HW_FRAME_LIGHT(f, st, view, blk + 21);
         blk[24] = f->glow;
      }
   /* and one a light, for the view it is drawn in */
   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      float *blk;
      if (b->state != HW_ST_LIGHT || (int)b->light == done || b->light >= HW_LIGHTS)
         continue;
      done = b->light;
      blk = (float *)(s->cb_map + MTL_CB_LIGHTS * MTL_CB_STRIDE + b->light * MTL_CB_LIGHT);
      memcpy(blk, f->mvp[b->view], sizeof(float) * 16);
      memcpy(blk + 16, f->lightplane[b->view], sizeof(float) * 4);
      blk[20] = 0.0f;
      HW_FRAME_LIGHT(f, b->state, b->view, blk + 21);
      memcpy(blk + 24, &f->lights[b->light], sizeof(hw_light_t));
   }
}

/* a pass that clears what it draws into; a depth that is of no use
 * after it */
static id mtl_pass_begin(id cmd, id color, id depth)
{
   mtl_color_t black;
   id a;
   id desc = mtl_send((id)objc_getClass("MTLRenderPassDescriptor"), "renderPassDescriptor");

   black.red = black.green = black.blue = 0.0;
   black.alpha = 1.0;
   a = mtl_send_uint(mtl_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
   mtl_set_id(a, "setTexture:", color);
   mtl_set(a, "setLoadAction:", depth ? MTL_LOAD_CLEAR : MTL_LOAD_DONT_CARE);
   mtl_set(a, "setStoreAction:", MTL_STORE);
   ((void (*)(id, SEL, mtl_color_t))mtl_message)(a, MTL_SEL("setClearColor:"), black);
   if (depth)
   {
      a = mtl_send(desc, "depthAttachment");
      mtl_set_id(a, "setTexture:", depth);
      mtl_set(a, "setLoadAction:", MTL_LOAD_CLEAR);
      mtl_set(a, "setStoreAction:", MTL_STORE_DONT_CARE);
      ((void (*)(id, SEL, double))mtl_message)(a, MTL_SEL("setClearDepth:"), 1.0);
   }
   return mtl_send_id(cmd, "renderCommandEncoderWithDescriptor:", desc);
}

static void mtl_viewport(id enc, double x, double y, double w, double h)
{
   mtl_viewport_t vp;
   vp.x = x;
   vp.y = y;
   vp.width  = w;
   vp.height = h;
   vp.znear  = 0.0;
   vp.zfar   = 1.0;
   ((void (*)(id, SEL, mtl_viewport_t))mtl_message)(enc, mtl.set_viewport, vp);
}

static void mtl_draws(id enc, const mtl_slot_t *s, const hw_frame_t *f)
{
   unsigned i, last_tex = 0;
   int last_state = -1, last_view = -1, last_store = 0, last_light = 0, last_depth = -1;

   mtl_buffer_at(enc, mtl.set_vertex_buffer, s->vb, 0, MTL_VB_STREAM);
   mtl_buffer_at(enc, mtl.set_vertex_buffer, s->cb, 0, MTL_VB_BLOCK);
   mtl_buffer_at(enc, MTL_SEL("setFragmentBuffer:offset:atIndex:"), s->cb, 0, MTL_FB_BLOCK);
   if (f->map && f->map <= mtl.ntex)
      mtl_id_at(enc, mtl.set_fragment_texture, mtl.tex[f->map - 1].tex, MTL_TEX_MAP);
   else if (mtl.ntex)
      mtl_id_at(enc, mtl.set_fragment_texture, mtl.tex[0].tex, MTL_TEX_MAP);
   mtl_id_at(enc, mtl.set_fragment_sampler, mtl.sampler[2], MTL_TEX_MAP);

   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      if (b->state != last_state || b->view != last_view || b->light != last_light)
      {
         mtl_uint at = b->state == HW_ST_LIGHT
            ? (mtl_uint)MTL_CB_LIGHTS * MTL_CB_STRIDE + (mtl_uint)b->light * MTL_CB_LIGHT
            : (mtl_uint)(b->state * HW_VIEW_COUNT + b->view) * MTL_CB_STRIDE;
         if (b->view != last_view)
         {
            if (b->view != HW_VIEW_2D)
               mtl_viewport(enc, f->vp_x, f->vp_y, f->vp_w, f->vp_h);
            else
               mtl_viewport(enc, 0.0, 0.0, f->width, f->height);
         }
         if (b->state != last_state)
         {
            int depth = b->state == HW_ST_SKYBG || b->state == HW_ST_2D ? 0
               : b->state == HW_ST_SKYMASK || b->state == HW_ST_OPAQUE || b->state == HW_ST_MASKED ? 2 : 1;
            ((void (*)(id, SEL, id))mtl_message)(enc, mtl.set_pipeline, mtl.pso[b->state]);
            if (depth != last_depth)
               ((void (*)(id, SEL, id))mtl_message)(enc, mtl.set_depth, mtl.depth_state[depth]);
            last_depth = depth;
         }
         mtl_offset_at(enc, mtl.set_vertex_offset, at, MTL_VB_BLOCK);
         mtl_offset_at(enc, mtl.set_fragment_offset, at, MTL_FB_BLOCK);
         last_state = b->state;
         last_light = b->light;
         last_view  = b->view;
      }
      if (b->tex != last_tex && b->tex && (b->tex <= mtl.ntex || b->tex >= HW_TEX_STILL))
      {
         int still = b->tex >= HW_TEX_STILL;
         unsigned flags = still ? 0 : mtl.tex[b->tex - 1].flags;
         id tex = still ? (b->tex - HW_TEX_STILL < HW_STILLS ? mtl.still[b->tex - HW_TEX_STILL] : NULL)
                        : mtl.tex[b->tex - 1].tex;
         if (!tex)
            continue;
         mtl_id_at(enc, mtl.set_fragment_texture, tex, MTL_TEX);
         mtl_id_at(enc, mtl.set_fragment_sampler,
               mtl.sampler[((flags & HW_TEX_LINEAR) ? 2 : 0) + ((flags & HW_TEX_REPEAT) ? 1 : 0)],
               MTL_TEX);
         last_tex = b->tex;
      }
      if (b->store != last_store && (!b->store || mtl.store))
      {
         mtl_buffer_at(enc, mtl.set_vertex_buffer, b->store ? mtl.store : s->vb, 0, MTL_VB_STREAM);
         last_store = b->store;
      }
      if (last_tex && b->store == last_store)
         ((void (*)(id, SEL, mtl_uint, mtl_uint, mtl_uint, id, mtl_uint))mtl_message)(enc,
               mtl.draw_indexed, MTL_PRIMITIVE_TRIANGLE, b->num_indices, MTL_INDEX_UINT32,
               s->ib, (mtl_uint)b->first_index * 4);
   }
}

/* the picture is the frontend's to show, and the last one is not */
static void mtl_hand_over(void)
{
   mtl_target_t *t = &mtl.target[mtl.drawn];
   mtl.iface->set_texture(mtl.iface->handle, hw_hdr ? t->out : t->color);
   if (mtl.shown >= 0)
   {
      mtl.target[mtl.shown].taken = mtl.turn;
      mtl.target[mtl.shown].order = ++mtl.order;
   }
   t->lent  = 1;
   t->given = t->taken = mtl.turn;
   mtl.shown = mtl.drawn;
}

static void mtl_frame_end(const hw_frame_t *f)
{
   mtl_slot_t *s   = &mtl.slot[mtl.cur];
   mtl_target_t *t = &mtl.target[mtl.drawn];
   int grab = f->grab > 0 && f->grab <= HW_STILLS && mtl.still[f->grab - 1]
      && mtl.still_w == f->width && mtl.still_h == f->height;
   unsigned i;
   id pool = mtl_pool_new();
   id cmd  = mtl_send(mtl.queue, "commandBuffer");
   id enc;

   if (!cmd)
   {
      mtl_pool_drain(pool);
      return;
   }
   mtl_frame_copies(cmd, f);
   mtl_uniforms(s, f);

   if ((enc = mtl_pass_begin(cmd, t->color, mtl.depth)))
   {
      mtl_draws(enc, s, f);
      mtl_send(enc, "endEncoding");
   }

   /* what the frame leaves behind: vertices in the store, from its
    * stream, and a still */
   if ((f->num_keeps && mtl.store) || grab)
   {
      id blit = mtl_send(cmd, "blitCommandEncoder");
      if (mtl.store)
         for (i = 0; i < f->num_keeps; i++)
            ((void (*)(id, SEL, id, mtl_uint, id, mtl_uint, mtl_uint))mtl_message)(blit,
                  MTL_SEL("copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:"),
                  s->vb, (mtl_uint)f->keeps[i].from * sizeof(hw_vertex_t),
                  mtl.store, (mtl_uint)f->keeps[i].to * sizeof(hw_vertex_t),
                  (mtl_uint)f->keeps[i].count * sizeof(hw_vertex_t));
      if (grab)
         mtl_copy_texture(blit, t->color, mtl.still[f->grab - 1], t->w, t->h);
      mtl_send(blit, "endEncoding");
   }

   if (hw_hdr && !f->unseen && (enc = mtl_pass_begin(cmd, t->out, NULL)))
   {
      /* the frame as HDR10, from what was drawn */
      float *blk = (float *)(s->cb_map + MTL_CB_ENC * MTL_CB_STRIDE);
      memcpy(blk, f->grade, sizeof(float) * 16);
      blk[16] = 2.0f; blk[17] = -2.0f; blk[18] = -1.0f; blk[19] = 1.0f;
      mtl_viewport(enc, 0.0, 0.0, f->width, f->height);
      ((void (*)(id, SEL, id))mtl_message)(enc, mtl.set_pipeline, mtl.pso[MTL_PSO_ENC]);
      mtl_buffer_at(enc, mtl.set_vertex_buffer, s->cb, MTL_CB_ENC * MTL_CB_STRIDE, MTL_VB_BLOCK);
      mtl_buffer_at(enc, MTL_SEL("setFragmentBuffer:offset:atIndex:"), s->cb,
            MTL_CB_ENC * MTL_CB_STRIDE, MTL_FB_BLOCK);
      mtl_id_at(enc, mtl.set_fragment_texture, t->color, MTL_TEX);
      mtl_id_at(enc, mtl.set_fragment_sampler, mtl.sampler[0], MTL_TEX);
      ((void (*)(id, SEL, mtl_uint, mtl_uint, mtl_uint))mtl_message)(enc,
            MTL_SEL("drawPrimitives:vertexStart:vertexCount:"), MTL_PRIMITIVE_TRIANGLE, 0, 3);
      mtl_send(enc, "endEncoding");
   }

   /* before video_refresh: the frontend's work on the queue comes after */
   mtl_send(cmd, "commit");
   s->flown = mtl_send(cmd, "retain");
   if (!f->unseen)
      mtl_hand_over();
   mtl_pool_drain(pool);
}

const hw_backend_t hw_backend_metal =
{
   "Metal",
   HW_CAP_DEPTH_ZERO_ONE | HW_CAP_NPOT_REPEAT | HW_CAP_STORE | HW_CAP_SHOWN,
   mtl_init,
   mtl_deinit,
   mtl_tex_create,
   mtl_tex_update,
   mtl_tex_reset,
   mtl_set_capacity,
   mtl_set_stills,
   mtl_frame_begin,
   mtl_frame_end,
   NULL
};

#endif /* HAVE_HW_METAL */
