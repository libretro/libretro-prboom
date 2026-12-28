/* dksim.c: see dksim.h. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dksim.h"
#include "maxwell.h"

#define ALIGNED(v, a) (!((uint64_t)(v) & ((uint64_t)(a) - 1)))
#define MAGIC_SHADER 0x48534B44u
#define MAGIC_IMAGE  0x696d6167u

int dksim_draw;
unsigned dksim_errors, dksim_triangles, dksim_most_words, dksim_most_batches;

void dksim_error(const char *fmt, ...)
{
   va_list va;
   if (dksim_errors++ >= 12)
      return;
   va_start(va, fmt);
   fprintf(stderr, "deko3d: ");
   vfprintf(stderr, fmt, va);
   fprintf(stderr, "\n");
   va_end(va);
}

/* --- objects ----------------------------------------------------------- */

struct tag_DkDevice { uint32_t flags; int alive; };

/* what lies in a block: an image, or all of it as a buffer */
typedef struct surf
{
   struct surf *next;
   struct tag_DkMemBlock *mem;
   uint32_t off, size;
   unsigned w, h;
   DkImageFormat format;
   uint32_t flags;
   int written, drawn;          /* ever; and with what it should have in it */
   unsigned lent;               /* reads another queue has yet to make */
   uint64_t wr, rd;             /* when the 3D engine or a copy last did, on the queue's clock */
   int wr_copy;
} surf_t;

struct tag_DkMemBlock
{
   struct tag_DkMemBlock *next;
   DkDevice dev;
   uint32_t size, flags;
   unsigned char *cpu;
   void *own;
   DkGpuAddr gpu;
   unsigned used;               /* by work not done yet */
   surf_t whole;
   surf_t *images;
};

typedef struct { uint32_t magic, flags; DkImageFormat format; uint32_t w, h, align; uint64_t size; } layout_t;
typedef struct { layout_t l; surf_t *surf; } image_t;
typedef struct { uint32_t magic; DkStage stage; const mx_prog_t *prog; const unsigned char *cb1; uint32_t cb1_size; } shader_t;
typedef struct { uint32_t magic, serial; surf_t *surf; unsigned char swizzle[4]; } desc_t;
typedef struct { uint32_t magic, repeat, linear; } sampler_t;
typedef struct { uint32_t type, queue; uint64_t value; } fence_t;

static int fits[(sizeof(layout_t) <= sizeof(DkImageLayout) && sizeof(image_t) <= sizeof(DkImage)
      && sizeof(shader_t) <= sizeof(DkShader) && sizeof(desc_t) <= sizeof(DkImageDescriptor)
      && sizeof(sampler_t) <= sizeof(DkSamplerDescriptor) && sizeof(fence_t) <= sizeof(DkFence)) ? 1 : -1];

enum
{
   C_BARRIER, C_SIGNAL, C_SHADERS, C_UBO, C_TEXTURES, C_IMAGES, C_SAMPLERS, C_TARGETS, C_RASTER,
   C_COLOR, C_MASK, C_BLEND, C_DEPTH, C_ATTRIBS, C_VBSTATE, C_VB, C_IB, C_VIEWPORT, C_SCISSOR,
   C_CLEARC, C_CLEARZ, C_DRAW, C_COPYBUF, C_COPYIMG, C_BUFIMG, C_BLIT, C_WAIT
};

typedef struct cmd
{
   int kind;
   unsigned word, words;        /* the command memory it lies in */
   uint32_t mark;
   union
   {
      struct { DkBarrier mode; uint32_t inval; } barrier;
      DkFence *fence;
      struct { uint32_t mask, n; shader_t sh[2]; } shaders;
      struct { DkStage stage; unsigned id; DkBufExtents e; } ubo;
      struct { DkStage stage; unsigned id, n; DkResHandle h[8]; } tex;
      struct { DkGpuAddr addr; unsigned n; } set;
      struct { surf_t *color, *depth; } rt;
      DkRasterizerState raster;
      DkColorState color;
      DkColorWriteState mask;
      DkBlendState blend;
      DkDepthStencilState depth;
      struct { unsigned n; DkVtxAttribState a[16]; } attribs;
      DkVtxBufferState vbstate;
      DkBufExtents vb;
      DkGpuAddr ib;
      DkViewport vp;
      DkScissor sc;
      struct { float c[4]; uint32_t mask; float z; } clear;
      struct { unsigned count, first; } draw;
      struct { DkGpuAddr from, to; uint32_t size; } copy;
      struct { surf_t *from, *to; DkImageRect r, s; uint32_t flags; DkGpuAddr addr; uint32_t pitch; } img;
   } u;
} cmd_t;

typedef struct list { struct list *next; cmd_t *c; unsigned n; DkMemBlock mem; uint32_t off; } list_t;

struct tag_DkCmdBuf
{
   DkDevice dev;
   DkMemBlock mem;
   uint32_t off, words, at;
   cmd_t *c;
   unsigned n, cap;
   list_t *lists;
   uint32_t serial;
};

/* one submission, and what it is to find where it left it */
typedef struct seen { const unsigned char *p; size_t n; uint64_t hash; const char *what; } seen_t;
typedef struct work
{
   struct work *next;
   cmd_t *c;
   unsigned n;
   int flushed, draw;
   unsigned age;
   uint64_t value;              /* the queue's fence value once it is done */
   DkFence wait;
   int is_wait;
   DkMemBlock cmdmem;
   uint32_t cmdoff;
   seen_t *seen;
   unsigned nseen, seencap;
   DkMemBlock *blocks;
   unsigned nblocks, blockcap;
} work_t;

typedef struct state
{
   shader_t vs, fs;
   DkBufExtents ubo[2][8];
   DkResHandle tex[2][8];
   DkGpuAddr images, samplers;
   unsigned nimages, nsamplers;
   surf_t *color, *depth;
   DkRasterizerState raster;
   DkColorState cs;
   DkColorWriteState mask;
   DkBlendState blend;
   DkDepthStencilState ds;
   DkVtxAttribState attr[16];
   unsigned nattr;
   DkVtxBufferState vbs;
   DkBufExtents vb;
   DkGpuAddr ib;
   DkViewport vp;
   DkScissor sc;
   unsigned set;                /* a bit a kind of command, once it was given */
   uint64_t clock, waited, fresh;   /* the last wait for all, the last texture invalidation */
} state_t;

struct tag_DkQueue
{
   DkDevice dev;
   uint32_t flags;
   unsigned id;
   uint64_t value, done;
   work_t *first, **last;
   state_t st;                  /* as the GPU has it */
   state_t sub;                 /* as submitted, to know what a draw will read */
   int busy;
};

static struct tag_DkMemBlock *blocks;
static DkGpuAddr next_gpu = 0x400000000ull;
static struct tag_DkQueue *queues[8];
static int alive;
static unsigned desc_serial;

int dksim_alive(void) { return alive; }

static DkMemBlock find(DkGpuAddr addr, uint64_t size, uint32_t *off)
{
   DkMemBlock m;
   for (m = blocks; m; m = m->next)
      if (addr >= m->gpu && addr < m->gpu + m->size)
      {
         if (off)
            *off = (uint32_t)(addr - m->gpu);
         return addr + size <= m->gpu + m->size ? m : NULL;
      }
   return NULL;
}

static uint64_t hash(const unsigned char *p, size_t n)
{
   uint64_t h = 0xcbf29ce484222325ull ^ n, w;
   for (; n >= 8; p += 8, n -= 8)
   {
      memcpy(&w, p, 8);
      h = (h ^ w) * 0x9e3779b97f4a7c15ull;
      h ^= h >> 32;
   }
   for (; n; p++, n--)
      h = (h ^ *p) * 0x100000001b3ull;
   return h;
}

DkDevice dkDeviceCreate(DkDeviceMaker const *mk)
{
   DkDevice d = (DkDevice)calloc(1, sizeof(*d));
   (void)fits;
   d->flags = mk->flags;
   return d;
}

void dkDeviceDestroy(DkDevice d)
{
   if (blocks || alive)
      dksim_error("the device is destroyed with %d objects of it left", alive);
   free(d);
}

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const *mk)
{
   DkMemBlock m = (DkMemBlock)calloc(1, sizeof(*m));
   uint32_t gpu = (mk->flags >> DkMemBlockFlags_GpuAccessShift) & DkMemAccess_Mask;
   if (!mk->size || !ALIGNED(mk->size, DK_MEMBLOCK_ALIGNMENT) || !ALIGNED((uintptr_t)mk->storage, DK_MEMBLOCK_ALIGNMENT))
      dksim_error("dkMemBlockCreate: size %u or storage %p not a multiple of 4096", mk->size, mk->storage);
   if ((mk->flags & (DkMemBlockFlags_Code | DkMemBlockFlags_Image)) && gpu == DkMemAccess_None)
      dksim_error("dkMemBlockCreate: code or images the GPU has no access to");
   m->dev   = mk->device;
   m->size  = mk->size;
   m->flags = mk->flags;
   m->cpu   = (unsigned char *)mk->storage;
   if (!m->cpu)
      m->cpu = (unsigned char *)(m->own = calloc(1, mk->size));
   m->gpu   = next_gpu;
   next_gpu += ((DkGpuAddr)mk->size + 0x2ffffu) & ~(DkGpuAddr)0xffffu;
   m->next  = blocks;
   blocks   = m;
   m->whole.mem  = m;
   m->whole.size = m->size;
   alive++;
   return m;
}

