/* Link play: a lockstep netgame between core instances on the
 * frontend's link bus.  See d_link.h and "Link play" in AGENTS.md.
 *
 * Every packet is read as untrusted input: its length, version, kind,
 * sender, tic and every field are checked before anything is used. */

#include <string.h>

#include "doomdef.h"
#include "doomstat.h"
#include "d_net.h"
#include "d_main.h"
#include "d_link.h"
#include "g_game.h"
#include "i_video.h"
#include "m_menu.h"
#include "m_random.h"
#include "p_mobj.h"
#include "r_fps.h"
#include "st_stuff.h"
#include "s_sound.h"
#include "w_wad.h"
#include "lprintf.h"
#include "hexen/sv_save.h"

void D_LinkLocalPlayer(void);
dbool M_LinkMenuOpen(void);
void M_ClearMenus(void);
void M_StartMessage(const char *string, void *routine, dbool input);

enum
{
  PKT_HELLO = 1,
  PKT_START,
  PKT_ACK,
  PKT_GO,
  PKT_ABORT,
  PKT_CMD,
  PKT_BYE,
  PKT_DESYNC
};

#define HDR_LEN    8
#define HELLO_LEN  (HDR_LEN + 8)
#define START_LEN  (HDR_LEN + 12)
#define GO_LEN     (HDR_LEN + 4 + GAME_OPTION_SIZE)
#define CMD_LEN    (HDR_LEN + 12 + 10)

/* What a console says of itself in a hello */
enum
{
  PEER_BUSY = 0,   /* in a game of its own */
  PEER_READY,      /* at the title or in the Link Play menu */
  PEER_PLAYING     /* in a link game */
};

enum
{
  PHASE_IDLE = 0,
  PHASE_PROPOSING, /* sent a start, collecting answers */
  PHASE_ARMED,     /* answered a start, waiting for the go */
  PHASE_PLAYING
};

/* An answer's reasons */
enum
{
  ACK_OK = 0,
  ACK_WAD,
  ACK_BUSY,
  ACK_PARAMS
};

#define HELLO_PERIOD  8    /* frames between hellos */
#define HASH_RING     32
#define PEND_RING     8
/* Timeouts are counted in frames, as these many seconds of them */
#define HELLO_SECONDS 1
#define START_SECONDS 3
#define STALL_SECONDS 5
#define STICKY_SECONDS 6

typedef struct
{
  int      age;          /* frames since its last hello; -1 never heard */
  int      state;
  int      version_bad;
  uint32_t wadsum;
} link_peer_t;

/* Everything a save state has to bring back.  Plain data only. */
typedef struct
{
  int       phase;
  int       sticky;        /* the status a game ended with, while shown */
  int       sticky_frames;
  int       index;         /* this port's index on its bus, or -1 */
  int       count;         /* ports on the bus */
  int       frames;
  int       bye;           /* a bye to send in the next frame */
  uint16_t  nonce;         /* names the game proposed or played */
  uint16_t  nonce_seq;
  int       host;          /* the proposer */
  int       ack_mask;
  int       phase_frames;
  /* the game proposed or played */
  int       mode, skill, episode, map, nplayers, nomonsters;
  /* Hexen: each player's class */
  int       cls[MAXPLAYERS];
  /* lockstep */
  int       recvtic[MAXPLAYERS];   /* the next tic expected of a player */
  int       stall;
  int       cmd_valid;             /* link_cmd is being built */
  ticcmd_t  cmd;
  uint32_t  hash[HASH_RING];
  int       hash_tic[HASH_RING];
  uint32_t  pend_hash[MAXPLAYERS][PEND_RING];
  int       pend_tic[MAXPLAYERS][PEND_RING];
  link_peer_t peer[MAXPLAYERS];
  ticcmd_t  cmds[MAXPLAYERS][BACKUPTICS];
  int       maketic;
} link_state_t;

static link_state_t L;
static link_stats_t stats;
static uint32_t     link_wadsum;
static int          last_status = -1;

static const char *const status_text[LINK_ST_COUNT] =
{
  "NO LINK",
  "NO CABLE",
  "WAITING FOR PEER",
  "PEER IS IN A GAME",
  "PEER READY",
  "VERSION MISMATCH",
  "WAD MISMATCH",
  "TOO MANY CONSOLES",
  "STARTING",
  "CONNECTED",
  "PEER REFUSED",
  "OUT OF SYNC",
  "LINK LOST",
  "PEER LEFT"
};

