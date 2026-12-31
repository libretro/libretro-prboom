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
 *      LineOfSight/Visibility checks, uses REJECT Lookup Table.
 *
 *-----------------------------------------------------------------------------*/

#include "doomstat.h"
#include "r_main.h"
#include "p_map.h"
#include "p_maputl.h"
#include "p_setup.h"
#include "m_bbox.h"
#include "lprintf.h"

//
// P_CheckSight
//
// killough 4/19/98:
// Convert LOS info to struct for reentrancy and efficiency of data locality

typedef struct {
  fixed_t sightzstart, t2x, t2y;   // eye z of looker
  divline_t strace;                // from t1 to t2
  fixed_t topslope, bottomslope;   // slopes to top and bottom of target
  fixed_t bbox[4];
  fixed_t maxz,minz;               // cph - z optimisations for 2sided lines
} los_t;

static los_t los; // cph - made static

//
// P_DivlineSide
// Returns side 0 (front), 1 (back), or 2 (on).
//
// killough 4/19/98: made static, cleaned up

static INLINE int P_DivlineSide(fixed_t x, fixed_t y, const divline_t *node)
{
  fixed_t left, right;
  return
    !node->dx ? x == node->x ? 2 : x <= node->x ? node->dy > 0 : node->dy < 0 :
    !node->dy ? ( compatibility_level < prboom_4_compatibility ? x : y) == node->y ? 2 : y <= node->y ? node->dx < 0 : node->dx > 0 :
    (right = (WRAP_SUB(y, node->y) >> FRACBITS) * (node->dx >> FRACBITS)) <
    (left  = (WRAP_SUB(x, node->x) >> FRACBITS) * (node->dy >> FRACBITS)) ? 0 :
    right == left ? 2 : 1;
}

//
// P_CrossSubsector
// Returns TRUE
//  if strace crosses the given subsector successfully.
//
// killough 4/19/98: made static and cleaned up

static dbool   P_CrossSubsector(int num)
{
  seg_t *seg = segs + subsectors[num].firstline;
  int count;
  fixed_t opentop = 0, openbottom = 0;
  const sector_t *front = NULL, *back = NULL;

  for (count = subsectors[num].numlines; --count >= 0; seg++) { // check lines
    line_t *line = seg->linedef;
    divline_t divl;

   if(!line) // figgi -- skip minisegs
     continue;

    // allready checked other side?
    if (line->validcount == validcount)
      continue;

    line->validcount = validcount;

    /* OPTIMIZE: killough 4/20/98: Added quick bounding-box rejection test
     * cph - this is causing demo desyncs on original Doom demos.
     *  Who knows why. Exclude test for those.
     */
    if (!demo_compatibility)
    if (line->bbox[BOXLEFT  ] > los.bbox[BOXRIGHT ] ||
  line->bbox[BOXRIGHT ] < los.bbox[BOXLEFT  ] ||
  line->bbox[BOXBOTTOM] > los.bbox[BOXTOP   ] ||
  line->bbox[BOXTOP]    < los.bbox[BOXBOTTOM])
      continue;

    // cph - do what we can before forced to check intersection
    if (line->flags & ML_TWOSIDED) {

      // no wall to block sight with?
      if ((front = seg->frontsector)->floorheight ==
    (back = seg->backsector)->floorheight   &&
    front->ceilingheight == back->ceilingheight)
  continue;

      // possible occluder
      // because of ceiling height differences
      opentop = front->ceilingheight < back->ceilingheight ?
  front->ceilingheight : back->ceilingheight ;

      // because of floor height differences
      openbottom = front->floorheight > back->floorheight ?
  front->floorheight : back->floorheight ;

      // cph - reject if does not intrude in the z-space of the possible LOS
      if ((opentop >= los.maxz) && (openbottom <= los.minz))
  continue;
    }

    { // Forget this line if it doesn't cross the line of sight
      const vertex_t *v1,*v2;

      v1 = line->v1;
      v2 = line->v2;

      if (P_DivlineSide(v1->x, v1->y, &los.strace) ==
          P_DivlineSide(v2->x, v2->y, &los.strace))
        continue;

      divl.dx = WRAP_SUB(v2->x, (divl.x = v1->x));
      divl.dy = WRAP_SUB(v2->y, (divl.y = v1->y));

      // line isn't crossed?
      if (P_DivlineSide(los.strace.x, los.strace.y, &divl) ==
    P_DivlineSide(los.t2x, los.t2y, &divl))
  continue;
    }

    // cph - if bottom >= top or top < minz or bottom > maxz then it must be
    // solid wrt this LOS
    if (!(line->flags & ML_TWOSIDED) || (openbottom >= opentop) ||
  (opentop < los.minz) || (openbottom > los.maxz))
  return FALSE;

    { // crosses a two sided line
      /* cph 2006/07/15 - oops, we missed this in 2.4.0 & .1;
       *  use P_InterceptVector2 for those compat levels only. */ 
      fixed_t frac = (compatibility_level == prboom_5_compatibility || compatibility_level == prboom_6_compatibility) ?
		      P_InterceptVector2(&los.strace, &divl) : 
		      P_InterceptVector(&los.strace, &divl);

      if (front->floorheight != back->floorheight) {
        fixed_t slope = FixedDiv(openbottom - los.sightzstart , frac);
        if (slope > los.bottomslope)
            los.bottomslope = slope;
      }

      if (front->ceilingheight != back->ceilingheight)
        {
          fixed_t slope = FixedDiv(opentop - los.sightzstart , frac);
          if (slope < los.topslope)
            los.topslope = slope;
        }

      if (los.topslope <= los.bottomslope)
        return FALSE;               // stop
    }
  }
  // passed the subsector ok
  return TRUE;
}

