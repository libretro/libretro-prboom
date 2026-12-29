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
 *      Here is a core component: drawing the floors and ceilings,
 *       while maintaining a per column clipping list only.
 *      Moreover, the sky areas have to be determined.
 *
 * MAXVISPLANES is no longer a limit on the number of visplanes,
 * but a limit on the number of hash slots; larger numbers mean
 * better performance usually but after a point they are wasted,
 * and memory and time overheads creep in.
 *
 * For more information on visplanes, see:
 *
 * http://classicgaming.com/doom/editing/
 *
 * Lee Killough
 *
 *-----------------------------------------------------------------------------*/

#include "config.h"

#include "z_zone.h"  /* memory allocation wrappers -- killough */

#include "doomstat.h"
#include "w_wad.h"
#include "r_main.h"
#include "r_draw.h"
#include "u_brightmap.h"
#include "r_things.h"
#include "r_drawtc.h"
#include "vid_mode.h"
#include "r_dynlight.h"
#include "p_sectorportal.h"
#include "u_dynlight.h"
#include "r_sky.h"
#include "r_plane.h"
#include "r_drawcmd.h"
#include "r_rendermt.h"

#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include "u_zanimdefs.h"
#include "v_video.h"
#include "lprintf.h"

/* DISTMAP mirrors the (file-local) constant in r_main.c's R_InitLightTables;
 * the Smooth floor fine-weight recompute must use the identical value so its
 * 64-resolution darkness agrees with the 32-band zlight table at band centres. */
#ifndef DISTMAP
#define DISTMAP 2
#endif
#include "i_system.h"

#define MAXVISPLANES 128    /* must be a power of 2 */

static visplane_t *visplanes[MAXVISPLANES];   // killough
static visplane_t *freetail;                  // killough
static visplane_t **freehead = &freetail;     // killough
visplane_t *floorplane, *ceilingplane;
/* Per-subsector translucent 3D-floor (swimmable) surface, set in
 * R_Subsector, span-filled in R_RenderSegLoop, drawn after the opaque
 * planes in R_DrawPlanes.  NULL except in a swimmable sector viewed from
 * above its water surface. */
visplane_t *waterplane;
visplane_t *morewater[MAXMOREWATER];
int nmorewater;

// killough -- hash function for visplanes
// Empirically verified to be fairly uniform:

#define visplane_hash(picnum,lightlevel,height) \
  (((unsigned)(picnum)*3u+(unsigned)(lightlevel)+(unsigned)(height)*7u) & (MAXVISPLANES-1))

size_t maxopenings;
int *openings,*lastopening; // dropoff overflow

// Clip values are the solid pixel bounding the range.
//  floorclip starts out SCREENHEIGHT
//  ceilingclip starts out -1

int floorclip[MAX_SCREENWIDTH], ceilingclip[MAX_SCREENWIDTH]; // dropoff overflow

// spanstart holds the start of a plane span; initialized to 0 at start

static int spanstart[MAX_SCREENHEIGHT];                // killough 2/8/98

//
// texture mapping
//

static const lighttable_t **planezlight;
static int                  planelightlevel; /* LIGHTLEVELS index of current plane, for Smooth fine weight */
static fixed_t planeheight;
static int     plane_dynlit;    /* any GLDEFS point light can reach this plane */
static int     plane_glowing;   /* GLDEFS glow flat: draws undimmed */
static int     plane_wallglow;  /* GLDEFS glowing wall lines pool onto this plane */

// killough 2/8/98: make variables static

static fixed_t basexscale, baseyscale;
static fixed_t cachedheight[MAX_SCREENHEIGHT];
static fixed_t cacheddistance[MAX_SCREENHEIGHT];
static fixed_t cachedxstep[MAX_SCREENHEIGHT];
static fixed_t cachedystep[MAX_SCREENHEIGHT];
static fixed_t xoffs,yoffs;    // killough 2/28/98: flat offsets

fixed_t yslope[MAX_SCREENHEIGHT], distscale[MAX_SCREENWIDTH];

/* forward declarations */
extern dbool   r_wiggle_fix;

//
// R_InitPlanes
// Only at game startup.
//
void R_InitPlanes (void)
{
}

//
/* ---- tilted (sloped) visplanes ----------------------------------------
 *
 * A sloped visplane cannot use the constant-z row walk: depth varies
 * along each row.  Instead each span is subdivided into short chunks;
 * the exact world hit point of the view ray is computed at the chunk
 * endpoints by intersecting the ray with the plane (doubles), and the
 * existing affine span drawer fills between them.  Chunks are 8 pixels,
 * narrow enough that the residual perspective error on the shallow
 * Plane_Align ramps this supports is under a texel.
 *
 * Ray construction: forward = (cos,sin,0), right = (sin,-cos,0),
 * up = (0,0,1); the ray through pixel (sx, sy) is
 *   dir = forward + right * (sx-centerx)/fx + up * (centery-sy)/fy
 * with fx/fy the horizontal/vertical focal lengths (anisotropic under
 * hor+ widescreen).  dir's forward component is 1, so the plane-hit
 * parameter t is also the light/shading distance. */

static const secplane_t *tilt_plane;
static double tilt_nx, tilt_ny, tilt_nz, tilt_num;  /* normal, -dist(view) */
static double tilt_vx, tilt_vy;                      /* view origin */
static double tilt_sin, tilt_cos;                    /* view angle */
static double tilt_ifx, tilt_ify;                    /* 1/focal lengths */

static void R_TiltedPlaneSetup(const visplane_t *pl)
{
   tilt_plane = pl->slope;
   tilt_nx = tilt_plane->a / 65536.0;
   tilt_ny = tilt_plane->b / 65536.0;
   tilt_nz = tilt_plane->c / 65536.0;
   tilt_vx = viewx / 65536.0;
   tilt_vy = viewy / 65536.0;
   tilt_num = -(tilt_nx * tilt_vx + tilt_ny * tilt_vy +
                tilt_nz * (viewz / 65536.0) + tilt_plane->d / 65536.0);
   tilt_sin = finesine[viewangle >> ANGLETOFINESHIFT] / 65536.0;
   tilt_cos = finecosine[viewangle >> ANGLETOFINESHIFT] / 65536.0;
   tilt_ifx = 65536.0 / projectionx;
   tilt_ify = 65536.0 / projectiony;
}

/* world-space hit of the ray through pixel (x, y); returns depth t and
 * writes the hit's world coordinates */
static double R_TiltedHit(int x, int y, double *wx, double *wy)
{
   double sx = (x - centerx + 0.5) * tilt_ifx;
   double sy = (centery - y - 0.5) * tilt_ify;
   double dx = tilt_cos + sx * tilt_sin;
   double dy = tilt_sin - sx * tilt_cos;
   double den = tilt_nx * dx + tilt_ny * dy + tilt_nz * sy;
   double tt = den ? tilt_num / den : 0;
   *wx = tilt_vx + tt * dx;
   *wy = tilt_vy + tt * dy;
   return tt;
}

#define TILT_CHUNK 8

/* ---------------------------------------------------------------------------
 * Threaded opaque plane fill.
 *
 * Planes are the largest single stage in the frame at high resolutions (560us
 * of 1255us measured at 1920x1200), and unlike the wall replay they cannot be
 * split by column: R_MakeSpans tracks open spans in spanstart[y] as x
 * advances, so span *generation* is inherently sequential in x and slicing by
 * column would cut spans mid-flight.
 *
 * Rows are the right axis instead.  Spans are horizontal, and every piece of
 * plane state is row-indexed -- spanstart[], cachedheight[], cacheddistance[],
 * cachedxstep[], cachedystep[] are all [MAX_SCREENHEIGHT] -- so partitioning
 * by row makes all of it disjoint with no contextualisation at all.
 *
 * Generation therefore stays serial (it only walks top[]/bottom[], which is
 * cheap) and records each span; the recorded list is then split by row and
 * filled in parallel.  A record is just a copy of draw_span_vars_t, which
 * already carries y, x1 and x2.
 *
 * Ordering is exact: spans for one row always land in one worker and are
 * replayed in generation order, and different rows never share a pixel.
 *
 * Only the opaque pass is threaded.  A translucent plane additionally runs
 * R_WaterSurfaceLift over its columns afterwards -- a per-column read-modify-
 * write that must follow that plane's own spans and that crosses row ranges,
 * so it does not fit this decomposition.  Translucent planes stay serial;
 * they are a small part of the cost.
 * ------------------------------------------------------------------------ */
#define PLANE_MAX_SLICES 8
/* Same reasoning as the wall floor: a row band has to carry enough pixels to
 * be worth a wakeup and a join. */
#define PLANE_MIN_SLICE_PX 65536L

typedef struct
{
  int            ylo, yhi;   /* inclusive row range owned by this slice */
  int            first, last;/* [first,last) into span_order                */
  wallscratch_t *ws;         /* worker-private composed tables              */
} planeslice_t;

static draw_span_vars_t *span_cmds  = NULL;
static int               span_count = 0;
static int               span_cap   = 0;
static int               span_recording = 0;
static long              span_row_px[MAX_SCREENHEIGHT];
static long              span_total_px = 0;
static planeslice_t      plane_slices[PLANE_MAX_SLICES];
/* Slice 0's scratch stays static so the single-threaded plane pass never
 * depends on an allocation; the extra worker slices' scratches (16.5 KB
 * each) are allocated on first multi-threaded use.  A static array of all
 * eight was 132 KB of resident BSS that single-core targets never touch. */
