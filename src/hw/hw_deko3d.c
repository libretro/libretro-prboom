/*
 * hw_deko3d.c: the Nintendo Switch renderer, on the frontend's deko3d
 * device.
 *
 * What a frame writes - its command memory, its streams, its uniforms -
 * belongs to a slot, and a slot is written again only once the fence of
 * its last submission has passed.  The picture is one of a ring of
 * images of its own: the frontend blits it on its own queue, so when an
 * image is free is a matter of the frontend's sync index and not of our
 * fence (dk_target_pick).  The streams are mapped memory the builder
 * writes in place, never read back: the CPU does not cache it.  Shaders
 * are bytecode the tree carries (src/hw/dksh, dksh2).  Nothing waits on the GPU
 * outside teardown: what is retired goes to a grave list.
 *
 * deko3d ends the process where another library returns an error, memory
 * that ran out among them, so blocks are given storage that was
 * allocated here, and command memory is counted before it is used.
 *
 * The frontend links deko3d, or does not have it: the calls are weak,
 * and without them there is no renderer and the core still links.
 */
#ifdef HAVE_HW_DEKO3D

#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <malloc.h>

#include "libretro_deko3d.h"
#include "hw_rhi.h"

/* the same for either console's GPU */
#ifdef __SWITCH2__
#include "dksh2/world_vert.h"
#include "dksh2/world_frag.h"
#include "dksh2/light_vert.h"
#include "dksh2/light_frag.h"
#else
#include "dksh/world_vert.h"
#include "dksh/world_frag.h"
#include "dksh/light_vert.h"
#include "dksh/light_frag.h"
#endif

#pragma weak dkMemBlockCreate
#pragma weak dkMemBlockDestroy
#pragma weak dkMemBlockGetCpuAddr
#pragma weak dkMemBlockGetGpuAddr
#pragma weak dkFenceWait
#pragma weak dkCmdBufCreate
#pragma weak dkCmdBufDestroy
#pragma weak dkCmdBufAddMemory
#pragma weak dkCmdBufFinishList
#pragma weak dkCmdBufClear
#pragma weak dkCmdBufSignalFence
#pragma weak dkCmdBufBarrier
#pragma weak dkCmdBufBindShaders
#pragma weak dkCmdBufBindUniformBuffers
#pragma weak dkCmdBufBindTextures
#pragma weak dkCmdBufBindImageDescriptorSet
#pragma weak dkCmdBufBindSamplerDescriptorSet
#pragma weak dkCmdBufBindRenderTargets
#pragma weak dkCmdBufBindRasterizerState
#pragma weak dkCmdBufBindColorState
#pragma weak dkCmdBufBindColorWriteState
#pragma weak dkCmdBufBindBlendStates
#pragma weak dkCmdBufBindDepthStencilState
#pragma weak dkCmdBufBindVtxAttribState
#pragma weak dkCmdBufBindVtxBufferState
#pragma weak dkCmdBufBindVtxBuffers
#pragma weak dkCmdBufBindIdxBuffer
#pragma weak dkCmdBufSetViewports
#pragma weak dkCmdBufSetScissors
#pragma weak dkCmdBufClearColor
#pragma weak dkCmdBufClearDepthStencil
#pragma weak dkCmdBufDrawIndexed
#pragma weak dkCmdBufCopyBuffer
#pragma weak dkCmdBufCopyImage
#pragma weak dkCmdBufCopyBufferToImage
#pragma weak dkQueueCreate
#pragma weak dkQueueDestroy
#pragma weak dkQueueIsInErrorState
#pragma weak dkQueueSubmitCommands
#pragma weak dkQueueFlush
#pragma weak dkQueueWaitIdle
#pragma weak dkShaderInitialize
#pragma weak dkImageLayoutInitialize
#pragma weak dkImageLayoutGetSize
#pragma weak dkImageLayoutGetAlignment
#pragma weak dkImageInitialize
#pragma weak dkImageDescriptorInitialize
#pragma weak dkSamplerDescriptorInitialize

#define DK_ALIGN(v, a)  (((v) + ((a) - 1u)) & ~((a) - 1u))
#define DK_SLOTS        8
#define DK_TARGETS      (DK_SLOTS + 1)
#define DK_UBO_STRIDE   DK_UNIFORM_BUF_ALIGNMENT
#define DK_UBO_LIGHTS   (HW_ST_COUNT * HW_VIEW_COUNT)
#define DK_UBO_LIGHT    (2 * DK_UBO_STRIDE)     /* what a light's block takes */
#define DK_UBO_SIZE     (DK_UBO_LIGHTS * DK_UBO_STRIDE + HW_LIGHTS * DK_UBO_LIGHT)
typedef char dk_light_fits[24 * sizeof(float) + sizeof(hw_light_t) <= DK_UBO_LIGHT ? 1 : -1];
#define DK_STAGE_SIZE   (4u * 1024u * 1024u)
#define DK_TEXBLOCK     (16u * 1024u * 1024u)
/* image descriptors: the stills' first, a pair for each time they are
 * made, then the textures', which go round so that a level's do not take
 * the place of those a frame still on the GPU reads */
#define DK_STILL_GENS   16
#define DK_DESC_STILLS  (HW_STILLS * DK_STILL_GENS)
#define DK_DESC_COUNT   16384u
#define DK_TEX_MAX      ((DK_DESC_COUNT - DK_DESC_STILLS) / 2u)
/* Command memory, in words of 4 bytes, and the most each thing takes of
 * it: what deko3d reserves for the calls, rounded up. */
#define DK_CMD_WORDS    (512u * 1024u)
#define DK_WORDS_FRAME  1024u       /* targets, clears, fixed state, barriers, stills, the fence */
#define DK_WORDS_COPY   32u
#define DK_WORDS_KEEP   12u
#define DK_WORDS_STATE  80u         /* a change of state, view and uniforms */
#define DK_WORDS_BATCH  24u         /* a texture, a vertex buffer, a draw */

typedef struct dk_mem
{
   DkMemBlock block;
   void *storage;
   void *map;
   DkGpuAddr gpu;
   uint32_t size;
} dk_mem_t;

typedef struct dk_tex
{
   DkImage image;
   DkResHandle handle;
   unsigned w, h;
   unsigned bytes;               /* of a texel */
} dk_tex_t;