//
// P_CrossBSPNode
// Returns TRUE
//  if strace crosses the given node successfully.
//
// killough 4/20/98: rewritten to remove tail recursion, clean up, and optimize
// cph - Made to use R_PointOnSide instead of P_DivlineSide, since the latter
//  could return 2 which was ambigous, and the former is
//  better optimised; also removes two casts :-)

static dbool   P_CrossBSPNode_LxDoom(int bspnum)
{
  while (!(bspnum & NF_SUBSECTOR))
    {
      register const node_t *bsp = nodes + bspnum;
      int side,side2;
      side = R_PointOnSide(los.strace.x, los.strace.y, bsp);
      side2 = R_PointOnSide(los.t2x, los.t2y, bsp);
      if (side == side2)
         bspnum = bsp->children[side]; // doesn't touch the other side
      else         // the partition plane is crossed here
        if (!P_CrossBSPNode_LxDoom(bsp->children[side]))
          return 0;  // cross the starting side
        else
          bspnum = bsp->children[side^1];  // cross the ending side
    }
  return P_CrossSubsector(bspnum == -1 ? 0 : bspnum & ~NF_SUBSECTOR);
}

static dbool   P_CrossBSPNode_PrBoom(int bspnum)
{
  while (!(bspnum & NF_SUBSECTOR))
    {
      register const node_t *bsp = nodes + bspnum;
      int side,side2;
      side = P_DivlineSide(los.strace.x,los.strace.y,(const divline_t *)bsp)&1;
      side2= P_DivlineSide(los.t2x, los.t2y, (const divline_t *) bsp);
      if (side == side2)
         bspnum = bsp->children[side]; // doesn't touch the other side
      else         // the partition plane is crossed here
        if (!P_CrossBSPNode_PrBoom(bsp->children[side]))
          return 0;  // cross the starting side
        else
          bspnum = bsp->children[side^1];  // cross the ending side
    }
  return P_CrossSubsector(bspnum == -1 ? 0 : bspnum & ~NF_SUBSECTOR);
}

/* proff - Moved the compatibility check outside the functions
 * this gives a slight speedup
 */
static dbool   P_CrossBSPNode(int bspnum)
{
  /* cph - LxDoom used some R_* funcs here */
  if (compatibility_level == lxdoom_1_compatibility)
    return P_CrossBSPNode_LxDoom(bspnum);
  else
    return P_CrossBSPNode_PrBoom(bspnum);
}

#ifndef MEMORY_LOW
/* What a line of sight asks of the map, in the order it is asked for: the
 * segs, lines, vertices and sectors it is spread over are each somewhere
 * else, and all but the sectors' heights hold still.  Every test a line is
 * put to can only let it off or have it block, so they may come in any
 * order, a line may be met twice, and one that never blocks may be left
 * out: the answer is that of P_CrossBSPNode. */
