/* Emacs style mode select   -*- C++ -*-
 *-----------------------------------------------------------------------------
 *
 *
 *  PrBoom: a Doom port merged with LxDoom and LSDLDoom
 *  based on BOOM, a modified and improved DOOM engine
 *  Copyright (C) 1999 by
 *  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
 *  Copyright (C) 1999-2000 by
 *  Jess Haas, Nicolas Kalkhof, Colin Phipps, Florian Schulze
 *  Copyright 2005, 2006 by
 *  Florian Schulze, Colin Phipps, Neil Stevens, Andrey Budko
 *
 *  This program is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License
 *  as published by the Free Software Foundation; either version 2
 *  of the License, or (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA
 *  02111-1307, USA.
 *
 * DESCRIPTION:
 *      Map Objects, MObj, definition and handling.
 *
 *-----------------------------------------------------------------------------*/

#ifndef __P_MOBJ__
#define __P_MOBJ__

// Basics.
#include "tables.h"
#include "m_fixed.h"

// We need the thinker_t stuff.
#include "d_think.h"

// We need the WAD data structure for Map things,
// from the THINGS lump.
#include "doomdata.h"

// States are tied to finite states are
//  tied to animation frames.
// Needs precompiled tables/data structures.
#include "info.h"

//
// NOTES: mobj_t
//
// mobj_ts are used to tell the refresh where to draw an image,
// tell the world simulation when objects are contacted,
// and tell the sound driver how to position a sound.
//
// The refresh uses the next and prev links to follow
// lists of things in sectors as they are being drawn.
// The sprite, frame, and angle elements determine which patch_t
// is used to draw the sprite if it is visible.
// The sprite and frame values are allmost allways set
// from state_t structures.
// The statescr.exe utility generates the states.h and states.c
// files that contain the sprite/frame numbers from the
// statescr.txt source file.
// The xyz origin point represents a point at the bottom middle
// of the sprite (between the feet of a biped).
// This is the default origin position for patch_ts grabbed
// with lumpy.exe.
// A walking creature will have its z equal to the floor
// it is standing on.
//
// The sound code uses the x,y, and subsector fields
// to do stereo positioning of any sound effited by the mobj_t.
//
// The play simulation uses the blocklinks, x,y,z, radius, height
// to determine when mobj_ts are touching each other,
// touching lines in the map, or hit by trace lines (gunshots,
// lines of sight, etc).
// The mobj_t->flags element has various bit flags
// used by the simulation.
//
// Every mobj_t is linked into a single sector
// based on its origin coordinates.
// The subsector_t is found with R_PointInSubsector(x,y),
// and the sector_t can be found with subsector->sector.
// The sector links are only used by the rendering code,
// the play simulation does not care about them at all.
//
// Any mobj_t that needs to be acted upon by something else
// in the play world (block movement, be shot, etc) will also
// need to be linked into the blockmap.
// If the thing has the MF_NOBLOCK flag set, it will not use
// the block links. It can still interact with other things,
// but only as the instigator (missiles will run into other
// things, but nothing can run into a missile).
// Each block in the grid is 128*128 units, and knows about
// every line_t that it contains a piece of, and every
// interactable mobj_t that has its origin contained.
//
// A valid mobj_t is a mobj_t that has the proper subsector_t
// filled in for its xy coordinates and is linked into the
// sector from which the subsector was made, or has the
// MF_NOSECTOR flag set (the subsector_t needs to be valid
// even if MF_NOSECTOR is set), and is linked into a blockmap
// block or has the MF_NOBLOCKMAP flag set.
// Links should only be modified by the P_[Un]SetThingPosition()
// functions.
// Do not change the MF_NO? flags while a thing is valid.
//
// Any questions?
//

//
// Misc. mobj flags
//

