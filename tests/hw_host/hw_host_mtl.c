/* hw_host_mtl.c: see hw_host_mtl.h.
 *
 * The core's texture is read on the queue the core draws on, as the
 * frontend draws from it there.  The sync index goes on when a new
 * picture has been shown, and stands still while frames are skipped.  A
 * picture shown again has to be the picture it was: the core may have
 * drawn since, but not into that.
 *
 *   HOST_MTL_FRAMES=n  the number of sync indices (3)
 *   HOST_MTL_SKIP=n    all but one frame in n are skipped, as in
 *                      fast-forward: not shown, the index held
 *   HOST_MTL_LATE=1    a picture is read only when the index has come
 *                      round to where it was handed over, as a frontend
 *                      drawing on another thread may, and has to be the
 *                      picture that was handed over
 *   HOST_MTL_CHECK=1   every picture is looked at, so that one shown
 *                      again can be told from what it was
 *   HOST_MTL_NONE=1    there is no interface: the core's renderer cannot start
 *   HOST_MTL_THROTTLE=n  1: no more frames in flight than there are
 *                      indices, the oldest waited for (1 on a Mac, 0 on the
 *                      stand-in)
 * and on the stand-in alone:
 *   HOST_MTL_LAG=n     the GPU gets to a frame n command buffers later, or
 *                      once it is waited for (2, or as many as there are
 *                      indices less one)
 *   HOST_MTL_ALL=n     every frame from n on is drawn, for those made from
 *                      others: the rest are only checked
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include "libretro.h"
#include "libretro_metal.h"
#include "hw_host_mtl.h"
#ifdef HOST_MTLSIM
#include "mtlsim.h"
#else
extern id MTLCreateSystemDefaultDevice(void);
#endif

#define MAX_INDICES 8
#define FORMAT_RGBA8   70
#define FORMAT_RGB10A2 90

typedef unsigned long nsuint;
typedef struct { nsuint width, height, depth; } mtl_size_t;
typedef struct { nsuint x, y, z; } mtl_origin_t;

void host_hdr_row(unsigned char *rgb, const void *row, unsigned w);

static void (*msg)(void) = (void (*)(void))objc_msgSend;
#define SEL_(name) sel_registerName(name)
static id send(id o, const char *name) { return ((id (*)(id, SEL))msg)(o, SEL_(name)); }
static void release(id *o) { if (*o) send(*o, "release"); *o = NULL; }

static id dev, queue, texture, readback;
static nsuint readback_size;
static struct retro_hw_render_interface_metal iface;
static unsigned num_indices = 3, index_now, skip = 1, skipped, lag = 2;
static unsigned draw_from = ~0u, frame_no, shown, errors, checked;
static int fresh, late, check;
/* what the picture shown was, to hold it to when it is shown again */
static uint32_t shown_hash;
static int have_hash;
/* HOST_MTL_LATE: the pictures not yet read, by the index they came under */
static struct { id tex; uint32_t hash; unsigned w, h; } waiting[MAX_INDICES];

/* HOST_MTL_THROTTLE: a command buffer behind each frame shown, by its
 * index.  RetroArch's Metal driver has no more frames in flight than it
 * has indices: it waits for the oldest before the next.  Without this the
 * host, which has no display to wait for, runs away from a real GPU and
 * the core skips every frame it has no slot for. */
static id flight[MAX_INDICES];
static int throttle;

static unsigned from_env(const char *name, unsigned otherwise)
{
   const char *v = getenv(name);
   return v ? (unsigned)atoi(v) : otherwise;
}

static void complain(const char *what)
{
   if (errors++ < 16)
      fprintf(stderr, "hw_host: Metal: %s\n", what);
}

/* setCoreTexture: */
static void set_texture(void *h, void *tex)
{
   id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
   (void)h;
   if (tex)
      send((id)tex, "retain");
   release(&texture);
   texture   = (id)tex;
   fresh     = tex != NULL;
   have_hash = 0;
   send(pool, "drain");
}
static unsigned get_sync_index(void *h) { (void)h; return index_now; }
static unsigned get_sync_index_mask(void *h) { (void)h; return (1u << num_indices) - 1; }
/* a frame is committed when video_refresh returns */
static void wait_sync_index(void *h) { (void)h; }

