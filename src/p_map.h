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
 *      Map functions
 *
 *-----------------------------------------------------------------------------*/

#ifndef __P_MAP__
#define __P_MAP__

#include "r_defs.h"
#include "d_player.h"

#define USERANGE        (64*FRACUNIT)

/* Hexen: use the readied puzzle artifact against a special-129 line/thing */
dbool P_UsePuzzleItem(player_t *player, int itemType);
void PIT_ThrustSpike(mobj_t *actor);
#define MELEERANGE      (64*FRACUNIT)
#define MISSILERANGE    (32*64*FRACUNIT)

// MAXRADIUS is for precalculated sector block boxes the spider demon
// is larger, but we do not have any moving sectors nearby
#define MAXRADIUS       (32*FRACUNIT)

// ioanch 20160103: use a macro for step size
#define STEPSIZE     (24 * FRACUNIT)

// killough 3/15/98: add fourth argument to P_TryMove
void    P_MapDeinit(void);
dbool P_TryMove(mobj_t *thing, fixed_t x, fixed_t y, dbool dropoff);

// killough 8/9/98: extra argument for telefragging
dbool P_TeleportMove(mobj_t *thing, fixed_t x, fixed_t y,dbool boss);
void    P_SlideMove(mobj_t *mo);
dbool P_CheckSight(mobj_t *t1, mobj_t *t2);
/* the level's lines as the sight is checked against them: made at its load */
#ifndef MEMORY_LOW
void P_InitSight(void);
void P_FreeSight(void);
void P_SightPolyobjs(void);        /* the polyobjects are in their places */
#else
#define P_InitSight() ((void)0)
#define P_FreeSight() ((void)0)
#define P_SightPolyobjs() ((void)0)
#endif
void    P_UseLines(player_t *player);

// killough 8/2/98: add 'mask' argument to prevent friends autoaiming at others
fixed_t P_AimLineAttack(mobj_t *t1,angle_t angle,fixed_t distance, uint64_t mask);

void    P_LineAttack(mobj_t *t1, angle_t angle, fixed_t distance,
                     fixed_t slope, int damage );
void    P_RadiusAttack(mobj_t *spot, mobj_t *source, int damage);
void    P_RadiusAttackEx(mobj_t *spot, mobj_t *source, int damage, int distance);
void    P_RadiusAttackHexen(mobj_t *spot, mobj_t *source, int damage, int distance, dbool damageSource);
dbool P_CheckPosition(mobj_t *thing, fixed_t x, fixed_t y);
mobj_t *P_CheckOnmobj(mobj_t *thing); /* raven on-mobj z check */
void P_BounceWall(mobj_t *mo); /* hexen wall-bouncing missiles */

//jff 3/19/98 P_CheckSector(): new routine to replace P_ChangeSector()
dbool P_ChangeSector(sector_t* sector,dbool crunch);
dbool P_CheckSector(sector_t *sector, dbool crunch);
void    P_DelSeclist(msecnode_t*);                          // phares 3/16/98
void    P_CreateSecNodeList(mobj_t*,fixed_t,fixed_t);       // phares 3/14/98
msecnode_t *P_AddSecnode(sector_t *s, mobj_t *thing, msecnode_t *nextnode);
dbool Check_Sides(mobj_t *, int, int);                    // phares

int     P_GetMoveFactor(mobj_t *mo, int *friction);         // killough 8/28/98
int     P_GetFriction(const mobj_t *mo, int *factor);       // killough 8/28/98
void    P_ApplyTorque(mobj_t *mo);                          // killough 9/12/98

/* cphipps 2004/08/30 */
void	P_MapStart(void);
void	P_MapEnd(void);

// If "floatok" true, move would be ok if within "tmfloorz - tmceilingz".
extern dbool floatok;
extern dbool felldown;   // killough 11/98: indicates object pushed off ledge
extern fixed_t tmfloorz;
extern fixed_t tmceilingz;
extern line_t *ceilingline;
extern line_t *floorline;      // killough 8/23/98
extern mobj_t *linetarget;     // who got hit (or NULL)
extern mobj_t *BlockingMobj;     /* Raven: last thing that blocked a move */

/* the subsector P_CheckPosition last found and the point it is for, so
 * that a thing moved there is not looked up again; none between tics */
extern subsector_t *found_subsector;
extern fixed_t found_x, found_y;
extern msecnode_t *sector_list;                             // phares 3/16/98
extern fixed_t tmbbox[4];         // phares 3/20/98
extern line_t *blockline;   // killough 8/11/98

#endif // __P_MAP__