// Call P_SpecialThing when touched.
#define MF_SPECIAL      (uint64_t)(0x0000000000000001)
// Blocks.
#define MF_SOLID        (uint64_t)(0x0000000000000002)
// Can be hit.
#define MF_SHOOTABLE    (uint64_t)(0x0000000000000004)
// Don't use the sector links (invisible but touchable).
#define MF_NOSECTOR     (uint64_t)(0x0000000000000008)
// Don't use the blocklinks (inert but displayable)
#define MF_NOBLOCKMAP   (uint64_t)(0x0000000000000010)

// Not to be activated by sound, deaf monster.
#define MF_AMBUSH       (uint64_t)(0x0000000000000020)
// Will try to attack right back.
#define MF_JUSTHIT      (uint64_t)(0x0000000000000040)
// Will take at least one step before attacking.
#define MF_JUSTATTACKED (uint64_t)(0x0000000000000080)
// On level spawning (initial position),
//  hang from ceiling instead of stand on floor.
#define MF_SPAWNCEILING (uint64_t)(0x0000000000000100)
// Don't apply gravity (every tic),
//  that is, object will float, keeping current height
//  or changing it actively.
#define MF_NOGRAVITY    (uint64_t)(0x0000000000000200)

// Movement flags.
// This allows jumps from high places.
#define MF_DROPOFF      (uint64_t)(0x0000000000000400)
// For players, will pick up items.
#define MF_PICKUP       (uint64_t)(0x0000000000000800)
// Player cheat. ???
#define MF_NOCLIP       (uint64_t)(0x0000000000001000)
// Player: keep info about sliding along walls.
#define MF_SLIDE        (uint64_t)(0x0000000000002000)
// Allow moves to any height, no gravity.
// For active floaters, e.g. cacodemons, pain elementals.
#define MF_FLOAT        (uint64_t)(0x0000000000004000)
// Don't cross lines
//   ??? or look at heights on teleport.
#define MF_TELEPORT     (uint64_t)(0x0000000000008000)
// Don't hit same species, explode on block.
// Player missiles as well as fireballs of various kinds.
#define MF_MISSILE      (uint64_t)(0x0000000000010000)
// Dropped by a demon, not level spawned.
// E.g. ammo clips dropped by dying former humans.
#define MF_DROPPED      (uint64_t)(0x0000000000020000)
// Use fuzzy draw (shadow demons or spectres),
//  temporary player invisibility powerup.
#define MF_SHADOW       (uint64_t)(0x0000000000040000)
// Flag: don't bleed when shot (use puff),
//  barrels and shootable furniture shall not bleed.
#define MF_NOBLOOD      (uint64_t)(0x0000000000080000)
// Don't stop moving halfway off a step,
//  that is, have dead bodies slide down all the way.
#define MF_CORPSE       (uint64_t)(0x0000000000100000)
// Floating to a height for a move, ???
//  don't auto float to target's height.
#define MF_INFLOAT      (uint64_t)(0x0000000000200000)

// On kill, count this enemy object
//  towards intermission kill total.
// Happy gathering.
#define MF_COUNTKILL    (uint64_t)(0x0000000000400000)

// On picking up, count this item object
//  towards intermission item total.
#define MF_COUNTITEM    (uint64_t)(0x0000000000800000)

// Special handling: skull in flight.
// Neither a cacodemon nor a missile.
#define MF_SKULLFLY     (uint64_t)(0x0000000001000000)

// Don't spawn this object
//  in death match mode (e.g. key cards).
#define MF_NOTDMATCH    (uint64_t)(0x0000000002000000)

// Player sprites in multiplayer modes are modified
//  using an internal color lookup table for re-indexing.
// If 0x4 0x8 or 0xc,
//  use a translation table for player colormaps
#define MF_TRANSLATION  (uint64_t)(0x000000000c000000)
#define MF_TRANSLATION1 (uint64_t)(0x0000000004000000)
#define MF_TRANSLATION2 (uint64_t)(0x0000000008000000)
// Hmm ???.
#define MF_TRANSSHIFT 26

