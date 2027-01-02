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
 *      Movement/collision utility functions,
 *      as used by function in p_map.c.
 *      BLOCKMAP Iterator functions,
 *      and some PIT_* functions to use for iteration.
 *
 *-----------------------------------------------------------------------------*/

#include <retro_inline.h>

#include "doomstat.h"
#include "m_bbox.h"
#include "r_main.h"
#include "p_maputl.h"
#include "p_ffloor.h"
#include "map_format.h"
#include "p_slope.h"
#include "p_map.h"
#include "p_setup.h"
#include "hexen/po_man.h"
#include "lprintf.h"

//
// P_AproxDistance
// Gives an estimation of distance (not exact)
//

fixed_t P_AproxDistance(fixed_t dx, fixed_t dy)
{
  dx = D_abs(dx);
  dy = D_abs(dy);
  if (dx < dy)
    return WRAP_ADD(dx-(dx>>1), dy);
  return WRAP_ADD(dx, dy-(dy>>1));
}

//
// P_PointOnLineSide
// Returns 0 or 1
//
// killough 5/3/98: reformatted, cleaned up

int P_PointOnLineSide(fixed_t x, fixed_t y, const line_t *line)
{
  return
    !line->dx ? x <= line->v1->x ? line->dy > 0 : line->dy < 0 :
    !line->dy ? y <= line->v1->y ? line->dx < 0 : line->dx > 0 :
    FixedMul(WRAP_SUB(y, line->v1->y), line->dx>>FRACBITS) >=
    FixedMul(line->dy>>FRACBITS, WRAP_SUB(x, line->v1->x));
}

//
// P_BoxOnLineSide
// Considers the line to be infinite
// Returns side 0 or 1, -1 if box crosses the line.
//
// killough 5/3/98: reformatted, cleaned up

int P_BoxOnLineSide(const fixed_t *tmbox, const line_t *ld)
{
  switch (ld->slopetype)
    {
      int p;
    default: // shut up compiler warnings -- killough
    case ST_HORIZONTAL:
      return
      (tmbox[BOXBOTTOM] > ld->v1->y) == (p = tmbox[BOXTOP] > ld->v1->y) ?
        p ^ (ld->dx < 0) : -1;
    case ST_VERTICAL:
      return
        (tmbox[BOXLEFT] < ld->v1->x) == (p = tmbox[BOXRIGHT] < ld->v1->x) ?
        p ^ (ld->dy < 0) : -1;
    case ST_POSITIVE:
      return
        P_PointOnLineSide(tmbox[BOXRIGHT], tmbox[BOXBOTTOM], ld) ==
        (p = P_PointOnLineSide(tmbox[BOXLEFT], tmbox[BOXTOP], ld)) ? p : -1;
    case ST_NEGATIVE:
      return
        (P_PointOnLineSide(tmbox[BOXLEFT], tmbox[BOXBOTTOM], ld)) ==
        (p = P_PointOnLineSide(tmbox[BOXRIGHT], tmbox[BOXTOP], ld)) ? p : -1;
    }
}

//
// P_PointOnDivlineSide
// Returns 0 or 1.
//
// killough 5/3/98: reformatted, cleaned up

static int P_PointOnDivlineSide(fixed_t x, fixed_t y, const divline_t *line)
{
  return
    !line->dx ? x <= line->x ? line->dy > 0 : line->dy < 0 :
    !line->dy ? y <= line->y ? line->dx < 0 : line->dx > 0 :
    (line->dy^line->dx^(x = WRAP_SUB(x, line->x))^(y = WRAP_SUB(y, line->y))) < 0 ? (line->dy^x) < 0 :
    FixedMul(y>>8, line->dx>>8) >= FixedMul(line->dy>>8, x>>8);
}

//
// P_MakeDivline
//

static void P_MakeDivline(const line_t *li, divline_t *dl)
{
  dl->x = li->v1->x;
  dl->y = li->v1->y;
  dl->dx = li->dx;
  dl->dy = li->dy;
}

//
// P_InterceptVector
// Returns the fractional intercept point
// along the first divline.
// This is only called by the addthings
// and addlines traversers.
//

/* cph - this is killough's 4/19/98 version of P_InterceptVector and
 *  P_InterceptVector2 (which were interchangeable). We still use this
 *  in compatibility mode. */
