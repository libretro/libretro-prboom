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
 *      Archiving: SaveGame I/O.
 *
 *-----------------------------------------------------------------------------*/

#include <stddef.h>

#include "doomstat.h"
#include "r_main.h"
#include "p_maputl.h"
#include "p_spec.h"
#include "p_tick.h"
#include "p_saveg.h"
#include "info.h"
#include "dsda_hacked.h"
#include "p_setup.h"
#include "p_user.h"
#include "p_map.h"
#include "hu_stuff.h"
#include "g_game.h"
#include "s_sound.h"
#include "u_musinfo.h"
#include "map_format.h"
#include "r_sky.h"
#include "p_zacs.h"
#include "u_decorate.h"
#include "m_random.h"
#include "am_map.h"
#include "p_enemy.h"
#include "hexen/p_spec_hexen.h"
#include "hexen/po_man.h"
#include "hexen/p_acs.h"
#include "hexen/sn_sonix.h"
#include "lprintf.h"

uint8_t *save_p;

/* End of the savegame buffer during a load (NULL outside loads).  Lets the
 * specials reader bound every record and detect which stream era it is
 * parsing instead of walking past a mismatched terminator into garbage. */
static const uint8_t *save_end;

void P_SetSaveBufferEnd(const uint8_t *end)
{
  save_end = end;
}

// Pads save_p to a 4-byte boundary
//  so that the load/save works on SGI&Gecko.
#define PADSAVEP()    do { save_p += (4 - ((uintptr_t) save_p & 3)) & 3; } while (0)
/* the same when saving: nothing is left as the buffer happened to be */
#define PADSAVEOUT()  do { while ((uintptr_t) save_p & 3) *save_p++ = 0; } while (0)
/* A thinker's links are made again by a load, and its function is known
 * from its class: left out of what is written, so that the same world is
 * the same bytes.  Whether it has one says if a lift is in stasis. */
static void save_no_links(void *p)
{
  thinker_t t;
  memcpy(&t, p, sizeof(t));
  t.prev = t.next = t.cnext = t.cprev = NULL;
  t.references = 0;
  if (t.function.arg1)
  {
    memset(&t.function, 0, sizeof(t.function));
    memset(&t.function, 1, 1);
  }
  memcpy(p, &t, sizeof(t));
}

//
// P_ArchivePlayers
//
void P_ArchivePlayers (void)
{
  int i;

  CheckSaveGame(sizeof(player_t) * MAXPLAYERS); // killough
  for (i=0 ; i<MAXPLAYERS ; i++)
    if (playeringame[i])
      {
        int      j;
        player_t tmp;

        /* Fix the psprite state pointers up in an aligned local copy and
         * memcpy the result out, instead of patching through a player_t*
         * cast of save_p: PADSAVEP only aligns to 4 and player_t holds
         * pointers, so the in-buffer member access was misaligned (UBSan;
         * faults on strict-alignment targets).  Bytes written are
         * identical, the savegame format is unchanged. */
        PADSAVEOUT();
        tmp = players[i];
        for (j=0; j<NUMPSPRITES; j++)
          if (tmp.psprites[j].state)
            tmp.psprites[j].state =
              (state_t *)(tmp.psprites[j].state-states);
        /* addresses, which a load drops: the same world is the same
         * bytes wherever it is */
        tmp.mo            = NULL;
        tmp.message       = NULL;
        tmp.centermessage = NULL;
        tmp.attacker      = NULL;
        tmp.rain1         = NULL;
        tmp.rain2         = NULL;
        tmp.poisoner      = NULL;
        memcpy(save_p, &tmp, sizeof(player_t));
        save_p += sizeof(player_t);
      }
}

/* A savegame of other tables than there are now, made by another build from
 * the same wad (U_DecorateTables).  The numbers in it past the wad's own mean
 * something else: the weapon is brought to its ready state, a thing of the map
 * is what its editor number says, and what is in such a state starts again. */
static dbool other_tables;

void P_SetOtherTables(dbool other)
{
  other_tables = other;
}

static dbool P_StateIsLost(uintptr_t state)
{
  int first_state, first_type;

  if (state >= (uintptr_t)num_states)
    return TRUE;
  U_DecorateTables(&first_state, &first_type);
  return other_tables && state >= (uintptr_t)first_state;
}

static void P_MendPsprites(player_t *player)
{
  pspdef_t *psp = player->psprites;
  int j;

  if ((unsigned)player->readyweapon >= NUMWEAPONS)
    player->readyweapon = WP_PISTOL;
  for (j = 0; j < NUMPSPRITES; j++, psp++)
    if (P_StateIsLost((uintptr_t)psp->state))
    {
      const int to = j == ps_weapon ? weaponinfo[player->readyweapon].readystate : 0;
      psp->state = (state_t *)(uintptr_t)to;
      psp->tics  = 1;
      psp->sx    = FRACUNIT;
      psp->sy    = 32 * FRACUNIT;
    }
}

/* its state is a number still */
static void P_MendThing(mobj_t *mobj)
{
  int first_state, first_type, to;

  U_DecorateTables(&first_state, &first_type);
  if (other_tables && (int)mobj->type >= first_type && mobj->spawnpoint.type
      && (to = P_TypeOfMapThing(mobj->spawnpoint.type)) >= 0)
  {
    mobj->type = (mobjtype_t)to;
    if (mobj->health > 0)
      mobj->flags |= mobjinfo[to].flags & MF_SOLID;
  }
  if ((unsigned)mobj->type >= (unsigned)num_mobj_types)
    mobj->type = MT_PUFF;
  if (P_StateIsLost((uintptr_t)mobj->state))
  {
    const mobjinfo_t *info = &mobjinfo[mobj->type];
    to = mobj->health <= 0 && info->deathstate ? info->deathstate : info->spawnstate;
    if ((unsigned)to >= (unsigned)num_states)
      to = S_NULL;
    mobj->state  = (state_t *)(uintptr_t)to;
    mobj->tics   = states[to].tics;
    mobj->sprite = states[to].sprite;
    mobj->frame  = states[to].frame;
  }
}

//
// P_UnArchivePlayers
//
void P_UnArchivePlayers (void)
{
  int i;

  for (i=0 ; i<MAXPLAYERS ; i++)
    if (playeringame[i])
      {
        int j;

        PADSAVEP();

        memcpy(&players[i], save_p, sizeof(player_t));
        save_p += sizeof(player_t);

        // will be set when unarc thinker
        players[i].mo = NULL;
        players[i].message = NULL;
        players[i].attacker = NULL;
        /* these too are addresses of the run that saved; a save state
         * puts them back (libretro.c), a savegame has no place for them */
        players[i].rain1 = NULL;
        players[i].rain2 = NULL;
        players[i].poisoner = NULL;

        if (!raven)
          P_MendPsprites(&players[i]);
        for (j=0 ; j<NUMPSPRITES ; j++)
          if (players[i]. psprites[j].state)
            players[i]. psprites[j].state =
              &states[ (uintptr_t)players[i].psprites[j].state ];
      }
}


//
// P_ArchiveWorld
//
void P_ArchiveWorld (void)
{
  int            i;
  const sector_t *sec;
  const line_t   *li;
  const side_t   *si;
  short          *put;

  // killough 3/22/98: fix bug caused by hoisting save_p too early
  // killough 10/98: adjust size for changes below
  size_t size =
    (sizeof(short)*5 + sizeof sec->floorheight + sizeof sec->ceilingheight)
    * numsectors + sizeof(short)*3*numlines + 4
    + (sizeof(short)*3 + sizeof si->textureoffset + sizeof si->rowoffset)
      * numlinesides;

  CheckSaveGame(size); // killough

  PADSAVEOUT();                // killough 3/22/98

  put = (short *)save_p;

  // do sectors
  for (i=0, sec = sectors ; i<numsectors ; i++,sec++)
    {
      // killough 10/98: save full floor & ceiling heights, including fraction
      memcpy(put, &sec->floorheight, sizeof sec->floorheight);
      put = (void *)((char *) put + sizeof sec->floorheight);
      memcpy(put, &sec->ceilingheight, sizeof sec->ceilingheight);
      put = (void *)((char *) put + sizeof sec->ceilingheight);

      *put++ = sec->floorpic;
      *put++ = sec->ceilingpic;
      *put++ = sec->lightlevel;
      *put++ = sec->special;            // needed?   yes -- transfer types
      *put++ = sec->tag;                // needed?   need them -- killough
    }

  // do lines
  for (i=0, li = lines ; i<numlines ; i++,li++)
    {
      int j;

      *put++ = li->flags;
      *put++ = li->special;
      *put++ = li->tag;

      for (j=0; j<2; j++)
        if (li->sidenum[j] != NO_INDEX)
          {
      si = &sides[li->sidenum[j]];

      // killough 10/98: save full sidedef offsets,
      // preserving fractional scroll offsets

      memcpy(put, &si->textureoffset, sizeof si->textureoffset);
      put = (void *)((char *) put + sizeof si->textureoffset);
      memcpy(put, &si->rowoffset, sizeof si->rowoffset);
      put = (void *)((char *) put + sizeof si->rowoffset);

            *put++ = si->toptexture;
            *put++ = si->bottomtexture;
            *put++ = si->midtexture;
          }
    }
  save_p = (uint8_t*) put;
}



/* the wads may have had other textures then */
static short P_TextureIn(short num)
{
  return num < 0 || num >= numtextures ? NO_TEXTURE : num;
}

//
// P_UnArchiveWorld
//
void P_UnArchiveWorld (void)
{
  int          i;
  sector_t     *sec;
  line_t       *li;
  short        *get;

  PADSAVEP();                // killough 3/22/98

  get = (short *) save_p;

  // do sectors
  for (i=0, sec = sectors ; i<numsectors ; i++,sec++)
    {
      // killough 10/98: load full floor & ceiling heights, including fractions

      memcpy(&sec->floorheight, get, sizeof sec->floorheight);
      get = (void *)((char *) get + sizeof sec->floorheight);
      memcpy(&sec->ceilingheight, get, sizeof sec->ceilingheight);
      get = (void *)((char *) get + sizeof sec->ceilingheight);

      sec->floorpic = *get++;
      sec->ceilingpic = *get++;
      sec->lightlevel = *get++;
      sec->special = *get++;
      sec->tag = *get++;
      sec->ceilingdata = 0; //jff 2/22/98 now three thinker fields, not two
      sec->floordata = 0;
      sec->lightingdata = 0;
      sec->soundtarget = 0;
    }

  // do lines
  for (i=0, li = lines ; i<numlines ; i++,li++)
    {
      int j;

      li->flags = *get++;
      li->special = *get++;
      li->tag = *get++;
      for (j=0 ; j<2 ; j++)
        if (li->sidenum[j] != NO_INDEX)
          {
            side_t *si = &sides[li->sidenum[j]];

      // killough 10/98: load full sidedef offsets, including fractions

      memcpy(&si->textureoffset, get, sizeof si->textureoffset);
      get = (void *)((char *) get + sizeof si->textureoffset);
      memcpy(&si->rowoffset, get, sizeof si->rowoffset);
      get = (void *)((char *) get + sizeof si->rowoffset);

            si->toptexture = P_TextureIn(*get++);
            si->bottomtexture = P_TextureIn(*get++);
            si->midtexture = P_TextureIn(*get++);
          }
    }
  save_p = (uint8_t*) get;
}

