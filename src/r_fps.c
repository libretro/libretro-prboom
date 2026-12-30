/* Emacs style mode select   -*- C++ -*-
 *-----------------------------------------------------------------------------
 *
 *
 *  PrBoom: a Doom port merged with LxDoom and LSDLDoom
 *  based on BOOM, a modified and improved DOOM engine
 *  Copyright (C) 1999 by
 *  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
 *  Copyright (C) 1999-2000 by
 *  Jess Haas, Nicolas Kalkhof, Colin Phipps, Florian Schulze, Andrey Budko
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
 *      Uncapped framerate stuff
 *
 *---------------------------------------------------------------------
 */

#include "doomstat.h"
#include "m_random.h"
#include "heretic/p_action.h"
#include "r_defs.h"
#include "r_state.h"
#include "p_spec.h"
#include "p_tick.h"
#include "hexen/p_spec_hexen.h"
#include "hexen/po_man.h"
#include "r_demo.h"
#include "r_fps.h"

int movement_smooth = FALSE;

typedef enum
{
  INTERP_SectorFloor,
  INTERP_SectorCeiling,
  INTERP_Vertex,
  INTERP_WallPanning,
  INTERP_FloorPanning,
  INTERP_CeilingPanning,
  INTERP_SectorLight
} interpolation_type_e;

typedef struct
{
  interpolation_type_e type;
  void *address;
} interpolation_t;

static int numinterpolations = 0;

tic_vars_t tic_vars;

static void R_DoAnInterpolation (int i, fixed_t smoothratio);
void R_ResetViewInterpolation ();

static dbool   NoInterpolateView;
static dbool   didInterp;

static interpolation_t *curipos;
typedef fixed_t fixed2_t[2];
static fixed2_t *oldipos;
static fixed2_t *bakipos;
/* Where in the list something is: interp_head[interp_slot()] and on by
 * interp_next, -1 at the end.  A level may have thousands of movers, and the
 * list is asked for each of them as one more starts. */
static int *interp_head, *interp_next;


void R_InterpolateView (player_t *player)
{

  static mobj_t *oviewer;
  fixed_t frac;
  fixed_t eye_z      = player->viewz;
  fixed_t prev_z     = player->prev_viewz;
  angle_t prev_angle = player->prev_viewangle;
  angle_t prev_pitch = player->prev_viewpitch;

  dbool   NoInterpolate = paused || (menuactive && !demoplayback);

  viewplayer = player;

  /* ACS ChangeCamera: when a camera actor is active the view follows it
   * instead of the player's body.  A camera mobj has no player viewheight,
   * so the eye sits at the actor's own z.  Interpolate from its previous
   * position like any other viewer; a change of viewer resets the lerp. */
  if (zacs_view_camera)
  {
    mobj_t *cam = zacs_view_camera;
    if (cam != oviewer || NoInterpolate)
    {
      R_ResetViewInterpolation();
      oviewer = cam;
    }
    frac = NoInterpolate ? FRACUNIT : tic_vars.frac;
    if (movement_smooth)
    {
      viewx = cam->PrevX + FixedMul(frac, cam->x - cam->PrevX);
      viewy = cam->PrevY + FixedMul(frac, cam->y - cam->PrevY);
      viewz = cam->PrevZ + FixedMul(frac, cam->z - cam->PrevZ);
      viewangle = cam->angle + viewangleoffset;
      viewpitch = cam->pitch + viewpitchoffset;
    }
    else
    {
      viewx = cam->x;
      viewy = cam->y;
      viewz = cam->z;
      viewangle = cam->angle + viewangleoffset;
      viewpitch = cam->pitch + viewpitchoffset;
    }
    return;
  }

  if (player->mo != oviewer || NoInterpolate)
  {
    R_ResetViewInterpolation();
    oviewer = player->mo;
  }

  if (NoInterpolate)
    frac = FRACUNIT;
  else
    frac = tic_vars.frac;

  /* A player who has not had a tic yet has no viewz (0, or 1 from
   * P_SetupLevel), and the last level's angle to turn from: the eye is
   * where the first tic puts it. */
  if (eye_z == 0 || eye_z == 1)
  {
    eye_z      = prev_z = player->mo->z + player->viewheight;
    prev_angle = R_SmoothPlaying_Get(player->mo->angle);
    prev_pitch = player->mo->pitch;
  }

  if (movement_smooth)
  {
    viewx = player->mo->PrevX + FixedMul (frac, player->mo->x - player->mo->PrevX);
    viewy = player->mo->PrevY + FixedMul (frac, player->mo->y - player->mo->PrevY);
    viewz = prev_z + FixedMul (frac, eye_z - prev_z);

    viewangle = prev_angle + FixedMul (frac, R_SmoothPlaying_Get(player->mo->angle) - prev_angle) + viewangleoffset;
    viewpitch = prev_pitch + FixedMul (frac, player->mo->pitch - prev_pitch) + viewpitchoffset;
  }
  else
  {
    viewx = player->mo->x;
    viewy = player->mo->y;
    viewz = eye_z;

    viewangle = R_SmoothPlaying_Get(player->mo->angle) + viewangleoffset;
    viewpitch = R_SmoothPlaying_Get(player->mo->pitch) + viewpitchoffset;
  }

  /* Hexen earthquake: jitter the camera while a local quake is happening. */
  if (hexen && localQuakeHappening[displayplayer])
  {
    int intensity = localQuakeHappening[displayplayer];
    viewx += ((M_Random() % (intensity << 2)) - (intensity << 1)) * FRACUNIT;
    viewy += ((M_Random() % (intensity << 2)) - (intensity << 1)) * FRACUNIT;
  }
}