fixed_t P_InterceptVector2(const divline_t *v2, const divline_t *v1)
{
  fixed_t den;
  return (den = WRAP_SUB(FixedMul(v1->dy>>8, v2->dx), FixedMul(v1->dx>>8, v2->dy))) ?
    FixedDiv(WRAP_ADD(FixedMul(WRAP_SUB(v1->x, v2->x)>>8, v1->dy),
                      FixedMul(WRAP_SUB(v2->y, v1->y)>>8, v1->dx)), den) : 0;
}

fixed_t P_InterceptVector(const divline_t *v2, const divline_t *v1)
{
  if (compatibility_level < prboom_4_compatibility)
    return P_InterceptVector2(v2, v1);
  else {
    /* cph - This was introduced at prboom_4_compatibility - no precision/overflow problems */
    int64_t den = (int64_t)v1->dy * v2->dx - (int64_t)v1->dx * v2->dy;
    den >>= 16;
    if (!den)
      return 0;
    return (fixed_t)(((int64_t)WRAP_SUB(v1->x, v2->x) * v1->dy - (int64_t)WRAP_SUB(v1->y, v2->y) * v1->dx) / den);
  }
}

//
// P_LineOpening
// Sets opentop and openbottom to the window
// through a two sided line.
// OPTIMIZE: keep this precalculated
//

fixed_t opentop;
fixed_t openbottom;
fixed_t openrange;
fixed_t lowfloor;

// moved front and back outside P-LineOpening and changed    // phares 3/7/98
// them to these so we can pick up the new friction value
// in PIT_CheckLine()
sector_t *openfrontsector; // made global                    // phares
sector_t *openbacksector;  // made global

/* Clip the computed opening against solid 3D-floor slabs on both
 * sides of the line, for the thing currently being moved.  Outside a
 * movement clip (no tmthing) or off slab-bearing maps this is free. */
extern mobj_t *ffloor_clip_thing;   /* p_map.c: thing being position-checked */

static void P_FFloorAdjustOpening(fixed_t x, fixed_t y)
{
  mobj_t *mo = ffloor_clip_thing;

  if (!mo)
    return;
  if (openfrontsector->ffloors)
  {
    openbottom = P_FFloorAdjustFloorZ(openfrontsector, x, y, mo->z,
                                      mo->height, openbottom);
    opentop = P_FFloorAdjustCeilingZ(openfrontsector, x, y, mo->z,
                                     mo->height, opentop);
  }
  if (openbacksector->ffloors)
  {
    openbottom = P_FFloorAdjustFloorZ(openbacksector, x, y, mo->z,
                                      mo->height, openbottom);
    opentop = P_FFloorAdjustCeilingZ(openbacksector, x, y, mo->z,
                                     mo->height, opentop);
  }
}

void P_LineOpening(const line_t *linedef)
{
  if (linedef->sidenum[1] == NO_INDEX)      // single sided line
    {
      openrange = 0;
      return;
    }

  openfrontsector = linedef->frontsector;
  openbacksector = linedef->backsector;

  if (openfrontsector->ceilingheight < openbacksector->ceilingheight)
    opentop = openfrontsector->ceilingheight;
  else
    opentop = openbacksector->ceilingheight;

  if (openfrontsector->floorheight > openbacksector->floorheight)
    {
      openbottom = openfrontsector->floorheight;
      lowfloor = openbacksector->floorheight;
    }
  else
    {
      openbottom = openbacksector->floorheight;
      lowfloor = openfrontsector->floorheight;
    }

  P_FFloorAdjustOpening(ffloor_clip_thing ? ffloor_clip_thing->x : 0,
                        ffloor_clip_thing ? ffloor_clip_thing->y : 0);

  openrange = WRAP_SUB(opentop, openbottom);
}

/* P_LineOpeningAt: as P_LineOpening, with the heights evaluated at a
 * point for sloped sectors.  Flat sectors take exactly the constant
 * heights, so behaviour off sloped maps is bit-identical. */
