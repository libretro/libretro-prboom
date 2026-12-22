/*
 * hw_scene.c: the level as triangles.
 *
 * The BSP walk is the main thread's and decides what is in view
 * (HW_SceneCollect): the subsectors, front to back through an angle
 * clipper, and the things in their sectors.  Turning a subsector into
 * walls and planes reads the map and writes only the caller's context,
 * so any number of threads do that side by side (HW_SceneSubsectors).
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#include "hw_local.h"
#include "../doomstat.h"
#include "../doomdata.h"
#include "../r_main.h"
#include "../r_state.h"
#include "../r_bsp.h"
#include "../r_data.h"
#include "../r_sky.h"
#include "../r_plane.h"
#include "../r_things.h"
#include "../r_fps.h"
#include "../p_slope.h"
#include "../p_ffloor.h"
#include "../p_mobj.h"
#include "../p_tick.h"
#include "../m_bbox.h"
#include "../p_pspr.h"
#include "../d_player.h"
#include "../info.h"
#include "../r_decal.h"
#include "../u_decaldef.h"
#include "../r_dynlight.h"
#include "../u_brightmap.h"
#include "../p_skybox.h"
#include "../u_zanimdefs.h"

extern fixed_t focallength;

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* --- subsector polygons ------------------------------------------------ */

#define POLY_MAX 96
#define WELD_MAP   0.75   /* reach of a map vertex */
#define WELD_OWN   0.05   /* reach of another polygon's corner */
#define SNAP_SEG   2.0    /* reach of the end of one of a leaf's own segs */

static float *sub_xy;
static int   *sub_first, *sub_count;
static int    sub_xy_n, sub_xy_cap;
static unsigned *sec_stamp;
static unsigned  stamp;

int hw_scene_skybox;
int *hw_vis_subs;
int  hw_num_vis_subs;
struct mobj_s **hw_vis_things;
int  hw_num_vis_things;
static int vis_things_cap;
/* the sky the view shows: 0 for the level's, or the PL_SKYFLAT transfer of
 * the nearest sky sector in view (a sky set by a 271/272 line) */
static int sky_transfer, sky_found, sky_box;

/* keeps the part of a convex polygon where d >= 0, d being the distance
 * to the line through (x,y) along (dx,dy), right side positive */
static int poly_clip(const double *in, int n, double x, double y,
      double dx, double dy, int keep_right, double *out)
{
   int i, m = 0;
   double sign = keep_right ? 1.0 : -1.0;

   for (i = 0; i < n; i++)
   {
      const double *a = in + i * 2;
      const double *b = in + ((i + 1) % n) * 2;
      double da = sign * ((a[0] - x) * dy - (a[1] - y) * dx);
      double db = sign * ((b[0] - x) * dy - (b[1] - y) * dx);
      if (da >= 0.0)
      {
         if (m < POLY_MAX) { out[m * 2] = a[0]; out[m * 2 + 1] = a[1]; m++; }
      }
      if ((da > 0.0 && db < 0.0) || (da < 0.0 && db > 0.0))
      {
         double t = da / (da - db);
         if (m < POLY_MAX)
         {
            out[m * 2]     = a[0] + (b[0] - a[0]) * t;
            out[m * 2 + 1] = a[1] + (b[1] - a[1]) * t;
            m++;
         }
      }
   }
   return m;
}

/* polygons as they leave the BSP, before sub_finish() joins them up */
static double *raw_xy;
static int     raw_n, raw_cap;

static void sub_store(int num, const double *poly, int n)
{
   int i;
   if (raw_n + n * 2 > raw_cap)
   {
      raw_cap = (raw_n + n * 2) * 2 + 4096;
      raw_xy  = (double *)realloc(raw_xy, sizeof(double) * (size_t)raw_cap);
   }
   sub_first[num] = raw_n / 2;
   sub_count[num] = n;
   for (i = 0; i < n * 2; i++)
      raw_xy[raw_n++] = poly[i];
}

/* --- joining the polygons up -------------------------------------------
 * Neighbouring polygons must share their corners exactly or the
 * rasteriser leaves pinholes: corners are welded, pulled onto the map's
 * own vertices (the walls stand on those, and a node builder rounds
 * them), and a corner lying on a neighbour's edge is added to that edge.
 * Each polygon is then stored as a fan around its middle, which keeps
 * every boundary edge whole. */

#define FINE_CELL  2.0
#define EDGE_CELL  64.0

typedef struct
{
   double *x, *y;
   int *rep;               /* what a folded corner became */
   int *next_fine, *next_edge;
   int *head_fine, *head_edge;
   unsigned mask;
   int n, n_map;
} weld_t;

static unsigned weld_hash(int cx, int cy, unsigned mask)
{
   return (((unsigned)cx * 73856093u) ^ ((unsigned)cy * 19349663u)) & mask;
}

static int weld_cell(double v, double cell)
{
   return (int)floor(v / cell);
}

static int weld_add(weld_t *w, double x, double y)
{
   int id = w->n++;
   unsigned h = weld_hash(weld_cell(x, FINE_CELL), weld_cell(y, FINE_CELL), w->mask);
   w->x[id] = x; w->y[id] = y;
   w->next_fine[id] = w->head_fine[h];
   w->head_fine[h]  = id;
   return id;
}

static int weld_find(const weld_t *w, double x, double y)
{
   int cx = weld_cell(x, FINE_CELL), cy = weld_cell(y, FINE_CELL);
   int ix, iy, id, best = -1;
   double best_d = 1e30;
   for (iy = cy - 1; iy <= cy + 1; iy++)
      for (ix = cx - 1; ix <= cx + 1; ix++)
         for (id = w->head_fine[weld_hash(ix, iy, w->mask)]; id >= 0; id = w->next_fine[id])
         {
            double dx = w->x[id] - x, dy = w->y[id] - y;
            double d = dx * dx + dy * dy;
            double r = id < w->n_map ? WELD_MAP : WELD_OWN;
            if (d <= r * r && d < best_d)
            {
               /* a map vertex wins over a mere corner */
               if (best >= 0 && best < w->n_map && id >= w->n_map)
                  continue;
               best = id; best_d = d;
            }
            else if (d <= r * r && id < w->n_map && best >= w->n_map)
            {
               best = id; best_d = d;
            }
         }
   return best;
}

static int *fin_ring, *fin_out, *fin_cand;
static double *fin_t;
static int fin_cap;

static void fin_room(int n)
{
   if (n <= fin_cap)
      return;
   fin_cap  = n * 2 + 256;
   fin_ring = (int *)realloc(fin_ring, sizeof(int) * (size_t)fin_cap);
   fin_out  = (int *)realloc(fin_out,  sizeof(int) * (size_t)fin_cap);
   fin_cand = (int *)realloc(fin_cand, sizeof(int) * (size_t)fin_cap);
   fin_t    = (double *)realloc(fin_t, sizeof(double) * (size_t)fin_cap);
}

/* the corners lying on a-b, in order along it; returns how many */
static int fin_edge(const weld_t *w, int a, int b, int room)
{
   double ax = w->x[a], ay = w->y[a];
   double ex = w->x[b] - ax, ey = w->y[b] - ay;
   double len2 = ex * ex + ey * ey, len = sqrt(len2);
   int steep = fabs(ey) > fabs(ex);
   double u0 = steep ? ay : ax, u1 = steep ? w->y[b] : w->x[b];
   double v0 = steep ? ax : ay, v1 = steep ? w->x[b] : w->y[b];
   int cu, cu0, cu1, n = 0, i;

   if (len < 0.5)
      return 0;
   if (u0 > u1)
   {
      double t = u0; u0 = u1; u1 = t;
      t = v0; v0 = v1; v1 = t;
   }
   cu0 = weld_cell(u0 - 1.0, EDGE_CELL);
   cu1 = weld_cell(u1 + 1.0, EDGE_CELL);
   for (cu = cu0; cu <= cu1; cu++)
   {
      /* the stretch of the edge inside this column of cells */
      double ua = cu * EDGE_CELL - 1.0, ub = (cu + 1) * EDGE_CELL + 1.0;
      double va, vb;
      int cv, cv0, cv1;
      if (ua < u0) ua = u0;
      if (ub > u1) ub = u1;
      if (u1 - u0 > 1e-9)
      {
         va = v0 + (v1 - v0) * (ua - u0) / (u1 - u0);
         vb = v0 + (v1 - v0) * (ub - u0) / (u1 - u0);
      }
      else
      {
         va = v0; vb = v1;
      }
      if (va > vb) { double t = va; va = vb; vb = t; }
      cv0 = weld_cell(va - 1.0, EDGE_CELL);
      cv1 = weld_cell(vb + 1.0, EDGE_CELL);
      for (cv = cv0; cv <= cv1; cv++)
      {
         int cx = steep ? cv : cu, cy = steep ? cu : cv, id;
         for (id = w->head_edge[weld_hash(cx, cy, w->mask)]; id >= 0; id = w->next_edge[id])
         {
            double px = w->x[id] - ax, py = w->y[id] - ay;
            double t, d;
            if (id == a || id == b || w->rep[id] != id)
               continue;
            if (weld_cell(w->x[id], EDGE_CELL) != cx || weld_cell(w->y[id], EDGE_CELL) != cy)
               continue;
            t = (px * ex + py * ey) / len2;
            if (t * len < 0.02 || (1.0 - t) * len < 0.02)
               continue;
            d = fabs(px * ey - py * ex) / len;
            /* a welded corner swings its edges by up to the weld's reach */
            if (d > WELD_MAP + 0.01)
               continue;
            for (i = 0; i < n; i++)
               if (fin_cand[i] == id)
                  break;
            if (i < n || n >= room)
               continue;
            for (i = n; i > 0 && fin_t[i - 1] > t; i--)
            {
               fin_t[i] = fin_t[i - 1];
               fin_cand[i] = fin_cand[i - 1];
            }
            fin_t[i] = t;
            fin_cand[i] = id;
            n++;
         }
      }
   }
   return n;
}

