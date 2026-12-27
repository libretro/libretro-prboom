/*
 * sight_test: a line of sight is answered from the packed lines
 * (P_SightTrace) as it is by the walk over the map itself
 * (P_CrossBSPNode).
 *
 * Maps are made at random: a grid of square rooms, some of them solid,
 * turned by an angle, with a floor and a ceiling each and nodes over them.
 * Lookers that keep their place in memory look for one who walks, while
 * floors and ceilings move, so what was in the way the last time is and is
 * not there the next.  On every other map some rooms' walls are polyobjects
 * and move about.  Each answer is held against the walk's.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "../../src/p_sight.c"

enum { SIDE = 24, ROOMS = SIDE * SIDE, LOOKERS = 96, POLYS = 24 };

complevel_t compatibility_level;
int po_NumPolyobjs, validcount = 1;
polyobj_t *polyobjs;
int numsectors, numsegs, numsubsectors, numnodes, numvertexes, numlines;
vertex_t *vertexes;
line_t *lines;
sector_t *sectors;
seg_t *segs;
subsector_t *subsectors;
node_t *nodes;
const uint8_t *rejectmatrix;

static sector_t    room[ROOMS];
static subsector_t sub[ROOMS];
static seg_t       seg_at[ROOMS * 4];
static node_t      node_at[ROOMS];
static vertex_t    vert[(SIDE + 1) * (SIDE + 1)];
static line_t      line_at[2 * SIDE * (SIDE + 1)];
static int         solid[ROOMS];
static polyobj_t   poly[POLYS];
static seg_t      *poly_seg[POLYS][4];
static double      turned;
static void       *level[16];
static int         level_n;

void *(Z_Malloc)(size_t size, int tag, void **user
#ifdef INSTRUMENTED
      , const char *file, int line
#endif
      )
{
   (void)tag; (void)user;
   return level[level_n++] = malloc(size);
}

void *(Z_Calloc)(size_t n, size_t size, int tag, void **user)
{
   (void)tag; (void)user;
   return calloc(n, size);
}

void (Z_Free)(void *p)
{
   free(p);
}

/* as p_maputl.c and r_main.c have them */
fixed_t P_InterceptVector2(const divline_t *v2, const divline_t *v1)
{
   fixed_t den = FixedMul(v1->dy >> 8, v2->dx) - FixedMul(v1->dx >> 8, v2->dy);
   return den ? FixedDiv(FixedMul((v1->x - v2->x) >> 8, v1->dy)
         + FixedMul((v2->y - v1->y) >> 8, v1->dx), den) : 0;
}

fixed_t P_InterceptVector(const divline_t *v2, const divline_t *v1)
{
   int64_t den;
   if (compatibility_level < prboom_4_compatibility)
      return P_InterceptVector2(v2, v1);
   den = ((int64_t)v1->dy * v2->dx - (int64_t)v1->dx * v2->dy) >> 16;
   return den ? (fixed_t)(((int64_t)(v1->x - v2->x) * v1->dy
         - (int64_t)(v1->y - v2->y) * v1->dx) / den) : 0;
}

int R_PointOnSide(fixed_t x, fixed_t y, const node_t *node)
{
   return P_DivlineSide(x, y, (const divline_t *)node) & 1;
}

static unsigned seed = 1;
static int rnd(int n)
{
   seed = seed * 1103515245u + 12345u;
   return (int)((seed >> 16 & 0x7fff) * (unsigned)n >> 15);
}

static void turn(double x, double y, fixed_t *tx, fixed_t *ty)
{
   *tx = (fixed_t)floor(x * cos(turned) - y * sin(turned)) * FRACUNIT;
   *ty = (fixed_t)floor(x * sin(turned) + y * cos(turned)) * FRACUNIT;
}

static void add_seg(int i, line_t *l, int front, int back)
{
   seg_t *s = &seg_at[sub[i].firstline + sub[i].numlines++];
   s->linedef     = l;
   s->v1          = l->v1;
   s->v2          = l->v2;
   s->frontsector = room + front;
   s->backsector  = back < 0 ? NULL : room + back;
}