void P_LineOpeningAt(const line_t *linedef, fixed_t x, fixed_t y)
{
  fixed_t fc, bc, ff, bf;

  if (linedef->sidenum[1] == NO_INDEX)      /* single sided line */
    {
      openrange = 0;
      return;
    }

  openfrontsector = linedef->frontsector;
  openbacksector = linedef->backsector;

  fc = P_CeilingZAtPoint(openfrontsector, x, y);
  bc = P_CeilingZAtPoint(openbacksector, x, y);
  ff = P_FloorZAtPoint(openfrontsector, x, y);
  bf = P_FloorZAtPoint(openbacksector, x, y);

  opentop = fc < bc ? fc : bc;
  if (ff > bf)
    {
      openbottom = ff;
      lowfloor = bf;
    }
  else
    {
      openbottom = bf;
      lowfloor = ff;
    }

  P_FFloorAdjustOpening(x, y);

  openrange = WRAP_SUB(opentop, openbottom);
}

//
// THING POSITION SETTING
//

//
// P_UnsetThingPosition
// Unlinks a thing from block map and sectors.
// On each position change, BLOCKMAP and other
// lookups maintaining lists ot things inside
// these structures need to be updated.
//

void P_UnsetThingPosition (mobj_t *thing)
{
  if (!(thing->flags & MF_NOSECTOR))
    {
      /* invisible things don't need to be in sector list
       * unlink from subsector
       *
       * killough 8/11/98: simpler scheme using pointers-to-pointers for prev
       * pointers, allows head node pointers to be treated like everything else
       */

      mobj_t **sprev = thing->sprev;
      mobj_t  *snext = thing->snext;
      if ((*sprev = snext))  // unlink from sector list
        snext->sprev = sprev;

        // phares 3/14/98
        //
        // Save the sector list pointed to by touching_sectorlist.
        // In P_SetThingPosition, we'll keep any nodes that represent
        // sectors the Thing still touches. We'll add new ones then, and
        // delete any nodes for sectors the Thing has vacated. Then we'll
        // put it back into touching_sectorlist. It's done this way to
        // avoid a lot of deleting/creating for nodes, when most of the
        // time you just get back what you deleted anyway.
        //
        // If this Thing is being removed entirely, then the calling
        // routine will clear out the nodes in sector_list.

      sector_list = thing->touching_sectorlist;
      thing->touching_sectorlist = NULL; //to be restored by P_SetThingPosition
    }

  if (!(thing->flags & MF_NOBLOCKMAP))
    {
      /* inert things don't need to be in blockmap
       *
       * killough 8/11/98: simpler scheme using pointers-to-pointers for prev
       * pointers, allows head node pointers to be treated like everything else
       *
       * Also more robust, since it doesn't depend on current position for
       * unlinking. Old method required computing head node based on position
       * at time of unlinking, assuming it was the same position as during
       * linking.
       */

      mobj_t *bnext, **bprev = thing->bprev;
      if (bprev && (*bprev = bnext = thing->bnext))  // unlink from block map
        bnext->bprev = bprev;
    }
}

//
// P_SetThingPosition
// Links a thing into both a block and a subsector
// based on it's x y.
// Sets thing->subsector properly
//
// killough 5/3/98: reformatted, cleaned up

/* Where a thing of the last state that was loaded was, and what was found out
 * of it: loads come one after another, and most things are where they were.
 * The table is of one map (P_ForgetPlaces), and in the things' order. */
typedef struct
{
  fixed_t x, y, radius;
  int     subsector;
  int     sector;             /* the first of its own in the list, or -1 */
  int     sectors;
} place_t;

typedef struct
{
  place_t *place;
  int     *sector;
  int      count, room;
  int      sectors, sector_room;
} places_t;

static places_t places[2];          /* of the last load, and of this one */
static int      places_at;          /* how far the last one is read */

void P_ForgetPlaces(void)
{
  int i;

  for (i = 0; i < 2; i++)
  {
    free(places[i].place);
    free(places[i].sector);
  }
  memset(places, 0, sizeof(places));
}

void P_StartPlaces(int count)
{
  places_t was = places[0];

  places[0] = places[1];
  places[1] = was;
  places[1].count = places[1].sectors = 0;
  places_at = 0;
  if (count > places[1].room)
  {
    place_t *grown = realloc(places[1].place, count * sizeof(*grown));
    if (!grown)
      return;
    places[1].place = grown;
    places[1].room  = count;
  }
}

