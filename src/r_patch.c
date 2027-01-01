/* Emacs style mode select   -*- C++ -*-
 *-----------------------------------------------------------------------------
 *
 *
 *  PrBoom: a Doom port merged with LxDoom and LSDLDoom
 *  based on BOOM, a modified and improved DOOM engine
 *  Copyright (C) 1999 by
 *  id Software, Chi Hoang, Lee Killough, Jim Flynn, Rand Phares, Ty Halderman
 *  Copyright (C) 1999-2002 by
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
 *-----------------------------------------------------------------------------*/

#include "z_zone.h"
#include "doomstat.h"
#include "w_wad.h"
#include "r_main.h"
#include "r_sky.h"
#include "r_bsp.h"
#include "r_things.h"
#include "p_tick.h"
#include "i_system.h"
#include "r_draw.h"
#include "lprintf.h"
#include "r_patch.h"

// posts are runs of non masked source pixels
typedef struct
{
  uint8_t topdelta; // -1 is the last post in a column
  uint8_t length;   // length data bytes follows
} post_t;

// column_t is a list of 0 or more post_t, (byte)-1 terminated
typedef post_t column_t;

//
// Patches.
// A patch holds one or more columns.
// Patches are used for sprites and all masked pictures,
// and we compose textures from the TEXTURE1/2 lists
// of patches.
//

typedef struct
{
  short width, height;  // bounding box size
  short leftoffset;     // pixels to the left of origin
  short topoffset;      // pixels below the origin
  int columnofs[8];     // only [width] used
} patch_t;

//---------------------------------------------------------------------------
// Re-engineered patch support
//---------------------------------------------------------------------------
static rpatch_t *patches = 0;

static rpatch_t *texture_composites = 0;

//---------------------------------------------------------------------------
void R_InitPatches(void) {
  if (!patches)
  {
    patches = (rpatch_t*)malloc(numlumps * sizeof(rpatch_t));
    // clear out new patches to signal they're uninitialized
    memset(patches, 0, sizeof(rpatch_t)*numlumps);
  }
  if (!texture_composites)
  {
    texture_composites = (rpatch_t*)malloc(numtextures * sizeof(rpatch_t));
    // clear out new patches to signal they're uninitialized
    memset(texture_composites, 0, sizeof(rpatch_t)*numtextures);
  }
}

//---------------------------------------------------------------------------
void R_FlushAllPatches(void) {
  int i;

  if (patches)
  {
    for (i=0; i < numlumps; i++)
    {
      if (patches[i].locks > 0)
        I_Error("R_FlushAllPatches: patch number %i still locked",i);
      if (patches[i].data)
        Z_Free(patches[i].data);
    }
    free(patches);
    patches = NULL;
  }
  if (texture_composites)
  {
    for (i=0; i<numtextures; i++)
      if (texture_composites[i].data)
        Z_Free(texture_composites[i].data);
    free(texture_composites);
    texture_composites = NULL;
  }
}

//---------------------------------------------------------------------------
int R_NumPatchWidth(int lump)
{
  const rpatch_t *patch = R_CachePatchNum(lump);
  int width = patch->width;
  R_UnlockPatchNum(lump);
  return width;
}

//---------------------------------------------------------------------------
int R_NumPatchHeight(int lump)
{
  const rpatch_t *patch = R_CachePatchNum(lump);
  int height = patch->height;
  R_UnlockPatchNum(lump);
  return height;
}

//---------------------------------------------------------------------------
int R_NumPatchLeftOffset(int lump)
{
  const rpatch_t *patch = R_CachePatchNum(lump);
  int leftoffset = patch->leftoffset;
  R_UnlockPatchNum(lump);
  return leftoffset;
}

/* A picture's columns are found by offsets in it and end with a byte of
 * 255, and nothing else says where they stop: in one that was cut off, or is
 * no picture, all that reads them would go on past the lump.  Such a one is
 * made anew of the posts that are whole.  What is none at all is a single
 * empty pixel.
 */
#define PATCH_HEAD(w)  (8 + (size_t)(w) * 4)

static const union { unsigned char byte[16]; int align; } empty_patch =
  { { 1, 0, 1, 0, 0, 0, 0, 0, 12, 0, 0, 0, 0xff, 0xff, 0xff, 0xff } };

/* The bytes of whole posts at the offset, without the end byte; ended says
 * whether that is there. */
static size_t postBytes(const uint8_t *data, size_t len, int ofs, int *ended)
{
  size_t at = (size_t)ofs;

  *ended = 0;
  if (ofs < 0 || at >= len)
    return 0;
  while (at < len && data[at] != 0xff)
  {
    if (at + 3 > len || at + 3 + data[at + 1] > len)
      return at - ofs;
    at += (size_t)data[at + 1] + 4;
  }
  *ended = at < len;
  return at - ofs;
}

