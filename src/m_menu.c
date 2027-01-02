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
 *  DOOM selection menu, options, episode etc. (aka Big Font menus)
 *  Sliders and icons. Kinda widget stuff.
 *  Setup Menus.
 *  Extended HELP screens.
 *  Dynamic HELP screen.
 *
 *-----------------------------------------------------------------------------*/

#include <stdlib.h>
#include <fcntl.h>

#include "doomdef.h"
#include "doomstat.h"
#include "dstrings.h"
#include "d_main.h"
#include "d_link.h"
#include "v_video.h"
#include "w_wad.h"
#include "r_main.h"
#include "r_sky.h"
#include "hu_stuff.h"
#include "g_game.h"
#include "s_sound.h"
#include "sounds.h"
#include "m_menu.h"
#include "d_deh.h"
#include "m_misc.h"
#include "lprintf.h"
#include "am_map.h"
#include "i_main.h"
#include "i_system.h"
#include "i_video.h"
#include "i_sound.h"
#include "r_demo.h"
#include "r_fps.h"
#include "st_stuff.h"

#include <libretro.h>
#include <streams/file_stream.h>

/* Don't include file_stream_transforms.h but instead
just forward declare the prototype */
int64_t rfread(void* buffer,
   size_t elem_size, size_t elem_count, RFILE* stream);

extern patchnum_t hu_font[HU_FONTSIZE];
extern dbool  message_dontfuckwithme;

extern dbool chat_on;          // in heads-up code
extern int has_exited;

extern angle_t viewpitch_max;
extern angle_t viewpitch_min;

//
// defaulted values
//

int mouseSensitivity_horiz; // has default   //  killough
int mouseSensitivity_vert;  // has default

// Freelook settings
dbool movement_mouselook;
dbool movement_mouseinvert;
int     movement_maxviewpitch;

int showMessages;    // Show messages has default, 0 = off, 1 = on

int hide_setup=1; // killough 5/15/98

// Blocky mode, has default, 0 = high, 1 = normal
//int     detailLevel;    obsolete -- killough
int screenblocks;    // has default

int quickSaveSlot;   // -1 = no quicksave slot picked!

int messageToPrint;  // 1 = message to be printed

// CPhipps - static const
static const char* messageString; // ...and here is the message string!

// message x & y
int     messx;
int     messy;
int     messageLastMenuActive;

dbool messageNeedsInput; // timed message = no input from user

void (*messageRoutine)(int response);


/* Menu feedback sounds: this file speaks doom sfx ids, but under the raven
 * games those numeric ids land on entirely different entries in the unified
 * sound table -- hexen's "select entry" came out as a player scream.
 * Translate to each game's vanilla menu sounds (heretic MN_menu uses the
 * door close for select/open/close, the switch for the cursor, the key-up
 * blip for sliders and the chat beep for messages; hexen uses the hammer
 * clank for the cursor, the light door close for select/open, the platform
 * stop for close and the key pickup for sliders). */
static int M_MenuSound(int sfx)
{
  if (heretic)
    switch (sfx)
    {
      case sfx_pstop:  return heretic_sfx_switch;
      case sfx_pistol: return heretic_sfx_dorcls;
      case sfx_swtchn: return heretic_sfx_dorcls;
      case sfx_swtchx: return heretic_sfx_dorcls;
      case sfx_stnmov: return heretic_sfx_keyup;
      case sfx_itemup: return heretic_sfx_chat;
      case sfx_oof:    return heretic_sfx_plroof;
      default:         return sfx;
    }
  if (hexen)
    switch (sfx)
    {
      case sfx_pstop:  return hexen_sfx_fighter_hammer_hitwall;
      case sfx_pistol: return hexen_sfx_door_light_close;
      case sfx_swtchn: return hexen_sfx_door_light_close;
      case sfx_swtchx: return hexen_sfx_platform_stop;
      case sfx_stnmov: return hexen_sfx_pickup_key;
      case sfx_itemup: return hexen_sfx_chat;
      case sfx_oof:    return hexen_sfx_chat;
      default:         return sfx;
    }
  return sfx;
}

#define SAVESTRINGSIZE  24

/* killough 8/15/98: when changes are allowed to sync-critical variables */
static int allow_changes(void)
{
 return !(demoplayback || netgame);
}

static void M_UpdateCurrent(default_t* def)
{
  /* cph - requires rewrite of m_misc.c */
  if (def->current) {
    if (allow_changes())  /* killough 8/15/98 */
  *def->current = *def->location.pi;
    else if (*def->current != *def->location.pi)
  warn_about_changes(S_LEVWARN); /* killough 8/15/98 */
  }
}

int warning_about_changes, print_warning_about_changes;

/* cphipps - M_DrawBackground renamed and moved to v_video.c */

dbool menu_background = 1; // do Boom fullscreen menus have backgrounds?

static void M_DrawBackground(const char *flat, int scrn)
{
  if (menu_background)
    V_DrawBackground(flat, scrn);
}

// we are going to be entering a savegame string

int saveStringEnter;
int saveSlot;        // which slot to save in
int saveCharIndex;   // which char we're editing
// old save description before edit
char saveOldString[SAVESTRINGSIZE];

dbool inhelpscreens; // indicates we are in or just left a help screen

enum menuactive_e menuactive;    // The menus are up

#define SKULLXOFF  -32
#define LINEHEIGHT  16

char savegamestrings[10][SAVESTRINGSIZE];

//
// MENU TYPEDEFS
//

typedef struct
{
  short status; // 0 = no cursor here, 1 = ok, 2 = arrows ok
  char  name[10];

  // choice = menu item #.
  // if status = 2,
  //   choice=0:leftarrow,1:rightarrow
  void  (*routine)(int choice);
  char  alphaKey; // hotkey in menu
  const char *alttext;
} menuitem_t;

typedef struct menu_s
{
  short           numitems;     // # of menu items
  struct menu_s*  prevMenu;     // previous menu
  menuitem_t*     menuitems;    // menu items
  void            (*routine)(); // draw routine
  short           x;
  short           y;            // x,y of menu
  short           lastOn;       // last item user was on in menu
} menu_t;

short itemOn;           // menu item skull is on (for Big Font menus)
short whichSkull;       // which skull to draw (he blinks)

// graphic name of skulls

const char skullName[2][/*8*/9] = {"M_SKULL1","M_SKULL2"};

menu_t* currentMenu; // current menudef

// phares 3/30/98
// externs added for setup menus

int mapcolor_me;    // cph

extern int map_point_coordinates; // killough 10/98

extern char* chat_macros[];  // chat macros
extern const char* shiftxform;
extern default_t defaults[];
extern int numdefaults;

// end of externs added for setup menus

//
// PROTOTYPES
//
void M_NewGame(int choice);
void M_Episode(int choice);
void M_ChooseSkill(int choice);
void M_LoadGame(int choice);
void M_SaveGame(int choice);
void M_Options(int choice);
void M_EndGame(int choice);
void M_ReadThis(int choice);
void M_ReadThis2(int choice);
void M_QuitDOOM(int choice);

void M_ChangeMessages(int choice);
void M_ChangeSensitivity(int choice);
void M_SfxVol(int choice);
void M_MusicVol(int choice);
/* void M_ChangeDetail(int choice);  unused -- killough */
void M_SizeDisplay(int choice);
void M_StartGame(int choice);
void M_Sound(int choice);

void M_Mouse(int choice, int *sens);      /* killough */
void M_MouseVert(int choice);
void M_MouseHoriz(int choice);
void M_DrawMouse(void);

void M_FinishReadThis(int choice);
void M_FinishHelp(int choice);            // killough 10/98
void M_LoadSelect(int choice);
void M_SaveSelect(int choice);
void M_ReadSaveStrings(void);
void M_QuickSave(void);
void M_QuickLoad(void);

void M_DrawMainMenu(void);
void M_DrawReadThis1(void);
void M_DrawReadThis2(void);
void M_DrawNewGame(void);
void M_ChooseClass(int choice);   /* Hexen class-selection menu */
void M_DrawClass(void);
void M_DrawEpisode(void);
void M_DrawOptions(void);
void M_DrawSound(void);
void M_DrawLoad(void);
void M_DrawSave(void);
void M_DrawSetup(void);                                     // phares 3/21/98
void M_DrawHelp (void);                                     // phares 5/04/98

void M_DrawSaveLoadBorder(int x,int y);
void M_SetupNextMenu(menu_t *menudef);
void M_DrawThermo(int x,int y,int thermWidth,int thermDot);
void M_DrawEmptyCell(menu_t *menu,int item);
void M_DrawSelCell(menu_t *menu,int item);
void M_WriteText(int x, int y, const char *string, int cm);
int  M_StringWidth(const char *string);
int  M_StringHeight(const char *string);
void M_DrawTitle(int x, int y, const char *patch, int cm,
                 const char *alttext, int altcm);
void M_StartMessage(const char *string,void *routine,dbool input);
void M_StopMessage(void);
void M_ClearMenus (void);

// phares 3/30/98
// prototypes added to support Setup Menus and Extended HELP screens

int  M_GetKeyString(int,int);
void M_Setup(int choice);
void M_KeyBindings(int choice);
void M_Weapons(int);
void M_StatusBar(int);
void M_Automap(int);
void M_Enemy(int);
void M_Messages(int);
void M_ChatStrings(int);
void M_InitExtendedHelp(void);
void M_ExtHelpNextScreen(int);
void M_ExtHelp(int);
static int M_GetPixelWidth(const char*);
void M_DrawKeybnd(void);
void M_DrawWeapons(void);
static void M_DrawMenuString(int,int,int);
static void M_DrawTextB(int x, int y, const char *text);
static void M_DrawTextBColor(int x, int y, const char *text, int color);
static int M_TextBWidth(const char *text);
static void M_DrawStringCentered(int,int,int,const char*);
void M_DrawStatusHUD(void);
void M_DrawExtHelp(void);
void M_DrawAutoMap(void);
void M_DrawEnemy(void);
void M_DrawMessages(void);
void M_DrawChatStrings(void);
void M_Compat(int);       // killough 10/98
void M_ChangeDemoSmoothTurns(void);
void M_ChangeFramerate(void);
void M_ChangeAspectRatio(void);
void M_ChangeMouseLook(void);
void M_ChangeMaxViewPitch(void);
void M_ChangeMidiPlayer(void);
void M_General(int);      // killough 10/98
void M_DrawCompat(void);  // killough 10/98
void M_DrawGeneral(void); // killough 10/98

menu_t NewDef;                                              // phares 5/04/98
menu_t LinkDef;
void M_LinkPlay(int choice);

// end of prototypes added to support Setup Menus and Extended HELP screens

/////////////////////////////////////////////////////////////////////////////
//
// DOOM MENUS
//

/////////////////////////////
//
// MAIN MENU
//

// main_e provides numerical values for which Big Font screen you're on

enum
{
  newgame = 0,
  loadgame,
  savegame,
  options,
  readthis,
  quitdoom,
  main_end
} main_e;

//
// MainMenu is the definition of what the main menu Screen should look
// like. Each entry shows that the cursor can land on each item (1), the
// built-in graphic lump (i.e. "M_NGAME") that should be displayed,
// the program which takes over when an item is selected, and the hotkey
// associated with the item.
//

/* MainMenu as it is before M_Init fits it to the game.  The last slot is
 * room for the Link Play entry. */
static const menuitem_t MainMenuStock[main_end + 1] =
{
  {1,"M_NGAME", M_NewGame, 'n', "New Game"},
  {1,"M_OPTION",M_Options, 'o', "Options"},
  {1,"M_LOADG", M_LoadGame,'l', "Load Game"},
  {1,"M_SAVEG", M_SaveGame,'s', "Save Game"},
  // Another hickup with Special edition.
  {1,"M_RDTHIS",M_ReadThis,'r', "Read This!"},
  {1,"M_QUITG", M_QuitDOOM,'q', "Quit Game"},
  {1,"M_LINKPL",M_LinkPlay,'k', "Link Play"}
};

menuitem_t MainMenu[main_end + 1];

menu_t MainDef =
{
  main_end,       // number of menu items
  NULL,           // previous menu screen
  MainMenu,       // table that defines menu items
  M_DrawMainMenu, // drawing routine
  97,64,          // initial cursor position
  0               // last menu item the user was on
};

//
// M_DrawMainMenu
//

/* the first lumps of the bulls, the skulls and the big font: -2 is not
 * looked up in this game's wads, -1 is not there */
static int maulobase = -2, skullbase = -2, fontb_base = -2;

void M_DrawMainMenu(void)
{
  // CPhipps - patch drawing updated
  /* M_DOOM is Doom's main-menu title; Heretic uses M_HTIC instead. */
  if (hexen)
  {
    /* Hexen's main menu: the HEXEN title (M_HTIC in HEXEN.WAD) plus two
     * animated flaming bulls flanking the menu.  The bulls are the FBUL
     * sprite frames (FBULA0..); vanilla cycles frame = (gametic/5) % 7 and
     * draws the left bull at +2 frames out of phase from the right.
     * FBUL* live in the sprite namespace, so they must be looked up with
     * ns_sprites -- W_CheckNumForName()'s ns_global default never finds
     * them. */
    if (maulobase == -2)
      maulobase = (W_CheckNumForName)("FBULA0", ns_sprites);
    if (W_CheckNumForName("M_HTIC") >= 0)
      V_DrawNamePatch(88, 0, 0, "M_HTIC", CR_DEFAULT, VPT_STRETCH);
    if (maulobase >= 0)
    {
      int frame = (gametic / 5) % 7;
      V_DrawNumPatch(37,  80, 0, maulobase + (frame + 2) % 7, CR_DEFAULT, VPT_STRETCH);
      V_DrawNumPatch(278, 80, 0, maulobase + frame,           CR_DEFAULT, VPT_STRETCH);
    }
    return;
  }
  if (heretic)
  {
    /* Heretic's main menu: the HERETIC title (M_HTIC) flanked by two skulls
     * that spin in opposite directions.  The skull frames are M_SKL00..17
     * (18 frames, in the global namespace); vanilla advances at
     * frame = (gametic/3) % 18 and mirrors the left skull (17 - frame). */
    if (skullbase == -2)
      skullbase = W_CheckNumForName("M_SKL00");
    if (W_CheckNumForName("M_HTIC") >= 0)
      V_DrawNamePatch(88, 0, 0, "M_HTIC", CR_DEFAULT, VPT_STRETCH);
    if (skullbase >= 0)
    {
      int frame = (gametic / 3) % 18;
      V_DrawNumPatch(40,  10, 0, skullbase + (17 - frame), CR_DEFAULT, VPT_STRETCH);
      V_DrawNumPatch(232, 10, 0, skullbase + frame,        CR_DEFAULT, VPT_STRETCH);
    }
    return;
  }
  else if (W_CheckNumForName("M_DOOM") >= 0)
    /* Center the title horizontally rather than using vanilla's fixed
     * x=94 (which assumes the ~124-wide stock M_DOOM).  ZDoom packs ship
     * much larger title graphics -- ZDCMP2's M_DOOM is 260 wide -- which
     * at the fixed offset ran off the right of the 320-virtual page and,
     * once VPT_STRETCH scaled it by SCREENWIDTH/320, blew up far past the
     * screen.  Centering matches GZDoom and leaves the stock logo within
     * ~4px of its original spot. */
    V_DrawNamePatch((320 - V_NamePatchWidth("M_DOOM")) / 2, 2, 0,
                    "M_DOOM", CR_DEFAULT, VPT_STRETCH);
}

/////////////////////////////
//
// RAVEN (HERETIC / HEXEN) MAIN MENU
//
// Heretic and Hexen share a main menu that differs from Doom's: "new game /
// options / game files / info / quit game", with load/save tucked under a
// "game files" submenu.  These items have no patch lumps, so M_Drawer renders
// their alttext through the big FONTB font (the raven path).
//

void M_RavenFiles(int choice);

enum
{
  rv_newgame,
  rv_options,
  rv_files,
  rv_info,
  rv_quit,
  rv_main_end
} raven_main_e;

static const menuitem_t RavenMainMenuStock[rv_main_end + 1] =
{
  {1, "", M_NewGame,    'n', "new game"},
  {1, "", M_Options,    'o', "options"},
  {1, "", M_RavenFiles, 'g', "game files"},
  {1, "", M_ReadThis,   'i', "info"},
  {1, "", M_QuitDOOM,   'q', "quit game"},
  {1, "", M_LinkPlay,   'l', "link play"}
};

menuitem_t RavenMainMenu[rv_main_end + 1];

menu_t RavenMainDef =
{
  rv_main_end,
  NULL,
  RavenMainMenu,
  M_DrawMainMenu,
  110, 56,
  0
};

enum
{
  rv_loadgame,
  rv_savegame,
  rv_files_end
} raven_files_e;

menuitem_t RavenFilesMenu[] =
{
  {1, "", M_LoadGame, 'l', "load game"},
  {1, "", M_SaveGame, 's', "save game"}
};

menu_t RavenFilesDef =
{
  rv_files_end,
  &RavenMainDef,
  RavenFilesMenu,
  NULL,
  110, 60,
  0
};

void M_RavenFiles(int choice)
{
  M_SetupNextMenu(&RavenFilesDef);
}

/* The active main menu: Heretic and Hexen share the Raven menu; Doom uses
 * MainDef. */
static menu_t *M_MainMenuDef(void)
{
  return raven ? &RavenMainDef : &MainDef;
}


/////////////////////////////
//
// Read This! MENU 1 & 2
//

// There are no menu items on the Read This! screens, so read_e just
// provides a placeholder to maintain structure.

enum
{
  rdthsempty1,
  read1_end
} read_e;

enum
{
  rdthsempty2,
  read2_end
} read_e2;

enum               // killough 10/98
{
  helpempty,
  help_end
} help_e;


// The definitions of the Read This! screens

menuitem_t ReadMenu1[] =
{
  {1,"",M_ReadThis2,0,NULL}
};

menuitem_t ReadMenu2[]=
{
  {1,"",M_FinishReadThis,0,NULL}
};

menuitem_t HelpMenu[]=    // killough 10/98
{
  {1,"",M_FinishHelp,0,NULL}
};

menu_t ReadDef1 =
{
  read1_end,
  &MainDef,
  ReadMenu1,
  M_DrawReadThis1,
  330,175,
  //280,185,              // killough 2/21/98: fix help screens
  0
};

menu_t ReadDef2 =
{
  read2_end,
  &ReadDef1,
  ReadMenu2,
  M_DrawReadThis2,
  330,175,
  0
};

menu_t HelpDef =           // killough 10/98
{
  help_end,
  &HelpDef,
  HelpMenu,
  M_DrawHelp,
  330,175,
  0
};

//
// M_ReadThis
//

void M_ReadThis(int choice)
{
  M_SetupNextMenu(&ReadDef1);
}

void M_ReadThis2(int choice)
{
  M_SetupNextMenu(&ReadDef2);
}

void M_FinishReadThis(int choice)
{
  M_SetupNextMenu(M_MainMenuDef());
}

void M_FinishHelp(int choice)        // killough 10/98
{
  M_SetupNextMenu(M_MainMenuDef());
}

//
// Read This Menus
// Had a "quick hack to fix romero bug"
//
// killough 10/98: updated with new screens

void M_DrawReadThis1(void)
{
  inhelpscreens = TRUE;
  if (raven)
    /* Heretic and Hexen HELP1/HELP2 are raw 320x200 bitmaps, not patch_t graphics;
     * drawing them through the patch decoder reads a bogus width/height and
     * tries to allocate ~4 GB.  Use the raw-screen blit (same path used for
     * Heretic's TITLE/CREDIT pages). */
    V_DrawRawScreen("HELP1");
  else if (gamemode == shareware)
    V_DrawNamePatchFullScreenCached(0, "HELP2", CR_DEFAULT);
  else
    M_DrawCredits();
}

//
// Read This Menus - optional second page.
//
// killough 10/98: updated with new screens

void M_DrawReadThis2(void)
{
  inhelpscreens = TRUE;
  if (raven)
    V_DrawRawScreen("HELP2");
  else if (gamemode == shareware)
    M_DrawCredits();
  else
    V_DrawNamePatchFullScreenCached(0, "CREDIT", CR_DEFAULT);
}

/////////////////////////////
//
// EPISODE SELECT
//

// The definitions of the Episodes menu

menuitem_t EpisodeMenu[]=
{
  {1,"M_EPI1", M_Episode,'k',"Episode 1"},
  {1,"M_EPI2", M_Episode,'t',"Episode 2"},
  {1,"M_EPI3", M_Episode,'i',"Episode 3"},
  {1,"M_EPI4", M_Episode,'t',"Episode 4"},
  {1,"M_EPI5", M_Episode,'s',"Episode 5"},
  // Some extra empty episodes for extensibility through UMAPINFO
  {1,"M_EPI6", M_Episode,'6',"Episode 6"},
  {1,"M_EPI7", M_Episode,'7',"Episode 7"},
  {1,"M_EPI8", M_Episode,'8',"Episode 8"}
};

menu_t EpiDef =
{
  0,             // # of menu items ( will be set in M_Init )
  &MainDef,      // previous menu
  EpisodeMenu,   // menuitem_t ->
  M_DrawEpisode, // drawing routine ->
  48,63,         // x,y
  0              // lastOn
};

// This is for customized episode menus
int EpiCustom;
short EpiMenuEpi[8], EpiMenuMap[8];
/* Start-map lump name for each episode entry.  ZDoom MAPINFO allows an
 * episode to point at an arbitrarily named map (e.g. ZDCMP2) that does not
 * fit the MAPnn/ExMy pattern G_ValidateMapName understands; keep the raw
 * name so the episode can be launched by name via G_DeferedInitNewName. */
char EpiMenuName[8][9];

//
//    M_Episode
//
int epi;

void M_AddEpisode(const char *map, char *def)
{
  if (!EpiCustom) {
     int k;
     EpiCustom = true;
     // No more than 4 Eps expected when having UMAPINFO (prevent SIGILv1.2 from showing twice)
     if (EpiDef.numitems > 4)
        EpiDef.numitems = 4;
     /* Issue #173: SIGIL.wad (the non-compat UMAPINFO build) ships a
      * single `episode = E5M1` definition.  That fires this function
      * exactly once on top of the four episodes M_Init already set
      * up for Ultimate Doom, flipping EpiCustom to true.  From here
      * on M_ChooseSkill switches to the EpiCustom code path:
      *
      *     G_DeferedInitNew(choice, EpiMenuEpi[epi], EpiMenuMap[epi])
      *
      * instead of the default `epi+1, 1` mapping.  But EpiMenuEpi[]
      * and EpiMenuMap[] are only ever written by THIS function, and
      * vanilla DOOM 1 episodes never pass through it -- their menu
      * entries come from the static EpisodeMenu[] table and the
      * gamemode-driven numitems setup in M_Init.  So slots 0..3
      * stay at the BSS-zero default, and selecting Episode 2 / 3 / 4
      * launches G_DeferedInitNew with (epi=0, map=0), which the
      * engine clamps to E1M1 (Hangar).
      *
      * Backfill the slots that M_Init already populated: vanilla
      * Doom episodes start at map 1 of their own episode number,
      * matching the non-EpiCustom default formula.
      *
      * Issue: M_ChooseSkill launches the EpiCustom path by map *name*
      * via G_DeferedInitNewName(choice, EpiMenuName[epi]), not by the
      * EpiMenuEpi/EpiMenuMap numbers.  The loop below must therefore also
      * seed EpiMenuName[k] for the vanilla episodes; otherwise those slots
      * stay BSS-empty ("") and G_DeferedInitNewName, given an empty name,
      * falls through to its default e=1,m=1 -- so selecting Episode 2/3/4
      * (e.g. when SIGIL's UMAPINFO appends E5 and flips EpiCustom) silently
      * relaunches E1M1.  Vanilla Doom episodes start at E<k+1>M1. */
     for (k = 0; k < EpiDef.numitems; k++)
     {
        EpiMenuEpi[k] = k + 1;
        EpiMenuMap[k] = 1;
        EpiMenuName[k][0] = 'E';
        EpiMenuName[k][1] = (char)('1' + k);
        EpiMenuName[k][2] = 'M';
        EpiMenuName[k][3] = '1';
        EpiMenuName[k][4] = 0;
     }
     /* Doom II (and the other commercial IWADs) has no episode menu of its
      * own -- M_Init leaves EpiDef.numitems at 0 and New Game jumps straight
      * to the skill screen.  When a mod adds its own episode without first
      * clearing, the base game's single implicit episode should remain, the
      * way other source ports keep the IWAD's default "Hell on Earth" entry
      * and append the mod's episode after it.  Seed that base entry now so the
      * menu shows both; a subsequent 'clearepisodes' (def == "-") still wipes
      * it by resetting numitems to 0 below. */
     if (gamemode == commercial && EpiDef.numitems == 0)
     {
        strncpy(EpiMenuName[0], "MAP01", 8);
        EpiMenuName[0][8] = 0;
        EpiMenuEpi[0]  = 1;
        EpiMenuMap[0]  = 1;
        EpisodeMenu[0].name[0]  = 0;        /* no graphic; drawn as alttext */
        EpisodeMenu[0].alttext  = "Hell on Earth";
        EpisodeMenu[0].alphaKey = 'h';
        EpiDef.numitems = 1;
     }
  }
  if (*def == '-')	// means 'clear'
  {
    EpiDef.numitems = 0;
  }
  else
  {
    int episodenum, mapnum;
    /* Split def in place on newlines into up to three fields without strtok
     * (avoids its static state). def is caller-owned and persists, and txt
     * is stored as a long-lived alttext pointer into it. */
    char *gfx = def;
    char *txt = NULL;
    char *alpha = NULL;
    char *nl = strchr(gfx, '\n');
    if (nl)
    {
      *nl = '\0';
      txt = nl + 1;
      nl  = strchr(txt, '\n');
      if (nl)
      {
        *nl   = '\0';
        alpha = nl + 1;
      }
    }
    if (EpiDef.numitems >= 8)
       return;
    /* G_ValidateMapName returns 0 and leaves episodenum/mapnum UNSET for a
     * non-standard ZDoom map name (e.g. ZDCMP2).  Initialise them so the
     * uninitialised stack values never reach EpiMenuEpi/Map (which caused a
     * crash on skill select), and keep the raw name for a by-name launch. */
    episodenum = 0;
    mapnum     = 0;
    G_ValidateMapName(map, &episodenum, &mapnum);
    strncpy(EpiMenuName[EpiDef.numitems], map, 8);
    EpiMenuName[EpiDef.numitems][8] = 0;
    EpiMenuEpi[EpiDef.numitems] = episodenum;
    EpiMenuMap[EpiDef.numitems] = mapnum;
    strncpy(EpisodeMenu[EpiDef.numitems].name, gfx, 8);
    EpisodeMenu[EpiDef.numitems].name[8] = 0;
    EpisodeMenu[EpiDef.numitems].alttext = txt;
    EpisodeMenu[EpiDef.numitems].alphaKey = alpha ? *alpha : 0;
    EpiDef.numitems++;
  }
  if (EpiDef.numitems <= 4)
  {
    EpiDef.y = 63;
  }
  else
  {
    EpiDef.y = 63 - (EpiDef.numitems - 4) * (LINEHEIGHT / 2);
  }
}

/* Custom skill (difficulty) names from MAPINFO.  A Skill block's Name string
 * is stored here by index (0 = baby ... 4 = nightmare); M_ApplySkillNames
 * copies any that were set over the stock New Game menu captions.  Names are
 * strdup'd so the menu's borrowed alttext pointer stays valid for the session. */
#define MAX_SKILL_NAMES 5
static char *custom_skill_names[MAX_SKILL_NAMES];

void M_SetSkillName(int index, const char *name)
{
  if (index < 0 || index >= MAX_SKILL_NAMES || !name)
    return;
  free(custom_skill_names[index]);
  custom_skill_names[index] = strdup(name);
}

void M_DrawEpisode(void)
{
  // CPhipps - patch drawing updated
  if (W_CheckNumForName("M_EPISOD") >= 0)
    V_DrawNamePatch(54, EpiDef.y - 25, 0, "M_EPISOD", CR_DEFAULT, VPT_STRETCH);
}

void M_Episode(int choice)
{
  if ( (gamemode == shareware) && choice) {
    M_StartMessage(s_SWSTRING,NULL,FALSE); // Ty 03/27/98 - externalized
    M_SetupNextMenu(&ReadDef1);
    return;
  }

  epi = choice;
  M_ApplySkillNames();
  M_SetupNextMenu(&NewDef);
}

/////////////////////////////
//
// NEW GAME
//

// numerical values for the New Game menu items

enum
{
  killthings,
  toorough,
  hurtme,
  violence,
  nightmare,
  newg_end
} newgame_e;

// The definitions of the New Game menu