// Flags added by MBF port
#define MF_TOUCHY       (uint64_t)(0x0000000010000000)
#define MF_BOUNCES      (uint64_t)(0x0000000020000000)
#define MF_FRIEND       (uint64_t)(0x0000000040000000)
// Translucent sprite (BOOM)
#define MF_TRANSLUCENT  (uint64_t)(0x0000000080000000)

// these are greater than an int. That's why the flags are now uint64_t

// This actor not targetted when it hurts something else
#define MF_NOTARGET         LONGLONG(0x0000000100000000)
// higher attack probability like Cyberdemon, Spiderboss, Revenant and Lost Soul
#define MF_MISSILEMORE      LONGLONG(0x0000000200000000)
// play full volume sounds on player sight and death (eg. Spider & Cyberdemon)
#define MF_FULLVOLSIGHT     LONGLONG(0x0000000400000000)
#define MF_FULLVOLDEATH     LONGLONG(0x0000000800000000)
// make immunity to radius damage
#define MF_NORADIUSDMG      LONGLONG(0x0000001000000000)
// Arch Viles will immediately switch target if being attacked.
#define MF_QUICKTORETALIATE LONGLONG(0x0000002000000000)
// flag for monsters since there can be some without MF_COUNTKILL (Lost Souls)
#define MF_ISMONSTER        LONGLONG(0x0000004000000000)
// doesn't fall down after being killed (for the Lost Soul)
#define MF_DONTFALL         LONGLONG(0x0000008000000000)
/* Raven (Hexen): alternate translucent draw style.  Bit 42 is free in
 * the MF_ flag space; the value matches dsda-doom's MF_ALTSHADOW.  Note
 * this is an MF_ (flags) bit and is distinct from the equally-valued
 * MF2_CANTLEAVEFLOORPIC, which lives in the separate flags2 field. */
#define MF_ALTSHADOW        LONGLONG(0x0000040000000000)
/* Raven (Hexen): a frozen corpse -- the brittle statue an ice death leaves
 * behind, shattered by A_FreezeDeathChunks or another hit.  Bit 43 is free;
 * the value matches dsda-doom's MF_ICECORPSE. */
#define MF_ICECORPSE        LONGLONG(0x0000080000000000)


// The flags below are switching order, starting from the most significant bit,
// since they do not reflect the expected dehacked order of the flags.
// See getConvertedDEHBits() in d_deh.c for the real mapping order.

// These were free flags in BOOM
// (for compatibility, placed outside of dehacked reach so they aren't used by it)
#define MF_UNUSED2        LONGLONG(0x8000000000000000)
#define MF_UNUSED3        LONGLONG(0x4000000000000000)

// Meant to be internal but included in flags so it's usable from vissprite_t
#define MF_PLAYERSPRITE   LONGLONG(0x8000000000000000) // player graphic (eg. wielded weapon)

// These are internal flags not exposed in dehacked
// (some degree of opaqueness is good, to avoid compatibility woes)
enum {
  MIF_FALLING     = 0x00000001, // Object is falling
  MIF_ARMED       = 0x00000002, // Object is armed (for MF_TOUCHY objects)
  MIF_RESURRECTED = 0x00000004, // Object has been resurrected
};