void R_ResetViewInterpolation ()
{
  NoInterpolateView = true;
}


/* How far the picture is from the last tic to the next: all of the way while
 * nothing moves, behind a menu or in a pause. */
fixed_t R_PictureFrac(void)
{
  return paused || (menuactive && !demoplayback) ? FRACUNIT : tic_vars.frac;
}

static void R_CopyInterpToOld (int i)
{
  switch (curipos[i].type)
  {
  case INTERP_SectorFloor:
    oldipos[i][0] = ((sector_t*)curipos[i].address)->floorheight;
    break;
  case INTERP_SectorCeiling:
    oldipos[i][0] = ((sector_t*)curipos[i].address)->ceilingheight;
    break;
  case INTERP_Vertex:
    oldipos[i][0] = ((vertex_t*)curipos[i].address)->x;
    oldipos[i][1] = ((vertex_t*)curipos[i].address)->y;
    break;
  case INTERP_WallPanning:
    oldipos[i][0] = ((side_t*)curipos[i].address)->rowoffset;
    oldipos[i][1] = ((side_t*)curipos[i].address)->textureoffset;
    break;
  case INTERP_FloorPanning:
    oldipos[i][0] = ((sector_t*)curipos[i].address)->floor_xoffs;
    oldipos[i][1] = ((sector_t*)curipos[i].address)->floor_yoffs;
    break;
  case INTERP_CeilingPanning:
    oldipos[i][0] = ((sector_t*)curipos[i].address)->ceiling_xoffs;
    oldipos[i][1] = ((sector_t*)curipos[i].address)->ceiling_yoffs;
    break;
  case INTERP_SectorLight:
    oldipos[i][0] = ((sector_t*)curipos[i].address)->lightlevel;
    break;
  }
}

static void R_CopyBakToInterp (int i)
{
  switch (curipos[i].type)
  {
  case INTERP_SectorFloor:
    ((sector_t*)curipos[i].address)->floorheight = bakipos[i][0];
    break;
  case INTERP_SectorCeiling:
    ((sector_t*)curipos[i].address)->ceilingheight = bakipos[i][0];
    break;
  case INTERP_Vertex:
    ((vertex_t*)curipos[i].address)->x = bakipos[i][0];
    ((vertex_t*)curipos[i].address)->y = bakipos[i][1];
    break;
  case INTERP_WallPanning:
    ((side_t*)curipos[i].address)->rowoffset = bakipos[i][0];
    ((side_t*)curipos[i].address)->textureoffset = bakipos[i][1];
    break;
  case INTERP_FloorPanning:
    ((sector_t*)curipos[i].address)->floor_xoffs = bakipos[i][0];
    ((sector_t*)curipos[i].address)->floor_yoffs = bakipos[i][1];
    break;
  case INTERP_CeilingPanning:
    ((sector_t*)curipos[i].address)->ceiling_xoffs = bakipos[i][0];
    ((sector_t*)curipos[i].address)->ceiling_yoffs = bakipos[i][1];
    break;
  case INTERP_SectorLight:
    ((sector_t*)curipos[i].address)->lightlevel = (short) bakipos[i][0];
    break;
  }
}

