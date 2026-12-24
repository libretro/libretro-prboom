/* hw_host_d3d.h: hw_host's Direct3D side, a libretro frontend for
 * Direct3D 9, 11 and 12 with nothing on show: the device, the render
 * interface a core asks for, and a read back of the texture handed over.
 * Built with mingw-w64, it runs under Wine on Mesa's software
 * rasterizers. */
#ifndef HW_HOST_D3D_H
#define HW_HOST_D3D_H
#include "libretro.h"
int  host_d3d_start(enum retro_hw_context_type type);
/* 0 when the device was lost or the core left something undone */
int  host_d3d_stop(void);
void host_d3d_negotiate(const void *negotiation);
const struct retro_hw_render_interface *host_d3d_interface(void);
int  host_d3d_read(unsigned char *rgb, unsigned w, unsigned h);
/* hw_host.c: a row of HDR10 as the 8-bit pictures frames are measured as */
void host_hdr_row(unsigned char *rgb, const void *row, unsigned w);
#endif