// MBF21 thing flags ("MBF21 Bits" dehacked field).  These live in a
// separate flags2 namespace because the main flags field is full.
// Values are fixed by the MBF21 spec and must not be renumbered.
#define MF2_LOGRAV        0x00000001 /* lower gravity (1/8) */
#define MF2_SHORTMRANGE   0x00000002 /* short missile range (archvile) */
#define MF2_DMGIGNORED    0x00000004 /* other things ignore its attacks (archvile) */
#define MF2_NORADIUSDMG   0x00000008 /* doesn't take splash damage */
#define MF2_FORCERADIUSDMG 0x00000010 /* causes splash damage even if target shouldn't */
#define MF2_HIGHERMPROB   0x00000020 /* higher missile attack probability (cyberdemon) */
#define MF2_RANGEHALF     0x00000040 /* use half distance for missile attack probability */
#define MF2_NOTHRESHOLD   0x00000080 /* no targeting threshold (archvile) */
#define MF2_LONGMELEE     0x00000100 /* long melee range (revenant) */
#define MF2_BOSS          0x00000200 /* full volume see/death sound & splash immunity */
#define MF2_MAP07BOSS1    0x00000400 /* tag 666 "boss" on doom2 map 7 (mancubus) */
#define MF2_MAP07BOSS2    0x00000800 /* tag 667 "boss" on doom2 map 7 (arachnotron) */
#define MF2_E1M8BOSS      0x00001000 /* E1M8 boss (baron) */
#define MF2_E2M8BOSS      0x00002000 /* E2M8 boss (cyberdemon) */
#define MF2_E3M8BOSS      0x00004000 /* E3M8 boss (mastermind) */
#define MF2_E4M6BOSS      0x00008000 /* E4M6 boss (cyberdemon) */
#define MF2_E4M8BOSS      0x00010000 /* E4M8 boss (mastermind) */
#define MF2_RIP           0x00020000 /* ripper projectile (does not disappear on impact) */
#define MF2_FULLVOLSOUNDS 0x00040000 /* full volume see/death sounds */

/* Raven (Heretic/Hexen) thing flags.  The fork's flags2 field doubles as the
 * MBF21 flag word (bits 0..18 above), so these occupy free bits 19 and up.
 * They are deliberately NOT given dsda-doom's bit values: dsda uses a single
 * unified namespace where the MBF21 names take different bits than this fork
 * assigns them.  What matters is internal consistency -- Raven code sets and
 * tests these by name -- so any free bits work, and keeping the MBF21 bits
 * untouched protects the existing DSDHacked/MBF21 behaviour.  64-bit (ull)
 * because flags2 is uint64_t.  Names already present above (e.g. MF2_LOGRAV)
 * have the same meaning for Raven and are reused as-is. */
#define MF2_WINDTHRUST    0x0000000000100000ull /* pushed by wind */
#define MF2_FLOORBOUNCE   0x0000000000200000ull /* bounces off the floor */
#define MF2_THRUGHOST     0x0000000000400000ull /* missile passes through ghosts */
#define MF2_FLY           0x0000000000800000ull /* fly mode active */
#define MF2_FOOTCLIP      0x0000000001000000ull /* feet may be clipped */
#define MF2_SPAWNFLOAT    0x0000000002000000ull /* spawn at random float z */
#define MF2_NOTELEPORT    0x0000000004000000ull /* does not teleport */
#define MF2_PUSHABLE      0x0000000008000000ull /* can be pushed by others */
#define MF2_SLIDE         0x0000000010000000ull /* slides against walls */
#define MF2_ONMOBJ        0x0000000020000000ull /* resting on top of another mobj */
#define MF2_PASSMOBJ      0x0000000040000000ull /* z block checking (pass over/under) */
#define MF2_CANNOTPUSH    0x0000000080000000ull /* cannot push pushables */
#define MF2_FEETARECLIPPED 0x0000000100000000ull /* feet currently clipped */
#define MF2_FIREDAMAGE    0x0000000200000000ull /* does fire damage */
#define MF2_NODMGTHRUST   0x0000000400000000ull /* no thrust on damage */
#define MF2_TELESTOMP     0x0000000800000000ull /* can telestomp */
#define MF2_FLOATBOB      0x0000001000000000ull /* float-bob z movement */
#define MF2_DONTDRAW      0x0000002000000000ull /* no vissprite */
#define MF2_IMPACT        0x0000004000000000ull /* missile activates impact specials */
#define MF2_PUSHWALL      0x0000008000000000ull /* can push walls */
#define MF2_MCROSS        0x0000010000000000ull /* activates monster-cross lines */
#define MF2_PCROSS        0x0000020000000000ull /* activates projectile-cross lines */
#define MF2_CANTLEAVEFLOORPIC 0x0000040000000000ull /* stay within a floor type */
#define MF2_NONSHOOTABLE  0x0000080000000000ull /* non-shootable but solid */
#define MF2_INVULNERABLE  0x0000100000000000ull /* invulnerable */
#define MF2_DORMANT       0x0000200000000000ull /* dormant */
#define MF2_ICEDAMAGE     0x0000400000000000ull /* does ice damage */
#define MF2_SEEKERMISSILE 0x0000800000000000ull /* seeker missile */
#define MF2_REFLECTIVE    0x0001000000000000ull /* reflects missiles */
#define MF2_CANUSEWALLS   0x0002000000000000ull /* can activate use lines */
#define MF2_COUNTSECRET   0x0004000000000000ull /* pickup counts as secret */
#define MF2_BLASTED       0x0008000000000000ull /* blasted by Hexen disc */

