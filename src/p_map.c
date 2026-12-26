/* Emacs style mode select   -*- C++ -*-
 *-----------------------------------------------------------------------------
 *
 *
 *  PrBoom: a Doom port merged with LxDoom and LSDLDoom
 *  based on BOOM, a modified and improved DOOM engine
 *  Copyright (C) 1999 by
 *  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
 *  Copyright (C) 1999-2004 by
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
 *  Movement, collision handling.
 *  Shooting and aiming.
 *
 *-----------------------------------------------------------------------------*/

#include "doomstat.h"
#include "r_main.h"
#include "p_mobj.h"
#include "p_maputl.h"
#include "p_map.h"
#include "u_decorate.h"
#include "p_conversation.h"
#include "p_slope.h"
#include "p_setup.h"
#include "p_tick.h"
#include "p_spec.h"
#include "map_format.h"
#include "hexen/p_spec_hexen.h"
#include "hexen/p_acs.h"

extern mobjtype_t PuffType;   /* puff actor the next hitscan/melee spawns */
#include "s_sound.h"
#include "sounds.h"
#include "p_inter.h"
#include "u_zsecact.h"
#include "p_ffloor.h"
#include "m_random.h"
#include "m_bbox.h"
#include "lprintf.h"
#include "r_decal.h"

#ifdef PSX
#include <stddef.h>
#endif

static mobj_t    *tmthing;
subsector_t *found_subsector;
fixed_t found_x, found_y;
mobj_t *ffloor_clip_thing;   /* p_maputl's 3D-floor opening clip context */

/* Raven (Hexen/Heretic): the most recent thing that blocked a move -- read
 * by missile-impact codepointers (e.g. the Cleric Flame Strike) to know what
 * was hit.  Only maintained for Raven games. */
mobj_t *BlockingMobj;
static fixed_t   tmx;
static fixed_t   tmy;
static int pe_x; // Pain Elemental position for Lost Soul checks // phares
static int pe_y; // Pain Elemental position for Lost Soul checks // phares
static int ls_x; // Lost Soul position for Lost Soul checks      // phares
static int ls_y; // Lost Soul position for Lost Soul checks      // phares

// If "floatok" TRUE, move would be ok
// if within "tmfloorz - tmceilingz".

dbool   floatok;

/* killough 11/98: if "felldown" TRUE, object was pushed down ledge */
dbool   felldown;

// The tm* items are used to hold information globally, usually for
// line or object intersection checking

fixed_t   tmbbox[4];  // bounding box for line intersection checks
fixed_t   tmfloorz;   // floor you'd hit if free to fall
fixed_t   tmceilingz; // ceiling of sector you're in
fixed_t   tmdropoffz; // dropoff on other side of line you're crossing

// keep track of the line that lowers the ceiling,
// so missiles don't explode against sky hack walls

line_t    *ceilingline;
line_t        *blockline;    /* killough 8/11/98: blocking linedef */
line_t        *floorline;    /* killough 8/1/98: Highest touched floor */
static int    tmunstuck;     /* killough 8/1/98: whether to allow unsticking */

// keep track of special lines as they are hit,
// but don't process them until the move is proven valid

// 1/11/98 killough: removed limit on special lines crossed
line_t **spechit;                // new code -- killough
static int spechit_max;          // killough

int numspechit;

/* Releases the crossed-special-lines list.  The array is grown to a
 * high-water mark and reused, so the capacity has to fall back to zero
 * with the pointer for the next session to allocate its own. */
void P_MapDeinit(void)
{
   Z_Free(spechit);
   spechit     = NULL;
   spechit_max = 0;
   numspechit  = 0;
}

// Temporary holder for thing_sectorlist threads
msecnode_t* sector_list = NULL;                             // phares 3/16/98

//
// TELEPORT MOVE
//

//
// PIT_StompThing
//

static dbool telefrag;   /* killough 8/9/98: whether to telefrag at exit */

dbool PIT_StompThing (mobj_t* thing)
{
  fixed_t blockdist;

  // phares 9/10/98: moved this self-check to start of routine

  // don't clip against self

  if (thing == tmthing)
    return TRUE;

  if (!(thing->flags & MF_SHOOTABLE)) // Can't shoot it? Can't stomp it!
    return TRUE;

  blockdist = thing->radius + tmthing->radius;

  if (D_abs(thing->x - tmx) >= blockdist || D_abs(thing->y - tmy) >= blockdist)
    return TRUE; // didn't hit it

  // monsters don't stomp things except on boss level
  if (!telefrag)  // killough 8/9/98: make consistent across all levels
    return FALSE;

  P_DamageMobj (thing, tmthing, tmthing, 10000); // Stomp!

  return TRUE;
}


/*
 * killough 8/28/98:
 *
 * P_GetFriction()
 *
 * Returns the friction associated with a particular mobj.
 */

int P_GetFriction(const mobj_t *mo, int *frictionfactor)
{
  int friction = ORIG_FRICTION;
  int movefactor = ORIG_FRICTION_FACTOR;
  const msecnode_t *m;
  const sector_t *sec;

  /* Assign the friction value to objects on the floor, non-floating,
   * and clipped. Normally the object's friction value is kept at
   * ORIG_FRICTION and this thinker changes it for icy or muddy floors.
   *
   * When the object is straddling sectors with the same
   * floorheight that have different frictions, use the lowest
   * friction value (muddy has precedence over icy).
   */

  if (!(mo->flags & (MF_NOCLIP|MF_NOGRAVITY))
      && (mbf_features || (mo->player && !compatibility)) &&
      variable_friction)
    for (m = mo->touching_sectorlist; m; m = m->m_tnext)
      if ((sec = m->m_sector)->special & FRICTION_MASK &&
    (sec->friction < friction || friction == ORIG_FRICTION) &&
    (mo->z <= sec->floorheight ||
     (sec->heightsec != -1 &&
      mo->z <= sectors[sec->heightsec].floorheight &&
      mbf_features)))
  friction = sec->friction, movefactor = sec->movefactor;

  if (frictionfactor)
    *frictionfactor = movefactor;

  return friction;
}

/* phares 3/19/98
 * P_GetMoveFactor() returns the value by which the x,y
 * movements are multiplied to add to player movement.
 *
 * killough 8/28/98: rewritten
 */

int P_GetMoveFactor(mobj_t *mo, int *frictionp)
{
  int movefactor, friction;

  //e6y
  if (!mbf_features)
  {
    int momentum;

    movefactor = ORIG_FRICTION_FACTOR;

    if (!compatibility && variable_friction &&
      !(mo->flags & (MF_NOGRAVITY | MF_NOCLIP)))
    {
      friction = mo->friction;
      if (friction == ORIG_FRICTION)            // normal floor
        ;
      else if (friction > ORIG_FRICTION)        // ice
      {
        movefactor = mo->movefactor;
        mo->movefactor = ORIG_FRICTION_FACTOR;  // reset
      }
      else                                      // sludge
      {

        // phares 3/11/98: you start off slowly, then increase as
        // you get better footing

        momentum = (P_AproxDistance(mo->momx,mo->momy));
        movefactor = mo->movefactor;
        if (momentum > MORE_FRICTION_MOMENTUM<<2)
          movefactor <<= 3;

        else if (momentum > MORE_FRICTION_MOMENTUM<<1)
          movefactor <<= 2;

        else if (momentum > MORE_FRICTION_MOMENTUM)
          movefactor <<= 1;

        mo->movefactor = ORIG_FRICTION_FACTOR;  // reset
      }
    }                                                       //     ^

    return(movefactor);                                       //     |
  }

  // If the floor is icy or muddy, it's harder to get moving. This is where
  // the different friction factors are applied to 'trying to move'. In
  // p_mobj.c, the friction factors are applied as you coast and slow down.

  if ((friction = P_GetFriction(mo, &movefactor)) < ORIG_FRICTION)
    {
      // phares 3/11/98: you start off slowly, then increase as
      // you get better footing

     int momentum = P_AproxDistance(mo->momx,mo->momy);

     if (momentum > MORE_FRICTION_MOMENTUM<<2)
       movefactor <<= 3;
     else if (momentum > MORE_FRICTION_MOMENTUM<<1)
       movefactor <<= 2;
     else if (momentum > MORE_FRICTION_MOMENTUM)
       movefactor <<= 1;
    }

  if (frictionp)
    *frictionp = friction;

  return movefactor;
}

//
// P_TeleportMove
//

dbool P_TeleportMove (mobj_t* thing,fixed_t x,fixed_t y, dbool boss)
{
  int     xl;
  int     xh;
  int     yl;
  int     yh;
  int     bx;
  int     by;

  subsector_t*  newsubsec;

  /* killough 8/9/98: make telefragging more consistent, preserve compatibility */
  telefrag = thing->player ||
    (!comp[comp_telefrag] ? boss : (gamemap==30));

  // kill anything occupying the position

  tmthing = ffloor_clip_thing = thing;

  tmx = x;
  tmy = y;

  tmbbox[BOXTOP] = y + tmthing->radius;
  tmbbox[BOXBOTTOM] = y - tmthing->radius;
  tmbbox[BOXRIGHT] = x + tmthing->radius;
  tmbbox[BOXLEFT] = x - tmthing->radius;

  newsubsec = R_PointInSubsector (x,y);
  ceilingline = NULL;

  // The base floor/ceiling is from the subsector
  // that contains the point.
  // Any contacted lines the step closer together
  // will adjust them.

  tmfloorz = tmdropoffz = P_FloorZAtPoint(newsubsec->sector, x, y);
  tmceilingz = P_CeilingZAtPoint(newsubsec->sector, x, y);
  if (newsubsec->sector->ffloors)
  {
    tmfloorz = P_FFloorAdjustFloorZ(newsubsec->sector, x, y, thing->z,
                                    thing->height, tmfloorz);
    tmdropoffz = tmfloorz;
    tmceilingz = P_FFloorAdjustCeilingZ(newsubsec->sector, x, y, thing->z,
                                        thing->height, tmceilingz);
  }

  validcount++;
  numspechit = 0;

  // stomp on any things contacted

  xl = (tmbbox[BOXLEFT] - bmaporgx - MAXRADIUS)>>MAPBLOCKSHIFT;
  xh = (tmbbox[BOXRIGHT] - bmaporgx + MAXRADIUS)>>MAPBLOCKSHIFT;
  yl = (tmbbox[BOXBOTTOM] - bmaporgy - MAXRADIUS)>>MAPBLOCKSHIFT;
  yh = (tmbbox[BOXTOP] - bmaporgy + MAXRADIUS)>>MAPBLOCKSHIFT;

  for (bx=xl ; bx<=xh ; bx++)
    for (by=yl ; by<=yh ; by++)
      if (!P_BlockThingsIterator(bx,by,PIT_StompThing))
        return FALSE;

  // the move is ok,
  // so unlink from the old position & link into the new position

  {
    sector_t *zsa_oldsector = thing->subsector->sector;

  P_UnsetThingPosition (thing);

  thing->floorz = tmfloorz;
  thing->ceilingz = tmceilingz;
  thing->dropoffz = tmdropoffz;        // killough 11/98

  thing->x = x;
  thing->y = y;

  P_SetThingPosition (thing);

  /* ZDoom sector actions: teleport arrivals fire the destination
   * sector's Enter (silent-teleport chains rely on this) */
  if (map_format.zdoom && thing->player &&
      thing->subsector->sector != zsa_oldsector)
    U_ZSecActTrigger(thing->subsector->sector, ZSECACT_ENTER, thing);
  }

  thing->PrevX = x;
  thing->PrevY = y;
  thing->PrevZ = thing->floorz;

  return TRUE;
}


//
// MOVEMENT ITERATOR FUNCTIONS
//

// e6y: Spechits overrun emulation code
static void SpechitOverrun(line_t *ld);

//                                                                  // phares
// PIT_CrossLine                                                    //   |
// Checks to see if a PE->LS trajectory line crosses a blocking     //   V
// line. Returns FALSE if it does.
//
// tmbbox holds the bounding box of the trajectory. If that box
// does not touch the bounding box of the line in question,
// then the trajectory is not blocked. If the PE is on one side
// of the line and the LS is on the other side, then the
// trajectory is blocked.
//
// Currently this assumes an infinite line, which is not quite
// correct. A more correct solution would be to check for an
// intersection of the trajectory and the line, but that takes
// longer and probably really isn't worth the effort.
//

static // killough 3/26/98: make static
dbool PIT_CrossLine (line_t* ld)
{
  if (!(ld->flags & ML_TWOSIDED) ||
      (ld->flags & (ML_BLOCKING|ML_BLOCKMONSTERS)))
    if (!(tmbbox[BOXLEFT]   > ld->bbox[BOXRIGHT]  ||
          tmbbox[BOXRIGHT]  < ld->bbox[BOXLEFT]   ||
          tmbbox[BOXTOP]    < ld->bbox[BOXBOTTOM] ||
          tmbbox[BOXBOTTOM] > ld->bbox[BOXTOP]))
      if (P_PointOnLineSide(pe_x,pe_y,ld) != P_PointOnLineSide(ls_x,ls_y,ld))
        return(FALSE);  // line blocks trajectory                   //   ^
  return(TRUE); // line doesn't block trajectory                    //   |
}                                                                   // phares


/* killough 8/1/98: used to test intersection between thing and line
 * assuming NO movement occurs -- used to avoid sticky situations.
 */

static int untouched(line_t *ld)
{
  fixed_t x, y, tmbbox[4];
  return
    (tmbbox[BOXRIGHT] = (x=tmthing->x)+tmthing->radius) <= ld->bbox[BOXLEFT] ||
    (tmbbox[BOXLEFT] = x-tmthing->radius) >= ld->bbox[BOXRIGHT] ||
    (tmbbox[BOXTOP] = (y=tmthing->y)+tmthing->radius) <= ld->bbox[BOXBOTTOM] ||
    (tmbbox[BOXBOTTOM] = y-tmthing->radius) >= ld->bbox[BOXTOP] ||
    P_BoxOnLineSide(tmbbox, ld) != -1;
}

//
// PIT_CheckLine
// Adjusts tmfloorz and tmceilingz as lines are contacted
//