static int link_seconds(int s)
{
  return s * (tic_vars.fps > 0 ? tic_vars.fps : TICRATE);
}

static uint32_t rd32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
       | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static uint32_t fnv(uint32_t h, uint32_t v)
{
  int i;
  for (i = 0; i < 4; i++)
  {
    h ^= (v >> (i * 8)) & 0xff;
    h *= 16777619u;
  }
  return h;
}

/* Names and sizes of every lump loaded: cheap, and enough to tell
 * consoles with different WADs apart before they play */
static uint32_t link_wad_checksum(void)
{
  uint32_t h = 2166136261u;
  int i, j;
  for (i = 0; i < numlumps; i++)
  {
    for (j = 0; j < 8 && lumpinfo[i].name[j]; j++)
      h = fnv(h, (uint8_t)lumpinfo[i].name[j]);
    h = fnv(h, (uint32_t)lumpinfo[i].size);
  }
  h = fnv(h, (uint32_t)gamemode);
  h = fnv(h, (uint32_t)gamemission);
  return h;
}

/* What every console has to agree on after a tic */
static uint32_t link_state_hash(void)
{
  uint32_t h = 2166136261u;
  int i;
  /* pr_misc and its index are the menu's and the wipe's, not the game's */
  h = fnv(h, (uint32_t)rng.rndindex);
  for (i = 0; i < NUMPRCLASS; i++)
    if (i != pr_misc)
      h = fnv(h, rng.seed[i]);
  h = fnv(h, (uint32_t)gamestate);
  h = fnv(h, (uint32_t)gamemap);
  h = fnv(h, (uint32_t)leveltime);
  for (i = 0; i < MAXPLAYERS; i++)
  {
    const mobj_t *mo = players[i].mo;
    if (!playeringame[i])
      continue;
    h = fnv(h, (uint32_t)players[i].health);
    h = fnv(h, (uint32_t)players[i].playerstate);
    if (!mo)
      continue;
    h = fnv(h, (uint32_t)mo->x);
    h = fnv(h, (uint32_t)mo->y);
    h = fnv(h, (uint32_t)mo->z);
    h = fnv(h, (uint32_t)mo->angle);
    h = fnv(h, (uint32_t)mo->momx);
    h = fnv(h, (uint32_t)mo->momy);
  }
  return h;
}

static void link_header(uint8_t *p, int type, int arg)
{
  p[0] = 'D';
  p[1] = 'L';
  p[2] = LINK_VERSION;
  p[3] = (uint8_t)type;
  p[4] = (uint8_t)L.nonce;
  p[5] = (uint8_t)(L.nonce >> 8);
  p[6] = (uint8_t)arg;
  p[7] = 0;
}

/* Hexen: the class this console plays, picked in the Link Play menu */
static int link_my_class = PCLASS_FIGHTER;

void D_LinkSetClass(int pclass)
{
  if (pclass >= PCLASS_FIGHTER && pclass <= PCLASS_MAGE)
    link_my_class = pclass;
}

int D_LinkClass(void)
{
  return link_my_class;
}

static int link_class_ok(int pclass)
{
  return hexen ? (pclass >= PCLASS_FIGHTER && pclass <= PCLASS_MAGE)
               : pclass == 0;
}

/* an answer to a start: with it, in Hexen, the class this console plays */
static void link_send_ack(int answer)
{
  uint8_t p[HDR_LEN];
  link_header(p, PKT_ACK, answer);
  p[7] = (uint8_t)(hexen ? link_my_class : 0);
  I_LinkSend(p, sizeof(p));
}

static void link_send_bare(int type, int arg)
{
  uint8_t p[HDR_LEN];
  link_header(p, type, arg);
  I_LinkSend(p, sizeof(p));
}

static void link_refresh_bus(void)
{
  unsigned count = 0;
  int i;
  L.index = I_LinkPeers(&count);
  L.count = L.index < 0 ? 0 : (int)count;
  for (i = 0; i < MAXPLAYERS; i++)
  {
    L.peer[i].age         = -1;
    L.peer[i].state       = PEER_BUSY;
    L.peer[i].version_bad = 0;
    L.peer[i].wadsum      = 0;
  }
}