void dkMemBlockDestroy(DkMemBlock m)
{
   DkMemBlock *p;
   surf_t *s;
   if (m->used)
      dksim_error("dkMemBlockDestroy: %u bytes the GPU has yet to read or write", m->size);
   for (p = &blocks; *p && *p != m; p = &(*p)->next)
      ;
   if (!*p)
   {
      dksim_error("dkMemBlockDestroy: no such block");
      return;
   }
   *p = m->next;
   while ((s = m->images))
   {
      m->images = s->next;
      free(s);
   }
   free(m->own);
   free(m);
   alive--;
}

void *dkMemBlockGetCpuAddr(DkMemBlock m)
{
   if (!((m->flags >> DkMemBlockFlags_CpuAccessShift) & DkMemAccess_Mask) && !(m->flags & DkMemBlockFlags_Code))
      return NULL;
   return m->cpu;
}

DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock m) { return m->gpu; }
uint32_t dkMemBlockGetSize(DkMemBlock m) { return m->size; }

/* --- images ------------------------------------------------------------ */

static unsigned pixel_size(DkImageFormat f)
{
   return f == DkImageFormat_RGBA8_Unorm || f == DkImageFormat_ZF32 ? 4 : f == DkImageFormat_RG8_Unorm ? 2 : 0;
}

/* dk_image.cpp's, for one level of a 2D image */
void dkImageLayoutInitialize(DkImageLayout *obj, DkImageLayoutMaker const *mk)
{
   layout_t l;
   unsigned bpp = pixel_size(mk->format), w = mk->dimensions[0], h = mk->dimensions[1];
   unsigned gobs = (h + h / 2 + 7) / 8, shift, x;
   memset(&l, 0, sizeof(l));
   if (!bpp || !w || !h || w > 16384 || h > 16384 || mk->type != DkImageType_2D || mk->mipLevels != 1)
   {
      dksim_error("dkImageLayoutInitialize: a %ux%u image of format %d, type %d", w, h, mk->format, mk->type);
      bpp = 4;
   }
   shift = gobs >= 16 ? 4 : gobs >= 8 ? 3 : gobs >= 4 ? 2 : gobs >= 2 ? 1 : 0;
   if (shift)
   {
      x = 8u << (shift - 1);
      if (x >= h)
         while (--shift)
            if ((x >>= 1) < h)
               break;
   }
   l.magic  = MAGIC_IMAGE;
   l.flags  = mk->flags;
   l.format = mk->format;
   l.w      = w;
   l.h      = h;
   if (mk->flags & DkImageFlags_PitchLinear)
   {
      l.align = (mk->flags & DkImageFlags_UsageRender) ? 128 : 32;
      l.size  = (uint64_t)((w * bpp + l.align - 1) & ~(l.align - 1)) * h;
   }
   else
   {
      unsigned rows = ((h + 7) / 8 + (1u << shift) - 1) >> shift;
      l.size  = (uint64_t)((w * bpp + 63) / 64) * rows << (9 + shift);
      l.align = 512;
      /* memory of a kind of its own is mapped by the big page */
      if (mk->format == DkImageFormat_ZF32 || (mk->flags & DkImageFlags_HwCompression))
      {
         l.align = 0x10000;
         l.size  = (l.size + 0xffff) & ~0xffffull;
      }
   }
   memset(obj, 0, sizeof(*obj));
   memcpy(obj, &l, sizeof(l));
}

uint64_t dkImageLayoutGetSize(DkImageLayout const *obj) { layout_t l; memcpy(&l, obj, sizeof(l)); return l.size; }
uint32_t dkImageLayoutGetAlignment(DkImageLayout const *obj) { layout_t l; memcpy(&l, obj, sizeof(l)); return l.align; }

void dkImageInitialize(DkImage *obj, DkImageLayout const *layout, DkMemBlock m, uint32_t off)
{
   image_t im;
   surf_t *s;
   memset(&im, 0, sizeof(im));
   memcpy(&im.l, layout, sizeof(im.l));
   if (im.l.magic != MAGIC_IMAGE)
      dksim_error("dkImageInitialize: a layout that was not made");
   if (!ALIGNED(off, im.l.align))
      dksim_error("dkImageInitialize: offset %u is not a multiple of %u", off, im.l.align);
   if (!(m->flags & DkMemBlockFlags_Image) && !(im.l.flags & DkImageFlags_PitchLinear))
      dksim_error("dkImageInitialize: the block was not made for images");
   if (off + im.l.size > m->size)
      dksim_error("dkImageInitialize: %u + %u bytes in a block of %u", off, (unsigned)im.l.size, m->size);
   for (s = m->images; s; s = s->next)
      if (off < s->off + s->size && s->off < off + im.l.size)
         dksim_error("dkImageInitialize: two images in one place");
   s = (surf_t *)calloc(1, sizeof(*s));
   s->mem    = m;
   s->off    = off;
   s->size   = (uint32_t)im.l.size;
   s->w      = im.l.w;
   s->h      = im.l.h;
   s->format = im.l.format;
   s->flags  = im.l.flags;
   s->next   = m->images;
   m->images = s;
   im.surf   = s;
   memset(obj, 0, sizeof(*obj));
   memcpy(obj, &im, sizeof(im));
}

static surf_t *surf_of(const DkImageView *v, const char *who)
{
   image_t im;
   if (!v || !v->pImage)
   {
      dksim_error("%s: no image", who);
      return NULL;
   }
   memcpy(&im, v->pImage, sizeof(im));
   if (im.l.magic != MAGIC_IMAGE || !im.surf)
   {
      dksim_error("%s: an image that was not made", who);
      return NULL;
   }
   if (v->format || v->type || v->mipLevelOffset || v->layerOffset)
      dksim_error("%s: a view that is not of the whole image", who);
   return im.surf;
}

static unsigned char *texels(const surf_t *s) { return s->mem->cpu + s->off; }

const unsigned char *dksim_pixels(const DkImage *image)
{
   image_t im;
   memcpy(&im, image, sizeof(im));
   return im.surf && im.surf->drawn ? texels(im.surf) : NULL;
}

void dkImageDescriptorInitialize(DkImageDescriptor *obj, DkImageView const *v, bool ls, bool ms)
{
   desc_t d;
   int i;
   (void)ls; (void)ms;
   memset(&d, 0, sizeof(d));
   d.magic  = MAGIC_IMAGE;
   d.serial = ++desc_serial;
   d.surf   = surf_of(v, "dkImageDescriptorInitialize");
   for (i = 0; i < 4; i++)
      d.swizzle[i] = (unsigned char)v->swizzle[i];
   memset(obj, 0, sizeof(*obj));
   memcpy(obj, &d, sizeof(d));
}

void dkSamplerDescriptorInitialize(DkSamplerDescriptor *obj, DkSampler const *s)
{
   sampler_t d;
   memset(&d, 0, sizeof(d));
   d.magic  = MAGIC_SHADER;
   d.repeat = s->wrapMode[0] == DkWrapMode_Repeat;
   d.linear = s->magFilter == DkFilter_Linear;
   if (s->wrapMode[0] != s->wrapMode[1] || s->minFilter != s->magFilter || s->mipFilter != DkMipFilter_None
         || (s->wrapMode[0] != DkWrapMode_Repeat && s->wrapMode[0] != DkWrapMode_ClampToEdge))
      dksim_error("dkSamplerDescriptorInitialize: a sampler dksim.c does not do");
   memset(obj, 0, sizeof(*obj));
   memcpy(obj, &d, sizeof(d));
}

/* --- shaders ----------------------------------------------------------- */

/* programs live as long as the process: the same ones come back */
static const mx_prog_t *program(const unsigned char *sph, size_t size, int fragment)
{
   static struct { uint64_t h; const mx_prog_t *p; } known[16];
   static unsigned n;
   uint64_t h = hash(sph, size);
   const char *why;
   unsigned i;
   for (i = 0; i < n; i++)
      if (known[i].h == h)
         return known[i].p;
   if (n == 16)
      return NULL;
   known[n].h = h;
   known[n].p = mx_load(sph, size, fragment, &why);
   if (!known[n].p)
      dksim_error("dkShaderInitialize: %s", why);
   return known[n++].p;
}

