/* hw_host_vk.c: see hw_host_vk.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vulkan/vulkan.h>
#include "libretro_vulkan.h"
#include "hw_host_vk.h"

static VkInstance inst;
static VkPhysicalDevice gpu;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfam;
static struct retro_hw_render_interface_vulkan iface;
static struct retro_vulkan_image last;
static int have_image;
static unsigned sync_index;
static unsigned skip_every = 1, skip_count, validation_errors;
static VkDebugUtilsMessengerEXT messenger;

static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(
      VkDebugUtilsMessageSeverityFlagBitsEXT severity,
      VkDebugUtilsMessageTypeFlagsEXT type,
      const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
   (void)type; (void)user;
   if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
   {
      if (validation_errors++ < 4)
         fprintf(stderr, "hw_host: Vulkan validation: %s\n", data->pMessage);
   }
   return VK_FALSE;
}
static VkCommandPool pool;
static unsigned up_w, up_h, up_frames, up_bad;
static struct retro_hw_upscaler_inputs up_inputs;
static int up_have;
static float mv_abs_max;

static void set_image(void *h, const struct retro_vulkan_image *image, uint32_t nsem,
      const VkSemaphore *sem, uint32_t fam)
{
   (void)h; (void)nsem; (void)sem; (void)fam;
   if (image)
   {
      last = *image;
      have_image = 1;
   }
}
static uint32_t get_sync_index(void *h) { (void)h; return sync_index; }
static uint32_t get_sync_index_mask(void *h) { (void)h; return 7; }
/* as RetroArch's: it does not wait.  A core that takes an index coming
 * round again to mean its last frame there is done is wrong, and with
 * HOST_VK_SKIP=n (the index held for n frames, as when the frontend
 * skips frames in fast-forward) the validation layer says so. */
static void wait_sync_index(void *h) { (void)h; }
static void lock_queue(void *h) { (void)h; }
static void unlock_queue(void *h) { (void)h; }
static void set_command_buffers(void *h, uint32_t n, const VkCommandBuffer *c) { (void)h; (void)n; (void)c; }
static void set_signal_semaphore(void *h, VkSemaphore s) { (void)h; (void)s; }

int host_vk_start(void)
{
   VkInstanceCreateInfo ii;
   VkApplicationInfo app;
   VkDeviceCreateInfo di;
   VkDeviceQueueCreateInfo qi;
   VkCommandPoolCreateInfo pi;
   VkQueueFamilyProperties qp[16];
   uint32_t n = 1, nq = 16, i;
   float prio = 1.0f;

   memset(&app, 0, sizeof(app));
   app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   app.apiVersion = VK_API_VERSION_1_0;
   memset(&ii, 0, sizeof(ii));
   ii.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
   ii.pApplicationInfo = &app;
   if (getenv("HOST_VK_SKIP"))
      skip_every = (unsigned)atoi(getenv("HOST_VK_SKIP"));
   if (skip_every < 1)
      skip_every = 1;
   if (getenv("HOST_VK_VALIDATE"))
   {
      static const char *const layers[] = { "VK_LAYER_KHRONOS_validation" };
      static const char *const exts[]   = { VK_EXT_DEBUG_UTILS_EXTENSION_NAME };
      ii.enabledLayerCount       = 1;
      ii.ppEnabledLayerNames     = layers;
      ii.enabledExtensionCount   = 1;
      ii.ppEnabledExtensionNames = exts;
   }
   if (vkCreateInstance(&ii, NULL, &inst) != VK_SUCCESS)
   {
      fprintf(stderr, "hw_host: no Vulkan instance\n");
      return 0;
   }
   if (getenv("HOST_VK_VALIDATE"))
   {
      VkDebugUtilsMessengerCreateInfoEXT mi;
      PFN_vkCreateDebugUtilsMessengerEXT make = (PFN_vkCreateDebugUtilsMessengerEXT)
         vkGetInstanceProcAddr(inst, "vkCreateDebugUtilsMessengerEXT");
      memset(&mi, 0, sizeof(mi));
      mi.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
      mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
      mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
      mi.pfnUserCallback = on_message;
      if (!make || make(inst, &mi, NULL, &messenger) != VK_SUCCESS)
      {
         fprintf(stderr, "hw_host: no Vulkan validation messenger\n");
         return 0;
      }
   }
   if (vkEnumeratePhysicalDevices(inst, &n, &gpu) < 0 || n < 1)
   {
      fprintf(stderr, "hw_host: no Vulkan device\n");
      return 0;
   }
   vkGetPhysicalDeviceQueueFamilyProperties(gpu, &nq, qp);
   for (i = 0; i < nq; i++)
      if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
         break;
   qfam = i;
   memset(&qi, 0, sizeof(qi));
   qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
   qi.queueFamilyIndex = qfam;
   qi.queueCount = 1;
   qi.pQueuePriorities = &prio;
   memset(&di, 0, sizeof(di));
   di.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
   di.queueCreateInfoCount = 1;
   di.pQueueCreateInfos = &qi;
   if (vkCreateDevice(gpu, &di, NULL, &dev) != VK_SUCCESS)
      return 0;
   vkGetDeviceQueue(dev, qfam, 0, &queue);
   memset(&pi, 0, sizeof(pi));
   pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pi.queueFamilyIndex = qfam;
   pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   vkCreateCommandPool(dev, &pi, NULL, &pool);

   memset(&iface, 0, sizeof(iface));
   iface.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN;
   iface.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
   iface.handle = &iface;
   iface.instance = inst;
   iface.gpu = gpu;
   iface.device = dev;
   iface.get_device_proc_addr = vkGetDeviceProcAddr;
   iface.get_instance_proc_addr = vkGetInstanceProcAddr;
   iface.queue = queue;
   iface.queue_index = qfam;
   iface.set_image = set_image;
   iface.get_sync_index = get_sync_index;
   iface.get_sync_index_mask = get_sync_index_mask;
   iface.set_command_buffers = set_command_buffers;
   iface.wait_sync_index = wait_sync_index;
   iface.lock_queue = lock_queue;
   iface.unlock_queue = unlock_queue;
   iface.set_signal_semaphore = set_signal_semaphore;
   return 1;
}

