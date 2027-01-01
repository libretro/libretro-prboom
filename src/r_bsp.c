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
 *      BSP traversal, handling of LineSegs for rendering.
 *
 *-----------------------------------------------------------------------------*/

#include "doomstat.h"
#include "m_bbox.h"
#include "r_main.h"
#include "r_segs.h"
#include "r_plane.h"
#include "r_dynlight.h"
#include "p_sectorportal.h"

/* set per subsector: the true sector index before any FakeFlat rewrite */
int r_real_secnum = -1;
#include "r_things.h"
#include "r_bsp.h"
#include "p_lineportal.h"
#include "p_ffloor.h"
#include "v_video.h"
#include "lprintf.h"

seg_t     *curline;
side_t    *sidedef;
line_t    *linedef;
sector_t  *frontsector;
sector_t  *backsector;
drawseg_t *ds_p;

// killough 4/7/98: indicates doors closed wrt automap bugfix:
// cph - replaced by linedef rendering flags - int      doorclosed;

// killough: New code which removes 2s linedef limit
drawseg_t *drawsegs;
unsigned  maxdrawsegs;
// drawseg_t drawsegs[MAXDRAWSEGS];       // old code -- killough

//
// R_ClearDrawSegs
//

void R_ClearDrawSegs(void)
{
  ds_p = drawsegs;
}

// CPhipps -
// Instead of clipsegs, let's try using an array with one entry for each column,
// indicating whether it's blocked by a solid wall yet or not.

uint8_t solidcol[MAX_SCREENWIDTH];

// CPhipps -
// R_ClipWallSegment
//
// Replaces the old R_Clip*WallSegment functions. It draws bits of walls in those
// columns which aren't solid, and updates the solidcol[] array appropriately

static void R_ClipWallSegment(int first, int last, dbool   solid)
{
   uint8_t *p;
   while (first < last)
   {
      if (solidcol[first])
      {
         if (!(p = memchr(solidcol+first, 0, last-first))) return; // All solid
         first = p - solidcol;
      }
      else
      {
         int to;
         if (!(p = memchr(solidcol+first, 1, last-first))) to = last;
         else to = p - solidcol;
         R_StoreWallRange(first, to-1);
         if (solid)
            memset(solidcol+first,1,to-first);
         first = to;
      }
   }
}

//
// R_ClearClipSegs
//

void R_ClearClipSegs (void)
{
  memset(solidcol, 0, SCREENWIDTH);
}

// killough 1/18/98 -- This function is used to fix the automap bug which
// showed lines behind closed doors simply because the door had a dropoff.
//
// cph - converted to R_RecalcLineFlags. This recalculates all the flags for
// a line, including closure and texture tiling.

