/*
 * hw_vk.c: the Vulkan renderer, on the frontend's device.
 *
 * Everything a frame writes - its command buffer, its streams, its
 * uniform block, its target - belongs to a slot, and a slot is written
 * again only once the fence of its last submission has signalled.  The
 * frontend's sync index is not asked: it stands still while the frontend
 * skips frames.  The streams are host-visible memory the builder writes
 * in place.  Every
 * pipeline is made in init from SPIR-V the tree carries (src/hw/spirv);
 * the core links no shader compiler and makes no pipeline at a draw.
 * Nothing waits on the GPU outside teardown: what is retired goes to a
 * grave list and is destroyed once no frame recorded before it is still
 * on the GPU.
 *
 * For the frontend's temporal upscaler it also hands over the frame's
 * depth and a motion vector image made from that depth.
 */
#ifdef HAVE_HW_VULKAN

#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "libretro_vulkan.h"
#include "hw_rhi.h"

#include "spirv/world_vert.h"
#include "spirv/world_frag.h"
#include "spirv/screen_vert.h"
#include "spirv/mv_frag.h"
#include "spirv/world_hdr_frag.h"
#include "spirv/encode_frag.h"
#include "spirv/light_vert.h"
#include "spirv/light_frag.h"

#define VKF_LIST \
   VKF(vkCreateBuffer) VKF(vkDestroyBuffer) VKF(vkGetBufferMemoryRequirements) \
   VKF(vkAllocateMemory) VKF(vkFreeMemory) VKF(vkBindBufferMemory) VKF(vkMapMemory) \
   VKF(vkCreateImage) VKF(vkDestroyImage) VKF(vkGetImageMemoryRequirements) \
   VKF(vkBindImageMemory) VKF(vkCreateImageView) VKF(vkDestroyImageView) \
   VKF(vkCreateSampler) VKF(vkDestroySampler) VKF(vkCreateShaderModule) \
   VKF(vkDestroyShaderModule) VKF(vkCreateRenderPass) VKF(vkDestroyRenderPass) \
   VKF(vkCreateFramebuffer) VKF(vkDestroyFramebuffer) \
   VKF(vkCreateDescriptorSetLayout) VKF(vkDestroyDescriptorSetLayout) \
   VKF(vkCreatePipelineLayout) VKF(vkDestroyPipelineLayout) \
   VKF(vkCreateGraphicsPipelines) VKF(vkDestroyPipeline) \
   VKF(vkCreateDescriptorPool) VKF(vkDestroyDescriptorPool) \
   VKF(vkAllocateDescriptorSets) VKF(vkUpdateDescriptorSets) \
   VKF(vkCreateCommandPool) VKF(vkDestroyCommandPool) VKF(vkResetCommandPool) \
   VKF(vkAllocateCommandBuffers) VKF(vkBeginCommandBuffer) VKF(vkEndCommandBuffer) \
   VKF(vkCmdPipelineBarrier) VKF(vkCmdCopyBufferToImage) VKF(vkCmdCopyBuffer) VKF(vkCmdCopyImage) VKF(vkCmdBeginRenderPass) \
   VKF(vkCmdEndRenderPass) VKF(vkCmdBindPipeline) VKF(vkCmdBindVertexBuffers) \
   VKF(vkCmdBindIndexBuffer) VKF(vkCmdBindDescriptorSets) VKF(vkCmdSetViewport) \
   VKF(vkCmdSetScissor) VKF(vkCmdDrawIndexed) VKF(vkCmdDraw) VKF(vkQueueSubmit) \
   VKF(vkDeviceWaitIdle) VKF(vkCreateFence) VKF(vkDestroyFence) \
   VKF(vkGetFenceStatus) VKF(vkResetFences)

#define VKF(name) static PFN_##name q##name;
VKF_LIST
#undef VKF
static PFN_vkGetPhysicalDeviceMemoryProperties qvkGetPhysicalDeviceMemoryProperties;
static PFN_vkGetPhysicalDeviceFormatProperties qvkGetPhysicalDeviceFormatProperties;

#define VK_SLOTS      8
#define VK_UBO_STRIDE 256
#define VK_UBO_LIGHTS (HW_ST_COUNT * HW_VIEW_COUNT + 2)
#define VK_UBO_RANGE  512        /* what a light's block takes, and its stride */
#define VK_UBO_SIZE   (VK_UBO_LIGHTS * VK_UBO_STRIDE + HW_LIGHTS * VK_UBO_RANGE)
#define VK_STAGE_SIZE (8u * 1024u * 1024u)
#define VK_TEXBLOCK   (64u * 1024u * 1024u)
#define VK_SETS_PER_POOL 4096
#define VK_PIPE_MV    HW_ST_COUNT
#define VK_PIPE_ENC   (HW_ST_COUNT + 1)
/* what is drawn into, and with HDR what is handed over */
#define VK_SCENE_FORMAT (hw_hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM)
#define VK_HDR_FORMAT VK_FORMAT_A2B10G10R10_UNORM_PACK32

enum { GRAVE_IMAGE, GRAVE_VIEW, GRAVE_MEMORY, GRAVE_BUFFER, GRAVE_FRAMEBUFFER, GRAVE_DESC_POOL };

typedef struct vk_buf
{
   VkBuffer buf;
   VkDeviceMemory mem;
   void *map;
   VkDeviceSize size;
} vk_buf_t;

typedef struct vk_tex
{
   VkImage image;
   VkImageView view;
   VkDescriptorSet set;
   unsigned w, h;
   unsigned bytes;               /* of a texel */
   int uploaded;
} vk_tex_t;

typedef struct vk_stage
{
   vk_buf_t b;
   VkDeviceSize used;
   int state;              /* -1 free, -2 filling, -3 full, else the sync index it flew with */
} vk_stage_t;

typedef struct vk_copy
{
   unsigned tex;
   VkBuffer src;
   VkDeviceSize offset;
   unsigned y0, rows;
} vk_copy_t;

typedef struct vk_grave
{
   int type;
   uint64_t handle;
   unsigned frame;
} vk_grave_t;

typedef struct vk_target
{
   VkImage color, depth, mv, out;      /* out: with HDR, color encoded */
   VkDeviceMemory color_mem, depth_mem, mv_mem, out_mem;
   VkImageView color_view, depth_view, mv_view, out_view;
   VkFramebuffer fb, mv_fb, out_fb;
   VkDescriptorSet depth_set, color_set;
   unsigned w, h;
} vk_target_t;

typedef struct vk_slot
{
   int made;
   int flying;             /* submitted, and not yet seen finished */
   unsigned frame;         /* the frame it last flew with */
   VkFence fence;
   VkCommandPool pool;
   VkCommandBuffer cmd;
   vk_buf_t vb, ib, ubo;
   VkDescriptorSet ubo_set;
   VkDescriptorSet still_set[HW_STILLS];
   unsigned still_gen;     /* the stills its sets are of */
   vk_target_t target;
} vk_slot_t;

typedef struct vk_still
{
   VkImage image;
   VkDeviceMemory mem;
   VkImageView view;
} vk_still_t;

static struct
{
   const struct retro_hw_render_interface_vulkan *iface;
   VkDevice dev;
   VkPhysicalDeviceMemoryProperties mem_props;
   VkFormat depth_format;
   VkRenderPass pass, mv_pass, enc_pass;
   VkDescriptorSetLayout set_ubo, set_tex;
   VkPipelineLayout layout;
   VkPipeline pipe[HW_ST_COUNT + 2];
   VkSampler sampler[2][2];
   VkDescriptorPool fixed_pool;
   VkDescriptorPool *pools;
   unsigned num_pools, pool_cap, pool_used;
   vk_slot_t slot[VK_SLOTS];
   unsigned cur, nslots;
   unsigned shown;         /* the slot last handed over */
   unsigned cap_v, cap_i;
   vk_buf_t store;            /* vertices kept from frame to frame */
   vk_still_t still[HW_STILLS];
   unsigned still_w, still_h, still_gen;
   vk_tex_t *tex;
   unsigned ntex, tex_cap;
   VkDeviceMemory *blocks;
   unsigned num_blocks, block_cap;
   VkDeviceSize block_used, block_size;
   uint32_t block_type;
   vk_stage_t *stages;
   unsigned num_stages, stage_cap;
   int filling;
   vk_copy_t *copies;
   unsigned num_copies, copy_cap;
   vk_grave_t *graves;
   unsigned num_graves, grave_cap;
   unsigned frame;
   unsigned width, height;
   struct retro_vulkan_image image;
   struct retro_hw_upscaler_inputs inputs;
} vk;