static const patch_t *getPatch(int lump, patch_t **made)
{
  const patch_t *patch = (const patch_t *)W_CacheLumpNum(lump);
  const uint8_t *data  = (const uint8_t *)patch;
  size_t         len   = W_LumpLength(lump);
  size_t         need, at;
  int            x, w, h, whole = 1, ended;

  *made = NULL;
  w = len < 8 ? 0 : SHORT(patch->width);
  h = len < 8 ? 0 : SHORT(patch->height);
  if (w < 1 || h < 1 || w > MAX_PATCH_SIDE || h > MAX_PATCH_SIDE)
  {
    lprintf(LO_WARN, "getPatch: %.8s is not a picture\n", lumpinfo[lump].name);
    return (const patch_t *)empty_patch.byte;
  }

  need = PATCH_HEAD(w);
  for (x = 0; x < w; x++)
  {
    size_t bytes = 0;
    ended = 0;
    if (PATCH_HEAD(x + 1) <= len)
      bytes = postBytes(data, len, LONG(patch->columnofs[x]), &ended);
    whole &= ended;
    need  += bytes + 2;     /* the end byte, and the pad of a last post */
  }
  if (whole)
    return patch;

  lprintf(LO_WARN, "getPatch: %.8s is not whole\n", lumpinfo[lump].name);
  *made = (patch_t *)malloc(need);
  if (!*made)
    return (const patch_t *)empty_patch.byte;
  memcpy(*made, patch, 8);
  at = PATCH_HEAD(w);
  for (x = 0; x < w; x++)
  {
    size_t bytes = 0;
    int    ofs   = 0;
    if (PATCH_HEAD(x + 1) <= len)
    {
      ofs   = LONG(patch->columnofs[x]);
      bytes = postBytes(data, len, ofs, &ended);
    }
    (*made)->columnofs[x] = LONG((int)at);
    if (bytes)
    {
      /* the pad byte of the last post may be the one that is missing */
      size_t there = len - (size_t)ofs;
      memcpy((uint8_t *)*made + at, data + ofs, bytes < there ? bytes : there);
    }
    at += bytes;
    ((uint8_t *)*made)[at++] = 0xff;
  }
  return *made;
}

static void donePatch(int lump, patch_t *made)
{
  free(made);
  W_DoneLumpNum(lump);
}

/* A picture as a hardware renderer has it, straight from the lump: a pair of
 * bytes a texel (hw_tex.c), 0 where there is none.  room() gives the place
 * for them, once it is known how many there are; pair[] has what each palette
 * number becomes. */
int R_DecodePatch(int lump, rpatch_t *info, uint16_t *(*room)(unsigned texels),
                  const uint16_t *pair)
{
  patch_t       *made;
  const patch_t *patch = getPatch(lump, &made);
  const int      w = SHORT(patch->width), h = SHORT(patch->height);
  uint16_t      *out;
  int            x;

  info->width      = w;
  info->height     = h;
  info->leftoffset = SHORT(patch->leftoffset);
  info->topoffset  = SHORT(patch->topoffset);
  out = room((unsigned)w * (unsigned)h);
  if (out)
  {
    memset(out, 0, (size_t)w * h * sizeof(*out));
    for (x = 0; x < w; x++)
    {
      const column_t *column = (const column_t *)((const uint8_t *)patch + LONG(patch->columnofs[x]));
      int             top    = -1;
      for (; column->topdelta != 0xff;
           column = (const column_t *)((const uint8_t *)column + column->length + 4))
      {
        const uint8_t *in = (const uint8_t *)column + 3;
        uint16_t      *to;
        int            n = column->length;
        /* a tall patch's posts go on from one another */
        top = column->topdelta <= top ? top + column->topdelta : column->topdelta;
        if (top >= h)
          continue;
        if (n > h - top)
          n = h - top;
        for (to = out + (size_t)top * w + x; n > 0; n--, to += w)
          *to = pair[*in++];
      }
    }
  }
  donePatch(lump, made);
  return out != NULL;
}

//---------------------------------------------------------------------------
static int getPatchIsNotTileable(const patch_t *patch) {
  int x=0, numPosts, lastColumnDelta = 0;
  const column_t *column;
  int cornerCount = 0;
  int hasAHole = 0;

  for (x=0; x<SHORT(patch->width); x++) {
    column = (const column_t *)((const uint8_t *)patch + LONG(patch->columnofs[x]));
    if (!x) lastColumnDelta = column->topdelta;
    else if (lastColumnDelta != column->topdelta) hasAHole = 1;

    numPosts = 0;
    while (column->topdelta != 0xff) {
      // check to see if a corner pixel filled
      if (x == 0 && column->topdelta == 0) cornerCount++;
      else if (x == 0 && column->topdelta + column->length >= SHORT(patch->height)) cornerCount++;
      else if (x == SHORT(patch->width)-1 && column->topdelta == 0) cornerCount++;
      else if (x == SHORT(patch->width)-1 && column->topdelta + column->length >= SHORT(patch->height)) cornerCount++;

      if (numPosts++) hasAHole = 1;
      column = (const column_t *)((const uint8_t *)column + column->length + 4);
    }
  }

  if (cornerCount == 4) return 0;
  return hasAHole;
}