static // killough 3/26/98: make static
dbool PIT_CheckLine (line_t* ld)
{
  if (tmbbox[BOXRIGHT] <= ld->bbox[BOXLEFT]
   || tmbbox[BOXLEFT] >= ld->bbox[BOXRIGHT]
   || tmbbox[BOXTOP] <= ld->bbox[BOXBOTTOM]
   || tmbbox[BOXBOTTOM] >= ld->bbox[BOXTOP] )
    return TRUE; // didn't hit it

  if (P_BoxOnLineSide(tmbbox, ld) != -1)
    return TRUE; // didn't hit it

  // A line has been hit

  // The moving thing's destination position will cross the given line.
  // If this should not be allowed, return FALSE.
  // If the line is special, keep track of it
  // to process later if the move is proven ok.
  // NOTE: specials are NOT sorted by order,
  // so two special lines that are only 8 pixels apart
  // could be crossed in either order.

  // killough 7/24/98: allow player to move out of 1s wall, to prevent sticking
  if (!ld->backsector) // one sided line
    {
      /* Heretic: missiles hitting a one-sided special wall remember it so
       * the failed move can gun-trigger it (vanilla PIT_CheckLine +
       * CheckMissileImpact). */
      if (heretic && (tmthing->flags & MF_MISSILE) && ld->special)
      {
        if (numspechit >= spechit_max)
        {
          spechit_max = spechit_max ? spechit_max * 2 : 8;
          spechit = Z_Realloc(spechit, sizeof *spechit * spechit_max, PU_STATIC, 0);
        }
        spechit[numspechit++] = ld;
      }

      /* Hexen: a thing running or shooting into a wall fires its push or
       * impact activation (vanilla PIT_CheckLine; blasted things take
       * impact damage here too). */
      if (hexen)
      {
        if (tmthing->flags2 & MF2_BLASTED)
          P_DamageMobj(tmthing, NULL, NULL, (int)(tmthing->info->mass >> 5));
        P_CheckForPushSpecial(ld, 0, tmthing);
      }
      blockline = ld;
      return tmunstuck && !untouched(ld) &&
  FixedMul(tmx-tmthing->x,ld->dy) > FixedMul(tmy-tmthing->y,ld->dx);
    }

  // killough 8/10/98: allow bouncing objects to pass through as missiles
  if (!(tmthing->flags & (MF_MISSILE | MF_BOUNCES)))
    {
      if (ld->flags & ML_BLOCKING ||        // explicitly blocking everything
          /* MBF21: line blocks players (bit 13).  Hexen-format maps use
           * bit 13 for ZDoom's monsters-can-activate (sanitized away at
           * load) and bit 12 as part of the activation field, so the
           * MBF21 reading only applies to Doom-format maps. */
          (mbf21_features && !map_format.hexen && tmthing->player &&
           (ld->flags & ML_BLOCKPLAYERS)))
        {
          if (hexen)
          {
            if (tmthing->flags2 & MF2_BLASTED)
              P_DamageMobj(tmthing, NULL, NULL, (int)(tmthing->info->mass >> 5));
            P_CheckForPushSpecial(ld, 0, tmthing);
          }
          return tmunstuck && !untouched(ld);  // killough 8/1/98: allow escape
        }

      // killough 8/9/98: monster-blockers don't affect friends
      if (!(tmthing->flags & MF_FRIEND || tmthing->player)
    && (ld->flags & ML_BLOCKMONSTERS ||
        /* MBF21: line blocks land (non-floating) monsters (bit 12).
         * On hexen-format maps bit 12 belongs to the activation field
         * (any SPAC of push/pcross would read as this), so Doom-format
         * maps only. */
        (mbf21_features && !map_format.hexen &&
         (ld->flags & ML_BLOCKLANDMONSTERS) &&
         !(tmthing->flags & MF_FLOAT))))
  return FALSE; // block monsters only
    }

  // set openrange, opentop, openbottom
  // these define a 'window' from one sector to another across this line

  P_LineOpeningAt(ld, tmx, tmy);    /* heights at the move point (slopes) */

  // adjust floor & ceiling heights

  if (opentop < tmceilingz)
    {
      tmceilingz = opentop;
      ceilingline = ld;
      blockline = ld;
    }

  if (openbottom > tmfloorz)
    {
      tmfloorz = openbottom;
      floorline = ld;          // killough 8/1/98: remember floor linedef
      blockline = ld;
    }

  if (lowfloor < tmdropoffz)
    tmdropoffz = lowfloor;

  // if contacted a special line, add it to the list

  if (ld->special)
    {
      // 1/11/98 killough: remove limit on lines hit, by array doubling
      if (numspechit >= spechit_max) {
        spechit_max = spechit_max ? spechit_max*2 : 8;
	spechit = Z_Realloc(spechit,sizeof *spechit*spechit_max, PU_STATIC, 0); // killough
      }
      spechit[numspechit++] = ld;
      // e6y: Spechits overrun emulation code
      if (numspechit >= 8 && demo_compatibility)
        SpechitOverrun(ld);
    }

  return TRUE;
}

//
// PIT_CheckThing
//

/* MBF21: decide whether a projectile from source may NOT damage target,
 * based on projectile groups.  A PG_GROUPLESS target has no immunity even
 * to its own species; a PG_DEFAULT target keeps vanilla same-species
 * immunity; otherwise things in the same group are mutually immune.  Only
 * consulted under mbf21_features, so vanilla behaviour is unchanged. */
static dbool P_ProjectileImmune(mobj_t *target, mobj_t *source)
{
  return
    ( /* PG_GROUPLESS means no immunity, even to own species */
      mobjinfo[target->type].projectile_group != PG_GROUPLESS ||
      target == source
    ) &&
    (
      ( /* default behaviour, and things are the same type */
        mobjinfo[target->type].projectile_group == PG_DEFAULT &&
        source->type == target->type
      ) ||
      ( /* special behaviour, and things share a group */
        mobjinfo[target->type].projectile_group != PG_DEFAULT &&
        mobjinfo[target->type].projectile_group == mobjinfo[source->type].projectile_group
      )
    );
}

static dbool PIT_CheckThing(mobj_t *thing) // killough 3/26/98: make static
{
  fixed_t blockdist;
  int damage;

  // killough 11/98: add touchy things
  if (!(thing->flags & (MF_SOLID|MF_SPECIAL|MF_SHOOTABLE|MF_TOUCHY)))
    return TRUE;

  blockdist = thing->radius + tmthing->radius;

  if (D_abs(thing->x - tmx) >= blockdist || D_abs(thing->y - tmy) >= blockdist)
    return TRUE; // didn't hit it

  // killough 11/98:
  //
  // This test has less information content (it's almost always FALSE), so it
  // should not be moved up to first, as it adds more overhead than it removes.

  // don't clip against self

  if (thing == tmthing)
    return TRUE;

  if (raven)
    BlockingMobj = thing;

  /* killough 11/98:
   *
   * TOUCHY flag, for mines or other objects which die on contact with solids.
   * If a solid object of a different type comes in contact with a touchy
   * thing, and the touchy thing is not the sole one moving relative to fixed
   * surroundings such as walls, then the touchy thing dies immediately.
   */

  if (thing->flags & MF_TOUCHY &&                  // touchy object
      tmthing->flags & MF_SOLID &&                 // solid object touches it
      thing->health > 0 &&                         // touchy object is alive
      (thing->intflags & MIF_ARMED ||              // Thing is an armed mine
       sentient(thing)) &&                         // ... or a sentient thing
      (thing->type != tmthing->type ||             // only different species
       thing->type == MT_PLAYER) &&                // ... or different players
      thing->z + thing->height >= tmthing->z &&    // touches vertically
      tmthing->z + tmthing->height >= thing->z &&
      (thing->type ^ MT_PAIN) |                    // PEs and lost souls
      (tmthing->type ^ MT_SKULL) &&                // are considered same
      (thing->type ^ MT_SKULL) |                   // (but Barons & Knights
      (tmthing->type ^ MT_PAIN))                   // are intentionally not)
    {
      P_DamageMobj(thing, NULL, NULL, thing->health);  // kill object
      return TRUE;
    }

  /* Raven MF2_PASSMOBJ things move over and under each other; imps,
   * wizards, and bishops are kept from stacking on their own kind. */
  if (raven && (tmthing->flags2 & MF2_PASSMOBJ))
    {
      if ((tmthing->type == HERETIC_MT_IMP || tmthing->type == HERETIC_MT_WIZARD)
          && (thing->type == HERETIC_MT_IMP || thing->type == HERETIC_MT_WIZARD))
        return FALSE;           /* don't fly over other imps/wizards */
      if (tmthing->type == HEXEN_MT_BISHOP && thing->type == HEXEN_MT_BISHOP)
        return FALSE;           /* don't fly over other bishops */
      if ((hexen ? tmthing->z >= thing->z + thing->height
                 : tmthing->z >  thing->z + thing->height)
          && !(thing->flags & MF_SPECIAL))
        return TRUE;            /* over thing */
      if (tmthing->z + tmthing->height < thing->z
          && !(thing->flags & MF_SPECIAL))
        return TRUE;            /* under thing */
    }

  // check for skulls slamming into things

  if (tmthing->flags & MF_SKULLFLY)
    {
      // A flying skull is smacking something.
      // Determine damage amount, and the skull comes to a dead stop.

      int damage;

      if (hexen && tmthing->type == HEXEN_MT_MINOTAUR)
        {
          /* slamming minotaurs shouldn't move non-creatures */
          if (!(thing->flags & MF_COUNTKILL))
            return FALSE;
        }
      else if (hexen && tmthing->type == HEXEN_MT_HOLY_FX)
        {
          /* The Wraithverge spirit: it latches onto whatever it brushes,
           * chewing at it while it circles -- 12 per bite on monsters, 3 on
           * players and bosses at the cost of its own lifetime, with the
           * holy puff and attack shriek about half the time. */
          if (thing->flags & MF_SHOOTABLE && thing != tmthing->target)
            {
              if (netgame && !deathmatch && thing->player)
                return TRUE;    /* don't attack co-op players */
              if (thing->flags2 & MF2_REFLECTIVE
                  && (thing->player || thing->flags2 & MF2_BOSS))
                {
                  P_SetTarget(&tmthing->special1.m, tmthing->target);
                  P_SetTarget(&tmthing->target, thing);
                  return TRUE;
                }
              if (thing->flags & MF_COUNTKILL || thing->player)
                P_SetTarget(&tmthing->special1.m, thing);
              if (P_Random(pr_heretic) < 96)
                {
                  damage = 12;
                  if (thing->player || thing->flags2 & MF2_BOSS)
                    {
                      damage = 3;
                      /* the ghost burns out faster attacking players/bosses */
                      tmthing->health -= 6;
                    }
                  P_DamageMobj(thing, tmthing, tmthing->target, damage);
                  if (P_Random(pr_heretic) < 128)
                    {
                      P_SpawnMobj(tmthing->x, tmthing->y, tmthing->z,
                                  HEXEN_MT_HOLY_PUFF);
                      S_StartSound(tmthing, hexen_sfx_spirit_attack);
                      if (thing->flags & MF_COUNTKILL
                          && P_Random(pr_heretic) < 128
                          && !S_GetSoundPlayingInfo(thing, hexen_sfx_puppybeat))
                        {
                          if (thing->type == HEXEN_MT_CENTAUR ||
                              thing->type == HEXEN_MT_CENTAURLEADER ||
                              thing->type == HEXEN_MT_ETTIN)
                            S_StartSound(thing, hexen_sfx_puppybeat);
                        }
                    }
                }
              if (thing->health <= 0)
                {
                  tmthing->special1.i = 0;
                  P_SetTarget(&tmthing->special1.m, NULL);
                }
            }
          return TRUE;
        }

      damage = ((P_Random(pr_skullfly)%8)+1)*tmthing->info->damage;

      P_DamageMobj (thing, tmthing, tmthing, damage);

      tmthing->flags &= ~MF_SKULLFLY;
      tmthing->momx = tmthing->momy = tmthing->momz = 0;

      P_SetMobjState (tmthing, raven ? tmthing->info->seestate
                                     : tmthing->info->spawnstate);

      return FALSE;   // stop moving
    }

  /* Raven: a blasted (Disc of Repulsion) thing crashing into another --
   * both take collision damage and the struck monster is shoved along. */
  if ((tmthing->flags2 & MF2_BLASTED) && (thing->flags & MF_SHOOTABLE))
    {
      if (!(thing->flags2 & MF2_BOSS) && (thing->flags & MF_COUNTKILL))
        {
          int damage;
          thing->momx += tmthing->momx;
          thing->momy += tmthing->momy;
          if ((thing->momx + thing->momy) > 3 * FRACUNIT)
            {
              damage = (tmthing->info->mass / 100) + 1;
              P_DamageMobj(thing, tmthing, tmthing, damage);
              damage = (thing->info->mass / 100) + 1;
              P_DamageMobj(tmthing, thing, thing, damage >> 2);
            }
          return FALSE;
        }
    }

  // missiles can hit other things
  // killough 8/10/98: bouncing non-solid things can hit other things too

  if (tmthing->flags & MF_MISSILE || (tmthing->flags & MF_BOUNCES &&
              !(tmthing->flags & MF_SOLID)))
    {
      /* Raven: solid-but-unshootable things and ghosts let the right
       * missiles through. */
      if (raven && (thing->flags2 & MF2_NONSHOOTABLE))
        return TRUE;
      if (raven && (thing->flags & MF_SHADOW) &&
          (tmthing->flags2 & MF2_THRUGHOST))
        return TRUE;

      // see if it went over / under

      if (tmthing->z > thing->z + thing->height)
  return TRUE;    // overhead

      if (tmthing->z+tmthing->height < thing->z)
  return TRUE;    // underneath

      /* Hexen floor-bouncers in flight only collide with solids that are
       * not their own shooter; everything else lets them pass. */
      if (hexen && (tmthing->flags2 & MF2_FLOORBOUNCE))
        return (tmthing->target == thing || !(thing->flags & MF_SOLID))
               ? TRUE : FALSE;

      /* The Arc of Death: the lightning columns zap through every sprite
       * in their path, chewing 3 (9 on centaurs, whose shields are no use)
       * out of whatever they cross each tick they can, shoving it along,
       * spending their own lifetime, and remembering a victim for the
       * connecting zap segments to seek. */
      if (hexen && (tmthing->type == HEXEN_MT_LIGHTNING_FLOOR ||
                    tmthing->type == HEXEN_MT_LIGHTNING_CEILING))
        {
          if (thing->flags & MF_SHOOTABLE && thing != tmthing->target)
            {
              if (thing->info->mass != INT_MAX)
                {
                  thing->momx += tmthing->momx >> 4;
                  thing->momy += tmthing->momy >> 4;
                }
              if ((!thing->player && !(thing->flags2 & MF2_BOSS))
                  || !(leveltime & 1))
                {
                  if (thing->type == HEXEN_MT_CENTAUR ||
                      thing->type == HEXEN_MT_CENTAURLEADER)
                    P_DamageMobj(thing, tmthing, tmthing->target, 9);
                  else
                    P_DamageMobj(thing, tmthing, tmthing->target, 3);
                  if (!S_GetSoundPlayingInfo(tmthing,
                                             hexen_sfx_mage_lightning_zap))
                    S_StartSound(tmthing, hexen_sfx_mage_lightning_zap);
                  if (thing->flags & MF_COUNTKILL && P_Random(pr_heretic) < 64
                      && !S_GetSoundPlayingInfo(thing, hexen_sfx_puppybeat))
                    {
                      if (thing->type == HEXEN_MT_CENTAUR ||
                          thing->type == HEXEN_MT_CENTAURLEADER ||
                          thing->type == HEXEN_MT_ETTIN)
                        S_StartSound(thing, hexen_sfx_puppybeat);
                    }
                }
              tmthing->health--;
              if (tmthing->health <= 0 || thing->health <= 0)
                return FALSE;
              if (tmthing->type == HEXEN_MT_LIGHTNING_FLOOR)
                {
                  if (tmthing->special2.m && !tmthing->special2.m->special1.m)
                    P_SetTarget(&tmthing->special2.m->special1.m, thing);
                }
              else if (!tmthing->special1.m)
                P_SetTarget(&tmthing->special1.m, thing);
            }
          return TRUE;          /* lightning zaps through all sprites */
        }

      if (hexen && tmthing->type == HEXEN_MT_LIGHTNING_ZAP)
        {
          /* the connecting zaps feed their column's victim bookkeeping */
          if (thing->flags & MF_SHOOTABLE && thing != tmthing->target)
            {
              mobj_t *lmo = tmthing->special2.m;
              if (lmo)
                {
                  if (lmo->type == HEXEN_MT_LIGHTNING_FLOOR)
                    {
                      if (lmo->special2.m && !lmo->special2.m->special1.m)
                        P_SetTarget(&lmo->special2.m->special1.m, thing);
                    }
                  else if (!lmo->special1.m)
                    P_SetTarget(&lmo->special1.m, thing);
                  if (!(leveltime & 3))
                    lmo->health--;
                }
            }
        }
      else if (hexen && tmthing->type == HEXEN_MT_MSTAFF_FX2 &&
               thing != tmthing->target)
        {
          /* The Bloodscourge rips through ordinary monsters (10 a touch),
           * only detonating on players, bosses, and the class triad. */
          if (!thing->player && !(thing->flags2 & MF2_BOSS))
            {
              switch (thing->type)
                {
                  case HEXEN_MT_FIGHTER_BOSS:   /* not flagged boss so they */
                  case HEXEN_MT_CLERIC_BOSS:    /* can be blasted around */
                  case HEXEN_MT_MAGE_BOSS:
                    break;
                  default:
                    P_DamageMobj(thing, tmthing, tmthing->target, 10);
                    return TRUE;
                }
            }
        }

      if (tmthing->target &&
          (mbf21_features
           ? P_ProjectileImmune(thing, tmthing->target)
           : (tmthing->target->type == thing->type ||
              (tmthing->target->type == MT_KNIGHT && thing->type == MT_BRUISER)||
              (tmthing->target->type == MT_BRUISER && thing->type == MT_KNIGHT))))
      {
  if (thing == tmthing->target)
    return TRUE;                // Don't hit same species as originator.
  else
    // e6y: Dehacked support - monsters infight
    if (thing->type != MT_PLAYER && !monsters_infight) // Explode, but do no damage.
      return FALSE;         // Let players missile other players.
      }

      // killough 8/10/98: if moving thing is not a missile, no damage
      // is inflicted, and momentum is reduced if object hit is solid.

      if (!(tmthing->flags & MF_MISSILE)) {
  if (!(thing->flags & MF_SOLID)) {
      return TRUE;
  } else {
      tmthing->momx = -tmthing->momx;
      tmthing->momy = -tmthing->momy;
      if (!(tmthing->flags & MF_NOGRAVITY))
        {
    tmthing->momx >>= 2;
    tmthing->momy >>= 2;
        }
      return FALSE;
  }
      }

      if (!(thing->flags & MF_SHOOTABLE))
  return !(thing->flags & MF_SOLID); // didn't do any damage

      /* Hexen: a missile striking a reflective thing (the Centaur's raised
       * shield, the Heresiarch) is blocked without damage; P_XYMovement
       * reflects it off BlockingMobj vanilla-style.  RIP missiles are not
       * reflected.  Damage to the shield bearer is separately shrugged off
       * through MF2_INVULNERABLE in P_DamageMobj. */
      if (hexen && (thing->flags2 & MF2_REFLECTIVE) &&
          !(tmthing->flags2 & MF2_RIP))
        return FALSE;

      /* Raven ripper missiles (the Mage's Wand shots, the Bloodscourge
       * balls): tear through with their own damage dice and a spray of
       * blood, shoving pushable things along, and never stop traversing.
       * The recursion through P_DamageMobj can reset the spechit
       * accounting, so it is cleared the way dsda-doom does. */
      if (raven && (tmthing->flags2 & MF2_RIP))
        {
          if (!(thing->flags & MF_NOBLOOD) &&
              !(thing->flags2 & MF2_REFLECTIVE) &&
              !(thing->flags2 & MF2_INVULNERABLE))
            P_RipperBlood(tmthing, thing);
          if (heretic)
            S_StartSound(tmthing, heretic_sfx_ripslop);
          damage = ((P_Random(pr_heretic) & 3) + 2) * tmthing->info->damage;
          P_DamageMobj(thing, tmthing, tmthing->target, damage);
          if ((thing->flags2 & MF2_PUSHABLE) &&
              !(tmthing->flags2 & MF2_CANNOTPUSH))
            {                   /* push thing */
              thing->momx += tmthing->momx >> 2;
              thing->momy += tmthing->momy >> 2;
            }
          numspechit = 0;
          return TRUE;
        }

      // damage / explode

      damage = ((P_Random(pr_damage)%8)+1)*tmthing->info->damage;
      /* Hexen: a solid missile hit splatters blood (telefrag missiles, the
       * unbleeding, the shielded, and the invulnerable excepted).  The
       * fork's P_BloodSplatter spawns the hexen splatter type, so heretic
       * keeps its current behaviour for now. */
      if (hexen && damage &&
          !(thing->flags & MF_NOBLOOD) &&
          !(thing->flags2 & MF2_REFLECTIVE) &&
          !(thing->flags2 & MF2_INVULNERABLE) &&
          tmthing->type != HEXEN_MT_TELOTHER_FX1 &&
          tmthing->type != HEXEN_MT_TELOTHER_FX2 &&
          tmthing->type != HEXEN_MT_TELOTHER_FX3 &&
          tmthing->type != HEXEN_MT_TELOTHER_FX4 &&
          tmthing->type != HEXEN_MT_TELOTHER_FX5 &&
          P_Random(pr_heretic) < 192)
        P_BloodSplatter(tmthing->x, tmthing->y, tmthing->z, thing);
      if (!raven || damage)
        P_DamageMobj (thing, tmthing, tmthing->target, damage);

      /* MBF21: ripper projectiles pass through and keep travelling rather
       * than exploding on impact, optionally playing a rip sound.  flags2
       * is zero outside complevel 21, so non-ripper missiles are unchanged. */
      if (tmthing->flags2 & MF2_RIP)
        {
          if (tmthing->info->ripsound)
            S_StartSound(tmthing, tmthing->info->ripsound);
          return TRUE; // keep traversing
        }

      // don't traverse any more
      return FALSE;
    }

  /* Raven: pushable things (the pottery) are shoved along by whatever
   * walks into them. */
  if (raven && (thing->flags2 & MF2_PUSHABLE) &&
      !(tmthing->flags2 & MF2_CANNOTPUSH))
    {
      thing->momx += tmthing->momx >> 2;
      thing->momy += tmthing->momy >> 2;
    }

  // check for special pickup

  if (thing->flags & MF_SPECIAL)
    {
      uint64_t solid = thing->flags & MF_SOLID;
      if (tmthing->flags & MF_PICKUP)
  P_TouchSpecialThing(thing, tmthing); // can remove thing
      return !solid;
    }

  // killough 3/16/98: Allow non-solid moving objects to move through solid
  // ones, by allowing the moving thing (tmthing) to move if it's non-solid,
  // despite another solid thing being in the way.
  // killough 4/11/98: Treat no-clipping things as not blocking
  // ...but not in demo_compatibility mode

  return !(thing->flags & MF_SOLID)
    || (!demo_compatibility
        && (thing->flags & MF_NOCLIP || !(tmthing->flags & MF_SOLID)));

  // return !(thing->flags & MF_SOLID);   // old code -- killough
}