void dkShaderInitialize(DkShader *obj, DkShaderMaker const *mk)
{
   DkMemBlock m = mk->codeMem;
   const unsigned char *at = m->cpu + mk->codeOffset;
   uint32_t hd[6], ph[6], code;
   shader_t s;
   memset(&s, 0, sizeof(s));
   memset(obj, 0, sizeof(*obj));
   if (!(m->flags & DkMemBlockFlags_Code))
      dksim_error("dkShaderInitialize: the block was not made for code");
   if (!ALIGNED(mk->codeOffset, DK_SHADER_CODE_ALIGNMENT) || mk->codeOffset + 512 > m->size)
   {
      dksim_error("dkShaderInitialize: offset %u", mk->codeOffset);
      return;
   }
   memcpy(hd, at, sizeof(hd));         /* magic, header, control, code, programs' offset and count */
   if (hd[0] != MAGIC_SHADER || !ALIGNED(hd[2], 256) || !ALIGNED(hd[3], 256) || mk->programId >= hd[5])
   {
      dksim_error("dkShaderInitialize: not a DKSH");
      return;
   }
   code = mk->codeOffset + hd[2];
   if (code + hd[3] > m->size - DK_SHADER_CODE_UNUSABLE_SIZE)
      dksim_error("dkShaderInitialize: code in the last %u bytes of its block", DK_SHADER_CODE_UNUSABLE_SIZE);
   memcpy(ph, at + hd[4] + 64 * mk->programId, sizeof(ph));   /* type, entry, registers, constants' offset and size */
   if (ph[0] > 1)
      dksim_error("dkShaderInitialize: neither a vertex nor a fragment shader");
   s.magic    = MAGIC_SHADER;
   s.stage    = ph[0] ? DkStage_Fragment : DkStage_Vertex;
   s.cb1      = m->cpu + code + ph[3];
   s.cb1_size = ph[4];
   s.prog     = program(m->cpu + code + ph[1], hd[3] - ph[1], ph[0] != 0);
   memcpy(obj, &s, sizeof(s));
}

/* --- command buffers --------------------------------------------------- */

DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const *mk)
{
   DkCmdBuf b = (DkCmdBuf)calloc(1, sizeof(*b));
   b->dev = mk->device;
   alive++;
   return b;
}

static void lists_free(DkCmdBuf b)
{
   list_t *l;
   while ((l = b->lists))
   {
      b->lists = l->next;
      free(l->c);
      free(l);
   }
}

void dkCmdBufDestroy(DkCmdBuf b)
{
   lists_free(b);
   free(b->c);
   free(b);
   alive--;
}

void dkCmdBufAddMemory(DkCmdBuf b, DkMemBlock m, uint32_t off, uint32_t size)
{
   if (!ALIGNED(off, DK_CMDMEM_ALIGNMENT) || !ALIGNED(size, DK_CMDMEM_ALIGNMENT) || !size || off + size > m->size)
      dksim_error("dkCmdBufAddMemory: %u bytes at %u", size, off);
   if (((m->flags >> DkMemBlockFlags_CpuAccessShift) & DkMemAccess_Mask) != DkMemAccess_Uncached)
      dksim_error("dkCmdBufAddMemory: command memory is to be uncached");
   b->mem   = m;
   b->off   = off;
   b->words = size / 4;
   b->at    = 0;
}

void dkCmdBufClear(DkCmdBuf b)
{
   lists_free(b);
   b->n  = 0;
   b->at = 0;
}

/* room for a command of so many words, as the library's own
 * CmdBufWriter::reserve has it; what it writes there is a mark, looked
 * for when the GPU gets to it */
static cmd_t *put(DkCmdBuf b, int kind, unsigned words)
{
   static cmd_t none;
   cmd_t *c;
   unsigned i;
   if (!b->mem || b->at + words >= b->words)
   {
      dksim_error("command memory ran out: the library stops the process here");
      return &none;
   }
   if (b->n == b->cap)
      b->c = (cmd_t *)realloc(b->c, sizeof(cmd_t) * (b->cap = b->cap * 2 + 256));
   c = &b->c[b->n++];
   memset(c, 0, sizeof(*c));
   c->kind  = kind;
   c->word  = b->at;
   c->words = words;
   c->mark  = ++b->serial * 0x9e3779b1u;
   for (i = 0; i < words; i++)
      ((uint32_t *)(void *)(b->mem->cpu + b->off))[b->at + i] = c->mark + i;
   b->at += words;
   if (b->at > dksim_most_words)
      dksim_most_words = b->at;
   return c;
}

DkCmdList dkCmdBufFinishList(DkCmdBuf b)
{
   list_t *l;
   if (!b->n)
      return 0;
   l = (list_t *)calloc(1, sizeof(*l));
   l->c = b->c;
   l->n = b->n;
   l->mem = b->mem;
   l->off = b->off;
   l->next  = b->lists;
   b->lists = l;
   b->c   = NULL;
   b->n   = b->cap = 0;
   return (DkCmdList)l;
}

void dkCmdBufSignalFence(DkCmdBuf b, DkFence *f, bool flush)
{
   if (!flush)
      dksim_error("dkCmdBufSignalFence: another queue reads what this one does not flush");
   put(b, C_SIGNAL, 0)->u.fence = f;
}

void dkCmdBufBarrier(DkCmdBuf b, DkBarrier mode, uint32_t inval)
{
   cmd_t *c = put(b, C_BARRIER, 12);
   c->u.barrier.mode  = mode;
   c->u.barrier.inval = inval;
}

void dkCmdBufBindShaders(DkCmdBuf b, uint32_t mask, DkShader const *const sh[], uint32_t n)
{
   cmd_t *c = put(b, C_SHADERS, 8 + 21 + 4);
   uint32_t i;
   if (mask != DkStageFlag_GraphicsMask || n != 2)
      dksim_error("dkCmdBufBindShaders: a vertex and a fragment shader are to be bound");
   for (i = 0; i < n && i < 2; i++)
   {
      memcpy(&c->u.shaders.sh[i], sh[i], sizeof(shader_t));
      if (c->u.shaders.sh[i].magic != MAGIC_SHADER || !c->u.shaders.sh[i].prog)
         dksim_error("dkCmdBufBindShaders: a shader that was not made");
   }
}

void dkCmdBufBindUniformBuffers(DkCmdBuf b, DkStage stage, uint32_t id, DkBufExtents const e[], uint32_t n)
{
   uint32_t i;
   for (i = 0; i < n; i++)
   {
      cmd_t *c = put(b, C_UBO, 5);
      if (!ALIGNED(e[i].addr, DK_UNIFORM_BUF_ALIGNMENT) || e[i].size > DK_UNIFORM_BUF_MAX_SIZE || id + i >= 8
            || !find(e[i].addr, (e[i].size + 255u) & ~255u, NULL))
         dksim_error("dkCmdBufBindUniformBuffers: %u bytes at %llx, binding %u", e[i].size,
               (unsigned long long)e[i].addr, id + i);
      c->u.ubo.stage = stage;
      c->u.ubo.id    = (id + i) & 7;
      c->u.ubo.e     = e[i];
   }
}

void dkCmdBufBindTextures(DkCmdBuf b, DkStage stage, uint32_t id, DkResHandle const h[], uint32_t n)
{
   cmd_t *c = put(b, C_TEXTURES, 3 + n);
   if (id + n > 8)
   {
      dksim_error("dkCmdBufBindTextures: bindings %u to %u", id, id + n);
      return;
   }
   c->u.tex.stage = stage;
   c->u.tex.id    = id;
   c->u.tex.n     = n;
   memcpy(c->u.tex.h, h, n * sizeof(*h));
}

static void put_set(DkCmdBuf b, int kind, DkGpuAddr a, uint32_t n)
{
   cmd_t *c = put(b, kind, 8);
   if (!n || !ALIGNED(a, 32) || !find(a, (uint64_t)n * 32, NULL))
      dksim_error("a descriptor set of %u at %llx", n, (unsigned long long)a);
   c->u.set.addr = a;
   c->u.set.n    = n;
}
void dkCmdBufBindImageDescriptorSet(DkCmdBuf b, DkGpuAddr a, uint32_t n) { put_set(b, C_IMAGES, a, n); }
void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf b, DkGpuAddr a, uint32_t n) { put_set(b, C_SAMPLERS, a, n); }

void dkCmdBufBindRenderTargets(DkCmdBuf b, DkImageView const *const ct[], uint32_t n, DkImageView const *dt)
{
   cmd_t *c = put(b, C_TARGETS, 2 + n * 9 + (8 - n) + (dt ? 26 : 1) + 4);
   if (n != 1)
      dksim_error("dkCmdBufBindRenderTargets: %u colour targets", n);
   c->u.rt.color = surf_of(ct[0], "dkCmdBufBindRenderTargets");
   c->u.rt.depth = dt ? surf_of(dt, "dkCmdBufBindRenderTargets") : NULL;
   if ((c->u.rt.color && (!(c->u.rt.color->flags & DkImageFlags_UsageRender) || c->u.rt.color->format == DkImageFormat_ZF32))
         || (c->u.rt.depth && (!(c->u.rt.depth->flags & DkImageFlags_UsageRender) || c->u.rt.depth->format != DkImageFormat_ZF32)))
      dksim_error("dkCmdBufBindRenderTargets: an image not made to be drawn to so");
}

#define STATE(fn, KIND, type, field, words) \
   void fn(DkCmdBuf b, type const *s) { put(b, KIND, words)->u.field = *s; }
STATE(dkCmdBufBindRasterizerState, C_RASTER, DkRasterizerState, raster, 15)
STATE(dkCmdBufBindColorState, C_COLOR, DkColorState, color, 5)
STATE(dkCmdBufBindColorWriteState, C_MASK, DkColorWriteState, mask, 2)
STATE(dkCmdBufBindDepthStencilState, C_DEPTH, DkDepthStencilState, depth, 3)

void dkCmdBufBindBlendStates(DkCmdBuf b, uint32_t id, DkBlendState const s[], uint32_t n)
{
   if (id || n != 1)
      dksim_error("dkCmdBufBindBlendStates: for target %u", id);
   put(b, C_BLEND, 7)->u.blend = s[0];
}