/* directed edges a->b, to tell which of them has a neighbour */
static unsigned edge_slot(const int *ea, const int *eb, unsigned mask, int a, int b)
{
   unsigned h = (((unsigned)a * 2654435761u) ^ ((unsigned)b * 40503u)) & mask;
   while (ea[h] >= 0 && (ea[h] != a || eb[h] != b))
      h = (h + 1) & mask;
   return h;
}

static int ring_clean(const weld_t *w, const int *in, int count, int *out)
{
   int i, n = 0;
   for (i = 0; i < count; i++)
   {
      int id = w->rep[in[i]];
      if (n && out[n - 1] == id)
         continue;
      out[n++] = id;
   }
   while (n > 1 && out[n - 1] == out[0])
      n--;
   return n;
}

/* fin_ring[0..n) with the corners its edges pass added; into fin_out */
static int ring_join(const weld_t *w, int n)
{
   int i, k, m = 0;
   for (i = 0; i < n; i++)
   {
      int a = fin_ring[i], b = fin_ring[(i + 1) % n], c;
      fin_room(m + 1024);
      fin_out[m++] = a;
      c = fin_edge(w, a, b, fin_cap - m - 8);
      for (k = 0; k < c; k++)
         fin_out[m++] = fin_cand[k];
   }
   return m > 65000 ? 65000 : m;
}

static void sub_finish(void)
{
   weld_t w;
   int total = raw_n / 2, cap = total + numvertexes + 1;
   int *pt_id, *vid, *rg = NULL, *ea, *eb;
   int rg_n = 0, rg_cap = 0;
   unsigned size = 1024, esize = 1024, emask;
   int i, num;
   char *used;

   while (size < (unsigned)cap * 2u)
      size <<= 1;
   w.mask = size - 1;
   w.n = 0;
   w.x = (double *)malloc(sizeof(double) * (size_t)cap);
   w.y = (double *)malloc(sizeof(double) * (size_t)cap);
   w.rep = (int *)malloc(sizeof(int) * (size_t)cap);
   w.next_fine = (int *)malloc(sizeof(int) * (size_t)cap);
   w.next_edge = (int *)malloc(sizeof(int) * (size_t)cap);
   w.head_fine = (int *)malloc(sizeof(int) * size);
   w.head_edge = (int *)malloc(sizeof(int) * size);
   pt_id = (int *)malloc(sizeof(int) * (size_t)(total + 1));
   vid   = (int *)malloc(sizeof(int) * (size_t)(numvertexes + 1));
   used  = (char *)calloc((size_t)cap, 1);
   for (i = 0; i < (int)size; i++)
      w.head_fine[i] = w.head_edge[i] = -1;
   for (i = 0; i < cap; i++)
      w.rep[i] = i;

   /* the map's vertices, each place once */
   for (i = 0; i < numvertexes; i++)
   {
      double x = vertexes[i].x / 65536.0, y = vertexes[i].y / 65536.0;
      int id;
      for (id = w.head_fine[weld_hash(weld_cell(x, FINE_CELL), weld_cell(y, FINE_CELL), w.mask)];
            id >= 0; id = w.next_fine[id])
         if (w.x[id] == x && w.y[id] == y)
            break;
      vid[i] = id >= 0 ? id : weld_add(&w, x, y);
   }
   w.n_map = w.n;
   for (i = 0; i < total; i++)
   {
      int id = weld_find(&w, raw_xy[i * 2], raw_xy[i * 2 + 1]);
      if (id < 0)
         id = weld_add(&w, raw_xy[i * 2], raw_xy[i * 2 + 1]);
      pt_id[i] = id;
      used[id] = 1;
   }
   /* walls end at the seg vertices, so an edge passing one takes it */
   for (i = 0; i < numsegs; i++)
   {
      used[vid[segs[i].v1 - vertexes]] = 1;
      used[vid[segs[i].v2 - vertexes]] = 1;
   }
   /* only these can sit on an edge */
   for (i = 0; i < w.n; i++)
      if (used[i])
      {
         unsigned h = weld_hash(weld_cell(w.x[i], EDGE_CELL), weld_cell(w.y[i], EDGE_CELL), w.mask);
         w.next_edge[i] = w.head_edge[h];
         w.head_edge[h] = i;
      }

   /* first pass: the rings, joined */
   for (num = 0; num < numsubsectors; num++)
   {
      int n, m, first = sub_first[num], count = sub_count[num];
      sub_first[num] = rg_n;
      sub_count[num] = 0;
      if (count < 3)
         continue;
      fin_room(count + 8);
      n = ring_clean(&w, pt_id + first, count, fin_ring);
      if (n < 3)
         continue;
      m = ring_join(&w, n);
      if (rg_n + m > rg_cap)
      {
         rg_cap = (rg_n + m) * 2 + 4096;
         rg = (int *)realloc(rg, sizeof(int) * (size_t)rg_cap);
      }
      memcpy(rg + rg_n, fin_out, sizeof(int) * (size_t)m);
      sub_count[num] = m;
      rg_n += m;
   }

   /* a short edge nothing answers is node builder slop: two places a
    * step apart for what is one corner.  Fold it into one. */
   while (esize < (unsigned)(rg_n + numsegs * 2 + 1) * 2u)
      esize <<= 1;
   emask = esize - 1;
   ea = (int *)malloc(sizeof(int) * esize);
   eb = (int *)malloc(sizeof(int) * esize);
   for (i = 0; i < (int)esize; i++)
      ea[i] = -1;
   for (num = 0; num < numsubsectors; num++)
      for (i = 0; i < sub_count[num]; i++)
      {
         int a = rg[sub_first[num] + i], b = rg[sub_first[num] + (i + 1) % sub_count[num]];
         unsigned h = edge_slot(ea, eb, emask, a, b);
         ea[h] = a; eb[h] = b;
      }
   for (i = 0; i < numsegs; i++)
   {
      int a = vid[segs[i].v1 - vertexes], b = vid[segs[i].v2 - vertexes];
      unsigned h = edge_slot(ea, eb, emask, a, b);
      ea[h] = a; eb[h] = b;
      h = edge_slot(ea, eb, emask, b, a);
      ea[h] = b; eb[h] = a;
   }
   for (num = 0; num < numsubsectors; num++)
      for (i = 0; i < sub_count[num]; i++)
      {
         int a = rg[sub_first[num] + i], b = rg[sub_first[num] + (i + 1) % sub_count[num]];
         double dx, dy;
         if (ea[edge_slot(ea, eb, emask, b, a)] >= 0)
            continue;
         a = w.rep[a]; b = w.rep[b];
         while (w.rep[a] != a) a = w.rep[a];
         while (w.rep[b] != b) b = w.rep[b];
         if (a == b)
            continue;
         dx = w.x[a] - w.x[b]; dy = w.y[a] - w.y[b];
         if (dx * dx + dy * dy > SNAP_SEG * SNAP_SEG)
            continue;
         /* the map's vertex is the one that stays */
         if (b < w.n_map && a >= w.n_map)
            w.rep[a] = b;
         else
            w.rep[b] = a;
      }
   for (i = 0; i < w.n; i++)
   {
      int r = i;
      while (w.rep[r] != r) r = w.rep[r];
      w.rep[i] = r;
   }
   free(ea); free(eb);

   /* second pass: the rings as they now stand, stored as fans */
   sub_xy_n = 0;
   for (num = 0; num < numsubsectors; num++)
   {
      int n, m, first = sub_first[num], count = sub_count[num];
      double cx = 0.0, cy = 0.0;

      sub_first[num] = sub_xy_n / 2;
      sub_count[num] = 0;
      if (count < 3)
         continue;
      fin_room(count + 8);
      n = ring_clean(&w, rg + first, count, fin_ring);
      if (n < 3)
         continue;
      m = ring_join(&w, n);
      for (i = 0; i < m; i++)
      {
         cx += w.x[fin_out[i]];
         cy += w.y[fin_out[i]];
      }
      cx /= m; cy /= m;
      if (sub_xy_n + (m + 2) * 2 > sub_xy_cap)
      {
         sub_xy_cap = (sub_xy_n + (m + 2) * 2) * 2 + 4096;
         sub_xy = (float *)realloc(sub_xy, sizeof(float) * (size_t)sub_xy_cap);
      }
      sub_xy[sub_xy_n++] = (float)cx;
      sub_xy[sub_xy_n++] = (float)cy;
      for (i = 0; i <= m; i++)
      {
         sub_xy[sub_xy_n++] = (float)w.x[fin_out[i % m]];
         sub_xy[sub_xy_n++] = (float)w.y[fin_out[i % m]];
      }
      sub_count[num] = m + 2;
   }

   free(w.x); free(w.y); free(w.rep); free(w.next_fine); free(w.next_edge);
   free(w.head_fine); free(w.head_edge); free(pt_id); free(vid); free(used); free(rg);
   free(raw_xy);   raw_xy = NULL;  raw_n = raw_cap = 0;
   free(fin_ring); free(fin_out); free(fin_cand); free(fin_t);
   fin_ring = fin_out = fin_cand = NULL; fin_t = NULL; fin_cap = 0;
}

