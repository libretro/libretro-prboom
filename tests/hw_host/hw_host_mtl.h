/* hw_host_mtl.h: hw_host's Metal side, a libretro frontend that goes
 * about a hardware core's frames as RetroArch's Metal driver does
 * (gfx/drivers/metal.m): on Metal itself on a Mac, and elsewhere on the
 * stand-in for it in metal/. */
#ifndef HW_HOST_MTL_H
#define HW_HOST_MTL_H

struct retro_hw_render_interface;
/* 1, 0 when it failed, -1 when the machine has no Metal device */
int  host_mtl_start(void);
/* before the core's context goes: nothing of the frontend's is on the GPU */
void host_mtl_leave(void);
int  host_mtl_stop(void);
const struct retro_hw_render_interface *host_mtl_interface(void);
/* what is drawn from now on is to be looked at, soon */
void host_mtl_draw(int on);
/* video_refresh with a picture, or with none: the last is shown again.
 * rgb: where the frame goes, or NULL.  0 when there was none to read. */
int  host_mtl_show(unsigned char *rgb, unsigned w, unsigned h);

#endif