static wallscratch_t     plane_scratch0;
static wallscratch_t    *plane_scratch_mt[PLANE_MAX_SLICES - 1];

static wallscratch_t *plane_scratch_slot(int n)
{
  if (n == 0)
    return &plane_scratch0;
  if (!plane_scratch_mt[n - 1])
    plane_scratch_mt[n - 1] = (wallscratch_t *)calloc(1, sizeof(wallscratch_t));
  return plane_scratch_mt[n - 1];
}
/* Span indices grouped by row band.  Without this each worker scanned the
 * whole list to find its own spans, which is O(spans x workers): at eight
 * workers and ~3200 spans that is 25000 wasted compares a frame, and it
 * showed up as plane dispatch costing about twice per thread what the wall
 * dispatch does.  One stable counting pass replaces it. */
static int              *span_order     = NULL;
static int               span_order_cap = 0;
static int               span_band[MAX_SCREENHEIGHT];

/* Flats stay locked until the deferred spans have been filled: R_DoDrawPlane
 * unlocks its flat as soon as it has generated the plane's spans, which would
 * leave dsvars.source dangling once the fill is postponed. */
static int *span_locks     = NULL;
static int  span_lock_count = 0;
static int  span_lock_cap   = 0;

static void R_SpanDeferUnlock(int lump)
{
  if (span_lock_count == span_lock_cap)
  {
    span_lock_cap = span_lock_cap ? span_lock_cap * 2 : 64;
    span_locks = (int *) realloc(span_locks, span_lock_cap * sizeof(int));
    if (!span_locks)
      I_Error("R_SpanDeferUnlock: allocation failed");
  }
  span_locks[span_lock_count++] = lump;
}

/* Which planes the current pass should touch.  Sky columns are emitted
 * before the wall replay so that walls and sky share one dispatch instead of
 * needing two; the flat pass that follows must then leave them alone. */
static int plane_pass_sky_only = 0;
static int plane_pass_skip_sky = 0;

/* Sky columns use the wall column kernels, not the span kernels, so they go
 * into the wall draw-record list rather than the span list.  Two reasons.
 * They were the one thing left in the recording phase still writing pixels,
 * which is what kept that phase from being threadable at all; and the column
 * drawers batch through shared state (temp_x, tempyl[], tempyh[], temptype),
 * so drawing them inline could never have been made concurrent without
 * contextualising that as well.  Replaying them through the wall list threads
 * the sky fill for free and takes it out of the serial plane time it was
 * hiding in.
 *
 * Ordering: sky and flat planes are separate visplanes, and visplanes are
 * disjoint in screen space, so the two never share a pixel.  Deferring the
 * flats already moved them relative to the sky when the span list landed and
 * has been bit-identical throughout; this puts the sky on the same footing
 * rather than introducing a new reordering. */
static void R_SkyEmit(draw_column_vars_t *dcvars, R_DrawColumn_f colfunc)
{
  if (span_recording)
    R_DrawCmdEmitColumn(dcvars, colfunc);
  else
    colfunc(dcvars);
}

/* Every R_DrawSpan call in the plane path goes through here. */
static void R_SpanEmit(draw_span_vars_t *dv)
{
  if (!span_recording)
  {
    R_DrawSpan(dv);
    return;
  }
  if (span_count == span_cap)
  {
    span_cap = span_cap ? span_cap * 2 : 4096;
    span_cmds = (draw_span_vars_t *) realloc(span_cmds,
                                             span_cap * sizeof(*span_cmds));
    if (!span_cmds)
      I_Error("R_SpanEmit: failed to grow the span list");
  }
  span_cmds[span_count++] = *dv;
  if (dv->y >= 0 && dv->y < MAX_SCREENHEIGHT)
  {
    long px = dv->x2 - dv->x1 + 1;
    span_row_px[dv->y] += px;
    span_total_px      += px;
  }
}

static void R_PlaneSliceFill(void *arg)
{
  const planeslice_t *sl = (const planeslice_t *)arg;
  int k;

  for (k = sl->first; k < sl->last; k++)
  {
    /* Draw from a stack copy carrying this worker's scratch, so the shared
     * record list stays read-only for the whole fill. */
    draw_span_vars_t dv = span_cmds[span_order[k]];
    dv.ws = sl->ws;
    R_DrawSpan(&dv);
  }
}

/* Group span indices by band, preserving generation order within each. */
static void R_PlaneOrderSpans(int nslices)
{
  int counts[PLANE_MAX_SLICES];
  int cursor[PLANE_MAX_SLICES];
  int n, y, i, acc;

  if (span_order_cap < span_count)
  {
    span_order_cap = span_count < 4096 ? 4096 : span_count;
    span_order = (int *) realloc(span_order, span_order_cap * sizeof(int));
    if (!span_order)
      I_Error("R_PlaneOrderSpans: allocation failed");
  }

  for (n = 0; n < nslices; n++)
    counts[n] = 0;
  for (n = 0; n < nslices; n++)
    for (y = plane_slices[n].ylo; y <= plane_slices[n].yhi; y++)
      if (y >= 0 && y < MAX_SCREENHEIGHT)
        span_band[y] = n;

  for (i = 0; i < span_count; i++)
  {
    y = span_cmds[i].y;
    if (y >= 0 && y < MAX_SCREENHEIGHT)
      counts[span_band[y]]++;
  }
  acc = 0;
  for (n = 0; n < nslices; n++)
  {
    plane_slices[n].first = acc;
    cursor[n] = acc;
    acc += counts[n];
    plane_slices[n].last = acc;
  }
  for (i = 0; i < span_count; i++)
  {
    y = span_cmds[i].y;
    if (y >= 0 && y < MAX_SCREENHEIGHT)
      span_order[cursor[span_band[y]]++] = i;
  }
}

/* Split [0, viewheight) into row bands of roughly equal pixel count. */
static int R_PlaneBuildSlices(int want)
{
  long target, acc = 0;
  int  n = 0, start = 0, y;

  if (want < 1)                want = 1;
  if (want > PLANE_MAX_SLICES) want = PLANE_MAX_SLICES;
  if (want > 1)
  {
    long affordable = span_total_px / PLANE_MIN_SLICE_PX;
    if (affordable < 1)
      affordable = 1;
    if ((long)want > affordable)
      want = (int)affordable;
  }

  if (want > 1)
  {
    /* Only split across slices whose scratch actually allocated; on
     * failure the plane pass just runs on fewer slices this frame. */
    int w2 = 1;
    while (w2 < want && plane_scratch_slot(w2))
      w2++;
    want = w2;
  }

  if (want > 1 && span_total_px > 0)
  {
    target = span_total_px / want;
    for (y = 0; y < viewheight; y++)
    {
      acc += span_row_px[y];
      if (n < want - 1 && acc >= target && (viewheight - 1 - y) >= (want - n - 1))
      {
        plane_slices[n].ylo = start;
        plane_slices[n].yhi = y;
        plane_slices[n].ws  = plane_scratch_slot(n);
        n++;
        start = y + 1;
        acc = 0;
      }
    }
  }
  plane_slices[n].ylo = start;
  plane_slices[n].yhi = viewheight - 1;
  plane_slices[n].ws  = plane_scratch_slot(n);
  return n + 1;
}

static void R_MapTiltedPlane(int y, int x1, int x2, draw_span_vars_t *dsvars)
{
   /* The flat-plane mapper (R_MapPlane) caches per-row xstep/ystep keyed on
    * planeheight via cachedheight[y].  A tilted plane writes spans at row y
    * with its own per-span steps but never updates cachedheight[y], so a later
    * flat plane that happens to share that planeheight takes the cache hit and
    * reuses steps left over from before the tilted draw -- the flat floor then
    * shears into diagonal stripes (visible on large floors behind/around
    * sloped sectors).  Invalidate this row's cache so the next flat span at
    * row y recomputes its steps. */
   double wx, wy, wx2, wy2, tt;
   int cx1 = x1;

   cachedheight[y] = 0;

   while (cx1 <= x2)
   {
      int cx2 = cx1 + TILT_CHUNK - 1;
      int len;
      if (cx2 > x2)
         cx2 = x2;
      len = cx2 - cx1 + 1;

      tt = R_TiltedHit(cx1, y, &wx, &wy);
      R_TiltedHit(cx2 + 1, y, &wx2, &wy2);   /* one past, exact end step */
      /* The span's screen rows were already bounded to this plane's visible
       * extent by the visplane top[]/bottom[] walk, so the chunk is genuinely
       * on-surface.  R_TiltedHit's t is the signed ray parameter: it comes out
       * negative when the eye is on the plane's back face relative to the
       * up-facing normal p_slope enforces (a sloped ceiling viewed from below,
       * or a reverse-facing slab), even though the intersection the visplane
       * selected is real and visible.  Rejecting t <= 0 dropped those chunks
       * and left the framebuffer uncovered (a torn residue band over sloped
       * ceilings and reverse-facing slabs).  Use |t| for depth and only skip
       * the genuinely degenerate parallel ray. */
      if (tt == 0.0)
      {
         cx1 = cx2 + 1;
         continue;                            /* ray parallel to plane */
      }
      if (tt < 0.0)
         tt = -tt;

      dsvars->xfrac = xoffs + (fixed_t)(wx * 65536.0);
      dsvars->yfrac = yoffs - (fixed_t)(wy * 65536.0);
      dsvars->xstep = (fixed_t)((wx2 - wx) * 65536.0) / len;
      dsvars->ystep = -((fixed_t)((wy2 - wy) * 65536.0) / len);
      if (drawvars.filterfloor == RDRAW_FILTER_LINEAR)
      {
         dsvars->xfrac -= (FRACUNIT >> 1);
         dsvars->yfrac -= (FRACUNIT >> 1);
      }

      if (!(dsvars->colormap = fixedcolormap))
      {
         fixed_t distance = (fixed_t)(tt * 65536.0);
         unsigned index = distance >> LIGHTZSHIFT;
         if (index >= MAXLIGHTZ)
            index = MAXLIGHTZ - 1;
         dsvars->z = distance;
         dsvars->colormap = plane_glowing && fullcolormap
                          ? fullcolormap : planezlight[index];
      }
      else
         dsvars->z = 0;

      dsvars->y = y;
      dsvars->x1 = cx1;
      dsvars->x2 = cx2;
      R_SpanEmit(dsvars);
      cx1 = cx2 + 1;
   }
}