typedef struct dk_stage
{
   dk_mem_t m;
   uint32_t used;
   int state;              /* -1 free, -2 filling, -3 full, else the slot it flew with */
} dk_stage_t;

typedef struct dk_copy
{
   unsigned tex, stage;
   uint32_t offset;
   unsigned y0, rows;
} dk_copy_t;

typedef struct dk_grave
{
   dk_mem_t m;
   unsigned frame;
   unsigned turn;          /* what the frontend may read waits for its index too */
   int lent;
} dk_grave_t;

/* an image the size of the frame, and what the frontend may do with it */
typedef struct dk_target
{
   dk_mem_t m;
   DkImage image;
   unsigned w, h;
   unsigned given, taken;  /* the turn it was handed over in, and another in its place */
   unsigned order;
   int lent;
} dk_target_t;

typedef struct dk_slot
{
   int made;
   int flying;             /* submitted, and not yet seen finished */
   unsigned frame;
   DkFence fence;
   DkCmdBuf cmd;
   dk_mem_t cmd_mem, vb, ib, ubo;
} dk_slot_t;

static struct
{
   const struct retro_hw_render_interface_deko3d *iface;
   DkDevice dev;
   DkQueue queue;
   dk_mem_t code, desc, store, depth_mem;
   DkShader world_vs, world_fs, light_vs, light_fs;
   DkImage depth;             /* one for every frame: they follow each other on the queue */
   unsigned depth_w, depth_h;
   dk_slot_t slot[DK_SLOTS];
   unsigned cur, nslots;
   dk_target_t target[DK_TARGETS];
   unsigned ntargets, order;
   int drawn, shown;          /* targets: this frame's, and the one handed over; -1 */
   unsigned indices;          /* the frontend's sync index: how many, the last seen, */
   unsigned index, turn;      /* and how far it is known to have gone */
   unsigned cap_v, cap_i, cap_s;
   dk_mem_t still_mem[HW_STILLS];
   DkImage still[HW_STILLS];
   DkResHandle still_handle[HW_STILLS];
   unsigned still_w, still_h, still_gen;
   dk_tex_t *tex;
   unsigned ntex, tex_cap;
   unsigned desc_next;
   dk_mem_t *blocks;
   unsigned num_blocks, block_cap;
   uint32_t block_used;
   dk_stage_t *stages;
   unsigned num_stages, stage_cap;
   int filling;
   dk_copy_t *copies;
   unsigned num_copies, copy_cap;
   dk_grave_t *graves;
   unsigned num_graves, grave_cap;
   unsigned frame;
   unsigned words;            /* command memory left */
   unsigned width, height;
   int failed;
} dk;

/* --- small things ------------------------------------------------------ */

static int dk_linked(void)
{
   return dkMemBlockCreate && dkMemBlockDestroy && dkMemBlockGetCpuAddr && dkMemBlockGetGpuAddr
      && dkFenceWait && dkCmdBufCreate && dkCmdBufDestroy && dkCmdBufAddMemory
      && dkCmdBufFinishList && dkCmdBufClear && dkCmdBufSignalFence && dkCmdBufBarrier
      && dkCmdBufBindShaders && dkCmdBufBindUniformBuffers && dkCmdBufBindTextures
      && dkCmdBufBindImageDescriptorSet && dkCmdBufBindSamplerDescriptorSet
      && dkCmdBufBindRenderTargets && dkCmdBufBindRasterizerState && dkCmdBufBindColorState
      && dkCmdBufBindColorWriteState && dkCmdBufBindBlendStates && dkCmdBufBindDepthStencilState
      && dkCmdBufBindVtxAttribState && dkCmdBufBindVtxBufferState && dkCmdBufBindVtxBuffers
      && dkCmdBufBindIdxBuffer && dkCmdBufSetViewports && dkCmdBufSetScissors
      && dkCmdBufClearColor && dkCmdBufClearDepthStencil && dkCmdBufDrawIndexed
      && dkCmdBufCopyBuffer && dkCmdBufCopyImage && dkCmdBufCopyBufferToImage
      && dkQueueCreate && dkQueueDestroy && dkQueueIsInErrorState && dkQueueSubmitCommands
      && dkQueueFlush && dkQueueWaitIdle && dkShaderInitialize && dkImageLayoutInitialize
      && dkImageLayoutGetSize && dkImageLayoutGetAlignment && dkImageInitialize
      && dkImageDescriptorInitialize && dkSamplerDescriptorInitialize;
}

/* room for one more; NULL, and what there was kept, when there is none */
static void *dk_grow(void **p, unsigned *cap, unsigned have, size_t elem)
{
   if (have >= *cap)
   {
      unsigned n = have * 2 + 64;
      void *q = realloc(*p, elem * (size_t)n);
      if (!q)
         return NULL;
      *p   = q;
      *cap = n;
   }
   return (char *)*p + elem * (size_t)have;
}

/* DK_MEM_CPU: mapped for the CPU to write.  The rest is the GPU's own. */
#define DK_MEM_CPU  (DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
#define DK_MEM_GPU  DkMemBlockFlags_GpuCached

static int dk_mem_make(dk_mem_t *m, size_t size, uint32_t flags)
{
   DkMemBlockMaker mk;
   memset(m, 0, sizeof(*m));
   if (!size || size > 0x40000000u)
      return 0;
   size = DK_ALIGN(size, (size_t)DK_MEMBLOCK_ALIGNMENT);
   if (!(m->storage = memalign(DK_MEMBLOCK_ALIGNMENT, size)))
      return 0;
   dkMemBlockMakerDefaults(&mk, dk.dev, (uint32_t)size);
   mk.flags   = flags;
   mk.storage = m->storage;
   if (!(m->block = dkMemBlockCreate(&mk)))
   {
      free(m->storage);
      m->storage = NULL;
      return 0;
   }
   m->size = (uint32_t)size;
   m->gpu  = dkMemBlockGetGpuAddr(m->block);
   if (flags & DkMemBlockFlags_CpuUncached)
      m->map = dkMemBlockGetCpuAddr(m->block);
   return 1;
}

static void dk_mem_free(dk_mem_t *m)
{
   if (m->block)
      dkMemBlockDestroy(m->block);
   free(m->storage);
   memset(m, 0, sizeof(*m));
}