void dkCmdBufBindVtxAttribState(DkCmdBuf b, DkVtxAttribState const a[], uint32_t n)
{
   cmd_t *c = put(b, C_ATTRIBS, 33);
   if (n > 16)
      dksim_error("dkCmdBufBindVtxAttribState: %u attributes", n);
   c->u.attribs.n = n > 16 ? 16 : n;
   memcpy(c->u.attribs.a, a, c->u.attribs.n * sizeof(*a));
}

void dkCmdBufBindVtxBufferState(DkCmdBuf b, DkVtxBufferState const s[], uint32_t n)
{
   if (n != 1)
      dksim_error("dkCmdBufBindVtxBufferState: %u buffers", n);
   put(b, C_VBSTATE, 4 * n + 16 - n)->u.vbstate = s[0];
}

void dkCmdBufBindVtxBuffers(DkCmdBuf b, uint32_t id, DkBufExtents const e[], uint32_t n)
{
   if (id || n != 1 || !find(e[0].addr, e[0].size, NULL))
      dksim_error("dkCmdBufBindVtxBuffers: %u bytes at %llx", e[0].size, (unsigned long long)e[0].addr);
   put(b, C_VB, 5)->u.vb = e[0];
}

void dkCmdBufBindIdxBuffer(DkCmdBuf b, DkIdxFormat f, DkGpuAddr a)
{
   if (f != DkIdxFormat_Uint32 || !ALIGNED(a, 4) || !find(a, 4, NULL))
      dksim_error("dkCmdBufBindIdxBuffer: format %d at %llx", f, (unsigned long long)a);
   put(b, C_IB, 4)->u.ib = a;
}

void dkCmdBufSetViewports(DkCmdBuf b, uint32_t id, DkViewport const v[], uint32_t n)
{
   if (id || n != 1 || v[0].x < 0 || v[0].y < 0 || v[0].width <= 0 || v[0].height <= 0)
      dksim_error("dkCmdBufSetViewports: %g,%g %gx%g", v[0].x, v[0].y, v[0].width, v[0].height);
   put(b, C_VIEWPORT, 12)->u.vp = v[0];
}

void dkCmdBufSetScissors(DkCmdBuf b, uint32_t id, DkScissor const s[], uint32_t n)
{
   if (id || n != 1)
      dksim_error("dkCmdBufSetScissors: scissor %u", id);
   put(b, C_SCISSOR, 3)->u.sc = s[0];
}

void dkCmdBufClearColor(DkCmdBuf b, uint32_t id, uint32_t mask, const void *data)
{
   cmd_t *c = put(b, C_CLEARC, 12);
   if (id || mask != DkColorMask_RGBA)
      dksim_error("dkCmdBufClearColor: target %u, channels %x", id, mask);
   memcpy(c->u.clear.c, data, sizeof(c->u.clear.c));
}

void dkCmdBufClearDepthStencil(DkCmdBuf b, bool depth, float z, uint8_t mask, uint8_t stencil)
{
   (void)stencil;
   if (!depth || mask)
      dksim_error("dkCmdBufClearDepthStencil: there is no stencil");
   put(b, C_CLEARZ, 13)->u.clear.z = z;
}

void dkCmdBufDrawIndexed(DkCmdBuf b, DkPrimitive prim, uint32_t count, uint32_t inst, uint32_t first, int32_t off, uint32_t finst)
{
   cmd_t *c = put(b, C_DRAW, 8);
   if (prim != DkPrimitive_Triangles || inst != 1 || off || finst || count % 3)
      dksim_error("dkCmdBufDrawIndexed: %u indices of primitive %d", count, prim);
   c->u.draw.count = count;
   c->u.draw.first = first;
}

void dkCmdBufCopyBuffer(DkCmdBuf b, DkGpuAddr from, DkGpuAddr to, uint32_t size)
{
   cmd_t *c = put(b, C_COPYBUF, 2 + 9);
   if (!find(from, size, NULL) || !find(to, size, NULL))
      dksim_error("dkCmdBufCopyBuffer: %u bytes that are not in a block", size);
   c->u.copy.from = from;
   c->u.copy.to   = to;
   c->u.copy.size = size;
}

static int rect_ok(const surf_t *s, const DkImageRect *r)
{
   return s && r->width && r->height && r->depth == 1 && !r->z && r->x + r->width <= s->w && r->y + r->height <= s->h;
}

void dkCmdBufCopyImage(DkCmdBuf b, DkImageView const *sv, DkImageRect const *sr, DkImageView const *dv, DkImageRect const *dr, uint32_t flags)
{
   cmd_t *c = put(b, C_COPYIMG, 28);
   c->u.img.from = surf_of(sv, "dkCmdBufCopyImage");
   c->u.img.to   = surf_of(dv, "dkCmdBufCopyImage");
   c->u.img.s    = *sr;
   c->u.img.r    = *dr;
   if (!rect_ok(c->u.img.from, sr) || !rect_ok(c->u.img.to, dr) || sr->width != dr->width || sr->height != dr->height || flags)
   {
      dksim_error("dkCmdBufCopyImage: rectangles");
      c->u.img.from = NULL;
   }
}

void dkCmdBufCopyBufferToImage(DkCmdBuf b, DkCopyBuf const *src, DkImageView const *dv, DkImageRect const *dr, uint32_t flags)
{
   cmd_t *c = put(b, C_BUFIMG, 28);
   c->u.img.to    = surf_of(dv, "dkCmdBufCopyBufferToImage");
   c->u.img.r     = *dr;
   c->u.img.addr  = src->addr;
   c->u.img.pitch = src->rowLength ? src->rowLength : dr->width * (c->u.img.to ? pixel_size(c->u.img.to->format) : 4);
   if (!rect_ok(c->u.img.to, dr) || flags || !find(src->addr, (uint64_t)c->u.img.pitch * dr->height, NULL))
   {
      dksim_error("dkCmdBufCopyBufferToImage: rows %u to %u, %u wide", dr->y, dr->y + dr->height, dr->width);
      c->u.img.to = NULL;
   }
}

/* the frontend's */
void dkCmdBufBlitImage(DkCmdBuf b, DkImageView const *sv, DkImageRect const *sr, DkImageView const *dv, DkImageRect const *dr, uint32_t flags, uint32_t factor)
{
   cmd_t *c = put(b, C_BLIT, 38);
   (void)factor;
   c->u.img.from  = surf_of(sv, "dkCmdBufBlitImage");
   c->u.img.to    = surf_of(dv, "dkCmdBufBlitImage");
   c->u.img.s     = *sr;
   c->u.img.r     = *dr;
   c->u.img.flags = flags;
   if (!rect_ok(c->u.img.from, sr) || !rect_ok(c->u.img.to, dr))
   {
      dksim_error("dkCmdBufBlitImage: rectangles");
      c->u.img.from = NULL;
   }
   else if (!(c->u.img.from->flags & c->u.img.to->flags & DkImageFlags_Usage2DEngine))
      dksim_error("dkCmdBufBlitImage: an image without DkImageFlags_Usage2DEngine");
}

/* --- queues ------------------------------------------------------------ */

DkQueue dkQueueCreate(DkQueueMaker const *mk)
{
   DkQueue q = (DkQueue)calloc(1, sizeof(*q));
   if (!(mk->flags & DkQueueFlags_Graphics) || mk->commandMemorySize < DK_QUEUE_MIN_CMDMEM_SIZE
         || !ALIGNED(mk->commandMemorySize, DK_MEMBLOCK_ALIGNMENT) || mk->flushThreshold < DK_MEMBLOCK_ALIGNMENT
         || mk->flushThreshold > mk->commandMemorySize || !ALIGNED(mk->perWarpScratchMemorySize, DK_PER_WARP_SCRATCH_MEM_ALIGNMENT))
      dksim_error("dkQueueCreate: its sizes");
   for (q->id = 0; q->id < 7 && queues[q->id]; q->id++)
      ;
   queues[q->id] = q;
   q->dev   = mk->device;
   q->flags = mk->flags;
   q->last  = &q->first;
   alive++;
   return q;
}

static work_t *work_new(DkQueue q)
{
   work_t *w = (work_t *)calloc(1, sizeof(*w));
   *q->last = w;
   q->last  = &w->next;
   return w;
}

/* what the GPU is to find as it is now */
static void look(work_t *w, const unsigned char *p, size_t n, const char *what)
{
   seen_t *s;
   if (w->nseen == w->seencap)
      w->seen = (seen_t *)realloc(w->seen, sizeof(seen_t) * (w->seencap = w->seencap * 2 + 64));
   s = &w->seen[w->nseen++];
   s->p    = p;
   s->n    = n;
   s->hash = hash(p, n);
   s->what = what;
}

static void hold(work_t *w, DkMemBlock m)
{
   unsigned i;
   for (i = w->nblocks; i > 0; i--)
      if (w->blocks[i - 1] == m)
         return;
   if (w->nblocks == w->blockcap)
      w->blocks = (DkMemBlock *)realloc(w->blocks, sizeof(DkMemBlock) * (w->blockcap = w->blockcap * 2 + 16));
   w->blocks[w->nblocks++] = m;
   m->used++;
}

