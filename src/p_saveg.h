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
 *      Savegame I/O, archiving, persistence.
 *
 *-----------------------------------------------------------------------------*/

#ifndef __P_SAVEG__
#define __P_SAVEG__

#include "doomtype.h"

#include <stddef.h>
#include <stdint.h>

/* Persistent storage/archiving.
 * These are the load / save game routines. */
void P_ArchivePlayers(void);
void P_UnArchivePlayers(void);
/* Whether the states and types in what is loaded are of other tables than
 * those there are now; to be set before the players are read. */
void P_SetOtherTables(dbool other);
void P_ArchiveWorld(void);
void P_UnArchiveWorld(void);
void P_ArchiveThinkers(void);
void P_UnArchiveThinkers(void);
void P_ArchiveSpecials(void);

/* hexen world state (no-ops outside hexen) */
void P_ArchiveACS(void);
void P_UnArchiveACS(void);
void P_ArchiveScripts(void);
void P_UnArchiveScripts(void);
void P_ArchivePolyobjs(void);
void P_UnArchivePolyobjs(void);
void P_ArchiveSounds(void);
/* heretic ambient sequence cursor (lives in p_spec.c with the walker) */
void P_ArchiveAmbientSound(void);
void P_UnArchiveAmbientSound(void);
void P_UnArchiveSounds(void);
int P_UnArchiveSpecials(void);

/* what a ZDoom map adds: scripts, thing ids, polyobjects.  Nothing is
 * written where there is none, and a savegame from before reads the same. */
void P_ArchiveZDoom(void);
/* a script gave the line other arguments than the map's */
struct line_s;
void P_NoteLineArgs(struct line_s *line);
extern int line_args_changed;       /* on how many lines */
void P_UnArchiveZDoom(void);
void P_ArchiveFlats(void);
void P_UnArchiveFlats(void);
/* words of it; past the end of the savegame they read as 0 */
void P_SaveWords(const void *words, size_t count);
void P_LoadWords(void *words, size_t count);
int  P_LoadWord(void);
void P_SaveText(const char *text);
void P_LoadText(char *text, size_t size);   /* NULL: read over; it is cut */
size_t P_WordsLeft(void);
void P_ThinkerToIndex(void); /* phares 9/13/98: save soundtarget in savegame */
void P_IndexToThinker(void); /* phares 9/13/98: save soundtarget in savegame */

/* 1/18/98 killough: add RNG info to savegame */
void P_ArchiveRNG(void);
void P_UnArchiveRNG(void);

/* 2/21/98 killough: add automap info to savegame */
void P_ArchiveMap(void);
void P_UnArchiveMap(void);

/* what is in a save state and in no savegame */
int  P_RestCount(void);
int  P_RestSave(unsigned char *out);
void P_RestLoad(const unsigned char *in, int count);

extern uint8_t *save_p;
void P_SetSaveBufferEnd(const uint8_t *end);
void CheckSaveGame(size_t,const char*, int);              /* killough */
#define CheckSaveGame(a) (CheckSaveGame)(a, __FILE__, __LINE__)

#endif