/* --- node boxes --------------------------------------------------------
 * A WAD's node boxes hold the segs alone; a leaf reaches further than
 * its segs wherever a partition bounds it, so the walk tests boxes made
 * from the polygons instead. */

static fixed_t *node_box;

static void box_add(fixed_t *box, fixed_t x, fixed_t y)
{
   if (x < box[BOXLEFT])   box[BOXLEFT]   = x;
   if (x > box[BOXRIGHT])  box[BOXRIGHT]  = x;
   if (y < box[BOXBOTTOM]) box[BOXBOTTOM] = y;
   if (y > box[BOXTOP])    box[BOXTOP]    = y;
}

static void box_fill(unsigned child, fixed_t *box, int depth)
{
   int i;
   box[BOXLEFT] = box[BOXBOTTOM] = INT_MAX;
   box[BOXRIGHT] = box[BOXTOP]   = INT_MIN;
   if (child & NF_SUBSECTOR)
   {
      int num = child == 0xffffffffu ? 0 : (int)(child & ~NF_SUBSECTOR);
      const subsector_t *sub;
      const float *xy;
      if (num >= numsubsectors)
         return;
      sub = &subsectors[num];
      xy  = sub_xy + sub_first[num] * 2;
      for (i = 0; i < sub_count[num]; i++)
      {
         box_add(box, (fixed_t)floor(xy[i * 2] - 1.0f) * FRACUNIT, (fixed_t)floor(xy[i * 2 + 1] - 1.0f) * FRACUNIT);
         box_add(box, (fixed_t)ceil(xy[i * 2] + 1.0f) * FRACUNIT,  (fixed_t)ceil(xy[i * 2 + 1] + 1.0f) * FRACUNIT);
      }
      for (i = 0; i < sub->numlines; i++)
      {
         const seg_t *seg = &segs[sub->firstline + i];
         box_add(box, seg->v1->x, seg->v1->y);
         box_add(box, seg->v2->x, seg->v2->y);
      }
      return;
   }
   if ((int)child >= numnodes || depth > 4096)
      return;
   for (i = 0; i < 2; i++)
   {
      fixed_t *b = node_box + (size_t)child * 8 + (size_t)i * 4;
      box_fill(nodes[child].children[i], b, depth + 1);
      if (b[BOXLEFT] <= b[BOXRIGHT])
      {
         box_add(box, b[BOXLEFT], b[BOXBOTTOM]);
         box_add(box, b[BOXRIGHT], b[BOXTOP]);
      }
   }
}

static void sub_leaf(int num, const double *poly, int n)
{
   double a[POLY_MAX * 2], b[POLY_MAX * 2];
   const double *cur = poly;
   double *dst = a;
   const subsector_t *sub = &subsectors[num];
   int i;

   /* the leaf is the region the partitions leave; the subsector's own
    * segs bound it where the partitions did not */
   for (i = 0; i < sub->numlines && n >= 3; i++)
   {
      const seg_t *seg = &segs[sub->firstline + i];
      double x  = seg->v1->x / 65536.0, y = seg->v1->y / 65536.0;
      double dx = seg->v2->x / 65536.0 - x, dy = seg->v2->y / 65536.0 - y;
      double len = sqrt(dx * dx + dy * dy);
      int m;
      if (len < 1.0 / 64.0)
         continue;
      /* a little slack, so a seg lying on the leaf's edge cuts nothing */
      m = poly_clip(cur, n, x + dy / len * 0.01, y - dx / len * 0.01, dx, dy, 1, dst);
      if (m < 3)
         continue;
      n   = m;
      cur = dst;
      dst = (dst == a) ? b : a;
   }
   if (n >= 3)
   {
      /* a corner on one of the leaf's own segs belongs at that seg's
       * end: the node builder put it there, rounded, and where two lines
       * meet at a shallow angle that is well away from where they cross */
      double *p = (cur == a) ? a : b;
      int k;
      if (cur != p)
      {
         memcpy(a, cur, sizeof(double) * 2 * (size_t)n);
         p = a;
      }
      for (k = 0; k < n; k++)
      {
         double best = SNAP_SEG * SNAP_SEG, bx = 0.0, by = 0.0;
         int hit = 0;
         for (i = 0; i < sub->numlines; i++)
         {
            const seg_t *seg = &segs[sub->firstline + i];
            double x1 = seg->v1->x / 65536.0, y1 = seg->v1->y / 65536.0;
            double x2 = seg->v2->x / 65536.0, y2 = seg->v2->y / 65536.0;
            double dx = x2 - x1, dy = y2 - y1, len = sqrt(dx * dx + dy * dy);
            double d1, d2;
            if (len < 1.0 / 64.0)
               continue;
            if (fabs((p[k * 2] - x1) * dy - (p[k * 2 + 1] - y1) * dx) / len > WELD_MAP)
               continue;
            d1 = (p[k * 2] - x1) * (p[k * 2] - x1) + (p[k * 2 + 1] - y1) * (p[k * 2 + 1] - y1);
            d2 = (p[k * 2] - x2) * (p[k * 2] - x2) + (p[k * 2 + 1] - y2) * (p[k * 2 + 1] - y2);
            if (d1 < best) { best = d1; bx = x1; by = y1; hit = 1; }
            if (d2 < best) { best = d2; bx = x2; by = y2; hit = 1; }
         }
         if (hit)
         {
            p[k * 2]     = bx;
            p[k * 2 + 1] = by;
         }
      }
      sub_store(num, p, n);
   }
}

static void sub_split(unsigned child, const double *poly, int n, int depth)
{
   double front[POLY_MAX * 2], back[POLY_MAX * 2];
   const node_t *node;
   double x, y, dx, dy;
   int nf, nb;

   if (n < 3)
      return;
   if (child & NF_SUBSECTOR)
   {
      int num = (int)(child & ~NF_SUBSECTOR);
      if (child == 0xffffffffu)
         num = 0;
      if (num < numsubsectors)
         sub_leaf(num, poly, n);
      return;
   }
   if ((int)child >= numnodes || depth > 512)
      return;
   node = &nodes[child];
   x  = node->x / 65536.0;  y  = node->y / 65536.0;
   dx = node->dx / 65536.0; dy = node->dy / 65536.0;
   nf = poly_clip(poly, n, x, y, dx, dy, 1, front);
   nb = poly_clip(poly, n, x, y, dx, dy, 0, back);
   sub_split(node->children[0], front, nf, depth + 1);
   sub_split(node->children[1], back, nb, depth + 1);
}

void HW_SceneFree(void)
{
   free(sub_xy);       sub_xy = NULL; sub_xy_n = sub_xy_cap = 0;
   free(node_box);     node_box = NULL;
   free(sub_first);    sub_first = NULL;
   free(sub_count);    sub_count = NULL;
   free(sec_stamp);    sec_stamp = NULL;
   free(hw_vis_subs);  hw_vis_subs = NULL;
   free(hw_vis_things); hw_vis_things = NULL;
   vis_things_cap = 0;
}