//
// Thinkers
//

typedef enum {
  tc_end,
  tc_mobj
} thinkerclass_t;

// phares 9/13/98: Moved this code outside of P_ArchiveThinkers so the
// thinker indices could be used by the code that saves sector info.

static intptr_t number_of_thinkers;

void P_ThinkerToIndex(void)
{
  thinker_t *th;

  // killough 2/14/98:
  // count the number of thinkers, and mark each one with its index, using
  // the prev field as a placeholder, since it can be restored later.

  number_of_thinkers = 0;
  for (th = thinkercap.next ; th != &thinkercap ; th=th->next)
    if (th->function.arg1 == (void (*)(void *))P_MobjThinker)
      th->prev = (thinker_t *) ++number_of_thinkers;
}

// phares 9/13/98: Moved this code outside of P_ArchiveThinkers so the
// thinker indices could be used by the code that saves sector info.

void P_IndexToThinker(void)
{
  // killough 2/14/98: restore prev pointers
  thinker_t *th;
  thinker_t *prev = &thinkercap;

  for (th = thinkercap.next ; th != &thinkercap ; prev=th, th=th->next)
    th->prev = prev;
}

//
// P_ArchiveThinkers
//
// 2/14/98 killough: substantially modified to fix savegame bugs

/* Hexen and Heretic overload mobj special1/special2 as either an int or a
 * mobj pointer depending on the thing type.  Pointer-valued specials must be
 * converted to thinker indices on save and back on load, exactly like
 * target/tracer; integer-valued ones must be left alone (vanilla solves the
 * same union with per-type knowledge in RestoreMobj).  These are all the
 * types whose specials hold pointers across tics. */

#define PSF_SPECIAL1 1
#define PSF_SPECIAL2 2

static int P_PointerSpecialFields(int type)
{
  if (hexen)
    switch (type)
    {
      case HEXEN_MT_HOLY_TAIL:                  /* next segment + parent  */
      case HEXEN_MT_LIGHTNING_FLOOR:            /* partner + zap links    */
      case HEXEN_MT_LIGHTNING_CEILING:
        return PSF_SPECIAL1 | PSF_SPECIAL2;
      case HEXEN_MT_HOLY_FX:                    /* seek target            */
      case HEXEN_MT_SORCFX1:                    /* seek target            */
      case HEXEN_MT_BISH_FX:                    /* seek target            */
      case HEXEN_MT_MSTAFF_FX2:                 /* seek target            */
      case HEXEN_MT_KORAX_SPIRIT1:              /* seek target            */
      case HEXEN_MT_KORAX_SPIRIT2:
      case HEXEN_MT_KORAX_SPIRIT3:
      case HEXEN_MT_KORAX_SPIRIT4:
      case HEXEN_MT_KORAX_SPIRIT5:
      case HEXEN_MT_KORAX_SPIRIT6:
      case HEXEN_MT_DRAGON:                     /* destination map spot   */
      case HEXEN_MT_MINOTAUR:                   /* summoning master       */
      case HEXEN_MT_SUMMON_FX:                  /* thrower                */
      case HEXEN_MT_THRUSTFLOOR_UP:             /* impaled dirt clump     */
      case HEXEN_MT_THRUSTFLOOR_DOWN:
        return PSF_SPECIAL1;
      case HEXEN_MT_LIGHTNING_ZAP:              /* parent bolt            */
        return PSF_SPECIAL2;
      default:
        return 0;
    }
  if (heretic)
    switch (type)
    {
      case HERETIC_MT_MACEFX4:                  /* seek target            */
      case HERETIC_MT_HORNRODFX2:
      case HERETIC_MT_MUMMYFX1:
      case HERETIC_MT_PHOENIXFX1:
      case HERETIC_MT_WHIRLWIND:
        return PSF_SPECIAL1;
      case HERETIC_MT_POD:                      /* pod generator          */
        return PSF_SPECIAL2;
      default:
        return 0;
    }
  return 0;
}

static const uintptr_t no_thing;

/* the number a thing is saved as, or none for what is no longer one */
static void P_PutThing(uint8_t *out, const mobj_t *thing)
{
  const thinker_t *number = thing->thinker.function.arg1 ==
    (void (*)(void *))P_MobjThinker ? thing->thinker.prev : NULL;
  memcpy(out, &number, sizeof(number));
}

void P_ArchiveThinkers (void)
{
  thinker_t *th;

  CheckSaveGame(sizeof brain);      // killough 3/26/98: Save boss brain state
  memcpy(save_p, &brain, sizeof brain);
  save_p += sizeof brain;

  /* check that enough room is available in savegame buffer
   * - killough 2/14/98
   * cph - use number_of_thinkers saved by P_ThinkerToIndex above
   * size per object is sizeof(mobj_t) - 2*sizeof(void*) - 4*sizeof(fixed_t) plus
   * padded type (4) plus 5*sizeof(void*), i.e. sizeof(mobj_t) + 4 +
   * 3*sizeof(void*)
   * cph - +1 for the tc_end
   */
  CheckSaveGame(number_of_thinkers*(sizeof(mobj_t)-3*sizeof(fixed_t)+4+3*sizeof(void*)) +1);

  // save off the current thinkers
  for (th = thinkercap.next ; th != &thinkercap ; th=th->next)
    if (th->function.arg1 == (void (*)(void *))P_MobjThinker)
      {
        const mobj_t *mo = (const mobj_t *)th;
        uint8_t      *out;
        uintptr_t     state = (uintptr_t)(mo->state - states);

        *save_p++ = tc_mobj;
        PADSAVEOUT();
        out = save_p;

        /* The object is copied out once and its pointers are then written
         * over, by memcpy as the buffer is aligned to 4 only.  Patched in a
         * copy of its own that is copied out after, each small write would
         * be waited for by the wide reads of the second copy.
         *
         * cph 2006/07/30 -
         * The end of mobj_t changed from
         *  dbool   invisible;
         *  mobj_t* lastenemy;
         *  mobj_t* above_monster;
         *  mobj_t* below_monster;
         *  void* touching_sectorlist;
         * to
         *  mobj_t* lastenemy;
         *  void* touching_sectorlist;
         *  fixed_t PrevX, PrevY, PrevZ, padding;
         * at prboom 2.4.4. There is code here to preserve the savegame format.
         *
         * touching_sectorlist is reconstructed anyway, so we now leave off the
         * last 2 words of mobj_t, write 5 words of 0 and then write lastenemy
         * into the second of these.
         *
         * That layout predates the Heretic/Hexen fields, which were appended
         * after the old end of mobj_t; its fixed "all but the last words"
         * arithmetic would truncate them (losing tid, the death action
         * special, the damage override and floorclip).  Raven saves are not
         * format-compatible with anything else anyway (see the RVN tag), so
         * they store the full struct. */
        if (raven)
        {
          memcpy(out, mo, sizeof(*mo));
          save_p += sizeof(*mo);
        }
        else
        {
          memcpy(out, mo, sizeof(*mo) - 2*sizeof(void*));
          save_p += sizeof(*mo) - 2*sizeof(void*) - 4*sizeof(fixed_t);
          memset(save_p, 0, 5*sizeof(void*));
        }
#define PUT(field, value) memcpy(out + offsetof(mobj_t, field), &(value), sizeof(mo->field))
        PUT(state, state);
        /* links a load makes again: left out, so that the same world is
         * the same bytes wherever its objects happen to live.  The thinker's
         * prev is the object's own number (P_ThinkerToIndex). */
        PUT(thinker.next, no_thing);
        PUT(thinker.cnext, no_thing);
        PUT(thinker.cprev, no_thing);
        PUT(thinker.function, no_thing);
        PUT(thinker.references, no_thing);      /* counted again */
        PUT(snext, no_thing);
        PUT(sprev, no_thing);
        PUT(bnext, no_thing);
        PUT(bprev, no_thing);
        PUT(subsector, no_thing);
        PUT(info, no_thing);
        PUT(touching_sectorlist, no_thing);

        // killough 2/14/98: convert pointers into indices.
        // Fixes many savegame problems, by properly saving
        // target and tracer fields. Note: we store NULL if
        // the thinker pointed to by these fields is not a
        // mobj thinker.
        if (mo->target)
          P_PutThing(out + offsetof(mobj_t, target), mo->target);
        if (mo->tracer)
          P_PutThing(out + offsetof(mobj_t, tracer), mo->tracer);
        if (mo->player)
        {
          const uintptr_t player = (uintptr_t)((mo->player - players) + 1);
          PUT(player, player);
        }

        if (raven)
        {
          const int psf = P_PointerSpecialFields(mo->type);

          PUT(user_vars, no_thing);
          PUT(translation, no_thing);
          if (mo->lastenemy)
            P_PutThing(out + offsetof(mobj_t, lastenemy), mo->lastenemy);
          /* pointer-valued raven specials get the same index treatment;
           * integer-valued ones are saved as they are */
          if ((psf & PSF_SPECIAL1) && mo->special1.m)
            P_PutThing(out + offsetof(mobj_t, special1.m), mo->special1.m);
          if ((psf & PSF_SPECIAL2) && mo->special2.m)
            P_PutThing(out + offsetof(mobj_t, special2.m), mo->special2.m);
        }
        else
        {
          /* killough 2/14/98: save last known enemy. Prevents monsters from
           * going to sleep after killing monsters and not seeing player
           * anymore. */
          PUT(lastenemy, no_thing);
          if (mo->lastenemy)
            P_PutThing(save_p + sizeof(void*), mo->lastenemy);
          save_p += 5*sizeof(void*);
        }
#undef PUT
      }

  // add a terminating marker
  *save_p++ = tc_end;

  // killough 9/14/98: save soundtargets
  {
    int i;
    CheckSaveGame(numsectors * sizeof(mobj_t *));       // killough 9/14/98
    for (i = 0; i < numsectors; i++)
    {
      mobj_t *target = sectors[i].soundtarget;

      // Fix crash on reload when a soundtarget points to a removed corpse
      // (prboom bug #1590350)
      if (target && target->thinker.function.arg1 == (void (*)(void *))P_MobjThinker)
        target = (mobj_t *) target->thinker.prev;
      else
        target = NULL;

      if (target)
        memcpy(save_p, &target, sizeof target);
      else
        memset(save_p, 0, sizeof target);

      save_p += sizeof target;
    }
  }

  /* Running ACS scripts are thinkers too; they are archived here, rather
   * than with the specials, because the activator fixup needs the thinker
   * indices that P_ThinkerToIndex stored in the prev fields (and the load
   * side needs the mobj translation table). */
  if (hexen)
  {
    int acs_count = 0;

    for (th = thinkercap.next; th != &thinkercap; th = th->next)
      if (th->function.arg1 == (void (*)(void *)) T_InterpretACS)
        acs_count++;

    CheckSaveGame(sizeof(acs_count) + acs_count * (sizeof(acs_t) + 4));
    memcpy(save_p, &acs_count, sizeof(acs_count));
    save_p += sizeof(acs_count);

    for (th = thinkercap.next; th != &thinkercap; th = th->next)
      if (th->function.arg1 == (void (*)(void *)) T_InterpretACS)
      {
        acs_t tmp;

        PADSAVEOUT();
        /* fixups in an aligned local, then one memcpy out (see the
         * specials archive above) */
        memcpy(&tmp, th, sizeof(tmp));
        save_no_links(&tmp);

        if (tmp.activator)
          tmp.activator = tmp.activator->thinker.function.arg1 ==
            (void (*)(void *))P_MobjThinker ?
            (mobj_t *) tmp.activator->thinker.prev : NULL;

        /* 0 = no line, otherwise index + 1 */
        tmp.line = tmp.line ?
          (line_t *) (uintptr_t) ((tmp.line - lines) + 1) : NULL;

        memcpy(save_p, &tmp, sizeof(tmp));
        save_p += sizeof(tmp);
      }
  }
}