menuitem_t NewGameMenu[]=
{
  {1,"M_JKILL", M_ChooseSkill, 'i', "I'm too young to die."},
  {1,"M_ROUGH", M_ChooseSkill, 'h', "Hey, not too rough."},
  {1,"M_HURT",  M_ChooseSkill, 'h', "Hurt me plenty."},
  {1,"M_ULTRA", M_ChooseSkill, 'u', "Ultra-Violence."},
  {1,"M_NMARE", M_ChooseSkill, 'n', "Nightmare!"}
};

menu_t NewDef =
{
  newg_end,       // # of menu items
  &EpiDef,        // previous menu
  NewGameMenu,    // menuitem_t ->
  M_DrawNewGame,  // drawing routine ->
  48,63,          // x,y
  hurtme          // lastOn
};

/* Apply any MAPINFO custom skill names over the stock New Game captions.
 * Called as the skill menu is entered so a mod's difficulty names appear.
 *
 * The menu prefers a drawable patch (M_JKILL, M_ROUGH, ...) over alttext and
 * only falls back to text when a patch is missing.  The stock skill patches
 * exist, so to make a custom name actually show we must also clear that item's
 * patch name -- that forces M_DrawNewGame's "any missing patch -> draw the
 * whole menu as text" path, so every skill (custom or not) renders as text. */
void M_ApplySkillNames(void)
{
  int i;
  for (i = 0; i < newg_end && i < MAX_SKILL_NAMES; i++)
    if (custom_skill_names[i])
    {
      NewGameMenu[i].alttext = custom_skill_names[i];
      NewGameMenu[i].name[0] = 0;     /* drop the patch: draw as text */
    }
}

//
// M_NewGame
//

void M_DrawNewGame(void)
{
  // CPhipps - patch drawing updated
  if (W_CheckNumForName("M_NEWG") >= 0)
    V_DrawNamePatch(96, 14, 0, "M_NEWG", CR_DEFAULT, VPT_STRETCH);
  if (W_CheckNumForName("M_SKILL") >= 0)
    V_DrawNamePatch(54, 38, 0, "M_SKILL",CR_DEFAULT, VPT_STRETCH);
}

/////////////////////////////
//
// HEXEN CLASS SELECT MENU
//
// Hexen picks a player class (Fighter/Cleric/Mage) before the skill
// screen.  There are no per-item graphic lumps, so the items render as
// alttext through the big FONTB font (the raven path in M_Drawer).
//

/* Hexen's skills, as each class calls them: fighter, cleric, mage */
static const char *const hexen_skills[3][5] =
{
  { "squire", "knight", "warrior", "berserker", "titan" },
  { "altar boy", "acolyte", "priest", "cardinal", "pope" },
  { "apprentice", "enchanter", "sorcerer", "warlock", "archmage" }
};

enum
{
  class_fighter,
  class_cleric,
  class_mage,
  class_end
} class_e;

menuitem_t ClassMenu[] =
{
  {1, "", M_ChooseClass, 'f', NULL},
  {1, "", M_ChooseClass, 'c', NULL},
  {1, "", M_ChooseClass, 'm', NULL}
};

menu_t ClassDef =
{
  class_end,       // # of menu items
  &MainDef,        // previous menu
  ClassMenu,       // menuitem_t ->
  M_DrawClass,     // drawing routine ->
  66, 60,          // x,y
  class_fighter    // lastOn
};

void M_DrawClass(void)
{
  /* The authentic Hexen class screen draws the "choose class:" heading and
   * the three class names in the big FONTB font (rendered red, like the
   * skill menu), with a framed player model of the highlighted class on the
   * right.  An earlier version drew the heading/list in the small FONTA font
   * in green; that does not match Hexen, which uses FONTB here just like
   * every other big-font menu. */
  static const char *const boxlump[3]  = { "M_FBOX",  "M_CBOX",  "M_MBOX"  };
  static const char *const walkfmt[3]  = { "M_FWALK%d", "M_CWALK%d", "M_MWALK%d" };
  int sel = (itemOn >= 0 && itemOn < class_end) ? itemOn : 0;
  char walkname[9];

  /* Cycle the four walk frames so the model turns in place as in the
   * original.  gametic advances while the class screen sits over the demo
   * walk, giving roughly seven frames a second. */
  snprintf(walkname, sizeof(walkname), walkfmt[sel], 1 + ((gametic >> 2) & 3));

  /* Heading and class list in the big FONTB font (M_DrawTextB uppercases
   * and renders through FONTB; the alttext for the ClassMenu items is left
   * NULL so the generic item loop in M_Drawer does not draw over them). */
  M_DrawTextB(34, 24, "CHOOSE CLASS:");
  M_DrawTextB(ClassDef.x, ClassDef.y + 0 * LINEHEIGHT, "FIGHTER");
  M_DrawTextB(ClassDef.x, ClassDef.y + 1 * LINEHEIGHT, "CLERIC");
  M_DrawTextB(ClassDef.x, ClassDef.y + 2 * LINEHEIGHT, "MAGE");

  /* Framed model of the highlighted class (box behind, walking model on
   * top).  The box is 112x136 at (174,8); its black model window sits in the
   * upper portion, so centre the ~44x66 walking model horizontally and seat
   * it inside that window rather than below the frame. */
  if (W_CheckNumForName(boxlump[sel]) >= 0)
    V_DrawNamePatch(174, 8, 0, boxlump[sel], CR_DEFAULT, VPT_STRETCH);
  if (W_CheckNumForName(walkname) >= 0)
  {
    int lump = W_GetNumForName(walkname);
    int bx = 174, bw = 112;
    int mw = R_NumPatchWidth(lump);
    /* Centre the visible figure horizontally in the 112-wide box and seat it
     * inside the black model window in the upper part of the frame.
     * V_DrawNumPatch applies the patch's own offsets. */
    V_DrawNumPatch(bx + (bw - mw) / 2, 24, 0, lump, CR_DEFAULT, VPT_STRETCH);
  }
}

void M_ChooseClass(int choice)
{
  pclass_t pc = PCLASS_FIGHTER;
  int i;

  if (choice == class_cleric)
    pc = PCLASS_CLERIC;
  else if (choice == class_mage)
    pc = PCLASS_MAGE;

  for (i = 0; i < MAXPLAYERS; i++)
    PlayerClass[i] = pc;

  /* Hexen's skill names are per class.  The skill menu (NewGameMenu)
   * still carries Doom's alttext, which M_Drawer would otherwise draw
   * through the big FONTB font ("i'm too young to die", ...).  Now that
   * the class is known, substitute the matching Hexen skill titles. */
  {
    const char *const *skills = hexen_skills[pc == PCLASS_CLERIC ? 1 :
                                             pc == PCLASS_MAGE   ? 2 : 0];
    for (i = 0; i < newg_end && i < 5; i++)
      NewGameMenu[i].alttext = (char *)skills[i];
  }

  /* Proceed to skill selection, exactly as the non-Hexen New Game path. */
  M_SetupNextMenu(&NewDef);
}

/* cph - make `New Game' restart the level in a netgame */
static void M_RestartLevelResponse(int ch)
{
  if (ch != 'y')
    return;

  currentMenu->lastOn = itemOn;
  M_ClearMenus ();
  G_RestartLevel ();
}

void M_NewGame(int choice)
{
  if (netgame && !demoplayback) {
    if (compatibility_level < lxdoom_1_compatibility)
      M_StartMessage(s_NEWGAME,NULL,FALSE); // Ty 03/27/98 - externalized
    else // CPhipps - query restarting the level
      M_RestartLevelResponse('y');
    return;
  }

  /* Hexen chooses a player class before skill; other games go straight to
   * the skill (or episode) menu. */
  if (hexen)
    M_SetupNextMenu(&ClassDef);
  else if ( EpiDef.numitems == 0 )
  {
    M_ApplySkillNames();
    M_SetupNextMenu(&NewDef);
  }
  else
    M_SetupNextMenu(&EpiDef);
}

// CPhipps - static
static void M_VerifyNightmare(int ch)
{
  if (ch != 'y')
    return;

  if (!EpiCustom)
    G_DeferedInitNew(sk_nightmare,epi+1,1);
  else
    G_DeferedInitNewName(sk_nightmare, EpiMenuName[epi]);
  M_ClearMenus ();
}

void M_ChooseSkill(int choice)
{
  if (choice == nightmare)
    {   // Ty 03/27/98 - externalized
      M_VerifyNightmare('y');
      return;
    }

  if (!EpiCustom) G_DeferedInitNew(choice,epi+1,1);
  else G_DeferedInitNewName(choice, EpiMenuName[epi]);
  M_ClearMenus ();
}

/*
 * LINK PLAY
 *
 * A game with the consoles on the frontend's link bus (d_link.c).  The
 * main menus carry the entry only when the frontend hosts a bus.
 */

enum
{
  link_mode,
  link_skill,
  link_level,
  link_monsters,
  link_class,     /* Hexen only: the row is taken out elsewhere */
  link_start,
  link_end
} link_e;

/* what a row of the menu is */
static int M_LinkRow(int row)
{
  return (!hexen && row >= link_class) ? row + 1 : row;
}

#define LINK_MAXLEVELS 128

static void M_LinkChange(int choice);
static void M_LinkStart(int choice);
static void M_DrawLink(void);

static int   link_sel_mode;
static int   link_sel_skill = sk_medium;
static int   link_sel_level;
static int   link_sel_monsters = 1;
static int   link_num_levels;
static uint8_t link_levels[LINK_MAXLEVELS][2];  /* episode, map */

/* LinkMenu as it is before M_Init fits it to the game */
static const menuitem_t LinkMenuStock[link_end] =
{
  {2, "", M_LinkChange, 'g', NULL},
  {2, "", M_LinkChange, 's', NULL},
  {2, "", M_LinkChange, 'l', NULL},
  {2, "", M_LinkChange, 'm', NULL},
  {2, "", M_LinkChange, 'c', NULL},
  {1, "", M_LinkStart,  'p', NULL}
};

menuitem_t LinkMenu[link_end];

menu_t LinkDef =
{
  link_end,
  &MainDef,
  LinkMenu,
  M_DrawLink,
  76, 52,
  link_start
};

dbool M_LinkMenuOpen(void)
{
  return menuactive && currentMenu == &LinkDef;
}

/* The maps the loaded WADs have, in play order */
static void M_LinkLevels(void)
{
  int e, m;
  char name[9];
  int maps = gamemode == commercial || hexen;

  link_num_levels = 0;
  for (e = 1; e <= (maps ? 1 : 9); e++)
    for (m = 1; m <= (maps ? 99 : 9); m++)
    {
      if (maps)
        snprintf(name, sizeof(name), "MAP%02d", m);
      else
        snprintf(name, sizeof(name), "E%dM%d", e, m);
      if (W_CheckNumForName(name) < 0 || link_num_levels >= LINK_MAXLEVELS)
        continue;
      link_levels[link_num_levels][0] = (uint8_t)e;
      link_levels[link_num_levels][1] = (uint8_t)m;
      link_num_levels++;
    }
  if (link_sel_level >= link_num_levels)
    link_sel_level = 0;
}

void M_LinkPlay(int choice)
{
  (void)choice;
  M_LinkLevels();
  /* the cursor comes up on Start, or Leave */
  LinkDef.lastOn = LinkDef.numitems - 1;
  M_SetupNextMenu(&LinkDef);
}

static void M_LinkChange(int choice)
{
  int step = choice ? 1 : -1;

  if (D_LinkPlaying())
    return;
  switch (M_LinkRow(itemOn))
  {
    case link_mode:
      link_sel_mode = (link_sel_mode + LINK_MODE_COUNT + step) % LINK_MODE_COUNT;
      break;
    case link_skill:
      link_sel_skill = (link_sel_skill + 5 + step) % 5;
      break;
    case link_level:
      if (link_num_levels)
        link_sel_level = (link_sel_level + link_num_levels + step)
                       % link_num_levels;
      break;
    case link_monsters:
      link_sel_monsters = !link_sel_monsters;
      break;
    case link_class:
      D_LinkSetClass(PCLASS_FIGHTER
          + (D_LinkClass() - PCLASS_FIGHTER + 3 + step) % 3);
      break;
    default:
      break;
  }
}

static void M_LinkStart(int choice)
{
  (void)choice;
  if (D_LinkPlaying())
  {
    M_ClearMenus();
    D_LinkLeave();
    return;
  }
  if (!link_num_levels
      || !D_LinkStart(link_sel_mode, link_sel_skill,
            link_levels[link_sel_level][0], link_levels[link_sel_level][1],
            link_sel_monsters))
    S_StartSound(NULL, M_MenuSound(sfx_oof));
}

static void M_LinkText(int x, int y, const char *text, int cm)
{
  if (raven)
    M_DrawTextBColor(x, y, text, cm);
  else
    M_WriteText(x, y + 8 - M_StringHeight(text) / 2, text, cm);
}

static void M_DrawLink(void)
{
  static const char *const modes[LINK_MODE_COUNT] =
    { "COOPERATIVE", "DEATHMATCH" };
  static const char *const classes[3] = { "FIGHTER", "CLERIC", "MAGE" };
  static const char *const labels[link_end] =
    { "GAME", "SKILL", "LEVEL", "MONSTERS", "CLASS", "START GAME" };
  char level[12], status[64];
  const char *values[link_end];
  const char *title = "M_LINKPL";
  link_status_t st  = D_LinkStatus();
  int playing       = D_LinkPlaying();
  int maps          = gamemode == commercial || hexen;
  int pclass        = D_LinkClass() - PCLASS_FIGHTER;
  int vx            = raven ? 126 : 170;
  int i, w;

  /* Raven's menus carry no heading, and over the title page one would
   * sit on the game's name */
  if (raven)
    ;
  else if (W_CheckNumForName(title) >= 0)
    V_DrawNamePatch((320 - V_NamePatchWidth(title)) / 2, 14, 0, title,
        CR_DEFAULT, VPT_STRETCH);
  else
    M_DrawTextB((320 - M_TextBWidth("LINK PLAY")) / 2, 14, "LINK PLAY");

  if (!link_num_levels)
    strcpy(level, "-");
  else if (maps)
    snprintf(level, sizeof(level), "MAP%02d", link_levels[link_sel_level][1]);
  else
    snprintf(level, sizeof(level), "E%dM%d", link_levels[link_sel_level][0],
        link_levels[link_sel_level][1]);

  values[link_mode]     = modes[link_sel_mode];
  /* Hexen names a skill by the class that plays it */
  values[link_skill]    = hexen ? hexen_skills[pclass][link_sel_skill]
                        : NewGameMenu[link_sel_skill].alttext
                        ? NewGameMenu[link_sel_skill].alttext : "";
  values[link_level]    = level;
  values[link_monsters] = (link_sel_mode == LINK_MODE_COOP || link_sel_monsters)
                        ? "YES" : "NO";
  values[link_class]    = classes[pclass];
  values[link_start]    = NULL;

  for (i = 0; i < LinkDef.numitems; i++)
  {
    int row = M_LinkRow(i);
    int y   = LinkDef.y + i * LINEHEIGHT;
    /* a game being played is not changed from here */
    int cm = (playing && row != link_start) ? CR_GRAY : CR_DEFAULT;
    const char *label = (row == link_start && playing) ? "LEAVE GAME"
                      : labels[row];
    M_LinkText(LinkDef.x, y, label, cm);
    /* values in the small font: Heretic's skill names are long */
    if (values[row])
    {
      int x = 312 - M_StringWidth(values[row]);
      M_WriteText(x < vx ? x : vx,
          y + (raven ? 6 : 8 - M_StringHeight(values[row]) / 2),
          values[row], playing ? CR_GRAY : CR_GOLD);
    }
  }

  if (D_LinkConsoles() > 1)
    snprintf(status, sizeof(status), "LINK: %s (%d CONSOLES)",
        D_LinkStatusText(), D_LinkConsoles());
  else
    snprintf(status, sizeof(status), "LINK: %s", D_LinkStatusText());
  w = M_StringWidth(status);
  /* Hexen's six rows reach its status bar: the line goes above them */
  M_WriteText((320 - w) / 2,
      hexen ? LinkDef.y - 12
            : LinkDef.y + LinkDef.numitems * LINEHEIGHT + (raven ? 8 : 12),
      status,
      (st == LINK_ST_READY || st == LINK_ST_PLAYING) ? CR_GREEN
      : (st == LINK_ST_WAITING || st == LINK_ST_STARTING
         || st == LINK_ST_NOCABLE || st == LINK_ST_NOTREADY) ? CR_GOLD
      : CR_RED);
}

/////////////////////////////
//
// LOAD GAME MENU
//

// numerical values for the Load Game slots

enum
{
  load1,
  load2,
  load3,
  load4,
  load5,
  load6,
  load7, //jff 3/15/98 extend number of slots
  load8,
  load_end
} load_e;

// The definitions of the Load Game screen

menuitem_t LoadMenue[]=
{
  {1,"", M_LoadSelect,'1',NULL},
  {1,"", M_LoadSelect,'2',NULL},
  {1,"", M_LoadSelect,'3',NULL},
  {1,"", M_LoadSelect,'4',NULL},
  {1,"", M_LoadSelect,'5',NULL},
  {1,"", M_LoadSelect,'6',NULL},
  {1,"", M_LoadSelect,'7',NULL}, //jff 3/15/98 extend number of slots
  {1,"", M_LoadSelect,'8',NULL},
};

menu_t LoadDef =
{
  load_end,
  &MainDef,
  LoadMenue,
  M_DrawLoad,
  80,34, //jff 3/15/98 move menu up
  0
};

#define LOADGRAPHIC_Y 8

//
// M_LoadGame & Cie.
//

void M_DrawLoad(void)
{
  int i;

  //jff 3/15/98 use symbolic load position
  // CPhipps - patch drawing updated
  /* M_LOADG is a Doom-only title graphic; draw the Heretic title in its
   * big font instead. */
  if (raven)
    M_DrawTextB(70, LOADGRAPHIC_Y, "LOAD GAME");
  else
    V_DrawNamePatch(72 ,LOADGRAPHIC_Y, 0, "M_LOADG", CR_DEFAULT, VPT_STRETCH);
  for (i = 0 ; i < load_end ; i++) {
    M_DrawSaveLoadBorder(LoadDef.x,LoadDef.y+LINEHEIGHT*i);
    M_WriteText(LoadDef.x,LoadDef.y+LINEHEIGHT*i,savegamestrings[i], CR_DEFAULT);
  }
}

//
// Draw border for the savegame description
//

void M_DrawSaveLoadBorder(int x,int y)
{
  int i;

  /* Heretic has none of Doom's M_LSLEFT/M_LSCNTR/M_LSRGHT border graphics.
   * The Doom path tiles the centre patch 24 times per slot, which at a high
   * internal resolution is a huge number of stretched blits per frame for a
   * border that does not even exist here -- so skip it for Heretic and Hexen. */
  if (raven)
    return;

  V_DrawNamePatch(x-8, y+7, 0, "M_LSLEFT", CR_DEFAULT, VPT_STRETCH);

  for (i = 0 ; i < 24 ; i++)
    {
      V_DrawNamePatch(x, y+7, 0, "M_LSCNTR", CR_DEFAULT, VPT_STRETCH);
      x += 8;
    }

  V_DrawNamePatch(x, y+7, 0, "M_LSRGHT", CR_DEFAULT, VPT_STRETCH);
}

//
// User wants to load this game
//

void M_LoadSelect(int choice)
{
  // CPhipps - Modified so savegame filename is worked out only internal
  //  to g_game.c, this only passes the slot.

  G_LoadGame(choice, FALSE); // killough 3/16/98, 5/15/98: add slot, cmd

  M_ClearMenus ();
}

//
// killough 5/15/98: add forced loadgames
//

static char *forced_loadgame_message;

static void M_VerifyForcedLoadGame(int ch)
{
  if (ch=='y')
    G_ForcedLoadGame();
  free(forced_loadgame_message);    // free the message strdup()'ed below
  M_ClearMenus();
}

void M_ForcedLoadGame(const char *msg)
{
  forced_loadgame_message = strdup(msg); // free()'d above
  M_StartMessage(forced_loadgame_message, M_VerifyForcedLoadGame, TRUE);
}

//
// Selected from DOOM menu
//

void M_LoadGame (int choice)
{
  M_SetupNextMenu(&LoadDef);
  M_ReadSaveStrings();
}

/////////////////////////////
//
// SAVE GAME MENU
//

// The definitions of the Save Game screen

menuitem_t SaveMenu[]=
{
  {1,"", M_SaveSelect,'1',NULL},
  {1,"", M_SaveSelect,'2',NULL},
  {1,"", M_SaveSelect,'3',NULL},
  {1,"", M_SaveSelect,'4',NULL},
  {1,"", M_SaveSelect,'5',NULL},
  {1,"", M_SaveSelect,'6',NULL},
  {1,"", M_SaveSelect,'7',NULL}, //jff 3/15/98 extend number of slots
  {1,"", M_SaveSelect,'8',NULL},
};

menu_t SaveDef =
{
  load_end, // same number of slots as the Load Game screen
  &MainDef,
  SaveMenu,
  M_DrawSave,
  80,34, //jff 3/15/98 move menu up
  0
};

//
// M_ReadSaveStrings
//  read the strings from the savegame files
//
void M_ReadSaveStrings(void)
{
  int i;

  for (i = 0 ; i < load_end ; i++) {
    char name[PATH_MAX+1];    // killough 3/22/98
    RFILE *fp;

    /* killough 3/22/98
     * cph - add not-demoplayback parameter */
    G_SaveGameName(name,sizeof(name),i,FALSE);
    fp = filestream_open(name,
		    RETRO_VFS_FILE_ACCESS_READ,
		    RETRO_VFS_FILE_ACCESS_HINT_NONE);

    if (!fp) {   // Ty 03/27/98 - externalized:
      strcpy(&savegamestrings[i][0],s_EMPTYSTRING);
      LoadMenue[i].status = 0;
      continue;
    }
    if ( rfread(&savegamestrings[i], SAVESTRINGSIZE, 1, fp) != 1)
      I_Error("M_ReadSaveStrings: can't read savegame file '%s'", name);
    filestream_close(fp);
    LoadMenue[i].status = 1;
  }
}

//
//  M_SaveGame & Cie.
//
void M_DrawSave(void)
{
  int i;

  //jff 3/15/98 use symbolic load position
  // CPhipps - patch drawing updated
  if (raven)
    M_DrawTextB(70, LOADGRAPHIC_Y, "SAVE GAME");
  else
    V_DrawNamePatch(72, LOADGRAPHIC_Y, 0, "M_SAVEG", CR_DEFAULT, VPT_STRETCH);
  for (i = 0 ; i < load_end ; i++)
    {
    M_DrawSaveLoadBorder(LoadDef.x,LoadDef.y+LINEHEIGHT*i);
    M_WriteText(LoadDef.x,LoadDef.y+LINEHEIGHT*i,savegamestrings[i], CR_DEFAULT);
    }

  if (saveStringEnter)
    {
    i = M_StringWidth(savegamestrings[saveSlot]);
    M_WriteText(LoadDef.x + i,LoadDef.y+LINEHEIGHT*saveSlot,"_", CR_DEFAULT);
    }
}

//
// M_Responder calls this when user is finished
//
static void M_DoSave(int slot)
{
  G_SaveGame (slot,savegamestrings[slot]);
  M_ClearMenus ();

  // PICK QUICKSAVE SLOT YET?
  if (quickSaveSlot == -2)
    quickSaveSlot = slot;
}

//
// User wants to save. Start string input for M_Responder
//
void M_SaveSelect(int choice)
{
  // we are going to be intercepting all chars
  saveStringEnter = 1;

  saveSlot = choice;
  strcpy(saveOldString,savegamestrings[choice]);
  if (!strcmp(saveOldString, s_EMPTYSTRING))
  {
     savegamestrings[choice][0] = 'S';
     savegamestrings[choice][1] = 'A';
     savegamestrings[choice][2] = 'V';
     savegamestrings[choice][3] = 'E';
     savegamestrings[choice][4] = '0' + choice;
     savegamestrings[choice][5] = 0;
   }
   saveCharIndex = strlen(savegamestrings[choice]);
}

//
// Selected from DOOM menu
//
void M_SaveGame (int choice)
{
  // killough 10/6/98: allow savegames during single-player demo playback
  if (!usergame && (!demoplayback || netgame))
    {
    M_StartMessage(s_SAVEDEAD,NULL,FALSE); // Ty 03/27/98 - externalized
    return;
    }

  if (gamestate != GS_LEVEL)
    return;

  M_SetupNextMenu(&SaveDef);
  M_ReadSaveStrings();
}

/////////////////////////////
//
// OPTIONS MENU
//

// numerical values for the Options menu items

enum
{
  general, // killough 10/98
  // killough 4/6/98: move setup to be a sub-menu of OPTIONs
  setup,                                                    // phares 3/21/98
  endgame,
  messages,
  /*    detail, obsolete -- killough */
  scrnsize,
  mousesens,
  /* option_empty2, submenu now -- killough */
  soundvol,
  opt_end
} options_e;

// The definitions of the Options menu

menuitem_t OptionsMenu[]=
{
  // killough 4/6/98: move setup to be a sub-menu of OPTIONs
  {1,"M_GENERL", M_General, 'g', "GENERAL"},      // killough 10/98
  {1,"M_SETUP",  M_Setup,   's', "SETUP"},        // phares 3/21/98
  {1,"M_ENDGAM", M_EndGame,'e',  "END GAME"},
  {1,"M_MESSG",  M_ChangeMessages,'m', "MESSAGES"},
  {2,"M_SCRNSZ", M_SizeDisplay,'s', "SCREEN SIZE"},
  {1,"M_MSENS",  M_ChangeSensitivity,'m', "MOUSE SENSITIVITY"},
  {1,"M_SVOL",   M_Sound,'s', "SOUND VOLUME"},
};

menu_t OptionsDef =
{
  opt_end,
  &MainDef,
  OptionsMenu,
  M_DrawOptions,
  60,37,
  0
};

//
// M_Options
//
char detailNames[2][9] = {"M_GDHIGH","M_GDLOW"};
char msgNames[2][9]  = {"M_MSGOFF","M_MSGON"};


void M_DrawOptions(void)
{
  /* Heretic and Hexen have none of Doom's option-screen graphics
   * (M_OPTTTL, M_MSGON/M_MSGOFF, M_GDHIGH/M_GDLOW).  Drawing a missing
   * lump is not free: the name lookup and the patch drawer each log an
   * error line through the frontend every call, so this routine alone
   * produced six error-log lines per displayed frame under the Raven
   * games -- enough to drag the whole frame down on frontends whose log
   * output goes to a console.  Draw the same information in the big
   * Raven font instead, like the other Raven menu screens do. */
  if (raven)
  {
    M_DrawTextB(160 - M_TextBWidth("OPTIONS") / 2, 15, "OPTIONS");

    M_DrawTextB(OptionsDef.x + 120, OptionsDef.y + LINEHEIGHT*messages,
                showMessages ? "ON" : "OFF");

    M_DrawTextB(OptionsDef.x + 150, OptionsDef.y + LINEHEIGHT*4,
                screenblocks ? "HIGH" : "LOW");
    return;
  }

  // CPhipps - patch drawing updated
  // proff/nicolas 09/20/98 -- changed for hi-res
  V_DrawNamePatch(108, 15, 0, "M_OPTTTL", CR_DEFAULT, VPT_STRETCH);

  V_DrawNamePatch(OptionsDef.x + 120, OptionsDef.y+LINEHEIGHT*messages, 0,
      msgNames[showMessages], CR_DEFAULT, VPT_STRETCH);

  V_DrawNamePatch(OptionsDef.x + 150, OptionsDef.y + (LINEHEIGHT*4), 0,
      detailNames[!screenblocks], CR_DEFAULT, VPT_STRETCH);
}

void M_Options(int choice)
{
  M_SetupNextMenu(&OptionsDef);
}

/////////////////////////////
//
// M_QuitDOOM
//
int quitsounds[8] =
{
  sfx_pldeth,
  sfx_dmpain,
  sfx_popain,
  sfx_slop,
  sfx_telept,
  sfx_posit1,
  sfx_posit3,
  sfx_sgtatk
};

int quitsounds2[8] =
{
  sfx_vilact,
  sfx_getpow,
  sfx_boscub,
  sfx_slop,
  sfx_skeswg,
  sfx_kntdth,
  sfx_bspact,
  sfx_sgtatk
};

dbool quit_pressed = false;

static void M_QuitResponse(int ch)
{
  if (ch != 'y')
    return;
  quit_pressed = true;
}

void M_QuitDOOM(int choice)
{
  // We pick index 0 which is language sensitive,
  // or one at random, between 1 and maximum number.
  // Ty 03/27/98 - externalized DOSY as a string s_DOSY that's in the sprintf
  has_exited = 0;
  M_QuitResponse('y');
}

/////////////////////////////
//
// SOUND VOLUME MENU
//

// numerical values for the Sound Volume menu items
// The 'empty' slots are where the sliding scales appear.

