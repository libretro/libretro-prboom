/* Emacs style mode select   -*- C++ -*-
 *-----------------------------------------------------------------------------
 *
 *
 *  PrBoom: a Doom port merged with LxDoom and LSDLDoom
 *  based on BOOM, a modified and improved DOOM engine
 *  Copyright (C) 1999 by
 *  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
 *  Copyright (C) 1999-2000,2002 by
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
 *      Thinker, Ticker.
 *
 *-----------------------------------------------------------------------------*/

#include <stddef.h>

#include <string.h>

#include "doomstat.h"
#include "hexen/sn_sonix.h"
#include "p_user.h"
#include "p_spec.h"
#include "p_tick.h"
#include "p_map.h"
#include "r_fps.h"
#include "s_sound.h"
#include "u_musinfo.h"

int leveltime;

static dbool   newthinkerpresent;

thinker_t *hurt_run;
dbool stray_friends;

//
// THINKERS
// All thinkers should be allocated by Z_Malloc
// so they can be operated on uniformly.
// The actual structures will vary in size,
// but the first element must be thinker_t.
//

// killough 8/29/98: we maintain several separate threads, each containing
// a special class of thinkers, to allow more efficient searches.
thinker_t thinkerclasscap[th_all+1];

/*
===============
=
= P_InitThinkers
=
===============
*/

void P_InitThinkers(void)
{
   int i;

   for (i=0; i<NUMTHCLASS; i++)  // killough 8/29/98: initialize threaded lists
      thinkerclasscap[i].cprev = thinkerclasscap[i].cnext = &thinkerclasscap[i];

   thinkercap.prev = thinkercap.next  = &thinkercap;
   P_ForgetHurtRun();
   stray_friends = FALSE;
}

/* P_DeinitThinkers
 *
 * Every thinker is PU_LEVEL, so a session teardown reclaims the
 * thinkers themselves but leaves the list heads -- which are statics,
 * not zone memory -- pointing into the freed blocks.  Anything that
 * walks a list before the next P_SetupLevel then reads freed memory,
 * and the "thinkercap.next == NULL" test that retro_serialize_size and
 * G_DoSaveGameToBuffer use to mean "no level loaded" reads as loaded.
 *
 * Restore the state the statics have at process start rather than
 * relinking to self: the NULL heads are what those two tests were
 * written against, and matching the pristine state is what makes a
 * second session behave like the first.
 */
void P_DeinitThinkers(void)
{
   memset(thinkerclasscap, 0, sizeof(thinkerclasscap));
   P_ForgetHurtRun();
}

void P_ForgetHurtRun(void)
{
   hurt_run = &thinkerclasscap[th_enemies];
}

void P_UnlinkThinkerClass(thinker_t *thinker)
{
   if (thinker == hurt_run)
      hurt_run = thinker->cprev;
   (thinker->cnext->cprev = thinker->cprev)->cnext = thinker->cnext;
}

//
// killough 8/29/98:
//
// We maintain separate threads of friends and enemies, to permit more
// efficient searches.
//

void P_UpdateThinker(thinker_t *thinker)
{
  // find the class the thinker belongs to

  int class =
    thinker->function.arg1 == (void (*)(void *))P_RemoveThinkerDelayed ? th_delete :
    thinker->function.arg1 == (void (*)(void *))P_MobjThinker &&
    ((mobj_t *) thinker)->health > 0 &&
    (((mobj_t *) thinker)->flags & MF_ISMONSTER) ?
    ((mobj_t *) thinker)->flags & MF_FRIEND ?
    th_friends : th_enemies : th_misc;

  P_LinkThinkerClass(thinker, class);
}

/* To the end of that list, from the one it is in, if any. */
void P_LinkThinkerClass(thinker_t *thinker, int class)
{
  thinker_t *th = &thinkerclasscap[class];

  if (thinker->cnext)
    P_UnlinkThinkerClass(thinker);
  th->cprev->cnext = thinker;
  thinker->cnext = th;
  thinker->cprev = th->cprev;
  th->cprev = thinker;
}

/*
===============
=
= P_AddThinker
=
= Adds a new thinker at the end of the list
=
===============
*/

void P_AddThinker(thinker_t* thinker)
{
  thinkercap.prev->next = thinker;
  thinker->next         = &thinkercap;
  thinker->prev         = thinkercap.prev;
  thinkercap.prev       = thinker;

  thinker->references   = 0;    // killough 11/98: init reference counter to 0

  // killough 8/29/98: set sentinel pointers, and then add to appropriate list
  thinker->cnext        = NULL;
  thinker->cprev        = NULL;
  P_UpdateThinker(thinker);
  newthinkerpresent = TRUE;
}

//
// killough 11/98:
//
// Make currentthinker external, so that P_RemoveThinkerDelayed
// can adjust currentthinker when thinkers self-remove.

static thinker_t *currentthinker;