static void R_RecalcLineFlags(void)
{
  linedef->r_validcount = gametic;

  /* First decide if the line is closed, normal, or invisible */
  if (!(linedef->flags & ML_TWOSIDED)
      || backsector->ceilingheight <= frontsector->floorheight
      || backsector->floorheight >= frontsector->ceilingheight
      || (
    // if door is closed because back is shut:
    backsector->ceilingheight <= backsector->floorheight

    // preserve a kind of transparent door/lift special effect:
    && (backsector->ceilingheight >= frontsector->ceilingheight ||
        curline->sidedef->toptexture)

    && (backsector->floorheight <= frontsector->floorheight ||
        curline->sidedef->bottomtexture)

    // properly render skies (consider door "open" if both ceilings are sky):
    && (backsector->ceilingpic !=skyflatnum ||
        frontsector->ceilingpic!=skyflatnum)
    )
      )
    linedef->r_flags = RF_CLOSED;
  else if (line_portals_active && lineportals &&
           lineportals[linedef - lines].active)
    /* A visual line portal's opening shows its partner's surroundings, not
     * the sector behind it, so the line blocks the view exactly as a closed
     * door does -- otherwise the back sector draws through the window and
     * the composite has nothing left to paint into. */
    linedef->r_flags = RF_CLOSED;
  else {
    // Reject empty lines used for triggers
    //  and special events.
    // Identical floor and ceiling on both sides,
    // identical light levels on both sides,
    // and no middle texture.
    // CPhipps - recode for speed, not certain if this is portable though
    //
    // A 3D-floor (ZDoom Sector_Set3DFloor) sector is most often the same
    // floor/ceiling/light as the sector beside it -- a platform you can walk
    // onto -- and differs only by the slab inside it.  Such a line must NOT be
    // treated as an empty trigger line: the slab's faces (and surfaces) are
    // rendered from the drawseg this line produces, so force it to render.
    if (backsector->ffloors || frontsector->ffloors) {
      linedef->r_flags = 0; return;
    }
    /* so must the edge of a portal's window, whose sector is as a rule its
     * neighbour's twin: R_StoreWallRange marks it */
    if (sector_portals_active && curline->backsector
        && curline->frontsector != curline->backsector)
    {
      int fs = (int)(curline->frontsector - sectors);
      int bs = (int)(curline->backsector - sectors);
      if ((floorportals && (floorportals[fs].active || floorportals[bs].active)) ||
          (ceilingportals && (ceilingportals[fs].active || ceilingportals[bs].active)))
      {
        linedef->r_flags = 0; return;
      }
    }
    if (backsector->ceilingheight != frontsector->ceilingheight
  || backsector->floorheight != frontsector->floorheight
  || curline->sidedef->midtexture
  || backsector->skybox != frontsector->skybox  /* another sky */
  || memcmp(&backsector->floor_xoffs, &frontsector->floor_xoffs,
      sizeof(frontsector->floor_xoffs) + sizeof(frontsector->floor_yoffs) +
      sizeof(frontsector->ceiling_xoffs) + sizeof(frontsector->ceiling_yoffs) +
      sizeof(frontsector->ceilingpic) + sizeof(frontsector->floorpic) +
      sizeof(frontsector->lightlevel) + sizeof(frontsector->floorlightsec) +
      sizeof(frontsector->ceilinglightsec))) {
      linedef->r_flags = 0; return;
    } else
      linedef->r_flags = RF_IGNORE;
  }

  /* cph - I'm too lazy to try and work with offsets in this */
  if (curline->sidedef->rowoffset) return;

  /* Now decide on texture tiling */
  if (linedef->flags & ML_TWOSIDED) {
    int c;

    /* Does top texture need tiling */
    if ((c = WRAP_SUB(frontsector->ceilingheight, backsector->ceilingheight)) > 0 &&
   (textureheight[texturetranslation[curline->sidedef->toptexture]] > c))
      linedef->r_flags |= RF_TOP_TILE;

    /* Does bottom texture need tiling */
    if ((c = WRAP_SUB(frontsector->floorheight, backsector->floorheight)) > 0 &&
   (textureheight[texturetranslation[curline->sidedef->bottomtexture]] > c))
      linedef->r_flags |= RF_BOT_TILE;
  } else {
    int c;
    /* Does middle texture need tiling */
    if ((c = WRAP_SUB(frontsector->ceilingheight, frontsector->floorheight)) > 0 &&
   (textureheight[texturetranslation[curline->sidedef->midtexture]] > c))
      linedef->r_flags |= RF_MID_TILE;
  }
}

//
// killough 3/7/98: Hack floor/ceiling heights for deep water etc.
//
// If player's view height is underneath fake floor, lower the
// drawn ceiling to be just under the floor height, and replace
// the drawn floor and ceiling textures, and light level, with
// the control sector's.
//
// Similar for ceiling, only reflected.
//
// killough 4/11/98, 4/13/98: fix bugs, add 'back' parameter
//