static void set_state(state_t *st, const cmd_t *c)
{
   unsigned i;
   st->set |= 1u << c->kind;
   switch (c->kind)
   {
      case C_SHADERS:
         for (i = 0; i < 2; i++)
            if (c->u.shaders.sh[i].stage == DkStage_Vertex) st->vs = c->u.shaders.sh[i];
            else st->fs = c->u.shaders.sh[i];
         break;
      case C_UBO:      st->ubo[c->u.ubo.stage == DkStage_Fragment][c->u.ubo.id] = c->u.ubo.e; break;
      case C_TEXTURES:
         memcpy(&st->tex[c->u.tex.stage == DkStage_Fragment][c->u.tex.id], c->u.tex.h, c->u.tex.n * sizeof(DkResHandle));
         break;
      case C_IMAGES:   st->images = c->u.set.addr; st->nimages = c->u.set.n; break;
      case C_SAMPLERS: st->samplers = c->u.set.addr; st->nsamplers = c->u.set.n; break;
      case C_TARGETS:  st->color = c->u.rt.color; st->depth = c->u.rt.depth; break;
      case C_RASTER:   st->raster = c->u.raster; break;
      case C_COLOR:    st->cs = c->u.color; break;
      case C_MASK:     st->mask = c->u.mask; break;
      case C_BLEND:    st->blend = c->u.blend; break;
      case C_DEPTH:    st->ds = c->u.depth; break;
      case C_ATTRIBS:  st->nattr = c->u.attribs.n; memcpy(st->attr, c->u.attribs.a, sizeof(st->attr)); break;
      case C_VBSTATE:  st->vbs = c->u.vbstate; break;
      case C_VB:       st->vb = c->u.vb; break;
      case C_IB:       st->ib = c->u.ib; break;
      case C_VIEWPORT: st->vp = c->u.vp; break;
      case C_SCISSOR:  st->sc = c->u.sc; break;
      default: break;
   }
}

/* a bound texture's descriptor and sampler, where they lie */
static const unsigned char *desc_at(const state_t *st, DkResHandle h, const unsigned char **samp)
{
   unsigned img = h & 0xfffff, s = h >> 20;
   DkMemBlock m, n;
   uint32_t off, soff;
   if (img >= st->nimages || s >= st->nsamplers || !(m = find(st->images, 0, &off)) || !(n = find(st->samplers, 0, &soff)))
      return NULL;
   *samp = n->cpu + soff + s * 32;
   return m->cpu + off + img * 32;
}

static void writes(const surf_t *s)
{
   if (s && s->lent)
      dksim_error("an image is drawn over while another queue has yet to read it");
}

/* The GPU will read this later: what it reads is looked at now. */
static void submit_look(DkQueue q, work_t *w)
{
   state_t *st = &q->sub;
   unsigned i, k, batches = 0;
   DkMemBlock m;
   uint32_t off;
   unsigned vb_top = 0, ib_lo = ~0u, ib_hi = 0;
   DkGpuAddr vb_addr = 0, ib_addr = 0;
   for (i = 0; i < w->n; i++)
   {
      const cmd_t *c = &w->c[i];
      set_state(st, c);
      switch (c->kind)
      {
         case C_UBO:
            if ((m = find(c->u.ubo.e.addr, c->u.ubo.e.size, &off)))
            {
               hold(w, m);
               look(w, m->cpu + off, c->u.ubo.e.size, "uniforms");
            }
            break;
         case C_IB: ib_addr = c->u.ib; break;
         case C_TARGETS:
            writes(c->u.rt.color);
            if (c->u.rt.color) hold(w, c->u.rt.color->mem);
            if (c->u.rt.depth) hold(w, c->u.rt.depth->mem);
            break;
         case C_COPYIMG:
         case C_BLIT:
            if (!c->u.img.from || !c->u.img.to)
               break;
            writes(c->u.img.to);
            hold(w, c->u.img.from->mem);
            hold(w, c->u.img.to->mem);
            if (c->kind == C_BLIT)
               c->u.img.from->lent++;
            break;
         case C_BUFIMG:
            if (!c->u.img.to || !(m = find(c->u.img.addr, 1, &off)))
               break;
            hold(w, c->u.img.to->mem);
            hold(w, m);
            look(w, m->cpu + off, (size_t)c->u.img.pitch * c->u.img.r.height, "pixels on their way to an image");
            break;
         case C_COPYBUF:
            if ((m = find(c->u.copy.from, 1, &off)))
            {
               hold(w, m);
               look(w, m->cpu + off, c->u.copy.size, "vertices to keep");
            }
            if ((m = find(c->u.copy.to, 1, &off)))
               hold(w, m);
            break;
         case C_DRAW:
         {
            const unsigned char *ib;
            batches++;
            if (!c->u.draw.count)
               break;
            if (!(m = find(st->ib + (DkGpuAddr)c->u.draw.first * 4, (uint64_t)c->u.draw.count * 4, &off)))
            {
               dksim_error("dkCmdBufDrawIndexed: indices %u to %u are not in the buffer", c->u.draw.first,
                     c->u.draw.first + c->u.draw.count);
               break;
            }
            hold(w, m);
            if (c->u.draw.first < ib_lo) ib_lo = c->u.draw.first;
            if (c->u.draw.first + c->u.draw.count > ib_hi) ib_hi = c->u.draw.first + c->u.draw.count;
            ib = m->cpu + off;
            if ((m = find(st->vb.addr, st->vb.size, &off)))
            {
               unsigned top = 0;
               hold(w, m);
               for (k = 0; k < c->u.draw.count; k++)
               {
                  uint32_t v;
                  memcpy(&v, ib + k * 4, 4);
                  if (v > top) top = v;
               }
               if (!st->vbs.stride || (uint64_t)(top + 1) * st->vbs.stride > st->vb.size)
                  dksim_error("dkCmdBufDrawIndexed: vertex %u of a buffer of %u bytes", top, st->vb.size);
               else if (((m->flags >> DkMemBlockFlags_CpuAccessShift) & DkMemAccess_Mask))
               {
                  vb_addr = st->vb.addr;
                  if (top + 1 > vb_top) vb_top = top + 1;
               }
            }
            for (k = 0; k < 2; k++)
            {
               const unsigned char *samp, *d = desc_at(st, st->tex[1][k], &samp);
               desc_t ds;
               if (!d)
               {
                  dksim_error("a draw with no texture bound at %u", k);
                  break;
               }
               memcpy(&ds, d, sizeof(ds));
               if (ds.magic != MAGIC_IMAGE)
               {
                  dksim_error("a draw with a texture whose descriptor was not written");
                  break;
               }
               /* the same one again and again is looked at once */
               if (w->nseen < 2 || (w->seen[w->nseen - 1].p != d && w->seen[w->nseen - 2].p != d))
                  look(w, d, 32, "a texture's descriptor");
               hold(w, ds.surf->mem);
            }
            break;
         }
         default: break;
      }
   }
   if (ib_hi && (m = find(ib_addr, 4, &off)))
      look(w, m->cpu + off + (size_t)ib_lo * 4, (size_t)(ib_hi - ib_lo) * 4, "indices");
   if (vb_top && (m = find(vb_addr, 1, &off)))
      look(w, m->cpu + off, (size_t)vb_top * st->vbs.stride, "vertices");
   if (batches > dksim_most_batches)
      dksim_most_batches = batches;
}

void dkQueueSubmitCommands(DkQueue q, DkCmdList list)
{
   list_t *l = (list_t *)list;
   work_t *w;
   unsigned i;
   if (!l)
      return;
   w = work_new(q);
   w->n    = l->n;
   w->c    = (cmd_t *)malloc(sizeof(cmd_t) * l->n);
   w->draw = dksim_draw;
   w->cmdmem = l->mem;
   w->cmdoff = l->off;
   hold(w, l->mem);
   memcpy(w->c, l->c, sizeof(cmd_t) * l->n);
   for (i = 0; i < l->n; i++)
      if (l->c[i].kind == C_SIGNAL)
      {
         fence_t f;
         memset(&f, 0, sizeof(f));
         f.type  = 1;
         f.queue = q->id;
         f.value = ++q->value;
         memset(l->c[i].u.fence, 0, sizeof(DkFence));
         memcpy(l->c[i].u.fence, &f, sizeof(f));
         if (i + 1 < l->n)
            dksim_error("dkCmdBufSignalFence: the frame goes on after its fence");
      }
   w->value = q->value;
   submit_look(q, w);
}

static void check_marks(const work_t *w)
{
   unsigned i, k;
   const uint32_t *p;
   if (!w->cmdmem)
      return;
   p = (const uint32_t *)(const void *)(w->cmdmem->cpu + w->cmdoff);
   for (i = 0; i < w->n; i++)
      for (k = 0; k < w->c[i].words; k++)
         if (p[w->c[i].word + k] != w->c[i].mark + k)
         {
            dksim_error("command memory was written while the GPU had it");
            return;
         }
}

void dkQueueWaitFence(DkQueue q, DkFence *f)
{
   work_t *w = work_new(q);
   w->is_wait = 1;
   w->wait    = *f;
   w->value   = q->value;
}

void dkQueueFlush(DkQueue q)
{
   work_t *w;
   for (w = q->first; w; w = w->next)
      w->flushed = 1;
}

bool dkQueueIsInErrorState(DkQueue q) { (void)q; return false; }

/* --- drawing ----------------------------------------------------------- */