static void R_DoAnInterpolation (int i, fixed_t smoothratio)
{
  fixed_t pos;
  fixed_t *adr1 = NULL;
  fixed_t *adr2 = NULL;

  switch (curipos[i].type)
  {
  case INTERP_SectorFloor:
    adr1 = &((sector_t*)curipos[i].address)->floorheight;
    break;
  case INTERP_SectorCeiling:
    adr1 = &((sector_t*)curipos[i].address)->ceilingheight;
    break;
  case INTERP_Vertex:
    adr1 = &((vertex_t*)curipos[i].address)->x;
    adr2 = &((vertex_t*)curipos[i].address)->y;
    break;
  case INTERP_WallPanning:
    adr1 = &((side_t*)curipos[i].address)->rowoffset;
    adr2 = &((side_t*)curipos[i].address)->textureoffset;
    break;
  case INTERP_FloorPanning:
    adr1 = &((sector_t*)curipos[i].address)->floor_xoffs;
    adr2 = &((sector_t*)curipos[i].address)->floor_yoffs;
    break;
  case INTERP_CeilingPanning:
    adr1 = &((sector_t*)curipos[i].address)->ceiling_xoffs;
    adr2 = &((sector_t*)curipos[i].address)->ceiling_yoffs;
    break;

  case INTERP_SectorLight:
    {
      /* lightlevel is a short, so it cannot ride the fixed_t pointer
       * path above; lerp it in place with the same old/bak protocol */
      sector_t *sec = (sector_t *) curipos[i].address;
      fixed_t cur = sec->lightlevel;

      bakipos[i][0] = cur;
      sec->lightlevel =
        (short) (oldipos[i][0] + FixedMul(cur - oldipos[i][0], smoothratio));
      return;
    }

 default:
    return;
  }

  if (adr1)
  {
    pos = bakipos[i][0] = *adr1;
    *adr1 = WRAP_ADD(oldipos[i][0], FixedMul(WRAP_SUB(pos, oldipos[i][0]), smoothratio));
  }

  if (adr2)
  {
    pos = bakipos[i][1] = *adr2;
    *adr2 = WRAP_ADD(oldipos[i][1], FixedMul(WRAP_SUB(pos, oldipos[i][1]), smoothratio));
  }

}


void R_UpdateInterpolations()
{
  static dbool off;
  int i;
  if (!movement_smooth)
  {
    /* nothing is kept of what moves, and it is looked for again after */
    if (numinterpolations)
      R_StopAllInterpolations();
    off = TRUE;
    return;
  }
  if (off)
  {
    off = FALSE;
    P_ThinkersAreNew();
  }
  for (i = numinterpolations-1; i >= 0; --i)
    R_CopyInterpToOld (i);
}

int interpolations_max = 0;

/* Releases the interpolation slot arrays.  R_SetInterpolation only grows
 * them past the current capacity, so the mark is cleared with the
 * pointers. */
void R_InterpolationDeinit(void)
{
   free(oldipos);
   free(bakipos);
   free(curipos);
   free(interp_head);
   free(interp_next);
   interp_head        = NULL;
   interp_next        = NULL;
   oldipos            = NULL;
   bakipos            = NULL;
   curipos            = NULL;
   interpolations_max = 0;
   numinterpolations  = 0;
}

static unsigned interp_slot(interpolation_type_e type, const void *address)
{
  size_t at = (size_t)address >> 3;
  return (unsigned)((at ^ (at >> 11)) * 7u + (unsigned)type) & (unsigned)(interpolations_max - 1);
}

