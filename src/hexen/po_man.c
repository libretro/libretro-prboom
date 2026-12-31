/* Emacs style mode select   -*- C -*-
 *-----------------------------------------------------------------------------
 *
 * Hexen polyobjects, after Raven Software's Hexen source and the dsda-doom
 * port of it.  This file carries the load-time spawning (anchor / start
 * spot translation), the parallel collision blockmap, and the movement
 * primitives (PO_MovePolyobj / PO_RotatePolyobj) that rewrite the seg
 * vertices.  The mover thinkers and the Polyobj_* line specials sit on top
 * of these primitives.
 *
 *-----------------------------------------------------------------------------*/

#include <string.h>

#include "doomdef.h"
#include "doomstat.h"
#include "p_mobj.h"
#include "r_defs.h"
#include "r_main.h"
#include "lprintf.h"
#include "w_wad.h"
#include "p_setup.h"
#include "m_bbox.h"
#include "m_swap.h"
#include "p_tick.h"
#include "udmf.h"
#include "map_format.h"
#include "p_inter.h"
#include "p_map.h"
#include "p_maputl.h"
#include "z_zone.h"
#include "i_system.h"
#include "doomdata.h"
#include "sn_sonix.h"
#include "p_acs.h"
#include "po_man.h"

#define PO_MAXPOLYSEGS 64

#ifndef ANGLE_MAX
#define ANGLE_MAX 0xffffffff
#endif

polyobj_t *polyobjs;     /* list of all poly-objects on the level */
int po_NumPolyobjs;
polyblock_t **PolyBlockMap;

static int PolySegCount;
static fixed_t PolyStartX;
static fixed_t PolyStartY;

/* Vertex -> seg-index hash, built once per level so IterFindPolySegs can
 * follow a polyobject's perimeter in O(1) per vertex instead of scanning all
 * segs.  Without it, spawning every polyobject is O(polyseg * numsegs), which
 * on a map with many polyobjects and a large seg count (e.g. MyHouse.pk3, 169
 * polyobjects) turns level load into a minutes-long stall.  Chains are kept in
 * ascending seg-index order so the seg chosen at each vertex is exactly the
 * one the old linear scan picked -- the lowest index with a linedef whose v1
 * matches -- and the resulting seg lists are therefore identical. */
static int *po_vtx_head;   /* po_vtx_nbuck entries; head seg index or -1 */
static int *po_vtx_next;   /* numsegs entries; next-in-chain or -1 */
static int  po_vtx_nbuck;

/* The segs of lines that say which polyobject they are of, in order.  Every
 * polyobject looks for its own; the spawning only ever clears a special. */
static int *po_special_segs;
static int  po_num_special;

/* All three are kept with a map that is kept (PO_KeepMap), and with them
 * the segs the polyobjects turned out to have, as the map has them: they are
 * all that a game can change. */
static int    po_kept;
static struct { int seg; seg_t was; } *po_segs;
static int    po_num_segs;

static unsigned po_vtx_hash(fixed_t x, fixed_t y)
{
  unsigned h = (unsigned)x * 73856093u ^ (unsigned)y * 19349663u;
  return h % (unsigned)po_vtx_nbuck;
}

static void PO_BuildSegVertexHash(void)
{
  int i;

  po_special_segs = malloc((numsegs > 0 ? numsegs : 1) * sizeof(int));
  po_num_special  = 0;
  for (i = 0; i < numsegs; i++)
    if (segs[i].linedef && (segs[i].linedef->special == PO_LINE_START ||
                            segs[i].linedef->special == PO_LINE_EXPLICIT))
      po_special_segs[po_num_special++] = i;

  po_vtx_nbuck = numsegs > 0 ? numsegs : 1;
  po_vtx_head  = malloc(po_vtx_nbuck * sizeof(int));
  po_vtx_next  = malloc((numsegs > 0 ? numsegs : 1) * sizeof(int));
  for (i = 0; i < po_vtx_nbuck; i++)
    po_vtx_head[i] = -1;
  /* iterate descending so the lowest index ends up at the head of its chain
   * and is found first, reproducing the old forward scan's choice */
  for (i = numsegs - 1; i >= 0; i--)
  {
    unsigned b;
    if (!segs[i].linedef)
    {
      po_vtx_next[i] = -1;
      continue;
    }
    b = po_vtx_hash(segs[i].v1->x, segs[i].v1->y);
    po_vtx_next[i] = po_vtx_head[b];
    po_vtx_head[b] = i;
  }
}

void PO_DropMap(void)
{
  po_kept = 0;
  free(po_segs); po_segs = NULL;
  po_num_segs = 0;
  free(po_special_segs); po_special_segs = NULL;
  free(po_vtx_head); po_vtx_head = NULL;
  free(po_vtx_next); po_vtx_next = NULL;
  po_vtx_nbuck = 0;
}

void PO_KeepMap(void)
{
  PO_DropMap();
  po_kept = 1;
}

dbool PO_MapKept(void)
{
  return po_segs != NULL;
}

void PO_RestoreSegs(void)
{
  int i;

  for (i = 0; i < po_num_segs; i++)
    segs[po_segs[i].seg] = po_segs[i].was;
}

/* Finding the segs and placing them leaves the segs themselves alone. */
static void PO_NoteSegs(void)
{
  int i, k;

  if (po_segs)
    return;
  for (i = k = 0; i < po_NumPolyobjs; i++)
    k += polyobjs[i].numsegs;
  if (!(po_segs = malloc((k + 1) * sizeof(*po_segs))))
    return;
  for (i = po_num_segs = 0; i < po_NumPolyobjs; i++)
    for (k = 0; k < polyobjs[i].numsegs; k++, po_num_segs++)
    {
      po_segs[po_num_segs].seg = (int)(polyobjs[i].segs[k] - segs);
      po_segs[po_num_segs].was = *polyobjs[i].segs[k];
    }
}

static polyobj_t *GetPolyobj(int polyNum)
{
  int i;

  for (i = 0; i < po_NumPolyobjs; i++)
  {
    /* one the map has not all of is none */
    if (polyobjs[i].tag == polyNum && polyobjs[i].originalPts)
    {
      return &polyobjs[i];
    }
  }
  return NULL;
}

void PO_SetMover(int num, void *mover)
{
  polyobj_t *po = GetPolyobj(num);

  if (po)
    po->specialdata = mover;
}

/* Re-attach a polyobject to the subsector containing its centre after a
 * move or rotation, so the renderer draws it in the right place. */