void HW_SceneLevel(void)
{
   double box[8];
   double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
   int i, nthings = 0;
   thinker_t *th;

   HW_SceneFree();
   sub_first   = (int *)calloc((size_t)numsubsectors + 1, sizeof(int));
   sub_count   = (int *)calloc((size_t)numsubsectors + 1, sizeof(int));
   sec_stamp   = (unsigned *)calloc((size_t)numsectors + 1, sizeof(unsigned));
   hw_vis_subs = (int *)malloc(sizeof(int) * ((size_t)numsubsectors + 1));
   stamp = 0;

   for (i = 0; i < numvertexes; i++)
   {
      double x = vertexes[i].x / 65536.0, y = vertexes[i].y / 65536.0;
      if (x < x0) x0 = x;
      if (x > x1) x1 = x;
      if (y < y0) y0 = y;
      if (y > y1) y1 = y;
   }
   x0 -= 64.0; y0 -= 64.0; x1 += 64.0; y1 += 64.0;
   box[0] = x0; box[1] = y0; box[2] = x1; box[3] = y0;
   box[4] = x1; box[5] = y1; box[6] = x0; box[7] = y1;
   if (numnodes > 0)
      sub_split((unsigned)(numnodes - 1), box, 4, 0);
   else if (numsubsectors > 0)
      sub_leaf(0, box, 4);
   sub_finish();
   if (numnodes > 0)
   {
      fixed_t all[4];
      node_box = (fixed_t *)malloc(sizeof(fixed_t) * 8 * (size_t)numnodes);
      box_fill((unsigned)(numnodes - 1), all, 0);
   }

   /* room for the things in view: what the level starts with and a good
    * deal more, grown only at a load */
   for (th = thinkercap.next; th != &thinkercap; th = th->next)
      nthings++;
   vis_things_cap = nthings * 2 + 4096;
   hw_vis_things  = (struct mobj_s **)malloc(sizeof(*hw_vis_things) * (size_t)vis_things_cap);
}

/* --- the angle clipper ------------------------------------------------- */

#define CLIP_MAX 2048
static unsigned clip_lo[CLIP_MAX], clip_hi[CLIP_MAX];
static int clip_n;

static void clip_add1(unsigned lo, unsigned hi)
{
   int i = 0, j;
   /* first range that ends at or after lo - 1 */
   while (i < clip_n && clip_hi[i] < lo && lo - clip_hi[i] > 1)
      i++;
   j = i;
   while (j < clip_n && (clip_lo[j] <= hi || clip_lo[j] - hi <= 1))
   {
      if (clip_lo[j] < lo) lo = clip_lo[j];
      if (clip_hi[j] > hi) hi = clip_hi[j];
      j++;
   }
   if (j == i)
   {
      if (clip_n == CLIP_MAX)
         return;
      memmove(clip_lo + i + 1, clip_lo + i, sizeof(unsigned) * (size_t)(clip_n - i));
      memmove(clip_hi + i + 1, clip_hi + i, sizeof(unsigned) * (size_t)(clip_n - i));
      clip_n++;
   }
   else if (j > i + 1)
   {
      memmove(clip_lo + i + 1, clip_lo + j, sizeof(unsigned) * (size_t)(clip_n - j));
      memmove(clip_hi + i + 1, clip_hi + j, sizeof(unsigned) * (size_t)(clip_n - j));
      clip_n -= j - i - 1;
   }
   clip_lo[i] = lo;
   clip_hi[i] = hi;
}

static int clip_vis1(unsigned lo, unsigned hi)
{
   int a = 0, b = clip_n - 1;
   while (a <= b)
   {
      int m = (a + b) / 2;
      if (clip_hi[m] < lo)
         a = m + 1;
      else if (clip_lo[m] > lo)
         b = m - 1;
      else
         return clip_hi[m] < hi;
   }
   return 1;
}

/* [from, to] counter-clockwise; from > to wraps through 0 */
static void clip_add(unsigned from, unsigned to)
{
   if (from > to)
   {
      clip_add1(from, 0xffffffffu);
      clip_add1(0, to);
   }
   else
      clip_add1(from, to);
}

static int clip_visible(unsigned from, unsigned to)
{
   if (from > to)
      return clip_vis1(from, 0xffffffffu) || clip_vis1(0, to);
   return clip_vis1(from, to);
}

static unsigned hw_angle(fixed_t x, fixed_t y)
{
   double a = atan2((double)y - (double)viewy, (double)x - (double)viewx);
   if (a < 0.0)
      a += 2.0 * M_PI;
   return (unsigned)(a * (4294967296.0 / (2.0 * M_PI)));
}

/* --- what is in view --------------------------------------------------- */

static int hw_closed(const seg_t *seg)
{
   const sector_t *f = seg->frontsector, *b = seg->backsector;
   if (!b)
      return 1;
   if (f->floor_slope || f->ceiling_slope || b->floor_slope || b->ceiling_slope)
      return 0;
   if (b->ffloors || f->ffloors)
      return 0;
   if (b->ceilingheight <= b->floorheight)
      return 1;
   if (b->ceilingheight <= f->floorheight || b->floorheight >= f->ceilingheight)
   {
      /* shut, unless it is sky above sky */
      if (b->ceilingpic == skyflatnum && f->ceilingpic == skyflatnum)
         return 0;
      return 1;
   }
   return 0;
}

/* a seg of a subsector in view: seen from its front and not hidden, its
 * line goes on the automap, as a wall the software renderer draws does;
 * shut, it hides what is behind it */
static void hw_seg_clip(const seg_t *seg)
{
   unsigned a1, a2;
   if (seg->miniseg || !seg->linedef)
      return;
   a1 = hw_angle(seg->v1->x, seg->v1->y);
   a2 = hw_angle(seg->v2->x, seg->v2->y);
   /* faces the view when v1 is to the left of v2 */
   if (a1 - a2 >= 0x80000000u)
      return;
   if (!hw_scene_skybox && !(seg->linedef->flags & ML_MAPPED) && clip_visible(a2, a1))
      seg->linedef->flags |= ML_MAPPED;
   if (hw_closed(seg))
      clip_add(a2, a1);
}

static void hw_visit(int num)
{
   const subsector_t *sub = &subsectors[num];
   int secnum = (int)(sub->sector - sectors);
   int i;
   const polyobj_t *po;

   hw_vis_subs[hw_num_vis_subs++] = num;
   if (sec_stamp[secnum] != stamp)
   {
      mobj_t *mo;
      sec_stamp[secnum] = stamp;
      if (!sky_found && sub->sector->ceilingpic == skyflatnum)
      {
         sky_found    = 1;
         sky_box      = sub->sector->skybox;
         sky_transfer = (sub->sector->sky & PL_SKYFLAT) ? sub->sector->sky : 0;
      }
      for (mo = sub->sector->thinglist; mo; mo = mo->snext)
         if (hw_num_vis_things < vis_things_cap)
            hw_vis_things[hw_num_vis_things++] = mo;
   }
   for (po = sub->poly; po; po = po->subnext)
      for (i = 0; i < po->numsegs; i++)
         hw_seg_clip(po->segs[i]);
   for (i = 0; i < sub->numlines; i++)
      hw_seg_clip(&segs[sub->firstline + i]);
}

static int hw_box_visible(const fixed_t *bspcoord)
{
   static const int checkcoord[12][4] =
   {
      {3,0,2,1}, {3,0,2,0}, {3,1,2,0}, {0,0,0,0},
      {2,0,2,1}, {0,0,0,0}, {3,1,3,0}, {0,0,0,0},
      {2,0,3,1}, {2,1,3,1}, {2,1,3,0}, {0,0,0,0}
   };
   int boxpos;
   const int *check;
   unsigned a1, a2;

   boxpos = (viewx <= bspcoord[BOXLEFT] ? 0 : viewx < bspcoord[BOXRIGHT] ? 1 : 2) +
            (viewy >= bspcoord[BOXTOP] ? 0 : viewy > bspcoord[BOXBOTTOM] ? 4 : 8);
   if (boxpos == 5)
      return 1;
   check = checkcoord[boxpos];
   a1 = hw_angle(bspcoord[check[0]], bspcoord[check[1]]);
   a2 = hw_angle(bspcoord[check[2]], bspcoord[check[3]]);
   return clip_visible(a2, a1);
}

static void hw_walk(unsigned bspnum)
{
   while (!(bspnum & NF_SUBSECTOR))
   {
      const node_t *node;
      int side;
      if ((int)bspnum >= numnodes)
         return;
      node = &nodes[bspnum];
      side = R_PointOnSide(viewx, viewy, node);
      hw_walk(node->children[side]);
      if (!hw_box_visible(node_box + (size_t)bspnum * 8 + (size_t)(side ^ 1) * 4))
         return;
      bspnum = node->children[side ^ 1];
   }
   hw_visit(bspnum == 0xffffffffu ? 0 : (int)(bspnum & ~NF_SUBSECTOR));
}

