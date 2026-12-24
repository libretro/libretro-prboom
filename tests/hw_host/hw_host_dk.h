/* hw_host_dk.h: hw_host's deko3d side, a libretro frontend that goes
 * about a hardware core's frames as RetroArch's deko3d driver does
 * (gfx/drivers/deko3d.c), on the stand-in for the library in deko3d/. */
#ifndef HW_HOST_DK_H
#define HW_HOST_DK_H

struct retro_hw_render_interface;
int  host_dk_start(int bottom_left_origin);
/* before the core's context goes: nothing of the frontend's is on the GPU */
void host_dk_leave(void);
int  host_dk_stop(void);
const struct retro_hw_render_interface *host_dk_interface(void);
/* what is drawn from now on is to be looked at, soon */
void host_dk_draw(int on);
/* video_refresh with an image, or with none: the last is shown again.
 * rgb: where the frame goes, or NULL.  0 when it was not drawn. */
int  host_dk_show(unsigned char *rgb, unsigned w, unsigned h);

#endif
