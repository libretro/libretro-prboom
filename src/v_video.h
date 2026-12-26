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
 *  Gamma correction LUT.
 *  Color range translation support
 *  Functions to draw patches (by post) directly to screen.
 *  Functions to blit a block to the screen.
 *
 *-----------------------------------------------------------------------------*/

#ifndef __V_VIDEO__
#define __V_VIDEO__

#include "doomtype.h"
#include "doomdef.h"
// Needed because we are refering to patches.
#include "r_data.h"

//
// VIDEO
//

#define CENTERY     (100) // SCREENHEIGHT/2 = 200/2 = 100

// Screen 0 is the screen updated by I_Update screen.
// Screen 1 is an extra buffer.

typedef struct {
  uint8_t *data;       // pointer to the screen content
  dbool   not_on_heap; // if set, no malloc or free is preformed and
                       // data never set to NULL. Used i.e. with SDL doublebuffer.
  int height;          // the height of the surface, used when mallocing
} screeninfo_t;

#define NUM_SCREENS 6
extern screeninfo_t screens[NUM_SCREENS];
extern int          usegamma;

// symbolic indices into color translation table pointer array
typedef enum
{
  CR_BRICK,   //0
  CR_TAN,     //1
  CR_GRAY,    //2
  CR_GREEN,   //3
  CR_BROWN,   //4
  CR_GOLD,    //5
  CR_RED,     //6
  CR_BLUE,    //7
  CR_ORANGE,  //8
  CR_YELLOW,  //9
  CR_BLUE2,   //10 // proff
  CR_LIGHT,   //11
  CR_LIMIT    //12 //jff 2/27/98 added for range check
} crange_idx_e;
//jff 1/16/98 end palette color range additions

#define CR_DEFAULT CR_RED   /* default value for out of range colors */

// Varying bit-depth support -POPE
//
// For bilinear filtering, each palette color is pre-weighted and put in a
// table for fast blending operations. These macros decide how many weights
// to create for each color. The lower the number, the lower the blend
// accuracy, which can produce very bad artifacts in texture filtering.
#define VID_NUMCOLORWEIGHTS 64
#define VID_COLORWEIGHTMASK (VID_NUMCOLORWEIGHTS-1)
#define VID_COLORWEIGHTBITS 6

// Palettes for converting from 8 bit color to 16 and 32 bit. Also
// contains the weighted versions of each palette color for filtering
// operations
extern uint16_t *V_Palette16;
/* key what is made from the palette on this, not on its address */
extern unsigned V_PaletteSerial;
/* Truecolor palette, same [colour*64 + weight] layout with the active
 * 32-bit format's native channel width.  NULL unless VID_TRUECOLOR. */
extern uint32_t *V_PaletteTC;

#define VID_PAL16(color, weight) V_Palette16[ (color)*VID_NUMCOLORWEIGHTS + (weight) ]
#define VID_PALTC(color, weight) V_PaletteTC[ (color)*VID_NUMCOLORWEIGHTS + (weight) ]

//jff 4/24/98 loads color translation lumps
void V_InitColorTranslation(void);

// Allocates buffer screens, call before R_Init.
void V_Init (void);

// V_CopyRect
extern void V_CopyRect(int srcx,  int srcy,  int srcscrn,
                             int width, int height,
                             int destx, int desty, int destscrn,
                             enum patch_translation_e flags);

void V_FillRect(int x, int y, int width, int height, uint8_t colour);

// CPhipps - patch drawing
// Consolidated into the 3 really useful functions:

// V_DrawNumPatch - Draws the patch from lump num
extern void V_DrawNumPatch(int x, int y, int scrn,
                                 int lump, int cm,
                                 enum patch_translation_e flags);

// V_DrawNamePatch - Draws the patch from lump "name"
#define V_DrawNamePatch(x,y,s,n,t,f) V_DrawNumPatch(x,y,s,W_GetNumForName(n),t,f)

/* fullscreen page draw: centers wide offset-less patches (issue #195) */
extern void V_DrawNumPatchFS(int x, int y, int scrn,
                             int lump, int cm, enum patch_translation_e flags);
#define V_DrawNamePatchFS(x,y,s,n,t,f) V_DrawNumPatchFS(x,y,s,W_GetNumForName(n),t,f)

/* Draws a static full-screen art lump stretched to the whole surface,
 * caching the rendered result (see v_video.c).  For finale / help art
 * screens that redraw the same lump every frame. */
extern void V_DrawNumPatchFullScreenCached(int scrn, int lump, int cm);
#define V_DrawNamePatchFullScreenCached(s,n,cm) \
  V_DrawNumPatchFullScreenCached(s, W_GetNumForName(n), cm)

/* Draw a full-screen art lump from its retained native-colour image when one
 * exists (full-colour title/menu/intermission backdrops); returns 1 on success
 * or 0 when there is no native copy and the caller should use the indexed
 * patch path instead. */