void HW_SceneCollect(void)
{
   double p = fabs(hw_view.pitch);
   double den = cos(p) - hw_view.tan_v * sin(p);

   hw_num_vis_subs   = 0;
   hw_num_vis_things = 0;
   sky_transfer = 0;
   sky_found    = 0;
   sky_box      = -1;
   clip_n = 0;
   if (!sub_first || !numsubsectors)
      return;
   stamp++;
   /* everything outside the horizontal extent of the view is shut */
   if (den > 0.05)
   {
      double half = atan(hw_view.tan_h / den) + 0.035;
      if (half < M_PI * 0.98)
      {
         unsigned va = (unsigned)viewangle;
         unsigned h  = (unsigned)(half * (4294967296.0 / (2.0 * M_PI)));
         clip_add(va + h, va - h);
      }
   }
   if (numnodes > 0)
      hw_walk((unsigned)(numnodes - 1));
   else
      hw_visit(0);
}

int HW_SceneSkyCamera(fixed_t *x, fixed_t *y, fixed_t *z, unsigned *angle)
{
   if (!sky_found)
      return 0;
   if (sky_box >= 0 && sky_box < numskyboxes && skyboxes)
   {
      *x = skyboxes[sky_box].x; *y = skyboxes[sky_box].y; *z = skyboxes[sky_box].z;
      *angle = (unsigned)skyboxes[sky_box].angle;
      return 1;
   }
   if (skyview.active)
   {
      *x = skyview.x; *y = skyview.y; *z = skyview.z;
      *angle = (unsigned)skyview.angle;
      return 1;
   }
   return 0;
}

/* --- emission ---------------------------------------------------------- */

static void hw_put(hw_vertex_t *v, float x, float y, float z, float tu, float tv,
      int light, int bright, int alpha)
{
   unsigned char c = 255;
   if (light < 0)   light = 0;
   if (light > 255) light = 255;
   if (hw_view.fullbright)
      bright = 255;
   if (hw_view.bake && !bright)
   {
      float d = (x - hw_view.x) * hw_view.fx + (y - hw_view.y) * hw_view.fy;
      c = (unsigned char)(255.0f * HW_LightFactor(light, d));
   }
   v->x = x; v->y = y; v->z = z;
   v->u = tu; v->v = tv;
   v->r = (unsigned char)((c * hw_view.cm[0] + 127) / 255);
   v->g = (unsigned char)((c * hw_view.cm[1] + 127) / 255);
   v->b = (unsigned char)((c * hw_view.cm[2] + 127) / 255);
   v->a = (unsigned char)alpha;
   v->light  = (unsigned char)light;
   v->bright = (unsigned char)bright;
   v->pad0 = v->pad1 = 0;
}

typedef struct hw_wallpos
{
   float x1, y1, x2, y2;
   float u1, u2;      /* texels along the wall */
   float dist;
} hw_wallpos_t;

/* a wall piece between two heights at each end; anchor is the height
 * the texture's first row sits at */
static void hw_wall(hw_ctx_t *c, const hw_wallpos_t *w, int tex, int state,
      float zt1, float zb1, float zt2, float zb2, float anchor,
      int light, int alpha)
{
   unsigned ref;
   float tw, th;
   hw_vertex_t *v;

   if (tex <= 0 || tex >= numtextures)
      return;
   if (zt1 <= zb1 && zt2 <= zb2)
      return;
   if (zt1 < zb1) zt1 = zb1;
   if (zt2 < zb2) zt2 = zb2;
   ref = HW_TEXREF(HW_TK_WALL, tex);
   HW_TexSize(ref, &tw, &th);
   v = HW_Alloc(c, ref, state, c->view, 4, w->dist);
   if (!v)
      return;
   hw_put(v + 0, w->x1, w->y1, zt1, w->u1 / tw, (anchor - zt1) / th, light, 0, alpha);
   hw_put(v + 1, w->x1, w->y1, zb1, w->u1 / tw, (anchor - zb1) / th, light, 0, alpha);
   hw_put(v + 2, w->x2, w->y2, zb2, w->u2 / tw, (anchor - zb2) / th, light, 0, alpha);
   hw_put(v + 3, w->x2, w->y2, zt2, w->u2 / tw, (anchor - zt2) / th, light, 0, alpha);
   /* brightmapped texels again, on top, at full brightness */
   if ((state == HW_ST_OPAQUE || state == HW_ST_MASKED) && U_BrightmaskForTexture(tex))
   {
      v = HW_Alloc(c, HW_TEXREF(HW_TK_WALLBRIGHT, tex), HW_ST_TRANS, c->view, 4, w->dist);
      if (!v)
         return;
      hw_put(v + 0, w->x1, w->y1, zt1, w->u1 / tw, (anchor - zt1) / th, 255, 255, 255);
      hw_put(v + 1, w->x1, w->y1, zb1, w->u1 / tw, (anchor - zb1) / th, 255, 255, 255);
      hw_put(v + 2, w->x2, w->y2, zb2, w->u2 / tw, (anchor - zb2) / th, 255, 255, 255);
      hw_put(v + 3, w->x2, w->y2, zt2, w->u2 / tw, (anchor - zt2) / th, 255, 255, 255);
   }
}

static float hw_min(float a, float b) { return a < b ? a : b; }
static float hw_max(float a, float b) { return a > b ? a : b; }