enum
{
  sfx_vol,
  sfx_empty1,
  music_vol,
  sfx_empty2,
  sound_end
} sound_e;

// The definitions of the Sound Volume menu

menuitem_t SoundMenu[]=
{
  {2,"M_SFXVOL",M_SfxVol,'s',"Sfx Volume"},
  {-1,"",NULL,0,NULL},
  {2,"M_MUSVOL",M_MusicVol,'m', "Music Volume"},
  {-1,"",NULL,0,NULL}
};

menu_t SoundDef =
{
  sound_end,
  &OptionsDef,
  SoundMenu,
  M_DrawSound,
  80,64,
  0
};

//
// Change Sfx & Music volumes
//

void M_DrawSound(void)
{
  /* M_SVOL is Doom-only; under the Raven games draw the title in the big
   * font instead of logging two missing-lump errors per frame. */
  if (raven)
    M_DrawTextB(160 - M_TextBWidth("SOUND VOLUME") / 2, 38, "SOUND VOLUME");
  else
    // CPhipps - patch drawing updated
    V_DrawNamePatch(60, 38, 0, "M_SVOL", CR_DEFAULT, VPT_STRETCH);

  M_DrawThermo(SoundDef.x,SoundDef.y+LINEHEIGHT*(sfx_vol+1),16,snd_SfxVolume);

  M_DrawThermo(SoundDef.x,SoundDef.y+LINEHEIGHT*(music_vol+1),16,snd_MusicVolume);
}

void M_Sound(int choice)
{
  M_SetupNextMenu(&SoundDef);
}

void M_SfxVol(int choice)
{
  switch(choice)
    {
    case 0:
      if (snd_SfxVolume)
        snd_SfxVolume--;
      break;
    case 1:
      if (snd_SfxVolume < 15)
        snd_SfxVolume++;
      break;
    }

  S_SetSfxVolume(snd_SfxVolume /* *8 */);
}

void M_MusicVol(int choice)
{
  switch(choice)
    {
    case 0:
      if (snd_MusicVolume)
        snd_MusicVolume--;
      break;
    case 1:
      if (snd_MusicVolume < 15)
        snd_MusicVolume++;
      break;
    }

  S_SetMusicVolume(snd_MusicVolume /* *8 */);
}

/////////////////////////////
//
// MOUSE SENSITIVITY MENU -- killough
//

// numerical values for the Mouse Sensitivity menu items
// The 'empty' slots are where the sliding scales appear.

enum
{
  mouse_horiz,
  mouse_empty1,
  mouse_vert,
  mouse_empty2,
  mouse_end
} mouse_e;

// The definitions of the Mouse Sensitivity menu

menuitem_t MouseMenu[]=
{
  {2,"M_HORSEN",M_MouseHoriz,'h', "HORIZONTAL"},
  {-1,"",NULL,0,NULL},
  {2,"M_VERSEN",M_MouseVert,'v', "VERTICAL"},
  {-1,"",NULL,0,NULL}
};

menu_t MouseDef =
{
  mouse_end,
  &OptionsDef,
  MouseMenu,
  M_DrawMouse,
  60,64,
  0
};


// I'm using a scale of 100 since I don't know what's normal -- killough.

#define MOUSE_SENS_MAX 100

//
// Change Mouse Sensitivities -- killough
//

void M_DrawMouse(void)
{
  int mhmx,mvmx; /* jff 4/3/98 clamp drawn position    99max mead */

  /* M_MSENS is Doom-only; under the Raven games draw the title in the big
   * font instead of logging two missing-lump errors per frame. */
  if (raven)
    M_DrawTextB(160 - M_TextBWidth("MOUSE SENSITIVITY") / 2, 38,
                "MOUSE SENSITIVITY");
  else
    // CPhipps - patch drawing updated
    V_DrawNamePatch(60, 38, 0, "M_MSENS", CR_DEFAULT, VPT_STRETCH);

  //jff 4/3/98 clamp horizontal sensitivity display
  mhmx = mouseSensitivity_horiz>99? 99 : mouseSensitivity_horiz; /*mead*/
  M_DrawThermo(MouseDef.x,MouseDef.y+LINEHEIGHT*(mouse_horiz+1),100,mhmx);
  //jff 4/3/98 clamp vertical sensitivity display
  mvmx = mouseSensitivity_vert>99? 99 : mouseSensitivity_vert; /*mead*/
  M_DrawThermo(MouseDef.x,MouseDef.y+LINEHEIGHT*(mouse_vert+1),100,mvmx);
}

void M_ChangeSensitivity(int choice)
{
  M_SetupNextMenu(&MouseDef);      // killough

  //  switch(choice)
  //      {
  //    case 0:
  //      if (mouseSensitivity)
  //        mouseSensitivity--;
  //      break;
  //    case 1:
  //      if (mouseSensitivity < 9)
  //        mouseSensitivity++;
  //      break;
  //      }
}

void M_MouseHoriz(int choice)
{
  M_Mouse(choice, &mouseSensitivity_horiz);
}

void M_MouseVert(int choice)
{
  M_Mouse(choice, &mouseSensitivity_vert);
}

void M_Mouse(int choice, int *sens)
{
  switch(choice)
    {
    case 0:
      if (*sens)
        --*sens;
      break;
    case 1:
      if (*sens < 99)
        ++*sens;              /*mead*/
      break;
    }
}

/////////////////////////////
//
//    M_QuickSave
//

char tempstring[80];

void M_QuickSave(void)
{
  if (!usergame && (!demoplayback || netgame)) { /* killough 10/98 */
    S_StartSound(NULL,M_MenuSound(sfx_oof));
    return;
  }

  if (gamestate != GS_LEVEL)
    return;

  if (quickSaveSlot < 0) {
    M_StartControlPanel();
    M_ReadSaveStrings();
    M_SetupNextMenu(&SaveDef);
    quickSaveSlot = -2; // means to pick a slot now
    return;
  }
  sprintf(tempstring,s_QSPROMPT,savegamestrings[quickSaveSlot]); // Ty 03/27/98 - externalized
  M_DoSave(quickSaveSlot);
  S_StartSound(NULL,M_MenuSound(sfx_swtchx));
}

/////////////////////////////
//
// M_QuickLoad
//

static void M_QuickLoadResponse(int ch)
{
  if (ch == 'y') {
    M_LoadSelect(quickSaveSlot);
    S_StartSound(NULL,M_MenuSound(sfx_swtchx));
  }
}

void M_QuickLoad(void)
{
  // cph - removed restriction against quickload in a netgame

  if (quickSaveSlot < 0) {
    M_StartMessage(s_QSAVESPOT,NULL,FALSE); // Ty 03/27/98 - externalized
    return;
  }
  sprintf(tempstring,s_QLPROMPT,savegamestrings[quickSaveSlot]); // Ty 03/27/98 - externalized
  M_QuickLoadResponse('y');
}

/////////////////////////////
//
// M_EndGame
//

static void M_EndGameResponse(int ch)
{
  if (ch != 'y')
    return;

  currentMenu->lastOn = itemOn;
  M_ClearMenus ();
  D_StartTitle ();
}

void M_EndGame(int choice)
{
  if (D_LinkPlaying())
    {
    D_LinkLeave();
    return;
    }
  if (netgame)
    {
    M_StartMessage(s_NETEND,NULL,FALSE); // Ty 03/27/98 - externalized
    return;
    }
  M_EndGameResponse('y');
}

/////////////////////////////
//
//    Toggle messages on/off
//

void M_ChangeMessages(int choice)
{
  (void)choice; // unused, but needed in method signature due to menu logic

  showMessages = 1 - showMessages;

  if (!showMessages)
    players[consoleplayer].message = s_MSGOFF; // Ty 03/27/98 - externalized
  else
    players[consoleplayer].message = s_MSGON ; // Ty 03/27/98 - externalized

  message_dontfuckwithme = TRUE;
}

/////////////////////////////
//
// CHANGE DISPLAY SIZE
//
//

void M_SizeDisplay(int choice)
{
  if (screenblocks == choice && choice == 1) {
    // If it's already on full screen, cycle the hud_mode instead
    hud_mode = (hud_mode>1)? 0 : hud_mode+1;
  } else {
    screenblocks = choice;
    R_SetViewSize (screenblocks);
  }
}

//
// End of Original Menus
//
/////////////////////////////////////////////////////////////////////////////

/////////////////////////////////////////////////////////////////////////////
//
// SETUP MENU (phares)
//
// We've added a set of Setup Screens from which you can configure a number
// of variables w/o having to restart the game. There are 7 screens:
//
//    Key Bindings
//    Weapons
//    Status Bar / HUD
//    Automap
//    Enemies
//    Messages
//    Chat Strings
//
// killough 10/98: added Compatibility and General menus
//

/////////////////////////////
//
// Some utility macros for initializing setup_menu_t items

#define SETUP_MENU(T,F,G,X,Y,V)     {T        ,F                         ,G     ,X,Y,V     ,0,0,NULL,NULL}
#define SETUP_MENU_KEY(T,G,X,Y,K,M) {T        ,S_KEY                     ,G     ,X,Y,{K}   ,M,0,NULL,NULL}
#define SETUP_MENU_TITLE(T,X,Y)     {T        ,S_SKIP|S_TITLE            ,m_null,X,Y,{NULL},0,0,NULL,NULL}
#define SETUP_MENU_CREDIT(T,X,Y)    {T        ,S_SKIP|S_CREDIT|S_LEFTJUST,m_null,X,Y,{NULL},0,0,NULL,NULL}
#define SETUP_MENU_PREV(G,X,Y)      {"<- PREV",S_SKIP|S_PREV             ,m_null,X,Y,{G}   ,0,0,NULL,NULL}
#define SETUP_MENU_NEXT(G,X,Y)      {"NEXT ->",S_SKIP|S_NEXT             ,m_null,X,Y,{G}   ,0,0,NULL,NULL}
#define SETUP_MENU_RESET            {NULL     ,S_RESET     ,m_null,X_BUTTON,Y_BUTTON,{NULL},0,0,NULL,NULL}
#define SETUP_MENU_END              {NULL     ,S_SKIP|S_END              ,m_null,0,0,{NULL},0,0,NULL,NULL}

/////////////////////////////
//
// dbools for setup screens
// these tell you what state the setup screens are in, and whether any of
// the overlay screens (automap colors, reset button message) should be
// displayed

dbool setup_active      = FALSE; // in one of the setup screens
dbool set_keybnd_active = FALSE; // in key binding setup screens
dbool set_weapon_active = FALSE; // in weapons setup screen
dbool set_status_active = FALSE; // in status bar/hud setup screen
dbool set_auto_active   = FALSE; // in automap setup screen
dbool set_enemy_active  = FALSE; // in enemies setup screen
dbool set_mess_active   = FALSE; // in messages setup screen
dbool set_chat_active   = FALSE; // in chat string setup screen
dbool setup_select      = FALSE; // changing an item
dbool setup_gather      = FALSE; // gathering keys for value
dbool colorbox_active   = FALSE; // color palette being shown
dbool default_verify    = FALSE; // verify reset defaults decision
dbool set_general_active = FALSE;
dbool set_compat_active = FALSE;

/////////////////////////////
//
// set_menu_itemon is an index that starts at zero, and tells you which
// item on the current screen the cursor is sitting on.
//
// current_setup_menu is a pointer to the current setup menu table.

int set_menu_itemon; // which setup item is selected?   // phares 3/98
setup_menu_t* current_setup_menu; // points to current setup menu table

/////////////////////////////
//
// The menu_buffer is used to construct strings for display on the screen.

static char menu_buffer[64];

/////////////////////////////
//
// The setup_e enum is used to provide a unique number for each group of Setup
// Screens.

enum
{
  set_compat,
  set_key_bindings,
  set_weapons,
  set_statbar,
  set_automap,
  set_enemy,
  set_messages,
  set_chatstrings,
  set_setup_end
} setup_e;

int setup_screen; // the current setup screen. takes values from setup_e

/////////////////////////////
//
// SetupMenu is the definition of what the main Setup Screen should look
// like. Each entry shows that the cursor can land on each item (1), the
// built-in graphic lump (i.e. "M_KEYBND") that should be displayed,
// the program which takes over when an item is selected, and the hotkey
// associated with the item.

menuitem_t SetupMenu[]=
{
  {1,"M_COMPAT",M_Compat,     'p', "DOOM COMPATIBILITY"},
  {1,"M_KEYBND",M_KeyBindings,'k', "KEY BINDINGS"},
  {1,"M_WEAP"  ,M_Weapons,    'w', "WEAPONS"},
  {1,"M_STAT"  ,M_StatusBar,  's', "STATUS BAR / HUD"},
  {1,"M_AUTO"  ,M_Automap,    'a', "AUTOMAP"},
  {1,"M_ENEM"  ,M_Enemy,      'e', "ENEMIES"},
  {1,"M_MESS"  ,M_Messages,   'm', "MESSAGES"},
  {1,"M_CHAT"  ,M_ChatStrings,'c', "CHAT STRINGS"},
};

/////////////////////////////
//
// M_DoNothing does just that: nothing. Just a placeholder.

static void M_DoNothing(int choice)
{
}

/////////////////////////////
//
// Items needed to satisfy the 'Big Font' menu structures:
//
// the generic_setup_e enum mimics the 'Big Font' menu structures, but
// means nothing to the Setup Menus.

enum
{
  generic_setupempty1,
  generic_setup_end
} generic_setup_e;

// Generic_Setup is a do-nothing definition that the mainstream Menu code
// can understand, while the Setup Menu code is working. Another placeholder.

menuitem_t Generic_Setup[] =
{
  {1,"",M_DoNothing,0,NULL}
};

/////////////////////////////
//
// SetupDef is the menu definition that the mainstream Menu code understands.
// This is used by M_Setup (below) to define what is drawn and what is done
// with the main Setup screen.

menu_t  SetupDef =
{
  set_setup_end, // number of Setup Menu items (Key Bindings, etc.)
  &OptionsDef,   // menu to return to when BACKSPACE is hit on this menu
  SetupMenu,     // definition of items to show on the Setup Screen
  M_DrawSetup,   // program that draws the Setup Screen
  59,37,         // x,y position of the skull (modified when the skull is
                 // drawn). The skull is parked on the upper-left corner
                 // of the Setup screens, since it isn't needed as a cursor
  0              // last item the user was on for this menu
};

/////////////////////////////
//
// Here are the definitions of the individual Setup Menu screens. They
// follow the format of the 'Big Font' menu structures. See the comments
// for SetupDef (above) to help understand what each of these says.

menu_t KeybndDef =
{
  generic_setup_end,
  &SetupDef,
  Generic_Setup,
  M_DrawKeybnd,
  34,5,      // skull drawn here
  0
};

menu_t WeaponDef =
{
  generic_setup_end,
  &SetupDef,
  Generic_Setup,
  M_DrawWeapons,
  34,5,      // skull drawn here
  0
};

menu_t StatusHUDDef =
{
  generic_setup_end,
  &SetupDef,
  Generic_Setup,
  M_DrawStatusHUD,
  34,5,      // skull drawn here
  0
};

menu_t AutoMapDef =
{
  generic_setup_end,
  &SetupDef,
  Generic_Setup,
  M_DrawAutoMap,
  34,5,      // skull drawn here
  0
};

menu_t EnemyDef =                                           // phares 4/08/98
{
  generic_setup_end,
  &SetupDef,
  Generic_Setup,
  M_DrawEnemy,
  34,5,      // skull drawn here
  0
};

menu_t MessageDef =                                         // phares 4/08/98
{
  generic_setup_end,
  &SetupDef,
  Generic_Setup,
  M_DrawMessages,
  34,5,      // skull drawn here
  0
};

menu_t ChatStrDef =                                         // phares 4/10/98
{
  generic_setup_end,
  &SetupDef,
  Generic_Setup,
  M_DrawChatStrings,
  34,5,      // skull drawn here
  0
};

menu_t GeneralDef =                                           // killough 10/98
{
  generic_setup_end,
  &OptionsDef,
  Generic_Setup,
  M_DrawGeneral,
  34,5,      // skull drawn here
  0
};

menu_t CompatDef =                                           // killough 10/98
{
  generic_setup_end,
  &SetupDef,
  Generic_Setup,
  M_DrawCompat,
  34,5,      // skull drawn here
  0
};

/////////////////////////////
//
// Draws the Title for the main Setup screen

void M_DrawSetup(void)
{
  // CPhipps - patch drawing updated
  M_DrawTitle(124, 15, "M_SETUP", CR_DEFAULT, "SETUP", CR_GOLD);
}

/////////////////////////////
//
// Uses the SetupDef structure to draw the menu items for the main
// Setup screen

void M_Setup(int choice)
{
  M_SetupNextMenu(&SetupDef);
}

/////////////////////////////
//
// Data that's used by the Setup screen code
//
// Establish the message colors to be used

#define CR_TITLE  CR_GOLD
#define CR_SET    CR_GREEN
#define CR_ITEM   CR_RED
#define CR_HILITE CR_LIGHT
#define CR_SELECT CR_GRAY

// Data used by the Automap color selection code

#define CHIP_SIZE 7 // size of color block for colored items

#define COLORPALXORIG ((320 - 16*(CHIP_SIZE+1))/2)
#define COLORPALYORIG ((200 - 16*(CHIP_SIZE+1))/2)

#define PAL_BLACK   0
#define PAL_WHITE   4

// Data used by the Chat String editing code

#define CHAT_STRING_BFR_SIZE 128

// chat strings must fit in this screen space
// killough 10/98: reduced, for more general uses
#define MAXCHATWIDTH         272

int   chat_index;
char* chat_string_buffer; // points to new chat strings while editing

/////////////////////////////
//
// phares 4/17/98:
// Added 'Reset to Defaults' Button to Setup Menu screens
// This is a small button that sits in the upper-right-hand corner of
// the first screen for each group. It blinks when selected, thus the
// two patches, which it toggles back and forth.

char ResetButtonName[2][8] = {"M_BUTT1","M_BUTT2"};

/////////////////////////////
//
// phares 4/18/98:
// Consolidate Item drawing code
//
// M_DrawItem draws the description of the provided item (the left-hand
// part). A different color is used for the text depending on whether the
// item is selected or not, or whether it's about to change.

// CPhipps - static, hanging else removed, const parameter
static void M_DrawItem(const setup_menu_t* s)
{
  int x = s->m_x;
  int y = s->m_y;
  int flags = s->m_flags;
  if (flags & S_RESET)

    // This item is the reset button
    // Draw the 'off' version if this isn't the current menu item
    // Draw the blinking version in tune with the blinking skull otherwise

    // proff/nicolas 09/20/98 -- changed for hi-res
    // CPhipps - Patch drawing updated, reformatted

    V_DrawNamePatch(x, y, 0, ResetButtonName[(flags & (S_HILITE|S_SELECT)) ? whichSkull : 0],
        CR_DEFAULT, VPT_STRETCH);

  else { // Draw the item string
    int w = 0;
    int color =
  flags & S_SELECT ? CR_SELECT :
  flags & S_HILITE ? CR_HILITE :
  flags & (S_TITLE|S_NEXT|S_PREV) ? CR_TITLE : CR_ITEM; // killough 10/98

    /* killough 10/98:
     * Enhance to support multiline text separated by newlines.
     * This supports multiline items on horizontally-crowded menus.
     *
     * The item text is a constant from a static table, so the common
     * single-line case is drawn in place with no allocation. Only the
     * rare multiline item (one containing '\n') needs the strdup/strtok
     * split, so the per-frame malloc/free is confined to that case
     * instead of running for every item every frame.
     */

    if (!strchr(s->m_text, '\n'))
      {
  strcpy(menu_buffer, s->m_text);
  if (!(flags & S_LEFTJUST))
    w = M_GetPixelWidth(menu_buffer) + 4;
  M_DrawMenuString(x - w, y, color);
      }
    else
      {
  char *p, *t;
  for (p = t = strdup(s->m_text); (p = strtok(p,"\n")); y += 8, p = NULL)
    {      /* killough 10/98: support left-justification: */
      strcpy(menu_buffer,p);
      w = (flags & S_LEFTJUST) ? 0 : M_GetPixelWidth(menu_buffer) + 4;
      M_DrawMenuString(x - w, y ,color);
    }
  free(t);
      }
  }
}

// If a number item is being changed, allow up to N keystrokes to 'gather'
// the value. Gather_count tells you how many you have so far. The legality
// of what is gathered is determined by the low/high settings for the item.

#define MAXGATHER 5
int  gather_count;
char gather_buffer[MAXGATHER+1];  // killough 10/98: make input character-based

/////////////////////////////
//
// phares 4/18/98:
// Consolidate Item Setting drawing code
//
// M_DrawSetting draws the setting of the provided item (the right-hand
// part. It determines the text color based on whether the item is
// selected or being changed. Then, depending on the type of item, it
// displays the appropriate setting value: yes/no, a key binding, a number,
// a paint chip, etc.

static void M_DrawSetting(const setup_menu_t* s)
{
  int x = s->m_x, y = s->m_y, flags = s->m_flags, color;

  // Determine color of the text. This may or may not be used later,
  // depending on whether the item is a text string or not.

  color = flags & S_SELECT ? CR_SELECT : flags & S_HILITE ? CR_HILITE : CR_SET;

  // Is the item a YES/NO item?

  if (flags & S_YESNO) {
    strcpy(menu_buffer,*s->var.def->location.pi ? "YES" : "NO");
    M_DrawMenuString(x,y,color);
    return;
  }

  // Is the item a simple number?

  if (flags & S_NUM) {
    // killough 10/98: We must draw differently for items being gathered.
    if (flags & (S_HILITE|S_SELECT) && setup_gather) {
      gather_buffer[gather_count] = 0;
      strcpy(menu_buffer, gather_buffer);
    }
    else
      sprintf(menu_buffer,"%d",*s->var.def->location.pi);
    M_DrawMenuString(x,y,color);
    return;
  }

  // Is the item a key binding?

  if (flags & S_KEY) { // Key Binding
    int *key = s->var.m_key;

    // Draw the key bound to the action

    if (key) {
      M_GetKeyString(*key,0); // string to display
      if (key == &key_up || key == &key_down || key == &key_speed ||
         key == &key_fire || key == &key_strafe || key == &key_use)
  {
    if (s->m_mouse && *s->m_mouse != -1)
      sprintf(menu_buffer + strlen(menu_buffer), "/MB%d",
        *s->m_mouse+1);
  }
      M_DrawMenuString(x,y,color);
    }
    return;
  }

  // Is the item a weapon number?
  // OR, Is the item a colored text string from the Automap?
  //
  // killough 10/98: removed special code, since the rest of the engine
  // already takes care of it, and this code prevented the user from setting
  // their overall weapons preferences while playing Doom 1.
  //
  // killough 11/98: consolidated weapons code with color range code

  if (flags & (S_WEAP|S_CRITEM)) // weapon number or color range
    {
      sprintf(menu_buffer,"%d", *s->var.def->location.pi);
      M_DrawMenuString(x,y, flags & S_CRITEM ? *s->var.def->location.pi : color);
      return;
    }

  // Is the item a paint chip?

  if (flags & S_COLOR) // Automap paint chip
    {
      int ch;

      ch = *s->var.def->location.pi;
      // proff 12/6/98: Drawing of colorchips completly changed for hi-res, it now uses a patch
      // draw the paint chip
      V_FillRect(x*SCREENWIDTH/320, (y-1)*SCREENHEIGHT/200,
                    8*SCREENWIDTH/320, 8*SCREENHEIGHT/200,
                 PAL_BLACK);
      V_FillRect((x+1)*SCREENWIDTH/320, y*SCREENHEIGHT/200,
                        6*SCREENWIDTH/320, 6*SCREENHEIGHT/200,
                 (uint8_t)ch);

      if (!ch && W_CheckNumForName("M_PALNO") >= 0) // don't show this item in automap mode
  V_DrawNamePatch(x+1,y,0,"M_PALNO", CR_DEFAULT, VPT_STRETCH);
      return;
    }

  // Is the item a chat string?
  // killough 10/98: or a filename?

  if (flags & S_STRING) {
    /* cph - cast to char* as it's really a Z_Strdup'd string (see m_misc.h) */
    union { const char **c; char **s; } u; // type punning via unions
    char *text;

    u.c = s->var.def->location.ppsz;
    text = *(u.s);

    // Are we editing this string? If so, display a cursor under
    // the correct character.

    if (setup_select && (s->m_flags & (S_HILITE|S_SELECT))) {
      int cursor_start, char_width;
      char c[2];

      // If the string is too wide for the screen, trim it back,
      // one char at a time until it fits. This should only occur
      // while you're editing the string.

      while (M_GetPixelWidth(text) >= MAXCHATWIDTH) {
  int len = strlen(text);
  text[--len] = 0;
  if (chat_index > len)
    chat_index--;
      }

      // Find the distance from the beginning of the string to
      // where the cursor should be drawn, plus the width of
      // the char the cursor is under..

      *c = text[chat_index]; // hold temporarily
      c[1] = 0;
      char_width = M_GetPixelWidth(c);
      if (char_width == 1)
  char_width = 7; // default for end of line
      text[chat_index] = 0; // NULL to get cursor position
      cursor_start = M_GetPixelWidth(text);
      text[chat_index] = *c; // replace stored char

      // Now draw the cursor
      // proff 12/6/98: Drawing of cursor changed for hi-res
      V_FillRect(((x+cursor_start-1)*SCREENWIDTH)/320, (y*SCREENHEIGHT)/200,
      (char_width*SCREENWIDTH)/320, 9*SCREENHEIGHT/200, PAL_WHITE);
    }

    // Draw the setting for the item

    strcpy(menu_buffer,text);
    M_DrawMenuString(x,y,color);
    return;
  }

  // Is the item a selection of choices?

  if (flags & S_CHOICE) {
    if (s->var.def->type == def_int) {
      if (s->selectstrings == NULL) {
        sprintf(menu_buffer,"%d",*s->var.def->location.pi);
      } else {
        strcpy(menu_buffer,s->selectstrings[*s->var.def->location.pi]);
      }
    }

    if (s->var.def->type == def_str) {
      sprintf(menu_buffer,"%s", *s->var.def->location.ppsz);
    }

    M_DrawMenuString(x,y,color);
    return;
  }
}

/////////////////////////////
//
// M_DrawScreenItems takes the data for each menu item and gives it to
// the drawing routines above.

// CPhipps - static, const parameter, formatting
static void M_DrawScreenItems(const setup_menu_t* src)
{
  if (print_warning_about_changes > 0) { /* killough 8/15/98: print warning */
    if (warning_about_changes & S_BADVAL) {
  strcpy(menu_buffer, "Value out of Range");
  M_DrawMenuString(100,176,CR_RED);
    } else if (warning_about_changes & S_PRGWARN) {
        strcpy(menu_buffer, "Warning: Program must be restarted to see changes");
  M_DrawMenuString(3, 176, CR_RED);
    } else if (warning_about_changes & S_BADVID) {
        strcpy(menu_buffer, "Video mode not supported");
  M_DrawMenuString(80,176,CR_RED);
    } else {
  strcpy(menu_buffer, "Warning: Changes are pending until next game");
        M_DrawMenuString(18,184,CR_RED);
    }
  }

  while (!(src->m_flags & S_END)) {

    // See if we're to draw the item description (left-hand part)

    if (src->m_flags & S_SHOWDESC)
      M_DrawItem(src);

    // See if we're to draw the setting (right-hand part)

    if (src->m_flags & S_SHOWSET)
      M_DrawSetting(src);
    src++;
  }
}

/////////////////////////////
//
// Data used to draw the "are you sure?" dialogue box when resetting
// to defaults.

#define VERIFYBOXXORG 66
#define VERIFYBOXYORG 88
#define PAL_GRAY1  91
#define PAL_GRAY2  98
#define PAL_GRAY3 105

// And the routine to draw it.

static void M_DrawDefVerify(void)
{
  // Dialog background will use a patch if available, otherwise draw a black box
  int lump = W_CheckNumForName("M_VBOX");
  if ( lump != -1 )
    V_DrawNumPatch(VERIFYBOXXORG,VERIFYBOXYORG,0,lump,CR_DEFAULT,VPT_STRETCH);
  else {
    fline_t boxdiag = {
      { VERIFYBOXXORG, 	VERIFYBOXYORG },
      { VERIFYBOXXORG+187,	VERIFYBOXYORG+23 },
    };
    V_DrawBox(&boxdiag, 0);
  }

  // The blinking messages is keyed off of the blinking of the
  // cursor skull.
  if (whichSkull) { // blink the text
    strcpy(menu_buffer,"Reset to defaults? (Y or N)");
    M_DrawMenuString(VERIFYBOXXORG+8,VERIFYBOXYORG+8,CR_RED);
  }
}