// R_MapPlane
//
// Uses global vars:
//  planeheight
//  dsvars.source
//  basexscale
//  baseyscale
//  viewx
//  viewy
//  xoffs
//  yoffs
//
// BASIC PRIMITIVE
//

#define DL_FLAT_CHUNK 8   /* span chunk width (px) for dynamic-light shading */

/* World (x,y) of the plane point under screen column `col` at this row's
 * `distance` (the view ray through the column intersected with the plane). */
static void R_PlaneColumnWorld(int col, fixed_t distance, int *wx, int *wy)
{
   unsigned oidx = (unsigned)xtoviewangle[col] >> ANGLETOFINESHIFT;
   fixed_t  oc   = finecosine[oidx];
   fixed_t  hd   = (oc > 4096) ? FixedDiv(distance, oc) : distance;
   unsigned ridx = (unsigned)(viewangle + xtoviewangle[col]) >> ANGLETOFINESHIFT;
   *wx = (viewx + FixedMul(hd, finecosine[ridx])) >> FRACBITS;
   *wy = (viewy + FixedMul(hd, finesine[ridx]))   >> FRACBITS;
}

/* Additively push a horizontal run of framebuffer pixels toward a light's
 * chroma (colour-only tint; the luma boost already brightened them).  ar/ag/ab
 * are per-pixel channel additions in 565 units. */
static void R_TintSpan(int y, int x1, int x2, int ar, int ag, int ab)
{
   uint16_t *d;
   int n;

   if (VID_TRUECOLOR)
   {
      /* Same saturating channel add, done at the surface's native width:
       * the tint is widened from its 565 units once, inside the kernel, so
       * the destination pixel is never narrowed to 565 and back. */
      R_TintSpanTC(y, x1, x2, ar, ag, ab);
      return;
   }

   d = drawvars.short_topleft + y * SURFACE_SHORT_PITCH + x1;
   n = x2 - x1 + 1;

#if defined(__SSE2__) && !defined(ABGR1555)
   /* Vectorised per-channel saturating add on RGB565, eight pixels per
    * iteration.  Each channel is isolated to the low bits of a 16-bit lane,
    * added, clamped with an unsigned min against the channel max, and
    * repacked -- exactly the scalar arithmetic below, so the output is
    * bit-identical (the scalar tail finishes n & 7). */
   if (n >= 8)
   {
      const __m128i vr = _mm_set1_epi16((short)(ar > 31 ? 31 : ar));
      const __m128i vg = _mm_set1_epi16((short)(ag > 63 ? 63 : ag));
      const __m128i vb = _mm_set1_epi16((short)(ab > 31 ? 31 : ab));
      const __m128i m5 = _mm_set1_epi16(0x1f);
      const __m128i m6 = _mm_set1_epi16(0x3f);
      while (n >= 8)
      {
         __m128i px = _mm_loadu_si128((const __m128i *)d);
         __m128i r  = _mm_and_si128(_mm_srli_epi16(px, 11), m5);
         __m128i g  = _mm_and_si128(_mm_srli_epi16(px, 5),  m6);
         __m128i b  = _mm_and_si128(px, m5);
         r = _mm_min_epi16(_mm_add_epi16(r, vr), m5);
         g = _mm_min_epi16(_mm_add_epi16(g, vg), m6);
         b = _mm_min_epi16(_mm_add_epi16(b, vb), m5);
         px = _mm_or_si128(_mm_or_si128(_mm_slli_epi16(r, 11),
                                        _mm_slli_epi16(g, 5)), b);
         _mm_storeu_si128((__m128i *)d, px);
         d += 8;
         n -= 8;
      }
   }
#elif defined(__ARM_NEON) && !defined(ABGR1555)
   /* NEON counterpart of the SSE2 path above, same lane arithmetic on
    * unsigned 16-bit channels (all values <= 126, so signed/unsigned min are
    * interchangeable); bit-identical to the scalar loop, which finishes
    * n & 7. */
   if (n >= 8)
   {
      const uint16x8_t vr = vdupq_n_u16((uint16_t)(ar > 31 ? 31 : ar));
      const uint16x8_t vg = vdupq_n_u16((uint16_t)(ag > 63 ? 63 : ag));
      const uint16x8_t vb = vdupq_n_u16((uint16_t)(ab > 31 ? 31 : ab));
      const uint16x8_t m5 = vdupq_n_u16(0x1f);
      const uint16x8_t m6 = vdupq_n_u16(0x3f);
      while (n >= 8)
      {
         uint16x8_t px = vld1q_u16(d);
         uint16x8_t r  = vandq_u16(vshrq_n_u16(px, 11), m5);
         uint16x8_t g  = vandq_u16(vshrq_n_u16(px, 5),  m6);
         uint16x8_t b  = vandq_u16(px, m5);
         r = vminq_u16(vaddq_u16(r, vr), m5);
         g = vminq_u16(vaddq_u16(g, vg), m6);
         b = vminq_u16(vaddq_u16(b, vb), m5);
         px = vorrq_u16(vorrq_u16(vshlq_n_u16(r, 11),
                                  vshlq_n_u16(g, 5)), b);
         vst1q_u16(d, px);
         d += 8;
         n -= 8;
      }
   }
#endif

   for (; n > 0; n--, d++)
   {
      unsigned px = *d;
#if defined(ABGR1555)
      int r = (px      ) & 0x1f, g = (px >> 5) & 0x1f, b = (px >> 10) & 0x1f;
      r += ar; if (r > 31) r = 31;
      g += (ag >> 1); if (g > 31) g = 31;   /* 555: green is 5 bits */
      b += ab; if (b > 31) b = 31;
      *d = (uint16_t)((b << 10) | (g << 5) | r);
#else
      int r = (px >> 11) & 0x1f, g = (px >> 5) & 0x3f, b = px & 0x1f;
      r += ar; if (r > 31) r = 31;
      g += ag; if (g > 63) g = 63;
      b += ab; if (b > 31) b = 31;
      *d = (uint16_t)((r << 11) | (g << 5) | b);
#endif
   }
}