static void dk_bury(dk_mem_t *m, int lent)
{
   dk_grave_t *g;
   if (!m->block)
      return;
   /* with no room to remember it, it is lost and not freed under the GPU */
   if ((g = (dk_grave_t *)dk_grow((void **)&dk.graves, &dk.grave_cap, dk.num_graves, sizeof(dk_grave_t))))
   {
      g->m     = *m;
      g->frame = dk.frame;
      g->turn  = dk.turn;
      g->lent  = lent;
      dk.num_graves++;
   }
   memset(m, 0, sizeof(*m));
}

static int dk_slot_done(dk_slot_t *s)
{
   if (s->flying && dkFenceWait(&s->fence, 0) == DkResult_Success)
      s->flying = 0;
   return !s->flying;
}

/* is the GPU still on a frame submitted no later than this one? */
static int dk_flying_since(unsigned frame)
{
   unsigned i;
   for (i = 0; i < dk.nslots; i++)
      if (dk.slot[i].made && !dk_slot_done(&dk.slot[i]) && dk.slot[i].frame <= frame)
         return 1;
   return 0;
}

static void dk_graves_sweep(int all)
{
   unsigned i, n = 0;
   for (i = 0; i < dk.num_graves; i++)
   {
      dk_grave_t *g = &dk.graves[i];
      if (all || (!dk_flying_since(g->frame) && (!g->lent || dk.turn - g->turn >= dk.indices - 1)))
         dk_mem_free(&g->m);
      else
         dk.graves[n++] = *g;
   }
   dk.num_graves = n;
}

/* --- images ------------------------------------------------------------ */

static void dk_layout(DkImageLayout *l, DkImageFormat format, unsigned w, unsigned h, uint32_t flags)
{
   DkImageLayoutMaker mk;
   dkImageLayoutMakerDefaults(&mk, dk.dev);
   mk.flags  = flags;
   mk.format = format;
   mk.dimensions[0] = w;
   mk.dimensions[1] = h;
   dkImageLayoutInitialize(l, &mk);
}

/* an image with memory of its own */
static int dk_image_make(DkImage *image, dk_mem_t *m, DkImageFormat format,
      unsigned w, unsigned h, uint32_t flags)
{
   DkImageLayout l;
   dk_layout(&l, format, w, h, flags);
   if (!dk_mem_make(m, (size_t)dkImageLayoutGetSize(&l), DK_MEM_GPU | DkMemBlockFlags_Image))
      return 0;
   dkImageInitialize(image, &l, m->block, 0);
   return 1;
}

/* made here and copied: the set is memory the CPU only writes well */
static void dk_describe(unsigned desc, const DkImage *image, int pairs)
{
   DkImageDescriptor d;
   DkImageView v;
   dkImageViewDefaults(&v, image);
   if (pairs)
   {
      v.swizzle[0] = v.swizzle[1] = v.swizzle[2] = DkImageSwizzle_Red;
      v.swizzle[3] = DkImageSwizzle_Green;
   }
   dkImageDescriptorInitialize(&d, &v, false, false);
   memcpy((char *)dk.desc.map + desc * sizeof(DkImageDescriptor), &d, sizeof(d));
}

/* the samplers, by HW_TEX_REPEAT and HW_TEX_LINEAR; they lie after the images */
static void dk_samplers(void)
{
   unsigned i;
   for (i = 0; i < 4; i++)
   {
      DkSampler s;
      DkSamplerDescriptor d;
      dkSamplerDefaults(&s);
      s.minFilter = s.magFilter = (i & HW_TEX_LINEAR) ? DkFilter_Linear : DkFilter_Nearest;
      s.wrapMode[0] = s.wrapMode[1] = s.wrapMode[2] =
         (i & HW_TEX_REPEAT) ? DkWrapMode_Repeat : DkWrapMode_ClampToEdge;
      dkSamplerDescriptorInitialize(&d, &s);
      memcpy((char *)dk.desc.map + DK_DESC_COUNT * sizeof(DkImageDescriptor) + i * sizeof(d),
            &d, sizeof(d));
   }
}

/* --- shaders: all of them, at init ------------------------------------- */

#define DK_CODE_SIZE \
   DK_ALIGN(DK_ALIGN(sizeof(dksh_world_vert), DK_SHADER_CODE_ALIGNMENT) \
         + DK_ALIGN(sizeof(dksh_world_frag), DK_SHADER_CODE_ALIGNMENT) \
         + DK_ALIGN(sizeof(dksh_light_vert), DK_SHADER_CODE_ALIGNMENT) \
         + DK_ALIGN(sizeof(dksh_light_frag), DK_SHADER_CODE_ALIGNMENT) \
         + DK_SHADER_CODE_UNUSABLE_SIZE, DK_MEMBLOCK_ALIGNMENT)

static uint32_t dk_shader(DkShader *s, const unsigned char *dksh, size_t size, uint32_t at)
{
   DkShaderMaker mk;
   memcpy((char *)dk.code.map + at, dksh, size);
   dkShaderMakerDefaults(&mk, dk.code.block, at);
   dkShaderInitialize(s, &mk);
   return at + (uint32_t)DK_ALIGN(size, DK_SHADER_CODE_ALIGNMENT);
}

static int dk_shaders(void)
{
   uint32_t at = 0;
   if (!dk_mem_make(&dk.code, DK_CODE_SIZE, DK_MEM_CPU | DkMemBlockFlags_Code))
      return 0;
   at = dk_shader(&dk.world_vs, dksh_world_vert, sizeof(dksh_world_vert), at);
   at = dk_shader(&dk.world_fs, dksh_world_frag, sizeof(dksh_world_frag), at);
   at = dk_shader(&dk.light_vs, dksh_light_vert, sizeof(dksh_light_vert), at);
   dk_shader(&dk.light_fs, dksh_light_frag, sizeof(dksh_light_frag), at);
   return 1;
}

/* --- slots and targets ------------------------------------------------- */

static int dk_slot_streams(dk_slot_t *s)
{
   dk_bury(&s->vb, 0);
   dk_bury(&s->ib, 0);
   return dk_mem_make(&s->vb, (size_t)dk.cap_v * sizeof(hw_vertex_t), DK_MEM_CPU)
       && dk_mem_make(&s->ib, (size_t)dk.cap_i * 4, DK_MEM_CPU);
}