/////////////////////////////
//
// phares 4/18/98:
// M_DrawInstructions writes the instruction text just below the screen title
//
// cph 2006/08/06 - go back to the Boom version, and then clean up by using
// M_DrawStringCentered (much better than all those magic 'x' valies!)

static void M_DrawInstructions(void)
{
  int flags = current_setup_menu[set_menu_itemon].m_flags;

  // There are different instruction messages depending on whether you
  // are changing an item or just sitting on it.

  if (setup_select) {
    switch (flags & (S_KEY | S_YESNO | S_WEAP | S_NUM | S_COLOR | S_CRITEM | S_CHAT | S_RESET | S_FILE | S_CHOICE)) {
      case S_KEY:
        // See if a joystick or mouse button setting is allowed for
        // this item.
        if (current_setup_menu[set_menu_itemon].m_mouse)
          M_DrawStringCentered(160, 20, CR_SELECT, "Press key or button for this action");
        else
          M_DrawStringCentered(160, 20, CR_SELECT, "Press key for this action");
        break;

    case S_YESNO:
      M_DrawStringCentered(160, 20, CR_SELECT, "Press ENTER key to toggle");
      break;
    case S_WEAP:
      M_DrawStringCentered(160, 20, CR_SELECT, "Enter weapon number");
      break;
    case S_NUM:
      M_DrawStringCentered(160, 20, CR_SELECT, "Enter value. Press ENTER when finished.");
      break;
    case S_COLOR:
      M_DrawStringCentered(160, 20, CR_SELECT, "Select color and press enter");
      break;
    case S_CRITEM:
      M_DrawStringCentered(160, 20, CR_SELECT, "Enter value");
      break;
    case S_CHAT:
      M_DrawStringCentered(160, 20, CR_SELECT, "Type/edit chat string and Press ENTER");
      break;
    case S_FILE:
      M_DrawStringCentered(160, 20, CR_SELECT, "Type/edit filename and Press ENTER");
      break;
    case S_CHOICE:
      M_DrawStringCentered(160, 20, CR_SELECT, "Press left or right to choose");
      break;
    case S_RESET:
      break;
    }
  } else {
    if (flags & S_RESET)
      M_DrawStringCentered(160, 20, CR_HILITE, "Press ENTER key to reset to defaults");
    else
      M_DrawStringCentered(160, 20, CR_HILITE, "Press Enter to Change");
  }
}


/////////////////////////////
//
// The Key Binding Screen tables.

#define KB_X  160
#define KB_PREV  57
#define KB_NEXT 310
#define KB_Y   31

// phares 4/16/98:
// X,Y position of reset button. This is the same for every screen, and is
// only defined once here.

#define X_BUTTON 300
#define Y_BUTTON   3

// Definitions of the (in this case) four key binding screens.

setup_menu_t keys_settings1[];
setup_menu_t keys_settings2[];
setup_menu_t keys_settings3[];
setup_menu_t keys_settings4[];

// The table which gets you from one screen table to the next.

setup_menu_t* keys_settings[] =
{
  keys_settings1,
  keys_settings2,
  keys_settings3,
  keys_settings4,
  NULL
};

int mult_screens_index; // the index of the current screen in a set

// Here's an example from this first screen, with explanations.
//
//  {
//  "STRAFE",      // The description of the item ('strafe' key)
//  S_KEY,         // This is a key binding item
//  m_scrn,        // It belongs to the m_scrn group. Its key cannot be
//                 // bound to two items in this group.
//  KB_X,          // The X offset of the start of the right-hand side
//  KB_Y+ 8*8,     // The Y offset of the start of the right-hand side.
//                 // Always given in multiples off a baseline.
//  &key_strafe,   // The variable that holds the key value bound to this
//                    OR a string that holds the config variable name.
//                    OR a pointer to another setup_menu
//  &mousebstrafe, // The variable that holds the mouse button bound to
                   // this. If zero, no mouse button can be bound here.
//  }

// The first Key Binding screen table.
// Note that the Y values are ascending. If you need to add something to
// this table, (well, this one's not a good example, because it's full)
// you need to make sure the Y values still make sense so everything gets
// displayed.
//
// Note also that the first screen of each set has a line for the reset
// button. If there is more than one screen in a set, the others don't get
// the reset button.
//
// Note also that this screen has a "NEXT ->" line. This acts like an
// item, in that 'activating' it moves you along to the next screen. If
// there's a "<- PREV" item on a screen, it behaves similarly, moving you
// to the previous screen. If you leave these off, you can't move from
// screen to screen.

setup_menu_t keys_settings1[] =  // Key Binding screen strings
{
  SETUP_MENU_TITLE("MOVEMENT"         ,KB_X,KB_Y),
  SETUP_MENU_KEY("FORWARD"     ,m_scrn,KB_X,KB_Y+1*8,&key_up         ,&mousebforward),
  SETUP_MENU_KEY("BACKWARD"    ,m_scrn,KB_X,KB_Y+2*8,&key_down       ,&mousebbackward),
  SETUP_MENU_KEY("TURN LEFT"   ,m_scrn,KB_X,KB_Y+3*8,&key_left       ,0),
  SETUP_MENU_KEY("TURN RIGHT"  ,m_scrn,KB_X,KB_Y+4*8,&key_right      ,0),
  SETUP_MENU_KEY("RUN"         ,m_scrn,KB_X,KB_Y+5*8,&key_speed      ,0),
  SETUP_MENU_KEY("STRAFE LEFT" ,m_scrn,KB_X,KB_Y+6*8,&key_strafeleft ,0),
  SETUP_MENU_KEY("STRAFE RIGHT",m_scrn,KB_X,KB_Y+7*8,&key_straferight,0),
  SETUP_MENU_KEY("STRAFE"      ,m_scrn,KB_X,KB_Y+8*8,&key_strafe     ,&mousebstrafe),
  SETUP_MENU_KEY("AUTORUN"     ,m_scrn,KB_X,KB_Y+9*8,&key_autorun    ,0),
  SETUP_MENU_KEY("180 TURN"    ,m_scrn,KB_X,KB_Y+10*8,&key_reverse   ,0),
  SETUP_MENU_KEY("USE"         ,m_scrn,KB_X,KB_Y+11*8,&key_use       ,&mousebforward),

  SETUP_MENU_TITLE("MENUS"           ,KB_X,KB_Y+12*8),
  SETUP_MENU_KEY("NEXT ITEM"  ,m_menu,KB_X,KB_Y+13*8,&key_menu_down     ,0),
  SETUP_MENU_KEY("PREV ITEM"  ,m_menu,KB_X,KB_Y+14*8,&key_menu_up       ,0),
  SETUP_MENU_KEY("LEFT"       ,m_menu,KB_X,KB_Y+15*8,&key_menu_left     ,0),
  SETUP_MENU_KEY("RIGHT"      ,m_menu,KB_X,KB_Y+16*8,&key_menu_right    ,0),
  SETUP_MENU_KEY("BACKSPACE"  ,m_menu,KB_X,KB_Y+17*8,&key_menu_backspace,0),
  SETUP_MENU_KEY("SELECT ITEM",m_menu,KB_X,KB_Y+18*8,&key_menu_enter    ,0),
  SETUP_MENU_KEY("EXIT"       ,m_menu,KB_X,KB_Y+19*8,&key_menu_escape   ,0),

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  SETUP_MENU_NEXT(keys_settings2, KB_NEXT, KB_Y+20*8),

  // Final entry
  SETUP_MENU_END
};

setup_menu_t keys_settings2[] =  // Key Binding screen strings
{
   SETUP_MENU_TITLE("SCREEN"      ,KB_X,KB_Y),

  // phares 4/13/98:
  // key_help and key_escape can no longer be rebound. This keeps the
  // player from getting themselves in a bind where they can't remember how
  // to get to the menus, and can't remember how to get to the help screen
  // to give them a clue as to how to get to the menus. :)

  // Also, the keys assigned to these functions cannot be bound to other
  // functions. Introduce an S_KEEP flag to show that you cannot swap this
  // key with other keys in the same 'group'. (m_scrn, etc.)

  SETUP_MENU("HELP",S_SKIP|S_KEEP,m_scrn,0,0,{&key_help}),
  SETUP_MENU("MENU",S_SKIP|S_KEEP,m_scrn,0,0,{&key_escape}),

  // killough 10/98: hotkey for entering setup menu:
  SETUP_MENU_KEY("SETUP"      ,m_scrn,KB_X,KB_Y+ 1*8,&key_setup,0),
  SETUP_MENU_KEY("PAUSE"      ,m_scrn,KB_X,KB_Y+ 2*8,&key_pause,0),
  SETUP_MENU_KEY("AUTOMAP"    ,m_scrn,KB_X,KB_Y+ 3*8,&key_map,0),
  SETUP_MENU_KEY("VOLUME"     ,m_scrn,KB_X,KB_Y+ 4*8,&key_soundvolume,0),
  SETUP_MENU_KEY("HUD"        ,m_scrn,KB_X,KB_Y+ 5*8,&key_hud,0),
  SETUP_MENU_KEY("MESSAGES"   ,m_scrn,KB_X,KB_Y+ 6*8,&key_messages,0),
  SETUP_MENU_KEY("GAMMA FIX"  ,m_scrn,KB_X,KB_Y+ 7*8,&key_gamma,0),
  SETUP_MENU_KEY("SPY"        ,m_scrn,KB_X,KB_Y+ 8*8,&key_spy,0),
  SETUP_MENU_KEY("LARGER VIEW",m_scrn,KB_X,KB_Y+ 9*8,&key_zoomin,0),
  SETUP_MENU_KEY("SMALLER VIEW",m_scrn,KB_X,KB_Y+10*8,&key_zoomout,0),
  SETUP_MENU_KEY("SCREENSHOT" ,m_scrn,KB_X,KB_Y+11*8,&key_screenshot,0),

  SETUP_MENU_TITLE("GAME"            ,KB_X,KB_Y+12*8),
  SETUP_MENU_KEY("SAVE"       ,m_scrn,KB_X,KB_Y+13*8,&key_savegame,0),
  SETUP_MENU_KEY("LOAD"       ,m_scrn,KB_X,KB_Y+14*8,&key_loadgame,0),
  SETUP_MENU_KEY("QUICKSAVE"  ,m_scrn,KB_X,KB_Y+15*8,&key_quicksave,0),
  SETUP_MENU_KEY("QUICKLOAD"  ,m_scrn,KB_X,KB_Y+16*8,&key_quickload,0),
  SETUP_MENU_KEY("END GAME"   ,m_scrn,KB_X,KB_Y+17*8,&key_endgame,0),
  SETUP_MENU_KEY("QUIT"       ,m_scrn,KB_X,KB_Y+18*8,&key_quit,0),

  SETUP_MENU_PREV(keys_settings1,KB_PREV,KB_Y+20*8),
  SETUP_MENU_NEXT(keys_settings3,KB_NEXT,KB_Y+20*8),

  // Final entry
  SETUP_MENU_END
};

setup_menu_t keys_settings3[] =  // Key Binding screen strings
{
  SETUP_MENU_TITLE("WEAPONS"      ,KB_X,KB_Y),
  SETUP_MENU_KEY("FIST"    ,m_scrn,KB_X,KB_Y+ 1*8,&key_weapon1,0),
  SETUP_MENU_KEY("PISTOL"  ,m_scrn,KB_X,KB_Y+ 2*8,&key_weapon2,0),
  SETUP_MENU_KEY("SHOTGUN" ,m_scrn,KB_X,KB_Y+ 3*8,&key_weapon3,0),
  SETUP_MENU_KEY("CHAINGUN",m_scrn,KB_X,KB_Y+ 4*8,&key_weapon4,0),
  SETUP_MENU_KEY("ROCKET"  ,m_scrn,KB_X,KB_Y+ 5*8,&key_weapon5,0),
  SETUP_MENU_KEY("PLASMA"  ,m_scrn,KB_X,KB_Y+ 6*8,&key_weapon6,0),
  SETUP_MENU_KEY("BFG"     ,m_scrn,KB_X,KB_Y+ 7*8,&key_weapon7,0),
  SETUP_MENU_KEY("CHAINSAW",m_scrn,KB_X,KB_Y+ 8*8,&key_weapon8,0),
  SETUP_MENU_KEY("SSG"     ,m_scrn,KB_X,KB_Y+ 9*8,&key_weapon9,0),
  SETUP_MENU_KEY("BEST"    ,m_scrn,KB_X,KB_Y+10*8,&key_weapontoggle,0),
  SETUP_MENU_KEY("FIRE"    ,m_scrn,KB_X,KB_Y+11*8,&key_fire,&mousebfire),
  SETUP_MENU_KEY("NEXT"    ,m_scrn,KB_X,KB_Y+12*8,&key_weaponcycleup,0),
  SETUP_MENU_KEY("PREV"    ,m_scrn,KB_X,KB_Y+13*8,&key_weaponcycledown,0),

  SETUP_MENU_PREV(keys_settings2,KB_PREV,KB_Y+20*8),
  SETUP_MENU_NEXT(keys_settings4,KB_NEXT,KB_Y+20*8),

  // Final entry
  SETUP_MENU_END
};

setup_menu_t keys_settings4[] =  // Key Binding screen strings
{
  SETUP_MENU_TITLE("AUTOMAP"        ,KB_X,KB_Y),
  SETUP_MENU_KEY("FOLLOW"    ,m_map ,KB_X,KB_Y+ 1*8,&key_map_follow,0),
  SETUP_MENU_KEY("ZOOM IN"   ,m_map ,KB_X,KB_Y+ 2*8,&key_map_zoomin,0),
  SETUP_MENU_KEY("ZOOM OUT"  ,m_map ,KB_X,KB_Y+ 3*8,&key_map_zoomout,0),
  SETUP_MENU_KEY("SHIFT UP"  ,m_map ,KB_X,KB_Y+ 4*8,&key_map_up,0),
  SETUP_MENU_KEY("SHIFT DOWN",m_map ,KB_X,KB_Y+ 5*8,&key_map_down,0),
  SETUP_MENU_KEY("SHIFT LEFT",m_map ,KB_X,KB_Y+ 6*8,&key_map_left,0),
  SETUP_MENU_KEY("SHIFT RIGHT",m_map ,KB_X,KB_Y+ 7*8,&key_map_right,0),
  SETUP_MENU_KEY("MARK PLACE",m_map ,KB_X,KB_Y+ 8*8,&key_map_mark,0),
  SETUP_MENU_KEY("CLEAR MARKS",m_map ,KB_X,KB_Y+ 9*8,&key_map_clear,0),
  SETUP_MENU_KEY("FULL/ZOOM" ,m_map ,KB_X,KB_Y+10*8,&key_map_gobig,0),
  SETUP_MENU_KEY("GRID"      ,m_map ,KB_X,KB_Y+11*8,&key_map_grid,0),

  SETUP_MENU_TITLE("CHATTING"       ,KB_X,KB_Y+12*8),
  SETUP_MENU_KEY("BEGIN CHAT",m_scrn,KB_X,KB_Y+13*8,&key_chat,0),
  SETUP_MENU_KEY("PLAYER 1"  ,m_scrn,KB_X,KB_Y+14*8,&destination_keys[0],0),
  SETUP_MENU_KEY("PLAYER 2"  ,m_scrn,KB_X,KB_Y+15*8,&destination_keys[1],0),
  SETUP_MENU_KEY("PLAYER 3"  ,m_scrn,KB_X,KB_Y+16*8,&destination_keys[2],0),
  SETUP_MENU_KEY("PLAYER 4"  ,m_scrn,KB_X,KB_Y+17*8,&destination_keys[3],0),
  SETUP_MENU_KEY("BACKSPACE" ,m_scrn,KB_X,KB_Y+18*8,&key_backspace,0),
  SETUP_MENU_KEY("ENTER"     ,m_scrn,KB_X,KB_Y+19*8,&key_enter,0),

  SETUP_MENU_PREV(keys_settings3,KB_PREV,KB_Y+20*8),

  // Final entry
  SETUP_MENU_END
};

// Setting up for the Key Binding screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_KeyBindings(int choice)
{
  M_SetupNextMenu(&KeybndDef);

  setup_active = TRUE;
  setup_screen = ss_keys;
  set_keybnd_active = TRUE;
  setup_select = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  mult_screens_index = 0;
  current_setup_menu = keys_settings[0];
  set_menu_itemon = 0;
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}

// The drawing part of the Key Bindings Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawKeybnd(void)
{
  menuactive = mnact_full;

  // Set up the Key Binding screen

  M_DrawBackground(g_menu_flat, 0); // Draw background

  // proff/nicolas 09/20/98 -- changed for hi-res
  M_DrawTitle(84, 2, "M_KEYBND", CR_DEFAULT, "KEY BINDINGS", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);

  // If the Reset Button has been selected, an "Are you sure?" message
  // is overlayed across everything else.

  if (default_verify)
    M_DrawDefVerify();
}

/////////////////////////////
//
// The Weapon Screen tables.

#define WP_X 203
#define WP_Y  33

// There's only one weapon settings screen (for now). But since we're
// trying to fit a common description for screens, it gets a setup_menu_t,
// which only has one screen definition in it.
//
// Note that this screen has no PREV or NEXT items, since there are no
// neighboring screens.

enum {           // killough 10/98: enum for y-offset info
  weap_recoil,
  weap_bobbing,
  weap_bfg,
  weap_stub1,
  weap_pref1,
  weap_pref2,
  weap_pref3,
  weap_pref4,
  weap_pref5,
  weap_pref6,
  weap_pref7,
  weap_pref8,
  weap_pref9,
  weap_stub2,
  weap_toggle,
  weap_toggle2,
};

setup_menu_t weap_settings1[];

setup_menu_t* weap_settings[] =
{
  weap_settings1,
  NULL
};