//---------------------------------------------------------------------------
static int getIsSolidAtSpot(const column_t *column, int spot) {
  if (!column) return 0;
  while (column->topdelta != 0xff) {
    if (spot < column->topdelta) return 0;
    if ((spot >= column->topdelta) && (spot <= column->topdelta + column->length)) return 1;
    column = (const column_t*)((const uint8_t*)column + 3 + column->length + 1);
  }
  return 0;
}

//---------------------------------------------------------------------------
// Used to determine whether a column edge (top or bottom) should slope
// up or down for smoothed masked edges - POPE
//---------------------------------------------------------------------------
static int getColumnEdgeSlope(const column_t *prevcolumn, const column_t *nextcolumn, int spot) {
  int holeToLeft = !getIsSolidAtSpot(prevcolumn, spot);
  int holeToRight = !getIsSolidAtSpot(nextcolumn, spot);

  if (holeToLeft && !holeToRight) return 1;
  if (!holeToLeft && holeToRight) return -1;
  return 0;
}

//---------------------------------------------------------------------------
static void createPatch(int id) {
  rpatch_t *patch;
  const int patchNum = id;
  patch_t *made;
  const patch_t *oldPatch = getPatch(patchNum, &made);
  const column_t *oldColumn, *oldPrevColumn, *oldNextColumn;
  int x, y;
  int pixelDataSize;
  int columnsDataSize;
  int postsDataSize;
  int dataSize;
  int *numPostsInColumn;
  int numPostsTotal;
  const unsigned char *oldColumnPixelData;
  int numPostsUsedSoFar;
  int edgeSlope;

  patch = &patches[id];
  // proff - 2003-02-16 What about endianess?
  patch->width = SHORT(oldPatch->width);
  patch->height = SHORT(oldPatch->height);
  patch->leftoffset = SHORT(oldPatch->leftoffset);
  patch->topoffset = SHORT(oldPatch->topoffset);
  patch->isNotTileable = getPatchIsNotTileable(oldPatch);

  // work out how much memory we need to allocate for this patch's data
  pixelDataSize = (patch->width * patch->height + 4) & ~3;
  columnsDataSize = sizeof(rcolumn_t) * patch->width;

  // count the number of posts in each column
  numPostsInColumn = (int*)malloc(sizeof(int) * patch->width);
  numPostsTotal = 0;

  for (x=0; x<patch->width; x++) {
    oldColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[x]));
    numPostsInColumn[x] = 0;
    while (oldColumn->topdelta != 0xff) {
      numPostsInColumn[x]++;
      numPostsTotal++;
      oldColumn = (const column_t *)((const uint8_t *)oldColumn + oldColumn->length + 4);
    }
  }

  postsDataSize = numPostsTotal * sizeof(rpost_t);

  // allocate our data chunk
  /* The pixel region carries one extra column's worth of 0xff padding:
   * masked drawing rebases texturemid per post (source = pixels +
   * topdelta), and a sloped-edge or rounding overshoot of one sub-texel
   * above the post start wraps through the texheight modulo to the
   * texture's bottom row, i.e. a read at pixels[col*height + topdelta +
   * height-1].  For the last column with topdelta > 0 that lands past
   * the pixel region, in the rcolumn_t array, whose pointer bytes vary
   * per process -- the rendered pixel then differs from run to run.
   * The padding keeps that read inside deterministic 0xff bytes. */
  /* The rcolumn_t/rpost_t arrays hold pointers and need 8-byte alignment,
   * but they were carved at pixels + pixelDataSize + height: pixelDataSize
   * is only 4-aligned and the trailing padding column's height is
   * arbitrary, so for most patch heights the structs landed on odd
   * addresses (UBSan: misaligned member access; x86 tolerated it, strict
   * targets fault).  Round the carve offset up to 8; the pixel region and
   * its padding column keep their exact size, only the gap grows. */
  dataSize = ((pixelDataSize + patch->height + 7) & ~7)
             + columnsDataSize + postsDataSize;
  /* Pass &patch->data as the user back-pointer so that when this
   * PU_CACHE block is auto-purged (Z_Malloc's cache-purge under
   * memory pressure, or an explicit Z_FreeTags(PU_CACHE)), the
   * patch->data slot in `patches[]` is NULLed.  Otherwise the next
   * R_CachePatchNum sees a non-NULL but freed patch->data, skips
   * the re-create branch, and returns a patchnum whose pixels /
   * columns / posts pointers point into freed memory.  Use-after-
   * free, fires routinely under MEMORY_LOW (16MB cap, frequent
   * cache purges).
   *
   * The deinit-time concern (Z_Close walks PU_STATIC before
   * PU_CACHE; if patches[] were freed first, this Z_Free would
   * write into freed memory) is handled by R_FlushAllPatches in
   * D_DoomDeinit: it explicitly Z_Free's every patches[i].data
   * BEFORE freeing patches[].  The Z_Free's back-pointer write to
   * &patches[i].data is safe because patches[] is still alive
   * throughout R_FlushAllPatches's loop.  By the time Z_Close
   * runs, no patches.data blocks remain. */
  /* Eight bytes of 0xff lead padding before the pixels: the filtered
   * drawers index source[frac>>16] on the signed frac, which reaches
   * -1 on a column's first rows when the half-texel centering pushes
   * frac below zero.  For every column but the first that lands on
   * the previous column's last byte; for column 0 it landed on the
   * allocation header's padding -- an uninitialised byte, so the
   * blended output depended on the allocator.  Eight bytes (not one)
   * keep the rcolumn_t/rpost_t arrays after the pixels aligned.
   * Companion to the trailing padding column below. */
  dataSize += 8;
  patch->data = (unsigned char*)Z_Malloc(dataSize, PU_CACHE,
                                         (void **)&patch->data);
  memset(patch->data, 0, dataSize);
  memset(patch->data, 0xff, 8);

  // set out pixel, column, and post pointers into our data array
  patch->pixels = patch->data + 8;
  patch->columns = (rcolumn_t*)((unsigned char*)patch->pixels
                  + ((pixelDataSize + patch->height + 7) & ~7));
  patch->posts = (rpost_t*)((unsigned char*)patch->columns + columnsDataSize);

  memset(patch->pixels, 0xff, (patch->width*patch->height + patch->height));

  // fill in the pixels, posts, and columns
  numPostsUsedSoFar = 0;
  for (x=0; x<patch->width; x++) {
    int top = -1;

    oldColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[x]));

    if (patch->isNotTileable) {
      // non-tiling
      if (x == 0) oldPrevColumn = 0;
      else oldPrevColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[x-1]));
      if (x == patch->width-1) oldNextColumn = 0;
      else oldNextColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[x+1]));
    }
    else {
      // tiling
      int prevColumnIndex = x-1;
      int nextColumnIndex = x+1;
      while (prevColumnIndex < 0) prevColumnIndex += patch->width;
      while (nextColumnIndex >= patch->width) nextColumnIndex -= patch->width;
      oldPrevColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[prevColumnIndex]));
      oldNextColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[nextColumnIndex]));
    }

    // setup the column's data
    patch->columns[x].pixels = patch->pixels + (x*patch->height) + 0;
    patch->columns[x].numPosts = numPostsInColumn[x];
    patch->columns[x].posts = patch->posts + numPostsUsedSoFar;

    while (oldColumn->topdelta != 0xff) {

      //e6y: support for DeePsea's true tall patches
      if (oldColumn->topdelta <= top)
      {
        top += oldColumn->topdelta;
      }
      else
      {
        top = oldColumn->topdelta;
      }

      // set up the post's data
      patch->posts[numPostsUsedSoFar].topdelta = top;
      patch->posts[numPostsUsedSoFar].length = oldColumn->length;
      patch->posts[numPostsUsedSoFar].slope = 0;

      edgeSlope = getColumnEdgeSlope(oldPrevColumn, oldNextColumn, top);
      if (edgeSlope == 1) patch->posts[numPostsUsedSoFar].slope |= RDRAW_EDGESLOPE_TOP_UP;
      else if (edgeSlope == -1) patch->posts[numPostsUsedSoFar].slope |= RDRAW_EDGESLOPE_TOP_DOWN;

      edgeSlope = getColumnEdgeSlope(oldPrevColumn, oldNextColumn, top+oldColumn->length);
      if (edgeSlope == 1) patch->posts[numPostsUsedSoFar].slope |= RDRAW_EDGESLOPE_BOT_UP;
      else if (edgeSlope == -1) patch->posts[numPostsUsedSoFar].slope |= RDRAW_EDGESLOPE_BOT_DOWN;

      // fill in the post's pixels
      oldColumnPixelData = (const uint8_t *)oldColumn + 3;
      {
        /* DeePsea tall patches accumulate topdelta, so a post's top (and a
         * deliberately overlong or malformed post's length) can run past the
         * patch height.  Each column owns exactly patch->height pixel slots, so
         * writing top+y >= height spills into the next column's pixels and
         * renders as torn vertical garbage (e.g. ZDCMP2's CRIP seaweed sprite,
         * which the map author flagged as not displaying in software mode).
         * Clamp the copy to the column. */
        int copylen = oldColumn->length;
        if (top >= patch->height)
          copylen = 0;
        else if (top + copylen > patch->height)
          copylen = patch->height - top;
        for (y=0; y<copylen; y++) {
          patch->pixels[x * patch->height + top + y] = oldColumnPixelData[y];
        }
      }

      oldColumn = (const column_t *)((const uint8_t *)oldColumn + oldColumn->length + 4);
      numPostsUsedSoFar++;
    }
  }

  if (1 || patch->isNotTileable) {
    const rcolumn_t *column, *prevColumn;

    // copy the patch image down and to the right where there are
    // holes to eliminate the black halo from bilinear filtering
    for (x=0; x<patch->width; x++) {
      //oldColumn = (const column_t *)((const uint8_t *)oldPatch + oldPatch->columnofs[x]);

      column = R_GetPatchColumnClamped(patch, x);
      prevColumn = R_GetPatchColumnClamped(patch, x-1);

      if (column->pixels[0] == 0xff) {
        // force the first pixel (which is a hole), to use
        // the color from the next solid spot in the column
        for (y=0; y<patch->height; y++) {
          if (column->pixels[y] != 0xff) {
            column->pixels[0] = column->pixels[y];
            break;
          }
        }
      }

      // copy from above or to the left
      for (y=1; y<patch->height; y++) {
        //if (getIsSolidAtSpot(oldColumn, y)) continue;
        if (column->pixels[y] != 0xff) continue;

        // this pixel is a hole

        if (x && prevColumn->pixels[y-1] != 0xff) {
          // copy the color from the left
          column->pixels[y] = prevColumn->pixels[y];
        }
        else {
          // copy the color from above
          column->pixels[y] = column->pixels[y-1];
        }
      }
    }

    // verify that the patch truly is non-rectangular since
    // this determines tiling later on
  }

  donePatch(patchNum, made);
  free(numPostsInColumn);
}