/* Heretic weapon-ammo pickup amounts (encoded in the spawnhealth field of
 * the weapon mobjinfo entries). */
#define AMMO_GWND_WIMPY 10
#define AMMO_GWND_HEFTY 50
#define AMMO_CBOW_WIMPY 5
#define AMMO_CBOW_HEFTY 20
#define AMMO_BLSR_WIMPY 10
#define AMMO_BLSR_HEFTY 25
#define AMMO_SKRD_WIMPY 20
#define AMMO_SKRD_HEFTY 100
#define AMMO_PHRD_WIMPY 1
#define AMMO_PHRD_HEFTY 10
#define AMMO_MACE_WIMPY 20
#define AMMO_MACE_HEFTY 100


// Map Object definition.
//
//
// killough 2/20/98:
//
// WARNING: Special steps must be taken in p_saveg.c if C pointers are added to
// this mobj_s struct, or else savegames will crash when loaded. See p_saveg.c.
// Do not add "struct mobj_s *fooptr" without adding code to p_saveg.c to
// convert the pointers to ordinals and back for savegames. This was the whole
// reason behind monsters going to sleep when loading savegames (the "target"
// pointer was simply nullified after loading, to prevent Doom from crashing),
// and the whole reason behind loadgames crashing on savegames of AV attacks.
//

// killough 9/8/98: changed some fields to shorts,
// for better memory usage (if only for cache).
/* cph 2006/08/28 - move Prev[XYZ] fields to the end of the struct. Add any
 * other new fields to the end, and make sure you don't break savegames! */

/* Heretic: general-purpose actor scratch.  Many Heretic codepointers stash
 * either an int (.i) or a mobj pointer (.m) per actor. */
typedef struct
{
    int i;
    struct mobj_s *m;
} specialval_t;