/* This console may be pulled into a game */
static int link_startable(void)
{
  return M_LinkMenuOpen() || !usergame || demoplayback;
}

static link_status_t link_live_status(void)
{
  int i, status = LINK_ST_READY;
  if (!I_LinkAvailable())
    return LINK_ST_NONE;
  if (L.phase == PHASE_PLAYING)
    return LINK_ST_PLAYING;
  if (L.phase != PHASE_IDLE)
    return LINK_ST_STARTING;
  if (L.index < 0 || L.count < 2)
    return LINK_ST_NOCABLE;
  if (L.count > MAXPLAYERS || L.index >= MAXPLAYERS)
    return LINK_ST_TOOMANY;
  for (i = 0; i < L.count; i++)
  {
    const link_peer_t *p = &L.peer[i];
    if (i == L.index)
      continue;
    if (p->age < 0 || p->age > link_seconds(HELLO_SECONDS))
      return LINK_ST_WAITING;
    if (p->version_bad)
      status = LINK_ST_VERSION;
    else if (p->wadsum != link_wadsum && status != LINK_ST_VERSION)
      status = LINK_ST_WAD;
    else if (p->state != PEER_READY && status == LINK_ST_READY)
      status = LINK_ST_NOTREADY;
  }
  return (link_status_t)status;
}

link_status_t D_LinkStatus(void)
{
  if (L.sticky && L.phase == PHASE_IDLE)
    return (link_status_t)L.sticky;
  return link_live_status();
}

const char *D_LinkStatusText(void)
{
  return status_text[D_LinkStatus()];
}

dbool D_LinkAvailable(void)
{
  return I_LinkAvailable();
}

int D_LinkConsoles(void)
{
  return L.count;
}

dbool D_LinkPlaying(void)
{
  return L.phase == PHASE_PLAYING;
}

const link_stats_t *D_LinkStats(void)
{
  return &stats;
}

static void link_log_status(void)
{
  int s = (int)D_LinkStatus();
  if (s == last_status)
    return;
  last_status = s;
  lprintf(LO_INFO, "Link: %s\n", status_text[s]);
}

/* The lump a map loads from, or -1 */
static int link_map_lump(int episode, int map)
{
  char name[9];
  if (episode < 1 || episode > 9 || map < 1 || map > 99)
    return -1;
  if (gamemode == commercial || hexen)
  {
    name[0] = 'M';
    name[1] = 'A';
    name[2] = 'P';
    name[3] = (char)('0' + map / 10);
    name[4] = (char)('0' + map % 10);
    name[5] = 0;
  }
  else if (map > 9)
    return -1;
  else
  {
    name[0] = 'E';
    name[1] = (char)('0' + episode);
    name[2] = 'M';
    name[3] = (char)('0' + map);
    name[4] = 0;
  }
  return W_CheckNumForName(name);
}

static int link_params_ok(int mode, int skill, int episode, int map,
    int nplayers)
{
  return mode >= 0 && mode < LINK_MODE_COUNT
      && skill >= sk_baby && skill <= sk_nightmare
      && nplayers >= 2 && nplayers <= MAXPLAYERS
      && link_map_lump(episode, map) >= 0;
}

/* Back to the title, alone */
static void link_end(int status)
{
  int i;
  int was = L.phase;
  L.phase         = PHASE_IDLE;
  L.sticky        = status;
  L.sticky_frames = 0;
  L.cmd_valid     = 0;
  L.stall         = 0;
  if (was != PHASE_PLAYING)
    return;
  lprintf(LO_INFO, "Link: game over after %d tics, %u stalled frames, "
      "%u bad packets: %s\n", gametic, stats.stalls, stats.bad_packets,
      status ? status_text[status] : "LEFT");
  netgame       = FALSE;
  deathmatch    = FALSE;
  consoleplayer = displayplayer = 0;
  playeringame[0] = TRUE;
  for (i = 1; i < MAXPLAYERS; i++)
    playeringame[i] = FALSE;
  D_LinkLocalPlayer();
  maketic = gametic;
  /* a pause the peer left on would keep the title from coming */
  if (paused)
  {
    paused = FALSE;
    S_ResumeSound();
  }
  M_ClearMenus();
  D_StartTitle();
  if (status)
    M_StartMessage(status == LINK_ST_DESYNC ? "THE GAMES WENT OUT OF SYNC.\n\nLINK GAME OVER."
               : status == LINK_ST_LEFT   ? "THE OTHER PLAYER LEFT.\n\nLINK GAME OVER."
               : status == LINK_ST_LOST   ? "LINK LOST.\n\nLINK GAME OVER."
               :                            "LINK GAME OVER.", NULL, FALSE);
}