sector_t *R_FakeFlat(sector_t *sec, sector_t *tempsec,
                     int *floorlightlevel, int *ceilinglightlevel,
                     dbool   back)
{
  if (floorlightlevel)
  {
    int fl = sec->floorlightsec == -1 ?
      sec->lightlevel : sectors[sec->floorlightsec].lightlevel;
    /* ZDoom UDMF per-plane light: absolute replaces, otherwise adds. */
    if (sec->lightfloor_absolute)
      fl = sec->lightfloor;
    else
      fl += sec->lightfloor;
    if (fl < 0)   fl = 0;
    if (fl > 255) fl = 255;
    *floorlightlevel = fl;
  }

  if (ceilinglightlevel)
  {
    int cl = sec->ceilinglightsec == -1 ? // killough 4/11/98
      sec->lightlevel : sectors[sec->ceilinglightsec].lightlevel;
    if (sec->lightceiling_absolute)
      cl = sec->lightceiling;
    else
      cl += sec->lightceiling;
    if (cl < 0)   cl = 0;
    if (cl > 255) cl = 255;
    *ceilinglightlevel = cl;
  }

  if (sec->heightsec != -1)
    {
      const sector_t *s = &sectors[sec->heightsec];
      int heightsec = viewplayer->mo->subsector->sector->heightsec;
      int underwater = heightsec!=-1 && viewz<=sectors[heightsec].floorheight;

      // Replace sector being drawn, with a copy to be hacked
      *tempsec = *sec;

      // Replace floor and ceiling height with other sector's heights.
      tempsec->floorheight   = s->floorheight;
      tempsec->ceilingheight = s->ceilingheight;

      // killough 11/98: prevent sudden light changes from non-water sectors:
      if (underwater && (tempsec->  floorheight = sec->floorheight,
                          tempsec->ceilingheight = s->floorheight-1, !back))
        {                   // head-below-floor hack
          tempsec->floorpic    = s->floorpic;
          tempsec->floor_xoffs = s->floor_xoffs;
          tempsec->floor_yoffs = s->floor_yoffs;

          if (underwater) {
            if (s->ceilingpic == skyflatnum) {
		tempsec->floorheight   = tempsec->ceilingheight+1;
		tempsec->ceilingpic    = tempsec->floorpic;
                tempsec->ceiling_xoffs = tempsec->floor_xoffs;
                tempsec->ceiling_yoffs = tempsec->floor_yoffs;
	    } else {
		tempsec->ceilingpic    = s->ceilingpic;
		tempsec->ceiling_xoffs = s->ceiling_xoffs;
		tempsec->ceiling_yoffs = s->ceiling_yoffs;
	    }
	  }

          tempsec->lightlevel  = s->lightlevel;

          if (floorlightlevel)
            *floorlightlevel = s->floorlightsec == -1 ? s->lightlevel :
            sectors[s->floorlightsec].lightlevel; // killough 3/16/98

          if (ceilinglightlevel)
            *ceilinglightlevel = s->ceilinglightsec == -1 ? s->lightlevel :
            sectors[s->ceilinglightsec].lightlevel; // killough 4/11/98
        }
      else
        if (heightsec != -1 && viewz >= sectors[heightsec].ceilingheight &&
            sec->ceilingheight > s->ceilingheight)
          {   // Above-ceiling hack
            tempsec->ceilingheight = s->ceilingheight;
            tempsec->floorheight   = s->ceilingheight + 1;

            tempsec->floorpic    = tempsec->ceilingpic    = s->ceilingpic;
            tempsec->floor_xoffs = tempsec->ceiling_xoffs = s->ceiling_xoffs;
            tempsec->floor_yoffs = tempsec->ceiling_yoffs = s->ceiling_yoffs;

            if (s->floorpic != skyflatnum)
              {
                tempsec->ceilingheight = sec->ceilingheight;
                tempsec->floorpic      = s->floorpic;
                tempsec->floor_xoffs   = s->floor_xoffs;
                tempsec->floor_yoffs   = s->floor_yoffs;
              }

            tempsec->lightlevel  = s->lightlevel;

            if (floorlightlevel)
              *floorlightlevel = s->floorlightsec == -1 ? s->lightlevel :
              sectors[s->floorlightsec].lightlevel; // killough 3/16/98

            if (ceilinglightlevel)
              *ceilinglightlevel = s->ceilinglightsec == -1 ? s->lightlevel :
              sectors[s->ceilinglightsec].lightlevel; // killough 4/11/98
          }
      sec = tempsec;               // Use other sector
    }
  return sec;
}

//
// R_AddLine
// Clips the given segment
// and adds any visible pieces to the line list.
//