/* A few may have gone since, and new ones come at the end. */
static const place_t *P_LastPlace(const mobj_t *thing)
{
  int i;

  for (i = places_at; i < places[0].count && i < places_at + 8; i++)
    if (places[0].place[i].x == thing->x && places[0].place[i].y == thing->y
        && places[0].place[i].radius == thing->radius)
    {
      places_at = i + 1;
      return &places[0].place[i];
    }
  places_at++;
  return NULL;
}

static void P_NotePlace(const mobj_t *thing)
{
  places_t   *now = &places[1];
  place_t    *place;
  msecnode_t *node;

  if (now->count >= now->room)
    return;
  place            = &now->place[now->count++];
  place->x         = thing->x;
  place->y         = thing->y;
  place->radius    = thing->radius;
  place->subsector = (int)(thing->subsector - subsectors);
  place->sector    = -1;
  place->sectors   = 0;
  /* a polyobject's lines are not always where they were */
  if ((thing->flags & MF_NOSECTOR) || (map_format.polyobjs && po_NumPolyobjs))
    return;
  place->sector    = now->sectors;
  for (node = thing->touching_sectorlist; node; node = node->m_tnext)
  {
    if (now->sectors == now->sector_room)
    {
      int  room  = now->sector_room ? now->sector_room * 2 : 1024;
      int *grown = realloc(now->sector, room * sizeof(*grown));
      if (!grown)
      {
        now->sectors  = place->sector;
        place->sector = -1;
        return;
      }
      now->sector      = grown;
      now->sector_room = room;
    }
    now->sector[now->sectors++] = (int)(node->m_sector - sectors);
    place->sectors++;
  }
}

static void P_LinkThing(mobj_t *thing, const place_t *place)
{
  subsector_t *ss = thing->subsector;

  if (!(thing->flags & MF_NOSECTOR))
    {
      // invisible things don't go into the sector links

      // killough 8/11/98: simpler scheme using pointer-to-pointer prev
      // pointers, allows head nodes to be treated like everything else

      mobj_t **link = &ss->sector->thinglist;
      mobj_t *snext = *link;
      if ((thing->snext = snext))
        snext->sprev = &thing->snext;
      thing->sprev = link;
      *link = thing;

      // phares 3/16/98
      //
      // If sector_list isn't NULL, it has a collection of sector
      // nodes that were just removed from this Thing.

      // Collect the sectors the object will live in by looking at
      // the existing sector_list and adding new nodes and deleting
      // obsolete ones.

      // When a node is deleted, its sector links (the links starting
      // at sector_t->touching_thinglist) are broken. When a node is
      // added, new sector links are created.

      if (place && place->sector >= 0 && !sector_list)
        {
          /* the head of the list is the last that was found */
          int i;
          for (i = place->sectors - 1; i >= 0; i--)
            sector_list = P_AddSecnode(&sectors[places[0].sector[place->sector + i]],
                                       thing, sector_list);
        }
      else
        P_CreateSecNodeList(thing,thing->x,thing->y);
      thing->touching_sectorlist = sector_list; // Attach to Thing's mobj_t
      sector_list = NULL; // clear for next time
    }

  // link into blockmap
  if (!(thing->flags & MF_NOBLOCKMAP))
    {
      // inert things don't need to be in blockmap
      int blockx = P_BlockX(thing->x, 0);
      int blocky = P_BlockY(thing->y, 0);
      if (blockx>=0 && blockx < bmapwidth && blocky>=0 && blocky < bmapheight)
        {
        // killough 8/11/98: simpler scheme using pointer-to-pointer prev
        // pointers, allows head nodes to be treated like everything else

        mobj_t **link = &blocklinks[blocky*bmapwidth+blockx];
        mobj_t *bnext = *link;
        if ((thing->bnext = bnext))
          bnext->bprev = &thing->bnext;
        thing->bprev = link;
        *link = thing;
      }
      else        // thing is off the map
        thing->bnext = NULL, thing->bprev = NULL;
    }
}

void P_SetThingPosition(mobj_t *thing)
{                                                      // link into subsector
  thing->subsector =
    found_subsector && found_x == thing->x && found_y == thing->y ?
    found_subsector : R_PointInSubsector(thing->x, thing->y);
  P_LinkThing(thing, NULL);
}