static int interp_find(interpolation_type_e type, const void *address)
{
  int i = interp_head[interp_slot(type, address)];
  while (i >= 0 && (curipos[i].address != address || curipos[i].type != type))
    i = interp_next[i];
  return i;
}

static void interp_link(int i)
{
  int *head = &interp_head[interp_slot(curipos[i].type, curipos[i].address)];
  interp_next[i] = *head;
  *head          = i;
}

static void interp_unlink(int i)
{
  int *at = &interp_head[interp_slot(curipos[i].type, curipos[i].address)];
  while (*at != i)
    at = &interp_next[*at];
  *at = interp_next[i];
}

static void R_SetInterpolation(interpolation_type_e type, void *posptr)
{
  int i;
  if (!movement_smooth)
    return;

  if (numinterpolations >= interpolations_max) {
    interpolations_max = interpolations_max ? interpolations_max * 2 : 256;

    oldipos = (fixed2_t*)realloc(oldipos, sizeof(*oldipos) * interpolations_max);
    bakipos = (fixed2_t*)realloc(bakipos, sizeof(*bakipos) * interpolations_max);
    curipos = (interpolation_t*)realloc(curipos, sizeof(*curipos) * interpolations_max);
    interp_head = (int*)realloc(interp_head, sizeof(*interp_head) * interpolations_max);
    interp_next = (int*)realloc(interp_next, sizeof(*interp_next) * interpolations_max);
    for (i = 0; i < interpolations_max; i++)
      interp_head[i] = -1;
    for (i = 0; i < numinterpolations; i++)
      interp_link(i);
  }

  if (interp_find(type, posptr) >= 0)
    return;

  curipos[numinterpolations].address = posptr;
  curipos[numinterpolations].type = type;
  R_CopyInterpToOld (numinterpolations);
  interp_link(numinterpolations);
  numinterpolations++;
}

static void R_StopInterpolation(interpolation_type_e type, void *posptr)
{
  int i;

  if (!movement_smooth)
    return;

  if (!numinterpolations || (i = interp_find(type, posptr)) < 0)
    return;
  interp_unlink(i);
  numinterpolations--;
  if (i == numinterpolations)
    return;
  /* the last one takes its place */
  interp_unlink(numinterpolations);
  oldipos[i][0] = oldipos[numinterpolations][0];
  oldipos[i][1] = oldipos[numinterpolations][1];
  bakipos[i][0] = bakipos[numinterpolations][0];
  bakipos[i][1] = bakipos[numinterpolations][1];
  curipos[i]    = curipos[numinterpolations];
  interp_link(i);
}

/* The movers being smoothed and where each was a tic ago, for a save
 * state.  A load sets the level up again, which empties this list, and
 * the frames up to the next tic would draw those movers unsmoothed.
 * Four words an entry: kind, index, the two old values; the index is
 * -1 for what cannot be named, which a load skips. */
int R_InterpolationsCount(void)
{
  return movement_smooth ? numinterpolations : 0;
}

void R_InterpolationGet(int i, int32_t *out)
{
  long idx = -1;

  switch (curipos[i].type)
  {
    case INTERP_SectorFloor:
    case INTERP_SectorCeiling:
    case INTERP_FloorPanning:
    case INTERP_CeilingPanning:
    case INTERP_SectorLight:
      idx = (long)((sector_t*)curipos[i].address - sectors);
      if (idx >= numsectors)
        idx = -1;
      break;
    case INTERP_Vertex:
      idx = (long)((vertex_t*)curipos[i].address - vertexes);
      if (idx >= numvertexes)
        idx = -1;
      break;
    case INTERP_WallPanning:
      idx = (long)((side_t*)curipos[i].address - sides);
      if (idx >= numsides)
        idx = -1;
      break;
  }
  out[0] = (int32_t)curipos[i].type;
  out[1] = idx < 0 ? -1 : (int32_t)idx;
  out[2] = oldipos[i][0];
  /* a height has no second value */
  out[3] = curipos[i].type == INTERP_SectorFloor || curipos[i].type == INTERP_SectorCeiling
    || curipos[i].type == INTERP_SectorLight ? 0 : oldipos[i][1];
}