static int dk_slot_make(dk_slot_t *s)
{
   DkCmdBufMaker mk;
   if (!dk_mem_make(&s->cmd_mem, DK_CMD_WORDS * 4u, DK_MEM_CPU)
         || !dk_mem_make(&s->ubo, DK_UBO_SIZE, DK_MEM_CPU))
      return 0;
   dkCmdBufMakerDefaults(&mk, dk.dev);
   if (!(s->cmd = dkCmdBufCreate(&mk)))
      return 0;
   dkCmdBufAddMemory(s->cmd, s->cmd_mem.block, 0, s->cmd_mem.size);
   s->made = 1;
   return 1;
}

/* How far the frontend's sync index has gone round since it was last
 * looked at: no less than this.  It stands still while the frontend
 * skips frames; while it shows one again it does so too, or goes on
 * without us, as in RetroArch before the index went by images. */
static void dk_turn(void)
{
   unsigned now = dk.iface->get_sync_index(dk.iface->handle);
   if (now >= dk.indices)
      return;
   dk.turn += (now + dk.indices - dk.index) % dk.indices;
   dk.index = now;
}

/* A target no frame of the frontend's reads.  The frontend has waited
 * for the frame its index last stood for, so those that read an image
 * before another took its place are done once the index has gone on by
 * one less than there are.  One that was replaced in the very turn it
 * was given in was never shown at all, unless the index went exactly
 * round: then those before it are done with, so the oldest is taken.
 * With none there is no frame. */
static int dk_target_pick(void)
{
   unsigned i;
   int sure = -1, skipped = -1;
#define DK_OLDER(t, than) ((than) < 0 || (int)((t)->order - dk.target[than].order) < 0)
   for (i = 0; i < dk.ntargets; i++)
   {
      dk_target_t *t = &dk.target[i];
      if ((int)i == dk.shown)
         continue;
      if (!t->lent || dk.turn - t->taken >= dk.indices - 1)
      {
         t->lent = 0;
         if (DK_OLDER(t, sure))
            sure = (int)i;
      }
      else if (t->given == t->taken && DK_OLDER(t, skipped))
         skipped = (int)i;
   }
#undef DK_OLDER
   return sure >= 0 ? sure : skipped;
}

/* the frame's size changed: an event */
static int dk_target_size(dk_target_t *t, unsigned w, unsigned h)
{
   if (t->w != w || t->h != h)
   {
      dk_bury(&t->m, t->lent);
      t->w = t->h = 0;
      if (!dk_image_make(&t->image, &t->m, DkImageFormat_RGBA8_Unorm, w, h,
               DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine))
         return 0;
      t->w = w;
      t->h = h;
   }
   if (dk.depth_w != w || dk.depth_h != h)
   {
      dk_bury(&dk.depth_mem, 0);
      dk.depth_w = dk.depth_h = 0;
      if (!dk_image_make(&dk.depth, &dk.depth_mem, DkImageFormat_ZF32, w, h,
               DkImageFlags_UsageRender | DkImageFlags_HwCompression))
         return 0;
      dk.depth_w = w;
      dk.depth_h = h;
   }
   return 1;
}

/* --- textures ---------------------------------------------------------- */

static dk_stage_t *dk_stage_make(uint32_t size)
{
   dk_stage_t *st = (dk_stage_t *)dk_grow((void **)&dk.stages, &dk.stage_cap,
         dk.num_stages, sizeof(dk_stage_t));
   if (!st || !dk_mem_make(&st->m, size > DK_STAGE_SIZE ? size : DK_STAGE_SIZE, DK_MEM_CPU))
      return NULL;
   st->used  = 0;
   st->state = -1;
   dk.num_stages++;
   return st;
}

/* staging memory for pixels on their way to an image: it flies with the
 * frame that copies from it */
static void *dk_stage_alloc(uint32_t size, unsigned *stage, uint32_t *offset)
{
   dk_stage_t *st = dk.filling >= 0 ? &dk.stages[dk.filling] : NULL;
   unsigned i;

   if (!st || size > st->m.size - st->used)
   {
      if (st)
         st->state = -3;
      st = NULL;
      for (i = 0; i < dk.num_stages && !st; i++)
         if (dk.stages[i].state == -1 && dk.stages[i].m.size >= size)
            st = &dk.stages[i];
      dk.filling = -1;
      if (!st && !(st = dk_stage_make(size)))
         return NULL;
      st->used  = 0;
      st->state = -2;
      dk.filling = (int)(st - dk.stages);
   }
   *stage   = (unsigned)(st - dk.stages);
   *offset  = st->used;
   st->used = DK_ALIGN(st->used + size, 64u);
   if (st->used > st->m.size)
      st->used = st->m.size;
   return (char *)st->m.map + *offset;
}

/* What the slot's last frame copied from is free again.  A level's load
 * fills many; they go once it is over, but for one a frame. */
static void dk_stages_back(unsigned slot)
{
   unsigned i;
   for (i = 0; i < dk.num_stages; i++)
      if (dk.stages[i].state == (int)slot)
         dk.stages[i].state = -1;
   while (dk.num_stages > dk.nslots + 1 && dk.stages[dk.num_stages - 1].state == -1)
      dk_mem_free(&dk.stages[--dk.num_stages].m);
}

static void dk_queue_copy(unsigned tex, const unsigned char *rgba, unsigned y0, unsigned rows)
{
   const dk_tex_t *t = &dk.tex[tex - 1];
   dk_copy_t *c;
   unsigned stage;
   uint32_t off;
   void *dst;
   if (!rows || y0 >= t->h || rows > t->h - y0)
      return;
   if (!(c = (dk_copy_t *)dk_grow((void **)&dk.copies, &dk.copy_cap, dk.num_copies, sizeof(dk_copy_t)))
         || !(dst = dk_stage_alloc(t->w * rows * t->bytes, &stage, &off)))
      return;
   memcpy(dst, rgba, (size_t)t->w * rows * t->bytes);
   c->tex    = tex;
   c->stage  = stage;
   c->offset = off;
   c->y0     = y0;
   c->rows   = rows;
   dk.num_copies++;
}