/* the next thing of a state */
void P_PlaceThing(mobj_t *thing)
{
  const place_t *place = P_LastPlace(thing);

  if (!place)
    P_SetThingPosition(thing);
  else
  {
    thing->subsector = &subsectors[place->subsector];
    P_LinkThing(thing, place);
  }
  P_NotePlace(thing);
}

//
// BLOCK MAP ITERATORS
// For each line/thing in the given mapblock,
// call the passed PIT_* function.
// If the function returns FALSE,
// exit with FALSE without checking anything else.
//

//
// P_BlockLinesIterator
// The validcount flags are used to avoid checking lines
// that are marked in multiple mapblocks,
// so increment validcount before the first call
// to P_BlockLinesIterator, then make one or more calls
// to it.
//
// killough 5/3/98: reformatted, cleaned up

static INLINE dbool P_BlockLines(int x, int y, const fixed_t *box, dbool func(line_t*))
{
  int        offset;
  const long *list;   // killough 3/1/98: for removal of blockmap limit

  if (x<0 || y<0 || x>=bmapwidth || y>=bmapheight)
    return TRUE;
  offset = y*bmapwidth+x;

  /* Hexen: polyobject segs live in a parallel blockmap; their linedefs'
   * vertices move with the poly, so they must be offered to the iterator
   * here (the static line blockmap still holds them at their original
   * anchor position). */
  if (map_format.polyobjs && PolyBlockMap)
  {
    int i;
    seg_t **tempSeg;
    polyblock_t *polyLink;

    polyLink = PolyBlockMap[offset];
    while (polyLink)
    {
      if (polyLink->polyobj)
      {
        if (polyLink->polyobj->validcount != validcount)
        {
          polyLink->polyobj->validcount = validcount;
          tempSeg = polyLink->polyobj->segs;
          for (i = 0; i < polyLink->polyobj->numsegs; i++, tempSeg++)
          {
            if ((*tempSeg)->linedef->validcount == validcount)
            {
              continue;
            }
            (*tempSeg)->linedef->validcount = validcount;
            if (!func((*tempSeg)->linedef))
            {
              return false;
            }
          }
        }
      }
      polyLink = polyLink->next;
    }
  }
  offset = *(blockmap+offset);
  list = blockmaplump+offset;     // original was reading         // phares
                                  // delmiting 0 as linedef 0     // phares

  // killough 1/31/98: for compatibility we need to use the old method.
  // Most demos go out of sync, and maybe other problems happen, if we
  // don't consider linedef 0. For safety this should be qualified.

  if (!demo_compatibility) // killough 2/22/98: demo_compatibility check
    list++;     // skip 0 starting delimiter                      // phares
  for ( ; *list != -1 ; list++)                                   // phares
    {
      line_t *ld = &lines[*list];
      if (ld->validcount == validcount)
        continue;       // line has already been checked
      if (box && (box[BOXRIGHT] <= ld->bbox[BOXLEFT]
               || box[BOXLEFT] >= ld->bbox[BOXRIGHT]
               || box[BOXTOP] <= ld->bbox[BOXBOTTOM]
               || box[BOXBOTTOM] >= ld->bbox[BOXTOP]))
        continue;
      ld->validcount = validcount;
      if (!func(ld))
        return FALSE;
    }
  return TRUE;  // everything was checked
}

dbool P_BlockLinesIterator(int x, int y, dbool func(line_t*))
{
  return P_BlockLines(x, y, NULL, func);
}

/* For a func that says TRUE of a line whose box is not over this one, and does
 * nothing: it is not called for those, which are most. */
dbool P_BlockLinesTouching(int x, int y, const fixed_t *box, dbool func(line_t*))
{
  return P_BlockLines(x, y, box, func);
}

//
// P_BlockThingsIterator
//
// killough 5/3/98: reformatted, cleaned up

dbool P_BlockThingsIterator(int x, int y, dbool func(mobj_t*))
{
  mobj_t *mobj;
  if (!(x<0 || y<0 || x>=bmapwidth || y>=bmapheight))
    for (mobj = blocklinks[y*bmapwidth+x]; mobj; mobj = mobj->bnext)
      if (!func(mobj))
        return FALSE;
  return TRUE;
}

//
// INTERCEPT ROUTINES
//

// 1/11/98 killough: Intercept limit removed
static intercept_t *intercepts, *intercept_p;

