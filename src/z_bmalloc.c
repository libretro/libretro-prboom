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
 * This is designed to be a fast allocator for small, regularly used block sizes
 *-----------------------------------------------------------------------------
 */

#include "config.h"

#include "doomtype.h"
#include "z_zone.h"
#include "z_bmalloc.h"

/* The unused blocks of every pool are one list, each holding the address of
 * the next, so taking one and giving one back cost the same however many
 * are in use.  A pool goes with its zone's tag. */

void* Z_BMalloc(struct block_memory_alloc_s *pzone)
{
  void *p = pzone->unused;

  if (!p)
  {
    uint8_t *block = (uint8_t *)Z_Malloc(pzone->size * pzone->perpool,
        pzone->tag, NULL);
    size_t i;

    p = block;
    /* the lowest is handed out first */
    for (i = 0; i < pzone->perpool; i++, block += pzone->size)
      *(void **)block = i + 1 < pzone->perpool ? block + pzone->size : NULL;
  }
  pzone->unused = *(void **)p;
  return p;
}

void Z_BFree(struct block_memory_alloc_s *pzone, void* p)
{
  *(void **)p   = pzone->unused;
  pzone->unused = p;
}