void ResetPolySubSector(polyobj_t *po)
{
  int i;
  vertex_t avg;
  seg_t **polySeg;
  subsector_t *new_sub;

  avg.x = 0;
  avg.y = 0;
  polySeg = po->segs;

  for (i = 0; i < po->numsegs; i++, polySeg++)
  {
    avg.x += (*polySeg)->v1->x >> FRACBITS;
    avg.y += (*polySeg)->v1->y >> FRACBITS;
  }

  avg.x /= po->numsegs;
  avg.y /= po->numsegs;

  new_sub = R_PointInSubsector(avg.x * FRACUNIT, avg.y * FRACUNIT);

  if (new_sub->poly)
  {
    return; /* colliding poly objects? */
  }

  po->subsector->poly = NULL;
  po->subsector = new_sub;
  po->subsector->poly = po;
}

/* Push a thing standing against a moving polyobject seg.  The force scales
 * with the mover's speed once the mover thinkers exist; for now a static
 * unit push, matching the no-mover case of the original. */
static void ThrustMobj(mobj_t *mobj, seg_t *seg, polyobj_t *po)
{
  int thrustAngle;
  int thrustX;
  int thrustY;
  polyevent_t *pe;
  int force;

  if (!(mobj->flags & MF_SHOOTABLE) && !mobj->player)
  {
    return;
  }
  thrustAngle = (seg->angle - ANG90) >> ANGLETOFINESHIFT;

  /* The push scales with the mover's speed: rotations carry their speed as
   * an angle delta, slides as a fixed-point distance. */
  pe = po->specialdata;
  if (pe)
  {
    if (pe->thinker.function.arg1 == (void (*)(void *))T_RotatePoly)
    {
      force = pe->speed >> 8;
    }
    else
    {
      force = pe->speed >> 3;
    }
    if (force < FRACUNIT)
    {
      force = FRACUNIT;
    }
    else if (force > 4 * FRACUNIT)
    {
      force = 4 * FRACUNIT;
    }
  }
  else
  {
    force = FRACUNIT;
  }

  thrustX = FixedMul(force, finecosine[thrustAngle]);
  thrustY = FixedMul(force, finesine[thrustAngle]);
  mobj->momx += thrustX;
  mobj->momy += thrustY;
  if (po->crush)
  {
    if (po->hurt || !P_CheckPosition(mobj, mobj->x + thrustX, mobj->y + thrustY))
    {
      P_DamageMobj(mobj, NULL, NULL, 3);
    }
  }
}

static void UpdateSegBBox(seg_t *seg, polyobj_t *po)
{
  line_t *line;

  (void)po;
  line = seg->linedef;

  if (seg->v1->x < seg->v2->x)
  {
    line->bbox[BOXLEFT] = seg->v1->x;
    line->bbox[BOXRIGHT] = seg->v2->x;
  }
  else
  {
    line->bbox[BOXLEFT] = seg->v2->x;
    line->bbox[BOXRIGHT] = seg->v1->x;
  }
  if (seg->v1->y < seg->v2->y)
  {
    line->bbox[BOXBOTTOM] = seg->v1->y;
    line->bbox[BOXTOP] = seg->v2->y;
  }
  else
  {
    line->bbox[BOXBOTTOM] = seg->v2->y;
    line->bbox[BOXTOP] = seg->v1->y;
  }

  /* Update the line's slopetype. */
  line->dx = WRAP_SUB(line->v2->x, line->v1->x);
  line->dy = WRAP_SUB(line->v2->y, line->v1->y);
  if (!line->dx)
  {
    line->slopetype = ST_VERTICAL;
  }
  else if (!line->dy)
  {
    line->slopetype = ST_HORIZONTAL;
  }
  else
  {
    if (FixedDiv(line->dy, line->dx) > 0)
    {
      line->slopetype = ST_POSITIVE;
    }
    else
    {
      line->slopetype = ST_NEGATIVE;
    }
  }
}

void UnLinkPolyobj(polyobj_t *po)
{
  polyblock_t *link;
  int i, j;
  int index;

  /* remove the polyobj from each blockmap section */
  for (j = po->bbox[BOXBOTTOM]; j <= po->bbox[BOXTOP]; j++)
  {
    index = j * bmapwidth;
    for (i = po->bbox[BOXLEFT]; i <= po->bbox[BOXRIGHT]; i++)
    {
      if (i >= 0 && i < bmapwidth && j >= 0 && j < bmapheight)
      {
        link = PolyBlockMap[index + i];
        while (link != NULL && link->polyobj != po)
        {
          link = link->next;
        }
        if (link == NULL)
        { /* polyobj not located in the link cell */
          continue;
        }
        link->polyobj = NULL;
      }
    }
  }
}

void LinkPolyobj(polyobj_t *po)
{
  int leftX, rightX;
  int topY, bottomY;
  seg_t **tempSeg;
  polyblock_t **link;
  polyblock_t *tempLink;
  int i, j;

  /* calculate the polyobj bbox */
  tempSeg = po->segs;
  rightX = leftX = (*tempSeg)->v1->x;
  topY = bottomY = (*tempSeg)->v1->y;

  for (i = 0; i < po->numsegs; i++, tempSeg++)
  {
    if ((*tempSeg)->v1->x > rightX)
    {
      rightX = (*tempSeg)->v1->x;
    }
    if ((*tempSeg)->v1->x < leftX)
    {
      leftX = (*tempSeg)->v1->x;
    }
    if ((*tempSeg)->v1->y > topY)
    {
      topY = (*tempSeg)->v1->y;
    }
    if ((*tempSeg)->v1->y < bottomY)
    {
      bottomY = (*tempSeg)->v1->y;
    }
  }
  po->bbox[BOXRIGHT] = P_BlockX(rightX, 0);
  po->bbox[BOXLEFT] = P_BlockX(leftX, 0);
  po->bbox[BOXTOP] = P_BlockY(topY, 0);
  po->bbox[BOXBOTTOM] = P_BlockY(bottomY, 0);
  /* add the polyobj to each blockmap section */
  for (j = po->bbox[BOXBOTTOM] * bmapwidth;
       j <= po->bbox[BOXTOP] * bmapwidth; j += bmapwidth)
  {
    for (i = po->bbox[BOXLEFT]; i <= po->bbox[BOXRIGHT]; i++)
    {
      if (i >= 0 && i < bmapwidth && j >= 0
          && j < bmapheight * bmapwidth)
      {
        link = &PolyBlockMap[j + i];
        if (!(*link))
        { /* create a new link at the current block cell */
          *link = Z_Malloc(sizeof(polyblock_t), PU_LEVEL, 0);
          (*link)->next = NULL;
          (*link)->prev = NULL;
          (*link)->polyobj = po;
          continue;
        }
        else
        {
          tempLink = *link;
          while (tempLink->next != NULL && tempLink->polyobj != NULL)
          {
            tempLink = tempLink->next;
          }
        }
        if (tempLink->polyobj == NULL)
        {
          tempLink->polyobj = po;
          continue;
        }
        else
        {
          tempLink->next = Z_Malloc(sizeof(polyblock_t), PU_LEVEL, 0);
          tempLink->next->next = NULL;
          tempLink->next->prev = tempLink;
          tempLink->next->polyobj = po;
        }
      }
      /* else, don't link the polyobj, since it's off the map */
    }
  }
}