void D_LinkLeave(void)
{
  if (L.phase == PHASE_IDLE)
    return;
  /* said in the next frame: this may be called outside one */
  L.bye = L.phase == PHASE_PLAYING ? PKT_BYE : PKT_ABORT;
  link_end(0);
}

static void link_desync(void)
{
  if (L.phase != PHASE_PLAYING)
    return;
  L.bye = PKT_DESYNC;
  link_end(LINK_ST_DESYNC);
}

/* Every console runs this with the same arguments, the host too */
static void link_begin(const uint8_t *opts, int complevel)
{
  int i, j;

  M_ClearMenus();
  G_ReloadDefaults();
  if (!raven)
    compatibility_level = (complevel_t)complevel;
  G_ReadOptions(opts);
  netgame    = TRUE;
  deathmatch = L.mode == LINK_MODE_DEATHMATCH;
  for (i = 0; i < MAXPLAYERS; i++)
    playeringame[i] = i < L.nplayers;
  if (hexen)
  {
    /* a fresh game forgets any hub map archives */
    SV_HubInit();
    for (i = 0; i < MAXPLAYERS; i++)
      PlayerClass[i] = (i < L.nplayers && link_class_ok(L.cls[i]))
                     ? (pclass_t)L.cls[i] : PCLASS_FIGHTER;
  }
  consoleplayer = displayplayer = L.index;
  D_LinkLocalPlayer();
  memset(netcmds, 0, sizeof(ticcmd_t) * MAXPLAYERS * BACKUPTICS);
  gametic = maketic = basetic = 0;
  advancedemo = FALSE;
  for (i = 0; i < MAXPLAYERS; i++)
  {
    L.recvtic[i] = 0;
    for (j = 0; j < PEND_RING; j++)
      L.pend_tic[i][j] = -1;
  }
  for (i = 0; i < HASH_RING; i++)
    L.hash_tic[i] = -1;
  L.phase     = PHASE_PLAYING;
  L.sticky    = 0;
  L.stall     = 0;
  L.cmd_valid = 0;
  G_InitNew((skill_t)L.skill, L.episode, L.map);
  gameaction = ga_nothing;
  ST_Start();
  lprintf(LO_INFO, "Link: %s, player %d of %d\n",
      deathmatch ? "deathmatch" : "cooperative", L.index + 1, L.nplayers);
  if (hexen)
    lprintf(LO_INFO, "Link: classes %d %d %d %d\n", L.cls[0], L.cls[1],
        L.cls[2], L.cls[3]);
}

/* The host's: every answer is in */
static void link_go(void)
{
  uint8_t p[GO_LEN];
  uint8_t opts[GAME_OPTION_SIZE];

  /* the options the host would start a game of its own with */
  G_ReloadDefaults();
  nomonsters = L.nomonsters != 0;
  rngseed    = rngseed * 1664525u + (unsigned)L.frames + 1013904223u;
  G_WriteOptions(opts);
  link_header(p, PKT_GO, 0);
  p[HDR_LEN]     = (uint8_t)compatibility_level;
  /* Hexen: every player's class, two bits each */
  p[HDR_LEN + 1] = hexen ? (uint8_t)(L.cls[0] | (L.cls[1] << 2)
                 | (L.cls[2] << 4) | (L.cls[3] << 6)) : 0;
  p[HDR_LEN + 2] = 0;
  p[HDR_LEN + 3] = 0;
  memcpy(p + HDR_LEN + 4, opts, GAME_OPTION_SIZE);
  I_LinkSend(p, sizeof(p));
  link_begin(opts, (int)compatibility_level);
}