setup_menu_t weap_settings1[] =  // Weapons Settings screen
{
  SETUP_MENU("ENABLE RECOIL", S_YESNO,m_null,WP_X, WP_Y+ weap_recoil*8, {"weapon_recoil"}),
  SETUP_MENU("ENABLE BOBBING",S_YESNO,m_null,WP_X, WP_Y+weap_bobbing*8, {"player_bobbing"}),

  SETUP_MENU("1ST CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref1*8, {"weapon_choice_1"}),
  SETUP_MENU("2nd CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref2*8, {"weapon_choice_2"}),
  SETUP_MENU("3rd CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref3*8, {"weapon_choice_3"}),
  SETUP_MENU("4th CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref4*8, {"weapon_choice_4"}),
  SETUP_MENU("5th CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref5*8, {"weapon_choice_5"}),
  SETUP_MENU("6th CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref6*8, {"weapon_choice_6"}),
  SETUP_MENU("7th CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref7*8, {"weapon_choice_7"}),
  SETUP_MENU("8th CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref8*8, {"weapon_choice_8"}),
  SETUP_MENU("9th CHOICE WEAPON",S_WEAP,m_null,WP_X,WP_Y+weap_pref9*8, {"weapon_choice_9"}),

  SETUP_MENU("Enable Fist/Chainsaw\n& SG/SSG toggle", S_YESNO, m_null, WP_X,
  WP_Y+ weap_toggle*8, {"doom_weapon_toggles"}),

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  // Final entry
  SETUP_MENU_END
};

// Setting up for the Weapons screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_Weapons(int choice)
{
  M_SetupNextMenu(&WeaponDef);

  setup_active = TRUE;
  setup_screen = ss_weap;
  set_weapon_active = TRUE;
  setup_select = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  mult_screens_index = 0;
  current_setup_menu = weap_settings[0];
  set_menu_itemon = 0;
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}


// The drawing part of the Weapons Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawWeapons(void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0); // Draw background

  // proff/nicolas 09/20/98 -- changed for hi-res
  M_DrawTitle(109, 2, "M_WEAP", CR_DEFAULT, "WEAPONS", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);

  // If the Reset Button has been selected, an "Are you sure?" message
  // is overlayed across everything else.

  if (default_verify)
    M_DrawDefVerify();
}

/////////////////////////////
//
// The Status Bar / HUD tables.

#define ST_X 203
#define ST_Y  31

// Screen table definitions

setup_menu_t stat_settings1[];

setup_menu_t* stat_settings[] =
{
  stat_settings1,
  NULL
};

static const char *hud_modes[] = {"OFF", "COMPACT", "DISTRIBUTED", NULL};

setup_menu_t stat_settings1[] =  // Status Bar and HUD Settings screen
{
  SETUP_MENU_TITLE("STATUS BAR"        ,ST_X,ST_Y+ 1*8 ),

  {"USE RED NUMBERS"   ,S_YESNO, m_null,ST_X,ST_Y+ 2*8, {"sts_always_red"}, 0, 0, NULL, NULL},
  {"GRAY %"            ,S_YESNO, m_null,ST_X,ST_Y+ 3*8, {"sts_pct_always_gray"}, 0, 0, NULL, NULL},
  {"SINGLE KEY DISPLAY",S_YESNO, m_null,ST_X,ST_Y+ 4*8, {"sts_traditional_keys"}, 0, 0, NULL, NULL},

  SETUP_MENU_TITLE("HEADS-UP DISPLAY"  ,ST_X,ST_Y+ 6*8),

  {"HUD DISPLAY MODE"  ,S_CHOICE    ,m_null,ST_X,ST_Y+ 7*8, {"hud_mode"}, 0, 0, NULL, hud_modes},
  {"SHOW KILL/ITEM/SECRET", S_YESNO ,m_null,ST_X,ST_Y+ 8*8, {"hud_showstats"}, 0, 0, NULL, NULL},
  {"SHOW WEAPONS"      ,S_YESNO     ,m_null,ST_X,ST_Y+ 9*8, {"hud_showweapons"}, 0, 0, NULL, NULL},
  {"SHOW KEYS"         ,S_YESNO     ,m_null,ST_X,ST_Y+10*8, {"hud_showkeys"}, 0, 0, NULL, NULL},
  {"HEALTH LOW/OK"     ,S_NUM       ,m_null,ST_X,ST_Y+11*8, {"health_red"}, 0, 0, NULL, NULL},
  {"HEALTH OK/GOOD"    ,S_NUM       ,m_null,ST_X,ST_Y+12*8, {"health_yellow"}, 0, 0, NULL, NULL},
  {"HEALTH GOOD/EXTRA" ,S_NUM       ,m_null,ST_X,ST_Y+13*8, {"health_green"}, 0, 0, NULL, NULL},
  {"ARMOR LOW/OK"      ,S_NUM       ,m_null,ST_X,ST_Y+14*8, {"armor_red"}, 0, 0, NULL, NULL},
  {"ARMOR OK/GOOD"     ,S_NUM       ,m_null,ST_X,ST_Y+15*8, {"armor_yellow"}, 0, 0, NULL, NULL},
  {"ARMOR GOOD/EXTRA"  ,S_NUM       ,m_null,ST_X,ST_Y+16*8, {"armor_green"}, 0, 0, NULL, NULL},
  {"AMMO LOW/OK"       ,S_NUM       ,m_null,ST_X,ST_Y+17*8, {"ammo_red"}, 0, 0, NULL, NULL},
  {"AMMO OK/GOOD"      ,S_NUM       ,m_null,ST_X,ST_Y+18*8, {"ammo_yellow"}, 0, 0, NULL, NULL},

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  // Final entry
  SETUP_MENU_END
};

// Setting up for the Status Bar / HUD screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_StatusBar(int choice)
{
  M_SetupNextMenu(&StatusHUDDef);

  setup_active = TRUE;
  setup_screen = ss_stat;
  set_status_active = TRUE;
  setup_select = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  mult_screens_index = 0;
  current_setup_menu = stat_settings[0];
  set_menu_itemon = 0;
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}


// The drawing part of the Status Bar / HUD Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawStatusHUD(void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0); // Draw background

  // proff/nicolas 09/20/98 -- changed for hi-res
  M_DrawTitle(59, 2, "M_STAT", CR_DEFAULT, "STATUS BAR / HUD", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);

  // If the Reset Button has been selected, an "Are you sure?" message
  // is overlayed across everything else.

  if (default_verify)
    M_DrawDefVerify();
}


/////////////////////////////
//
// The Automap tables.

#define AU_X    250
#define AU_Y     31
#define AU_PREV KB_PREV
#define AU_NEXT KB_NEXT

setup_menu_t auto_settings1[];
setup_menu_t auto_settings2[];

setup_menu_t* auto_settings[] =
{
  auto_settings1,
  auto_settings2,
  NULL
};

setup_menu_t auto_settings1[] =  // 1st AutoMap Settings screen
{
  SETUP_MENU("background", S_COLOR, m_null, AU_X, AU_Y, {"mapcolor_back"}),
  SETUP_MENU("grid lines", S_COLOR, m_null, AU_X, AU_Y + 1*8, {"mapcolor_grid"}),
  SETUP_MENU("normal 1s wall", S_COLOR, m_null,AU_X,AU_Y+ 2*8, {"mapcolor_wall"}),
  SETUP_MENU("line at floor height change", S_COLOR, m_null, AU_X, AU_Y+ 3*8, {"mapcolor_fchg"}),
  SETUP_MENU("line at ceiling height change"      ,S_COLOR,m_null,AU_X,AU_Y+ 4*8, {"mapcolor_cchg"}),
  SETUP_MENU("line at sector with floor = ceiling",S_COLOR,m_null,AU_X,AU_Y+ 5*8, {"mapcolor_clsd"}),
  SETUP_MENU("red key"                            ,S_COLOR,m_null,AU_X,AU_Y+ 6*8, {"mapcolor_rkey"}),
  SETUP_MENU("blue key"                           ,S_COLOR,m_null,AU_X,AU_Y+ 7*8, {"mapcolor_bkey"}),
  SETUP_MENU("yellow key"                         ,S_COLOR,m_null,AU_X,AU_Y+ 8*8, {"mapcolor_ykey"}),
  SETUP_MENU("red door"                           ,S_COLOR,m_null,AU_X,AU_Y+ 9*8, {"mapcolor_rdor"}),
  SETUP_MENU("blue door"                          ,S_COLOR,m_null,AU_X,AU_Y+10*8, {"mapcolor_bdor"}),
  SETUP_MENU("yellow door"                        ,S_COLOR,m_null,AU_X,AU_Y+11*8, {"mapcolor_ydor"}),

  SETUP_MENU("AUTOMAP LEVEL TITLE COLOR"      ,S_CRITEM,m_null,AU_X,AU_Y+13*8, {"hudcolor_titl"}),
  SETUP_MENU("AUTOMAP COORDINATES COLOR"      ,S_CRITEM,m_null,AU_X,AU_Y+14*8, {"hudcolor_xyco"}),

  SETUP_MENU("Show Secrets only after entering",S_YESNO,m_null,AU_X,AU_Y+15*8, {"map_secret_after"}),

  SETUP_MENU("Show coordinates of automap pointer",S_YESNO,m_null,AU_X,AU_Y+16*8, {"map_point_coord"}),

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  SETUP_MENU_NEXT(auto_settings2, AU_NEXT, AU_Y+20*8),

  // Final entry
  SETUP_MENU_END
};

setup_menu_t auto_settings2[] =  // 2nd AutoMap Settings screen
{
  SETUP_MENU("teleporter line"                ,S_COLOR ,m_null,AU_X,AU_Y, {"mapcolor_tele"}),
  SETUP_MENU("secret sector boundary"         ,S_COLOR ,m_null,AU_X,AU_Y+ 1*8, {"mapcolor_secr"}),
  //jff 4/23/98 add exit line to automap
  SETUP_MENU("exit line"                      ,S_COLOR ,m_null,AU_X,AU_Y+ 2*8, {"mapcolor_exit"}),
  SETUP_MENU("computer map unseen line"       ,S_COLOR ,m_null,AU_X,AU_Y+ 3*8, {"mapcolor_unsn"}),
  SETUP_MENU("line w/no floor/ceiling changes",S_COLOR ,m_null,AU_X,AU_Y+ 4*8, {"mapcolor_flat"}),
  SETUP_MENU("general sprite"                 ,S_COLOR ,m_null,AU_X,AU_Y+ 5*8, {"mapcolor_sprt"}),
  SETUP_MENU("countable enemy sprite"         ,S_COLOR ,m_null,AU_X,AU_Y+ 6*8, {"mapcolor_enemy"}),  // cph 2006/06/30
  SETUP_MENU("countable item sprite"          ,S_COLOR ,m_null,AU_X,AU_Y+ 7*8, {"mapcolor_item"}),   // mead 3/4/2003
  SETUP_MENU("crosshair"                      ,S_COLOR ,m_null,AU_X,AU_Y+ 8*8, {"mapcolor_hair"}),
  SETUP_MENU("single player arrow"            ,S_COLOR ,m_null,AU_X,AU_Y+ 9*8, {"mapcolor_sngl"}),
  SETUP_MENU("your colour in multiplayer"     ,S_COLOR ,m_null,AU_X,AU_Y+10*8, {"mapcolor_me"}),

  SETUP_MENU("friends"                        ,S_COLOR ,m_null,AU_X,AU_Y+12*8, {"mapcolor_frnd"}),   // killough 8/8/98

  SETUP_MENU_PREV(auto_settings1, AU_PREV,AU_Y+20*8),

  // Final entry
  SETUP_MENU_END
};


// Setting up for the Automap screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_Automap(int choice)
{
  M_SetupNextMenu(&AutoMapDef);

  setup_active = TRUE;
  setup_screen = ss_auto;
  set_auto_active = TRUE;
  setup_select = FALSE;
  colorbox_active = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  set_menu_itemon = 0;
  mult_screens_index = 0;
  current_setup_menu = auto_settings[0];
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}

// Data used by the color palette that is displayed for the player to
// select colors.

int color_palette_x; // X position of the cursor on the color palette
int color_palette_y; // Y position of the cursor on the color palette
uint8_t palette_background[16*(CHIP_SIZE+1)+8];

// M_DrawColPal() draws the color palette when the user needs to select a
// color.

// phares 4/1/98: now uses a single lump for the palette instead of
// building the image out of individual paint chips.

static void M_DrawColPal(void)
{
  int cpx, cpy;

  // Draw a background, border, and paint chips

  // proff/nicolas 09/20/98 -- changed for hi-res
  // CPhipps - patch drawing updated
  /* Doom-only graphics; absent under Heretic/Hexen, where drawing them
   * would log two missing-lump errors per patch per frame. */
  if (W_CheckNumForName("M_COLORS") >= 0)
    V_DrawNamePatch(COLORPALXORIG-5, COLORPALYORIG-5, 0, "M_COLORS", CR_DEFAULT, VPT_STRETCH);

  // Draw the cursor around the paint chip
  // (cpx,cpy) is the upper left-hand corner of the paint chip

  cpx = COLORPALXORIG+color_palette_x*(CHIP_SIZE+1)-1;
  cpy = COLORPALYORIG+color_palette_y*(CHIP_SIZE+1)-1;
  // proff 12/6/98: Drawing of colorchips completly changed for hi-res, it now uses a patch
  if (W_CheckNumForName("M_PALSEL") >= 0)
    V_DrawNamePatch(cpx,cpy,0,"M_PALSEL",CR_DEFAULT,VPT_STRETCH);
}

// The drawing part of the Automap Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawAutoMap(void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0); // Draw background

  // CPhipps - patch drawing updated
  M_DrawTitle(109, 2, "M_AUTO", CR_DEFAULT, "AUTOMAP", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);

  // If a color is being selected, need to show color paint chips

  if (colorbox_active)
    M_DrawColPal();

  // If the Reset Button has been selected, an "Are you sure?" message
  // is overlayed across everything else.

  else if (default_verify)
    M_DrawDefVerify();
}


/////////////////////////////
//
// The Enemies table.

#define E_X 250
#define E_Y  31

setup_menu_t enem_settings1[];

setup_menu_t* enem_settings[] =
{
  enem_settings1,
  NULL
};

enum {
  enem_infighting,

  enem_remember = 1,

  enem_backing,
  enem_monkeys,
  enem_avoid_hazards,
  enem_friction,
  enem_help_friends,

  enem_distfriend,

  enem_end
};

setup_menu_t enem_settings1[] =  // Enemy Settings screen
{
  // killough 7/19/98
  SETUP_MENU("Monster Infighting When Provoked",S_YESNO,m_null,E_X,E_Y+ enem_infighting*8, {"monster_infighting"}),

  SETUP_MENU("Remember Previous Enemy",S_YESNO,m_null,E_X,E_Y+ enem_remember*8, {"monsters_remember"}),

  // killough 9/8/98
  SETUP_MENU("Monster Backing Out",S_YESNO,m_null,E_X,E_Y+ enem_backing*8, {"monster_backing"}),

  SETUP_MENU("Climb Steep Stairs", S_YESNO,m_null,E_X,E_Y+enem_monkeys*8, {"monkeys"}),

  // killough 9/9/98
  SETUP_MENU("Intelligently Avoid Hazards",S_YESNO,m_null,E_X,E_Y+ enem_avoid_hazards*8, {"monster_avoid_hazards"}),

  // killough 10/98
  SETUP_MENU("Affected by Friction",S_YESNO,m_null,E_X,E_Y+ enem_friction*8, {"monster_friction"}),

  SETUP_MENU("Rescue Dying Friends",S_YESNO,m_null,E_X,E_Y+ enem_help_friends*8, {"help_friends"}),

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  // Final entry
  SETUP_MENU_END
};

/////////////////////////////

// Setting up for the Enemies screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_Enemy(int choice)
{
  M_SetupNextMenu(&EnemyDef);

  setup_active = TRUE;
  setup_screen = ss_enem;
  set_enemy_active = TRUE;
  setup_select = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  mult_screens_index = 0;
  current_setup_menu = enem_settings[0];
  set_menu_itemon = 0;
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}

// The drawing part of the Enemies Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawEnemy(void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0); // Draw background

  // proff/nicolas 09/20/98 -- changed for hi-res
  M_DrawTitle(114, 2, "M_ENEM", CR_DEFAULT, "ENEMIES", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);

  // If the Reset Button has been selected, an "Are you sure?" message
  // is overlayed across everything else.

  if (default_verify)
    M_DrawDefVerify();
}


/////////////////////////////
//
// The General table.
// killough 10/10/98

extern int detect_voices, tran_filter_pct;

setup_menu_t gen_settings1[], gen_settings2[], gen_settings3[];

setup_menu_t* gen_settings[] =
{
  gen_settings1,
  gen_settings2,
  gen_settings3,
  NULL
};

enum {
  general_title_video,
  general_fps,
  general_gamma,
  general_aspect,
  general_llturn,

  general_title_sound,
  general_sndchan,
  general_pitch,
  general_mus_external,
  general_midi_player,

  general_title_freelook,
  general_alwaysrun,
  general_mouselook,
  general_mouseinvert,
  general_maxviewpitch,
};

#define G_X 250
#define G_YA  44
#define G_YA2 (G_YA + 16)
#define G_YA3 (G_YA2 + 16)
#define GF_X 76

static const char *framerates[] = {"35fps", "40fps", "50fps", "60fps", "70fps", "72fps", "75fps", "90fps", "100fps", "105fps", "119fps", "120fps", "140fps", "144fps", "155fps", "160fps", "165fps", "175fps", "180fps", "200fps", "210fps", "240fps", "244fps", "245fps", "280fps", "300fps", "315fps", "320fps", "350fps", "360fps", "385fps", "420fps", "455fps", "480fps", "490fps", "540fps", NULL};
static const char *gamma_lvls[] = {"OFF", "Lv. 1", "Lv. 2", "Lv. 3", "Lv. 4", NULL};
static const char *aspect_opts[] = {"4:3", "16:9", "16:10", "32:9", "21:9", NULL};
static const char *sndchan_opts[] = {"8", "16", "32", NULL};
static const char *mus_external_opts[] = {"Never", "Always", "Only IWAD", NULL};
static const char *midi_player_opts[] = {
  "Off",
  "Adlib",
  "SC55",
  "SC88",
#ifdef HAVE_LIBFLUIDSYNTH
  "Fluidsynth",
#endif
  "libretro",
  NULL
};

setup_menu_t gen_settings1[] = { // General Settings screen1

  SETUP_MENU_TITLE("Video", G_X, G_YA - 2),

  {"Framerate", S_CHOICE, m_null, G_X,
  G_YA + general_fps*8, {"uncapped_framerate"}, 0, 0, M_ChangeFramerate, framerates},

  {"Gamma Correction", S_CHOICE, m_null, G_X,
  G_YA + general_gamma*8, {"usegamma"}, 0, 0, NULL, gamma_lvls},

  {"Aspect Ratio", S_CHOICE, m_null, G_X,
  G_YA + general_aspect*8, {"render_aspect"}, 0, 0, M_ChangeAspectRatio, aspect_opts},

  {"Low-Latency Turning", S_YESNO, m_null, G_X,
  G_YA + general_llturn*8, {"lowlatency_turning"}, 0, 0, NULL, NULL},


  SETUP_MENU_TITLE("Sound & Music", G_X, G_YA2 + general_title_sound*8 - 2),

  {"Number of Sound Channels", S_CHOICE|S_PRGWARN, m_null, G_X,
   G_YA2 + general_sndchan*8, {"snd_channels"}, 0, 0, NULL, sndchan_opts},

  {"Enable v1.1 Pitch Effects", S_YESNO, m_null, G_X,
   G_YA2 + general_pitch*8, {"pitched_sounds"}, 0, 0, NULL, NULL},

  {"Play external MP3 files", S_CHOICE, m_null, G_X,
   G_YA2 + general_mus_external*8, {"mus_load_external"}, 0, 0, NULL, mus_external_opts},

  {"MIDI Hardware", S_CHOICE, m_null, G_X,
   G_YA2 + general_midi_player*8, {"midi_player"}, 0, 0, M_ChangeMidiPlayer, midi_player_opts},


  SETUP_MENU_TITLE("Movement & Freelook", G_X, G_YA3 + general_title_freelook*8 - 2),

  {"Always Run", S_YESNO, m_null, G_X,
   G_YA3 + general_alwaysrun*8, {"always_run"}, 0, 0, NULL, NULL},

  {"Enable Vertical Mouse Look", S_YESNO, m_null, G_X,
   G_YA3 + general_mouselook*8, {"movement_mouselook"}, 0, 0, M_ChangeMouseLook, NULL},

  {"Invert Vertical Mouse", S_YESNO, m_null, G_X,
   G_YA3 + general_mouseinvert*8, {"movement_mouseinvert"}, 0, 0, NULL, NULL},

  {"Maximum Vertical Pitch", S_NUM, m_null, G_X,
   G_YA3 + general_maxviewpitch*8, {"movement_maxviewpitch"}, 0, 0, M_ChangeMaxViewPitch, NULL},

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  SETUP_MENU_NEXT(gen_settings2, KB_NEXT,KB_Y+20*8),

  // Final entry
  SETUP_MENU_END
};

enum {
  general_title_preload,
  general_wad1,
  general_wad2,
  general_deh1,
  general_deh2,

  general_title_misc,
  general_corpse,
  general_smooth,
  general_smoothfactor,
  general_defskill,
  general_persist,
  general_bloodcap,
};


#define G_YB  60
#define G_YB1 (G_YB+20)

static const char *gen_bloodcapstrings[] = {
  "256", "512", "1024", "2048", "4096", "Unlimited", NULL
};

static const char *gen_skillstrings[] = {
  // Dummy first option because defaultskill is 1-based
  "", "ITYTD", "HNTR", "HMP", "UV", "NM", NULL
};

setup_menu_t gen_settings2[] = { // General Settings screen2

  SETUP_MENU_TITLE("Files Preloaded at Game Startup", G_X, G_YB - 2),

  {"WAD # 1",     S_FILE, m_null, GF_X, G_YB + general_wad1*8, {"wadfile_1"}, 0,0,NULL,NULL},
  {"WAD #2",      S_FILE, m_null, GF_X, G_YB + general_wad2*8, {"wadfile_2"}, 0,0,NULL,NULL},
  {"DEH/BEX # 1", S_FILE, m_null, GF_X, G_YB + general_deh1*8, {"dehfile_1"}, 0,0,NULL,NULL},
  {"DEH/BEX #2",  S_FILE, m_null, GF_X, G_YB + general_deh2*8, {"dehfile_2"}, 0,0,NULL,NULL},

  SETUP_MENU_TITLE("Miscellaneous", G_X, G_YB1 + general_title_misc*8 - 2),

  {"Maximum number of player corpses", S_NUM|S_PRGWARN, m_null, G_X,
   G_YB1 + general_corpse*8, {"max_player_corpse"}, 0, 0, NULL, NULL},

  {"Smooth Demo Playback", S_YESNO, m_null, G_X,
   G_YB1 + general_smooth*8, {"demo_smoothturns"}, 0, 0, M_ChangeDemoSmoothTurns, NULL},

  {"Smooth Demo Playback Factor", S_NUM, m_null, G_X,
   G_YB1 + general_smoothfactor*8, {"demo_smoothturnsfactor"}, 0, 0, M_ChangeDemoSmoothTurns, NULL},

  {"Default skill level", S_CHOICE, m_null, G_X,
    G_YB1 + general_defskill*8, {"default_skill"}, 0, 0, NULL, gen_skillstrings},

  {"Persistent State", S_YESNO, m_null, G_X,
   G_YB1 + general_persist*8, {"persistent_state"}, 0, 0, NULL, NULL},

  {"Persistent Blood Cap", S_CHOICE, m_null, G_X,
   G_YB1 + general_bloodcap*8, {"persistent_blood_cap"}, 0, 0, NULL, gen_bloodcapstrings},

  SETUP_MENU_PREV(gen_settings1, KB_PREV, KB_Y+20*8),
  SETUP_MENU_NEXT(gen_settings3, KB_NEXT, KB_Y+20*8),

  // Final entry
  SETUP_MENU_END
};

enum {
  general_title_display,
  general_filterwall,
  general_filterfloor,
  general_filtersprite,
  general_filterpatch,
  general_filterz,
  general_spriteedges,
  general_patchedges,
  general_hom,
  general_skystretch,
  general_wigglefix,
  general_menubg,
};


#define G_YC  44
#define G_YC2 (G_YC+6)
#define G_YC3 (G_YC2+6)

static const char *renderfilters[] = {"none", "point", "linear", "rounded", NULL};
static const char *edgetypes[] = {"jagged", "sloped", NULL};

setup_menu_t gen_settings3[] = { // General Settings screen2

  SETUP_MENU_TITLE("Display options",    G_X, G_YC - 2),

  {"Filter for walls", S_CHOICE, m_null, G_X,
   G_YC + general_filterwall*8, {"filter_wall"}, 0, 0, NULL, renderfilters},

  {"Filter for floors/ceilings", S_CHOICE, m_null, G_X,
   G_YC + general_filterfloor*8, {"filter_floor"}, 0, 0, NULL, renderfilters},

  {"Filter for sprites", S_CHOICE, m_null, G_X,
   G_YC + general_filtersprite*8, {"filter_sprite"}, 0, 0, NULL, renderfilters},

  {"Filter for patches", S_CHOICE, m_null, G_X,
   G_YC + general_filterpatch*8, {"filter_patch"}, 0, 0, NULL, renderfilters},

  {"Filter for lighting", S_CHOICE, m_null, G_X,
   G_YC + general_filterz*8, {"filter_z"}, 0, 0, NULL, renderfilters},

  {"Drawing of sprite edges", S_CHOICE, m_null, G_X,
   G_YC + general_spriteedges*8, {"sprite_edges"}, 0, 0, NULL, edgetypes},

  {"Drawing of patch edges", S_CHOICE, m_null, G_X,
   G_YC + general_patchedges*8, {"patch_edges"}, 0, 0, NULL, edgetypes},

  {"Flashing HOM indicator", S_YESNO, m_null, G_X,
   G_YC2 + general_hom*8, {"flashing_hom"}, 0, 0, NULL, NULL},

  {"Stretch sky on freelook", S_YESNO, m_null, G_X,
   G_YC2 + general_skystretch*8, {"render_stretchsky"}, 0, 0, M_ChangeMouseLook, NULL},

  {"Wall Wiggle Fix", S_YESNO, m_null, G_X,
   G_YC2 + general_wigglefix*8, {"r_wiggle_fix"}, 0, 0, NULL, NULL},

  {"Fullscreen menu background", S_YESNO, m_null, G_X,
   G_YC3 + general_menubg*8, {"menu_background"}, 0, 0, NULL, NULL},

  SETUP_MENU_PREV(gen_settings2, KB_PREV, KB_Y+20*8),

  // Final entry
  SETUP_MENU_END
};

void M_ChangeDemoSmoothTurns(void)
{
  if (demo_smoothturns)
    gen_settings2[general_smoothfactor].m_flags &= ~(S_SKIP|S_SELECT);
  else
    gen_settings2[general_smoothfactor].m_flags |= (S_SKIP|S_SELECT);

  R_SmoothPlaying_Reset(NULL);
}

void M_ChangeFramerate(void)
{
  R_InitInterpolation();
  G_ScaleMovementToFramerate();
}

/* Apply the new display aspect ratio immediately.  The platform
 * layer owns the framebuffer width, so it recomputes SCREENWIDTH
 * for the current height, reallocates its buffers, pushes the new
 * geometry to the frontend and triggers a view-size recalc.  The
 * renderer derives FOV from the resulting buffer dimensions. */
void M_ChangeAspectRatio(void)
{
  I_SetAspectRatio();
}

/* Re-issue I_RegisterSong / I_PlaySong on the currently playing
 * track so the new "MIDI Hardware" choice applies immediately
 * rather than waiting for the next S_ChangeMusic call.  No-op
 * for MP3 streams (mp_player isn't a MIDI player) and when no
 * music is playing.  See S_RestartMusic for the full skip
 * conditions. */
void M_ChangeMidiPlayer(void)
{
  S_RestartMusic();
}

void M_ChangeMouseLook(void)
{
  if (movement_mouselook) {
    gen_settings1[general_mouseinvert].m_flags  &= ~(S_SKIP|S_SELECT);
    gen_settings1[general_maxviewpitch].m_flags &= ~(S_SKIP|S_SELECT);
    gen_settings3[general_skystretch].m_flags   &= ~(S_SKIP|S_SELECT);
  } else {
    gen_settings1[general_mouseinvert].m_flags  |= (S_SKIP|S_SELECT);
    gen_settings1[general_maxviewpitch].m_flags |= (S_SKIP|S_SELECT);
    gen_settings3[general_skystretch].m_flags   |= (S_SKIP|S_SELECT);
  }
  R_InitSkyMap();
  viewpitch = 0;
}

void M_ChangeMaxViewPitch(void)
{
  angle_t angle = (angle_t)((float)movement_maxviewpitch / 45.0f * ANG45);

  viewpitch_max = (+angle - (1<<ANGLETOFINESHIFT));
  viewpitch_min = (-angle + (1<<ANGLETOFINESHIFT));

  viewpitch = 0;
}

// Setting up for the General screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_General(int choice)
{
  M_SetupNextMenu(&GeneralDef);

  setup_active = TRUE;
  setup_screen = ss_gen;
  set_general_active = TRUE;
  setup_select = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  mult_screens_index = 0;
  current_setup_menu = gen_settings[0];
  set_menu_itemon = 0;
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}

// The drawing part of the General Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawGeneral(void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0); // Draw background

  // proff/nicolas 09/20/98 -- changed for hi-res
  M_DrawTitle(114, 2, "M_GENERL", CR_DEFAULT, "GENERAL", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);

  // If the Reset Button has been selected, an "Are you sure?" message
  // is overlayed across everything else.

  if (default_verify)
    M_DrawDefVerify();
}

/////////////////////////////
//
// The Compatibility table.
// killough 10/10/98

#define C_X  284
#define C_Y  32
#define COMP_SPC 12
#define C_NEXTPREV 131

setup_menu_t comp_settings1[], comp_settings2[], comp_settings3[];

setup_menu_t* comp_settings[] =
{
  comp_settings1,
  comp_settings2,
  comp_settings3,
  NULL
};

enum
{
  compat_telefrag,
  compat_dropoff,
  compat_falloff,
  compat_staylift,
  compat_doorstuck,
  compat_pursuit,
  compat_vile,
  compat_pain,
  compat_skull,
  compat_blazing,
  compat_doorlight = 0,
  compat_god,
  compat_infcheat,
  compat_zombie,
  compat_skymap,
  compat_stairs,
  compat_floors,
  compat_moveblock,
  compat_model,
  compat_zerotags,
  compat_666 = 0,
  compat_soul,
  compat_maskedanim,
  compat_sound
};

setup_menu_t comp_settings1[] =  // Compatibility Settings screen #1
{
  {"Any monster can telefrag on MAP30", S_YESNO, m_null, C_X,
   C_Y + compat_telefrag * COMP_SPC, {"comp_telefrag"}, 0, 0, NULL, NULL},

  {"Some objects never hang over tall ledges", S_YESNO, m_null, C_X,
   C_Y + compat_dropoff * COMP_SPC, {"comp_dropoff"}, 0, 0, NULL, NULL},

  {"Objects don't fall under their own weight", S_YESNO, m_null, C_X,
   C_Y + compat_falloff * COMP_SPC, {"comp_falloff"}, 0, 0, NULL, NULL},

  {"Monsters randomly walk off of moving lifts", S_YESNO, m_null, C_X,
   C_Y + compat_staylift * COMP_SPC, {"comp_staylift"}, 0, 0, NULL, NULL},

  {"Monsters get stuck on doortracks", S_YESNO, m_null, C_X,
   C_Y + compat_doorstuck * COMP_SPC, {"comp_doorstuck"}, 0, 0, NULL, NULL},

  {"Monsters don't give up pursuit of targets", S_YESNO, m_null, C_X,
   C_Y + compat_pursuit * COMP_SPC, {"comp_pursuit"}, 0, 0, NULL, NULL},

  {"Arch-Vile resurrects invincible ghosts", S_YESNO, m_null, C_X,
   C_Y + compat_vile * COMP_SPC, {"comp_vile"}, 0, 0, NULL, NULL},

  {"Pain Elementals limited to 21 lost souls", S_YESNO, m_null, C_X,
   C_Y + compat_pain * COMP_SPC, {"comp_pain"}, 0, 0, NULL, NULL},

  {"Lost souls get stuck behind walls", S_YESNO, m_null, C_X,
   C_Y + compat_skull * COMP_SPC, {"comp_skull"}, 0, 0, NULL, NULL},

  {"Blazing doors make double closing sounds", S_YESNO, m_null, C_X,
   C_Y + compat_blazing * COMP_SPC, {"comp_blazing"}, 0, 0, NULL, NULL},

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  SETUP_MENU_NEXT(comp_settings2, KB_NEXT, C_Y+C_NEXTPREV),

  // Final entry
  SETUP_MENU_END
};

setup_menu_t comp_settings2[] =  // Compatibility Settings screen #2
{
  {"Tagged doors don't trigger special lighting", S_YESNO, m_null, C_X,
   C_Y + compat_doorlight * COMP_SPC, {"comp_doorlight"}, 0, 0, NULL, NULL},

  {"God mode isn't absolute", S_YESNO, m_null, C_X,
   C_Y + compat_god * COMP_SPC, {"comp_god"}, 0, 0, NULL, NULL},

  {"Powerup cheats are not infinite duration", S_YESNO, m_null, C_X,
   C_Y + compat_infcheat * COMP_SPC, {"comp_infcheat"}, 0, 0, NULL, NULL},

  {"Dead players can exit levels", S_YESNO, m_null, C_X,
   C_Y + compat_zombie * COMP_SPC, {"comp_zombie"}, 0, 0, NULL, NULL},

  {"Sky is unaffected by invulnerability", S_YESNO, m_null, C_X,
   C_Y + compat_skymap * COMP_SPC, {"comp_skymap"}, 0, 0, NULL, NULL},

  {"Use exactly Doom's stairbuilding method", S_YESNO, m_null, C_X,
   C_Y + compat_stairs * COMP_SPC, {"comp_stairs"}, 0, 0, NULL, NULL},

  {"Use exactly Doom's floor motion behavior", S_YESNO, m_null, C_X,
   C_Y + compat_floors * COMP_SPC, {"comp_floors"}, 0, 0, NULL, NULL},

  {"Use exactly Doom's movement clipping code", S_YESNO, m_null, C_X,
   C_Y + compat_moveblock * COMP_SPC, {"comp_moveblock"}, 0, 0, NULL, NULL},

  {"Use exactly Doom's linedef trigger model", S_YESNO, m_null, C_X,
   C_Y + compat_model * COMP_SPC, {"comp_model"}, 0, 0, NULL, NULL},

  {"Linedef effects work with sector tag = 0", S_YESNO, m_null, C_X,
   C_Y + compat_zerotags * COMP_SPC, {"comp_zerotags"}, 0, 0, NULL, NULL},

  SETUP_MENU_PREV(comp_settings1, KB_PREV, C_Y+C_NEXTPREV),
  SETUP_MENU_NEXT(comp_settings3, KB_NEXT, C_Y+C_NEXTPREV),

  // Final entry
  SETUP_MENU_END
};

setup_menu_t comp_settings3[] =  // Compatibility Settings screen #2
{
  {"All boss types can trigger tag 666 at ExM8", S_YESNO, m_null, C_X,
   C_Y + compat_666 * COMP_SPC, {"comp_666"}, 0, 0, NULL, NULL},

  {"Lost souls don't bounce off flat surfaces", S_YESNO, m_null, C_X,
   C_Y + compat_soul * COMP_SPC, {"comp_soul"}, 0, 0, NULL, NULL},

  {"2S middle textures do not animate", S_YESNO, m_null, C_X,
   C_Y + compat_maskedanim * COMP_SPC, {"comp_maskedanim"}, 0, 0, NULL, NULL},

  {"Use exactly Doom's sound code behavior", S_YESNO, m_null, C_X,
   C_Y + compat_sound * COMP_SPC, {"comp_sound"}, 0, 0, NULL, NULL},

  SETUP_MENU_PREV(comp_settings2, KB_PREV, C_Y+C_NEXTPREV),

  // Final entry
  SETUP_MENU_END
};

// Setting up for the Compatibility screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_Compat(int choice)
{
  M_SetupNextMenu(&CompatDef);

  setup_active = TRUE;
  setup_screen = ss_comp;
  set_general_active = TRUE;
  setup_select = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  mult_screens_index = 0;
  current_setup_menu = comp_settings[0];
  set_menu_itemon = 0;
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}

// The drawing part of the Compatibility Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawCompat(void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0); // Draw background

  M_DrawTitle(52, 2, "M_COMPAT", CR_DEFAULT, "DOOM COMPATIBILITY", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);

  // If the Reset Button has been selected, an "Are you sure?" message
  // is overlayed across everything else.

  if (default_verify)
    M_DrawDefVerify();
}

/////////////////////////////
//
// The Messages table.

#define M_X 230
#define M_Y  39

// killough 11/98: enumerated

enum {
  mess_color_play,
  mess_timer,
  mess_color_chat,
  mess_chat_timer,
  mess_color_review,
  mess_timed,
  mess_hud_timer,
  mess_lines,
  mess_scrollup,
  mess_background,
};

setup_menu_t mess_settings1[];

setup_menu_t* mess_settings[] =
{
  mess_settings1,
  NULL
};

setup_menu_t mess_settings1[] =  // Messages screen
{
  {"Message Color During Play", S_CRITEM, m_null, M_X,
   M_Y + mess_color_play*8, {"hudcolor_mesg"}, 0, 0, NULL, NULL},

#if 0
  {"Message Duration During Play (ms)", S_NUM, m_null, M_X,
   M_Y  + mess_timer*8, {"message_timer"}, 0, 0, NULL, NULL},
#endif

  {"Chat Message Color", S_CRITEM, m_null, M_X,
   M_Y + mess_color_chat*8, {"hudcolor_chat"}, 0, 0, NULL, NULL},

#if 0
  {"Chat Message Duration (ms)", S_NUM, m_null, M_X,
   M_Y  + mess_chat_timer*8, {"chat_msg_timer"}, 0, 0, NULL, NULL},
#endif

  {"Message Review Color", S_CRITEM, m_null, M_X,
   M_Y + mess_color_review*8, {"hudcolor_list"}, 0, 0, NULL, NULL},

#if 0
  {"Message Listing Review is Temporary",  S_YESNO,  m_null,  M_X,
   M_Y + mess_timed*8, {"hud_msg_timed"}, 0, 0, NULL, NULL},

  {"Message Review Duration (ms)", S_NUM, m_null, M_X,
   M_Y  + mess_hud_timer*8, {"hud_msg_timer"}, 0, 0, NULL, NULL},
#endif

  {"Number of Review Message Lines", S_NUM, m_null,  M_X,
   M_Y + mess_lines*8, {"hud_msg_lines"}, 0, 0, NULL, NULL},

#if 0
  {"Message Listing Scrolls Upwards",  S_YESNO,  m_null,  M_X,
   M_Y + mess_scrollup*8, {"hud_msg_scrollup"}, 0, 0, NULL, NULL},
#endif

  {"Message Background",  S_YESNO,  m_null,  M_X,
   M_Y + mess_background*8, {"hud_list_bgon"}, 0, 0, NULL, NULL},

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  // Final entry
  SETUP_MENU_END
};


// Setting up for the Messages screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_Messages(int choice)
{
  M_SetupNextMenu(&MessageDef);

  setup_active = TRUE;
  setup_screen = ss_mess;
  set_mess_active = TRUE;
  setup_select = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  mult_screens_index = 0;
  current_setup_menu = mess_settings[0];
  set_menu_itemon = 0;
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}


// The drawing part of the Messages Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawMessages(void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0); // Draw background

  // CPhipps - patch drawing updated
  M_DrawTitle(103, 2, "M_MESS", CR_DEFAULT, "MESSAGES", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);
  if (default_verify)
    M_DrawDefVerify();
}


/////////////////////////////
//
// The Chat Strings table.

#define CS_X 20
#define CS_Y (31+8)

setup_menu_t chat_settings1[];

setup_menu_t* chat_settings[] =
{
  chat_settings1,
  NULL
};

setup_menu_t chat_settings1[] =  // Chat Strings screen
{
  {"1",S_CHAT,m_null,CS_X,CS_Y+ 1*8, {"chatmacro1"},0,0,NULL,NULL},
  {"2",S_CHAT,m_null,CS_X,CS_Y+ 2*8, {"chatmacro2"},0,0,NULL,NULL},
  {"3",S_CHAT,m_null,CS_X,CS_Y+ 3*8, {"chatmacro3"},0,0,NULL,NULL},
  {"4",S_CHAT,m_null,CS_X,CS_Y+ 4*8, {"chatmacro4"},0,0,NULL,NULL},
  {"5",S_CHAT,m_null,CS_X,CS_Y+ 5*8, {"chatmacro5"},0,0,NULL,NULL},
  {"6",S_CHAT,m_null,CS_X,CS_Y+ 6*8, {"chatmacro6"},0,0,NULL,NULL},
  {"7",S_CHAT,m_null,CS_X,CS_Y+ 7*8, {"chatmacro7"},0,0,NULL,NULL},
  {"8",S_CHAT,m_null,CS_X,CS_Y+ 8*8, {"chatmacro8"},0,0,NULL,NULL},
  {"9",S_CHAT,m_null,CS_X,CS_Y+ 9*8, {"chatmacro9"},0,0,NULL,NULL},
  {"0",S_CHAT,m_null,CS_X,CS_Y+10*8, {"chatmacro0"},0,0,NULL,NULL},

  // Button for resetting to defaults
  SETUP_MENU_RESET,

  // Final entry
  SETUP_MENU_END
};

// Setting up for the Chat Strings screen. Turn on flags, set pointers,
// locate the first item on the screen where the cursor is allowed to
// land.

void M_ChatStrings(int choice)
{
  M_SetupNextMenu(&ChatStrDef);
  setup_active = TRUE;
  setup_screen = ss_chat;
  set_chat_active = TRUE;
  setup_select = FALSE;
  default_verify = FALSE;
  setup_gather = FALSE;
  mult_screens_index = 0;
  current_setup_menu = chat_settings[0];
  set_menu_itemon = 0;
  while (current_setup_menu[set_menu_itemon++].m_flags & S_SKIP);
  current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
}

// The drawing part of the Chat Strings Setup initialization. Draw the
// background, title, instruction line, and items.

void M_DrawChatStrings(void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0); // Draw background

  // CPhipps - patch drawing updated
  M_DrawTitle(83, 2, "M_CHAT", CR_DEFAULT, "CHAT STRINGS", CR_GOLD);
  M_DrawInstructions();
  M_DrawScreenItems(current_setup_menu);

  // If the Reset Button has been selected, an "Are you sure?" message
  // is overlayed across everything else.

  if (default_verify)
    M_DrawDefVerify();
}