static dbool CheckMobjBlocking(seg_t *seg, polyobj_t *po)
{
  mobj_t *mobj;
  int i, j;
  int left, right, top, bottom;
  fixed_t tmbbox[4];
  line_t *ld;
  dbool blocked;

  ld = seg->linedef;

  top = P_BlockY(ld->bbox[BOXTOP], MAXRADIUS);
  bottom = P_BlockY(ld->bbox[BOXBOTTOM], -MAXRADIUS);
  left = P_BlockX(ld->bbox[BOXLEFT], -MAXRADIUS);
  right = P_BlockX(ld->bbox[BOXRIGHT], MAXRADIUS);

  blocked = false;

  bottom = bottom < 0 ? 0 : bottom;
  bottom = bottom >= bmapheight ? bmapheight - 1 : bottom;
  top = top < 0 ? 0 : top;
  top = top >= bmapheight ? bmapheight - 1 : top;
  left = left < 0 ? 0 : left;
  left = left >= bmapwidth ? bmapwidth - 1 : left;
  right = right < 0 ? 0 : right;
  right = right >= bmapwidth ? bmapwidth - 1 : right;

  for (j = bottom * bmapwidth; j <= top * bmapwidth; j += bmapwidth)
  {
    for (i = left; i <= right; i++)
    {
      for (mobj = blocklinks[j + i]; mobj; mobj = mobj->bnext)
      {
        if (mobj->flags & MF_SOLID || mobj->player)
        {
          tmbbox[BOXTOP] = mobj->y + mobj->radius;
          tmbbox[BOXBOTTOM] = mobj->y - mobj->radius;
          tmbbox[BOXLEFT] = mobj->x - mobj->radius;
          tmbbox[BOXRIGHT] = mobj->x + mobj->radius;

          if (tmbbox[BOXRIGHT] <= ld->bbox[BOXLEFT]
              || tmbbox[BOXLEFT] >= ld->bbox[BOXRIGHT]
              || tmbbox[BOXTOP] <= ld->bbox[BOXBOTTOM]
              || tmbbox[BOXBOTTOM] >= ld->bbox[BOXTOP])
          {
            continue;
          }
          if (P_BoxOnLineSide(tmbbox, ld) != -1)
          {
            continue;
          }
          ThrustMobj(mobj, seg, po);
          blocked = true;
        }
      }
    }
  }
  return blocked;
}

dbool PO_MovePolyobj(int num, int x, int y)
{
  int count;
  seg_t **segList;
  seg_t **veryTempSeg;
  polyobj_t *po;
  vertex_t *prevPts;
  dbool blocked;

  if (!(po = GetPolyobj(num)))
  {
    I_Error("PO_MovePolyobj:  Invalid polyobj number: %d\n", num);
    return false;
  }

  UnLinkPolyobj(po);

  segList = po->segs;
  prevPts = po->prevPts;
  blocked = false;

  validcount++;
  for (count = po->numsegs; count; count--, segList++, prevPts++)
  {
    if ((*segList)->linedef->validcount != validcount)
    {
      (*segList)->linedef->bbox[BOXTOP] += y;
      (*segList)->linedef->bbox[BOXBOTTOM] += y;
      (*segList)->linedef->bbox[BOXLEFT] += x;
      (*segList)->linedef->bbox[BOXRIGHT] += x;
      (*segList)->linedef->validcount = validcount;
    }
    for (veryTempSeg = po->segs; veryTempSeg != segList; veryTempSeg++)
    {
      if ((*veryTempSeg)->v1 == (*segList)->v1)
      {
        break;
      }
    }
    if (veryTempSeg == segList)
    {
      (*segList)->v1->x += x;
      (*segList)->v1->y += y;
    }
    (*prevPts).x += x; /* previous points are unique for each seg */
    (*prevPts).y += y;
  }
  segList = po->segs;
  for (count = po->numsegs; count; count--, segList++)
  {
    if (CheckMobjBlocking(*segList, po))
    {
      blocked = true;
    }
  }
  if (blocked)
  {
    count = po->numsegs;
    segList = po->segs;
    prevPts = po->prevPts;
    validcount++;
    while (count--)
    {
      if ((*segList)->linedef->validcount != validcount)
      {
        (*segList)->linedef->bbox[BOXTOP] -= y;
        (*segList)->linedef->bbox[BOXBOTTOM] -= y;
        (*segList)->linedef->bbox[BOXLEFT] -= x;
        (*segList)->linedef->bbox[BOXRIGHT] -= x;
        (*segList)->linedef->validcount = validcount;
      }
      for (veryTempSeg = po->segs; veryTempSeg != segList; veryTempSeg++)
      {
        if ((*veryTempSeg)->v1 == (*segList)->v1)
        {
          break;
        }
      }
      if (veryTempSeg == segList)
      {
        (*segList)->v1->x -= x;
        (*segList)->v1->y -= y;
      }
      (*prevPts).x -= x;
      (*prevPts).y -= y;
      segList++;
      prevPts++;
    }
    LinkPolyobj(po);
    return false;
  }
  po->startSpot.x += x;
  po->startSpot.y += y;
  LinkPolyobj(po);
  ResetPolySubSector(po);
  return true;
}

static void RotatePt(int an, fixed_t *x, fixed_t *y, fixed_t startSpotX,
                     fixed_t startSpotY)
{
  fixed_t trx, try_;
  fixed_t gxt, gyt;

  trx = *x;
  try_ = *y;

  gxt = FixedMul(trx, finecosine[an]);
  gyt = FixedMul(try_, finesine[an]);
  *x = (gxt - gyt) + startSpotX;

  gxt = FixedMul(trx, finesine[an]);
  gyt = FixedMul(try_, finecosine[an]);
  *y = (gyt + gxt) + startSpotY;
}