static void hw_seg(hw_ctx_t *c, const seg_t *seg, const sector_t *front)
{
   sector_t tempsec;
   const sector_t *back;
   const side_t *side = seg->sidedef;
   const line_t *line = seg->linedef;
   hw_wallpos_t w;
   float dx, dy, len, mx, my;
   float fc1, fc2, ff1, ff2;
   float rowoff;
   int light;

   if (seg->miniseg || !line || !side)
      return;
   w.x1 = HW_F(seg->v1->x); w.y1 = HW_F(seg->v1->y);
   w.x2 = HW_F(seg->v2->x); w.y2 = HW_F(seg->v2->y);
   dx = w.x2 - w.x1; dy = w.y2 - w.y1;
   /* seen from behind */
   if ((hw_view.x - w.x1) * dy - (hw_view.y - w.y1) * dx <= 0.0f)
      return;
   len = (float)sqrt(dx * dx + dy * dy);
   w.u1 = HW_F(seg->offset) + HW_F(side->textureoffset);
   w.u2 = w.u1 + len;
   mx = (w.x1 + w.x2) * 0.5f - hw_view.x;
   my = (w.y1 + w.y2) * 0.5f - hw_view.y;
   w.dist = mx * hw_view.fx + my * hw_view.fy;
   rowoff = HW_F(side->rowoffset);

   light = front->lightlevel + (hw_view.extralight << 4);
   if (seg->v1->y == seg->v2->y)
      light -= 16;
   else if (seg->v1->x == seg->v2->x)
      light += 16;

   fc1 = HW_F(P_CeilingZAtPoint(front, seg->v1->x, seg->v1->y));
   fc2 = HW_F(P_CeilingZAtPoint(front, seg->v2->x, seg->v2->y));
   ff1 = HW_F(P_FloorZAtPoint(front, seg->v1->x, seg->v1->y));
   ff2 = HW_F(P_FloorZAtPoint(front, seg->v2->x, seg->v2->y));

   if (!seg->backsector)
   {
      int tex = texturetranslation[side->midtexture];
      float anchor;
      if (tex <= 0 || tex >= numtextures)
         return;
      if (line->flags & ML_DONTPEGBOTTOM)
         anchor = HW_F(front->floorheight) + HW_F(textureheight[tex]);
      else
         anchor = HW_F(front->ceilingheight);
      hw_wall(c, &w, tex, HW_ST_OPAQUE, fc1, ff1, fc2, ff2, anchor + rowoff, light, 255);
      return;
   }

   back = R_FakeFlat(seg->backsector, &tempsec, NULL, NULL, TRUE);
   {
      float bc1 = HW_F(P_CeilingZAtPoint(back, seg->v1->x, seg->v1->y));
      float bc2 = HW_F(P_CeilingZAtPoint(back, seg->v2->x, seg->v2->y));
      float bf1 = HW_F(P_FloorZAtPoint(back, seg->v1->x, seg->v1->y));
      float bf2 = HW_F(P_FloorZAtPoint(back, seg->v2->x, seg->v2->y));
      int sky_both = front->ceilingpic == skyflatnum && back->ceilingpic == skyflatnum;
      int tex;

      /* upper */
      tex = texturetranslation[side->toptexture];
      if (!sky_both && (bc1 < fc1 || bc2 < fc2) && tex > 0 && tex < numtextures)
      {
         float anchor;
         if (line->flags & ML_DONTPEGTOP)
            anchor = HW_F(front->ceilingheight);
         else
            anchor = HW_F(back->ceilingheight) + HW_F(textureheight[tex]);
         hw_wall(c, &w, tex, HW_ST_OPAQUE, fc1, hw_max(bc1, ff1), fc2, hw_max(bc2, ff2),
               anchor + rowoff, light, 255);
      }
      /* lower */
      tex = texturetranslation[side->bottomtexture];
      if ((bf1 > ff1 || bf2 > ff2) && tex > 0 && tex < numtextures)
      {
         float anchor;
         if (line->flags & ML_DONTPEGBOTTOM)
            anchor = HW_F(front->ceilingheight);
         else
            anchor = HW_F(back->floorheight);
         hw_wall(c, &w, tex, HW_ST_OPAQUE, hw_min(bf1, fc1), ff1, hw_min(bf2, fc2), ff2,
               anchor + rowoff, light, 255);
      }
      /* the two-sided middle: once, not tiled, in the opening */
      tex = texturetranslation[side->midtexture];
      if (tex > 0 && tex < numtextures)
      {
         float th = HW_F(textureheight[tex]);
         float ot1 = hw_min(fc1, bc1), ot2 = hw_min(fc2, bc2);
         float ob1 = hw_max(ff1, bf1), ob2 = hw_max(ff2, bf2);
         float anchor;
         int state = HW_ST_MASKED, alpha = 255;
         if (line->flags & ML_DONTPEGBOTTOM)
            anchor = hw_max(HW_F(front->floorheight), HW_F(back->floorheight)) + th;
         else
            anchor = hw_min(HW_F(front->ceilingheight), HW_F(back->ceilingheight));
         anchor += rowoff;
         if (line->translucent)
         {
            state = line->translucent == 2 ? HW_ST_ADD : HW_ST_TRANS;
            alpha = line->alpha ? line->alpha * 255 / 32 : 168;
            if (alpha > 255)
               alpha = 255;
         }
         hw_wall(c, &w, tex, state,
               hw_min(ot1, anchor), hw_max(ob1, anchor - th),
               hw_min(ot2, anchor), hw_max(ob2, anchor - th),
               anchor, light, alpha);
      }
      /* the sides of the back sector's 3D floors */
      if (seg->backsector->ffloors)
      {
         const ffloor_t *ff;
         for (ff = seg->backsector->ffloors; ff; ff = ff->next)
         {
            const ffloor_t *mine;
            const side_t *cs;
            float top, bot;
            int ftex, fstate = HW_ST_OPAQUE;
            for (mine = seg->frontsector->ffloors; mine; mine = mine->next)
               if (mine->model == ff->model)
                  break;
            if (mine || !ff->controlline || ff->controlline->sidenum[0] < 0)
               continue;
            cs   = &sides[ff->controlline->sidenum[0]];
            ftex = texturetranslation[cs->midtexture];
            top  = HW_F(ff->model->ceilingheight);
            bot  = HW_F(ff->model->floorheight);
            if (ff->alpha < 255 || ff->type == FFLOOR_SWIMMABLE)
               fstate = HW_ST_TRANS;
            hw_wall(c, &w, ftex, fstate,
                  hw_min(top, hw_min(fc1, bc1)), hw_max(bot, hw_max(ff1, bf1)),
                  hw_min(top, hw_min(fc2, bc2)), hw_max(bot, hw_max(ff2, bf2)),
                  top + HW_F(cs->rowoffset), ff->model->lightlevel + (hw_view.extralight << 4),
                  fstate == HW_ST_TRANS ? (ff->alpha < 255 ? ff->alpha : 128) : 255);
         }
      }
   }
}

/* a subsector's polygon at a plane's height */
static void hw_plane(hw_ctx_t *c, int num, const sector_t *sec, int ceiling,
      int pic, int light, fixed_t xoffs, fixed_t yoffs, int state, int alpha)
{
   int n = sub_count[num], i;
   const float *xy = sub_xy + sub_first[num] * 2;
   const secplane_t *slope = ceiling ? sec->ceiling_slope : sec->floor_slope;
   float h = HW_F(ceiling ? sec->ceilingheight : sec->floorheight);
   float tw, th, ox = HW_F(xoffs), oy = HW_F(yoffs);
   unsigned ref;
   hw_vertex_t *v;

   if (n < 3 || pic == skyflatnum || (pic & PL_SKYFLAT))
      return;
   if (!slope)
   {
      if (ceiling ? hw_view.z >= h : hw_view.z <= h)
         return;
   }
   pic = flattranslation[pic];
   ref = HW_TEXREF(HW_TK_FLAT, pic);
   HW_TexSize(ref, &tw, &th);
   v = HW_Alloc(c, ref, state, c->view, (unsigned)n,
         (xy[0] - hw_view.x) * hw_view.fx + (xy[1] - hw_view.y) * hw_view.fy);
   if (!v)
      return;
   for (i = 0; i < n; i++)
   {
      float x = xy[i * 2], y = xy[i * 2 + 1], z = h;
      if (slope)
         z = HW_F(P_PlaneZatPoint(slope, (fixed_t)(x * 65536.0f), (fixed_t)(y * 65536.0f)));
      hw_put(v + i, x, y, z, (x + ox) / tw, (-y + oy) / th, light, 0, alpha);
   }
   if (state == HW_ST_OPAQUE && pic < numflats && U_BrightmaskForFlat(pic))
   {
      hw_vertex_t *b = HW_Alloc(c, HW_TEXREF(HW_TK_FLATBRIGHT, pic), HW_ST_TRANS, c->view, (unsigned)n,
            (xy[0] - hw_view.x) * hw_view.fx + (xy[1] - hw_view.y) * hw_view.fy);
      if (!b)
         return;
      for (i = 0; i < n; i++)
      {
         b[i] = v[i];
         b[i].light = 255;
         b[i].bright = 255;
         b[i].r = hw_view.cm[0]; b[i].g = hw_view.cm[1]; b[i].b = hw_view.cm[2];
      }
   }
}

void HW_SceneSubsectors(hw_ctx_t *c, int first, int last, int step)
{
   int k, i;

   for (k = first; k < last; k += step)
   {
      int num = hw_vis_subs[k];
      const subsector_t *sub = &subsectors[num];
      sector_t tempsec;
      int floorlight, ceilinglight;
      const sector_t *front = R_FakeFlat(sub->sector, &tempsec, &floorlight, &ceilinglight, FALSE);
      const polyobj_t *po;
      const ffloor_t *ff;
      int ex = hw_view.extralight << 4;

      hw_plane(c, num, front, 0, front->floorpic, floorlight + ex,
            front->floor_xoffs, front->floor_yoffs, HW_ST_OPAQUE, 255);
      hw_plane(c, num, front, 1, front->ceilingpic, ceilinglight + ex,
            front->ceiling_xoffs, front->ceiling_yoffs, HW_ST_OPAQUE, 255);

      for (ff = sub->sector->ffloors; ff; ff = ff->next)
      {
         sector_t slab;
         int st = (ff->alpha < 255 || ff->type == FFLOOR_SWIMMABLE) ? HW_ST_TRANS : HW_ST_OPAQUE;
         int al = st == HW_ST_TRANS ? (ff->alpha < 255 ? ff->alpha : 128) : 255;
         /* the slab's top is a floor seen from above, its bottom a
          * ceiling seen from below */
         slab = *ff->model;
         slab.floorheight = ff->model->ceilingheight;
         slab.floor_slope = ff->model->ceiling_slope;
         hw_plane(c, num, &slab, 0, ff->model->ceilingpic, sub->sector->lightlevel + ex,
               ff->model->ceiling_xoffs, ff->model->ceiling_yoffs, st, al);
         slab.ceilingheight = ff->model->floorheight;
         slab.ceiling_slope = ff->model->floor_slope;
         hw_plane(c, num, &slab, 1, ff->model->floorpic, ff->model->lightlevel + ex,
               ff->model->floor_xoffs, ff->model->floor_yoffs, st, al);
      }

      for (po = sub->poly; po; po = po->subnext)
         for (i = 0; i < po->numsegs; i++)
            hw_seg(c, po->segs[i], front);
      for (i = 0; i < sub->numlines; i++)
         hw_seg(c, &segs[sub->firstline + i], front);
   }
}

/* --- things ------------------------------------------------------------ */