// This routine checks for Lost Souls trying to be spawned      // phares
// across 1-sided lines, impassible lines, or "monsters can't   //   |
// cross" lines. Draw an imaginary line between the PE          //   V
// and the new Lost Soul spawn spot. If that line crosses
// a 'blocking' line, then disallow the spawn. Only search
// lines in the blocks of the blockmap where the bounding box
// of the trajectory line resides. Then check bounding box
// of the trajectory vs. the bounding box of each blocking
// line to see if the trajectory and the blocking line cross.
// Then check the PE and LS to see if they're on different
// sides of the blocking line. If so, return TRUE, otherwise
// FALSE.

dbool Check_Sides(mobj_t* actor, int x, int y)
{
  int bx,by,xl,xh,yl,yh;

  pe_x = actor->x;
  pe_y = actor->y;
  ls_x = x;
  ls_y = y;

  // Here is the bounding box of the trajectory

  tmbbox[BOXLEFT]   = pe_x < x ? pe_x : x;
  tmbbox[BOXRIGHT]  = pe_x > x ? pe_x : x;
  tmbbox[BOXTOP]    = pe_y > y ? pe_y : y;
  tmbbox[BOXBOTTOM] = pe_y < y ? pe_y : y;

  // Determine which blocks to look in for blocking lines

  xl = (tmbbox[BOXLEFT]   - bmaporgx)>>MAPBLOCKSHIFT;
  xh = (tmbbox[BOXRIGHT]  - bmaporgx)>>MAPBLOCKSHIFT;
  yl = (tmbbox[BOXBOTTOM] - bmaporgy)>>MAPBLOCKSHIFT;
  yh = (tmbbox[BOXTOP]    - bmaporgy)>>MAPBLOCKSHIFT;

  // xl->xh, yl->yh determine the mapblock set to search

  validcount++; // prevents checking same line twice
  for (bx = xl ; bx <= xh ; bx++)
    for (by = yl ; by <= yh ; by++)
      if (!P_BlockLinesIterator(bx,by,PIT_CrossLine))
        return TRUE;                                                //   ^
  return(FALSE);                                                    //   |
}                                                                   // phares

//
// MOVEMENT CLIPPING
//

//
// P_CheckPosition
// This is purely informative, nothing is modified
// (except things picked up).
//
// in:
//  a mobj_t (can be valid or invalid)
//  a position to be checked
//   (doesn't need to be related to the mobj_t->x,y)
//
// during:
//  special things are touched if MF_PICKUP
//  early out on solid lines?
//
// out:
//  newsubsec
//  floorz
//  ceilingz
//  tmdropoffz
//   the lowest point contacted
//   (monsters won't move to a dropoff)
//  speciallines[]
//  numspeciallines
/* --- Raven on-mobj z checking (P_CheckOnmobj) ------------------------- */

static mobj_t *onmobj;          /* generic global onmobj...used for landing on pods/players */

/* Fake the zmovement so the thing's z can be tested against other mobjs
 * before the real P_ZMovement commits anything. */
static void P_FakeZMovement(mobj_t *mo)
{
  int dist;
  int delta;

  /* adjust height */
  mo->z += mo->momz;
  if (mo->flags & MF_FLOAT && mo->target)
  {                             /* float down towards target if too close */
    if (!(mo->flags & MF_SKULLFLY) && !(mo->flags & MF_INFLOAT))
    {
      dist = P_AproxDistance(mo->x - mo->target->x, mo->y - mo->target->y);
      delta = (mo->target->z + (mo->height >> 1)) - mo->z;
      if (delta < 0 && dist < -(delta * 3))
        mo->z -= FLOATSPEED;
      else if (delta > 0 && dist < (delta * 3))
        mo->z += FLOATSPEED;
    }
  }
  if (mo->player && mo->flags2 & MF2_FLY && !(mo->z <= mo->floorz)
      && leveltime & 2)
  {
    mo->z += finesine[(FINEANGLES / 20 * leveltime >> 2) & FINEMASK];
  }

  /* clip movement */
  if (mo->z <= mo->floorz)
  {                             /* hit the floor */
    mo->z = mo->floorz;
    if (mo->momz < 0)
      mo->momz = 0;
    if (mo->flags & MF_SKULLFLY)
    {                           /* the skull slammed into something */
      mo->momz = -mo->momz;
    }
    if (mo->info->crashstate && (mo->flags & MF_CORPSE))
      return;
  }
  else if (mo->flags2 & MF2_LOGRAV)
  {
    if (mo->momz == 0)
      mo->momz = -(GRAVITY >> 3) * 2;
    else
      mo->momz -= GRAVITY >> 3;
  }
  else if (!(mo->flags & MF_NOGRAVITY))
  {
    if (mo->momz == 0)
      mo->momz = -GRAVITY * 2;
    else
      mo->momz -= GRAVITY;
  }

  if (mo->z + mo->height > mo->ceilingz)
  {                             /* hit the ceiling */
    if (mo->momz > 0)
      mo->momz = 0;
    mo->z = mo->ceilingz - mo->height;
    if (mo->flags & MF_SKULLFLY)
    {                           /* the skull slammed into something */
      mo->momz = -mo->momz;
    }
  }
}

static dbool PIT_CheckOnmobjZ(mobj_t *thing)
{
  fixed_t blockdist;

  if (!(thing->flags & (MF_SOLID | MF_SPECIAL | MF_SHOOTABLE)))
  {                             /* can't hit thing */
    return true;
  }
  blockdist = thing->radius + tmthing->radius;
  if (D_abs(thing->x - tmx) >= blockdist || D_abs(thing->y - tmy) >= blockdist)
  {                             /* didn't hit thing */
    return true;
  }
  if (thing == tmthing)
  {                             /* don't clip against self */
    return true;
  }
  if (tmthing->z > thing->z + thing->height)
  {
    return true;
  }
  else if (tmthing->z + tmthing->height < thing->z)
  {                             /* under thing */
    return true;
  }
  if (thing->flags & MF_SOLID)
    onmobj = thing;
  return !(thing->flags & MF_SOLID);
}

/* Checks if the thing's faked new z position rests on another mobj;
 * returns that mobj, or NULL when the z movement is clear. */
mobj_t *P_CheckOnmobj(mobj_t *thing)
{
  int xl, xh, yl, yh, bx, by;
  sector_t *newsec;
  fixed_t x;
  fixed_t y;
  mobj_t oldmo;

  x = thing->x;
  y = thing->y;
  tmthing = ffloor_clip_thing = thing;
  oldmo = *thing;               /* save the old mobj before the fake zmovement */
  P_FakeZMovement(tmthing);

  tmx = x;
  tmy = y;

  tmbbox[BOXTOP] = y + tmthing->radius;
  tmbbox[BOXBOTTOM] = y - tmthing->radius;
  tmbbox[BOXRIGHT] = x + tmthing->radius;
  tmbbox[BOXLEFT] = x - tmthing->radius;

  newsec = R_PointInSubsector(x, y)->sector;
  ceilingline = NULL;

  /* The base floor / ceiling is from the subsector that contains the
   * point.  Any contacted lines the step closer together will adjust
   * them. */
  tmfloorz = tmdropoffz = newsec->floorheight;
  tmceilingz = newsec->ceilingheight;

  validcount++;
  numspechit = 0;

  if (thing->flags & MF_NOCLIP)
  {
    *tmthing = oldmo;
    return NULL;
  }

  /* Check things first, possibly picking things up.  The bounding box is
   * extended by MAXRADIUS because mobj_ts are grouped into mapblocks
   * based on their origin point, and can overlap into adjacent blocks by
   * up to MAXRADIUS units. */
  xl = (tmbbox[BOXLEFT] - bmaporgx - MAXRADIUS) >> MAPBLOCKSHIFT;
  xh = (tmbbox[BOXRIGHT] - bmaporgx + MAXRADIUS) >> MAPBLOCKSHIFT;
  yl = (tmbbox[BOXBOTTOM] - bmaporgy - MAXRADIUS) >> MAPBLOCKSHIFT;
  yh = (tmbbox[BOXTOP] - bmaporgy + MAXRADIUS) >> MAPBLOCKSHIFT;

  for (bx = xl; bx <= xh; bx++)
    for (by = yl; by <= yh; by++)
      if (!P_BlockThingsIterator(bx, by, PIT_CheckOnmobjZ))
      {
        *tmthing = oldmo;
        return onmobj;
      }
  *tmthing = oldmo;
  return NULL;
}

//