int host_mtl_start(void)
{
   num_indices = from_env("HOST_MTL_FRAMES", 3);
   if (num_indices < 1 || num_indices > MAX_INDICES)
      num_indices = 3;
   skip      = from_env("HOST_MTL_SKIP", 1);
   late      = (int)from_env("HOST_MTL_LATE", 0);
   check     = (int)from_env("HOST_MTL_CHECK", 0) || late;
   /* no later than the core has slots to go on with: one more than indices */
   lag       = from_env("HOST_MTL_LAG", num_indices > 2 ? 2 : num_indices - 1);
   draw_from = from_env("HOST_MTL_ALL", ~0u);
#ifdef HOST_MTLSIM
   throttle  = (int)from_env("HOST_MTL_THROTTLE", 0);
#else
   throttle  = (int)from_env("HOST_MTL_THROTTLE", 1);
#endif
   index_now = skipped = 0;
   fresh = have_hash = 0;
   memset(waiting, 0, sizeof(waiting));
   memset(flight, 0, sizeof(flight));
   if (!(dev = MTLCreateSystemDefaultDevice()))
   {
      fprintf(stderr, "hw_host: this machine has no Metal device\n");
      return -1;
   }
   if (!(queue = send(dev, "newCommandQueue")))
      return 0;
   iface.interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
   iface.interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
   iface.handle              = &iface;
   iface.device              = dev;
   iface.command_queue       = queue;
   iface.set_texture         = set_texture;
   iface.get_sync_index      = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.wait_sync_index     = wait_sync_index;
   return 1;
}

const struct retro_hw_render_interface *host_mtl_interface(void)
{
   return dev && !getenv("HOST_MTL_NONE") ? (const struct retro_hw_render_interface *)&iface : NULL;
}

/* A frame that is to be looked at has to be drawn: the GPU catches up,
 * however far behind it was, so that the core has a slot. */
void host_mtl_draw(int on)
{
#ifdef HOST_MTLSIM
   mtlsim_draw = on || check || frame_no >= draw_from;
   if (on && queue)
      mtlsim_advance(queue, 0);
#else
   if (on && queue)
   {
      id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
      id cmd  = send(queue, "commandBuffer");
      send(cmd, "commit");
      send(cmd, "waitUntilCompleted");
      send(pool, "drain");
   }
#endif
   frame_no++;
}

/* The picture as the frontend draws it: a copy on the core's queue,
 * waited for.  rgb or NULL; returns a hash of what the texture holds. */
