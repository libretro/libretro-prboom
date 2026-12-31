/* p_sectorportal.c: stacked-sector "look only" portals.  See header. */

#include "doomstat.h"
#include "r_state.h"
#include "r_defs.h"
#include "r_main.h"
#include "lprintf.h"
#include "p_sectorportal.h"
#include "hexen/p_spec_hexen.h"
#include "map_format.h"

secportal_t *floorportals   = NULL;
secportal_t *ceilingportals = NULL;
int sector_portals_active   = 0;

/* SkyCamCompat cameras, recorded at thing-spawn time and matched to
 * Sector_SetPortal type-2 lines by the sector they stand in. */
typedef struct
{
  fixed_t x, y, z;
  angle_t angle;
  int     secnum;
} skycam_t;

static skycam_t *skycams;
static int       numskycams, skycamalloc;

void P_AddSkyCam(fixed_t x, fixed_t y, fixed_t z, angle_t angle, int secnum)
{
  if (numskycams == skycamalloc)
  {
    int na = skycamalloc ? skycamalloc * 2 : 8;
    skycam_t *g = (skycam_t *)realloc(skycams, (size_t)na * sizeof(*g));
    if (!g)
      return;
    skycams = g;
    skycamalloc = na;
  }
  skycams[numskycams].x      = x;
  skycams[numskycams].y      = y;
  skycams[numskycams].z      = z;
  skycams[numskycams].angle  = angle;
  skycams[numskycams].secnum = secnum;
  numskycams++;
}

/* pending stack points recorded during thing-load */
typedef struct {
  int     upper;        /* 1 = UpperStackLookOnly (9077), 0 = Lower (9078) */
  int     tid;
  fixed_t x, y;
  int     alpha;
} stackpt_t;

static stackpt_t *points    = NULL;
static int        numpoints = 0;
static int        pointalloc = 0;

void P_ClearSectorPortals(void)
{
  sector_portals_active = 0;
  free(skycams);
  skycams = NULL;
  numskycams = skycamalloc = 0;
  free(floorportals);   floorportals = NULL;
  free(ceilingportals); ceilingportals = NULL;
  free(points);         points = NULL; numpoints = 0; pointalloc = 0;
}

void P_AddStackPoint(int upper, int tid, fixed_t x, fixed_t y, int alpha)
{
  if (numpoints == pointalloc)
  {
    int na = pointalloc ? pointalloc * 2 : 32;
    stackpt_t *g = (stackpt_t *)realloc(points, (size_t)na * sizeof(*g));
    if (!g) return;
    points = g; pointalloc = na;
  }
  points[numpoints].upper = upper;
  points[numpoints].tid   = tid;
  points[numpoints].x     = x;
  points[numpoints].y     = y;
  points[numpoints].alpha = alpha;
  numpoints++;
}


/* The next sector after s a portal line is for: those of the tag, or with
 * none its own.  -1 is before the first, and after the last. */
static int P_NextTarget(const line_t *ln, int tag, int s)
{
  if (tag)
    return P_FindSectorFromTag(tag, s);
  return s < 0 && ln->frontsector ? (int)(ln->frontsector - sectors) : -1;
}

/* ---------------------------------------------------------------------------
 * Sector_SetPortal (line special 57), type 0: normal view portal
 *
 * The non-deprecated way to author the same look-only windows.  Two lines
 * carry the special with matching (tag, type, plane) and differing misc:
 * misc=0 marks the line in the sector where the portal is SEEN, misc=1 the
 * line in the sector that is VIEWED.  Every sector tagged with `tag` shows
 * the view sector's contents on the selected plane, translated by the offset
 * between the two lines' first vertices -- the same displacement the stack
 * things express with their anchor positions.
 *
 * Only the view-portal type is handled; copied (1), skybox (2), plane (3),
 * horizon (4) and line (5..) portals are left inert as before, and only the
 * static, map-load form is resolved (no ACS activation).
 * ------------------------------------------------------------------------ */