dbool PO_RotatePolyobj(int num, angle_t angle)
{
  int count;
  seg_t **segList;
  vertex_t *originalPts;
  vertex_t *prevPts;
  int an;
  polyobj_t *po;
  dbool blocked;

  if (!(po = GetPolyobj(num)))
  {
    I_Error("PO_RotatePolyobj:  Invalid polyobj number: %d\n", num);
    return false;
  }
  an = (po->angle + angle) >> ANGLETOFINESHIFT;

  UnLinkPolyobj(po);

  segList = po->segs;
  originalPts = po->originalPts;
  prevPts = po->prevPts;

  for (count = po->numsegs; count; count--, segList++, originalPts++,
       prevPts++)
  {
    prevPts->x = (*segList)->v1->x;
    prevPts->y = (*segList)->v1->y;
    (*segList)->v1->x = originalPts->x;
    (*segList)->v1->y = originalPts->y;
    RotatePt(an, &(*segList)->v1->x, &(*segList)->v1->y, po->startSpot.x,
             po->startSpot.y);
  }
  segList = po->segs;
  blocked = false;
  validcount++;
  for (count = po->numsegs; count; count--, segList++)
  {
    if (CheckMobjBlocking(*segList, po))
    {
      blocked = true;
    }
    if ((*segList)->linedef->validcount != validcount)
    {
      UpdateSegBBox(*segList, po);
      (*segList)->linedef->validcount = validcount;
    }
    (*segList)->angle += angle;
  }
  if (blocked)
  {
    segList = po->segs;
    prevPts = po->prevPts;
    for (count = po->numsegs; count; count--, segList++, prevPts++)
    {
      (*segList)->v1->x = prevPts->x;
      (*segList)->v1->y = prevPts->y;
    }
    segList = po->segs;
    validcount++;
    for (count = po->numsegs; count; count--, segList++, prevPts++)
    {
      if ((*segList)->linedef->validcount != validcount)
      {
        UpdateSegBBox(*segList, po);
        (*segList)->linedef->validcount = validcount;
      }
      (*segList)->angle -= angle;
    }
    LinkPolyobj(po);
    return false;
  }
  po->angle += angle;
  LinkPolyobj(po);
  ResetPolySubSector(po);
  return true;
}

void PO_ResetBlockMap(dbool allocate)
{
  if (allocate)
    PolyBlockMap = Z_Malloc(bmapwidth * bmapheight * sizeof(polyblock_t *),
                            PU_LEVEL, 0);
  memset(PolyBlockMap, 0, bmapwidth * bmapheight * sizeof(polyblock_t *));
}

static void InitBlockMap(void)
{
  int i;

  PO_ResetBlockMap(false);

  for (i = 0; i < po_NumPolyobjs; i++)
  {
    if (polyobjs[i].numsegs)
      LinkPolyobj(&polyobjs[i]);
  }
}

/* The segs from x, y on, round to where the polyobject starts: how many there
 * are with that one, 0 when they do not come back to it. */
static int IterFindPolySegs(int x, int y, seg_t **segList)
{
  int k, count = 1;

  while (x != PolyStartX || y != PolyStartY)
  {
    /* segs in this chain all have a linedef (the build skipped those without);
     * pick the first whose v1 matches, which is the lowest index, exactly as
     * the old full scan did. */
    for (k = po_vtx_head[po_vtx_hash(x, y)]; k != -1; k = po_vtx_next[k])
      if (segs[k].v1->x == x && segs[k].v1->y == y)
        break;
    if (k == -1 || count > numsegs)
    {
      I_Error("IterFindPolySegs:  Non-closed Polyobj located.\n");
      return 0;
    }
    if (segList)
      *segList++ = &segs[k];
    count++;
    x = segs[k].v2->x;
    y = segs[k].v2->y;
  }
  return count;
}

static void SpawnPolyobj(int index, int tag, dbool crush, dbool hurt)
{
  int i;
  int j;
  int n;
  int psIndex;
  int psIndexOld;
  int *cand = NULL;   /* this tag's explicit-polyobj segs, collected once */
  int ncand = 0;
  int t;
  seg_t *polySegList[PO_MAXPOLYSEGS];

  for (n = 0; n < po_num_special; n++)
  {
    i = po_special_segs[n];
    if (segs[i].linedef->special == PO_LINE_START &&
        segs[i].linedef->args[0] == tag)
    {
      if (polyobjs[index].segs)
      {
        I_Error("SpawnPolyobj:  Polyobj %d already spawned.\n", tag);
      }
      segs[i].linedef->special = 0;
      segs[i].linedef->args[0] = 0;
      PolyStartX = segs[i].v1->x;
      PolyStartY = segs[i].v1->y;
      PolySegCount = IterFindPolySegs(segs[i].v2->x, segs[i].v2->y, NULL);
      if (!PolySegCount)
        return;

      polyobjs[index].numsegs = PolySegCount;
      polyobjs[index].segs = Z_Malloc(PolySegCount * sizeof(seg_t *),
                                      PU_LEVEL, 0);
      *(polyobjs[index].segs) = &segs[i]; /* insert the first seg */
      IterFindPolySegs(segs[i].v2->x, segs[i].v2->y,
                       polyobjs[index].segs + 1);
      polyobjs[index].crush = crush;
      polyobjs[index].hurt = hurt;
      polyobjs[index].tag = tag;
      polyobjs[index].seqType = segs[i].linedef->args[2];
      if (polyobjs[index].seqType < 0
          || polyobjs[index].seqType >= SEQTYPE_NUMSEQ)
      {
        polyobjs[index].seqType = 0;
      }
      break;
    }
  }
  if (!polyobjs[index].segs)
  { /* didn't find a polyobj through PO_LINE_START */
    /* Collect this tag's explicit-polyobj segs in one pass, then resolve the
     * order list over that small set.  The original re-scanned every seg for
     * each of the up-to-PO_MAXPOLYSEGS orders (three times per order), i.e.
     * O(numsegs * PO_MAXPOLYSEGS) per polyobject -- minutes of level load on
     * a map with many polyobjects and a large seg count.  The candidate list
     * is in ascending seg index, and the per-order tests are unchanged, so
     * the seg list built here is identical. */
    cand = malloc((po_num_special + 1) * sizeof(int));
    for (n = 0; n < po_num_special; n++)
    {
      i = po_special_segs[n];
      if (segs[i].linedef->special == PO_LINE_EXPLICIT &&
          segs[i].linedef->args[0] == tag)
        cand[ncand++] = i;
    }

    psIndex = 0;
    polyobjs[index].numsegs = 0;
    for (j = 1; j < PO_MAXPOLYSEGS; j++)
    {
      psIndexOld = psIndex;
      for (t = 0; t < ncand; t++)
      {
        i = cand[t];
        if (segs[i].linedef &&
            segs[i].linedef->special == PO_LINE_EXPLICIT &&
            segs[i].linedef->args[0] == tag)
        {
          if (!segs[i].linedef->args[1])
          {
            I_Error("SpawnPolyobj:  Explicit line missing order number (probably %d) in poly %d.\n",
                    j + 1, tag);
          }
          if (segs[i].linedef->args[1] == j && psIndex < PO_MAXPOLYSEGS)
          {
            polySegList[psIndex] = &segs[i];
            polyobjs[index].numsegs++;
            psIndex++;
            if (psIndex == PO_MAXPOLYSEGS)
            {
              I_Error("SpawnPolyobj:  as many as PO_MAXPOLYSEGS in poly %d\n", tag);
            }
          }
        }
      }
      /* Clear out any specials for these segs...we cannot clear them out
       * in the above loop, since we aren't guaranteed one seg per
       * linedef. */
      for (t = 0; t < ncand; t++)
      {
        i = cand[t];
        if (segs[i].linedef &&
            segs[i].linedef->special == PO_LINE_EXPLICIT &&
            segs[i].linedef->args[0] == tag
            && segs[i].linedef->args[1] == j)
        {
          segs[i].linedef->special = 0;
          segs[i].linedef->args[0] = 0;
        }
      }
      if (psIndex == psIndexOld)
      { /* Check if an explicit line order has been skipped.
         * A line has been skipped if there are any more explicit
         * lines with the current tag value. */
        for (t = 0; t < ncand; t++)
        {
          i = cand[t];
          if (segs[i].linedef &&
              segs[i].linedef->special == PO_LINE_EXPLICIT &&
              segs[i].linedef->args[0] == tag)
          {
            I_Error("SpawnPolyobj:  Missing explicit line %d for poly %d\n",
                    j, tag);
          }
        }
      }
    }
    free(cand);
    cand = NULL;
    if (polyobjs[index].numsegs)
    {
      PolySegCount = polyobjs[index].numsegs; /* PolySegCount used globally */
      polyobjs[index].crush = crush;
      polyobjs[index].hurt = hurt;
      polyobjs[index].tag = tag;
      polyobjs[index].segs = Z_Malloc(polyobjs[index].numsegs * sizeof(seg_t *),
                                      PU_LEVEL, 0);
      for (i = 0; i < polyobjs[index].numsegs; i++)
      {
        polyobjs[index].segs[i] = polySegList[i];
      }
      polyobjs[index].seqType = (*polyobjs[index].segs)->linedef->args[3];
    }

    if (!polyobjs[index].segs)
    {
      I_Error("SpawnPolyobj: Missing start / explicit line for poly %d\n", tag);
      return;
    }

    /* Next, change the polyobjs first line to point to a mirror
     * if it exists. */
    (*polyobjs[index].segs)->linedef->args[1] =
        (*polyobjs[index].segs)->linedef->args[2];
  }
}