static void R_MapPlane(int y, int x1, int x2, draw_span_vars_t *dsvars)
{
   fixed_t distance;
   int dx, dy;
   unsigned index;

   if (tilt_plane)
   {
      R_MapTiltedPlane(y, x1, x2, dsvars);
      return;
   }

   /* the horizon's row is half a row below it, as yslope has it: left out
    * it would show what was there before */
   if ((dy = abs(centery - y)) == 0)
      dy = 1;

   if (planeheight != cachedheight[y])
   {
      cachedheight[y] = planeheight;
      distance = cacheddistance[y] = FixedMul (planeheight, yslope[y]);
      dsvars->xstep = cachedxstep[y] = FixedMul (viewsin, planeheight) / dy;
      dsvars->ystep = cachedystep[y] = FixedMul (viewcos, planeheight) / dy;

      /* hor+ widescreen uses anisotropic focal lengths: the horizontal
       * focal is projectionx (== focallength) while the vertical focal
       * is projectiony.  The plane walk xstep/ystep is built through the
       * vertical dy/yslope path, so it carries the vertical focal; the
       * horizontal world rate must therefore be scaled by
       * projectiony/projectionx (the focal-length anisotropy), per the
       * pinhole floor projection d(worldX)/d(screenX) = worldZ/fx.  At
       * 4:3 projectionx == projectiony and this is a no-op.
       *
       * NB: the reference is projectiony, NOT centerxfrac -- they happen
       * to coincide at 4:3 but diverge once the buffer width is clamped
       * (16:9 at the MAX_SCREENWIDTH ceiling needs ~unity here even
       * though centerxfrac/projectionx would be 1.33). */
      {
         if (projectionx && projectionx != projectiony)
         {
            dsvars->xstep = cachedxstep[y] =
               (fixed_t)(((int64_t)dsvars->xstep * projectiony) / projectionx);
            dsvars->ystep = cachedystep[y] =
               (fixed_t)(((int64_t)dsvars->ystep * projectiony) / projectionx);
         }
      }
   }
   else
   {
      distance = cacheddistance[y];
      dsvars->xstep = cachedxstep[y];
      dsvars->ystep = cachedystep[y];
   }

   /* dx*xstep must be computed in 64 bits: at wide aspects dx reaches
    * +/-(viewwidth/2) (~1280 at 2560) and xstep is large for near rows,
    * so the 32-bit product overflows and wraps -- which manifests as the
    * floor texture warping/jumping as the view pans (panning changes
    * which spans are near and flips the overflow on and off).  Vanilla
    * narrowly avoided this at 320-wide; widescreen does not. */
   dx = x1 - centerx;
   dsvars->xfrac = xoffs + viewx + FixedMul(viewcos, distance)
                 + (fixed_t)((int64_t)dx * dsvars->xstep);
   dsvars->yfrac = yoffs - viewy - FixedMul(viewsin, distance)
                 + (fixed_t)((int64_t)dx * dsvars->ystep);

   if (drawvars.filterfloor == RDRAW_FILTER_LINEAR) {
      dsvars->xfrac -= (FRACUNIT>>1);
      dsvars->yfrac -= (FRACUNIT>>1);
   }

   if (!(dsvars->colormap = fixedcolormap))
   {
      dsvars->z = distance;
      index = distance >> LIGHTZSHIFT;
      if (index >= MAXLIGHTZ )
         index = MAXLIGHTZ-1;
      dsvars->colormap = plane_glowing && fullcolormap
                       ? fullcolormap : planezlight[index];

      /* nextcolormap is only read by the *_LinearZ span drawers, which are
       * selected by filterz (NOT filterfloor: PointUV_LinearZ reads it too,
       * and filterz can be set LINEAR by config).  Skip
       * the extra table index only when filterz is not LINEAR. */
      if (drawvars.filterz == RDRAW_FILTER_LINEAR)
         dsvars->nextcolormap = planezlight[index+1 >= MAXLIGHTZ ? MAXLIGHTZ-1 : index+1];
   }
   else
   {
      dsvars->z = 0;
   }

   dsvars->y = y;

   /* Dynamic point lights on the floor/ceiling.  Split the span into short
    * chunks, intersect each chunk's view ray with the plane to get its world
    * point, and re-pick the colourmap for the light-boosted band.  Only when
    * plane_dynlit; otherwise the single span below runs unchanged. */
   if ((plane_dynlit || plane_wallglow) && !fixedcolormap)
   {
      const fixed_t bxf = dsvars->xfrac, byf = dsvars->yfrac;
      int wx_a, wy_a, wx_b, wy_b, cx;
      int run_x1, run_band;

      /* Row-level light filter: the span's world points lie on the straight
       * segment (a,b), so keep only the plane lights that can reach it (exact
       * point-to-segment distance, small margin for coordinate truncation).
       * No reaching light -> one span with the base colourmap, off the chunk
       * path entirely.  This replaces the coarser AABB span cull. */
      R_PlaneColumnWorld(x1, distance, &wx_a, &wy_a);
      R_PlaneColumnWorld(x2, distance, &wx_b, &wy_b);
      {
         int row_pts = plane_dynlit
                     ? R_PlaneRowPrepare(wx_a, wy_a, wx_b, wy_b) : 0;
         int row_gl  = plane_wallglow
                     ? R_PlaneGlowRowPrepare(wx_a, wy_a, wx_b, wy_b) : 0;
         if (!row_pts && !row_gl)
         {
            dsvars->x1 = x1;
            dsvars->x2 = x2;
            R_SpanEmit(dsvars);
            return;
         }
         if (!plane_dynlit)
            R_PlaneRowPrepare(wx_a, wy_a, wx_b, wy_b);   /* clear stale point set */
      }

      /* Walk the chunks, but only issue a draw per *state run*: consecutive
       * chunks that resolve to the same colourmap band and no colour tint
       * draw as one span (identical pixels either way, far
       * fewer span calls on the long mostly-unlit parts of a lit row).  Tinted
       * chunks flush individually so the tint keeps its per-chunk footprint. */
      run_x1 = -1; run_band = -1;
      for (cx = x1; cx <= x2; cx += DL_FLAT_CHUNK)
      {
         int ex = cx + DL_FLAT_CHUNK - 1;
         int mid, wx, wy, boost, band, tinted;

         if (ex > x2) ex = x2;
         mid = (cx + ex) >> 1;
         R_PlaneColumnWorld(mid, distance, &wx, &wy);

         boost = R_PlaneRowBoost(wx, wy);
         if (plane_wallglow)
            boost += R_PlaneGlowRowBoost(wx, wy);
         band  = planelightlevel + (boost >> LIGHTSEGSHIFT);
         if (band > LIGHTLEVELS-1) band = LIGHTLEVELS-1;
         tinted = (dl_tint_r | dl_tint_g | dl_tint_b);

         if (!tinted && run_x1 >= 0 && band == run_band)
         {
            /* same draw state, no tint: extend the pending run */
         }
         else
         {
            if (run_x1 >= 0)
            {
               /* flush the pending run [run_x1, cx-1] */
               dsvars->colormap = zlight[run_band][index];
               if (drawvars.filterz == RDRAW_FILTER_LINEAR)
                  dsvars->nextcolormap =
                     zlight[run_band][index+1 >= MAXLIGHTZ ? MAXLIGHTZ-1 : index+1];
               dsvars->xfrac = bxf + (fixed_t)((int64_t)(run_x1 - x1) * dsvars->xstep);
               dsvars->yfrac = byf + (fixed_t)((int64_t)(run_x1 - x1) * dsvars->ystep);
               dsvars->x1 = run_x1;
               dsvars->x2 = cx - 1;
               R_SpanEmit(dsvars);
               run_x1 = -1;
            }
            if (tinted)
            {
               /* tinted chunk: draw and tint it individually */
               int ar = dl_tint_r >> DL_TINT_SHIFT;
               int ag = dl_tint_g >> DL_TINT_SHIFT;
               int ab = dl_tint_b >> DL_TINT_SHIFT;
               dsvars->colormap = zlight[band][index];
               if (drawvars.filterz == RDRAW_FILTER_LINEAR)
                  dsvars->nextcolormap =
                     zlight[band][index+1 >= MAXLIGHTZ ? MAXLIGHTZ-1 : index+1];
               dsvars->xfrac = bxf + (fixed_t)((int64_t)(cx - x1) * dsvars->xstep);
               dsvars->yfrac = byf + (fixed_t)((int64_t)(cx - x1) * dsvars->ystep);
               dsvars->x1 = cx;
               dsvars->x2 = ex;
               R_SpanEmit(dsvars);
               if (ar | ag | ab)
                  R_TintSpan(y, cx, ex, ar, ag, ab);
            }
            else
            {
               /* start a new untinted run */
               run_x1 = cx; run_band = band;
            }
         }
      }
      if (run_x1 >= 0)
      {
         dsvars->colormap = zlight[run_band][index];
         if (drawvars.filterz == RDRAW_FILTER_LINEAR)
            dsvars->nextcolormap =
               zlight[run_band][index+1 >= MAXLIGHTZ ? MAXLIGHTZ-1 : index+1];
         dsvars->xfrac = bxf + (fixed_t)((int64_t)(run_x1 - x1) * dsvars->xstep);
         dsvars->yfrac = byf + (fixed_t)((int64_t)(run_x1 - x1) * dsvars->ystep);
         dsvars->x1 = run_x1;
         dsvars->x2 = x2;
         R_SpanEmit(dsvars);
      }
      return;
   }

   dsvars->x1 = x1;
   dsvars->x2 = x2;

   R_SpanEmit(dsvars);
}

//
// R_ClearPlanes
// At begining of frame.
//

void R_ClearPlanes(void)
{
   int i;

   // opening / clipping determination
   for (i=0 ; i<viewwidth ; i++)
   {
      floorclip[i]   = viewheight;
      ceilingclip[i] = -1;
   }

   for (i=0;i<MAXVISPLANES;i++)    // new code -- killough
      for (*freehead = visplanes[i], visplanes[i] = NULL; *freehead; )
         freehead = &(*freehead)->next;

   lastopening = openings;

   // texture calculation
   memset (cachedheight, 0, sizeof(cachedheight));

   // scale will be unit scale at SCREENWIDTH/2 distance
   basexscale = FixedDiv (viewsin,projection);
   baseyscale = FixedDiv (viewcos,projection);
}

// New function, by Lee Killough

static visplane_t *new_visplane(unsigned hash)
{
  visplane_t *check = freetail;
  if (check)
  {
    if (!(freetail = freetail->next))
      freehead = &freetail;
    if (check->width != SCREENWIDTH)
    {
      free(check);
      check = NULL;
    }
  }
  if (!check)
  {
    check = calloc(1, sizeof *check + 2 * SCREENWIDTH * sizeof(*check->top));
    check->width  = SCREENWIDTH;
    check->top    = (unsigned int *)(check + 1);
    check->bottom = check->top + SCREENWIDTH;
  }
  check->next = visplanes[hash];
  visplanes[hash] = check;
  return check;
}

/*
 * R_DupPlane
 *
 * cph 2003/04/18 - create duplicate of existing visplane and set initial range
 */