static void P_SpawnLinePortals(int *pairs)
{
  int i, n, count = 0;
  int *with = NULL;                      /* the lines with this special */

  EACH_SPECIAL_LINE(n, i)
    count += lines[i].special == 57;
  if (!count || !(with = malloc(count * sizeof(*with))))
    return;
  count = 0;
  EACH_SPECIAL_LINE(n, i)
    if (lines[i].special == 57)
      with[count++] = i;

  for (n = 0; n < count; n++)
  {
    const line_t *seen = &lines[with[n]];
    const line_t *view = NULL;
    fixed_t dx, dy, dz;
    int plane, alpha, tag, j, s;

    if (seen->args[1] != 0 || seen->args[3] != 0)
      continue;                          /* not a "seen" view-portal line */

    /* its partner: same tag/type/plane, misc = 1 */
    for (j = 0; j < count; j++)
    {
      const line_t *ln = &lines[with[j]];
      if (j == n)
        continue;
      if (ln->args[0] == seen->args[0] && ln->args[1] == 0 &&
          ln->args[2] == seen->args[2] && ln->args[3] == 1)
      {
        view = ln;
        break;
      }
    }
    if (!view || !view->frontsector)
      continue;

    tag   = seen->args[0];
    plane = seen->args[2];
    alpha = seen->args[4];
    if (alpha >= 255)
      continue;                          /* fully opaque flat: no window */

    /* displacement between the two lines' reference vertices, plus the
     * height step between the two sectors' matching planes */
    dx = WRAP_SUB(view->v1->x, seen->v1->x);
    dy = WRAP_SUB(view->v1->y, seen->v1->y);

    /* Sector search by the special's own tag argument (Hexen lines keep the
     * editor id separate from args[0]). */
    for (s = -1; (s = P_NextTarget(seen, tag, s)) >= 0; )
    {
      const sector_t *sec = &sectors[s];
      if (plane == 0 || plane == 2)      /* floor window: looking down, the
                                          * seen floor meets the viewed
                                          * sector's ceiling */
      {
        dz = WRAP_SUB(view->frontsector->ceilingheight, sec->floorheight);
        floorportals[s].active = 1;
        floorportals[s].dx = dx;
        floorportals[s].dy = dy;
        floorportals[s].dz = dz;
        floorportals[s].alpha = alpha;
        (*pairs)++;
      }
      if (plane == 1 || plane == 2)      /* ceiling window: looking up, the
                                          * seen ceiling meets the viewed
                                          * sector's floor */
      {
        dz = WRAP_SUB(view->frontsector->floorheight, sec->ceilingheight);
        ceilingportals[s].active = 1;
        ceilingportals[s].dx = dx;
        ceilingportals[s].dy = dy;
        ceilingportals[s].dz = dz;
        ceilingportals[s].alpha = alpha;
        (*pairs)++;
      }
    }
  }
  free(with);
}



/* Sector_SetPortal type 2: skybox portal.
 *
 * "The linedef's front sector is the skybox and must contain a SkyCamCompat
 * object.  The sky from this skybox will be visible on the concerned plane
 * of all tagged sectors; even if the sky flat is not used."  So unlike the
 * SkyViewpoint/SkyPicker path -- which only reaches planes that carry the
 * sky flat -- this turns an ordinary floor or ceiling into a window onto
 * the skybox scene.  The camera is absolute rather than a displacement,
 * which is the one thing the descriptor has to carry differently. */
static void P_SpawnSkyboxPortals(int *pairs)
{
  int i, n;
  EACH_SPECIAL_LINE(n, i)
  {
    const line_t *ln = &lines[i];
    const skycam_t *cam = NULL;
    int tag, plane, alpha, s, k, fsec;

    if (ln->special != 57 || ln->args[1] != 2 || !ln->frontsector)
      continue;

    fsec = (int)(ln->frontsector - sectors);
    for (k = 0; k < numskycams; k++)
      if (skycams[k].secnum == fsec)
      {
        cam = &skycams[k];
        break;
      }
    if (!cam)
      continue;                          /* no SkyCamCompat in that sector */

    tag   = ln->args[0];
    plane = ln->args[2];
    alpha = ln->args[4];
    if (alpha >= 255)
      continue;

    for (s = -1; (s = P_NextTarget(ln, tag, s)) >= 0; )
    {
      if (s == fsec)
        continue;                        /* the skybox never looks at itself */
      if (plane == 0 || plane == 2)
      {
        floorportals[s].active   = 1;
        floorportals[s].absolute = 1;
        floorportals[s].angle    = cam->angle;
        floorportals[s].dx       = cam->x;
        floorportals[s].dy       = cam->y;
        floorportals[s].dz       = cam->z;
        floorportals[s].alpha    = alpha;
        (*pairs)++;
      }
      if (plane == 1 || plane == 2)
      {
        ceilingportals[s].active   = 1;
        ceilingportals[s].absolute = 1;
        ceilingportals[s].angle    = cam->angle;
        ceilingportals[s].dx       = cam->x;
        ceilingportals[s].dy       = cam->y;
        ceilingportals[s].dz       = cam->z;
        ceilingportals[s].alpha    = alpha;
        (*pairs)++;
      }
    }
  }
}