static void R_AddLine (seg_t *line)
{
  int      x1;
  int      x2;
  angle_t  angle1;
  angle_t  angle2;
  angle_t  span;
  angle_t  tspan;
  static sector_t tempsec;     // killough 3/8/98: ceiling/water hack

  curline = line;

  angle1 = R_PointToAngle (line->v1->x, line->v1->y);
  angle2 = R_PointToAngle (line->v2->x, line->v2->y);

  // Clip to view edges.
  span = angle1 - angle2;

  // Back side, i.e. backface culling
  if (span >= ANG180)
    return;

  // Global angle needed by segcalc.
  rw_angle1 = angle1;
  angle1 -= viewangle;
  angle2 -= viewangle;

  tspan = angle1 + clipangle;
  if (tspan > 2*clipangle)
    {
      tspan -= 2*clipangle;

      // Totally off the left edge?
      if (tspan >= span)
        return;

      angle1 = clipangle;
    }

  tspan = clipangle - angle2;
  if (tspan > 2*clipangle)
    {
      tspan -= 2*clipangle;

      // Totally off the left edge?
      if (tspan >= span)
        return;
      angle2 = 0-clipangle;
    }

  // The seg is in the view range,
  // but not necessarily visible.

  angle1 = (angle1+ANG90)>>ANGLETOFINESHIFT;
  angle2 = (angle2+ANG90)>>ANGLETOFINESHIFT;

  // killough 1/31/98: Here is where "slime trails" can SOMETIMES occur:
  x1 = viewangletox[angle1];
  x2 = viewangletox[angle2];

  // Does not cross a pixel?
  if (x1 >= x2)       // killough 1/31/98 -- change == to >= for robustness
    return;

  backsector = line->backsector;

  // Single sided line?
  if (backsector)
    // killough 3/8/98, 4/4/98: hack for invisible ceilings / deep water
    backsector = R_FakeFlat(backsector, &tempsec, NULL, NULL, TRUE);

  /* cph - roll up linedef properties in flags */
  if ((linedef = curline->linedef)->r_validcount != gametic)
    R_RecalcLineFlags();

  if (linedef->r_flags & RF_IGNORE)
  {
    return;
  }
  else
    R_ClipWallSegment (x1, x2, linedef->r_flags & RF_CLOSED);
}

//
// R_CheckBBox
// Checks BSP node/subtree bounding box.
// Returns TRUE
//  if some part of the bbox might be visible.
//

static const int checkcoord[12][4] = // killough -- static const
{
  {3,0,2,1},
  {3,0,2,0},
  {3,1,2,0},
  {0},
  {2,0,2,1},
  {0,0,0,0},
  {3,1,3,0},
  {0},
  {2,0,3,1},
  {2,1,3,1},
  {2,1,3,0}
};

// killough 1/28/98: static // CPhipps - const parameter, reformatted
static dbool   R_CheckBBox(const fixed_t *bspcoord)
{
  angle_t angle1, angle2;

  {
    int        boxpos;
    const int* check;

    // Find the corners of the box
    // that define the edges from current viewpoint.
    boxpos = (viewx <= bspcoord[BOXLEFT] ? 0 : viewx < bspcoord[BOXRIGHT ] ? 1 : 2) +
      (viewy >= bspcoord[BOXTOP ] ? 0 : viewy > bspcoord[BOXBOTTOM] ? 4 : 8);

    if (boxpos == 5)
      return TRUE;

    check = checkcoord[boxpos];
    angle1 = R_PointToAngle (bspcoord[check[0]], bspcoord[check[1]]) - viewangle;
    angle2 = R_PointToAngle (bspcoord[check[2]], bspcoord[check[3]]) - viewangle;
  }

  // cph - replaced old code, which was unclear and badly commented
  // Much more efficient code now
  if ((signed)angle1 < (signed)angle2) { /* it's "behind" us */
    /* Either angle1 or angle2 is behind us, so it doesn't matter if we
     * change it to the corect sign
     */
    if ((angle1 >= ANG180) && (angle1 < ANG270))
      angle1 = INT_MAX; /* which is ANG180-1 */
    else
      angle2 = INT_MIN;
  }

  if ((signed)angle2 >= (signed)clipangle) return FALSE; // Both off left edge
  if ((signed)angle1 <= -(signed)clipangle) return FALSE; // Both off right edge
  if ((signed)angle1 >= (signed)clipangle) angle1 = clipangle; // Clip at left edge
  if ((signed)angle2 <= -(signed)clipangle) angle2 = 0-clipangle; // Clip at right edge

  // Find the first clippost
  //  that touches the source post
  //  (adjacent pixels are touching).
  angle1 = (angle1+ANG90)>>ANGLETOFINESHIFT;
  angle2 = (angle2+ANG90)>>ANGLETOFINESHIFT;
  {
    int sx1 = viewangletox[angle1];
    int sx2 = viewangletox[angle2];
    //    const cliprange_t *start;

    // Does not cross a pixel.
    if (sx1 == sx2)
      return FALSE;

    if (!memchr(solidcol+sx1, 0, sx2-sx1)) return FALSE;
    // All columns it covers are already solidly covered
  }

  return TRUE;
}