static void add_line(line_t *l, int v1, int v2, int a, int b)
{
   fixed_t *box = l->bbox;
   l->v1 = vert + v1;
   l->v2 = vert + v2;
   box[BOXLEFT]   = MIN(l->v1->x, l->v2->x);
   box[BOXRIGHT]  = MAX(l->v1->x, l->v2->x);
   box[BOXBOTTOM] = MIN(l->v1->y, l->v2->y);
   box[BOXTOP]    = MAX(l->v1->y, l->v2->y);
   a = a >= 0 && solid[a] ? -1 : a;
   b = b >= 0 && solid[b] ? -1 : b;
   l->flags = a >= 0 && b >= 0 ? ML_TWOSIDED : 0;
   if (a >= 0)
      add_seg(a, l, a, b);
   if (b >= 0)
      add_seg(b, l, b, a);
}

/* the nodes over rooms x0..x1 by y0..y1: a child's number */
static unsigned add_nodes(int x0, int y0, int x1, int y1)
{
   int across = x1 - x0 >= y1 - y0, half = across ? (x0 + x1) / 2 : (y0 + y1) / 2;
   unsigned a, b;
   node_t *n;
   fixed_t cx, cy;
   const vertex_t *v1, *v2;
   if (x1 - x0 == 1 && y1 - y0 == 1)
      return (unsigned)(y0 * SIDE + x0) | NF_SUBSECTOR;
   a  = add_nodes(x0, y0, across ? half : x1, across ? y1 : half);
   b  = add_nodes(across ? half : x0, across ? y0 : half, x1, y1);
   n  = node_at + numnodes;
   v1 = across ? &vert[y0 * (SIDE + 1) + half] : &vert[half * (SIDE + 1) + x0];
   v2 = across ? &vert[y1 * (SIDE + 1) + half] : &vert[half * (SIDE + 1) + x1];
   n->x  = v1->x;
   n->y  = v1->y;
   n->dx = v2->x - v1->x;
   n->dy = v2->y - v1->y;
   turn((x0 + 0.5) * 128, (y0 + 0.5) * 128, &cx, &cy);
   if (R_PointOnSide(cx, cy, n))
   {
      n->children[1] = a;
      n->children[0] = b;
   }
   else
   {
      n->children[0] = a;
      n->children[1] = b;
   }
   return (unsigned)numnodes++;
}

static void heights(int i)
{
   /* a door here and there */
   room[i].floorheight   = rnd(4) * 8 * FRACUNIT;
   room[i].ceilingheight = room[i].floorheight + (rnd(12) ? 72 + rnd(12) * 16 : rnd(4) * 16) * FRACUNIT;
}

static void make_map(int walls)
{
   int i, x, y, n = 0;
   turned   = rnd(5) ? rnd(6283) / 1000.0 : 0.0;
   numnodes = 0;
   memset(sub, 0, sizeof(sub));
   memset(seg_at, 0, sizeof(seg_at));
   for (i = 0; i < ROOMS; i++)
   {
      sub[i].sector    = room + i;
      sub[i].firstline = i * 4;
      solid[i]          = rnd(100) < walls;
      room[i].heightsec = -1;
      heights(i);
   }
   for (y = 0; y <= SIDE; y++)
      for (x = 0; x <= SIDE; x++)
         turn(x * 128, y * 128, &vert[y * (SIDE + 1) + x].x, &vert[y * (SIDE + 1) + x].y);
   for (y = 0; y < SIDE; y++)
      for (x = 0; x <= SIDE; x++, n++)
         add_line(line_at + n, y * (SIDE + 1) + x, (y + 1) * (SIDE + 1) + x,
               x < SIDE ? y * SIDE + x : -1, x ? y * SIDE + x - 1 : -1);
   for (y = 0; y <= SIDE; y++)
      for (x = 0; x < SIDE; x++, n++)
         add_line(line_at + n, y * (SIDE + 1) + x, y * (SIDE + 1) + x + 1,
               y ? (y - 1) * SIDE + x : -1, y < SIDE ? y * SIDE + x : -1);
   add_nodes(0, 0, SIDE, SIDE);
   sectors = room;       numsectors    = ROOMS;
   segs = seg_at;        numsegs       = ROOMS * 4;
   subsectors = sub;     numsubsectors = ROOMS;
   nodes = node_at;
   vertexes = vert;      numvertexes   = (SIDE + 1) * (SIDE + 1);
   lines = line_at;      numlines      = n;
}