typedef struct
{
  fixed_t x1, y1, x2, y2;
  int front, back;                 /* sectors; no back: a wall */
} sightline_t;

/* A line that a polyobject moves, or a corner of: its front is ~front, and
 * x1 the line, to be looked up each time. */

typedef struct
{
  divline_t part;
  int child[2];                    /* a node, or SIGHT_SUB and a subsector */
} sightnode_t;

#define SIGHT_SUB   0x40000000
#define SIGHT_CLEAR (-1)           /* nothing in there blocks any sight */

static sightline_t *sight_lines;
static int         *sight_first;   /* by subsector, and one past the last */
static sightnode_t *sight_nodes;
static int          sight_root;
static int         *sight_sub;     /* by line, the subsector it is there for */
static int         *sight_line;    /* and which of the map's it is */
static dbool        sight_moving;  /* P_SightPolyobjs has been */
/* the node that a node, and past those a subsector, is a child of, and in
 * the lowest bit which: -1 for the root */
static int         *sight_above;

/* What was last in a looker's way, which most often is again: a wall, or
 * the floor and the ceiling that left nothing between them.  It is no more
 * than where to look first: any lines may be in here. */
#define SIGHT_HINTS 4096           /* a power of two */
typedef struct { int line[2]; } sighthint_t;
static sighthint_t  sight_hint[SIGHT_HINTS];
static sighthint_t  sight_shut;    /* what P_SightLines has found so far */

void P_FreeSight(void)
{
  sight_lines  = NULL;             /* it was the level's memory */
  sight_moving = FALSE;
}

void P_InitSight(void)
{
  int i, j, k, n = 0;

  P_FreeSight();
  if (numnodes <= 0)
    return;
  for (i = 0; i < numsubsectors; i++)
  {
    /* a seg in two of them, and there is no room: the slow way it is */
    if (subsectors[i].numlines > numsegs - n)
      return;
    n += subsectors[i].numlines;
  }
  n = 0;
  sight_first = Z_Malloc((numsubsectors + 1) * sizeof(*sight_first), PU_LEVEL, 0);
  sight_nodes = Z_Malloc(numnodes * sizeof(*sight_nodes), PU_LEVEL, 0);
  sight_lines = Z_Malloc((numsegs + 1) * sizeof(*sight_lines), PU_LEVEL, 0);
  sight_sub   = Z_Malloc((numsegs + 1) * sizeof(*sight_sub), PU_LEVEL, 0);
  sight_line  = Z_Malloc((numsegs + 1) * sizeof(*sight_line), PU_LEVEL, 0);
  sight_above = Z_Malloc((numnodes + numsubsectors) * sizeof(*sight_above), PU_LEVEL, 0);
  memset(sight_hint, -1, sizeof(sight_hint));
  for (i = 0; i < numsubsectors; i++)
  {
    const seg_t *seg = segs + subsectors[i].firstline;
    sight_first[i] = n;
    for (j = 0; j < subsectors[i].numlines; j++)
    {
      const line_t *line = seg[j].linedef;
      sightline_t *l = sight_lines + n;
      dbool two;
      if (!line)
        continue;
      two = (line->flags & ML_TWOSIDED) && seg[j].backsector;
      if (two && seg[j].frontsector == seg[j].backsector)
        continue;
      for (k = 0; k < j && seg[k].linedef != line; k++)
        ;
      if (k < j)
        continue;
      l->x1    = line->v1->x;
      l->y1    = line->v1->y;
      l->x2    = line->v2->x;
      l->y2    = line->v2->y;
      l->front = (int)(seg[j].frontsector - sectors);
      l->back  = two ? (int)(seg[j].backsector - sectors) : -1;
      sight_line[n]  = (int)(line - lines);
      sight_sub[n++] = i;
    }
  }
  sight_first[i] = n;
  /* children come before their parents */
  for (i = 0; i < numnodes; i++)
  {
    const node_t *node = nodes + i;
    sightnode_t *s = sight_nodes + i;
    s->part = *(const divline_t *)node;
    for (j = 0; j < 2; j++)
    {
      int c = node->children[j];
      if (c & NF_SUBSECTOR)
      {
        c = c == -1 ? 0 : c & ~NF_SUBSECTOR;
        sight_above[numnodes + c] = i << 1 | j;
        s->child[j] = sight_first[c] == sight_first[c + 1] ? SIGHT_CLEAR : c | SIGHT_SUB;
      }
      else if (c >= i)
      {
        /* nodes in an order of their own */
        P_FreeSight();
        return;
      }
      else
      {
        sight_above[c] = i << 1 | j;
        s->child[j] = sight_nodes[c].child[0] == SIGHT_CLEAR
          && sight_nodes[c].child[1] == SIGHT_CLEAR ? SIGHT_CLEAR : c;
      }
    }
  }
  sight_root = numnodes - 1;
  sight_above[sight_root] = -1;
}