dbool D_LinkStart(int mode, int skill, int episode, int map, dbool monsters)
{
  uint8_t p[START_LEN];

  L.sticky = 0;
  if (L.phase != PHASE_IDLE || link_live_status() != LINK_ST_READY)
    return FALSE;
  if (!link_params_ok(mode, skill, episode, map, L.count))
    return FALSE;
  L.mode       = mode;
  L.skill      = skill;
  L.episode    = episode;
  L.map        = map;
  L.nplayers   = L.count;
  L.nomonsters = !monsters && mode == LINK_MODE_DEATHMATCH;
  L.host       = L.index;
  L.ack_mask   = 1 << L.index;
  memset(L.cls, 0, sizeof(L.cls));
  L.cls[L.index] = hexen ? link_my_class : 0;
  L.nonce      = (uint16_t)(++L.nonce_seq * 4 + L.index + 1);
  L.phase      = PHASE_PROPOSING;
  L.phase_frames = 0;
  link_header(p, PKT_START, 0);
  wr32(p + HDR_LEN, link_wadsum);
  p[HDR_LEN + 4]  = (uint8_t)mode;
  p[HDR_LEN + 5]  = (uint8_t)skill;
  p[HDR_LEN + 6]  = (uint8_t)episode;
  p[HDR_LEN + 7]  = (uint8_t)map;
  p[HDR_LEN + 8]  = (uint8_t)L.nplayers;
  p[HDR_LEN + 9]  = (uint8_t)(hexen ? link_my_class : 0);
  p[HDR_LEN + 10] = 0;
  p[HDR_LEN + 11] = 0;
  return I_LinkSend(p, sizeof(p));
}

static void link_got_start(int from, const uint8_t *p)
{
  uint16_t nonce = (uint16_t)(p[4] | (p[5] << 8));
  uint16_t mine  = L.nonce;
  int mode       = p[HDR_LEN + 4];
  int skill      = p[HDR_LEN + 5];
  int episode    = p[HDR_LEN + 6];
  int map        = p[HDR_LEN + 7];
  int nplayers   = p[HDR_LEN + 8];
  int answer     = ACK_OK;

  if (L.phase == PHASE_PLAYING)
    answer = ACK_BUSY;
  else if (L.phase == PHASE_ARMED && from != L.host)
    answer = ACK_BUSY;
  /* two starts crossed: the lower index on the bus hosts */
  else if (L.phase == PHASE_PROPOSING && from > L.index)
    return;
  else if (rd32(p + HDR_LEN) != link_wadsum)
    answer = ACK_WAD;
  else if (!link_startable())
    answer = ACK_BUSY;
  else if (nplayers != L.count || !link_class_ok(p[HDR_LEN + 9])
        || !link_params_ok(mode, skill, episode, map, nplayers))
    answer = ACK_PARAMS;

  L.nonce = nonce;
  link_send_ack(answer);
  if (answer != ACK_OK)
  {
    L.nonce = mine;
    return;
  }
  L.mode         = mode;
  L.skill        = skill;
  L.episode      = episode;
  L.map          = map;
  L.nplayers     = nplayers;
  L.host         = from;
  L.phase        = PHASE_ARMED;
  L.phase_frames = 0;
  L.sticky       = 0;
}

static void link_got_cmd(int from, const uint8_t *p)
{
  int tic       = (int)rd32(p + HDR_LEN);
  int ctic      = (int)rd32(p + HDR_LEN + 4);
  uint32_t hash = rd32(p + HDR_LEN + 8);
  const uint8_t *c = p + HDR_LEN + 12;
  ticcmd_t *cmd;

  if (from >= L.nplayers)
  {
    stats.bad_packets++;
    return;
  }
  /* in order, and never past what the ring holds unplayed */
  if (tic != L.recvtic[from] || tic < gametic || tic - gametic >= BACKUPTICS)
  {
    stats.bad_packets++;
    L.bye = PKT_BYE;
    link_end(LINK_ST_LOST);
    return;
  }
  cmd = &netcmds[from][tic % BACKUPTICS];
  cmd->forwardmove = (signed char)c[0];
  cmd->sidemove    = (signed char)c[1];
  cmd->angleturn   = (signed short)(c[2] | (c[3] << 8));
  cmd->consistancy = 0;
  cmd->chatchar    = c[6];
  cmd->buttons     = c[7];
  cmd->arti        = c[8];
  cmd->lookfly     = c[9];
  L.recvtic[from]  = tic + 1;

  /* its state after ctic, checked now or when this console gets there */
  if (ctic >= 0 && ctic < gametic)
  {
    int slot = ctic % HASH_RING;
    if (L.hash_tic[slot] == ctic && L.hash[slot] != hash)
      link_desync();
  }
  else if (ctic >= gametic && ctic - gametic < PEND_RING)
  {
    L.pend_tic[from][ctic % PEND_RING]  = ctic;
    L.pend_hash[from][ctic % PEND_RING] = hash;
  }
}