/////////////////////////////
//
// General routines used by the Setup screens.
//

static dbool shiftdown = FALSE; // phares 4/10/98: SHIFT key down or not

// phares 4/17/98:
// M_SelectDone() gets called when you have finished entering your
// Setup Menu item change.

static void M_SelectDone(setup_menu_t* ptr)
{
  ptr->m_flags &= ~S_SELECT;
  ptr->m_flags |= S_HILITE;
  S_StartSound(NULL,M_MenuSound(sfx_itemup));
  setup_select = FALSE;
  colorbox_active = FALSE;
  if (print_warning_about_changes)     // killough 8/15/98
    print_warning_about_changes--;
}

// phares 4/21/98:
// Array of setup screens used by M_ResetDefaults()

static setup_menu_t **setup_screens[] =
{
  keys_settings,
  weap_settings,
  stat_settings,
  auto_settings,
  enem_settings,
  mess_settings,
  chat_settings,
  gen_settings,      // killough 10/98
  comp_settings,
};

// phares 4/19/98:
// M_ResetDefaults() resets all values for a setup screen to default values
//
// killough 10/98: rewritten to fix bugs and warn about pending changes

static void M_ResetDefaults(void)
{
  int i; //e6y

  default_t *dp;
  int warn = 0;

  // Look through the defaults table and reset every variable that
  // belongs to the group we're interested in.
  //
  // killough: However, only reset variables whose field in the
  // current setup screen is the same as in the defaults table.
  // i.e. only reset variables really in the current setup screen.

  // e6y
  // Fixed crash while trying to read data past array end
  // All previous versions of prboom worked only by a lucky accident
  // old code: for (dp = defaults; dp->name; dp++)
  for (i = 0; i < numdefaults ; i++)
  {
    dp = &defaults[i];

    if (dp->setupscreen == setup_screen)
      {
  setup_menu_t **l, *p;
  for (l = setup_screens[setup_screen-1]; *l; l++)
    for (p = *l; !(p->m_flags & S_END); p++)
      if (p->m_flags & S_HASDEFPTR ? p->var.def == dp :
    p->var.m_key == dp->location.pi ||
    p->m_mouse == dp->location.pi)
        {
    if (IS_STRING(*dp))
    {
      union { const char **c; char **s; } u; // type punning via unions

      u.c = dp->location.ppsz;
      free(*(u.s));
      *(u.c) = strdup(dp->defaultvalue.psz);
    }
    else
      *dp->location.pi = dp->defaultvalue.i;

#if 0
    if (p->m_flags & (S_LEVWARN | S_PRGWARN))
      warn |= p->m_flags & (S_LEVWARN | S_PRGWARN);
    else
      if (dp->current)
        if (allow_changes())
          *dp->current = *dp->location.pi;
        else
          warn |= S_LEVWARN;
#endif
    if (p->action)
      p->action();

    goto end;
        }
      end:;
      }
  }

  if (warn)
    warn_about_changes(warn);
}

//
// M_InitDefaults()
//
// killough 11/98:
//
// This function converts all setup menu entries consisting of cfg
// variable names, into pointers to the corresponding default[]
// array entry. var.name becomes converted to var.def.
//

/* The conversion is destructive and one-way: var.name and var.def are a
 * union, so once an entry holds its default_t* the name is gone.  A
 * second session re-reading var.name therefore hands M_LookupDefault a
 * pointer reinterpreted as a string -- an out-of-bounds read that ends
 * in a lookup failure for every entry, drowning any real failure in
 * ~130 spurious I_Error lines.  The setup_menu_t tables and defaults[]
 * are both compile-time statics, so the pointers stay valid for the
 * life of the process and converting once is all that is ever needed.
 */
static dbool defaults_converted;

static void M_InitDefaults(void)
{
  setup_menu_t *const *p, *t;
  default_t *dp;
  int i;

  if (defaults_converted)
    return;
  defaults_converted = TRUE;
  for (i = 0; i < ss_max-1; i++)
    for (p = setup_screens[i]; *p; p++)
      for (t = *p; !(t->m_flags & S_END); t++)
  if (t->m_flags & S_HASDEFPTR) {
    if (!(dp = M_LookupDefault(t->var.name)))
      I_Error("M_InitDefaults: Couldn't find config variable %s", t->var.name);
    else
      (t->var.def = dp)->setup_menu = t;
  }
}

//
// End of Setup Screens.
//
/////////////////////////////////////////////////////////////////////////////

/////////////////////////////////////////////////////////////////////////////
//
// Start of Extended HELP screens               // phares 3/30/98
//
// The wad designer can define a set of extended HELP screens for their own
// information display. These screens should be 320x200 graphic lumps
// defined in a separate wad. They should be named "HELP01" through "HELP99".
// "HELP01" is shown after the regular BOOM Dynamic HELP screen, and ENTER
// and BACKSPACE keys move the player through the HELP set.
//
// Rather than define a set of menu definitions for each of the possible
// HELP screens, one definition is used, and is altered on the fly
// depending on what HELPnn lumps the game finds.

// phares 3/30/98:
// Extended Help Screen variables

int extended_help_count;   // number of user-defined help screens found
int extended_help_index;   // index of current extended help screen

menuitem_t ExtHelpMenu[] =
{
   {1,"",M_ExtHelpNextScreen,0,NULL}
};

menu_t ExtHelpDef =
{
  1,             // # of menu items
  &ReadDef1,     // previous menu
  ExtHelpMenu,   // menuitem_t ->
  M_DrawExtHelp, // drawing routine ->
  330,181,       // x,y
  0              // lastOn
};

// M_ExtHelpNextScreen establishes the number of the next HELP screen in
// the series.

void M_ExtHelpNextScreen(int choice)
{
  (void)choice; // unused, but needed in method signature due to menu logic

  if (++extended_help_index > extended_help_count)
    {

      // when finished with extended help screens, return to Main Menu

      extended_help_index = 1;
      M_SetupNextMenu(M_MainMenuDef());
    }
}

// phares 3/30/98:
// Routine to look for HELPnn screens and create a menu
// definition structure that defines extended help screens.

void M_InitExtendedHelp(void)

{
  int index,i;
  char namebfr[] = { "HELPnn"} ;

  extended_help_count = 0;
  for (index = 1 ; index < 100 ; index++) {
    namebfr[4] = index/10 + 0x30;
    namebfr[5] = index%10 + 0x30;
    i = W_CheckNumForName(namebfr);
    if (i == -1) {
      if (extended_help_count) {
        if (gamemode == commercial) {
          ExtHelpDef.prevMenu  = &ReadDef1; /* previous menu */
          ReadMenu1[0].routine = M_ExtHelp;
  } else {
          ExtHelpDef.prevMenu  = &ReadDef2; /* previous menu */
          ReadMenu2[0].routine = M_ExtHelp;
  }
      }
      return;
    }
    extended_help_count++;
  }

}

// Initialization for the extended HELP screens.

void M_ExtHelp(int choice)
{
  (void)choice; // unused, but needed in method signature due to menu logic
  extended_help_index = 1; // Start with first extended help screen
  M_SetupNextMenu(&ExtHelpDef);
}

// Initialize the drawing part of the extended HELP screens.

void M_DrawExtHelp(void)
{
  char namebfr[10] = { "HELPnn" }; // CPhipps - make it local & writable

  inhelpscreens = TRUE;              // killough 5/1/98
  namebfr[4] = extended_help_index/10 + 0x30;
  namebfr[5] = extended_help_index%10 + 0x30;
  // CPhipps - patch drawing updated
  V_DrawNamePatchFS(0, 0, 0, namebfr, CR_DEFAULT, VPT_STRETCH);
}

//
// End of Extended HELP screens               // phares 3/30/98
//
////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////
//
// Dynamic HELP screen                     // phares 3/2/98
//
// Rather than providing the static HELP screens from DOOM and its versions,
// BOOM provides the player with a dynamic HELP screen that displays the
// current settings of major key bindings.
//
// The Dynamic HELP screen is defined in a manner similar to that used for
// the Setup Screens above.
//
// M_GetKeyString finds the correct string to represent the key binding
// for the current item being drawn.

int M_GetKeyString(int c,int offset)
{
  const char* s;

  if (c >= 33 && c <= 126) {

    // The '=', ',', and '.' keys originally meant the shifted
    // versions of those keys, but w/o having to shift them in
    // the game. Any actions that are mapped to these keys will
    // still mean their shifted versions. Could be changed later
    // if someone can come up with a better way to deal with them.

    if (c == '=')      // probably means the '+' key?
      c = '+';
    else if (c == ',') // probably means the '<' key?
      c = '<';
    else if (c == '.') // probably means the '>' key?
      c = '>';
    menu_buffer[offset++] = c; // Just insert the ascii key
    menu_buffer[offset] = 0;

  } else {

    // Retrieve 4-letter (max) string representing the key

    // cph - Keypad keys, general code reorganisation to
    //  make this smaller and neater.
    if ((0x100 <= c) && (c < 0x200)) {
      if (c == KEYD_KEYPADENTER)
  s = "PADE";
      else {
  strcpy(&menu_buffer[offset], "PAD");
  offset+=4;
  menu_buffer[offset-1] = c & 0xff;
  menu_buffer[offset] = 0;
      }
    } else if ((KEYD_F1 <= c) && (c < KEYD_F10)) {
      menu_buffer[offset++] = 'F';
      menu_buffer[offset++] = '1' + c - KEYD_F1;
      menu_buffer[offset]   = 0;
    } else {
      switch(c) {
      case KEYD_TAB:      s = "TAB";  break;
      case KEYD_ENTER:      s = "ENTR"; break;
      case KEYD_ESCAPE:     s = "ESC";  break;
      case KEYD_SPACEBAR:   s = "SPAC"; break;
      case KEYD_BACKSPACE:  s = "BACK"; break;
      case KEYD_RCTRL:      s = "CTRL"; break;
      case KEYD_LEFTARROW:  s = "LARR"; break;
      case KEYD_UPARROW:    s = "UARR"; break;
      case KEYD_RIGHTARROW: s = "RARR"; break;
      case KEYD_DOWNARROW:  s = "DARR"; break;
      case KEYD_RSHIFT:     s = "SHFT"; break;
      case KEYD_RALT:       s = "ALT";  break;
      case KEYD_CAPSLOCK:   s = "CAPS"; break;
      case KEYD_SCROLLLOCK: s = "SCRL"; break;
      case KEYD_HOME:       s = "HOME"; break;
      case KEYD_PAGEUP:     s = "PGUP"; break;
      case KEYD_END:        s = "END";  break;
      case KEYD_PAGEDOWN:   s = "PGDN"; break;
      case KEYD_INSERT:     s = "INST"; break;
      case KEYD_DEL:        s = "DEL"; break;
      case KEYD_F10:        s = "F10";  break;
      case KEYD_F11:        s = "F11";  break;
      case KEYD_F12:        s = "F12";  break;
      case KEYD_PAUSE:      s = "PAUS"; break;
      default:              s = "JUNK"; break;
      }

      if (s) { // cph - Slight code change
  strcpy(&menu_buffer[offset],s); // string to display
  offset += strlen(s);
      }
    }
  }
  return offset;
}

//
// The Dynamic HELP screen table.

#define KT_X1 283
#define KT_X2 172
#define KT_X3  87

#define KT_Y1   2
#define KT_Y2 118
#define KT_Y3 102

setup_menu_t helpstrings[] =  // HELP screen strings
{
  SETUP_MENU_TITLE("SCREEN"           ,KT_X1,KT_Y1),
  SETUP_MENU_KEY("HELP"        ,m_null,KT_X1,KT_Y1+ 1*8,&key_help,0),
  SETUP_MENU_KEY("MENU"        ,m_null,KT_X1,KT_Y1+ 2*8,&key_escape,0),
  SETUP_MENU_KEY("SETUP"       ,m_null,KT_X1,KT_Y1+ 3*8,&key_setup,0),
  SETUP_MENU_KEY("PAUSE"       ,m_null,KT_X1,KT_Y1+ 4*8,&key_pause,0),
  SETUP_MENU_KEY("AUTOMAP"     ,m_null,KT_X1,KT_Y1+ 5*8,&key_map,0),
  SETUP_MENU_KEY("SOUND VOLUME",m_null,KT_X1,KT_Y1+ 6*8,&key_soundvolume,0),
  SETUP_MENU_KEY("HUD"         ,m_null,KT_X1,KT_Y1+ 7*8,&key_hud,0),
  SETUP_MENU_KEY("MESSAGES"    ,m_null,KT_X1,KT_Y1+ 8*8,&key_messages,0),
  SETUP_MENU_KEY("GAMMA FIX"   ,m_null,KT_X1,KT_Y1+ 9*8,&key_gamma,0),
  SETUP_MENU_KEY("SPY"         ,m_null,KT_X1,KT_Y1+10*8,&key_spy,0),
  SETUP_MENU_KEY("LARGER VIEW" ,m_null,KT_X1,KT_Y1+11*8,&key_zoomin,0),
  SETUP_MENU_KEY("SMALLER VIEW",m_null,KT_X1,KT_Y1+12*8,&key_zoomout,0),
  SETUP_MENU_KEY("SCREENSHOT"  ,m_null,KT_X1,KT_Y1+13*8,&key_screenshot,0),

  SETUP_MENU_TITLE("AUTOMAP"          ,KT_X1,KT_Y2),
  SETUP_MENU_KEY("FOLLOW MODE" ,m_null,KT_X1,KT_Y2+ 1*8,&key_map_follow,0),
  SETUP_MENU_KEY("ZOOM IN"     ,m_null,KT_X1,KT_Y2+ 2*8,&key_map_zoomin,0),
  SETUP_MENU_KEY("ZOOM OUT"    ,m_null,KT_X1,KT_Y2+ 3*8,&key_map_zoomout,0),
  SETUP_MENU_KEY("MARK PLACE"  ,m_null,KT_X1,KT_Y2+ 4*8,&key_map_mark,0),
  SETUP_MENU_KEY("CLEAR MARKS" ,m_null,KT_X1,KT_Y2+ 5*8,&key_map_clear,0),
  SETUP_MENU_KEY("FULL/ZOOM"   ,m_null,KT_X1,KT_Y2+ 6*8,&key_map_gobig,0),
  SETUP_MENU_KEY("GRID"        ,m_null,KT_X1,KT_Y2+ 7*8,&key_map_grid,0),

  SETUP_MENU_TITLE("WEAPONS"          ,KT_X3,KT_Y1),
  SETUP_MENU_KEY("FIST"        ,m_null,KT_X3,KT_Y1+ 1*8,&key_weapon1,0),
  SETUP_MENU_KEY("PISTOL"      ,m_null,KT_X3,KT_Y1+ 2*8,&key_weapon2,0),
  SETUP_MENU_KEY("SHOTGUN"     ,m_null,KT_X3,KT_Y1+ 3*8,&key_weapon3,0),
  SETUP_MENU_KEY("CHAINGUN"    ,m_null,KT_X3,KT_Y1+ 4*8,&key_weapon4,0),
  SETUP_MENU_KEY("ROCKET"      ,m_null,KT_X3,KT_Y1+ 5*8,&key_weapon5,0),
  SETUP_MENU_KEY("PLASMA"      ,m_null,KT_X3,KT_Y1+ 6*8,&key_weapon6,0),
  SETUP_MENU_KEY("BFG 9000"    ,m_null,KT_X3,KT_Y1+ 7*8,&key_weapon7,0),
  SETUP_MENU_KEY("CHAINSAW"    ,m_null,KT_X3,KT_Y1+ 8*8,&key_weapon8,0),
  SETUP_MENU_KEY("SSG"         ,m_null,KT_X3,KT_Y1+ 9*8,&key_weapon9,0),
  SETUP_MENU_KEY("BEST"        ,m_null,KT_X3,KT_Y1+10*8,&key_weapontoggle,0),
  SETUP_MENU_KEY("FIRE"        ,m_null,KT_X3,KT_Y1+11*8,&key_fire,&mousebfire),

  SETUP_MENU_TITLE("MOVEMENT"         ,KT_X3,KT_Y3),
  SETUP_MENU_KEY("FORWARD"     ,m_null,KT_X3,KT_Y3+ 1*8,&key_up,&mousebforward),
  SETUP_MENU_KEY("BACKWARD"    ,m_null,KT_X3,KT_Y3+ 2*8,&key_down,&mousebbackward),
  SETUP_MENU_KEY("TURN LEFT"   ,m_null,KT_X3,KT_Y3+ 3*8,&key_left,0),
  SETUP_MENU_KEY("TURN RIGHT"  ,m_null,KT_X3,KT_Y3+ 4*8,&key_right,0),
  SETUP_MENU_KEY("RUN"         ,m_null,KT_X3,KT_Y3+ 5*8,&key_speed,0),
  SETUP_MENU_KEY("STRAFE LEFT" ,m_null,KT_X3,KT_Y3+ 6*8,&key_strafeleft,0),
  SETUP_MENU_KEY("STRAFE RIGHT",m_null,KT_X3,KT_Y3+ 7*8,&key_straferight,0),
  SETUP_MENU_KEY("STRAFE"      ,m_null,KT_X3,KT_Y3+ 8*8,&key_strafe,&mousebstrafe),
  SETUP_MENU_KEY("AUTORUN"     ,m_null,KT_X3,KT_Y3+ 9*8,&key_autorun,0),
  SETUP_MENU_KEY("180 TURN"    ,m_null,KT_X3,KT_Y3+10*8,&key_reverse,0),
  SETUP_MENU_KEY("USE"         ,m_null,KT_X3,KT_Y3+11*8,&key_use,&mousebforward),

  SETUP_MENU_TITLE("GAME"             ,KT_X2,KT_Y1),
  SETUP_MENU_KEY("SAVE"        ,m_null,KT_X2,KT_Y1+ 1*8,&key_savegame,0),
  SETUP_MENU_KEY("LOAD"        ,m_null,KT_X2,KT_Y1+ 2*8,&key_loadgame,0),
  SETUP_MENU_KEY("QUICKSAVE"   ,m_null,KT_X2,KT_Y1+ 3*8,&key_quicksave,0),
  SETUP_MENU_KEY("END GAME"    ,m_null,KT_X2,KT_Y1+ 4*8,&key_endgame,0),
  SETUP_MENU_KEY("QUICKLOAD"   ,m_null,KT_X2,KT_Y1+ 5*8,&key_quickload,0),
  SETUP_MENU_KEY("QUIT"        ,m_null,KT_X2,KT_Y1+ 6*8,&key_quit,0),

  // Final entry

  SETUP_MENU_END
};

#define SPACEWIDTH 4

/* cph 2006/08/06
 * M_DrawString() is the old M_DrawMenuString, except that it is not tied to
 * menu_buffer - no reason to force all the callers to write into one array! */

static void M_DrawString(int cx, int cy, int color, const char* ch)
{
  int   w;
  int   c;

  while (*ch) {
    c = *ch++;         // get next char
    c = toupper(c) - HU_FONTSTART;
    if (c < 0 || c> HU_FONTSIZE)
      {
      cx += SPACEWIDTH;    // space
      continue;
      }
    w = hu_font[c].width;
    if (cx + w > 320)
      break;

    // V_DrawpatchTranslated() will draw the string in the
    // desired color, colrngs[color]

    // CPhipps - patch drawing updated
    V_DrawNumPatch(cx, cy, 0, hu_font[c].lumpnum, color, VPT_STRETCH | VPT_TRANS);
    // The screen is cramped, so trim one unit from each
    // character so they butt up against each other.
    cx += w - 1;
  }
}

// M_DrawMenuString() draws the string in menu_buffer[]

static void M_DrawMenuString(int cx, int cy, int color)
{
    M_DrawString(cx, cy, color, menu_buffer);
}

// M_GetPixelWidth() returns the number of pixels in the width of
// the string, NOT the number of chars in the string.

static int M_GetPixelWidth(const char* ch)
{
  int len = 0;
  int c;

  while (*ch) {
    c = *ch++;    // pick up next char
    c = toupper(c) - HU_FONTSTART;
    if (c < 0 || c > HU_FONTSIZE)
      {
      len += SPACEWIDTH;   // space
      continue;
      }
    len += hu_font[c].width;
    len--; // adjust so everything fits
  }
  len++; // replace what you took away on the last char only
  return len;
}

static void M_DrawStringCentered(int cx, int cy, int color, const char* ch)
{
    M_DrawString(cx - M_GetPixelWidth(ch)/2, cy, color, ch);
}

//
// M_DrawHelp
//
// This displays the help screen

void M_DrawHelp (void)
{
  menuactive = mnact_full;

  M_DrawBackground(g_menu_flat, 0);

  M_DrawScreenItems(helpstrings);
}

//
// End of Dynamic HELP screen                // phares 3/2/98
//
////////////////////////////////////////////////////////////////////////////

enum {
  prog,
  prog_stub,
  prog_stub1,
  prog_stub2,
  adcr
};

enum {
  cr_prog=0,
  cr_adcr=2,
};

#define CR_S 9
#define CR_X 20
#define CR_X2 50
#define CR_Y 32
#define CR_SH 9

setup_menu_t cred_settings[]={

  SETUP_MENU_CREDIT("Programmers", CR_X, CR_Y + CR_S*prog + CR_SH*cr_prog),
  SETUP_MENU_CREDIT("Florian 'Proff' Schulze", CR_X2, CR_Y + CR_S*(prog+1) + CR_SH*cr_prog),
  SETUP_MENU_CREDIT("Colin Phipps", CR_X2, CR_Y + CR_S*(prog+2) + CR_SH*cr_prog),
  SETUP_MENU_CREDIT("Neil Stevens", CR_X2, CR_Y + CR_S*(prog+3) + CR_SH*cr_prog),
  SETUP_MENU_CREDIT("Andrey Budko", CR_X2, CR_Y + CR_S*(prog+4) + CR_SH*cr_prog),

  SETUP_MENU_CREDIT("Additional Credit To", CR_X, CR_Y + CR_S*adcr + CR_SH*cr_adcr),
  SETUP_MENU_CREDIT("id Software for DOOM", CR_X2, CR_Y + CR_S*(adcr+1)+CR_SH*cr_adcr),
  SETUP_MENU_CREDIT("TeamTNT for BOOM", CR_X2, CR_Y + CR_S*(adcr+2)+CR_SH*cr_adcr),
  SETUP_MENU_CREDIT("Lee Killough for MBF", CR_X2, CR_Y + CR_S*(adcr+3)+CR_SH*cr_adcr),
  SETUP_MENU_CREDIT("The DOSDoom-Team for DOSDOOM", CR_X2, CR_Y + CR_S*(adcr+4)+CR_SH*cr_adcr),
  SETUP_MENU_CREDIT("Randy Heit for ZDOOM", CR_X2, CR_Y + CR_S*(adcr+5)+CR_SH*cr_adcr),
  SETUP_MENU_CREDIT("Michael 'Kodak' Ryssen for DOOMGL", CR_X2, CR_Y + CR_S*(adcr+6)+CR_SH*cr_adcr),
  SETUP_MENU_CREDIT("Jess Haas for lSDLDoom", CR_X2, CR_Y + CR_S*(adcr+7) + CR_SH*cr_adcr),
  SETUP_MENU_CREDIT("all others who helped (see AUTHORS file)", CR_X2, CR_Y + CR_S*(adcr+8)+CR_SH*cr_adcr),

  SETUP_MENU_END
};

void M_DrawCredits(void)     // killough 10/98: credit screen
{
  inhelpscreens = TRUE;
  // Use V_DrawBackground here deliberately to force drawing a background
  V_DrawBackground(gamemode==shareware ? "CEIL5_1" : "MFLR8_4", 0);
  M_DrawTitle(115, 9, "PRBOOM", CR_GOLD,
              PACKAGE_NAME " v" PACKAGE_VERSION, CR_GOLD);
  M_DrawScreenItems(cred_settings);
}

static int M_IndexInChoices(const char *str, const char **choices) {
  int i = 0;

  while (*choices != NULL) {
    if (!strcmp(str, *choices))
      return i;
    i++;
    choices++;
  }
  return 0;
}

/* out of whichever setup screen is up */
static void M_LeaveSetup(void)
{
  current_setup_menu[set_menu_itemon].m_flags &= ~(S_HILITE|S_SELECT);// phares 4/19/98
  setup_active       = FALSE;
  set_keybnd_active  = FALSE;
  set_weapon_active  = FALSE;
  set_status_active  = FALSE;
  set_auto_active    = FALSE;
  set_enemy_active   = FALSE;
  set_mess_active    = FALSE;
  set_chat_active    = FALSE;
  colorbox_active    = FALSE;
  default_verify     = FALSE;       // phares 4/19/98
  set_general_active = FALSE;    // killough 10/98
  set_compat_active  = FALSE;    // killough 10/98
}

/* A state was loaded into the menus as they are, was the one that was up. It
 * has which item of a setup screen, but not what the screen shows or an edit:
 * when those are not of this one, it is the menu before it that is up.  With
 * none up it is only the one that was last, and stays that. */
void M_SetupLoaded(const menu_t *was, int item)
{
  static menu_t *const screens[] = { &KeybndDef, &WeaponDef, &StatusHUDDef,
    &AutoMapDef, &EnemyDef, &MessageDef, &ChatStrDef, &GeneralDef, &CompatDef };
  const dbool same = setup_active && menuactive && currentMenu == was;
  int i, items = 0;

  if (itemOn < 0 || itemOn >= currentMenu->numitems)
    itemOn = 0;
  if (same && item == set_menu_itemon)
    return;
  if (same && !setup_select)
  {
    while (!(current_setup_menu[items].m_flags & S_END))
      items++;
    if (item >= 0 && item < items)
    {
      current_setup_menu[set_menu_itemon].m_flags &= ~S_HILITE;
      set_menu_itemon = item;
      current_setup_menu[set_menu_itemon].m_flags |= S_HILITE;
      return;
    }
  }
  if (setup_active)
    M_LeaveSetup();
  setup_select = setup_gather = FALSE;
  if (!menuactive)
    return;
  for (i = 0; i < (int)(sizeof(screens) / sizeof(screens[0])); i++)
    if (currentMenu == screens[i])
    {
      currentMenu = currentMenu->prevMenu;
      itemOn      = currentMenu->lastOn;
      menuactive  = mnact_float;
      break;
    }
}