extern const struct retro_hw_render_upscaler_interface *hw_upscaler;

/* --- small things ------------------------------------------------------ */

static void *vk_grow(void *p, unsigned *cap, unsigned need, size_t elem)
{
   if (need <= *cap)
      return p;
   *cap = need * 2 + 16;
   return realloc(p, elem * (size_t)*cap);
}

static void vk_bury(int type, uint64_t handle)
{
   if (!handle)
      return;
   vk.graves = (vk_grave_t *)vk_grow(vk.graves, &vk.grave_cap, vk.num_graves + 1, sizeof(vk_grave_t));
   vk.graves[vk.num_graves].type   = type;
   vk.graves[vk.num_graves].handle = handle;
   vk.graves[vk.num_graves].frame  = vk.frame;
   vk.num_graves++;
}

static void vk_grave_free(const vk_grave_t *g)
{
   switch (g->type)
   {
      case GRAVE_IMAGE:       qvkDestroyImage(vk.dev, (VkImage)g->handle, NULL); break;
      case GRAVE_VIEW:        qvkDestroyImageView(vk.dev, (VkImageView)g->handle, NULL); break;
      case GRAVE_MEMORY:      qvkFreeMemory(vk.dev, (VkDeviceMemory)g->handle, NULL); break;
      case GRAVE_BUFFER:      qvkDestroyBuffer(vk.dev, (VkBuffer)g->handle, NULL); break;
      case GRAVE_FRAMEBUFFER: qvkDestroyFramebuffer(vk.dev, (VkFramebuffer)g->handle, NULL); break;
      case GRAVE_DESC_POOL:   qvkDestroyDescriptorPool(vk.dev, (VkDescriptorPool)g->handle, NULL); break;
      default: break;
   }
}

/* Is the GPU still on a frame submitted no later than this one?  A slot's
 * fence is the only word on that: the frontend's sync index says nothing
 * when it skips frames. */
static int vk_flying_since(unsigned frame)
{
   unsigned i;
   for (i = 0; i < VK_SLOTS; i++)
   {
      vk_slot_t *s = &vk.slot[i];
      if (!s->made || !s->flying)
         continue;
      if (qvkGetFenceStatus(vk.dev, s->fence) == VK_SUCCESS)
         s->flying = 0;
      else if (s->frame <= frame)
         return 1;
   }
   return 0;
}

/* what was retired before every frame still on the GPU was recorded is
 * unused */
static void vk_graves_sweep(int all)
{
   unsigned i, n = 0;
   for (i = 0; i < vk.num_graves; i++)
   {
      if (all || !vk_flying_since(vk.graves[i].frame))
         vk_grave_free(&vk.graves[i]);
      else
         vk.graves[n++] = vk.graves[i];
   }
   vk.num_graves = n;
}

static int vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want, uint32_t *out)
{
   uint32_t i;
   for (i = 0; i < vk.mem_props.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (vk.mem_props.memoryTypes[i].propertyFlags & want) == want)
      {
         *out = i;
         return 1;
      }
   return 0;
}

/* mapped for the CPU to write, or, with `gpu`, the GPU's own */
static int vk_buf_make(vk_buf_t *b, VkDeviceSize size, VkBufferUsageFlags usage, int gpu)
{
   VkBufferCreateInfo bi;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo ai;

   memset(b, 0, sizeof(*b));
   memset(&bi, 0, sizeof(bi));
   bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   bi.size  = size;
   bi.usage = usage;
   if (qvkCreateBuffer(vk.dev, &bi, NULL, &b->buf) != VK_SUCCESS)
      return 0;
   qvkGetBufferMemoryRequirements(vk.dev, b->buf, &req);
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ai.allocationSize = req.size;
   if (!vk_mem_type(req.memoryTypeBits, gpu ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
            : VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
            &ai.memoryTypeIndex)
         || qvkAllocateMemory(vk.dev, &ai, NULL, &b->mem) != VK_SUCCESS)
      return 0;
   qvkBindBufferMemory(vk.dev, b->buf, b->mem, 0);
   b->size = size;
   if (gpu)
      return 1;
   if (qvkMapMemory(vk.dev, b->mem, 0, VK_WHOLE_SIZE, 0, &b->map) != VK_SUCCESS)
      return 0;
   return 1;
}

static void vk_buf_bury(vk_buf_t *b)
{
   vk_bury(GRAVE_BUFFER, (uint64_t)b->buf);
   vk_bury(GRAVE_MEMORY, (uint64_t)b->mem);
   memset(b, 0, sizeof(*b));
}

/* an image with memory of its own: the targets */
static int vk_image_make(VkImage *image, VkDeviceMemory *mem, VkImageView *view,
      VkFormat format, unsigned w, unsigned h, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
   VkImageCreateInfo ii;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo ai;
   VkImageViewCreateInfo vi;

   memset(&ii, 0, sizeof(ii));
   ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   ii.imageType = VK_IMAGE_TYPE_2D;
   ii.format = format;
   ii.extent.width = w; ii.extent.height = h; ii.extent.depth = 1;
   ii.mipLevels = 1; ii.arrayLayers = 1;
   ii.samples = VK_SAMPLE_COUNT_1_BIT;
   ii.tiling = VK_IMAGE_TILING_OPTIMAL;
   ii.usage = usage;
   if (qvkCreateImage(vk.dev, &ii, NULL, image) != VK_SUCCESS)
      return 0;
   qvkGetImageMemoryRequirements(vk.dev, *image, &req);
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ai.allocationSize = req.size;
   if (!vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &ai.memoryTypeIndex)
         && !vk_mem_type(req.memoryTypeBits, 0, &ai.memoryTypeIndex))
      return 0;
   if (qvkAllocateMemory(vk.dev, &ai, NULL, mem) != VK_SUCCESS)
      return 0;
   qvkBindImageMemory(vk.dev, *image, *mem, 0);
   memset(&vi, 0, sizeof(vi));
   vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   vi.image = *image;
   vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
   vi.format = format;
   vi.subresourceRange.aspectMask = aspect;
   vi.subresourceRange.levelCount = 1;
   vi.subresourceRange.layerCount = 1;
   return qvkCreateImageView(vk.dev, &vi, NULL, view) == VK_SUCCESS;
}