/*
 * killough 11/98
 *
 * Same as P_SetTarget() in p_tick.c, except that the target is nullified
 * first, so that no old target's reference count is decreased (when loading
 * savegames, old targets are indices, not really pointers to targets).
 */

static void P_SetNewTarget(mobj_t **mop, mobj_t *targ)
{
  *mop = NULL;
  P_SetTarget(mop, targ);
}

//
// P_UnArchiveThinkers
//
// 2/14/98 killough: substantially modified to fix savegame bugs
//

// savegame file stores ints in the corresponding * field; this function
// safely casts them back to int.
static int P_GetMobj(mobj_t* mi, size_t s)
{
  uintptr_t i = (uintptr_t)mi;
  if (i >= s)
  {
    I_Error("Corrupt savegame");
    return 0;                   /* nobody */
  }
  return (int)i;
}

void P_UnArchiveThinkers (void)
{
  thinker_t *th;
  mobj_t    **mobj_p;    // killough 2/14/98: Translation table
  size_t    size;        // killough 2/14/98: size of or index into table

  totallive = 0;
  // killough 3/26/98: Load boss brain state
  memcpy(&brain, save_p, sizeof brain);
  save_p += sizeof brain;

  // remove all the current thinkers
  for (th = thinkercap.next; th != &thinkercap; )
    {
      thinker_t *next = th->next;
      if (th->function.arg1 == (void (*)(void *))P_MobjThinker)
      {
        P_RemoveMobj ((mobj_t *) th);
        P_RemoveThinkerDelayed(th); // fix mobj leak
      }
      else
        Z_Free (th);
      th = next;
    }
  P_InitThinkers ();

  // killough 2/14/98: count number of thinkers by skipping through them
  {
    uint8_t *sp = save_p;     // save pointer and skip header
    for (size = 1; *save_p++ == tc_mobj; size++)  // killough 2/14/98
      {                     // skip all entries, adding up count
        PADSAVEP();
	/* cph 2006/07/30 - see comment below for change in layout of mobj_t */
        save_p += raven ? sizeof(mobj_t)
                        : sizeof(mobj_t)+3*sizeof(void*)-4*sizeof(fixed_t);
      }

    if (*--save_p != tc_end)
      I_Error ("P_UnArchiveThinkers: Unknown tclass %i in savegame", *save_p);

    // first table entry special: 0 maps to NULL
    *(mobj_p = malloc(size * sizeof *mobj_p)) = 0;   // table of pointers
    save_p = sp;           // restore save pointer
  }

  // read in saved thinkers
  P_StartPlaces((int)size);
  for (size = 1; *save_p++ == tc_mobj; size++)    // killough 2/14/98
    {
      mobj_t *mobj = Z_Malloc(sizeof(mobj_t), PU_LEVEL, NULL);

      // killough 2/14/98 -- insert pointers to thinkers into table, in order:
      mobj_p[size] = mobj;

      PADSAVEP();
      /* cph 2006/07/30 - 
       * The end of mobj_t changed from
       *  dbool   invisible;
       *  mobj_t* lastenemy;
       *  mobj_t* above_monster;
       *  mobj_t* below_monster;
       *  void* touching_sectorlist;
       * to
       *  mobj_t* lastenemy;
       *  void* touching_sectorlist;
       *  fixed_t PrevX, PrevY, PrevZ;
       * at prboom 2.4.4. There is code here to preserve the savegame format.
       *
       * touching_sectorlist is reconstructed anyway, so we now read in all 
       * but the last 5 words from the savegame (filling all but the last 2
       * fields of our current mobj_t. We then pull lastenemy from the 2nd of
       * the 5 leftover words, and skip the others.
       */
      if (raven)
      {
        /* full-struct layout; see the matching branch in P_ArchiveThinkers */
        memcpy (mobj, save_p, sizeof(mobj_t));
        save_p += sizeof(mobj_t);
        mobj->touching_sectorlist = NULL;
        mobj->user_vars = NULL;
        mobj->translation = NULL;
      }
      else
      {
      memcpy (mobj, save_p, sizeof(mobj_t)-2*sizeof(void*)-4*sizeof(fixed_t));
      save_p += sizeof(mobj_t)-sizeof(void*)-4*sizeof(fixed_t);
      memcpy (&(mobj->lastenemy), save_p, sizeof(void*));
      save_p += 4*sizeof(void*);
      /* The copy above stops short of the fields appended to mobj_t after the
       * historical savegame layout was frozen (the Heretic/Hexen action
       * special, tid, damage and floorclip, and the DECORATE user_vars and
       * translation pointers).  They are not in the stream, so the Z_Malloc'd
       * mobj keeps whatever happened to be in that memory -- which for a
       * recycled heap block is poison, not zero.  Left as is, a non-zero
       * user_vars makes P_RemoveMobj later Z_Free a garbage pointer (a stale
       * tid would also corrupt TID lookups, and a stale translation pointer
       * would feed the sprite renderer a wild table).  Zero everything from the
       * end of the copied region to the end of the struct. */
      {
        size_t copied = sizeof(mobj_t) - 2*sizeof(void*) - 4*sizeof(fixed_t);
        memset ((char *)mobj + copied, 0, sizeof(mobj_t) - copied);
      }
      }
      if (!raven && (other_tables || (unsigned)mobj->type >= (unsigned)num_mobj_types
            || (uintptr_t)mobj->state >= (uintptr_t)num_states))
        P_MendThing(mobj);
      mobj->state = states + (uintptr_t) mobj->state;

      if (mobj->player)
        (mobj->player = &players[(uintptr_t) mobj->player - 1]) -> mo = mobj;

      // avoid glitchy interpolation
      mobj->PrevX = mobj->x;
      mobj->PrevY = mobj->y;
      mobj->PrevZ = mobj->z;

      P_PlaceThing (mobj);
      mobj->info = &mobjinfo[mobj->type];

      // killough 2/28/98:
      // Fix for falling down into a wall after savegame loaded:
      //      mobj->floorz = mobj->subsector->sector->floorheight;
      //      mobj->ceilingz = mobj->subsector->sector->ceilingheight;

      mobj->thinker.function.arg1 = (void (*)(void *))P_MobjThinker;
      P_AddThinker (&mobj->thinker);

      if (!((mobj->flags ^ MF_COUNTKILL) & (MF_FRIEND | MF_COUNTKILL | MF_CORPSE)))
        totallive++;
    }

  // killough 2/14/98: adjust target and tracer fields, plus
  // lastenemy field, to correctly point to mobj thinkers.
  // NULL entries automatically handled by first table entry.
  //
  // killough 11/98: use P_SetNewTarget() to set fields

  for (th = thinkercap.next ; th != &thinkercap ; th=th->next)
    {
      P_SetNewTarget(&((mobj_t *) th)->target,
        mobj_p[P_GetMobj(((mobj_t *)th)->target,size)]);

      P_SetNewTarget(&((mobj_t *) th)->tracer,
        mobj_p[P_GetMobj(((mobj_t *)th)->tracer,size)]);

      P_SetNewTarget(&((mobj_t *) th)->lastenemy,
        mobj_p[P_GetMobj(((mobj_t *)th)->lastenemy,size)]);

      /* pointer-valued raven specials (see P_ArchiveThinkers) */
      if (raven)
      {
        int psf = P_PointerSpecialFields(((mobj_t *) th)->type);

        if (psf & PSF_SPECIAL1)
          P_SetNewTarget(&((mobj_t *) th)->special1.m,
            mobj_p[P_GetMobj(((mobj_t *) th)->special1.m, size)]);

        if (psf & PSF_SPECIAL2)
          P_SetNewTarget(&((mobj_t *) th)->special2.m,
            mobj_p[P_GetMobj(((mobj_t *) th)->special2.m, size)]);
      }
    }

  {  // killough 9/14/98: restore soundtargets
    int i;
    for (i = 0; i < numsectors; i++)
    {
      mobj_t *target;
      memcpy(&target, save_p, sizeof target);
      save_p += sizeof target;

      // Must verify soundtarget. See P_ArchiveThinkers.
      // Check if 'saved' soundtarget pointer was NULL
      // or otherwise invalid.  Cache the P_GetMobj() result so
      // the bounds check is unambiguously unsigned (the original
      // int >= size_t comparison flagged -Wsign-compare) and so
      // we don't run the same call twice on the success path.
      if (!target)
        sectors[i].soundtarget = 0;
      else
      {
        int idx = P_GetMobj(target, size);
        if (idx < 0 || (size_t)idx >= size)
          sectors[i].soundtarget = 0;
        else
          P_SetNewTarget(&sectors[i].soundtarget, mobj_p[idx]);
      }
    }
  }

  /* restore running ACS scripts (see the matching block in
   * P_ArchiveThinkers); needs the mobj table for the activator */
  if (hexen)
  {
    int acs_count;
    int i;

    memcpy(&acs_count, save_p, sizeof(acs_count));
    save_p += sizeof(acs_count);

    for (i = 0; i < acs_count; i++)
    {
      acs_t *acs = Z_Malloc(sizeof(acs_t), PU_LEVEL, NULL);

      PADSAVEP();
      memcpy(acs, save_p, sizeof(*acs));
      save_p += sizeof(*acs);

      P_SetNewTarget(&acs->activator,
        mobj_p[P_GetMobj(acs->activator, size)]);
      acs->line = acs->line ?
        &lines[(uintptr_t) acs->line - 1] : NULL;
      acs->thinker.function.arg1 = (void (*)(void *)) T_InterpretACS;
      P_AddThinker(&acs->thinker);
    }
  }

  free(mobj_p);    // free translation table

  /* ZDoom Doom-in-Hexen: rebuild the thing-id table from the restored
   * mobjs so Teleport(tid) keeps working after a load (the Hexen game
   * does the same from G_DoLoadGame). */
  if (map_format.zdoom)
    P_CreateTIDList();

  // killough 3/26/98: Spawn icon landings:
  if (gamemode == commercial)
    P_SpawnBrainTargets();
}

//
// P_ArchiveSpecials
//
enum {
  tc_ceiling,
  tc_door,
  tc_floor,
  tc_plat,
  tc_flash,
  tc_strobe,
  tc_glow,
  tc_elevator,    //jff 2/22/98 new elevator type thinker
  tc_scroll,      // killough 3/7/98: new scroll effect thinker
  tc_pusher,      // phares 3/22/98:  new push/pull effect thinker
  tc_flicker,     // killough 10/4/98
  tc_hexenplat,   // ZDoom/Hexen lift thinker (T_HexenPlatRaise, a plat_t)
  tc_pillar,      // ZDoom/Hexen pillar thinker (T_HexenBuildPillar)
  tc_hexenceiling,// ZDoom/Hexen ceiling (T_HexenMoveCeiling, a ceiling_t)
  tc_hexendoor,   // ZDoom/Hexen door (T_HexenVerticalDoor, a vldoor_t)
  tc_hexenlight,  // ZDoom/Hexen sector light (T_HexenLight, a light_t)
  tc_floorwaggle, // ZDoom/Hexen floor waggle (T_FloorWaggle, a planeWaggle_t)
  tc_rotatepoly,  // ZDoom/Hexen polyobject rotate (T_RotatePoly, a polyevent_t)
  tc_movepoly,    // ZDoom/Hexen polyobject move (T_MovePoly, a polyevent_t)
  tc_polydoor,    // ZDoom/Hexen polyobject door (T_PolyDoor, a polydoor_t)
  tc_endspecials
} specials_e;