dbool P_CheckPosition (mobj_t* thing,fixed_t x,fixed_t y)
{
  int     xl;
  int     xh;
  int     yl;
  int     yh;
  int     bx;
  int     by;
  subsector_t*  newsubsec;

  tmthing = ffloor_clip_thing = thing;

  tmx = x;
  tmy = y;

  tmbbox[BOXTOP] = y + tmthing->radius;
  tmbbox[BOXBOTTOM] = y - tmthing->radius;
  tmbbox[BOXRIGHT] = x + tmthing->radius;
  tmbbox[BOXLEFT] = x - tmthing->radius;

  newsubsec = R_PointInSubsector (x,y);
  found_subsector = newsubsec;
  found_x = x;
  found_y = y;
  floorline = blockline = ceilingline = NULL; // killough 8/1/98

  // Whether object can get out of a sticky situation:
  tmunstuck = thing->player &&          /* only players */
    thing->player->mo == thing &&       /* not voodoo dolls */
    mbf_features; /* not under old demos */

  // The base floor / ceiling is from the subsector
  // that contains the point.
  // Any contacted lines the step closer together
  // will adjust them.

  tmfloorz = tmdropoffz = P_FloorZAtPoint(newsubsec->sector, x, y);
  tmceilingz = P_CeilingZAtPoint(newsubsec->sector, x, y);
  if (newsubsec->sector->ffloors)
  {
    tmfloorz = P_FFloorAdjustFloorZ(newsubsec->sector, x, y, thing->z,
                                    thing->height, tmfloorz);
    tmdropoffz = tmfloorz;
    tmceilingz = P_FFloorAdjustCeilingZ(newsubsec->sector, x, y, thing->z,
                                        thing->height, tmceilingz);
  }
  validcount++;
  numspechit = 0;

  if ( tmthing->flags & MF_NOCLIP )
    return TRUE;

  // Check things first, possibly picking things up.
  // The bounding box is extended by MAXRADIUS
  // because mobj_ts are grouped into mapblocks
  // based on their origin point, and can overlap
  // into adjacent blocks by up to MAXRADIUS units.

  xl = (tmbbox[BOXLEFT] - bmaporgx - MAXRADIUS)>>MAPBLOCKSHIFT;
  xh = (tmbbox[BOXRIGHT] - bmaporgx + MAXRADIUS)>>MAPBLOCKSHIFT;
  yl = (tmbbox[BOXBOTTOM] - bmaporgy - MAXRADIUS)>>MAPBLOCKSHIFT;
  yh = (tmbbox[BOXTOP] - bmaporgy + MAXRADIUS)>>MAPBLOCKSHIFT;


  BlockingMobj = NULL;

  if (xl < 0)
    xl = 0;
  if (yl < 0)
    yl = 0;
  if (xh >= bmapwidth)
    xh = bmapwidth - 1;
  if (yh >= bmapheight)
    yh = bmapheight - 1;
  for (bx=xl ; bx<=xh ; bx++)
    for (by=yl ; by<=yh ; by++)
      {
        mobj_t *mo;
        /* PIT_CheckThing's own test of the distance, done here first: in
         * a crowd nearly everything is out of reach.  What it does to a
         * thing can move tmthing and tmx. */
        for (mo = blocklinks[by*bmapwidth+bx]; mo; mo = mo->bnext)
          {
            fixed_t reach = mo->radius + tmthing->radius;
            if (D_abs(mo->x - tmx) < reach && D_abs(mo->y - tmy) < reach
                && !PIT_CheckThing(mo))
              return FALSE;
          }
      }

  // check lines

  xl = (tmbbox[BOXLEFT] - bmaporgx)>>MAPBLOCKSHIFT;
  xh = (tmbbox[BOXRIGHT] - bmaporgx)>>MAPBLOCKSHIFT;
  yl = (tmbbox[BOXBOTTOM] - bmaporgy)>>MAPBLOCKSHIFT;
  yh = (tmbbox[BOXTOP] - bmaporgy)>>MAPBLOCKSHIFT;

  for (bx=xl ; bx<=xh ; bx++)
    for (by=yl ; by<=yh ; by++)
      if (!P_BlockLinesIterator (bx,by,PIT_CheckLine))
        return FALSE; // doesn't fit

  return TRUE;
}


//
// P_TryMove
// Attempt to move to a new position,
// crossing special lines unless MF_TELEPORT is set.
//
/* Hexen: a failed move fires push/impact activations on every special line
 * the attempt touched, in reverse collection order (vanilla P_TryMove's
 * pushline tail).  This is how the impact-activated lines that sit behind
 * two-sided geometry -- Winnowing Hall's breakable windows -- are reached:
 * the missile's move is rejected by the window's height opening, and the
 * special fires from the spechit list. */
static void Hexen_PushLineHits(mobj_t *thing)
{
  if (!(thing->flags & (MF_TELEPORT | MF_NOCLIP)))
  {
    int i;
    int side;
    line_t *ld;

    if (thing->flags2 & MF2_BLASTED)
      P_DamageMobj(thing, NULL, NULL, (int)(thing->info->mass >> 5));

    for (i = numspechit - 1; i >= 0; i--)
    {
      ld = spechit[i];
      side = P_PointOnLineSide(thing->x, thing->y, ld);
      P_CheckForPushSpecial(ld, side, thing);
    }
  }
}

/* Heretic: a player's missile whose move was blocked gun-triggers every
 * special line the attempt touched (vanilla CheckMissileImpact); this is
 * how projectiles operate heretic's shoot-activated switches and walls,
 * which doom reserves for hitscans. */
static void Heretic_CheckMissileImpact(mobj_t *mobj)
{
  int i;

  if (!numspechit || !(mobj->flags & MF_MISSILE) || !mobj->target)
    return;
  if (!mobj->target->player)
    return;                     /* fired by a monster, not a player */
  for (i = numspechit - 1; i >= 0; i--)
    P_ShootSpecialLine(mobj->target, spechit[i]);
}

dbool P_TryMove(mobj_t* thing,fixed_t x,fixed_t y,
                  dbool dropoff) // killough 3/15/98: allow dropoff as option
  {
  fixed_t oldx;
  fixed_t oldy;

  felldown = floatok = FALSE;               // killough 11/98

  if (!P_CheckPosition (thing, x, y))
    {
      if (map_format.hexen)
        Hexen_PushLineHits(thing);
      else if (heretic)
        Heretic_CheckMissileImpact(thing);
      return FALSE;   // solid wall or thing
    }

  if ( !(thing->flags & MF_NOCLIP) )
    {
      // killough 7/26/98: reformatted slightly
      // killough 8/1/98: Possibly allow escape if otherwise stuck

      if (tmceilingz - tmfloorz < thing->height ||     // doesn't fit
    // mobj must lower to fit
    (floatok = TRUE, !(thing->flags & MF_TELEPORT) &&
     tmceilingz - thing->z < thing->height) ||
    // too big a step up
    (!(thing->flags & MF_TELEPORT) &&
     tmfloorz - thing->z > STEPSIZE))
        {
          dbool unstuck = tmunstuck
            && !(ceilingline && untouched(ceilingline))
            && !(  floorline && untouched(  floorline));

          if (map_format.hexen && !unstuck)
            Hexen_PushLineHits(thing);
          else if (heretic && !unstuck)
            Heretic_CheckMissileImpact(thing);
          return unstuck;
        }

      /* killough 3/15/98: Allow certain objects to drop off
       * killough 7/24/98, 8/1/98:
       * Prevent monsters from getting stuck hanging off ledges
       * killough 10/98: Allow dropoffs in controlled circumstances
       * killough 11/98: Improve symmetry of clipping on stairs
       */

      if (!(thing->flags & (MF_DROPOFF|MF_FLOAT))) {
  if (comp[comp_dropoff])
    {
      if ((compatibility || !dropoff
            // fix demosync bug in mbf compatibility mode
            || (mbf_features && compatibility_level <= prboom_2_compatibility))
          && (tmfloorz - tmdropoffz > STEPSIZE))
        return FALSE;                      // don't stand over a dropoff
    }
  else
    if (!dropoff || (dropoff==2 &&  // large jump down (e.g. dogs)
         (tmfloorz-tmdropoffz > 128*FRACUNIT ||
          !thing->target || thing->target->z >tmdropoffz)))
      {
        if (!monkeys || !mbf_features ?
      tmfloorz - tmdropoffz > STEPSIZE :
      thing->floorz  - tmfloorz > STEPSIZE ||
      thing->dropoffz - tmdropoffz > STEPSIZE)
    return FALSE;
      }
    else { /* dropoff allowed -- check for whether it fell more than 24 */
      felldown = !(thing->flags & MF_NOGRAVITY) &&
        thing->z - tmfloorz > STEPSIZE;
    }
      }

      if (thing->flags & MF_BOUNCES &&    // killough 8/13/98
    !(thing->flags & (MF_MISSILE|MF_NOGRAVITY)) &&
    !sentient(thing) && tmfloorz - thing->z > 16*FRACUNIT)
  return FALSE; // too big a step up for bouncers under gravity

      // killough 11/98: prevent falling objects from going up too many steps
      if (thing->intflags & MIF_FALLING && tmfloorz - thing->z >
    FixedMul(thing->momx,thing->momx)+FixedMul(thing->momy,thing->momy))
  return FALSE;
    }

  // the move is ok,
  // so unlink from the old position and link into the new position

  {
    sector_t *zsa_oldsector = thing->subsector->sector;

  P_UnsetThingPosition (thing);

  oldx = thing->x;
  oldy = thing->y;
  thing->floorz = tmfloorz;
  thing->ceilingz = tmceilingz;
  thing->dropoffz = tmdropoffz;      // killough 11/98: keep track of dropoffs
  thing->x = x;
  thing->y = y;

  P_SetThingPosition (thing);

  // if any special lines were hit, do the effect

  if (! (thing->flags&(MF_TELEPORT|MF_NOCLIP)) )
    {
    if (hexen)
      {
      /* Crossing a hexen special line can spawn things or run scripts,
       * recursing into the position checks and resetting numspechit
       * mid-loop; iterate on a local index so the walk stays sane. */
      int tempnumspechit = numspechit;
      while (tempnumspechit--)
        if (spechit[tempnumspechit]->special)
          {
          int oldside;
          if ((oldside = P_PointOnLineSide(oldx, oldy,
                                           spechit[tempnumspechit])) !=
              P_PointOnLineSide(thing->x, thing->y, spechit[tempnumspechit]))
            map_format.cross_special_line(spechit[tempnumspechit],
                                          oldside, thing);
          }
      }
    else
      while (numspechit--)
        if (spechit[numspechit]->special)  // see if the line was crossed
    {
      int oldside;
      if ((oldside = P_PointOnLineSide(oldx, oldy, spechit[numspechit])) !=
          P_PointOnLineSide(thing->x, thing->y, spechit[numspechit]))
        map_format.cross_special_line(spechit[numspechit], oldside, thing);
    }
    }

  /* ZDoom sector actions: a crossed special above may already have
   * teleported the thing; the sector compared here is wherever it
   * actually ended up, which is the sector whose Enter should fire. */
  if (map_format.zdoom && thing->player &&
      thing->subsector->sector != zsa_oldsector)
    U_ZSecActTrigger(thing->subsector->sector, ZSECACT_ENTER, thing);
  }

  return TRUE;
  }

/*
 * killough 9/12/98:
 *
 * Apply "torque" to objects hanging off of ledges, so that they
 * fall off. It's not really torque, since Doom has no concept of
 * rotation, but it's a convincing effect which avoids anomalies
 * such as lifeless objects hanging more than halfway off of ledges,
 * and allows objects to roll off of the edges of moving lifts, or
 * to slide up and then back down stairs, or to fall into a ditch.
 * If more than one linedef is contacted, the effects are cumulative,
 * so balancing is possible.
 */

static dbool PIT_ApplyTorque(line_t *ld)
{
  if (ld->backsector &&       // If thing touches two-sided pivot linedef
      tmbbox[BOXRIGHT]  > ld->bbox[BOXLEFT]  &&
      tmbbox[BOXLEFT]   < ld->bbox[BOXRIGHT] &&
      tmbbox[BOXTOP]    > ld->bbox[BOXBOTTOM] &&
      tmbbox[BOXBOTTOM] < ld->bbox[BOXTOP] &&
      P_BoxOnLineSide(tmbbox, ld) == -1)
    {
      mobj_t *mo = tmthing;

      fixed_t dist =                               // lever arm
  + (ld->dx >> FRACBITS) * (mo->y >> FRACBITS)
  - (ld->dy >> FRACBITS) * (mo->x >> FRACBITS)
  - (ld->dx >> FRACBITS) * (ld->v1->y >> FRACBITS)
  + (ld->dy >> FRACBITS) * (ld->v1->x >> FRACBITS);

      if (dist < 0 ?                               // dropoff direction
    ld->frontsector->floorheight < mo->z &&
    ld->backsector->floorheight >= mo->z :
          ld->backsector->floorheight < mo->z &&
          ld->frontsector->floorheight >= mo->z)
  {
    /* At this point, we know that the object straddles a two-sided
     * linedef, and that the object's center of mass is above-ground.
     */

    fixed_t x = D_abs(ld->dx), y = D_abs(ld->dy);

    if (y > x)
      {
        fixed_t t = x;
        x = y;
        y = t;
      }

    y = finesine[(tantoangle[FixedDiv(y,x)>>DBITS] +
      ANG90) >> ANGLETOFINESHIFT];

    /* Momentum is proportional to distance between the
     * object's center of mass and the pivot linedef.
     *
     * It is scaled by 2^(OVERDRIVE - gear). When gear is
     * increased, the momentum gradually decreases to 0 for
     * the same amount of pseudotorque, so that oscillations
     * are prevented, yet it has a chance to reach equilibrium.
     */
    dist = FixedDiv(FixedMul(dist, (mo->gear < OVERDRIVE) ?
           y << -(mo->gear - OVERDRIVE) :
           y >> +(mo->gear - OVERDRIVE)), x);

    /* Apply momentum away from the pivot linedef. */

    x = FixedMul(ld->dy, dist);
    y = FixedMul(ld->dx, dist);

    /* Avoid moving too fast all of a sudden (step into "overdrive") */

    dist = FixedMul(x,x) + FixedMul(y,y);

    while (dist > FRACUNIT*4 && mo->gear < MAXGEAR)
      ++mo->gear, x >>= 1, y >>= 1, dist >>= 1;

    mo->momx -= x;
    mo->momy += y;
  }
    }
  return TRUE;
}

/*
 * killough 9/12/98
 *
 * Applies "torque" to objects, based on all contacted linedefs
 */

void P_ApplyTorque(mobj_t *mo)
{
  int xl = ((tmbbox[BOXLEFT] =
       mo->x - mo->radius) - bmaporgx) >> MAPBLOCKSHIFT;
  int xh = ((tmbbox[BOXRIGHT] =
       mo->x + mo->radius) - bmaporgx) >> MAPBLOCKSHIFT;
  int yl = ((tmbbox[BOXBOTTOM] =
       mo->y - mo->radius) - bmaporgy) >> MAPBLOCKSHIFT;
  int yh = ((tmbbox[BOXTOP] =
       mo->y + mo->radius) - bmaporgy) >> MAPBLOCKSHIFT;
  int bx,by,flags = mo->intflags; //Remember the current state, for gear-change

  tmthing = ffloor_clip_thing = mo;
  validcount++; /* prevents checking same line twice */

  for (bx = xl ; bx <= xh ; bx++)
    for (by = yl ; by <= yh ; by++)
      P_BlockLinesIterator(bx, by, PIT_ApplyTorque);

  /* If any momentum, mark object as 'falling' using engine-internal flags */
  if (mo->momx | mo->momy)
    mo->intflags |= MIF_FALLING;
  else  // Clear the engine-internal flag indicating falling object.
    mo->intflags &= ~MIF_FALLING;

  /* If the object has been moving, step up the gear.
   * This helps reach equilibrium and avoid oscillations.
   *
   * Doom has no concept of potential energy, much less
   * of rotation, so we have to creatively simulate these
   * systems somehow :)
   */

  if (!((mo->intflags | flags) & MIF_FALLING))   // If not falling for a while,
    mo->gear = 0;                                // Reset it to full strength
  else
    if (mo->gear < MAXGEAR)                      // Else if not at max gear,
      mo->gear++;                                // move up a gear
}

//
// P_ThingHeightClip
// Takes a valid thing and adjusts the thing->floorz,
// thing->ceilingz, and possibly thing->z.
// This is called for all nearby monsters
// whenever a sector changes height.
// If the thing doesn't fit,
// the z will be set to the lowest value
// and FALSE will be returned.
//