static uint32_t read_texture(id tex, unsigned char *rgb, unsigned w, unsigned h)
{
   id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
   nsuint tw = ((nsuint (*)(id, SEL))msg)(tex, SEL_("width"));
   nsuint th = ((nsuint (*)(id, SEL))msg)(tex, SEL_("height"));
   nsuint format = ((nsuint (*)(id, SEL))msg)(tex, SEL_("pixelFormat"));
   uint32_t hash = 2166136261u;
   mtl_origin_t zero;
   mtl_size_t size;
   id cmd, blit;
   const unsigned char *px;
   nsuint i;
   unsigned x, y;

   if (w > tw || h > th || (format != FORMAT_RGBA8 && format != FORMAT_RGB10A2))
   {
      complain("the core's texture is smaller than its frame, or of a format that is not a frame's");
      send(pool, "drain");
      return 0;
   }
   if (readback_size < (nsuint)w * h * 4)
   {
      release(&readback);
      readback_size = (nsuint)w * h * 4;
      readback = ((id (*)(id, SEL, nsuint, nsuint))msg)(dev, SEL_("newBufferWithLength:options:"),
            readback_size, 0);
   }
   memset(&zero, 0, sizeof(zero));
   size.width = w; size.height = h; size.depth = 1;
   cmd  = send(queue, "commandBuffer");
   blit = send(cmd, "blitCommandEncoder");
   ((void (*)(id, SEL, id, nsuint, nsuint, mtl_origin_t, mtl_size_t, id, nsuint, nsuint, nsuint))msg)(blit,
         SEL_("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
         tex, 0, 0, zero, size, readback, 0, (nsuint)w * 4, (nsuint)w * h * 4);
   send(blit, "endEncoding");
   send(cmd, "commit");
   send(cmd, "waitUntilCompleted");
   px = (const unsigned char *)send(readback, "contents");
   for (i = 0; i < (nsuint)w * h * 4; i++)
      hash = (hash ^ px[i]) * 16777619u;
   for (y = 0; rgb && y < h; y++)
   {
      if (format == FORMAT_RGB10A2)
         host_hdr_row(rgb + (size_t)y * w * 3, px + (size_t)y * w * 4, w);
      else
         for (x = 0; x < w; x++)
            memcpy(rgb + ((size_t)y * w + x) * 3, px + ((size_t)y * w + x) * 4, 3);
   }
   send(pool, "drain");
   return hash;
}

/* the frame of the index is committed; the next one's last is done */
static void in_flight(unsigned index, unsigned next)
{
   id pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
   id cmd  = send(queue, "commandBuffer");
   send(cmd, "commit");
   release(&flight[index]);
   flight[index] = send(cmd, "retain");
   if (flight[next])
      send(flight[next], "waitUntilCompleted");
   release(&flight[next]);
   send(pool, "drain");
}

int host_mtl_show(unsigned char *rgb, unsigned w, unsigned h)
{
#ifdef HOST_MTLSIM
   mtlsim_advance(queue, lag);
#endif
   if (!texture)
      return 0;
   if (skip > 1 && fresh && ++skipped < skip && !rgb)
      return 1;                 /* not shown: the index stays, the picture is the newest all the same */
   skipped = 0;
   if (fresh)
   {
      if (rgb || check)
      {
         shown_hash = read_texture(texture, rgb, w, h);
         have_hash  = 1;
      }
      if (late)
      {
         send(texture, "retain");
         release(&waiting[index_now].tex);
         waiting[index_now].tex  = texture;
         waiting[index_now].hash = shown_hash;
         waiting[index_now].w    = w;
         waiting[index_now].h    = h;
      }
      fresh     = 0;
      if (throttle)
         in_flight(index_now, (index_now + 1) % num_indices);
      index_now = (index_now + 1) % num_indices;
      /* video_refresh has committed its uses of the picture of the index
       * it moves to: here they are */
      if (late && waiting[index_now].tex)
      {
         checked++;
         if (read_texture(waiting[index_now].tex, NULL, waiting[index_now].w, waiting[index_now].h)
               != waiting[index_now].hash)
            complain("a picture drawn late is not the picture that was handed over");
         release(&waiting[index_now].tex);
      }
      shown++;
      return 1;
   }
   /* the last one, again */
   if (have_hash)
   {
      checked++;
      if (read_texture(texture, rgb, w, h) != shown_hash)
         complain("the picture shown again is not the picture that was shown");
   }
   else if (rgb)
      read_texture(texture, rgb, w, h);
   return 1;
}

/* What RetroArch's hw_context_destroying is there for: the core frees
 * what our last frames read. */
void host_mtl_leave(void)
{
   unsigned i;
#ifdef HOST_MTLSIM
   mtlsim_advance(queue, 0);
#endif
   for (i = 0; i < MAX_INDICES; i++)
   {
      release(&waiting[i].tex);
      release(&flight[i]);
   }
}

int host_mtl_stop(void)
{
   int ok = 1;
   if (texture)
   {
      complain("the core's texture is still the frontend's after its context went");
      release(&texture);
   }
   release(&readback);
   readback_size = 0;
#ifdef HOST_MTLSIM
   mtlsim_advance(queue, 0);
   /* the device and the queue are ours */
   if (mtlsim_alive() != 2)
   {
      fprintf(stderr, "hw_host: Metal: %u objects were never let go of\n", mtlsim_alive() - 2);
      ok = 0;
   }
   printf("metal: %u frames shown, %u pictures held to what they were, %u triangles drawn, "
         "%u draws in a frame at most, %u errors\n",
         shown, checked, mtlsim_triangles, mtlsim_most_draws, mtlsim_errors + errors);
   if (mtlsim_errors)
      ok = 0;
#else
   printf("metal: %u frames shown, %u pictures held to what they were, %u errors\n", shown, checked, errors);
#endif
   release(&queue);
   release(&dev);
   if (errors)
      ok = 0;
   return ok;
}
