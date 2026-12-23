/* Link play's transport: one port on the frontend's link bus.
 *
 * A retro_run is one frame of the port's clock.  The port promises to
 * send nothing stamped before its frame's end, stamps what it sends
 * there, and asks to run to that end: with every console a frame
 * ahead in its promise the ask is granted at once, and a packet is
 * read by its peers in their next frame. */

#include <string.h>
#include <libretro.h>

#include "libretro_link.h"
#include "../src/doomdef.h"
#include "../src/d_link.h"
#include "../src/r_fps.h"

/* Every frame rate the core offers divides it, so a frame of any of
 * them is a whole number of ticks */
#define LINK_CLOCK_RATE ((uint64_t)100800 * 2475319)

static struct retro_link_interface link_if;
static retro_link_port_t          *link_port;
static dbool                       link_have;
static dbool                       link_in_frame;
static uint64_t                    link_tick;
static uint64_t                    link_span;

static const struct retro_link_port_info link_info =
{
   0, "doom-net", "Link Play", LINK_CLOCK_RATE,
   MAXPLAYERS, RETRO_LINK_PORT_SHARED_MEDIUM, 0
};
static const struct retro_link_port_info *const link_ports[] =
{
   &link_info, NULL
};

void I_LinkOpen(retro_environment_t env)
{
   link_port     = NULL;
   link_have     = FALSE;
   link_in_frame = FALSE;
   link_tick     = 0;
   memset(&link_if, 0, sizeof(link_if));
   link_if.interface_version = RETRO_LINK_INTERFACE_VERSION;
   link_if.ports             = link_ports;
   if (!env || !env(RETRO_ENVIRONMENT_GET_LINK_INTERFACE, &link_if))
      return;
   if (   !link_if.interface_version || !link_if.attach || !link_if.advance
       || !link_if.send_msg || !link_if.recv_msg || !link_if.peek
       || !link_if.peers)
      return;
   link_port = link_if.attach(link_info.port, link_info.protocol_id,
         link_info.clock_rate);
   link_have = link_port != NULL;
}

void I_LinkClose(void)
{
   /* the frontend detaches what is attached at an unload */
   link_port     = NULL;
   link_have     = FALSE;
   link_in_frame = FALSE;
}

dbool I_LinkAvailable(void)
{
   return link_have;
}

dbool I_LinkBeginFrame(void)
{
   uint32_t flags = 0;
   int fps        = tic_vars.fps > 0 ? tic_vars.fps : 35;
   if (!link_have)
      return FALSE;
   link_span     = LINK_CLOCK_RATE / (uint64_t)fps;
   link_in_frame = TRUE;
   link_if.advance(link_port, link_tick, link_tick + link_span,
         link_tick + link_span, &flags);
   return (flags & (RETRO_LINK_WAKE_TOPOLOGY | RETRO_LINK_WAKE_DETACHED)) != 0;
}

int I_LinkPeers(unsigned *count)
{
   unsigned n = 0;
   int index  = -1;
   if (link_have)
      index = link_if.peers(link_port, &n);
   if (index < 0)
      n = 0;
   if (count)
      *count = n;
   return index;
}

const void *I_LinkRecv(unsigned *from, size_t *len)
{
   static dbool lent;
   const void *p;
   if (!link_have || !link_in_frame)
   {
      lent = FALSE;
      return NULL;
   }
   /* hand back the packet lent by the call before */
   if (lent)
      link_if.recv_msg(link_port, NULL, NULL, NULL, NULL);
   p    = link_if.peek(link_port, NULL, from, len);
   lent = p != NULL;
   return p;
}

dbool I_LinkSend(const void *buf, size_t len)
{
   if (!link_have || !link_in_frame)
      return FALSE;
   return link_if.send_msg(link_port, link_tick + link_span,
         RETRO_LINK_BROADCAST, buf, len);
}

void I_LinkEndFrame(void)
{
   if (!link_have || !link_in_frame)
      return;
   link_in_frame = FALSE;
   link_tick    += link_span;
   link_if.advance(link_port, link_tick, link_tick + link_span, link_tick,
         NULL);
}