/* Eternity's classic-format portal line types.
 *
 * Doom-format maps built for Eternity carry these numbered specials instead
 * of Sector_SetPortal, with the sector tag in the linedef's tag field.  The
 * GZDoom wiki lists the exact conversions; the ones whose target types this
 * core renders are translated here into the same (tag, type, plane, misc,
 * opacity) arguments the Hexen/UDMF path uses, so an Eternity map gets the
 * same windows without the resolvers below needing to know about it.
 *
 * The anchored types (295-299, 344-347) convert to view portals whose
 * partner line is found by the same misc 0/1 pairing, and the skybox types
 * (290-292) to skybox portals; the line-transfer type (289) and the
 * interactive variants (358+) target features this core does not render and
 * are left alone. */
static void P_TranslateEternityPortalLines(void)
{
  static const struct { short special; short type, plane, misc; } conv[] =
  {
    { 283, 3, 1, 0 },   /* Portal_PlaneCeiling          */
    { 284, 3, 0, 0 },   /* Portal_PlaneFloor            */
    { 285, 3, 2, 0 },   /* Portal_PlaneFloorCeiling     */
    { 286, 4, 1, 0 },   /* Portal_HorizonCeiling        */
    { 287, 4, 0, 0 },   /* Portal_HorizonFloor          */
    { 288, 4, 2, 0 },   /* Portal_HorizonFloorCeiling   */
    { 290, 2, 1, 1 },   /* Portal_SkyboxCeiling         */
    { 291, 2, 0, 1 },   /* Portal_SkyboxFloor           */
    { 292, 2, 2, 1 },   /* Portal_SkyboxFloorCeiling    */
    { 295, 0, 1, 1 },   /* Portal_AnchoredCeiling       */
    { 296, 0, 0, 1 },   /* Portal_AnchoredFloor         */
    { 297, 0, 2, 1 },   /* Portal_AnchoredFloorCeiling  */
    { 298, 0, 1, 0 },   /* Portal_AnchorLine            */
    { 299, 0, 0, 0 },   /* Portal_AnchorLineFloor       */
    { 344, 0, 1, 1 },   /* Portal_AnchoredCeiling (alt) */
    { 345, 0, 0, 1 },   /* Portal_AnchoredFloor   (alt) */
    { 346, 0, 1, 0 },   /* Portal_AnchorLine      (alt) */
    { 347, 0, 0, 0 }    /* Portal_AnchorLineFloor (alt) */
  };
  int i, k, at, n = (int)(sizeof(conv) / sizeof(conv[0]));

  if (map_format.hexen)
    return;                              /* args come from the map already */

  EACH_SPECIAL_LINE(at, i)
  {
    line_t *ln = &lines[i];
    if (ln->special < 283 || ln->special > 347)
      continue;
    for (k = 0; k < n; k++)
      if (ln->special == conv[k].special)
      {
        ln->args[0] = ln->tag;
        ln->args[1] = conv[k].type;
        ln->args[2] = conv[k].plane;
        ln->args[3] = conv[k].misc;
        ln->args[4] = 0;
        ln->special = 57;
        break;
      }
  }
}