dbool P_ThingHeightClip (mobj_t* thing)
{
  dbool   onfloor;

  onfloor = (thing->z == thing->floorz);

  P_CheckPosition (thing, thing->x, thing->y);

  /* what about stranding a monster partially off an edge?
   * killough 11/98: Answer: see below (upset balance if hanging off ledge)
   */

  thing->floorz = tmfloorz;
  thing->ceilingz = tmceilingz;
  thing->dropoffz = tmdropoffz;    /* killough 11/98: remember dropoffs */

  if (onfloor)
    {

    /* walking monsters rise and fall with the floor.  Hexen: a fast
     * floor drop must not teleport things downward -- they only snap if
     * still within 9 units of the new floor (or weightless); otherwise
     * gravity brings them down naturally. */

    if (!hexen ||
        (thing->z - thing->floorz < 9 * FRACUNIT) ||
        (thing->flags & MF_NOGRAVITY))
      thing->z = thing->floorz;

    /* killough 11/98: Possibly upset balance of objects hanging off ledges */
      if (thing->intflags & MIF_FALLING && thing->gear >= MAXGEAR)
  thing->gear = 0;
    }
  else
    {

  // don't adjust a floating monster unless forced to

    if (thing->z+thing->height > thing->ceilingz)
      thing->z = thing->ceilingz - thing->height;
    }

  return thing->ceilingz - thing->floorz >= thing->height;
}


//
// SLIDE MOVE
// Allows the player to slide along any angled walls.
//

/* killough 8/2/98: make variables static */
static fixed_t   bestslidefrac;
static line_t*   bestslideline;
static mobj_t*   slidemo;
static fixed_t   tmxmove;
static fixed_t   tmymove;


//
// P_HitSlideLine
// Adjusts the xmove / ymove
// so that the next move will slide along the wall.
// If the floor is icy, then you can bounce off a wall.             // phares
//

void P_HitSlideLine (line_t* ld)
{
  int     side;
  angle_t lineangle;
  angle_t moveangle;
  angle_t deltaangle;
  fixed_t movelen;
  fixed_t newlen;
  dbool icyfloor;  // is floor icy?                               // phares
                                                                    //   |
  // Under icy conditions, if the angle of approach to the wall     //   V
  // is more than 45 degrees, then you'll bounce and lose half
  // your momentum. If less than 45 degrees, you'll slide along
  // the wall. 45 is arbitrary and is believable.

  // Check for the special cases of horz or vert walls.

  /* killough 10/98: only bounce if hit hard (prevents wobbling)
   * cph - DEMOSYNC - should only affect players in Boom demos? */

  //e6y
  if (mbf_features)
  {
    icyfloor =
    P_AproxDistance(tmxmove, tmymove) > 4*FRACUNIT &&
    variable_friction &&  // killough 8/28/98: calc friction on demand
    slidemo->z <= slidemo->floorz &&
    P_GetFriction(slidemo, NULL) > ORIG_FRICTION;
  }
  else
  {
    extern dbool onground;
    icyfloor = !compatibility &&
    variable_friction &&
    slidemo->player &&
    onground && 
    slidemo->friction > ORIG_FRICTION;
  }

  if (ld->slopetype == ST_HORIZONTAL)
    {
    if (icyfloor && (D_abs(tmymove) > D_abs(tmxmove)))
      {
      tmxmove /= 2; // absorb half the momentum
      tmymove = -tmymove/2;
      { if (!raven) S_StartSound(slidemo,sfx_oof); } // oooff! (raven slides silently)
      }
    else
      tmymove = 0; // no more movement in the Y direction
    return;
    }

  if (ld->slopetype == ST_VERTICAL)
    {
    if (icyfloor && (D_abs(tmxmove) > D_abs(tmymove)))
      {
      tmxmove = -tmxmove/2; // absorb half the momentum
      tmymove /= 2;
      { if (!raven) S_StartSound(slidemo,sfx_oof); } // oooff! (raven slides silently)                      //   ^
      }                                                             //   |
    else                                                            // phares
      tmxmove = 0; // no more movement in the X direction
    return;
    }

  // The wall is angled. Bounce if the angle of approach is         // phares
  // less than 45 degrees.                                          // phares

  side = P_PointOnLineSide (slidemo->x, slidemo->y, ld);

  lineangle = R_PointToAngle2 (0,0, ld->dx, ld->dy);
  if (side == 1)
    lineangle += ANG180;
  moveangle = R_PointToAngle2 (0,0, tmxmove, tmymove);

  // killough 3/2/98:
  // The moveangle+=10 breaks v1.9 demo compatibility in
  // some demos, so it needs demo_compatibility switch.

  if (!demo_compatibility)
    moveangle += 10; // prevents sudden path reversal due to        // phares
                     // rounding error                              //   |
  deltaangle = moveangle-lineangle;                                 //   V
  movelen = P_AproxDistance (tmxmove, tmymove);
  if (icyfloor && (deltaangle > ANG45) && (deltaangle < ANG90+ANG45))
    {
    moveangle = lineangle - deltaangle;
    movelen /= 2; // absorb
    { if (!raven) S_StartSound(slidemo,sfx_oof); } // oooff! (raven slides silently)
    moveangle >>= ANGLETOFINESHIFT;
    tmxmove = FixedMul (movelen, finecosine[moveangle]);
    tmymove = FixedMul (movelen, finesine[moveangle]);
    }                                                               //   ^
  else                                                              //   |
    {                                                               // phares
    if (deltaangle > ANG180)
      deltaangle += ANG180;

    //  I_Error ("SlideLine: ang>ANG180");

    lineangle >>= ANGLETOFINESHIFT;
    deltaangle >>= ANGLETOFINESHIFT;
    newlen = FixedMul (movelen, finecosine[deltaangle]);
    tmxmove = FixedMul (newlen, finecosine[lineangle]);
    tmymove = FixedMul (newlen, finesine[lineangle]);
    }                                                               // phares
}


//
// PTR_SlideTraverse
//

dbool PTR_SlideTraverse (intercept_t* in)
{
  line_t* li;

  if (!in->isaline)
    I_Error ("PTR_SlideTraverse: not a line?");

  li = in->d.line;

  if ( ! (li->flags & ML_TWOSIDED) )
    {
    if (P_PointOnLineSide (slidemo->x, slidemo->y, li))
      return TRUE; // don't hit the back side
    goto isblocking;
    }

  // set openrange, opentop, openbottom.
  // These define a 'window' from one sector to another across a line

  P_LineOpeningAt(li, trace.x + FixedMul(trace.dx, in->frac),
                  trace.y + FixedMul(trace.dy, in->frac));

  if (openrange < slidemo->height)
    goto isblocking;  // doesn't fit

  if (opentop - slidemo->z < slidemo->height)
    goto isblocking;  // mobj is too high

  if (openbottom - slidemo->z > STEPSIZE )
    goto isblocking;  // too big a step up

  // this line doesn't block movement

  return TRUE;

  // the line does block movement,
  // see if it is closer than best so far

isblocking:

  if (in->frac < bestslidefrac)
    {
    bestslidefrac = in->frac;
    bestslideline = li;
    }

  return FALSE; // stop
}


//
// P_SlideMove
// The momx / momy move is bad, so try to slide
// along a wall.
// Find the first line hit, move flush to it,
// and slide along it
//
// This is a kludgy mess.
//
// killough 11/98: reformatted

void P_SlideMove(mobj_t *mo)
{
  int hitcount = 3;

  slidemo = mo; // the object that's sliding

  do
    {
      fixed_t leadx, leady, trailx, traily;

      if (!--hitcount)
  goto stairstep;   // don't loop forever

      // trace along the three leading corners

      if (mo->momx > 0)
  leadx = mo->x + mo->radius, trailx = mo->x - mo->radius;
      else
  leadx = mo->x - mo->radius, trailx = mo->x + mo->radius;

      if (mo->momy > 0)
  leady = mo->y + mo->radius, traily = mo->y - mo->radius;
      else
  leady = mo->y - mo->radius, traily = mo->y + mo->radius;

      bestslidefrac = FRACUNIT+1;

      P_PathTraverse(leadx, leady, leadx+mo->momx, leady+mo->momy,
         PT_ADDLINES, PTR_SlideTraverse);
      P_PathTraverse(trailx, leady, trailx+mo->momx, leady+mo->momy,
         PT_ADDLINES, PTR_SlideTraverse);
      P_PathTraverse(leadx, traily, leadx+mo->momx, traily+mo->momy,
         PT_ADDLINES, PTR_SlideTraverse);

      // move up to the wall

      if (bestslidefrac == FRACUNIT+1)
  {
    // the move must have hit the middle, so stairstep

  stairstep:

    /* killough 3/15/98: Allow objects to drop off ledges
     *
     * phares 5/4/98: kill momentum if you can't move at all
     * This eliminates player bobbing if pressed against a wall
     * while on ice.
     *
     * killough 10/98: keep buggy code around for old Boom demos
     *
     * cph 2000/09//23: buggy code was only in Boom v2.01
     */

    if (!P_TryMove(mo, mo->x, mo->y + mo->momy, TRUE))
      if (!P_TryMove(mo, mo->x + mo->momx, mo->y, TRUE))
        if (compatibility_level == boom_201_compatibility)
    mo->momx = mo->momy = 0;

    break;
  }

      // fudge a bit to make sure it doesn't hit

      if ((bestslidefrac -= 0x800) > 0)
  {
    fixed_t newx = FixedMul(mo->momx, bestslidefrac);
    fixed_t newy = FixedMul(mo->momy, bestslidefrac);

    // killough 3/15/98: Allow objects to drop off ledges

    if (!P_TryMove(mo, mo->x+newx, mo->y+newy, TRUE))
      goto stairstep;
  }

      // Now continue along the wall.
      // First calculate remainder.

      bestslidefrac = FRACUNIT-(bestslidefrac+0x800);

      if (bestslidefrac > FRACUNIT)
  bestslidefrac = FRACUNIT;

      if (bestslidefrac <= 0)
  break;

      tmxmove = FixedMul(mo->momx, bestslidefrac);
      tmymove = FixedMul(mo->momy, bestslidefrac);

      P_HitSlideLine(bestslideline); // clip the moves

      mo->momx = tmxmove;
      mo->momy = tmymove;

      /* killough 10/98: affect the bobbing the same way (but not voodoo dolls)
       * cph - DEMOSYNC? */
      if (mo->player && mo->player->mo == mo)
  {
    if (D_abs(mo->player->momx) > D_abs(tmxmove))
      mo->player->momx = tmxmove;
    if (D_abs(mo->player->momy) > D_abs(tmymove))
      mo->player->momy = tmymove;
  }
    }  // killough 3/15/98: Allow objects to drop off ledges:
  while (!P_TryMove(mo, mo->x+tmxmove, mo->y+tmymove, TRUE));
}

/* --- Hexen wall bouncing (the Heresiarch's balls, glass shards) -------- */

static dbool PTR_BounceTraverse(intercept_t *in)
{
  line_t *li;

  if (!in->isaline)
    I_Error("PTR_BounceTraverse: not a line?");

  li = in->d.line;

  if (!(li->flags & ML_TWOSIDED))
  {
    if (P_PointOnLineSide(slidemo->x, slidemo->y, li))
      return true;              /* don't hit the back side */
    goto bounceblocking;
  }

  P_LineOpening(li);            /* set openrange, opentop, openbottom */
  if (openrange < slidemo->height)
    goto bounceblocking;        /* doesn't fit */
  if (opentop - slidemo->z < slidemo->height)
    goto bounceblocking;        /* mobj is too high */
  return true;                  /* this line doesn't block movement */

bounceblocking:                 /* the line blocks: remember the closest */
  if (in->frac < bestslidefrac)
  {
    bestslidefrac = in->frac;
    bestslideline = li;
  }
  return false;                 /* stop */
}

void P_BounceWall(mobj_t *mo)
{
  fixed_t leadx, leady;
  int side;
  angle_t lineangle, moveangle, deltaangle;
  fixed_t movelen;

  slidemo = mo;

  /* trace along the leading corner */
  if (mo->momx > 0)
    leadx = mo->x + mo->radius;
  else
    leadx = mo->x - mo->radius;
  if (mo->momy > 0)
    leady = mo->y + mo->radius;
  else
    leady = mo->y - mo->radius;
  bestslidefrac = FRACUNIT + 1;
  bestslideline = NULL;
  P_PathTraverse(leadx, leady, leadx + mo->momx, leady + mo->momy,
                 PT_ADDLINES, PTR_BounceTraverse);
  if (!bestslideline)
    return;                     /* nothing to bounce off */

  side = P_PointOnLineSide(mo->x, mo->y, bestslideline);
  lineangle = R_PointToAngle2(0, 0, bestslideline->dx, bestslideline->dy);
  if (side == 1)
    lineangle += ANG180;
  moveangle = R_PointToAngle2(0, 0, mo->momx, mo->momy);
  deltaangle = (2 * lineangle) - moveangle;

  deltaangle >>= ANGLETOFINESHIFT;

  movelen = P_AproxDistance(mo->momx, mo->momy);
  movelen = FixedMul(movelen, (fixed_t)(0.75 * FRACUNIT));   /* friction */
  if (movelen < FRACUNIT)
    movelen = 2 * FRACUNIT;
  mo->momx = FixedMul(movelen, finecosine[deltaangle]);
  mo->momy = FixedMul(movelen, finesine[deltaangle]);
}

//
// P_LineAttack
//
mobj_t*   linetarget; // who got hit (or NULL)
static mobj_t*   shootthing;

/* killough 8/2/98: for more intelligent autoaiming */
static uint64_t aim_flags_mask;

// Height if not aiming up or down
fixed_t   shootz;

int       la_damage;
fixed_t   attackrange;

static fixed_t   aimslope;

// slopes to top and bottom of target
// killough 4/20/98: make static instead of using ones in p_sight.c

static fixed_t  topslope;
static fixed_t  bottomslope;


//
// PTR_AimTraverse
// Sets linetaget and aimslope when a target is aimed at.
//
dbool PTR_AimTraverse (intercept_t* in)
{
  line_t* li;
  mobj_t* th;
  fixed_t slope;
  fixed_t thingtopslope;
  fixed_t thingbottomslope;
  fixed_t dist;

  if (in->isaline)
    {
    li = in->d.line;

    if ( !(li->flags & ML_TWOSIDED) )
      return FALSE;   // stop

    // Crosses a two sided line.
    // A two sided line will restrict
    // the possible target ranges.

    P_LineOpening (li);

    if (openbottom >= opentop)
      return FALSE;   // stop

    dist = FixedMul (attackrange, in->frac);

    if (li->frontsector->floorheight != li->backsector->floorheight)
      {
      slope = FixedDiv (openbottom - shootz , dist);
      if (slope > bottomslope)
        bottomslope = slope;
      }

    if (li->frontsector->ceilingheight != li->backsector->ceilingheight)
      {
      slope = FixedDiv (opentop - shootz , dist);
      if (slope < topslope)
        topslope = slope;
      }

    if (topslope <= bottomslope)
      return FALSE;   // stop

    return TRUE;    // shot continues
    }

  // shoot a thing

  th = in->d.thing;
  if (th == shootthing)
    return TRUE;    // can't shoot self

  if (!(th->flags&MF_SHOOTABLE))
    return TRUE;    // corpse or something

  /* killough 7/19/98, 8/2/98:
   * friends don't aim at friends (except players), at least not first
   */
  if (th->flags & shootthing->flags & aim_flags_mask && !th->player)
    return TRUE;

  // check angles to see if the thing can be aimed at

  dist = FixedMul (attackrange, in->frac);
  thingtopslope = FixedDiv (th->z+th->height - shootz , dist);

  if (thingtopslope < bottomslope)
    return TRUE;    // shot over the thing

  thingbottomslope = FixedDiv (th->z - shootz, dist);

  if (thingbottomslope > topslope)
    return TRUE;    // shot under the thing

  // this thing can be hit!

  if (thingtopslope > topslope)
    thingtopslope = topslope;

  if (thingbottomslope < bottomslope)
    thingbottomslope = bottomslope;

  aimslope = (thingtopslope+thingbottomslope)/2;
  linetarget = th;

  return FALSE;   // don't go any farther
}