/* The nine ZDoom/Hexen classes above were inserted before tc_endspecials,
 * which moved the terminator from 11 to 20.  A savegame written before that
 * (same version header) therefore ends its specials with a byte that now
 * reads as tc_hexenplat: the loader consumed a garbage plat_t and crashed.
 * The legacy mapping is total -- classes 0..10 are unchanged and a legacy
 * save cannot contain the hexen classes -- so old saves remain loadable if
 * the stream's era is known.  Detect it structurally: dry-walk the stream
 * under the current enum (fixed-size records, same PADSAVEP arithmetic);
 * a current-era stream reaches tc_endspecials cleanly, a legacy stream
 * derails almost immediately (its terminator byte reads a bogus record and
 * the following bytes stop looking like classes). */
#define TC_ENDSPECIALS_LEGACY 11

/* tc_scroll and tc_pusher are read (and written) WITHOUT the PADSAVEP
 * alignment every other class carries -- a historical prboom quirk the
 * stream walk must mirror exactly. */
static const uint8_t specials_pads[tc_endspecials] = {
  1, 1, 1, 1, 1, 1, 1, 1, 0 /* scroll */, 0 /* pusher */, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1,
};

static const size_t specials_size[tc_endspecials] = {
  sizeof(ceiling_t),     /* tc_ceiling      */
  sizeof(vldoor_t),      /* tc_door         */
  sizeof(floormove_t),   /* tc_floor        */
  sizeof(plat_t),        /* tc_plat         */
  sizeof(lightflash_t),  /* tc_flash        */
  sizeof(strobe_t),      /* tc_strobe       */
  sizeof(glow_t),        /* tc_glow         */
  sizeof(elevator_t),    /* tc_elevator     */
  sizeof(scroll_t),      /* tc_scroll       */
  sizeof(pusher_t),      /* tc_pusher       */
  sizeof(fireflicker_t), /* tc_flicker      */
  sizeof(plat_t),        /* tc_hexenplat    */
  sizeof(pillar_t),      /* tc_pillar       */
  sizeof(ceiling_t),     /* tc_hexenceiling */
  sizeof(vldoor_t),      /* tc_hexendoor    */
  sizeof(light_t),       /* tc_hexenlight   */
  sizeof(planeWaggle_t), /* tc_floorwaggle  */
  sizeof(polyevent_t),   /* tc_rotatepoly   */
  sizeof(polyevent_t),   /* tc_movepoly     */
  sizeof(polydoor_t),    /* tc_polydoor     */
};

/* Resolve an archived sector index, rejecting the savegame cleanly when it
 * is out of range -- a desynchronised stream (e.g. a save written by a build
 * with different struct layouts) otherwise walks wild pointers and crashes
 * instead of erroring like the other consistency checks in this path. */
/* Resolve an archived sector index; NULL marks an out-of-range index (a
 * desynchronised or incompatible stream) for the caller to reject cleanly. */
static sector_t *P_SectorFromSaveIndex(intptr_t idx, const char *what)
{
  if (idx < 0 || idx >= numsectors)
  {
    lprintf(LO_WARN, "P_UnArchiveSpecials: bad sector %ld in %s record "
            "(incompatible savegame)\n", (long) idx, what);
    return NULL;
  }
  return &sectors[idx];
}

static int P_SpecialsStreamIsCurrent(void)
{
  const uint8_t *p = save_p;
  long records = 0;
  while (p < save_end)
  {
    uint8_t b = *p++;
    if (b == tc_endspecials)
      return 1;
    if (b > tc_endspecials)
      return 0;
    if (specials_pads[b])
      p += (4 - ((uintptr_t) p & 3)) & 3;   /* PADSAVEP, where the case pads */
    p += specials_size[b];
    if (++records > 100000)
      return 0;
  }
  return 0;
}

//
// Things to handle:
//
// T_MoveCeiling, (ceiling_t: sector_t * swizzle), - active list
// T_VerticalDoor, (vldoor_t: sector_t * swizzle),
// T_MoveFloor, (floormove_t: sector_t * swizzle),
// T_LightFlash, (lightflash_t: sector_t * swizzle),
// T_StrobeFlash, (strobe_t: sector_t *),
// T_Glow, (glow_t: sector_t *),
// T_PlatRaise, (plat_t: sector_t *), - active list
// T_MoveElevator, (plat_t: sector_t *), - active list      // jff 2/22/98
// T_Scroll                                                 // killough 3/7/98
// T_Pusher                                                 // phares 3/22/98
// T_FireFlicker                                            // killough 10/4/98
//