void HW_SceneThings(hw_ctx_t *c)
{
   int k;
   fixed_t frac = (paused || (menuactive && !demoplayback)) ? FRACUNIT : tic_vars.frac;

   for (k = 0; k < hw_num_vis_things; k++)
   {
      const mobj_t *thing = hw_vis_things[k];
      const spritedef_t *sprdef;
      const spriteframe_t *sprframe;
      const hw_texinfo_t *ti;
      fixed_t fx, fy, fz;
      float x, y, z, dist, scale = 1.0f, left, u0 = 0.0f, u1 = 1.0f;
      float x0, y0, x1, y1, zt, zb;
      int lump, flip, frame, light, bright, state = HW_ST_MASKED, alpha = 255;
      unsigned char shade = 255;
      hw_vertex_t *v;
      int i;

      if (raven && (thing->flags2 & MF2_DONTDRAW))
         continue;
      if (thing->sprite == SPR_TNT1 || (unsigned)thing->sprite >= (unsigned)numsprites)
         continue;
      if (movement_smooth)
      {
         fx = thing->PrevX + FixedMul(frac, thing->x - thing->PrevX);
         fy = thing->PrevY + FixedMul(frac, thing->y - thing->PrevY);
         fz = thing->PrevZ + FixedMul(frac, thing->z - thing->PrevZ);
      }
      else
      {
         fx = thing->x; fy = thing->y; fz = thing->z;
      }
      x = HW_F(fx); y = HW_F(fy); z = HW_F(fz);
      dist = (x - hw_view.x) * hw_view.fx + (y - hw_view.y) * hw_view.fy;
      if (dist < 4.0f)
         continue;
      sprdef = &sprites[thing->sprite];
      frame  = thing->frame & FF_FRAMEMASK;
      if (!sprdef->spriteframes || frame >= sprdef->numframes)
         continue;
      sprframe = &sprdef->spriteframes[frame];
      if (sprframe->rotate)
      {
         angle_t ang = R_PointToAngle(fx, fy);
         unsigned rot = (ang - thing->angle + (unsigned)(ANG45 / 2) * 9) >> 29;
         lump = sprframe->lump[rot];
         flip = sprframe->flip[rot];
      }
      else
      {
         lump = sprframe->lump[0];
         flip = sprframe->flip[0];
      }
      if (lump < 0)
         continue;
      ti = HW_TexLumpXlat(lump + firstspritelump, HW_ThingXlat(thing));
      if (!ti)
         continue;
      if (thing->info && thing->info->spritescale > 0 && thing->info->spritescale != FRACUNIT)
         scale = HW_F(thing->info->spritescale);

      left = flip ? -(float)(ti->w - ti->left) : -(float)ti->left;
      if (flip) { u0 = 1.0f; u1 = 0.0f; }
      x0 = x + hw_view.rx * left * scale;
      y0 = y + hw_view.ry * left * scale;
      x1 = x + hw_view.rx * (left + ti->w) * scale;
      y1 = y + hw_view.ry * (left + ti->w) * scale;
      zt = z + ti->top * scale;
      zb = zt - ti->h * scale;

      light  = thing->subsector->sector->lightlevel + (hw_view.extralight << 4);
      /* a dynamic light reaching the thing raises the whole sprite */
      if (R_DynLightsActive())
         light += R_DynLightBoost(fx >> FRACBITS, fy >> FRACBITS,
               (fz + (thing->height >> 1)) >> FRACBITS);
      bright = (thing->frame & FF_FULLBRIGHT) ? 255 : 0;
      if (raven && (thing->flags & (MF_SHADOW | MF_ALTSHADOW)))
      {
         /* Heretic's ghosts and Hexen's smoke: see-through, not fuzzed */
         state = HW_ST_TRANS; alpha = (thing->flags & MF_ALTSHADOW) ? 96 : 144;
      }
      else if (!raven && (thing->flags & MF_SHADOW))
      {
         state = HW_ST_TRANS; alpha = 96; shade = 0; bright = 255;
      }
      else if (thing->info && thing->info->render_style)
      {
         /* DECORATE RenderStyle: 1 translucent, 2 additive, weight 0..32 */
         state = thing->info->render_style == 2 ? HW_ST_ADD : HW_ST_TRANS;
         alpha = thing->info->render_alpha * 255 / 32;
         if (alpha > 255) alpha = 255;
         if (alpha < 0)   alpha = 0;
      }
      else if (thing->flags & MF_TRANSLUCENT)
      {
         state = HW_ST_TRANS; alpha = 168;
      }

      v = HW_Alloc(c, HW_TEXREF(HW_TK_HANDLE, ti->handle), state, c->view, 4, dist);
      if (!v)
         continue;
      hw_put(v + 0, x0, y0, zt, u0, 0.0f, light, bright, alpha);
      hw_put(v + 1, x0, y0, zb, u0, 1.0f, light, bright, alpha);
      hw_put(v + 2, x1, y1, zb, u1, 1.0f, light, bright, alpha);
      hw_put(v + 3, x1, y1, zt, u1, 0.0f, light, bright, alpha);
      if (!shade)
         for (i = 0; i < 4; i++)
            v[i].r = v[i].g = v[i].b = 0;
      else if (state == HW_ST_MASKED && !bright && U_BrightmaskForSprite(lump))
      {
         const hw_texinfo_t *bi = HW_TexLumpBright(lump + firstspritelump);
         hw_vertex_t *b = bi ? HW_Alloc(c, HW_TEXREF(HW_TK_HANDLE, bi->handle), HW_ST_TRANS, c->view, 4, dist) : NULL;
         if (b)
            for (i = 0; i < 4; i++)
            {
               b[i] = v[i];
               b[i].light = 255;
               b[i].bright = 255;
               b[i].r = hw_view.cm[0]; b[i].g = hw_view.cm[1]; b[i].b = hw_view.cm[2];
            }
      }
   }
}

/* --- wall decals -------------------------------------------------------- */

void HW_SceneDecals(hw_ctx_t *c)
{
   int i, n;

   if (!wall_decals_enabled)
      return;
   n = R_DecalListCount();
   for (i = 0; i < n; i++)
   {
      const placed_decal_t *pd = R_DecalListEntry(i);
      const decaldef_t *def;
      const line_t *l;
      const sector_t *sec;
      float x1, y1, dx, dy, len, nx, ny, w, h, cx, cy, cz, dist;
      float u0 = 0.0f, u1 = 1.0f, v0 = 0.0f, v1 = 1.0f, tw, th;
      unsigned ref;
      int state, alpha, light, bright, k;
      hw_vertex_t *v;

      if (!pd || pd->line < 0 || pd->line >= numlines)
         continue;
      def = U_DecalDef(pd->decal);
      if (!def || def->texnum < 0)
         continue;
      l  = &lines[pd->line];
      x1 = HW_F(l->v1->x); y1 = HW_F(l->v1->y);
      dx = HW_F(l->dx);    dy = HW_F(l->dy);
      len = (float)sqrt(dx * dx + dy * dy);
      if (len < 1.0f)
         continue;
      dx /= len; dy /= len;
      /* the side it is on faces its normal: front is the line's right */
      nx = pd->side ? -dy : dy;
      ny = pd->side ? dx : -dx;
      cx = x1 + dx * HW_F(pd->offset);
      cy = y1 + dy * HW_F(pd->offset);
      cz = HW_F(pd->z);
      if ((hw_view.x - cx) * nx + (hw_view.y - cy) * ny <= 0.0f)
         continue;
      dist = (cx - hw_view.x) * hw_view.fx + (cy - hw_view.y) * hw_view.fy;
      if (dist < 1.0f)
         continue;
      if (def->pic_is_patch)
      {
         const hw_texinfo_t *ti = HW_TexLump(def->texnum);
         if (!ti)
            continue;
         ref = HW_TEXREF(HW_TK_HANDLE, ti->handle);
         tw = ti->w; th = ti->h;
      }
      else
      {
         ref = HW_TEXREF(HW_TK_WALL, def->texnum);
         HW_TexSize(ref, &tw, &th);
      }
      w = tw * HW_F(def->xscale);
      h = th * HW_F(def->yscale);
      if (pd->flags & DECAL_FLIPX) { u0 = 1.0f; u1 = 0.0f; }
      if (pd->flags & DECAL_FLIPY) { v0 = 1.0f; v1 = 0.0f; }
      /* seen from its side a wall runs right to left along the line */
      if (!pd->side) { float t = u0; u0 = u1; u1 = t; }
      state = (pd->flags & DECAL_ADD) ? HW_ST_ADD : HW_ST_TRANS;
      alpha = (int)(HW_F(def->alpha) * 255.0f);
      if (alpha > 255) alpha = 255;
      if (alpha < 0)   alpha = 0;
      sec = pd->side && l->backsector ? l->backsector : l->frontsector;
      light  = (sec ? sec->lightlevel : 255) + (hw_view.extralight << 4);
      bright = (pd->flags & DECAL_FULLBRIGHT) ? 255 : 0;
      /* a hair off the wall, towards the eye */
      cx += nx * 0.2f;
      cy += ny * 0.2f;
      v = HW_Alloc(c, ref, state, c->view, 4, dist);
      if (!v)
         return;
      hw_put(v + 0, cx - dx * w * 0.5f, cy - dy * w * 0.5f, cz + h * 0.5f, u0, v0, light, bright, alpha);
      hw_put(v + 1, cx - dx * w * 0.5f, cy - dy * w * 0.5f, cz - h * 0.5f, u0, v1, light, bright, alpha);
      hw_put(v + 2, cx + dx * w * 0.5f, cy + dy * w * 0.5f, cz - h * 0.5f, u1, v1, light, bright, alpha);
      hw_put(v + 3, cx + dx * w * 0.5f, cy + dy * w * 0.5f, cz + h * 0.5f, u1, v0, light, bright, alpha);
      if (def->has_shade)
         for (k = 0; k < 4; k++)
         {
            v[k].r = (unsigned char)(v[k].r * def->shade_r / 255);
            v[k].g = (unsigned char)(v[k].g * def->shade_g / 255);
            v[k].b = (unsigned char)(v[k].b * def->shade_b / 255);
         }
   }
}