// Check for limit and double size if necessary -- killough
static void check_intercept(void)
{
  static size_t num_intercepts;
  size_t offset = intercept_p - intercepts;
  if (offset >= num_intercepts)
    {
      num_intercepts = num_intercepts ? num_intercepts*2 : 128;
      intercepts = realloc(intercepts, sizeof(*intercepts)*num_intercepts);
      intercept_p = intercepts + offset;
    }
}

divline_t trace;

// PIT_AddLineIntercepts.
// Looks for lines in the given block
// that intercept the given trace
// to add to the intercepts list.
//
// A line is crossed if its endpoints
// are on opposite sides of the trace.
//
// killough 5/3/98: reformatted, cleaned up

dbool PIT_AddLineIntercepts(line_t *ld)
{
  int       s1;
  int       s2;
  fixed_t   frac;
  divline_t dl;

  // avoid precision problems with two routines
  if (trace.dx >  FRACUNIT*16 || trace.dy >  FRACUNIT*16 ||
      trace.dx < -FRACUNIT*16 || trace.dy < -FRACUNIT*16)
    {
      s1 = P_PointOnDivlineSide (ld->v1->x, ld->v1->y, &trace);
      s2 = P_PointOnDivlineSide (ld->v2->x, ld->v2->y, &trace);
    }
  else
    {
      s1 = P_PointOnLineSide (trace.x, trace.y, ld);
      s2 = P_PointOnLineSide (trace.x+trace.dx, trace.y+trace.dy, ld);
    }

  if (s1 == s2)
    return TRUE;        // line isn't crossed

  // hit the line
  P_MakeDivline(ld, &dl);
  frac = P_InterceptVector(&trace, &dl);

  if (frac < 0)
    return TRUE;        // behind source

  check_intercept();    // killough

  intercept_p->frac = frac;
  intercept_p->isaline = TRUE;
  intercept_p->d.line = ld;
  intercept_p++;

  return TRUE;  // continue
}

//
// PIT_AddThingIntercepts
//
// killough 5/3/98: reformatted, cleaned up

dbool PIT_AddThingIntercepts(mobj_t *thing)
{
  fixed_t   x1, y1;
  fixed_t   x2, y2;
  int       s1, s2;
  divline_t dl;
  fixed_t   frac;

  // check a corner to corner crossection for hit
  if ((trace.dx ^ trace.dy) > 0)
    {
      x1 = thing->x - thing->radius;
      y1 = thing->y + thing->radius;
      x2 = thing->x + thing->radius;
      y2 = thing->y - thing->radius;
    }
  else
    {
      x1 = thing->x - thing->radius;
      y1 = thing->y - thing->radius;
      x2 = thing->x + thing->radius;
      y2 = thing->y + thing->radius;
    }

  s1 = P_PointOnDivlineSide (x1, y1, &trace);
  s2 = P_PointOnDivlineSide (x2, y2, &trace);

  if (s1 == s2)
    return TRUE;                // line isn't crossed

  dl.x = x1;
  dl.y = y1;
  dl.dx = x2-x1;
  dl.dy = y2-y1;

  frac = P_InterceptVector (&trace, &dl);

  if (frac < 0)
    return TRUE;                // behind source

  check_intercept();            // killough

  intercept_p->frac = frac;
  intercept_p->isaline = FALSE;
  intercept_p->d.thing = thing;
  intercept_p++;

  return TRUE;          // keep going
}

//
// P_TraverseIntercepts
// Returns TRUE if the traverser function returns TRUE
// for all lines.
//
// killough 5/3/98: reformatted, cleaned up

dbool P_TraverseIntercepts(traverser_t func, fixed_t maxfrac)
{
  intercept_t *in = NULL;
  int count = intercept_p - intercepts;
  while (count--)
    {
      fixed_t dist = INT_MAX;
      intercept_t *scan;
      for (scan = intercepts; scan < intercept_p; scan++)
        if (scan->frac < dist)
          dist = (in=scan)->frac;
      if (dist > maxfrac)
        return TRUE;    // checked everything in range
      if (!func(in))
        return FALSE;           // don't bother going farther
      in->frac = INT_MAX;
    }
  return TRUE;                  // everything was traversed
}

//
// P_PathTraverse
// Traces a line from x1,y1 to x2,y2,
// calling the traverser function for each.
// Returns TRUE if the traverser function returns TRUE
// for all lines.
//
// killough 5/3/98: reformatted, cleaned up