void P_ArchiveSpecials (void)
{
  thinker_t *th;
  size_t    size = 0;          // killough

  // save off the current thinkers (memory size calculation -- killough)

  for (th = thinkercap.next ; th != &thinkercap ; th=th->next)
    if (!th->function.arg1)
      {
        platlist_t *pl;
        ceilinglist_t *cl;     //jff 2/22/98 need this for ceilings too now
        for (pl=activeplats; pl; pl=pl->next)
          if (pl->plat == (plat_t *) th)   // killough 2/14/98
            {
              size += 4+sizeof(plat_t);
              goto end;
            }
        for (cl=activeceilings; cl; cl=cl->next) // search for activeceiling
          if (cl->ceiling == (ceiling_t *) th)   //jff 2/22/98
            {
              size += 4+sizeof(ceiling_t);
              goto end;
            }
      end:;
      }
    else
      size +=
        th->function.arg1==(void (*)(void *))T_MoveCeiling  ? 4+sizeof(ceiling_t) :
        th->function.arg1==(void (*)(void *))T_VerticalDoor ? 4+sizeof(vldoor_t)  :
        th->function.arg1==(void (*)(void *))T_MoveFloor    ? 4+sizeof(floormove_t):
        th->function.arg1==(void (*)(void *))T_PlatRaise    ? 4+sizeof(plat_t)    :
        th->function.arg1==(void (*)(void *))T_LightFlash   ? 4+sizeof(lightflash_t):
        th->function.arg1==(void (*)(void *))T_StrobeFlash  ? 4+sizeof(strobe_t)  :
        th->function.arg1==(void (*)(void *))T_Glow         ? 4+sizeof(glow_t)    :
        th->function.arg1==(void (*)(void *))T_MoveElevator ? 4+sizeof(elevator_t):
        th->function.arg1==(void (*)(void *))T_Scroll       ? 4+sizeof(scroll_t)  :
        th->function.arg1==(void (*)(void *))T_Pusher       ? 4+sizeof(pusher_t)  :
        th->function.arg1==(void (*)(void *))T_FireFlicker? 4+sizeof(fireflicker_t) :
        th->function.arg1==(void (*)(void *))T_HexenPlatRaise   ? 4+sizeof(plat_t)   :
        th->function.arg1==(void (*)(void *))T_HexenBuildPillar ? 4+sizeof(pillar_t) :
        th->function.arg1==(void (*)(void *))T_HexenMoveCeiling ? 4+sizeof(ceiling_t):
        th->function.arg1==(void (*)(void *))T_HexenVerticalDoor? 4+sizeof(vldoor_t) :
        th->function.arg1==(void (*)(void *))T_HexenLight       ? 4+sizeof(light_t)  :
        th->function.arg1==(void (*)(void *))T_FloorWaggle      ? 4+sizeof(planeWaggle_t):
        th->function.arg1==(void (*)(void *))T_RotatePoly       ? 4+sizeof(polyevent_t):
        th->function.arg1==(void (*)(void *))T_MovePoly         ? 4+sizeof(polyevent_t):
        th->function.arg1==(void (*)(void *))T_PolyDoor         ? 4+sizeof(polydoor_t):
      0;

  CheckSaveGame(size + 1);    // killough; cph: +1 for the tc_endspecials

  // save off the current thinkers
  for (th=thinkercap.next; th!=&thinkercap; th=th->next)
    {
      if (!th->function.arg1)
        {
          platlist_t *pl;
          ceilinglist_t *cl;    //jff 2/22/98 add iter variable for ceilings

          // killough 2/8/98: fix plat original height bug.
          // Since acv==NULL, this could be a plat in stasis.
          // so check the active plats list, and save this
          // plat (jff: or ceiling) even if it is in stasis.

          for (pl=activeplats; pl; pl=pl->next)
            if (pl->plat == (plat_t *) th)      // killough 2/14/98
              goto plat;

          for (cl=activeceilings; cl; cl=cl->next)
            if (cl->ceiling == (ceiling_t *) th)      //jff 2/22/98
              goto ceiling;

          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_MoveCeiling)
        {
          ceiling_t tmp;
        ceiling:                               // killough 2/14/98
          *save_p++ = tc_ceiling;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.list = NULL;
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_VerticalDoor)
        {
          vldoor_t tmp;
          *save_p++ = tc_door;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          //jff 1/31/98 archive line remembered by door as well
          tmp.line = (line_t *) (tmp.line ? tmp.line-lines : -1);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_MoveFloor)
        {
          floormove_t tmp;
          *save_p++ = tc_floor;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_PlatRaise)
        {
          plat_t tmp;
        plat:   // killough 2/14/98: added fix for original plat height above
          *save_p++ = tc_plat;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.list = NULL;
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_LightFlash)
        {
          lightflash_t tmp;
          *save_p++ = tc_flash;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_StrobeFlash)
        {
          strobe_t tmp;
          *save_p++ = tc_strobe;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_Glow)
        {
          glow_t tmp;
          *save_p++ = tc_glow;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      // killough 10/4/98: save flickers
      if (th->function.arg1 == (void (*)(void *))T_FireFlicker)
        {
          fireflicker_t tmp;
          *save_p++ = tc_flicker;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      //jff 2/22/98 new case for elevators
      if (th->function.arg1 == (void (*)(void *))T_MoveElevator)
        {
          elevator_t tmp;               //jff 2/22/98
          *save_p++ = tc_elevator;
          PADSAVEOUT();
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      // killough 3/7/98: Scroll effect thinkers
      if (th->function.arg1 == (void (*)(void *))T_Scroll)
        {
          *save_p++ = tc_scroll;
          memcpy (save_p, th, sizeof(scroll_t));
          save_no_links(save_p);
          save_p += sizeof(scroll_t);
          continue;
        }

      // phares 3/22/98: Push/Pull effect thinkers

      if (th->function.arg1 == (void (*)(void *))T_Pusher)
        {
          pusher_t tmp;
          *save_p++ = tc_pusher;
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.source = NULL;    /* found again by its sector */
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(pusher_t);
          continue;
        }

      // ZDoom/Hexen lift: a plat_t driven by T_HexenPlatRaise.  Without this
      // an active lift (or one in stasis) was silently dropped from the save
      // and the size reserved above did not match, corrupting the stream.
      if (th->function.arg1 == (void (*)(void *))T_HexenPlatRaise)
        {
          plat_t tmp;
          *save_p++ = tc_hexenplat;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.list = NULL;
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      // ZDoom/Hexen pillar: a pillar_t driven by T_HexenBuildPillar
      if (th->function.arg1 == (void (*)(void *))T_HexenBuildPillar)
        {
          pillar_t tmp;
          *save_p++ = tc_pillar;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      // ZDoom/Hexen ceiling: a ceiling_t driven by T_HexenMoveCeiling
      if (th->function.arg1 == (void (*)(void *))T_HexenMoveCeiling)
        {
          ceiling_t tmp;
          *save_p++ = tc_hexenceiling;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.list = NULL;
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      // ZDoom/Hexen door: a vldoor_t driven by T_HexenVerticalDoor
      if (th->function.arg1 == (void (*)(void *))T_HexenVerticalDoor)
        {
          vldoor_t tmp;
          *save_p++ = tc_hexendoor;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          tmp.line = (line_t *) (tmp.line ? tmp.line-lines : -1);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      // ZDoom/Hexen sector light: a light_t driven by T_HexenLight
      if (th->function.arg1 == (void (*)(void *))T_HexenLight)
        {
          light_t tmp;
          *save_p++ = tc_hexenlight;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      // ZDoom/Hexen floor waggle: a planeWaggle_t driven by T_FloorWaggle
      if (th->function.arg1 == (void (*)(void *))T_FloorWaggle)
        {
          planeWaggle_t tmp;
          *save_p++ = tc_floorwaggle;
          PADSAVEOUT();
          /* fixups in an aligned local, then one memcpy out: save_p is
           * only 4-aligned and these structs hold pointers (UBSan) */
          memcpy (&tmp, th, sizeof(tmp));
          save_no_links(&tmp);
          tmp.sector = (sector_t *)(tmp.sector - sectors);
          memcpy (save_p, &tmp, sizeof(tmp));
          save_p += sizeof(tmp);
          continue;
        }

      /* ZDoom/Hexen polyobjects reference their polyobject by index, not by a
       * pointer, so they need no sector/pointer swizzle -- copy them whole. */
      if (th->function.arg1 == (void (*)(void *))T_RotatePoly)
        {
          *save_p++ = tc_rotatepoly;
          PADSAVEOUT();
          memcpy (save_p, th, sizeof(polyevent_t));
          save_no_links(save_p);
          save_p += sizeof(polyevent_t);
          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_MovePoly)
        {
          *save_p++ = tc_movepoly;
          PADSAVEOUT();
          memcpy (save_p, th, sizeof(polyevent_t));
          save_no_links(save_p);
          save_p += sizeof(polyevent_t);
          continue;
        }

      if (th->function.arg1 == (void (*)(void *))T_PolyDoor)
        {
          *save_p++ = tc_polydoor;
          PADSAVEOUT();
          memcpy (save_p, th, sizeof(polydoor_t));
          save_no_links(save_p);
          save_p += sizeof(polydoor_t);
          continue;
        }
    }

  // add a terminating marker
  *save_p++ = tc_endspecials;
}


//
// P_UnArchiveSpecials
//
int P_UnArchiveSpecials (void)
{
  uint8_t tclass;
  /* Which stream era this save carries (see the comment at the enum): a
   * pre-hexen-classes save terminates with TC_ENDSPECIALS_LEGACY and cannot
   * contain the hexen classes; a current save terminates with
   * tc_endspecials.  Without save_end (no bounded buffer) assume current. */
  const int current = save_end ? P_SpecialsStreamIsCurrent() : 1;
  const uint8_t terminator = current ? tc_endspecials : TC_ENDSPECIALS_LEGACY;

  // read in saved thinkers
  while ((tclass = *save_p++) != terminator)
  {
    if (tclass >= (current ? (uint8_t) tc_endspecials
                           : (uint8_t) TC_ENDSPECIALS_LEGACY))
    {
      lprintf(LO_WARN, "P_UnArchiveSpecials: unknown tclass %i in %s savegame\n",
              tclass, current ? "current" : "legacy");
      return -1;
    }
    if (save_end)
    {
      const uint8_t *rec = save_p;
      if (specials_pads[tclass])
        rec += (4 - ((uintptr_t) rec & 3)) & 3;
      if (rec + specials_size[tclass] > save_end)
      {
        lprintf(LO_WARN, "P_UnArchiveSpecials: truncated savegame (tclass %i)\n",
                tclass);
        return -1;
      }
    }
    switch (tclass)
      {
      case tc_ceiling:
        PADSAVEP();
        {
          ceiling_t *ceiling = Z_Malloc (sizeof(*ceiling), PU_LEVEL, NULL);
          memcpy (ceiling, save_p, sizeof(*ceiling));
          save_p += sizeof(*ceiling);
          if (!(ceiling->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)ceiling->sector, "ceiling")))
            return -1;
          ceiling->sector->ceilingdata = ceiling; //jff 2/22/98

          if (ceiling->thinker.function.arg1)
            ceiling->thinker.function.arg1 = (void (*)(void *))T_MoveCeiling;

          P_AddThinker (&ceiling->thinker);
          P_AddActiveCeiling(ceiling);
          break;
        }

      case tc_door:
        PADSAVEP();
        {
          vldoor_t *door = Z_Malloc (sizeof(*door), PU_LEVEL, NULL);
          memcpy (door, save_p, sizeof(*door));
          save_p += sizeof(*door);
          if (!(door->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)door->sector, "door")))
            return -1;

          //jff 1/31/98 unarchive line remembered by door as well
          door->line = (intptr_t)door->line!=-1? &lines[(uintptr_t)door->line] : NULL;

          door->sector->ceilingdata = door;       //jff 2/22/98
          door->thinker.function.arg1 = (void (*)(void *))T_VerticalDoor;
          P_AddThinker (&door->thinker);
          break;
        }

      case tc_floor:
        PADSAVEP();
        {
          floormove_t *floor = Z_Malloc (sizeof(*floor), PU_LEVEL, NULL);
          memcpy (floor, save_p, sizeof(*floor));
          save_p += sizeof(*floor);
          if (!(floor->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)floor->sector, "floor")))
            return -1;
          floor->sector->floordata = floor; //jff 2/22/98
          floor->thinker.function.arg1 = (void (*)(void *))T_MoveFloor;
          P_AddThinker (&floor->thinker);
          break;
        }

      case tc_plat:
        PADSAVEP();
        {
          plat_t *plat = Z_Malloc (sizeof(*plat), PU_LEVEL, NULL);
          memcpy (plat, save_p, sizeof(*plat));
          save_p += sizeof(*plat);
          if (!(plat->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)plat->sector, "plat")))
            return -1;
          plat->sector->floordata = plat; //jff 2/22/98

          if (plat->thinker.function.arg1)
            plat->thinker.function.arg1 = (void (*)(void *))T_PlatRaise;

          P_AddThinker (&plat->thinker);
          P_AddActivePlat(plat);
          break;
        }

      case tc_flash:
        PADSAVEP();
        {
          lightflash_t *flash = Z_Malloc (sizeof(*flash), PU_LEVEL, NULL);
          memcpy (flash, save_p, sizeof(*flash));
          save_p += sizeof(*flash);
          if (!(flash->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)flash->sector, "flash")))
            return -1;
          flash->thinker.function.arg1 = (void (*)(void *))T_LightFlash;
          P_AddThinker (&flash->thinker);
          break;
        }

      case tc_strobe:
        PADSAVEP();
        {
          strobe_t *strobe = Z_Malloc (sizeof(*strobe), PU_LEVEL, NULL);
          memcpy (strobe, save_p, sizeof(*strobe));
          save_p += sizeof(*strobe);
          if (!(strobe->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)strobe->sector, "strobe")))
            return -1;
          strobe->thinker.function.arg1 = (void (*)(void *))T_StrobeFlash;
          P_AddThinker (&strobe->thinker);
          break;
        }

      case tc_glow:
        PADSAVEP();
        {
          glow_t *glow = Z_Malloc (sizeof(*glow), PU_LEVEL, NULL);
          memcpy (glow, save_p, sizeof(*glow));
          save_p += sizeof(*glow);
          if (!(glow->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)glow->sector, "glow")))
            return -1;
          glow->thinker.function.arg1 = (void (*)(void *))T_Glow;
          P_AddThinker (&glow->thinker);
          break;
        }

      case tc_flicker:           // killough 10/4/98
        PADSAVEP();
        {
          fireflicker_t *flicker = Z_Malloc (sizeof(*flicker), PU_LEVEL, NULL);
          memcpy (flicker, save_p, sizeof(*flicker));
          save_p += sizeof(*flicker);
          if (!(flicker->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)flicker->sector, "flicker")))
            return -1;
          flicker->thinker.function.arg1 = (void (*)(void *))T_FireFlicker;
          P_AddThinker (&flicker->thinker);
          break;
        }

        //jff 2/22/98 new case for elevators
      case tc_elevator:
        PADSAVEP();
        {
          elevator_t *elevator = Z_Malloc (sizeof(*elevator), PU_LEVEL, NULL);
          memcpy (elevator, save_p, sizeof(*elevator));
          save_p += sizeof(*elevator);
          if (!(elevator->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)elevator->sector, "elevator")))
            return -1;
          elevator->sector->floordata = elevator; //jff 2/22/98
          elevator->sector->ceilingdata = elevator; //jff 2/22/98
          elevator->thinker.function.arg1 = (void (*)(void *))T_MoveElevator;
          P_AddThinker (&elevator->thinker);
          break;
        }

      case tc_scroll:       // killough 3/7/98: scroll effect thinkers
        {
          scroll_t *scroll = Z_Malloc (sizeof(scroll_t), PU_LEVEL, NULL);
          memcpy (scroll, save_p, sizeof(scroll_t));
          save_p += sizeof(scroll_t);
          scroll->thinker.function.arg1 = (void (*)(void *))T_Scroll;
          P_AddThinker(&scroll->thinker);
          break;
        }

      case tc_pusher:   // phares 3/22/98: new Push/Pull effect thinkers
        {
          pusher_t *pusher = Z_Malloc (sizeof(pusher_t), PU_LEVEL, NULL);
          memcpy (pusher, save_p, sizeof(pusher_t));
          save_p += sizeof(pusher_t);
          pusher->thinker.function.arg1 = (void (*)(void *))T_Pusher;
          pusher->source = P_GetPushThing(pusher->affectee);
          P_AddThinker(&pusher->thinker);
          break;
        }

      case tc_hexenplat:
        PADSAVEP();
        {
          plat_t *plat = Z_Malloc (sizeof(*plat), PU_LEVEL, NULL);
          memcpy (plat, save_p, sizeof(*plat));
          save_p += sizeof(*plat);
          if (!(plat->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)plat->sector, "plat")))
            return -1;
          plat->sector->floordata = plat;

          if (plat->thinker.function.arg1)
            plat->thinker.function.arg1 = (void (*)(void *))T_HexenPlatRaise;

          P_AddThinker (&plat->thinker);
          P_AddActivePlat(plat);
          break;
        }

      case tc_pillar:
        PADSAVEP();
        {
          pillar_t *pillar = Z_Malloc (sizeof(*pillar), PU_LEVEL, NULL);
          memcpy (pillar, save_p, sizeof(*pillar));
          save_p += sizeof(*pillar);
          if (!(pillar->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)pillar->sector, "pillar")))
            return -1;
          pillar->sector->floordata = pillar;
          pillar->thinker.function.arg1 = (void (*)(void *))T_HexenBuildPillar;
          P_AddThinker (&pillar->thinker);
          break;
        }

      case tc_hexenceiling:
        PADSAVEP();
        {
          ceiling_t *ceiling = Z_Malloc (sizeof(*ceiling), PU_LEVEL, NULL);
          memcpy (ceiling, save_p, sizeof(*ceiling));
          save_p += sizeof(*ceiling);
          if (!(ceiling->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)ceiling->sector, "ceiling")))
            return -1;
          ceiling->sector->ceilingdata = ceiling;
          if (ceiling->thinker.function.arg1)
            ceiling->thinker.function.arg1 = (void (*)(void *))T_HexenMoveCeiling;
          P_AddThinker (&ceiling->thinker);
          P_AddActiveCeiling(ceiling);
          break;
        }

      case tc_hexendoor:
        PADSAVEP();
        {
          vldoor_t *door = Z_Malloc (sizeof(*door), PU_LEVEL, NULL);
          memcpy (door, save_p, sizeof(*door));
          save_p += sizeof(*door);
          if (!(door->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)door->sector, "door")))
            return -1;
          /* an older state has an address here */
          door->line = (uintptr_t)door->line < (uintptr_t)numlines
             ? &lines[(uintptr_t)door->line] : NULL;
          door->sector->ceilingdata = door;
          door->thinker.function.arg1 = (void (*)(void *))T_HexenVerticalDoor;
          P_AddThinker (&door->thinker);
          break;
        }

      case tc_hexenlight:
        PADSAVEP();
        {
          light_t *light = Z_Malloc (sizeof(*light), PU_LEVEL, NULL);
          memcpy (light, save_p, sizeof(*light));
          save_p += sizeof(*light);
          if (!(light->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)light->sector, "light")))
            return -1;
          light->thinker.function.arg1 = (void (*)(void *))T_HexenLight;
          P_AddThinker (&light->thinker);
          break;
        }

      case tc_floorwaggle:
        PADSAVEP();
        {
          planeWaggle_t *waggle = Z_Malloc (sizeof(*waggle), PU_LEVEL, NULL);
          memcpy (waggle, save_p, sizeof(*waggle));
          save_p += sizeof(*waggle);
          if (!(waggle->sector = P_SectorFromSaveIndex((intptr_t)(uintptr_t)waggle->sector, "waggle")))
            return -1;
          waggle->sector->floordata = waggle;
          waggle->thinker.function.arg1 = (void (*)(void *))T_FloorWaggle;
          P_AddThinker (&waggle->thinker);
          break;
        }

      case tc_rotatepoly:
        PADSAVEP();
        {
          polyevent_t *pe = Z_Malloc (sizeof(*pe), PU_LEVEL, NULL);
          memcpy (pe, save_p, sizeof(*pe));
          save_p += sizeof(*pe);
          pe->thinker.function.arg1 = (void (*)(void *))T_RotatePoly;
          P_AddThinker (&pe->thinker);
          PO_SetMover(pe->polyobj, &pe->thinker);
          break;
        }

      case tc_movepoly:
        PADSAVEP();
        {
          polyevent_t *pe = Z_Malloc (sizeof(*pe), PU_LEVEL, NULL);
          memcpy (pe, save_p, sizeof(*pe));
          save_p += sizeof(*pe);
          pe->thinker.function.arg1 = (void (*)(void *))T_MovePoly;
          P_AddThinker (&pe->thinker);
          PO_SetMover(pe->polyobj, &pe->thinker);
          break;
        }

      case tc_polydoor:
        PADSAVEP();
        {
          polydoor_t *pd = Z_Malloc (sizeof(*pd), PU_LEVEL, NULL);
          memcpy (pd, save_p, sizeof(*pd));
          save_p += sizeof(*pd);
          pd->thinker.function.arg1 = (void (*)(void *))T_PolyDoor;
          P_AddThinker (&pd->thinker);
          PO_SetMover(pd->polyobj, &pd->thinker);
          break;
        }

      default:
        I_Error("P_UnarchiveSpecials: Unknown tclass %i in savegame", tclass);
      }
  }
  return 0;
}