//
// PTR_ShootTraverse
//
dbool PTR_ShootTraverse (intercept_t* in)
{
   fixed_t x;
   fixed_t y;
   fixed_t z;
   fixed_t frac;

   mobj_t* th;

   fixed_t slope;
   fixed_t dist;
   fixed_t thingtopslope;
   fixed_t thingbottomslope;

   if (in->isaline)
   {
      line_t *li = in->d.line;

      if (li->special)
         map_format.shoot_special_line(shootthing, li);

      if (li->flags & ML_TWOSIDED)
      {  // crosses a two sided (really 2s) line
         P_LineOpening (li);
         dist = FixedMul(attackrange, in->frac);

         // killough 11/98: simplify

         if ((li->frontsector->floorheight==li->backsector->floorheight ||
                  (slope = FixedDiv(openbottom - shootz , dist)) <= aimslope) &&
               (li->frontsector->ceilingheight==li->backsector->ceilingheight ||
                (slope = FixedDiv (opentop - shootz , dist)) >= aimslope))
            return TRUE;      // shot continues
      }

      // hit line
      // position a bit closer

      frac = in->frac - FixedDiv (4*FRACUNIT,attackrange);
      x = trace.x + FixedMul (trace.dx, frac);
      y = trace.y + FixedMul (trace.dy, frac);
      z = shootz + FixedMul (aimslope, FixedMul(frac, attackrange));

      if (li->frontsector->ceilingpic == skyflatnum)
      {
         // don't shoot the sky!

         if (z > li->frontsector->ceilingheight)
            return FALSE;

         // it's a sky hack wall

         if  (li->backsector && li->backsector->ceilingpic == skyflatnum)

            // fix bullet-eaters -- killough:
            // WARNING: Almost all demos will lose sync without this
            // demo_compatibility flag check!!! killough 1/18/98
            if (demo_compatibility || li->backsector->ceilingheight < z)
               return FALSE;
      }

      // Spawn bullet puffs.

      P_SpawnPuff (x,y,z);

      /* Stamp a wall decal at the impact point.  The DECALDEF "BulletChip"
       * is ZDoom's default scuff mark for hitscan hits; if the loaded wad
       * defines no such decal (or its pic is absent) this is a no-op.  Off by
       * default (most mods do not request bullet decals) -- gated on the
       * frontend setting. */
      if (wall_decals_enabled)
         R_SpawnDecalByName (li, x, y, z, "BulletChip");

      // don't go any farther

      return FALSE;
   }

   // shoot a thing

   th = in->d.thing;
   if (th == shootthing)
      return TRUE;  // can't shoot self

   if (!(th->flags&MF_SHOOTABLE))
      return TRUE;  // corpse or something

   // check angles to see if the thing can be aimed at

   dist = FixedMul (attackrange, in->frac);
   thingtopslope = FixedDiv (th->z+th->height - shootz , dist);

   if (thingtopslope < aimslope)
      return TRUE;  // shot over the thing

   thingbottomslope = FixedDiv (th->z - shootz, dist);

   if (thingbottomslope > aimslope)
      return TRUE;  // shot under the thing

   // hit thing
   // position a bit closer

   frac = in->frac - FixedDiv (10*FRACUNIT,attackrange);

   x = trace.x + FixedMul (trace.dx, frac);
   y = trace.y + FixedMul (trace.dy, frac);
   z = shootz + FixedMul (aimslope, FixedMul(frac, attackrange));

   // Spawn bullet puffs or blod spots,
   // depending on target type.
   // Raven games always produce the weapon's puff on a thing hit; the Doom
   // MT_BLOOD actor has no valid Raven states.  Hexen additionally sprays
   // blood-splatter drops on fleshy hits (and the big axe splat), after
   // Raven's code.
   if (raven || (in->d.thing->flags & MF_NOBLOOD))
      P_SpawnPuff (x,y,z);
   else
      P_SpawnBlood (x,y,z, la_damage);

   if (la_damage)
   {
      if (hexen && !(in->d.thing->flags & MF_NOBLOOD) &&
          !(in->d.thing->flags2 & MF2_INVULNERABLE))
      {
         if (PuffType == HEXEN_MT_AXEPUFF || PuffType == HEXEN_MT_AXEPUFF_GLOW)
            P_BloodSplatter2(x, y, z, in->d.thing);
         if (P_Random(pr_heretic) < 192)
            P_BloodSplatter(x, y, z, in->d.thing);
      }
      if (hexen && PuffType == HEXEN_MT_FLAMEPUFF2)
      {                         /* Cleric flame strike does fire damage */
         P_DamageMobj (th, &LavaInflictor, shootthing, la_damage);
      }
      else
      {
         P_DamageMobj (th, shootthing, shootthing, la_damage);
      }
   }

   // don't go any farther
   return FALSE;
}


//
// P_AimLineAttack
//
fixed_t P_AimLineAttack(mobj_t* t1,angle_t angle,fixed_t distance, uint64_t mask)
{
  fixed_t x2;
  fixed_t y2;

  angle >>= ANGLETOFINESHIFT;
  shootthing = t1;

  x2 = t1->x + (distance>>FRACBITS)*finecosine[angle];
  y2 = t1->y + (distance>>FRACBITS)*finesine[angle];
  shootz = t1->z + (t1->height>>1) + 8*FRACUNIT;

  // can't shoot outside view angles

  topslope = 100*FRACUNIT/160;
  bottomslope = -100*FRACUNIT/160;

  attackrange = distance;
  linetarget = NULL;

  /* killough 8/2/98: prevent friends from aiming at friends */
  aim_flags_mask = mask;

  P_PathTraverse(t1->x,t1->y,x2,y2,PT_ADDLINES|PT_ADDTHINGS,PTR_AimTraverse);

  if (linetarget)
    return aimslope;

  return 0;
}


//
// P_LineAttack
// If damage == 0, it is just a test trace
// that will leave linetarget set.
//

void P_LineAttack
(mobj_t* t1,
 angle_t angle,
 fixed_t distance,
 fixed_t slope,
 int     damage)
  {
  fixed_t x2;
  fixed_t y2;

  angle >>= ANGLETOFINESHIFT;
  shootthing = t1;
  la_damage = damage;
  x2 = t1->x + (distance>>FRACBITS)*finecosine[angle];
  y2 = t1->y + (distance>>FRACBITS)*finesine[angle];
  shootz = t1->z + (t1->height>>1) + 8*FRACUNIT;
  attackrange = distance;
  aimslope = slope;

  P_PathTraverse(t1->x,t1->y,x2,y2,PT_ADDLINES|PT_ADDTHINGS,PTR_ShootTraverse);
  }


//
// USE LINES
//

mobj_t*   usething;

dbool PTR_UseTraverse (intercept_t* in)
{
  int side;
  line_t *li = in->d.line;
  dbool use_special;

  /* Does the player's "use" activate this line?  Doom activates any special
   * line; Hexen/ZDoom only SPAC_USE lines.  A line carrying a cross, impact
   * or static special (scrollers, line/sector portals, Plane_Align,
   * Sector_Set3DFloor, ...) must NOT swallow the use -- the trace has to pass
   * through it to reach a real door or switch behind, exactly as it passes
   * through a plain two-sided line.  Treating every special line as a use
   * target (the old behaviour) made such lines block use entirely, which is
   * common in ZDoom UDMF maps (e.g. a portal/scroll line in front of a
   * remote-tagged door). */
  use_special = li->special &&
                (map_format.hexen ? (GET_SPAC(li->flags) == SPAC_USE) : TRUE);

  if (!use_special)
    {
    P_LineOpeningAt(li, trace.x + FixedMul(trace.dx, in->frac),
                    trace.y + FixedMul(trace.dy, in->frac));
    if (openrange <= 0)
      {
      /* Vanilla raven feedback for using a blank wall: hexen plays the
       * class's failed-use grunt (the pig snorts), heretic says nothing,
       * doom keeps its noway sound. */
      if (hexen && usething->player)
        {
        int sound;

        switch (usething->player->class)
          {
          case PCLASS_FIGHTER:
            sound = hexen_sfx_player_fighter_failed_use;
            break;
          case PCLASS_CLERIC:
            sound = hexen_sfx_player_cleric_failed_use;
            break;
          case PCLASS_MAGE:
            sound = hexen_sfx_player_mage_failed_use;
            break;
          case PCLASS_PIG:
            sound = hexen_sfx_pig_active1;
            break;
          default:
            sound = hexen_sfx_None;
            break;
          }
        S_StartSound(usething, sound);
        }
      else if (!heretic)
        S_StartSound (usething, sfx_noway);

      // can't use through a wall
      return FALSE;
      }

    // not a use-activatable line, but keep checking

    return TRUE;
    }

  side = 0;
  if (P_PointOnLineSide (usething->x, usething->y, li) == 1)
    side = 1;

  //  return FALSE;   // don't use back side

  /* Hexen line specials use a byte special + args encoding handled by the
   * Hexen specials layer (also ZDoom Doom-in-Hexen maps); Doom maps use the
   * classic P_UseSpecialLine.  Hexen has no Boom pass-use: bit 9 is
   * repeat-special there, so reading it as ML_PASSUSE would make every
   * repeatable line use-through.  Stop at the first activated use line. */
  if (map_format.hexen)
    {
      P_UseHexenSpecialLine (usething, li, side);
      return FALSE;
    }

  P_UseSpecialLine (usething, li, side);

  //WAS can't use for than one special line in a row
  //jff 3/21/98 NOW multiple use allowed with enabling line flag

  return (!demo_compatibility && (li->flags&ML_PASSUSE))?
          TRUE : FALSE;
}

// Returns FALSE if a "oof" sound should be made because of a blocking
// linedef. Makes 2s middles which are impassable, as well as 2s uppers
// and lowers which block the player, cause the sound effect when the
// player tries to activate them. Specials are excluded, although it is
// assumed that all special linedefs within reach have been considered
// and rejected already (see P_UseLines).
//
// by Lee Killough
//

dbool PTR_NoWayTraverse(intercept_t* in)
{
  line_t *ld = in->d.line;
                                           // This linedef
  return ld->special || !(                 // Ignore specials
   ld->flags & ML_BLOCKING || (            // Always blocking
   P_LineOpeningAt(ld, trace.x + FixedMul(trace.dx, in->frac),
                   trace.y + FixedMul(trace.dy, in->frac)), // Find openings
   openrange <= 0 ||                       // No opening
   openbottom > usething->z+24*FRACUNIT || // Too high it blocks
   opentop < usething->z+usething->height  // Too low it blocks
  )
  );
}

//
// P_UseLines
// Looks for special lines in front of the player to activate.
//
/* +USESPECIAL things: a use-activatable decoration (e.g. a conversation NPC)
 * directly in front of the player is switched into its Active state when used.
 * The thing trace runs first and, on a hit, swallows the use so the player
 * does not also trigger a line behind it. */
static mobj_t *use_thing_hit;

/* A used thing leads to one of two things: an in-script reaction via the
 * thing's DECORATE Active state (how ACS-driven dialogue such as a visual-
 * novel actor starts), or a native conversation owned by the engine (the
 * Strife-style dialogue loaded from a DIALOGUE/SCRIPT lump).  The two are
 * distinct subsystems, so the use handler asks here whether the thing has a
 * native conversation before falling back to the Active state.
 *
 * A thing's conversation is keyed by its type id (the conversation id / editor
 * number); P_ThingConversation reports that id when a conversation node exists
 * for it, else -1.  When no conversation lump is loaded (every ordinary Doom,
 * Heretic, Hexen or ACS map) the table is empty and this always reports -1, so
 * the use handler takes the unchanged Active-state path. */
static int P_ThingConversation(mobj_t *th)
{
  if (th && P_ConversationForSpeaker(th->type))
    return th->type;
  return -1;
}

static dbool P_StartConversation(mobj_t *th, mobj_t *talker, int conv)
{
  (void)th;
  return P_ConversationStart(conv, talker) ? TRUE : FALSE;
}

/* True when a use-activatable thing at (th_z, th_height) is within the player's
 * vertical reach when the player stands at p_z with the given view height.  The
 * player's use is a horizontal ray at eye level, so a thing whose body is wholly
 * above where the player can reach (it rode a lift up) or wholly below the
 * player's feet does not take the use and the trace continues to the line behind
 * it.  A thing at the player's own level always reaches, however short -- the
 * earlier eye-point containment test wrongly rejected short same-floor actors.
 * The 24-unit tolerance matches the step the player can reach over. */
static dbool P_UseThingInVerticalReach(fixed_t p_z, fixed_t viewheight,
                                       fixed_t th_z, fixed_t th_height)
{
  fixed_t reach_lo = p_z - 24 * FRACUNIT;
  fixed_t reach_hi = p_z + viewheight + 24 * FRACUNIT;
  fixed_t th_hi    = th_z + th_height;
  if (th_hi < reach_lo || th_z > reach_hi)
    return false;
  return true;
}

#ifdef ACS_SELFTEST
/* Regression check for use-activation vertical reach.  A short interactive
 * actor (a conversation/scene starter) on the player's own floor must be
 * within reach -- the prior eye-point test rejected it, so pressing use did
 * nothing -- while an actor raised well above (it rode a lift up) must be out
 * of reach so the use falls through to the switch behind it. */
int P_UseReachSelfTest(void);
int P_UseReachSelfTest(void)
{
  int fail = 0;
  const fixed_t F  = 0;                 /* player + same-floor actor at z 0 */
  const fixed_t VH = VIEWHEIGHT;        /* 41 units */

  /* short (16-tall) actor on the same floor: must reach */
  if (!P_UseThingInVerticalReach(F, VH, F, 16 * FRACUNIT))
  { fail++; lprintf(LO_ERROR, "ACS-SELFTEST FAIL: short same-floor use-actor must be in reach\n"); }
  else lprintf(LO_INFO, "ACS-SELFTEST ok:   short same-floor use-actor is in reach\n");

  /* a flat 1-unit trigger actor on the same floor: must still reach */
  if (!P_UseThingInVerticalReach(F, VH, F, 1 * FRACUNIT))
  { fail++; lprintf(LO_ERROR, "ACS-SELFTEST FAIL: flat same-floor use-actor must be in reach\n"); }
  else lprintf(LO_INFO, "ACS-SELFTEST ok:   flat same-floor use-actor is in reach\n");

  /* an actor raised 128 units up (on a lift): must be out of reach */
  if (P_UseThingInVerticalReach(F, VH, F + 128 * FRACUNIT, 56 * FRACUNIT))
  { fail++; lprintf(LO_ERROR, "ACS-SELFTEST FAIL: actor raised out of reach must not take the use\n"); }
  else lprintf(LO_INFO, "ACS-SELFTEST ok:   actor raised out of reach does not take the use\n");

  return fail;
}
#endif /* ACS_SELFTEST */