static void TranslateToStartSpot(int tag, int originX, int originY)
{
  seg_t **tempSeg;
  seg_t **veryTempSeg;
  vertex_t *tempPt;
  subsector_t *sub;
  polyobj_t *po;
  int deltaX;
  int deltaY;
  vertex_t avg; /* used to find a polyobj's center, and hence subsector */
  int i;

  po = NULL;
  for (i = 0; i < po_NumPolyobjs; i++)
  {
    if (polyobjs[i].tag == tag)
    {
      po = &polyobjs[i];
      break;
    }
  }
  if (!po)
  { /* didn't match the tag with a polyobj tag */
    I_Error("TranslateToStartSpot:  Unable to match polyobj tag: %d\n", tag);
    return;
  }
  if (po->segs == NULL)
  {
    I_Error("TranslateToStartSpot:  Anchor point located without a StartSpot point: %d\n",
            tag);
    return;
  }
  if (po->originalPts)
    return;                     /* a second anchor */
  po->originalPts = Z_Malloc(po->numsegs * sizeof(vertex_t), PU_LEVEL, 0);
  po->prevPts = Z_Malloc(po->numsegs * sizeof(vertex_t), PU_LEVEL, 0);
  memset(po->prevPts, 0, po->numsegs * sizeof(vertex_t));   /* until it moves */
  deltaX = originX - po->startSpot.x;
  deltaY = originY - po->startSpot.y;

  tempSeg = po->segs;
  tempPt = po->originalPts;
  avg.x = 0;
  avg.y = 0;

  validcount++;
  for (i = 0; i < po->numsegs; i++, tempSeg++, tempPt++)
  {
    if ((*tempSeg)->linedef->validcount != validcount)
    {
      (*tempSeg)->linedef->bbox[BOXTOP] -= deltaY;
      (*tempSeg)->linedef->bbox[BOXBOTTOM] -= deltaY;
      (*tempSeg)->linedef->bbox[BOXLEFT] -= deltaX;
      (*tempSeg)->linedef->bbox[BOXRIGHT] -= deltaX;
      (*tempSeg)->linedef->validcount = validcount;
    }
    for (veryTempSeg = po->segs; veryTempSeg != tempSeg; veryTempSeg++)
    {
      if ((*veryTempSeg)->v1 == (*tempSeg)->v1)
      {
        break;
      }
    }
    if (veryTempSeg == tempSeg)
    { /* the point hasn't been translated, yet */
      (*tempSeg)->v1->x -= deltaX;
      (*tempSeg)->v1->y -= deltaY;
    }

    avg.x += (*tempSeg)->v1->x >> FRACBITS;
    avg.y += (*tempSeg)->v1->y >> FRACBITS;
    /* the original Pts are based off the startSpot Pt, and are
     * unique to each seg, not each linedef */
    tempPt->x = WRAP_SUB((*tempSeg)->v1->x, po->startSpot.x);
    tempPt->y = WRAP_SUB((*tempSeg)->v1->y, po->startSpot.y);
  }
  avg.x /= po->numsegs;
  avg.y /= po->numsegs;
  sub = R_PointInSubsector(avg.x * FRACUNIT, avg.y * FRACUNIT);
  /* several polyobjs may resolve to the same render subsector (stacked
   * ZDoom geometry); chain them rather than vanilla Hexen's fatal */
  po->subsector = sub;
  po->subnext = sub->poly;
  sub->poly = po;
}

/* Editor-number classification.  The Hexen game uses 3000-3002; the zdoom
 * map format uses 9300-9303 (in Doom-game maps the 3000s are monsters). */
static dbool PO_IsAnchorType(int type)
{
  if (hexen && type == PO_ANCHOR_TYPE)
    return true;
  if (map_format.zdoom && type == ZPO_ANCHOR_TYPE)
    return true;
  return false;
}

static dbool PO_IsSpawnType(int type, dbool *crush, dbool *hurt)
{
  if (hexen && type >= PO_SPAWN_TYPE && type <= PO_SPAWNCRUSH_TYPE)
  {
    *crush = (type == PO_SPAWNCRUSH_TYPE);
    *hurt  = false;
    return true;
  }
  if (map_format.zdoom && type >= ZPO_SPAWN_TYPE && type <= ZPO_SPAWNHURT_TYPE)
  {
    *crush = (type == ZPO_SPAWNCRUSH_TYPE);
    *hurt  = (type == ZPO_SPAWNHURT_TYPE);
    return true;
  }
  return false;
}

/* Called from P_SpawnMapThing: polyobject anchor and start-spot things are
 * bookkeeping, not world mobjs.  Counts the polyobjects while at it. */
dbool PO_Detect(int doomednum)
{
  dbool crush, hurt;

  if (!map_format.polyobjs)
    return false;

  if (PO_IsAnchorType(doomednum))
    return true;

  if (PO_IsSpawnType(doomednum, &crush, &hurt))
  {
    po_NumPolyobjs++;
    return true;
  }

  return false;
}