static void link_packet(int from, const uint8_t *p, size_t len)
{
  uint16_t nonce;
  int type;

  if (from < 0 || from >= MAXPLAYERS || from == L.index)
  {
    stats.bad_packets++;
    return;
  }
  if (len < HDR_LEN || len > LINK_MAXPACKET || p[0] != 'D' || p[1] != 'L')
  {
    stats.bad_packets++;
    return;
  }
  if (p[2] != LINK_VERSION)
  {
    /* another version: all that is read of it is that it is there */
    L.peer[from].age         = 0;
    L.peer[from].version_bad = 1;
    return;
  }
  type  = p[3];
  nonce = (uint16_t)(p[4] | (p[5] << 8));

  switch (type)
  {
    case PKT_HELLO:
      if (len != HELLO_LEN || p[HDR_LEN + 4] > PEER_PLAYING)
        break;
      L.peer[from].age         = 0;
      L.peer[from].version_bad = 0;
      L.peer[from].wadsum      = rd32(p + HDR_LEN);
      L.peer[from].state       = p[HDR_LEN + 4];
      return;

    case PKT_START:
      if (len != START_LEN)
        break;
      link_got_start(from, p);
      return;

    case PKT_ACK:
      if (len != HDR_LEN)
        break;
      if (L.phase != PHASE_PROPOSING || nonce != L.nonce || from >= L.nplayers)
        return;
      if (p[6] != ACK_OK)
      {
        link_send_bare(PKT_ABORT, 0);
        link_end(p[6] == ACK_WAD ? LINK_ST_WAD : LINK_ST_REFUSED);
        return;
      }
      /* Hexen: the class the answer names */
      if (!link_class_ok(p[7]))
      {
        link_send_bare(PKT_ABORT, 0);
        link_end(LINK_ST_REFUSED);
        return;
      }
      L.cls[from] = p[7];
      L.ack_mask |= 1 << from;
      if (L.ack_mask == (1 << L.nplayers) - 1)
        link_go();
      return;

    case PKT_GO:
      if (len != GO_LEN)
        break;
      if (L.phase != PHASE_ARMED || nonce != L.nonce || from != L.host)
        return;
      if (p[HDR_LEN] >= MAX_COMPATIBILITY_LEVEL)
        break;
      {
        int i, bad = 0;
        for (i = 0; i < MAXPLAYERS; i++)
        {
          int c = (p[HDR_LEN + 1] >> (i * 2)) & 3;
          if (i < L.nplayers ? !link_class_ok(c) : c != 0)
            bad = 1;
          L.cls[i] = c;
        }
        if (bad)
          break;
      }
      link_begin(p + HDR_LEN + 4, p[HDR_LEN]);
      return;

    case PKT_ABORT:
      if (len != HDR_LEN)
        break;
      if (L.phase == PHASE_ARMED && nonce == L.nonce && from == L.host)
        link_end(LINK_ST_REFUSED);
      else if (L.phase == PHASE_PROPOSING && nonce == L.nonce)
        link_end(LINK_ST_REFUSED);
      return;

    case PKT_CMD:
      if (len != CMD_LEN)
        break;
      if (L.phase == PHASE_PLAYING && nonce == L.nonce)
        link_got_cmd(from, p);
      return;

    case PKT_BYE:
    case PKT_DESYNC:
      if (len != HDR_LEN)
        break;
      if (L.phase == PHASE_PLAYING && nonce == L.nonce && from < L.nplayers)
        link_end(type == PKT_DESYNC ? LINK_ST_DESYNC : LINK_ST_LEFT);
      return;

    default:
      break;
  }
  stats.bad_packets++;
}

static void link_hello(void)
{
  uint8_t p[HELLO_LEN];
  link_header(p, PKT_HELLO, 0);
  wr32(p + HDR_LEN, link_wadsum);
  p[HDR_LEN + 4] = (uint8_t)(L.phase == PHASE_PLAYING ? PEER_PLAYING
                 : link_startable() ? PEER_READY : PEER_BUSY);
  p[HDR_LEN + 5] = 0;
  p[HDR_LEN + 6] = 0;
  p[HDR_LEN + 7] = 0;
  I_LinkSend(p, sizeof(p));
}

