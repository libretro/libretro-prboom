/* hw_host_dk.c: see hw_host_dk.h.
 *
 * The frames the core hands over are blitted on a queue of the
 * frontend's own, behind the core's fence.  The sync index goes on with
 * the core's images, and the last frame that read the one it comes to is
 * waited for before the core runs again; nothing else holds the core
 * back.  That is dk3d_hw_advance's way.
 *
 *   HOST_DK_FRAMES=n  frames in flight, the number of sync indices (2)
 *   HOST_DK_SKIP=n    all but one frame in n are skipped, as in
 *                     fast-forward: not shown, the index held
 *   HOST_DK_DUPE=n    every frame is shown n times more
 *   HOST_DK_TURN=1    the index goes on with every frame instead, as it did in
 *                     RetroArch before it went by images
 *   HOST_DK_LAG=n     the GPU gets to a frame n later, or once it is
 *                     waited for (2)
 *   HOST_DK_ALL=n     every frame from n on is drawn, for those made from
 *                     others: the rest are only checked
 *   HOST_DK_NONE=1    there is no interface: the core's renderer cannot start
 *
 * Built with __SWITCH2__ it is that console's: the device's origin is the
 * upper left.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libretro_deko3d.h"
#include "dksim.h"
#include "hw_host_dk.h"

#define MAX_FRAMES 4

/* DK3D_ORIGIN, DK3D_TOP_DOWN */
#ifdef __SWITCH2__
#define ORIGIN   DkDeviceFlags_OriginUpperLeft
#define TOP_DOWN 1
#else
#define ORIGIN   DkDeviceFlags_OriginLowerLeft
#define TOP_DOWN 0
#endif

typedef struct { DkFence done; DkCmdBuf cmd; DkMemBlock mem; int flown; } frame_t;

static DkDevice dev;
static DkQueue queue;
static frame_t frames[MAX_FRAMES];
static unsigned num_frames = 2, cur, skip = 1, skipped, dupes, lag = 2, shown;
static unsigned draw_from, frame_no;
static DkMemBlock screen_mem;
static DkImage screen;
static unsigned screen_w, screen_h;
static struct retro_hw_render_interface_deko3d iface;
static DkImage image;
static struct retro_deko3d_image desc;
static DkFence acquire;
static DkFence read_done[MAX_FRAMES];  /* with the last frame that read the image set under an index */
static unsigned index_now, turns;
static int image_slot, image_new;
static int have_image, have_acquire, bottom_left;

static unsigned from_env(const char *name, unsigned otherwise)
{
   const char *v = getenv(name);
   return v ? (unsigned)atoi(v) : otherwise;
}

/* dk3d_hw_take */
static void set_image(void *h, const struct retro_deko3d_image *img, const DkFence *fence)
{
   (void)h;
   if (!img || !img->image)
   {
      have_image = have_acquire = image_new = 0;
      return;
   }
   if (!img->width || !img->height || img->x + img->width > img->image_width || img->y + img->height > img->image_height)
      dksim_error("set_image: %ux%u at %u,%u of %ux%u", img->width, img->height, img->x, img->y,
            img->image_width, img->image_height);
   if (!fence)
      dksim_error("set_image: no fence, and the core's queue is not the frontend's");
   image      = *img->image;
   desc       = *img;
   desc.image = &image;
   have_image = image_new = 1;
   image_slot = (int)index_now;
   if (fence)
   {
      acquire      = *fence;
      have_acquire = 1;
   }
}

static uint32_t get_sync_index(void *h) { (void)h; return index_now; }
static uint32_t get_sync_index_mask(void *h) { (void)h; return (1u << num_frames) - 1; }
static void wait_sync_index(void *h)
{
   (void)h;
   if (turns)
   {
      if (frames[cur].flown)
         dkFenceWait(&frames[cur].done, -1);
   }
   else
      dkFenceWait(&read_done[index_now], -1);
}

static DkMemBlock block(uint32_t size, uint32_t flags)
{
   DkMemBlockMaker mk;
   dkMemBlockMakerDefaults(&mk, dev, (size + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1));
   mk.flags = flags;
   return dkMemBlockCreate(&mk);
}