static VkDescriptorSet vk_set_alloc(VkDescriptorPool pool, VkDescriptorSetLayout layout)
{
   VkDescriptorSetAllocateInfo ai;
   VkDescriptorSet set = VK_NULL_HANDLE;
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   ai.descriptorPool = pool;
   ai.descriptorSetCount = 1;
   ai.pSetLayouts = &layout;
   if (qvkAllocateDescriptorSets(vk.dev, &ai, &set) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return set;
}

static void vk_set_image(VkDescriptorSet set, VkImageView view, VkSampler sampler, VkImageLayout layout)
{
   VkDescriptorImageInfo info;
   VkWriteDescriptorSet w;
   info.sampler = sampler;
   info.imageView = view;
   info.imageLayout = layout;
   memset(&w, 0, sizeof(w));
   w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
   w.dstSet = set;
   w.descriptorCount = 1;
   w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   w.pImageInfo = &info;
   qvkUpdateDescriptorSets(vk.dev, 1, &w, 0, NULL);
}

static VkDescriptorPool vk_pool_make(unsigned sets, VkDescriptorType type)
{
   VkDescriptorPoolCreateInfo pi;
   VkDescriptorPoolSize size;
   VkDescriptorPool pool = VK_NULL_HANDLE;
   size.type = type;
   size.descriptorCount = sets;
   memset(&pi, 0, sizeof(pi));
   pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   pi.maxSets = sets;
   pi.poolSizeCount = 1;
   pi.pPoolSizes = &size;
   qvkCreateDescriptorPool(vk.dev, &pi, NULL, &pool);
   return pool;
}

/* --- pipelines: all of them, at init ----------------------------------- */

static VkShaderModule vk_module(const unsigned char *code, size_t size)
{
   VkShaderModuleCreateInfo mi;
   VkShaderModule m = VK_NULL_HANDLE;
   uint32_t *words = (uint32_t *)malloc(size);
   if (!words)
      return VK_NULL_HANDLE;
   memcpy(words, code, size);
   memset(&mi, 0, sizeof(mi));
   mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   mi.codeSize = size;
   mi.pCode = words;
   qvkCreateShaderModule(vk.dev, &mi, NULL, &m);
   free(words);
   return m;
}

static int vk_pipeline(int which, VkShaderModule vs, VkShaderModule fs)
{
   VkPipelineShaderStageCreateInfo stages[2];
   VkVertexInputBindingDescription bind;
   VkVertexInputAttributeDescription attr[4];
   VkPipelineVertexInputStateCreateInfo vin;
   VkPipelineInputAssemblyStateCreateInfo ia;
   VkPipelineViewportStateCreateInfo vp;
   VkPipelineRasterizationStateCreateInfo rs;
   VkPipelineMultisampleStateCreateInfo ms;
   VkPipelineDepthStencilStateCreateInfo ds;
   VkPipelineColorBlendAttachmentState att;
   VkPipelineColorBlendStateCreateInfo cb;
   VkPipelineDynamicStateCreateInfo dyn;
   VkGraphicsPipelineCreateInfo pi;
   static const VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   int mv = which == VK_PIPE_MV || which == VK_PIPE_ENC;    /* the one triangle of screen.vert */
   int depth = !mv && which != HW_ST_SKYBG && which != HW_ST_2D;
   int write = which == HW_ST_SKYMASK || which == HW_ST_OPAQUE || which == HW_ST_MASKED;
   int added = which == HW_ST_ADD || which == HW_ST_LIGHT;
   int blend = which == HW_ST_TRANS || which == HW_ST_2D || added;

   memset(stages, 0, sizeof(stages));
   stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;   stages[0].module = vs; stages[0].pName = "main";
   stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = fs; stages[1].pName = "main";

   bind.binding = 0;
   bind.stride = sizeof(hw_vertex_t);
   bind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
   memset(attr, 0, sizeof(attr));
   attr[0].location = 0; attr[0].format = VK_FORMAT_R32G32B32_SFLOAT; attr[0].offset = offsetof(hw_vertex_t, x);
   attr[1].location = 1; attr[1].format = VK_FORMAT_R32G32_SFLOAT;    attr[1].offset = offsetof(hw_vertex_t, u);
   attr[2].location = 2; attr[2].format = VK_FORMAT_R8G8B8A8_UNORM;   attr[2].offset = offsetof(hw_vertex_t, r);
   attr[3].location = 3; attr[3].format = VK_FORMAT_R8G8B8A8_UNORM;   attr[3].offset = offsetof(hw_vertex_t, light);
   memset(&vin, 0, sizeof(vin));
   vin.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
   if (!mv)
   {
      vin.vertexBindingDescriptionCount = 1;
      vin.pVertexBindingDescriptions = &bind;
      vin.vertexAttributeDescriptionCount = 4;
      vin.pVertexAttributeDescriptions = attr;
   }
   memset(&ia, 0, sizeof(ia));
   ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
   ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
   memset(&vp, 0, sizeof(vp));
   vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
   vp.viewportCount = 1;
   vp.scissorCount = 1;
   memset(&rs, 0, sizeof(rs));
   rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
   rs.polygonMode = VK_POLYGON_MODE_FILL;
   rs.cullMode = VK_CULL_MODE_NONE;
   rs.lineWidth = 1.0f;
   memset(&ms, 0, sizeof(ms));
   ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
   ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
   memset(&ds, 0, sizeof(ds));
   ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
   ds.depthTestEnable  = depth ? VK_TRUE : VK_FALSE;
   ds.depthWriteEnable = write ? VK_TRUE : VK_FALSE;
   ds.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;
   memset(&att, 0, sizeof(att));
   att.colorWriteMask = which == HW_ST_SKYMASK ? 0 :
      (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT);
   if (blend)
   {
      att.blendEnable = VK_TRUE;
      att.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
      att.dstColorBlendFactor = added ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      att.colorBlendOp = VK_BLEND_OP_ADD;
      att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      att.alphaBlendOp = hw_hdr ? VK_BLEND_OP_MAX : VK_BLEND_OP_ADD;   /* what glows stays marked */
   }
   memset(&cb, 0, sizeof(cb));
   cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
   cb.attachmentCount = 1;
   cb.pAttachments = &att;
   memset(&dyn, 0, sizeof(dyn));
   dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
   dyn.dynamicStateCount = 2;
   dyn.pDynamicStates = dyn_states;
   memset(&pi, 0, sizeof(pi));
   pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
   pi.stageCount = 2;
   pi.pStages = stages;
   pi.pVertexInputState = &vin;
   pi.pInputAssemblyState = &ia;
   pi.pViewportState = &vp;
   pi.pRasterizationState = &rs;
   pi.pMultisampleState = &ms;
   pi.pDepthStencilState = &ds;
   pi.pColorBlendState = &cb;
   pi.pDynamicState = &dyn;
   pi.layout = vk.layout;
   pi.renderPass = which == VK_PIPE_ENC ? vk.enc_pass : mv ? vk.mv_pass : vk.pass;
   return qvkCreateGraphicsPipelines(vk.dev, VK_NULL_HANDLE, 1, &pi, NULL, &vk.pipe[which]) == VK_SUCCESS;
}

static int vk_passes(void)
{
   VkAttachmentDescription att[2];
   VkAttachmentReference color, depth;
   VkSubpassDescription sub;
   VkRenderPassCreateInfo rp;

   memset(att, 0, sizeof(att));
   att[0].format = VK_SCENE_FORMAT;
   att[0].samples = VK_SAMPLE_COUNT_1_BIT;
   att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
   att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
   att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   att[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   att[1] = att[0];
   att[1].format = vk.depth_format;
   att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
   color.attachment = 0; color.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   depth.attachment = 1; depth.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
   memset(&sub, 0, sizeof(sub));
   sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
   sub.colorAttachmentCount = 1;
   sub.pColorAttachments = &color;
   sub.pDepthStencilAttachment = &depth;
   memset(&rp, 0, sizeof(rp));
   rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   rp.attachmentCount = 2;
   rp.pAttachments = att;
   rp.subpassCount = 1;
   rp.pSubpasses = &sub;
   if (qvkCreateRenderPass(vk.dev, &rp, NULL, &vk.pass) != VK_SUCCESS)
      return 0;
   att[0].format = VK_FORMAT_R16G16_SFLOAT;
   sub.pDepthStencilAttachment = NULL;
   rp.attachmentCount = 1;
   if (qvkCreateRenderPass(vk.dev, &rp, NULL, &vk.mv_pass) != VK_SUCCESS)
      return 0;
   if (!hw_hdr)
      return 1;
   att[0].format = VK_HDR_FORMAT;
   att[0].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;      /* all of it is written */
   return qvkCreateRenderPass(vk.dev, &rp, NULL, &vk.enc_pass) == VK_SUCCESS;
}

/* --- per sync index ---------------------------------------------------- */

static void vk_target_bury(vk_target_t *t)
{
   vk_bury(GRAVE_FRAMEBUFFER, (uint64_t)t->fb);
   vk_bury(GRAVE_FRAMEBUFFER, (uint64_t)t->mv_fb);
   vk_bury(GRAVE_FRAMEBUFFER, (uint64_t)t->out_fb);
   vk_bury(GRAVE_VIEW, (uint64_t)t->out_view);
   vk_bury(GRAVE_IMAGE, (uint64_t)t->out);
   vk_bury(GRAVE_MEMORY, (uint64_t)t->out_mem);
   vk_bury(GRAVE_VIEW, (uint64_t)t->color_view);
   vk_bury(GRAVE_VIEW, (uint64_t)t->depth_view);
   vk_bury(GRAVE_VIEW, (uint64_t)t->mv_view);
   vk_bury(GRAVE_IMAGE, (uint64_t)t->color);
   vk_bury(GRAVE_IMAGE, (uint64_t)t->depth);
   vk_bury(GRAVE_IMAGE, (uint64_t)t->mv);
   vk_bury(GRAVE_MEMORY, (uint64_t)t->color_mem);
   vk_bury(GRAVE_MEMORY, (uint64_t)t->depth_mem);
   vk_bury(GRAVE_MEMORY, (uint64_t)t->mv_mem);
   /* the sets stay: they are rewritten for the next target */
   t->fb = t->mv_fb = t->out_fb = VK_NULL_HANDLE;
   t->color = t->depth = t->mv = t->out = VK_NULL_HANDLE;
   t->color_view = t->depth_view = t->mv_view = t->out_view = VK_NULL_HANDLE;
   t->color_mem = t->depth_mem = t->mv_mem = t->out_mem = VK_NULL_HANDLE;
   t->w = t->h = 0;
}

/* the frame's size changed: an event */
static int vk_target_make(vk_target_t *t, unsigned w, unsigned h)
{
   VkFramebufferCreateInfo fi;
   VkImageView views[2];

   vk_target_bury(t);
   if (!vk_image_make(&t->color, &t->color_mem, &t->color_view, VK_SCENE_FORMAT, w, h,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT)
         || !vk_image_make(&t->depth, &t->depth_mem, &t->depth_view, vk.depth_format, w, h,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT)
         || !vk_image_make(&t->mv, &t->mv_mem, &t->mv_view, VK_FORMAT_R16G16_SFLOAT, w, h,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT))
      return 0;
   views[0] = t->color_view;
   views[1] = t->depth_view;
   memset(&fi, 0, sizeof(fi));
   fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   fi.renderPass = vk.pass;
   fi.attachmentCount = 2;
   fi.pAttachments = views;
   fi.width = w; fi.height = h; fi.layers = 1;
   if (qvkCreateFramebuffer(vk.dev, &fi, NULL, &t->fb) != VK_SUCCESS)
      return 0;
   fi.renderPass = vk.mv_pass;
   fi.attachmentCount = 1;
   fi.pAttachments = &t->mv_view;
   if (qvkCreateFramebuffer(vk.dev, &fi, NULL, &t->mv_fb) != VK_SUCCESS)
      return 0;
   if (!t->depth_set)
      t->depth_set = vk_set_alloc(vk.fixed_pool, vk.set_tex);
   vk_set_image(t->depth_set, t->depth_view, vk.sampler[0][0],
         VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
   if (hw_hdr)
   {
      if (!vk_image_make(&t->out, &t->out_mem, &t->out_view, VK_HDR_FORMAT, w, h,
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
               VK_IMAGE_ASPECT_COLOR_BIT))
         return 0;
      fi.renderPass = vk.enc_pass;
      fi.pAttachments = &t->out_view;
      if (qvkCreateFramebuffer(vk.dev, &fi, NULL, &t->out_fb) != VK_SUCCESS)
         return 0;
      if (!t->color_set)
         t->color_set = vk_set_alloc(vk.fixed_pool, vk.set_tex);
      vk_set_image(t->color_set, t->color_view, vk.sampler[0][0],
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   }
   t->w = w;
   t->h = h;
   return 1;
}

static int vk_slot_streams(vk_slot_t *s)
{
   if (s->vb.buf) vk_buf_bury(&s->vb);
   if (s->ib.buf) vk_buf_bury(&s->ib);
   return vk_buf_make(&s->vb, (VkDeviceSize)vk.cap_v * sizeof(hw_vertex_t),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0)
       && vk_buf_make(&s->ib, (VkDeviceSize)vk.cap_i * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, 0);
}

static int vk_slot_make(vk_slot_t *s)
{
   VkCommandPoolCreateInfo pi;
   VkCommandBufferAllocateInfo ai;
   VkDescriptorBufferInfo bi;
   VkWriteDescriptorSet w;
   VkFenceCreateInfo fi;

   memset(&fi, 0, sizeof(fi));
   fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   if (qvkCreateFence(vk.dev, &fi, NULL, &s->fence) != VK_SUCCESS)
      return 0;
   memset(&pi, 0, sizeof(pi));
   pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pi.queueFamilyIndex = vk.iface->queue_index;
   if (qvkCreateCommandPool(vk.dev, &pi, NULL, &s->pool) != VK_SUCCESS)
      return 0;
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   ai.commandPool = s->pool;
   ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   ai.commandBufferCount = 1;
   if (qvkAllocateCommandBuffers(vk.dev, &ai, &s->cmd) != VK_SUCCESS)
      return 0;
   if (!vk_buf_make(&s->ubo, VK_UBO_SIZE, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 0))
      return 0;
   s->ubo_set = vk_set_alloc(vk.fixed_pool, vk.set_ubo);
   bi.buffer = s->ubo.buf;
   bi.offset = 0;
   bi.range  = VK_UBO_RANGE;
   memset(&w, 0, sizeof(w));
   w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
   w.dstSet = s->ubo_set;
   w.descriptorCount = 1;
   w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
   w.pBufferInfo = &bi;
   qvkUpdateDescriptorSets(vk.dev, 1, &w, 0, NULL);
   if (vk.cap_v && !vk_slot_streams(s))
      return 0;
   s->made = 1;
   return 1;
}

/* --- init -------------------------------------------------------------- */

static int vk_fetch_iface(void)
{
   const struct retro_hw_render_interface_vulkan *iface = NULL;
   if (!hw_environ || !hw_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &iface) || !iface)
      return 0;
   if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN || iface->interface_version < 5)
      return 0;
   vk.iface = iface;
   return 1;
}

static int vk_init(void)
{
   VkDescriptorSetLayoutBinding b;
   VkDescriptorSetLayoutCreateInfo li;
   VkPipelineLayoutCreateInfo pl;
   VkDescriptorSetLayout sets[3];
   VkDescriptorPoolCreateInfo dpi;
   VkDescriptorPoolSize sizes[2];
   VkShaderModule wv, wf, sv, mf, lv, lf, ef = VK_NULL_HANDLE;
   VkFormatProperties fp;
   static const VkFormat depth_formats[3] =
      { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D16_UNORM };
   uint32_t mask;
   int i, j, ok = 1;

   memset(&vk, 0, sizeof(vk));
   vk.filling = -1;
   if (!vk_fetch_iface())
      return 0;
   vk.dev = vk.iface->device;
#define VKF(name) q##name = (PFN_##name)vk.iface->get_device_proc_addr(vk.dev, #name); if (!q##name) return 0;
   VKF_LIST
#undef VKF
   qvkGetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)
      vk.iface->get_instance_proc_addr(vk.iface->instance, "vkGetPhysicalDeviceMemoryProperties");
   qvkGetPhysicalDeviceFormatProperties = (PFN_vkGetPhysicalDeviceFormatProperties)
      vk.iface->get_instance_proc_addr(vk.iface->instance, "vkGetPhysicalDeviceFormatProperties");
   if (!qvkGetPhysicalDeviceMemoryProperties || !qvkGetPhysicalDeviceFormatProperties)
      return 0;
   qvkGetPhysicalDeviceMemoryProperties(vk.iface->gpu, &vk.mem_props);
   for (i = 0; i < 3 && !vk.depth_format; i++)
   {
      qvkGetPhysicalDeviceFormatProperties(vk.iface->gpu, depth_formats[i], &fp);
      if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
            && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
         vk.depth_format = depth_formats[i];
   }
   if (!vk.depth_format)
      return 0;

   memset(&b, 0, sizeof(b));
   b.descriptorCount = 1;
   b.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
   b.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
   memset(&li, 0, sizeof(li));
   li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   li.bindingCount = 1;
   li.pBindings = &b;
   if (qvkCreateDescriptorSetLayout(vk.dev, &li, NULL, &vk.set_ubo) != VK_SUCCESS)
      return 0;
   b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
   if (qvkCreateDescriptorSetLayout(vk.dev, &li, NULL, &vk.set_tex) != VK_SUCCESS)
      return 0;
   sets[0] = vk.set_ubo;
   sets[1] = sets[2] = vk.set_tex;     /* the light table has a set of its own */
   memset(&pl, 0, sizeof(pl));
   pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   pl.setLayoutCount = 3;
   pl.pSetLayouts = sets;
   if (qvkCreatePipelineLayout(vk.dev, &pl, NULL, &vk.layout) != VK_SUCCESS)
      return 0;

   for (i = 0; i < 2; i++)
      for (j = 0; j < 2; j++)
      {
         VkSamplerCreateInfo si;
         memset(&si, 0, sizeof(si));
         si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
         si.magFilter = si.minFilter = i ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
         si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
         si.addressModeU = si.addressModeV = si.addressModeW =
            j ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
         if (qvkCreateSampler(vk.dev, &si, NULL, &vk.sampler[i][j]) != VK_SUCCESS)
            return 0;
      }

   sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; sizes[0].descriptorCount = VK_SLOTS;
   sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; sizes[1].descriptorCount = VK_SLOTS * (2 + HW_STILLS);
   memset(&dpi, 0, sizeof(dpi));
   dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   dpi.maxSets = VK_SLOTS * (3 + HW_STILLS);
   dpi.poolSizeCount = 2;
   dpi.pPoolSizes = sizes;
   if (qvkCreateDescriptorPool(vk.dev, &dpi, NULL, &vk.fixed_pool) != VK_SUCCESS)
      return 0;

   if (!vk_passes())
      return 0;
   wv = vk_module(spirv_world_vert, sizeof(spirv_world_vert));
   wf = hw_hdr ? vk_module(spirv_world_hdr_frag, sizeof(spirv_world_hdr_frag))
      : vk_module(spirv_world_frag, sizeof(spirv_world_frag));
   sv = vk_module(spirv_screen_vert, sizeof(spirv_screen_vert));
   mf = vk_module(spirv_mv_frag, sizeof(spirv_mv_frag));
   lv = vk_module(spirv_light_vert, sizeof(spirv_light_vert));
   lf = vk_module(spirv_light_frag, sizeof(spirv_light_frag));
   if (hw_hdr)
      ef = vk_module(spirv_encode_frag, sizeof(spirv_encode_frag));
   if (!wv || !wf || !sv || !mf || !lv || !lf || (hw_hdr && !ef))
      ok = 0;
   for (i = 0; ok && i < HW_ST_COUNT; i++)
      ok = i == HW_ST_LIGHT ? vk_pipeline(i, lv, lf) : vk_pipeline(i, wv, wf);
   if (ok)
      ok = vk_pipeline(VK_PIPE_MV, sv, mf);
   if (ok && hw_hdr)
      ok = vk_pipeline(VK_PIPE_ENC, sv, ef);
   if (ef) qvkDestroyShaderModule(vk.dev, ef, NULL);
   if (lv) qvkDestroyShaderModule(vk.dev, lv, NULL);
   if (lf) qvkDestroyShaderModule(vk.dev, lf, NULL);
   if (wv) qvkDestroyShaderModule(vk.dev, wv, NULL);
   if (wf) qvkDestroyShaderModule(vk.dev, wf, NULL);
   if (sv) qvkDestroyShaderModule(vk.dev, sv, NULL);
   if (mf) qvkDestroyShaderModule(vk.dev, mf, NULL);
   if (!ok)
      return 0;

   /* one frame's worth more than the frontend has sync indices: the one
    * whose image the frontend holds is never the one recorded into */
   mask = vk.iface->get_sync_index_mask(vk.iface->handle);
   vk.nslots = 1;
   for (i = 0; i < 32; i++)
      if (mask & (1u << i))
         vk.nslots++;
   if (vk.nslots < 3)
      vk.nslots = 3;
   if (vk.nslots > VK_SLOTS)
      vk.nslots = VK_SLOTS;
   for (i = 0; i < (int)vk.nslots; i++)
      if (!vk_slot_make(&vk.slot[i]))
         return 0;
   hw_log("prboom: Vulkan renderer, %u frame slots, depth format %d\n", vk.nslots, (int)vk.depth_format);
   return 1;
}

static void vk_tex_reset(void)
{
   unsigned i;
   for (i = 0; i < vk.ntex; i++)
   {
      vk_bury(GRAVE_VIEW, (uint64_t)vk.tex[i].view);
      vk_bury(GRAVE_IMAGE, (uint64_t)vk.tex[i].image);
   }
   for (i = 0; i < vk.num_blocks; i++)
      vk_bury(GRAVE_MEMORY, (uint64_t)vk.blocks[i]);
   for (i = 0; i < vk.num_pools; i++)
      vk_bury(GRAVE_DESC_POOL, (uint64_t)vk.pools[i]);
   vk.ntex = 0;
   vk.num_blocks = 0;
   vk.num_pools = 0;
   vk.pool_used = 0;
   vk.block_used = vk.block_size = 0;
   vk.num_copies = 0;
}

static void vk_stills_bury(void)
{
   int i;
   for (i = 0; i < HW_STILLS; i++)
   {
      if (vk.still[i].view)  vk_bury(GRAVE_VIEW, (uint64_t)vk.still[i].view);
      if (vk.still[i].image) vk_bury(GRAVE_IMAGE, (uint64_t)vk.still[i].image);
      if (vk.still[i].mem)   vk_bury(GRAVE_MEMORY, (uint64_t)vk.still[i].mem);
   }
   memset(vk.still, 0, sizeof(vk.still));
}

static void vk_deinit(void)
{
   unsigned i, j;
   if (!vk.dev)
      return;
   /* teardown is the one place the GPU is waited for */
   if (vk.iface)
      vk.iface->lock_queue(vk.iface->handle);
   qvkDeviceWaitIdle(vk.dev);
   if (vk.iface)
      vk.iface->unlock_queue(vk.iface->handle);
   vk_tex_reset();
   vk_buf_bury(&vk.store);
   vk_stills_bury();
   for (i = 0; i < VK_SLOTS; i++)
   {
      vk_slot_t *s = &vk.slot[i];
      if (!s->made)
         continue;
      vk_target_bury(&s->target);
      vk_buf_bury(&s->vb);
      vk_buf_bury(&s->ib);
      vk_buf_bury(&s->ubo);
      qvkDestroyCommandPool(vk.dev, s->pool, NULL);
      qvkDestroyFence(vk.dev, s->fence, NULL);
   }
   for (i = 0; i < vk.num_stages; i++)
      vk_buf_bury(&vk.stages[i].b);
   vk_graves_sweep(1);
   for (i = 0; i <= VK_PIPE_ENC; i++)
      if (vk.pipe[i])
         qvkDestroyPipeline(vk.dev, vk.pipe[i], NULL);
   for (i = 0; i < 2; i++)
      for (j = 0; j < 2; j++)
         if (vk.sampler[i][j])
            qvkDestroySampler(vk.dev, vk.sampler[i][j], NULL);
   if (vk.fixed_pool) qvkDestroyDescriptorPool(vk.dev, vk.fixed_pool, NULL);
   if (vk.layout)     qvkDestroyPipelineLayout(vk.dev, vk.layout, NULL);
   if (vk.set_ubo)    qvkDestroyDescriptorSetLayout(vk.dev, vk.set_ubo, NULL);
   if (vk.set_tex)    qvkDestroyDescriptorSetLayout(vk.dev, vk.set_tex, NULL);
   if (vk.pass)       qvkDestroyRenderPass(vk.dev, vk.pass, NULL);
   if (vk.mv_pass)    qvkDestroyRenderPass(vk.dev, vk.mv_pass, NULL);
   if (vk.enc_pass)   qvkDestroyRenderPass(vk.dev, vk.enc_pass, NULL);
   free(vk.tex); free(vk.blocks); free(vk.pools); free(vk.stages);
   free(vk.copies); free(vk.graves);
   memset(&vk, 0, sizeof(vk));
}

/* --- textures ---------------------------------------------------------- */

/* staging memory for pixels on their way to an image; a block flies with
 * the frame that copies from it and is free when that frame's sync index
 * comes round again */
static void *vk_stage_alloc(VkDeviceSize size, VkBuffer *buf, VkDeviceSize *offset)
{
   vk_stage_t *st = vk.filling >= 0 ? &vk.stages[vk.filling] : NULL;
   unsigned i;

   if (!st || st->used + size > st->b.size)
   {
      if (st)
         st->state = -3;
      st = NULL;
      for (i = 0; i < vk.num_stages && !st; i++)
         if (vk.stages[i].state == -1 && vk.stages[i].b.size >= size)
            st = &vk.stages[i];
      if (!st)
      {
         vk.stages = (vk_stage_t *)vk_grow(vk.stages, &vk.stage_cap, vk.num_stages + 1, sizeof(vk_stage_t));
         st = &vk.stages[vk.num_stages];
         if (!vk_buf_make(&st->b, size > VK_STAGE_SIZE ? size : VK_STAGE_SIZE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0))
            return NULL;
         vk.num_stages++;
      }
      st->used  = 0;
      st->state = -2;
      vk.filling = (int)(st - vk.stages);
   }
   *buf    = st->b.buf;
   *offset = st->used;
   st->used += (size + 15) & ~(VkDeviceSize)15;
   return (char *)st->b.map + *offset;
}

static void vk_queue_copy(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   vk_tex_t *t = &vk.tex[tex - 1];
   VkBuffer buf;
   VkDeviceSize off;
   void *dst;
   if (y0 >= t->h || rows > t->h - y0)
      return;
   dst = vk_stage_alloc((VkDeviceSize)t->w * rows * t->bytes, &buf, &off);
   if (!dst)
      return;
   memcpy(dst, rgba, (size_t)t->w * rows * t->bytes);
   vk.copies = (vk_copy_t *)vk_grow(vk.copies, &vk.copy_cap, vk.num_copies + 1, sizeof(vk_copy_t));
   vk.copies[vk.num_copies].tex    = tex;
   vk.copies[vk.num_copies].src    = buf;
   vk.copies[vk.num_copies].offset = off;
   vk.copies[vk.num_copies].y0     = y0;
   vk.copies[vk.num_copies].rows   = rows;
   vk.num_copies++;
}

static unsigned vk_tex_create(unsigned w, unsigned h, const unsigned char *rgba, unsigned flags)
{
   VkImageCreateInfo ii;
   VkImageViewCreateInfo vi;
   VkMemoryRequirements req;
   VkDeviceSize at;
   vk_tex_t *t;

   vk.tex = (vk_tex_t *)vk_grow(vk.tex, &vk.tex_cap, vk.ntex + 1, sizeof(vk_tex_t));
   if (!vk.tex)
      return 0;
   t = &vk.tex[vk.ntex];
   memset(t, 0, sizeof(*t));
   t->w = w;
   t->h = h;
   t->bytes = flags & HW_TEX_PAIRS ? 2 : 4;
   memset(&ii, 0, sizeof(ii));
   ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   ii.imageType = VK_IMAGE_TYPE_2D;
   ii.format = flags & HW_TEX_PAIRS ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
   ii.extent.width = w; ii.extent.height = h; ii.extent.depth = 1;
   ii.mipLevels = 1; ii.arrayLayers = 1;
   ii.samples = VK_SAMPLE_COUNT_1_BIT;
   ii.tiling = VK_IMAGE_TILING_OPTIMAL;
   ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   if (qvkCreateImage(vk.dev, &ii, NULL, &t->image) != VK_SUCCESS)
      return 0;
   qvkGetImageMemoryRequirements(vk.dev, t->image, &req);
   /* a piece of a block shared by many textures */
   at = (vk.block_used + req.alignment - 1) & ~(req.alignment - 1);
   if (!vk.num_blocks || at + req.size > vk.block_size || !(req.memoryTypeBits & (1u << vk.block_type)))
   {
      VkMemoryAllocateInfo ai;
      VkDeviceMemory mem;
      memset(&ai, 0, sizeof(ai));
      ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      ai.allocationSize = req.size > VK_TEXBLOCK ? req.size : VK_TEXBLOCK;
      if (!vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &ai.memoryTypeIndex)
            && !vk_mem_type(req.memoryTypeBits, 0, &ai.memoryTypeIndex))
         return 0;
      if (qvkAllocateMemory(vk.dev, &ai, NULL, &mem) != VK_SUCCESS)
      {
         /* a smaller block where the big one does not fit */
         ai.allocationSize = req.size;
         if (qvkAllocateMemory(vk.dev, &ai, NULL, &mem) != VK_SUCCESS)
            return 0;
      }
      vk.blocks = (VkDeviceMemory *)vk_grow(vk.blocks, &vk.block_cap, vk.num_blocks + 1, sizeof(VkDeviceMemory));
      vk.blocks[vk.num_blocks++] = mem;
      vk.block_size = ai.allocationSize;
      vk.block_type = ai.memoryTypeIndex;
      at = 0;
   }
   qvkBindImageMemory(vk.dev, t->image, vk.blocks[vk.num_blocks - 1], at);
   vk.block_used = at + req.size;

   memset(&vi, 0, sizeof(vi));
   vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   vi.image = t->image;
   vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
   vi.format = ii.format;
   if (flags & HW_TEX_PAIRS)
   {
      vi.components.r = vi.components.g = vi.components.b = VK_COMPONENT_SWIZZLE_R;
      vi.components.a = VK_COMPONENT_SWIZZLE_G;
   }
   vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   vi.subresourceRange.levelCount = 1;
   vi.subresourceRange.layerCount = 1;
   if (qvkCreateImageView(vk.dev, &vi, NULL, &t->view) != VK_SUCCESS)
      return 0;

   if (!vk.num_pools || vk.pool_used == VK_SETS_PER_POOL)
   {
      vk.pools = (VkDescriptorPool *)vk_grow(vk.pools, &vk.pool_cap, vk.num_pools + 1, sizeof(VkDescriptorPool));
      vk.pools[vk.num_pools] = vk_pool_make(VK_SETS_PER_POOL, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
      if (!vk.pools[vk.num_pools])
         return 0;
      vk.num_pools++;
      vk.pool_used = 0;
   }
   t->set = vk_set_alloc(vk.pools[vk.num_pools - 1], vk.set_tex);
   vk.pool_used++;
   if (!t->set)
      return 0;
   vk_set_image(t->set, t->view,
         vk.sampler[(flags & HW_TEX_LINEAR) ? 1 : 0][(flags & HW_TEX_REPEAT) ? 1 : 0],
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   vk.ntex++;
   if (rgba)
      vk_queue_copy(vk.ntex, rgba, 0, h);
   return vk.ntex;
}

static void vk_tex_update(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   if (tex && tex <= vk.ntex)
      vk_queue_copy(tex, rgba, y0, rows);
}

static int vk_set_capacity(unsigned nv, unsigned ni, unsigned ns)
{
   unsigned i;
   if (vk.store.buf)
      vk_buf_bury(&vk.store);
   if (ns && !vk_buf_make(&vk.store, (VkDeviceSize)ns * sizeof(hw_vertex_t),
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 1))
      return 0;
   vk.cap_v = nv;
   vk.cap_i = ni;
   for (i = 0; i < VK_SLOTS; i++)
      if (vk.slot[i].made && !vk_slot_streams(&vk.slot[i]))
         return 0;
   return 1;
}

static int vk_set_stills(unsigned w, unsigned h)
{
   int i;
   vk_stills_bury();
   vk.still_gen++;
   vk.still_w = w;
   vk.still_h = h;
   for (i = 0; i < HW_STILLS; i++)
      if (!vk_image_make(&vk.still[i].image, &vk.still[i].mem, &vk.still[i].view,
               VK_SCENE_FORMAT, w, h,
               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
               VK_IMAGE_ASPECT_COLOR_BIT))
      {
         vk_stills_bury();
         return 0;
      }
   return 1;
}

/* --- the frame --------------------------------------------------------- */

static int vk_frame_begin(unsigned width, unsigned height,
      hw_vertex_t **vertices, unsigned **indices)
{
   vk_slot_t *s;
   unsigned i;

   if (!vk_fetch_iface())
      return 0;
   /* The frame is recorded into a slot the GPU has finished with, by
    * its fence.  The frontend's sync index does not say: it stands still
    * while the frontend skips frames, as in fast-forward.  The slot last
    * handed over is left alone; with every other one still on the GPU
    * the frame is not drawn, and nothing is waited for. */
   s = NULL;
   for (i = 1; i < vk.nslots && !s; i++)
   {
      vk_slot_t *t = &vk.slot[(vk.cur + i) % vk.nslots];
      if (t != &vk.slot[vk.shown] && (!t->flying || qvkGetFenceStatus(vk.dev, t->fence) == VK_SUCCESS))
         s = t;
   }
   if (!s)
      return 0;
   vk.cur = (unsigned)(s - vk.slot);
   s->flying = 0;
   vk.frame++;
   vk_graves_sweep(0);
   /* staging that flew with this index's last frame is free again */
   for (i = 0; i < vk.num_stages; i++)
      if (vk.stages[i].state == (int)vk.cur)
         vk.stages[i].state = -1;
   if (s->target.w != width || s->target.h != height)
      if (!vk_target_make(&s->target, width, height))
         return 0;
   /* the slot is off the GPU, and so are its sets */
   if (s->still_gen != vk.still_gen && vk.still[0].image)
   {
      for (i = 0; i < HW_STILLS; i++)
      {
         if (!s->still_set[i])
            s->still_set[i] = vk_set_alloc(vk.fixed_pool, vk.set_tex);
         vk_set_image(s->still_set[i], vk.still[i].view, vk.sampler[0][0],
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      }
      s->still_gen = vk.still_gen;
   }
   vk.width  = width;
   vk.height = height;
   *vertices = (hw_vertex_t *)s->vb.map;
   *indices  = (unsigned *)s->ib.map;
   return s->vb.map && s->ib.map;
}

static void vk_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
      VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags sstage, VkPipelineStageFlags dstage)
{
   VkImageMemoryBarrier b;
   memset(&b, 0, sizeof(b));
   b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   b.srcAccessMask = src;
   b.dstAccessMask = dst;
   b.oldLayout = from;
   b.newLayout = to;
   b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.image = image;
   b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   b.subresourceRange.levelCount = 1;
   b.subresourceRange.layerCount = 1;
   qvkCmdPipelineBarrier(cmd, sstage, dstage, 0, 0, NULL, 0, NULL, 1, &b);
}

static float vk_alpha_ref(int state)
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

/* What the frame leaves in the store.  The frames before it on the
 * queue have read the store once the first barrier is past, and those
 * after it read what is written here. */
static void vk_store_copies(VkCommandBuffer cmd, VkBuffer from, const hw_keep_t *k, unsigned n)
{
   VkBufferMemoryBarrier b;
   VkBufferCopy r[64];
   memset(&b, 0, sizeof(b));
   b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
   b.srcAccessMask = 0;
   b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.buffer = vk.store.buf;
   b.size   = VK_WHOLE_SIZE;
   qvkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
         0, 0, NULL, 1, &b, 0, NULL);
   while (n)
   {
      unsigned i, m = n < 64 ? n : 64;
      for (i = 0; i < m; i++)
      {
         r[i].srcOffset = (VkDeviceSize)k[i].from  * sizeof(hw_vertex_t);
         r[i].dstOffset = (VkDeviceSize)k[i].to    * sizeof(hw_vertex_t);
         r[i].size      = (VkDeviceSize)k[i].count * sizeof(hw_vertex_t);
      }
      qvkCmdCopyBuffer(cmd, from, vk.store.buf, m, r);
      k += m;
      n -= m;
   }
   b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   b.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
   qvkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT,
         0, 0, NULL, 1, &b, 0, NULL);
}

