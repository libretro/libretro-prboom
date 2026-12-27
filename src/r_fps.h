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

#ifndef __R_FPS__
#define __R_FPS__

#include "doomstat.h"
#include "r_defs.h"

extern int movement_smooth;

extern int interpolation_maxobjects;

typedef struct {
  unsigned int fps;
  fixed_t frac;        /* current fraction of the game tic */
  fixed_t frac_step;   /* fractional game tic increase per frame */
} tic_vars_t;

extern tic_vars_t tic_vars;

void R_InitInterpolation(void);
void R_InterpolateView(player_t *player);

void R_ResetViewInterpolation (void);
fixed_t R_PictureFrac(void);
void R_UpdateInterpolations(void);
void R_StopAllInterpolations(void);
/* The sides whose textures are on the move between tics, one after another
 * from *at (0 to begin with), and NULL past the last.  *skies is set when a
 * ceiling's is, or a sector's light. */
side_t *R_NextMovingSide(int *at, int *skies);
int  R_InterpolationsCount(void);
void R_InterpolationGet(int i, int32_t *out);
void R_InterpolationPut(const int32_t *in);
void R_DoInterpolations(fixed_t smoothratio);
void R_RestoreInterpolations(void);
void R_ActivateSectorInterpolations(void);
void R_ActivateThinkerInterpolations(thinker_t *th);
void R_StopInterpolationIfNeeded(thinker_t *th);


#endif