void R_InterpolationPut(const int32_t *in)
{
  int   type = in[0], idx = in[1], was = numinterpolations;
  void *at   = NULL;

  if (!movement_smooth || idx < 0)
    return;
  switch (type)
  {
    case INTERP_SectorFloor:
    case INTERP_SectorCeiling:
    case INTERP_FloorPanning:
    case INTERP_CeilingPanning:
    case INTERP_SectorLight:
      if (idx < numsectors)
        at = &sectors[idx];
      break;
    case INTERP_Vertex:
      if (idx < numvertexes)
        at = &vertexes[idx];
      break;
    case INTERP_WallPanning:
      if (idx < numsides)
        at = &sides[idx];
      break;
  }
  if (!at)
    return;
  R_SetInterpolation((interpolation_type_e)type, at);
  if (numinterpolations > was)
  {
    oldipos[was][0] = in[2];
    oldipos[was][1] = in[3];
  }
}

side_t *R_NextMovingSide(int *at, int *skies)
{
  while (*at < numinterpolations)
  {
    const interpolation_t *in = &curipos[(*at)++];
    if (in->type == INTERP_WallPanning)
      return (side_t *)in->address;
    if (in->type == INTERP_CeilingPanning || in->type == INTERP_SectorLight)
      *skies = 1;
  }
  return NULL;
}

void R_StopAllInterpolations(void)
{
  int i;

  numinterpolations = 0;
  for (i = 0; i < interpolations_max; i++)
    interp_head[i] = -1;
}

void R_DoInterpolations(fixed_t smoothratio)
{
  int i;
  if (!movement_smooth)
    return;

  if (smoothratio == FRACUNIT)
  {
    didInterp = false;
    return;
  }

  didInterp = true;

  for (i = numinterpolations-1; i >= 0; --i)
  {
    R_DoAnInterpolation (i, smoothratio);
  }
}

void R_RestoreInterpolations()
{
  int i;

  if (!movement_smooth)
    return;

  if (didInterp)
  {
    didInterp = false;
    for (i = numinterpolations-1; i >= 0; --i)
    {
      R_CopyBakToInterp (i);
    }
  }
}

void R_ActivateSectorInterpolations()
{
  int i;
  sector_t     *sec;

  if (!movement_smooth)
    return;

  for (i=0, sec = sectors ; i<numsectors ; i++,sec++)
  {
    if (sec->floordata)
      R_SetInterpolation (INTERP_SectorFloor, sec);
    if (sec->ceilingdata)
      R_SetInterpolation (INTERP_SectorCeiling, sec);
  }
}