int host_dk_start(int bottom_left_origin)
{
   DkDeviceMaker dm;
   DkQueueMaker qm;
   unsigned i;
   bottom_left = bottom_left_origin;
   cur = index_now = skipped = screen_w = screen_h = 0;
   memset(read_done, 0, sizeof(read_done));
   screen_mem = NULL;
   memset(frames, 0, sizeof(frames));
   num_frames  = from_env("HOST_DK_FRAMES", num_frames);
   if (num_frames < 1 || num_frames > MAX_FRAMES)
      num_frames = 2;
   skip     = from_env("HOST_DK_SKIP", 1);
   dupes    = from_env("HOST_DK_DUPE", 0);
   turns    = from_env("HOST_DK_TURN", 0);
   lag      = from_env("HOST_DK_LAG", lag);
   draw_from = from_env("HOST_DK_ALL", ~0u);
   dkDeviceMakerDefaults(&dm);
   dm.flags = DkDeviceFlags_DepthZeroToOne | ORIGIN;
   dev = dkDeviceCreate(&dm);
   dkQueueMakerDefaults(&qm, dev);
   qm.flags = DkQueueFlags_Graphics;
   queue = dkQueueCreate(&qm);
   for (i = 0; i < num_frames; i++)
   {
      DkCmdBufMaker cm;
      dkCmdBufMakerDefaults(&cm, dev);
      frames[i].cmd = dkCmdBufCreate(&cm);
      frames[i].mem = block(65536, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
      dkCmdBufAddMemory(frames[i].cmd, frames[i].mem, 0, 65536);
   }
   iface.interface_type      = RETRO_HW_RENDER_INTERFACE_DEKO3D;
   iface.interface_version   = RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION;
   iface.handle              = &iface;
   iface.device              = dev;
   iface.set_image           = set_image;
   iface.get_sync_index      = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.wait_sync_index     = wait_sync_index;
   return 1;
}

const struct retro_hw_render_interface *host_dk_interface(void)
{
   return dev && !getenv("HOST_DK_NONE") ? (const struct retro_hw_render_interface *)&iface : NULL;
}

void host_dk_draw(int on) { dksim_draw = on || frame_no++ >= draw_from; }

/* dk3d_frame, with one image for a screen: rows from the bottom up, as
 * the Switch shows them, or from the top down, as the Switch 2 does */
static void present(unsigned w, unsigned h)
{
   frame_t *f = &frames[cur];
   DkImageView sv, dv;
   DkImageRect sr, dr;
   if (screen_w != w || screen_h != h)
   {
      DkImageLayoutMaker lm;
      DkImageLayout l;
      dkQueueWaitIdle(queue);
      if (screen_mem)
         dkMemBlockDestroy(screen_mem);
      dkImageLayoutMakerDefaults(&lm, dev);
      lm.flags  = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
      lm.format = DkImageFormat_RGBA8_Unorm;
      lm.dimensions[0] = w;
      lm.dimensions[1] = h;
      dkImageLayoutInitialize(&l, &lm);
      screen_mem = block((uint32_t)dkImageLayoutGetSize(&l), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
      dkImageInitialize(&screen, &l, screen_mem, 0);
      screen_w = w;
      screen_h = h;
   }
   dkCmdBufClear(f->cmd);
   dkImageViewDefaults(&sv, &image);
   dkImageViewDefaults(&dv, &screen);
   sr.x = desc.x;
   sr.y = desc.y;
   sr.z = 0;
   sr.width  = desc.width;
   sr.height = desc.height;
   sr.depth  = 1;
   dr.x = dr.y = dr.z = 0;
   dr.width  = w;
   dr.height = h;
   dr.depth  = 1;
   dkCmdBufBlitImage(f->cmd, &sv, &sr, &dv, &dr, (!bottom_left) == TOP_DOWN ? 0 : DkBlitFlag_FlipY, 0);
   if (have_acquire)
      dkQueueWaitFence(queue, &acquire);
   have_acquire = 0;
   dkCmdBufSignalFence(f->cmd, &f->done, true);
   dkQueueSubmitCommands(queue, dkCmdBufFinishList(f->cmd));
   dkQueueFlush(queue);
   f->flown = 1;
   shown++;
}

static void next(void)
{
   DkFence *done = &frames[cur].done;
   if (!turns && have_image)
   {
      read_done[image_slot] = *done;
      if (image_new)
         index_now = (index_now + 1) % num_frames;
      if (image_new || image_slot == (int)index_now)
         wait_sync_index(NULL);
      image_new = 0;
   }
   cur = (cur + 1) % num_frames;
   /* and its own slot, whose commands it writes again */
   if (frames[cur].flown)
      dkFenceWait(&frames[cur].done, -1);
   if (turns)
      index_now = cur;
}

int host_dk_show(unsigned char *rgb, unsigned w, unsigned h)
{
   unsigned i, x, y;
   int ok = 1;
   dksim_advance(lag);
   if (skip > 1 && ++skipped < skip && !rgb)
      return 1;
   skipped = 0;
   for (i = 0; i <= dupes; i++)
   {
      if (!have_image)
      {
         /* dk3d_frame shows black, and goes on */
         next();
         continue;
      }
      present(w, h);
      if (rgb)
      {
         const unsigned char *px;
         dkFenceWait(&frames[cur].done, -1);
         if (!(px = dksim_pixels(&screen)))
         {
            dksim_error("a frame that was to be looked at was not drawn");
            return 0;
         }
         for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
               memcpy(rgb + ((size_t)y * w + x) * 3, px + ((size_t)(TOP_DOWN ? y : h - 1 - y) * w + x) * 4, 3);
      }
      next();
   }
   return ok;
}

/* What RetroArch's hw_context_destroying is there for: the core frees
 * what our last frames read. */
void host_dk_leave(void)
{
   if (queue)
      dkQueueWaitIdle(queue);
}

int host_dk_stop(void)
{
   unsigned i;
   int ok = 1;
   if (have_image)
      dksim_error("the core's image is still the frontend's after its context went");
   dkQueueDestroy(queue);
   for (i = 0; i < num_frames; i++)
   {
      dkCmdBufDestroy(frames[i].cmd);
      dkMemBlockDestroy(frames[i].mem);
   }
   if (screen_mem)
      dkMemBlockDestroy(screen_mem);
   dkDeviceDestroy(dev);
   dev = NULL;
   printf("deko3d: %u frames shown, %u triangles drawn, %u draws and %u words of commands in a frame at most, %u errors\n",
         shown, dksim_triangles, dksim_most_batches, dksim_most_words, dksim_errors);
   if (dksim_errors)
      ok = 0;
   return ok;
}