visplane_t *R_DupPlane(const visplane_t *pl, int start, int stop)
{
      unsigned hash = visplane_hash(pl->picnum, pl->lightlevel, pl->height);
      visplane_t *new_pl = new_visplane(hash);

      new_pl->height = pl->height;
      new_pl->picnum = pl->picnum;
      new_pl->lightlevel = pl->lightlevel;
      new_pl->xoffs = pl->xoffs;           // killough 2/28/98
      new_pl->yoffs = pl->yoffs;
      new_pl->slope = pl->slope;
      new_pl->skybox = pl->skybox;
      new_pl->portal = pl->portal;
      new_pl->wallglow = pl->wallglow;
      new_pl->minx = start;
      new_pl->maxx = stop;
      new_pl->modified = 0;
      new_pl->translucent = pl->translucent;
      memset(new_pl->top, 0xff, new_pl->width * sizeof(*new_pl->top));
      return new_pl;
}
//
// R_FindPlane
//
// killough 2/28/98: Add offsets

#ifdef PRBOOM_RENDER_PROFILE
static visplane_t *R_FindPlane_impl(fixed_t height, int picnum, int lightlevel,
                        fixed_t xoffs, fixed_t yoffs, const secplane_t *slope,
                        int skybox, int portal);
visplane_t *R_FindPlane(fixed_t height, int picnum, int lightlevel,
                        fixed_t xoffs, fixed_t yoffs, const secplane_t *slope,
                        int skybox, int portal)
{
   extern double prof_findplane_usec;
   visplane_t *r;
   double _t0 = I_RenderProfileUsec();
   r = R_FindPlane_impl(height, picnum, lightlevel, xoffs, yoffs, slope, skybox, portal);
   prof_findplane_usec += (I_RenderProfileUsec() - _t0);
   return r;
}
static visplane_t *R_FindPlane_impl(fixed_t height, int picnum, int lightlevel,
                        fixed_t xoffs, fixed_t yoffs, const secplane_t *slope,
                        int skybox, int portal)
#else
visplane_t *R_FindPlane(fixed_t height, int picnum, int lightlevel,
                        fixed_t xoffs, fixed_t yoffs, const secplane_t *slope,
                        int skybox, int portal)
#endif
{
   visplane_t *check;
   unsigned hash;                      // killough

   if (picnum == skyflatnum || picnum & PL_SKYFLAT)
      height = lightlevel = 0;         // killough 7/19/98: most skies map together

   // New visplane algorithm uses hash table -- killough
   hash = visplane_hash(picnum,lightlevel,height);

   for (check=visplanes[hash]; check; check=check->next)  // killough
      if (height == check->height &&
            picnum == check->picnum &&
            lightlevel == check->lightlevel &&
            xoffs == check->xoffs &&      // killough 2/28/98: Add offset checks
            yoffs == check->yoffs &&
            !check->translucent &&        /* water planes never merge with opaque */
            slope == check->slope &&      /* tilted planes never merge with flat */
            skybox == check->skybox &&    /* different skyboxes never merge */
            portal == check->portal)      /* portal windows never merge across */
         return check;

   check = new_visplane(hash);         // killough

   check->height = height;
   check->picnum = picnum;
   check->lightlevel = lightlevel;
   check->minx = viewwidth; // Was SCREENWIDTH -- killough 11/98
   check->maxx = -1;
   check->xoffs = xoffs;               // killough 2/28/98: Save offsets
   check->yoffs = yoffs;
   check->slope = slope;
   check->modified = 0;
   check->translucent = 0;
   check->skybox = skybox;
   check->portal = portal;
   check->wallglow = 0;

   memset (check->top, 0xff, check->width * sizeof(*check->top));

   return check;
}

/*
 * R_FindWaterPlane -- allocate a dedicated translucent visplane for a
 * 3D-floor (swimmable) water surface.  Unlike R_FindPlane it never shares
 * with an opaque plane (its translucent flag would wrongly blend an ordinary
 * floor), so it is allocated fresh; a swimmable sector has at most one per
 * subsector, span-extended across that subsector's segs by R_CheckPlane.
 */
visplane_t *R_FindWaterPlane(fixed_t height, int picnum, int lightlevel, int water)
{
   visplane_t *check = new_visplane(visplane_hash(picnum, lightlevel, height));

   check->height = height;
   check->picnum = picnum;
   check->lightlevel = lightlevel;
   check->minx = viewwidth;
   check->maxx = -1;
   check->xoffs = 0;
   check->yoffs = 0;
   check->slope = NULL;
   check->modified = 0;
   check->translucent = water ? 2 : 1;
   check->skybox = -1;
   check->portal = 0;
   check->wallglow = 0;

   memset (check->top, 0xff, check->width * sizeof(*check->top));

   return check;
}

//
// R_CheckPlane
//
visplane_t *R_CheckPlane(visplane_t *pl, int start, int stop)
{
   int intrl, intrh, unionl, unionh, x;

   if (start < pl->minx)
   {
      intrl   = pl->minx;
      unionl  = start;
   }
   else
   {
      unionl  = pl->minx;
      intrl   = start;
   }

   if (stop  > pl->maxx)
   {
      intrh   = pl->maxx;
      unionh  = stop;
   }
   else
   {
      unionh  = pl->maxx;
      intrh   = stop;
   }

   for(x = intrl; x <= intrh; x++)
   {
      if(pl->top[x] != 0xffffffffu)
         break;
   }

   if (x > intrh)
   { /* Can use existing plane; extend range */
      pl->minx = unionl; pl->maxx = unionh;
      return pl;
   }

   /* Cannot use existing plane; create a new one */
   return R_DupPlane(pl,start,stop);
}

//
// R_MakeSpans
//

static void R_MakeSpans(int x, unsigned int t1, unsigned int b1,
                        unsigned int t2, unsigned int b2,
                        draw_span_vars_t *dsvars)
{
   for (; t1 < t2 && t1 <= b1; t1++)
      R_MapPlane(t1, spanstart[t1], x-1, dsvars);
   for (; b1 > b2 && b1 >= t1; b1--)
      R_MapPlane(b1, spanstart[b1] ,x-1, dsvars);
   while (t2 < t1 && t2 <= b2)
      spanstart[t2++] = x;
   while (b2 > b1 && b2 >= t2)
      spanstart[b2--] = x;
}

// New function, by Lee Killough

/* Heretic sky hack (from dsda-doom): Heretic sky textures are declared 128
 * tall but their single patch is actually 200 pixels.  Drawing them through
 * the normal composite path tiles/mirrors the 128-tall texture, which only
 * showed once free-look let the view pitch up far enough to expose the area
 * above the horizon.  When the texture is Heretic and is a single 200-tall
 * patch, return that raw patch so the sky can be drawn from the full 200-row
 * data with a 200-anchored texturemid (see R_DoDrawPlane). */
const rpatch_t *R_HackedSkyPatch(int texturenum)
{
   if (heretic && textures[texturenum]->patchcount == 1)
   {
      int patchnum = textures[texturenum]->patches[0].patch;
      const rpatch_t *patch = R_CachePatchNum(patchnum);
      if (patch->height == 200)
         return patch;          /* caller releases the lock after drawing */
      R_UnlockPatchNum(patchnum);
   }
   return NULL;
}