// killough 2/16/98: save/restore random number generator state information

void P_ArchiveRNG(void)
{
  CheckSaveGame(sizeof rng);
  memcpy(save_p, &rng, sizeof rng);
  save_p += sizeof rng;
}

void P_UnArchiveRNG(void)
{
  memcpy(&rng, save_p, sizeof rng);
  save_p += sizeof rng;
}

// killough 2/22/98: Save/restore automap state
// killough 2/22/98: Save/restore automap state
void P_ArchiveMap(void)
{
  int zero = 0, one = 1;
  CheckSaveGame(2 * sizeof zero + sizeof markpointnum +
                markpointnum * sizeof *markpoints +
                sizeof automapmode + sizeof one);

  memcpy(save_p, &automapmode, sizeof automapmode);
  save_p += sizeof automapmode;
  memcpy(save_p, &one, sizeof one);   // CPhipps - used to be viewactive, now
  save_p += sizeof one;               // that's worked out locally by D_Display
  memcpy(save_p, &zero, sizeof zero); // CPhipps - used to be followplayer
  save_p += sizeof zero;              //  that is now part of automapmode
  memcpy(save_p, &zero, sizeof zero); // CPhipps - used to be automap_grid, ditto
  save_p += sizeof zero;
  memcpy(save_p, &markpointnum, sizeof markpointnum);
  save_p += sizeof markpointnum;

  if (markpointnum)
    {
      memcpy(save_p, markpoints, sizeof *markpoints * markpointnum);
      save_p += markpointnum * sizeof *markpoints;
    }
}

void P_UnArchiveMap(void)
{
  int unused;
  memcpy(&automapmode, save_p, sizeof automapmode);
  save_p += sizeof automapmode;
  memcpy(&unused, save_p, sizeof unused);
  save_p += sizeof unused;
  memcpy(&unused, save_p, sizeof unused);
  save_p += sizeof unused;
  memcpy(&unused, save_p, sizeof unused);
  save_p += sizeof unused;

  if (automapmode & am_active)
    AM_Start();

  memcpy(&markpointnum, save_p, sizeof markpointnum);
  save_p += sizeof markpointnum;

  if (markpointnum < 0)
    markpointnum = 0;
  if (markpointnum)
    {
      /* the zone's, as in AM_addMark */
      while (markpointnum >= markpointnum_max)
        markpoints = Z_Realloc(markpoints, sizeof *markpoints *
         (markpointnum_max = markpointnum_max ? markpointnum_max*2 : 16),
         PU_STATIC, 0);
      memcpy(markpoints, save_p, markpointnum * sizeof *markpoints);
      save_p += markpointnum * sizeof *markpoints;
    }
}



/* ======================================================================
 * Hexen world state: ACS variables and the deferred-script store, the
 * per-map script table, polyobjects, and active sound sequences.  All of
 * this matches the vanilla save layout in spirit; every block is gated on
 * hexen so doom and heretic savegames are byte-identical to before.
 * ====================================================================== */

static void P_SaveInt(int v)
{
  memcpy(save_p, &v, sizeof(v));
  save_p += sizeof(v);
}

static int P_LoadInt(void)
{
  int v;

  memcpy(&v, save_p, sizeof(v));
  save_p += sizeof(v);
  return v;
}

/* world variables + scripts deferred for other hub maps */

void P_ArchiveACS(void)
{
  size_t size;

  if (!hexen)
    return;

  size = sizeof(WorldVars) + sizeof(ACSStore);
  CheckSaveGame(size);

  memcpy(save_p, WorldVars, sizeof(WorldVars));
  save_p += sizeof(WorldVars);
  memcpy(save_p, ACSStore, sizeof(ACSStore));
  save_p += sizeof(ACSStore);
}

void P_UnArchiveACS(void)
{
  if (!hexen)
    return;

  memcpy(WorldVars, save_p, sizeof(WorldVars));
  save_p += sizeof(WorldVars);
  memcpy(ACSStore, save_p, sizeof(ACSStore));
  save_p += sizeof(ACSStore);
}

/* per-script state (suspended/terminating, wait values) + map variables */

void P_ArchiveScripts(void)
{
  size_t size;

  if (!hexen)
    return;

  size = sizeof(*ACSInfo) * ACScriptCount + sizeof(MapVars);
  CheckSaveGame(size);

  if (ACScriptCount)
    memcpy(save_p, ACSInfo, sizeof(*ACSInfo) * ACScriptCount);
  save_p += sizeof(*ACSInfo) * ACScriptCount;
  memcpy(save_p, MapVars, sizeof(MapVars));
  save_p += sizeof(MapVars);
}

void P_UnArchiveScripts(void)
{
  if (!hexen)
    return;

  if (ACScriptCount)
    memcpy(ACSInfo, save_p, sizeof(*ACSInfo) * ACScriptCount);
  save_p += sizeof(*ACSInfo) * ACScriptCount;
  memcpy(MapVars, save_p, sizeof(MapVars));
  save_p += sizeof(MapVars);
}

/* polyobjects: per-seg geometry plus the rotation/translation state */

static void P_ArchiveVertex(vertex_t *v)
{
  P_SaveInt(v->x);
  P_SaveInt(v->y);
}

static void P_UnArchiveVertex(vertex_t *v)
{
  v->x = P_LoadInt();
  v->y = P_LoadInt();
}

static void P_ArchivePolys(void)
{
  int i;

  for (i = 0; i < po_NumPolyobjs; i++)
  {
    int seg_i;
    polyobj_t *po;

    po = &polyobjs[i];

    CheckSaveGame(po->numsegs * 13 * sizeof(int) + 3 * sizeof(int));

    for (seg_i = 0; seg_i < po->numsegs; ++seg_i)
    {
      seg_t *seg;
      line_t *line;

      seg = po->segs[seg_i];
      line = seg->linedef;

      P_ArchiveVertex(seg->v1);
      P_ArchiveVertex(seg->v2);

      P_SaveInt(seg->angle);
      P_SaveInt(line->slopetype);
      P_SaveInt(line->bbox[0]);
      P_SaveInt(line->bbox[1]);
      P_SaveInt(line->bbox[2]);
      P_SaveInt(line->bbox[3]);
      P_SaveInt(line->dx);
      P_SaveInt(line->dy);

      P_ArchiveVertex(&po->originalPts[seg_i]);
      P_ArchiveVertex(&po->prevPts[seg_i]);
    }

    P_SaveInt(po->angle);
    P_SaveInt(po->startSpot.x);
    P_SaveInt(po->startSpot.y);
  }
}