static unsigned dk_tex_create(unsigned w, unsigned h, const unsigned char *rgba, unsigned flags)
{
   DkImageLayout l;
   dk_tex_t *t;
   dk_mem_t *b;
   uint32_t size, at;
   unsigned desc;

   if (!w || !h || w > 16384 || h > 16384 || dk.ntex == DK_TEX_MAX
         || !(t = (dk_tex_t *)dk_grow((void **)&dk.tex, &dk.tex_cap, dk.ntex, sizeof(dk_tex_t))))
      return 0;
   dk_layout(&l, flags & HW_TEX_PAIRS ? DkImageFormat_RG8_Unorm : DkImageFormat_RGBA8_Unorm, w, h, 0);
   size = (uint32_t)dkImageLayoutGetSize(&l);
   at   = DK_ALIGN(dk.block_used, dkImageLayoutGetAlignment(&l));
   /* a piece of a block shared by many textures */
   if (!dk.num_blocks || size > dk.blocks[dk.num_blocks - 1].size
         || at > dk.blocks[dk.num_blocks - 1].size - size)
   {
      if (!(b = (dk_mem_t *)dk_grow((void **)&dk.blocks, &dk.block_cap, dk.num_blocks, sizeof(dk_mem_t))))
         return 0;
      if (!dk_mem_make(b, size > DK_TEXBLOCK ? size : DK_TEXBLOCK, DK_MEM_GPU | DkMemBlockFlags_Image)
            && !dk_mem_make(b, size, DK_MEM_GPU | DkMemBlockFlags_Image))
         return 0;
      dk.num_blocks++;
      at = 0;
   }
   dkImageInitialize(&t->image, &l, dk.blocks[dk.num_blocks - 1].block, at);
   dk.block_used = at + size;
   t->w = w;
   t->h = h;
   t->bytes = flags & HW_TEX_PAIRS ? 2 : 4;
   desc = DK_DESC_STILLS + dk.desc_next;
   dk.desc_next = (dk.desc_next + 1) % (DK_DESC_COUNT - DK_DESC_STILLS);
   dk_describe(desc, &t->image, flags & HW_TEX_PAIRS);
   t->handle = dkMakeTextureHandle(desc, flags & (HW_TEX_REPEAT | HW_TEX_LINEAR));
   dk.ntex++;
   if (rgba)
      dk_queue_copy(dk.ntex, rgba, 0, h);
   return dk.ntex;
}

static void dk_tex_update(unsigned tex, const unsigned char *rgba, unsigned y0, unsigned rows)
{
   if (tex && tex <= dk.ntex)
      dk_queue_copy(tex, rgba, y0, rows);
}

static void dk_tex_reset(void)
{
   unsigned i;
   for (i = 0; i < dk.num_blocks; i++)
      dk_bury(&dk.blocks[i], 0);
   dk.num_blocks = 0;
   dk.block_used = 0;
   dk.ntex       = 0;
   /* copies no frame took: their memory never flew */
   dk.num_copies = 0;
   for (i = 0; i < dk.num_stages; i++)
      if (dk.stages[i].state < -1)
         dk.stages[i].state = -1;
   dk.filling = -1;
   dk_graves_sweep(0);
}

static int dk_set_capacity(unsigned nv, unsigned ni, unsigned ns)
{
   unsigned i;
   dk_bury(&dk.store, 0);
   dk.cap_v = dk.cap_i = dk.cap_s = 0;
   if (ns && !dk_mem_make(&dk.store, (size_t)ns * sizeof(hw_vertex_t), DK_MEM_GPU))
      return 0;
   dk.cap_v = nv;
   dk.cap_i = ni;
   dk.cap_s = ns;
   for (i = 0; i < dk.nslots; i++)
      if (!dk_slot_streams(&dk.slot[i]))
         return 0;
   return 1;
}

static void dk_stills_bury(void)
{
   int i;
   for (i = 0; i < HW_STILLS; i++)
      dk_bury(&dk.still_mem[i], 0);
   dk.still_w = dk.still_h = 0;
}

static int dk_set_stills(unsigned w, unsigned h)
{
   unsigned i, desc;
   dk_stills_bury();
   desc = HW_STILLS * (dk.still_gen++ % DK_STILL_GENS);
   for (i = 0; i < HW_STILLS; i++)
   {
      if (!dk_image_make(&dk.still[i], &dk.still_mem[i], DkImageFormat_RGBA8_Unorm, w, h, 0))
      {
         dk_stills_bury();
         return 0;
      }
      dk_describe(desc + i, &dk.still[i], 0);
      dk.still_handle[i] = dkMakeTextureHandle(desc + i, 0);
   }
   dk.still_w = w;
   dk.still_h = h;
   return 1;
}

/* --- init -------------------------------------------------------------- */

static int dk_fetch_iface(void)
{
   const struct retro_hw_render_interface_deko3d *iface = NULL;
   if (!hw_environ || !hw_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
      return 0;
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_DEKO3D
         || iface->interface_version < RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION)
      return 0;
   dk.iface = iface;
   return 1;
}

static void dk_deinit(void)
{
   unsigned i;
   /* The frontend is to let go of our image, and teardown is the one
    * place the GPU is waited for. */
   if (dk.iface)
   {
      dk.iface->set_image(dk.iface->handle, NULL, NULL);
      dk.iface->wait_sync_index(dk.iface->handle);
   }
   if (dk.queue)
      dkQueueDestroy(dk.queue);        /* waits for what it was given */
   for (i = 0; i < DK_SLOTS; i++)
   {
      dk_slot_t *s = &dk.slot[i];
      if (s->cmd)
         dkCmdBufDestroy(s->cmd);
      dk_mem_free(&s->cmd_mem);
      dk_mem_free(&s->vb);
      dk_mem_free(&s->ib);
      dk_mem_free(&s->ubo);
   }
   for (i = 0; i < dk.num_blocks; i++)
      dk_mem_free(&dk.blocks[i]);
   for (i = 0; i < dk.num_stages; i++)
      dk_mem_free(&dk.stages[i].m);
   for (i = 0; i < HW_STILLS; i++)
      dk_mem_free(&dk.still_mem[i]);
   dk_mem_free(&dk.store);
   dk_mem_free(&dk.depth_mem);
   dk_mem_free(&dk.code);
   dk_mem_free(&dk.desc);
   /* last, what the frontend's queue may have read */
   dk_graves_sweep(1);
   for (i = 0; i < DK_TARGETS; i++)
      dk_mem_free(&dk.target[i].m);
   free(dk.tex);
   free(dk.blocks);
   free(dk.stages);
   free(dk.copies);
   free(dk.graves);
   memset(&dk, 0, sizeof(dk));
}

