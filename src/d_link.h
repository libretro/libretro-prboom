/* Link play: a lockstep netgame between core instances on the
 * frontend's link bus (RETRO_ENVIRONMENT_GET_LINK_INTERFACE).
 * See "Link play" in AGENTS.md. */

#ifndef __D_LINK__
#define __D_LINK__

#include <stddef.h>
#include "doomtype.h"

/* The wire format's version: a change to any packet takes a new one */
#define LINK_VERSION      1
/* Tics a local command is made ahead of the tic it is played in */
#define LINK_DELAY        1
#define LINK_MAXPACKET    128

typedef enum
{
  LINK_ST_NONE = 0,     /* the frontend hosts no bus */
  LINK_ST_NOCABLE,      /* a port, and nothing at the other end */
  LINK_ST_WAITING,      /* cabled, no peer heard yet */
  LINK_ST_NOTREADY,     /* a peer is in a game of its own */
  LINK_ST_READY,        /* every peer can be started */
  LINK_ST_VERSION,      /* a peer speaks another version */
  LINK_ST_WAD,          /* a peer has other WADs loaded */
  LINK_ST_TOOMANY,      /* more consoles than players */
  LINK_ST_STARTING,
  LINK_ST_PLAYING,
  LINK_ST_REFUSED,      /* a peer turned the start down */
  LINK_ST_DESYNC,       /* the games no longer agreed */
  LINK_ST_LOST,         /* the peer went silent or was unplugged */
  LINK_ST_LEFT,         /* the peer left the game */
  LINK_ST_COUNT
} link_status_t;

enum
{
  LINK_MODE_COOP = 0,
  LINK_MODE_DEATHMATCH,
  LINK_MODE_COUNT
};

/* What a console counts of its own link, for a test host and the log */
typedef struct
{
  unsigned tics;        /* tics played in link games */
  unsigned stalls;      /* frames a due tic waited for a peer */
  unsigned bad_packets; /* packets dropped as malformed */
} link_stats_t;

/* The transport: libretro/libretro_link.c over the frontend's bus */
dbool       I_LinkAvailable(void);
/* The frame-start advance; true when the bus's membership changed */
dbool       I_LinkBeginFrame(void);
/* This port's index on its bus and the ports there; -1 on no bus */
int         I_LinkPeers(unsigned *count);
/* The next packet, lent until the next call; NULL when there is none */
const void *I_LinkRecv(unsigned *from, size_t *len);
dbool       I_LinkSend(const void *buf, size_t len);
/* The frame-end publish */
void        I_LinkEndFrame(void);

/* Once a content load, after the WADs are in */
void  D_LinkInit(void);
/* Every retro_run, before the tics: packets in, lobby, timeouts */
void  D_LinkFrame(void);
/* A link game is being played: TryRunTics runs D_LinkRunTics */
dbool D_LinkPlaying(void);
void  D_LinkRunTics(void);

/* For the menu */
dbool         D_LinkAvailable(void);
link_status_t D_LinkStatus(void);
const char   *D_LinkStatusText(void);
/* The consoles on the bus, this one included */
int           D_LinkConsoles(void);
/* Proposes a game to every peer; false when the status says why not */
dbool         D_LinkStart(int mode, int skill, int episode, int map,
                          dbool monsters);
/* Leaves the game being played or proposed */
void          D_LinkLeave(void);
/* Hexen: the class this console plays in the next link game */
void          D_LinkSetClass(int pclass);
int           D_LinkClass(void);

const link_stats_t *D_LinkStats(void);

/* The state a save state carries; Load refuses a size it does not know */
size_t D_LinkStateSize(void);
void   D_LinkStateSave(void *buf);
dbool  D_LinkStateLoad(const void *buf, size_t len);

#endif