/* Re-reads the raw THINGS lump for the polyobject anchor / start spots
 * (the narrow mapthing_t the regular loader uses cannot carry them all,
 * and the spawn pass needs two ordered sweeps anyway). */
static void PO_LoadThings(int lump)
{
  const byte *data;
  int i;
  int numthings;
  int polyIndex;
  const hexen_mapthing_t *mt;
  short x, y, angle, type;

  data = W_CacheLumpNum(lump);
  numthings = W_LumpLength(lump) / sizeof(hexen_mapthing_t);
  mt = (const hexen_mapthing_t *) data;
  polyIndex = 0; /* index polyobj number */
  /* Find the startSpot points, and spawn each polyobj */
  for (i = 0; i < numthings; i++, mt++)
  {
    dbool crush, hurt;

    x = SHORT(mt->x);
    y = SHORT(mt->y);
    angle = SHORT(mt->angle);
    type = SHORT(mt->type);

    if (PO_IsSpawnType(type, &crush, &hurt))
    { /* Polyobj StartSpot Pt. */
      polyobjs[polyIndex].startSpot.x = x * FRACUNIT;
      polyobjs[polyIndex].startSpot.y = y * FRACUNIT;
      SpawnPolyobj(polyIndex, angle, crush, hurt);
      polyIndex++;
    }
  }
  mt = (const hexen_mapthing_t *) data;
  for (i = 0; i < numthings; i++, mt++)
  {
    x = SHORT(mt->x);
    y = SHORT(mt->y);
    angle = SHORT(mt->angle);
    type = SHORT(mt->type);
    if (PO_IsAnchorType(type))
    { /* Polyobj Anchor Pt. */
      TranslateToStartSpot(angle, x * FRACUNIT, y * FRACUNIT);
    }
  }
  W_UnlockLumpNum(lump);
}

/* UDMF maps carry no binary THINGS lump: walk the parsed udmf.things
 * instead, same two ordered sweeps (spawn at start spots, then translate
 * anchors).  Coordinates arrive as text at full fixed-point precision. */
static void PO_LoadThingsUDMF(void)
{
  int i;
  int polyIndex = 0;

  for (i = 0; i < (int)udmf.num_things; i++)
  {
    const udmf_thing_t *t = &udmf.things[i];
    dbool crush, hurt;

    if (PO_IsSpawnType(t->type, &crush, &hurt))
    {
      polyobjs[polyIndex].startSpot.x = t->x;
      polyobjs[polyIndex].startSpot.y = t->y;
      SpawnPolyobj(polyIndex, t->angle, crush, hurt);
      polyIndex++;
    }
  }
  for (i = 0; i < (int)udmf.num_things; i++)
  {
    const udmf_thing_t *t = &udmf.things[i];

    if (PO_IsAnchorType(t->type))
      TranslateToStartSpot(t->angle, t->x, t->y);
  }
}

void PO_Init(int lump)
{
  int i;

  if (!po_NumPolyobjs)
  {
    if (po_kept)
      PO_NoteSegs();
    return;
  }

  polyobjs = Z_Malloc(po_NumPolyobjs * sizeof(polyobj_t), PU_LEVEL, 0);
  memset(polyobjs, 0, po_NumPolyobjs * sizeof(polyobj_t));

  if (!po_vtx_head)
    PO_BuildSegVertexHash();
  if (lump < 0)
    PO_LoadThingsUDMF();
  else
    PO_LoadThings(lump);
  if (po_kept)
    PO_NoteSegs();
  else
    PO_DropMap();

  /* check for a startspot without an anchor point */
  for (i = 0; i < po_NumPolyobjs; i++)
  {
    if (!polyobjs[i].originalPts)
    {
      I_Error("PO_Init:  StartSpot located without an Anchor point: %d\n",
              polyobjs[i].tag);
      polyobjs[i].segs    = NULL;
      polyobjs[i].numsegs = 0;
    }
  }
  InitBlockMap();
  lprintf(LO_INFO, "PO_Init: %d polyobjects\n", po_NumPolyobjs);
}

dbool PO_Busy(int polyobj)
{
  polyobj_t *poly;

  poly = GetPolyobj(polyobj);
  if (!poly || !poly->specialdata)
  {
    return false;
  }
  return true;
}

static int GetPolyobjMirror(int poly)
{
  int i;

  for (i = 0; i < po_NumPolyobjs; i++)
  {
    if (polyobjs[i].tag == poly && polyobjs[i].originalPts)
    {
      return ((*polyobjs[i].segs)->linedef->args[1]);
    }
  }
  return 0;
}

/* A mover finished or was interrupted: detach it from the poly, stop the
 * sound sequence and wake any ACS scripts waiting on this polyobject. */
static void StopPolyEvent(polyevent_t *pe)
{
  polyobj_t *poly;

  poly = GetPolyobj(pe->polyobj);
  if (poly->specialdata == pe)
  {
    poly->specialdata = NULL;
  }
  SN_StopSequence((mobj_t *) &poly->startSpot);
  P_PolyobjFinished(poly->tag);
  P_RemoveThinker(&pe->thinker);
}

void T_RotatePoly(polyevent_t *pe)
{
  int absSpeed;

  if (PO_RotatePolyobj(pe->polyobj, pe->speed))
  {
    absSpeed = abs(pe->speed);

    if (pe->dist == (unsigned int) -1)
    { /* perpetual polyobj */
      return;
    }
    pe->dist -= absSpeed;
    if ((int) pe->dist <= 0)
    {
      StopPolyEvent(pe);
    }
    if (pe->dist < (unsigned int) absSpeed)
    {
      pe->speed = pe->dist * (pe->speed < 0 ? -1 : 1);
    }
  }
}