static dbool PTR_UseThingTraverse(intercept_t *in)
{
  mobj_t *th;
  if (!in->d.thing)
    return TRUE;
  th = in->d.thing;
  if (th == usething)
    return TRUE;                          /* not the user itself */
  if (U_DecorateActiveState(th->type) < 0 && P_ThingConversation(th) < 0)
    return TRUE;                          /* neither use-activatable nor a talker */
  if (FixedMul(USERANGE, in->frac) > USERANGE)
    return FALSE;                         /* out of reach: stop the trace */
  /* Vertical reach: the player's use reaches roughly eye level (a horizontal
   * ray, as vanilla Doom use has no pitch), so a thing far above or below --
   * e.g. a scene actor that rode a lift up while the player stayed below --
   * must not keep swallowing the use and blocking the switch behind it.  But a
   * thing at the player's own level must always activate regardless of how
   * short it is, so test whether the player's reach column overlaps the thing's
   * vertical extent rather than whether the single eye point falls inside it:
   * the eye-point test rejected any actor shorter than the eye offset (a short
   * conversation/scene actor on the same floor), which read as "use does
   * nothing".  Reject only when the thing is genuinely out of reach -- its
   * whole body above where the player can reach, or entirely below the player's
   * feet -- using the same 24-unit step tolerance the line checks use. */
  if (usething->player)
  {
    if (!P_UseThingInVerticalReach(usething->z, usething->player->viewheight,
                                   th->z, th->height))
      return TRUE;                        /* out of vertical reach: keep going */
  }
  use_thing_hit = th;
  return FALSE;                           /* this thing takes the use */
}

void P_UseLines (player_t*  player)
{
  int     angle;
  fixed_t x1;
  fixed_t y1;
  fixed_t x2;
  fixed_t y2;

  /* while a conversation is on screen the use key drives it, not the world */
  if (P_ConversationIsActive())
    return;

  /* A script-driven dialogue (the ZACS path) freezes the player rather than
   * going through P_ConversationIsActive, and leaves the use bit live so the
   * dialogue can read it to advance.  That same press must not also activate
   * doors, switches, or the story actor behind the conversation panel, so
   * suppress world use while the player is frozen. */
  if (player->cheats & CF_TOTALLYFROZEN)
    return;

  usething = player->mo;

  angle = player->mo->angle >> ANGLETOFINESHIFT;

  x1 = player->mo->x;
  y1 = player->mo->y;
  x2 = x1 + (USERANGE>>FRACBITS)*finecosine[angle];
  y2 = y1 + (USERANGE>>FRACBITS)*finesine[angle];

  /* a use-activatable thing in front takes priority over a line behind it */
  use_thing_hit = NULL;
  P_PathTraverse(x1, y1, x2, y2, PT_ADDTHINGS, PTR_UseThingTraverse);
  if (use_thing_hit)
  {
    int conv = P_ThingConversation(use_thing_hit);
    int as;
    /* prefer a native conversation if the thing has one; otherwise the
     * DECORATE Active state (ACS-driven dialogue and other reactions) */
    if (conv >= 0 && P_StartConversation(use_thing_hit, usething, conv))
      return;
    as = U_DecorateActiveState(use_thing_hit->type);
    if (as >= 0)
    {
      /* The Active state runs its special on behalf of the using player
       * (THINGSPEC_ThingTargets): record the player as the actor's target so
       * an ACS script started from that state resolves its activator to the
       * player rather than the actor. */
      P_SetTarget(&use_thing_hit->target, usething);
      P_SetMobjState(use_thing_hit, (statenum_t)as);
    }
    return;
  }

  // old code:
  //
  // P_PathTraverse ( x1, y1, x2, y2, PT_ADDLINES, PTR_UseTraverse );
  //
  // This added test makes the "oof" sound work on 2s lines -- killough:

  if (P_PathTraverse ( x1, y1, x2, y2, PT_ADDLINES, PTR_UseTraverse ))
    if (!raven && !comp[comp_sound] &&
        !P_PathTraverse ( x1, y1, x2, y2, PT_ADDLINES, PTR_NoWayTraverse ))
      S_StartSound (usething, sfx_noway);
}

/* Hexen thrust spikes: when a spike rises under something shootable it is
 * impaled for telefrag-scale damage and the spike turns bloody. */
static mobj_t *tsthing;

static dbool PIT_ThrustStompThing(mobj_t *thing)
{
  fixed_t blockdist;

  if (!(thing->flags & MF_SHOOTABLE))
    return true;

  blockdist = thing->radius + tsthing->radius;
  if (D_abs(thing->x - tsthing->x) >= blockdist ||
      D_abs(thing->y - tsthing->y) >= blockdist ||
      (thing->z > tsthing->z + tsthing->height))
    return true;                /* didn't hit it */

  if (thing == tsthing)
    return true;                /* don't clip against self */

  P_DamageMobj(thing, tsthing, tsthing, 10001);
  tsthing->special_args[1] = 1; /* mark the spike as bloody */

  return true;
}

void PIT_ThrustSpike(mobj_t *actor)
{
  int xl, xh, yl, yh, bx, by;
  int x0, x2, y0, y2;

  tsthing = actor;

  x0 = actor->x - actor->info->radius;
  x2 = actor->x + actor->info->radius;
  y0 = actor->y - actor->info->radius;
  y2 = actor->y + actor->info->radius;

  xl = (x0 - bmaporgx - MAXRADIUS) >> MAPBLOCKSHIFT;
  xh = (x2 - bmaporgx + MAXRADIUS) >> MAPBLOCKSHIFT;
  yl = (y0 - bmaporgy - MAXRADIUS) >> MAPBLOCKSHIFT;
  yh = (y2 - bmaporgy + MAXRADIUS) >> MAPBLOCKSHIFT;

  /* stomp on any things contacted */
  for (bx = xl; bx <= xh; bx++)
    for (by = yl; by <= yh; by++)
      P_BlockThingsIterator(bx, by, PIT_ThrustStompThing);
}

/* Hexen puzzle items.  Using a puzzle artifact traces the use range for a
 * line or thing carrying special 129 (UsePuzzleItem) whose args[0] names the
 * same item; on a match the special's ACS script runs with the remaining
 * args and the special is consumed.  Failing against a wall plays the
 * class's "can't use" grunt. */
#define USE_PUZZLE_ITEM_SPECIAL 129

static mobj_t *PuzzleItemUser;
static int     PuzzleItemType;
static dbool   PuzzleActivated;

static dbool PTR_PuzzleItemTraverse(intercept_t *in)
{
  mobj_t *mobj;
  int args[3];
  int sound;

  if (in->isaline)
  { /* Check line */
    if (in->d.line->special != USE_PUZZLE_ITEM_SPECIAL)
    {
      P_LineOpening(in->d.line);
      if (openrange <= 0)
      {
        sound = hexen_sfx_None;
        if (PuzzleItemUser->player)
        {
          switch (PuzzleItemUser->player->class)
          {
            case PCLASS_FIGHTER:
              sound = hexen_sfx_puzzle_fail_fighter;
              break;
            case PCLASS_CLERIC:
              sound = hexen_sfx_puzzle_fail_cleric;
              break;
            case PCLASS_MAGE:
              sound = hexen_sfx_puzzle_fail_mage;
              break;
            default:
              sound = hexen_sfx_None;
              break;
          }
        }
        S_StartSound(PuzzleItemUser, sound);
        return false;           /* can't use through a wall */
      }
      return true;              /* continue searching */
    }
    if (P_PointOnLineSide(PuzzleItemUser->x, PuzzleItemUser->y,
                          in->d.line) == 1)
    { /* don't use back sides */
      return false;
    }
    if (PuzzleItemType != in->d.line->args[0])
    { /* item type doesn't match */
      return false;
    }
    args[0] = in->d.line->args[2];
    args[1] = in->d.line->args[3];
    args[2] = in->d.line->args[4];
    P_StartACS(in->d.line->args[1], 0, args, PuzzleItemUser, in->d.line, 0);
    in->d.line->special = 0;
    PuzzleActivated = true;
    return false;               /* stop searching */
  }
  /* Check thing */
  mobj = in->d.thing;
  if (mobj->special != USE_PUZZLE_ITEM_SPECIAL)
  { /* wrong special */
    return true;
  }
  if (PuzzleItemType != mobj->special_args[0])
  { /* item type doesn't match */
    return true;
  }
  args[0] = mobj->special_args[2];
  args[1] = mobj->special_args[3];
  args[2] = mobj->special_args[4];
  P_StartACS(mobj->special_args[1], 0, args, PuzzleItemUser, NULL, 0);
  mobj->special = 0;
  PuzzleActivated = true;
  return false;                 /* stop searching */
}

dbool P_UsePuzzleItem(player_t *player, int itemType)
{
  int angle;
  fixed_t x1, y1, x2, y2;

  PuzzleItemType = itemType;
  PuzzleItemUser = player->mo;
  PuzzleActivated = false;
  angle = player->mo->angle >> ANGLETOFINESHIFT;
  x1 = player->mo->x;
  y1 = player->mo->y;
  x2 = x1 + (USERANGE >> FRACBITS) * finecosine[angle];
  y2 = y1 + (USERANGE >> FRACBITS) * finesine[angle];
  P_PathTraverse(x1, y1, x2, y2, PT_ADDLINES | PT_ADDTHINGS,
                 PTR_PuzzleItemTraverse);
  return PuzzleActivated;
}


//
// RADIUS ATTACK
//

static mobj_t *bombsource, *bombspot;
static int bombdamage;
/* MBF21: A_RadiusDamage can specify a blast radius distinct from the
 * damage figure.  For vanilla callers bombdistance == bombdamage, which
 * reproduces the original behaviour exactly. */
static int bombdistance;


//
// PIT_RadiusAttack
// "bombsource" is the creature
// that caused the explosion at "bombspot".
//

/* MBF21: two things in the same (non-default) splash group are immune to
 * each other's splash damage.  Only consulted under mbf21_features. */
static dbool P_SplashImmune(mobj_t *target, mobj_t *spot)
{
  return
    mobjinfo[target->type].splash_group != SG_DEFAULT &&
    mobjinfo[target->type].splash_group == mobjinfo[spot->type].splash_group;
}

static dbool bombdamagesource = true;

dbool PIT_RadiusAttack (mobj_t* thing)
{
  fixed_t dx;
  fixed_t dy;
  fixed_t dist;

  /* killough 8/20/98: allow bouncers to take damage
   * (missile bouncers are already excluded with MF_NOBLOCKMAP)
   */

  if (!(thing->flags & (MF_SHOOTABLE | MF_BOUNCES)))
    return TRUE;

  /* Hexen: some projectiles do not splash their shooter */
  if (!bombdamagesource && thing == bombsource)
    return TRUE;

  if (hexen)
  {
    /* Hexen explosions have a vertical reach limit; without it a blast
     * hits everything in the 2D radius regardless of height. */
    if (D_abs((thing->z - bombspot->z) >> FRACBITS) > 2 * bombdistance)
      return TRUE;              /* too high/low */
  }
  else
  {
  // Boss spider and cyborg
  // take no damage from concussion.

  // killough 8/10/98: allow grenades to hurt anyone, unless
  // fired by Cyberdemons, in which case it won't hurt Cybers.

  if (bombspot->flags & MF_BOUNCES ?
      thing->type == MT_CYBORG && bombsource->type == MT_CYBORG : // fixme: dehardcoding this might require complevel handling
      (thing->flags & MF_NORADIUSDMG))
    return TRUE;

  /* MBF21: splash-damage flags.  A thing is immune to splash if it has
   * MF2_NORADIUSDMG or MF2_BOSS, but MF2_FORCERADIUSDMG on the source
   * overrides that immunity.  flags2 is zero for all non-MBF21 content,
   * so this leaves vanilla/boom/mbf behaviour unchanged. */
  if ((thing->flags2 & (MF2_NORADIUSDMG | MF2_BOSS)) &&
      !(bombspot->flags2 & MF2_FORCERADIUSDMG))
    return TRUE;

  /* MBF21: splash-group immunity (target vs. the explosion origin). */
  if (mbf21_features && P_SplashImmune(thing, bombspot))
    return TRUE;
  }

  dx = D_abs(thing->x - bombspot->x);
  dy = D_abs(thing->y - bombspot->y);

  dist = dx>dy ? dx : dy;
  dist = (dist - thing->radius) >> FRACBITS;

  if (dist < 0)
  dist = 0;

  if (dist >= bombdistance)
    return TRUE;  // out of range

  if ( P_CheckSight (thing, bombspot) )
    {
    int damage;

    /* must be in direct path.
     *
     * Doom's classic falloff (damage - dist) silently relies on every
     * caller passing damage == distance; all Doom explosions do.  Raven
     * explosions routinely pass independent values (flechette gas is
     * 4/40, the Heresiarch's rapid-fire spell 20/128, bloodscourge
     * 64/192, ...), for which the classic formula goes NEGATIVE for
     * targets further than `damage` units: P_DamageMobj then heals the
     * victim, and a negative player damagecount drives the pain-palette
     * index negative, sending V_Palette16 out of bounds and crashing
     * every 16bpp column draw.  Use the proportional falloff (as Hexen
     * and Eternity do) whenever the two values differ. */
    if (!hexen && bombdamage == bombdistance)
      damage = bombdamage - dist;
    else
      damage = (bombdamage * (bombdistance - dist) / bombdistance) + 1;

    /* Hexen: players take a quarter of splash damage. */
    if (hexen && thing->player)
      damage >>= 2;

    P_DamageMobj (thing, bombspot, bombsource, damage);
    }

  return TRUE;
}


//
// P_RadiusAttack
// Source is the creature that caused the explosion at spot.
//
void P_RadiusAttackHexen(mobj_t *spot, mobj_t *source, int damage,
                         int distance, dbool damageSource)
{
  int x;
  int y;

  int xl;
  int xh;
  int yl;
  int yh;

  fixed_t dist;

  /* Vanilla shifts MAXRADIUS (already 32<<FRACBITS) a second time, which
   * overflows int; the term wraps to zero and every port has in practice
   * computed distance<<FRACBITS here since 1993, and demos depend on
   * that. Keep those bits exactly and just make the wrap defined. */
  dist = (fixed_t)((uint32_t)(distance+MAXRADIUS)<<FRACBITS);
  yh = (spot->y + dist - bmaporgy)>>MAPBLOCKSHIFT;
  yl = (spot->y - dist - bmaporgy)>>MAPBLOCKSHIFT;
  xh = (spot->x + dist - bmaporgx)>>MAPBLOCKSHIFT;
  xl = (spot->x - dist - bmaporgx)>>MAPBLOCKSHIFT;
  bombspot = spot;
  bombsource = source;
  bombdamage = damage;
  bombdistance = distance;
  bombdamagesource = damageSource;

  for (y=yl ; y<=yh ; y++)
    for (x=xl ; x<=xh ; x++)
      P_BlockThingsIterator (x, y, PIT_RadiusAttack );
}

void P_RadiusAttackEx(mobj_t* spot,mobj_t* source,int damage,int distance)
{
  P_RadiusAttackHexen(spot, source, damage, distance, true);
}

void P_RadiusAttack(mobj_t* spot,mobj_t* source,int damage)
{
  /* vanilla: blast radius equals the damage figure */
  P_RadiusAttackEx(spot, source, damage, damage);
}



//
// SECTOR HEIGHT CHANGING
// After modifying a sectors floor or ceiling height,
// call this routine to adjust the positions
// of all things that touch the sector.
//
// If anything doesn't fit anymore, TRUE will be returned.
// If crunch is TRUE, they will take damage
//  as they are being crushed.
// If Crunch is FALSE, you should set the sector height back
//  the way it was and call P_ChangeSector again
//  to undo the changes.
//

static dbool crushchange, nofit;

//
// PIT_ChangeSector
//