typedef struct vert { float p[4]; float a[64]; } vert_t;      /* a: the words from a[0x80] on */

static const surf_t *bound[2];
static sampler_t bound_samp[2];
static unsigned char bound_swz[2][4];

/* a texel as the view has it: what the format has none of is 0, or 1 for alpha */
static float channel(const surf_t *s, const unsigned char *p, const unsigned char *swz, int c)
{
   unsigned n = pixel_size(s->format), from = swz[c];
   if (from < DkImageSwizzle_Red)
      return from == DkImageSwizzle_One ? 255.0f : 0.0f;
   from -= DkImageSwizzle_Red;
   return from < n ? (float)p[from] : from == 3 ? 255.0f : 0.0f;
}

static void sample(void *user, unsigned t, unsigned mask, const float *u, const float *v, mx_reg_t o[4])
{
   int l, c;
   const surf_t *s;
   const unsigned char *px, *swz;
   unsigned n;
   (void)user;
   memset(o, 0, 4 * sizeof(*o));
   if (t > 1 || !bound[t])
   {
      dksim_error("the shader reads texture %u, which is not there", t);
      return;
   }
   s   = bound[t];
   px  = texels(s);
   n   = pixel_size(s->format);
   swz = bound_swz[t];
   for (l = 0; l < MX_LANES; l++)
   {
      float x, y;
      if (!(mask & (1u << l)))
         continue;
      x = u[l] - (bound_samp[t].repeat ? floorf(u[l]) : 0.0f);
      y = v[l] - (bound_samp[t].repeat ? floorf(v[l]) : 0.0f);
      x *= (float)s->w;
      y *= (float)s->h;
      if (!bound_samp[t].linear)
      {
         int ix = x > 0.0f ? (int)x : 0, iy = y > 0.0f ? (int)y : 0;
         const unsigned char *p;
         if (ix > (int)s->w - 1) ix = (int)s->w - 1;
         if (iy > (int)s->h - 1) iy = (int)s->h - 1;
         p = px + ((size_t)iy * s->w + ix) * n;
         for (c = 0; c < 4; c++)
            o[c].f[l] = channel(s, p, swz, c) / 255.0f;
      }
      else
      {
         float fx = floorf(x - 0.5f), fy = floorf(y - 0.5f), tx = x - 0.5f - fx, ty = y - 0.5f - fy;
         int i, ix[2], iy[2];
         for (i = 0; i < 2; i++)
         {
            ix[i] = (int)fx + i;
            iy[i] = (int)fy + i;
            if (bound_samp[t].repeat)
            {
               ix[i] = (ix[i] + (int)s->w) % (int)s->w;
               iy[i] = (iy[i] + (int)s->h) % (int)s->h;
            }
            if (ix[i] < 0) ix[i] = 0;
            if (iy[i] < 0) iy[i] = 0;
            if (ix[i] > (int)s->w - 1) ix[i] = (int)s->w - 1;
            if (iy[i] > (int)s->h - 1) iy[i] = (int)s->h - 1;
         }
         for (c = 0; c < 4; c++)
         {
            float a = channel(s, px + ((size_t)iy[0] * s->w + ix[0]) * n, swz, c);
            float b = channel(s, px + ((size_t)iy[0] * s->w + ix[1]) * n, swz, c);
            float d = channel(s, px + ((size_t)iy[1] * s->w + ix[0]) * n, swz, c);
            float e = channel(s, px + ((size_t)iy[1] * s->w + ix[1]) * n, swz, c);
            o[c].f[l] = ((a + (b - a) * tx) * (1.0f - ty) + (d + (e - d) * tx) * ty) / 255.0f;
         }
      }
   }
}

static int env_for(mx_env_t *e, const state_t *st, int fragment)
{
   const shader_t *s = fragment ? &st->fs : &st->vs;
   int i;
   memset(e, 0, sizeof(*e));
   e->sample = sample;
   e->cb[1]      = s->cb1;
   e->cb_size[1] = s->cb1_size;
   for (i = 0; i < 8; i++)
   {
      const DkBufExtents *b = &st->ubo[fragment][i];
      uint32_t off;
      DkMemBlock m;
      if (!b->size || !(m = find(b->addr, b->size, &off)))
         continue;
      e->cb[2 + i]      = m->cpu + off;
      e->cb_size[2 + i] = b->size;
   }
   return s->prog != NULL;
}

static float factor(DkBlendFactor f, float src, float sa, float dst)
{
   switch (f)
   {
      case DkBlendFactor_Zero:        return 0.0f;
      case DkBlendFactor_One:         return 1.0f;
      case DkBlendFactor_SrcAlpha:    return sa;
      case DkBlendFactor_InvSrcAlpha: return 1.0f - sa;
      default: break;
   }
   (void)src; (void)dst;
   dksim_error("a blend factor dksim.c does not do");
   return 0.0f;
}

static void store_pixel(const state_t *st, unsigned char *px, const float c[4])
{
   int i;
   float o[4];
   for (i = 0; i < 4; i++)
      o[i] = c[i] > 1.0f ? 1.0f : c[i] > 0.0f ? c[i] : 0.0f;
   if (st->cs.blendEnableMask & 1)
   {
      const DkBlendState *b = &st->blend;
      float sa = o[3];
      if (b->colorBlendOp != DkBlendOp_Add || b->alphaBlendOp != DkBlendOp_Add)
         dksim_error("a blend operation dksim.c does not do");
      for (i = 0; i < 4; i++)
      {
         float d = (float)px[i] / 255.0f;
         /* the library gives alpha the colour's second factor
          * (dkCmdBufBindBlendStates) */
         o[i] = o[i] * factor(i < 3 ? b->srcColorBlendFactor : b->srcAlphaBlendFactor, o[i], sa, d)
              + d * factor(b->dstColorBlendFactor, o[i], sa, d);
         if (o[i] > 1.0f) o[i] = 1.0f;
      }
   }
   for (i = 0; i < 4; i++)
      if (st->mask.masks & (1u << i))
         px[i] = (unsigned char)(o[i] * 255.0f + 0.5f);
}

static int depth_pass(DkCompareOp op, float z, float d)
{
   switch (op)
   {
      case DkCompareOp_Less:   return z < d;
      case DkCompareOp_Lequal: return z <= d;
      case DkCompareOp_Always: return 1;
      default: break;
   }
   dksim_error("a depth test dksim.c does not do");
   return 0;
}

/* where a corner is on the screen: device bits say which way is up, as in
 * dk_device.h (viewportFlipY) */
typedef struct pt { long long x, y; float z, rw; const vert_t *v; } pt_t;

static void project(const DkQueue q, const vert_t *v, pt_t *o)
{
   const DkViewport *vp = &q->st.vp;
   uint32_t f = q->dev->flags;
   int flip = !(f & DkDeviceFlags_YAxisPointsDown) == !(f & DkDeviceFlags_OriginLowerLeft);
   double rw = 1.0 / v->p[3], y = v->p[1] * rw;
   o->x  = (long long)floor((vp->x + vp->width * 0.5 * (v->p[0] * rw + 1.0)) * 256.0 + 0.5);
   o->y  = (long long)floor((vp->y + vp->height * 0.5 * ((flip ? -y : y) + 1.0)) * 256.0 + 0.5);
   o->z  = (float)(vp->near + (vp->far - vp->near) * (v->p[2] * rw));
   o->rw = (float)rw;
   o->v  = v;
}