typedef struct {
  unsigned int patches;
  unsigned int posts;
  unsigned int posts_used;
} count_t;

static void switchPosts(rpost_t *post1, rpost_t *post2) {
  rpost_t dummy;

  dummy.topdelta = post1->topdelta;
  dummy.length = post1->length;
  dummy.slope = post1->slope;
  post1->topdelta = post2->topdelta;
  post1->length = post2->length;
  post1->slope = post2->slope;
  post2->topdelta = dummy.topdelta;
  post2->length = dummy.length;
  post2->slope = dummy.slope;
}

static void removePostFromColumn(rcolumn_t *column, int post) {
  int i;
  if (post < column->numPosts)
    for (i=post; i<(column->numPosts-1); i++) {
      rpost_t *post1 = &column->posts[i];
      rpost_t *post2 = &column->posts[i+1];
      post1->topdelta = post2->topdelta;
      post1->length = post2->length;
      post1->slope = post2->slope;
    }
  column->numPosts--;
}

//---------------------------------------------------------------------------
/* A texture whose single "patch" is a raw flat lump (R_InitTextures
 * appends these for ZDoom-style flats-on-walls).  Flats carry no patch
 * structure to replicate vanilla column bugs from: build the composite
 * directly as 64 full-height columns of one post each, transposing the
 * row-major flat into column-major pixels. */
