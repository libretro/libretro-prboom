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
 *      Zone Memory Allocation, perhaps NeXT ObjectiveC inspired.
 *      Remark: this was the only stuff that, according
 *       to John Carmack, might have been useful for
 *       Quake.
 *
 * Rewritten by Lee Killough, though, since it was not efficient enough.
 *
 *---------------------------------------------------------------------*/

#ifndef __Z_ZONE__
#define __Z_ZONE__

#ifndef __GNUC__
#define __attribute__(x)
#endif

// Include system definitions so that prototypes become
// active before macro replacements below are in effect.

#include "config.h"
#include <stdlib.h>
#include <string.h>

#include <boolean.h>

// ZONE MEMORY
// PU - purge tags.

/* PU_MAP is a level's as its lumps describe it, kept for the next time the
 * same one is set up (P_SetupLevel). */
enum {PU_FREE, PU_STATIC, PU_SOUND, PU_MUSIC, PU_MAP, PU_LEVEL, PU_LEVSPEC, PU_CACHE,
      /* Must always be last -- killough */ PU_MAX};

#define PU_PURGELEVEL PU_CACHE        /* First purgable tag's level */

void *(Z_Malloc)(size_t size, int tag, void **ptr);
void (Z_Free)(void *ptr);
void (Z_FreeTags)(int lowtag, int hightag);
void (Z_ChangeTag)(void *ptr, int tag);
void Z_MoveTag(int from, int to);
/* Z_ChangeUser updates the back-pointer of an already-allocated block.
 * Use it to clear the back-pointer before the variable that owns it
 * goes out of scope, or to transfer ownership between structures. */
void (Z_ChangeUser)(void *ptr, void **user);
bool (Z_Init)(void);
void Z_SetHeapCap(int bytes);
void Z_Close(void);
void *(Z_Calloc)(size_t n, size_t n2, int tag, void **user);
void *(Z_Realloc)(void *p, size_t n, int tag, void **user);
char *(Z_Strdup)(const char *s, int tag, void **user);
void Z_SetPurgeLimit(int size);

// Remove all definitions before including system definitions


/* No malloc/free/realloc/calloc/strdup macros here.
 *
 * They used to be defined to the zone allocator and force-included into
 * every translation unit, which made the spelling of an allocation say
 * nothing about which allocator owned it: the same free(p) meant Z_Free
 * in one object and the C library's free in the next, depending only on
 * whether that object had been added to an opt-out list in
 * Makefile.common. Objects had to opt out for real reasons - rthreads
 * allocates off the main thread and the zone has no locking; windows.h
 * and the macros do not coexist - and every opt-out silently changed the
 * allocator for everything that object called into. encoding_utf.c
 * allocated a wide path with the zone's calloc and vfs_implementation.c,
 * opted out, freed it with the C library's free: a zone block handed to
 * msvcrt free(), which the CRT heap rejects with a corruption stop at
 * whatever unrelated allocation is freed next.
 *
 * Code that wants the zone now says so: Z_Malloc and friends with the
 * tag it needs. Everything else gets the C library, which is what its
 * source already reads as. */


void Z_ZoneHistory(char *);

#endif