static void triangle(const DkQueue q, const mx_env_t *base, const unsigned short *used, unsigned nused,
      const pt_t *p0, const pt_t *p1, const pt_t *p2)
{
   const state_t *st = &q->st;
   const pt_t *p[3];
   long long area, x0, x1, y0, y1, lo, hi;
   static mx_reg_t in[MX_ATTRS];
   mx_env_t env = *base;
   unsigned char *color = texels(st->color);
   float *depth = (float *)(void *)texels(st->depth);
   int k;
   long long x, y;
   double over;
   p[0] = p0; p[1] = p1; p[2] = p2;
   area = (p[1]->x - p[0]->x) * (p[2]->y - p[0]->y) - (p[1]->y - p[0]->y) * (p[2]->x - p[0]->x);
   if (!area)
      return;
   if (area < 0)
   {
      p[1] = p2; p[2] = p1;
      area = -area;
   }
   over = 1.0 / (double)area;
#define MIN3(a, b, c) ((a) < (b) ? ((a) < (c) ? (a) : (c)) : ((b) < (c) ? (b) : (c)))
#define MAX3(a, b, c) ((a) > (b) ? ((a) > (c) ? (a) : (c)) : ((b) > (c) ? (b) : (c)))
   x0 = MIN3(p[0]->x, p[1]->x, p[2]->x) >> 8;
   y0 = MIN3(p[0]->y, p[1]->y, p[2]->y) >> 8;
   x1 = (MAX3(p[0]->x, p[1]->x, p[2]->x) >> 8) + 1;
   y1 = (MAX3(p[0]->y, p[1]->y, p[2]->y) >> 8) + 1;
   /* the viewport, the scissor and the image */
   lo = (long long)floorf(st->vp.x); hi = (long long)ceilf(st->vp.x + st->vp.width);
   if (x0 < lo) x0 = lo;
   if (x1 > hi) x1 = hi;
   lo = (long long)floorf(st->vp.y); hi = (long long)ceilf(st->vp.y + st->vp.height);
   if (y0 < lo) y0 = lo;
   if (y1 > hi) y1 = hi;
   if (x0 < (long long)st->sc.x) x0 = st->sc.x;
   if (y0 < (long long)st->sc.y) y0 = st->sc.y;
   if (x1 > (long long)(st->sc.x + st->sc.width)) x1 = st->sc.x + st->sc.width;
   if (y1 > (long long)(st->sc.y + st->sc.height)) y1 = st->sc.y + st->sc.height;
   if (x1 > (long long)st->color->w) x1 = st->color->w;
   if (y1 > (long long)st->color->h) y1 = st->color->h;
   if (x0 >= x1 || y0 >= y1)
      return;
   dksim_triangles++;
   env.in = in;
   for (y = y0; y < y1; y++)
      for (x = x0; x < x1; x += MX_LANES)
      {
         unsigned mask = 0, l, i, m;
         float b[3][MX_LANES], z[MX_LANES];
         mx_reg_t out[4];
         const char *why = NULL;
         float *zr = depth + (size_t)y * st->depth->w + x;
         unsigned char *cr = color + ((size_t)y * st->color->w + x) * 4;
         mask = x + MX_LANES <= x1 ? (1u << MX_LANES) - 1 : (1u << (x1 - x)) - 1;
         for (k = 0; k < 3; k++)
         {
            const pt_t *s = p[(k + 1) % 3], *t = p[(k + 2) % 3];
            long long dx = t->x - s->x, dy = t->y - s->y;
            long long e = dx * (y * 256 + 128 - s->y) - dy * (x * 256 + 128 - s->x);
            /* an edge between two triangles is one's alone */
            long long least = dy < 0 || (dy == 0 && dx > 0) ? 0 : 1;
            for (l = 0; l < MX_LANES; l++, e -= dy * 256)
            {
               if (e < least)
                  mask &= ~(1u << l);
               b[k][l] = (float)((double)e * over);
            }
         }
         if (!mask)
            continue;
         for (l = 0; l < MX_LANES; l++)
            z[l] = b[0][l] * p[0]->z + b[1][l] * p[1]->z + b[2][l] * p[2]->z;
         for (l = 0; st->ds.depthTestEnable && l < MX_LANES; l++)
            if ((mask & (1u << l)) && !depth_pass(st->ds.depthCompareOp, z[l], zr[l]))
               mask &= ~(1u << l);
         if (!mask)
            continue;
         for (i = 0; i < nused; i++)
         {
            unsigned a = used[i];
            float v0, v1, v2;
            if (a == 0x7c / 4)
            {
               v0 = p[0]->rw; v1 = p[1]->rw; v2 = p[2]->rw;
            }
            else
            {
               v0 = p[0]->v->a[a - 32] * p[0]->rw;
               v1 = p[1]->v->a[a - 32] * p[1]->rw;
               v2 = p[2]->v->a[a - 32] * p[2]->rw;
            }
            for (l = 0; l < MX_LANES; l++)
               in[a].f[l] = b[0][l] * v0 + b[1][l] * v1 + b[2][l] * v2;
         }
         m = mx_run(st->fs.prog, &env, mask, out, &why);
         if (why)
            dksim_error("the fragment shader: %s", why);
         for (l = 0; l < MX_LANES; l++)
            if (m & (1u << l))
            {
               float c[4];
               for (k = 0; k < 4; k++)
                  c[k] = out[k].f[l];
               if (st->ds.depthTestEnable && st->ds.depthWriteEnable)
                  zr[l] = z[l];
               store_pixel(st, cr + l * 4, c);
            }
      }
}

/* a triangle cut at the planes of the view that a division by w needs */
static void clipped(const DkQueue q, const mx_env_t *env, const unsigned short *used, unsigned nused, const vert_t *v[3])
{
   vert_t buf[2][10];
   int n = 3, side, i, k, at = 0;
   pt_t p[10];
   for (i = 0; i < 3; i++)
      buf[0][i] = *v[i];
   for (side = 0; side < 6 && n; side++)
   {
      float d[10];
      int out = 0, m = 0;
      vert_t *in = buf[at], *to = buf[at ^ 1];
      for (i = 0; i < n; i++)
      {
         const float *c = in[i].p;
         d[i] = side == 0 ? c[2] : side == 1 ? c[3] - c[2] : side == 2 ? c[3] * 64.0f - c[0]
            : side == 3 ? c[3] * 64.0f + c[0] : side == 4 ? c[3] * 64.0f - c[1] : c[3] * 64.0f + c[1];
         out += d[i] < 0.0f;
      }
      if (!out)
         continue;
      for (i = 0; i < n; i++)
      {
         int j = (i + 1) % n;
         if (d[i] >= 0.0f)
            to[m++] = in[i];
         if ((d[i] < 0.0f) != (d[j] < 0.0f))
         {
            float t = d[i] / (d[i] - d[j]);
            for (k = 0; k < 4; k++)
               to[m].p[k] = in[i].p[k] + (in[j].p[k] - in[i].p[k]) * t;
            for (k = 0; k < 64; k++)
               to[m].a[k] = in[i].a[k] + (in[j].a[k] - in[i].a[k]) * t;
            m++;
         }
      }
      n  = m;
      at ^= 1;
   }
   for (i = 0; i < n; i++)
   {
      if (!(buf[at][i].p[3] > 0.0f))
         return;
      project(q, &buf[at][i], &p[i]);
   }
   for (i = 1; i + 1 < n; i++)
      triangle(q, env, used, nused, &p[0], &p[i], &p[i + 1]);
}