static void createFlatCompositePatch(rpatch_t *composite_patch,
                                     const texture_t *texture)
{
  int x, y;
  int pixelDataSize, columnsDataSize, postsDataSize, dataSize;
  const uint8_t *flat;
  int lump = texture->patches[0].patch;

  composite_patch->width = texture->width;
  composite_patch->height = texture->height;
  composite_patch->leftoffset = 0;
  composite_patch->topoffset = 0;
  composite_patch->isNotTileable = 0;

  pixelDataSize = (composite_patch->width * composite_patch->height + 4) & ~3;
  columnsDataSize = sizeof(rcolumn_t) * composite_patch->width;
  postsDataSize = composite_patch->width * sizeof(rpost_t);

  /* same layout as the patch-built composite: eight bytes of 0xff lead
   * padding for the filtered drawers' frac==-1 reads, and a trailing
   * padding column for post-relative bottom-row wraps */
  /* columns offset rounded to 8 for rcolumn_t alignment; see createPatch */
  dataSize = 8 + ((pixelDataSize + composite_patch->height + 7) & ~7)
             + columnsDataSize + postsDataSize;
  composite_patch->data = (unsigned char *)Z_Malloc(dataSize, PU_STATIC, NULL);
  memset(composite_patch->data, 0, dataSize);
  memset(composite_patch->data, 0xff, 8);

  composite_patch->pixels = composite_patch->data + 8;
  composite_patch->columns = (rcolumn_t *)((unsigned char *)composite_patch->pixels
                             + ((pixelDataSize + composite_patch->height + 7) & ~7));
  composite_patch->posts = (rpost_t *)((unsigned char *)composite_patch->columns
                           + columnsDataSize);

  flat = (const uint8_t *)W_CacheLumpBytes(lump);
  for (x = 0; x < composite_patch->width; x++)
  {
    rpost_t *post = &composite_patch->posts[x];

    composite_patch->columns[x].pixels =
      composite_patch->pixels + x * composite_patch->height;
    composite_patch->columns[x].numPosts = 1;
    composite_patch->columns[x].posts = post;
    post->topdelta = 0;
    post->length = composite_patch->height;
    post->slope = 0;

    for (y = 0; y < composite_patch->height; y++)
      composite_patch->columns[x].pixels[y] =
        flat[y * composite_patch->width + x];
  }
  W_UnlockLumpBytes(lump);
}