typedef struct mobj_s
{
    // List: thinker links.
    thinker_t           thinker;

    // Info for drawing: position.
    fixed_t             x;
    fixed_t             y;
    fixed_t             z;

    // More list: links in sector (if needed)
    struct mobj_s*      snext;
    struct mobj_s**     sprev; // killough 8/10/98: change to ptr-to-ptr

    //More drawing info: to determine current sprite.
    angle_t             angle;  // orientation (yaw)
    angle_t             pitch;  // looking up/down angle
    spritenum_t         sprite; // used to find patch_t and flip value
    int                 frame;  // might be ORed with FF_FULLBRIGHT

    // Interaction info, by BLOCKMAP.
    // Links in blocks (if needed).
    struct mobj_s*      bnext;
    struct mobj_s**     bprev; // killough 8/11/98: change to ptr-to-ptr

    struct subsector_s* subsector;

    // The closest interval over all contacted Sectors.
    fixed_t             floorz;
    fixed_t             ceilingz;

    // killough 11/98: the lowest floor over all contacted Sectors.
    fixed_t             dropoffz;

    // For movement checking.
    fixed_t             radius;
    fixed_t             height;

    // Momentums, used to update position.
    fixed_t             momx;
    fixed_t             momy;
    fixed_t             momz;

    // If == validcount, already checked.
    int                 validcount;

    mobjtype_t          type;
    mobjinfo_t*         info;   // &mobjinfo[mobj->type]

    int                 tics;   // state tic counter
    state_t*            state;
    uint64_t            flags;
    uint64_t            flags2;    /* MBF21 thing flags (MF2_*) */
    int                 intflags;  // killough 9/15/98: internal flags
    int                 health;

    // Movement direction, movement generation (zig-zagging).
    short               movedir;        // 0-7
    short               movecount;      // when 0, select a new dir
    short               strafecount;    // killough 9/8/98: monster strafing

    // Thing being chased/attacked (or NULL),
    // also the originator for missiles.
    struct mobj_s*      target;

    // Reaction time: if non 0, don't attack yet.
    // Used by player to freeze a bit after teleporting.
    short               reactiontime;

    // If >0, the current target will be chased no
    // matter what (even if shot by another object)
    short               threshold;

    // killough 9/9/98: How long a monster pursues a target.
    short               pursuecount;

    short               gear; // killough 11/98: used in torque simulation

    // Additional info record for player avatars only.
    // Only valid if type == MT_PLAYER
    struct player_s*    player;

    // Player number last looked for.
    short               lastlook;

    // For nightmare respawn.
    mapthing_t          spawnpoint;

    // Thing being chased/attacked for tracers.
    struct mobj_s*      tracer;

    // new field: last known enemy -- killough 2/15/98
    struct mobj_s*      lastenemy;

    /* Hexen hub travel: index assigned while archiving a map's mobjs so
     * cross-references can be restored (sv_save.c). */
    int                 archiveNum;

    // killough 8/2/98: friction properties part of sectors,
    // not objects -- removed friction properties from here
    // e6y: restored friction properties here
    // Friction values for the sector the object is in
    int friction;                                           // phares 3/17/98
    int movefactor;

    // a linked list of sectors where this object appears
    struct msecnode_s* touching_sectorlist;                 // phares 3/14/98

    fixed_t             PrevX;
    fixed_t             PrevY;
    fixed_t             PrevZ;

    // Extra id based on thing type that's used in MUSINFO
    short               iden_num;

    fixed_t             pad; // cph - needed so I can get the size unambiguously on amd64

    /* Heretic actor scratch (inert for Doom actors, which never touch them). */
    specialval_t        special1;
    specialval_t        special2;
    int                 special_args[5];
    short               special;    /* Hexen: action special fired on death/use */
    short               tid;        /* Hexen: thing id for TID lookups */
    int                 damage;     /* Heretic: per-missile damage override */

    /* Raven (Hexen/Heretic): how far the sprite is sunk into the floor, used
     * by liquid terrain and the burrowing Serpent.  Appended at the end of
     * the struct so it does not shift any existing field offsets.  Stored
     * here so the actor logic works; sprite-render floorclipping is not
     * applied yet. */
    fixed_t             floorclip;

    /* DECORATE user variables: lazily allocated per-actor int storage,
     * indexed by the slots its actor type declares with "var int".  Saved
     * by P_ArchiveZDoom. */
    int                *user_vars;

    /* DECORATE custom colour remap: a 256-byte palette translation table
     * built from the actor's Translation property (e.g. the recoloured imp
     * fireball), or NULL.  Points into a long-lived table owned by the
     * DECORATE registrar, so it is not freed per-actor.  Saved by its number. */
    const uint8_t      *translation;

    // SEE WARNING ABOVE ABOUT POINTER FIELDS!!!
} mobj_t;

// External declarations (fomerly in p_local.h) -- killough 5/2/98

#define VIEWHEIGHT      (41*FRACUNIT)

#define GRAVITY         FRACUNIT
#define MAXMOVE         (30*FRACUNIT)

#define ONFLOORZ        INT_MIN
#define ONCEILINGZ      INT_MAX

// Time interval for item respawning.
#define ITEMQUESIZE     128
int P_ItemQueue(int i, int *words, int count);

#define FLOATSPEED      (FRACUNIT*4)
#define STOPSPEED       (FRACUNIT/16)

// killough 11/98:
// For torque simulation:

#define OVERDRIVE 6
#define MAXGEAR (OVERDRIVE+16)