static void R_InterpolationGetData(thinker_t *th,
  interpolation_type_e *type1, interpolation_type_e *type2,
  void **posptr1, void **posptr2)
{
  *posptr1 = NULL;
  *posptr2 = NULL;

  if (th->function.arg1 == (void (*)(void *))T_MoveFloor)
  {
    *type1 = INTERP_SectorFloor;
    *posptr1 = ((floormove_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_PlatRaise)
  {
    *type1 = INTERP_SectorFloor;
    *posptr1 = ((plat_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_MoveCeiling)
  {
    *type1 = INTERP_SectorCeiling;
    *posptr1 = ((ceiling_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_HexenMoveCeiling)
  {
    *type1 = INTERP_SectorCeiling;
    *posptr1 = ((ceiling_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_VerticalDoor)
  {
    *type1 = INTERP_SectorCeiling;
    *posptr1 = ((vldoor_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_HexenVerticalDoor)
  {
    *type1 = INTERP_SectorCeiling;
    *posptr1 = ((vldoor_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_MoveElevator)
  {
    *type1 = INTERP_SectorFloor;
    *posptr1 = ((elevator_t *)th)->sector;
    *type2 = INTERP_SectorCeiling;
    *posptr2 = ((elevator_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_HexenBuildPillar)
  {
    *type1 = INTERP_SectorFloor;
    *posptr1 = ((pillar_t *)th)->sector;
    *type2 = INTERP_SectorCeiling;
    *posptr2 = ((pillar_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_FloorWaggle)
  {
    *type1 = INTERP_SectorFloor;
    *posptr1 = ((planeWaggle_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_Glow)
  {
    /* Ramp lights only: glows and fades step lightlevel a little every
     * tic, so they interpolate cleanly.  Flashes, strobes, and flickers
     * are square waves -- interpolating them would soften hard strobes
     * into pulses and change the look, so they stay stepped. */
    *type1 = INTERP_SectorLight;
    *posptr1 = ((glow_t *)th)->sector;
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_HexenLight)
  {
    const light_t *light = (const light_t *) th;

    if (light->type == LITE_FADE || light->type == LITE_GLOW)
    {
      *type1 = INTERP_SectorLight;
      *posptr1 = light->sector;
    }
  }
  else
  if (th->function.arg1 == (void (*)(void *))T_Scroll)
  {
    switch (((scroll_t *)th)->type)
    {
      case sc_side:
        *type1 = INTERP_WallPanning;
        *posptr1 = sides + ((scroll_t *)th)->affectee;
        break;
      case sc_floor:
        *type1 = INTERP_FloorPanning;
        *posptr1 = sectors + ((scroll_t *)th)->affectee;
        break;
      case sc_ceiling:
        *type1 = INTERP_CeilingPanning;
        *posptr1 = sectors + ((scroll_t *)th)->affectee;
        break;
      default: ;
    }
  }
}

/* Hexen polyobjects: the mover thinkers carry the polyobj tag (both
 * thinker structs lay it out right after the thinker header), and the
 * polyobj moves its segs' vertices directly, so vertex interpolation is
 * what smooths it.  Returns the polyobj a mover thinker drives, or NULL
 * for every other thinker. */
static polyobj_t *R_PolyobjForThinker(thinker_t *th)
{
  int num;
  int i;

  if (!hexen)
    return NULL;

  if (th->function.arg1 == (void (*)(void *))T_RotatePoly ||
      th->function.arg1 == (void (*)(void *))T_MovePoly)
    num = ((polyevent_t *) th)->polyobj;
  else if (th->function.arg1 == (void (*)(void *))T_PolyDoor)
    num = ((polydoor_t *) th)->polyobj;
  else
    return NULL;

  for (i = 0; i < po_NumPolyobjs; i++)
    if (polyobjs[i].tag == num)
      return &polyobjs[i];
  return NULL;
}

void R_ActivateThinkerInterpolations(thinker_t *th)
{
  void *posptr1;
  void *posptr2;
  interpolation_type_e type1, type2;

  if (!movement_smooth)
    return;

  R_InterpolationGetData(th, &type1, &type2, &posptr1, &posptr2);

  if(posptr1)
  {
    R_SetInterpolation (type1, posptr1);

    if(posptr2)
      R_SetInterpolation (type2, posptr2);
  }

  {
    const polyobj_t *po = R_PolyobjForThinker(th);

    if (po)
    {
      int i;

      for (i = 0; i < po->numsegs; i++)
      {
        R_SetInterpolation (INTERP_Vertex, po->segs[i]->v1);
        R_SetInterpolation (INTERP_Vertex, po->segs[i]->v2);
      }
    }
  }
}

void R_StopInterpolationIfNeeded(thinker_t *th)
{
  void *posptr1;
  void *posptr2;
  interpolation_type_e type1, type2;

  if (!movement_smooth)
    return;

  R_InterpolationGetData(th, &type1, &type2, &posptr1, &posptr2);

  if(posptr1)
  {
    R_StopInterpolation (type1, posptr1);
    if(posptr2)
      R_StopInterpolation (type2, posptr2);
  }

  {
    const polyobj_t *po = R_PolyobjForThinker(th);

    if (po)
    {
      int i;

      for (i = 0; i < po->numsegs; i++)
      {
        R_StopInterpolation (INTERP_Vertex, po->segs[i]->v1);
        R_StopInterpolation (INTERP_Vertex, po->segs[i]->v2);
      }
    }
  }
}