static void createTextureCompositePatch(int id) {
  rpatch_t *composite_patch;
  texture_t *texture;
  texpatch_t *texpatch;
  int patchNum;
  patch_t *made;
  const patch_t *oldPatch;
  const column_t *oldColumn, *oldPrevColumn, *oldNextColumn;
  int i, x, y;
  int oy, count;
  int pixelDataSize;
  int columnsDataSize;
  int postsDataSize;
  int dataSize;
  int numPostsTotal;
  const unsigned char *oldColumnPixelData;
  int numPostsUsedSoFar;
  int edgeSlope;
  count_t *countsInColumn;


  composite_patch = &texture_composites[id];

  texture = textures[id];

  if (texture->patchcount == 1 &&
      lumpinfo[texture->patches[0].patch].li_namespace == ns_flats)
  {
    createFlatCompositePatch(composite_patch, texture);
    return;
  }

  composite_patch->width = texture->width;
  composite_patch->height = texture->height;
  composite_patch->leftoffset = 0;
  composite_patch->topoffset = 0;
  composite_patch->isNotTileable = 0;

  // work out how much memory we need to allocate for this patch's data
  pixelDataSize = (composite_patch->width * composite_patch->height + 4) & ~3;
  columnsDataSize = sizeof(rcolumn_t) * composite_patch->width;

  // count the number of posts in each column
  countsInColumn = (count_t *)calloc(sizeof(count_t), composite_patch->width);
  numPostsTotal = 0;

  for (i=0; i<texture->patchcount; i++) {
    texpatch = &texture->patches[i];
    patchNum = texpatch->patch;
    oldPatch = getPatch(patchNum, &made);

    for (x=0; x<SHORT(oldPatch->width); x++) {
      int tx = texpatch->originx + x;

      if (tx < 0)
        continue;
      if (tx >= composite_patch->width)
        break;

      countsInColumn[tx].patches++;

      oldColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[x]));
      while (oldColumn->topdelta != 0xff) {
        countsInColumn[tx].posts++;
        numPostsTotal++;
        oldColumn = (const column_t *)((const uint8_t *)oldColumn + oldColumn->length + 4);
      }
    }

    donePatch(patchNum, made);
  }

  postsDataSize = numPostsTotal * sizeof(rpost_t);

  // allocate our data chunk
  /* One extra column of 0xff padding after the pixels, for the same
   * post-relative bottom-row wrap as in the single-patch case above. */
  /* columns offset rounded to 8 for rcolumn_t alignment; see createPatch */
  dataSize = ((pixelDataSize + composite_patch->height + 7) & ~7)
             + columnsDataSize + postsDataSize;
  /* See r_patch.c:238 — back-pointer would point into texture_composites[],
   * unsafe at teardown.  No user back-pointer here. */
  /* Eight bytes of 0xff lead padding before the pixels: the filtered
   * drawers index source[frac>>16] on the signed frac, which reaches
   * -1 on a column's first rows when the half-texel centering pushes
   * frac below zero.  For every column but the first that lands on
   * the previous column's last byte; for column 0 it landed on the
   * allocation header's padding -- an uninitialised byte, so the
   * blended output depended on the allocator.  Eight bytes (not one)
   * keep the rcolumn_t/rpost_t arrays after the pixels aligned.
   * Companion to the trailing padding column below. */
  dataSize += 8;
  composite_patch->data = (unsigned char*)Z_Malloc(dataSize, PU_STATIC, NULL);
  memset(composite_patch->data, 0, dataSize);
  memset(composite_patch->data, 0xff, 8);

  // set out pixel, column, and post pointers into our data array
  composite_patch->pixels = composite_patch->data + 8;
  composite_patch->columns = (rcolumn_t*)((unsigned char*)composite_patch->pixels
                             + ((pixelDataSize + composite_patch->height + 7) & ~7));
  composite_patch->posts = (rpost_t*)((unsigned char*)composite_patch->columns + columnsDataSize);

  memset(composite_patch->pixels, 0xff, (composite_patch->width*composite_patch->height + composite_patch->height));

  numPostsUsedSoFar = 0;

  for (x=0; x<texture->width; x++) {
      // setup the column's data
      composite_patch->columns[x].pixels = composite_patch->pixels + (x*composite_patch->height);
      composite_patch->columns[x].numPosts = countsInColumn[x].posts;
      composite_patch->columns[x].posts = composite_patch->posts + numPostsUsedSoFar;
      numPostsUsedSoFar += countsInColumn[x].posts;
  }

  // fill in the pixels, posts, and columns
  for (i=0; i<texture->patchcount; i++) {
    texpatch = &texture->patches[i];
    patchNum = texpatch->patch;
    oldPatch = getPatch(patchNum, &made);

    for (x=0; x<SHORT(oldPatch->width); x++) {
      int top = -1;
      int tx = texpatch->originx + x;

      if (tx < 0)
        continue;
      if (tx >= composite_patch->width)
        break;

      oldColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[x]));

      {
        // tiling
        int prevColumnIndex = x-1;
        int nextColumnIndex = x+1;
        while (prevColumnIndex < 0) prevColumnIndex += SHORT(oldPatch->width);
        while (nextColumnIndex >= SHORT(oldPatch->width)) nextColumnIndex -= SHORT(oldPatch->width);
        oldPrevColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[prevColumnIndex]));
        oldNextColumn = (const column_t *)((const uint8_t *)oldPatch + LONG(oldPatch->columnofs[nextColumnIndex]));
      }

      while (oldColumn->topdelta != 0xff) {
        rpost_t *post = &composite_patch->columns[tx].posts[countsInColumn[tx].posts_used];

        //e6y: support for DeePsea's true tall patches
        if (oldColumn->topdelta <= top)
        {
          top += oldColumn->topdelta;
        }
        else
        {
          top = oldColumn->topdelta;
        }

        oldColumnPixelData = (const uint8_t *)oldColumn + 3;
        oy = texpatch->originy;
        count = oldColumn->length;
        // the original renderer had several bugs which we reproduce here
        if (countsInColumn[tx].patches > 1) {
          // when there are multiple patches, then we need to handle the
          // column differently
          if (i == 0) {
            // draw first patch at original position, it will be partly
            // overdrawn below
            for (y=0; y<count; y++) {
              int ty = oy + top + y;
              if (ty < 0)
                continue;
              if (ty >= composite_patch->height)
                break;
              composite_patch->pixels[tx * composite_patch->height + ty] = oldColumnPixelData[y];
            }
          }
          // do the buggy clipping
          if ((oy + top) < 0) {
            count += oy;
            oy = 0;
          }
        } else {
          // with a single patch only negative y origins are wrong
          oy = 0;
        }
        // set up the post's data
        post->topdelta = top + oy;
        post->length = count;
        if ((post->topdelta + post->length) > composite_patch->height) {
          if (post->topdelta > composite_patch->height)
            post->length = 0;
          else
            post->length = composite_patch->height - post->topdelta;
        }
        if (post->topdelta < 0) {
          if ((post->topdelta + post->length) <= 0)
            post->length = 0;
          else
            post->length -= post->topdelta;
          post->topdelta = 0;
        }
        post->slope = 0;

        edgeSlope = getColumnEdgeSlope(oldPrevColumn, oldNextColumn, top);
        if (edgeSlope == 1) post->slope |= RDRAW_EDGESLOPE_TOP_UP;
        else if (edgeSlope == -1) post->slope |= RDRAW_EDGESLOPE_TOP_DOWN;

        edgeSlope = getColumnEdgeSlope(oldPrevColumn, oldNextColumn, top+count);
        if (edgeSlope == 1) post->slope |= RDRAW_EDGESLOPE_BOT_UP;
        else if (edgeSlope == -1) post->slope |= RDRAW_EDGESLOPE_BOT_DOWN;

        // fill in the post's pixels
        for (y=0; y<count; y++) {
          int ty = oy + top + y;
          if (ty < 0)
            continue;
          if (ty >= composite_patch->height)
            break;
          composite_patch->pixels[tx * composite_patch->height + ty] = oldColumnPixelData[y];
        }

        oldColumn = (const column_t *)((const uint8_t *)oldColumn + oldColumn->length + 4);
        countsInColumn[tx].posts_used++;
      }
    }

    donePatch(patchNum, made);
  }

  for (x=0; x<texture->width; x++) {
    rcolumn_t *column;

    if (countsInColumn[x].patches <= 1)
      continue;

    // cleanup posts on multipatch columns
    column = &composite_patch->columns[x];

    i = 0;
    while (i<(column->numPosts-1)) {
      rpost_t *post1 = &column->posts[i];
      rpost_t *post2 = &column->posts[i+1];
      int length;

      if ((post2->topdelta - post1->topdelta) < 0)
        switchPosts(post1, post2);

      if ((post1->topdelta + post1->length) >= post2->topdelta) {
        length = (post1->length + post2->length) - ((post1->topdelta + post1->length) - post2->topdelta);
        if (post1->length < length) {
          post1->slope = post2->slope;
          post1->length = length;
        }
        removePostFromColumn(column, i+1);
        i = 0;
        continue;
      }
      i++;
    }
  }

  if (1 || composite_patch->isNotTileable) {
    const rcolumn_t *column, *prevColumn;

    // copy the patch image down and to the right where there are
    // holes to eliminate the black halo from bilinear filtering
    for (x=0; x<composite_patch->width; x++) {
      //oldColumn = (const column_t *)((const uint8_t *)oldPatch + oldPatch->columnofs[x]);

      column = R_GetPatchColumnClamped(composite_patch, x);
      prevColumn = R_GetPatchColumnClamped(composite_patch, x-1);

      if (column->pixels[0] == 0xff) {
        // force the first pixel (which is a hole), to use
        // the color from the next solid spot in the column
        for (y=0; y<composite_patch->height; y++) {
          if (column->pixels[y] != 0xff) {
            column->pixels[0] = column->pixels[y];
            break;
          }
        }
      }

      // copy from above or to the left
      for (y=1; y<composite_patch->height; y++) {
        //if (getIsSolidAtSpot(oldColumn, y)) continue;
        if (column->pixels[y] != 0xff) continue;

        // this pixel is a hole

        if (x && prevColumn->pixels[y-1] != 0xff) {
          // copy the color from the left
          column->pixels[y] = prevColumn->pixels[y];
        }
        else {
          // copy the color from above
          column->pixels[y] = column->pixels[y-1];
        }
      }
    }

    // verify that the patch truly is non-rectangular since
    // this determines tiling later on
  }

  free(countsInColumn);
}

