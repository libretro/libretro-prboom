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
#include "../u_zanimdefs.h"

extern fixed_t focallength;

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* --- subsector polygons ------------------------------------------------ */

#define POLY_MAX 96

static float *sub_xy;
static int   *sub_first, *sub_count;
static int    sub_xy_n, sub_xy_cap;
static unsigned *sec_stamp;
static unsigned  stamp;

int *hw_vis_subs;
int  hw_num_vis_subs;
struct mobj_s **hw_vis_things;
int  hw_num_vis_things;
static int vis_things_cap;
/* the sky the view shows: 0 for the level's, or the PL_SKYFLAT transfer of
 * the nearest sky sector in view (a sky set by a 271/272 line) */
static int sky_transfer, sky_found;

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

static void sub_store(int num, const double *poly, int n)
{
   int i;
   if (sub_xy_n + n * 2 > sub_xy_cap)
   {
      sub_xy_cap = (sub_xy_n + n * 2) * 2 + 4096;
      sub_xy = (float *)realloc(sub_xy, sizeof(float) * (size_t)sub_xy_cap);
   }
   sub_first[num] = sub_xy_n / 2;
   sub_count[num] = n;
   for (i = 0; i < n * 2; i++)
      sub_xy[sub_xy_n++] = (float)poly[i];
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
      sub_store(num, cur, n);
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

static void hw_seg_clip(const seg_t *seg)
{
   unsigned a1, a2;
   if (seg->miniseg || !seg->linedef)
      return;
   if (!hw_closed(seg))
      return;
   a1 = hw_angle(seg->v1->x, seg->v1->y);
   a2 = hw_angle(seg->v2->x, seg->v2->y);
   /* faces the view when v1 is to the left of v2 */
   if (a1 - a2 >= 0x80000000u)
      return;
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
      if (!hw_box_visible(node->bbox[side ^ 1]))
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
   v = HW_Alloc(c, ref, state, HW_VIEW_3D, 4, w->dist);
   if (!v)
      return;
   hw_put(v + 0, w->x1, w->y1, zt1, w->u1 / tw, (anchor - zt1) / th, light, 0, alpha);
   hw_put(v + 1, w->x1, w->y1, zb1, w->u1 / tw, (anchor - zb1) / th, light, 0, alpha);
   hw_put(v + 2, w->x2, w->y2, zb2, w->u2 / tw, (anchor - zb2) / th, light, 0, alpha);
   hw_put(v + 3, w->x2, w->y2, zt2, w->u2 / tw, (anchor - zt2) / th, light, 0, alpha);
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
   v = HW_Alloc(c, ref, state, HW_VIEW_3D, (unsigned)n,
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

      v = HW_Alloc(c, HW_TEXREF(HW_TK_HANDLE, ti->handle), state, HW_VIEW_3D, 4, dist);
      if (!v)
         continue;
      hw_put(v + 0, x0, y0, zt, u0, 0.0f, light, bright, alpha);
      hw_put(v + 1, x0, y0, zb, u0, 1.0f, light, bright, alpha);
      hw_put(v + 2, x1, y1, zb, u1, 1.0f, light, bright, alpha);
      hw_put(v + 3, x1, y1, zt, u1, 0.0f, light, bright, alpha);
      if (!shade)
         for (i = 0; i < 4; i++)
            v[i].r = v[i].g = v[i].b = 0;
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
      v = HW_Alloc(c, ref, state, HW_VIEW_3D, 4, dist);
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
      x0 = vx + vw * 0.5f + (HW_F(psp->sx) - 160.0f - (float)ti->left) * sxs;
      y0 = vy + vh * 0.5f + (HW_F(psp->sy) - 100.0f - (float)ti->top) * sys;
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