// killough 11/98:
// Whether an object is "sentient" or not. Used for environmental influences.
#define sentient(mobj) ((mobj)->health > 0 && (mobj)->info->seestate)

extern int iquehead;
extern int iquetail;

void    P_RespawnSpecials(void);
mobj_t  *P_SpawnMobj(fixed_t x, fixed_t y, fixed_t z, mobjtype_t type);
void    P_RemoveMobj(mobj_t *th);
void    P_PlayersForget (const mobj_t *mobj);

/* Hexen thing-id (TID) list. */
void    P_CreateTIDList(void);
void    P_FreeTIDList(void);
void    P_InsertMobjIntoTIDList(mobj_t *mobj, short tid);
void    P_RemoveMobjFromTIDList(mobj_t *mobj);
/* the list as it is, for a savegame; a gap is NULL */
int     P_TIDListSize(void);
mobj_t *P_TIDListGet(int i);
void    P_TIDListPut(int i, mobj_t *mobj);  /* and ends it there */
void    P_RipperBlood(mobj_t *mo, mobj_t *bleeder);
void    P_ResetBloodQueue(void); /* persistent-state blood ring */
void    P_BloodSplatter(fixed_t x, fixed_t y, fixed_t z, mobj_t *originator);
void    P_BloodSplatter2(fixed_t x, fixed_t y, fixed_t z, mobj_t *originator);
mobj_t *P_FindMobjFromTID(short tid, int *searchPosition);
extern short hexen_thing_tid;
extern short hexen_thing_height;
extern int   hexen_thing_args[5];
extern int   hexen_thing_special;
dbool   P_SetMobjState(mobj_t *mobj, statenum_t state);
void    P_MobjThinker(mobj_t *mobj);
void    P_SpawnPuff(fixed_t x, fixed_t y, fixed_t z);
void    P_SpawnBlood(fixed_t x, fixed_t y, fixed_t z, int damage);
mobj_t  *P_SpawnMissile(mobj_t *source, mobj_t *dest, mobjtype_t type);
mobj_t  *P_SpawnPlayerMissile(mobj_t *source, mobjtype_t type);
/* Hexen: P_SPMAngle variant spawning at a caller-supplied position. */
mobj_t  *P_SPMAngleXYZ(mobj_t *source, fixed_t x, fixed_t y, fixed_t z,
                       mobjtype_t type, angle_t angle);
mobj_t  *P_SPMAngle(mobj_t *source, mobjtype_t type, angle_t angle);
mobj_t  *P_SpawnMissileAngle(mobj_t *source, mobjtype_t type, angle_t angle, fixed_t momz);
mobj_t  *P_SpawnMissileAngleSpeed(mobj_t *source, mobjtype_t type, angle_t angle, fixed_t momz, fixed_t speed);
mobj_t  *P_SpawnMissileXYZ(fixed_t x, fixed_t y, fixed_t z, mobj_t *source, mobj_t *dest, mobjtype_t type);
mobj_t  *P_SpawnKoraxMissile(fixed_t x, fixed_t y, fixed_t z, mobj_t *source, mobj_t *dest, mobjtype_t type);
void     P_ThrustMobj(mobj_t *mo, angle_t angle, fixed_t move);
void     P_BlasterMobjThinker(mobj_t *mobj);
int      P_FaceMobj(mobj_t *source, mobj_t *target, angle_t *delta);
mobj_t  *P_RoughTargetSearch(mobj_t *mo, angle_t fov, int distance);
dbool   P_IsDoomnumAllowed(int doomnum);
void    P_SpawnMapThing (const mapthing_t*  mthing);
extern dbool p_thing_counted;   /* by it, and no more */
int     P_TypeOfMapThing(int doomednum);
void    P_SpawnPlayer(int n, const mapthing_t *mthing);
void    P_CheckMissileSpawn(mobj_t*);  // killough 8/2/98
void    P_ExplodeMissile(mobj_t*);    // killough
int P_HitFloor(mobj_t *thing); /* terrain splash; returns the floortype_t */
#endif