dbool P_PathTraverse(fixed_t x1, fixed_t y1, fixed_t x2, fixed_t y2,
                       int flags, dbool trav(intercept_t *))
{
  fixed_t xt1, yt1;
  fixed_t xt2, yt2;
  fixed_t xstep, ystep;
  fixed_t partial;
  fixed_t xintercept, yintercept;
  int64_t xo, yo;             /* from the origin of the blockmap */
  fixed_t dx, dy;
  int     mapx, mapy;
  int     mapxstep, mapystep;
  int     count;

  validcount++;
  intercept_p = intercepts;

  if (!(((int64_t)x1-bmaporgx)&(MAPBLOCKSIZE-1)))
    x1 += FRACUNIT;     // don't side exactly on a line

  if (!(((int64_t)y1-bmaporgy)&(MAPBLOCKSIZE-1)))
    y1 += FRACUNIT;     // don't side exactly on a line

  trace.x = x1;
  trace.y = y1;
  trace.dx = WRAP_SUB(x2, x1);
  trace.dy = WRAP_SUB(y2, y1);

  xo  = (int64_t)x1 - bmaporgx;
  yo  = (int64_t)y1 - bmaporgy;
  dx  = trace.dx;
  dy  = trace.dy;
  xt1 = P_BlockX(x1, 0);
  yt1 = P_BlockY(y1, 0);
  xt2 = P_BlockX(x2, 0);
  yt2 = P_BlockY(y2, 0);

  if (xt2 > xt1)
    {
      mapxstep = 1;
      partial = FRACUNIT - ((fixed_t)(xo>>MAPBTOFRAC)&(FRACUNIT-1));
      ystep = FixedDiv (dy,D_abs(dx));
    }
  else
    if (xt2 < xt1)
      {
        mapxstep = -1;
        partial = (fixed_t)(xo>>MAPBTOFRAC)&(FRACUNIT-1);
        ystep = FixedDiv (dy,D_abs(dx));
      }
    else
      {
        mapxstep = 0;
        partial = FRACUNIT;
        ystep = 256*FRACUNIT;
      }

  yintercept = (fixed_t)(yo>>MAPBTOFRAC) + FixedMul(partial, ystep);

  if (yt2 > yt1)
    {
      mapystep = 1;
      partial = FRACUNIT - ((fixed_t)(yo>>MAPBTOFRAC)&(FRACUNIT-1));
      xstep = FixedDiv (dx,D_abs(dy));
    }
  else
    if (yt2 < yt1)
      {
        mapystep = -1;
        partial = (fixed_t)(yo>>MAPBTOFRAC)&(FRACUNIT-1);
        xstep = FixedDiv (dx,D_abs(dy));
      }
    else
      {
        mapystep = 0;
        partial = FRACUNIT;
        xstep = 256*FRACUNIT;
      }

  xintercept = (fixed_t)(xo>>MAPBTOFRAC) + FixedMul (partial, xstep);

  // Step through map blocks.
  // Count is present to prevent a round off error
  // from skipping the break.

  mapx = xt1;
  mapy = yt1;

  for (count = 0; count < 64; count++)
    {
      if (flags & PT_ADDLINES)
        if (!P_BlockLinesIterator(mapx, mapy,PIT_AddLineIntercepts))
          return FALSE; // early out

      if (flags & PT_ADDTHINGS
          && mapx >= 0 && mapy >= 0 && mapx < bmapwidth && mapy < bmapheight)
        {
          mobj_t *mobj;
          for (mobj = blocklinks[mapy*bmapwidth+mapx]; mobj; mobj = mobj->bnext)
            PIT_AddThingIntercepts(mobj);   /* never ends the trace */
        }

      if (mapx == xt2 && mapy == yt2)
        break;

      if ((yintercept >> FRACBITS) == mapy)
        {
          yintercept = WRAP_ADD(yintercept, ystep);
          mapx += mapxstep;
        }
      else
        if ((xintercept >> FRACBITS) == mapx)
          {
            xintercept = WRAP_ADD(xintercept, xstep);
            mapy += mapystep;
          }
    }

  // go through the sorted list
  return P_TraverseIntercepts(trav, FRACUNIT);
}