static void P_UnArchivePolys(void)
{
  void UnLinkPolyobj(polyobj_t *po);
  void LinkPolyobj(polyobj_t *po);
  void ResetPolySubSector(polyobj_t *po);

  int i;

  for (i = 0; i < po_NumPolyobjs; i++)
  {
    int seg_i;
    polyobj_t *po;

    po = &polyobjs[i];

    UnLinkPolyobj(po);

    for (seg_i = 0; seg_i < po->numsegs; ++seg_i)
    {
      seg_t *seg;
      line_t *line;

      seg = po->segs[seg_i];
      line = seg->linedef;

      P_UnArchiveVertex(seg->v1);
      P_UnArchiveVertex(seg->v2);

      seg->angle = P_LoadInt();
      line->slopetype = P_LoadInt();
      line->bbox[0] = P_LoadInt();
      line->bbox[1] = P_LoadInt();
      line->bbox[2] = P_LoadInt();
      line->bbox[3] = P_LoadInt();
      line->dx = P_LoadInt();
      line->dy = P_LoadInt();

      P_UnArchiveVertex(&po->originalPts[seg_i]);
      P_UnArchiveVertex(&po->prevPts[seg_i]);
    }

    po->angle = P_LoadInt();
    po->startSpot.x = P_LoadInt();
    po->startSpot.y = P_LoadInt();

    LinkPolyobj(po);
    ResetPolySubSector(po);
  }
}

void P_ArchivePolyobjs(void)
{
  if (hexen)
    P_ArchivePolys();
}

void P_UnArchivePolyobjs(void)
{
  if (hexen)
    P_UnArchivePolys();
}

/* active sound sequences: which script, where in it, and what it's
 * attached to (a sector's sound origin or a polyobj's start spot) */

void P_ArchiveSounds(void)
{
  seqnode_t *node;
  sector_t *sec;
  int difference;
  int i;

  if (!hexen)
    return;

  CheckSaveGame(sizeof(int) + ActiveSequences * (6 * sizeof(int) + 1));
  P_SaveInt(ActiveSequences);

  /* the last first: each one started goes to the front of the list, so
   * loading them that way round gives the list as it was */
  node = SequenceListHead;
  while (node && node->next)
    node = node->next;

  for (; node; node = node->prev)
  {
    P_SaveInt(node->sequence);
    P_SaveInt(node->delayTics);
    P_SaveInt(node->volume);

    difference = SN_GetSequenceOffset(node->sequence, node->sequencePtr);
    P_SaveInt(difference);
    P_SaveInt(node->currentSoundID);

    for (i = 0; i < po_NumPolyobjs; i++)
    {
      if (node->mobj == (mobj_t *) &polyobjs[i].startSpot)
        break;
    }

    if (i == po_NumPolyobjs)
    {                  /* sound is attached to a sector, not a polyobj */
      sec = R_PointInSubsector(node->mobj->x, node->mobj->y)->sector;
      difference = (int) (sec - sectors);
      *save_p++ = 0;   /* 0 -- sector sound origin */
    }
    else
    {
      difference = i;
      *save_p++ = 1;   /* 1 -- polyobj sound origin */
    }

    P_SaveInt(difference);
  }
}

void P_UnArchiveSounds(void)
{
  int i;
  int numSequences;
  int sequence;
  int delayTics;
  int volume;
  int seqOffset;
  int soundID;
  byte polySnd;
  int secNum;
  int seq_count;
  mobj_t *sndMobj;

  if (!hexen)
    return;

  SN_StopAllSequences();

  numSequences = P_LoadInt();

  i = 0;
  while (i < numSequences)
  {
    sequence = P_LoadInt();
    delayTics = P_LoadInt();
    volume = P_LoadInt();
    seqOffset = P_LoadInt();
    soundID = P_LoadInt();
    polySnd = *save_p++;
    secNum = P_LoadInt();

    if (!polySnd)
      sndMobj = (mobj_t *) &sectors[secNum].soundorg;
    else
      sndMobj = (mobj_t *) &polyobjs[secNum].startSpot;

    /* SN_StartSequence prepends, so the just-started node is index 0;
     * indexing by i here would apply each record's saved position to an
     * earlier sequence's node, walking shorter scripts out of bounds. */
    seq_count = ActiveSequences;
    SN_StartSequence(sndMobj, sequence);
    if (ActiveSequences > seq_count)
      SN_ChangeNodeData(0, seqOffset, delayTics, volume, soundID);
    i++;
  }
}

/* ---- ZDoom maps ----------------------------------------------------------
 *
 * After everything else, and before the last byte.  Things go by their place
 * among the things, as they do in P_RestSave. */

#define ZDOOM_MARK 'Z'
#define ZDOOM_THING 10              /* words of one, before its variables */

void P_SaveWords(const void *words, size_t count)
{
  CheckSaveGame(count * sizeof(int));
  memcpy(save_p, words, count * sizeof(int));
  save_p += count * sizeof(int);
}

size_t P_WordsLeft(void)
{
  return save_end && save_p < save_end ? (size_t)(save_end - save_p) / sizeof(int) : 0;
}

void P_LoadWords(void *words, size_t count)
{
  size_t left = P_WordsLeft(), take = count < left ? count : left;

  memcpy(words, save_p, take * sizeof(int));
  memset((int *)words + take, 0, (count - take) * sizeof(int));
  save_p += take * sizeof(int);
}

int P_LoadWord(void)
{
  int v;
  P_LoadWords(&v, 1);
  return v;
}

void P_SaveText(const char *text)
{
  size_t len = strlen(text);

  CheckSaveGame(len + 2 * sizeof(int));
  P_SaveInt((int)len);
  memcpy(save_p, text, len);
  save_p += len;
  for (; len & (sizeof(int) - 1); len++)
    *save_p++ = 0;
}

void P_LoadText(char *text, size_t size)
{
  size_t len = (size_t)P_LoadWord(), take, words;

  if (len > P_WordsLeft() * sizeof(int))
    len = 0;
  words = (len + sizeof(int) - 1) / sizeof(int);
  if (text)
  {
    take = len < size - 1 ? len : size - 1;
    memcpy(text, save_p, take);
    memset(text + take, 0, size - take);
  }
  save_p += words * sizeof(int);
}

/* A table of colours: 0 none, or one of DECORATE's or of the scripts'. */
static int P_NameTranslation(const uint8_t *table)
{
  int i;

  if (!table)
    return 0;
  if (U_DecorateTranslationOK(table))
    return 1 + (int)((table - U_DecorateTranslation(0)) / 256);
  i = Z_ACSTranslationId(table);
  return i < 0 ? 0 : -1 - i;
}

static const uint8_t *P_FindTranslation(int name)
{
  return !name ? NULL : name > 0 ? U_DecorateTranslation(name - 1)
       : Z_ACSTranslation(-1 - name);
}

/* 1 if there is anything to say of it */
static int P_ZDoomThing(const mobj_t *mo, int *w)
{
  int i, any = 0;

  w[1] = mo->tid;
  w[2] = mo->special;
  memcpy(w + 3, mo->special_args, 5 * sizeof(int));
  w[8] = P_NameTranslation(mo->translation);
  w[9] = mo->user_vars ? U_DecorateUserVarCount(mo->type) : 0;
  for (i = 1; i < ZDOOM_THING; i++)
    any |= w[i];
  return any != 0;
}

/* lines a script gave other arguments: Hexen's do as well */
int line_args_changed;

void P_NoteLineArgs(line_t *line)
{
  line_args_changed += !line->args_changed;
  line->args_changed = 1;
}

static void P_ArchiveLineArgs(void)
{
  int i, count = line_args_changed;

  P_SaveWords(&count, 1);
  for (i = 0; i < numlines && count; i++)
    if (lines[i].args_changed)
    {
      P_SaveWords(&i, 1);
      P_SaveWords(lines[i].args, 5);
      count--;
    }
}

static void P_UnArchiveLineArgs(void)
{
  int w[6], count;

  for (count = P_LoadWord(); count > 0 && P_WordsLeft(); count--)
  {
    P_LoadWords(w, 6);
    if (w[0] >= 0 && w[0] < numlines)
    {
      memcpy(lines[w[0]].args, w + 1, 5 * sizeof(int));
      P_NoteLineArgs(&lines[w[0]]);
    }
  }
}

void P_ArchiveZDoom(void)
{
  thinker_t *th;
  int        w[ZDOOM_THING], i, count = 0, any;
  size_t     since;

  if (hexen && line_args_changed)
  {
    CheckSaveGame(8);
    *save_p++ = ZDOOM_MARK;
    PADSAVEOUT();
    P_ArchiveLineArgs();
  }
  if (raven)
    return;
  any = map_format.zdoom || Z_ACSActive();
  for (th = thinkercap.next; th != &thinkercap; th = th->next)
    if (th->function.arg1 == (void (*)(void *))P_MobjThinker)
    {
      ((mobj_t *)th)->archiveNum = count++;
      if (!any)
        any = P_ZDoomThing((mobj_t *)th, w);
    }
  if (!any)
    return;

  CheckSaveGame(8);
  *save_p++ = ZDOOM_MARK;
  PADSAVEOUT();

  /* How many there are is known after them.  The buffer may have moved by
   * then, but not how far back their number is. */
  count = 0;
  since = 1;
  P_SaveWords(&count, 1);
  for (th = thinkercap.next; th != &thinkercap; th = th->next)
    if (th->function.arg1 == (void (*)(void *))P_MobjThinker
        && P_ZDoomThing((mobj_t *)th, w))
    {
      w[0] = ((mobj_t *)th)->archiveNum;
      P_SaveWords(w, ZDOOM_THING);
      if (w[9])
        P_SaveWords(((mobj_t *)th)->user_vars, w[9]);
      since += ZDOOM_THING + w[9];
      count++;
    }
  memcpy(save_p - since * sizeof(int), &count, sizeof(count));
  /* the order they are found in by their ids */
  count = P_TIDListSize();
  P_SaveWords(&count, 1);
  for (i = 0; i < count; i++)
  {
    const mobj_t *mo = P_TIDListGet(i);
    any = mo ? mo->archiveNum : -1;
    P_SaveWords(&any, 1);
  }

  P_ArchiveLineArgs();
  P_SaveWords(&skytexture, 1);

  count = map_format.polyobjs ? po_NumPolyobjs : 0;
  P_SaveWords(&count, 1);
  if (count)
    P_ArchivePolys();
  Z_ACSArchive();
}

void P_UnArchiveZDoom(void)
{
  thinker_t *th;
  mobj_t   **things;
  int        w[ZDOOM_THING], i, count, size = 0;

  if (heretic)
    return;
  if (!P_WordsLeft() || *save_p != ZDOOM_MARK)
  {
    /* there are none, or they are not known */
    if (!hexen)
    {
      Z_ACSForget();
      P_CreateTIDList();
    }
    return;
  }
  save_p++;
  PADSAVEP();
  if (hexen)
  {
    P_UnArchiveLineArgs();
    return;
  }

  for (th = thinkercap.next; th != &thinkercap; th = th->next)
    size += th->function.arg1 == (void (*)(void *))P_MobjThinker;
  things = malloc((size + 1) * sizeof(*things));
  for (i = 0, th = thinkercap.next; th != &thinkercap; th = th->next)
    if (th->function.arg1 == (void (*)(void *))P_MobjThinker)
      things[i++] = (mobj_t *)th;

  for (count = P_LoadWord(); count > 0 && P_WordsLeft(); count--)
  {
    mobj_t *mo;

    P_LoadWords(w, ZDOOM_THING);
    mo = w[0] >= 0 && w[0] < size ? things[w[0]] : NULL;
    if (mo)
    {
      mo->tid     = (short)w[1];
      mo->special = (short)w[2];
      memcpy(mo->special_args, w + 3, 5 * sizeof(int));
      mo->translation = P_FindTranslation(w[8]);
    }
    if (w[9] > 0 && (size_t)w[9] <= P_WordsLeft())
    {
      if (mo && w[9] == U_DecorateUserVarCount(mo->type))
      {
        mo->user_vars = Z_Malloc(w[9] * sizeof(int), PU_LEVEL, NULL);
        P_LoadWords(mo->user_vars, w[9]);
      }
      else
        save_p += w[9] * sizeof(int);
    }
  }
  P_CreateTIDList();                /* clears it, if there are none */
  count = P_LoadWord();
  for (i = 0; i < count && P_WordsLeft(); i++)
  {
    int n = P_LoadWord();
    P_TIDListPut(i, n >= 0 && n < size ? things[n] : NULL);
  }

  P_UnArchiveLineArgs();
  i = P_LoadWord();
  if (i > 0 && i < numtextures)
    skytexture = i;

  if (P_LoadWord() == (map_format.polyobjs ? po_NumPolyobjs : 0))
  {
    if (map_format.polyobjs && po_NumPolyobjs)
      P_UnArchivePolys();
    Z_ACSUnArchive(things, size);
  }
  else
    I_Error("P_UnArchiveZDoom: the savegame is of another map");
  free(things);
}