/* the frame as it is into a still: frames before it that drew the still
 * are done with it first, and what comes after sees it */
static void vk_still_copy(VkCommandBuffer cmd, VkImage from, VkImage to, unsigned w, unsigned h)
{
   VkImageCopy r;
   vk_barrier(cmd, from, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT);
   vk_barrier(cmd, to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         0, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
   memset(&r, 0, sizeof(r));
   r.srcSubresource.aspectMask = r.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   r.srcSubresource.layerCount = r.dstSubresource.layerCount = 1;
   r.extent.width = w; r.extent.height = h; r.extent.depth = 1;
   qvkCmdCopyImage(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
   vk_barrier(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         0, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   vk_barrier(cmd, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

static void vk_frame_end(const hw_frame_t *f)
{
   vk_slot_t *s = &vk.slot[vk.cur];
   VkCommandBuffer cmd = s->cmd;
   VkCommandBufferBeginInfo bi;
   VkRenderPassBeginInfo rp;
   VkClearValue clear[2];
   VkViewport vp;
   VkRect2D sc;
   VkDeviceSize zero = 0;
   VkSubmitInfo si;
   unsigned i;
   int last_state = -1, last_view = -1, last_store = 0, last_light = 0, done;
   unsigned last_tex = 0;
   int st, view;

   qvkResetCommandPool(vk.dev, s->pool, 0);
   memset(&bi, 0, sizeof(bi));
   bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   qvkBeginCommandBuffer(cmd, &bi);

   /* pixels on their way to images */
   for (i = 0; i < vk.num_copies; i++)
   {
      vk_tex_t *t = &vk.tex[vk.copies[i].tex - 1];
      VkBufferImageCopy region;
      if (vk.copies[i].tex > vk.ntex)
         continue;
      vk_barrier(cmd, t->image,
            t->uploaded ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            t->uploaded ? VK_ACCESS_SHADER_READ_BIT : 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            t->uploaded ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
      memset(&region, 0, sizeof(region));
      region.bufferOffset = vk.copies[i].offset;
      region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      region.imageSubresource.layerCount = 1;
      region.imageOffset.y = (int32_t)vk.copies[i].y0;
      region.imageExtent.width = t->w; region.imageExtent.height = vk.copies[i].rows; region.imageExtent.depth = 1;
      qvkCmdCopyBufferToImage(cmd, vk.copies[i].src, t->image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      vk_barrier(cmd, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
      t->uploaded = 1;
   }
   vk.num_copies = 0;
   /* the staging those copies read flies with this frame */
   for (i = 0; i < vk.num_stages; i++)
      if (vk.stages[i].state == -2 || vk.stages[i].state == -3)
         vk.stages[i].state = (int)vk.cur;
   vk.filling = -1;

   if (f->take_shown && vk.still[0].image)
   {
      const vk_target_t *t = &vk.slot[vk.shown].target;
      if (t->w == vk.still_w && t->h == vk.still_h)
         vk_still_copy(cmd, t->color, vk.still[0].image, t->w, t->h);
   }

   /* a uniform block per state and view */
   for (st = 0; st < HW_ST_COUNT; st++)
      for (view = 0; view < HW_VIEW_COUNT; view++)
      {
         float *blk;
         if (!(f->views & (1u << view)))
            continue;
         blk = (float *)((char *)s->ubo.map + (st * HW_VIEW_COUNT + view) * VK_UBO_STRIDE);
         memcpy(blk, f->mvp[view], sizeof(float) * 16);
         memcpy(blk + 16, f->lightplane[view], sizeof(float) * 4);
         blk[20] = vk_alpha_ref(st);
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
      blk = (float *)((char *)s->ubo.map + VK_UBO_LIGHTS * VK_UBO_STRIDE + b->light * VK_UBO_RANGE);
      memcpy(blk, f->mvp[b->view], sizeof(float) * 16);
      memcpy(blk + 16, f->lightplane[b->view], sizeof(float) * 4);
      blk[20] = 0.0f;
      HW_FRAME_LIGHT(f, b->state, b->view, blk + 21);
      memcpy(blk + 24, &f->lights[b->light], sizeof(hw_light_t));
   }

   memset(clear, 0, sizeof(clear));
   clear[0].color.float32[3] = 1.0f;
   clear[1].depthStencil.depth = 1.0f;
   memset(&rp, 0, sizeof(rp));
   rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rp.renderPass = vk.pass;
   rp.framebuffer = s->target.fb;
   rp.renderArea.extent.width = f->width;
   rp.renderArea.extent.height = f->height;
   rp.clearValueCount = 2;
   rp.pClearValues = clear;
   qvkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   sc.offset.x = sc.offset.y = 0;
   sc.extent.width = f->width;
   sc.extent.height = f->height;
   qvkCmdSetScissor(cmd, 0, 1, &sc);
   qvkCmdBindVertexBuffers(cmd, 0, 1, &s->vb.buf, &zero);
   qvkCmdBindIndexBuffer(cmd, s->ib.buf, 0, VK_INDEX_TYPE_UINT32);
   vp.minDepth = 0.0f;
   vp.maxDepth = 1.0f;
   i = f->map && f->map <= vk.ntex ? f->map : 1;
   if (vk.ntex)
      qvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, 2, 1,
            &vk.tex[i - 1].set, 0, NULL);

   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      if (b->state != last_state || b->view != last_view || b->light != last_light)
      {
         uint32_t off = (uint32_t)(b->state == HW_ST_LIGHT
                  ? VK_UBO_LIGHTS * VK_UBO_STRIDE + b->light * VK_UBO_RANGE
                  : (b->state * HW_VIEW_COUNT + b->view) * VK_UBO_STRIDE);
         if (b->view != last_view)
         {
            if (b->view != HW_VIEW_2D)
            {
               vp.x = (float)f->vp_x; vp.y = (float)f->vp_y;
               vp.width = (float)f->vp_w; vp.height = (float)f->vp_h;
            }
            else
            {
               vp.x = vp.y = 0.0f;
               vp.width = (float)f->width; vp.height = (float)f->height;
            }
            qvkCmdSetViewport(cmd, 0, 1, &vp);
         }
         if (b->state != last_state)
            qvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipe[b->state]);
         qvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, 0, 1,
               &s->ubo_set, 1, &off);
         last_state = b->state;
         last_light = b->light;
         last_view  = b->view;
      }
      if (b->tex != last_tex && b->tex && (b->tex <= vk.ntex || b->tex >= HW_TEX_STILL))
      {
         qvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, 1, 1,
               b->tex >= HW_TEX_STILL ? &s->still_set[b->tex - HW_TEX_STILL]
                  : &vk.tex[b->tex - 1].set, 0, NULL);
         last_tex = b->tex;
      }
      if (b->store != last_store)
      {
         qvkCmdBindVertexBuffers(cmd, 0, 1, b->store ? &vk.store.buf : &s->vb.buf, &zero);
         last_store = b->store;
      }
      if (last_tex)
         qvkCmdDrawIndexed(cmd, b->num_indices, 1, b->first_index, 0, 0);
   }
   qvkCmdEndRenderPass(cmd);
   if (f->num_keeps)
      vk_store_copies(cmd, s->vb.buf, f->keeps, f->num_keeps);
   if (f->grab && vk.still[f->grab - 1].image && vk.still_w == f->width && vk.still_h == f->height)
      vk_still_copy(cmd, s->target.color, vk.still[f->grab - 1].image, f->width, f->height);

   if (f->upscale && hw_upscaler && !f->unseen)
   {
      /* motion vectors, from the depth the pass above left */
      float *blk = (float *)((char *)s->ubo.map + (HW_ST_COUNT * HW_VIEW_COUNT) * VK_UBO_STRIDE);
      uint32_t off = (uint32_t)((HW_ST_COUNT * HW_VIEW_COUNT) * VK_UBO_STRIDE);
      memcpy(blk, f->reproj, sizeof(float) * 16);
      blk[16] = 2.0f; blk[17] = 2.0f; blk[18] = -1.0f; blk[19] = -1.0f;
      blk[20] = (float)f->vp_w / (float)f->width;
      blk[21] = (float)f->vp_h / (float)f->height;
      blk[22] = (float)f->vp_x / (float)f->width;
      blk[23] = (float)f->vp_y / (float)f->height;
      blk[24] = (float)f->vp_w; blk[25] = (float)f->vp_h; blk[26] = blk[27] = 0.0f;
      memset(clear, 0, sizeof(clear));
      rp.renderPass = vk.mv_pass;
      rp.framebuffer = s->target.mv_fb;
      rp.clearValueCount = 1;
      qvkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
      vp.x = (float)f->vp_x; vp.y = (float)f->vp_y;
      vp.width = (float)f->vp_w; vp.height = (float)f->vp_h;
      qvkCmdSetViewport(cmd, 0, 1, &vp);
      qvkCmdSetScissor(cmd, 0, 1, &sc);
      qvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipe[VK_PIPE_MV]);
      qvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, 0, 1, &s->ubo_set, 1, &off);
      qvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, 1, 1, &s->target.depth_set, 0, NULL);
      qvkCmdDraw(cmd, 3, 1, 0, 0);
      qvkCmdEndRenderPass(cmd);

      memset(&vk.inputs, 0, sizeof(vk.inputs));
      vk.inputs.flags = f->upscale_reset ? RETRO_HW_UPSCALER_RESET : 0;
      vk.inputs.motion_vectors.image  = (uint64_t)s->target.mv;
      vk.inputs.motion_vectors.view   = (uint64_t)s->target.mv_view;
      vk.inputs.motion_vectors.format = VK_FORMAT_R16G16_SFLOAT;
      vk.inputs.motion_vectors.state  = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      vk.inputs.motion_vectors.width  = f->width;
      vk.inputs.motion_vectors.height = f->height;
      vk.inputs.depth.image  = (uint64_t)s->target.depth;
      vk.inputs.depth.view   = (uint64_t)s->target.depth_view;
      vk.inputs.depth.format = vk.depth_format;
      vk.inputs.depth.state  = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
      vk.inputs.depth.width  = f->width;
      vk.inputs.depth.height = f->height;
      vk.inputs.jitter_x = f->jitter_x;
      vk.inputs.jitter_y = f->jitter_y;
      vk.inputs.mv_scale_x = vk.inputs.mv_scale_y = 1.0f;
      hw_upscaler->set_inputs(hw_upscaler->handle, &vk.inputs);
   }
   if (hw_hdr && !f->unseen)
   {
      float *blk = (float *)((char *)s->ubo.map + (HW_ST_COUNT * HW_VIEW_COUNT + 1) * VK_UBO_STRIDE);
      uint32_t off = (uint32_t)((HW_ST_COUNT * HW_VIEW_COUNT + 1) * VK_UBO_STRIDE);
      memcpy(blk, f->grade, sizeof(float) * 16);
      blk[16] = 2.0f; blk[17] = 2.0f; blk[18] = -1.0f; blk[19] = -1.0f;
      vk_barrier(cmd, s->target.color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
      rp.renderPass = vk.enc_pass;
      rp.framebuffer = s->target.out_fb;
      rp.clearValueCount = 0;
      qvkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
      vp.x = vp.y = 0.0f;
      vp.width = (float)f->width; vp.height = (float)f->height;
      qvkCmdSetViewport(cmd, 0, 1, &vp);
      qvkCmdSetScissor(cmd, 0, 1, &sc);
      qvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.pipe[VK_PIPE_ENC]);
      qvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, 0, 1, &s->ubo_set, 1, &off);
      qvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.layout, 1, 1, &s->target.color_set, 0, NULL);
      qvkCmdDraw(cmd, 3, 1, 0, 0);
      qvkCmdEndRenderPass(cmd);
   }
   qvkEndCommandBuffer(cmd);

   memset(&vk.image, 0, sizeof(vk.image));
   vk.image.image_view   = hw_hdr ? s->target.out_view : s->target.color_view;
   vk.image.image_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   vk.image.create_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   vk.image.create_info.image = hw_hdr ? s->target.out : s->target.color;
   vk.image.create_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
   vk.image.create_info.format = hw_hdr ? VK_HDR_FORMAT : VK_FORMAT_R8G8B8A8_UNORM;
   vk.image.create_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   vk.image.create_info.subresourceRange.levelCount = 1;
   vk.image.create_info.subresourceRange.layerCount = 1;
   vk.image.create_info.components.r = VK_COMPONENT_SWIZZLE_R;
   vk.image.create_info.components.g = VK_COMPONENT_SWIZZLE_G;
   vk.image.create_info.components.b = VK_COMPONENT_SWIZZLE_B;
   vk.image.create_info.components.a = VK_COMPONENT_SWIZZLE_A;
   if (!f->unseen)
   {
      vk.iface->set_image(vk.iface->handle, &vk.image, 0, NULL, VK_QUEUE_FAMILY_IGNORED);
      vk.shown = vk.cur;
   }

   memset(&si, 0, sizeof(si));
   si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   si.commandBufferCount = 1;
   si.pCommandBuffers = &cmd;
   qvkResetFences(vk.dev, 1, &s->fence);
   vk.iface->lock_queue(vk.iface->handle);
   if (qvkQueueSubmit(vk.iface->queue, 1, &si, s->fence) == VK_SUCCESS)
   {
      s->flying = 1;
      s->frame  = vk.frame;
   }
   vk.iface->unlock_queue(vk.iface->handle);
}

const hw_backend_t hw_backend_vk =
{
   "Vulkan",
   HW_CAP_CLIP_Y_DOWN | HW_CAP_DEPTH_ZERO_ONE | HW_CAP_NPOT_REPEAT | HW_CAP_UPSCALER
      | HW_CAP_STORE | HW_CAP_SHOWN | HW_CAP_PAIRS,
   vk_init,
   vk_deinit,
   vk_tex_create,
   vk_tex_update,
   vk_tex_reset,
   vk_set_capacity,
   vk_set_stills,
   vk_frame_begin,
   vk_frame_end,
   NULL
};

#endif /* HAVE_HW_VULKAN */