static int dk_start(void)
{
   DkQueueMaker mk;
   uint32_t mask;
   unsigned i;

   dk.dev = dk.iface->device;
   mask   = dk.iface->get_sync_index_mask(dk.iface->handle);
   while (dk.indices < 32 && (mask & (1u << dk.indices)))
      dk.indices++;
   if (!dk.dev || !dk.indices)
      return 0;
   /* a slot more than the frontend has frames, and a target more again:
    * the one it holds, those it may still read, and two to draw to */
   dk.nslots   = dk.indices + 1 < DK_SLOTS ? dk.indices + 1 : DK_SLOTS;
   dk.ntargets = dk.indices + 2 < DK_TARGETS ? dk.indices + 2 : DK_TARGETS;
   dk.index    = dk.iface->get_sync_index(dk.iface->handle) % dk.indices;

   dkQueueMakerDefaults(&mk, dk.dev);
   mk.flags = DkQueueFlags_Graphics;
   if (!(dk.queue = dkQueueCreate(&mk)))
      return 0;
   if (!dk_shaders() || !dk_mem_make(&dk.desc, DK_DESC_COUNT * sizeof(DkImageDescriptor)
            + 4 * sizeof(DkSamplerDescriptor), DK_MEM_CPU))
      return 0;
   dk_samplers();
   for (i = 0; i < dk.nslots; i++)
      if (!dk_slot_make(&dk.slot[i]))
         return 0;
   for (i = 0; i <= dk.nslots; i++)
      if (!dk_stage_make(DK_STAGE_SIZE))
         return 0;
   return 1;
}

static int dk_init(void)
{
   memset(&dk, 0, sizeof(dk));
   dk.filling = dk.drawn = dk.shown = -1;
   if (!dk_linked() || !dk_fetch_iface())
      return 0;
   if (!dk_start())
   {
      dk_deinit();
      return 0;
   }
   hw_log("prboom: deko3d renderer, %u frame slots, %u images\n", dk.nslots, dk.ntargets);
   return 1;
}

/* --- the frame --------------------------------------------------------- */

static int dk_frame_begin(unsigned width, unsigned height,
      hw_vertex_t **vertices, unsigned **indices)
{
   dk_slot_t *s = NULL;
   unsigned i;
   int target;

   if (dk.failed || !dk.cap_v || !dk_fetch_iface())
      return 0;
   if (dkQueueIsInErrorState(dk.queue))
   {
      hw_log("prboom: the GPU gave up on the deko3d renderer's queue\n");
      dk.failed = 1;
      return 0;
   }
   dk_turn();
   for (i = 1; i <= dk.nslots && !s; i++)
      if (dk_slot_done(&dk.slot[(dk.cur + i) % dk.nslots]))
         s = &dk.slot[(dk.cur + i) % dk.nslots];
   if (!s || !s->vb.map || !s->ib.map || (target = dk_target_pick()) < 0)
      return 0;
   dk.cur = (unsigned)(s - dk.slot);
   dk.frame++;
   dk_graves_sweep(0);
   dk_stages_back(dk.cur);
   if (!dk_target_size(&dk.target[target], width, height))
      return 0;
   dk.drawn  = target;
   dk.width  = width;
   dk.height = height;
   *vertices = (hw_vertex_t *)s->vb.map;
   *indices  = (unsigned *)s->ib.map;
   return 1;
}

static float dk_alpha_ref(int state)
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

/* Everything before is done before anything after starts: between the
 * 3D engine and the one that copies, which do not wait for each other. */
static void dk_wait(DkCmdBuf cmd, uint32_t invalidate)
{
   dkCmdBufBarrier(cmd, DkBarrier_Full, invalidate);
}

/* pixels on their way to images */
static void dk_copies(DkCmdBuf cmd)
{
   unsigned i, n = 0;
   for (i = 0; i < dk.num_copies && dk.words >= DK_WORDS_COPY; i++)
   {
      const dk_copy_t *c = &dk.copies[i];
      const dk_tex_t *t  = &dk.tex[c->tex - 1];
      DkCopyBuf src;
      DkImageView v;
      DkImageRect r;
      memset(&src, 0, sizeof(src));
      src.addr = dk.stages[c->stage].m.gpu + c->offset;
      dkImageViewDefaults(&v, &t->image);
      r.x = r.z = 0;
      r.y       = c->y0;
      r.width   = t->w;
      r.height  = c->rows;
      r.depth   = 1;
      dkCmdBufCopyBufferToImage(cmd, &src, &v, &r, 0);
      dk.words -= DK_WORDS_COPY;
   }
   /* more than the command memory holds: the rest goes with the next frame */
   while (i < dk.num_copies)
      dk.copies[n++] = dk.copies[i++];
   dk.num_copies = n;
   dk.filling    = -1;
   for (i = 0; i < dk.num_stages; i++)
      if (dk.stages[i].state < -1)
         dk.stages[i].state = (int)dk.cur;
   for (i = 0; i < n; i++)
      dk.stages[dk.copies[i].stage].state = -3;
}

static void dk_still_copy(DkCmdBuf cmd, const DkImage *from, const DkImage *to)
{
   DkImageView sv, dv;
   DkImageRect r;
   dkImageViewDefaults(&sv, from);
   dkImageViewDefaults(&dv, to);
   r.x = r.y = r.z = 0;
   r.width  = dk.still_w;
   r.height = dk.still_h;
   r.depth  = 1;
   dkCmdBufCopyImage(cmd, &sv, &r, &dv, &r, 0);
}