/////////////////////////////////////////////////////////////////////////////
//
// M_Responder
//
// Examines incoming keystrokes and button pushes and determines some
// action based on the state of the system.
//

dbool M_Responder (event_t* ev) {
  int    ch;
  int    i;

  ch = -1; // will be changed to a legit char if we're going to use it here


      // Process keyboard input

      if (ev->type == ev_keydown)
        {
        ch = ev->data1;               // phares 4/11/98:
        if (ch == KEYD_RSHIFT)        // For chat string processing, need
          shiftdown = TRUE;           // to know when shift key is up or
        }                             // down so you can get at the !,#,
      else if (ev->type == ev_keyup)  // etc. keys. Keydowns are allowed
        if (ev->data1 == KEYD_RSHIFT) // past this point, but keyups aren't
          shiftdown = FALSE;          // so we need to note the difference

  if (ch == -1)
    return FALSE; // we can't use the event here

  /* A usable menu key may change something drawn behind the floating menu
   * (e.g. the screen-size slider, or toggling on-screen messages), so drop
   * the frozen-view cache and let the next frame recompose once. */
  D_InvalidateFrozenView();

  // Save Game string input

   if (saveStringEnter) {
      if (ch == KEYD_ESCAPE)                    // phares 3/7/98
      {
         saveStringEnter = 0;
         strcpy(&savegamestrings[saveSlot][0],saveOldString);
      }

      else if (ch == key_fire || ch == KEYD_ENTER) // phares 3/7/98
      {
         saveStringEnter = 0;
         if (savegamestrings[saveSlot][0])
            M_DoSave(saveSlot);
      }

      else
      {
         ch = toupper(ch);

         if (ch >= 32 && ch <= 127 &&
               saveCharIndex < SAVESTRINGSIZE-1 &&
               M_StringWidth(savegamestrings[saveSlot]) < (SAVESTRINGSIZE-2)*8)
         {
            if (ch == KEYD_BACKSPACE && saveCharIndex > 0)
            {
               savegamestrings[saveSlot][saveCharIndex] = 0;
               (void) savegamestrings[saveSlot][saveCharIndex--];
               savegamestrings[saveSlot][saveCharIndex] = 0;
            }
            else if (ch != KEYD_BACKSPACE)
            {
               savegamestrings[saveSlot][saveCharIndex++] = ch;
               savegamestrings[saveSlot][saveCharIndex] = 0;
            }

         }
      }
      return TRUE;
  }

  // Take care of any messages that need input

  if (messageToPrint) {
    if (messageNeedsInput == TRUE &&
  !(ch == ' ' || ch == 'n' || ch == 'y' || ch == key_escape)) // phares
      return FALSE;

    menuactive = messageLastMenuActive;
    messageToPrint = 0;
    if (messageRoutine)
      messageRoutine(ch);

    menuactive = mnact_inactive;
    S_StartSound(NULL,M_MenuSound(sfx_swtchx));
    return TRUE;
  }

  // If there is no active menu displayed...

  if (!menuactive) {                                           // phares
    if (ch == key_autorun)      // Autorun                          //  V
      {
      autorun = !autorun;
      doom_printf("Always Run %s", autorun ? "On" : "Off");
      return TRUE;
      }

    if (ch == key_help)      // Help key
      {
      M_StartControlPanel ();

      currentMenu = &HelpDef;         // killough 10/98: new help screen

      itemOn = 0;
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      return TRUE;
      }

    if (ch == key_savegame)     // Save Game
      {
      M_StartControlPanel();
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      M_SaveGame(0);
      return TRUE;
      }

    if (ch == key_loadgame)     // Load Game
      {
      M_StartControlPanel();
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      M_LoadGame(0);
      return TRUE;
      }

    if (ch == key_soundvolume)      // Sound Volume
      {
      M_StartControlPanel ();
      currentMenu = &SoundDef;
      itemOn = sfx_vol;
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      return TRUE;
      }

    if (ch == key_quicksave)      // Quicksave
      {
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      M_QuickSave();
      return TRUE;
      }

    if (ch == key_endgame)      // End game
      {
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      M_EndGame(0);
      return TRUE;
      }

    if (ch == key_messages)      // Toggle messages
      {
      M_ChangeMessages(0);
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      return TRUE;
      }

    if (ch == key_quickload)      // Quickload
      {
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      M_QuickLoad();
      return TRUE;
      }

    if (ch == key_quit)       // Quit DOOM
      {
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      has_exited = TRUE;
      return TRUE;
      }

    if (ch == key_gamma)       // gamma toggle
      {
      usegamma++;
      if (usegamma > 4)
  usegamma = 0;
      players[consoleplayer].message =
  usegamma == 0 ? s_GAMMALVL0 :
  usegamma == 1 ? s_GAMMALVL1 :
  usegamma == 2 ? s_GAMMALVL2 :
  usegamma == 3 ? s_GAMMALVL3 :
  s_GAMMALVL4;
      V_SetPalette(0);
      ST_PaletteAgain();
      return TRUE;
      }


    if (ch == key_zoomout)     // zoom out
      {
      if ((automapmode & am_active) || chat_on)
        return FALSE;
      M_SizeDisplay(0);
      S_StartSound(NULL,M_MenuSound(sfx_stnmov));
      return TRUE;
      }

    if (ch == key_zoomin || ch == key_hud)     // zoom in
      {                                 // jff 2/23/98
      if ((automapmode & am_active) || chat_on)     // allow
        return FALSE;                   // key_hud==key_zoomin
      M_SizeDisplay(1);                                             //  ^
      S_StartSound(NULL,M_MenuSound(sfx_stnmov));                                //  |
      return TRUE;                                                  // phares
      }

    /* killough 10/98: allow key shortcut into Setup menu */
    if (ch == key_setup) {
      M_StartControlPanel();
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      M_SetupNextMenu(&SetupDef);
      return TRUE;
    }
  }
  // Pop-up Main menu?

  if (!menuactive)
    {
    if (ch == key_escape)                                     // phares
      {
      M_StartControlPanel ();
      S_StartSound(NULL,M_MenuSound(sfx_swtchn));
      return TRUE;
      }
    return FALSE;
    }

  // phares 3/26/98 - 4/11/98:
  // Setup screen key processing

  if (setup_active) {
    setup_menu_t* ptr1= current_setup_menu + set_menu_itemon;
    setup_menu_t* ptr2 = NULL;

    // phares 4/19/98:
    // Catch the response to the 'reset to default?' verification
    // screen

    if (default_verify) {
      if (toupper(ch) == 'Y'
		  || ch == key_menu_enter) {
        M_ResetDefaults();
        default_verify = FALSE;
        M_SelectDone(ptr1);
      }
      else if (toupper(ch) == 'N'
               || ch == key_menu_escape
               || ch == key_menu_backspace) {
        default_verify = FALSE;
        M_SelectDone(ptr1);
      }
      return TRUE;
    }

      // Common processing for some items

      if (setup_select) { // changing an entry

  if (ptr1->m_flags & S_YESNO) // yes or no setting?
    {
    if (ch == key_menu_enter) {
      *ptr1->var.def->location.pi = !*ptr1->var.def->location.pi; // killough 8/15/98

      // phares 4/14/98:
      // If not in demoplayback, or netgame,
      // and there's a second variable in var2, set that
      // as well

      // killough 8/15/98: add warning messages

      if (ptr1->m_flags & (S_LEVWARN | S_PRGWARN))
        warn_about_changes(ptr1->m_flags &    // killough 10/98
         (S_LEVWARN | S_PRGWARN));
      else
        M_UpdateCurrent(ptr1->var.def);

      if (ptr1->action)      // killough 10/98
        ptr1->action();
    }
    M_SelectDone(ptr1);                           // phares 4/17/98
    return TRUE;
    }

  if (ptr1->m_flags & S_CRITEM)
    {
    if (ch != key_menu_enter)
      {
      ch -= 0x30; // out of ascii
      if (ch < 0 || ch > 9)
        return TRUE; // ignore
      *ptr1->var.def->location.pi = ch;
      }
    if (ptr1->action)      // killough 10/98
      ptr1->action();
    M_SelectDone(ptr1);                      // phares 4/17/98
    return TRUE;
    }

  if (ptr1->m_flags & S_NUM) // number?
    {
      if (setup_gather) { // gathering keys for a value?
        /* killough 10/98: Allow negatives, and use a more
         * friendly input method (e.g. don't clear value early,
         * allow backspace, and return to original value if bad
         * value is entered).
         */
        if (ch == key_menu_enter) {
    if (gather_count) {     // Any input?
      int value;

      gather_buffer[gather_count] = 0;
      value = atoi(gather_buffer);  // Integer value

      if ((ptr1->var.def->minvalue != UL &&
           value < ptr1->var.def->minvalue) ||
          (ptr1->var.def->maxvalue != UL &&
           value > ptr1->var.def->maxvalue))
        warn_about_changes(S_BADVAL);
      else {
        *ptr1->var.def->location.pi = value;

        /* killough 8/9/98: fix numeric vars
         * killough 8/15/98: add warning message
         */
        if (ptr1->m_flags & (S_LEVWARN | S_PRGWARN))
          warn_about_changes(ptr1->m_flags &
           (S_LEVWARN | S_PRGWARN));
        else
          M_UpdateCurrent(ptr1->var.def);

        if (ptr1->action)      // killough 10/98
          ptr1->action();
      }
    }
    M_SelectDone(ptr1);     // phares 4/17/98
    setup_gather = FALSE; // finished gathering keys
    return TRUE;
        }

        if (ch == key_menu_backspace && gather_count) {
    gather_count--;
    return TRUE;
        }

        if (gather_count >= MAXGATHER)
    return TRUE;

        if (!isdigit(ch) && ch != '-')
    return TRUE; // ignore

        /* killough 10/98: character-based numerical input */
        gather_buffer[gather_count++] = ch;
      }
      return TRUE;
    }

  if (ptr1->m_flags & S_CHOICE) // selection of choices?
    {
    if (ch == key_menu_left) {
      if (ptr1->var.def->type == def_int) {
        int value = *ptr1->var.def->location.pi;

        value = value - 1;
        if ((ptr1->var.def->minvalue != UL &&
             value < ptr1->var.def->minvalue))
          value = ptr1->var.def->minvalue;
        if ((ptr1->var.def->maxvalue != UL &&
             value > ptr1->var.def->maxvalue))
          value = ptr1->var.def->maxvalue;
        if (*ptr1->var.def->location.pi != value)
          S_StartSound(NULL,M_MenuSound(sfx_pstop));
        *ptr1->var.def->location.pi = value;
      }
      if (ptr1->var.def->type == def_str) {
        int old_value, value;

        old_value = M_IndexInChoices(*ptr1->var.def->location.ppsz,
                                     ptr1->selectstrings);
        value = old_value - 1;
        if (value < 0)
          value = 0;
        if (old_value != value)
          S_StartSound(NULL,M_MenuSound(sfx_pstop));
        *ptr1->var.def->location.ppsz = ptr1->selectstrings[value];
      }
    }
    if (ch == key_menu_right) {
      if (ptr1->var.def->type == def_int) {
        int value = *ptr1->var.def->location.pi;

        value = value + 1;
        if ((ptr1->var.def->minvalue != UL &&
             value < ptr1->var.def->minvalue))
          value = ptr1->var.def->minvalue;
        if ((ptr1->var.def->maxvalue != UL &&
             value > ptr1->var.def->maxvalue))
          value = ptr1->var.def->maxvalue;
        if (*ptr1->var.def->location.pi != value)
          S_StartSound(NULL,M_MenuSound(sfx_pstop));
        *ptr1->var.def->location.pi = value;
      }
      if (ptr1->var.def->type == def_str) {
        int old_value, value;

        old_value = M_IndexInChoices(*ptr1->var.def->location.ppsz,
                                     ptr1->selectstrings);
        value = old_value + 1;
        if (ptr1->selectstrings[value] == NULL)
          value = old_value;
        if (old_value != value)
          S_StartSound(NULL,M_MenuSound(sfx_pstop));
        *ptr1->var.def->location.ppsz = ptr1->selectstrings[value];
      }
    }
    if ((ch == key_menu_enter) ||
       (ch == key_menu_escape) || (ch == key_fire)) {
      // phares 4/14/98:
      // If not in demoplayback, or netgame,
      // and there's a second variable in var2, set that
      // as well

      // killough 8/15/98: add warning messages

      if (ptr1->m_flags & (S_LEVWARN | S_PRGWARN))
        warn_about_changes(ptr1->m_flags &    // killough 10/98
         (S_LEVWARN | S_PRGWARN));
      else
        M_UpdateCurrent(ptr1->var.def);

      if (ptr1->action)      // killough 10/98
        ptr1->action();
      M_SelectDone(ptr1);                           // phares 4/17/98
    }
    return TRUE;
    }

  if(ch == key_menu_escape) // Exit key = no change
  {
    M_SelectDone(ptr1);                           // phares 4/17/98
    setup_gather = FALSE;   // finished gathering keys, if any
    return TRUE;
  }

      }

      // Key Bindings

      if (set_keybnd_active) // on a key binding setup screen
  if (setup_select)    // incoming key or button gets bound
    {
      if (ev->type == ev_mouse)
        {
    unsigned int i,oldbutton,group;
    dbool search = TRUE;

    if (!ptr1->m_mouse)
      return TRUE; // not a legal action here (yet)

    // see if the button is already bound elsewhere. if so, you
    // have to swap bindings so the action where it's currently
    // bound doesn't go dead. Since there is more than one
    // keybinding screen, you have to search all of them for
    // any duplicates. You're only interested in the items
    // that belong to the same group as the one you're changing.

    oldbutton = *ptr1->m_mouse;
    group  = ptr1->m_group;
    if (ev->data1 & 1)
      ch = 0;
    else if (ev->data1 & 2)
      ch = 1;
    else if (ev->data1 & 4)
      ch = 2;
    else
      return TRUE;
    for (i = 0 ; keys_settings[i] && search ; i++)
      for (ptr2 = keys_settings[i] ; !(ptr2->m_flags & S_END) ; ptr2++)
        if (ptr2->m_group == group && ptr1 != ptr2)
          if (ptr2->m_flags & S_KEY && ptr2->m_mouse)
      if (*ptr2->m_mouse == ch)
        {
          *ptr2->m_mouse = oldbutton;
          search = FALSE;
          break;
        }
    *ptr1->m_mouse = ch;
        }
      else  // keyboard key
        {
    unsigned int i,oldkey,group;
    dbool search = TRUE;

    // see if 'ch' is already bound elsewhere. if so, you have
    // to swap bindings so the action where it's currently
    // bound doesn't go dead. Since there is more than one
    // keybinding screen, you have to search all of them for
    // any duplicates. You're only interested in the items
    // that belong to the same group as the one you're changing.

    // if you find that you're trying to swap with an action
    // that has S_KEEP set, you can't bind ch; it's already
    // bound to that S_KEEP action, and that action has to
    // keep that key.

    oldkey = *ptr1->var.m_key;
    group  = ptr1->m_group;
    for (i = 0 ; keys_settings[i] && search ; i++)
      for (ptr2 = keys_settings[i] ; !(ptr2->m_flags & S_END) ; ptr2++)
        if (ptr2->m_flags & (S_KEY|S_KEEP) &&
      ptr2->m_group == group &&
      ptr1 != ptr2)
          if (*ptr2->var.m_key == ch)
      {
        if (ptr2->m_flags & S_KEEP)
          return TRUE; // can't have it!
        *ptr2->var.m_key = oldkey;
        search = FALSE;
        break;
      }
    *ptr1->var.m_key = ch;
        }

      M_SelectDone(ptr1);       // phares 4/17/98
      return TRUE;
    }

      // Weapons

      if (set_weapon_active) // on the weapons setup screen
  if (setup_select) // changing an entry
    {
      if (ch != key_menu_enter)
        {
    ch -= '0'; // out of ascii
    if (ch < 1 || ch > 9)
      return TRUE; // ignore

    // Plasma and BFG don't exist in shareware
    // killough 10/98: allow it anyway, since this
    // isn't the game itself, just setting preferences

    // see if 'ch' is already assigned elsewhere. if so,
    // you have to swap assignments.

    // killough 11/98: simplified

    for (i = 0; (ptr2 = weap_settings[i]); i++)
      for (; !(ptr2->m_flags & S_END); ptr2++)
        if (ptr2->m_flags & S_WEAP &&
      *ptr2->var.def->location.pi == ch && ptr1 != ptr2)
          {
      *ptr2->var.def->location.pi = *ptr1->var.def->location.pi;
      goto end;
          }
        end:
    *ptr1->var.def->location.pi = ch;
        }

      M_SelectDone(ptr1);       // phares 4/17/98
      return TRUE;
    }

      // Automap

      if (set_auto_active) // on the automap setup screen
  if (setup_select) // incoming key
    {
      if (ch == key_menu_down)
        {
    if (++color_palette_y == 16)
      color_palette_y = 0;
    S_StartSound(NULL,M_MenuSound(sfx_itemup));
    return TRUE;
        }

      if (ch == key_menu_up)
        {
    if (--color_palette_y < 0)
      color_palette_y = 15;
    S_StartSound(NULL,M_MenuSound(sfx_itemup));
    return TRUE;
        }

      if (ch == key_menu_left)
        {
    if (--color_palette_x < 0)
      color_palette_x = 15;
    S_StartSound(NULL,M_MenuSound(sfx_itemup));
    return TRUE;
        }

      if (ch == key_menu_right)
        {
    if (++color_palette_x == 16)
      color_palette_x = 0;
    S_StartSound(NULL,M_MenuSound(sfx_itemup));
    return TRUE;
        }

      if (ch == key_menu_enter || ch == key_fire)
        {
    *ptr1->var.def->location.pi = color_palette_x + 16*color_palette_y;
    M_SelectDone(ptr1);                         // phares 4/17/98
    colorbox_active = FALSE;
    return TRUE;
        }
    }

      // killough 10/98: consolidate handling into one place:
      if (setup_select &&
    set_enemy_active | set_general_active | set_chat_active |
    set_mess_active | set_status_active | set_compat_active)
  {
    if (ptr1->m_flags & S_STRING) // creating/editing a string?
      {
        if (ch == key_menu_backspace) // backspace and DEL
    {
      if (chat_string_buffer[chat_index] == 0)
        {
          if (chat_index > 0)
      chat_string_buffer[--chat_index] = 0;
        }
      // shift the remainder of the text one char left
      else
        memmove(&chat_string_buffer[chat_index],
         &chat_string_buffer[chat_index+1],
         strlen(&chat_string_buffer[chat_index]));
    }
        else if (ch == key_menu_left) // move cursor left
    {
      if (chat_index > 0)
        chat_index--;
    }
        else if (ch == key_menu_right) // move cursor right
    {
      if (chat_string_buffer[chat_index] != 0)
        chat_index++;
    }
        else if ((ch == key_menu_enter) ||
           (ch == key_menu_escape) ||(ch == key_fire))
    {
      *ptr1->var.def->location.ppsz = chat_string_buffer;
      M_SelectDone(ptr1);   // phares 4/17/98
    }

        // Adding a char to the text. Has to be a printable
        // char, and you can't overrun the buffer. If the
        // chat string gets larger than what the screen can hold,
        // it is dealt with when the string is drawn (above).

        else if ((ch >= 32) && (ch <= 126))
    if ((chat_index+1) < CHAT_STRING_BFR_SIZE)
      {
        if (shiftdown)
          ch = shiftxform[ch];
        if (chat_string_buffer[chat_index] == 0)
          {
      chat_string_buffer[chat_index++] = ch;
      chat_string_buffer[chat_index] = 0;
          }
        else
          chat_string_buffer[chat_index++] = ch;
      }
        return TRUE;
      }

    M_SelectDone(ptr1);       // phares 4/17/98
    return TRUE;
  }

      // Not changing any items on the Setup screens. See if we're
      // navigating the Setup menus or selecting an item to change.

      if (ch == key_menu_down)
  {
    ptr1->m_flags &= ~S_HILITE;     // phares 4/17/98
    do
      if (ptr1->m_flags & S_END)
        {
    set_menu_itemon = 0;
    ptr1 = current_setup_menu;
        }
      else
        {
    set_menu_itemon++;
    ptr1++;
        }
    while (ptr1->m_flags & S_SKIP);
    M_SelectDone(ptr1);         // phares 4/17/98
    return TRUE;
  }

      if (ch == key_menu_up)
  {
    ptr1->m_flags &= ~S_HILITE;     // phares 4/17/98
    do
      {
        if (set_menu_itemon == 0)
    do
      set_menu_itemon++;
    while(!((current_setup_menu + set_menu_itemon)->m_flags & S_END));
        set_menu_itemon--;
      }
    while((current_setup_menu + set_menu_itemon)->m_flags & S_SKIP);
    M_SelectDone(current_setup_menu + set_menu_itemon);         // phares 4/17/98
    return TRUE;
  }

      if (ch == key_menu_enter || ch == key_fire)
  {
    int flags = ptr1->m_flags;

    // You've selected an item to change. Highlight it, post a new
    // message about what to do, and get ready to process the
    // change.
    //
    // killough 10/98: use friendlier char-based input buffer

    if (flags & S_NUM)
      {
        setup_gather = TRUE;
        print_warning_about_changes = FALSE;
        gather_count = 0;
      }
    else if (flags & S_COLOR)
      {
        int color = *ptr1->var.def->location.pi;

        if (color < 0 || color > 255) // range check the value
    color = 0;        // 'no show' if invalid

        color_palette_x = *ptr1->var.def->location.pi & 15;
        color_palette_y = *ptr1->var.def->location.pi >> 4;
        colorbox_active = TRUE;
      }
    else if (flags & S_STRING)
      {
        // copy chat string into working buffer; trim if needed.
        // free the old chat string memory and replace it with
        // the (possibly larger) new memory for editing purposes
        //
        // killough 10/98: fix bugs, simplify

        chat_string_buffer = malloc(CHAT_STRING_BFR_SIZE);
        strncpy(chat_string_buffer,
          *ptr1->var.def->location.ppsz, CHAT_STRING_BFR_SIZE);

        // guarantee null delimiter
        chat_string_buffer[CHAT_STRING_BFR_SIZE-1] = 0;

        // set chat table pointer to working buffer
        // and free old string's memory.
        {
          union { const char **c; char **s; } u; // type punning via unions

          u.c = ptr1->var.def->location.ppsz;
          free(*(u.s));
          *(u.c) = chat_string_buffer;
        }
        chat_index = 0; // current cursor position in chat_string_buffer
      }
    else if (flags & S_RESET)
      default_verify = TRUE;

    ptr1->m_flags |= S_SELECT;
    setup_select = TRUE;
    S_StartSound(NULL,M_MenuSound(sfx_itemup));
    return TRUE;
  }

      if ((ch == key_menu_escape) || (ch == key_menu_backspace))
  {
    if (ch == key_menu_escape) // Clear all menus
      M_ClearMenus();
    else // key_menu_backspace = return to Setup Menu
      if (currentMenu->prevMenu)
        {
    currentMenu = currentMenu->prevMenu;
    itemOn = currentMenu->lastOn;
    S_StartSound(NULL,M_MenuSound(sfx_swtchn));
        }
    M_LeaveSetup();
    HU_Start();    // catch any message changes // phares 4/19/98
    S_StartSound(NULL,M_MenuSound(sfx_swtchx));
    return TRUE;
  }

      // Some setup screens may have multiple screens.
      // When there are multiple screens, m_prev and m_next items need to
      // be placed on the appropriate screen tables so the user can
      // move among the screens using the left and right arrow keys.
      // The m_var1 field contains a pointer to the appropriate screen
      // to move to.

      if (ch == key_menu_left)
  {
    ptr2 = ptr1;
    do
      {
        ptr2++;
        if (ptr2->m_flags & S_PREV)
    {
      ptr1->m_flags &= ~S_HILITE;
      mult_screens_index--;
      current_setup_menu = ptr2->var.menu;
      set_menu_itemon = 0;
      print_warning_about_changes = FALSE; // killough 10/98
      while (current_setup_menu[set_menu_itemon++].m_flags&S_SKIP);
      current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
      S_StartSound(NULL,M_MenuSound(sfx_pstop));  // killough 10/98
      return TRUE;
    }
      }
    while (!(ptr2->m_flags & S_END));
  }

      if (ch == key_menu_right)
  {
    ptr2 = ptr1;
    do
      {
        ptr2++;
        if (ptr2->m_flags & S_NEXT)
    {
      ptr1->m_flags &= ~S_HILITE;
      mult_screens_index++;
      current_setup_menu = ptr2->var.menu;
      set_menu_itemon = 0;
      print_warning_about_changes = FALSE; // killough 10/98
      while (current_setup_menu[set_menu_itemon++].m_flags&S_SKIP);
      current_setup_menu[--set_menu_itemon].m_flags |= S_HILITE;
      S_StartSound(NULL,M_MenuSound(sfx_pstop));  // killough 10/98
      return TRUE;
    }
      }
    while (!(ptr2->m_flags & S_END));
  }

    } // End of Setup Screen processing

  // From here on, these navigation keys are used on the BIG FONT menus
  // like the Main Menu.

  if (ch == key_menu_down)                             // phares 3/7/98
    {
      do
  {
    if (itemOn+1 > currentMenu->numitems-1)
      itemOn = 0;
    else
      itemOn++;
    S_StartSound(NULL,M_MenuSound(sfx_pstop));
  }
      while(currentMenu->menuitems[itemOn].status==-1);
      return TRUE;
    }

  if (ch == key_menu_up)                               // phares 3/7/98
    {
      do
  {
    if (!itemOn)
      itemOn = currentMenu->numitems-1;
    else
      itemOn--;
    S_StartSound(NULL,M_MenuSound(sfx_pstop));
  }
      while(currentMenu->menuitems[itemOn].status==-1);
      return TRUE;
    }

  if (ch == key_menu_left)                             // phares 3/7/98
    {
      if (currentMenu->menuitems[itemOn].routine &&
    currentMenu->menuitems[itemOn].status == 2)
  {
    S_StartSound(NULL,M_MenuSound(sfx_stnmov));
    currentMenu->menuitems[itemOn].routine(0);
  }
      return TRUE;
    }

  if (ch == key_menu_right)                            // phares 3/7/98
    {
      if (currentMenu->menuitems[itemOn].routine &&
    currentMenu->menuitems[itemOn].status == 2)
  {
    S_StartSound(NULL,M_MenuSound(sfx_stnmov));
    currentMenu->menuitems[itemOn].routine(1);
  }
      return TRUE;
    }

  if (ch == key_menu_enter || ch == key_fire)                            // phares 3/7/98
    {
      if (currentMenu->menuitems[itemOn].routine &&
    currentMenu->menuitems[itemOn].status)
  {
    currentMenu->lastOn = itemOn;
    if (currentMenu->menuitems[itemOn].status == 2)
      {
        currentMenu->menuitems[itemOn].routine(1);   // right arrow
        S_StartSound(NULL,M_MenuSound(sfx_stnmov));
      }
    else
      {
        currentMenu->menuitems[itemOn].routine(itemOn);
        S_StartSound(NULL,M_MenuSound(sfx_pistol));
      }
  }
      //jff 3/24/98 remember last skill selected
      // killough 10/98 moved to skill-specific functions
      return TRUE;
    }

  if (ch == key_menu_escape)                           // phares 3/7/98
    {
      currentMenu->lastOn = itemOn;
      M_ClearMenus ();
      S_StartSound(NULL,M_MenuSound(sfx_swtchx));
      return TRUE;
    }

  if (ch == key_menu_backspace)                        // phares 3/7/98
    {
      currentMenu->lastOn = itemOn;

      // phares 3/30/98:
      // add checks to see if you're in the extended help screens
      // if so, stay with the same menu definition, but bump the
      // index back one. if the index bumps back far enough ( == 0)
      // then you can return to the Read_Thisn menu definitions

      if (currentMenu->prevMenu)
  {
    if (currentMenu == &ExtHelpDef)
      {
        if (--extended_help_index == 0)
    {
      currentMenu = currentMenu->prevMenu;
      extended_help_index = 1; // reset
    }
      }
    else
      currentMenu = currentMenu->prevMenu;
    itemOn = currentMenu->lastOn;
    S_StartSound(NULL,M_MenuSound(sfx_swtchn));
  }
      return TRUE;
    }

  else
    {
      for (i = itemOn+1;i < currentMenu->numitems;i++)
  if (currentMenu->menuitems[i].alphaKey == ch)
    {
      itemOn = i;
      S_StartSound(NULL,M_MenuSound(sfx_pstop));
      return TRUE;
    }
      for (i = 0;i <= itemOn;i++)
  if (currentMenu->menuitems[i].alphaKey == ch)
    {
      itemOn = i;
      S_StartSound(NULL,M_MenuSound(sfx_pstop));
      return TRUE;
    }
    }
  return FALSE;
}

