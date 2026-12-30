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
 *      The not so system specific sound interface.
 *
 *-----------------------------------------------------------------------------*/

#ifndef __S_SOUND__
#define __S_SOUND__

//
// Initializes sound stuff, including volume
// Sets channels, SFX and music volume,
//  allocates channel buffer, sets S_sfx lookup.
//
void S_Init(int sfxVolume, int musicVolume);

// Releases per-session sound state: stops playing sounds and music,
// frees the channels buffer, and clears cached music lump numbers
// so the next session re-resolves them against the new WAD.
void S_Shutdown(void);

// Kills all sounds
void S_Stop(void);

/* the song for a save state */
int   S_MusicStateSave(char *name);
void  S_MusicStateLoad(const char *name, int which);

/* the channels for a save state */
#define S_CHANNEL_WORDS 5
int   S_ChannelCount(void);
void *S_ChannelSave(int cnum, int32_t *out);
void  S_ChannelsDrop(void);
void  S_ChannelLoad(int cnum, const int32_t *in, void *origin);

//
// Per level startup code.
// Kills playing sounds at start of level,
//  determines music if any, changes music.
//
void S_Start(void);

//
// Start sound for thing at <origin>
//  using <sound_id> from sounds.h
//
void S_StartSound(void *origin, int sound_id);
/* Play at a volume the game chose, 0..127 (127 = as loud as S_StartSound). */
void S_StartSoundVolume(void *origin, int sound_id, int volume);
void S_StartAmbientSound(void *origin, int sound_id, int volume);

// killough 4/25/98: mask used to indicate sound origin is player item pickup
#define PICKUP_SOUND (0x8000)

// Stop sound for thing at <origin>
void S_StopSound(void* origin);
// Its memory goes, though what it sounds need not
void S_ForgetOrigin(const void *origin);
dbool S_GetSoundPlayingInfo(void *origin, int sound_id);

// Start music using <music_id> from sounds.h
void S_StartMusic(int music_id);

// Start music using <music_id> from sounds.h, and set whether looping
void S_ChangeMusic(int music_id, int looping);
void S_ChangeMusicByName(char* lumpname, int looping);

/* Hexen: parse the SNDINFO lump, rewriting each S_sfx[].name from its
 * logical tag to the real lump and recording per-map music.  Must run
 * before the sound precache (I_InitSound) so samples load by the correct
 * lump name. */
void S_HexenLoadSndInfo(void);
const char *S_HexenMapSong(int map);

// Stops the music fer sure.
void S_StopMusic(void);

/* Re-registers and re-plays the currently playing track using
 * the current I_RegisterSong dispatch (i.e. the latest
 * midi_player setting).  No-op if nothing is playing or if the
 * current track is an MP3 stream. */
void S_RestartMusic(void);

/* Retry a music registration deferred by the libretro MIDI player while
 * the frontend MIDI output was not yet available (title music at boot).
 * No-op unless in that exact deferred state.  Called every frame. */
void S_RetryDeferredMusic(void);

// Stop and resume music, during game PAUSE.
void S_PauseSound(void);
void S_ResumeSound(void);

//
// Updates music & sounds
//
void S_UpdateSounds(void* listener);
void S_SetMusicVolume(int volume);
void S_SetSfxVolume(int volume);

// machine-independent sound params
extern int default_numChannels;
extern int numChannels;

//jff 3/17/98 holds last IDMUS number, or -1
extern int idmusnum;

#endif