//
// R_Subsector
// Determine floor/ceiling planes.
// Add sprites of things in sector.
// Draw one or more line segments.
//
// killough 1/31/98 -- made static, polished

/* Hexen: render a polyobject's segs inside its current subsector, before
 * the subsector's own segs.  The vertices were rewritten by the polyobj
 * movement code, so R_AddLine draws them where they now stand. */
static void R_AddPolyLines(polyobj_t *poly)
{
  int polyCount;
  seg_t **polySeg;

  polyCount = poly->numsegs;
  polySeg = poly->segs;
  while (polyCount--)
  {
    R_AddLine(*polySeg++);
  }
}

/* how far 3D floors have moved frontsector's planes together */
fixed_t r_slab_floor, r_slab_ceil;

static void R_Subsector(int num)
{
  int         count;
  seg_t       *line;
  subsector_t *sub;
  sector_t    tempsec;              // killough 3/7/98: deep water hack
  int         floorlightlevel;      // killough 3/16/98: set floor lightlevel
  int         ceilinglightlevel;    // killough 4/11/98

  sub = &subsectors[num];
  frontsector = sub->sector;
  /* identity-keyed lookups (stacked-sector portals, wall glow) must use the
   * REAL sector: frontsector may be rewritten to &tempsec by R_FakeFlat or
   * the 3D-floor override below, and a pointer difference against that
   * stack copy indexes wildly out of the per-sector tables. */
  r_real_secnum = (int)(sub->sector - sectors);
  count = sub->numlines;
  line = &segs[sub->firstline];

  // killough 3/8/98, 4/4/98: Deep water / fake ceiling effect
  frontsector = R_FakeFlat(frontsector, &tempsec, &floorlightlevel,
                           &ceilinglightlevel, FALSE);   // killough 4/11/98

  /* ZDoom solid 3D floors: a Sector_Set3DFloor slab fills this sector's
   * whole footprint, so within the sector the slab's top is the effective
   * floor whenever the view is above it, and the slab's bottom is the
   * effective ceiling whenever the view is below it.  Swap the height and
   * flat used for both the wall extents (frontsector drives R_AddLine) and
   * the visplane, reusing the ordinary floor/ceiling path; the slab's other
   * face is drawn separately by the thickside pass.  Pick the topmost slab
   * below the view for the floor and the lowest slab above it for the
   * ceiling so a stack resolves to the nearest surfaces.  The walls'
   * textures still hang from the sector's own planes (r_slab_*). */
  r_slab_floor = r_slab_ceil = 0;
  if (frontsector->ffloors)
  {
    const ffloor_t *ff;
    fixed_t   bestfloor = frontsector->floorheight;
    fixed_t   bestceil  = frontsector->ceilingheight;
    const ffloor_t *floorff = NULL;
    const ffloor_t *ceilff  = NULL;

    for (ff = frontsector->ffloors; ff; ff = ff->next)
    {
      fixed_t ftop, fbot;
      /* opaque slabs (solid + render-only) get a surface; swimmable
       * (translucent) slabs are left for a later alpha-aware pass */
      if (ff->type != FFLOOR_SOLID && ff->type != FFLOOR_RENDERONLY)
        continue;
      /* a translucent slab (alpha < 224, the same cutoff the thickside pass
       * uses to keep near-opaque slabs solid) is not an opaque surface: the
       * real floor below must stay visible through it, so it is not chosen as
       * the floor/ceiling here but laid over as a translucent plane below. */
      if (ff->alpha < 224)
        continue;
      ftop = ff->model->ceilingheight;
      fbot = ff->model->floorheight;
      if (fbot >= ftop)
        continue;
      if (ftop <= viewz && ftop > bestfloor) { bestfloor = ftop; floorff = ff; }
      if (fbot >= viewz && fbot < bestceil)  { bestceil  = fbot; ceilff  = ff; }
    }

    if (floorff || ceilff)
    {
      if (frontsector != &tempsec)
      {
        tempsec = *frontsector;
        frontsector = &tempsec;
      }
      if (floorff)
      {
        /* the control sector's ceiling is the slab's top */
        r_slab_floor        = bestfloor - frontsector->floorheight;
        tempsec.floorheight = bestfloor;
        tempsec.floorpic    = floorff->model->ceilingpic;
        tempsec.floor_xoffs = floorff->model->ceiling_xoffs;
        tempsec.floor_yoffs = floorff->model->ceiling_yoffs;
      }
      if (ceilff)
      {
        r_slab_ceil           = frontsector->ceilingheight - bestceil;
        tempsec.ceilingheight = bestceil;
        tempsec.ceilingpic    = ceilff->model->floorpic;
        tempsec.ceiling_xoffs = ceilff->model->floor_xoffs;
        tempsec.ceiling_yoffs = ceilff->model->floor_yoffs;
        ceilinglightlevel     = ceilff->model->lightlevel;
      }
    }
  }

  // killough 3/7/98: Add (x,y) offsets to flats, add deep water check
  // killough 3/16/98: add floorlightlevel
  // killough 10/98: add support for skies transferred from sidedefs

  floorplane = frontsector->floor_slope ||        /* sloped: never cull */
    frontsector->floorheight < viewz || // killough 3/7/98
    (frontsector->heightsec != -1 &&
     sectors[frontsector->heightsec].ceilingpic == skyflatnum) ?
    R_FindPlane(frontsector->floorheight,
                frontsector->floorpic == skyflatnum &&  // kilough 10/98
                frontsector->sky & PL_SKYFLAT ? frontsector->sky :
                frontsector->floorpic,
                floorlightlevel,                // killough 3/16/98
                frontsector->floor_xoffs,       // killough 3/7/98
                frontsector->floor_yoffs,
                frontsector->floor_slope,
                frontsector->floorpic == skyflatnum ? frontsector->skybox : -1,
                floorportals &&
                (unsigned)r_real_secnum < (unsigned)numsectors &&
                floorportals[r_real_secnum].active
                  ? -r_real_secnum - 1 : 0
                ) : NULL;

  ceilingplane = frontsector->ceiling_slope ||    /* sloped: never cull */
    frontsector->ceilingheight > viewz ||
    frontsector->ceilingpic == skyflatnum ||
    (frontsector->heightsec != -1 &&
     sectors[frontsector->heightsec].floorpic == skyflatnum) ?
    R_FindPlane(frontsector->ceilingheight,     // killough 3/8/98
                frontsector->ceilingpic == skyflatnum &&  // kilough 10/98
                frontsector->sky & PL_SKYFLAT ? frontsector->sky :
                frontsector->ceilingpic,
                ceilinglightlevel,              // killough 4/11/98
                frontsector->ceiling_xoffs,     // killough 3/7/98
                frontsector->ceiling_yoffs,
                frontsector->ceiling_slope,
                frontsector->ceilingpic == skyflatnum ? frontsector->skybox : -1,
                ceilingportals &&
                (unsigned)r_real_secnum < (unsigned)numsectors &&
                ceilingportals[r_real_secnum].active
                  ? r_real_secnum + 1 : 0
                ) : NULL;

  /* ZDoom swimmable 3D floors (water) AND translucent solid/render-only
   * slabs (a see-through grating or glass walkway, alpha 1..223): unlike an
   * opaque slab the real floor is still drawn, and the slab's top is a
   * translucent surface laid over it.  Only the common above-surface case is
   * handled (view above the top); its span is bounded per-column in
   * R_RenderSegLoop and it is drawn after the opaque planes.  waterplane is
   * reset every subsector so a stale plane never leaks into an ordinary one. */
  waterplane = NULL;
  nmorewater = 0;
  if (frontsector->ffloors)
  {
    const ffloor_t *ff;
    /* gather every see-through surface at or below the view, then sort
     * top-down: the highest becomes waterplane (the existing nearest-surface
     * path, unchanged for a lone slab) and the rest become stacked planes. */
    const ffloor_t *cand[MAXMOREWATER + 1];
    fixed_t         candh[MAXMOREWATER + 1];
    int             ncand = 0;
    int             i, j;

    for (ff = frontsector->ffloors; ff; ff = ff->next)
    {
      fixed_t wtop;
      if (ff->type != FFLOOR_SWIMMABLE &&
          !((ff->type == FFLOOR_SOLID || ff->type == FFLOOR_RENDERONLY) &&
            ff->alpha > 0 && ff->alpha < 224))
        continue;
      wtop = ff->model->ceilingheight;        /* slab/water surface height */
      if (ff->model->floorheight >= wtop)
        continue;
      if (wtop > viewz)                        /* only above-surface case */
        continue;
      if (ncand < MAXMOREWATER + 1)
      {
        for (i = ncand; i > 0 && candh[i - 1] < wtop; i--)
        {
          candh[i] = candh[i - 1];
          cand[i]  = cand[i - 1];
        }
        candh[i] = wtop;
        cand[i]  = ff;
        ncand++;
      }
    }

    if (ncand > 0)
    {
      waterplane = R_FindWaterPlane(candh[0],
                                    cand[0]->model->ceilingpic,
                                    cand[0]->model->lightlevel,
                                    cand[0]->type == FFLOOR_SWIMMABLE);
      for (j = 1; j < ncand; j++)
        morewater[nmorewater++] = R_FindWaterPlane(candh[j],
                                    cand[j]->model->ceilingpic,
                                    cand[j]->model->lightlevel,
                                    cand[j]->type == FFLOOR_SWIMMABLE);
    }
  }

  // killough 9/18/98: Fix underwater slowdown, by passing real sector
  // instead of fake one. Improve sprite lighting by basing sprite
  // lightlevels on floor & ceiling lightlevels in the surrounding area.
  //
  // 10/98 killough:
  //
  // NOTE: TeamTNT fixed this bug incorrectly, messing up sprite lighting!!!
  // That is part of the 242 effect!!!  If you simply pass sub->sector to
  // the old code you will not get correct lighting for underwater sprites!!!
  // Either you must pass the fake sector and handle validcount here, on the
  // real sector, or you must account for the lighting in some other way,
  // like passing it as an argument.

  /* GLDEFS wall glow: tag the planes of glowing sectors (see r_dynlight) */
  if ((floorplane || ceilingplane) &&
      R_SectorWallGlow(r_real_secnum))
  {
    if (floorplane)   floorplane->wallglow = 1;
    if (ceilingplane) ceilingplane->wallglow = 1;
  }

  R_AddSprites(sub, (floorlightlevel+ceilinglightlevel)/2);

  /* Hexen: render the polyobj in the subsector first */
  if (sub->poly)
  {
    polyobj_t *po;
    for (po = sub->poly; po; po = po->subnext)
      R_AddPolyLines(po);
  }

  while (count--)
  {
    if (line->miniseg == FALSE)
      R_AddLine (line);
    line++;
    curline = NULL; /* cph 2001/11/18 - must clear curline now we're done with it, so R_ColourMap doesn't try using it for other things */
  }
}

