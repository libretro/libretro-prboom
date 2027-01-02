/*
 * hw_scene.c: the level as triangles.
 *
 * The BSP walk is the main thread's and decides what is in view
 * (HW_SceneCollect): the subsectors, front to back through an angle
 * clipper, and the things in their sectors.  Turning a subsector into
 * walls and planes reads the map and writes only the caller's context,
 * so any number of threads do that side by side (HW_SceneSubsectors).
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#include "../r_rendermt.h"
#include <retro_atomic.h>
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
#include "../p_maputl.h"
#include "../p_setup.h"
#include "../p_tick.h"
#include "../m_bbox.h"
#include "../p_pspr.h"
#include "../d_player.h"
#include "../info.h"
#include "../r_decal.h"
#include "../u_decaldef.h"
#include "../r_dynlight.h"
#include "../vid_mode.h"
#include "../u_brightmap.h"
#include "../u_dynlight.h"
#include "../u_voxel.h"
#include "../p_sectorportal.h"
#include "../p_lineportal.h"
#include "../p_skybox.h"
#include "../u_zanimdefs.h"

#include <retro_inline.h>

#if defined(__SSE2__) || defined(_M_X64)
#define HW_SSE2
#include <emmintrin.h>
#endif

extern fixed_t focallength;

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* --- subsector polygons ------------------------------------------------ */

#define POLY_MAX 96
#define WELD_MAP   0.75   /* reach of a map vertex */
#define WELD_OWN   0.05   /* reach of another polygon's corner */
#define WELD_SAME  (1.0 / 64.0) /* two map vertices this near are one */
#define SNAP_SEG   2.0    /* reach of the end of one of a leaf's own segs */
#define ADOPT_END  3.0    /* a leaf corner this near a seg end it lacks is that end */

static float *sub_xy;
static int   *sub_first, *sub_count;
/* more fans a subsector draws: the slivers the node builder left between
 * leaves, closed (sub_fill) */
static int   *sub_extra;                    /* first of a subsector's, or -1 */
static int   *xf_first, *xf_count, *xf_next;
static int    xf_n, xf_cap;
/* the floor mesh's corners that lie along a seg, v1 to v2: the wall is
 * drawn through them so wall and floor share every vertex */
static int   *seg_split_first;
static unsigned char *seg_split_count;
static float *split_xy;
static int    split_n, split_cap;
/* edges the mesh could not close, for the log and tests/hw_host */
int hw_mesh_open;
/* segs of polyobjects: they move, and are no part of the mesh */
static unsigned char *seg_po;
static int *seg_sub;                 /* the subsector each seg is in */
/* the sectors that meet at each map vertex: a wall is given a vertex at
 * every height one of them has there, so the walls around a vertex
 * share their vertical edges piece for piece */
static int *vs_first, *vs_sec;
/* where the mesh has each map vertex: walls stand there */
static float *vert_xy;
static int    sub_xy_n, sub_xy_cap;
static unsigned *sec_stamp;
static int      *vis_secs, num_vis_secs;       /* the sectors those are in, as they came */
static unsigned  stamp;

int hw_scene_skybox;
int *hw_vis_subs;
int  hw_num_vis_subs;
struct mobj_s **hw_vis_things;
/* Sprites are drawn in parts (hw_sprites_cut), and how far off each part is
 * drawn is worked out for a set of them together, before any is written. */
#define SPR_THINGS 1024        /* to a set, */
#define SPR_QUADS  8192        /* and their parts */
#define SPR_SETS   8           /* at once, and one for what a set has no room for */
#define SPR_STRIPS 128         /* across the view, */
#define SPR_WIDE   8           /* and one that is in as many is wide */
#define SPR_ROWS   64
#define SPR_COLS   12
#define SPR_EDGES  16         /* theirs, and up to a multiple of four */
typedef struct
{
   float z, v, pull;       /* pull: how far to it along the line of sight */
   float pad;              /* to four, as they are made and read */
} hw_sprow_t;
typedef struct { float x, y, u, s; } hw_spredge_t;    /* from the view; s: across the screen */
typedef struct hw_drawn
{
   float x, y, x0, y0, x1, y1, zt, zb, u0, u1;
   float lo, hi;            /* the floor and ceiling where it is */
   float dist, front;       /* how far off it is, and its nearest part */
   float order;             /* and that, less for those before others on one spot */
   float l, r;              /* its sides on the screen */
   unsigned tex, glow;      /* its texture, and that of what glows of it */
   hw_vertex_t looks;       /* a corner of it, but for where */
   unsigned row, edge, quad;     /* its first of each in the set */
   unsigned to;             /* its place in the frame */
   short h, nrows, ncols;
   unsigned char hue[3], hued, beyond, state, shaded, look, later;
} hw_drawn_t;
typedef struct { float dist, l, r; int i; short s0, s1; } hw_bydist_t;
typedef struct { float dist, to, top, foot, l, r; } hw_sprpart_t;
typedef struct hw_sprset
{
   hw_drawn_t   *drawn;
   int           from, upto, things;
   hw_sprow_t   *row;
   float        *row_at;    /* the rows' heights on the screen */
   hw_spredge_t *edge;
   float        *dist;      /* how far off each part is drawn */
   hw_bydist_t  *by_dist, *by_dist2;
   int          *in_strip, strip[SPR_STRIPS + 2];
   hw_sprpart_t *part;
   float         reach, strips;
   hw_vertex_t  *v;
} hw_sprset_t;
static hw_sprset_t spr_set[SPR_SETS + 1];
static int   spr_sets;
unsigned hw_sprite_sets, hw_sprite_full;
static void *spr_mem;
/* What the things in view are drawn as, where there are more of them than a
 * set takes: worked out by every thread, THINGS_BLOCK at a time, and put in
 * the sets from there.  `row` is which thing one is that was left. */
#define THINGS_BLOCK 128
static hw_drawn_t *spr_look;
static short       spr_looks[SPR_SETS * SPR_THINGS / THINGS_BLOCK];
typedef struct { unsigned stamp, angle; } hw_vertang_t;
/* The segs of a subsector the walk asks about, and what it asks that holds
 * still: the segs, lines and sides themselves are each somewhere else. */
typedef struct
{
   int v1, v2, seg;
   int back;                /* the sector, -1: a wall */
} walk_seg_t;
typedef struct
{
   unsigned stamp;          /* the scene this is as of */
   int      plain;          /* two flat planes and nothing else to it */
   fixed_t  floor, ceiling;
} walk_sec_t;
static walk_seg_t    *walk_seg;
static int           *walk_first;      /* by subsector, and one past the last */
static walk_sec_t    *walk_sec;
static unsigned char *walk_seen;       /* its line is on the automap */
/* The walk knows what a wall hides, and not what a ledge or a low ceiling
 * does.  So where it finds a line that is not on the automap, columns of the
 * view are followed through the map, so many a tic, and what they come to
 * before they close goes on it.  Fewer when the last tic's found nothing. */
#define LOOKS_A_TIC  128
#define LOOKS_A_VIEW 1024              /* from one place, one way */
#define LOOKS_WORK   10000             /* subsectors come to in a tic */
static int      look_wanted, look_spent, look_left, look_tic, look_work, look_found;
static unsigned look_half, look_place, look_way;
static double   look_x, look_y, look_top, look_bottom;
/* Which ways those lines are, a bit for each 1/1024 of a turn: no column
 * that goes another way comes to one. */
#define LOOK_SHIFT   22
static unsigned look_ways[(1 << (32 - LOOK_SHIFT)) / 32];

static hw_vertang_t *vert_ang;         /* of the level's vertices, from where the scene is seen */
/* Those are good for as long as that is the same place: a view that only
 * turns, or stands, has them all from the last. */
static unsigned ang_stamp;
static fixed_t  ang_x, ang_y;
/* A node as the walk has it.  What it comes to from one place is together,
 * and what that is worked out from is apart. */
typedef struct
{
   unsigned child[2];       /* the one the view is on the side of, and the other */
   unsigned stamp;          /* ang_stamp these are as of */
   unsigned from, to;       /* the other's box */
   int      in;             /* the view is inside it */
} walk_node_t;
typedef struct
{
   fixed_t  x, y, dx, dy;
   fixed_t  box[2][4];
   unsigned child[2];
} walk_part_t;
static walk_node_t *walk_node;
static walk_part_t *walk_part;
/* And as a line of sight is cut up by it: y * nx - x * ny - k is above
 * nothing on the side that child[1] is, and within `off` of it, with `off_at`
 * for each unit from x, y, what R_PointOnSide says is its own. */
typedef struct
{
   double   nx, ny, k;
   float    x, y, off, off_at;
   unsigned child[2];
   float    lowest, highest;     /* of the floors under it, as they have ever been */
   int      up;                  /* the node it is a child of, or -1 */
} lip_node_t;
static lip_node_t *lip_node;
/* Each sector's floor as its nodes know it, and its subsectors: the first,
 * and by subsector the next and the node it hangs from. */
static fixed_t *lip_floor;
static int     *lip_sub, *lip_next, *lip_up;
static unsigned lip_sure;     /* the scene's stamp, once the nodes are told of every floor */
/* The last walk, and what it came from.  It comes to the same again while
 * that is the same: a view that stands still is drawn many times a tic. */
static struct
{
   unsigned gen, shapes, tells;   /* keep_gen, 0: not to be had again */
   fixed_t  x, y, z;
   unsigned angle;
   float    pitch, tan_h, tan_v;
   int      skybox;
} walk_done;
int  hw_num_vis_things;
static int vis_things_cap;
#define THINGS_AHEAD 8         /* asked for before they are looked at */
/* the sky the view shows: 0 for the level's, or the PL_SKYFLAT transfer of
 * the nearest sky sector in view (a sky set by a 271/272 line) */
static int sky_transfer, sky_found, sky_box;
static int sky_many;        /* sectors in view have skies unlike the first's */
static int sky_boxes;       /* or another skybox, or none */
static fixed_t *sky_top;    /* the highest sky behind each sector with one of those */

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
   int *next_fine, *head_fine;
   unsigned mask;
   /* the corners that may lie on an edge, each cell's together */
   struct weld_near { double x, y; int id, ex, ey; } *near_at;
   int *near_first;
   unsigned near_mask;
   int n, n_map;
} weld_t;

static unsigned weld_hash(int cx, int cy, unsigned mask)
{
   return (((unsigned)cx * 73856093u) ^ ((unsigned)cy * 19349663u)) & mask;
}

static int weld_cell(double v, double cell)
{
   int c;
   v /= cell;
   c = (int)v;
   return (double)c > v ? c - 1 : c;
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

/* how far off an edge a corner may lie and still be taken as on it */
static double fin_reach = WELD_MAP + 0.01;
/* corners an edge takes although they lie further off than that: the
 * mesh already has the two edges that go round by them (sub_close) */
static int *force_a, *force_b, *force_c, force_n, force_cap;
/* The corners along each seg as the first round found them, which are all
 * there will be: a round only takes some away.  -1 where they are too many. */
static int *along, along_n, along_cap, *along_first, *along_count;

/* the corners lying on a-b, in order along it; returns how many */
static int fin_edge(const weld_t *w, int a, int b, int room)
{
   double ax = w->x[a], ay = w->y[a];
   double ex = w->x[b] - ax, ey = w->y[b] - ay;
   double len2 = ex * ex + ey * ey, len = sqrt(len2);
   int steep = fabs(ey) > fabs(ex);
   double u0 = steep ? ay : ax, u1 = steep ? w->y[b] : w->x[b];
   double v0 = steep ? ax : ay, v1 = steep ? w->x[b] : w->y[b];
   double wide = fin_reach * len * (1.0 + 1.0e-9);
   int cu, cu0, cu1, n = 0, i;

   if (len < 0.5)
      return 0;
   if (u0 > u1)
   {
      double t = u0; u0 = u1; u1 = t;
      t = v0; v0 = v1; v1 = t;
   }
   cu0 = weld_cell(u0 - fin_reach - 0.5, EDGE_CELL);
   cu1 = weld_cell(u1 + fin_reach + 0.5, EDGE_CELL);
   for (cu = cu0; cu <= cu1; cu++)
   {
      /* the stretch of the edge inside this column of cells */
      double ua = cu * EDGE_CELL - fin_reach - 0.5, ub = (cu + 1) * EDGE_CELL + fin_reach + 0.5;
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
      cv0 = weld_cell(va - fin_reach - 0.5, EDGE_CELL);
      cv1 = weld_cell(vb + fin_reach + 0.5, EDGE_CELL);
      for (cv = cv0; cv <= cv1; cv++)
      {
         int cx = steep ? cv : cu, cy = steep ? cu : cv, id;
         unsigned h = weld_hash(cx, cy, w->near_mask);
         const struct weld_near *c = w->near_at + w->near_first[h], *end = w->near_at + w->near_first[h + 1];
         for (; c < end; c++)
         {
            double px = c->x - ax, py = c->y - ay, t, d;
            if (c->ex != cx || c->ey != cy)
               continue;
            /* most are nowhere near it */
            d = px * ey - py * ex;
            if (d > wide || d < -wide)
               continue;
            id = c->id;
            if (id == a || id == b || w->rep[id] != id)
               continue;
            t = (px * ex + py * ey) / len2;
            if (t * len < 1e-4 || (1.0 - t) * len < 1e-4)
               continue;
            d = fabs(d) / len;
            /* a welded corner swings its edges by up to the weld's reach */
            if (d > fin_reach)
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
typedef struct { int a, b; } edge_t;

static unsigned edge_slot(const edge_t *ed, unsigned mask, int a, int b)
{
   unsigned h = (((unsigned)a * 2654435761u) ^ ((unsigned)b * 40503u)) & mask;
   while (ed[h].a >= 0 && (ed[h].a != a || ed[h].b != b))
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
      for (k = 0; k < force_n; k++)
      {
         int fc = w->rep[force_c[k]], j;
         double ex, ey, t;
         if (w->rep[force_a[k]] != a || w->rep[force_b[k]] != b || fc == a || fc == b)
            continue;
         for (j = 0; j < c; j++)
            if (fin_cand[j] == fc)
               break;
         if (j < c || c >= fin_cap - m - 8)
            continue;
         ex = w->x[b] - w->x[a]; ey = w->y[b] - w->y[a];
         t  = ((w->x[fc] - w->x[a]) * ex + (w->y[fc] - w->y[a]) * ey) / (ex * ex + ey * ey + 1e-30);
         for (j = c; j > 0 && fin_t[j - 1] > t; j--)
         {
            fin_t[j] = fin_t[j - 1];
            fin_cand[j] = fin_cand[j - 1];
         }
         fin_t[j] = t;
         fin_cand[j] = fc;
         c++;
      }
      for (k = 0; k < c; k++)
         fin_out[m++] = fin_cand[k];
   }
   return m > 65000 ? 65000 : m;
}

/* whether a point is inside the map: a ray from it crosses the map's
 * one-sided lines an odd number of times.  The lines are listed by the
 * strips of the map, from south to north, that they reach into. */
#define INSIDE_STRIP 64.0
static int    *inside_first, *inside_line, inside_n;
static double  inside_y;

static int inside_strip(double y)
{
   int k = weld_cell(y - inside_y, INSIDE_STRIP);
   return k < 0 ? 0 : k >= inside_n ? inside_n - 1 : k;
}

static void inside_make(void)
{
   double lo = 0.0, hi = 0.0;
   int i, k, pass, any = 0;

   for (i = 0; i < numvertexes; i++)
   {
      double y = vertexes[i].y / 65536.0;
      if (!any || y < lo) lo = y;
      if (!any || y > hi) hi = y;
      any = 1;
   }
   inside_y     = lo;
   inside_n     = weld_cell(hi - lo, INSIDE_STRIP) + 1;
   inside_first = (int *)calloc((size_t)inside_n + 2, sizeof(int));
   inside_line  = NULL;
   for (pass = 0; pass < 2; pass++)
   {
      for (i = 0; i < numlines; i++)
      {
         const line_t *l = &lines[i];
         int k0, k1;
         if (l->backsector && l->frontsector)
            continue;
         k0 = inside_strip(l->v1->y / 65536.0);
         k1 = inside_strip(l->v2->y / 65536.0);
         if (k0 > k1) { k = k0; k0 = k1; k1 = k; }
         for (k = k0; k <= k1; k++)
            if (pass)
               inside_line[inside_first[k + 1]++] = i;
            else
               inside_first[k + 2]++;
      }
      if (!pass)
      {
         for (k = 0; k < inside_n; k++)
            inside_first[k + 2] += inside_first[k + 1];
         inside_line = (int *)malloc(sizeof(int) * ((size_t)inside_first[inside_n + 1] + 1));
      }
   }
}

static int map_inside(double x, double y)
{
   int k, n = 0, at;
   if (!inside_first)
      inside_make();
   at = inside_strip(y);
   for (k = inside_first[at]; k < inside_first[at + 1]; k++)
   {
      const line_t *l = &lines[inside_line[k]];
      double x1, y1, x2, y2;
      x1 = l->v1->x / 65536.0; y1 = l->v1->y / 65536.0;
      x2 = l->v2->x / 65536.0; y2 = l->v2->y / 65536.0;
      if ((y1 > y) == (y2 > y))
         continue;
      if (x1 + (y - y1) * (x2 - x1) / (y2 - y1) > x)
         n++;
   }
   return n & 1;
}

/* a fan around the middle of ring[0..m), for subsector num */
static void sub_fill(const weld_t *w, int num, const int *ring, int m)
{
   double cx = 0.0, cy = 0.0;
   int i;
   if (xf_n == xf_cap)
   {
      xf_cap   = xf_cap * 2 + 64;
      xf_first = (int *)realloc(xf_first, sizeof(int) * (size_t)xf_cap);
      xf_count = (int *)realloc(xf_count, sizeof(int) * (size_t)xf_cap);
      xf_next  = (int *)realloc(xf_next,  sizeof(int) * (size_t)xf_cap);
   }
   if (sub_xy_n + (m + 2) * 2 > sub_xy_cap)
   {
      sub_xy_cap = (sub_xy_n + (m + 2) * 2) * 2 + 4096;
      sub_xy = (float *)realloc(sub_xy, sizeof(float) * (size_t)sub_xy_cap);
   }
   for (i = 0; i < m; i++)
   {
      cx += w->x[ring[i]];
      cy += w->y[ring[i]];
   }
   xf_first[xf_n] = sub_xy_n / 2;
   xf_count[xf_n] = m + 2;
   xf_next[xf_n]  = sub_extra[num];
   sub_extra[num] = xf_n++;
   sub_xy[sub_xy_n++] = (float)(cx / m);
   sub_xy[sub_xy_n++] = (float)(cy / m);
   for (i = 0; i <= m; i++)
   {
      sub_xy[sub_xy_n++] = (float)w->x[ring[i % m]];
      sub_xy[sub_xy_n++] = (float)w->y[ring[i % m]];
   }
}

#define MESH_ROUNDS 16   /* passes at zipping the mesh up */
#define ZIP_REACH  4.0   /* two ends of a crack this near are one corner */
#define ZIP_MAP    1.5   /* two map vertices this near, at a crack, are one place */
#define ZIP_SEG    32.0  /* a corner on a seg's line this near its loose end is that end */
#define GAP_MAX   48     /* corners in one gap */
#define POCKET_MAX 384.0 /* how far apart the two sides of a pocket may be */
#define GAP_WIDE  4.0    /* a gap is a sliver: its area over its length */

/* v lies beside the edge a-b, on the side (nx,ny) points to or on it,
 * no further off than a sliver is wide */
static int gap_near(const weld_t *w, int a, int b, int v, double nx, double ny)
{
   double ex = w->x[b] - w->x[a], ey = w->y[b] - w->y[a];
   double el = sqrt(ex * ex + ey * ey);
   double px = w->x[v] - w->x[a], py = w->y[v] - w->y[a];
   double t, d;
   if (el <= 0.0)
      return 0;
   t = (px * ex + py * ey) / el;
   d = px * nx + py * ny;
   return t > -ZIP_MAP && t < el + ZIP_MAP && d > -WELD_OWN && d < ZIP_MAP;
}

/* A corner another leaf has on one of a ring's edges joins the ring, so
 * the fan made of it meets that leaf edge for edge.  ring[] holds
 * GAP_MAX * 4 + 2. */
static int gap_join(const weld_t *w, const edge_t *ed, unsigned emask,
      const int *oa, const int *ob, int no, const int *loop, int n, int *ring)
{
   int i, rn = 0;
   for (i = 0; i < n; i++)
   {
      int p = loop[i], q = loop[(i + 1) % n], from = rn, e;
      double ex = w->x[q] - w->x[p], ey = w->y[q] - w->y[p];
      double el = sqrt(ex * ex + ey * ey);
      ring[rn++] = p;
      /* an edge a leaf already has whole is met as it is */
      if (el <= 0.0 || ed[edge_slot(ed, emask, q, p)].a >= 0
            || ed[edge_slot(ed, emask, p, q)].a >= 0)
         continue;
      for (e = 0; e < no * 2 && rn < GAP_MAX * 4; e++)
      {
         int v = (e & 1) ? ob[e >> 1] : oa[e >> 1], j, at;
         double px, py, t;
         if (v == p || v == q)
            continue;
         px = w->x[v] - w->x[p];
         py = w->y[v] - w->y[p];
         t  = (px * ex + py * ey) / el;
         if (t <= 0.0 || t >= el || fabs(px * ey - py * ex) / el > WELD_OWN)
            continue;
         for (j = from + 1, at = rn; j < rn; j++)
         {
            double qx = w->x[ring[j]] - w->x[p], qy = w->y[ring[j]] - w->y[p];
            if (ring[j] == v)
            {
               at = -1;
               break;
            }
            if ((qx * ex + qy * ey) / el > t)
            {
               at = j;
               break;
            }
         }
         if (at < 0)
            continue;
         memmove(ring + at + 1, ring + at, sizeof(int) * (size_t)(rn - at));
         ring[at] = v;
         rn++;
      }
      if (rn >= GAP_MAX * 4)
      {
         /* too many to join: the ring as it was */
         memcpy(ring, loop, sizeof(int) * (size_t)n);
         return n;
      }
   }
   return rn;
}

/* A leaf with the lines of a polyobject is where that was drawn, out of sight,
 * and they have been taken from it to where it starts. */
static int sub_of_polyobj(int num)
{
   const seg_t *first = segs + subsectors[num].firstline;
   int i, k;
   for (i = 0; i < po_NumPolyobjs; i++)
      for (k = 0; k < polyobjs[i].numsegs; k++)
         if (polyobjs[i].segs[k] >= first
               && polyobjs[i].segs[k] < first + subsectors[num].numlines)
            return 1;
   return 0;
}

/* The mesh, checked and closed.  Every edge of every ring must be
 * answered by the same edge of a neighbour, run the other way, or lie
 * along a one-sided wall.
 *  - a seg takes the corners the ring has between its ends (seg_split):
 *    the wall is drawn through them;
 *  - edges nothing answers bound the slivers a node builder's rounding
 *    leaves between leaves; each sliver is closed with a fan of its own.
 * What is still unanswered after that is counted (hw_mesh_open). */
static int sub_close(weld_t *w, const int *vid, const int *fr,
      const int *fr_first, const int *fr_count, int may_zip)
{
   int zipped = 0;
   unsigned esize = 1024, emask, ssize = 1024, smask;
   edge_t *ed, *sd;
   int *ewall;
   int *oa, *ob, *osub, *onext, *ohead, *adj, *adj_first;
   char *oused;
   int total = 0, no = 0, num, i, k, pass;

   for (num = 0; num < numsubsectors; num++)
      total += fr_count[num];
   while (esize < (unsigned)(total + 1) * 4u)
      esize <<= 1;
   emask = esize - 1;
   ed    = (edge_t *)malloc(sizeof(*ed) * esize);
   ewall = (int *)calloc(esize, sizeof(int));
   oa    = (int *)malloc(sizeof(int) * (size_t)(total + 1));
   ob    = (int *)malloc(sizeof(int) * (size_t)(total + 1));
   osub  = (int *)malloc(sizeof(int) * (size_t)(total + 1));
   onext = (int *)malloc(sizeof(int) * (size_t)(total + 1));
   ohead = (int *)malloc(sizeof(int) * esize);
   oused = (char *)calloc((size_t)total + 1, 1);
   for (i = 0; i < (int)esize; i++)
      ed[i].a = ohead[i] = -1;
   while (ssize < (unsigned)(numsegs + 1) * 4u)
      ssize <<= 1;
   smask = ssize - 1;
   sd = (edge_t *)malloc(sizeof(*sd) * ssize);
   for (i = 0; i < (int)ssize; i++)
      sd[i].a = -1;
   for (k = 0; k < numsegs; k++)
      if (!segs[k].miniseg && segs[k].linedef && !seg_po[k])
      {
         int a = vid[segs[k].v1 - vertexes], b = vid[segs[k].v2 - vertexes];
         unsigned h = edge_slot(sd, smask, a, b);
         sd[h].a = a; sd[h].b = b;
         h = edge_slot(sd, smask, b, a);
         sd[h].a = b; sd[h].b = a;
      }

   for (num = 0; num < numsubsectors; num++)
      for (i = 0; i < fr_count[num]; i++)
      {
         int a = fr[fr_first[num] + i], b = fr[fr_first[num] + (i + 1) % fr_count[num]];
         unsigned h = edge_slot(ed, emask, a, b);
         ed[h].a = a; ed[h].b = b;
      }

   /* where each corner's edges lead */
   adj_first = (int *)calloc((size_t)w->n + 2, sizeof(int));
   adj       = (int *)malloc(sizeof(int) * (size_t)(total + 1));
   for (num = 0; num < numsubsectors; num++)
      for (i = 0; i < fr_count[num]; i++)
         adj_first[fr[fr_first[num] + i] + 1]++;
   for (i = 0; i < w->n; i++)
      adj_first[i + 1] += adj_first[i];
   {
      int *fill = (int *)malloc(sizeof(int) * (size_t)(w->n + 1));
      memcpy(fill, adj_first, sizeof(int) * (size_t)(w->n + 1));
      for (num = 0; num < numsubsectors; num++)
         for (i = 0; i < fr_count[num]; i++)
            adj[fill[fr[fr_first[num] + i]]++] = fr[fr_first[num] + (i + 1) % fr_count[num]];
      free(fill);
   }

   /* The segs along the mesh.  Every corner the mesh has on a seg's line
    * between its ends is found (fin_edge); a ring edge joining two of
    * them, or one and an end, runs along the wall and is walled; and the
    * wall is drawn through each corner that such an edge ends at or that
    * sits right on the line, so wall and floor share every vertex. */
   split_n = 0;
   fin_room(2048);
   for (k = 0; k < numsegs; k++)
   {
      const seg_t *seg = &segs[k];
      int a, b, n, j, steps = 0;
      double x1, y1, ex, ey, el;
      seg_split_first[k] = split_n;
      seg_split_count[k] = 0;
      if (seg->miniseg || !seg->linedef || seg_po[k])
         continue;
      a = vid[seg->v1 - vertexes];
      b = vid[seg->v2 - vertexes];
      if (a == b)
         continue;
      x1 = w->x[a]; y1 = w->y[a];
      ex = w->x[b] - x1; ey = w->y[b] - y1;
      el = sqrt(ex * ex + ey * ey);
      if (el <= 0.0)
         continue;
      if (along_count[k] == -2)
      {
         n = fin_edge(w, a, b, 250);
         along_count[k] = n < 250 ? n : -1;
         along_first[k] = along_n;
         if (n > 0 && n < 250)
         {
            if (along_n + n > along_cap)
            {
               along_cap = (along_n + n) * 2 + 4096;
               along     = (int *)realloc(along, sizeof(int) * (size_t)along_cap);
            }
            memcpy(along + along_n, fin_cand, sizeof(int) * (size_t)n);
            along_n += n;
         }
      }
      else if (along_count[k] < 0)
         n = fin_edge(w, a, b, 250);
      else
         for (n = i = 0; i < along_count[k]; i++)
         {
            int id = along[along_first[k] + i];
            if (w->rep[id] == id)
               fin_cand[n++] = id;
         }
      /* fin_out borrowed: the line's corners, the ends included, and
       * whether a walled edge touches each */
      fin_out[0] = a;
      for (i = 0; i < n; i++)
         fin_out[i + 1] = fin_cand[i];
      fin_out[n + 1] = b;
      for (i = 0; i < n + 2; i++)
         fin_ring[i] = 0;
      for (i = 0; i < n + 2; i++)
         for (j = i + 1; j < n + 2; j++)
         {
            unsigned h1 = edge_slot(ed, emask, fin_out[i], fin_out[j]);
            unsigned h2 = edge_slot(ed, emask, fin_out[j], fin_out[i]);
            if (ed[h1].a >= 0)
               ewall[h1] |= seg->backsector ? 2 : 1;
            if (ed[h2].a >= 0)
               ewall[h2] |= seg->backsector ? 2 : 1;
            if (ed[h1].a >= 0 || ed[h2].a >= 0)
               fin_ring[i] = fin_ring[j] = 1;
         }
      if (split_n + n * 2 > split_cap)
      {
         split_cap = (split_n + n * 2) * 2 + 1024;
         split_xy  = (float *)realloc(split_xy, sizeof(float) * (size_t)split_cap);
      }
      for (i = 1; i <= n && steps < 250; i++)
      {
         int q = fin_out[i];
         double px = w->x[q] - x1, py = w->y[q] - y1;
         if (!fin_ring[i] && fabs(px * ey - py * ex) / el > WELD_OWN)
            continue;
         split_xy[split_n++] = (float)w->x[q];
         split_xy[split_n++] = (float)w->y[q];
         steps++;
      }
      seg_split_count[k] = (unsigned char)steps;
   }

   /* edges nothing answers */
   for (num = 0; num < numsubsectors; num++)
      for (i = 0; i < fr_count[num]; i++)
      {
         int a = fr[fr_first[num] + i], b = fr[fr_first[num] + (i + 1) % fr_count[num]];
         unsigned h;
         if (ed[edge_slot(ed, emask, b, a)].a >= 0)
            continue;
         if (ewall[edge_slot(ed, emask, a, b)] & 1)
            continue;
         oa[no] = a; ob[no] = b; osub[no] = num;
         h = ((unsigned)b * 2654435761u) & emask;
         onext[no] = ohead[h];
         ohead[h]  = no++;
      }

   /* the slivers they bound, each closed with a fan: walked against the
    * edges' own direction, a gap's boundary comes out as a loop */
   for (pass = 0; pass < no; pass++)
   {
      int loop[GAP_MAX + 2], ring[GAP_MAX * 4 + 2], rn = 0, n = 0, cur, closed = 0;
      double area = 0.0, len = 0.0;
      if (oused[pass])
         continue;
      oused[pass] = 1;
      loop[n++] = ob[pass];
      loop[n++] = oa[pass];
      cur = oa[pass];
      while (n < GAP_MAX)
      {
         int e, pick = -1;
         for (e = ohead[((unsigned)cur * 2654435761u) & emask]; e >= 0; e = onext[e])
            if (!oused[e] && ob[e] == cur)
            {
               pick = e;
               if (oa[e] == loop[0])
                  break;
            }
         if (pick < 0)
            break;
         oused[pick] = 1;
         cur = oa[pick];
         if (cur == loop[0])
         {
            closed = 1;
            break;
         }
         loop[n++] = cur;
      }
      /* and the other way from where it began */
      while (!closed && n < GAP_MAX)
      {
         int e, pick = -1;
         for (e = 0; e < no; e++)
            if (!oused[e] && oa[e] == loop[0])
            {
               pick = e;
               break;
            }
         if (pick < 0)
            break;
         oused[pick] = 1;
         if (ob[pick] == loop[n - 1])
         {
            closed = 1;
            break;
         }
         memmove(loop + 1, loop, sizeof(int) * (size_t)n);
         loop[0] = ob[pick];
         n++;
      }
      /* a run of edges that ends on the two ends of a wall is closed by it */
      if (!closed && n >= 3
            && sd[edge_slot(sd, smask, loop[n - 1], loop[0])].a >= 0)
         closed = 1;
      if (n < 3)
      {
         oused[pass] = 2;        /* alone: stays open */
         continue;
      }
      for (i = 0; i < n; i++)
      {
         int p = loop[i], q = loop[(i + 1) % n];
         double dx = w->x[q] - w->x[p], dy = w->y[q] - w->y[p];
         area += w->x[p] * w->y[q] - w->x[q] * w->y[p];
         len  += sqrt(dx * dx + dy * dy);
      }
      if (len <= 0.0 || (!closed && fabs(area) * 0.5 > GAP_WIDE * len))
      {
         /* an open run of edges that is no sliver: left, and counted */
         oused[pass] = 2;
         continue;
      }
      {
         /* a leaf the BSP gave no polygon: it belongs where its middle is */
         int owner = osub[pass];
         if (closed && fabs(area) * 0.5 > GAP_WIDE * len)
         {
            double cx = 0.0, cy = 0.0;
            for (i = 0; i < n; i++)
            {
               cx += w->x[loop[i]];
               cy += w->y[loop[i]];
            }
            owner = (int)(R_PointInSubsector((fixed_t)(cx / n * 65536.0),
                     (fixed_t)(cy / n * 65536.0)) - subsectors);
         }
         rn = gap_join(w, ed, emask, oa, ob, no, loop, n, ring);
         sub_fill(w, owner, ring, rn);
      }
      /* the fan's own edges answer the ones around the gap */
      for (i = 0; i < rn; i++)
      {
         unsigned h = edge_slot(ed, emask, ring[i], ring[(i + 1) % rn]);
         if (ed[h].a < 0)
         {
            ed[h].a = ring[i];
            ed[h].b = ring[(i + 1) % rn];
         }
      }
   }

   /* An edge still unanswered with a leaf across it that got no polygon:
    * the leaf was lost to the clipping (its partitions meet in a point, or
    * its own segs cut it away).  It is given the hull of its segs' ends
    * and the edge's. */
   for (i = 0; i < no; i++)
   {
      const float *xy;
      double mx, my, nx, ny, nl;
      int q, np = 0, nh = 0, pts[GAP_MAX], hull[GAP_MAX], start, cur, j;
      int joined[GAP_MAX * 4 + 2], nj;
      if (ed[edge_slot(ed, emask, ob[i], oa[i])].a >= 0 || sub_count[osub[i]] < 3)
         continue;
      xy = sub_xy + sub_first[osub[i]] * 2;
      mx = (w->x[oa[i]] + w->x[ob[i]]) * 0.5; my = (w->y[oa[i]] + w->y[ob[i]]) * 0.5;
      nx = -(w->y[ob[i]] - w->y[oa[i]]);      ny = w->x[ob[i]] - w->x[oa[i]];
      nl = sqrt(nx * nx + ny * ny);
      if (nl <= 0.0)
         continue;
      nx /= nl; ny /= nl;
      if ((xy[0] - mx) * nx + (xy[1] - my) * ny > 0.0)
      {
         nx = -nx; ny = -ny;
      }
      q = (int)(R_PointInSubsector((fixed_t)((mx + nx * 0.75) * 65536.0),
               (fixed_t)((my + ny * 0.75) * 65536.0)) - subsectors);
      if (q < 0 || q >= numsubsectors || fr_count[q] >= 3 || sub_extra[q] >= 0)
         continue;
      pts[np++] = oa[i];
      pts[np++] = ob[i];
      for (k = 0; k < subsectors[q].numlines && np + 2 <= GAP_MAX; k++)
      {
         int si = subsectors[q].firstline + k;
         if (segs[si].miniseg || !segs[si].linedef || seg_po[si])
            continue;
         pts[np++] = vid[segs[si].v1 - vertexes];
         pts[np++] = vid[segs[si].v2 - vertexes];
      }
      /* the hull, by wrapping */
      start = 0;
      for (j = 1; j < np; j++)
         if (w->x[pts[j]] < w->x[pts[start]]
               || (w->x[pts[j]] == w->x[pts[start]] && w->y[pts[j]] < w->y[pts[start]]))
            start = j;
      cur = start;
      do
      {
         int next = -1;
         hull[nh++] = pts[cur];
         for (j = 0; j < np; j++)
         {
            double cx, cy, ax2, ay2, cr;
            if (pts[j] == pts[cur])
               continue;
            if (next < 0)
            {
               next = j;
               continue;
            }
            ax2 = w->x[pts[next]] - w->x[pts[cur]]; ay2 = w->y[pts[next]] - w->y[pts[cur]];
            cx  = w->x[pts[j]] - w->x[pts[cur]];    cy  = w->y[pts[j]] - w->y[pts[cur]];
            cr  = ax2 * cy - ay2 * cx;
            if (cr < 0.0 || (cr == 0.0 && cx * cx + cy * cy > ax2 * ax2 + ay2 * ay2))
               next = j;
         }
         if (next < 0)
            break;
         cur = next;
      } while (pts[cur] != pts[start] && nh < GAP_MAX);
      if (nh < 3)
         continue;
      nj = gap_join(w, ed, emask, oa, ob, no, hull, nh, joined);
      sub_fill(w, q, joined, nj);
      for (j = 0; j < nj; j++)
      {
         unsigned h = edge_slot(ed, emask, joined[j], joined[(j + 1) % nj]);
         if (ed[h].a < 0)
         {
            ed[h].a = joined[j];
            ed[h].b = joined[(j + 1) % nj];
         }
         /* either way round answers */
         h = edge_slot(ed, emask, joined[(j + 1) % nj], joined[j]);
         if (ed[h].a < 0)
         {
            ed[h].a = joined[(j + 1) % nj];
            ed[h].b = joined[j];
         }
      }
   }

   /* Two unanswered edges facing each other across a pocket of the map
    * (a door jamb, a step's end) that no leaf's polygon reached: the
    * pocket between them is closed with a fan. */
   for (i = 0; i < no; i++)
   {
      int j, best = -1, quad[4];
      int joined[GAP_MAX * 4 + 2], nj;
      double bd = POCKET_MAX * POCKET_MAX;
      if (ed[edge_slot(ed, emask, ob[i], oa[i])].a >= 0)
         continue;
      for (j = i + 1; j < no; j++)
      {
         double d1x, d1y, d2x, d2y, d, ux, uy, vx, vy;
         if (ed[edge_slot(ed, emask, ob[j], oa[j])].a >= 0)
            continue;
         /* run opposite ways, ends across from each other */
         ux = w->x[ob[i]] - w->x[oa[i]]; uy = w->y[ob[i]] - w->y[oa[i]];
         vx = w->x[ob[j]] - w->x[oa[j]]; vy = w->y[ob[j]] - w->y[oa[j]];
         if (ux * vx + uy * vy >= 0.0)
            continue;
         d1x = w->x[oa[i]] - w->x[ob[j]]; d1y = w->y[oa[i]] - w->y[ob[j]];
         d2x = w->x[ob[i]] - w->x[oa[j]]; d2y = w->y[ob[i]] - w->y[oa[j]];
         d = d1x * d1x + d1y * d1y;
         if (d2x * d2x + d2y * d2y > d)
            d = d2x * d2x + d2y * d2y;
         if (d < bd)
         {
            bd = d;
            best = j;
         }
      }
      if (best < 0)
         continue;
      quad[0] = ob[i]; quad[1] = oa[i]; quad[2] = ob[best]; quad[3] = oa[best];
      {
         double cx = (w->x[quad[0]] + w->x[quad[1]] + w->x[quad[2]] + w->x[quad[3]]) * 0.25;
         double cy = (w->y[quad[0]] + w->y[quad[1]] + w->y[quad[2]] + w->y[quad[3]]) * 0.25;
         int owner;
         if (!map_inside(cx, cy))
            continue;
         owner = (int)(R_PointInSubsector((fixed_t)(cx * 65536.0), (fixed_t)(cy * 65536.0)) - subsectors);
         nj = gap_join(w, ed, emask, oa, ob, no, quad, 4, joined);
         sub_fill(w, owner, joined, nj);
      }
      for (k = 0; k < nj; k++)
      {
         unsigned h = edge_slot(ed, emask, joined[k], joined[(k + 1) % nj]);
         if (ed[h].a < 0)
         {
            ed[h].a = joined[k];
            ed[h].b = joined[(k + 1) % nj];
         }
      }
   }

   /* still unanswered: two of their ends a step apart are one corner */
   if (may_zip)
      for (i = 0; i < no; i++)
      {
         int j, e1, e2;
         if (ed[edge_slot(ed, emask, ob[i], oa[i])].a >= 0)
            continue;
         /* an edge no longer than that is itself one corner */
         {
            int p = oa[i], q = ob[i];
            double dx, dy;
            while (w->rep[p] != p) p = w->rep[p];
            while (w->rep[q] != q) q = w->rep[q];
            dx = w->x[p] - w->x[q]; dy = w->y[p] - w->y[q];
            if (p != q && dx * dx + dy * dy <= ZIP_MAP * ZIP_MAP)
            {
               if ((p >= w->n_map && q < w->n_map)
                     || ((p >= w->n_map) == (q >= w->n_map) && q < p))
                  w->rep[p] = q;
               else
                  w->rep[q] = p;
               zipped++;
               continue;
            }
         }
         /* the mesh goes from one end to the other by way of a corner
          * just off the edge: the edge goes that way too */
         {
            int c, found = 0;
            double ax = w->x[oa[i]], ay = w->y[oa[i]];
            double ex = w->x[ob[i]] - ax, ey = w->y[ob[i]] - ay;
            double el = sqrt(ex * ex + ey * ey);
            for (c = adj_first[ob[i]]; c < adj_first[ob[i] + 1] && !found && el > 0.0; c++)
            {
               int v = adj[c];
               double px = w->x[v] - ax, py = w->y[v] - ay;
               if (v == oa[i] || ed[edge_slot(ed, emask, v, oa[i])].a < 0)
                  continue;
               if (fabs(px * ey - py * ex) / el > SNAP_SEG)
                  continue;
               found = 1;
               /* one it was told of before has done what it can */
               for (j = 0; j < force_n; j++)
                  if (force_a[j] == oa[i] && force_b[j] == ob[i] && force_c[j] == v)
                     break;
               if (j < force_n)
                  continue;
               if (force_n == force_cap)
               {
                  force_cap = force_cap * 2 + 64;
                  force_a = (int *)realloc(force_a, sizeof(int) * (size_t)force_cap);
                  force_b = (int *)realloc(force_b, sizeof(int) * (size_t)force_cap);
                  force_c = (int *)realloc(force_c, sizeof(int) * (size_t)force_cap);
               }
               force_a[force_n] = oa[i];
               force_b[force_n] = ob[i];
               force_c[force_n] = v;
               force_n++;
               zipped++;
            }
            if (found)
               continue;
         }
         for (j = 0; j < no; j++)
         {
            if (j == i || ed[edge_slot(ed, emask, ob[j], oa[j])].a >= 0)
               continue;
            for (e1 = 0; e1 < 2; e1++)
               for (e2 = 0; e2 < 2; e2++)
               {
                  int p = e1 ? ob[i] : oa[i], q = e2 ? ob[j] : oa[j];
                  double dx, dy;
                  while (w->rep[p] != p) p = w->rep[p];
                  while (w->rep[q] != q) q = w->rep[q];
                  if (p == q)
                     continue;
                  dx = w->x[p] - w->x[q]; dy = w->y[p] - w->y[q];
                  /* two of the map's own vertices only when they all but
                   * coincide: a node builder's copy beside the original */
                  if (dx * dx + dy * dy > (p < w->n_map && q < w->n_map
                           ? ZIP_MAP * ZIP_MAP : ZIP_REACH * ZIP_REACH))
                     continue;
                  /* the map's vertex stays; of two alike, the first */
                  if ((p >= w->n_map && q < w->n_map)
                        || ((p >= w->n_map) == (q >= w->n_map) && q < p))
                     w->rep[p] = q;
                  else
                     w->rep[q] = p;
                  zipped++;
               }
         }
      }

   /* what is left: an edge with the map on its far side is a hole; one
    * with the void there is where a leaf runs on past the map's walls,
    * which no partition stops it doing, and shows nothing */
   hw_mesh_open = 0;
   for (i = 0; i < no; i++)
      if (ed[edge_slot(ed, emask, ob[i], oa[i])].a < 0)
      {
         const float *xy = sub_xy + sub_first[osub[i]] * 2;
         double mx = (w->x[oa[i]] + w->x[ob[i]]) * 0.5, my = (w->y[oa[i]] + w->y[ob[i]]) * 0.5;
         double nx = -(w->y[ob[i]] - w->y[oa[i]]), ny = w->x[ob[i]] - w->x[oa[i]];
         double nl = sqrt(nx * nx + ny * ny);
         if (nl <= 0.0 || sub_count[osub[i]] < 3)
            continue;
         nx /= nl; ny /= nl;
         /* away from the polygon's own middle */
         if ((xy[0] - mx) * nx + (xy[1] - my) * ny > 0.0)
         {
            nx = -nx; ny = -ny;
         }
         if (!map_inside(mx + nx * 0.75, my + ny * 0.75))
            continue;
         /* nor when the far side lies behind a wall of the leaf the BSP
          * gives it: the leaf runs on past its own wall there, into a
          * pocket between the backs of walls that nothing looks into */
         {
            double px = mx + nx * 0.75, py = my + ny * 0.75;
            int q = (int)(R_PointInSubsector((fixed_t)(px * 65536.0),
                     (fixed_t)(py * 65536.0)) - subsectors);
            int behind = 0;
            if (q >= 0 && q < numsubsectors)
               for (k = 0; k < subsectors[q].numlines && !behind; k++)
               {
                  const seg_t *sg = &segs[subsectors[q].firstline + k];
                  double x1 = sg->v1->x / 65536.0, y1 = sg->v1->y / 65536.0;
                  double ex = sg->v2->x / 65536.0 - x1, ey = sg->v2->y / 65536.0 - y1;
                  double el = sqrt(ex * ex + ey * ey);
                  double t;
                  if (sg->backsector || el <= 0.0)
                     continue;
                  if ((ex * (py - y1) - ey * (px - x1)) / el > WELD_OWN)
                     behind = 1;
                  /* or the edge itself does, beside that wall */
                  t = ((mx - x1) * ex + (my - y1) * ey) / el;
                  if (t > 0.0 && t < el
                        && (ex * (my - y1) - ey * (mx - x1)) / el > WELD_OWN)
                     behind = 1;
               }
            if (behind)
               continue;
         }
         /* nor is it a hole when a leaf the BSP gives the far side has a
          * polygon lying over it: two leaves overlapping in a sliver */
         {
            double px = mx + nx * 0.1, py = my + ny * 0.1;
            int in = 0, j, t;
            for (t = 0; t < 2 && !in; t++)
            {
               double fx = mx + nx * (t ? 0.75 : 0.1), fy = my + ny * (t ? 0.75 : 0.1);
               int q = (int)(R_PointInSubsector((fixed_t)(fx * 65536.0),
                        (fixed_t)(fy * 65536.0)) - subsectors);
               if (q < 0 || q >= numsubsectors || q == osub[i])
                  continue;
               for (k = 0, j = fr_count[q] - 1; k < fr_count[q]; j = k++)
               {
                  double x1 = w->x[fr[fr_first[q] + k]], y1 = w->y[fr[fr_first[q] + k]];
                  double x2 = w->x[fr[fr_first[q] + j]], y2 = w->y[fr[fr_first[q] + j]];
                  if ((y1 > py) != (y2 > py)
                        && px < x1 + (py - y1) * (x2 - x1) / (y2 - y1))
                     in = !in;
               }
            }
            if (in)
               continue;
         }
         /* last: one or two corners of other leaves across a sliver from
          * the edge, joined to it by their own edges, close it with a fan */
         {
            int a = oa[i], b = ob[i], v1 = -1, v2 = -1, ring[4], rn = 0;
            unsigned h, h2;
            for (h = 0; h < esize && rn == 0; h++)
            {
               if (ed[h].a != b || ed[h].b == a
                     || !gap_near(w, a, b, ed[h].b, nx, ny))
                  continue;
               v1 = ed[h].b;
               if (ed[edge_slot(ed, emask, v1, a)].a >= 0)
               {
                  ring[0] = b; ring[1] = a; ring[2] = v1;
                  rn = 3;
                  break;
               }
               for (h2 = 0; h2 < esize; h2++)
               {
                  if (ed[h2].a != v1 || ed[h2].b == b || ed[h2].b == a
                        || !gap_near(w, a, b, ed[h2].b, nx, ny))
                     continue;
                  v2 = ed[h2].b;
                  if (ed[edge_slot(ed, emask, v2, a)].a >= 0)
                  {
                     ring[0] = b; ring[1] = a; ring[2] = v2; ring[3] = v1;
                     rn = 4;
                     break;
                  }
               }
            }
            if (rn)
            {
               sub_fill(w, osub[i], ring, rn);
               h = edge_slot(ed, emask, b, a);
               ed[h].a = b;
               ed[h].b = a;
               continue;
            }
         }
         if (!sub_of_polyobj(osub[i]))
            hw_mesh_open++;
      }

   free(ed); free(ewall); free(sd); free(adj); free(adj_first);
   free(oa); free(ob); free(osub); free(onext); free(ohead); free(oused);
   return zipped;
}

static void sub_finish(void)
{
   weld_t w;
   int total = raw_n / 2, cap = total + numvertexes + 1;
   int *pt_id, *vid, *rg = NULL;
   edge_t *ed;
   int *fr = NULL, *fr_first, *fr_count, *rg_first, *rg_count;
   int round;
   int rg_n = 0, rg_cap = 0, fr_n = 0, fr_cap = 0;
   unsigned size = 1024, esize = 1024, emask;
   int i, num;
   char *used, *moved;
   int *was = NULL, was_cap = 0, *was_first, *was_count, *was_rep;

   while (size < (unsigned)cap * 2u)
      size <<= 1;
   w.mask = size - 1;
   w.n = 0;
   w.x = (double *)malloc(sizeof(double) * (size_t)cap);
   w.y = (double *)malloc(sizeof(double) * (size_t)cap);
   w.rep = (int *)malloc(sizeof(int) * (size_t)cap);
   w.next_fine = (int *)malloc(sizeof(int) * (size_t)cap);
   w.head_fine = (int *)malloc(sizeof(int) * size);
   pt_id = (int *)malloc(sizeof(int) * (size_t)(total + 1));
   vid   = (int *)malloc(sizeof(int) * (size_t)(numvertexes + 1));
   used  = (char *)calloc((size_t)cap, 1);
   for (i = 0; i < (int)size; i++)
      w.head_fine[i] = -1;
   for (i = 0; i < cap; i++)
      w.rep[i] = i;

   /* the map's vertices, each place once */
   for (i = 0; i < numvertexes; i++)
   {
      double x = vertexes[i].x / 65536.0, y = vertexes[i].y / 65536.0;
      int id;
      /* a node builder's copy of a vertex can sit a fraction off it */
      int cx = weld_cell(x, FINE_CELL), cy = weld_cell(y, FINE_CELL), ix, iy;
      id = -1;
      for (iy = cy - 1; iy <= cy + 1 && id < 0; iy++)
         for (ix = cx - 1; ix <= cx + 1 && id < 0; ix++)
         {
            int c;
            for (c = w.head_fine[weld_hash(ix, iy, w.mask)]; c >= 0; c = w.next_fine[c])
               if (fabs(w.x[c] - x) <= WELD_SAME && fabs(w.y[c] - y) <= WELD_SAME)
               {
                  id = c;
                  break;
               }
         }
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
   for (num = i = 0; i < w.n; i++)
      num += used[i];
   for (w.near_mask = 1024; w.near_mask < (unsigned)num / 2u; w.near_mask <<= 1)
      ;
   w.near_first = (int *)calloc((size_t)w.near_mask + 2, sizeof(int));
   w.near_at    = (struct weld_near *)malloc(sizeof(*w.near_at) * ((size_t)num + 1));
   w.near_mask--;
   for (i = 0; i < w.n; i++)
      if (used[i])
         w.near_first[weld_hash(weld_cell(w.x[i], EDGE_CELL), weld_cell(w.y[i], EDGE_CELL), w.near_mask) + 1]++;
   for (i = 0; i <= (int)w.near_mask; i++)
      w.near_first[i + 1] += w.near_first[i];
   /* each cell's from its end, so first[] ends as it began */
   for (i = 0; i < w.n; i++)
      if (used[i])
      {
         int cx = weld_cell(w.x[i], EDGE_CELL), cy = weld_cell(w.y[i], EDGE_CELL);
         struct weld_near *c = &w.near_at[--w.near_first[weld_hash(cx, cy, w.near_mask) + 1]];
         c->x = w.x[i]; c->y = w.y[i];
         c->id = i; c->ex = cx; c->ey = cy;
      }
   for (i = 0; i <= (int)w.near_mask; i++)
      w.near_first[i] = w.near_first[i + 1];
   w.near_first[w.near_mask + 1] = num;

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

   /* A seg end its own leaf has no corner at: the node builder took the
    * end to lie on a partition it is only close to, so the leaf's corner
    * there is where the lines really cross, a step away.  That corner is
    * the seg's end. */
   for (num = 0; num < numsubsectors; num++)
   {
      const subsector_t *sub = &subsectors[num];
      const int *ring = rg + sub_first[num];
      int m = sub_count[num], k, e;
      for (k = 0; k < sub->numlines && m >= 3; k++)
      {
         const seg_t *seg = &segs[sub->firstline + k];
         if (seg->miniseg || !seg->linedef || seg_po[sub->firstline + k])
            continue;
         for (e = 0; e < 2; e++)
         {
            int end = vid[(e ? seg->v2 : seg->v1) - vertexes], best = -1;
            double bd = ADOPT_END * ADOPT_END;
            for (i = 0; i < m; i++)
            {
               int c = ring[i];
               double dx, dy, d;
               while (w.rep[c] != c) c = w.rep[c];
               if (c == end)
               {
                  best = -1;
                  break;
               }
               if (c < w.n_map)
                  continue;
               dx = w.x[c] - w.x[end]; dy = w.y[c] - w.y[end];
               d  = dx * dx + dy * dy;
               if (d < bd)
               {
                  bd = d;
                  best = c;
               }
            }
            if (best >= 0)
               w.rep[best] = end;
         }
      }
   }

   /* a short edge nothing answers is node builder slop: two places a
    * step apart for what is one corner.  Fold it into one. */
   while (esize < (unsigned)(rg_n + numsegs * 2 + 1) * 2u)
      esize <<= 1;
   emask = esize - 1;
   ed = (edge_t *)malloc(sizeof(*ed) * esize);
   for (i = 0; i < (int)esize; i++)
      ed[i].a = -1;
   for (num = 0; num < numsubsectors; num++)
      for (i = 0; i < sub_count[num]; i++)
      {
         int a = rg[sub_first[num] + i], b = rg[sub_first[num] + (i + 1) % sub_count[num]];
         unsigned h = edge_slot(ed, emask, a, b);
         ed[h].a = a; ed[h].b = b;
      }
   for (i = 0; i < numsegs; i++)
   {
      int a = vid[segs[i].v1 - vertexes], b = vid[segs[i].v2 - vertexes];
      unsigned h = edge_slot(ed, emask, a, b);
      ed[h].a = a; ed[h].b = b;
      h = edge_slot(ed, emask, b, a);
      ed[h].a = b; ed[h].b = a;
   }
   for (num = 0; num < numsubsectors; num++)
      for (i = 0; i < sub_count[num]; i++)
      {
         int a = rg[sub_first[num] + i], b = rg[sub_first[num] + (i + 1) % sub_count[num]];
         double dx, dy;
         if (ed[edge_slot(ed, emask, b, a)].a >= 0)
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
   free(ed);

   /* second pass: the rings as they now stand, stored as fans; then the
    * mesh is checked, and where a crack can be zipped up by taking two
    * corners for one, that is done and the pass run again */
   fr_first = (int *)calloc((size_t)numsubsectors + 1, sizeof(int));
   fr_count = (int *)calloc((size_t)numsubsectors + 1, sizeof(int));
   rg_first = (int *)malloc(sizeof(int) * ((size_t)numsubsectors + 1));
   rg_count = (int *)malloc(sizeof(int) * ((size_t)numsubsectors + 1));
   was_first = (int *)malloc(sizeof(int) * ((size_t)numsubsectors + 1));
   was_count = (int *)malloc(sizeof(int) * ((size_t)numsubsectors + 1));
   was_rep   = (int *)malloc(sizeof(int) * (size_t)cap);
   moved     = (char *)calloc((size_t)cap, 1);
   along_first = (int *)malloc(sizeof(int) * ((size_t)numsegs + 1));
   along_count = (int *)malloc(sizeof(int) * ((size_t)numsegs + 1));
   for (i = 0; i < numsegs; i++)
      along_count[i] = -2;
   memcpy(rg_first, sub_first, sizeof(int) * (size_t)numsubsectors);
   memcpy(rg_count, sub_count, sizeof(int) * (size_t)numsubsectors);
   for (round = 0; round < MESH_ROUNDS; round++)
   {
   int told = force_n;
   /* the last round's rings: one no corner of which has moved is the same */
   {
      int *t = was; was = fr; fr = t;
      i = was_cap; was_cap = fr_cap; fr_cap = i;
      t = was_first; was_first = fr_first; fr_first = t;
      t = was_count; was_count = fr_count; fr_count = t;
   }
   memcpy(was_rep, w.rep, sizeof(int) * (size_t)w.n);
   sub_xy_n = 0;
   fr_n     = 0;
   xf_n     = 0;
   for (num = 0; num < numsubsectors; num++)
   {
      int n, m, first = rg_first[num], count = rg_count[num];
      double cx = 0.0, cy = 0.0;

      sub_first[num] = sub_xy_n / 2;
      sub_count[num] = 0;
      sub_extra[num] = -1;
      fr_first[num]  = fr_n;
      fr_count[num]  = 0;
      if (count < 3)
         continue;
      if (round && (m = was_count[num]) >= 3)
      {
         const int *old = was + was_first[num];
         for (i = 0; i < count && !moved[rg[first + i]]; i++)
            ;
         if (i == count)
            for (i = 0; i < m && !moved[old[i]]; i++)
               ;
         else
            i = -1;
         if (i == m)
         {
            fin_room(m + 8);
            memcpy(fin_out, old, sizeof(int) * (size_t)m);
            goto joined;
         }
      }
      fin_room(count + 8);
      n = ring_clean(&w, rg + first, count, fin_ring);
      if (n < 3)
         continue;
      m = ring_join(&w, n);
      /* a corner twice running, or a step out and straight back, holds
       * no floor */
      for (i = 0; m >= 3 && i < m; )
      {
         int prev = fin_out[(i + m - 1) % m], next = fin_out[(i + 1) % m];
         if (fin_out[i] == next || prev == next)
         {
            int at = fin_out[i] == next ? i : (i + 1) % m;
            if (prev == next && fin_out[i] != next)
            {
               /* drop the tip and one of the twins */
               memmove(fin_out + i, fin_out + i + 1, sizeof(int) * (size_t)(m - i - 1));
               m--;
               at = i % (m ? m : 1);
            }
            if (m >= 1)
            {
               memmove(fin_out + at, fin_out + at + 1, sizeof(int) * (size_t)(m - at - 1));
               m--;
            }
            i = 0;
            continue;
         }
         i++;
      }
      if (m < 3)
         continue;
      /* nor does a ring folded flat or inside out */
      {
         double area = 0.0;
         for (i = 0; i < m; i++)
         {
            int p = fin_out[i], q = fin_out[(i + 1) % m];
            area += w.x[p] * w.y[q] - w.x[q] * w.y[p];
         }
         if (area * 0.5 < 0.02)
            continue;
      }
joined:
      if (fr_n + m > fr_cap)
      {
         fr_cap = (fr_n + m) * 2 + 4096;
         fr = (int *)realloc(fr, sizeof(int) * (size_t)fr_cap);
      }
      memcpy(fr + fr_n, fin_out, sizeof(int) * (size_t)m);
      fr_count[num] = m;
      fr_n += m;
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
   if (!sub_close(&w, vid, fr, fr_first, fr_count, round + 1 < MESH_ROUNDS))
      break;
   for (i = 0; i < w.n; i++)
   {
      int r = i;
      while (w.rep[r] != r) r = w.rep[r];
      w.rep[i] = r;
   }
   memset(moved, 0, (size_t)w.n);
   for (i = 0; i < w.n; i++)
      if (w.rep[i] != was_rep[i])
         moved[i] = moved[w.rep[i]] = moved[was_rep[i]] = 1;
   for (i = told; i < force_n; i++)
   {
      moved[force_a[i]] = moved[w.rep[force_a[i]]] = 1;
      moved[force_b[i]] = moved[w.rep[force_b[i]]] = 1;
      moved[force_c[i]] = moved[w.rep[force_c[i]]] = 1;
   }
   }
   free(was); free(was_first); free(was_count); free(was_rep); free(moved);
   free(along); free(along_first); free(along_count);
   along = along_first = along_count = NULL; along_n = along_cap = 0;
   free(fr); free(fr_first); free(fr_count); free(rg_first); free(rg_count);
   vert_xy = (float *)malloc(sizeof(float) * 2 * ((size_t)numvertexes + 1));
   for (i = 0; i < numvertexes; i++)
   {
      int r = vid[i];
      while (w.rep[r] != r) r = w.rep[r];
      vert_xy[i * 2]     = (float)w.x[r];
      vert_xy[i * 2 + 1] = (float)w.y[r];
   }

   free(w.x); free(w.y); free(w.rep); free(w.next_fine);
   free(w.head_fine); free(w.near_at); free(w.near_first); free(pt_id); free(vid); free(used); free(rg);
   free(raw_xy);   raw_xy = NULL;  raw_n = raw_cap = 0;
   free(fin_ring); free(fin_out); free(fin_cand); free(fin_t);
   fin_ring = fin_out = fin_cand = NULL; fin_t = NULL; fin_cap = 0;
   free(force_a); free(force_b); free(force_c);
   force_a = force_b = force_c = NULL; force_n = force_cap = 0;
   free(inside_first); free(inside_line);
   inside_first = inside_line = NULL;
}

/* --- node boxes --------------------------------------------------------
 * A WAD's node boxes hold the segs alone; a leaf reaches further than
 * its segs wherever a partition bounds it, so the walk tests boxes made
 * from the polygons instead. */

static void box_add(fixed_t *box, fixed_t x, fixed_t y)
{
   if (x < box[BOXLEFT])   box[BOXLEFT]   = x;
   if (x > box[BOXRIGHT])  box[BOXRIGHT]  = x;
   if (y < box[BOXBOTTOM]) box[BOXBOTTOM] = y;
   if (y > box[BOXTOP])    box[BOXTOP]    = y;
}

/* a map unit as a corner of a box, as far out as there is a number for */
static fixed_t box_unit(double at)
{
   return (at < -32768.0 ? -32768 : at > 32767.0 ? 32767 : (int)at) * FRACUNIT;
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
         box_add(box, box_unit(floor(xy[i * 2] - 1.0f)), box_unit(floor(xy[i * 2 + 1] - 1.0f)));
         box_add(box, box_unit(ceil(xy[i * 2] + 1.0f)),  box_unit(ceil(xy[i * 2 + 1] + 1.0f)));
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
      fixed_t *b = walk_part[child].box[i];
      box_fill(nodes[child].children[i], b, depth + 1);
      if (b[BOXLEFT] <= b[BOXRIGHT])
      {
         box_add(box, b[BOXLEFT], b[BOXBOTTOM]);
         box_add(box, b[BOXRIGHT], b[BOXTOP]);
      }
   }
}

/* A sector's floor is where its nodes do not know it to be. */
static void lip_tell(int id)
{
   const float z = HW_F(sectors[id].floorheight);
   int sub, num;
   lip_floor[id] = sectors[id].floorheight;
   for (sub = lip_sub[id]; sub >= 0; sub = lip_next[sub])
      for (num = lip_up[sub]; num >= 0; num = lip_node[num].up)
      {
         lip_node_t *n = &lip_node[num];
         if (z >= n->lowest && z <= n->highest)
            break;
         if (z < n->lowest)
            n->lowest = z;
         if (z > n->highest)
            n->highest = z;
      }
}

static void lip_level(void)
{
   int i, k;
   if (!lip_node || !(lip_floor = (fixed_t *)malloc(sizeof(int)
               * ((size_t)numsectors * 2 + (size_t)numsubsectors * 2))))
      return;
   lip_sub  = (int *)lip_floor + numsectors;
   lip_next = lip_sub + numsectors;
   lip_up   = lip_next + numsubsectors;
   for (i = 0; i < numsectors; i++)
      lip_sub[i] = -1;
   for (i = 0; i < numsubsectors; i++)
   {
      const int id = (int)(subsectors[i].sector - sectors);
      lip_up[i]   = -1;
      lip_next[i] = lip_sub[id];
      lip_sub[id] = i;
   }
   for (i = 0; i < numnodes; i++)
   {
      lip_node[i].lowest  = 1.0e9f;
      lip_node[i].highest = -1.0e9f;
      lip_node[i].up      = -1;
   }
   for (i = 0; i < numnodes; i++)
      for (k = 0; k < 2; k++)
      {
         const unsigned num = lip_node[i].child[k];
         if (!(num & NF_SUBSECTOR))
            lip_node[num].up = i;
         else if ((int)(num & ~NF_SUBSECTOR) < numsubsectors)
            lip_up[num & ~NF_SUBSECTOR] = i;
      }
   for (i = 0; i < numsectors; i++)
      lip_tell(i);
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
      if (len < 1.0 / 64.0 || seg_po[sub->firstline + i])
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
            if (len < 1.0 / 64.0 || seg_po[sub->firstline + i])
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

static void keep_free(void);
static void keep_level(int nctx);

/* The sector whose planes a subsector shows, by its number: its own but
 * where it goes over into another with no line between them, or with one
 * that has a single sector on both sides.  Software ends a plane only at
 * a line between two sectors, so there the floor and the ceiling around
 * it go on: what stands on it floats, or wades. */
static int *sub_plane;
/* Of each sector, one beside it with no texture on the step up to its
 * floor, or down to its ceiling: -1 if there is none. */
static int *sec_under, *sec_over;
/* the segs of each line: line_seg[line_first[n]] up to the next one's */
static int *line_first, *line_seg;
/* What a sprite is held against (hw_sprite_cols), close together: a line's
 * right, top, left and bottom, and a seg's start and way in the order of
 * line_seg. */
static fixed_t (*line_box)[4];
static float   (*line_run)[4];

/* the ground a subsector's floor and walls cover: x0 y0 x1 y1 */
static float *sub_box;

static void sub_box_add(float *b, const float *xy, int n)
{
   for (; n > 0; n--, xy += 2)
   {
      if (xy[0] < b[0]) b[0] = xy[0];
      if (xy[1] < b[1]) b[1] = xy[1];
      if (xy[0] > b[2]) b[2] = xy[0];
      if (xy[1] > b[3]) b[3] = xy[1];
   }
}

static void sub_boxes(void)
{
   int i, k;
   sub_box = (float *)malloc(sizeof(float) * 4 * ((size_t)numsubsectors + 1));
   for (i = 0; sub_box && i < numsubsectors; i++)
   {
      float *b = sub_box + (size_t)i * 4;
      b[0] = b[1] = 1e30f;
      b[2] = b[3] = -1e30f;
      sub_box_add(b, sub_xy + sub_first[i] * 2, sub_count[i]);
      for (k = sub_extra[i]; k >= 0; k = xf_next[k])
         sub_box_add(b, sub_xy + xf_first[k] * 2, xf_count[k]);
      for (k = 0; k < subsectors[i].numlines; k++)
      {
         const seg_t *seg = &segs[subsectors[i].firstline + k];
         float xy[4];
         xy[0] = HW_F(seg->v1->x); xy[1] = HW_F(seg->v1->y);
         xy[2] = HW_F(seg->v2->x); xy[3] = HW_F(seg->v2->y);
         sub_box_add(b, xy, 2);
      }
      /* the mesh has its corners a little off the map's */
      b[0] -= 2.0f; b[1] -= 2.0f;
      b[2] += 2.0f; b[3] += 2.0f;
   }
}

void HW_SceneFree(void)
{
   free(sub_xy);       sub_xy = NULL; sub_xy_n = sub_xy_cap = 0;
   free(walk_node);    walk_node = NULL;
   free(walk_part);    walk_part = NULL;
   free(lip_node);     lip_node = NULL;
   free(lip_floor);    lip_floor = NULL;  lip_sub = lip_next = lip_up = NULL;
   free(sub_first);    sub_first = NULL;
   free(sub_extra);    sub_extra = NULL;
   free(xf_first);     xf_first = NULL;
   free(xf_count);     xf_count = NULL;
   free(xf_next);      xf_next = NULL;  xf_n = xf_cap = 0;
   free(seg_split_first); seg_split_first = NULL;
   free(seg_split_count); seg_split_count = NULL;
   free(seg_po);       seg_po = NULL;
   free(seg_sub);      seg_sub = NULL;
   free(vert_xy);      vert_xy = NULL;
   free(vs_first);     vs_first = NULL;
   free(vs_sec);       vs_sec = NULL;
   free(split_xy);     split_xy = NULL; split_n = split_cap = 0;
   free(sub_count);    sub_count = NULL;
   free(sec_stamp);    sec_stamp = NULL;
   free(vis_secs);     vis_secs = NULL; num_vis_secs = 0;
   free(sky_top);      sky_top = NULL;
   walk_done.gen = 0;
   keep_free();
   free(sub_box);      sub_box = NULL;
   free(sub_plane);    sub_plane = NULL;
   free(sec_under);    sec_under = NULL;
   free(sec_over);     sec_over = NULL;
   free(line_first);   line_first = NULL;
   free(line_seg);     line_seg = NULL;
   free(line_box);     line_box = NULL;
   free(line_run);     line_run = NULL;
   free(hw_vis_subs);  hw_vis_subs = NULL;
   free(hw_vis_things); hw_vis_things = NULL;
   free(spr_mem);      spr_mem = NULL;    spr_look = NULL;
   spr_sets = 0;
   free(vert_ang);     vert_ang = NULL;
   free(walk_seg);     walk_seg = NULL;
   free(walk_first);   walk_first = NULL;
   free(walk_sec);     walk_sec = NULL;
   free(walk_seen);    walk_seen = NULL;
   vis_things_cap = 0;
}

/* The sector in front of a seg as software has it: that of the subsector
 * the seg is in, which where one was made of no width can be another than
 * the seg's side says. */
static const sector_t *seg_front(const seg_t *seg)
{
   if (seg_sub && seg >= segs && seg < segs + numsegs && !seg_po[seg - segs] && seg_sub[seg - segs] >= 0)
      return subsectors[seg_sub[seg - segs]].sector;
   return seg->frontsector;
}

/* --- floors software lets run on ---------------------------------------- */

/* The sector whose planes end at a point on a line, seen from (ix, iy), or
 * -1 where no line ends any.  It is the one of the subsector the line's seg
 * is in, not the one beside it: a node builder may leave the seg in a
 * subsector of no width, and that one can be of another sector.  -2 is the
 * back of a wall: what is there has no part in the room in front of it. */
static int line_at(float x, float y, float ix, float iy)
{
   int bx, by, near_id = -1, shut = 0, side, k, seen[4];
   float best = 4.0f;
   /* a line this far off is farther than that however it rounds */
   const float lo_x = x - 4.0f, hi_x = x + 4.0f, lo_y = y - 4.0f, hi_y = y + 4.0f;
   for (side = 0; side < 4; side++)
   {
      const long *list;
      bx = P_BlockX((fixed_t)((x + (side & 1 ? 1.0f : -1.0f)) * 65536.0f), 0);
      by = P_BlockY((fixed_t)((y + (side & 2 ? 1.0f : -1.0f)) * 65536.0f), 0);
      seen[side] = -1;
      if (bx < 0 || by < 0 || bx >= bmapwidth || by >= bmapheight)
         continue;
      seen[side] = by * bmapwidth + bx;
      for (k = 0; seen[k] != seen[side]; k++)
         ;
      if (k < side)
         continue;
      for (list = blockmaplump + blockmap[by * bmapwidth + bx]; *list != -1; list++)
      {
         const line_t *l;
         const fixed_t *box;
         float px, py, dx, dy, len2, t, dist;
         int inside;
         if (*list < 0 || *list >= numlines)
            continue;
         box = line_box[*list];
         if (HW_F(box[0]) < lo_x || HW_F(box[1]) < lo_y || HW_F(box[2]) > hi_x || HW_F(box[3]) > hi_y)
            continue;
         l = &lines[*list];
         /* a polyobject's have none */
         if (l->frontsector == l->backsector || line_first[*list] == line_first[*list + 1])
            continue;
         px = HW_F(l->v1->x); py = HW_F(l->v1->y);
         dx = HW_F(l->dx);    dy = HW_F(l->dy);
         len2 = dx * dx + dy * dy;
         t = len2 > 0.0f ? ((x - px) * dx + (y - py) * dy) / len2 : 0.0f;
         t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
         px += dx * t - x; py += dy * t - y;
         dist = px * px + py * py;
         if (dist > best || (near_id >= 0 && dist >= best))
            continue;
         /* the piece of it that is there, on the side asked from */
         inside = (ix - HW_F(l->v1->x)) * dy - (iy - HW_F(l->v1->y)) * dx > 0.0f;
         if (!l->backsector && !inside && t > 0.0f && t < 1.0f)
            shut = 1;
         for (k = line_first[*list]; k < line_first[*list + 1]; k++)
         {
            const seg_t *seg = &segs[line_seg[k]];
            float a = (HW_F(seg->v1->x) - x) * dx + (HW_F(seg->v1->y) - y) * dy;
            float b = (HW_F(seg->v2->x) - x) * dx + (HW_F(seg->v2->y) - y) * dy;
            if ((b > a) != inside || seg_sub[line_seg[k]] < 0
                  || (inside ? a > 0.0f || b < 0.0f : b > 0.0f || a < 0.0f))
               continue;
            near_id = (int)(subsectors[seg_sub[line_seg[k]]].sector - sectors);
            best    = dist;
            break;
         }
      }
   }
   return near_id < 0 && shut ? -2 : near_id;
}

/* Subsectors of one sector that run into each other: how much of the edge
 * has a line that ends its planes, how much goes over into another sector
 * without, and into which most. */
typedef struct
{
   int   of;                 /* the one it is counted with */
   int   around;
   float lined, open, votes;
} subrun_t;

static int run_of(subrun_t *run, int i)
{
   while (run[i].of != i)
      i = run[i].of = run[run[i].of].of;
   return i;
}

/* whether a subsector's polygon, which its walls have cut, is at a point
 * that its nodes lead to */
static int sub_is_at(int num, float x, float y)
{
   const float *xy = sub_xy + sub_first[num] * 2;
   int i;
   for (i = 1; i + 1 < sub_count[num]; i++)
   {
      const float dx = xy[i * 2 + 2] - xy[i * 2], dy = xy[i * 2 + 3] - xy[i * 2 + 1];
      const float in = (xy[0] - xy[i * 2]) * dy - (xy[1] - xy[i * 2 + 1]) * dx;
      const float at = (x - xy[i * 2]) * dy - (y - xy[i * 2 + 1]) * dx;
      if ((in < 0.0f ? -at : at) < -(float)(fabs(dx) + fabs(dy)))
         return 0;                  /* a unit out, or so */
   }
   return sub_count[num] > 3;
}

static void sub_planes(void)
{
   subrun_t *run = (subrun_t *)malloc(sizeof(*run) * ((size_t)numsubsectors + 1));
   int *ends = (int *)malloc(sizeof(int) * ((size_t)sub_xy_n + 1));   /* line_at of each edge */
   float *all = (float *)calloc((size_t)numsectors * 2 + 2, sizeof(float));   /* a sector's open, lined */
   fixed_t *far_z = (fixed_t *)malloc(sizeof(fixed_t) * ((size_t)numsectors * 2 + 2));
   int i, k, pass;
   sub_plane = (int *)malloc(sizeof(int) * ((size_t)numsubsectors + 1));
   sec_under = (int *)malloc(sizeof(int) * ((size_t)numsectors + 1));
   sec_over  = (int *)malloc(sizeof(int) * ((size_t)numsectors + 1));
   for (i = 0; sec_under && sec_over && i < numsectors; i++)
      sec_under[i] = sec_over[i] = -1;
   /* The one that leads to the lowest, which is the one to be seen past the
    * others: where it is over the view too, it is its own that is next. */
   for (i = 0; far_z && i < numsectors; i++)
   {
      far_z[i * 2]     = sectors[i].floorheight;
      far_z[i * 2 + 1] = sectors[i].ceilingheight;
   }
   for (pass = 0; sec_under && sec_over && far_z && pass < 16; pass++)
   {
      int more = 0;
      for (i = 0; i < numsegs; i++)
      {
         const seg_t *seg = &segs[i];
         const sector_t *f, *b = seg->backsector;
         int id, by;
         if (!b || seg->miniseg || !seg->linedef || !seg->sidedef || seg_po[i])
            continue;
         f = seg_front(seg);
         if (f == b)
            continue;
         id = (int)(b - sectors);
         by = (int)(f - sectors);
         if (!seg->sidedef->bottomtexture && far_z[by * 2] < (sec_under[id] < 0 ? INT_MAX : far_z[id * 2]))
         {
            sec_under[id] = by;
            if (far_z[by * 2] < far_z[id * 2])
               far_z[id * 2] = far_z[by * 2];
            more = 1;
         }
         if (!seg->sidedef->toptexture && far_z[by * 2 + 1] > (sec_over[id] < 0 ? INT_MIN : far_z[id * 2 + 1]))
         {
            sec_over[id] = by;
            if (far_z[by * 2 + 1] > far_z[id * 2 + 1])
               far_z[id * 2 + 1] = far_z[by * 2 + 1];
            more = 1;
         }
      }
      if (!more)
         break;
   }
   for (i = 0; sub_plane && i < numsubsectors; i++)
      sub_plane[i] = (int)(subsectors[i].sector - sectors);
   for (i = 0; run && i < numsubsectors; i++)
   {
      memset(&run[i], 0, sizeof(run[i]));
      run[i].of     = i;
      run[i].around = -1;
   }
   /* first what runs into what of the same sector, then what is around */
   for (pass = 0; ends && sub_plane && run && seg_sub && line_first && line_box && blockmap && pass < 2; pass++)
      for (i = 0; i < numsubsectors; i++)
      {
         const float *xy = sub_xy + sub_first[i] * 2;
         int own = (int)(subsectors[i].sector - sectors);
         /* the first corner is the middle, and the second comes again last */
         for (k = 1; k + 1 < sub_count[i]; k++)
         {
            float dx = xy[k * 2 + 2] - xy[k * 2], dy = xy[k * 2 + 3] - xy[k * 2 + 1];
            float len = (float)sqrt(dx * dx + dy * dy);
            float x = (xy[k * 2 + 2] + xy[k * 2]) * 0.5f, y = (xy[k * 2 + 3] + xy[k * 2 + 1]) * 0.5f;
            float side = (x - xy[0]) * dy - (y - xy[1]) * dx < 0.0f ? -0.5f : 0.5f;
            subrun_t *r;
            int id;
            if (len < 1.0f)
               continue;
            if (!pass)
               ends[sub_first[i] + k] = line_at(x, y, xy[0], xy[1]);
            id = ends[sub_first[i] + k];
            if (pass && (id == own || id == -2))
               run[run_of(run, i)].lined += len;
            if (id == own || id == -2)
               continue;
            if (id < 0)
            {
               const float ox = x + dy / len * side, oy = y - dx / len * side;
               int other = (int)(R_PointInSubsector((fixed_t)(ox * 65536.0f),
                        (fixed_t)(oy * 65536.0f)) - subsectors);
               if (!sub_is_at(other, ox, oy))
                  continue;
               id = (int)(subsectors[other].sector - sectors);
               if (id == own)
               {
                  if (!pass)
                     run[run_of(run, other)].of = run_of(run, i);
                  continue;
               }
            }
            if (!pass)
               continue;
            r = &run[run_of(run, i)];
            r->open += len;
            if (id == r->around)
               r->votes += len;
            else if (len > r->votes)
            {
               r->around = id;
               r->votes  = len - r->votes;
            }
            else
               r->votes -= len;
         }
      }
   for (i = 0; all && run && i < numsubsectors; i++)
   {
      int id = (int)(subsectors[i].sector - sectors);
      all[id * 2]     += run[i].open;
      all[id * 2 + 1] += run[i].lined;
   }
   /* The most of it, and more of it than of the other's: of two that go
    * over into each other the one with lines has the planes. */
   for (i = 0; sub_plane && all && run && i < numsubsectors; i++)
   {
      const subrun_t *r = &run[run_of(run, i)];
      const float *o = r->around >= 0 ? &all[r->around * 2] : NULL;
      if (o && r->open >= 8.0f && r->open > r->lined * 1.2f
            && r->open * (o[1] + 1.0f) > (r->lined + 1.0f) * o[0])
         sub_plane[i] = r->around;
   }
   free(run);
   free(ends);
   free(all);
   free(far_z);
}

static void line_segs(void)
{
   int i, n;
   line_first = (int *)calloc((size_t)numlines + 2, sizeof(int));
   line_seg   = (int *)malloc(sizeof(int) * ((size_t)numsegs + 1));
   if (!line_first || !line_seg)
      return;
   for (i = 0; i < numsegs; i++)
      if (!segs[i].miniseg && segs[i].linedef && !seg_po[i])
         line_first[segs[i].linedef - lines + 2]++;
   for (i = 1; i <= numlines; i++)
      line_first[i + 1] += line_first[i];
   for (i = 0; i < numsegs; i++)
      if (!segs[i].miniseg && segs[i].linedef && !seg_po[i])
      {
         n = (int)(segs[i].linedef - lines) + 1;
         line_seg[line_first[n]++] = i;
      }
   line_box = (fixed_t (*)[4])malloc(sizeof(*line_box) * ((size_t)numlines + 1));
   line_run = (float (*)[4])malloc(sizeof(*line_run) * ((size_t)numsegs + 1));
   if (!line_box || !line_run)
      return;
   for (i = 0; i < numlines; i++)
   {
      line_box[i][0] = lines[i].bbox[BOXRIGHT];
      line_box[i][1] = lines[i].bbox[BOXTOP];
      line_box[i][2] = lines[i].bbox[BOXLEFT];
      line_box[i][3] = lines[i].bbox[BOXBOTTOM];
   }
   for (i = 0; i < line_first[numlines]; i++)
   {
      const seg_t *seg = &segs[line_seg[i]];
      line_run[i][0] = HW_F(seg->v1->x);
      line_run[i][1] = HW_F(seg->v1->y);
      line_run[i][2] = HW_F(seg->v2->x) - line_run[i][0];
      line_run[i][3] = HW_F(seg->v2->y) - line_run[i][1];
   }
}

/* The highest ceiling of the level: nothing is to be hidden above it. */
static float level_top;

/* The sets a level of so many things may want: one block for them all. */
static void hw_sprites_level(int nthings)
{
   const size_t cut = SPR_QUADS + SPR_THINGS;
   const size_t each = (sizeof(hw_sprow_t) + sizeof(float) + sizeof(hw_spredge_t)) * cut
      + sizeof(float) * SPR_QUADS + sizeof(hw_bydist_t) * 2 * SPR_THINGS
      + sizeof(int) * SPR_WIDE * SPR_THINGS + sizeof(hw_sprpart_t) * SPR_ROWS * SPR_COLS;
   int n = nthings / SPR_THINGS + 1, i;
   char *at;
   if (n > SPR_SETS)
      n = SPR_SETS;
   spr_mem = at = (char *)malloc(each * (size_t)(n + 1) + sizeof(hw_drawn_t) * SPR_THINGS * (size_t)(n > 1 ? n * 2 : n));
   if (!at)
      return;
   for (i = 0; i <= n; i++)
   {
      hw_sprset_t *s = &spr_set[i];
      s->drawn = NULL;          /* the last one's are those of another */
      if (i < n)
      {
         s->drawn = (hw_drawn_t *)at;  at += sizeof(hw_drawn_t) * SPR_THINGS;
      }
      s->row      = (hw_sprow_t *)at;   at += sizeof(hw_sprow_t) * cut;
      s->row_at   = (float *)at;        at += sizeof(float) * cut;
      s->edge     = (hw_spredge_t *)at; at += sizeof(hw_spredge_t) * cut;
      s->dist     = (float *)at;        at += sizeof(float) * SPR_QUADS;
      s->by_dist  = (hw_bydist_t *)at;  at += sizeof(hw_bydist_t) * SPR_THINGS;
      s->by_dist2 = (hw_bydist_t *)at;  at += sizeof(hw_bydist_t) * SPR_THINGS;
      s->in_strip = (int *)at;          at += sizeof(int) * SPR_WIDE * SPR_THINGS;
      s->part     = (hw_sprpart_t *)at; at += sizeof(hw_sprpart_t) * SPR_ROWS * SPR_COLS;
   }
   if (n > 1)
      spr_look = (hw_drawn_t *)at;
   spr_sets = n;
}

/* once it is known which segs are a polyobject's: those are not in here */
static void walk_make(void)
{
   int i, k, n = 0;
   walk_seg   = (walk_seg_t *)malloc(((size_t)numsegs + 1) * sizeof(*walk_seg));
   walk_first = (int *)malloc(((size_t)numsubsectors + 1) * sizeof(*walk_first));
   walk_sec   = (walk_sec_t *)calloc((size_t)numsectors + 1, sizeof(*walk_sec));
   walk_seen  = (unsigned char *)calloc((size_t)numsegs + 1, 1);
   for (i = 0; walk_seg && walk_first && walk_sec && walk_seen && vert_ang && i < numsubsectors; i++)
   {
      walk_first[i] = n;
      for (k = subsectors[i].firstline; k < (int)subsectors[i].firstline + (int)subsectors[i].numlines; k++)
      {
         const seg_t *seg = &segs[k];
         walk_seg_t *w = &walk_seg[n];
         if (seg->miniseg || !seg->linedef || !seg->sidedef || seg_po[k])
            continue;
         w->v1   = (int)(seg->v1 - vertexes);
         w->v2   = (int)(seg->v2 - vertexes);
         w->seg  = k;
         w->back = seg->backsector ? (int)(seg->backsector - sectors) : -1;
         if (w->v1 < 0 || w->v1 >= numvertexes || w->v2 < 0 || w->v2 >= numvertexes)
            break;
         n++;
      }
      if (k < (int)subsectors[i].firstline + (int)subsectors[i].numlines)
         break;
   }
   if (i < numsubsectors)
   {
      free(walk_seg);
      walk_seg = NULL;
      return;
   }
   walk_first[i] = n;
}

void HW_SceneLevel(void)
{
   double box[8];
   double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
   int i, nthings = 0;
   thinker_t *th;

   HW_SceneFree();
   /* the glow tables, made here and only read while drawing */
   (void)U_GlowForFlat(0);
   R_GlowLinesBuild();
   sub_first   = (int *)calloc((size_t)numsubsectors + 1, sizeof(int));
   sub_count   = (int *)calloc((size_t)numsubsectors + 1, sizeof(int));
   sub_extra   = (int *)malloc(sizeof(int) * ((size_t)numsubsectors + 1));
   seg_split_first = (int *)calloc((size_t)numsegs + 1, sizeof(int));
   seg_split_count = (unsigned char *)calloc((size_t)numsegs + 1, 1);
   seg_sub         = (int *)malloc(sizeof(int) * ((size_t)numsegs + 1));
   for (i = 0; seg_sub && i < numsegs; i++)
      seg_sub[i] = -1;
   for (i = 0; seg_sub && i < numsubsectors; i++)
   {
      int k;
      for (k = 0; k < subsectors[i].numlines; k++)
         seg_sub[subsectors[i].firstline + k] = i;
   }
   seg_po          = (unsigned char *)calloc((size_t)numsegs + 1, 1);
   for (i = 0; polyobjs && i < po_NumPolyobjs; i++)
   {
      int k;
      for (k = 0; k < polyobjs[i].numsegs; k++)
         if (polyobjs[i].segs[k] >= segs && polyobjs[i].segs[k] < segs + numsegs)
            seg_po[polyobjs[i].segs[k] - segs] = 1;
   }
   for (i = 0; i <= numsubsectors; i++)
      sub_extra[i] = -1;
   sec_stamp   = (unsigned *)calloc((size_t)numsectors + 1, sizeof(unsigned));
   vis_secs    = (int *)malloc(sizeof(int) * ((size_t)numsectors + 1));
   sky_top     = numskyboxes ? (fixed_t *)malloc(sizeof(fixed_t) * ((size_t)numsectors + 1)) : NULL;
   hw_vis_subs = (int *)malloc(sizeof(int) * ((size_t)numsubsectors + 1));
   stamp = 0;
   level_top = -32768.0f;
   for (i = 0; i < numsectors; i++)
      if (level_top < HW_F(sectors[i].ceilingheight))
         level_top = HW_F(sectors[i].ceilingheight);
   /* room under the caps of hw_sky_cap for what stands taller */
   if (sector_portals_active || line_portals_active)
      level_top += 512.0f;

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
   /* the sectors around each vertex */
   {
      int k, pass, *fill;
      vs_first = (int *)calloc((size_t)numvertexes + 2, sizeof(int));
      fill     = (int *)calloc((size_t)numvertexes + 2, sizeof(int));
      vs_sec   = NULL;
      for (pass = 0; pass < 2; pass++)
      {
         for (k = 0; k < numsegs; k++)
         {
            int e;
            if (segs[k].miniseg || !segs[k].linedef || seg_po[k])
               continue;
            for (e = 0; e < 4; e++)
            {
               const sector_t *sec = (e & 1) ? segs[k].backsector : segs[k].frontsector;
               int v = (int)(((e & 2) ? segs[k].v2 : segs[k].v1) - vertexes);
               if (!sec || v < 0 || v >= numvertexes)
                  continue;
               if (!pass)
                  vs_first[v + 1]++;
               else
               {
                  int q, id = (int)(sec - sectors), have = 0;
                  for (q = vs_first[v]; q < fill[v]; q++)
                     if (vs_sec[q] == id)
                        have = 1;
                  if (!have)
                     vs_sec[fill[v]++] = id;
               }
            }
         }
         if (!pass)
         {
            for (k = 0; k < numvertexes; k++)
               vs_first[k + 1] += vs_first[k];
            vs_sec = (int *)malloc(sizeof(int) * (size_t)(vs_first[numvertexes] + 1));
            memcpy(fill, vs_first, sizeof(int) * (size_t)(numvertexes + 1));
         }
      }
      /* fill[v] is where vertex v's list ends: fewer than was counted */
      for (k = 0; k < numvertexes; k++)
         for (i = fill[k]; i < vs_first[k + 1]; i++)
            vs_sec[i] = -1;
      free(fill);
   }
   line_segs();
   sub_planes();
   if (!(hw_caps & HW_CAP_VERTEX_LIGHT))
   {
      sub_boxes();
      if (hw_caps & HW_CAP_STORE)
         keep_level(HW_KEEP_CTX);
   }
   if (numnodes > 0)
   {
      fixed_t all[4];
      walk_node = (walk_node_t *)calloc((size_t)numnodes, sizeof(*walk_node));
      walk_part = (walk_part_t *)malloc(sizeof(*walk_part) * (size_t)numnodes);
      lip_node  = (lip_node_t *)malloc(sizeof(*lip_node) * (size_t)numnodes);
      for (i = 0; i < numnodes; i++)
      {
         walk_part_t *w = &walk_part[i];
         w->x  = nodes[i].x;  w->y  = nodes[i].y;
         w->dx = nodes[i].dx; w->dy = nodes[i].dy;
         w->child[0] = nodes[i].children[0];
         w->child[1] = nodes[i].children[1];
         if (lip_node)
         {
            lip_node_t *l = &lip_node[i];
            l->nx = HW_F(w->dx);
            l->ny = HW_F(w->dy);
            l->k  = HW_F(w->y) * l->nx - HW_F(w->x) * l->ny;
            l->x  = HW_F(w->x);
            l->y  = HW_F(w->y);
            /* it rounds what it compares to whole numbers */
            l->off      = (float)(1.1 + (fabs(l->nx) + fabs(l->ny)) * 0.04);
            /* one that is no whole number long is taken for one that is */
            l->off_at   = (w->dx | w->dy) & (FRACUNIT - 1) ? 2.0f : 0.0f;
            l->child[0] = w->child[0];
            l->child[1] = w->child[1];
         }
      }
      box_fill((unsigned)(numnodes - 1), all, 0);
      lip_level();
   }

   /* room for the things in view: what the level starts with and a good
    * deal more, grown only at a load */
   for (th = thinkercap.next; th != &thinkercap; th = th->next)
      nthings++;
   vis_things_cap = nthings * 2 + 4096;
   hw_vis_things  = (struct mobj_s **)calloc((size_t)vis_things_cap + THINGS_AHEAD, sizeof(*hw_vis_things));
   vert_ang       = (hw_vertang_t *)calloc((size_t)numvertexes + 1, sizeof(*vert_ang));
   walk_make();
   hw_sprites_level(nthings);
}

/* --- what is kept in the renderer's store ------------------------------ */

/* A subsector's own walls and planes are made once, both sides of each,
 * and drawn from the renderer's store until something they were made
 * from changes.  What that is has a count that goes up with it: a
 * sector's shape, for every sector around the subsector, its own
 * sector's look, and its segs' sides.  The counts only rise, so their
 * sum is the same only when nothing did.
 *
 * On the frame the sum changes the subsector is drawn as ever, and made
 * to be kept on the next one that finds it still: a door on the move or
 * a flickering light costs what it did, and the store is not written
 * for it.  A 3D floor's shape and look are those of its control sector
 * and count for the sectors it is in, and deep water is what
 * R_FakeFlat makes of it, seen from where the view is: above it, under
 * it or over the ceiling.  Portals and polyobjects are not kept, nor is
 * anything on a frame whose vertices carry more than the level: a
 * colormap.  Dynamic lights and what glows draw the kept vertices again. */
typedef struct
{
   fixed_t fh, ch, fx, fy, cx, cy;
   fixed_t rfh, rch, bfh, bch;          /* deep water's: its own, and from beyond */
   const secplane_t *fslope, *cslope;   /* they stay as the level made them */
   int fpic, cpic, ftrans, ctrans, bcpic;
   int light, flight, clight;
   int rlight, rcpic;                   /* deep water's own, for hw_marks */
   fixed_t rcx, rcy;
   int odd;                 /* 1: not kept, nor what is around it; 2: not kept */
   unsigned shape, look;    /* counts */
   unsigned slabs;          /* what its 3D floors add up to */
   unsigned slab_sides;     /* a count */
   int slab_first;          /* its run of keep_slab */
   unsigned stamp;
} keep_sec_t;

typedef struct
{
   int tex;                 /* of its sides, translated */
   fixed_t yo;
} keep_slab_t;

typedef struct
{
   fixed_t xo, yo;
   int tt, bt, mt;          /* translated */
} keep_side_t;

typedef struct
{
   unsigned kept;           /* the sum its prims were made at, 0: none */
   unsigned seen;           /* the sum it was last drawn at */
   unsigned made;           /* the frame it was last drawn unkept in */
   unsigned sum;            /* of its sectors' counts, as last collected */
   unsigned summed;         /* keep_gen then, 0: to be added up again */
   int sec_odd;             /* what they make of odd */
   unsigned sides;          /* its segs' count */
   unsigned looks;          /* of all its sectors, as last collected */
   unsigned skies;          /* looks when its skies were last looked at, and one */
   unsigned walls;          /* how many times one of its sides has changed */
   unsigned opens;          /* looks and walls when these were looked at, and one: */
   unsigned windows;        /* the segs that a sky may be over, a bit for each, the
                             * last for all from there (hw_sky_windows) */
   unsigned looked;         /* keep_tic when line portals were looked for */
   unsigned told;           /* and when its sides were looked at */
   unsigned char sides_odd;
   unsigned char moves;     /* it has a polyobject's segs */
   int odd;
   unsigned gaps;           /* walls without a texture, to look at each frame: a bit
                             * for each, the last for all from there */
   unsigned first, cap;     /* its run of the store */
   unsigned kfirst, kcap, nk;
} keep_sub_t;

#define KEEP_CTX_PRIMS 4096
#define KEEP_CTX_BUILT 1024
#define KEEP_COPIES    4096

unsigned hw_keep_drawn, hw_keep_made;
static keep_sec_t *keep_sec;
/* A side changes in a tic, or as a state is loaded: once for each (keep_tic)
 * all are gone through in the order they lie in, where much of the level is
 * in view, and else those of the subsectors that are.  Those that moved
 * between tics since the level began are at every frame.  The subsectors with
 * segs of one that has changed are told: side_sub[side_first[n]] on.  What
 * of a line shows is only another as the level is set up. */
static unsigned       keep_tic = 1, keep_walls_tic;
static int            keep_gametic = -1, keep_lines;
static int            keep_seen_subs;       /* in the last scene */
static unsigned       keep_gen, keep_last_gen;     /* see keep_ahead */
static unsigned       keep_reshaped;        /* how many times a sector was another shape */
static unsigned       keep_tells;           /* how many times one had another texture */
static keep_side_t   *side_was;
static int           *line_was, *side_first, *side_sub;
static int           *side_moves, num_moves;    /* those that did */
static unsigned char *side_pans, *seg_sky;
static keep_slab_t *keep_slab;
static keep_sub_t *keep_sub;
static int        *dep_first, *dep_sec;
static int        *near_first, *near_sub;      /* the other way about: by sector */
/* 1: an animation whose pictures are alike in all but what is on them.  It
 * is kept by its own number, and what it shows is looked up as it is drawn. */
static unsigned char *wall_moves, *flat_moves;

static int keep_wall(int tex)
{
   return wall_moves && wall_moves[tex] == 1 ? tex : texturetranslation[tex];
}

static int keep_is_moving(unsigned texref)
{
   int n = (int)HW_TEXREF_NUM(texref);
   if (HW_TEXREF_KIND(texref) == HW_TK_WALL)
      return wall_moves && wall_moves[n] == 1;
   return HW_TEXREF_KIND(texref) == HW_TK_FLAT && flat_moves && n < numflats && flat_moves[n] == 1;
}

static int keep_flat(int pic)
{
   return flat_moves && pic >= 0 && pic < numflats && flat_moves[pic] == 1 ? pic : HW_FLAT(pic);
}
static hw_kprim_t *keep_prims, *keep_kp;
static hw_built_t *keep_built;
static hw_keep_t  *keep_list;
static unsigned keep_size, keep_used, keep_pcap, keep_pused;
static unsigned keep_frame, keep_flushed;
static int keep_on, keep_full;

/* The same level, set up anew: its slopes are new ones, and may be where
 * another's was. */
void HW_SceneAgain(void)
{
   static const secplane_t none;
   int i;
   keep_tic++;
   keep_lines = 1;
   walk_done.gen = 0;
   if (walk_seen)
      memset(walk_seen, 0, (size_t)numsegs + 1);
   for (i = 0; keep_sec && i < numsectors; i++)
      if (keep_sec[i].fslope || keep_sec[i].cslope)
         keep_sec[i].fslope = keep_sec[i].cslope = &none;
}


static void keep_free(void)
{
   free(side_pans);  side_pans = NULL;
   free(side_was);   side_was = NULL;
   free(line_was);   line_was = NULL;
   free(side_first); side_first = NULL;
   free(side_sub);   side_sub = NULL;
   free(side_moves); side_moves = NULL; num_moves = 0;
   free(seg_sky);    seg_sky = NULL;
   free(keep_sec);   keep_sec = NULL;
   free(keep_slab);  keep_slab = NULL;
   free(keep_sub);   keep_sub = NULL;
   free(dep_first);  dep_first = NULL;
   free(wall_moves); wall_moves = NULL;
   free(flat_moves); flat_moves = NULL;
   free(dep_sec);    dep_sec = NULL;
   free(near_first); near_first = NULL;
   free(near_sub);   near_sub = NULL;
   keep_gen = 0;
   free(keep_prims); keep_prims = NULL;
   free(keep_kp);    keep_kp = NULL;
   free(keep_built); keep_built = NULL;
   free(keep_list);  keep_list = NULL;
   keep_size = keep_used = keep_pcap = keep_pused = 0;
   keep_on = keep_full = 0;
}

static void dep_add(int first, int *n, const sector_t *sec)
{
   int k, id;
   if (!sec)
      return;
   id = (int)(sec - sectors);
   for (k = first; k < *n; k++)
      if (dep_sec[k] == id)
         return;
   dep_sec[(*n)++] = id;
}

/* the sectors each subsector's shape hangs on: its own, those behind its
 * segs, and those that meet at their ends (hw_heights) */
/* the frames of an animation: `frames`, or from `base` on */
static void keep_moves(int istexture, const int *frames, int base, int num)
{
   unsigned char *moves = istexture ? wall_moves : flat_moves;
   int i, alike = 1, all = istexture ? numtextures : numflats;
   float w, h, w0 = 0.0f, h0 = 0.0f;
   for (i = 0; i < num; i++)
   {
      int n = frames ? frames[i] : base + i;
      if (n < 0 || n >= all)
         return;
      HW_TexSize(HW_TEXREF(istexture ? HW_TK_WALL : HW_TK_FLAT, n), &w, &h);
      if (!i)
      {
         w0 = w; h0 = h;
      }
      if (w != w0 || h != h0 || moves[n]
            || (istexture ? U_BrightmaskForTexture(n) != NULL || U_GlowForWallTexture(n) != NULL
               : U_BrightmaskForFlat(n) != NULL || U_GlowForFlat(n) != NULL))
         alike = 0;
   }
   for (i = 0; i < num; i++)
      moves[frames ? frames[i] : base + i] = alike ? 1 : 2;
}

static int keep_has_side(const seg_t *seg)
{
   return !seg->miniseg && seg->linedef && seg->sidedef;
}

static void keep_level(int nctx)
{
   int i, k, e, q, n = 0, slabs = 0;
   unsigned slab_v = 0, slab_p = 0;
   size_t room = 1;
   const ffloor_t *ff;

   for (i = 0; i < numsubsectors; i++)
   {
      room += 2;                    /* its sector, and the one of its planes */
      for (ff = subsectors[i].sector->ffloors; ff; ff = ff->next)
      {
         slab_v += (unsigned)subsectors[i].numlines * 2u + 4u;
         slab_p += 2u;
      }
      for (k = 0; k < subsectors[i].numlines; k++)
      {
         const seg_t *seg = &segs[subsectors[i].firstline + k];
         room++;
         for (ff = seg->backsector ? seg->backsector->ffloors : NULL; ff; ff = ff->next)
         {
            slab_v += 4u;
            slab_p++;
         }
         for (e = 0; e < 2; e++)
         {
            int v = (int)((e ? seg->v2 : seg->v1) - vertexes);
            if (v >= 0 && v < numvertexes)
               room += (size_t)(vs_first[v + 1] - vs_first[v]);
         }
      }
   }
   keep_size  = (unsigned)numsegs * 24u + (unsigned)numsubsectors * 16u + slab_v * 2u + 16384u;
   keep_pcap  = (unsigned)numsegs * 5u + (unsigned)numsubsectors * 6u + slab_p * 2u + 4096u;
   for (i = 0; i < numsectors; i++)
      for (ff = sectors[i].ffloors; ff; ff = ff->next)
         slabs++;
   keep_sec   = (keep_sec_t *)calloc((size_t)numsectors + 1, sizeof(*keep_sec));
   side_was   = (keep_side_t *)calloc((size_t)numsides + 1, sizeof(*side_was));
   line_was   = (int *)calloc((size_t)numlines + 1, sizeof(int));
   side_first = (int *)calloc((size_t)numsides + 2, sizeof(int));
   side_sub   = (int *)malloc(sizeof(int) * ((size_t)numsegs + 1));
   side_moves = (int *)malloc(sizeof(int) * ((size_t)numsides + 1));
   seg_sky    = (unsigned char *)calloc((size_t)numsegs + 1, 1);
   keep_slab  = (keep_slab_t *)calloc((size_t)slabs + 1, sizeof(*keep_slab));
   keep_sub   = (keep_sub_t *)calloc((size_t)numsubsectors + 1, sizeof(*keep_sub));
   side_pans  = (unsigned char *)calloc((size_t)numsides + 1, 1);
   keep_tic++;
   keep_lines = 1;
   dep_first  = (int *)calloc((size_t)numsubsectors + 1, sizeof(int));
   dep_sec    = (int *)malloc(room * sizeof(int));
   keep_prims = (hw_kprim_t *)malloc(sizeof(hw_kprim_t) * keep_pcap);
   keep_kp    = (hw_kprim_t *)malloc(sizeof(hw_kprim_t) * KEEP_CTX_PRIMS * (size_t)nctx);
   keep_built = (hw_built_t *)malloc(sizeof(hw_built_t) * KEEP_CTX_BUILT * (size_t)nctx);
   keep_list  = (hw_keep_t *)malloc(sizeof(hw_keep_t) * KEEP_COPIES);
   if (!keep_sec || !side_was || !line_was || !side_first || !side_sub || !side_moves || !seg_sky || !keep_slab || !keep_sub || !side_pans || !dep_first || !dep_sec || !keep_prims
         || !keep_kp || !keep_built || !keep_list)
   {
      keep_free();
      return;
   }
   wall_moves = (unsigned char *)calloc((size_t)numtextures + 1, 1);
   flat_moves = (unsigned char *)calloc((size_t)numflats + 1, 1);
   if (wall_moves && flat_moves)
   {
      const int *frames;
      int istexture, base, num;
      for (i = 0; P_HWAnimRange(i, &istexture, &base, &num); i++)
         keep_moves(istexture, NULL, base, num);
      for (i = 0; U_HWZAnim(i, &istexture, &frames, &num); i++)
         keep_moves(istexture, frames, 0, num);
   }
   for (i = 0, k = 0; i < numsectors; i++)
   {
      keep_sec[i].slab_first = k;
      for (ff = sectors[i].ffloors; ff; ff = ff->next)
         k++;
   }
   for (i = 0; i < numsubsectors; i++)
   {
      dep_first[i] = n;
      dep_add(dep_first[i], &n, subsectors[i].sector);
      if (sub_plane)
         dep_add(dep_first[i], &n, &sectors[sub_plane[i]]);
      for (k = 0; k < subsectors[i].numlines; k++)
      {
         const seg_t *seg = &segs[subsectors[i].firstline + k];
         dep_add(dep_first[i], &n, seg->backsector);
         for (e = 0; e < 2; e++)
         {
            int v = (int)((e ? seg->v2 : seg->v1) - vertexes);
            if (v < 0 || v >= numvertexes)
               continue;
            for (q = vs_first[v]; q < vs_first[v + 1]; q++)
               if (vs_sec[q] >= 0)
                  dep_add(dep_first[i], &n, &sectors[vs_sec[q]]);
         }
      }
   }
   dep_first[numsubsectors] = n;
   near_first = (int *)calloc((size_t)numsectors + 2, sizeof(int));
   near_sub   = (int *)malloc(sizeof(int) * ((size_t)n + 1));
   if (!near_first || !near_sub)
   {
      keep_free();
      return;
   }
   for (i = 0; i < n; i++)
      near_first[dep_sec[i] + 2]++;
   for (i = 1; i <= numsectors; i++)
      near_first[i + 1] += near_first[i];
   for (i = 0; i < numsubsectors; i++)
      for (k = dep_first[i]; k < dep_first[i + 1]; k++)
         near_sub[near_first[dep_sec[k] + 1]++] = i;
   for (i = 0; i < numsubsectors; i++)
      for (k = subsectors[i].firstline; k < (int)subsectors[i].firstline + (int)subsectors[i].numlines; k++)
         if (keep_has_side(&segs[k]))
         {
            side_first[segs[k].sidedef - sides + 2]++;
            keep_sub[i].moves |= seg_po[k] != 0;
         }
   for (i = 1; i <= numsides; i++)
      side_first[i + 1] += side_first[i];
   for (i = 0; i < numsubsectors; i++)
      for (k = subsectors[i].firstline; k < (int)subsectors[i].firstline + (int)subsectors[i].numlines; k++)
         if (keep_has_side(&segs[k]))
            side_sub[side_first[segs[k].sidedef - sides + 1]++] = i;
}

unsigned HW_KeepSize(void) { return keep_size; }

/* this frame's dynamic lights: where they are, and the radius squared */
static float dyn_light[DL_MAX_ACTIVE][4];

static void keep_tell(int n)
{
   int k;
   if (n >= 0 && n < numsides)
      for (k = side_first[n]; k < side_first[n + 1]; k++)
      {
         keep_sub[side_sub[k]].sides++;
         keep_sub[side_sub[k]].walls++;
      }
}

/* a side as it is now, against what it was */
static void keep_side(int n)
{
   const side_t *side = &sides[n];
   keep_side_t *k = &side_was[n];
   const int tt = keep_wall(side->toptexture), bt = keep_wall(side->bottomtexture),
         mt = keep_wall(side->midtexture);
   if (k->xo == side->textureoffset && k->yo == side->rowoffset
         && k->tt == tt && k->bt == bt && k->mt == mt)
      return;
   /* a wall with no texture may hide less */
   keep_tells += k->tt != tt || k->bt != bt;
   k->xo = side->textureoffset; k->yo = side->rowoffset;
   k->tt = tt; k->bt = bt; k->mt = mt;
   keep_tell(n);
}

static void keep_walls(void)
{
   int i;
   if (keep_walls_tic != keep_tic && keep_seen_subs > numsides / 8)
   {
      keep_walls_tic = keep_tic;
      for (i = 0; i < numsides; i++)
         keep_side(i);
   }
   else
      for (i = 0; i < num_moves; i++)
         keep_side(side_moves[i]);
   if (!keep_lines)
      return;
   keep_lines = 0;
   for (i = 0; i < numlines; i++)
   {
      const line_t *line = &lines[i];
      const int flags = (line->flags & (ML_DONTPEGTOP | ML_DONTPEGBOTTOM))
         | ((int)line->translucent << 16) | ((int)line->alpha << 20);
      if (line_was[i] == flags)
         continue;
      line_was[i] = flags;
      keep_tell(line->sidenum[0]);
      keep_tell(line->sidenum[1]);
   }
}

/* main thread, before the frame's first collect */
void HW_KeepBegin(hw_ctx_t *c, int nctx, int on)
{
   int i;
   for (i = R_DynLightsActive(); i-- > 0;)
   {
      float strength, rgb[3];
      R_DynLightGet(i, dyn_light[i], &dyn_light[i][3], &strength, rgb);
      dyn_light[i][3] *= dyn_light[i][3];
   }
   keep_on = on && keep_sub;
   keep_frame++;
   if (keep_on)
   {
      const side_t *side;
      int at = 0, skies = 0;
      while ((side = R_NextMovingSide(&at, &skies)))
         if (side >= sides && side < sides + numsides && !side_pans[side - sides])
         {
            side_pans[side - sides] = 1;
            side_moves[num_moves++] = (int)(side - sides);
         }
      if (keep_gametic != gametic)
      {
         keep_gametic  = gametic;
         keep_tic++;
      }
      keep_walls();
   }
   for (i = 0; i < nctx; i++)
   {
      c[i].keeping  = 0;
      c[i].num_lit  = -1;
      c[i].nkp      = 0;
      c[i].nbuilt   = 0;
      c[i].kept_drawn = 0;
      c[i].kp       = keep_kp ? keep_kp + (size_t)i * KEEP_CTX_PRIMS : NULL;
      c[i].built    = keep_built ? keep_built + (size_t)i * KEEP_CTX_BUILT : NULL;
      c[i].kpcap    = keep_kp ? KEEP_CTX_PRIMS : 0;
      c[i].builtcap = keep_built ? KEEP_CTX_BUILT : 0;
   }
   /* Runs outgrown and left behind have used the store up: it is filled
    * again from the start, though not over and over for a level it is
    * too small for. */
   if (keep_on && keep_full && keep_frame - keep_flushed > 1024u)
   {
      for (i = 0; i < numsubsectors; i++)
      {
         keep_sub[i].kept = 0;
         keep_sub[i].cap  = keep_sub[i].kcap = 0;
      }
      keep_used = keep_pused = 0;
      keep_full = 0;
      keep_flushed = keep_frame;
   }
}

static const secportal_t *hw_portal(int secnum, int ceiling);
static const lineportal_t *hw_line_portal(const seg_t *seg);

/* a sector as it is now, against what it was */
static keep_sec_t *keep_count(int id)
{
   keep_sec_t *k = &keep_sec[id];
   sector_t *raw = &sectors[id];
   const sector_t *s;
   sector_t tempsec;
   int fl, cl, ft, ct;
   if (k->stamp == stamp)
      return k;
   k->stamp = stamp;
   k->slabs = 0;
   k->odd   = hw_portal(id, 0) || hw_portal(id, 1) ? 2 : 0;
   if (raw->heightsec != -1)
   {
      if (raw->ffloors)
      {
         k->odd = 1;
         return k;
      }
      s = R_FakeFlat(raw, &tempsec, NULL, NULL, TRUE);
      if (k->rfh != raw->floorheight || k->rch != raw->ceilingheight
            || k->bfh != s->floorheight || k->bch != s->ceilingheight
            || k->bcpic != s->ceilingpic || k->rcpic != raw->ceilingpic)
      {
         k->rcpic = raw->ceilingpic;
         k->rfh = raw->floorheight; k->rch = raw->ceilingheight;
         k->bfh = s->floorheight;   k->bch = s->ceilingheight;
         k->bcpic = s->ceilingpic;
         k->shape++;
      }
   }
   if (raw->heightsec != -1 && (k->rlight != raw->lightlevel
            || k->rcx != raw->ceiling_xoffs || k->rcy != raw->ceiling_yoffs))
   {
      k->rlight = raw->lightlevel;
      k->rcx = raw->ceiling_xoffs; k->rcy = raw->ceiling_yoffs;
      k->look++;
   }
   s  = R_FakeFlat(raw, &tempsec, &fl, &cl, FALSE);
   ft = s->floorpic;
   ct = s->ceilingpic;
   if (ft != skyflatnum && !(ft & PL_SKYFLAT)) ft = keep_flat(ft);
   if (ct != skyflatnum && !(ct & PL_SKYFLAT)) ct = keep_flat(ct);
   if (k->fh != s->floorheight || k->ch != s->ceilingheight
         || k->fslope != s->floor_slope || k->cslope != s->ceiling_slope
         || k->fpic != s->floorpic || k->cpic != s->ceilingpic)
   {
      k->fslope = s->floor_slope; k->cslope = s->ceiling_slope;
      k->fh   = s->floorheight; k->ch   = s->ceilingheight;
      k->fpic = s->floorpic;    k->cpic = s->ceilingpic;
      k->shape++;
   }
   if (k->ftrans != ft || k->ctrans != ct
         || k->light != s->lightlevel || k->flight != fl || k->clight != cl
         || k->fx != s->floor_xoffs   || k->fy != s->floor_yoffs
         || k->cx != s->ceiling_xoffs || k->cy != s->ceiling_yoffs)
   {
      k->ftrans = ft; k->ctrans = ct;
      k->light  = s->lightlevel; k->flight = fl; k->clight = cl;
      k->fx = s->floor_xoffs;    k->fy = s->floor_yoffs;
      k->cx = s->ceiling_xoffs;  k->cy = s->ceiling_yoffs;
      k->look++;
   }
   return k;
}

/* and its 3D floors */
static void keep_slabs(keep_sec_t *k, const sector_t *s)
{
   const ffloor_t *ff;
   keep_slab_t *f = &keep_slab[k->slab_first];
   unsigned sum = 0;
   for (ff = s->ffloors; ff; ff = ff->next, f++)
   {
      const keep_sec_t *m = keep_count((int)(ff->model - sectors));
      /* a slab is the control sector as it is, not as deep water has it */
      if (ff->model->heightsec != -1)
      {
         k->odd = 1;
         return;
      }
      sum += m->shape + m->look;
      if (ff->controlline && ff->controlline->sidenum[0] >= 0)
      {
         const side_t *cs = &sides[ff->controlline->sidenum[0]];
         int tex = keep_wall(cs->midtexture);
         if (f->tex != tex || f->yo != cs->rowoffset)
         {
            f->tex = tex;
            f->yo  = cs->rowoffset;
            k->slab_sides++;
         }
      }
   }
   k->slabs = sum + k->slab_sides;
}

/* Where most of the level is in view its sectors are gone through before the
 * walk, and the subsectors one has a say in are told if it is another than
 * it was (near_sub): the rest have nothing to add up.  keep_gen is for how
 * long that has been so, 0 where sectors are looked at as they come. */

static void keep_ahead(void)
{
   int i, j;
   const int whole = keep_on && keep_seen_subs > numsectors;
   if (!whole)
   {
      keep_gen = 0;
      return;
   }
   if (!keep_gen)
   {
      if (!++keep_last_gen)
         keep_last_gen = 1;
      keep_reshaped++;
   }
   keep_gen = keep_last_gen;
   for (i = 0; i < numsectors; i++)
   {
      keep_sec_t *k = &keep_sec[i];
      const unsigned shape = k->shape, look = k->look, slabs = k->slabs;
      const int odd = k->odd;
      keep_count(i);
      if (sectors[i].ffloors && !k->slabs && k->odd != 1)
         keep_slabs(k, &sectors[i]);
      if (shape == k->shape && look == k->look && slabs == k->slabs && odd == k->odd)
         continue;
      keep_reshaped += shape != k->shape;
      for (j = near_first[i]; j < near_first[i + 1]; j++)
         keep_sub[near_sub[j]].summed = 0;
   }
}

/* main thread, as a subsector is collected: what its sectors add up to */
static void keep_visit(int num)
{
   keep_sub_t *ks = &keep_sub[num];
   int i;
   int planes = sub_plane ? sub_plane[num] : -1;
   const sector_t *own = subsectors[num].sector;
   if (keep_walls_tic != keep_tic && ks->told != keep_tic)
   {
      const seg_t *seg = &segs[subsectors[num].firstline];
      ks->told = keep_tic;
      for (i = subsectors[num].numlines; i > 0; i--, seg++)
         if (keep_has_side(seg))
            keep_side((int)(seg->sidedef - sides));
   }
   if (keep_gen && ks->summed == keep_gen)
   {
      ks->odd = ks->sec_odd;
      return;
   }
   ks->summed = keep_gen;
   ks->sum = 1;
   ks->looks = 0;
   ks->odd = 0;
   for (i = dep_first[num]; i < dep_first[num + 1]; i++)
   {
      const sector_t *s = &sectors[dep_sec[i]];
      keep_sec_t *k = keep_count(dep_sec[i]);
      if (s->ffloors && !k->slabs && k->odd != 1)
         keep_slabs(k, s);
      if (s == own || dep_sec[i] == planes)
      {
         /* its own, and the one its planes are of */
         ks->sum += k->look;
         ks->odd |= k->odd;
      }
      ks->odd |= k->odd & 1;
      ks->sum += k->shape + k->slabs;
      ks->looks += k->look + k->shape;
   }
   ks->sec_odd = ks->odd;
}

/* any thread: what of a subsector's segs is not their sides' */
static void keep_sides(const subsector_t *sub, keep_sub_t *ks)
{
   const sector_t *own = sub->sector;
   int i;
   if (line_portals_active && ks->looked != keep_tic)
   {
      ks->looked    = keep_tic;
      ks->sides_odd = 0;
      for (i = 0; i < sub->numlines; i++)
         if (keep_has_side(&segs[sub->firstline + i]) && hw_line_portal(&segs[sub->firstline + i]))
            ks->sides_odd = 1;
   }
   if (ks->moves || (line_portals_active && ks->sides_odd))
      ks->odd = 2;
   /* what of the sector behind has a say in whether one sky ends here
    * and is not in its shape (hw_marks) */
   if (ks->skies == ks->looks + 1u)
      return;
   ks->skies = ks->looks + 1u;
   for (i = 0; i < sub->numlines; i++)
   {
      const seg_t *seg = &segs[sub->firstline + i];
      const sector_t *back = seg->backsector;
      unsigned char ends;
      if (!keep_has_side(seg) || !back)
         continue;
      ends = own->ceilingpic == skyflatnum && back->ceilingpic == skyflatnum
         && (back->lightlevel != own->lightlevel || back->ceiling_xoffs != own->ceiling_xoffs
               || back->ceiling_yoffs != own->ceiling_yoffs);
      if (seg_sky[sub->firstline + i] != ends)
      {
         seg_sky[sub->firstline + i] = ends;
         ks->sides++;
      }
   }
}

/* --- dynamic lights, where the renderer has them ------------------------ */

/* The renderer works out what a light adds (light.frag): what the light
 * may reach is drawn again, from the vertices it was drawn from. */
static int hw_lights_on(void)
{
   return !hw_view.bake && !hw_view.fullbright && R_DynLightsActive();
}

/* the lights that reach a subsector's ground */
static void hw_lights_at(hw_ctx_t *c, int num)
{
   const float *b;
   int i, n = R_DynLightsActive();
   c->num_lit = -1;
   if (!sub_box)
      return;
   b = sub_box + (size_t)num * 4;
   c->num_lit = 0;
   for (i = 0; i < n; i++)
   {
      const float *pos = dyn_light[i];
      float dx, dy;
      dx = pos[0] < b[0] ? b[0] - pos[0] : pos[0] > b[2] ? pos[0] - b[2] : 0.0f;
      dy = pos[1] < b[1] ? b[1] - pos[1] : pos[1] > b[3] ? pos[1] - b[3] : 0.0f;
      if (dx * dx + dy * dy < pos[3])
         c->lit[c->num_lit++] = (unsigned char)i;
   }
}

/* what adds light to the surface at hand */
typedef struct hw_srclist
{
   struct { unsigned what; float at; } src[32];
   int n;
} hw_srclist_t;

static void hw_src_add(hw_srclist_t *l, unsigned what, float at)
{
   if (l->n == 32)
      return;
   l->src[l->n].what = what;
   l->src[l->n++].at = at;
}

/* Each light in front of the plane through p and near enough to it; n, of
 * any length, points to its front. */
static void hw_src_lights(hw_ctx_t *c, hw_srclist_t *l, const float *p, const float *n)
{
   int i, count = c->num_lit < 0 ? R_DynLightsActive() : c->num_lit;
   for (i = 0; i < count; i++)
   {
      int light = c->num_lit < 0 ? i : c->lit[i];
      const float *pos = dyn_light[light];
      float h = (pos[0] - p[0]) * n[0] + (pos[1] - p[1]) * n[1] + (pos[2] - p[2]) * n[2];
      if (h <= 0.0f || h * h >= pos[3] * (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]))
         continue;
      hw_src_add(l, HW_SRC_LIGHT | (unsigned)light, 0.0f);
   }
}

/* A wall from zb to zt: a glowing flat lights the walls of its sector up
 * to the definition's height. */
static void hw_src_flats(hw_srclist_t *l, const sector_t *sec, float zb, float zt)
{
   int side;
   for (side = 0; side < 2; side++)
   {
      int pic = side ? sec->ceilingpic : sec->floorpic;
      const void *gd = U_GlowForFlat(pic);
      float base = HW_F(side ? sec->ceilingheight : sec->floorheight);
      float reach = gd ? (float)U_GlowHeight(gd) : 0.0f;
      if (reach < 1.0f || (side ? zt <= base - reach : zb >= base + reach))
         continue;
      hw_src_add(l, HW_SRC_FLAT | (unsigned)pic, base);
   }
}

/* A floor or ceiling of a subsector: a glowing wall pools onto the ones
 * beside it, fading with the distance from its line. */
static void hw_src_lines(hw_srclist_t *l, int num, fixed_t z)
{
   const float *b = sub_box ? sub_box + (size_t)num * 4 : NULL;
   int first, k, count = R_GlowLinesAt(z >> FRACBITS, &first);
   for (k = first; k < first + count; k++)
   {
      float seg[4], reach, strength, rgb[3];
      R_GlowLineGet(k, seg, &reach, &strength, rgb);
      if (reach < 1.0f || (seg[0] == seg[2] && seg[1] == seg[3]))
         continue;
      if (b && ((seg[0] < seg[2] ? seg[0] : seg[2]) - reach >= b[2]
            || (seg[0] > seg[2] ? seg[0] : seg[2]) + reach <= b[0]
            || (seg[1] < seg[3] ? seg[1] : seg[3]) - reach >= b[3]
            || (seg[1] > seg[3] ? seg[1] : seg[3]) + reach <= b[1]))
         continue;
      hw_src_add(l, HW_SRC_LINE | (unsigned)k, HW_F(z));
   }
}

/* The prims from p0 to p1 again, for what is in the list: all of it at
 * once if the renderer takes as many, for the light table is looked up
 * with their sum. */
static void hw_light_prims(hw_ctx_t *c, unsigned p0, unsigned p1, const hw_srclist_t *l)
{
   int at = 0;
   while (at < l->n)
   {
      hw_srcset_t *s = &c->sets[c->nsets];
      unsigned k, i;
      int n = l->n - at < (int)hw_sources ? l->n - at : (int)hw_sources;
      /* never at the cost of the scene itself: the last quarter of the
       * frame's room is left to it */
      if (c->nsets == HW_SETS || c->nprims + (p1 - p0) > c->pcap - c->pcap / 4)
         return;
      for (i = 0; i < (unsigned)n; i++)
      {
         s->src[i].what = l->src[at + (int)i].what;
         s->src[i].at   = l->src[at + (int)i].at;
      }
      s->n    = (unsigned char)n;
      s->view = (unsigned char)c->view;
      s->slot = 0;
      at += n;
      /* the surface before it often has the same */
      for (i = 1; i <= 4 && i <= c->nsets; i++)
      {
         const hw_srcset_t *o = &c->sets[c->nsets - i];
         if (o->n != s->n || o->view != s->view)
            continue;
         for (k = 0; k < s->n; k++)
            if (o->src[k].what != s->src[k].what || o->src[k].at != s->src[k].at)
               break;
         if (k == s->n)
            break;
      }
      if (i <= 4 && i <= c->nsets)
         i = c->nsets - i;
      else
         i = c->nsets++;
      for (k = p0; k < p1; k++)
      {
         hw_prim_t *q = &c->prims[c->nprims++];
         *q = c->prims[k];
         q->state = HW_ST_LIGHT;
         q->order = (float)i;
      }
   }
}

/* any thread: those of n kept prims the view is on the right side of */
static void keep_emit(hw_ctx_t *c, int num, const hw_kprim_t *k, unsigned n)
{
   unsigned i;
   int lights = hw_lights_on() && c->num_lit != 0;
   sector_t tempsec;
   const sector_t *sec = subsectors[num].sector;
   const sector_t *front = sec->heightsec == -1 ? sec
      : R_FakeFlat((sector_t *)sec, &tempsec, NULL, NULL, FALSE);
   int flats = !hw_view.fullbright && u_glow_present
      && (U_GlowForFlat(front->floorpic) || U_GlowForFlat(front->ceilingpic));
   int pools = !hw_view.fullbright && R_GlowSector((int)(sec - sectors));
   for (i = 0; i < n; i++, k++)
   {
      hw_prim_t *p;
      if ((hw_view.x - k->px) * k->nx + (hw_view.y - k->py) * k->ny
            + (hw_view.z - k->pz) * k->nz <= 0.0f)
         continue;
      if (c->nprims == c->pcap)
      {
         c->spills++;
         return;
      }
      p = &c->prims[c->nprims++];
      p->texref = k->texref;
      if (k->moves)
      {
         unsigned pic = HW_TEXREF_NUM(k->texref);
         p->texref = HW_TEXREF_KIND(k->texref) == HW_TK_WALL
            ? HW_TEXREF(HW_TK_WALL, texturetranslation[pic]) : HW_TEXREF(HW_TK_FLAT, flattranslation[pic]);
      }
      p->first  = k->first;
      p->count  = k->count;
      p->state  = (unsigned char)k->state;
      p->view   = (unsigned char)c->view;
      p->order  = (k->ox - hw_view.x) * hw_view.fx + (k->oy - hw_view.y) * hw_view.fy;
      if (k->lit && (lights || flats || pools))
      {
         hw_srclist_t l;
         l.n = 0;
         if (lights)
            hw_src_lights(c, &l, &k->px, &k->nx);
         if (k->nz == 0.0f && flats)
            hw_src_flats(&l, front, k->pz, k->zhi);
         if (k->nz != 0.0f && pools && k->nx == 0.0f && k->ny == 0.0f)
            hw_src_lines(&l, num, (fixed_t)(k->pz * 65536.0f));
         hw_light_prims(c, c->nprims - 1, c->nprims, &l);
      }
   }
}

/* main thread, the scenes built: room in the store for what was made to
 * be kept, and the copies that put it there.  It was drawn from the
 * stream; from the next frame it is drawn from the store. */
unsigned HW_KeepGather(hw_ctx_t *c, int nctx, const hw_keep_t **list)
{
   unsigned n = 0, j;
   int i;
   *list = keep_list;
   if (!keep_on)
      return 0;
   for (i = 0; i < nctx; i++)
   {
      hw_keep_drawn += c[i].kept_drawn;
      hw_keep_made  += c[i].nbuilt;
   }
   for (i = 0; i < nctx; i++)
      for (j = 0; j < c[i].nbuilt; j++)
      {
         const hw_built_t *b = &c[i].built[j];
         keep_sub_t *ks = &keep_sub[b->sub];
         unsigned q;
         /* The new run may be the old one: this frame drew nothing from
          * it, the subsector having changed. */
         if (ks->cap < b->nv)
         {
            /* one that outgrew its run is given more than it asks for */
            unsigned want = ks->cap ? b->nv + b->nv / 2u + 8u : b->nv;
            if (want > keep_size - keep_used)
            {
               keep_full = 1;
               continue;
            }
            ks->first = keep_used;
            ks->cap   = want;
            keep_used += want;
         }
         if (ks->kcap < b->nk)
         {
            unsigned want = ks->kcap ? b->nk + b->nk / 2u + 2u : b->nk;
            if (want > keep_pcap - keep_pused)
            {
               keep_full = 1;
               continue;
            }
            ks->kfirst = keep_pused;
            ks->kcap   = want;
            keep_pused += want;
         }
         if (b->nv)
         {
            hw_keep_t *t = n ? &keep_list[n - 1] : NULL;
            if (t && t->from + t->count == b->v0 && t->to + t->count == ks->first)
               t->count += b->nv;
            else
            {
               if (n == KEEP_COPIES)
                  return n;
               t = &keep_list[n++];
               t->from  = b->v0;
               t->to    = ks->first;
               t->count = b->nv;
            }
         }
         for (q = 0; q < b->nk; q++)
         {
            hw_kprim_t *k = &keep_prims[ks->kfirst + q];
            *k = c[i].kp[b->k0 + q];
            k->first = (k->first - b->v0 + ks->first) | HW_IN_STORE;
         }
         ks->nk   = b->nk;
         ks->kept = b->serial;
      }
   return n;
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
   /* Not the angle but near it, within a quarter of a degree: all that
    * is asked of it is that it grows as the angle does, with no step,
    * and that the way back is half a turn on.  The eighth of a turn
    * about an axis is the line z (pi/4 + 0.273 (1 - |z|)), z the lesser
    * of the two over the greater, and the other seven are it turned. */
   double dx = (double)x - (double)viewx, dy = (double)y - (double)viewy;
   double ax = dx < 0.0 ? -dx : dx, ay = dy < 0.0 ? -dy : dy, a, z;
   if (ax == 0.0 && ay == 0.0)
      return 0;
   if (ax >= ay)
   {
      z = ay / ax;
      a = z * (0.25 * M_PI + 0.273 * (1.0 - z));
   }
   else
   {
      z = ax / ay;
      a = 0.5 * M_PI - z * (0.25 * M_PI + 0.273 * (1.0 - z));
   }
   if (dx < 0.0)
      a = M_PI - a;
   if (dy < 0.0)
      a = 2.0 * M_PI - a;
   if (a >= 2.0 * M_PI)
      a = 0.0;
   return (unsigned)(a * (4294967296.0 / (2.0 * M_PI)));
}

/* both ends of something, together where that is one division */
static void hw_two_angles(fixed_t x1, fixed_t y1, fixed_t x2, fixed_t y2, unsigned *a1, unsigned *a2)
{
#ifdef HW_SSE2
   /* hw_angle, step for step, so that it comes to the same number */
   const __m128d zero = _mm_setzero_pd(), sign = _mm_set1_pd(-0.0);
   __m128d dx = _mm_sub_pd(_mm_cvtepi32_pd(_mm_set_epi32(0, 0, x2, x1)), _mm_set1_pd((double)viewx));
   __m128d dy = _mm_sub_pd(_mm_cvtepi32_pd(_mm_set_epi32(0, 0, y2, y1)), _mm_set1_pd((double)viewy));
   __m128d ax = _mm_andnot_pd(sign, dx), ay = _mm_andnot_pd(sign, dy);
   __m128d hi = _mm_max_pd(ax, ay), lo = _mm_min_pd(ax, ay);
   __m128d z  = _mm_div_pd(lo, hi), a, m;
   double  out[2];
   a = _mm_mul_pd(z, _mm_add_pd(_mm_set1_pd(0.25 * M_PI),
            _mm_mul_pd(_mm_set1_pd(0.273), _mm_sub_pd(_mm_set1_pd(1.0), z))));
   m = _mm_cmplt_pd(ax, ay);
   a = _mm_or_pd(_mm_andnot_pd(m, a), _mm_and_pd(m, _mm_sub_pd(_mm_set1_pd(0.5 * M_PI), a)));
   m = _mm_cmplt_pd(dx, zero);
   a = _mm_or_pd(_mm_andnot_pd(m, a), _mm_and_pd(m, _mm_sub_pd(_mm_set1_pd(M_PI), a)));
   m = _mm_cmplt_pd(dy, zero);
   a = _mm_or_pd(_mm_andnot_pd(m, a), _mm_and_pd(m, _mm_sub_pd(_mm_set1_pd(2.0 * M_PI), a)));
   /* a whole turn is none, and neither is where the view is */
   a = _mm_and_pd(a, _mm_and_pd(_mm_cmplt_pd(a, _mm_set1_pd(2.0 * M_PI)), _mm_cmpgt_pd(hi, zero)));
   _mm_storeu_pd(out, _mm_mul_pd(a, _mm_set1_pd(4294967296.0 / (2.0 * M_PI))));
   *a1 = (unsigned)out[0];
   *a2 = (unsigned)out[1];
#else
   *a1 = hw_angle(x1, y1);
   *a2 = hw_angle(x2, y2);
#endif
}

/* R_PointOnSide of the view */
static int walk_side(const walk_part_t *n)
{
   int64_t dx, dy;
   if (!n->dx)
      return viewx <= n->x ? n->dy > 0 : n->dy < 0;
   if (!n->dy)
      return viewy <= n->y ? n->dx < 0 : n->dx > 0;
   dx = (int64_t)viewx - n->x;
   dy = (int64_t)viewy - n->y;
   if (dx == (fixed_t)dx && dy == (fixed_t)dy)
   {
      if ((n->dy ^ n->dx ^ (fixed_t)dx ^ (fixed_t)dy) < 0)
         return (n->dy ^ (fixed_t)dx) < 0;
      return FixedMul((fixed_t)dy, n->dx >> FRACBITS) >= FixedMul(n->dy >> FRACBITS, (fixed_t)dx);
   }
   return (dy >> FRACBITS) * (int64_t)(n->dx >> FRACBITS)
       >= (int64_t)(n->dy >> FRACBITS) * (dx >> FRACBITS);
}

/* --- what is in view --------------------------------------------------- */

static int hw_closed_from(const seg_t *seg, const sector_t *f)
{
   const sector_t *b = seg->backsector;
   sector_t fs, bs;
   if (!b)
      return 1;
   /* at the heights they are seen with */
   if (f->heightsec != -1)
      f = R_FakeFlat((sector_t *)f, &fs, NULL, NULL, FALSE);
   if (b->heightsec != -1)
      b = R_FakeFlat((sector_t *)b, &bs, NULL, NULL, TRUE);
   /* a portal line's opening shows its partner's side, not what is
    * behind it */
   if (line_portals_active && lineportals && seg->linedef
         && lineportals[seg->linedef - lines].active)
      return 1;
   if (f->floor_slope || f->ceiling_slope || b->floor_slope || b->ceiling_slope)
      return 0;
   if (b->ffloors || f->ffloors)
      return 0;
   if (b->ceilingheight <= f->floorheight || b->floorheight >= f->ceilingheight)
      return 1;
   /* as in R_RecalcLineFlags: a sector shut in itself hides what is behind
    * it, unless a texture is missing or it is sky above sky */
   return b->ceilingheight <= b->floorheight
      && (b->ceilingheight >= f->ceilingheight || seg->sidedef->toptexture)
      && (b->floorheight <= f->floorheight || seg->sidedef->bottomtexture)
      && (b->ceilingpic != skyflatnum || f->ceilingpic != skyflatnum);
}

static int hw_closed(const seg_t *seg)
{
   return !seg->backsector || hw_closed_from(seg, seg_front(seg));
}

/* a seg of a subsector in view: seen from its front and not hidden, its
 * line goes on the automap, as a wall the software renderer draws does;
 * shut, it hides what is behind it */
/* of a wall's end, which others have as well: worked out once a place */
static unsigned walk_angle(size_t i)
{
   hw_vertang_t *a = &vert_ang[i];
   if (a->stamp != ang_stamp)
   {
      a->stamp = ang_stamp;
      a->angle = hw_angle(vertexes[i].x, vertexes[i].y);
   }
   return a->angle;
}

static unsigned hw_vert_angle(const vertex_t *v)
{
   size_t i = (size_t)(v - vertexes);
   if (!vert_ang || v < vertexes || i >= (size_t)numvertexes)
      return hw_angle(v->x, v->y);
   return walk_angle(i);
}

static void hw_seg_clip(const seg_t *seg, const sector_t *front)
{
   unsigned a1, a2;
   if (seg->miniseg || !seg->linedef || !seg->sidedef)
      return;
   a1 = hw_vert_angle(seg->v1);
   a2 = hw_vert_angle(seg->v2);
   /* faces the view when v1 is to the left of v2 */
   if (a1 - a2 >= 0x80000000u)
      return;
   if (!hw_scene_skybox && !(seg->linedef->flags & ML_MAPPED) && clip_visible(a2, a1))
      seg->linedef->flags |= ML_MAPPED;
   if (front && hw_closed_from(seg, front))
      clip_add(a2, a1);
}

static const walk_sec_t *walk_sector(int num)
{
   walk_sec_t *w = &walk_sec[num];
   if (w->stamp != stamp)
   {
      const sector_t *s = &sectors[num];
      w->stamp   = stamp;
      w->plain   = s->heightsec == -1 && !s->floor_slope && !s->ceiling_slope && !s->ffloors;
      w->floor   = s->floorheight;
      w->ceiling = s->ceilingheight;
   }
   return w;
}

/* a line from there to there that is not on the automap */
static void look_want(unsigned from, unsigned to)
{
   unsigned i = from >> LOOK_SHIFT, last = to >> LOOK_SHIFT;
   look_wanted = 1;
   for (;; i = (i + 1) & ((1u << (32 - LOOK_SHIFT)) - 1))
   {
      look_ways[i >> 5] |= 1u << (i & 31);
      if (i == last)
         break;
   }
}

/* hw_seg_clip for the segs of a subsector */
static void walk_clip(int num, int secnum)
{
   const walk_seg_t *w = walk_seg + walk_first[num], *end = walk_seg + walk_first[num + 1];
   const walk_sec_t *f = NULL;
   for (; w != end; w++)
   {
      unsigned a1 = walk_angle((size_t)w->v1), a2 = walk_angle((size_t)w->v2);
      int shut = 1;
      if (a1 - a2 >= 0x80000000u)
         continue;
      if (!hw_scene_skybox && !walk_seen[w->seg])
      {
         line_t *line = segs[w->seg].linedef;
         if (!(line->flags & ML_MAPPED) && clip_visible(a2, a1))
         {
            if (line_portals_active)
               line->flags |= ML_MAPPED;
            else
               look_want(a2, a1);
         }
         walk_seen[w->seg] = (line->flags & ML_MAPPED) != 0;
      }
      if (w->back >= 0)
      {
         const walk_sec_t *b = walk_sector(w->back);
         if (!f)
            f = walk_sector(secnum);
         if (!f->plain || !b->plain || line_portals_active)
            shut = hw_closed_from(&segs[w->seg], &sectors[secnum]);
         else if (b->ceiling > f->floor && b->floor < f->ceiling)
            shut = b->ceiling <= b->floor && hw_closed_from(&segs[w->seg], &sectors[secnum]);
      }
      if (shut)
         clip_add(a2, a1);
   }
}

/* a sector the view is into: its sky, and what is in it */
static void walk_into(const sector_t *s)
{
   mobj_t *mo;
   if (s->ceilingpic == skyflatnum)
   {
      const int sky = (s->sky & PL_SKYFLAT) ? s->sky : 0;
      if (sky_found && s->skybox != sky_box)
         sky_boxes = 1;
      /* the level's own comes before one that a sector has been given */
      if (!sky_found || (s->skybox < 0 && sky_box >= 0))
      {
         sky_found    = 1;
         sky_box      = s->skybox;
         sky_transfer = sky;
      }
      else if (sky_transfer != sky)
         sky_many = 1;
   }
   for (mo = s->thinglist; mo; mo = mo->snext)
      if (hw_num_vis_things < vis_things_cap)
      {
         /* most likely those of the last scene, in its order */
         PREFETCH((const char *)hw_vis_things[hw_num_vis_things + THINGS_AHEAD] + offsetof(mobj_t, snext));
         hw_vis_things[hw_num_vis_things++] = mo;
      }
}

/* Whether any of a subsector's polygon is in view.  The box the walk goes
 * by is wider than what is in it, and a wall drawn that is not in view is
 * behind another, but not one behind a line portal's window: the window is
 * no wall in the depth before its scene is in. */
#define SEEN_SLACK 0x400u        /* what a corner's rounding may come to */
static int walk_seen_sub(int num)
{
   const float *xy = sub_xy + sub_first[num] * 2;
   int i, n = sub_count[num];
   unsigned last = 0;
   if (n < 5)
      return 1;
   /* the fan's middle, its corners, and the first of them again */
   for (i = 1; i < n; i++)
   {
      fixed_t x = (fixed_t)(xy[i * 2] * 65536.0f), y = (fixed_t)(xy[i * 2 + 1] * 65536.0f);
      unsigned a, lo, arc;
      if (abs((x >> FRACBITS) - (viewx >> FRACBITS)) < 2 && abs((y >> FRACBITS) - (viewy >> FRACBITS)) < 2)
         return 1;
      a = hw_angle(x, y);
      if (i > 1)
      {
         lo  = a - last < 0x80000000u ? last : a;
         arc = a - last < 0x80000000u ? a - last : last - a;
         if (arc > 2 * SEEN_SLACK && clip_visible(lo + SEEN_SLACK, lo + arc - SEEN_SLACK))
            return 1;
      }
      last = a;
   }
   return 0;
}

static void hw_visit(int num)
{
   const subsector_t *sub = &subsectors[num];
   int secnum = (int)(sub->sector - sectors);
   int i;
   const polyobj_t *po;

   if (line_portals_active && !sub->poly && !walk_seen_sub(num))
      return;
   hw_vis_subs[hw_num_vis_subs++] = num;
   if (keep_on)
      keep_visit(num);
   if (sec_stamp[secnum] != stamp)
   {
      sec_stamp[secnum] = stamp;
      vis_secs[num_vis_secs++] = secnum;
      walk_into(sub->sector);
   }
   /* a polyobject reaches out of the subsector it is in, before what is
    * nearer than it: it hides nothing by its place in the order */
   for (po = sub->poly; po; po = po->subnext)
      for (i = 0; i < po->numsegs; i++)
         hw_seg_clip(po->segs[i], NULL);
   if (walk_seg)
   {
      walk_clip(num, secnum);
      return;
   }
   /* nor do its segs count where the map has them, away from it */
   for (i = 0; i < sub->numlines; i++)
      if (!seg_po[sub->firstline + i])
         hw_seg_clip(&segs[sub->firstline + i], sub->sector);
}

/* where a node's further side is, as seen from here */
static void walk_look(walk_node_t *n, const walk_part_t *w)
{
   static const int checkcoord[12][4] =
   {
      {3,0,2,1}, {3,0,2,0}, {3,1,2,0}, {0,0,0,0},
      {2,0,2,1}, {0,0,0,0}, {3,1,3,0}, {0,0,0,0},
      {2,0,3,1}, {2,1,3,1}, {2,1,3,0}, {0,0,0,0}
   };
   int boxpos, side;
   const int *check;
   const fixed_t *box;

   side        = walk_side(w);
   box         = w->box[side ^ 1];
   n->stamp    = ang_stamp;
   n->child[0] = w->child[side];
   n->child[1] = w->child[side ^ 1];
   boxpos = (viewx <= box[BOXLEFT] ? 0 : viewx < box[BOXRIGHT] ? 1 : 2) +
            (viewy >= box[BOXTOP] ? 0 : viewy > box[BOXBOTTOM] ? 4 : 8);
   n->in = boxpos == 5;
   if (n->in)
      return;
   check = checkcoord[boxpos];
   hw_two_angles(box[check[0]], box[check[1]], box[check[2]], box[check[3]], &n->to, &n->from);
}

static void hw_walk(unsigned bspnum)
{
   while (!(bspnum & NF_SUBSECTOR))
   {
      walk_node_t *n;
      if ((int)bspnum >= numnodes)
         return;
      n = &walk_node[bspnum];
      if (n->stamp != ang_stamp)
         walk_look(n, &walk_part[bspnum]);
      hw_walk(n->child[0]);
      if (!n->in && !clip_visible(n->from, n->to))
         return;
      bspnum = n->child[1];
   }
   hw_visit(bspnum == 0xffffffffu ? 0 : (int)(bspnum & ~NF_SUBSECTOR));
}

/* The column being followed comes to a subsector: what it leaves it by is
 * seen, and leaves it that much less to see.  1 when nothing is left. */
static int look_sub(int num)
{
   const walk_seg_t *w = walk_seg + walk_first[num], *end = walk_seg + walk_first[num + 1];
   const int secnum = (int)(subsectors[num].sector - sectors);
   look_work--;
   for (; w != end; w++)
   {
      const unsigned a1 = walk_angle((size_t)w->v1), a2 = walk_angle((size_t)w->v2);
      const walk_sec_t *f, *b;
      const vertex_t *v1, *v2;
      double dx, dy, d, den, high, low;
      if (a1 - a2 >= 0x80000000u || a1 - look_way > a1 - a2)
         continue;
      if (!walk_seen[w->seg])
      {
         line_t *line = segs[w->seg].linedef;
         if (!(line->flags & ML_MAPPED))
            look_found = 1;
         line->flags |= ML_MAPPED;
         walk_seen[w->seg] = 1;
      }
      if (w->back < 0)
         return 1;
      f = walk_sector(secnum);
      b = walk_sector(w->back);
      if (!f->plain || !b->plain || b->ceiling <= f->floor || b->floor >= f->ceiling
            || b->ceiling <= b->floor)
      {
         if (hw_closed_from(&segs[w->seg], &sectors[secnum]))
            return 1;
         if (!f->plain || !b->plain)
            return 0;
      }
      /* the same floor and ceiling go on */
      if (f->floor == b->floor && f->ceiling == b->ceiling)
         return 0;
      v1  = &vertexes[w->v1];
      v2  = &vertexes[w->v2];
      dx  = (double)v2->x - v1->x;
      dy  = (double)v2->y - v1->y;
      den = look_x * dy - look_y * dx;
      d   = den ? (((double)v1->x - viewx) * dy - ((double)v1->y - viewy) * dx) / den : 0.0;
      if (d < FRACUNIT)
         return 0;
      high = (MIN(f->ceiling, b->ceiling) - (double)viewz) / d;
      low  = (MAX(f->floor, b->floor) - (double)viewz) / d;
      /* what is behind a sky is seen over it */
      if (look_top > high && (sectors[secnum].ceilingpic != skyflatnum
               || sectors[w->back].ceilingpic != skyflatnum))
         look_top = high;
      if (look_bottom < low)
         look_bottom = low;
      return look_top <= look_bottom;
   }
   return 0;
}

static int look_node(unsigned bspnum)
{
   while (!(bspnum & NF_SUBSECTOR))
   {
      walk_node_t *n;
      if ((int)bspnum >= numnodes)
         return 0;
      n = &walk_node[bspnum];
      if (n->stamp != ang_stamp)
         walk_look(n, &walk_part[bspnum]);
      if (look_node(n->child[0]))
         return 1;
      if (!n->in && look_way - n->from > n->to - n->from)
         return 0;
      bspnum = n->child[1];
   }
   return look_sub(bspnum == 0xffffffffu ? 0 : (int)(bspnum & ~NF_SUBSECTOR));
}

/* after a walk, from where it was made */
static void look_around(void)
{
   double up;
   if (!look_wanted || !walk_seg || numnodes <= 0 || hw_scene_skybox)
      return;
   if (look_tic != gametic)
   {
      look_tic   = gametic;
      look_left  = look_found ? LOOKS_A_TIC : LOOKS_A_TIC / 4;
      look_work  = LOOKS_WORK;
      look_found = 0;
   }
   up = tan(MIN(fabs(hw_view.pitch) + atan(hw_view.tan_v), 1.5));
   while (look_left > 0 && look_work > 0 && look_spent < LOOKS_A_VIEW)
   {
      double a;
      look_left--;
      look_spent++;
      /* each time in the widest gap the last ones left */
      look_place += 0x9E3779B9u;
      look_way    = (unsigned)viewangle
                  + (unsigned)(int64_t)((look_place / 2147483648.0 - 1.0) * look_half);
      if (!(look_ways[look_way >> (LOOK_SHIFT + 5)] & (1u << ((look_way >> LOOK_SHIFT) & 31))))
         continue;
      a           = look_way * (2.0 * M_PI / 4294967296.0);
      look_x      = cos(a);
      look_y      = sin(a);
      look_top    = up;
      look_bottom = -up;
      look_node((unsigned)(numnodes - 1));
   }
}

/* whether the last walk is this one, with everything it went by as it was */
static int walk_same(void)
{
   if (!walk_done.gen || walk_done.gen != keep_gen || walk_done.shapes != keep_reshaped
         || keep_walls_tic != keep_tic || walk_done.tells != keep_tells || po_NumPolyobjs || line_portals_active)
      return 0;
   return walk_done.x == viewx && walk_done.y == viewy && walk_done.z == viewz
      && walk_done.angle == (unsigned)viewangle && walk_done.pitch == hw_view.pitch
      && walk_done.tan_h == hw_view.tan_h && walk_done.tan_v == hw_view.tan_v
      && walk_done.skybox == hw_scene_skybox;
}

static void walk_note(void)
{
   walk_done.gen    = keep_gen;
   walk_done.shapes = keep_reshaped;
   walk_done.tells  = keep_tells;
   walk_done.x      = viewx;
   walk_done.y      = viewy;
   walk_done.z      = viewz;
   walk_done.angle  = (unsigned)viewangle;
   walk_done.pitch  = hw_view.pitch;
   walk_done.tan_h  = hw_view.tan_h;
   walk_done.tan_v  = hw_view.tan_v;
   walk_done.skybox = hw_scene_skybox;
}

void HW_SceneCollect(void)
{
   double p = fabs(hw_view.pitch);
   double den = cos(p) - hw_view.tan_v * sin(p);

   hw_num_vis_things = 0;
   sky_transfer = 0;
   sky_found    = 0;
   sky_many     = 0;
   sky_boxes    = 0;
   sky_box      = -1;
   if (!sub_first || !numsubsectors)
   {
      hw_num_vis_subs = 0;
      return;
   }
   stamp++;
   /* a polyobject's own vertices move */
   if (!ang_stamp || ang_x != viewx || ang_y != viewy || po_NumPolyobjs)
   {
      ang_stamp++;
      ang_x = viewx;
      ang_y = viewy;
   }
   keep_ahead();
   if (walk_same())
   {
      /* the same subsectors: how they look, and what is in them, may not be */
      int i;
      for (i = 0; i < hw_num_vis_subs; i++)
         keep_visit(hw_vis_subs[i]);
      for (i = 0; i < num_vis_secs; i++)
         walk_into(&sectors[vis_secs[i]]);
      look_around();
      return;
   }
   hw_num_vis_subs = num_vis_secs = 0;
   look_wanted = look_spent = 0;
   memset(look_ways, 0, sizeof(look_ways));
   look_half   = 0x7fffffffu;
   clip_n = 0;
   /* everything outside the horizontal extent of the view is shut */
   if (den > 0.05)
   {
      double half = atan(hw_view.tan_h / den) + 0.035;
      if (half < M_PI * 0.98)
      {
         unsigned va = (unsigned)viewangle;
         unsigned h  = (unsigned)(half * (4294967296.0 / (2.0 * M_PI)));
         clip_add(va + h, va - h);
         look_half = h;
      }
   }
   if (numnodes > 0)
      hw_walk((unsigned)(numnodes - 1));
   else
      hw_visit(0);
   keep_seen_subs = hw_num_vis_subs;
   walk_note();
   look_around();
}

/* the portal a sector's floor or ceiling is a window of, if it is one */
static const secportal_t *hw_portal(int secnum, int ceiling)
{
   const secportal_t *sp = ceiling ? ceilingportals : floorportals;
   if (!sector_portals_active || !sp || secnum < 0 || secnum >= numsectors)
      return NULL;
   sp += secnum;
   return sp->active ? sp : NULL;
}

/* and a line's, seen from its front */
static const lineportal_t *hw_line_portal(const seg_t *seg)
{
   const lineportal_t *lp;
   if (!line_portals_active || !lineportals || !seg->linedef
         || seg->sidedef != &sides[seg->linedef->sidenum[0]])
      return NULL;
   lp = &lineportals[seg->linedef - lines];
   return lp->active ? lp : NULL;
}

/* Where each is looked through from.  A displacement rides the view; a
 * skybox camera stands where it was put and turns with it; a line's is
 * the view carried from the line's frame into its partner's.  A horizon
 * has no camera of its own. */
static void hw_horizon_cam(int sector, int pinned, hw_portal_cam_t *cam)
{
   cam->x       = viewx;
   cam->y       = viewy;
   cam->z       = viewz;
   cam->turn    = 0;
   cam->horizon = 1 + sector;
   cam->pinned  = pinned;
}

static void hw_sector_cam(const secportal_t *sp, hw_portal_cam_t *cam)
{
   if (sp->horizon)
   {
      hw_horizon_cam(sp->hsec, sp->hfixed, cam);
      return;
   }
   cam->horizon = cam->pinned = 0;
   cam->x    = sp->absolute ? sp->dx : viewx + sp->dx;
   cam->y    = sp->absolute ? sp->dy : viewy + sp->dy;
   cam->z    = sp->absolute ? sp->dz : viewz + sp->dz;
   cam->turn = sp->absolute ? (unsigned)sp->angle : 0;
}

static void hw_line_cam(const lineportal_t *lp, hw_portal_cam_t *cam)
{
   fixed_t pc = finecosine[lp->angle >> ANGLETOFINESHIFT];
   fixed_t ps = finesine[lp->angle >> ANGLETOFINESHIFT];
   fixed_t rx = viewx - lp->ax, ry = viewy - lp->ay;
   if (lp->horizon)
   {
      hw_horizon_cam(lp->hsec, 0, cam);
      return;
   }
   cam->horizon = cam->pinned = 0;
   cam->x    = lp->bx + FixedMul(rx, pc) - FixedMul(ry, ps);
   cam->y    = lp->by + FixedMul(rx, ps) + FixedMul(ry, pc);
   cam->z    = viewz + lp->dz;
   cam->turn = (unsigned)lp->angle;
}

/* the portals of the scene being drawn, by camera, for the threads
 * that draw it */
static hw_portal_cam_t portal_group[HW_PORTAL_VIEWS];
static int             portal_groups;
/* the first of them are the skyboxes sectors have beside the view's own,
 * and which those are */
static int             portal_skies, portal_sky[HW_PORTAL_VIEWS];
static int             view_sky;   /* the view's, as sky_transfer has the scene's */

static int hw_portal_group(const hw_portal_cam_t *cam)
{
   int g;
   for (g = portal_skies; g < portal_groups; g++)
      if (portal_group[g].x == cam->x && portal_group[g].y == cam->y
            && portal_group[g].z == cam->z && portal_group[g].turn == cam->turn
            && portal_group[g].horizon == cam->horizon && portal_group[g].pinned == cam->pinned)
         return g;
   return -1;
}

/* the group of a sector's skybox, if it is not the view's */
static int hw_sky_group(const sector_t *sec)
{
   int g;
   for (g = 0; g < portal_skies; g++)
      if (portal_sky[g] == sec->skybox)
         return g;
   return -1;
}

/* the highest of a sector's sky and those behind it from here */
static void hw_sky_behind(const sector_t *sec)
{
   fixed_t h = sec->ceilingheight;
   int i;
   for (i = 0; i < sec->linecount; i++)
   {
      const line_t *l = sec->lines[i];
      const sector_t *b = l->frontsector == sec ? l->backsector : l->frontsector;
      if (b && b != sec && b->ceilingpic == skyflatnum && b->ceilingheight > h
            && P_PointOnLineSide(viewx, viewy, l) == (l->frontsector != sec))
         h = b->ceilingheight;
   }
   sky_top[sec - sectors] = h;
}

int HW_ScenePortals(hw_portal_cam_t *cam, int max, int *skies)
{
   int k;
   portal_groups = portal_skies = 0;
   view_sky = sky_transfer;
   if (max > HW_PORTAL_VIEWS)
      max = HW_PORTAL_VIEWS;
   for (k = 0; sky_boxes && sky_top && k < num_vis_secs; k++)
   {
      const sector_t *sec = &sectors[vis_secs[k]];
      hw_portal_cam_t *at;
      if (sec->ceilingpic != skyflatnum || sec->skybox < 0 || sec->skybox >= numskyboxes
            || sec->skybox == sky_box)
         continue;
      hw_sky_behind(sec);
      if (hw_sky_group(sec) >= 0 || portal_skies >= max)
         continue;
      at          = &portal_group[portal_skies];
      at->x       = skyboxes[sec->skybox].x;
      at->y       = skyboxes[sec->skybox].y;
      at->z       = skyboxes[sec->skybox].z;
      at->turn    = (unsigned)skyboxes[sec->skybox].angle;
      at->horizon = at->pinned = 0;
      portal_sky[portal_skies++] = sec->skybox;
   }
   portal_groups = *skies = portal_skies;
   if (!sector_portals_active && !line_portals_active)
      max = 0;
   for (k = 0; k < hw_num_vis_subs && portal_groups < max; k++)
   {
      const subsector_t *sub = &subsectors[hw_vis_subs[k]];
      const sector_t *sec = sub->sector;
      hw_portal_cam_t at;
      int side, n;
      for (side = 0; side < 2 && portal_groups < max; side++)
      {
         const secportal_t *sp = hw_portal((int)(sec - sectors), side);
         /* seen from its own side only */
         if (!sp || (side ? viewz >= sec->ceilingheight : viewz <= sec->floorheight))
            continue;
         hw_sector_cam(sp, &at);
         if (hw_portal_group(&at) < 0)
            portal_group[portal_groups++] = at;
      }
      if (!line_portals_active)
         continue;
      for (n = 0; n < sub->numlines && portal_groups < max; n++)
      {
         const seg_t *seg = &segs[sub->firstline + n];
         const lineportal_t *lp = hw_line_portal(seg);
         if (!lp || R_PointOnSegSide(viewx, viewy, seg))
            continue;
         hw_line_cam(lp, &at);
         if (hw_portal_group(&at) < 0)
            portal_group[portal_groups++] = at;
      }
   }
   memcpy(cam, portal_group, sizeof(portal_group[0]) * (size_t)portal_groups);
   return portal_groups;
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

/* Software lights a floor or a ceiling as at the next whole 16 units
 * away, which is this much further on the average. */
#define PLANE_FURTHER 8

static void hw_put_further(hw_vertex_t *v, float x, float y, float z, float tu, float tv,
      int light, int bright, int alpha, int further)
{
   unsigned char c = 255;
   int glows = bright == HW_GLOWS;
   if (glows)
      bright = 255;
   /* software tells 64 light levels apart (R_ColourMap), but on floors
    * and ceilings 16, which come as such */
   if (light < 0)   light = 0;
   light = (light + 3) & ~3;
   if (light > 255) light = 255;
   if (hw_view.fullbright && hw_view.bake)
      bright = 255;
   if (hw_view.bake && !bright)
   {
      float d = (x - hw_view.x) * hw_view.fx + (y - hw_view.y) * hw_view.fy;
      c = (unsigned char)(255.0f * HW_LightFactor(light, d + (float)further));
   }
   v->x = x; v->y = y; v->z = z;
   v->u = tu; v->v = tv;
   if (c == 255)
   {
      v->r = (unsigned char)hw_view.cm[0];
      v->g = (unsigned char)hw_view.cm[1];
      v->b = (unsigned char)hw_view.cm[2];
   }
   else
   {
      v->r = (unsigned char)((c * hw_view.cm[0] + 127) / 255);
      v->g = (unsigned char)((c * hw_view.cm[1] + 127) / 255);
      v->b = (unsigned char)((c * hw_view.cm[2] + 127) / 255);
   }
   v->a = (unsigned char)alpha;
   v->light  = (unsigned char)(glows ? 1 : light);
   v->bright = (unsigned char)bright;
   v->further = (unsigned char)further;
   v->mapped  = hw_view.bake ? 0 : 255;
}

static void hw_put(hw_vertex_t *v, float x, float y, float z, float tu, float tv,
      int light, int bright, int alpha)
{
   hw_put_further(v, x, y, z, tu, tv, light, bright, alpha, 0);
}


/* --- dynamic lights ---------------------------------------------------- */

/* A light raises the light level of what it reaches by
 * strength * (1 - d^2 / r^2), as the software renderer has it, and a
 * coloured one adds its hue on top.  Here the lit part of a wall or a
 * plane is drawn again over it, added, with the surface's own texture
 * and that much brightness in the vertex colours, and once more in
 * the plain hue for a light that has one.  The patch a light covers
 * is cut into LIGHT_CELLS squares a side, so that the colours, which
 * run straight between vertices, follow the falloff's curve.
 *
 * That, and the glow below, is for a renderer whose light is baked into
 * its vertices; the others are given the lights (hw_light_prims). */
#define LIGHT_CELLS 4
#define LIGHT_IN    14           /* corners a polygon comes with, at most */
#define LIGHT_POLY  (LIGHT_IN + 8)
#define LIGHT_LIFT  0.2f     /* off the surface, towards the view */
/* How dark a spectre, or the weapon of a player who cannot be seen, is
 * drawn: software shuffles what is behind it and darkens that by 15; it
 * is not shuffled here, so a little more is what tells it. */
#define HW_FUZZ 40
/* Added light draws the same in any order, so what a light adds is
 * ordered for the fewest changes of texture: after every sprite that
 * is added, the hues together and each texture's patches together. */
#define LIGHT_ORDER (-1.0e6f)

typedef struct hw_lvert
{
   float p, q;               /* in the surface's own plane */
   float x, y, z, u, v;
} hw_lvert_t;

/* keeps what is on the side of `at` that `keep` names (1: greater) */
static int light_clip(const hw_lvert_t *in, int n, int axis, float at,
      int keep, hw_lvert_t *out)
{
   int i, m = 0;
   for (i = 0; i < n; i++)
   {
      const hw_lvert_t *a = &in[i], *b = &in[(i + 1) % n];
      float da = (axis ? a->q : a->p) - at;
      float db = (axis ? b->q : b->p) - at;
      if (!keep)
      {
         da = -da;
         db = -db;
      }
      if (da >= 0.0f && m < LIGHT_POLY)
         out[m++] = *a;
      if (((da > 0.0f && db < 0.0f) || (da < 0.0f && db > 0.0f))
            && m < LIGHT_POLY)
      {
         float t = da / (da - db);
         hw_lvert_t *o = &out[m++];
         o->p = a->p + (b->p - a->p) * t;
         o->q = a->q + (b->q - a->q) * t;
         o->x = a->x + (b->x - a->x) * t;
         o->y = a->y + (b->y - a->y) * t;
         o->z = a->z + (b->z - a->z) * t;
         o->u = a->u + (b->u - a->u) * t;
         o->v = a->v + (b->v - a->v) * t;
      }
   }
   return m;
}

/* how dark a light level leaves a point that far ahead of the view,
 * 0 (full brightness) to 31: HW_LightFactor's, with the level not yet
 * cut into its sixteen steps, so that a light's edge is not either */
static float light_dark(float level, float dist)
{
   float dark;
   if (level > 255.0f)
      level = 255.0f;
   if (dist < 1.0f)
      dist = 1.0f;
   dark = 60.5f - level * 0.25f - 1280.0f / dist;
   return dark < 0.0f ? 0.0f : dark > 31.0f ? 31.0f : dark;
}

/* One fan of added light over a surface: at each corner the light
 * level `f` adds to the `light` the surface was drawn with, and with a
 * `tint` its hue, a channel's whole range at 256 levels.  0 when the
 * frame has no more room for it. */
static int hw_light_fan(hw_ctx_t *c, unsigned ref, const hw_lvert_t *b, int m,
      const float *f, const float *tint, float nx, float ny, float nz,
      float order, int light)
{
   hw_vertex_t *v, *t = NULL;
   int j;
   light += hw_view.flash;
   /* never at the cost of the scene itself: the last quarter of the
    * frame's room is left to it */
   if (c->vcount + (unsigned)m * 2u > c->vcap - c->vcap / 4
         || c->nprims + 2u > c->pcap - c->pcap / 4)
      return 0;
   v = HW_Alloc(c, ref, HW_ST_ADD, c->view, (unsigned)m, order);
   if (tint)
      t = HW_Alloc(c, HW_TEX_WHITE, HW_ST_ADD, c->view, (unsigned)m,
            LIGHT_ORDER);
   if (!v || (tint && !t))
      return 0;
   for (j = 0; j < m; j++)
   {
      int   ch;
      float g, ahead;
      /* the brightness the raised light level is worth here, over what
       * the surface was drawn with */
      ahead = (b[j].x - hw_view.x) * hw_view.fx
            + (b[j].y - hw_view.y) * hw_view.fy;
      if (nz != 0.0f)
         ahead += (float)PLANE_FURTHER;
      g = (light_dark((float)light, ahead)
            - light_dark((float)light + f[j], ahead)) * (1.0f / 32.0f);
      hw_put(v + j, b[j].x + nx * LIGHT_LIFT, b[j].y + ny * LIGHT_LIFT,
            b[j].z + nz * LIGHT_LIFT, b[j].u, b[j].v, 255, 255, 255);
      v[j].r = (unsigned char)(g * (float)hw_view.cm[0] + 0.5f);
      v[j].g = (unsigned char)(g * (float)hw_view.cm[1] + 0.5f);
      v[j].b = (unsigned char)(g * (float)hw_view.cm[2] + 0.5f);
      if (!t)
         continue;
      hw_put(t + j, b[j].x + nx * LIGHT_LIFT, b[j].y + ny * LIGHT_LIFT,
            b[j].z + nz * LIGHT_LIFT, 0.0f, 0.0f, 255, 255, 255);
      t[j].mapped = 0;
      for (ch = 0; ch < 3; ch++)
      {
         unsigned char *to = ch == 0 ? &t[j].r : ch == 1 ? &t[j].g : &t[j].b;
         g = f[j] * tint[ch] * (1.0f / 256.0f);
         if (g > 1.0f)
            g = 1.0f;
         *to = (unsigned char)(g * (float)hw_view.cm[ch] + 0.5f);
      }
   }
   return 1;
}

/* A flat, convex polygon that has just been drawn, x y z u v a corner,
 * and the unit normal on the side it is seen from. */
static void hw_light_poly(hw_ctx_t *c, unsigned ref, const float *xyzuv,
      int n, float nx, float ny, float nz, float order, int light)
{
   hw_lvert_t poly[LIGHT_POLY], a[LIGHT_POLY], b[LIGHT_POLY];
   float e1[3], e2[3], len, pmin, pmax, qmin, qmax;
   int   count = R_DynLightsActive(), i, k;

   if (!count || !hw_view.bake || n < 3 || n > LIGHT_IN || hw_view.fullbright)
      return;
   /* two axes in the plane: along the first edge, and across it */
   e1[0] = xyzuv[5] - xyzuv[0];
   e1[1] = xyzuv[6] - xyzuv[1];
   e1[2] = xyzuv[7] - xyzuv[2];
   len   = (float)sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
   if (len < 0.001f)
      return;
   e1[0] /= len; e1[1] /= len; e1[2] /= len;
   e2[0] = ny * e1[2] - nz * e1[1];
   e2[1] = nz * e1[0] - nx * e1[2];
   e2[2] = nx * e1[1] - ny * e1[0];
   pmin = qmin = 1e30f;
   pmax = qmax = -1e30f;
   for (i = 0; i < n; i++)
   {
      const float *s = xyzuv + i * 5;
      float dx = s[0] - xyzuv[0], dy = s[1] - xyzuv[1], dz = s[2] - xyzuv[2];
      hw_lvert_t *o = &poly[i];
      o->p = dx * e1[0] + dy * e1[1] + dz * e1[2];
      o->q = dx * e2[0] + dy * e2[1] + dz * e2[2];
      o->x = s[0]; o->y = s[1]; o->z = s[2]; o->u = s[3]; o->v = s[4];
      if (o->p < pmin) pmin = o->p;
      if (o->p > pmax) pmax = o->p;
      if (o->q < qmin) qmin = o->q;
      if (o->q > qmax) qmax = o->q;
   }

   for (k = 0; k < count; k++)
   {
      float pos[3], radius, strength, rgb[3], tint[3], h, reff, fp, fq, lo, cell;
      float dx, dy, dz;
      int   ci, cj, hued;

      R_DynLightGet(k, pos, &radius, &strength, rgb);
      dx = pos[0] - xyzuv[0]; dy = pos[1] - xyzuv[1]; dz = pos[2] - xyzuv[2];
      h  = dx * nx + dy * ny + dz * nz;
      /* behind the surface it lights nothing of it */
      if (h <= 0.0f || h >= radius)
         continue;
      reff = (float)sqrt(radius * radius - h * h);
      fp   = dx * e1[0] + dy * e1[1] + dz * e1[2];
      fq   = dx * e2[0] + dy * e2[1] + dz * e2[2];
      if (fp + reff <= pmin || fp - reff >= pmax
            || fq + reff <= qmin || fq - reff >= qmax)
         continue;

      /* the colour's hue over the grey every light adds */
      lo = rgb[0] < rgb[1] ? (rgb[0] < rgb[2] ? rgb[0] : rgb[2])
                           : (rgb[1] < rgb[2] ? rgb[1] : rgb[2]);
      tint[0] = rgb[0] - lo;
      tint[1] = rgb[1] - lo;
      tint[2] = rgb[2] - lo;
      hued    = tint[0] + tint[1] + tint[2] > 0.01f;

      cell = reff * 2.0f / (float)LIGHT_CELLS;
      for (ci = 0; ci < LIGHT_CELLS; ci++)
      {
         float p0 = fp - reff + cell * (float)ci, p1 = p0 + cell;
         float np = fp < p0 ? p0 - fp : (fp > p1 ? fp - p1 : 0.0f);
         if (p1 <= pmin || p0 >= pmax)
            continue;
         for (cj = 0; cj < LIGHT_CELLS; cj++)
         {
            float q0 = fq - reff + cell * (float)cj, q1 = q0 + cell;
            float nq = fq < q0 ? q0 - fq : (fq > q1 ? fq - q1 : 0.0f);
            float f[LIGHT_POLY];
            int m, j;

            if (q1 <= qmin || q0 >= qmax || np * np + nq * nq >= reff * reff)
               continue;
            m = light_clip(poly, n, 0, p0, 1, a);
            m = light_clip(a, m, 0, p1, 0, b);
            m = light_clip(b, m, 1, q0, 1, a);
            m = light_clip(a, m, 1, q1, 0, b);
            if (m < 3)
               continue;
            for (j = 0; j < m; j++)
            {
               float lx = b[j].x - pos[0], ly = b[j].y - pos[1], lz = b[j].z - pos[2];
               f[j] = 1.0f - (lx * lx + ly * ly + lz * lz) / (radius * radius);
               f[j] = f[j] > 0.0f ? f[j] * strength : 0.0f;
            }
            if (!hw_light_fan(c, ref, b, m, f, hued ? tint : NULL, nx, ny, nz,
                     order, light))
               return;
         }
      }
   }
}

/* GLDEFS glow.  A glowing flat lights the walls of its sector up to the
 * definition's height: the wall piece's part inside that band, cut in
 * two so the brightness follows the fade.  q is the piece, four corners
 * of x y z u v with the wall's line vertical. */
static void hw_glow_wall(hw_ctx_t *c, unsigned ref, const float *q,
      float nx, float ny, float order, int light, const sector_t *sec)
{
   int side, cut, i, j, m;
   if (!u_glow_present || !sec || hw_view.fullbright)
      return;
   for (side = 0; side < 2; side++)
   {
      const void *gd = U_GlowForFlat(side ? sec->ceilingpic : sec->floorpic);
      float base, reach, tint[3];
      int   col;
      if (!gd)
         continue;
      base  = HW_F(side ? sec->ceilingheight : sec->floorheight);
      reach = (float)U_GlowHeight(gd);
      if (reach < 1.0f)
         continue;
      col = U_GlowColor(gd);
      /* software adds half the colour at the flat, with 176 light levels */
      tint[0] = (float)((col >> 16) & 0xff) * (128.0f / 255.0f / 176.0f);
      tint[1] = (float)((col >> 8) & 0xff) * (128.0f / 255.0f / 176.0f);
      tint[2] = (float)(col & 0xff) * (128.0f / 255.0f / 176.0f);
      for (cut = 0; cut < 2; cut++)
      {
         hw_lvert_t in[LIGHT_POLY], a[LIGHT_POLY], b[LIGHT_POLY];
         float f[LIGHT_POLY];
         float d0 = reach * 0.5f * (float)cut, d1 = d0 + reach * 0.5f;
         for (i = 0; i < 4; i++)
         {
            const float *s = q + i * 5;
            /* how far from the flat, into the room */
            in[i].p = side ? base - s[2] : s[2] - base;
            in[i].q = 0.0f;
            in[i].x = s[0]; in[i].y = s[1]; in[i].z = s[2];
            in[i].u = s[3]; in[i].v = s[4];
         }
         m = light_clip(in, 4, 0, d0, 1, a);
         m = light_clip(a, m, 0, d1, 0, b);
         if (m < 3)
            continue;
         for (j = 0; j < m; j++)
         {
            float w = 1.0f - b[j].p / reach;
            f[j] = w > 0.0f ? (w < 1.0f ? w : 1.0f) * 176.0f : 0.0f;
         }
         if (!hw_light_fan(c, ref, b, m, f, tint, nx, ny, 0.0f, order, light))
            return;
      }
   }
}

/* A glowing wall texture pools onto the floor and the ceiling beside
 * its line, fading with the distance from it.  The pool is cut into
 * strips along the line, and a cap past each end. */
#define GLOW_STRIPS 4
static void hw_glow_plane(hw_ctx_t *c, unsigned ref, const float *xyzuv,
      int n, float nz, float order, int light, int planez)
{
   int first, count, k, i;
   float xmin = 1e30f, xmax = -1e30f, ymin = 1e30f, ymax = -1e30f;
   if (n < 3 || n > LIGHT_IN || hw_view.fullbright)
      return;
   count = R_GlowLinesAt(planez, &first);
   if (!count)
      return;
   for (i = 0; i < n; i++)
   {
      const float *s = xyzuv + i * 5;
      if (s[0] < xmin) xmin = s[0];
      if (s[0] > xmax) xmax = s[0];
      if (s[1] < ymin) ymin = s[1];
      if (s[1] > ymax) ymax = s[1];
   }
   for (k = 0; k < count; k++)
   {
      hw_lvert_t poly[LIGHT_POLY], a[LIGHT_POLY], b[LIGHT_POLY];
      float seg[4], reach, strength, rgb[3], dx, dy, len, pcut[4];
      int   hued, pi, qi;
      R_GlowLineGet(first + k, seg, &reach, &strength, rgb);
      if (reach < 1.0f)
         continue;
      if ((seg[0] < seg[2] ? seg[0] : seg[2]) - reach >= xmax
            || (seg[0] > seg[2] ? seg[0] : seg[2]) + reach <= xmin
            || (seg[1] < seg[3] ? seg[1] : seg[3]) - reach >= ymax
            || (seg[1] > seg[3] ? seg[1] : seg[3]) + reach <= ymin)
         continue;
      dx  = seg[2] - seg[0];
      dy  = seg[3] - seg[1];
      len = (float)sqrt(dx * dx + dy * dy);
      if (len < 0.001f)
         continue;
      dx /= len; dy /= len;
      hued = rgb[0] + rgb[1] + rgb[2] > 0.01f;
      /* along the line and across it */
      for (i = 0; i < n; i++)
      {
         const float *s = xyzuv + i * 5;
         poly[i].p = (s[0] - seg[0]) * dx + (s[1] - seg[1]) * dy;
         poly[i].q = (s[1] - seg[1]) * dx - (s[0] - seg[0]) * dy;
         poly[i].x = s[0]; poly[i].y = s[1]; poly[i].z = s[2];
         poly[i].u = s[3]; poly[i].v = s[4];
      }
      pcut[0] = -reach; pcut[1] = 0.0f; pcut[2] = len; pcut[3] = len + reach;
      for (pi = 0; pi < 3; pi++)
      {
         int m0 = light_clip(poly, n, 0, pcut[pi], 1, a);
         m0 = light_clip(a, m0, 0, pcut[pi + 1], 0, b);
         if (m0 < 3)
            continue;
         for (qi = 0; qi < GLOW_STRIPS; qi++)
         {
            hw_lvert_t s1[LIGHT_POLY], s2[LIGHT_POLY];
            float f[LIGHT_POLY];
            float q0 = -reach + reach * 2.0f / (float)GLOW_STRIPS * (float)qi;
            float q1 = q0 + reach * 2.0f / (float)GLOW_STRIPS;
            int   m, j;
            m = light_clip(b, m0, 1, q0, 1, s1);
            m = light_clip(s1, m, 1, q1, 0, s2);
            if (m < 3)
               continue;
            for (j = 0; j < m; j++)
            {
               float along = s2[j].p < 0.0f ? -s2[j].p
                           : (s2[j].p > len ? s2[j].p - len : 0.0f);
               float d = (float)sqrt(along * along + s2[j].q * s2[j].q);
               f[j] = d < reach ? strength * (reach - d) / reach : 0.0f;
            }
            if (!hw_light_fan(c, ref, s2, m, f, hued ? rgb : NULL,
                     0.0f, 0.0f, nz, order, light))
               return;
         }
      }
   }
}

typedef struct hw_wallpos
{
   float x1, y1, x2, y2;
   float u1, u2;      /* texels along the wall */
   float dist;
   const float *split; /* the floor mesh's corners along it, v1 to v2 */
   int   nsplit;
   int   v1, v2;      /* its ends' map vertices, or -1 */
   const sector_t *front; /* the sector the wall stands in */
} hw_wallpos_t;

#define WALL_H 24

/* the heights the sectors at a map vertex have there, strictly between
 * zb and zt, rising; returns how many */
static int hw_heights(int v, float x, float y, float zb, float zt, float *out)
{
   int i, j, n = 0;
   fixed_t fx, fy;
   if (v < 0 || !vs_first || zt - zb < 1.0f / 16.0f)
      return 0;
   fx = (fixed_t)(x * 65536.0f);
   fy = (fixed_t)(y * 65536.0f);
   for (i = vs_first[v]; i < vs_first[v + 1]; i++)
   {
      sector_t tempsec;
      const sector_t *sec, *f;
      float z[6];
      int nz = 0, k;
      if (vs_sec[i] < 0)
         continue;
      sec = &sectors[vs_sec[i]];
      if (sec->heightsec == -1 && !sec->floor_slope && !sec->ceiling_slope)
      {
         /* a plain sector: its two heights, and nothing to work out */
         z[nz++] = HW_F(sec->floorheight);
         z[nz++] = HW_F(sec->ceilingheight);
      }
      else
      {
         z[nz++] = HW_F(P_FloorZAtPoint(sec, fx, fy));
         z[nz++] = HW_F(P_CeilingZAtPoint(sec, fx, fy));
         f = R_FakeFlat((sector_t *)sec, &tempsec, NULL, NULL, FALSE);
         z[nz++] = HW_F(P_FloorZAtPoint(f, fx, fy));
         z[nz++] = HW_F(P_CeilingZAtPoint(f, fx, fy));
         f = R_FakeFlat((sector_t *)sec, &tempsec, NULL, NULL, TRUE);
         z[nz++] = HW_F(P_FloorZAtPoint(f, fx, fy));
         z[nz++] = HW_F(P_CeilingZAtPoint(f, fx, fy));
      }
      for (k = 0; k < nz && n < WALL_H; k++)
      {
         if (z[k] <= zb + 1.0f / 64.0f || z[k] >= zt - 1.0f / 64.0f)
            continue;
         for (j = 0; j < n; j++)
            if (out[j] == z[k])
               break;
         if (j < n)
            continue;
         for (j = n; j > 0 && out[j - 1] > z[k]; j--)
            out[j] = out[j - 1];
         out[j] = z[k];
         n++;
      }
   }
   return n;
}

/* One stretch of wall between two places along its seg, as a fan around
 * its middle when it has more than its four corners.  hl and hr are the
 * extra heights on its left and right edges, rising. */
static void hw_wall_piece(hw_ctx_t *c, unsigned ref, int state, float dist,
      float xa, float ya, float xb, float yb, float ua, float ub,
      float zta, float zba, float ztb, float zbb,
      const float *hl, int nl, const float *hr, int nr,
      float anchor, float th, int light, int bright, int alpha)
{
   hw_vertex_t *v;
   int i, n = 0;
   if (zta < zba) zta = zba;
   if (ztb < zbb) ztb = zbb;
   if (!nl && !nr)
   {
      v = HW_Alloc(c, ref, state, c->view, 4, dist);
      if (!v)
         return;
      hw_put(v + 0, xa, ya, zta, ua, (anchor - zta) / th, light, bright, alpha);
      hw_put(v + 1, xa, ya, zba, ua, (anchor - zba) / th, light, bright, alpha);
      hw_put(v + 2, xb, yb, zbb, ub, (anchor - zbb) / th, light, bright, alpha);
      hw_put(v + 3, xb, yb, ztb, ub, (anchor - ztb) / th, light, bright, alpha);
      return;
   }
   v = HW_Alloc(c, ref, state, c->view, (unsigned)(nl + nr + 6), dist);
   if (!v)
      return;
   hw_put(v + n++, (xa + xb) * 0.5f, (ya + yb) * 0.5f, (zta + zba + ztb + zbb) * 0.25f,
         (ua + ub) * 0.5f, (anchor - (zta + zba + ztb + zbb) * 0.25f) / th, light, bright, alpha);
   hw_put(v + n++, xa, ya, zta, ua, (anchor - zta) / th, light, bright, alpha);
   for (i = nl - 1; i >= 0; i--)
      hw_put(v + n++, xa, ya, hl[i], ua, (anchor - hl[i]) / th, light, bright, alpha);
   hw_put(v + n++, xa, ya, zba, ua, (anchor - zba) / th, light, bright, alpha);
   hw_put(v + n++, xb, yb, zbb, ub, (anchor - zbb) / th, light, bright, alpha);
   for (i = 0; i < nr; i++)
      hw_put(v + n++, xb, yb, hr[i], ub, (anchor - hr[i]) / th, light, bright, alpha);
   hw_put(v + n++, xb, yb, ztb, ub, (anchor - ztb) / th, light, bright, alpha);
   v[n] = v[1];
}

/* what the lights add over a wall */
static void hw_wall_light(hw_ctx_t *c, unsigned ref, const hw_wallpos_t *w,
      float zt1, float zb1, float zt2, float zb2, float anchor,
      float tw, float th, int light)
{
   float q[20], wx = w->y2 - w->y1, wy = w->x1 - w->x2;
   float wl = (float)sqrt(wx * wx + wy * wy);
   float order = LIGHT_ORDER - 1.0f - (float)(ref & 0xffffu);
   if (wl <= 0.001f)
      return;
   wx /= wl; wy /= wl;
   /* the side the view is on */
   if ((hw_view.x - w->x1) * wx + (hw_view.y - w->y1) * wy < 0.0f)
   {
      wx = -wx; wy = -wy;
   }
   q[0]  = w->x1; q[1]  = w->y1; q[2]  = zt1; q[3]  = w->u1 / tw; q[4]  = (anchor - zt1) / th;
   q[5]  = w->x2; q[6]  = w->y2; q[7]  = zt2; q[8]  = w->u2 / tw; q[9]  = (anchor - zt2) / th;
   q[10] = w->x2; q[11] = w->y2; q[12] = zb2; q[13] = w->u2 / tw; q[14] = (anchor - zb2) / th;
   q[15] = w->x1; q[16] = w->y1; q[17] = zb1; q[18] = w->u1 / tw; q[19] = (anchor - zb1) / th;
   hw_light_poly(c, ref, q, 4, wx, wy, 0.0f, order, light);
   hw_glow_wall(c, ref, q, wx, wy, order, light, w->front);
}

/* A wall, drawn so that it shares every vertex with what it touches: it
 * runs through the floor mesh's corners along its seg, and at its two
 * ends has a vertex at each height the sectors meeting there have. */
static void hw_wall(hw_ctx_t *c, const hw_wallpos_t *w, int tex, int state,
      float zt1, float zb1, float zt2, float zb2, float anchor,
      int light, int alpha)
{
   unsigned ref;
   float tw, th, hl[WALL_H], hr[WALL_H];
   float dx = w->x2 - w->x1, dy = w->y2 - w->y1, len2 = dx * dx + dy * dy;
   int layer, layers = 1, bright_tex = 0, glows, plain;
   unsigned p0;

   if (tex <= 0 || tex >= numtextures)
      return;
   if (zt1 <= zb1 && zt2 <= zb2)
      return;
   if (zt1 < zb1) zt1 = zb1;
   if (zt2 < zb2) zt2 = zb2;
   ref = HW_TEXREF(HW_TK_WALL, tex);
   HW_TexSize(ref, &tw, &th);
   /* a glowing texture is drawn at full brightness */
   glows = u_glow_walls_present && U_GlowForWallTexture(tex) != NULL;
   /* what the lights add goes over an opaque or a masked wall */
   plain = !glows && (state == HW_ST_OPAQUE || state == HW_ST_MASKED);
   if (plain && hw_view.bake && (R_DynLightsActive() || u_glow_present))
      hw_wall_light(c, ref, w, zt1, zb1, zt2, zb2, anchor, tw, th, light);
   p0 = c->nprims;
   c->face.pz  = zb1 < zb2 ? zb1 : zb2;
   c->face.zhi = zt1 > zt2 ? zt1 : zt2;
   /* brightmapped texels again, on top, at full brightness */
   if ((state == HW_ST_OPAQUE || state == HW_ST_MASKED) && U_BrightmaskForTexture(tex))
   {
      layers = 2;
      bright_tex = 1;
   }
   for (layer = 0; layer < layers; layer++)
   {
      unsigned r = layer ? HW_TEXREF(HW_TK_WALLBRIGHT, tex) : ref;
      int st = layer ? HW_ST_TRANS : state;
      int li = layer ? 255 : light, br = layer ? HW_GLOWS : glows ? 255 : 0, al = layer ? 255 : alpha;
      float xa = w->x1, ya = w->y1, ta = 0.0f;
      int i;
      c->face.lit = (unsigned char)(plain && !layer);
      for (i = 0; i <= w->nsplit; i++)
      {
         float xb, yb, tb, zta, zba, ztb, zbb;
         int nl = 0, nr = 0;
         if (i < w->nsplit)
         {
            xb = w->split[i * 2];
            yb = w->split[i * 2 + 1];
            tb = len2 > 0.0f ? ((xb - w->x1) * dx + (yb - w->y1) * dy) / len2 : 1.0f;
            if (tb <= ta || tb >= 1.0f)
               continue;
         }
         else
         {
            xb = w->x2; yb = w->y2; tb = 1.0f;
         }
         zta = zt1 + (zt2 - zt1) * ta; zba = zb1 + (zb2 - zb1) * ta;
         ztb = zt1 + (zt2 - zt1) * tb; zbb = zb1 + (zb2 - zb1) * tb;
         if (ta == 0.0f)
            nl = hw_heights(w->v1, xa, ya, zba, zta, hl);
         if (tb == 1.0f)
            nr = hw_heights(w->v2, xb, yb, zbb, ztb, hr);
         hw_wall_piece(c, r, st, w->dist, xa, ya, xb, yb,
               (w->u1 + (w->u2 - w->u1) * ta) / tw, (w->u1 + (w->u2 - w->u1) * tb) / tw,
               zta, zba, ztb, zbb, hl, nl, hr, nr, anchor, th, li, br, al);
         xa = xb; ya = yb; ta = tb;
      }
      if (!layer && plain && !c->keeping && !hw_view.bake && !hw_view.fullbright
            && (R_DynLightsActive() || u_glow_present))
      {
         hw_srclist_t l;
         float p[3], n[3];
         l.n  = 0;
         p[0] = w->x1; p[1] = w->y1; p[2] = 0.0f;
         n[0] = dy;    n[1] = -dx;   n[2] = 0.0f;
         hw_src_lights(c, &l, p, n);
         if (u_glow_present && w->front)
            hw_src_flats(&l, w->front, zb1 < zb2 ? zb1 : zb2, zt1 > zt2 ? zt1 : zt2);
         hw_light_prims(c, p0, c->nprims, &l);
      }
   }
   (void)bright_tex;
}

static float hw_min(float a, float b) { return a < b ? a : b; }
static float hw_max(float a, float b) { return a > b ? a : b; }

/* In software a sky-ceilinged sector's sky goes on over its wall, or over
 * an opening into a room with a ceiling, up to the top of the view: what
 * is taller behind does not show.  Here that sky is drawn to the depth
 * alone, over the one that is there. */
static void hw_seg_sky(hw_ctx_t *c, const hw_wallpos_t *w, float z1, float z2)
{
   hw_vertex_t *v;
   if (z1 >= level_top && z2 >= level_top)
      return;
   if (z1 > level_top) z1 = level_top;
   if (z2 > level_top) z2 = level_top;
   c->face.pz  = z1 < z2 ? z1 : z2;
   c->face.zhi = level_top;
   c->face.lit = 0;
   if (!(v = HW_Alloc(c, HW_TEX_WHITE, HW_ST_SKYMASK, c->view, 4, w->dist)))
      return;
   hw_put(v + 0, w->x1, w->y1, level_top, 0.0f, 0.0f, 255, 0, 255);
   hw_put(v + 1, w->x1, w->y1, z1, 0.0f, 0.0f, 255, 0, 255);
   hw_put(v + 2, w->x2, w->y2, z2, 0.0f, 0.0f, 255, 0, 255);
   hw_put(v + 3, w->x2, w->y2, level_top, 0.0f, 0.0f, 255, 0, 255);
}

/* A step up between two sky floors with nothing on it, to a sector that is
 * shut: sky, as in software (sky_step in R_StoreWallRange). */
static int hw_sky_step(const seg_t *seg, const sector_t *f, const sector_t *b)
{
   return f->floorpic == skyflatnum && b->floorpic == skyflatnum
      && b->ceilingheight <= b->floorheight && b->floorheight > f->floorheight && !seg->sidedef->bottomtexture;
}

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
   if (c->keeping)
   {
      c->face.px = w.x1; c->face.py = w.y1; c->face.pz = 0.0f;
      c->face.nx = dy;   c->face.ny = -dx;  c->face.nz = 0.0f;
      c->face.ox = (w.x1 + w.x2) * 0.5f;
      c->face.oy = (w.y1 + w.y2) * 0.5f;
   }
   else if ((hw_view.x - w.x1) * dy - (hw_view.y - w.y1) * dx <= 0.0f)
      return;
   len = (float)sqrt(dx * dx + dy * dy);
   w.u1 = HW_F(seg->offset) + HW_F(side->textureoffset);
   w.u2 = w.u1 + len;
   mx = (w.x1 + w.x2) * 0.5f - hw_view.x;
   my = (w.y1 + w.y2) * 0.5f - hw_view.y;
   w.dist = mx * hw_view.fx + my * hw_view.fy;
   w.split  = NULL;
   w.nsplit = 0;
   w.v1 = w.v2 = -1;
   w.front = front;
   if (seg >= segs && seg < segs + numsegs && !seg_po[seg - segs])
   {
      w.split  = split_xy + seg_split_first[seg - segs];
      w.nsplit = seg_split_count[seg - segs];
      w.v1 = (int)(seg->v1 - vertexes);
      w.v2 = (int)(seg->v2 - vertexes);
      if (w.v1 < 0 || w.v1 >= numvertexes) w.v1 = -1;
      if (w.v2 < 0 || w.v2 >= numvertexes) w.v2 = -1;
      /* the wall stands where the mesh has its ends */
      if (w.v1 >= 0 && w.v2 >= 0 && vert_xy)
      {
         w.x1 = vert_xy[w.v1 * 2]; w.y1 = vert_xy[w.v1 * 2 + 1];
         w.x2 = vert_xy[w.v2 * 2]; w.y2 = vert_xy[w.v2 * 2 + 1];
      }
   }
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

   /* A portal line's wall, or its opening, is a window in the view:
    * left out, and drawn to the depth alone once its scene is in. */
   if (c->view == HW_VIEW_3D && line_portals_active)
   {
      const lineportal_t *lp = hw_line_portal(seg);
      hw_portal_cam_t at;
      int g = -1;
      if (lp)
      {
         hw_line_cam(lp, &at);
         g = hw_portal_group(&at);
      }
      if (g >= 0)
      {
         float zt1 = fc1, zt2 = fc2, zb1 = ff1, zb2 = ff2;
         hw_vertex_t *v;
         if (seg->backsector)
         {
            const sector_t *b = seg->backsector;
            zt1 = hw_min(zt1, HW_F(P_CeilingZAtPoint(b, seg->v1->x, seg->v1->y)));
            zt2 = hw_min(zt2, HW_F(P_CeilingZAtPoint(b, seg->v2->x, seg->v2->y)));
            zb1 = hw_max(zb1, HW_F(P_FloorZAtPoint(b, seg->v1->x, seg->v1->y)));
            zb2 = hw_max(zb2, HW_F(P_FloorZAtPoint(b, seg->v2->x, seg->v2->y)));
         }
         v = HW_Alloc(c, HW_TEX_WHITE, HW_ST_SKYMASK, HW_VIEW_SEAL + g, 4, 0.0f);
         if (v)
         {
            hw_put(v + 0, w.x1, w.y1, zt1, 0.0f, 0.0f, 255, 0, 255);
            hw_put(v + 1, w.x1, w.y1, zb1, 0.0f, 0.0f, 255, 0, 255);
            hw_put(v + 2, w.x2, w.y2, zb2, 0.0f, 0.0f, 255, 0, 255);
            hw_put(v + 3, w.x2, w.y2, zt2, 0.0f, 0.0f, 255, 0, 255);
         }
         /* over the window is the view's own sky, not the scene's */
         if (front->ceilingpic == skyflatnum
               && (!seg->backsector || seg->backsector->ceilingpic == skyflatnum))
            hw_seg_sky(c, &w, zt1, zt2);
         if (!seg->backsector)
            return;
      }
   }

   if (!seg->backsector)
   {
      int tex = c->keeping ? keep_wall(side->midtexture) : texturetranslation[side->midtexture];
      float anchor;
      if (front->ceilingpic == skyflatnum)
         hw_seg_sky(c, &w, fc1, fc2);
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

      if (front->ceilingpic == skyflatnum && !(line_portals_active && hw_line_portal(seg)))
      {
         if (!sky_both)
            hw_seg_sky(c, &w, fc1, fc2);
         else if (hw_closed(seg))
            hw_seg_sky(c, &w, hw_max(bc1, hw_min(bf1, fc1)), hw_max(bc2, hw_min(bf2, fc2)));
      }
      /* upper */
      tex = c->keeping ? keep_wall(side->toptexture) : texturetranslation[side->toptexture];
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
      tex = c->keeping ? keep_wall(side->bottomtexture) : texturetranslation[side->bottomtexture];
      if ((bf1 > ff1 || bf2 > ff2) && tex > 0 && tex < numtextures)
      {
         float anchor;
         /* between two skies it hangs from the ceiling behind, as in Doom */
         if (line->flags & ML_DONTPEGBOTTOM)
            anchor = HW_F(sky_both ? back->ceilingheight : front->ceilingheight);
         else
            anchor = HW_F(back->floorheight);
         hw_wall(c, &w, tex, HW_ST_OPAQUE, hw_min(bf1, fc1), ff1, hw_min(bf2, fc2), ff2,
               anchor + rowoff, light, 255);
      }
      else if (hw_sky_step(seg, front, back))
      {
         hw_vertex_t *v;
         c->face.pz  = ff1 < ff2 ? ff1 : ff2;
         c->face.zhi = hw_max(bf1, bf2);
         c->face.lit = 0;
         if ((v = HW_Alloc(c, HW_TEX_WHITE, HW_ST_SKYMASK, c->view, 4, w.dist)) != NULL)
         {
            hw_put(v + 0, w.x1, w.y1, bf1, 0.0f, 0.0f, 255, 0, 255);
            hw_put(v + 1, w.x1, w.y1, ff1, 0.0f, 0.0f, 255, 0, 255);
            hw_put(v + 2, w.x2, w.y2, ff2, 0.0f, 0.0f, 255, 0, 255);
            hw_put(v + 3, w.x2, w.y2, bf2, 0.0f, 0.0f, 255, 0, 255);
         }
      }
      /* the two-sided middle: once, not tiled, in the opening */
      tex = c->keeping ? keep_wall(side->midtexture) : texturetranslation[side->midtexture];
      if (tex > 0 && tex < numtextures)
      {
         float th = HW_F(textureheight[tex]);
         /* It hangs from the sectors' own heights, not those a line has
          * given them to be seen with (242). */
         /* Only an upper or a lower that is there ends it: without one it
          * shows as far as the sector before it goes, like the door drawn
          * as a middle on a sector that is shut. */
         int   up  = sky_both || texturetranslation[side->toptexture];
         int   low = texturetranslation[side->bottomtexture] != 0;
         float ot1 = up ? hw_min(fc1, bc1) : fc1, ot2 = up ? hw_min(fc2, bc2) : fc2;
         float ob1 = low ? hw_max(ff1, bf1) : ff1, ob2 = low ? hw_max(ff2, bf2) : ff2;
         float anchor;
         int state = HW_ST_MASKED, alpha = 255;
         if (line->flags & ML_DONTPEGBOTTOM)
            anchor = hw_max(HW_F(seg->frontsector->floorheight), HW_F(seg->backsector->floorheight)) + th;
         else
            anchor = hw_min(HW_F(seg->frontsector->ceilingheight), HW_F(seg->backsector->ceilingheight));
         anchor += rowoff;
         if (line->translucent)
         {
            state = line->translucent == 2 ? HW_ST_ADD : HW_ST_TRANS;
            alpha = (line->alpha ? line->alpha : 16) * 255 / 32;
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
            ftex = c->keeping ? keep_wall(cs->midtexture) : texturetranslation[cs->midtexture];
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
static void hw_plane_fan(hw_ctx_t *c, int num, const float *xy, int n, const sector_t *sec, int ceiling,
      int pic, int light, fixed_t xoffs, fixed_t yoffs, int state, int alpha,
      int pooled)
{
   int i, glows, plain;
   const secplane_t *slope = ceiling ? sec->ceiling_slope : sec->floor_slope;
   float h = HW_F(ceiling ? sec->ceilingheight : sec->floorheight);
   float tw, th, ox = HW_F(xoffs), oy = HW_F(yoffs);
   float at[3], up[3];      /* a point of it, and what it faces */
   unsigned ref;
   hw_vertex_t *v;

   if (pic == skyflatnum || (pic & PL_SKYFLAT))
   {
      /* a sky for a floor hides what is under it */
      if (ceiling)
         return;
      pic   = skyflatnum;
      state = HW_ST_SKYMASK;
      alpha = 255;
   }
   if (n < 3)
      return;
   light &= ~15;
   at[0] = at[1] = up[0] = up[1] = 0.0f;
   at[2] = h;
   up[2] = ceiling ? -1.0f : 1.0f;
   if (slope)
   {
      at[0] = xy[0];
      at[1] = xy[1];
      at[2] = HW_F(P_PlaneZatPoint(slope, (fixed_t)(xy[0] * 65536.0f), (fixed_t)(xy[1] * 65536.0f)));
      up[0] = HW_F(slope->a) * up[2];
      up[1] = HW_F(slope->b) * up[2];
      up[2] = HW_F(slope->c) * up[2];
   }
   if (c->keeping)
   {
      c->face.px = at[0]; c->face.py = at[1]; c->face.pz = at[2];
      c->face.nx = up[0]; c->face.ny = up[1]; c->face.nz = up[2];
      c->face.ox = xy[0];
      c->face.oy = xy[1];
   }
   else if (!slope)
   {
      if (ceiling ? hw_view.z >= h : hw_view.z <= h)
         return;
   }
   /* a glowing flat is drawn at full brightness */
   glows = u_glow_present && U_GlowForFlat(pic) != NULL;
   pic = c->keeping ? keep_flat(pic) : HW_FLAT(pic);
   ref = HW_TEXREF(HW_TK_FLAT, pic);
   HW_TexSize(ref, &tw, &th);
   plain = !glows && state == HW_ST_OPAQUE;
   c->face.lit = (unsigned char)plain;
   v = HW_Alloc(c, ref, state, c->view, (unsigned)n,
         (xy[0] - hw_view.x) * hw_view.fx + (xy[1] - hw_view.y) * hw_view.fy);
   if (!v)
      return;
   for (i = 0; i < n; i++)
   {
      float x = xy[i * 2], y = xy[i * 2 + 1], z = h;
      if (slope)
         z = HW_F(P_PlaneZatPoint(slope, (fixed_t)(x * 65536.0f), (fixed_t)(y * 65536.0f)));
      hw_put_further(v + i, x, y, z, (x + ox) / tw, (-y + oy) / th, light, glows ? 255 : 0,
            alpha, PLANE_FURTHER);
   }
   /* what the lights add, over an opaque plane: the polygon a few
    * corners at a time, each piece a fan about the first */
   if (plain && !c->keeping && !hw_view.bake && !hw_view.fullbright && (pooled || R_DynLightsActive()))
   {
      hw_srclist_t l;
      l.n = 0;
      hw_src_lights(c, &l, at, up);
      if (pooled && !slope)
         hw_src_lines(&l, num, ceiling ? sec->ceilingheight : sec->floorheight);
      hw_light_prims(c, c->nprims - 1, c->nprims, &l);
   }
   if (plain && hw_view.bake && (R_DynLightsActive() || (pooled && !slope)))
   {
      float q[LIGHT_IN * 5], nx = 0.0f, ny = 0.0f, nz = ceiling ? -1.0f : 1.0f;
      float order = LIGHT_ORDER - 1.0f - (float)(ref & 0xffffu);
      int   at;
      for (at = 1; at < n - 1; at += LIGHT_IN - 2)
      {
         int m = 0, k;
         for (k = -1; k < LIGHT_IN - 1 && at + k < n; k++)
         {
            int   src = k < 0 ? 0 : at + k;
            float x = xy[src * 2], y = xy[src * 2 + 1], z = h;
            if (slope)
               z = HW_F(P_PlaneZatPoint(slope, (fixed_t)(x * 65536.0f), (fixed_t)(y * 65536.0f)));
            q[m * 5]     = x; q[m * 5 + 1] = y; q[m * 5 + 2] = z;
            q[m * 5 + 3] = (x + ox) / tw; q[m * 5 + 4] = (-y + oy) / th;
            m++;
         }
         if (m < 3)
            break;
         if (slope)
         {
            /* three corners give a slope's normal; it faces as the plane does */
            float ax = q[5] - q[0], ay = q[6] - q[1], az = q[7] - q[2];
            float bx = q[(m - 1) * 5] - q[0], by = q[(m - 1) * 5 + 1] - q[1], bz = q[(m - 1) * 5 + 2] - q[2];
            float cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
            float cl = (float)sqrt(cx * cx + cy * cy + cz * cz);
            if (cl > 0.001f)
            {
               if ((cz < 0.0f) != (ceiling != 0))
                  cl = -cl;
               nx = cx / cl; ny = cy / cl; nz = cz / cl;
            }
         }
         if (R_DynLightsActive())
            hw_light_poly(c, ref, q, m, nx, ny, nz, order, light);
         if (pooled && !slope)
            hw_glow_plane(c, ref, q, m, nz, order, light,
                  (ceiling ? sec->ceilingheight : sec->floorheight) >> FRACBITS);
      }
   }
   if (state == HW_ST_OPAQUE && pic < numflats && U_BrightmaskForFlat(pic))
   {
      hw_vertex_t *b;
      c->face.lit = 0;
      b = HW_Alloc(c, HW_TEXREF(HW_TK_FLATBRIGHT, pic), HW_ST_TRANS, c->view, (unsigned)n,
            (xy[0] - hw_view.x) * hw_view.fx + (xy[1] - hw_view.y) * hw_view.fy);
      if (!b)
         return;
      for (i = 0; i < n; i++)
      {
         float x = xy[i * 2], y = xy[i * 2 + 1], z = h;
         if (slope)
            z = HW_F(P_PlaneZatPoint(slope, (fixed_t)(x * 65536.0f), (fixed_t)(y * 65536.0f)));
         hw_put(b + i, x, y, z, (x + ox) / tw, (-y + oy) / th, 255, HW_GLOWS, alpha);
      }
   }
}

/* a subsector's floor or ceiling: its polygon, and the slivers closed
 * beside it */
static void hw_plane(hw_ctx_t *c, int num, const sector_t *sec, int ceiling,
      int pic, int light, fixed_t xoffs, fixed_t yoffs, int state, int alpha)
{
   int f;
   /* glowing walls pool onto the planes of the sectors beside them */
   int pooled = R_GlowSector((int)(subsectors[num].sector - sectors));
   hw_plane_fan(c, num, sub_xy + sub_first[num] * 2, sub_count[num], sec, ceiling,
         pic, light, xoffs, yoffs, state, alpha, pooled);
   for (f = sub_extra[num]; f >= 0; f = xf_next[f])
      hw_plane_fan(c, num, sub_xy + xf_first[f] * 2, xf_count[f], sec, ceiling,
            pic, light, xoffs, yoffs, state, alpha, pooled);
}

/* the tops and bottoms of the 3D floors in a subsector: a top is a floor
 * seen from above, a bottom a ceiling seen from below */
static void hw_slabs(hw_ctx_t *c, int num, const sector_t *sec, int ex)
{
   const ffloor_t *ff;
   for (ff = sec->ffloors; ff; ff = ff->next)
   {
      sector_t slab = *ff->model;
      int st = (ff->alpha < 255 || ff->type == FFLOOR_SWIMMABLE) ? HW_ST_TRANS : HW_ST_OPAQUE;
      int al = st == HW_ST_TRANS ? (ff->alpha < 255 ? ff->alpha : 128) : 255;
      slab.floorheight = ff->model->ceilingheight;
      slab.floor_slope = ff->model->ceiling_slope;
      hw_plane(c, num, &slab, 0, ff->model->ceilingpic, sec->lightlevel + ex,
            ff->model->ceiling_xoffs, ff->model->ceiling_yoffs, st, al);
      slab.ceilingheight = ff->model->floorheight;
      slab.ceiling_slope = ff->model->floor_slope;
      hw_plane(c, num, &slab, 1, ff->model->floorpic, ff->model->lightlevel + ex,
            ff->model->floor_xoffs, ff->model->floor_yoffs, st, al);
   }
}

/* Where a wall between two heights has no texture, software shows the flat
 * of the sector behind, which spreads into the gap from that sector's own
 * part of the screen; maps make pits and ledges without an edge of it.
 * Each line of sight through the gap has the plane it would meet.  The
 * piece is moved away from the view, along those lines, to behind the
 * wall: it looks the same, and hides nothing that stands before it.  It
 * goes in strips, each to just behind, so that nothing beyond hides it. */
#define GAP_STRIPS 12
static void hw_seg_gap(hw_ctx_t *c, const seg_t *seg, const sector_t *front, const sector_t *back,
      int ceiling, int light)
{
   float h = HW_F(ceiling ? back->ceilingheight : back->floorheight) - hw_view.z;
   float edge = HW_F(ceiling ? front->ceilingheight : front->floorheight) - hw_view.z;
   float x[2], y[2], tw, th, near_t, step, t0, d;
   int pic = ceiling ? back->ceilingpic : back->floorpic, i, n, bright;
   float ox = HW_F(ceiling ? back->ceiling_xoffs : back->floor_xoffs);
   float oy = HW_F(ceiling ? back->ceiling_yoffs : back->floor_yoffs);
   unsigned ref;
   hw_vertex_t *v;

   /* the plane is to be seen from the view, and the gap beyond it */
   if (ceiling ? h < 1.0f || edge <= h : h > -1.0f || edge >= h)
      return;
   if (pic == skyflatnum || (pic & PL_SKYFLAT))
      return;
   x[0] = HW_F(seg->v1->x) - hw_view.x; y[0] = HW_F(seg->v1->y) - hw_view.y;
   x[1] = HW_F(seg->v2->x) - hw_view.x; y[1] = HW_F(seg->v2->y) - hw_view.y;
   if (x[0] * (y[1] - y[0]) - y[0] * (x[1] - x[0]) >= 0.0f)
      return;                       /* its back */
   /* from where the wall's other edge meets the plane, to the wall */
   near_t = h / edge;
   n      = (int)(-log(near_t) * 4.0) + 1;
   if (n > GAP_STRIPS)
      n = GAP_STRIPS;
   step   = (float)pow(near_t, -1.0 / n);
   bright = u_glow_present && U_GlowForFlat(pic) != NULL ? 255 : 0;
   ref = HW_TEXREF(HW_TK_FLAT, HW_FLAT(pic));
   HW_TexSize(ref, &tw, &th);
   d = ((x[0] + x[1]) * hw_view.fx + (y[0] + y[1]) * hw_view.fy) * 0.5f;
   light &= ~15;
   for (t0 = near_t; n > 0; n--, t0 *= step)
   {
      /* a little into the next, so that no line shows between them */
      float t1 = n > 1 ? t0 * step * 1.002f : 1.0f, k = 1.0f / t0;
      if (!(v = HW_Alloc(c, ref, HW_ST_OPAQUE, c->view, 4, d)))
         return;
      for (i = 0; i < 4; i++)
      {
         float t = i == 0 || i == 3 ? t0 : t1;
         float px = x[i >> 1] * t, py = y[i >> 1] * t;
         float ahead = px * hw_view.fx + py * hw_view.fy + (float)PLANE_FURTHER, lit = (float)light;
         if (ahead > 1.0f)             /* as near as it really is */
            lit += 5120.0f * (1.0f / ahead - 1.0f / (ahead + (k - 1.0f) * (ahead - (float)PLANE_FURTHER)));
         hw_put_further(v + i, hw_view.x + px * k, hw_view.y + py * k, hw_view.z + h * k,
               (hw_view.x + px + ox) / tw, (-(hw_view.y + py) + oy) / th,
               lit > 255.0f ? 255 : (int)lit, bright, 255, PLANE_FURTHER);
      }
   }
}

static int hw_marks(const seg_t *seg, const sector_t *f, const sector_t *b, int floor);

/* At a line that ends one sky where another begins the sky goes down to the
 * ceiling behind it: what is farther and over that is not seen. */
static void hw_sky_band(hw_ctx_t *c, const seg_t *seg, const sector_t *b)
{
   hw_wallpos_t w;
   float h = HW_F(b->ceilingheight);
   memset(&w, 0, sizeof(w));
   w.x1 = HW_F(seg->v1->x); w.y1 = HW_F(seg->v1->y);
   w.x2 = HW_F(seg->v2->x); w.y2 = HW_F(seg->v2->y);
   hw_seg_sky(c, &w, h, h);
}

/* The gaps of a seg, if it has any.  0: it has none, from any side. */
enum
{
   GAPS_DRAW,     /* all of them */
   GAPS_KEEP,     /* those that look the same from everywhere, to be kept */
   GAPS_KEPT      /* and the others */
};

static int hw_seg_gaps(hw_ctx_t *c, const seg_t *seg, int what)
{
   const sector_t *f, *b = seg->backsector;
   const side_t *side = seg->sidedef;
   sector_t fs, bs;
   int upper, lower, band, fl, cl;
   if (!b || !side || !seg->linedef || seg->miniseg)
      return 0;
   /* seen from behind */
   if (what != GAPS_KEEP)
   {
      float x = HW_F(seg->v1->x), y = HW_F(seg->v1->y);
      if ((hw_view.x - x) * (HW_F(seg->v2->y) - y) <= (hw_view.y - y) * (HW_F(seg->v2->x) - x))
         return 1;
   }
   f = seg_front(seg);
   if (f == b)
      return 0;
   if (f->heightsec != -1 || b->heightsec != -1)
   {
      /* where the view is may give them other heights */
      if (what == GAPS_KEEP)
         return 1;
      what = GAPS_DRAW;
      f = R_FakeFlat((sector_t *)f, &fs, NULL, NULL, FALSE);
      b = R_FakeFlat((sector_t *)b, &bs, NULL, NULL, TRUE);
   }
   upper = !side->toptexture && b->ceilingheight < f->ceilingheight
      && !(f->ceilingpic == skyflatnum && b->ceilingpic == skyflatnum);
   lower = !side->bottomtexture && b->floorheight > f->floorheight && !hw_sky_step(seg, f, b);
   band  = what != GAPS_KEPT && f->ceilingpic == skyflatnum && b->ceilingpic == skyflatnum
      && HW_F(b->ceilingheight) < level_top && hw_marks(seg, f, b, 0);
   if (!upper && !lower && !band)
      return 0;
   if (f->floor_slope || f->ceiling_slope || b->floor_slope || b->ceiling_slope || hw_closed(seg))
      return 0;
   if (band)
      hw_sky_band(c, seg, b);
   if (!upper && !lower)
      return 0;
   if (what != GAPS_KEEP)
   {
      b = R_FakeFlat(seg->backsector, &bs, &fl, &cl, TRUE);
      if (upper)
         hw_seg_gap(c, seg, f, b, 1, cl + (hw_view.extralight << 4));
      if (lower)
         hw_seg_gap(c, seg, f, b, 0, fl + (hw_view.extralight << 4));
   }
   return 1;
}

/* A sector whose floor is over the view, with nothing drawn on the step up
 * to it: software has the floor before it run on under it, and a ceiling
 * over one that is under the view. */
static void hw_under(hw_ctx_t *c, int num)
{
   int id, fl, cl, k;
   const sector_t *own = subsectors[num].sector, *by;
   sector_t tempsec;
   if (!sec_under || !sec_over || (own->floorheight <= viewz && own->ceilingheight >= viewz))
      return;
   id = (int)(own - sectors);
   for (k = 0; k < 2; k++)
   {
      const int *next = k ? sec_over : sec_under;
      int from = next[id], step;
      if (from < 0 || (k ? own->ceilingheight >= viewz : own->floorheight <= viewz))
         continue;
      for (step = 0; from >= 0 && step < 16
            && (k ? sectors[from].ceilingheight <= viewz : sectors[from].floorheight >= viewz); step++)
         from = next[from];
      if (from < 0 || step == 16)
         continue;
      /* under the sky it is the sky that goes on */
      if ((k ? own->ceilingpic : own->floorpic) == skyflatnum)
         continue;
      if (own->heightsec != -1 || own->floor_slope || own->ceiling_slope || own->ffloors
            || sectors[from].floor_slope || sectors[from].ceiling_slope
            || hw_portal(from, k) || hw_portal(id, k))
         continue;
      by = R_FakeFlat(&sectors[from], &tempsec, &fl, &cl, FALSE);
      if (k)
         hw_plane(c, num, by, 1, by->ceilingpic, cl + (hw_view.extralight << 4),
               by->ceiling_xoffs, by->ceiling_yoffs, HW_ST_OPAQUE, 255);
      else
         hw_plane(c, num, by, 0, by->floorpic, fl + (hw_view.extralight << 4),
               by->floor_xoffs, by->floor_yoffs, HW_ST_OPAQUE, 255);
   }
}

/* Under water that a control sector with a sky makes, the floor has the
 * height of the water, which is over the view, and yet software has it down
 * there: by the distance alone, so as far under the view as it is over it
 * (floorplane in R_Subsector), and past the walls, which end over the
 * view, on both sides of it.  So with a ceiling that is under the view, over what has a sky for a
 * floor.  From a view that is in neither, such a plane is behind a wall. */
#define SUNK_FAR 10              /* how often twice as far, past a wall */
static void hw_sunk(hw_ctx_t *c, int num)
{
   const subsector_t *sub = &subsectors[num];
   const sector_t *water;
   sector_t sec;
   int light[2], k, i, step, n;
   const int in = viewplayer->mo->subsector->sector->heightsec;
   if (in == -1 || sub->sector->heightsec == -1
         || (viewz > sectors[in].floorheight && viewz < sectors[in].ceilingheight))
      return;
   water = &sectors[sub->sector->heightsec];
   if (water->ceilingpic != skyflatnum && water->floorpic != skyflatnum)
      return;
   R_FakeFlat(sub->sector, &sec, &light[0], &light[1], FALSE);
   for (k = 0; k < 2; k++)
   {
      const fixed_t at = k ? sec.ceilingheight : sec.floorheight;
      const int pic = k ? sec.ceilingpic : sec.floorpic;
      const float ox = HW_F(k ? sec.ceiling_xoffs : sec.floor_xoffs);
      const float oy = HW_F(k ? sec.ceiling_yoffs : sec.floor_yoffs);
      const int lit = light[k] + (hw_view.extralight << 4), bright = u_glow_present && U_GlowForFlat(pic) ? 255 : 0;
      float z, tw, th;
      unsigned ref;
      if ((k ? water->floorpic : water->ceilingpic) != skyflatnum || (k ? at >= viewz : at <= viewz)
            || (k ? sec.ceiling_slope : sec.floor_slope) || pic == skyflatnum || (pic & PL_SKYFLAT))
         continue;
      if (k)
         sec.ceilingheight = WRAP_SUB(WRAP_ADD(viewz, viewz), at);
      else
         sec.floorheight = WRAP_SUB(WRAP_ADD(viewz, viewz), at);
      hw_plane(c, num, &sec, k, pic, lit, k ? sec.ceiling_xoffs : sec.floor_xoffs,
            k ? sec.ceiling_yoffs : sec.floor_yoffs, HW_ST_OPAQUE, 255);
      z   = HW_F(k ? sec.ceilingheight : sec.floorheight);
      ref = HW_TEXREF(HW_TK_FLAT, HW_FLAT(pic));
      HW_TexSize(ref, &tw, &th);
      for (i = 0; i < sub->numlines; i++)
      {
         const seg_t *seg = &segs[sub->firstline + i];
         float x[2], y[2], d, t = 1.0f;
         if (seg->miniseg || !seg->linedef || seg_po[sub->firstline + i] || R_PointOnSegSide(viewx, viewy, seg))
            continue;
         x[0] = HW_F(seg->v1->x) - hw_view.x; y[0] = HW_F(seg->v1->y) - hw_view.y;
         x[1] = HW_F(seg->v2->x) - hw_view.x; y[1] = HW_F(seg->v2->y) - hw_view.y;
         d = ((x[0] + x[1]) * hw_view.fx + (y[0] + y[1]) * hw_view.fy) * 0.5f;
         for (step = 0; step < SUNK_FAR * 2; step++, t = step == SUNK_FAR ? 1.0f : t * 2.0f)
         {
            hw_vertex_t *v = HW_Alloc(c, ref, HW_ST_OPAQUE, c->view, 4, d * t);
            if (!v)
               return;
            for (n = 0; n < 4; n++)
            {
               const float to = n == 1 || n == 2 ? t * 2.0f : t;
               const float px = hw_view.x + x[n >> 1] * to, py = hw_view.y + y[n >> 1] * to;
               hw_put_further(v + n, px, py, step < SUNK_FAR ? z : HW_F(at), (px + ox) / tw, (-py + oy) / th, lit & ~15, bright, 255,
                     PLANE_FURTHER);
            }
         }
      }
   }
}

/* a subsector's own planes and segs, all as plain as a kept one's are */
static void keep_shapes(hw_ctx_t *c, int num, const subsector_t *sub)
{
   sector_t tempsec;
   int fl, cl, i;
   const sector_t *front = R_FakeFlat(sub_plane ? &sectors[sub_plane[num]] : sub->sector,
         &tempsec, &fl, &cl, FALSE);
   hw_plane(c, num, front, 0, front->floorpic, fl, front->floor_xoffs, front->floor_yoffs,
         HW_ST_OPAQUE, 255);
   hw_plane(c, num, front, 1, front->ceilingpic, cl, front->ceiling_xoffs, front->ceiling_yoffs,
         HW_ST_OPAQUE, 255);
   front = R_FakeFlat(sub->sector, &tempsec, &fl, &cl, FALSE);
   hw_slabs(c, num, sub->sector, 0);
   for (i = 0; i < sub->numlines; i++)
   {
      hw_seg(c, &segs[sub->firstline + i], front);
      if (hw_seg_gaps(c, &segs[sub->firstline + i], GAPS_KEEP))
         c->gaps |= 1u << (i < 31 ? i : 31);
   }
}

/* a subsector's own planes and segs, both sides of each, to be kept */
static int keep_build(hw_ctx_t *c, int num, const subsector_t *sub, unsigned serial)
{
   unsigned i;
   hw_built_t *b;
   if (c->nbuilt == c->builtcap)
      return 0;
   b = &c->built[c->nbuilt];
   b->sub    = num;
   b->serial = serial;
   b->v0     = c->vbase + c->vcount;
   b->k0     = c->nkp;
   c->keeping     = 1;
   c->keep_failed = 0;
   c->gaps        = 0;
   keep_shapes(c, num, sub);
   c->keeping = 0;
   if (c->keep_failed)
   {
      /* no room this frame: as if it had not been tried */
      c->vcount = b->v0 - c->vbase;
      c->nkp    = b->k0;
      return 0;
   }
   b->nv = c->vbase + c->vcount - b->v0;
   b->nk = c->nkp - b->k0;
   for (i = b->k0; i < c->nkp; i++)
      c->kp[i].moves = (unsigned char)keep_is_moving(c->kp[i].texref);
   c->nbuilt++;
   return 1;
}

/* the subsector from the store, or made for it: 0 when it is neither */
static int keep_draw(hw_ctx_t *c, int num, const subsector_t *sub)
{
   keep_sub_t *ks = &keep_sub[num];
   unsigned serial;
   if (ks->odd)
      return 0;
   keep_sides(sub, ks);
   if (ks->odd)
      return 0;
   serial = ks->sum + ks->sides;
   if (ks->kept == serial)
   {
      keep_emit(c, num, keep_prims + ks->kfirst, ks->nk);
      c->kept_drawn++;
      return 1;
   }
   if (ks->seen == serial && ks->made != keep_frame && !keep_full && keep_build(c, num, sub, serial))
   {
      const hw_built_t *b = &c->built[c->nbuilt - 1];
      ks->made = keep_frame;
      ks->gaps = c->gaps;
      keep_emit(c, num, c->kp + b->k0, b->nk);
      return 1;
   }
   ks->seen = serial;
   ks->made = keep_frame;
   return 0;
}

/* What a portal shows is held back by the depth of the view before it, and
 * the sky has none: over open sky the depth alone is drawn, where the walls
 * of hw_seg_sky end. */
static void hw_sky_cap(hw_ctx_t *c, int num, const sector_t *sec)
{
   const float *xy = sub_xy + sub_first[num] * 2;
   int i, n = sub_count[num], f = sub_extra[num];
   hw_vertex_t *v;
   if (!portal_groups || hw_view.z >= level_top
         || (sec->ceilingpic != skyflatnum && !(sec->ceilingpic & PL_SKYFLAT))
         || (c->view == HW_VIEW_3D && hw_portal((int)(subsectors[num].sector - sectors), 1)))
      return;
   for (;;)
   {
      if (n >= 3 && (v = HW_Alloc(c, HW_TEX_WHITE, HW_ST_SKYMASK, c->view, (unsigned)n, 0.0f)))
         for (i = 0; i < n; i++)
            hw_put(v + i, xy[i * 2], xy[i * 2 + 1], level_top, 0.0f, 0.0f, 255, 0, 255);
      if (f < 0)
         return;
      /* and the slivers closed beside it */
      xy = sub_xy + xf_first[f] * 2;
      n  = xf_count[f];
      f  = xf_next[f];
   }
}

/* A sector's sky as the window of a skybox that is not the view's, as
 * software gives it out: at a line between two skies the nearer has what is
 * over the ceiling behind the line, and that behind it the rest.  So it is
 * the sector's polygon, at the height of the highest sky behind it, and the
 * walls of hw_seg_sky from under that; and from over it all there is
 * above, but only from within. */
static void hw_sky_fan(hw_ctx_t *c, int num, const sector_t *sec, int ceiling, float h, int flat)
{
   const float *xy = sub_xy + sub_first[num] * 2;
   int i, n = sub_count[num], f = sub_extra[num];
   const secplane_t *slope = ceiling ? sec->ceiling_slope : sec->floor_slope;
   hw_vertex_t *v;
   for (;;)
   {
      if (n >= 3 && (v = HW_Alloc(c, HW_TEX_WHITE, HW_ST_SKYMASK, c->view, (unsigned)n, 0.0f)))
         for (i = 0; i < n; i++)
            hw_put(v + i, xy[i * 2], xy[i * 2 + 1], slope && !flat ? HW_F(P_PlaneZatPoint(slope,
                        (fixed_t)(xy[i * 2] * 65536.0f), (fixed_t)(xy[i * 2 + 1] * 65536.0f))) : h,
                  0.0f, 0.0f, 255, 0, 255);
      if (f < 0)
         return;
      xy = sub_xy + xf_first[f] * 2;
      n  = xf_count[f];
      f  = xf_next[f];
   }
}

/* And in the view itself, where portals come after it, that last sort of
 * wall alone: a scene is not to show between two skies' heights. */
static void hw_sky_box(hw_ctx_t *c, int num, const sector_t *sec)
{
   const subsector_t *sub = &subsectors[num];
   int i, g = hw_sky_group(sub->sector);
   const fixed_t high = g >= 0 ? sky_top[sub->sector - sectors] : 0;
   const int under = sec->ceiling_slope || high > viewz;
   const int lifted = g >= 0 && (!under || high > sec->ceilingheight);
   if (g >= 0)
      c->view = HW_VIEW_SEAL + g;
   if (g >= 0 && sec->floorpic == skyflatnum)
      hw_sky_fan(c, num, sec, 0, HW_F(sec->floorheight), 0);
   if (g >= 0 && !under && R_PointInSubsector(viewx, viewy)->sector != sub->sector)
   {
      c->view = HW_VIEW_3D;
      return;
   }
   if (g >= 0 && sec->ceilingpic == skyflatnum && (under || hw_view.z < level_top))
      hw_sky_fan(c, num, sec, 1, under ? HW_F(high) : level_top, lifted);
   for (i = 0; i < sub->numlines && sec->ceilingpic == skyflatnum; i++)
   {
      const seg_t *seg = &segs[sub->firstline + i];
      const sector_t *b = seg->backsector;
      hw_wallpos_t w;
      float h = HW_F(sec->ceilingheight);
      if (seg->miniseg || !seg->linedef || R_PointOnSegSide(viewx, viewy, seg))
         continue;
      if (b && b->ceilingpic == skyflatnum)
      {
         if (b->ceilingheight < sec->ceilingheight || hw_closed(seg))
            h = hw_max(HW_F(b->ceilingheight), hw_min(HW_F(b->floorheight), h));
         else if (!lifted || b->skybox == sub->sector->skybox)
            continue;
         else
            h = HW_F(b->ceilingheight);
      }
      else if (!lifted)
         continue;
      memset(&w, 0, sizeof(w));
      w.x1 = HW_F(seg->v1->x); w.y1 = HW_F(seg->v1->y);
      w.x2 = HW_F(seg->v2->x); w.y2 = HW_F(seg->v2->y);
      hw_seg_sky(c, &w, h, h);
      if (g >= 0 && portal_groups > portal_skies && b && b->ceilingpic == skyflatnum)
      {
         c->view = HW_VIEW_3D;
         hw_seg_sky(c, &w, h, h);
         c->view = HW_VIEW_SEAL + g;
      }
   }
   c->view = HW_VIEW_3D;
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
      const sector_t *front = sub->sector;
      const polyobj_t *po;
      int ex = hw_view.extralight << 4;

      if (front->heightsec != -1)
         front = R_FakeFlat(sub->sector, &tempsec, NULL, NULL, FALSE);
      if (hw_lights_on())
         hw_lights_at(c, num);
      hw_sky_cap(c, num, front);
      if (portal_groups && c->view == HW_VIEW_3D)
         hw_sky_box(c, num, front);
      if (keep_on && keep_draw(c, num, sub))
      {
         unsigned gaps = keep_sub[num].gaps;
         for (i = 0; gaps; i++)
         {
            if (gaps & 1)
               hw_seg_gaps(c, &segs[sub->firstline + i], GAPS_KEPT);
            if (i < 31 || i + 1 >= sub->numlines)
               gaps >>= 1;
         }
         hw_under(c, num);
         hw_sunk(c, num);
         c->num_lit = -1;
         for (po = sub->poly; po; po = po->subnext)
            for (i = 0; i < po->numsegs; i++)
               hw_seg(c, po->segs[i], front);
         continue;
      }

      front = R_FakeFlat(sub->sector, &tempsec, &floorlight, &ceilinglight, FALSE);
      /* A portal's plane is a window in the view itself: left out, or
       * see-through as far as the portal says.  Inside a portal's or a
       * skybox's scene it is the flat it was given. */
      {
         int side, id = sub_plane ? sub_plane[num] : (int)(sub->sector - sectors);
         sector_t planesec;
         const sector_t *own = front;
         if (&sectors[id] != sub->sector)
            front = R_FakeFlat(&sectors[id], &planesec, &floorlight, &ceilinglight, FALSE);
         for (side = 0; side < 2; side++)
         {
            const secportal_t *sp = c->view == HW_VIEW_3D ? hw_portal(id, side) : NULL;
            hw_portal_cam_t at;
            int st = HW_ST_OPAQUE, al = 255, g = -1;
            if (sp)
            {
               hw_sector_cam(sp, &at);
               g = hw_portal_group(&at);
            }
            if (g >= 0)
            {
               /* the window: to the depth alone after its scene, and
                * over that the flat as far as the portal lets it show */
               c->view = HW_VIEW_SEAL + g;
               if (side)
                  hw_plane(c, num, front, 1, front->ceilingpic, 255, 0, 0, HW_ST_SKYMASK, 255);
               else
                  hw_plane(c, num, front, 0, front->floorpic, 255, 0, 0, HW_ST_SKYMASK, 255);
               c->view = HW_VIEW_3D;
               if (sp->alpha <= 0)
                  continue;
               st = HW_ST_TRANS;
               al = sp->alpha > 255 ? 255 : sp->alpha;
            }
            if (side)
               hw_plane(c, num, front, 1, front->ceilingpic, ceilinglight + ex,
                     front->ceiling_xoffs, front->ceiling_yoffs, st, al);
            else
               hw_plane(c, num, front, 0, front->floorpic, floorlight + ex,
                     front->floor_xoffs, front->floor_yoffs, st, al);
         }
         front = own;
      }
      hw_under(c, num);
      hw_sunk(c, num);

      hw_slabs(c, num, sub->sector, ex);

      {
         /* polyobjects move, and are not in the subsector's box */
         int lit = c->num_lit;
         c->num_lit = -1;
         for (po = sub->poly; po; po = po->subnext)
            for (i = 0; i < po->numsegs; i++)
               hw_seg(c, po->segs[i], front);
         c->num_lit = lit;
      }
      for (i = 0; i < sub->numlines; i++)
      {
         if (seg_po[sub->firstline + i])
            continue;
         hw_seg(c, &segs[sub->firstline + i], front);
         hw_seg_gaps(c, &segs[sub->firstline + i], GAPS_DRAW);
      }
   }
}

/* --- horizons ---------------------------------------------------------- */

/* A sector's floor or ceiling without an edge: squares about the view,
 * each a ring of four quads around the last, out to where a row of the
 * screen is all there is left.  Each quad's texture is counted from near
 * by it, so that the numbers stay small. */
#define HORIZON_NEAR 64.0f
#define HORIZON_FAR  4.0e6f

static void hw_horizon_plane(hw_ctx_t *c, float h, int pic, int light, int pinned)
{
   static const float at[4][2] = { {1, 1}, {-1, 1}, {-1, -1}, {1, -1} };
   float r0 = 0.0f, r1 = HORIZON_NEAR, tw, th;
   float grow = hw_view.bake ? 1.5f : 4.0f;    /* light baked in the corners needs them close */
   int bright;
   unsigned ref;

   if (pic == skyflatnum || (pic & PL_SKYFLAT))
      return;                       /* the sky is behind it all */
   bright = u_glow_present && U_GlowForFlat(pic) != NULL ? 255 : 0;
   ref = HW_TEXREF(HW_TK_FLAT, HW_FLAT(pic));
   HW_TexSize(ref, &tw, &th);
   light = (light + (hw_view.extralight << 4)) & ~15;
   while (r0 < HORIZON_FAR)
   {
      int side, i;
      for (side = 0; side < (r0 > 0.0f ? 4 : 1); side++)
      {
         float x[4], y[4], u0, v0, ahead = 0.0f;
         hw_vertex_t *v;
         for (i = 0; i < 4; i++)
         {
            /* the middle one is a square, the rest two corners of the
             * last ring and two of this */
            const float *a = r0 > 0.0f ? at[(side + (i == 1 || i == 2)) & 3] : at[i];
            float r = r0 > 0.0f && i < 2 ? r0 : r1, d;
            x[i] = a[0] * r;
            y[i] = a[1] * r;
            d = x[i] * hw_view.fx + y[i] * hw_view.fy;
            if (d > ahead)
               ahead = d;
         }
         if (ahead <= 0.0f)
            continue;
         v = HW_Alloc(c, ref, HW_ST_OPAQUE, c->view, 4, 0.0f);
         if (!v)
            return;
         u0 = (float)floor(((pinned ? 0.0f : hw_view.x) + x[0]) / tw);
         v0 = (float)floor(((pinned ? 0.0f : -hw_view.y) - y[0]) / th);
         for (i = 0; i < 4; i++)
            hw_put_further(v + i, hw_view.x + x[i], hw_view.y + y[i], h,
                  ((pinned ? 0.0f : hw_view.x) + x[i]) / tw - u0,
                  ((pinned ? 0.0f : -hw_view.y) - y[i]) / th - v0,
                  light, bright, 255, PLANE_FURTHER);
      }
      r0  = r1;
      r1 *= grow;
   }
}

/* What a horizon portal shows (Sector_SetPortal 3 and 4, Line_Horizon). */
/* A horizon's scene has the plain sky, if its sector has any. */
void HW_SceneHorizonSky(const hw_portal_cam_t *cam)
{
   sky_transfer = 0;
   sky_many     = 0;
   sky_found    = cam->horizon > 0 && cam->horizon <= numsectors
      && sectors[cam->horizon - 1].ceilingpic == skyflatnum;
}

void HW_SceneHorizon(hw_ctx_t *c, const hw_portal_cam_t *cam)
{
   const sector_t *sec;
   float fh, ch;
   if (cam->horizon < 1 || cam->horizon > numsectors)
      return;
   sec = &sectors[cam->horizon - 1];
   fh  = HW_F(sec->floorheight)   + (cam->pinned ? hw_view.z : 0.0f);
   ch  = HW_F(sec->ceilingheight) + (cam->pinned ? hw_view.z : 0.0f);
   if (fh < hw_view.z)
      hw_horizon_plane(c, fh, sec->floorpic, sec->lightlevel, cam->pinned);
   if (ch > hw_view.z)
      hw_horizon_plane(c, ch, sec->ceilingpic, sec->lightlevel, cam->pinned);
}

/* --- things ------------------------------------------------------------ */

/* A thing whose sprite is bound to a voxel model: the model's faces, a
 * unit to the voxel, standing on the thing's spot and turned as it
 * faces.  A run of voxels is four upright quads and two caps, each
 * textured with the run's column of the model's texture; KVX's own
 * flags and the side seen from leave most of them out. */
static void hw_voxel(hw_ctx_t *c, const voxel_model_t *vox, float x, float y,
      float z, angle_t yaw, int light, int bright, float dist)
{
   /* the four sides, in the model's x and y: left, right, front, back */
   static const float side_c[4][4] = {      /* its ends: x, x, then y, y */
      {-0.5f, -0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f, -0.5f},
      { 0.5f, -0.5f, -0.5f, -0.5f}, {-0.5f,  0.5f,  0.5f,  0.5f} };
   unsigned ref = HW_TEXREF(HW_TK_VOXEL, (unsigned)U_VoxelNum(vox));
   float rc = HW_F(finecosine[yaw >> ANGLETOFINESHIFT]);
   float rs = HW_F(finesine[yaw >> ANGLETOFINESHIFT]);
   float px = HW_F(vox->xpiv), py = HW_F(vox->ypiv);
   float tw, th, vlx, vly;
   int   aw, ah, band, seen[4], cx, cy, i;

   if (!vox->columns || !vox->slabs)
      return;
   HW_VoxelAtlas(vox->numslabs, vox->zsiz, &aw, &ah, &band);
   tw = (float)aw; th = (float)ah;
   /* where the view is, in the model's own axes */
   vlx = (hw_view.x - x) * rc + (hw_view.y - y) * rs;
   vly = (hw_view.y - y) * rc - (hw_view.x - x) * rs;

   for (cx = 0; cx < vox->xsiz; cx++)
   {
      float lx = (float)cx - px;
      seen[0] = vlx < lx - 0.5f;
      seen[1] = vlx > lx + 0.5f;
      for (cy = 0; cy < vox->ysiz; cy++)
      {
         const voxcolumn_t *col = &vox->columns[cx * vox->ysiz + cy];
         float ly = (float)cy - py;
         float wx[4], wy[4];
         int   si;
         if (col->count <= 0)
            continue;
         seen[2] = vly < ly - 0.5f;
         seen[3] = vly > ly + 0.5f;
         /* the cell's corners in the world: -x-y, +x-y, +x+y, -x+y */
         for (i = 0; i < 4; i++)
         {
            float ox = lx + ((i == 1 || i == 2) ? 0.5f : -0.5f);
            float oy = ly + (i >= 2 ? 0.5f : -0.5f);
            wx[i] = x + ox * rc - oy * rs;
            wy[i] = y + ox * rs + oy * rc;
         }
         for (si = 0; si < col->count; si++)
         {
            int s = col->first + si, f;
            const voxslab_t *sl = &vox->slabs[s];
            float zt = z + (float)(vox->zsiz - sl->ztop);
            float zb = zt - (float)sl->zleng;
            float u  = ((float)(s % aw) + 0.5f) / tw;
            float v0 = (float)((s / aw) * band) / th;
            float v1 = v0 + (float)sl->zleng / th;
            hw_vertex_t *v;
            /* never at the cost of the scene itself */
            if (c->vcount + 24u > c->vcap - c->vcap / 4
                  || c->nprims + 6u > c->pcap - c->pcap / 4)
               return;
            for (f = 0; f < 4; f++)
            {
               float ax, ay, bx, by;
               if (!seen[f] || !(sl->cullflags & (1 << f)))
                  continue;
               ax = x + (lx + side_c[f][0]) * rc - (ly + side_c[f][2]) * rs;
               ay = y + (lx + side_c[f][0]) * rs + (ly + side_c[f][2]) * rc;
               bx = x + (lx + side_c[f][1]) * rc - (ly + side_c[f][3]) * rs;
               by = y + (lx + side_c[f][1]) * rs + (ly + side_c[f][3]) * rc;
               v = HW_Alloc(c, ref, HW_ST_OPAQUE, c->view, 4, dist);
               if (!v)
                  return;
               hw_put(v + 0, ax, ay, zt, u, v0, light, bright, 255);
               hw_put(v + 1, ax, ay, zb, u, v1, light, bright, 255);
               hw_put(v + 2, bx, by, zb, u, v1, light, bright, 255);
               hw_put(v + 3, bx, by, zt, u, v0, light, bright, 255);
            }
            /* the caps: the run's first voxel on top, its last below */
            if ((sl->cullflags & 16) && hw_view.z > zt)
            {
               float vt = v0 + 0.5f / th;
               v = HW_Alloc(c, ref, HW_ST_OPAQUE, c->view, 4, dist);
               if (!v)
                  return;
               for (i = 0; i < 4; i++)
                  hw_put(v + i, wx[i], wy[i], zt, u, vt, light, bright, 255);
            }
            if ((sl->cullflags & 32) && hw_view.z < zb)
            {
               float vt = v1 - 0.5f / th;
               v = HW_Alloc(c, ref, HW_ST_OPAQUE, c->view, 4, dist);
               if (!v)
                  return;
               for (i = 0; i < 4; i++)
                  hw_put(v + i, wx[3 - i], wy[3 - i], zb, u, vt, light, bright, 255);
            }
         }
      }
   }
}

/* A sprite, as strips from its top to its foot.  Software draws a thing
 * whole though its picture reach below the floor it stands on or above
 * the ceiling over it, where a depth test would cut it off.  The part
 * beyond is drawn where the line of sight to it meets that plane: the
 * same pixels, at the plane's own depth, so that what stands in front
 * still hides it.  A strip there is upright, a row of the picture at the
 * nearest depth the row wants. */
#define SPR_LIFT 0.125f    /* off the plane, towards the view */

/* How near the foot has to come, of its distance, where the plane alone
 * would have it next to the view: that of a thing on a ledge, seen from no
 * higher than the ledge, only to before the nearest edge that would hide it. */
#define LIP_STEP  8.0f
#define LIP_UNDER 2.0f        /* so near the eye is the ledge */
/* The floors under a line of sight, from the view on: how far each goes and
 * how high it is, or that it has to be asked for, close to where the nodes
 * part it: what R_PointInSubsector says there is its own. */
#define LIP_FLOORS 64
#define LIP_NONE   -1.0e9f
typedef struct
{
   float x, y;              /* to where it ends, from the view */
   float lo, drop, step;    /* what hides, how far it falls and how often it is asked */
   int   n, over;           /* over: the rest does not matter, one before it hides */
   struct { float to, z; int ask; } floor[LIP_FLOORS];
} hw_lipline_t;

static void hw_lip_floor(hw_lipline_t *l, double to, float z, int ask)
{
   if (l->n && l->floor[l->n - 1].ask == ask && (ask || l->floor[l->n - 1].z == z))
      l->n--;
   if (l->n == LIP_FLOORS)
   {
      /* no more than that: the rest is asked for */
      l->n--;
      ask = 1;
   }
   l->floor[l->n].to  = (float)to;
   l->floor[l->n].z   = z;
   l->floor[l->n].ask = ask;
   l->n++;
}

static double hw_lip_off(const lip_node_t *n, double x, double y)
{
   return n->off + n->off_at * (fabs(x - n->x) + fabs(y - n->y));
}

/* The node that parts what is between the view and these two, or the
 * subsector all of it is in. */
static unsigned hw_lip_node(const hw_drawn_t *d)
{
   unsigned num = (unsigned)(numnodes - 1);
   while (!(num & NF_SUBSECTOR))
   {
      const lip_node_t *n = &lip_node[num];
      const double a = hw_view.y * n->nx - hw_view.x * n->ny - n->k;
      const double b = d->y0 * n->nx - d->x0 * n->ny - n->k;
      const double c = d->y1 * n->nx - d->x1 * n->ny - n->k;
      double off = n->off;
      if (n->off_at > 0.0f)
         off = hw_lip_off(n, hw_view.x, hw_view.y) + hw_lip_off(n, d->x0, d->y0) + hw_lip_off(n, d->x1, d->y1);
      if (a > off && b > off && c > off)
         num = n->child[1];
      else if (a < -off && b < -off && c < -off)
         num = n->child[0];
      else
         break;
   }
   return num;
}

static void hw_lip_floors(hw_lipline_t *l, unsigned num, double from, double to)
{
   while (!(num & NF_SUBSECTOR))
   {
      const lip_node_t *n = &lip_node[num];
      double at, by;
      double a, b, off = n->off;
      double a_in, b_in;
      int    side;
      /* all the floors under it are higher than what hides, or none reaches
       * the line of sight */
      if (lip_sure == stamp && (n->lowest > l->lo || n->highest <= hw_view.z - l->drop * (to + 0.01)))
      {
         hw_lip_floor(l, to, LIP_NONE, 0);
         return;
      }
      at   = hw_view.y * n->nx - hw_view.x * n->ny - n->k;
      by   = l->y * n->nx - l->x * n->ny;
      a    = at + by * from;
      b    = at + by * to;
      side = a > 0.0;
      if (n->off_at > 0.0f)
         off = hw_lip_off(n, hw_view.x + l->x * from, hw_view.y + l->y * from)
             + hw_lip_off(n, hw_view.x + l->x * to, hw_view.y + l->y * to);
      if (!side)
      {
         a = -a;
         b = -b;
      }
      if (a > off && b > off)
      {
         num = n->child[side];
         continue;
      }
      /* it is on that side up to a_in, and from b_in on the other */
      a_in = a > off  ? from + (to - from) * (a - off) / (a - b) : from;
      b_in = b < -off ? from + (to - from) * (a + off) / (a - b) : to;
      if (a_in > from)
         hw_lip_floors(l, n->child[side], from, a_in);
      if (l->over)
         return;
      if (b_in > a_in)
         hw_lip_floor(l, b_in, 0.0f, 1);
      if (b_in >= to)
         return;
      from = b_in;
      num  = n->child[!side];
   }
   {
      const float z = HW_F(subsectors[num & ~NF_SUBSECTOR].sector->floorheight);
      const double at = (hw_view.z - z) / l->drop;
      /* one that hides nothing as far as it goes is as good as none */
      const int hides = z <= l->lo && at < to + 0.01;
      hw_lip_floor(l, to, hides ? z : LIP_NONE, 0);
      /* and where it hides for as long as that, it is come upon */
      l->over = hides && to - (at > from ? at : from) > l->step * 1.01;
   }
}

static int hw_has_lip(const hw_drawn_t *d)
{
   return (d->beyond & 1) && d->zb < d->lo && hw_view.z >= d->lo
      && hw_view.z - d->lo < hw_min(LIP_UNDER, (hw_view.z - d->zb) * 0.7f);
}

/* Main thread, before the sets are cut: the nodes are told of the floors that
 * moved, in a scene with something that asks. */
static void hw_lip_sure(const hw_sprset_t *s, int num)
{
   int i, k;
   if (!lip_floor || lip_sure == stamp)
      return;
   for (; num > 0; num--, s++)
      for (i = s->from; i < s->things; i++)
         if (hw_has_lip(&s->drawn[i]))
         {
            for (k = 0; k < numsectors; k++)
               if (lip_floor[k] != sectors[k].floorheight)
                  lip_tell(k);
            lip_sure = stamp;
            return;
         }
}

static int hw_sprite_lip_hides(const hw_drawn_t *d, const hw_lipline_t *l, int *at, float t)
{
   float z;
   while (*at < l->n && t > l->floor[*at].to)
      ++*at;
   if (*at < l->n && !l->floor[*at].ask)
      z = l->floor[*at].z;
   else
      z = HW_F(R_PointInSubsector((fixed_t)((hw_view.x + l->x * t) * 65536.0f),
               (fixed_t)((hw_view.y + l->y * t) * 65536.0f))->sector->floorheight);
   return z <= d->lo && z > hw_view.z - (hw_view.z - d->zb) * t;
}

static float hw_sprite_lip(const hw_drawn_t *d, float least)
{
   const float eye = hw_view.z, from = (eye - d->lo) / (eye - d->zb);
   const float step = hw_max(LIP_STEP / d->dist, 1.0f / 64.0f);
   float lip = 1.0f;
   unsigned node = ~0u;
   hw_lipline_t l;
   int i, k;
   l.lo   = d->lo;
   l.drop = eye - d->zb;
   l.step = step;
   for (i = 0; i < 3; i++)
   {
      float out = hw_max(from, least), in = out;
      int   at = 0, was = 0;
      l.x = (i == 0 ? d->x : i == 1 ? d->x0 : d->x1) - hw_view.x;
      l.y = (i == 0 ? d->y : i == 1 ? d->y0 : d->y1) - hw_view.y;
      l.n = l.over = 0;
      if (in < lip && !hw_sprite_lip_hides(d, &l, &at, in))
      {
         /* from there on, the first place that is hidden */
         if (numnodes && lip_node)
         {
            if (node == ~0u)
               node = hw_lip_node(d);
            hw_lip_floors(&l, node, in, lip);
         }
         do
         {
            was = at;
            out = in;
            in  = hw_min(in + step, lip);
            /* over what hides nothing with no more asked */
            while (at < l.n && !l.floor[at].ask && l.floor[at].z == LIP_NONE && in <= l.floor[at].to && in < lip)
            {
               out = in;
               in  = hw_min(in + step, lip);
            }
         } while (in < lip && !hw_sprite_lip_hides(d, &l, &at, in));
      }
      for (k = 0; k < 5 && out < in; k++)
      {
         const float mid = (in + out) * 0.5f;
         at = was;
         if (hw_sprite_lip_hides(d, &l, &at, mid))
            in = mid;
         else
         {
            out = mid;
            was = at;
         }
      }
      lip = hw_min(lip, in);
   }
   return lip - 1.0f / d->dist;
}

static int hw_sprite_rows(hw_sprow_t *r, float zt, float zb, int h, int beyond,
      float lo, float hi, float least)
{
   int n = 0, i;
   float eye = hw_view.z, step = h > 0 ? (zt - zb) / (float)h : 0.0f;
   /* a plane matters only from the side it is seen on */
   int over  = (beyond & 2) && zt > hi && eye < hi - 1.0f;
   int under = (beyond & 1) && zb < lo && eye >= lo;
   int first = 0, last = h, stride = 1;
   if (step <= 0.0f || (!over && !under))
   {
      r[0].z = zt; r[0].v = 0.0f; r[0].pull = 1.0f;
      r[1].z = zb; r[1].v = 1.0f; r[1].pull = 1.0f;
      return 2;
   }
   if (over)
   {
      float rows = (zt - hi) / step;
      first = (int)rows;
      if ((float)first < rows) first++;
      if (first > h) first = h;
   }
   if (under)
   {
      last = (int)((zt - lo) / step);
      if (last < first) last = first;
   }
   if (first + (h - last) > SPR_ROWS - 4)
      stride = (first + (h - last)) / (SPR_ROWS - 4) + 1;
   for (i = 0; i <= h; i++)
   {
      float z;
      if (i > first && i < last)
         i = last;
      z = zt - step * (float)i;
      if (stride > 1 && ((i < first && i % stride) || (i > last && i < h && (h - i) % stride)))
         continue;
      r[n].z    = z;
      r[n].v    = (float)i / (float)h;
      r[n].pull = 1.0f;
      if (over && z > hi)
         r[n].pull = (hi - SPR_LIFT - eye) / (z - eye);
      else if (under && z < lo)
         r[n].pull = hw_max((eye - lo - SPR_LIFT) / (eye - z), least);
      n++;
   }
   return n;
}

#ifdef HW_SSE2
/* hw_sprite_rows for most of those that need more than one strip: on a floor
 * that the view is over, with nothing beyond the ceiling and a strip for each
 * row.  And what comes of them where no wall is: where each row is on the
 * screen, how far off each strip is drawn and how far the nearest is.  Writes
 * up to three rows more than there are.  0: it is another's. */
static int hw_sprite_sunk(hw_sprow_t *r, float *at, float *dist, const hw_drawn_t *d, float least,
      float *front)
{
   const float eye = hw_view.z, step = d->h > 0 ? (d->zt - d->zb) / (float)d->h : 0.0f;
   const float how = eye - d->lo - SPR_LIFT;
   const __m128 one = _mm_set1_ps(1.0f), eyes = _mm_set1_ps(eye);
   __m128 was, nearest = _mm_set1_ps(d->dist);
   float pulls[SPR_ROWS + 4], out[4];
   int last, i, k, n = 1;
   if (step <= 0.0f || !(d->beyond & 1) || d->zb >= d->lo || eye < d->lo
         || ((d->beyond & 2) && d->zt > d->hi && eye < d->hi - 1.0f))
      return 0;
   last = (int)((d->zt - d->lo) / step);
   if (last < 1)
      last = 1;
   if (d->h - last > SPR_ROWS - 5)
      return 0;
   r[0].z    = d->zt;
   r[0].v    = 0.0f;
   r[0].pull = pulls[0] = d->zt < d->lo ? hw_max(how / (eye - d->zt), least) : 1.0f;
   at[0]     = (d->zt - eye) * (1.0f / d->dist);
   for (i = last; i <= d->h; i += 4, n += 4)
   {
      const __m128 num = _mm_cvtepi32_ps(_mm_add_epi32(_mm_set1_epi32(i), _mm_setr_epi32(0, 1, 2, 3)));
      __m128 z  = _mm_sub_ps(_mm_set1_ps(d->zt), _mm_mul_ps(_mm_set1_ps(step), num));
      __m128 v  = _mm_div_ps(num, _mm_set1_ps((float)d->h));
      __m128 in = _mm_cmplt_ps(z, _mm_set1_ps(d->lo));
      __m128 p  = _mm_max_ps(_mm_div_ps(_mm_set1_ps(how), _mm_sub_ps(eyes, z)), _mm_set1_ps(least));
      __m128 no = _mm_setzero_ps();
      p = _mm_or_ps(_mm_and_ps(in, p), _mm_andnot_ps(in, one));
      _mm_storeu_ps(at + n, _mm_mul_ps(_mm_sub_ps(z, eyes), _mm_set1_ps(1.0f / d->dist)));
      _mm_storeu_ps(pulls + n, p);
      _MM_TRANSPOSE4_PS(z, v, p, no);
      _mm_storeu_ps(&r[n].z, z);
      _mm_storeu_ps(&r[n + 1].z, v);
      _mm_storeu_ps(&r[n + 2].z, p);
      _mm_storeu_ps(&r[n + 3].z, no);
   }
   n = 2 + d->h - last;
   pulls[n] = pulls[n + 1] = pulls[n + 2] = pulls[n + 3] = 1.0e9f;
   for (k = 0; k < n - 1; k += 4)
   {
      was = _mm_mul_ps(_mm_min_ps(_mm_loadu_ps(pulls + k), _mm_loadu_ps(pulls + k + 1)), _mm_set1_ps(d->dist));
      _mm_storeu_ps(dist + k, was);
      nearest = _mm_min_ps(nearest, was);
   }
   _mm_storeu_ps(out, nearest);
   out[0] = hw_min(out[0], out[1]);
   out[2] = hw_min(out[2], out[3]);
   *front = hw_min(out[0], out[2]);
   return n;
}
#endif

/* The same for walls.  One hides a sprite only from things behind it: a
 * thing's middle in front, the picture goes over the wall though it
 * reach into it, as a bullet's puff does on every wall not seen square
 * on.  The columns past such a wall are drawn where the line of sight
 * meets it.  And of a thing behind it nothing shows, though the picture
 * reach out: those columns are drawn just past it.  Returns how many parts across the sprite is drawn in, how
 * far to each and the column it goes up to, of SPR_COLS. */

/* Whether what is in view of a wall is all nearer than this (-1), all
 * farther (1) or neither: software asks it of each piece it draws.  2:
 * nothing of it is in view. */
static int hw_wall_side(float px, float py, float dx, float dy, float dist)
{
   float d1 = (px - hw_view.x) * hw_view.fx + (py - hw_view.y) * hw_view.fy;
   float s1 = (px - hw_view.x) * hw_view.rx + (py - hw_view.y) * hw_view.ry;
   float dd = dx * hw_view.fx + dy * hw_view.fy, ds = dx * hw_view.rx + dy * hw_view.ry;
   float from = 0.0f, to = 1.0f;
   int   i;
   for (i = 0; i < 2; i++)
   {
      /* how far inside one side of the view its ends are */
      float side = i ? -1.0f : 1.0f;
      float a = d1 * hw_view.tan_h + s1 * side, b = a + dd * hw_view.tan_h + ds * side;
      if (a < 0.0f && b < 0.0f)
         return 2;
      if (a < 0.0f && a / (a - b) > from)
         from = a / (a - b);
      if (b < 0.0f && a / (a - b) < to)
         to = a / (a - b);
   }
   if (from >= to)
      return 2;
   from = d1 + dd * from;
   to   = d1 + dd * to;
   return from < dist && to < dist ? -1 : from > dist && to > dist ? 1 : 0;
}

/* The columns' edges a wall is over, held against how far each is drawn
 * already: 1.0 where it is, less for nearer, more for farther. */
typedef struct
{
   float edge[SPR_EDGES];             /* how far */
   float ex[SPR_EDGES], ey[SPR_EDGES];  /* where, from the view */
   float at[SPR_EDGES];               /* and of the way across */
} hw_sprcols_t;

static void hw_sprite_wall(hw_sprcols_t *e, const float *run, int front, float at_eye,
      float at0, float at1, float dist, float most)
{
   const float px = run[0], py = run[1], dx = run[2], dy = run[3];
   const float len2 = dx * dx + dy * dy, lift = SPR_LIFT * 2.0f / dist;
   int k;
#ifdef HW_SSE2
   const __m128 eye = _mm_set1_ps(at_eye), none = _mm_setzero_ps();
   for (k = 0; k <= SPR_COLS; k += 4)
   {
      __m128 was  = _mm_loadu_ps(e->edge + k);
      __m128 at   = _mm_add_ps(_mm_set1_ps(at0), _mm_mul_ps(_mm_set1_ps(at1 - at0), _mm_loadu_ps(e->at + k)));
      __m128 t    = _mm_div_ps(eye, _mm_sub_ps(eye, at));
      __m128 wx   = _mm_add_ps(_mm_set1_ps(hw_view.x), _mm_mul_ps(_mm_loadu_ps(e->ex + k), t));
      __m128 wy   = _mm_add_ps(_mm_set1_ps(hw_view.y), _mm_mul_ps(_mm_loadu_ps(e->ey + k), t));
      __m128 along = _mm_add_ps(_mm_mul_ps(_mm_sub_ps(wx, _mm_set1_ps(px)), _mm_set1_ps(dx)),
            _mm_mul_ps(_mm_sub_ps(wy, _mm_set1_ps(py)), _mm_set1_ps(dy)));
      __m128 is   = _mm_and_ps(_mm_cmpge_ps(along, none), _mm_cmple_ps(along, _mm_set1_ps(len2)));
      if (front)
      {
         is = _mm_and_ps(is, _mm_cmplt_ps(at, none));
         t  = _mm_max_ps(_mm_sub_ps(t, _mm_set1_ps(lift)), _mm_set1_ps(most));
         is = _mm_and_ps(is, _mm_cmplt_ps(t, was));
      }
      else
      {
         is = _mm_and_ps(is, _mm_and_ps(_mm_cmpgt_ps(at, none),
                  _mm_cmplt_ps(at, _mm_set1_ps(at_eye * 0.75f))));
         t  = _mm_add_ps(t, _mm_set1_ps(lift));
         is = _mm_and_ps(is, _mm_and_ps(_mm_cmpge_ps(was, _mm_set1_ps(1.0f)), _mm_cmpgt_ps(t, was)));
      }
      _mm_storeu_ps(e->edge + k, _mm_or_ps(_mm_and_ps(is, t), _mm_andnot_ps(is, was)));
   }
#else
   for (k = 0; k <= SPR_COLS; k++)
   {
      float at = at0 + (at1 - at0) * e->at[k], t, along;
      if (front ? at >= 0.0f : at <= 0.0f || at >= at_eye * 0.75f)
         continue;
      t = at_eye / (at_eye - at);
      along = (hw_view.x + e->ex[k] * t - px) * dx + (hw_view.y + e->ey[k] * t - py) * dy;
      if (along < 0.0f || along > len2)
         continue;
      if (!front)
      {
         t += lift;
         if (e->edge[k] >= 1.0f && t > e->edge[k])
            e->edge[k] = t;
         continue;
      }
      t -= lift;
      if (t < most)
         t = most;
      if (t < e->edge[k])
         e->edge[k] = t;
   }
#endif
}

/* Whether a line hides any of a thing behind it that is seen from z0 to z1:
 * over a step no higher than SPR_STEP all of it is in the opening.  What is
 * under its own floor counts where that is over the view: there it does.  Put
 * behind the line for that, it would be behind all else that is there. */
#define SPR_STEP 2.0f
static int hw_line_hides(const line_t *l, float z0, float z1)
{
   const sector_t *f = l->frontsector, *b = l->backsector;
   fixed_t floor, ceiling;
   if (!f || !b || l->sidenum[0] < 0 || sides[l->sidenum[0]].midtexture
         || f->floor_slope || b->floor_slope || f->ceiling_slope || b->ceiling_slope)
      return 1;
   floor   = f->floorheight > b->floorheight ? f->floorheight : b->floorheight;
   ceiling = f->ceilingheight < b->ceilingheight ? f->ceilingheight : b->ceilingheight;
   return HW_F(floor) > z0 + SPR_STEP || HW_F(ceiling) < z1 - SPR_STEP;
}

static int hw_sprite_cols(float *pull, int *upto, float x, float y, float x0, float y0,
      float x1, float y1, float dist, float z0, float z1)
{
   float lo_x = x0 < x1 ? x0 : x1, hi_x = x0 < x1 ? x1 : x0;
   float lo_y = y0 < y1 ? y0 : y1, hi_y = y0 < y1 ? y1 : y0;
   hw_sprcols_t e;
   float *edge = e.edge, most = (HW_VIEW_NEAR + 1.0f) / dist;
   int bx0, bx1, by0, by1, bx, by, k, n = 1;
   int had[8], nhad = 0;              /* the lines met last, as one is in many blocks */
   fixed_t out_l, out_r, out_b, out_t;

   pull[0] = 1.0f;
   upto[0] = SPR_COLS;
   if (!blockmap || !line_first || !line_box || !line_run || dist <= HW_VIEW_NEAR + 2.0f)
      return 1;
   out_l = (fixed_t)(lo_x * 65536.0f);
   out_r = (fixed_t)(hi_x * 65536.0f);
   out_b = (fixed_t)(lo_y * 65536.0f);
   out_t = (fixed_t)(hi_y * 65536.0f);
   bx0 = P_BlockX(out_l, 0);
   bx1 = P_BlockX(out_r, 0);
   by0 = P_BlockY(out_b, 0);
   by1 = P_BlockY(out_t, 0);
   /* a line this far to a side is past it however a float rounds */
   out_l -= FRACUNIT; out_r += FRACUNIT;
   out_b -= FRACUNIT; out_t += FRACUNIT;
   if (bx0 < 0) bx0 = 0;
   if (by0 < 0) by0 = 0;
   if (bx1 >= bmapwidth)  bx1 = bmapwidth - 1;
   if (by1 >= bmapheight) by1 = bmapheight - 1;
   for (by = by0; by <= by1; by++)
      for (bx = bx0; bx <= bx1; bx++)
      {
         const long *list = blockmaplump + blockmap[by * bmapwidth + bx];
         for (; *list != -1; list++)
         {
            const line_t *l;
            const fixed_t *box;
            const sector_t *f, *b;
            float px, py, dx, dy;
            int m;
            if (*list < 0 || *list >= numlines)
               continue;
            box = line_box[*list];
            if (box[0] < out_l || box[1] < out_b || box[2] > out_r || box[3] > out_t)
               continue;
            for (k = nhad < 8 ? nhad : 8; k-- > 0 && had[k] != *list;)
               ;
            if (k >= 0)
               continue;
            had[nhad++ & 7] = (int)*list;
            l  = &lines[*list];
            px = HW_F(l->v1->x); py = HW_F(l->v1->y);
            dx = HW_F(l->dx);    dy = HW_F(l->dy);
            if ((px < lo_x && px + dx < lo_x) || (px > hi_x && px + dx > hi_x)
                  || (py < lo_y && py + dy < lo_y) || (py > hi_y && py + dy > hi_y))
               continue;
            /* one with nothing to hide it by */
            f = l->frontsector; b = l->backsector;
            if (f && b && f->floorheight == b->floorheight && f->ceilingheight == b->ceilingheight
                  && l->sidenum[0] >= 0 && !sides[l->sidenum[0]].midtexture)
               continue;
            for (m = line_first[*list]; m < line_first[*list + 1]; m++)
            {
               const float *run = line_run[m];
               float at_eye, at_mid, at0, at1;
               int side, front;
               px = run[0]; py = run[1];
               dx = run[2]; dy = run[3];
               at_eye = (hw_view.x - px) * dy - (hw_view.y - py) * dx;
               at_mid = (x - px) * dy - (y - py) * dx;
               if (at_eye <= 0.0f)
                  continue;
               front = at_mid > 0.0f;
               /* on it: the side software takes that for */
               if (fabs(at_mid) < 0.01f * (fabs(dx) + fabs(dy)))
                  front = !R_PointOnSegSide((fixed_t)(x * 65536.0f), (fixed_t)(y * 65536.0f),
                        &segs[line_seg[m]]);
               at0 = (x0 - px) * dy - (y0 - py) * dx;
               at1 = (x1 - px) * dy - (y1 - py) * dx;
               if (front ? at0 >= 0.0f && at1 >= 0.0f : at0 <= 0.0f && at1 <= 0.0f)
                  continue;
               /* a wall nearer than the thing from end to end does hide
                * it, and one farther does not */
               side = hw_wall_side(px, py, dx, dy, dist);
               if (side == 2 || side == (front ? -1 : 1))
                  continue;
               if (!front && !hw_line_hides(l, z0, z1))
                  continue;
               if (n == 1)
               {
                  n = SPR_COLS;
                  for (k = 0; k < SPR_EDGES; k++)
                  {
                     e.at[k]   = (float)k / (float)SPR_COLS;
                     e.ex[k]   = x0 + (x1 - x0) * e.at[k] - hw_view.x;
                     e.ey[k]   = y0 + (y1 - y0) * e.at[k] - hw_view.y;
                     e.edge[k] = 1.0f;
                  }
               }
               hw_sprite_wall(&e, run, front, at_eye, at0, at1, dist, most);
            }
         }
      }
   if (n == 1)
      return 1;
   /* columns pulled as far, most of them not at all, are drawn as one */
   for (k = bx = 0; k < n; k++)
   {
      float p = edge[k] < edge[k + 1] ? edge[k] : edge[k + 1];
      if (p >= 1.0f)
         p = edge[k] > edge[k + 1] ? edge[k] : edge[k + 1];
      if (bx && pull[bx - 1] == p)
         upto[bx - 1] = k + 1;
      else
      {
         pull[bx]   = p;
         upto[bx++] = k + 1;
      }
   }
   return bx;
}

/* HW_LightFactor for a light as a vertex has it, which is what `level` is
 * before the distance: HW_VERT_LEVEL. */
#define HW_VERT_LEVEL(light) (60.5f - (float)(light) * 0.25f)
static INLINE float hw_vert_factor(float level, float dist)
{
   level -= 1280.0f / (dist < 1.0f ? 1.0f : dist);
#ifdef HW_SSE2
   level = _mm_cvtss_f32(_mm_min_ss(_mm_max_ss(_mm_set_ss(level), _mm_setzero_ps()), _mm_set_ss(31.0f)));
#else
   if (level < 0.0f)  level = 0.0f;
   if (level > 31.0f) level = 31.0f;
#endif
   return 1.0f - level * (1.0f / 32.0f);
}

/* A vertex drawn `to` ahead, lit as if it were `from` ahead, where its
 * light comes to `factor`: by whole units in the vertex, and the rest in
 * its colour. */
static INLINE void hw_vert_light(hw_vertex_t *v, const hw_vertex_t *look, float from, float factor,
      float level, float to)
{
   int   further = from - to < 255.0f ? (int)(from - to) : 255;
   float k;
   if (further < 0)
      further = 0;
   k = factor / hw_vert_factor(level, to + (float)further);
   v->further = (unsigned char)further;
   v->r = (unsigned char)((float)look->r * k + 0.5f);
   v->g = look->g == look->r ? v->r : (unsigned char)((float)look->g * k + 0.5f);
   v->b = look->b == look->r ? v->r : (unsigned char)((float)look->b * k + 0.5f);
}

/* The things of a set, nearest first: by_dist, by way of by_dist2.  The
 * view is walked front to back, so they come in long runs. */
static void hw_sprites_by_dist(hw_sprset_t *s, int n)
{
   hw_bydist_t *from = s->by_dist, *to = s->by_dist2, *t;
   const hw_drawn_t *drawn = s->drawn + s->from;
   int i, run, at;
   for (i = 0; i < n; i++)
   {
      float d = drawn[i].dist;
      int first = i & ~7;
      for (at = i; at > first && from[at - 1].dist > d; at--)
         from[at] = from[at - 1];
      from[at].dist = d;
      from[at].l    = drawn[i].l;
      from[at].r    = drawn[i].r;
      from[at].i    = i;
   }
   for (run = 8; run < n; run *= 2)
   {
      for (at = 0; at < n; at += run * 2)
      {
         int l = at, le = at + run < n ? at + run : n;
         int r = le, re = at + run * 2 < n ? at + run * 2 : n, o = at;
         if (r == re || from[le - 1].dist <= from[r].dist)
         {
            memcpy(to + at, from + at, sizeof(*to) * (size_t)(re - at));
            continue;
         }
         while (l < le && r < re)
            to[o++] = from[r].dist < from[l].dist ? from[r++] : from[l++];
         while (l < le)
            to[o++] = from[l++];
         while (r < re)
            to[o++] = from[r++];
      }
      t = from; from = to; to = t;
   }
   s->by_dist  = from;
   s->by_dist2 = to;
}

/* The same by where they are on the screen: each strip of it has those
 * that reach into it, nearest first still, but for the few that are wide,
 * which are by themselves. */
static void hw_sprites_by_strip(hw_sprset_t *s, int n)
{
   int i, b, at = 0;
   memset(s->strip, 0, sizeof(s->strip));
   for (i = 0; i < n; i++)
   {
      hw_bydist_t *p = &s->by_dist[i];
      float l = (p->l + s->reach) * s->strips, r = (p->r + s->reach) * s->strips;
      p->s0 = (short)(l <= 0.0f ? 0 : l >= (float)(SPR_STRIPS - 1) ? SPR_STRIPS - 1 : (int)l);
      p->s1 = (short)(r <= 0.0f ? 0 : r >= (float)(SPR_STRIPS - 1) ? SPR_STRIPS - 1 : (int)r);
      if (p->s1 - p->s0 >= SPR_WIDE)
         s->strip[SPR_STRIPS]++;
      else
         for (b = p->s0; b <= p->s1; b++)
            s->strip[b]++;
   }
   for (b = 0; b <= SPR_STRIPS; b++)
   {
      at += s->strip[b];
      s->strip[b] = at;
   }
   s->strip[SPR_STRIPS + 1] = at;
   for (i = n; i-- > 0;)
   {
      const hw_bydist_t *p = &s->by_dist[i];
      if (p->s1 - p->s0 >= SPR_WIDE)
         s->in_strip[--s->strip[SPR_STRIPS]] = i;
      else
         for (b = p->s0; b <= p->s1; b++)
            s->in_strip[--s->strip[b]] = i;
   }
}

/* The parts of a sprite that are drawn nearer than it is, which are all of
 * it that may be over what is in front of it; and the box around them.
 * `steady` is told whether they are one under the other, each as far as the
 * one over it or so much nearer that what that one moves it moves again. */
static int hw_sprite_parts(hw_sprset_t *s, const hw_drawn_t *d, hw_sprpart_t *box, int *steady)
{
   const float *dist = s->dist + d->quad, *at = s->row_at + d->row;
   const hw_spredge_t *e = s->edge + d->edge;
   hw_sprpart_t *p = s->part;
   int row, col;
   box->foot = box->l = box->to = 1.0e9f;
   box->top  = box->r = -1.0e9f;
   *steady   = d->ncols == 1;
   for (row = 0; row < d->nrows; row++)
      for (col = 0; col < d->ncols; col++, dist++)
      {
         if (*dist >= d->dist || *dist - SPR_LIFT * 0.5f < HW_VIEW_NEAR + 0.1f)
            continue;
         p->dist = *dist;
         p->to   = *dist - SPR_LIFT * 0.5f;
         p->top  = at[row];     p->foot = at[row + 1];
         p->l    = e[col].s;    p->r    = e[col + 1].s;
         if (p->top  > box->top)  box->top  = p->top;
         if (p->foot < box->foot) box->foot = p->foot;
         if (p->l    < box->l)    box->l    = p->l;
         if (p->r    > box->r)    box->r    = p->r;
         if (p > s->part && (p->top != p[-1].foot
                  || (p->dist != p[-1].dist && p[-1].to < p->dist - SPR_LIFT * 0.25f)))
            *steady = 0;
         p++;
      }
   return (int)(p - s->part);
}

/* What of q those are over, though it is in front, is drawn nearer still.
 * Returns whether anything was. */
static int hw_sprite_over(hw_sprset_t *s, int nparts, int steady, hw_drawn_t *q)
{
   const hw_sprpart_t *p = s->part, *end = p + nparts;
   const float *at = s->row_at + q->row;
   const hw_spredge_t *e = s->edge + q->edge;
   float *dist = s->dist + q->quad, l = e[0].s, r = e[q->ncols].s;
   int row, col, more = 0;
   if (steady && q->ncols == 1)
   {
      /* of those over a strip the lowest has the last word, and a strip it
       * does not move none does: down both of them once */
      if (r <= p->l || l >= p->r)
         return 0;
      for (row = 0; row < q->nrows; row++)
      {
         while (p + 1 < end && p[1].top > at[row + 1])
            p++;
         if (p->top > at[row + 1] && p->foot < at[row] && p->dist <= q->dist
               && dist[row] >= p->dist - SPR_LIFT * 0.25f)
         {
            dist[row] = p->to;
            if (p->to < q->front)
               q->front = p->to;
            more = 1;
         }
      }
      q->look |= more;
      return more;
   }
   for (; p < end; p++)
   {
      if (p->dist > q->dist || at[0] <= p->foot || at[q->nrows] >= p->top || r <= p->l || l >= p->r)
         continue;
      for (row = 0; at[row + 1] >= p->top; row++)
         ;
      for (; row < q->nrows && at[row] > p->foot; row++)
         for (col = 0; col < q->ncols; col++)
         {
            float *d = &dist[row * q->ncols + col];
            if (*d < p->dist - SPR_LIFT * 0.25f || e[col + 1].s <= p->l || e[col].s >= p->r)
               continue;
            *d = p->to;
            if (p->to < q->front)
               q->front = p->to;
            more = 1;
         }
   }
   if (more)
      q->look = 1;
   return more;
}

/* A sprite with a part drawn nearer than it is, to clear a floor or a
 * wall, may not cover one that is in front of it: what of that one the
 * part would is drawn nearer still. */
static void hw_sprites_order(hw_sprset_t *s, int n, int pulled)
{
   hw_drawn_t *drawn = s->drawn + s->from;
   const hw_bydist_t *by;
   int pass, more = pulled, i, j, a, b, tied = 0;
   hw_sprites_by_dist(s, n);
   by = s->by_dist;
   for (i = 1; i < n && !tied; i++)
      tied = by[i].dist - by[i - 1].dist < 0.01f
         && by[i].l < by[i - 1].r && by[i].r > by[i - 1].l;
   if (!pulled && !tied)
      return;
   /* Of things on one spot, as a monster is on what it guards, the first
    * is on top, as in software. */
   for (i = 0; i < n; i = j)
   {
      int k, m;
      unsigned char covers[64];     /* those of the others each is before */
#ifdef HW_SSE2
      float l[68], r[68];
#endif
      for (j = i + 1; j < n && by[j].dist - by[i].dist < 0.01f; j++)
         ;
      /* but not each against each of a crowd */
      if (j == i + 1 || j - i > 64)
         continue;
      memset(covers, 0, sizeof(covers));
#ifdef HW_SSE2
      for (k = i; k < j; k++)
      {
         l[k - i] = by[k].l;
         r[k - i] = by[k].r;
      }
      for (k = j - i; k < j - i + 4; k++)
         l[k] = r[k] = 1.0e9f;      /* beside none of them */
#endif
      for (k = i; k < j; k++)
      {
         const hw_bydist_t *p = &by[k];
         m = k + 1;
#ifdef HW_SSE2
         /* most in a row of a crowd are beside each other: four at once */
         for (; m < j; m += 4)
         {
            int o = m, is = _mm_movemask_ps(_mm_and_ps(
                     _mm_cmplt_ps(_mm_loadu_ps(l + (m - i)), _mm_set1_ps(p->r)),
                     _mm_cmpgt_ps(_mm_loadu_ps(r + (m - i)), _mm_set1_ps(p->l))));
            for (; is; is >>= 1, o++)
               if (is & 1)
                  covers[(by[o].i > p->i ? k : o) - i]++;
         }
#else
         for (; m < j; m++)
            if (by[m].l < p->r && by[m].r > p->l)
               covers[(by[m].i > p->i ? k : m) - i]++;
#endif
      }
      for (k = i; k < j; k++)
      {
         hw_drawn_t *p = &drawn[by[k].i];
         int over = covers[k - i] > 8 ? 8 : covers[k - i];
         p->order = p->dist - SPR_LIFT * 0.25f * (float)over;
         for (a = 0; over && a < p->nrows * p->ncols; a++)
         {
            float to = s->dist[p->quad + a] - SPR_LIFT * 0.25f * (float)over;
            if (to < HW_VIEW_NEAR + 0.1f)
               continue;
            s->dist[p->quad + a] = to;
            if (to < p->front)
               p->front = to;
         }
      }
   }
   if (more)
      hw_sprites_by_strip(s, n);
   for (pass = 0; more && pass < 8; pass++)
   {
      /* how many in each strip are nearer than the one looked at, or as near */
      int before[SPR_STRIPS + 1];
      memcpy(before, s->strip + 1, sizeof(before));
      more = 0;
      /* from the back, as what is moved is always nearer */
      for (i = n; i-- > 0;)
      {
         const hw_bydist_t *p = &by[i];
         hw_drawn_t *d = &drawn[p->i];
         hw_sprpart_t box;
         int nparts, steady;
         if (p->s1 - p->s0 >= SPR_WIDE)
            before[SPR_STRIPS]--;
         else
            for (b = p->s0; b <= p->s1; b++)
               before[b]--;
         if (!d->look)
            continue;
         d->look = 0;
         if (!(nparts = hw_sprite_parts(s, d, &box, &steady)))
            continue;
         for (b = p->s0; b <= p->s1 + 1; b++)
         {
            int strip = b <= p->s1 ? b : SPR_STRIPS;
            int at = before[strip], first = s->strip[strip];
            /* those nearer than it, as far as its nearest part */
            while (at-- > first)
            {
               const hw_bydist_t *q = &by[s->in_strip[at]];
               hw_drawn_t *o;
               if (q->dist < d->front)
                  break;
               if (q->dist >= p->dist)
                  continue;
               /* in the first strip that both are in, and in no other */
               if (q->r <= box.l || q->l >= box.r
                     || (strip != SPR_STRIPS && b != (q->s0 > p->s0 ? q->s0 : p->s0)))
                  continue;
               o = &drawn[q->i];
               if (s->row_at[o->row] > box.foot && s->row_at[o->row + (unsigned)o->nrows] < box.top)
                  more |= hw_sprite_over(s, nparts, steady, o);
            }
         }
      }
   }
}

/* Cuts the things of a set, from s->from on, into the parts they are drawn
 * in, and says how far off each part is drawn.  It stops at s->upto, with
 * the set full: what is left is another's.  Any thread. */
static void hw_sprites_cut(hw_sprset_t *s)
{
   int i, k, made, pulled = 0;
   unsigned nquads = 0, nrow = 0, nedge = 0;
   for (i = s->from; i < s->things; i++)
   {
      hw_drawn_t *d = &s->drawn[i];
      hw_sprow_t *rows = s->row + nrow;
      float cols[SPR_COLS], *dist, eye = 1.0f / d->dist, least;
      int upto[SPR_COLS], row, col, n = 0;
      hw_spredge_t *e;
      if (nquads + SPR_ROWS * SPR_COLS > SPR_QUADS)
         break;
      least = hw_min((HW_VIEW_NEAR + 1.0f) * eye, 1.0f);
      if (hw_has_lip(d))
         least = hw_max(least, hw_sprite_lip(d, least));
      d->front = d->dist;
#ifdef HW_SSE2
      n = hw_sprite_sunk(rows, s->row_at + nrow, s->dist + nquads, d, least, &d->front);
#endif
      made = n;
      if (!made)
      {
         n = hw_sprite_rows(rows, d->zt, d->zb, d->h, d->beyond, d->lo, d->hi, least);
         for (k = 0; k < n; k++)
            s->row_at[nrow + k] = (rows[k].z - hw_view.z) * eye;
      }
      d->nrows = (short)(n - 1);
      d->ncols = (short)hw_sprite_cols(cols, upto, d->x, d->y, d->x0, d->y0, d->x1, d->y1, d->dist,
            hw_view.z < d->lo ? d->zb : hw_max(d->zb, d->lo),
            hw_view.z > d->hi ? d->zt : hw_min(d->zt, d->hi));
      d->row  = nrow;
      d->edge = nedge;
      d->quad = nquads;
      nrow   += (unsigned)n;
      e = s->edge + nedge;
      for (k = 0; k <= d->ncols; k++)
      {
         float at = k ? (float)upto[k - 1] / (float)SPR_COLS : 0.0f;
         e[k].x = d->x0 + (d->x1 - d->x0) * at - hw_view.x;
         e[k].y = d->y0 + (d->y1 - d->y0) * at - hw_view.y;
         e[k].u = d->u0 + (d->u1 - d->u0) * at;
         e[k].s = (e[k].x * hw_view.rx + e[k].y * hw_view.ry) * eye;
      }
      nedge += (unsigned)d->ncols + 1u;
      dist = s->dist + nquads;
      d->order = d->dist;
      /* most have no wall at them, and are done */
      if (made && d->ncols == 1 && cols[0] == 1.0f)
         row = d->nrows;
      else
      {
         row = 0;
         d->front = d->dist;
      }
      for (; row < d->nrows; row++)
      {
         float pull = rows[row].pull < rows[row + 1].pull ? rows[row].pull : rows[row + 1].pull;
         for (col = 0; col < d->ncols; col++)
         {
            float wall = cols[col];
            if (!(wall < pull || (wall > 1.0f && pull == 1.0f)))
               wall = pull;
            wall *= d->dist;
            *dist++ = wall;
            if (wall < d->front)
               d->front = wall;
         }
      }
      nquads += (unsigned)(d->nrows * d->ncols);
      d->look = d->front < d->dist;
      pulled |= d->look;
   }
   s->upto = i;
   hw_sprites_order(s, i - s->from, pulled);
}

/* Room for a quad.  Those of one sprite that nothing comes between are
 * one prim: they sort as one, and so they draw. */
static hw_vertex_t *hw_alloc_quad(hw_ctx_t *c, unsigned texref, int state, float order)
{
   hw_vertex_t *v;
   if (c->nprims && c->vcount + 4u <= c->vcap)
   {
      hw_prim_t *p = &c->prims[c->nprims - 1];
      if ((p->count & HW_QUADS) && p->texref == texref && p->state == state && p->view == c->view
            && p->order == order && p->first + (p->count & ~HW_QUADS) == c->vbase + c->vcount
            && p->count < 0xfff0u)
      {
         p->count = (unsigned short)(p->count + 4u);
         c->vcount += 4;
         return c->v + c->vcount - 4;
      }
   }
   if ((v = HW_Alloc(c, texref, state, c->view, 4, order)))
      c->prims[c->nprims - 1].count = (unsigned short)(4u | HW_QUADS);
   return v;
}

/* the frame's vertices for a set that is cut.  Main thread. */
static void hw_sprites_room(hw_ctx_t *c, hw_sprset_t *s)
{
   int i;
   s->v = c->v;
   for (i = s->from; i < s->upto; i++)
   {
      hw_drawn_t *d = &s->drawn[i];
      unsigned n = (unsigned)(d->nrows * d->ncols), tex = HW_TEXREF(HW_TK_HANDLE, d->tex);
      unsigned layers = 1u + (d->glow != 0) + (unsigned)d->hued;
      d->to = c->vcount;
      /* with no room for all of a crowd it is not the weapon and the 2D
       * layer that go */
      if (c->vcount + n * layers * 4u + HW_LAST_VERTS > c->vcap
            || c->nprims + n * layers + HW_LAST_VERTS / 3u > c->pcap)
      {
         c->spills++;
         d->nrows = 0;
         continue;
      }
      if (!hw_alloc_quad(c, tex, d->state, d->order))
      {
         d->nrows = 0;
         continue;
      }
      if (layers == 1u)
      {
         hw_prim_t *p = &c->prims[c->nprims - 1];
         if (p->count + n * 4u < 0xfff0u)
         {
            p->count   = (unsigned short)(p->count + (n - 1u) * 4u);
            c->vcount += (n - 1u) * 4u;
         }
         else
            while (--n)
               hw_alloc_quad(c, tex, d->state, d->order);
         continue;
      }
      for (;;)
      {
         if (d->glow)
            HW_Alloc(c, HW_TEXREF(HW_TK_HANDLE, d->glow), HW_ST_TRANS, c->view, 4, d->order);
         if (d->hued)
            HW_Alloc(c, tex, HW_ST_ADD, c->view, 4, d->order);
         if (!--n)
            break;
         hw_alloc_quad(c, tex, d->state, d->order);
      }
   }
}

#ifdef HW_SSE2
/* The same quad for each of the layers, a colour and light each: `e` its two
 * edges, `z` and `v` those of its top and foot, z from the view's. */
static INLINE hw_vertex_t *hw_sprite_quad(hw_vertex_t *to, const hw_spredge_t *e, __m128 eye,
      __m128 z, __m128 v, float pull, const hw_vertex_t *q, int layers)
{
   const __m128 p  = _mm_set1_ps(pull);
   const __m128 e0 = _mm_loadu_ps(&e[0].x), e1 = _mm_loadu_ps(&e[1].x);
   const __m128 xy0 = _mm_add_ps(_mm_mul_ps(e0, p), eye), xy1 = _mm_add_ps(_mm_mul_ps(e1, p), eye);
   const __m128 zs  = _mm_add_ps(_mm_mul_ps(z, p), _mm_shuffle_ps(eye, eye, _MM_SHUFFLE(2, 2, 2, 2)));
   /* top and foot with each edge's u behind */
   const __m128 zu0 = _mm_unpacklo_ps(zs, _mm_shuffle_ps(e0, e0, _MM_SHUFFLE(2, 2, 2, 2)));
   const __m128 zu1 = _mm_unpacklo_ps(zs, _mm_shuffle_ps(e1, e1, _MM_SHUFFLE(2, 2, 2, 2)));
   const __m128 at0 = _mm_movelh_ps(xy0, zu0);
   const __m128 at1 = _mm_shuffle_ps(xy0, zu0, _MM_SHUFFLE(3, 2, 1, 0));
   const __m128 at2 = _mm_shuffle_ps(xy1, zu1, _MM_SHUFFLE(3, 2, 1, 0));
   const __m128 at3 = _mm_movelh_ps(xy1, zu1);
   for (; layers; layers--, q++)
   {
      const __m128 look = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)(const void *)&q->r));
      const __m128 more = _mm_shuffle_ps(look, look, _MM_SHUFFLE(1, 1, 1, 1));
      const __m128 v0   = _mm_unpacklo_ps(v, look);      /* and the colour after v */
      const __m128 v1   = _mm_unpacklo_ps(_mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1)), look);
      _mm_storeu_ps(&to[0].x, at0); _mm_storel_pi((__m64 *)(void *)&to[0].v, v0); _mm_store_ss((float *)(void *)&to[0].light, more);
      _mm_storeu_ps(&to[1].x, at1); _mm_storel_pi((__m64 *)(void *)&to[1].v, v1); _mm_store_ss((float *)(void *)&to[1].light, more);
      _mm_storeu_ps(&to[2].x, at2); _mm_storel_pi((__m64 *)(void *)&to[2].v, v1); _mm_store_ss((float *)(void *)&to[2].light, more);
      _mm_storeu_ps(&to[3].x, at3); _mm_storel_pi((__m64 *)(void *)&to[3].v, v0); _mm_store_ss((float *)(void *)&to[3].light, more);
      to += 4;
   }
   return to;
}
#endif

/* Writes them, each once and in order: they may be the GPU's own memory.
 * Any thread. */
static void hw_sprites_write(const hw_sprset_t *s)
{
#ifdef HW_SSE2
   const __m128 eye = _mm_setr_ps(hw_view.x, hw_view.y, hw_view.z, 0.0f);
#endif
   int i;
   for (i = s->from; i < s->upto; i++)
   {
      const hw_drawn_t   *d = &s->drawn[i];
      const hw_sprow_t   *r = s->row + d->row;
      const hw_spredge_t *e;
      const float *dist = s->dist + d->quad;
      hw_vertex_t  q[3], *to = s->v + d->to;
      float was = d->dist, level = HW_VERT_LEVEL(d->looks.light);
      const float factor = d->shaded && d->front < d->dist ? hw_vert_factor(level, d->dist) : 1.0f;
      int   layers = 1, row, col;
      q[0] = d->looks;
      if (d->glow)
      {
         hw_vertex_t *b = q + layers++;
         b[0]        = d->looks;
         b[0].light  = 1;               /* it glows */
         b[0].bright = 255;
         b[0].r = hw_view.cm[0]; b[0].g = hw_view.cm[1]; b[0].b = hw_view.cm[2];
      }
      /* the hue, one flat colour added over the whole of the sprite */
      if (d->hued)
      {
         hw_vertex_t *b = q + layers++;
         b[0]        = d->looks;
         b[0].light  = b[0].bright = 255;
         b[0].mapped = HW_SHAPE;
         b[0].r = d->hue[0]; b[0].g = d->hue[1]; b[0].b = d->hue[2];
      }
      for (row = 0; row < d->nrows; row++, r++)
      {
#ifdef HW_SSE2
         const __m128 zv = _mm_unpacklo_ps(_mm_loadu_ps(&r[0].z), _mm_loadu_ps(&r[1].z));
         const __m128 z  = _mm_sub_ps(zv, _mm_set1_ps(hw_view.z)), v = _mm_movehl_ps(zv, zv);
#endif
         for (col = 0, e = s->edge + d->edge; col < d->ncols; col++, e++, dist++)
         {
            const float pull = *dist / d->dist;
            if (*dist != was && d->shaded)
            {
               was = *dist;
               if (was < d->dist)
                  /* lit as the rest of it, and not as what is nearer */
                  hw_vert_light(q, &d->looks, d->dist, factor, level, was);
               else
                  q[0] = d->looks;
            }
#ifdef HW_SSE2
            to = hw_sprite_quad(to, e, eye, z, v, pull, q, layers);
#else
            {
               const float x0 = hw_view.x + e[0].x * pull, y0 = hw_view.y + e[0].y * pull;
               const float x1 = hw_view.x + e[1].x * pull, y1 = hw_view.y + e[1].y * pull;
               const float z0 = hw_view.z + (r[0].z - hw_view.z) * pull;
               const float z1 = hw_view.z + (r[1].z - hw_view.z) * pull;
               int layer;
               for (layer = 0; layer < layers; layer++)
               {
                  hw_vertex_t v[4];
                  v[0] = v[1] = v[2] = v[3] = q[layer];
                  v[0].x = v[1].x = x0;     v[2].x = v[3].x = x1;
                  v[0].y = v[1].y = y0;     v[2].y = v[3].y = y1;
                  v[0].z = v[3].z = z0;     v[1].z = v[2].z = z1;
                  v[0].u = v[1].u = e[0].u; v[2].u = v[3].u = e[1].u;
                  v[0].v = v[3].v = r[0].v; v[1].v = v[2].v = r[1].v;
                  memcpy(to, v, sizeof(v));
                  to += 4;
               }
            }
#endif
         }
      }
   }
}

/* as many things as a frame of the level should have room for */
unsigned HW_LevelThings(void)
{
   return vis_things_cap > 4096 ? (unsigned)(vis_things_cap - 4096) / 2u + 512u : 512u;
}

/* What a thing is drawn as, but for where it is cut.  0: as nothing, or not
 * as a sprite.  The main thread gives a context; any other none, and is told
 * THING_LATER where something would have to be made, and nothing then is. */
#define THING_LATER 2
static int hw_thing_look(hw_ctx_t *c, const mobj_t *thing, fixed_t frac, float reach, hw_drawn_t *d)
{
   const spritedef_t *sprdef;
   const spriteframe_t *sprframe;
   const hw_texinfo_t *ti;
   fixed_t fx, fy, fz;
   float x, y, z, dist, scale = 1.0f, left, u0 = 0.0f, u1 = 1.0f;
   float x0, y0, x1, y1, zt, zb, hue[3];
   int lump, flip, frame, light, bright, state = HW_ST_MASKED, alpha = 255;
   unsigned char shade = 255;

   if (raven && (thing->flags2 & MF2_DONTDRAW))
      return 0;
   if (thing->sprite == SPR_TNT1 || (unsigned)thing->sprite >= (unsigned)numsprites)
      return 0;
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
      return 0;
   /* nor does software draw what is this far off to the side */
   if (fabs((x - hw_view.x) * hw_view.rx + (y - hw_view.y) * hw_view.ry) > dist * 4.0f)
      return 0;
   sprdef = &sprites[thing->sprite];
   frame  = thing->frame & FF_FRAMEMASK;
   if (!sprdef->spriteframes || frame >= sprdef->numframes)
      return 0;
   /* a sprite bound to a voxel model is drawn as the model */
   {
      const voxel_model_t *vox = U_VoxelForSprite(thing->sprite);
      if (vox)
      {
         if (!c)
            return THING_LATER;
         light = thing->subsector->sector->lightlevel + (hw_view.extralight << 4);
         if (R_DynLightsActive())
            light += R_DynLightBoost(fx >> FRACBITS, fy >> FRACBITS,
                  (fz + (thing->height >> 1)) >> FRACBITS);
         hw_voxel(c, vox, x, y, z, thing->angle, light,
               (thing->frame & FF_FULLBRIGHT) ? HW_GLOWS : 0, dist);
         return 0;
      }
   }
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
      return 0;
   ti = (c ? HW_TexLumpXlat : HW_TexLumpMade)(lump + firstspritelump, HW_ThingXlat(thing));
   if (!ti)
      return c ? 0 : THING_LATER;
   if (thing->info && thing->info->spritescale > 0 && thing->info->spritescale != FRACUNIT)
      scale = HW_F(thing->info->spritescale);

   left = flip ? -(float)(ti->w - ti->left) : -(float)ti->left;
   if (flip) { u0 = 1.0f; u1 = 0.0f; }
   x0 = x + hw_view.rx * left * scale;
   y0 = y + hw_view.ry * left * scale;
   x1 = x + hw_view.rx * (left + ti->w) * scale;
   y1 = y + hw_view.ry * (left + ti->w) * scale;
   if (((x1 - hw_view.x) * hw_view.rx + (y1 - hw_view.y) * hw_view.ry) < -reach * dist
         || ((x0 - hw_view.x) * hw_view.rx + (y0 - hw_view.y) * hw_view.ry) > reach * dist)
      return 0;
   zt = z + ti->top * scale;
   zb = zt - ti->h * scale;

   light  = thing->subsector->sector->lightlevel + (hw_view.extralight << 4);
   /* a dynamic light reaching the thing raises the whole sprite */
   hue[0] = hue[1] = hue[2] = 0.0f;
   if (R_DynLightsActive())
   {
      light += R_DynLightBoost(fx >> FRACBITS, fy >> FRACBITS,
            (fz + (thing->height >> 1)) >> FRACBITS);
      /* and what the software renderer adds of the lights' hue */
      hue[0] = (float)(dl_tint_r >> DL_TINT_SHIFT) / (float)VID_CMAX_R;
      hue[1] = (float)(dl_tint_g >> DL_TINT_SHIFT) / (float)VID_CMAX_G;
      hue[2] = (float)(dl_tint_b >> DL_TINT_SHIFT) / (float)VID_CMAX_B;
   }
   bright = (thing->frame & FF_FULLBRIGHT) ? HW_GLOWS : 0;
   if (raven && (thing->flags & (MF_SHADOW | MF_ALTSHADOW)))
   {
      /* Heretic's ghosts and Hexen's smoke: see-through, not fuzzed */
      state = HW_ST_TRANS; alpha = (thing->flags & MF_ALTSHADOW) ? 96 : 144;
   }
   else if (!raven && (thing->flags & MF_SHADOW))
   {
      state = HW_ST_TRANS; alpha = HW_FUZZ; shade = 0; bright = 255;
   }
   else if (thing->info && thing->info->render_style)
   {
      /* DECORATE RenderStyle: 1 translucent, 2 additive, weight 0..32 */
      state = thing->info->render_style == 2 ? HW_ST_ADD : HW_ST_TRANS;
      alpha = thing->info->render_alpha * 255 / 32;
      if (alpha > 255) alpha = 255;
      if (alpha < 0)   alpha = 0;
   }

   /* seen through something it is a highlight no more, as in software */
   if (bright && state != HW_ST_MASKED)
      bright = 255;

   {
      const sector_t *sec = thing->subsector->sector;
      float lo = HW_F(P_FloorZAtPoint(sec, fx, fy)), hi = HW_F(P_CeilingZAtPoint(sec, fx, fy));
      /* sky hides nothing, and deep water is seen into */
      int beyond = sec->heightsec != -1 ? 0
         : 1 | ((sec->ceilingpic == skyflatnum || (sec->ceilingpic & PL_SKYFLAT)) ? 0 : 2);
      /* the highest floor it is on, though its middle be past the edge */
      if (lo < HW_F(thing->floorz) && z >= HW_F(thing->floorz))
         lo = HW_F(thing->floorz);
      d->beyond = (unsigned char)beyond;
      d->lo = lo;
      d->hi = hi;
   }
   d->x = x; d->y = y;
   d->x0 = x0; d->y0 = y0; d->x1 = x1; d->y1 = y1;
   d->zt = zt; d->zb = zb;
   d->u0 = u0; d->u1 = u1;
   d->h     = ti->h;
   d->dist  = dist;
   d->l     = ((x0 - hw_view.x) * hw_view.rx + (y0 - hw_view.y) * hw_view.ry) / dist;
   d->r     = ((x1 - hw_view.x) * hw_view.rx + (y1 - hw_view.y) * hw_view.ry) / dist;
   d->tex   = ti->handle;
   d->state = (unsigned char)state;
   d->glow  = 0;
   d->hued  = 0;
   hw_put(&d->looks, x, y, 0.0f, 0.0f, 0.0f, light, bright, alpha);
   if (!shade)
      d->looks.r = d->looks.g = d->looks.b = 0;
   d->shaded = !bright && !hw_view.fullbright && !hw_view.bake;
   if (state == HW_ST_MASKED && !bright && U_BrightmaskForSprite(lump))
   {
      const hw_texinfo_t *bi;
      if (!c)
         return THING_LATER;
      bi = HW_TexLumpBright(lump + firstspritelump);
      if (bi)
         d->glow = bi->handle;
   }
   if (shade && !bright && state != HW_ST_ADD && !hw_view.fullbright
         && hue[0] + hue[1] + hue[2] > 0.01f)
   {
      int i;
      d->hued = 1;
      for (i = 0; i < 3; i++)
         d->hue[i] = (unsigned char)((hue[i] > 1.0f ? 1.0f : hue[i]) * (float)hw_view.cm[i] + 0.5f);
   }
   return 1;
}

/* The sets there are, shared out over the threads: each takes the next that
 * no other has. */
static retro_atomic_int_t spr_next;
typedef struct { int num, write; } hw_sprjob_t;
static void hw_sprites_job(void *arg)
{
   const hw_sprjob_t *job = (const hw_sprjob_t *)arg;
   int i;
   while ((i = retro_atomic_fetch_add_int(&spr_next, 1)) < job->num)
      if (job->write)
         hw_sprites_write(&spr_set[i]);
      else
         hw_sprites_cut(&spr_set[i]);
}

static void hw_sprites_run(int num, int threads, int write)
{
   hw_sprjob_t job;
   int n = threads < num ? threads : num;
   job.num   = num;
   job.write = write;
   retro_atomic_store_release_int(&spr_next, 0);
   if (n > 1)
      R_RenderMTRun(hw_sprites_job, &job, 0, n - 1);
   hw_sprites_job(&job);
   if (n > 1)
      R_RenderMTWait();
}

/* Things from `first` on, a block to each thread that asks for one. */
typedef struct { int first, num; fixed_t frac; float reach; } hw_lookjob_t;
static void hw_things_job(void *arg)
{
   const hw_lookjob_t *job = (const hw_lookjob_t *)arg;
   int b;
   while ((b = retro_atomic_fetch_add_int(&spr_next, 1)) * THINGS_BLOCK < job->num)
   {
      const int from = b * THINGS_BLOCK;
      const int to = job->num - from < THINGS_BLOCK ? job->num : from + THINGS_BLOCK;
      hw_drawn_t *d = spr_look + from;
      int i;
      for (i = from; i < to; i++)
      {
         const char *next = (const char *)hw_vis_things[job->first + i + THINGS_AHEAD];
         int is;
         PREFETCH(next + offsetof(mobj_t, x));
         PREFETCH(next + offsetof(mobj_t, info));
         PREFETCH(next + offsetof(mobj_t, PrevX));
         is = hw_thing_look(NULL, hw_vis_things[job->first + i], job->frac, job->reach, d);
         d->later = (unsigned char)(is == THING_LATER);
         if (is == THING_LATER)
            d->row = (unsigned)(job->first + i);
         d += is != 0;
      }
      spr_looks[b] = (short)(d - (spr_look + from));
   }
}

/* The things in view, SPR_THINGS of them to a set whoever does the work, so
 * that a frame is the same on any number of threads.  With more than one
 * the pool is there, though it may be at the walls still. */
void HW_SceneThings(hw_ctx_t *c, int threads)
{
   int k = 0, i, block = 0, blocks = 0, at = 0;
   float reach = 1000.0f;
   hw_lookjob_t job;
   fixed_t frac = (paused || (menuactive && !demoplayback)) ? FRACUNIT : tic_vars.frac;

   if (!spr_sets)
      return;
   /* How far to a side the view reaches, for each unit ahead on the
    * level, and a little for the upscaler's jitter.  Looking straight up
    * or down it has no end. */
   {
      double p = fabs(hw_view.pitch);
      double den = cos(p) - hw_view.tan_v * sin(p);
      if (den > 0.05 && hw_view.tan_h / den < 1000.0)
         reach = (float)(hw_view.tan_h / den) * 1.02f;
   }
   /* a light's reach is asked of by this thread alone */
   job.num = threads > 1 && spr_look && hw_num_vis_things > SPR_THINGS && !R_DynLightsActive();
   if (job.num)
      R_RenderMTWait();
   while (k < hw_num_vis_things || block < blocks)
   {
      int num = 0, most = threads > 1 ? spr_sets : 1;
      for (; num < most && (k < hw_num_vis_things || block < blocks); num++)
      {
         hw_sprset_t *s = &spr_set[num];
         s->from   = s->things = 0;
         s->reach  = reach < 4.0f ? reach : 4.0f;
         s->strips = (float)SPR_STRIPS / (s->reach * 2.0f);
         while (job.num && s->things < SPR_THINGS)
         {
            hw_drawn_t *d;
            if (block == blocks)
            {
               /* as many more as there is room for */
               if (k >= hw_num_vis_things)
                  break;
               job.first = k;
               job.num   = hw_num_vis_things - k < spr_sets * SPR_THINGS
                         ? hw_num_vis_things - k : spr_sets * SPR_THINGS;
               job.frac  = frac;
               job.reach = reach;
               retro_atomic_store_release_int(&spr_next, 0);
               R_RenderMTRun(hw_things_job, &job, 0, threads - 1);
               hw_things_job(&job);
               R_RenderMTWait();
               k     += job.num;
               blocks = (job.num + THINGS_BLOCK - 1) / THINGS_BLOCK;
               block  = at = 0;
            }
            d = &spr_look[block * THINGS_BLOCK];
            for (; at < spr_looks[block] && s->things < SPR_THINGS; at++)
               if (d[at].later)
                  s->things += hw_thing_look(c, hw_vis_things[d[at].row], frac, reach, &s->drawn[s->things]);
               else
                  s->drawn[s->things++] = d[at];
            if (at == spr_looks[block])
            {
               block++;
               at = 0;
            }
         }
         for (; !job.num && k < hw_num_vis_things && s->things < SPR_THINGS; k++)
         {
            const char *next = (const char *)hw_vis_things[k + THINGS_AHEAD];
            PREFETCH(next + offsetof(mobj_t, x));
            PREFETCH(next + offsetof(mobj_t, info));
            PREFETCH(next + offsetof(mobj_t, PrevX));
            s->things += hw_thing_look(c, hw_vis_things[k], frac, reach, &s->drawn[s->things]);
         }
      }
      if (num > 1)
         R_RenderMTWait();
      if ((unsigned)num > hw_sprite_sets)
         hw_sprite_sets = (unsigned)num;
      hw_lip_sure(spr_set, num);
      hw_sprites_run(num, threads, 0);
      for (i = 0; i < num; i++)
      {
         hw_sprset_t *s = &spr_set[i];
         hw_sprites_room(c, s);
         if (s->upto < s->things)
         {
            /* cut into more than a set has room for: the rest after it */
            hw_sprset_t *rest = &spr_set[spr_sets];
            hw_sprite_full++;
            rest->drawn  = s->drawn;
            rest->things = s->things;
            rest->reach  = s->reach;
            rest->strips = s->strips;
            for (rest->from = s->upto; rest->from < rest->things; rest->from = rest->upto)
            {
               hw_sprites_cut(rest);
               hw_sprites_room(c, rest);
               hw_sprites_write(rest);
            }
         }
      }
      hw_sprites_run(num, threads, 1);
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
#define SKY_POLY 12          /* corners a line's four can be cut to */

/* one of the skies, over a view as it stands */
typedef struct
{
   unsigned ref;
   float tw, aoff, dir;
   float v_top, v_bot;       /* of the picture, at the top and the bottom of the view */
   float over;               /* so much of the top has its first row, held */
   float cp, sp;             /* of the pitch */
} hw_sky_t;

/* the angle of each column's edge off the view's middle: the same every
 * frame until the field of view changes */
static float sky_col[SKY_COLS + 1], sky_tan_h;

static int hw_sky_look(hw_sky_t *k, int transfer, float vh)
{
   /* as the software sky: through the animation table only when ZDoom
    * ANIMDEFS is what animates it */
   int tex = U_ZAnimPresent ? texturetranslation[skytexture] : skytexture;
   float th, mid, half, shift, scale;
   const rpatch_t *whole;
   int i;

   k->aoff = k->over = 0.0f;
   k->dir  = 1.0f;
   k->cp   = (float)cos(hw_view.pitch);
   k->sp   = (float)sin(hw_view.pitch);
   mid = HW_F(skytexturemid);
   if (transfer & PL_SKYFLAT)
   {
      /* a transferred sky: the line's upper texture, turned by its
       * offsets, mirrored unless the line is a 272 */
      int linenum = (int)(transfer & ~PL_SKYFLAT);
      if (linenum >= 0 && linenum < numlines && lines[linenum].sidenum[0] >= 0)
      {
         const line_t *l = &lines[linenum];
         const side_t *s = &sides[l->sidenum[0]];
         tex  = texturetranslation[s->toptexture];
         mid  = HW_F(s->rowoffset) - 28.0f;
         if (skystretch)
            mid = mid * HW_F(textureheight[tex]) / (float)SKYSTRETCH_HEIGHT;
         k->aoff = (float)((double)(unsigned)s->textureoffset * (2.0 * M_PI / 4294967296.0));
         if (l->special != 272)
            k->dir = -1.0f;
      }
   }
   else if (hexen)
      k->aoff = (float)((double)(unsigned)Sky1ColumnOffset * (2.0 * M_PI / 4294967296.0));
   if (tex <= 0 || tex >= numtextures)
      return 0;
   k->ref = HW_TEXREF(HW_TK_WALL, tex);
   scale  = HW_F(skyiscale);
   if ((whole = R_HackedSkyPatch(tex)))
   {
      /* Heretic's: the picture is taller than its texture says, and ends
       * at the horizon with the screen's height of it above */
      k->ref = HW_TEXREF(HW_TK_SKY, tex);
      mid    = 200.0f;
      scale  = 200.0f / (float)SCREENHEIGHT;
      R_UnlockPatchNum(textures[tex]->patches[0].patch);
   }
   HW_TexSize(k->ref, &k->tw, &th);
   /* The software sky is a wall at a fixed scale, so many rows of it to
    * a line of the screen and not of the view, that the look shifts. */
   half     = (float)viewheight * 0.5f * scale;
   shift    = (float)tan(hw_view.pitch) * half / hw_view.tan_v;
   k->v_top = (mid - half - shift) / th;
   k->v_bot = (mid + half - shift) / th;
   /* over the top of it there is its first row, and not its last */
   if (whole && k->v_top < 0.5f / th)
   {
      k->over  = vh * (0.5f / th - k->v_top) / (k->v_bot - k->v_top);
      if (k->over > vh)
         k->over = vh;
      k->v_top = 0.5f / th;
      if (k->v_bot < k->v_top)
         k->v_bot = k->v_top;
   }
   if (sky_tan_h != hw_view.tan_h)
   {
      sky_tan_h = hw_view.tan_h;
      for (i = 0; i <= SKY_COLS; i++)
         sky_col[i] = (float)atan((1.0f - 2.0f * ((float)i / SKY_COLS)) * hw_view.tan_h);
   }
   return 1;
}

/* the part of a polygon on one side of a line, in the view's pixels:
 * where its x, or its y, is at least `at`, or at most */
static int sky_clip(const float *in, int n, int axis, float at, int least, float *out)
{
   int i, m = 0;
   for (i = 0; i < n; i++)
   {
      const float *a = in + i * 2, *b = in + ((i + 1) % n) * 2;
      float da = least ? a[axis] - at : at - a[axis];
      float db = least ? b[axis] - at : at - b[axis];
      if (da >= 0.0f && m < SKY_POLY)
      {
         out[m * 2]     = a[0];
         out[m * 2 + 1] = a[1];
         m++;
      }
      if (((da > 0.0f && db < 0.0f) || (da < 0.0f && db > 0.0f)) && m < SKY_POLY)
      {
         float t = da / (da - db);
         out[m * 2]     = a[0] + (b[0] - a[0]) * t;
         out[m * 2 + 1] = a[1] + (b[1] - a[1]) * t;
         m++;
      }
   }
   return m;
}

/* what a sky is drawn as */
typedef struct
{
   int   state, view;
   float z, order;
} hw_skyto_t;

/* A polygon of the level, as a window onto a sky: its part in view, cut
 * where the sky's own columns are.  0: there is no more room. */
static int hw_sky_window(hw_ctx_t *c, const hw_sky_t *k, const hw_skyto_t *to, const float *xyz, int n,
      float vw, float vh)
{
   float cp = k->cp, sp = k->sp;
   float near_p[SKY_POLY * 2], a[SKY_POLY * 2], b[SKY_POLY * 2];
   float x0 = 1e30f, x1 = -1e30f;
   int i, m = 0, first, last;
   for (i = 0; i < n; i++)
   {
      float p[2][3], x, y;
      int j;
      for (j = 0; j < 2; j++)
      {
         const float *q = xyz + ((i + j) % n) * 3;
         float dx = q[0] - hw_view.x, dy = q[1] - hw_view.y, dz = q[2] - hw_view.z;
         float ahead = dx * hw_view.fx + dy * hw_view.fy;
         p[j][0] = dx * hw_view.rx + dy * hw_view.ry;
         p[j][1] = dz * cp - ahead * sp;
         p[j][2] = ahead * cp + dz * sp;
      }
      for (j = 0; j < 2; j++)
      {
         float d = p[0][2];
         if (m == SKY_POLY)
            break;
         if (!j)
         {
            if (d < 1.0f)
               continue;
            x = p[0][0]; y = p[0][1];
         }
         else
         {
            /* where the edge comes near the view */
            float t;
            if ((p[0][2] < 1.0f) == (p[1][2] < 1.0f))
               continue;
            t = (1.0f - p[0][2]) / (p[1][2] - p[0][2]);
            x = p[0][0] + (p[1][0] - p[0][0]) * t;
            y = p[0][1] + (p[1][1] - p[0][1]) * t;
            d = 1.0f;
         }
         near_p[m * 2]     = vw * (0.5f + 0.5f * x / (d * hw_view.tan_h));
         near_p[m * 2 + 1] = vh * (0.5f - 0.5f * y / (d * hw_view.tan_v));
         m++;
      }
   }
   if (m < 3 || (m = sky_clip(near_p, m, 1, 0.0f, 1, a)) < 3 || (m = sky_clip(a, m, 1, vh, 0, near_p)) < 3)
      return 1;
   for (i = 0; i < m; i++)
   {
      if (near_p[i * 2] < x0) x0 = near_p[i * 2];
      if (near_p[i * 2] > x1) x1 = near_p[i * 2];
   }
   if (x1 <= 0.0f || x0 >= vw)
      return 1;
   first = x0 <= 0.0f ? 0 : (int)(x0 / vw * SKY_COLS);
   last  = x1 >= vw ? SKY_COLS - 1 : (int)(x1 / vw * SKY_COLS);
   for (i = first; i <= last && i < SKY_COLS; i++)
   {
      float c0 = vw * (float)i / SKY_COLS, c1 = vw * (float)(i + 1) / SKY_COLS;
      float um = k->dir * (float)(1024.0 / (2.0 * M_PI)) / k->tw;
      float u0 = um * (hw_view.yaw + k->aoff + sky_col[i]);
      float u1 = um * (hw_view.yaw + k->aoff + sky_col[i + 1]);
      int cm = sky_clip(near_p, m, 0, c0, 1, a), above;
      if (cm < 3 || (cm = sky_clip(a, cm, 0, c1, 0, b)) < 3)
         continue;
      /* above where the picture ends, and below */
      for (above = k->over > 0.0f; above >= 0; above--)
      {
         const float *q = b;
         hw_vertex_t *v;
         int j, qn = cm;
         if (k->over > 0.0f)
         {
            if ((qn = sky_clip(b, cm, 1, k->over, !above, a)) < 3)
               continue;
            q = a;
         }
         if (c->vcount + (unsigned)qn + HW_LAST_VERTS > c->vcap || c->nprims + HW_LAST_VERTS / 3u >= c->pcap)
            return 0;
         if (!(v = HW_Alloc(c, k->ref, to->state, to->view, (unsigned)qn, to->order + c->seq)))
            return 0;
         c->seq += 1.0f;
         for (j = 0; j < qn; j++)
         {
            float x = q[j * 2], y = q[j * 2 + 1];
            hw_put(v + j, x, y, to->z, u0 + (u1 - u0) * (x - c0) / (c1 - c0),
                  above ? k->v_top : k->v_top + (k->v_bot - k->v_top) * (y - k->over) / (vh - k->over),
                  255, 255, 255);
         }
      }
   }
   return 1;
}

/* whether software ends the plane of the sector in front at a line
 * (markceiling and markfloor in R_StoreWallRange) or lets the one behind
 * have the rest of the column */
static int hw_marks(const seg_t *seg, const sector_t *f, const sector_t *b, int floor)
{
   if (!b || b->lightlevel != f->lightlevel || b->ceilingheight <= f->floorheight
         || b->floorheight >= f->ceilingheight)
      return 1;
   /* a sky with another skybox is another sky, one that a line gives is not */
   if ((floor ? f->floorpic : f->ceilingpic) == skyflatnum
         && (b->skybox != f->skybox || (floor && hw_sky_step(seg, f, b))))
      return 1;
   if (sector_portals_active && seg->frontsector != seg->backsector)
   {
      const secportal_t *sp = floor ? floorportals : ceilingportals;
      if (sp && (sp[seg->frontsector - sectors].active || sp[seg->backsector - sectors].active))
         return 1;
   }
   if (floor)
      return hw_closed(seg) || b->floorheight != f->floorheight || f->floor_slope || b->floor_slope
         || b->floorpic != f->floorpic || b->floor_xoffs != f->floor_xoffs
         || b->floor_yoffs != f->floor_yoffs || f->heightsec != -1
         || b->floorlightsec != f->floorlightsec;
   /* two skies are as one here, whatever their heights */
   return b->ceilingpic != f->ceilingpic || f->ceiling_slope || b->ceiling_slope
      || (b->ceilingheight <= b->floorheight && hw_closed(seg))
      || (line_portals_active && hw_closed(seg))
      || b->ceiling_xoffs != f->ceiling_xoffs || b->ceiling_yoffs != f->ceiling_yoffs
      || b->ceilinglightsec != f->ceilinglightsec;
}

static int hw_window_seg(const seg_t *seg)
{
   return !seg->miniseg && seg->linedef && seg->sidedef;
}

/* Which segs of a subsector in view a sky may be over or under, wherever the
 * view is: a bit for each, the last for all from there.  Worked out again as
 * its sectors or walls change, or each time where more has a say in it. */
static unsigned hw_sky_segs(int num)
{
   const subsector_t *sub = &subsectors[num];
   const sector_t *front = sub->sector;
   keep_sub_t *ks = keep_on ? &keep_sub[num] : NULL;
   const unsigned key = ks ? ks->looks + ks->walls + 1u : 0u;
   unsigned some = 0;
   int j;
   if (!ks || !key || ks->moves || sector_portals_active || line_portals_active)
      return ~0u;
   if (ks->opens == key)
      return ks->windows;
   for (j = 0; j < sub->numlines; j++)
   {
      const seg_t *seg = &segs[sub->firstline + j];
      const sector_t *back = seg->backsector;
      if (hw_window_seg(seg) && (front->heightsec != -1 || (back && back->heightsec != -1)
               || (front->ceilingpic == skyflatnum && hw_marks(seg, front, back, 0))
               || (front->floorpic == skyflatnum && hw_marks(seg, front, back, 1))))
         some |= 1u << (j < 31 ? j : 31);
   }
   ks->windows = some;
   ks->opens   = key;
   return some;
}

/* Sectors in view with skies of their own.  As in software, a line that
 * ends a sector's sky has that sky over it up to the top of the view, or
 * down to the bottom for a floor, and the nearer lines go over the
 * farther.  The view's own sky is there already, and goes over again only
 * where another has gone before it. */
static void hw_sky_windows(hw_ctx_t *c, const hw_sky_t *first, const hw_skyto_t *to, float vw, float vh)
{
   hw_sky_t other;
   int made = sky_transfer, i;
   /* the angles the other skies are at, from the view's: none yet */
   int lo = INT_MAX, hi = INT_MIN;
   for (i = hw_num_vis_subs - 1; i >= 0; i--)
   {
      const subsector_t *sub = &subsectors[hw_vis_subs[i]];
      sector_t tempsec, backsec;
      const sector_t *front;
      const hw_sky_t *k = first;
      int j, floor, n, id;
      unsigned some;
      if (sub->sector->ceilingpic != skyflatnum && sub->sector->floorpic != skyflatnum)
         continue;
      id = (sub->sector->sky & PL_SKYFLAT) ? sub->sector->sky : 0;
      if (id == sky_transfer && lo > hi)
         continue;
      if (!(some = hw_sky_segs(hw_vis_subs[i])))
         continue;
      if (id != sky_transfer)
      {
         if (made != id && !hw_sky_look(&other, id, vh))
         {
            made = sky_transfer;
            continue;
         }
         made = id;
         k    = &other;
      }
      front = sub->sector;
      if (front->heightsec != -1)
         front = R_FakeFlat(sub->sector, &tempsec, NULL, NULL, FALSE);
      for (j = 0; j < sub->numlines; j++)
      {
         const seg_t *seg = &segs[sub->firstline + j];
         const sector_t *back = seg->backsector;
         float x1, y1, x2, y2;
         int a1, a2;
         if (!(some & (1u << (j < 31 ? j : 31))) || !hw_window_seg(seg))
            continue;
         a1 = (int)(hw_vert_angle(seg->v1) - (unsigned)viewangle);
         a2 = (int)(hw_vert_angle(seg->v2) - (unsigned)viewangle);
         if ((unsigned)a1 - (unsigned)a2 >= 0x80000000u)
            continue;               /* its back */
         /* across from behind the view, it may be on either side */
         if (a2 > a1)
         {
            a1 = INT_MAX;
            a2 = INT_MIN;
         }
         if (id == sky_transfer && (a1 < lo || a2 > hi))
            continue;
         if (back && back->heightsec != -1)
            back = R_FakeFlat(seg->backsector, &backsec, NULL, NULL, TRUE);
         x1 = HW_F(seg->v1->x); y1 = HW_F(seg->v1->y);
         x2 = HW_F(seg->v2->x); y2 = HW_F(seg->v2->y);
         for (floor = 0; floor < 2; floor++)
         {
            float xyz[12], z;
            if ((floor ? front->floorpic : front->ceilingpic) != skyflatnum
                  || !hw_marks(seg, front, back, floor))
               continue;
            if (floor)
            {
               if ((z = HW_F(front->floorheight)) >= hw_view.z)
                  continue;
               if (back && hw_sky_step(seg, front, back))
                  z = HW_F(back->floorheight);
            }
            else
               z = HW_F(back && back->ceilingpic == skyflatnum ? back->ceilingheight : front->ceilingheight);
            for (n = 0; n < 4; n++)
            {
               xyz[n * 3]     = n < 2 ? x1 : x2;
               xyz[n * 3 + 1] = n < 2 ? y1 : y2;
               xyz[n * 3 + 2] = n == 1 || n == 2 ? z : floor ? z - 32768.0f : z + 32768.0f;
            }
            if (!hw_sky_window(c, k, to, xyz, 4, vw, vh))
               return;
            if (id != sky_transfer)
            {
               if (a2 < lo) lo = a2;
               if (a1 > hi) hi = a1;
            }
         }
      }
   }
}

/* The sky across the view, a prim a column, as many as it needs. */
static int hw_sky_put(hw_ctx_t *c, const hw_sky_t *k, const hw_skyto_t *to, float vx, float vy,
      float vw, float vh)
{
   int i;
   for (i = 0; i < SKY_COLS; i++)
   {
      float s0 = (float)i / SKY_COLS, s1 = (float)(i + 1) / SKY_COLS;
      float a0 = hw_view.yaw + k->aoff + sky_col[i];
      float a1 = hw_view.yaw + k->aoff + sky_col[i + 1];
      float u0 = k->dir * a0 * (float)(1024.0 / (2.0 * M_PI)) / k->tw;
      float u1 = k->dir * a1 * (float)(1024.0 / (2.0 * M_PI)) / k->tw;
      hw_vertex_t *v = HW_Alloc(c, k->ref, to->state, to->view, 4, to->order + c->seq);
      if (!v)
         return 0;
      c->seq += 1.0f;
      hw_put(v + 0, vx + vw * s0, vy + k->over, to->z, u0, k->v_top, 255, 255, 255);
      hw_put(v + 1, vx + vw * s0, vy + vh,      to->z, u0, k->v_bot, 255, 255, 255);
      hw_put(v + 2, vx + vw * s1, vy + vh,      to->z, u1, k->v_bot, 255, 255, 255);
      hw_put(v + 3, vx + vw * s1, vy + k->over, to->z, u1, k->v_top, 255, 255, 255);
      if (k->over > 0.0f)
      {
         if (!(v = HW_Alloc(c, k->ref, to->state, to->view, 4, to->order + c->seq)))
            return 0;
         c->seq += 1.0f;
         hw_put(v + 0, vx + vw * s0, vy,           to->z, u0, k->v_top, 255, 255, 255);
         hw_put(v + 1, vx + vw * s0, vy + k->over, to->z, u0, k->v_top, 255, 255, 255);
         hw_put(v + 2, vx + vw * s1, vy + k->over, to->z, u1, k->v_top, 255, 255, 255);
         hw_put(v + 3, vx + vw * s1, vy,           to->z, u1, k->v_top, 255, 255, 255);
      }
   }
   return 1;
}

/* Behind a portal's scene, from its camera: the plain sky, as nothing in
 * one shows a skybox, over what the scenes before left outside their
 * windows (`over`).  The first has only the view's own sky there, and needs
 * another where its scene has another, or sees it otherwise (`other`).
 * With HW_PORTAL_VIEWS for a portal it is the sky of the view itself, over
 * the skyboxes only some sectors have. */
void HW_SceneSkyBehind(hw_ctx_t *c, int portal, int over, int other, float depth,
      float vw, float vh)
{
   hw_sky_t k;
   hw_skyto_t to;
   float seq = c->seq;
   if (!over && (!sky_found || (!other && sky_transfer == view_sky && !sky_many)))
      return;
   if (!hw_sky_look(&k, sky_transfer, vh))
      return;
   to.state = HW_ST_OPAQUE;
   to.view  = HW_VIEW_BEHIND;
   to.z     = depth;
   to.order = (float)(portal * HW_SKY_BEHIND);
   c->seq = 0.0f;
   if (hw_sky_put(c, &k, &to, 0.0f, 0.0f, vw, vh) && sky_many)
      hw_sky_windows(c, &k, &to, vw, vh);
   c->seq = seq;
}

/* The sky behind the view, or behind the skybox scene in it, from that
 * one's camera. */
void HW_SceneSky(hw_ctx_t *c, float vx, float vy, float vw, float vh)
{
   static const hw_skyto_t to = { HW_ST_SKYBG, HW_VIEW_2D, 0.0f, 0.0f };
   hw_sky_t k;
   if (hw_sky_look(&k, sky_transfer, vh) && hw_sky_put(c, &k, &to, vx, vy, vw, vh) && sky_many)
      hw_sky_windows(c, &k, &to, vw, vh);
}

/* --- the weapon -------------------------------------------------------- */

void HW_ScenePSprites(hw_ctx_t *c, float vx, float vy, float vw, float vh)
{
   const player_t *pl = viewplayer;
   int i, light;
   float k, sxs, sys;

   if (!pl || !pl->mo)
      return;
   light = pl->mo->subsector->sector->lightlevel + (hw_view.extralight << 4) + hw_view.flash;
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
            psx = old->sx + FixedMul(R_PictureFrac(), psp->sx - old->sx);
            psy = old->sy + FixedMul(R_PictureFrac(), psp->sy - old->sy);
         }
      }
      x0 = vx + vw * 0.5f + (HW_F(psx) - 160.0f - (float)ti->left) * sxs;
      y0 = vy + vh * 0.5f + (HW_F(psy) - 100.0f - (float)ti->top) * sys;
      x1 = x0 + ti->w * sxs;
      y1 = y0 + ti->h * sys;
      if (flip) { u0 = 1.0f; u1 = 0.0f; }
      bright = (psp->state->frame & FF_FULLBRIGHT) ? HW_GLOWS : 0;
      shade  = 255;
      if (pl->powers[pw_invisibility] > 4 * 32 || (pl->powers[pw_invisibility] & 8))
      {
         alpha = HW_FUZZ; shade = 0; bright = 255;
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
            /* the weapon's own place in the colormaps: R_ColourMap's for
             * the scale software gives it, 21 brighter than far off */
            int band = (256 - light) / 4 - 25;
            unsigned char l;
            if (band < 0)  band = 0;
            if (band > 31) band = 31;
            l = (unsigned char)(255 - band * 255 / 32);
            if (!hw_view.bake)
            {
               /* what HW_PSP_AHEAD makes that band */
               v[j].light = (unsigned char)(240 - band * 4);
               continue;
            }
            v[j].r = v[j].g = v[j].b = l;
            v[j].bright = 255;
         }
      }
   }
}