void P_SightPolyobjs(void)
{
  uint8_t *moved;
  int i, j, n;
  if (!sight_lines || sight_moving)
    return;
  moved = Z_Calloc(numvertexes + 1, 1, PU_STATIC, 0);
  for (i = 0; i < po_NumPolyobjs; i++)
    for (j = 0; j < polyobjs[i].numsegs; j++)
    {
      const seg_t *seg = polyobjs[i].segs[j];
      moved[seg->v1 - vertexes] = moved[seg->v2 - vertexes] = 1;
      moved[seg->linedef->v1 - vertexes] = moved[seg->linedef->v2 - vertexes] = 1;
    }
  n = sight_first[numsubsectors];
  for (i = 0; i < n; i++)
  {
    const line_t *line = lines + sight_line[i];
    if (moved[line->v1 - vertexes] || moved[line->v2 - vertexes])
    {
      sight_lines[i].front = ~sight_lines[i].front;
      sight_lines[i].x1    = sight_line[i];
    }
  }
  Z_Free(moved);
  sight_moving = TRUE;
}

/* P_DivlineSide for the line of sight, whose dx and dy are the same for
 * all it is asked of */
static INLINE int P_StraceSide(fixed_t x, fixed_t y, int dx, int dy)
{
  int right = (WRAP_SUB(y, los.strace.y) >> FRACBITS) * dx;
  int left  = (WRAP_SUB(x, los.strace.x) >> FRACBITS) * dy;
  return right < left ? 0 : right == left ? 2 : 1;
}