static void dk_uniforms(const dk_slot_t *s, const hw_frame_t *f)
{
   unsigned i;
   int st, view, done = -1;
   /* a block per state and view */
   for (st = 0; st < HW_ST_COUNT; st++)
      for (view = 0; view < HW_VIEW_COUNT; view++)
      {
         float *blk;
         if (!(f->views & (1u << view)))
            continue;
         blk = (float *)((char *)s->ubo.map + (st * HW_VIEW_COUNT + view) * DK_UBO_STRIDE);
         memcpy(blk, f->mvp[view], sizeof(float) * 16);
         memcpy(blk + 16, f->lightplane[view], sizeof(float) * 4);
         blk[20] = dk_alpha_ref(st);
         HW_FRAME_LIGHT(f, st, view, blk + 21);
      }
   /* and one a light, for the view it is drawn in */
   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      float *blk;
      if (b->state != HW_ST_LIGHT || (int)b->light == done)
         continue;
      done = b->light;
      blk = (float *)((char *)s->ubo.map + DK_UBO_LIGHTS * DK_UBO_STRIDE + b->light * DK_UBO_LIGHT);
      memcpy(blk, f->mvp[b->view], sizeof(float) * 16);
      memcpy(blk + 16, f->lightplane[b->view], sizeof(float) * 4);
      blk[20] = 0.0f;
      HW_FRAME_LIGHT(f, b->state, b->view, blk + 21);
      memcpy(blk + 24, &f->lights[b->light], sizeof(hw_light_t));
   }
}

static void dk_viewport(DkCmdBuf cmd, float x, float y, float w, float h)
{
   DkViewport vp;
   vp.x = x;
   vp.y = y;
   vp.width  = w;
   vp.height = h;
   vp.near   = 0.0f;
   vp.far    = 1.0f;
   dkCmdBufSetViewports(cmd, 0, &vp, 1);
}

/* what every draw of the frame has in common */
static void dk_frame_state(DkCmdBuf cmd, const dk_slot_t *s)
{
   static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   DkImageView cv, zv;
   const DkImageView *color = &cv;
   DkScissor sc;
   DkRasterizerState rs;
   DkVtxAttribState at[4];
   DkVtxBufferState vs;

   dkImageViewDefaults(&cv, &dk.target[dk.drawn].image);
   dkImageViewDefaults(&zv, &dk.depth);
   dkCmdBufBindRenderTargets(cmd, &color, 1, &zv);
   sc.x = sc.y = 0;
   sc.width  = dk.width;
   sc.height = dk.height;
   dkCmdBufSetScissors(cmd, 0, &sc, 1);
   dkCmdBufClearColor(cmd, 0, DkColorMask_RGBA, black);
   dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0, 0);
   dkRasterizerStateDefaults(&rs);
   rs.cullMode = DkFace_None;
   dkCmdBufBindRasterizerState(cmd, &rs);
   memset(at, 0, sizeof(at));
   at[0].offset = offsetof(hw_vertex_t, x);
   at[0].size   = DkVtxAttribSize_3x32;
   at[0].type   = DkVtxAttribType_Float;
   at[1].offset = offsetof(hw_vertex_t, u);
   at[1].size   = DkVtxAttribSize_2x32;
   at[1].type   = DkVtxAttribType_Float;
   at[2].offset = offsetof(hw_vertex_t, r);
   at[3].offset = offsetof(hw_vertex_t, light);
   at[2].size   = at[3].size = DkVtxAttribSize_4x8;
   at[2].type   = at[3].type = DkVtxAttribType_Unorm;
   dkCmdBufBindVtxAttribState(cmd, at, 4);
   vs.stride  = sizeof(hw_vertex_t);
   vs.divisor = 0;
   dkCmdBufBindVtxBufferState(cmd, &vs, 1);
   dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, s->ib.gpu);
   dkCmdBufBindImageDescriptorSet(cmd, dk.desc.gpu, DK_DESC_COUNT);
   dkCmdBufBindSamplerDescriptorSet(cmd, dk.desc.gpu + DK_DESC_COUNT * sizeof(DkImageDescriptor), 4);
}

/* one of enum hw_state's; `shaders`: those bound are the other pair */
static void dk_state(DkCmdBuf cmd, int which, int shaders)
{
   int depth = which != HW_ST_SKYBG && which != HW_ST_2D;
   int write = which == HW_ST_SKYMASK || which == HW_ST_OPAQUE || which == HW_ST_MASKED;
   int added = which == HW_ST_ADD || which == HW_ST_LIGHT;
   int blend = which == HW_ST_TRANS || which == HW_ST_2D || added;
   DkColorState cs;
   DkColorWriteState cw;
   DkDepthStencilState ds;

   if (shaders)
   {
      const DkShader *sh[2];
      sh[0] = which == HW_ST_LIGHT ? &dk.light_vs : &dk.world_vs;
      sh[1] = which == HW_ST_LIGHT ? &dk.light_fs : &dk.world_fs;
      dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
   }
   dkColorStateDefaults(&cs);
   dkColorStateSetBlendEnable(&cs, 0, blend != 0);
   dkCmdBufBindColorState(cmd, &cs);
   dkColorWriteStateDefaults(&cw);
   if (which == HW_ST_SKYMASK)
      dkColorWriteStateSetMask(&cw, 0, 0);
   dkCmdBufBindColorWriteState(cmd, &cw);
   if (blend)
   {
      /* alpha is 1 all over and stays 1: deko3d gives it the colour's
       * second factor whatever is asked for */
      DkBlendFactor to = added ? DkBlendFactor_One : DkBlendFactor_InvSrcAlpha;
      DkBlendState bs;
      dkBlendStateDefaults(&bs);
      dkBlendStateSetFactors(&bs, DkBlendFactor_SrcAlpha, to, DkBlendFactor_One, to);
      dkCmdBufBindBlendStates(cmd, 0, &bs, 1);
   }
   dkDepthStencilStateDefaults(&ds);
   ds.depthTestEnable  = depth;
   ds.depthWriteEnable = write;
   ds.depthCompareOp   = DkCompareOp_Lequal;
   dkCmdBufBindDepthStencilState(cmd, &ds);
}

static void dk_vertices(DkCmdBuf cmd, const dk_mem_t *m, unsigned count)
{
   DkBufExtents e;
   e.addr = m->gpu;
   e.size = (uint32_t)(count * sizeof(hw_vertex_t));
   dkCmdBufBindVtxBuffers(cmd, 0, &e, 1);
}