int V_DrawRGBAFullScreen(int scrn, int lump);

/* cph -
 * Functions to return width & height of a patch.
 * Doesn't really belong here, but is often used in conjunction with
 * this code.
 */
#define V_NamePatchWidth(name) R_NumPatchWidth(W_GetNumForName(name))
#define V_NamePatchHeight(name) R_NumPatchHeight(W_GetNumForName(name))

/* cphipps 10/99: function to tile a flat over the screen */
extern void V_DrawBackground(const char* flatname, int scrn);
void V_DrawRawScreen(const char *lump_name);
void V_SetRawPalette(const char *lump_name);
void V_RestorePalette(void);
void V_DrawRawScreenSection(const char *lump_name, int src_row,
                            int dst_row, int num_rows);

void V_DestroyTrueColorPalette(void);
void V_UpdateTrueColorPalette(void);
// CPhipps - function to set the palette to palette number pal.
void V_SetPalette(int pal);
void V_SetPaletteBlend(int pal1, int pal2, fixed_t t); /* frame-rate flash fades */
void V_PaletteRefresh(void);   /* the palette in force, set again */

// CPhipps - function to plot a pixel

// V_PlotPixel
extern void V_PlotPixel(int,int,int,uint8_t);

/* Rows of screen 0 written since the hardware renderers last looked: they
 * re-upload those and no others.  A writer that goes around the V_
 * functions calls V_MarkAll. */
extern unsigned char v_row_marks[];

/* What a pixel of the software screen holds where the hardware renderers
 * are to show the scene.  With one of them on no palette has a colour that
 * is the same: a screen's black would be a hole. */
#define V_KEY16 0x0020u
#define V_KEY32 0x00010203u
void V_MarkRows(int y0, int y1);
void V_MarkAll(void);

/* The rows marked since V_WatchRows: none when from is past to. */
extern int v_rows_from, v_rows_to;
void V_WatchRows(void);

/* Between these nothing is drawn: V_DrawNumPatch, V_FillRect and V_CopyRect
 * add what they were asked for to a sum, which says whether a drawer would
 * draw what it drew the last time.  A drawer that is asked this way must
 * leave everything as it was. */
extern dbool v_tallying;
void V_TallyStart(void);
void V_TallyAdd(int a, int b, int c, int d);
uint64_t V_TallyEnd(void);

/* With a hardware renderer on, a frame that is not plain play - a menu,
 * the automap, a title - writes down what it asks of the V_ functions, and
 * V_ListEnd draws it if that is not what the screen was last drawn from.
 * One that writes to screens[0] itself calls V_MarkAll first: what is on
 * the list is then drawn, and the rest of the frame as it comes.  Pictures
 * drawn into memory of their own are drawn between V_ListAside(TRUE) and
 * (FALSE), and come to the screen with V_DrawKept, with a new number each
 * time they are made. */
#ifdef HAVE_HW_RENDER
enum { V_LIST_OFF, V_LIST_ON, V_LIST_ASIDE, V_LIST_PLAY, V_LIST_THROUGH };
extern int v_list_mode;
extern int v_listed;          /* the frame was: the rows it wrote are marked */
extern unsigned v_list_frames, v_list_held;
void V_ListBegin(void);
void V_ListEnd(int own);         /* the rows from own on are drawn on by others as well */
void V_ListFlush(void);
void V_ListForget(void);
void V_ListAside(dbool on);
/* What is drawn between these is drawn at once, on rows that nothing on the
 * list is on. */
void V_ListThrough(dbool on);
/* A drawer of someone else's, and up to 7 numbers for it: 1 when it is on
 * the list, to be called from there, where this says 0. */
typedef void (*v_drawer_t)(const int *arg);
int  V_ListCall(v_drawer_t drawer, const int *arg, int n);
int  V_ListKey(int w, int h);  /* the upper left of the screen shows the scene */
#else
#define V_ListBegin() ((void)0)
#define V_ListEnd(own) ((void)(own))
#define V_ListFlush() ((void)0)
#define V_ListForget() ((void)0)
#define V_ListAside(on) ((void)0)
#define V_ListThrough(on) ((void)0)
#define V_ListCall(drawer, arg, n) 0
typedef void (*v_drawer_t)(const int *arg);
#define V_ListKey(w, h) 0
#endif
void V_DrawKept(const void *picture, unsigned serial);

typedef struct
{
  int x, y;
} fpoint_t;

typedef struct
{
  fpoint_t a, b;
} fline_t;

void V_DrawLine(fline_t* fl, int color);
void V_DrawBox(fline_t* fl, int color);

void V_AllocScreen(screeninfo_t *scrn);
void V_AllocScreens();
void V_FreeScreen(screeninfo_t *scrn);
void V_FreeScreens();

#endif