dbool EV_RotatePoly(line_t *line, int *args, int direction, dbool overRide)
{
  int polyNum;
  int mirror;
  int mirrors = 0;
  polyevent_t *pe;
  polyobj_t *poly;

  (void)line;
  polyNum = args[0];
  poly = GetPolyobj(polyNum);
  if (poly != NULL)
  {
    if (poly->specialdata && !overRide)
    { /* poly is already moving */
      return false;
    }
  }
  else
  {
    I_Error("EV_RotatePoly:  Invalid polyobj num: %d\n", polyNum);
    return false;
  }
  pe = Z_Malloc(sizeof(polyevent_t), PU_LEVEL, 0);
    memset(pe, 0, sizeof(*pe));  /* P_AddThinker reads thinker fields */
  P_AddThinker(&pe->thinker);
  pe->thinker.function.arg1 = (void (*)(void *))T_RotatePoly;
  pe->polyobj = polyNum;
  if (args[2])
  {
    if (args[2] == 255)
    {
      pe->dist = (unsigned int) -1;
    }
    else
    {
      pe->dist = (angle_t)args[2] * (ANG90 / 64); /* Angle */
    }
  }
  else
  {
    pe->dist = ANGLE_MAX - 1;
  }
  pe->speed = (int)((angle_t)(args[1] * direction) * (ANG90 / 64)) >> 3;
  poly->specialdata = pe;
  SN_StartSequence((mobj_t *) &poly->startSpot, SEQ_DOOR_STONE + poly->seqType);

  /* not round and round, when they are mirrors of each other */
  while (++mirrors <= po_NumPolyobjs && (mirror = GetPolyobjMirror(polyNum)) != 0)
  {
    poly = GetPolyobj(mirror);
    if (!poly || (poly->specialdata && !overRide))
    { /* mirroring poly is already in motion */
      break;
    }
    pe = Z_Malloc(sizeof(polyevent_t), PU_LEVEL, 0);
    memset(pe, 0, sizeof(*pe));  /* P_AddThinker reads thinker fields */
    P_AddThinker(&pe->thinker);
    pe->thinker.function.arg1 = (void (*)(void *))T_RotatePoly;
    poly->specialdata = pe;
    pe->polyobj = mirror;
    if (args[2])
    {
      if (args[2] == 255)
      {
        pe->dist = (unsigned int) -1;
      }
      else
      {
        pe->dist = (angle_t)args[2] * (ANG90 / 64); /* Angle */
      }
    }
    else
    {
      pe->dist = ANGLE_MAX - 1;
    }
    poly = GetPolyobj(polyNum);
    if (poly != NULL)
    {
      poly->specialdata = pe;
    }
    else
    {
      I_Error("EV_RotatePoly:  Invalid polyobj num: %d\n", polyNum);
    }
    direction = -direction;
    pe->speed = (int)((angle_t)(args[1] * direction) * (ANG90 / 64)) >> 3;
    polyNum = mirror;
    SN_StartSequence((mobj_t *) &poly->startSpot, SEQ_DOOR_STONE + poly->seqType);
  }
  return true;
}

void T_MovePoly(polyevent_t *pe)
{
  int absSpeed;

  if (PO_MovePolyobj(pe->polyobj, pe->xSpeed, pe->ySpeed))
  {
    absSpeed = abs(pe->speed);
    pe->dist -= absSpeed;
    if ((int) pe->dist <= 0)
    {
      StopPolyEvent(pe);
    }
    if (pe->dist < (unsigned int) absSpeed)
    {
      pe->speed = pe->dist * (pe->speed < 0 ? -1 : 1);
      pe->xSpeed = FixedMul(pe->speed, finecosine[pe->angle]);
      pe->ySpeed = FixedMul(pe->speed, finesine[pe->angle]);
    }
  }
}

static void EV_SpawnMovePolyEvent(int polyNum, polyobj_t *poly, fixed_t speed,
                                  fixed_t dist, angle_t an, dbool overRide)
{
  int mirror;
  int mirrors = 0;
  polyevent_t *pe;

  pe = Z_Malloc(sizeof(polyevent_t), PU_LEVEL, 0);
    memset(pe, 0, sizeof(*pe));  /* P_AddThinker reads thinker fields */
  P_AddThinker(&pe->thinker);
  pe->thinker.function.arg1 = (void (*)(void *))T_MovePoly;
  pe->polyobj = polyNum;
  pe->dist = dist;
  pe->speed = speed;
  poly->specialdata = pe;
  pe->angle = an >> ANGLETOFINESHIFT;
  pe->xSpeed = FixedMul(pe->speed, finecosine[pe->angle]);
  pe->ySpeed = FixedMul(pe->speed, finesine[pe->angle]);
  SN_StartSequence((mobj_t *) &poly->startSpot, SEQ_DOOR_STONE + poly->seqType);

  /* not round and round, when they are mirrors of each other */
  while (++mirrors <= po_NumPolyobjs && (mirror = GetPolyobjMirror(polyNum)) != 0)
  {
    poly = GetPolyobj(mirror);
    if (!poly || (poly->specialdata && !overRide))
    { /* mirroring poly is already in motion */
      break;
    }
    pe = Z_Malloc(sizeof(polyevent_t), PU_LEVEL, 0);
    memset(pe, 0, sizeof(*pe));  /* P_AddThinker reads thinker fields */
    P_AddThinker(&pe->thinker);
    pe->thinker.function.arg1 = (void (*)(void *))T_MovePoly;
    pe->polyobj = mirror;
    poly->specialdata = pe;
    pe->dist = dist;
    pe->speed = speed;
    an = an + ANG180; /* reverse the angle */
    pe->angle = an >> ANGLETOFINESHIFT;
    pe->xSpeed = FixedMul(pe->speed, finecosine[pe->angle]);
    pe->ySpeed = FixedMul(pe->speed, finesine[pe->angle]);
    polyNum = mirror;
    SN_StartSequence((mobj_t *) &poly->startSpot, SEQ_DOOR_STONE + poly->seqType);
  }
}

dbool EV_MovePoly(line_t *line, int *args, dbool timesEight, dbool overRide)
{
  int polyNum;
  polyobj_t *poly;
  int distance;
  fixed_t speed;
  angle_t an;

  (void)line;
  polyNum = args[0];
  poly = GetPolyobj(polyNum);
  if (poly != NULL)
  {
    if (poly->specialdata && !overRide)
    { /* poly is already moving */
      return false;
    }
  }
  else
  {
    I_Error("EV_MovePoly:  Invalid polyobj num: %d\n", polyNum);
    return false;
  }

  distance = args[3];
  if (timesEight)
  {
    distance *= 8 * FRACUNIT;
  }
  else
  {
    distance *= FRACUNIT;
  }

  speed = args[1] * (FRACUNIT / 8);
  an = (angle_t)args[2] * (ANG90 / 64);

  EV_SpawnMovePolyEvent(polyNum, poly, speed, distance, an, overRide);

  return true;
}