/* The lines from l to end: FALSE when one blocks the sight. */
static dbool P_SightLines(const sightline_t *at, const sightline_t *end)
{
  const int slant  = los.strace.dx && los.strace.dy;
  const int dx     = los.strace.dx >> FRACBITS, dy = los.strace.dy >> FRACBITS;
  const dbool box  = !demo_compatibility;

  for (; at != end; at++)
  {
    const sightline_t *l = at;
    sightline_t now;
    const sector_t *front, *back;
    fixed_t opentop = 0, openbottom = 0, frac, slope;
    divline_t divl;

    if (l->front < 0)
    {
      const line_t *line = lines + l->x1;
      /* its box is moved apart from its corners, and has the say */
      if (box && (line->bbox[BOXLEFT] > los.bbox[BOXRIGHT] || line->bbox[BOXRIGHT] < los.bbox[BOXLEFT]
            || line->bbox[BOXBOTTOM] > los.bbox[BOXTOP] || line->bbox[BOXTOP] < los.bbox[BOXBOTTOM]))
        continue;
      now.x1    = line->v1->x;
      now.y1    = line->v1->y;
      now.x2    = line->v2->x;
      now.y2    = line->v2->y;
      now.front = ~l->front;
      now.back  = l->back;
      l         = &now;
    }
    else if (box && ((l->x1 > los.bbox[BOXRIGHT] && l->x2 > los.bbox[BOXRIGHT])
          || (l->x1 < los.bbox[BOXLEFT] && l->x2 < los.bbox[BOXLEFT])
          || (l->y1 > los.bbox[BOXTOP] && l->y2 > los.bbox[BOXTOP])
          || (l->y1 < los.bbox[BOXBOTTOM] && l->y2 < los.bbox[BOXBOTTOM])))
      continue;
    if (slant ? P_StraceSide(l->x1, l->y1, dx, dy) == P_StraceSide(l->x2, l->y2, dx, dy)
              : P_DivlineSide(l->x1, l->y1, &los.strace) == P_DivlineSide(l->x2, l->y2, &los.strace))
      continue;
    divl.x  = l->x1;
    divl.y  = l->y1;
    divl.dx = WRAP_SUB(l->x2, l->x1);
    divl.dy = WRAP_SUB(l->y2, l->y1);
    if (P_DivlineSide(los.strace.x, los.strace.y, &divl) == P_DivlineSide(los.t2x, los.t2y, &divl))
      continue;
    if (l->back < 0)
    {
      sight_shut.line[0] = (int)(at - sight_lines);
      sight_shut.line[1] = -1;
      return FALSE;
    }

    front = sectors + l->front;
    back  = sectors + l->back;
    if (front->floorheight == back->floorheight && front->ceilingheight == back->ceilingheight)
      continue;
    opentop    = MIN(front->ceilingheight, back->ceilingheight);
    openbottom = MAX(front->floorheight, back->floorheight);
    if (opentop >= los.maxz && openbottom <= los.minz)
      continue;
    if (openbottom >= opentop || opentop < los.minz || openbottom > los.maxz)
    {
      sight_shut.line[0] = (int)(at - sight_lines);
      sight_shut.line[1] = -1;
      return FALSE;
    }

    frac = (compatibility_level == prboom_5_compatibility || compatibility_level == prboom_6_compatibility)
      ? P_InterceptVector2(&los.strace, &divl) : P_InterceptVector(&los.strace, &divl);
    if (front->floorheight != back->floorheight)
    {
      slope = FixedDiv(openbottom - los.sightzstart, frac);
      if (slope > los.bottomslope)
      {
        los.bottomslope    = slope;
        sight_shut.line[0] = (int)(at - sight_lines);
      }
    }
    if (front->ceilingheight != back->ceilingheight)
    {
      slope = FixedDiv(opentop - los.sightzstart, frac);
      if (slope < los.topslope)
      {
        los.topslope       = slope;
        sight_shut.line[1] = (int)(at - sight_lines);
      }
    }
    if (los.topslope <= los.bottomslope)
      return FALSE;
  }
  return TRUE;
}

/* Whether P_SightNode comes to a subsector, short of being stopped: it is
 * on the way at every node above it. */
static dbool P_SightMeets(int sub)
{
  int up;
  for (up = sight_above[numnodes + sub]; up >= 0; up = sight_above[up >> 1])
  {
    const divline_t *part = &sight_nodes[up >> 1].part;
    int side = P_DivlineSide(los.strace.x, los.strace.y, part) & 1;
    if (side != (up & 1) && side == P_DivlineSide(los.t2x, los.t2y, part))
      return FALSE;
  }
  return TRUE;
}

static dbool P_SightNode(int num)
{
  while (num != SIGHT_CLEAR)
  {
    const sightnode_t *s;
    int side, side2;
    if (num & SIGHT_SUB)
    {
      num &= ~SIGHT_SUB;
      return P_SightLines(sight_lines + sight_first[num], sight_lines + sight_first[num + 1]);
    }
    s     = sight_nodes + num;
    side  = P_DivlineSide(los.strace.x, los.strace.y, &s->part) & 1;
    side2 = P_DivlineSide(los.t2x, los.t2y, &s->part);
    if (side != side2)
    {
      if (!P_SightNode(s->child[side]))
        return FALSE;
      side ^= 1;
    }
    num = s->child[side];
  }
  return TRUE;
}

static dbool P_SightTrace(const mobj_t *looker)
{
  sighthint_t *hint = &sight_hint[((size_t)looker >> 4 ^ (size_t)looker >> 14) & (SIGHT_HINTS - 1)];
  const los_t keep = los;
  int i, open = 1;
  sight_shut.line[0] = sight_shut.line[1] = -1;
  for (i = 0; i < 2 && open; i++)
    if (hint->line[i] >= 0)
      open = P_SightLines(sight_lines + hint->line[i], sight_lines + hint->line[i] + 1);
  /* all it took are lines P_SightNode comes to */
  if (!open && (sight_shut.line[0] < 0 || P_SightMeets(sight_sub[sight_shut.line[0]]))
      && (sight_shut.line[1] < 0 || P_SightMeets(sight_sub[sight_shut.line[1]])))
    return FALSE;
  los = keep;
  sight_shut.line[0] = sight_shut.line[1] = -1;
  if (P_SightNode(sight_root))
    return TRUE;
  *hint = sight_shut;
  return FALSE;
}
#endif