//---------------------------------------------------------------------------
/* A patch to look at and not to keep: it is not locked, so the next thing
 * allocated may take its pixels.  Its sizes stay. */
const rpatch_t *R_PeekPatchNum(int id)
{
  if (id < 0 || !patches)
    return R_CachePatchNum(id);   /* which says what is wrong */
  if (!patches[id].data)
    createPatch(id);
  return &patches[id];
}

const rpatch_t *R_CachePatchNum(int id) {
  const int locks = 1;

  if(id < 0) {
    I_Error("R_CachePatchNum: missing patch");
    return NULL;
  }

  if (!patches) {
    I_Error("R_CachePatchNum: Patches not initialized");
    return NULL;
  }

  if (!patches[id].data)
    createPatch(id);

  /* cph - if wasn't locked but now is, tell z_zone to hold it */
  if (!patches[id].locks && locks) {
    Z_ChangeTag(patches[id].data,PU_STATIC);
  }
  patches[id].locks += locks;

  return &patches[id];
}

void R_UnlockPatchNum(int id)
{
  const int unlocks = 1;
  patches[id].locks -= unlocks;
  /* cph - Note: must only tell z_zone to make purgeable if currently locked, 
   * else it might already have been purged
   */
  if (unlocks && !patches[id].locks)
    Z_ChangeTag(patches[id].data, PU_CACHE);
}