dbool PIT_ChangeSector (mobj_t* thing)
{
  mobj_t* mo;

  if (P_ThingHeightClip (thing))
    return TRUE; // keep checking

  // crunch bodies to giblets

  if (thing->health <= 0)
    {
    if (hexen)
      {
      /* Hexen only crunches corpses, and its giblet state is its own --
       * S_GIBS is a Doom state number and indexes the bell's ring
       * animation in the Hexen table.  Dead-but-not-yet-corpse things
       * fall through and take crushing damage below, as in vanilla. */
      if (thing->flags & MF_CORPSE)
        {
        if (thing->flags & MF_NOBLOOD)
          {
          P_RemoveMobj(thing);
          }
        else if (thing->state != &states[HEXEN_S_GIBS1])
          {
          P_SetMobjState(thing, HEXEN_S_GIBS1);
          thing->height = 0;
          thing->radius = 0;
          S_StartSound(thing, hexen_sfx_player_falling_splat);
          }
        return TRUE; // keep checking
        }
      }
    else
      {
      if (!heretic) /* Heretic crushes leave the corpse state alone */
        P_SetMobjState (thing, S_GIBS);

      thing->flags &= ~MF_SOLID;
      thing->height = 0;
      thing->radius = 0;
      return TRUE; // keep checking
      }
    }

  // crunch dropped items

  if (thing->flags & MF_DROPPED)
    {
    P_RemoveMobj (thing);

    // keep checking
    return TRUE;
    }

  /* killough 11/98: kill touchy things immediately */
  if (thing->flags & MF_TOUCHY &&
      (thing->intflags & MIF_ARMED || sentient(thing)))
    {
      P_DamageMobj(thing, NULL, NULL, thing->health);  // kill object
      return TRUE;   // keep checking
    }

  if (! (thing->flags & MF_SHOOTABLE) )
    {
    // assume it is bloody gibs or something
    return TRUE;
    }

  nofit = TRUE;

  if (crushchange && !(leveltime&3)) {
    int t;
    /* Hexen movers carry their crush damage (e.g. Pillar_BuildAndCrush's
     * fourth arg) in the crush field; Doom and Heretic pass TRUE and keep
     * the classic 10. */
    P_DamageMobj(thing, NULL, NULL,
                 (hexen && crushchange > 1) ? crushchange : 10);

    // spray blood in a random direction (each game's own blood actor; the
    // Doom MT_BLOOD slot has no valid states under the Raven tables)
    mo = P_SpawnMobj (thing->x,
                      thing->y,
                      thing->z + thing->height/2,
                      hexen ? HEXEN_MT_BLOOD :
                      heretic ? HERETIC_MT_BLOOD : MT_BLOOD);

    /* killough 8/10/98: remove dependence on order of evaluation */
    t = P_Random(pr_crush);
    mo->momx = (t - P_Random (pr_crush))*(1<<12);
    t = P_Random(pr_crush);
    mo->momy = (t - P_Random (pr_crush))*(1<<12);
  }

  // keep checking (crush other things)
  return TRUE;
}


//
// P_ChangeSector
//
dbool P_ChangeSector(sector_t* sector,dbool crunch)
{
  int   x;
  int   y;

  nofit = FALSE;
  crushchange = crunch;

  // ARRGGHHH!!!!
  // This is horrendously slow!!!
  // killough 3/14/98

  // re-check heights for all things near the moving sector

  for (x=sector->blockbox[BOXLEFT] ; x<= sector->blockbox[BOXRIGHT] ; x++)
    for (y=sector->blockbox[BOXBOTTOM];y<= sector->blockbox[BOXTOP] ; y++)
      P_BlockThingsIterator (x, y, PIT_ChangeSector);

  return nofit;
}

//
// P_CheckSector
// jff 3/19/98 added to just check monsters on the periphery
// of a moving sector instead of all in bounding box of the
// sector. Both more accurate and faster.
//

dbool P_CheckSector(sector_t* sector,dbool crunch)
{
  msecnode_t *n;

  if (comp[comp_floors]) /* use the old routine for old demos though */
    return P_ChangeSector(sector,crunch);

  nofit = FALSE;
  crushchange = crunch;

  // killough 4/4/98: scan list front-to-back until empty or exhausted,
  // restarting from beginning after each thing is processed. Avoids
  // crashes, and is sure to examine all things in the sector, and only
  // the things which are in the sector, until a steady-state is reached.
  // Things can arbitrarily be inserted and removed and it won't mess up.
  //
  // killough 4/7/98: simplified to avoid using complicated counter

  // Mark all things invalid

  for (n=sector->touching_thinglist; n; n=n->m_snext)
    n->visited = FALSE;

  do
    for (n=sector->touching_thinglist; n; n=n->m_snext)  // go through list
      if (!n->visited)               // unprocessed thing found
        {
        n->visited  = TRUE;          // mark thing as processed
        if (!(n->m_thing->flags & MF_NOBLOCKMAP)) //jff 4/7/98 don't do these
          PIT_ChangeSector(n->m_thing);    // process it
        break;                 // exit and start over
        }
  while (n);  // repeat from scratch until all things left are marked valid

  return nofit;
}


// CPhipps -
// Use block memory allocator here

#include "z_bmalloc.h"

IMPLEMENT_BLOCK_MEMORY_ALLOC_ZONE(secnodezone, sizeof(msecnode_t), PU_LEVEL, 256, "SecNodes");

static INLINE msecnode_t* P_GetSecnode(void)
{
  return (msecnode_t*)Z_BMalloc(&secnodezone);
}

// P_PutSecnode() returns a node to the freelist.

static INLINE void P_PutSecnode(msecnode_t* node)
{
  Z_BFree(&secnodezone, node);
}

// phares 3/16/98
//
// P_AddSecnode() searches the current list to see if this sector is
// already there. If not, it adds a sector node at the head of the list of
// sectors this object appears in. This is called when creating a list of
// nodes that will get linked in later. Returns a pointer to the new node.

msecnode_t* P_AddSecnode(sector_t* s, mobj_t* thing, msecnode_t* nextnode)
{
  msecnode_t* node;

  node = nextnode;
  while (node)
    {
    if (node->m_sector == s)   // Already have a node for this sector?
      {
      node->m_thing = thing; // Yes. Setting m_thing says 'keep it'.
      return(nextnode);
      }
    node = node->m_tnext;
    }

  // Couldn't find an existing node for this sector. Add one at the head
  // of the list.

  node = P_GetSecnode();

  // killough 4/4/98, 4/7/98: mark new nodes unvisited.
  node->visited = 0;

  node->m_sector = s;       // sector
  node->m_thing  = thing;     // mobj
  node->m_tprev  = NULL;    // prev node on Thing thread
  node->m_tnext  = nextnode;  // next node on Thing thread
  if (nextnode)
    nextnode->m_tprev = node; // set back link on Thing

  // Add new node at head of sector thread starting at s->touching_thinglist

  node->m_sprev  = NULL;    // prev node on sector thread
  node->m_snext  = s->touching_thinglist; // next node on sector thread
  if (s->touching_thinglist)
    node->m_snext->m_sprev = node;
  s->touching_thinglist = node;
  return(node);
}


// P_DelSecnode() deletes a sector node from the list of
// sectors this object appears in. Returns a pointer to the next node
// on the linked list, or NULL.

msecnode_t* P_DelSecnode(msecnode_t* node)
{
  msecnode_t* tp;  // prev node on thing thread
  msecnode_t* tn;  // next node on thing thread
  msecnode_t* sp;  // prev node on sector thread
  msecnode_t* sn;  // next node on sector thread

  if (node)
    {

    // Unlink from the Thing thread. The Thing thread begins at
    // sector_list and not from mobj_t->touching_sectorlist.

    tp = node->m_tprev;
    tn = node->m_tnext;
    if (tp)
      tp->m_tnext = tn;
    if (tn)
      tn->m_tprev = tp;

    // Unlink from the sector thread. This thread begins at
    // sector_t->touching_thinglist.

    sp = node->m_sprev;
    sn = node->m_snext;
    if (sp)
      sp->m_snext = sn;
    else
      node->m_sector->touching_thinglist = sn;
    if (sn)
      sn->m_sprev = sp;

    // Return this node to the freelist

    P_PutSecnode(node);
    return(tn);
    }
  return(NULL);
}                               // phares 3/13/98

// Delete an entire sector list

void P_DelSeclist(msecnode_t* node)

  {
  while (node)
    node = P_DelSecnode(node);
  }


// phares 3/14/98
//
// PIT_GetSectors
// Locates all the sectors the object is in by looking at the lines that
// cross through it. You have already decided that the object is allowed
// at this location, so don't bother with checking impassable or
// blocking lines.

dbool PIT_GetSectors(line_t* ld)
{
  if (tmbbox[BOXRIGHT]  <= ld->bbox[BOXLEFT]   ||
      tmbbox[BOXLEFT]   >= ld->bbox[BOXRIGHT]  ||
      tmbbox[BOXTOP]    <= ld->bbox[BOXBOTTOM] ||
      tmbbox[BOXBOTTOM] >= ld->bbox[BOXTOP])
    return TRUE;

  if (P_BoxOnLineSide(tmbbox, ld) != -1)
    return TRUE;

  // This line crosses through the object.

  // Collect the sector(s) from the line and add to the
  // sector_list you're examining. If the Thing ends up being
  // allowed to move to this position, then the sector_list
  // will be attached to the Thing's mobj_t at touching_sectorlist.

  sector_list = P_AddSecnode(ld->frontsector,tmthing,sector_list);

  /* Don't assume all lines are 2-sided, since some Things
   * like MT_TFOG are allowed regardless of whether their radius takes
   * them beyond an impassable linedef.
   *
   * killough 3/27/98, 4/4/98:
   * Use sidedefs instead of 2s flag to determine two-sidedness.
   * killough 8/1/98: avoid duplicate if same sector on both sides
   * cph - DEMOSYNC? */

  if (ld->backsector && ld->backsector != ld->frontsector)
    sector_list = P_AddSecnode(ld->backsector, tmthing, sector_list);

  return TRUE;
}


// phares 3/14/98
//
// P_CreateSecNodeList alters/creates the sector_list that shows what sectors
// the object resides in.

void P_CreateSecNodeList(mobj_t* thing,fixed_t x,fixed_t y)
{
  int xl;
  int xh;
  int yl;
  int yh;
  int bx;
  int by;
  msecnode_t* node;
  mobj_t* saved_tmthing = tmthing; /* cph - see comment at func end */
  fixed_t saved_tmx = tmx, saved_tmy = tmy; /* ditto */

  // First, clear out the existing m_thing fields. As each node is
  // added or verified as needed, m_thing will be set properly. When
  // finished, delete all nodes where m_thing is still NULL. These
  // represent the sectors the Thing has vacated.

  node = sector_list;
  while (node)
    {
    node->m_thing = NULL;
    node = node->m_tnext;
    }

  tmthing = ffloor_clip_thing = thing;

  tmx = x;
  tmy = y;

  tmbbox[BOXTOP]  = y + tmthing->radius;
  tmbbox[BOXBOTTOM] = y - tmthing->radius;
  tmbbox[BOXRIGHT]  = x + tmthing->radius;
  tmbbox[BOXLEFT]   = x - tmthing->radius;

  validcount++; // used to make sure we only process a line once

  xl = (tmbbox[BOXLEFT] - bmaporgx)>>MAPBLOCKSHIFT;
  xh = (tmbbox[BOXRIGHT] - bmaporgx)>>MAPBLOCKSHIFT;
  yl = (tmbbox[BOXBOTTOM] - bmaporgy)>>MAPBLOCKSHIFT;
  yh = (tmbbox[BOXTOP] - bmaporgy)>>MAPBLOCKSHIFT;

  for (bx=xl ; bx<=xh ; bx++)
    for (by=yl ; by<=yh ; by++)
      P_BlockLinesIterator(bx,by,PIT_GetSectors);

  // Add the sector of the (x,y) point to sector_list.

  sector_list = P_AddSecnode(thing->subsector->sector,thing,sector_list);

  // Now delete any nodes that won't be used. These are the ones where
  // m_thing is still NULL.

  node = sector_list;
  while (node)
    {
    if (node->m_thing == NULL)
      {
      if (node == sector_list)
        sector_list = node->m_tnext;
      node = P_DelSecnode(node);
      }
    else
      node = node->m_tnext;
    }

  /* cph -
   * This is the strife we get into for using global variables. tmthing
   *  is being used by several different functions calling
   *  P_BlockThingIterator, including functions that can be called *from*
   *  P_BlockThingIterator. Using a global tmthing is not reentrant.
   * OTOH for Boom/MBF demos we have to preserve the buggy behavior.
   *  Fun. We restore its previous value unless we're in a Boom/MBF demo.
   */
  if ((compatibility_level < boom_compatibility_compatibility) ||
      (compatibility_level >= prboom_3_compatibility))
    tmthing = ffloor_clip_thing = saved_tmthing;
  /* And, duh, the same for tmx/y - cph 2002/09/22
   * And for tmbbox - cph 2003/08/10 */
  if ((compatibility_level < boom_compatibility_compatibility) /* ||
      (compatibility_level >= prboom_4_compatibility) */) {
    tmx = saved_tmx, tmy = saved_tmy;
    if (tmthing) {
      tmbbox[BOXTOP]  = tmy + tmthing->radius;
      tmbbox[BOXBOTTOM] = tmy - tmthing->radius;
      tmbbox[BOXRIGHT]  = tmx + tmthing->radius;
      tmbbox[BOXLEFT]   = tmx - tmthing->radius;
    }
  }
}

/* cphipps 2004/08/30 - 
 * Must clear tmthing at tic end, as it might contain a pointer to a removed thinker, or the level might have ended/been ended and we clear the objects it was pointing too. Hopefully we don't need to carry this between tics for sync. */
void P_MapStart(void) {
	if (tmthing) I_Error("P_MapStart: tmthing set!");
	found_subsector = NULL;
}
void P_MapEnd(void) {
	tmthing = ffloor_clip_thing = NULL;
	found_subsector = NULL;
}

// e6y
// Code to emulate the behavior of Vanilla Doom when encountering an overrun
// of the spechit array.
// No more desyncs on compet-n\hr.wad\hr18*.lmp, all strain.wad\map07 demos etc.
// http://www.doomworld.com/vb/showthread.php?s=&threadid=35214
static void SpechitOverrun(line_t *ld)
{
  //int addr = 0x01C09C98 + (ld - lines) * 0x3E;
  int addr = 0x00C09C98 + (ld - lines) * 0x3E;

  if (compatibility_level == dosdoom_compatibility || compatibility_level == tasdoom_compatibility)
  {
    // e6y
    // There are no more desyncs in the following dosdoom demos: 
    // flsofdth.wad\fod3uv.lmp - http://www.doomworld.com/sda/flsofdth.htm
    // hr.wad\hf181430.lmp - http://www.doomworld.com/tas/hf181430.zip
    // hr.wad\hr181329.lmp - http://www.doomworld.com/tas/hr181329.zip
    // icarus.wad\ic09uv.lmp - http://competn.doom2.net/pub/sda/i-o/icuvlmps.zip

    switch(numspechit)
    {
    case 8: break; /* strange cph's code */
    case 9: 
      tmfloorz = addr;
      break;
    case 10:
      tmceilingz = addr;
      break;
      
    default:
        lprintf(LO_ERROR, "SpechitOverrun: Warning: unable to emulate"
                          " an overrun where numspechit=%i\n",
                          numspechit);
      break;
    }
  }
  else
  {
    switch(numspechit)
    {
      case 8: break; /* numspechit, not significant it seems - cph */
      case 9: 
      case 10:
      case 11:
      case 12:
        tmbbox[numspechit-9] = addr;
        break;
      case 13: 
        nofit = addr;
        break;
      case 14: 
        crushchange = addr;
        break;
      default:
        lprintf(LO_ERROR, "SpechitOverrun: Warning: unable to emulate"
                          " an overrun where numspechit=%i\n",
                          numspechit);
        break;
    }
  }
}