static void R_DoDrawPlane(visplane_t *pl)
{
   int x;
   draw_column_vars_t dcvars;
   R_DrawColumn_f colfunc = R_GetDrawColumnFunc(RDC_PIPELINE_STANDARD, drawvars.filterwall, drawvars.filterz);

   R_SetDefaultDrawColumnVars(&dcvars);

   if (!pl->modified)
      return;

   /* Stacked-sector portal window: the main pass leaves these pixels for the
    * portal composite (mirrors the tagged-skybox skip).  Inside a portal or
    * skybox scene render the window draws its flat normally -- single-depth
    * portals by construction.  A window whose flat has partial opacity
    * (ZDoom stack alpha 1..254) DOES draw its flat here; the composite then
    * blends the scene underneath it. */
   if (pl->portal && !r_in_skybox)
   {
      int secnum = (pl->portal > 0 ? pl->portal : -pl->portal) - 1;
      const secportal_t *sp = pl->portal > 0 ? &ceilingportals[secnum]
                                             : &floorportals[secnum];
      if (sp->alpha <= 0)
         return;
   }

   if (pl->minx <= pl->maxx)
   {
      const int is_sky = (pl->picnum == skyflatnum || pl->picnum & PL_SKYFLAT);

      /* The sky pass runs ahead of the wall replay so its columns ride that
       * dispatch; the flat pass then skips them.  Both filters are inert
       * unless the threaded path split the two. */
      if (plane_pass_sky_only && !is_sky)
         return;
      if (plane_pass_skip_sky && is_sky)
         return;

      if (is_sky)
      { // sky flat
         int texture;
         const rpatch_t *tex_patch;
         angle_t an, flip;

         /* 3D skybox active and this is the main (non-skybox) pass: leave the
          * sky pixels showing the skybox scene already rendered underneath
          * rather than overwriting them with the flat sky texture. */
         if (skyview.active && !r_in_skybox)
            return;   /* pixels revealed; the skybox composite covers them */

         // killough 10/98: allow skies to come from sidedefs.
         // Allows scrolling and/or animated skies, as well as
         // arbitrary multiple skies per level without having
         // to use info lumps.

         an = viewangle;

         if (pl->picnum & PL_SKYFLAT)
         {
            // Sky Linedef
            const line_t *l = &lines[pl->picnum & ~PL_SKYFLAT];

            // Sky transferred from first sidedef
            const side_t *s = *l->sidenum + sides;

            // Texture comes from upper texture of reference sidedef
            texture = texturetranslation[s->toptexture];

            // Horizontal offset is turned into an angle offset,
            // to allow sky rotation as well as careful positioning.
            // However, the offset is scaled very small, so that it
            // allows a long-period of sky rotation.

            an += s->textureoffset;

            // Vertical offset allows careful sky positioning.

            dcvars.texturemid = s->rowoffset - 28*FRACUNIT;

            // We sometimes flip the picture horizontally.
            //
            // Doom always flipped the picture, so we make it optional,
            // to make it easier to use the new feature, while to still
            // allow old sky textures to be used.

            flip = l->special==272 ? 0u : ~0u;

            if (skystretch)
            {
              int skyheight = textureheight[texture]>>FRACBITS;
              dcvars.texturemid = (int64_t)dcvars.texturemid * skyheight / SKYSTRETCH_HEIGHT;
            }
         }
         else
         {    // Normal Doom sky, only one allowed per level
            dcvars.texturemid = skytexturemid;    // Default y-offset
            /* ZDoom ANIMDEFS can animate the sky texture, which is drawn
             * outside the texturetranslation path walls use; read through
             * the translation so an animated sky cycles.  Without
             * ANIMDEFS the translation is the identity. */
            if (U_ZAnimPresent)
               texture = texturetranslation[skytexture];
            else
               texture = skytexture;          // Default texture
            flip = 0;                         // Doom flips it

            /* Hexen scrolls the sky horizontally.  Sky1ColumnOffset
             * accumulates Sky1ScrollDelta each tic (see P_UpdateSpecials);
             * fold it into the view angle so the sky drifts. */
            if (hexen)
               an += Sky1ColumnOffset;
         }

         /* Sky is always drawn full bright, i.e. colormaps[0] is used.
          * Because of this hack, sky is not affected by INVUL inverse mapping.
          * Until Boom fixed this. Compat option added in MBF. */

         if (comp[comp_skymap] || !(dcvars.colormap = fixedcolormap))
            dcvars.colormap = fullcolormap;          // killough 3/20/98

         dcvars.nextcolormap = dcvars.colormap; // for filtering -- POPE

         //dcvars.texturemid = skytexturemid;
         dcvars.texheight = textureheight[texture]>>FRACBITS; // killough
         dcvars.iscale = skyiscale;

         {
            /* Heretic 200-tall single-patch sky: draw straight from the raw
             * patch (full 200 rows) instead of the 128-tall composite, so the
             * sky does not mirror/tile.  Anchor it the way dsda-doom does
             * (row 200 at the horizon, scaled across the screen height) and,
             * crucially, clamp each column's top so the texture coordinate
             * never runs above row 0 of the patch.  Without the clamp, looking
             * far enough up pushes centery past the patch and the column
             * drawer -- which wraps non-power-of-two textures -- tiles the sky,
             * producing a hard horizontal seam.  Clamping makes the sky scale
             * to fill and hold its top edge instead of wrapping. */
            const rpatch_t *hacked = R_HackedSkyPatch(texture);
            if (hacked)
            {
               int xm1;
               int skypatchnum = textures[texture]->patches[0].patch;
               /* Smallest screen row whose texture coordinate is still inside
                * the patch.  The column drawer's linear-filter path samples at
                * frac - FRACUNIT/2, so require frac >= FRACUNIT/2 at the top
                * row to avoid reading row -1 (garbage) right at the clamp:
                *   texturemid + (y-centery)*iscale >= FRACUNIT/2
                *   y >= centery - (texturemid - FRACUNIT/2)/iscale
                * Computed from the actual texturemid/iscale rather than the
                * algebraic SCREENHEIGHT so integer truncation in iscale cannot
                * leave the boundary row a fraction below zero. */
               int sky_top_clamp;
               fixed_t sky_texturemid = 200 << FRACBITS;
               fixed_t sky_iscale     = (200 << FRACBITS) / SCREENHEIGHT;

               dcvars.texheight = hacked->height;
               dcvars.texturemid = sky_texturemid;
               dcvars.iscale = sky_iscale;
               sky_top_clamp = centery -
                  (int)((sky_texturemid - (FRACUNIT >> 1)) / sky_iscale);

               for (x = pl->minx; (dcvars.x = x) <= pl->maxx; x++)
               {
                  int yl = pl->top[x];
                  if (yl != -1 && yl <= (dcvars.yh = pl->bottom[x])) // dropoff overflow
                  {
                     /* Raise the column top to where the sky still has texture,
                      * so the coordinate clamps at row 0 instead of wrapping. */
                     if (yl < sky_top_clamp)
                        yl = sky_top_clamp;
                     if (yl > dcvars.yh)
                        continue;
                     dcvars.yl = yl;
                     xm1 = x > 0 ? x - 1 : 0;
                     dcvars.source = R_GetPatchColumn(hacked, ((an + xtoviewangle[x])^flip) >> ANGLETOSKYSHIFT)->pixels;
                     dcvars.prevsource = R_GetPatchColumn(hacked, ((an + xtoviewangle[xm1])^flip) >> ANGLETOSKYSHIFT)->pixels;
                     dcvars.nextsource = R_GetPatchColumn(hacked, ((an + xtoviewangle[x+1])^flip) >> ANGLETOSKYSHIFT)->pixels;
                     R_SkyEmit(&dcvars, colfunc);
                  }
               }

               /* R_HackedSkyPatch took a lock via R_CachePatchNum; release it
                * so the patch does not stay pinned and leak a lock per frame. */
               R_UnlockPatchNum(skypatchnum);
               return;
            }
         }

         tex_patch = R_CacheTextureCompositePatchNum(texture);

         // killough 10/98: Use sky scrolling offset, and possibly flip picture
         for (x = pl->minx; (dcvars.x = x) <= pl->maxx; x++)
            if ((dcvars.yl = pl->top[x]) != -1 && dcvars.yl <= (dcvars.yh = pl->bottom[x])) // dropoff overflow
            {
               /* xtoviewangle is sized MAX_SCREENWIDTH+1 (the +1 slot
                * covers the x+1 lookahead at x == SCREENWIDTH-1).  The
                * x-1 lookback has no such slot, so when a sky visplane
                * starts at column 0 (any outdoor area facing the sky --
                * Chex Quest E1M1's starting position is the motivating
                * case) the prevsource fetch reads xtoviewangle[-1].
                * Clamp to xtoviewangle[0]: at the screen edge there is
                * no previous column to filter against, so reusing the
                * current column's angle is the natural fallback. */
               int xm1 = x > 0 ? x - 1 : 0;
               dcvars.source = R_GetTextureColumn(tex_patch, ((an + xtoviewangle[x])^flip) >> ANGLETOSKYSHIFT);
               dcvars.prevsource = R_GetTextureColumn(tex_patch, ((an + xtoviewangle[xm1])^flip) >> ANGLETOSKYSHIFT);
               dcvars.nextsource = R_GetTextureColumn(tex_patch, ((an + xtoviewangle[x+1])^flip) >> ANGLETOSKYSHIFT);
               R_SkyEmit(&dcvars, colfunc);
            }

         R_UnlockTextureCompositePatchNum(texture);

      }
      else
      {     // regular flat
         int stop, light;
         draw_span_vars_t dsvars;

         dsvars.ws = NULL;   /* serial path uses the shared composed cache */

         /* Synthetic flats (textures on floors) live outside the lump
          * range and the animation translation table. */
         if (R_IsSyntheticFlat(pl->picnum))
         {
            dsvars.source = R_GetSyntheticFlat(pl->picnum);
            dsvars.brightmask = NULL;     /* synthetic flats: no brightmap */
         }
         else
         {
            int fnum = flattranslation[pl->picnum];
            dsvars.source = W_CacheLumpBytes(firstflat + fnum);
            dsvars.brightmask = U_BrightmaskForFlat(fnum);
         }

         xoffs = pl->xoffs;  // killough 2/28/98: Add offsets
         yoffs = pl->yoffs;
         planeheight = D_abs(pl->height-viewz);
         light = (pl->lightlevel >> LIGHTSEGSHIFT) + extralight;

         if (light >= LIGHTLEVELS)
            light = LIGHTLEVELS-1;

         if (light < 0)
            light = 0;

         stop = pl->maxx + 1;
         planezlight = zlight[light];
         planelightlevel = light;
         /* Dynamic point lights: build the per-plane light sublist (lights
          * that reach this plane's world z) so R_MapPlane can brighten the
          * floor/ceiling near lights.  Gated here to skip the common case of
          * a plane no light reaches. */
         plane_glowing = u_glow_present && U_GlowForFlat(pl->picnum) != NULL;
         plane_wallglow = pl->wallglow &&
                          R_PlaneGlowPrepare(pl->height >> FRACBITS) > 0;
         plane_dynlit = R_DynLightsActive() &&
                        R_PlanePrepareLights(pl->height >> FRACBITS) > 0;
         /* Smooth mode bases its sub-band darkness on planelightlevel, which
          * is the sector light quantised to LIGHTLEVELS(16) bands.  On maps
          * with many adjacent sectors at slightly different light levels that
          * quantisation makes the floor/ceiling break into hard light bands.
          * Keep the raw 0..255 sector light (plus extralight, in the same
          * LIGHTSEGSHIFT units the band uses) so the Smooth path can place the
          * base darkness continuously between bands instead. */
         /* dropoff sentinels: the pads stand for the slots before the
          * first column and after the last. */
         if (pl->minx > 0)
            pl->top[pl->minx-1] = 0xffffffffu;
         else
            pl->pad1 = 0xffffffffu;
         if (stop < pl->width)
            pl->top[stop] = 0xffffffffu;
         else
            pl->pad2 = 0xffffffffu;

         if (pl->slope)
            R_TiltedPlaneSetup(pl);
         else
            tilt_plane = NULL;

         if (pl->translucent)
            r_span_translucent = 1;

         /* the x-1 / x==stop taps reach the pad slots; see the sentinel
          * writes above.  (The bottom pads are never initialised, exactly
          * as before: a pad's paired top value of 0xffffffff means no span
          * ever opens or closes off it.) */
#define PL_TOP(i)    ((i) < 0 ? pl->pad1 : (i) >= pl->width ? pl->pad2 \
                              : pl->top[i])
#define PL_BOTTOM(i) ((i) < 0 ? pl->pad3 : (i) >= pl->width ? pl->pad4 \
                              : pl->bottom[i])
         for (x = pl->minx ; x <= stop ; x++)
            R_MakeSpans(x,PL_TOP(x-1),PL_BOTTOM(x-1),
                  PL_TOP(x),PL_BOTTOM(x), &dsvars);
#undef PL_TOP
#undef PL_BOTTOM

         r_span_translucent = 0;

         /* The translucent water flat blended 50/50 over the dark volume reads
          * too dim; lift the water-surface span toward a blue-grey caustic so
          * the water level is clearly visible -- brightest at the surface line,
          * easing to a gentle blue floor in the depths.  Uses the plane's own
          * per-column span, so the lit surface is consistent across the whole
          * opening (no per-wall-seg approximation).  A pane of glass is
          * not water, and keeps its colour. */
         if (pl->translucent == 2)
         {
            extern void R_WaterSurfaceLift(int x, int y0, int y1, int bandtop);
            int xx;
            for (xx = pl->minx; xx <= stop; xx++)
            {
               unsigned t = pl->top[xx], b = pl->bottom[xx];
               if (t > b || b == 0xffffffffu) continue;
               R_WaterSurfaceLift(xx, (int)t, (int)b, (int)t);
            }
         }

         tilt_plane = NULL;

         if (!R_IsSyntheticFlat(pl->picnum))
         {
            /* When the fill is deferred the flat has to stay resident: the
             * recorded spans still point into it. */
            if (span_recording)
               R_SpanDeferUnlock(firstflat + flattranslation[pl->picnum]);
            else
               W_UnlockLumpBytes(firstflat + flattranslation[pl->picnum]);
         }
      }
   }
}