//---------------------------------------------------------------------------
const rpatch_t *R_CacheTextureCompositePatchNum(int id) {
  const int locks = 1;

  if (!texture_composites)
    I_Error("R_CacheTextureCompositePatchNum: Composite patches not initialized");

  if (!texture_composites[id].data)
    createTextureCompositePatch(id);

  /* cph - if wasn't locked but now is, tell z_zone to hold it */
  if (!texture_composites[id].locks && locks) {
    Z_ChangeTag(texture_composites[id].data,PU_STATIC);
  }
  texture_composites[id].locks += locks;

  return &texture_composites[id];

}

void R_UnlockTextureCompositePatchNum(int id)
{
  const int unlocks = 1;
  texture_composites[id].locks -= unlocks;
  /* cph - Note: must only tell z_zone to make purgeable if currently locked, 
   * else it might already have been purged
   */
  if (unlocks && !texture_composites[id].locks)
    Z_ChangeTag(texture_composites[id].data, PU_CACHE);
}

//---------------------------------------------------------------------------
const rcolumn_t *R_GetPatchColumnWrapped(const rpatch_t *patch, int columnIndex) {
  while (columnIndex < 0) columnIndex += patch->width;
  columnIndex %= patch->width;
  return &patch->columns[columnIndex];
}

//---------------------------------------------------------------------------
const rcolumn_t *R_GetPatchColumnClamped(const rpatch_t *patch, int columnIndex) {
  if (columnIndex < 0) columnIndex = 0;
  if (columnIndex >= patch->width) columnIndex = patch->width-1;
  return &patch->columns[columnIndex];
}

//---------------------------------------------------------------------------
const rcolumn_t *R_GetPatchColumn(const rpatch_t *patch, int columnIndex) {
  if (patch->isNotTileable) return R_GetPatchColumnClamped(patch, columnIndex);
  else return R_GetPatchColumnWrapped(patch, columnIndex);
}
