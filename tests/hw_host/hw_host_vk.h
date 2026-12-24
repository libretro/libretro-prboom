/* hw_host_vk.h: hw_host's Vulkan side, a libretro Vulkan frontend with no
 * window: the render interface, a read back of the image handed over, and
 * a stand-in for the temporal upscaler that asks for a render size and
 * checks what it is given. */
#ifndef HW_HOST_VK_H
#define HW_HOST_VK_H
#include "libretro.h"
int  host_vk_start(void);
int  host_vk_stop(void);
const struct retro_hw_render_interface *host_vk_interface(void);
const struct retro_hw_render_upscaler_interface *host_vk_upscaler(unsigned w, unsigned h);
int  host_vk_read(unsigned char *rgb, unsigned w, unsigned h);
/* hw_host.c: a row of HDR10 as the 8-bit pictures frames are measured as */
void host_hdr_row(unsigned char *rgb, const void *row, unsigned w);
#endif