//
// P_RemoveThinkerDelayed()
//
// Called automatically as part of the thinker loop in P_RunThinkers(),
// on nodes which are pending deletion.
//
// If this thinker has no more pointers referencing it indirectly,
// remove it, and set currentthinker to one node preceeding it, so
// that the next step in P_RunThinkers() will get its successor.
//

void P_RemoveThinkerDelayed(thinker_t *thinker)
{
   thinker_t *next = NULL;

      if (thinker->references)
         return;

   /* Remove from main thinker list */
   next = thinker->next;
   /* Note that currentthinker is guaranteed to point to us,
    * and since we're freeing our memory, we had better change that. So
    * point it to thinker->prev, so the iterator will correctly move on to
    * thinker->prev->next = thinker->next */
   (next->prev = currentthinker = thinker->prev)->next = next;

   /* Remove from current thinker class list */
   P_UnlinkThinkerClass(thinker);
   S_ForgetOrigin(thinker);
   Z_Free(thinker);
}

//
// P_RemoveThinker
//
// Deallocation is lazy -- it will not actually be freed
// until its thinking turn comes up.
//
// killough 4/25/98:
//
// Instead of marking the function with -1 value cast to a function pointer,
// set the function to P_RemoveThinkerDelayed(), so that later, it will be
// removed automatically as part of the thinker process.
//

void P_RemoveThinker(thinker_t *thinker)
{
  R_StopInterpolationIfNeeded(thinker);
  thinker->function.arg1 = (void (*)(void *))P_RemoveThinkerDelayed;

  P_UpdateThinker(thinker);
}

/* cph 2002/01/13 - iterator for thinker list
 * WARNING: Do not modify thinkers between calls to this functin
 */
thinker_t* P_NextThinker(thinker_t* th, th_class cl)
{
   thinker_t* top = &thinkerclasscap[cl];
   if (!th)
      th = top;

   if (cl == th_all)
      th = th->next;
   else
      th = th->cnext;

   if (th != top)
      return th;
   return NULL;
}

/*
 * P_SetTarget
 *
 * This function is used to keep track of pointer references to mobj thinkers.
 * In Doom, objects such as lost souls could sometimes be removed despite
 * their still being referenced. In Boom, 'target' mobj fields were tested
 * during each gametic, and any objects pointed to by them would be prevented
 * from being removed. But this was incomplete, and was slow (every mobj was
 * checked during every gametic). Now, we keep a count of the number of
 * references, and delay removal until the count is 0.
 */

void P_SetTarget(mobj_t **mop, mobj_t *targ)
{
  if (*mop)             // If there was a target already, decrease its refcount
    (*mop)->thinker.references--;
  if ((*mop = targ))    // Set new target and if non-NULL, increase its counter
    targ->thinker.references++;
}

// Process each thinker. For thinkers which are marked deleted, we must
// load the "next" pointer prior to freeing the node. In Doom, the "next"
// pointer was loaded AFTER the thinker was freed, which could have caused
// crashes.
//
// But if we are not deleting the thinker, we should reload the "next"
// pointer after calling the function, in case additional thinkers are
// added at the end of the list.

/* what moves is to be smoothed, though it has been for some tics */
void P_ThinkersAreNew (void)
{
  newthinkerpresent = TRUE;
}

/*
===============
=
= P_RunThinkers
=
===============
*/

static void P_RunThinkers (void)
{
  for (currentthinker = thinkercap.next;
       currentthinker != &thinkercap;
       currentthinker = currentthinker->next)
  {
    /* the next one, on its way while this one thinks: what a thing at rest
     * reads */
    const char *next = (const char *)currentthinker->next;
    PREFETCH(next);
    PREFETCH(next + offsetof(mobj_t, momx));
    PREFETCH(next + offsetof(mobj_t, PrevX));
    /* a thing moves no part of the map */
    if (newthinkerpresent
        && currentthinker->function.arg1 != (void (*)(void *))P_MobjThinker)
      R_ActivateThinkerInterpolations(currentthinker);
    if (currentthinker->function.arg1)
      currentthinker->function.arg1(currentthinker);
  }
  newthinkerpresent = FALSE;

  // Dedicated thinkers
  P_MapMusicThinker();
}

/*
=================
=
= P_Ticker
=
=================
*/

void P_Ticker (void)
{
  int i;

  /* pause if in menu and at least one tic has been run
   *
   * killough 9/29/98: note that this ties in with basetic,
   * since G_Ticker does the pausing during recording or
   * playback, and compenates by incrementing basetic.
   *
   * All of this complicated mess is used to preserve demo sync.
   */

  if (paused || (menuactive && !demoplayback && !netgame &&
     players[consoleplayer].viewz != 1))
    return;

  R_UpdateInterpolations ();

  P_MapStart();
               // not if this is an intermission screen
  if(gamestate==GS_LEVEL)
  for (i=0; i<MAXPLAYERS; i++)
    if (playeringame[i])
      P_PlayerThink(&players[i]);

  P_RunThinkers();
  P_UpdateSpecials();
  P_RespawnSpecials();
  if (hexen)
    SN_UpdateActiveSequences();
  P_MapEnd();
  leveltime++;                       // for par times
}