void T_PolyDoor(polydoor_t *pd)
{
  int absSpeed;
  polyobj_t *poly;

  if (pd->tics)
  {
    if (!--pd->tics)
    {
      poly = GetPolyobj(pd->polyobj);
      SN_StartSequence((mobj_t *) &poly->startSpot,
                       SEQ_DOOR_STONE + poly->seqType);
    }
    return;
  }
  switch (pd->type)
  {
    case PODOOR_SLIDE:
      if (PO_MovePolyobj(pd->polyobj, pd->xSpeed, pd->ySpeed))
      {
        absSpeed = abs(pd->speed);
        pd->dist -= absSpeed;
        if (pd->dist <= 0)
        {
          poly = GetPolyobj(pd->polyobj);
          SN_StopSequence((mobj_t *) &poly->startSpot);
          if (!pd->close)
          {
            pd->dist = pd->totalDist;
            pd->close = true;
            pd->tics = pd->waitTics;
            pd->direction = (ANGLE_MAX >> ANGLETOFINESHIFT) - pd->direction;
            pd->xSpeed = -pd->xSpeed;
            pd->ySpeed = -pd->ySpeed;
          }
          else
          {
            if (poly->specialdata == pd)
            {
              poly->specialdata = NULL;
            }
            P_PolyobjFinished(poly->tag);
            P_RemoveThinker(&pd->thinker);
          }
        }
      }
      else
      {
        poly = GetPolyobj(pd->polyobj);
        if (poly->crush || !pd->close)
        { /* continue moving if the poly is a crusher, or is opening */
          return;
        }
        else
        { /* open back up */
          pd->dist = pd->totalDist - pd->dist;
          pd->direction = (ANGLE_MAX >> ANGLETOFINESHIFT) - pd->direction;
          pd->xSpeed = -pd->xSpeed;
          pd->ySpeed = -pd->ySpeed;
          pd->close = false;
          SN_StartSequence((mobj_t *) &poly->startSpot,
                           SEQ_DOOR_STONE + poly->seqType);
        }
      }
      break;
    case PODOOR_SWING:
      if (PO_RotatePolyobj(pd->polyobj, pd->speed))
      {
        absSpeed = abs(pd->speed);
        if (pd->dist == -1)
        { /* perpetual polyobj */
          return;
        }
        pd->dist -= absSpeed;
        if (pd->dist <= 0)
        {
          poly = GetPolyobj(pd->polyobj);
          SN_StopSequence((mobj_t *) &poly->startSpot);
          if (!pd->close)
          {
            pd->dist = pd->totalDist;
            pd->close = true;
            pd->tics = pd->waitTics;
            pd->speed = -pd->speed;
          }
          else
          {
            if (poly->specialdata == pd)
            {
              poly->specialdata = NULL;
            }
            P_PolyobjFinished(poly->tag);
            P_RemoveThinker(&pd->thinker);
          }
        }
      }
      else
      {
        poly = GetPolyobj(pd->polyobj);
        if (poly->crush || !pd->close)
        { /* continue moving if the poly is a crusher, or is opening */
          return;
        }
        else
        { /* open back up and rewait */
          pd->dist = pd->totalDist - pd->dist;
          pd->speed = -pd->speed;
          pd->close = false;
          SN_StartSequence((mobj_t *) &poly->startSpot,
                           SEQ_DOOR_STONE + poly->seqType);
        }
      }
      break;
    default:
      break;
  }
}

dbool EV_OpenPolyDoor(line_t *line, int *args, podoortype_t type)
{
  int polyNum;
  int mirror;
  int mirrors = 0;
  polydoor_t *pd;
  polyobj_t *poly;
  angle_t an = 0;

  (void)line;
  polyNum = args[0];
  poly = GetPolyobj(polyNum);
  if (poly != NULL)
  {
    if (poly->specialdata)
    { /* poly is already moving */
      return false;
    }
  }
  else
  {
    I_Error("EV_OpenPolyDoor:  Invalid polyobj num: %d\n", polyNum);
    return false;
  }
  pd = Z_Malloc(sizeof(polydoor_t), PU_LEVEL, 0);
    memset(pd, 0, sizeof(*pd));  /* P_AddThinker reads thinker fields */
  memset(pd, 0, sizeof(polydoor_t));
  P_AddThinker(&pd->thinker);
  pd->thinker.function.arg1 = (void (*)(void *))T_PolyDoor;
  pd->type = type;
  pd->polyobj = polyNum;
  if (type == PODOOR_SLIDE)
  {
    pd->waitTics = args[4];
    pd->speed = args[1] * (FRACUNIT / 8);
    pd->totalDist = args[3] * FRACUNIT; /* Distance */
    pd->dist = pd->totalDist;
    an = (angle_t)args[2] * (ANG90 / 64);
    pd->direction = an >> ANGLETOFINESHIFT;
    pd->xSpeed = FixedMul(pd->speed, finecosine[pd->direction]);
    pd->ySpeed = FixedMul(pd->speed, finesine[pd->direction]);
    SN_StartSequence((mobj_t *) &poly->startSpot, SEQ_DOOR_STONE + poly->seqType);
  }
  else if (type == PODOOR_SWING)
  {
    pd->waitTics = args[3];
    pd->direction = 1;
    pd->speed = (int)((angle_t)(args[1] * pd->direction) * (ANG90 / 64)) >> 3;
    pd->totalDist = (angle_t)args[2] * (ANG90 / 64);
    pd->dist = pd->totalDist;
    SN_StartSequence((mobj_t *) &poly->startSpot, SEQ_DOOR_STONE + poly->seqType);
  }

  poly->specialdata = pd;

  /* not round and round, when they are mirrors of each other */
  while (++mirrors <= po_NumPolyobjs && (mirror = GetPolyobjMirror(polyNum)) != 0)
  {
    poly = GetPolyobj(mirror);
    if (!poly || poly->specialdata)
    { /* mirroring poly is already in motion */
      break;
    }
    pd = Z_Malloc(sizeof(polydoor_t), PU_LEVEL, 0);
    memset(pd, 0, sizeof(*pd));  /* P_AddThinker reads thinker fields */
    memset(pd, 0, sizeof(polydoor_t));
    P_AddThinker(&pd->thinker);
    pd->thinker.function.arg1 = (void (*)(void *))T_PolyDoor;
    pd->polyobj = mirror;
    pd->type = type;
    poly->specialdata = pd;
    if (type == PODOOR_SLIDE)
    {
      pd->waitTics = args[4];
      pd->speed = args[1] * (FRACUNIT / 8);
      pd->totalDist = args[3] * FRACUNIT; /* Distance */
      pd->dist = pd->totalDist;
      an = an + ANG180; /* reverse the angle */
      pd->direction = an >> ANGLETOFINESHIFT;
      pd->xSpeed = FixedMul(pd->speed, finecosine[pd->direction]);
      pd->ySpeed = FixedMul(pd->speed, finesine[pd->direction]);
      SN_StartSequence((mobj_t *) &poly->startSpot, SEQ_DOOR_STONE + poly->seqType);
    }
    else if (type == PODOOR_SWING)
    {
      pd->waitTics = args[3];
      pd->direction = -1;
      pd->speed = (int)((angle_t)(args[1] * pd->direction) * (ANG90 / 64)) >> 3;
      pd->totalDist = (angle_t)args[2] * (ANG90 / 64);
      pd->dist = pd->totalDist;
      SN_StartSequence((mobj_t *) &poly->startSpot, SEQ_DOOR_STONE + poly->seqType);
    }
    polyNum = mirror;
  }
  return true;
}