//
// P_CheckSight
// Returns TRUE
//  if a straight line between t1 and t2 is unobstructed.
// Uses REJECT.
//
// killough 4/20/98: cleaned up, made to use new LOS struct

dbool   P_CheckSight(mobj_t *t1, mobj_t *t2)
{
  const sector_t *s1 = t1->subsector->sector;
  const sector_t *s2 = t2->subsector->sector;
  int pnum = (s1-sectors)*numsectors + (s2-sectors);

  // First check for trivial rejection.
  // Determine subsector entries in REJECT table.
  //
  // Check in REJECT table.

  if (rejectmatrix && (rejectmatrix[pnum>>3] & (1 << (pnum&7))))   // can't possibly be connected
    return FALSE;

  // killough 4/19/98: make fake floors and ceilings block monster view

  if ((s1->heightsec != -1 &&
       ((t1->z + t1->height <= sectors[s1->heightsec].floorheight &&
         t2->z >= sectors[s1->heightsec].floorheight) ||
        (t1->z >= sectors[s1->heightsec].ceilingheight &&
         t2->z + t1->height <= sectors[s1->heightsec].ceilingheight)))
      ||
      (s2->heightsec != -1 &&
       ((t2->z + t2->height <= sectors[s2->heightsec].floorheight &&
         t1->z >= sectors[s2->heightsec].floorheight) ||
        (t2->z >= sectors[s2->heightsec].ceilingheight &&
         t1->z + t2->height <= sectors[s2->heightsec].ceilingheight))))
    return FALSE;

  /* killough 11/98: shortcut for melee situations
   * same subsector? obviously visible
   * cph - compatibility optioned for demo sync, cf HR06-UV.LMP */
  if ((t1->subsector == t2->subsector) &&
      (compatibility_level >= mbf_compatibility))
    return TRUE;

  // An unobstructed LOS is possible.
  // Now look from eyes of t1 to any part of t2.

  validcount++;

  los.sightzstart = WRAP_ADD(t1->z, t1->height - (t1->height>>2));
  los.bottomslope = WRAP_SUB(t2->z, los.sightzstart);
  los.topslope    = WRAP_ADD(los.bottomslope, t2->height);
  los.strace.dx = WRAP_SUB(los.t2x = t2->x, los.strace.x = t1->x);
  los.strace.dy = WRAP_SUB(los.t2y = t2->y, los.strace.y = t1->y);

  if (t1->x > t2->x)
    los.bbox[BOXRIGHT] = t1->x, los.bbox[BOXLEFT] = t2->x;
  else
    los.bbox[BOXRIGHT] = t2->x, los.bbox[BOXLEFT] = t1->x;

  if (t1->y > t2->y)
    los.bbox[BOXTOP] = t1->y, los.bbox[BOXBOTTOM] = t2->y;
  else
    los.bbox[BOXTOP] = t2->y, los.bbox[BOXBOTTOM] = t1->y;

  /* cph - calculate min and max z of the potential line of sight
   * For old demos, we disable this optimisation by setting them to
   * the extremes */
  switch (compatibility_level) {
  case lxdoom_1_compatibility:
    if (los.sightzstart < t2->z) {
      los.maxz = t2->z + t2->height; los.minz = los.sightzstart;
    } else if (los.sightzstart > t2->z + t2->height) {
      los.maxz = los.sightzstart; los.minz = t2->z;
    } else {
      los.maxz = t2->z + t2->height; los.minz = t2->z;
    }
    break;
  default:
    los.maxz = INT_MAX; los.minz = INT_MIN;
  }

#ifndef MEMORY_LOW
  /* LxDoom's nodes had their own way of telling the sides */
  if (sight_lines && (sight_moving || !po_NumPolyobjs) && compatibility_level != lxdoom_1_compatibility)
    return P_SightTrace(t1);
#endif
  // the head node is the last node output
  return P_CrossBSPNode(numnodes-1);
}