//
// End of M_Responder
//
/////////////////////////////////////////////////////////////////////////////

/////////////////////////////////////////////////////////////////////////////
//
// General Routines
//
// This displays the Main menu and gets the menu screens rolling.
// Plus a variety of routines that control the Big Font menu display.
// Plus some initialization for game-dependant situations.

void M_StartControlPanel (void)
{
  // intro might call this repeatedly

  if (menuactive)
    return;

  //jff 3/24/98 make default skill menu choice follow -skill or defaultskill
  //from command line or config file
  //
  // killough 10/98:
  // Fix to make "always floating" with menu selections, and to always follow
  // defaultskill, instead of -skill.

  NewDef.lastOn = defaultskill - 1;

  default_verify = 0;                  // killough 10/98
  menuactive = mnact_float;
  currentMenu = M_MainMenuDef();  // JDC (Heretic/Hexen use the Raven menu)
  itemOn = currentMenu->lastOn;   // JDC
  print_warning_about_changes = FALSE;   // killough 11/98
}

//
// M_Drawer
// Called after the view has been rendered,
// but before it has been blitted.
//
// killough 9/29/98: Significantly reformatted source
//

/* Draw a string in Heretic's big FONTB menu font. FONTB_S+1 is glyph '!'
 * (ASCII 33); characters below 33 (space) advance a fixed width. Used for
 * Heretic menu items, which have no per-item graphic lumps. */
/* Shared FONTB lookup: -1 when the big Raven font is absent, else the
 * lump index of the first glyph ('!').  Cached after the first call. */
static int M_FontBBase(void)
{
  if (fontb_base == -2)
  {
    int s = W_CheckNumForName("FONTB_S");
    fontb_base = (s >= 0) ? s + 1 : -1;
  }
  return fontb_base;
}

/* Pixel width of a string as M_DrawTextBColor will render it, for
 * centring FONTB text the way Doom's pre-positioned title patches are. */
static int M_TextBWidth(const char *text)
{
  int   base = M_FontBBase();
  int   w    = 0;
  char  c;

  if (base < 0)
    return M_StringWidth(text);

  while ((c = *text++) != 0)
  {
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
    if (c < 33 || c > 90)
      w += 8;
    else
      w += R_NumPatchWidth(base + c - 33) - 1;
  }
  return w;
}

static void M_DrawTextBColor(int x, int y, const char *text, int color)
{
  int  fontb_base = M_FontBBase();
  char c;

  if (fontb_base < 0)
  {
    M_WriteText(x, y, text, color);   /* fall back to the small font */
    return;
  }

  while ((c = *text++) != 0)
  {
    /* FONTB only has glyphs for ASCII 33('!')..90('Z') -- uppercase only.
     * Uppercase letters and treat anything outside the range as a space so
     * an index past FONTB_E can't run into sprite/texture lumps. */
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
    if (c < 33 || c > 90)
      x += 8;
    else
    {
      int lump = fontb_base + c - 33;
      V_DrawNumPatch(x, y, 0, lump, color, VPT_STRETCH | VPT_TRANS);
      x += R_NumPatchWidth(lump) - 1;
    }
  }
}

static void M_DrawTextB(int x, int y, const char *text)
{
  M_DrawTextBColor(x, y, text, CR_DEFAULT);
}

void M_Drawer (void)
{
  inhelpscreens = FALSE;

  // Horiz. & Vertically center string and print it.
  // killough 9/29/98: simplified code, removed 40-character width limit
  if (messageToPrint)
    {
      /* The message text is constant while displayed, and M_Drawer runs
       * every frame, so walk it line by line without copying it to a
       * writable buffer -- M_WriteText only needs a start pointer and a
       * length-bounded view, so no per-frame strdup/free is needed. */
      const char *p = messageString;
      int y = 100 - M_StringHeight(messageString)/2;

      while (*p)
      {
        const char *line = p;
        char        tmp[128];
        int         len  = 0;

        while (p[len] && p[len] != '\n')
          len++;

        if (len > (int)sizeof(tmp) - 1)
          len = (int)sizeof(tmp) - 1;
        memcpy(tmp, line, len);
        tmp[len] = 0;

        M_WriteText(160 - M_StringWidth(tmp)/2, y, tmp, CR_DEFAULT);
        y += hu_font[0].height;

        p += len;
        if (*p == '\n')
          p++;
      }
    }
  else
    if (menuactive)
      {
  int x,y,max,i;
  int lumps_missing = 0;

  menuactive = mnact_float; // Boom-style menu drawers will set mnact_full

  if (currentMenu->routine)
    currentMenu->routine();     // call Draw routine

  // DRAW MENU

  x = currentMenu->x;
  y = currentMenu->y;
  max = currentMenu->numitems;

  /* An item that has a text label (alttext) but no drawable patch -- either
   * an empty patch name or a name whose lump is absent -- forces the whole
   * menu onto the text path.  ZDoom episodes/skills defined with `name` but
   * no `picname` (e.g. ZDCMP2's `episode ZDCMP2 { name = "ZDCMP2" }`) reach
   * M_AddEpisode with an empty patch name; without this they were neither
   * counted as missing nor drawn as a patch, so the entry rendered blank. */
  for (i = 0; i < max; i++)
    if (currentMenu->menuitems[i].alttext &&
        (!currentMenu->menuitems[i].name[0] ||
         W_CheckNumForName(currentMenu->menuitems[i].name) < 0))
      lumps_missing++;

  if (lumps_missing == 0)
    for (i=0;i<max;i++)
    {
      if (currentMenu->menuitems[i].name[0])
        V_DrawNamePatch(x,y,0,currentMenu->menuitems[i].name,
            CR_DEFAULT, VPT_STRETCH);
      y += LINEHEIGHT;
    }
  else
    for (i = 0; i < max; i++)
    {
      const char *alttext = currentMenu->menuitems[i].alttext;
      if (alttext)
      {
        if (raven)
          M_DrawTextB(x, y, alttext);     /* Heretic/Hexen big FONTB font */
        else
          M_WriteText(x, y+8-(M_StringHeight(alttext)/2), alttext, CR_DEFAULT);
      }
      y += LINEHEIGHT;
    }

  // DRAW SKULL

  // CPhipps - patch drawing updated
  /* The Doom skull cursor lumps (M_SKULL1/2) do not exist in Heretic or
   * Hexen, which use the blinking arrow selector M_SLCTR1/2 instead.  Pick
   * the right cursor for the game; whichSkull already provides the blink
   * phase. */
  if (raven)
    {
      const char *selName = whichSkull ? "M_SLCTR1" : "M_SLCTR2";
      if (W_CheckNumForName(selName) >= 0)
        V_DrawNamePatch(x - 28, currentMenu->y - 1 + itemOn*LINEHEIGHT, 0,
            selName, CR_DEFAULT, VPT_STRETCH);
    }
  else if (W_CheckNumForName(skullName[whichSkull]) >= 0)
    V_DrawNamePatch(x + SKULLXOFF, currentMenu->y - 5 + itemOn*LINEHEIGHT,0,
        skullName[whichSkull], CR_DEFAULT, VPT_STRETCH);
      }
}

//
// M_ClearMenus
//
// Called when leaving the menu screens for the real world

void M_ClearMenus (void)
{
  menuactive = mnact_inactive;
  print_warning_about_changes = 0;     // killough 8/15/98
  default_verify = 0;                  // killough 10/98

  // Have to call this here to ensure that any changes to the
  // gamma correction level are applied immediately...
  V_SetPalette(0);
  ST_PaletteAgain();

  // if (!netgame && usergame && paused)
  //     sendpause = TRUE;
}

//
// M_SetupNextMenu
//
void M_SetupNextMenu(menu_t *menudef)
{
  currentMenu = menudef;
  itemOn = currentMenu->lastOn;
}

/////////////////////////////
//
// M_Ticker
//
void M_Ticker (void)
{
  if (gametic % 8 == 0)
    {
      whichSkull ^= 1;
    }
}

/////////////////////////////
//
// Message Routines
//

void M_StartMessage (const char* string,void* routine,dbool input)
{
  messageLastMenuActive = menuactive;
  messageToPrint = 1;
  messageString = string;
  messageRoutine = routine;
  messageNeedsInput = input;
  menuactive = mnact_float;
  return;
}

void M_StopMessage(void)
{
  menuactive = messageLastMenuActive;
  messageToPrint = 0;
}

/////////////////////////////
//
// Thermometer Routines
//

//
// M_DrawThermo draws the thermometer graphic for Mouse Sensitivity,
// Sound Volume, etc.
//
// proff/nicolas 09/20/98 -- changed for hi-res
// CPhipps - patch drawing updated
//
void M_DrawThermo(int x,int y,int thermWidth,int thermDot )
{
  int          xx;
  int           i;
  /*
   * Modification By Barry Mead to allow the Thermometer to have vastly
   * larger ranges. (the thermWidth parameter can now have a value as
   * large as 200.      Modified 1-9-2000  Originally I used it to make
   * the sensitivity range for the mouse better. It could however also
   * be used to improve the dynamic range of music and sound affect
   * volume controls for example.
   */
  int horizScaler; //Used to allow more thermo range for mouse sensitivity.
  thermWidth = (thermWidth > 200) ? 200 : thermWidth; //Clamp to 200 max
  horizScaler = (thermWidth > 23) ? (200 / thermWidth) : 8; //Dynamic range

  /* Heretic and Hexen have none of Doom's M_THERM* graphics but ship
   * their own slider set (M_SLDLT/M_SLDMD1/M_SLDMD2/M_SLDRT/M_SLDKB).
   * Drawing the missing Doom lumps logged two error lines through the
   * frontend per draw -- a 100-step sensitivity slider is over 200 such
   * draws, more than 400 log lines per displayed frame.  Build the
   * slider from the native lumps instead, using the vanilla Raven
   * layout: 8px trough cells between two end caps, with the knob riding
   * the trough (the lumps' own draw offsets do the fine alignment). */
  if (raven)
  {
    int track = x + 8;                        /* trough interior start */
    int cells = (thermWidth * horizScaler + 7) / 8;

    V_DrawNamePatch(track - 32, y, 0, "M_SLDLT", CR_DEFAULT, VPT_STRETCH);
    for (i = 0, xx = track; i < cells; i++, xx += 8)
      V_DrawNamePatch(xx, y, 0, (i & 1) ? "M_SLDMD2" : "M_SLDMD1",
                      CR_DEFAULT, VPT_STRETCH);
    V_DrawNamePatch(xx, y, 0, "M_SLDRT", CR_DEFAULT, VPT_STRETCH);

    V_DrawNamePatch(track + 4 + thermDot * horizScaler, y + 7, 0,
                    "M_SLDKB", CR_DEFAULT, VPT_STRETCH);
    return;
  }

  xx = x;
  V_DrawNamePatch(xx, y, 0, "M_THERML", CR_DEFAULT, VPT_STRETCH);
  xx += 8;
  for (i=0;i<thermWidth;i++)
    {
    V_DrawNamePatch(xx, y, 0, "M_THERMM", CR_DEFAULT, VPT_STRETCH);
    xx += horizScaler;
    }

  xx += (8 - horizScaler);  /* make the right end look even */

  V_DrawNamePatch(xx, y, 0, "M_THERMR", CR_DEFAULT, VPT_STRETCH);
  V_DrawNamePatch((x+8)+thermDot*horizScaler,y,0,"M_THERMO",CR_DEFAULT,VPT_STRETCH);
}

//
// Draw an empty cell in the thermometer
//

void M_DrawEmptyCell (menu_t* menu,int item)
{
  // CPhipps - patch drawing updated
  V_DrawNamePatch(menu->x - 10, menu->y+item*LINEHEIGHT - 1, 0,
      "M_CELL1", CR_DEFAULT, VPT_STRETCH);
}

//
// Draw a full cell in the thermometer
//

void M_DrawSelCell (menu_t* menu,int item)
{
  // CPhipps - patch drawing updated
  V_DrawNamePatch(menu->x - 10, menu->y+item*LINEHEIGHT - 1, 0,
      "M_CELL2", CR_DEFAULT, VPT_STRETCH);
}

/////////////////////////////
//
// String-drawing Routines
//

//
// Find string width from hu_font chars
//

int M_StringWidth(const char* string)
{
  int i, c, w = 0;
  size_t string_len = strlen(string);
  for (i = 0;(size_t)i < string_len; i++)
    w += (c = toupper((unsigned char)string[i]) - HU_FONTSTART) < 0 || c >= HU_FONTSIZE ?
      4 : hu_font[c].width;
  return w;
}

//
//    Find string height from hu_font chars
//

int M_StringHeight(const char* string)
{
  int i, h, height = h = hu_font[0].height;
  for (i = 0;string[i];i++)            // killough 1/31/98
    if (string[i] == '\n')
      h += height;
  return h;
}

//
//    Write a string using the hu_font
//
void M_WriteText (int x,int y, const char* string, int cm)
{
  int   w;
  const char* ch;
  int   c;
  int   cx;
  int   cy;
  int   flags;

  ch = string;
  cx = x;
  cy = y;

  flags = VPT_STRETCH;
  if (cm != CR_DEFAULT)
    flags |= VPT_TRANS;

  while(1) {
    c = *ch++;
    if (!c)
      break;
    if (c == '\n') {
      cx = x;
      cy += 12;
      continue;
    }

    c = toupper(c) - HU_FONTSTART;
    if (c < 0 || c>= HU_FONTSIZE) {
      cx += 4;
      continue;
    }

    w = hu_font[c].width;
    if (cx+w > SCREENWIDTH)
      break;
    /* Defensive skip for glyphs the font does not provide: HU_Init zeroes
     * hu_font, so an unpopulated slot has lumpnum <= 0.  Heretic's FONTA has
     * no '_' (and other high-ASCII) glyphs, so the save-name cursor would
     * otherwise call V_DrawNumPatch with lump 0 and crash decoding it as a
     * patch (mirrors the same guard in hu_lib.c). */
    if (hu_font[c].lumpnum <= 0)
    {
      cx += 4;
      continue;
    }
    // proff/nicolas 09/20/98 -- changed for hi-res
    // CPhipps - patch drawing updated
    V_DrawNumPatch(cx, cy, 0, hu_font[c].lumpnum, cm, flags);
    cx+=w;
  }
}

void M_DrawTitle(int x, int y, const char *patch, int cm,
                 const char *alttext, int altcm)
{
  int lumpnum = W_CheckNumForName(patch);

  if (lumpnum >= 0)
  {
    int flags = VPT_STRETCH;
    if (cm != CR_DEFAULT)
      flags |= VPT_TRANS;
    V_DrawNumPatch(x, y, 0, lumpnum, cm, flags);
  }
  else
  {
    // patch doesn't exist, draw some text in place of it
    M_WriteText(160-(M_StringWidth(alttext)/2),
                y+8-(M_StringHeight(alttext)/2), // assumes patch height 16
                alttext, altcm);
  }
}

/////////////////////////////
//
// Initialization Routines to take care of one-time setup
//

// phares 4/08/98:
// M_InitHelpScreen() clears the weapons from the HELP
// screen that don't exist in this version of the game.

void M_InitHelpScreen(void)
{
  setup_menu_t* src;

  /* Snapshot original m_flags so subsequent calls (other gamemodes
   * across libretro retro_load_game cycles) can re-evaluate the
   * "hide PLASMA/BFG in shareware, hide SSG outside commercial"
   * rules from the original baseline.  Without this, m_flags=S_SKIP
   * is permanent: once shareware hides PLASMA/BFG, a later commercial
   * session would still hide them. */
  static int helpstrings_flags_saved[
    sizeof(helpstrings) / sizeof(helpstrings[0])];
  static int helpstrings_flags_savedflag = 0;
  size_t i;

  if (!helpstrings_flags_savedflag) {
    for (i = 0; i < sizeof(helpstrings)/sizeof(helpstrings[0]); i++)
      helpstrings_flags_saved[i] = helpstrings[i].m_flags;
    helpstrings_flags_savedflag = 1;
  } else {
    for (i = 0; i < sizeof(helpstrings)/sizeof(helpstrings[0]); i++)
      helpstrings[i].m_flags = helpstrings_flags_saved[i];
  }

  src = helpstrings;
  while (!(src->m_flags & S_END)) {

    if ((strncmp(src->m_text,"PLASMA",6) == 0) && (gamemode == shareware))
      src->m_flags = S_SKIP; // Don't show setting or item
    if ((strncmp(src->m_text,"BFG",3) == 0) && (gamemode == shareware))
      src->m_flags = S_SKIP; // Don't show setting or item
    if ((strncmp(src->m_text,"SSG",3) == 0) && (gamemode != commercial))
      src->m_flags = S_SKIP; // Don't show setting or item
    src++;
  }
}

//
// M_Init
//
void M_Init(void)
{
  /* Snapshot fields that the gamemode-dependent block below mutates
   * destructively, so subsequent M_Init calls (e.g. on libretro
   * retro_load_game without a process restart) see a clean baseline.
   * Without this:
   *   - MainDef.numitems decrements toward zero each commercial-mode
   *     session (line "MainDef.numitems--" below);
   *   - MainDef.y drifts down 8 px each commercial-mode session
   *     ("MainDef.y += 8" below);
   *   - ResetButtonName remains "WARNB0"/"WARNA0" forever once a
   *     wad without M_BUTT1/M_BUTT2 triggers the strcpy fallback at
   *     the end of M_Init, even if a later wad has the originals.
   */
  static int  maindef_numitems_saved = -1;
  static int  maindef_y_saved        = -1;
  static int  ravendef_y_saved       = -1;
  static char resetbutton_saved[2][8];
  static int  resetbutton_savedflag  = 0;
  /* a mod's episodes and skills are not the next game's */
  static menuitem_t episodes_saved[sizeof(EpisodeMenu) / sizeof(EpisodeMenu[0])];
  static menuitem_t skills_saved[newg_end];
  static menu_t     read_saved[2];
  static menuitem_t readitem_saved;
  /* what each opens on, where the last game's may be past this one's end */
  static menu_t *const menus[] = {
    &MainDef, &RavenMainDef, &RavenFilesDef, &ReadDef1, &ReadDef2, &HelpDef,
    &EpiDef, &NewDef, &ClassDef, &LinkDef, &LoadDef, &SaveDef, &OptionsDef,
    &SoundDef, &MouseDef, &SetupDef, &KeybndDef, &WeaponDef, &StatusHUDDef,
    &AutoMapDef, &EnemyDef, &MessageDef, &ChatStrDef, &GeneralDef, &CompatDef,
    &ExtHelpDef };
  static short opens_on[sizeof(menus) / sizeof(menus[0])];
  int          m;

  for (m = 0; m < (int)(sizeof(menus) / sizeof(menus[0])); m++)
    if (maindef_numitems_saved < 0)
      opens_on[m] = menus[m]->lastOn;
    else
      menus[m]->lastOn = opens_on[m];

  if (maindef_numitems_saved < 0) {
    maindef_numitems_saved = MainDef.numitems;
    maindef_y_saved        = MainDef.y;
    ravendef_y_saved       = RavenMainDef.y;
    memcpy(episodes_saved, EpisodeMenu, sizeof(episodes_saved));
    memcpy(skills_saved, NewGameMenu, sizeof(skills_saved));
    read_saved[0]  = ReadDef1;
    read_saved[1]  = ReadDef2;
    readitem_saved = ReadMenu1[0];
  } else {
    MainDef.numitems = maindef_numitems_saved;
    MainDef.y        = maindef_y_saved;
    RavenMainDef.y   = ravendef_y_saved;
    memcpy(EpisodeMenu, episodes_saved, sizeof(episodes_saved));
    memcpy(NewGameMenu, skills_saved, sizeof(skills_saved));
    ReadDef1     = read_saved[0];
    ReadDef2     = read_saved[1];
    ReadMenu1[0] = readitem_saved;
  }
  RavenMainDef.numitems = rv_main_end;
  memcpy(MainMenu, MainMenuStock, sizeof(MainMenu));
  memcpy(RavenMainMenu, RavenMainMenuStock, sizeof(RavenMainMenu));

  if (!resetbutton_savedflag) {
    memcpy(resetbutton_saved[0], ResetButtonName[0], 8);
    memcpy(resetbutton_saved[1], ResetButtonName[1], 8);
    resetbutton_savedflag = 1;
  } else {
    memcpy(ResetButtonName[0], resetbutton_saved[0], 8);
    memcpy(ResetButtonName[1], resetbutton_saved[1], 8);
  }

  /* the game may have been closed in one of them, with an item half set */
  if (setup_active)
    M_LeaveSetup();
  setup_select = setup_gather = FALSE;
  maulobase = skullbase = fontb_base = -2;
  EpiCustom = FALSE;
  EpiDef.y  = 63;
  epi       = 0;
  memset(EpiMenuName, 0, sizeof(EpiMenuName));
  memset(EpiMenuEpi, 0, sizeof(EpiMenuEpi));
  memset(EpiMenuMap, 0, sizeof(EpiMenuMap));
  {
    int i;
    for (i = 0; i < MAX_SKILL_NAMES; i++)
    {
      free(custom_skill_names[i]);
      custom_skill_names[i] = NULL;
    }
  }

  M_InitDefaults();                // killough 11/98
  currentMenu = M_MainMenuDef();   /* Heretic/Hexen use the Raven menu */
  menuactive = mnact_inactive;
  itemOn = currentMenu->lastOn;
  whichSkull = 0;
  messageToPrint = 0;
  messageString = NULL;
  messageLastMenuActive = menuactive;
  quickSaveSlot = -1;

  // Here we could catch other version dependencies,
  //  like HELP1/2, and four episodes.

  switch(gamemode)
    {
    case commercial:
      // This is used because DOOM 2 had only one HELP
      //  page. I use CREDIT as second page now, but
      //  kept this hack for educational purposes.
      MainMenu[readthis] = MainMenu[quitdoom];
      MainDef.numitems--;
      MainDef.y += 8;
      NewDef.prevMenu = &MainDef;
      ReadDef1.routine = M_DrawReadThis1;
      ReadDef1.x = 330;
      ReadDef1.y = 165;
      ReadMenu1[0].routine = M_FinishReadThis;
      EpiDef.numitems = 0;
      break;
    case registered:
      // Episode 2 and 3 are handled,
      //  branching to an ad screen.

      // killough 2/21/98: Fix registered Doom help screen
      // killough 10/98: moved to second screen, moved up to the top
      ReadDef2.y = 15;

      // fall through
    case retail:
      // Check until which episode are there maps available
      for(EpiDef.numitems = 0; EpiDef.numitems < MAX_EPISODE_NUM; EpiDef.numitems++) {
        char mapname[9];
        sprintf(mapname, "E%uM1", EpiDef.numitems + 1);
        if (W_CheckNumForName(mapname) == -1) {
           break;
        }
      }
      break;
    case shareware:
      // Shareware version should only have 3 entries
      EpiDef.numitems = 3;
      break;
    default:
      break;
    }

  link_sel_mode     = LINK_MODE_COOP;
  link_sel_skill    = sk_medium;
  link_sel_level    = 0;
  link_sel_monsters = 1;
  /* the class row is Hexen's */
  memcpy(LinkMenu, LinkMenuStock, sizeof(LinkMenu));
  LinkDef.numitems = link_end;
  if (!hexen)
  {
    LinkMenu[link_class] = LinkMenu[link_start];
    LinkDef.numitems     = link_end - 1;
  }
  LinkDef.lastOn    = LinkDef.numitems - 1;

  /* Link Play goes in under New Game, on a frontend that hosts a link bus. */
  if (D_LinkAvailable())
  {
    menu_t *def      = M_MainMenuDef();
    menuitem_t *item = def->menuitems;
    menuitem_t entry = item[raven ? rv_main_end : main_end];
    int i;
    for (i = def->numitems; i > 1; i--)
      item[i] = item[i - 1];
    item[1] = entry;
    def->numitems++;
    if (!raven)
      def->y -= 8;
    LinkDef.prevMenu = def;
    /* the big font's labels are wider */
    LinkDef.x = raven ? 34 : 76;
    LinkDef.y = hexen ? 40 : raven ? 56 : 52;
  }

  /* Back-navigation: the shared menu_t structs name Doom's menus as their
   * previous menu, so backing out of Options (and the other screens) under
   * Heretic/Hexen landed on Doom's main menu -- five Doom items rendered in
   * the Raven font, missing the "game files" entry.  Point the previous-menu
   * links at the Raven menus instead: Load and Save are entered through the
   * Game Files submenu, so they back out to it; the skill menu backs out to
   * the class menu under Hexen (the commercial-mode block above just pointed
   * it at Doom's MainDef, since Hexen identifies as commercial) and to the
   * episode menu under Heretic.  The non-Raven branch restores the Doom
   * wiring so a Doom session after a Raven one in the same process (libretro
   * content reload) is not left with Raven links. */
  if (raven)
  {
    OptionsDef.prevMenu = &RavenMainDef;
    EpiDef.prevMenu     = &RavenMainDef;
    ReadDef1.prevMenu   = &RavenMainDef;
    ClassDef.prevMenu   = &RavenMainDef;
    LoadDef.prevMenu    = &RavenFilesDef;
    SaveDef.prevMenu    = &RavenFilesDef;
    NewDef.prevMenu     = hexen ? &ClassDef : &EpiDef;
  }
  else
  {
    OptionsDef.prevMenu = &MainDef;
    EpiDef.prevMenu     = &MainDef;
    ReadDef1.prevMenu   = &MainDef;
    ClassDef.prevMenu   = &MainDef;
    LoadDef.prevMenu    = &MainDef;
    SaveDef.prevMenu    = &MainDef;
    /* The commercial case above owns NewDef.prevMenu (Doom II has no
     * episode menu); restore the episode link only when it did not. */
    if (gamemode != commercial)
      NewDef.prevMenu = &EpiDef;
  }

  /* Heretic's menus reuse Doom's menuitem tables, whose patch lumps
   * (M_EPI1.., M_JKILL..) and English alttext ("Episode 1", "Ultra-
   * Violence.") do not belong to Heretic.  The lumps are absent from
   * HERETIC.WAD, so M_Drawer falls back to drawing the Doom alttext
   * through the big FONTB font -- showing "episode 1" and the Doom
   * skill names.  Substitute the real Heretic episode and skill names,
   * matching vanilla Heretic.  E6 (the SoSR "Fate's Path" deathmatch
   * set) is kept selectable with its widely-used name; any further
   * episodes detected (e.g. via add-on wads) keep a lowercase
   * "episode N" label so they render sanely in FONTB rather than the
   * Doom-style capitalised alttext. */
  if (heretic)
    {
      static const char *const heretic_episodes[] =
        {
          "city of the damned",
          "hell's maw",
          "the dome of d'sparil",
          "the ossuary",
          "the stagnant demesne",
          "fate's path"
        };
      static char heretic_epi_fallback[MAX_EPISODE_NUM][16];
      static const char *const heretic_skills[] =
        {
          "thou needeth a wet-nurse",
          "yellowbellies-r-us",
          "bringest them oneth",
          "thou art a smite-meister",
          "black plague possesses thee"
        };
      const int num_named = (int)(sizeof(heretic_episodes) /
                                  sizeof(heretic_episodes[0]));
      int i;

      for (i = 0; i < EpiDef.numitems; i++)
        {
          if (i < num_named)
            EpisodeMenu[i].alttext = (char *)heretic_episodes[i];
          else if (i < MAX_EPISODE_NUM)
            {
              snprintf(heretic_epi_fallback[i],
                       sizeof(heretic_epi_fallback[i]), "episode %d", i + 1);
              EpisodeMenu[i].alttext = heretic_epi_fallback[i];
            }
        }

      for (i = 0; i < newg_end && i < 5; i++)
        NewGameMenu[i].alttext = (char *)heretic_skills[i];
    }

  M_InitHelpScreen();   // init the help screen       // phares 4/08/98
  M_InitExtendedHelp(); // init extended help screens // phares 3/30/98

  M_ChangeDemoSmoothTurns();
  M_ChangeFramerate();
  M_ChangeMouseLook();
  M_ChangeMaxViewPitch();

  // Check if M_BUTT1 / M_BUTT2 exists, use fallback otherwise
  if ( W_CheckNumForName(ResetButtonName[0]) == -1 ||  W_CheckNumForName(ResetButtonName[1]) == -1 )
  {
    strcpy(ResetButtonName[0], "WARNB0");
    strcpy(ResetButtonName[1], "WARNA0");
  }
}

//
// End of General Routines
//
/////////////////////////////////////////////////////////////////////////////