void D_LinkInit(void)
{
  memset(&L, 0, sizeof(L));
  memset(&stats, 0, sizeof(stats));
  last_status = -1;
  link_wadsum = link_wad_checksum();
  link_refresh_bus();
}

void D_LinkFrame(void)
{
  const uint8_t *p;
  unsigned from = 0;
  size_t len    = 0;
  int i;

  if (!I_LinkAvailable())
    return;

  if (I_LinkBeginFrame())
  {
    int index = L.index, count = L.count;
    link_refresh_bus();
    if (L.phase != PHASE_IDLE && (L.index != index || L.count != count))
      link_end(LINK_ST_LOST);
    else if (L.phase == PHASE_IDLE)
      L.sticky = 0;
  }
  L.frames++;

  if (L.bye)
  {
    link_send_bare(L.bye, 0);
    L.bye = 0;
  }

  for (i = 0; i < MAXPLAYERS; i++)
    if (L.peer[i].age >= 0 && L.peer[i].age < 0x7fffffff)
      L.peer[i].age++;

  while ((p = (const uint8_t *)I_LinkRecv(&from, &len)) != NULL)
    link_packet(from < MAXPLAYERS ? (int)from : -1, p, len);

  if (L.sticky && ++L.sticky_frames > link_seconds(STICKY_SECONDS))
    L.sticky = 0;

  switch (L.phase)
  {
    case PHASE_PROPOSING:
    case PHASE_ARMED:
      if (++L.phase_frames > link_seconds(START_SECONDS))
      {
        if (L.phase == PHASE_PROPOSING)
          link_send_bare(PKT_ABORT, 0);
        link_end(LINK_ST_LOST);
      }
      break;
    case PHASE_PLAYING:
      if (L.stall > link_seconds(STALL_SECONDS))
      {
        L.bye = PKT_BYE;
        link_end(LINK_ST_LOST);
      }
      break;
    default:
      break;
  }

  if (L.index >= 0 && L.count >= 2 && !(L.frames % HELLO_PERIOD))
    link_hello();

  link_log_status();
}

static void link_send_cmd(int tic, const ticcmd_t *cmd)
{
  uint8_t p[CMD_LEN];
  uint8_t *c = p + HDR_LEN + 12;
  int ctic   = gametic - 1;

  link_header(p, PKT_CMD, 0);
  wr32(p + HDR_LEN, (uint32_t)tic);
  wr32(p + HDR_LEN + 4, (uint32_t)ctic);
  wr32(p + HDR_LEN + 8, ctic >= 0 ? L.hash[ctic % HASH_RING] : 0);
  c[0] = (uint8_t)cmd->forwardmove;
  c[1] = (uint8_t)cmd->sidemove;
  c[2] = (uint8_t)cmd->angleturn;
  c[3] = (uint8_t)((unsigned short)cmd->angleturn >> 8);
  c[4] = 0; /* the hash above stands in for Doom's consistancy */
  c[5] = 0;
  c[6] = cmd->chatchar;
  c[7] = cmd->buttons;
  c[8] = cmd->arti;
  c[9] = cmd->lookfly;
  I_LinkSend(p, sizeof(p));
}

/* The state after the tic just played, and what peers said of it */
static void link_tic_done(void)
{
  int tic       = gametic - 1;
  uint32_t hash = link_state_hash();
  int i;

  L.hash[tic % HASH_RING]     = hash;
  L.hash_tic[tic % HASH_RING] = tic;
  stats.tics++;
  for (i = 0; i < L.nplayers; i++)
  {
    int slot = tic % PEND_RING;
    if (i == L.index || L.pend_tic[i][slot] != tic)
      continue;
    L.pend_tic[i][slot] = -1;
    if (L.pend_hash[i][slot] != hash)
    {
      link_desync();
      return;
    }
  }
}

/* TryRunTics for a link game.  A due tic is played only once every
 * player's command for it is here; until then the clock holds at the
 * tic's edge and the frame is shown again.  Nothing waits. */