//
// RenderBSPNode
// Renders all subsectors below a given node,
//  traversing subtree recursively.
// Just call with BSP root.
//
// killough 5/2/98: reformatted, removed tail recursion

void R_RenderBSPNode(int bspnum)
{
  while (!(bspnum & NF_SUBSECTOR))  // Found a subsector?
    {
      const node_t *bsp = &nodes[bspnum];
      int side;

      /* Decide which side the view point is on.  This is R_PointOnSide
       * inlined: it is the single hottest caller (once per node, every
       * frame) and GCC does not inline the out-of-line function here, so
       * the call overhead was pure waste.  Inlining keeps R_PointOnSide's
       * cheap paths -- axis-aligned splits (dx==0 / dy==0, the majority of
       * Doom nodes) resolve with compares and no multiply, and the
       * sign-bit test skips the multiply in the general case too -- rather
       * than the PSX-style unconditional double cross-product. */
      {
         fixed_t ndx = bsp->dx;
         fixed_t ndy = bsp->dy;

         if (!ndx)
            side = (viewx <= bsp->x) ? (ndy > 0) : (ndy < 0);
         else if (!ndy)
            side = (viewy <= bsp->y) ? (ndx < 0) : (ndx > 0);
         else
         {
            fixed_t dx = WRAP_SUB(viewx, bsp->x);
            fixed_t dy = WRAP_SUB(viewy, bsp->y);

            /* quick sign-bit decision */
            if ((ndy ^ ndx ^ dx ^ dy) < 0)
               side = (ndy ^ dx) < 0;
            else
               side = FixedMul(dy, ndx>>FRACBITS) >= FixedMul(ndy>>FRACBITS, dx);
         }
      }

      // Recursively divide front space.
      R_RenderBSPNode(bsp->children[side]);

      // Possibly divide back space.

      if (!R_CheckBBox(bsp->bbox[side^1]))
        return;

      bspnum = bsp->children[side^1];
    }
  R_Subsector(bspnum == -1 ? 0 : bspnum & ~NF_SUBSECTOR);
}