//
// RDrawPlanes
// At the end of each frame.
//


/* Default-skybox reveal mask.  When a 3D skybox is active, the main pass
 * SKIPS drawing sky planes; the skybox scene composites into exactly the
 * pixels the main scene left showing sky.  A skipped sky plane's spans are
 * not authoritative visibility, though: draw order is -- another plane may
 * legitimately draw pixels a sky plane also claims (verified on a test
 * map), and in the old full-viewport pre-pass ordering the sky lost every
 * such overlap.  Reproduce that exactly by deriving the mask AFTER the
 * plane pass, from the surviving visplane structures: set the union of sky
 * plane spans, then clear the union of every other plane's spans.  Nothing
 * hooks the draw paths, so unlit and skyless scenes pay nothing; the
 * subtraction pass is gated per column by the sky rows actually claimed,
 * so it costs one comparison per non-sky span in the common no-overlap
 * case.  Masked draws (sprites, two-sided mid textures) run after this and
 * clear their pixels via R_SkyRevealCoverCol -- they are the one draw
 * class the clip arrays do not order against planes.  Column-major so
 * per-column span ops are contiguous bytes. */
#define SKY_REVEAL_STRIDE (MAX_SCREENHEIGHT / 8)
/* Allocated on the first frame a skybox or portal is active: vanilla maps
 * never touch the reveal machinery, and the static mask was 500 KB of
 * resident BSS paid by every session.  The public reveal entry points
 * (cover/extents/test) NULL-check it, so a failed allocation degrades to
 * "no skybox composite this frame" via the cleared sky_reveal_active. */
static uint8_t *sky_reveal;
int sky_reveal_active;   /* set for the main pass while skyview.active */
int sky_row_min, sky_row_max;   /* row band containing any sky claim */

static void R_SkyRevealSetCol(int x, int y1, int y2)
{
  uint8_t *col = sky_reveal + (size_t)x * SKY_REVEAL_STRIDE;
  int b1 = y1 >> 3, b2 = y2 >> 3, i;
  uint8_t m1 = (uint8_t)(0xff << (y1 & 7));
  uint8_t m2 = (uint8_t)(0xff >> (7 - (y2 & 7)));
  if (b1 == b2) { col[b1] |= (uint8_t)(m1 & m2); return; }
  col[b1] |= m1;
  for (i = b1 + 1; i < b2; i++) col[i] = 0xff;
  col[b2] |= m2;
}

/* Column-range clear: pixels in [y1,y2] at column x are covered. */
void R_SkyRevealCoverCol(int x, int y1, int y2)
{
  uint8_t *col;
  int b1, b2, i;
  uint8_t m1, m2;
  if (!sky_reveal)
    return;
  col = sky_reveal + (size_t)x * SKY_REVEAL_STRIDE;
  if (y1 < sky_row_min) y1 = sky_row_min;
  if (y2 > sky_row_max) y2 = sky_row_max;
  if (y2 < y1)
    return;
  b1 = y1 >> 3; b2 = y2 >> 3;
  m1 = (uint8_t)(0xff << (y1 & 7));
  m2 = (uint8_t)(0xff >> (7 - (y2 & 7)));
  if (b1 == b2) { col[b1] &= (uint8_t)~(m1 & m2); return; }
  col[b1] &= (uint8_t)~m1;
  for (i = b1 + 1; i < b2; i++) col[i] = 0;
  col[b2] &= (uint8_t)~m2;
}

/* Build the reveal mask from the visplanes left by the plane pass. */
void R_SkyRevealBuild(void)
{
  int i, x;
  visplane_t *pl;
  if (!sky_reveal)
    sky_reveal = (uint8_t *)malloc((size_t)MAX_SCREENWIDTH * SKY_REVEAL_STRIDE);
  if (!sky_reveal)
  {
    sky_reveal_active = 0;
    sky_row_min = viewheight;
    sky_row_max = -1;
    return;
  }
  memset(sky_reveal, 0, (size_t)viewwidth * SKY_REVEAL_STRIDE);
  sky_row_min = viewheight; sky_row_max = -1;
  /* pass 1: union of the skipped windows -- sky plane spans (when the
   * default skybox is active, or the sector has one) and stacked-sector portal plane spans */
  for (i = 0; i < MAXVISPLANES; i++)
    for (pl = visplanes[i]; pl; pl = pl->next)
    {
      int is_sky = (pl->picnum == skyflatnum || (pl->picnum & PL_SKYFLAT));
      if (!((is_sky && (skyview.active || pl->skybox >= 0)) || pl->portal))
        continue;
      for (x = pl->minx; x <= pl->maxx; x++)
      {
        int t = (int)pl->top[x], b = (int)pl->bottom[x];
        if (t == -1 || t > b)
          continue;
        if (t < 0) t = 0;
        if (b >= viewheight) b = viewheight - 1;
        if (b < t) continue;
        R_SkyRevealSetCol(x, t, b);
        if (t < sky_row_min) sky_row_min = t;
        if (b > sky_row_max) sky_row_max = b;
      }
    }
  if (sky_row_max < sky_row_min)
    return;   /* no sky this frame */
  /* pass 2: every other plane's spans cover (draw order: windows lose) */
  for (i = 0; i < MAXVISPLANES; i++)
    for (pl = visplanes[i]; pl; pl = pl->next)
    {
      int is_sky = (pl->picnum == skyflatnum || (pl->picnum & PL_SKYFLAT));
      if ((is_sky && (skyview.active || pl->skybox >= 0)) || pl->portal)
        continue;
      for (x = pl->minx; x <= pl->maxx; x++)
      {
        int t = (int)pl->top[x], b = (int)pl->bottom[x];
        if (t == -1 || t > b)
          continue;
        R_SkyRevealCoverCol(x, t, b);
      }
    }
}


/* ------------------------------------------------------------------------
 * Visual line portal claims.
 *
 * A portal line's wall columns are claimed during the seg pass rather than
 * from a visplane, so they get their own per-column record: which portal
 * owns the column and the wall's row range there.  One portal per column is
 * enough -- portal walls are solid, so a nearer one has already clipped a
 * farther one out of the column by the time either is drawn.
 *
 * The rows also join the sky reveal mask, which is what lets sprites and
 * mid textures drawn afterwards cover portal pixels: they clear their own
 * spans from the mask, and the composite writes only what survives.
 * -------------------------------------------------------------------- */
static short lp_top[MAX_SCREENWIDTH];
static short lp_bot[MAX_SCREENWIDTH];
static int   lp_id[MAX_SCREENWIDTH];
int          lp_any;

void R_LinePortalClearClaims(void)
{
  int x;
  for (x = 0; x < viewwidth; x++)
  {
    lp_id[x]  = -1;
    lp_top[x] = 1;
    lp_bot[x] = 0;
  }
  lp_any = 0;
}

void R_LinePortalClaim(int x, int y1, int y2, int portal)
{
  if ((unsigned)x >= (unsigned)viewwidth)
    return;
  if (y1 < 0) y1 = 0;
  if (y2 >= viewheight) y2 = viewheight - 1;
  if (y2 < y1)
    return;
  lp_id[x]  = portal;
  lp_top[x] = (short)y1;
  lp_bot[x] = (short)y2;
  lp_any    = 1;
}