static void attribute(const state_t *st, const unsigned char *vtx, unsigned a, mx_reg_t *in, unsigned l)
{
   const DkVtxAttribState *s = &st->attr[a];
   unsigned c;
   float f[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   if (s->bufferId || s->isFixed || s->isBgra)
      dksim_error("vertex attribute %u", a);
   if (s->type == DkVtxAttribType_Float && (s->size == DkVtxAttribSize_3x32 || s->size == DkVtxAttribSize_2x32))
      memcpy(f, vtx + s->offset, s->size == DkVtxAttribSize_3x32 ? 12 : 8);
   else if (s->type == DkVtxAttribType_Unorm && s->size == DkVtxAttribSize_4x8)
      for (c = 0; c < 4; c++)
         f[c] = (float)vtx[s->offset + c] / 255.0f;
   else
      dksim_error("vertex attribute %u is of a kind dksim.c does not do", a);
   for (c = 0; c < 4; c++)
      in[32 + a * 4 + c].f[l] = f[c];
}

static void draw(DkQueue q, const cmd_t *c, int real)
{
   state_t *st = &q->st;
   const unsigned need = 1u << C_SHADERS | 1u << C_TEXTURES | 1u << C_IMAGES | 1u << C_SAMPLERS
      | 1u << C_TARGETS | 1u << C_RASTER | 1u << C_COLOR | 1u << C_MASK | 1u << C_DEPTH | 1u << C_ATTRIBS
      | 1u << C_VBSTATE | 1u << C_VB | 1u << C_IB | 1u << C_VIEWPORT | 1u << C_SCISSOR | 1u << C_UBO;
   static mx_reg_t in[MX_ATTRS], out[MX_ATTRS];
   mx_env_t ve, fe;
   unsigned short used[MX_ATTRS];
   unsigned nused, i, k, l;
   const unsigned char *vb, *ib;
   vert_t v[MX_LANES];
   DkMemBlock vm, im;
   uint32_t voff, ioff;

   if ((st->set & need) != need || !st->color || !st->depth || !st->vs.prog || !st->fs.prog)
   {
      dksim_error("a draw with state that was never given (%x)", need & ~st->set);
      return;
   }
   if (st->raster.cullMode != DkFace_None || !st->raster.rasterizerEnable)
      dksim_error("faces are culled: the scene has them either way round");
   if (st->sc.x + st->sc.width > st->color->w || st->sc.y + st->sc.height > st->color->h
         || st->color->w != st->depth->w || st->color->h != st->depth->h)
      dksim_error("a draw past the edge of its target");
   if (!(vm = find(st->vb.addr, st->vb.size, &voff)) || !(im = find(st->ib, 4, &ioff)))
      return;
   /* what is drawn from the store is what copies left there, and those are done */
   if (vm->whole.wr > q->st.waited)
      dksim_error("vertices are read before the copies that write them are done");
   vm->whole.rd = st->clock;
   for (i = 0; i < 2; i++)
   {
      const unsigned char *samp, *d = desc_at(st, st->tex[1][i], &samp);
      desc_t ds;
      surf_t *s;
      bound[i] = NULL;
      if (!d)
         continue;
      memcpy(&ds, d, sizeof(ds));
      memcpy(&bound_samp[i], samp, sizeof(sampler_t));
      memcpy(bound_swz[i], ds.swizzle, sizeof(bound_swz[i]));
      if (ds.magic != MAGIC_IMAGE || bound_samp[i].magic != MAGIC_SHADER)
         continue;
      s = ds.surf;
      if (s == st->color)
         dksim_error("a frame samples itself");
      if (!s->written)
         dksim_error("a %ux%u texture is drawn before its pixels are in it", s->w, s->h);
      if (real && !s->drawn)
         dksim_error("a frame is made from one that dksim_draw left out");
      if (s->wr > st->waited || s->wr > st->fresh)
         dksim_error("a texture is read with no barrier after what wrote it");
      s->rd    = st->clock;
      bound[i] = s;
   }
   if (!real)
      return;
   vb = vm->cpu + voff;
   ib = im->cpu + ioff + (size_t)c->u.draw.first * 4;
   if (!env_for(&ve, st, 0) || !env_for(&fe, st, 1))
      return;
   ve.in  = in;
   ve.out = out;
   nused  = mx_inputs(st->fs.prog, used);
   for (i = 0; i < nused; i++)
      if (used[i] != 0x7c / 4 && (used[i] < 32 || used[i] >= 96))
      {
         dksim_error("the fragment shader reads a[0x%x]", used[i] * 4);
         return;
      }
   for (i = 0; i < c->u.draw.count; i += MX_LANES - MX_LANES % 3)
   {
      const char *why = NULL;
      unsigned n = c->u.draw.count - i;
      if (n > MX_LANES - MX_LANES % 3)
         n = MX_LANES - MX_LANES % 3;
      for (l = 0; l < n; l++)
      {
         uint32_t at;
         memcpy(&at, ib + (size_t)(i + l) * 4, 4);
         if ((uint64_t)(at + 1) * st->vbs.stride > st->vb.size)
            at = 0;
         for (k = 0; k < st->nattr; k++)
            attribute(st, vb + (size_t)at * st->vbs.stride, k, in, l);
      }
      mx_run(st->vs.prog, &ve, (1u << n) - 1, NULL, &why);
      if (why)
      {
         dksim_error("the vertex shader: %s", why);
         return;
      }
      for (l = 0; l < n; l++)
      {
         for (k = 0; k < 4; k++)
            v[l].p[k] = out[0x70 / 4 + k].f[l];
         for (k = 0; k < 64; k++)
            v[l].a[k] = out[32 + k].f[l];
      }
      for (l = 0; l + 2 < n; l += 3)
      {
         const vert_t *t[3];
         t[0] = &v[l]; t[1] = &v[l + 1]; t[2] = &v[l + 2];
         clipped(q, &fe, used, nused, t);
      }
   }
}

/* --- the GPU ----------------------------------------------------------- */

/* Copies wait for each other, and for nothing else by themselves. */
static void copy_order(const DkQueue q, const surf_t *from, const surf_t *to)
{
   if (from && from->wr > q->st.waited && !from->wr_copy)
      dksim_error("a copy reads what may not be drawn yet: no barrier");
   if (to && (to->rd > q->st.waited || (to->wr > q->st.waited && !to->wr_copy)))
      dksim_error("a copy writes over what may still be read: no barrier");
}

static void run_cmd(DkQueue q, const cmd_t *c, int real)
{
   state_t *st = &q->st;
   unsigned x, y;
   uint32_t a, b;
   DkMemBlock m, n;
   st->clock++;
   set_state(st, c);
   switch (c->kind)
   {
      case C_BARRIER:
         if (c->u.barrier.mode >= DkBarrier_Primitives)
            st->waited = st->clock;
         if (c->u.barrier.inval & DkInvalidateFlags_Image)
            st->fresh = st->clock;
         break;
      case C_CLEARC:
         if (st->color)
         {
            unsigned char px[4], *p = texels(st->color);
            for (x = 0; x < 4; x++)
               px[x] = (unsigned char)(c->u.clear.c[x] * 255.0f + 0.5f);
            for (x = 0; real && x < st->color->w * st->color->h; x++)
               memcpy(p + x * 4, px, 4);
            st->color->written = 1;
            st->color->drawn   = real;
            st->color->wr      = st->clock;
            st->color->wr_copy = 0;
         }
         break;
      case C_CLEARZ:
         if (st->depth && real)
         {
            float *p = (float *)(void *)texels(st->depth);
            for (x = 0; x < st->depth->w * st->depth->h; x++)
               p[x] = c->u.clear.z;
         }
         break;
      case C_DRAW:
         if (c->u.draw.count)
            draw(q, c, real);
         if (st->color)
            st->color->wr = st->clock;
         break;
      case C_COPYBUF:
         if ((m = find(c->u.copy.from, c->u.copy.size, &a)) && (n = find(c->u.copy.to, c->u.copy.size, &b)))
         {
            if (n->whole.rd > st->waited)
               dksim_error("a copy writes over vertices that may still be read: no barrier");
            memcpy(n->cpu + b, m->cpu + a, c->u.copy.size);
            n->whole.wr = st->clock;
         }
         break;
      case C_BUFIMG:
         if (c->u.img.to && (m = find(c->u.img.addr, 1, &a)))
         {
            surf_t *t = c->u.img.to;
            const DkImageRect *r = &c->u.img.r;
            copy_order(q, NULL, t);
            for (y = 0; y < r->height; y++)
               memcpy(texels(t) + ((size_t)(r->y + y) * t->w + r->x) * pixel_size(t->format),
                     m->cpu + a + (size_t)y * c->u.img.pitch, (size_t)r->width * pixel_size(t->format));
            t->wr      = st->clock;
            t->wr_copy = 1;
            t->written = t->drawn = 1;
         }
         break;
      case C_COPYIMG:
         if (c->u.img.from && c->u.img.to)
         {
            surf_t *f = c->u.img.from, *t = c->u.img.to;
            copy_order(q, f, t);
            if (!f->written)
               dksim_error("a copy of an image nothing was drawn in");
            for (y = 0; y < c->u.img.r.height; y++)
               memcpy(texels(t) + ((size_t)(c->u.img.r.y + y) * t->w + c->u.img.r.x) * 4,
                     texels(f) + ((size_t)(c->u.img.s.y + y) * f->w + c->u.img.s.x) * 4, (size_t)c->u.img.r.width * 4);
            t->wr      = st->clock;
            t->wr_copy = 1;
            t->written = 1;
            t->drawn   = f->drawn;
         }
         break;
      case C_BLIT:
         if (c->u.img.from && c->u.img.to)
         {
            surf_t *f = c->u.img.from, *t = c->u.img.to;
            const DkImageRect *r = &c->u.img.r, *s = &c->u.img.s;
            f->lent--;
            if (!f->written)
               dksim_error("the frontend reads an image before anything was drawn in it");
            for (y = 0; y < r->height; y++)
            {
               unsigned sy = s->y + y * s->height / r->height;
               if (c->u.img.flags & DkBlitFlag_FlipY)
                  sy = s->y + s->height - 1 - y * s->height / r->height;
               for (x = 0; x < r->width; x++)
                  memcpy(texels(t) + ((size_t)(r->y + y) * t->w + r->x + x) * 4,
                        texels(f) + ((size_t)sy * f->w + s->x + x * s->width / r->width) * 4, 4);
            }
            t->written = 1;
            t->drawn   = f->drawn;
         }
         break;
      default: break;
   }
}

static void run_to(DkQueue q, uint64_t value, int all);

static void run_work(DkQueue q)
{
   work_t *w = q->first;
   unsigned i;
   if (!w->flushed)
   {
      dksim_error("the GPU is waited for with work that was never flushed: it never ends");
      w->flushed = 1;
   }
   if (!(q->first = w->next))
      q->last = &q->first;
   q->busy = 1;
   if (w->is_wait)
   {
      fence_t f;
      memcpy(&f, &w->wait, sizeof(f));
      if (f.type && queues[f.queue])
         run_to(queues[f.queue], f.value, 0);
   }
   else
   {
      check_marks(w);
      for (i = 0; i < w->nseen; i++)
         if (hash(w->seen[i].p, w->seen[i].n) != w->seen[i].hash)
         {
            dksim_error("%s changed while the GPU had them", w->seen[i].what);
            break;
         }
      for (i = 0; i < w->n; i++)
         run_cmd(q, &w->c[i], w->draw);
      q->done = w->value;
      for (i = 0; i < w->nblocks; i++)
         w->blocks[i]->used--;
   }
   q->busy = 0;
   free(w->c);
   free(w->seen);
   free(w->blocks);
   free(w);
}

static void run_to(DkQueue q, uint64_t value, int all)
{
   if (q->busy)
   {
      dksim_error("two queues wait for each other");
      return;
   }
   while (q->first && (all || q->done < value))
      run_work(q);
}

void dksim_advance(unsigned behind)
{
   unsigned i;
   for (i = 0; i < 8; i++)
   {
      work_t *w;
      if (!queues[i])
         continue;
      for (w = queues[i]->first; w; w = w->next)
         w->age++;
      while (queues[i]->first && queues[i]->first->flushed && queues[i]->first->age > behind)
         run_work(queues[i]);
   }
}

DkResult dkFenceWait(DkFence *obj, int64_t timeout)
{
   fence_t f;
   DkQueue q;
   memcpy(&f, obj, sizeof(f));
   if (!f.type || !(q = queues[f.queue]) || q->done >= f.value)
      return DkResult_Success;
   if (!timeout)
      return DkResult_Timeout;
   run_to(q, f.value, 0);
   return DkResult_Success;
}

void dkQueueWaitIdle(DkQueue q)
{
   dkQueueFlush(q);
   run_to(q, 0, 1);
}

void dkQueueDestroy(DkQueue q)
{
   dkQueueWaitIdle(q);
   queues[q->id] = NULL;
   free(q);
   alive--;
}