/* --- the sky, behind everything ---------------------------------------- */

#define SKY_COLS 64

void HW_SceneSky(hw_ctx_t *c, float vx, float vy, float vw, float vh)
{
   /* as the software sky: through the animation table only when ZDoom
    * ANIMDEFS is what animates it */
   int tex = U_ZAnimPresent ? texturetranslation[skytexture] : skytexture;
   unsigned ref;
   float tw, th, mid, shift, v_top, v_bot, aoff = 0.0f, dir = 1.0f;
   int i;

   mid = HW_F(skytexturemid);
   if (sky_transfer & PL_SKYFLAT)
   {
      /* a transferred sky: the line's upper texture, turned by its
       * offsets, mirrored unless the line is a 272 */
      int linenum = (int)(sky_transfer & ~PL_SKYFLAT);
      if (linenum >= 0 && linenum < numlines && lines[linenum].sidenum[0] >= 0)
      {
         const line_t *l = &lines[linenum];
         const side_t *s = &sides[l->sidenum[0]];
         tex  = texturetranslation[s->toptexture];
         mid  = HW_F(s->rowoffset) - 28.0f;
         aoff = (float)((double)(unsigned)s->textureoffset * (2.0 * M_PI / 4294967296.0));
         if (l->special != 272)
            dir = -1.0f;
      }
   }
   else if (hexen)
      aoff = (float)((double)(unsigned)Sky1ColumnOffset * (2.0 * M_PI / 4294967296.0));
   if (tex <= 0 || tex >= numtextures)
      return;
   ref = HW_TEXREF(HW_TK_WALL, tex);
   HW_TexSize(ref, &tw, &th);
   /* the software sky is a wall at a fixed scale that the look shifts */
   shift = (float)tan(hw_view.pitch) * 100.0f / hw_view.tan_v;
   v_top = (mid - 100.0f - shift) / th;
   v_bot = (mid + 100.0f - shift) / th;
   for (i = 0; i < SKY_COLS; i++)
   {
      float s0 = (float)i / SKY_COLS, s1 = (float)(i + 1) / SKY_COLS;
      float a0 = hw_view.yaw + aoff + (float)atan((1.0f - 2.0f * s0) * hw_view.tan_h);
      float a1 = hw_view.yaw + aoff + (float)atan((1.0f - 2.0f * s1) * hw_view.tan_h);
      float u0 = dir * a0 * (float)(1024.0 / (2.0 * M_PI)) / tw;
      float u1 = dir * a1 * (float)(1024.0 / (2.0 * M_PI)) / tw;
      hw_vertex_t *v = HW_Alloc(c, ref, HW_ST_SKYBG, HW_VIEW_2D, 4, c->seq);
      if (!v)
         return;
      c->seq += 1.0f;
      hw_put(v + 0, vx + vw * s0, vy,      0.0f, u0, v_top, 255, 255, 255);
      hw_put(v + 1, vx + vw * s0, vy + vh, 0.0f, u0, v_bot, 255, 255, 255);
      hw_put(v + 2, vx + vw * s1, vy + vh, 0.0f, u1, v_bot, 255, 255, 255);
      hw_put(v + 3, vx + vw * s1, vy,      0.0f, u1, v_top, 255, 255, 255);
   }
}

/* --- the weapon -------------------------------------------------------- */

void HW_ScenePSprites(hw_ctx_t *c, float vx, float vy, float vw, float vh)
{
   const player_t *pl = viewplayer;
   int i, light;
   float k, sxs, sys;

   if (!pl || !pl->mo)
      return;
   light = pl->mo->subsector->sector->lightlevel + (hw_view.extralight << 4);
   /* 320x200 over the 4:3 part of the view */
   k   = 2.0f * HW_F(focallength) / (float)(viewwidth > 0 ? viewwidth : 1);
   if (k > 1.0f || k <= 0.0f)
      k = 1.0f;
   sxs = vw * k / 320.0f;
   sys = vw * ((float)SCREENHEIGHT / (float)SCREENWIDTH) * ((float)SCREENWIDTH / (float)(viewwidth > 0 ? viewwidth : 1)) / 200.0f;
   (void)vh;

   for (i = 0; i < NUMPSPRITES; i++)
   {
      const pspdef_t *psp = &pl->psprites[i];
      const spritedef_t *sprdef;
      const spriteframe_t *sprframe;
      const hw_texinfo_t *ti;
      int frame, lump, flip, bright, alpha = 255, state = HW_ST_2D;
      float x0, y0, x1, y1, u0 = 0.0f, u1 = 1.0f;
      unsigned char shade;
      hw_vertex_t *v;
      fixed_t psx, psy;
      int j;

      if (!psp->state)
         continue;
      if ((unsigned)psp->state->sprite >= (unsigned)numsprites)
         continue;
      sprdef = &sprites[psp->state->sprite];
      frame  = psp->state->frame & FF_FRAMEMASK;
      if (!sprdef->spriteframes || frame >= sprdef->numframes)
         continue;
      sprframe = &sprdef->spriteframes[frame];
      lump = sprframe->lump[0];
      flip = sprframe->flip[0];
      if (lump < 0)
         continue;
      ti = HW_TexLump(lump + firstspritelump);
      if (!ti)
         continue;
      /* between the last tic's place and this one's, as software draws it */
      psx = psp->sx;
      psy = psp->sy;
      if (movement_smooth)
      {
         const psp_inter_t *old = &psp_oldpos[pl - players][i];
         if (old->state && old->state->sprite == psp->state->sprite)
         {
            psx = old->sx + FixedMul(tic_vars.frac, psp->sx - old->sx);
            psy = old->sy + FixedMul(tic_vars.frac, psp->sy - old->sy);
         }
      }
      x0 = vx + vw * 0.5f + (HW_F(psx) - 160.0f - (float)ti->left) * sxs;
      y0 = vy + vh * 0.5f + (HW_F(psy) - 100.0f - (float)ti->top) * sys;
      x1 = x0 + ti->w * sxs;
      y1 = y0 + ti->h * sys;
      if (flip) { u0 = 1.0f; u1 = 0.0f; }
      bright = (psp->state->frame & FF_FULLBRIGHT) ? 255 : 0;
      shade  = 255;
      if (pl->powers[pw_invisibility] > 4 * 32 || (pl->powers[pw_invisibility] & 8))
      {
         alpha = 96; shade = 0; bright = 255;
      }
      v = HW_Alloc(c, HW_TEXREF(HW_TK_LUMP, lump + firstspritelump), state, HW_VIEW_2D, 4, c->seq);
      if (!v)
         return;
      c->seq += 1.0f;
      hw_put(v + 0, x0, y0, 0.0f, u0, 0.0f, light, bright, alpha);
      hw_put(v + 1, x0, y1, 0.0f, u0, 1.0f, light, bright, alpha);
      hw_put(v + 2, x1, y1, 0.0f, u1, 1.0f, light, bright, alpha);
      hw_put(v + 3, x1, y0, 0.0f, u1, 0.0f, light, bright, alpha);
      for (j = 0; j < 4; j++)
      {
         if (!shade)
            v[j].r = v[j].g = v[j].b = 0;
         else if (!bright && !hw_view.fullbright)
         {
            /* the weapon is lit as if a short way in front of the eye */
            unsigned char l = (unsigned char)(255.0f * HW_LightFactor(light, 20.0f));
            v[j].r = v[j].g = v[j].b = l;
            v[j].bright = 255;
         }
      }
   }
}