/* Add the claims to the reveal mask, after the plane-driven build has
 * cleared and filled it. */
void R_LinePortalReveal(void)
{
  int x;
  if (!lp_any)
    return;
  for (x = 0; x < viewwidth; x++)
  {
    if (lp_id[x] < 0 || lp_bot[x] < lp_top[x])
      continue;
    R_SkyRevealSetCol(x, lp_top[x], lp_bot[x]);
    if (lp_top[x] < sky_row_min) sky_row_min = lp_top[x];
    if (lp_bot[x] > sky_row_max) sky_row_max = lp_bot[x];
  }
}

/* Per-column extents of one portal's claim; nonzero if it has any. */
int R_LinePortalSpan(int portal, short *out_top, short *out_bot)
{
  int x, any = 0;
  for (x = 0; x < viewwidth; x++)
    if (lp_id[x] == portal && lp_bot[x] >= lp_top[x])
    {
      out_top[x] = lp_top[x];
      out_bot[x] = lp_bot[x];
      any = 1;
    }
    else
    {
      out_top[x] = 1;
      out_bot[x] = 0;
    }
  return any;
}

/* The distinct portals claimed this frame. */
int R_LinePortalIds(int *out_ids, int maxids)
{
  int x, i, n = 0;
  if (!lp_any)
    return 0;
  for (x = 0; x < viewwidth && n < maxids; x++)
  {
    if (lp_id[x] < 0)
      continue;
    for (i = 0; i < n; i++)
      if (out_ids[i] == lp_id[x])
        break;
    if (i == n)
      out_ids[n++] = lp_id[x];
  }
  return n;
}

/* Per-column extents of revealed sky, for sealing the skybox scene render;
 * returns nonzero when any pixel is revealed. */
int R_SkyRevealExtents(short *out_top, short *out_bot)
{
  int x, any = 0;
  if (!sky_reveal)
    return 0;
  for (x = 0; x < viewwidth; x++)
  {
    const uint8_t *col = sky_reveal + (size_t)x * SKY_REVEAL_STRIDE;
    int nb = (viewheight + 7) >> 3, i, t = -1, b = -1;
    for (i = 0; i < nb; i++)
      if (col[i]) { int bit = 0; while (!(col[i] & (1 << bit))) bit++; t = i * 8 + bit; break; }
    if (t >= 0)
      for (i = nb - 1; i >= 0; i--)
        if (col[i]) { int bit = 7; while (!(col[i] & (1 << bit))) bit--; b = i * 8 + bit; break; }
    if (t >= 0 && b >= t) { out_top[x] = (short)t; out_bot[x] = (short)b; any = 1; }
    else { out_top[x] = 1; out_bot[x] = 0; }
  }
  return any;
}

/* Free the visplanes, the lazily allocated reveal mask and worker plane
 * scratches.
 * Called from R_Deinit so a session that used skyboxes or threaded plane
 * rendering hands the memory back at teardown. */
void R_PlaneBuffersFree(void)
{
  int i;
  for (i = 0; i < MAXVISPLANES; i++)
  {
    *freehead    = visplanes[i];
    visplanes[i] = NULL;
    while (*freehead)
      freehead = &(*freehead)->next;
  }
  while (freetail)
  {
    visplane_t *next = freetail->next;
    free(freetail);
    freetail = next;
  }
  freehead   = &freetail;
  floorplane = ceilingplane = waterplane = NULL;
  free(sky_reveal);
  sky_reveal = NULL;
  for (i = 0; i < PLANE_MAX_SLICES - 1; i++)
  {
    free(plane_scratch_mt[i]);
    plane_scratch_mt[i] = NULL;
  }
}

int R_SkyRevealTest(int x, int y)
{
  if (!sky_reveal)
    return 0;
  return sky_reveal[(size_t)x * SKY_REVEAL_STRIDE + (y >> 3)] & (1 << (y & 7));
}

int R_CollectSkyboxSpan(int sbidx, short *out_top, short *out_bot)
{
  int x, any = 0, i;
  visplane_t *pl;
  for (x = 0; x < viewwidth; x++) { out_top[x] = 32767; out_bot[x] = -1; }
  for (i = 0; i < MAXVISPLANES; i++)
    for (pl = visplanes[i]; pl; pl = pl->next)
    {
      if (!pl->modified || pl->skybox != sbidx)
        continue;
      if (!(pl->picnum == skyflatnum || (pl->picnum & PL_SKYFLAT)))
        continue;
      for (x = pl->minx; x <= pl->maxx; x++)
      {
        int t = (int)pl->top[x];
        int b = (int)pl->bottom[x];
        /* top[x] == -1 (0xffffffff fill) is the "no span" sentinel, exactly
         * as the sky column draw tests it; skip those columns. */
        if (t == -1 || t > b)
          continue;
        if (t < out_top[x]) out_top[x] = (short)t;
        if (b > out_bot[x]) out_bot[x] = (short)b;
        any = 1;
      }
    }
  return any;
}

/* Collect the distinct stacked-sector portal ids present this frame (up to
 * maxids), and the merged column spans of one id -- the portal-pass
 * mirrors of the tagged-skybox collectors. */
int R_CollectPortalIds(int *out_ids, int maxids)
{
  int i, n = 0;
  visplane_t *pl;
  for (i = 0; i < MAXVISPLANES; i++)
    for (pl = visplanes[i]; pl; pl = pl->next)
    {
      int k;
      if (!pl->modified || !pl->portal)
        continue;
      for (k = 0; k < n; k++)
        if (out_ids[k] == pl->portal)
          break;
      if (k == n && n < maxids)
        out_ids[n++] = pl->portal;
    }
  return n;
}

int R_CollectPortalSpan(int portal, short *out_top, short *out_bot)
{
  int x, any = 0, i;
  visplane_t *pl;
  for (x = 0; x < viewwidth; x++) { out_top[x] = 32767; out_bot[x] = -1; }
  for (i = 0; i < MAXVISPLANES; i++)
    for (pl = visplanes[i]; pl; pl = pl->next)
    {
      if (!pl->modified || pl->portal != portal)
        continue;
      for (x = pl->minx; x <= pl->maxx; x++)
      {
        int t = (int)pl->top[x];
        int b = (int)pl->bottom[x];
        if (t == -1 || t > b)
          continue;
        if (t < out_top[x]) out_top[x] = (short)t;
        if (b > out_bot[x]) out_bot[x] = (short)b;
        any = 1;
      }
    }
  return any;
}

/* Emit every sky visplane's columns into the wall draw-record list.  Called
 * after the BSP walk and before R_DrawCmdReplay, so walls and sky are
 * rasterised by a single dispatch: giving sky its own replay cost a third
 * wake-and-join every frame, which at eight threads was enough to make eight
 * slower than four. */
void R_DrawPlanesEmitSky (void)
{
  int i;
  visplane_t *pl;

  if (R_GetRenderThreads() <= 1)
    return;

  span_recording      = 1;   /* routes R_SkyEmit to the record list */
  plane_pass_sky_only = 1;
  for (i=0;i<MAXVISPLANES;i++)
     for (pl=visplanes[i]; pl; pl=pl->next)
        if (!pl->translucent)
           R_DoDrawPlane(pl);
  plane_pass_sky_only = 0;
  span_recording      = 0;
}

void R_DrawPlanes (void)
{
  int i;
  visplane_t *pl;
  int nthreads = R_GetRenderThreads();

  if (nthreads > 1)
  {
    plane_pass_skip_sky = 1;   /* already emitted with the walls */
    span_count      = 0;
    span_lock_count = 0;
    span_total_px   = 0;
    memset(span_row_px, 0, (size_t)viewheight * sizeof(span_row_px[0]));
    span_recording  = 1;
  }

  /* Opaque planes first, then translucent 3D-floor water surfaces, so the
   * water blends over the floor (and submerged walls) already in the
   * framebuffer rather than over stale pixels. */
  for (i=0;i<MAXVISPLANES;i++)
     for (pl=visplanes[i]; pl; pl=pl->next)
        if (!pl->translucent)
           R_DoDrawPlane(pl);

  if (span_recording)
  {
    int nslices;

    /* Generation is done; from here the recorded spans are pure data. */
    span_recording = 0;
    nslices = R_PlaneBuildSlices(nthreads);
    R_PlaneOrderSpans(nslices);

    if (nslices > 1 && R_RenderMTEnsure(nthreads - 1))
    {
      R_RenderMTRun(R_PlaneSliceFill, plane_slices,
                  sizeof(plane_slices[0]), nslices - 1);
      R_PlaneSliceFill(&plane_slices[nslices - 1]);
      R_RenderMTWait();
    }
    else
    {
      int k;
      for (k = 0; k < nslices; k++)
        R_PlaneSliceFill(&plane_slices[k]);
    }

    for (i = 0; i < span_lock_count; i++)
      W_UnlockLumpBytes(span_locks[i]);
    span_lock_count = 0;
    span_count      = 0;
    plane_pass_skip_sky = 0;
  }

  for (i=0;i<MAXVISPLANES;i++)
     for (pl=visplanes[i]; pl; pl=pl->next)
        if (pl->translucent)
           R_DoDrawPlane(pl);
}