/* The names of the wall textures that are used as flats, by their numbers in
 * this level: nothing where there are none. */
#define FLATS_MARK 'F'

void P_ArchiveFlats(void)
{
  const char *name;
  int         i, count = R_SyntheticFlatNames(&name, -1);

  if (!count)
    return;
  CheckSaveGame(16 + (size_t)count * 8);
  *save_p++ = FLATS_MARK;
  PADSAVEOUT();
  P_SaveWords(&count, 1);
  for (i = 0; i < count; i++)
  {
    R_SyntheticFlatNames(&name, i);
    memcpy(save_p, name, 8);
    save_p += 8;
  }
}

void P_UnArchiveFlats(void)
{
  int count;

  if (!P_WordsLeft() || *save_p != FLATS_MARK)
  {
    R_LoadSyntheticFlats(NULL, 0);
    return;
  }
  save_p++;
  PADSAVEP();
  count = P_LoadWord();
  if (count < 0 || (size_t)count > P_WordsLeft() / 2)
    return;
  R_LoadSyntheticFlats((const char *)save_p, count);
  save_p += (size_t)count * 8;
}

/* ---- what a savegame has no place for ------------------------------------
 *
 * and a save state does: words, after its other tables.  A thing is named
 * by its archiveNum, -1 for none.  The scroll of a floor or ceiling, the
 * stairs being built, the MUSINFO thing whose song is about to start, the
 * players' bodies and the items that are to come back are all begun anew by
 * the level a load sets up.  A message said since the last tic is shown at
 * the next one, and what the last move bumped into is asked for by Raven's
 * things. */

#define REST_SAID   128             /* bytes of it */
#define REST_SAY    (13 + SAVEDESCLEN / 4)
#define REST_HEAD   (REST_SAY + REST_SAID / 4)
#define REST_SECTOR 8

/* room for as many words as there may ever be */
int P_RestCount(void)
{
  return REST_HEAD + ITEMQUESIZE * 4
       + (bodyquesize > 0 ? bodyquesize : 0)
       + (gamestate == GS_LEVEL ? numsectors * REST_SECTOR : 0);
}

static int P_RestThing(const mobj_t *mo)
{
  return mo && mo->thinker.function.arg1 == (void (*)(void *))P_MobjThinker
       ? mo->archiveNum : -1;
}

/* the words may be at any address */
static int32_t P_RestGet(const unsigned char *in, int i)
{
  int32_t v;
  memcpy(&v, in + (size_t)i * sizeof(v), sizeof(v));
  return v;
}

static void P_RestPut(unsigned char *out, int i, int32_t v)
{
  memcpy(out + (size_t)i * sizeof(v), &v, sizeof(v));
}

int P_RestSave(unsigned char *out)
{
  int i, k, words[4], bodies = 0, n = REST_HEAD, at;
  const char *said;

  memset(out, 0, REST_HEAD * sizeof(int32_t));
  P_RestPut(out, 0, paused);
  P_RestPut(out, 1, secretexit);
  P_TorchState(words, 0);
  P_RestPut(out, 2, words[0]);
  P_RestPut(out, 3, words[0] ? words[1] : 0);
  for (i = 0; i < SAVEDESCLEN && savedescription[i]; i++)
    out[13 * sizeof(int32_t) + i] = (unsigned char)savedescription[i];
  P_RestPut(out, 11, message_dontfuckwithme);
  P_RestPut(out, 12, -1);
  said = players[displayplayer].message;
  for (i = 0; said && said[i] && i < REST_SAID - 1; i++)
    out[REST_SAY * sizeof(int32_t) + i] = (unsigned char)said[i];
  if (gamestate != GS_LEVEL)
    return n;

  P_RestPut(out, 4, P_RestThing(musinfo.mapthing));
  P_RestPut(out, 5, P_RestThing(musinfo.lastmapthing));
  P_RestPut(out, 6, musinfo.tics);
  if (deathmatch == 2)              /* nor is the queue looked at else */
  {
    k = P_ItemQueue(0, words, -1);
    P_RestPut(out, 7, k);
    for (i = 0; i < k; i++)
    {
      P_ItemQueue(i, words, -1);
      for (at = 0; at < 4; at++)
        P_RestPut(out, n++, words[at]);
    }
  }
  P_RestPut(out, 8, bodyqueslot);
  for (; bodies < bodyquesize && bodies < bodyqueslot; bodies++)
    P_RestPut(out, n + bodies, -1);
  P_RestPut(out, 9, bodies);
  if (bodies || BlockingMobj)
  {
    /* one that is gone may be memory of something else */
    const thinker_t *th;
    for (th = thinkercap.next; th != &thinkercap; th = th->next)
    {
      if (th == (const thinker_t *)BlockingMobj)
        P_RestPut(out, 12, P_RestThing(BlockingMobj));
      for (i = 0; i < bodies; i++)
        if (th == (const thinker_t *)bodyque[i])
          P_RestPut(out, n + i, P_RestThing(bodyque[i]));
    }
  }
  n += bodies;
  at = n;
  for (i = 0; i < numsectors; i++)
  {
    const sector_t *sec = &sectors[i];
    if (!(sec->floor_xoffs | sec->floor_yoffs | sec->ceiling_xoffs
          | sec->ceiling_yoffs | sec->stairlock)
        && sec->prevsec == -1 && sec->nextsec == -1)
      continue;
    P_RestPut(out, n++, i);
    P_RestPut(out, n++, sec->floor_xoffs);
    P_RestPut(out, n++, sec->floor_yoffs);
    P_RestPut(out, n++, sec->ceiling_xoffs);
    P_RestPut(out, n++, sec->ceiling_yoffs);
    P_RestPut(out, n++, sec->stairlock);
    P_RestPut(out, n++, sec->prevsec);
    P_RestPut(out, n++, sec->nextsec);
  }
  P_RestPut(out, 10, (n - at) / REST_SECTOR);
  return n;
}

/* The things have their archiveNum from the state by now. */
void P_RestLoad(const unsigned char *in, int count)
{
  int i, k, words[4], bodies, n = REST_HEAD, was = paused;

  if (count < REST_HEAD || P_RestGet(in, 7) < 0 || P_RestGet(in, 7) >= ITEMQUESIZE
      || P_RestGet(in, 9) < 0 || P_RestGet(in, 9) > count || P_RestGet(in, 10) < 0 || P_RestGet(in, 10) > numsectors
      || count != REST_HEAD + P_RestGet(in, 7) * 4 + P_RestGet(in, 9) + P_RestGet(in, 10) * REST_SECTOR)
    return;
  paused     = P_RestGet(in, 0);
  secretexit = P_RestGet(in, 1);
  words[0]   = P_RestGet(in, 2);
  words[1]   = P_RestGet(in, 3);
  P_TorchState(words, 1);
  memcpy(savedescription, in + 13 * sizeof(int32_t), SAVEDESCLEN);
  savedescription[SAVEDESCLEN - 1] = 0;
  {
    static char said[REST_SAID];
    memcpy(said, in + REST_SAY * sizeof(int32_t), sizeof(said));
    said[REST_SAID - 1] = 0;
    players[displayplayer].message = said[0] ? said : NULL;
    message_dontfuckwithme         = P_RestGet(in, 11);
  }
  if (paused && !was)
    S_PauseSound();
  else if (was && !paused)
    S_ResumeSound();
  if (gamestate != GS_LEVEL)
    return;

  musinfo.mapthing = musinfo.lastmapthing = BlockingMobj = NULL;
  musinfo.tics     = P_RestGet(in, 6);
  P_ItemQueue(0, words, 0);
  for (i = 0; i < P_RestGet(in, 7); i++)
  {
    for (k = 0; k < 4; k++)
      words[k] = P_RestGet(in, n++);
    P_ItemQueue(i, words, i + 1);
  }
  bodies = P_RestGet(in, 9) <= bodyquesize ? P_RestGet(in, 9) : 0;
  if (bodies)
    G_BodyQueueRoom();
  bodyqueslot = bodies ? P_RestGet(in, 8) : 0;
  for (i = 0; i < bodies; i++)
    bodyque[i] = NULL;
  if (bodies || P_RestGet(in, 4) >= 0 || P_RestGet(in, 5) >= 0
      || P_RestGet(in, 12) >= 0)
  {
    thinker_t *th;
    for (th = thinkercap.next; th != &thinkercap; th = th->next)
      if (th->function.arg1 == (void (*)(void *))P_MobjThinker)
      {
        mobj_t *mo = (mobj_t *)th;
        if (mo->archiveNum < 0)
          continue;
        if (mo->archiveNum == P_RestGet(in, 4)) musinfo.mapthing     = mo;
        if (mo->archiveNum == P_RestGet(in, 5)) musinfo.lastmapthing = mo;
        if (mo->archiveNum == P_RestGet(in, 12)) BlockingMobj        = mo;
        for (i = 0; i < bodies; i++)
          if (mo->archiveNum == P_RestGet(in, n + i))
            bodyque[i] = mo;
      }
  }
  n += P_RestGet(in, 9);

  for (i = 0; i < numsectors; i++)
  {
    sector_t *sec = &sectors[i];
    sec->floor_xoffs = sec->floor_yoffs = sec->ceiling_xoffs = sec->ceiling_yoffs = 0;
    sec->stairlock   = 0;
    sec->prevsec     = sec->nextsec = -1;
  }
  for (i = 0; i < P_RestGet(in, 10); i++, n += REST_SECTOR)
    if (P_RestGet(in, n) >= 0 && P_RestGet(in, n) < numsectors
        && P_RestGet(in, n + 6) >= -1 && P_RestGet(in, n + 6) < numsectors
        && P_RestGet(in, n + 7) >= -1 && P_RestGet(in, n + 7) < numsectors)
    {
      sector_t *sec = &sectors[P_RestGet(in, n)];
      sec->floor_xoffs   = P_RestGet(in, n + 1);
      sec->floor_yoffs   = P_RestGet(in, n + 2);
      sec->ceiling_xoffs = P_RestGet(in, n + 3);
      sec->ceiling_yoffs = P_RestGet(in, n + 4);
      sec->stairlock     = P_RestGet(in, n + 5);
      sec->prevsec       = P_RestGet(in, n + 6);
      sec->nextsec       = P_RestGet(in, n + 7);
    }
}