const struct retro_hw_render_interface *host_vk_interface(void)
{
   return dev ? (const struct retro_hw_render_interface *)&iface : NULL;
}

/* copies an image the core handed over into host memory */
static void *read_image(VkImage image, VkImageLayout layout, VkImageAspectFlags aspect,
      unsigned w, unsigned h, unsigned bpp, VkBuffer *obuf, VkDeviceMemory *omem)
{
   VkBufferCreateInfo bi;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo ai;
   VkPhysicalDeviceMemoryProperties mp;
   VkCommandBufferAllocateInfo ci;
   VkCommandBufferBeginInfo bg;
   VkCommandBuffer cmd;
   VkImageMemoryBarrier b;
   VkBufferImageCopy region;
   VkSubmitInfo si;
   void *map = NULL;
   uint32_t i;

   memset(&bi, 0, sizeof(bi));
   bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   bi.size = (VkDeviceSize)w * h * bpp;
   bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   vkCreateBuffer(dev, &bi, NULL, obuf);
   vkGetBufferMemoryRequirements(dev, *obuf, &req);
   vkGetPhysicalDeviceMemoryProperties(gpu, &mp);
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ai.allocationSize = req.size;
   for (i = 0; i < mp.memoryTypeCount; i++)
      if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags
               & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
            == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         break;
   ai.memoryTypeIndex = i;
   vkAllocateMemory(dev, &ai, NULL, omem);
   vkBindBufferMemory(dev, *obuf, *omem, 0);

   memset(&ci, 0, sizeof(ci));
   ci.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   ci.commandPool = pool;
   ci.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   ci.commandBufferCount = 1;
   vkAllocateCommandBuffers(dev, &ci, &cmd);
   memset(&bg, 0, sizeof(bg));
   bg.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   vkBeginCommandBuffer(cmd, &bg);
   memset(&b, 0, sizeof(b));
   b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
   b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   b.oldLayout = layout;
   b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.image = image;
   b.subresourceRange.aspectMask = aspect;
   b.subresourceRange.levelCount = 1;
   b.subresourceRange.layerCount = 1;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
         0, 0, NULL, 0, NULL, 1, &b);
   memset(&region, 0, sizeof(region));
   region.imageSubresource.aspectMask = aspect;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width = w; region.imageExtent.height = h; region.imageExtent.depth = 1;
   vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *obuf, 1, &region);
   b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
   b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   b.newLayout = layout;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         0, 0, NULL, 0, NULL, 1, &b);
   vkEndCommandBuffer(cmd);
   memset(&si, 0, sizeof(si));
   si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   si.commandBufferCount = 1;
   si.pCommandBuffers = &cmd;
   vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
   vkQueueWaitIdle(queue);
   vkFreeCommandBuffers(dev, pool, 1, &cmd);
   vkMapMemory(dev, *omem, 0, VK_WHOLE_SIZE, 0, &map);
   return map;
}