void D_LinkRunTics(void)
{
  fixed_t overflow = 0;
  ticcmd_t prev;
  int i;

  tic_vars.frac += tic_vars.frac_step;
  if (tic_vars.frac > FRACUNIT)
  {
    overflow      = tic_vars.frac - FRACUNIT;
    tic_vars.frac = FRACUNIT;
  }

  /* one local command gathers input until the tic it is made in */
  I_StartTic();
  if (!L.cmd_valid)
  {
    G_BuildTiccmd(&L.cmd);
    L.cmd_valid = 1;
  }
  else
  {
    prev = L.cmd;
    G_BuildTiccmd(&L.cmd);
    L.cmd.angleturn += prev.angleturn;
    if (!L.cmd.arti)
      L.cmd.arti = prev.arti;
    if (!L.cmd.chatchar)
      L.cmd.chatchar = prev.chatchar;
    if (!(L.cmd.buttons & BT_SPECIAL))
    {
      if (prev.buttons & BT_SPECIAL)
        L.cmd.buttons = prev.buttons;
      else
        L.cmd.buttons |= prev.buttons;
    }
  }

  /* the menu may have left the game in there */
  if (L.phase != PHASE_PLAYING || tic_vars.frac != FRACUNIT)
    return;

  if (maketic - gametic <= LINK_DELAY)
  {
    netcmds[consoleplayer][maketic % BACKUPTICS] = L.cmd;
    link_send_cmd(maketic, &L.cmd);
    L.recvtic[consoleplayer] = ++maketic;
    L.cmd_valid = 0;
  }

  for (i = 0; i < L.nplayers; i++)
    if (L.recvtic[i] <= gametic)
      break;

  if (i < L.nplayers)
  {
    L.stall++;
    stats.stalls++;
  }
  else
  {
    L.stall       = 0;
    tic_vars.frac = overflow;
    G_Ticker();
    gametic++;
    if (L.phase == PHASE_PLAYING)
      link_tic_done();
  }
  if (menuactive)
    M_Ticker();
}

size_t D_LinkStateSize(void)
{
  return sizeof(L);
}

void D_LinkStateSave(void *buf)
{
  L.maketic = maketic;
  if (L.phase == PHASE_PLAYING)
    memcpy(L.cmds, netcmds, sizeof(L.cmds));
  else
  {
    /* alone, only what is waiting for the next tic */
    memset(L.cmds, 0, sizeof(L.cmds));
    if (maketic == gametic + 1)
      L.cmds[consoleplayer][gametic % BACKUPTICS] =
        netcmds[consoleplayer][gametic % BACKUPTICS];
  }
  memcpy(buf, &L, sizeof(L));
}

dbool D_LinkStateLoad(const void *buf, size_t len)
{
  link_state_t s;
  int was = L.phase;
  int i;

  if (len != sizeof(s))
    return FALSE;
  memcpy(&s, buf, sizeof(s));
  if (   s.phase < PHASE_IDLE || s.phase > PHASE_PLAYING
      || s.nplayers < 0 || s.nplayers > MAXPLAYERS
      || s.index < -1 || s.index >= MAXPLAYERS
      || s.count < 0)
    return FALSE;
  if (s.phase == PHASE_PLAYING && (s.index < 0 || s.nplayers < 2
        || s.index >= s.nplayers))
    return FALSE;
  for (i = 0; i < MAXPLAYERS; i++)
    if (s.recvtic[i] < 0)
      return FALSE;
  L = s;
  if (L.phase == PHASE_PLAYING)
  {
    netgame       = TRUE;
    deathmatch    = L.mode == LINK_MODE_DEATHMATCH;
    consoleplayer = displayplayer = L.index;
    for (i = 0; i < MAXPLAYERS; i++)
      playeringame[i] = i < L.nplayers;
    memcpy(netcmds, L.cmds, sizeof(L.cmds));
    maketic = L.maketic;
  }
  else if (was == PHASE_PLAYING)
  {
    /* out of a link game, into a state that has none */
    netgame       = FALSE;
    deathmatch    = FALSE;
    consoleplayer = displayplayer = 0;
  }
  if (L.phase != PHASE_PLAYING && L.maketic == gametic + 1)
  {
    /* what the frames since the last tic had the player do */
    maketic = L.maketic;
    netcmds[consoleplayer][gametic % BACKUPTICS] =
      L.cmds[consoleplayer][gametic % BACKUPTICS];
  }
  D_LinkLocalPlayer();
  return TRUE;
}