static void dk_draws(DkCmdBuf cmd, const dk_slot_t *s, const hw_frame_t *f)
{
   int last_state = -1, last_view = -1, last_light = 0, last_store = 0;
   unsigned i, last_tex = 0;
   DkResHandle h[2];

   if (!dk.ntex)
      return;
   dk_vertices(cmd, &s->vb, dk.cap_v);
   h[0] = h[1] = dk.tex[f->map && f->map <= dk.ntex ? f->map - 1 : 0].handle;
   dkCmdBufBindTextures(cmd, DkStage_Fragment, 0, h, 2);

   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      if (dk.words < DK_WORDS_STATE + DK_WORDS_BATCH)
      {
         hw_stream_spills++;
         break;
      }
      if (b->state != last_state || b->view != last_view || b->light != last_light)
      {
         int lit = b->state == HW_ST_LIGHT;
         DkBufExtents u;
         u.addr = s->ubo.gpu + (lit ? DK_UBO_LIGHTS * DK_UBO_STRIDE + b->light * DK_UBO_LIGHT
               : (b->state * HW_VIEW_COUNT + b->view) * DK_UBO_STRIDE);
         u.size = lit ? DK_UBO_LIGHT : DK_UBO_STRIDE;
         dk.words -= DK_WORDS_STATE;
         if (b->view != last_view)
         {
            if (b->view != HW_VIEW_2D)
               dk_viewport(cmd, (float)f->vp_x, (float)f->vp_y, (float)f->vp_w, (float)f->vp_h);
            else
               dk_viewport(cmd, 0.0f, 0.0f, (float)f->width, (float)f->height);
         }
         if (b->state != last_state)
            dk_state(cmd, b->state, last_state < 0 || lit != (last_state == HW_ST_LIGHT));
         dkCmdBufBindUniformBuffers(cmd, DkStage_Vertex, 0, &u, 1);
         dkCmdBufBindUniformBuffers(cmd, DkStage_Fragment, 0, &u, 1);
         last_state = b->state;
         last_light = b->light;
         last_view  = b->view;
      }
      dk.words -= DK_WORDS_BATCH;
      if (b->tex != last_tex && b->tex && (b->tex <= dk.ntex
               || (b->tex >= HW_TEX_STILL && b->tex < HW_TEX_STILL + HW_STILLS && dk.still_w)))
      {
         h[0] = b->tex >= HW_TEX_STILL ? dk.still_handle[b->tex - HW_TEX_STILL]
            : dk.tex[b->tex - 1].handle;
         dkCmdBufBindTextures(cmd, DkStage_Fragment, 0, h, 1);
         last_tex = b->tex;
      }
      if (b->store != last_store)
      {
         if (b->store)
            dk_vertices(cmd, &dk.store, dk.cap_s);
         else
            dk_vertices(cmd, &s->vb, dk.cap_v);
         last_store = b->store;
      }
      if (last_tex)
         dkCmdBufDrawIndexed(cmd, DkPrimitive_Triangles, b->num_indices, 1, b->first_index, 0, 0);
   }
}

/* the picture is the frontend's to show, and the last one is not */
static void dk_hand_over(const dk_slot_t *s)
{
   dk_target_t *t = &dk.target[dk.drawn];
   struct retro_deko3d_image img;
   memset(&img, 0, sizeof(img));
   img.image        = &t->image;
   img.width        = img.image_width  = t->w;
   img.height       = img.image_height = t->h;
   dk.iface->set_image(dk.iface->handle, &img, &s->fence);
   if (dk.shown >= 0)
   {
      dk.target[dk.shown].taken = dk.turn;
      dk.target[dk.shown].order = ++dk.order;
   }
   t->lent  = 1;
   t->given = t->taken = dk.turn;
   dk.shown = dk.drawn;
}

static void dk_frame_end(const hw_frame_t *f)
{
   dk_slot_t *s = &dk.slot[dk.cur];
   DkCmdBuf cmd = s->cmd;
   int stills = dk.still_w != 0;
   int take   = f->take_shown && stills && dk.shown >= 0
      && dk.target[dk.shown].w == dk.still_w && dk.target[dk.shown].h == dk.still_h;
   int grab   = f->grab && stills && dk.still_w == f->width && dk.still_h == f->height;
   unsigned i, keeps = dk.cap_s ? f->num_keeps : 0;

   dkCmdBufClear(cmd);
   dk.words = DK_CMD_WORDS - DK_WORDS_FRAME;
   if (keeps > DK_CMD_WORDS / (4 * DK_WORDS_KEEP))
      keeps = DK_CMD_WORDS / (4 * DK_WORDS_KEEP);
   dk.words -= keeps * DK_WORDS_KEEP;

   if (dk.num_copies || take)
   {
      /* frames before this one are done with what is written to */
      dk_wait(cmd, 0);
      dk_copies(cmd);
      if (take)
         dk_still_copy(cmd, &dk.target[dk.shown].image, &dk.still[0]);
      dk_wait(cmd, DkInvalidateFlags_Image);
   }
   dk_uniforms(s, f);
   dk_frame_state(cmd, s);
   dk_draws(cmd, s, f);

   /* what the frame leaves behind: vertices in the store, which this
    * frame's draws and those before it have read by now, and a still */
   if (keeps || grab)
   {
      dk_wait(cmd, 0);
      for (i = 0; i < keeps; i++)
      {
         const hw_keep_t *k = &f->keeps[i];
         dkCmdBufCopyBuffer(cmd, s->vb.gpu + k->from * sizeof(hw_vertex_t),
               dk.store.gpu + k->to * sizeof(hw_vertex_t),
               (uint32_t)(k->count * sizeof(hw_vertex_t)));
      }
      if (grab)
         dk_still_copy(cmd, &dk.target[dk.drawn].image, &dk.still[f->grab - 1]);
      dk_wait(cmd, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
   }
   dkCmdBufSignalFence(cmd, &s->fence, true);
   dkQueueSubmitCommands(dk.queue, dkCmdBufFinishList(cmd));
   dkQueueFlush(dk.queue);
   s->flying = 1;
   s->frame  = dk.frame;
   if (!f->unseen)
      dk_hand_over(s);
}

/* The picture's first row is its top one, which clip space's up is towards:
 * the device's origin is the upper left (libretro_deko3d.h). */
const hw_backend_t hw_backend_deko3d =
{
   "deko3d",
   HW_CAP_DEPTH_ZERO_ONE | HW_CAP_NPOT_REPEAT | HW_CAP_STORE | HW_CAP_SHOWN
      | HW_CAP_PAIRS,
   dk_init,
   dk_deinit,
   dk_tex_create,
   dk_tex_update,
   dk_tex_reset,
   dk_set_capacity,
   dk_set_stills,
   dk_frame_begin,
   dk_frame_end,
   NULL
};

#endif /* HAVE_HW_DEKO3D */