/* Sector_SetPortal types 3 and 4: planes rendered into infinity.
 *
 * Type 4 (horizon) uses the source sector's plane heights as they are: the
 * classic ocean or desert horizon.  Type 3 (fixed plane) measures those
 * heights from the camera instead -- per Eternity, whose Portal_Plane*
 * specials map here, "if the special line front sector has a ceiling height
 * of 64, the plane will always render at 64 units above the camera height"
 * -- and anchors the flat's texture to the camera, so the surface is
 * identical from anywhere in the level. */
static void P_SpawnHorizonPortals(int *pairs)
{
  int i, n;
  EACH_SPECIAL_LINE(n, i)
  {
    const line_t *ln = &lines[i];
    int tag, plane, alpha, s, fsec, fixedplane;

    if (ln->special != 57 || !ln->frontsector)
      continue;
    if (ln->args[1] != 3 && ln->args[1] != 4)
      continue;
    fixedplane = (ln->args[1] == 3);

    fsec  = (int)(ln->frontsector - sectors);
    tag   = ln->args[0];
    plane = ln->args[2];
    alpha = ln->args[4];
    if (alpha >= 255)
      continue;

    for (s = -1; (s = P_NextTarget(ln, tag, s)) >= 0; )
    {
      if (s == fsec)
        continue;
      if (plane == 0 || plane == 2)
      {
        floorportals[s].active  = 1;
        floorportals[s].horizon = 1;
        floorportals[s].hfixed  = fixedplane;
        floorportals[s].hsec    = fsec;
        floorportals[s].alpha   = alpha;
        (*pairs)++;
      }
      if (plane == 1 || plane == 2)
      {
        ceilingportals[s].active  = 1;
        ceilingportals[s].horizon = 1;
        ceilingportals[s].hfixed  = fixedplane;
        ceilingportals[s].hsec    = fsec;
        ceilingportals[s].alpha   = alpha;
        (*pairs)++;
      }
    }
  }
}

/* Sector_SetPortal type 1: copied portal.
 *
 * "Copies the given portal to all sectors tagged with 'tag' or the line's
 * front sector if 'tag' is 0.  Use this for sectors which need to have a
 * different tag, such as a lift, yet should share the portal."  misc names
 * the tag of the portal to copy; plane selects floor (0), ceiling (1), both
 * (2), or -- for this type only -- 3, meaning copy whichever plane the
 * source carries.
 *
 * Runs after the view-portal pass so the descriptors it copies exist. */
static void P_CopyLinePortals(int *pairs)
{
  int i, n;
  EACH_SPECIAL_LINE(n, i)
  {
    const line_t *ln = &lines[i];
    const secportal_t *srcf = NULL, *srcc = NULL;
    int tag, srctag, plane, s;

    if (ln->special != 57 || ln->args[1] != 1)
      continue;

    tag    = ln->args[0];
    plane  = ln->args[2];
    srctag = ln->args[3];

    /* the portal being copied: the first tagged sector that carries one on
     * a plane this copy wants */
    for (s = -1; (s = P_FindSectorFromTag(srctag, s)) >= 0; )
    {
      if (!srcf && (plane == 0 || plane == 2 || plane == 3) &&
          floorportals[s].active)
        srcf = &floorportals[s];
      if (!srcc && (plane == 1 || plane == 2 || plane == 3) &&
          ceilingportals[s].active)
        srcc = &ceilingportals[s];
    }
    if (!srcf && !srcc)
      continue;                          /* nothing to copy */

    for (s = -1; (s = P_NextTarget(ln, tag, s)) >= 0; )
    {
      /* a sector may not copy onto itself, and the source sectors keep
       * their own descriptors */
      if (sectors[s].tag == srctag)
        continue;
      if (srcf && !floorportals[s].active)
      {
        floorportals[s] = *srcf;
        (*pairs)++;
      }
      if (srcc && !ceilingportals[s].active)
      {
        ceilingportals[s] = *srcc;
        (*pairs)++;
      }
    }
  }
}

