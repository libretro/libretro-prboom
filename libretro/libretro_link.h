/* Link play's transport, as libretro.c sees it */

#ifndef LIBRETRO_LINK_H
#define LIBRETRO_LINK_H

#include <libretro.h>

/* In retro_load_game: asks for the bus and attaches the port */
void I_LinkOpen(retro_environment_t env);
/* In retro_unload_game */
void I_LinkClose(void);

#endif