int host_vk_read(unsigned char *rgb, unsigned w, unsigned h)
{
   VkBuffer buf;
   VkDeviceMemory mem;
   const unsigned char *px;
   unsigned i;
   int ok = 0;

   if (skip_every > 1)
   {
      /* a skipped frame: nothing is read and nothing is waited for */
      if (++skip_count >= skip_every)
      {
         skip_count = 0;
         sync_index = (sync_index + 1) % 3;
      }
      return 1;
   }
   vkQueueWaitIdle(queue);
   if (have_image)
   {
      px = (const unsigned char *)read_image(last.create_info.image, last.image_layout,
            VK_IMAGE_ASPECT_COLOR_BIT, w, h, 4, &buf, &mem);
      if (last.create_info.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32)
         host_hdr_row(rgb, px, w * h);
      else for (i = 0; i < w * h; i++)
         memcpy(rgb + i * 3, px + i * 4, 3);
      vkDestroyBuffer(dev, buf, NULL);
      vkFreeMemory(dev, mem, NULL);
      ok = 1;
   }
   if (up_w)
   {
      /* a frame under the upscaler brings its inputs, at its own size */
      if (!up_have || !up_inputs.motion_vectors.image || !up_inputs.depth.image
            || up_inputs.motion_vectors.width != w || up_inputs.motion_vectors.height != h
            || w != up_w || h != up_h
            || fabs(up_inputs.jitter_x) > 0.5f || fabs(up_inputs.jitter_y) > 0.5f)
         up_bad++;
      else
      {
         /* RG16F: look at the largest motion, which a still view keeps at 0 */
         const unsigned short *mv = (const unsigned short *)read_image(
               (VkImage)up_inputs.motion_vectors.image,
               (VkImageLayout)up_inputs.motion_vectors.state, VK_IMAGE_ASPECT_COLOR_BIT, w, h, 4, &buf, &mem);
         for (i = 0; i < w * h * 2; i += 97)
         {
            unsigned hf = mv[i], e = (hf >> 10) & 31, m = hf & 1023;
            float v = e == 0 ? (float)ldexp((double)m, -24) : (float)ldexp((double)(m + 1024), (int)e - 25);
            if (e == 31)
               up_bad++;
            else if (v > mv_abs_max)
               mv_abs_max = v;
            if (e != 31 && v > 40.0f && getenv("HOST_MV_DEBUG"))
            {
               fprintf(stderr, "mv %.1f at pixel %u,%u ch %u frame-count %u\n", v, (i / 2) % w, (i / 2) / w, i & 1, up_frames);
               break;
            }
         }
         vkDestroyBuffer(dev, buf, NULL);
         vkFreeMemory(dev, mem, NULL);
         up_frames++;
      }
      up_have = 0;
   }
   if (++skip_count >= skip_every)
   {
      skip_count = 0;
      sync_index = (sync_index + 1) % 3;
   }
   return ok;
}

static bool up_get_request(void *h, struct retro_hw_upscaler_request *r)
{
   (void)h;
   memset(r, 0, sizeof(*r));
   r->output_width  = up_w * 2;
   r->output_height = up_h * 2;
   r->render_width  = r->min_render_width  = r->max_render_width  = up_w;
   r->render_height = r->min_render_height = r->max_render_height = up_h;
   r->mip_bias = -1.0f;
   return true;
}

static void up_set_inputs(void *h, const struct retro_hw_upscaler_inputs *in)
{
   (void)h;
   if (in)
   {
      up_inputs = *in;
      up_have = 1;
   }
}

const struct retro_hw_render_upscaler_interface *host_vk_upscaler(unsigned w, unsigned h)
{
   static struct retro_hw_render_upscaler_interface up;
   if (!dev)
      return NULL;       /* the first ask, at load: only "make the context for it" */
   up_w = w;
   up_h = h;
   up.interface_version = RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION;
   up.handle = &up;
   up.get_request = up_get_request;
   up.set_inputs = up_set_inputs;
   return &up;
}

int host_vk_stop(void)
{
   int ok = 1;
   if (up_w)
   {
      printf("upscaler: %u frames with inputs, %u without or wrong, largest motion %.2f px\n",
            up_frames, up_bad, mv_abs_max);
      if (!up_frames || up_bad)
         ok = 0;
   }
   if (dev)
   {
      vkDeviceWaitIdle(dev);
      vkDestroyCommandPool(dev, pool, NULL);
      vkDestroyDevice(dev, NULL);
      if (messenger)
      {
         PFN_vkDestroyDebugUtilsMessengerEXT unmake = (PFN_vkDestroyDebugUtilsMessengerEXT)
            vkGetInstanceProcAddr(inst, "vkDestroyDebugUtilsMessengerEXT");
         if (unmake)
            unmake(inst, messenger, NULL);
      }
      vkDestroyInstance(inst, NULL);
   }
   if (validation_errors)
   {
      printf("hw_host: %u Vulkan validation errors\n", validation_errors);
      ok = 0;
   }
   return ok;
}