static void make_polys(int n)
{
   int i, k;
   memset(poly, 0, sizeof(poly));
   for (i = 0; i < n; i++)
   {
      const subsector_t *s = sub + rnd(ROOMS);
      poly[i].segs    = poly_seg[i];
      poly[i].numsegs = s->numlines;
      for (k = 0; k < s->numlines; k++)
         poly_seg[i][k] = seg_at + s->firstline + k;
   }
   polyobjs       = poly;
   po_NumPolyobjs = n;
}

/* As PO_MovePolyobj does it: a line's box goes along, and a corner moves
 * that lines of no polyobject may have, whose boxes do not. */
static void move_poly(polyobj_t *po)
{
   fixed_t dx = (rnd(65) - 32) * FRACUNIT, dy = (rnd(65) - 32) * FRACUNIT;
   int i;
   for (i = 0; i < po->numsegs; i++)
   {
      line_t *l = po->segs[i]->linedef;
      l->bbox[BOXLEFT]   += dx;
      l->bbox[BOXRIGHT]  += dx;
      l->bbox[BOXTOP]    += dy;
      l->bbox[BOXBOTTOM] += dy;
      po->segs[i]->v1->x += dx;
      po->segs[i]->v1->y += dy;
   }
}

static void place(mobj_t *mo)
{
   int x, y;
   do
   {
      x = rnd(SIDE);
      y = rnd(SIDE);
   } while (solid[y * SIDE + x]);
   mo->subsector = sub + y * SIDE + x;
   turn(x * 128 + 8 + rnd(112), y * 128 + 8 + rnd(112), &mo->x, &mo->y);
   mo->z      = mo->subsector->sector->floorheight;
   mo->height = (rnd(10) ? 16 + rnd(100) : 0) * FRACUNIT;
}

int main(void)
{
   static const complevel_t level_of[] = { doom2_19_compatibility, mbf_compatibility,
      prboom_5_compatibility, prboom_6_compatibility };
   static mobj_t looker[LOOKERS], walker;
   unsigned asked = 0, seen = 0, wrong = 0, again = 0;
   int map, round, i, polymaps = 0;

   for (map = 0; map < 40; map++)
   {
      compatibility_level = level_of[map & 3];
      make_map(map % 5 * 8);
      make_polys(map & 4 ? POLYS : 0);
      P_InitSight();
      if (po_NumPolyobjs)
      {
         P_SightPolyobjs();
         polymaps += sight_moving;
      }
      if (!sight_lines)
      {
         printf("FAIL: map %d has no lines to look along\n", map);
         return 1;
      }
      for (i = 0; i < LOOKERS; i++)
         place(looker + i);
      for (round = 0; round < 60; round++)
      {
         if (round % 6 == 0)
            place(&walker);
         else
         {
            walker.x += (rnd(17) - 8) * FRACUNIT;
            walker.y += (rnd(17) - 8) * FRACUNIT;
         }
         for (i = 0; i < 20; i++)
            heights(rnd(ROOMS));
         for (i = 0; i < po_NumPolyobjs; i++)
            if (!rnd(3))
               move_poly(poly + i);
         for (i = 0; i < LOOKERS; i++)
         {
            int got, want;
            sighthint_t had;
            sightline_t *kept = sight_lines;
            const mobj_t *mo = looker + i;
            had  = sight_hint[((size_t)mo >> 4 ^ (size_t)mo >> 14) & (SIGHT_HINTS - 1)];
            got  = P_CheckSight(looker + i, &walker);
            if (!got && had.line[0] >= 0 && !memcmp(&had,
                     &sight_hint[((size_t)mo >> 4 ^ (size_t)mo >> 14) & (SIGHT_HINTS - 1)], sizeof(had)))
               again++;
            sight_lines = NULL;
            want = P_CheckSight(looker + i, &walker);
            sight_lines = kept;
            asked++;
            seen += want != 0;
            if (got != want && wrong++ < 10)
               printf("map %d round %d looker %d: %s, and the walk says %s\n", map, round, i,
                     got ? "seen" : "not seen", want ? "seen" : "not");
         }
      }
      P_FreeSight();
      while (level_n)
         free(level[--level_n]);
   }
   printf("%u sights, %u of them clear, %u shut by what shut the last, %u wrong\n", asked, seen, again, wrong);
   if (wrong || polymaps < 16 || seen < asked / 50 || again < asked / 4)
   {
      printf("FAIL\n");
      return 1;
   }
   return 0;
}