void P_SpawnSectorPortals(void)
{
  int i, j, pairs = 0;

  if (numsectors <= 0)
    return;

  floorportals   = (secportal_t *)calloc((size_t)numsectors, sizeof(secportal_t));
  ceilingportals = (secportal_t *)calloc((size_t)numsectors, sizeof(secportal_t));
  if (!floorportals || !ceilingportals)
    return;

  /* line-special portals need no stack things, so they resolve regardless */
  if (!numpoints)
  {
    P_TranslateEternityPortalLines();
    P_SpawnLinePortals(&pairs);
    P_SpawnSkyboxPortals(&pairs);
    P_SpawnHorizonPortals(&pairs);
    P_CopyLinePortals(&pairs);
    sector_portals_active = pairs > 0;
    if (pairs)
      lprintf(LO_INFO, "P_SpawnSectorPortals: %d sector portal window(s)\n",
              pairs);
    return;
  }

  /* A shared tid links a whole stacked window that may span many sectors,
   * but the displacement between the two rooms is a single constant for the
   * tid.  Derive that constant once per tid from the lowest-positioned
   * upper/lower of that tid (sorting both the same way makes them
   * correspond).  It is across only, as in ZDoom: the two rooms are at
   * their own heights, one under the other.  Then:
   *   - every Upper-anchor sector gets a ceiling portal (looks up) with
   *     offset (lower - upper);
   *   - every Lower-anchor sector gets a floor portal (looks down) with
   *     offset (upper - lower).
   * Anchors with no partner of the opposite kind are skipped. */
  for (i = 0; i < numpoints; i++)
  {
    fixed_t ux, uy, lx, ly, dx, dy;
    int tid = points[i].tid;
    int have_u = 0, have_l = 0;

    /* process each tid once (when we hit its first occurrence) */
    for (j = 0; j < i; j++)
      if (points[j].tid == tid)
        break;
    if (j < i)
      continue;                          /* tid already handled */

    /* pick the lowest-x,y upper and lower of this tid as the corresponding
     * reference pair (both lists ordered identically => same window cell) */
    ux = uy = lx = ly = 0;
    for (j = 0; j < numpoints; j++)
    {
      if (points[j].tid != tid)
        continue;
      if (points[j].upper)
      {
        if (!have_u || points[j].x < ux ||
            (points[j].x == ux && points[j].y < uy))
        { ux = points[j].x; uy = points[j].y; }
        have_u = 1;
      }
      else
      {
        if (!have_l || points[j].x < lx ||
            (points[j].x == lx && points[j].y < ly))
        { lx = points[j].x; ly = points[j].y; }
        have_l = 1;
      }
    }
    if (!have_u || !have_l)
      continue;                          /* unpaired tid */


    dx = lx - ux; dy = ly - uy;

    /* assign every anchor sector of this tid */
    for (j = 0; j < numpoints; j++)
    {
      subsector_t *ss;
      sector_t *sec;
      if (points[j].tid != tid)
        continue;
      ss = R_PointInSubsector(points[j].x, points[j].y);
      if (!ss || !ss->sector)
        continue;
      sec = ss->sector;
      if (points[j].upper)
      {
        /* 9077: the physically UPPER room; its floor is the window,
         * looking down into the partner room (offset toward the 9078) */
        if (points[j].alpha >= 255)
          continue;                      /* fully opaque flat: no window */
        floorportals[sec - sectors].active = 1;
        floorportals[sec - sectors].dx = dx;
        floorportals[sec - sectors].dy = dy;
        floorportals[sec - sectors].dz = 0;
        floorportals[sec - sectors].alpha = points[j].alpha;
      }
      else
      {
        /* 9078: the LOWER room; its ceiling looks up into the 9077's room */
        if (points[j].alpha >= 255)
          continue;                      /* fully opaque flat: no window */
        ceilingportals[sec - sectors].active = 1;
        ceilingportals[sec - sectors].dx = -dx;
        ceilingportals[sec - sectors].dy = -dy;
        ceilingportals[sec - sectors].dz = 0;
        ceilingportals[sec - sectors].alpha = points[j].alpha;
      }
    }
    pairs++;
  }

  P_TranslateEternityPortalLines();
  P_SpawnLinePortals(&pairs);
  P_SpawnSkyboxPortals(&pairs);
  P_SpawnHorizonPortals(&pairs);
  P_CopyLinePortals(&pairs);

  sector_portals_active = pairs > 0;
  if (pairs)
    lprintf(LO_INFO, "P_SpawnSectorPortals: %d sector portal window(s)\n",
            pairs);
}
