/*
 * hw_tex.c: the hardware renderers' textures.
 *
 * Wall textures, flats and patches become 32-bit textures: palette
 * numbers for the light table to look up (hw_make_map), or through
 * palette 0 for a renderer that has no use for one.  A level's are made when it loads (HW_TexLevel); one asked
 * for later is made where it is first drawn and counted as a miss
 * (hw_tex_misses), which the test hosts gate at 0.
 */
#include <stdlib.h>
#include <string.h>

#include "hw_local.h"
#include "../m_fixed.h"
#include "../u_voxel.h"
#include "../doomstat.h"
#include "../r_data.h"
#include "../r_main.h"
#include "../r_patch.h"
#include "../r_state.h"
#include "../r_sky.h"
#include "../r_things.h"
#include "../r_plane.h"
#include "../w_wad.h"
#include "../v_video.h"
#include "../p_spec.h"
#include "../p_zacs.h"
#include "../hexen/p_acs.h"
#include "../hexen/p_anim.h"
#include "../u_decaldef.h"
#include "../u_brightmap.h"
#include "../u_decorate.h"
#include "../r_draw.h"
#include "../p_tick.h"
#include "../p_mobj.h"
#include "../lprintf.h"

unsigned hw_tex_misses;

extern int usegamma;
extern int firstcolormaplump;  /* r_data.c */
extern const uint8_t gammatable[5 * 256];
/* p_spec.c, p_switch.c */
int P_HWSwitchTexture(int i);

#define HW_FLAT_EXTRA 4096
#define HW_FLATS_ALL  2048   /* a WAD with no more flats than this has all of them made at a load */

static hw_texinfo_t *wall_tab, *flat_tab, *lump_tab;
static unsigned *wall_sky;                       /* a sky's, from the patch itself */
static unsigned *wall_bright, *flat_bright;      /* handles, by number */
static const unsigned char bright_key = 0;       /* stands for "the bright layer" in xlat_tab */
static int wall_n, flat_n, lump_n;
static unsigned char pal_rgb[256][3];
static unsigned char texel[256][3];              /* what a palette number is in a texture */
static unsigned char pal_all[14][256][3];
static int pal_count;
static uint16_t *scratch;
static unsigned scratch_size;                      /* in texels */
static unsigned char *wider;
static unsigned wider_size;
static unsigned long tex_bytes;
static int in_level_load;
static unsigned white_tex, none_tex;             /* white, and what stands for a missing one */
static unsigned map_tex;
static int map_rows, map_n;
static const char *making_kind = "texture";
static int making_num;

/* A texture is put together as pairs of bytes, a palette number and how
 * solid it is, in scratch; see hw_upload for the rest. */
static uint16_t *hw_scratch(unsigned texels)
{
   if (texels > scratch_size)
   {
      free(scratch);
      scratch_size = texels + (texels >> 1);
      scratch      = (uint16_t *)malloc(scratch_size * sizeof(*scratch));
   }
   return scratch;
}

static uint16_t hw_pair(int number, int solid)
{
   unsigned char two[2];
   uint16_t pair;
   two[0] = (unsigned char)number;
   two[1] = solid ? 255 : 0;
   memcpy(&pair, two, 2);
   return pair;
}

static void hw_load_palette(void)
{
   int lump = W_GetNumForName("PLAYPAL");
   int len  = W_LumpLength(lump);
   const unsigned char *p = (const unsigned char *)W_CacheLumpNum(lump);
   const uint8_t *g = gammatable + 256 * (usegamma < 0 ? 0 : usegamma > 4 ? 4 : usegamma);
   int n, i, c;

   pal_count = len / 768;
   if (pal_count > 14)
      pal_count = 14;
   for (n = 0; n < pal_count; n++)
      for (i = 0; i < 256; i++)
         for (c = 0; c < 3; c++)
            pal_all[n][i][c] = g[p[n * 768 + i * 3 + c]];
   memcpy(pal_rgb, pal_all[0], sizeof(pal_rgb));
   W_UnlockLumpNum(lump);
}

/* The flash a palette is, as a colour laid over palette 0: each channel
 * of palette n is palette 0's scaled by (1 - a) plus a * tint, so a line
 * fitted through the 256 colours gives both. */
void HW_TintForPalette(int pal, float rgba[4])
{
   int c, i;
   float a_sum = 0.0f;

   rgba[0] = rgba[1] = rgba[2] = rgba[3] = 0.0f;
   if (pal <= 0 || pal >= pal_count)
      return;
   for (c = 0; c < 3; c++)
   {
      double sx = 0, sy = 0, sxx = 0, sxy = 0, slope, icpt, den;
      for (i = 0; i < 256; i++)
      {
         double x = pal_all[0][i][c], y = pal_all[pal][i][c];
         sx += x; sy += y; sxx += x * x; sxy += x * y;
      }
      den   = 256.0 * sxx - sx * sx;
      slope = den != 0.0 ? (256.0 * sxy - sx * sy) / den : 1.0;
      icpt  = (sy - slope * sx) / 256.0;
      if (slope > 1.0) slope = 1.0;
      if (slope < 0.0) slope = 0.0;
      a_sum  += (float)(1.0 - slope);
      rgba[c] = (float)icpt;        /* a * tint, for now */
   }
   rgba[3] = a_sum / 3.0f;
   if (rgba[3] < 0.004f)
   {
      rgba[3] = 0.0f;
      return;
   }
   for (c = 0; c < 3; c++)
   {
      rgba[c] = rgba[c] / (rgba[3] * 255.0f);
      if (rgba[c] < 0.0f) rgba[c] = 0.0f;
      if (rgba[c] > 1.0f) rgba[c] = 1.0f;
   }
}

static unsigned hw_pot(unsigned v)
{
   unsigned p = 1;
   while (p < v)
      p <<= 1;
   return p;
}

static unsigned char *hw_wider(unsigned bytes)
{
   if (bytes > wider_size)
   {
      free(wider);
      wider_size = bytes + (bytes >> 1);
      wider      = (unsigned char *)malloc(wider_size);
   }
   return wider;
}

/* Hands what is in scratch to the renderer, as it is where it takes pairs.
 * Any other gets four bytes a texel (texel[]), and a repeating texture goes up
 * at a power of two where the renderer needs that. */
static unsigned hw_upload(unsigned w, unsigned h, unsigned flags)
{
   unsigned handle, x, y, tw = w, th = h, bytes = 2;

   if ((flags & HW_TEX_REPEAT) && !(hw_caps & HW_CAP_NPOT_REPEAT))
   {
      tw = hw_pot(w);
      th = hw_pot(h);
   }
   if ((hw_caps & (HW_CAP_PAIRS | HW_CAP_VERTEX_LIGHT)) != HW_CAP_PAIRS)
   {
      uint32_t word[256], solid;
      unsigned char one[4], *to = hw_wider(tw * th * 4), *d = to;
      bytes = 4;
      one[0] = one[1] = one[2] = 0; one[3] = 255;
      memcpy(&solid, one, 4);
      for (x = 0; x < 256; x++)
      {
         memcpy(one, texel[x], 3);
         one[3] = 0;
         memcpy(&word[x], one, 4);
      }
      for (y = 0; y < th; y++)
      {
         const unsigned char *row = (const unsigned char *)(scratch + (size_t)(y * h / th) * w);
         for (x = 0; x < tw; x++, d += 4)
         {
            const unsigned char *in = row + (size_t)(tw == w ? x : x * w / tw) * 2;
            uint32_t v = in[1] ? word[in[0]] | solid : word[in[0]];
            memcpy(d, &v, 4);
         }
      }
      handle = hw_be->tex_create(tw, th, to, flags);
   }
   else if (tw != w || th != h)
   {
      uint16_t *to = (uint16_t *)hw_wider(tw * th * 2), *d = to;
      for (y = 0; y < th; y++)
      {
         const uint16_t *row = scratch + (size_t)(y * h / th) * w;
         for (x = 0; x < tw; x++)
            *d++ = row[x * w / tw];
      }
      handle = hw_be->tex_create(tw, th, (const unsigned char *)to, flags | HW_TEX_PAIRS);
   }
   else
      handle = hw_be->tex_create(w, h, (const unsigned char *)scratch, flags | HW_TEX_PAIRS);
   w = tw;
   h = th;
   tex_bytes += (unsigned long)w * h * bytes;
   if (!in_level_load)
   {
      /* said once each, so the load that should have made it can be found */
      hw_tex_misses++;
      hw_log("prboom: texture made on the draw path: %s %d (%ux%u)\n",
            making_kind, making_num, w, h);
   }
   return handle;
}

/* the pairs of a picture's solid texels, through a translation or not */
static const uint16_t *hw_solid_pairs(const unsigned char *xlat)
{
   static uint16_t pair[256];
   int i;
   for (i = 0; i < 256; i++)
      pair[i] = hw_pair(xlat ? xlat[i] : i, 1);
   return pair;
}

static unsigned hw_from_lump(int lump, hw_texinfo_t *info, const unsigned char *xlat)
{
   rpatch_t p;
   if (!R_DecodePatch(lump, &p, hw_scratch, hw_solid_pairs(xlat)) || p.width <= 0 || p.height <= 0)
      return 0;
   info->w    = (short)p.width;
   info->h    = (short)p.height;
   info->left = (short)p.leftoffset;
   info->top  = (short)p.topoffset;
   return info->handle = hw_upload((unsigned)p.width, (unsigned)p.height, 0);
}

static unsigned hw_from_rpatch(const rpatch_t *p, unsigned flags, const unsigned char *xlat)
{
   int x, y, i, k;
   int w = p->width, h = p->height;
   /* The picture is by columns, the texture by rows: so many columns are made
    * at a time, after the texture, and laid across it together. */
   enum { AT_ONCE = 16 };
   uint16_t *out = hw_scratch((unsigned)((w + AT_ONCE) * h)), *made = out + (size_t)w * h;
   uint16_t pair[256], solid = hw_pair(0, 1);

   for (i = 0; i < 256; i++)
      pair[i] = hw_pair(xlat ? xlat[i] : i, 0);
   for (x = 0; x < w; x += AT_ONCE)
   {
      const int n = w - x < AT_ONCE ? w - x : AT_ONCE;
      for (k = 0; k < n; k++)
      {
         const rcolumn_t *col = &p->columns[x + k];
         const unsigned char *in = col->pixels;
         uint16_t *d = made + (size_t)k * h;
         for (y = 0; y < h; y++)
            d[y] = pair[in[y]];
         for (i = 0; i < col->numPosts; i++)
         {
            const rpost_t *post = &col->posts[i];
            int y1 = post->topdelta + post->length;
            if (y1 > h)
               y1 = h;
            for (y = post->topdelta < 0 ? 0 : post->topdelta; y < y1; y++)
               d[y] |= solid;
         }
      }
      for (y = 0; y < h; y++)
      {
         uint16_t *d = out + (size_t)y * w + x;
         const uint16_t *from = made + y;
         for (k = 0; k < n; k++, from += h)
            d[k] = *from;
      }
   }
   return hw_upload((unsigned)w, (unsigned)h, flags);
}

static int hw_flat_dim(int picnum)
{
   int len;
   if (picnum >= numflats)
      return 64;
   len = W_LumpLength(firstflat + picnum);
   if (len >= 256 * 256) return 256;
   if (len >= 128 * 128) return 128;
   return 64;
}

static void hw_make_wall(int n)
{
   const rpatch_t *p;
   int i;
   if (n <= 0 || n >= wall_n || wall_tab[n].handle)
      return;
   /* a texture whose patches are not in the loaded WADs cannot be built */
   for (i = 0; i < textures[n]->patchcount; i++)
      if (textures[n]->patches[i].patch < 0 || textures[n]->patches[i].patch >= numlumps)
         return;
   if (textures[n]->patchcount < 1 || textures[n]->width <= 0 || textures[n]->height <= 0)
      return;
   making_kind = "wall texture"; making_num = n;
   p = R_CacheTextureCompositePatchNum(n);
   wall_tab[n].w = (short)p->width;
   wall_tab[n].h = (short)p->height;
   wall_tab[n].handle = hw_from_rpatch(p, HW_TEX_REPEAT, NULL);
   R_UnlockTextureCompositePatchNum(n);
}

static void hw_make_flat(int n)
{
   int dim, i;
   const unsigned char *src;
   uint16_t *out;

   if (n < 0 || n >= flat_n || flat_tab[n].handle)
      return;
   dim = hw_flat_dim(n);
   out = hw_scratch((unsigned)(dim * dim));
   if (n >= numflats)
   {
      src = R_GetSyntheticPicture(n - numflats);
   }
   else
   {
      if (W_LumpLength(firstflat + n) < dim * dim)
         return;
      src = (const unsigned char *)W_CacheLumpBytes(firstflat + n);
   }
   if (!src)
      return;
   for (i = 0; i < dim * dim; i++)
      out[i] = hw_pair(src[i], 1);
   if (n < numflats)
      W_UnlockLumpBytes(firstflat + n);
   making_kind = "flat"; making_num = n;
   flat_tab[n].w = flat_tab[n].h = (short)dim;
   flat_tab[n].handle = hw_upload((unsigned)dim, (unsigned)dim, HW_TEX_REPEAT);
}

void HW_VoxelAtlas(int numslabs, int zsiz, int *w, int *h, int *band)
{
   int wide = 256, bands;
   /* a run's length is a byte */
   if (zsiz > 255)
      zsiz = 255;
   if (zsiz < 1)
      zsiz = 1;
   *band = zsiz;
   /* as wide as keeps it no taller than 2048, where that can be */
   while (wide < 2048 && ((numslabs + wide - 1) / wide) * zsiz > 2048)
      wide *= 2;
   bands = (numslabs + wide - 1) / wide;
   *w = wide;
   *h = (bands > 0 ? bands : 1) * zsiz;
}

static unsigned *voxel_tex;
static int       voxel_n;

static void hw_make_voxel(int n)
{
   const voxel_model_t *vox = U_VoxelModel(n);
   uint16_t *out;
   int w, h, band, s, k;

   if (n < 0 || n >= voxel_n || voxel_tex[n] || !vox || !vox->slabs)
      return;
   HW_VoxelAtlas(vox->numslabs, vox->zsiz, &w, &h, &band);
   out = hw_scratch((unsigned)(w * h));
   memset(out, 0, (size_t)w * h * sizeof(*out));
   for (s = 0; s < vox->numslabs; s++)
   {
      const voxslab_t *sl = &vox->slabs[s];
      uint16_t *to = out + (size_t)(s / w) * band * w + (s % w);
      for (k = 0; k < sl->zleng && k < band; k++, to += w)
         *to = hw_pair(vox->pal_remap[sl->col[k]], 1);
   }
   making_kind = "voxel"; making_num = n;
   voxel_tex[n] = hw_upload((unsigned)w, (unsigned)h, 0);
}

const hw_texinfo_t *HW_TexLump(int lump)
{
   if (lump < 0 || lump >= lump_n)
      return NULL;
   if (lump_tab[lump].handle)
      return &lump_tab[lump];
   making_kind = "patch lump"; making_num = lump;
   return hw_from_lump(lump, &lump_tab[lump], NULL) ? &lump_tab[lump] : NULL;
}

/* --- translated sprites ------------------------------------------------
 * A sprite drawn through a colour translation (a player's colour, a
 * DECORATE Translation) is a texture of its own, kept by lump and table. */
#define XLAT_SLOTS 2048
static struct
{
   int lump;
   const unsigned char *xlat;
   hw_texinfo_t info;
} xlat_tab[XLAT_SLOTS];

const hw_texinfo_t *HW_TexLumpXlat(int lump, const unsigned char *xlat)
{
   unsigned h, i;

   if (!xlat)
      return HW_TexLump(lump);
   h = ((unsigned)lump * 2654435761u) ^ (unsigned)(((size_t)xlat >> 4) * 40503u);
   for (i = 0; i < 16; i++)
   {
      unsigned k = (h + i) & (XLAT_SLOTS - 1);
      if (xlat_tab[k].info.handle && xlat_tab[k].lump == lump && xlat_tab[k].xlat == xlat)
         return &xlat_tab[k].info;
      if (!xlat_tab[k].info.handle)
      {
         if (lump < 0 || lump >= lump_n)
            return NULL;
         making_kind = "translated patch lump"; making_num = lump;
         xlat_tab[k].lump = lump;
         xlat_tab[k].xlat = xlat;
         return hw_from_lump(lump, &xlat_tab[k].info, xlat) ? &xlat_tab[k].info : HW_TexLump(lump);
      }
   }
   /* the table is crowded there: the untranslated sprite */
   return HW_TexLump(lump);
}

/* The same where it is there already, and NULL where it would be made. */
const hw_texinfo_t *HW_TexLumpMade(int lump, const unsigned char *xlat)
{
   unsigned h, i;

   if (lump < 0 || lump >= lump_n)
      return NULL;
   if (!xlat)
      return lump_tab[lump].handle ? &lump_tab[lump] : NULL;
   h = ((unsigned)lump * 2654435761u) ^ (unsigned)(((size_t)xlat >> 4) * 40503u);
   for (i = 0; i < 16; i++)
   {
      unsigned k = (h + i) & (XLAT_SLOTS - 1);
      if (!xlat_tab[k].info.handle)
         break;
      if (xlat_tab[k].lump == lump && xlat_tab[k].xlat == xlat)
         return &xlat_tab[k].info;
   }
   return NULL;
}

/* --- brightmaps ---------------------------------------------------------
 * The texels a brightmap marks, as a texture of their own with everything
 * else transparent: drawn over the surface at full brightness. */
static unsigned hw_bright_upload(const rpatch_t *p, const unsigned char *mask, unsigned flags)
{
   int x, y, w = p->width, h = p->height;
   uint16_t *out = hw_scratch((unsigned)(w * h));
   for (x = 0; x < w; x++)
   {
      const rcolumn_t *col = &p->columns[x];
      for (y = 0; y < h; y++)
         out[(size_t)y * w + x] = hw_pair(col->pixels[y], mask[x * h + y]);
   }
   return hw_upload((unsigned)w, (unsigned)h, flags);
}

/* a texture for the sky, which Heretic's software sky takes another way */
static void hw_make_sky(int n)
{
   const rpatch_t *p;
   hw_make_wall(n);
   if (n <= 0 || n >= wall_n || !wall_sky || wall_sky[n] || !wall_tab[n].handle
         || !(p = R_HackedSkyPatch(n)))
      return;
   making_kind = "sky"; making_num = n;
   wall_sky[n] = hw_from_rpatch(p, HW_TEX_REPEAT, NULL);
   R_UnlockPatchNum(textures[n]->patches[0].patch);
}

static void hw_make_wall_bright(int n)
{
   const unsigned char *mask;
   const rpatch_t *p;
   if (n <= 0 || n >= wall_n || wall_bright[n] || !wall_tab[n].handle)
      return;
   mask = U_BrightmaskForTexture(n);
   if (!mask)
      return;
   making_kind = "wall brightmap"; making_num = n;
   p = R_CacheTextureCompositePatchNum(n);
   wall_bright[n] = hw_bright_upload(p, mask, HW_TEX_REPEAT);
   R_UnlockTextureCompositePatchNum(n);
}

static void hw_make_flat_bright(int n)
{
   const unsigned char *mask, *src;
   uint16_t *out;
   int i;
   if (n < 0 || n >= numflats || n >= flat_n || flat_bright[n] || hw_flat_dim(n) != 64)
      return;
   mask = U_BrightmaskForFlat(n);
   if (!mask || W_LumpLength(firstflat + n) < 4096)
      return;
   out = hw_scratch(64 * 64);
   src = (const unsigned char *)W_CacheLumpBytes(firstflat + n);
   for (i = 0; i < 4096; i++)
      out[i] = hw_pair(src[i], mask[i]);
   W_UnlockLumpBytes(firstflat + n);
   making_kind = "flat brightmap"; making_num = n;
   flat_bright[n] = hw_upload(64, 64, HW_TEX_REPEAT);
}

const hw_texinfo_t *HW_TexLumpBright(int lump)
{
   unsigned h = ((unsigned)lump * 2654435761u) ^ 0x9e3779b9u, i;
   const unsigned char *mask = U_BrightmaskForSprite(lump - firstspritelump);
   const rpatch_t *p;

   if (!mask)
      return NULL;
   for (i = 0; i < 16; i++)
   {
      unsigned k = (h + i) & (XLAT_SLOTS - 1);
      if (xlat_tab[k].info.handle && xlat_tab[k].lump == lump && xlat_tab[k].xlat == &bright_key)
         return &xlat_tab[k].info;
      if (!xlat_tab[k].info.handle)
      {
         if (lump < 0 || lump >= lump_n)
            return NULL;
         p = R_CachePatchNum(lump);
         if (!p || p->width <= 0 || p->height <= 0)
            return NULL;
         making_kind = "sprite brightmap"; making_num = lump;
         xlat_tab[k].lump = lump;
         xlat_tab[k].xlat = &bright_key;
         xlat_tab[k].info.w    = (short)p->width;
         xlat_tab[k].info.h    = (short)p->height;
         xlat_tab[k].info.left = (short)p->leftoffset;
         xlat_tab[k].info.top  = (short)p->topoffset;
         xlat_tab[k].info.handle = hw_bright_upload(p, mask, 0);
         R_UnlockPatchNum(lump);
         return xlat_tab[k].info.handle ? &xlat_tab[k].info : NULL;
      }
   }
   return NULL;
}

/* --- the light table ----------------------------------------------------
 * Every colormap there is, as colours: 256 across, and for each 32 rows of
 * light and the inverse one.  The renderer looks a texel's palette number
 * up in it and so gives the colour software does, between two rows as
 * light falls between them. */
#define MAP_ROWS 33
#define MAP_TALL 2048

static void hw_make_map(void)
{
   unsigned char *out, *to;
   int n, row, i;
   map_tex = 0;
   map_n = numcolormaps < 1 ? 1 : numcolormaps;
   if (map_n > MAP_TALL / MAP_ROWS)
      map_n = MAP_TALL / MAP_ROWS;
   map_rows = (int)hw_pot((unsigned)(map_n * MAP_ROWS));
   to = out = (unsigned char *)calloc((size_t)map_rows, 256 * 4);
   if (!out)
      return;
   for (n = 0; n < map_n; n++)
   {
      /* a map may come without the inverse row */
      int lump = colormaps[n] == colormaps[0] ? W_GetNumForName("COLORMAP") : firstcolormaplump + n;
      int rows = W_LumpLength(lump) / 256;
      for (row = 0; row < MAP_ROWS; row++)
      {
         const unsigned char *from = (const unsigned char *)colormaps[n] + (row < rows ? row : rows - 1) * 256;
         for (i = 0; i < 256; i++, to += 4)
         {
            memcpy(to, pal_rgb[from[i]], 3);
            to[3] = 255;
         }
      }
   }
   map_tex = hw_be->tex_create(256, (unsigned)map_rows, out, HW_TEX_LINEAR);
   free(out);
}

unsigned HW_TexMap(void) { return map_tex; }

int HW_MapAt(const unsigned char *full, const unsigned char *fixed, float at[2])
{
   int n, row = 0, found = 0;
   for (n = 0; n < map_n && !found; n++)
      if (full == (const unsigned char *)colormaps[n])
      {
         row   = n * MAP_ROWS;
         found = 1;
      }
   if (fixed && full)
   {
      long k = (long)(fixed - full) / 256;
      row += k < 0 ? 0 : k >= MAP_ROWS ? MAP_ROWS - 1 : (int)k;
   }
   at[0] = ((float)row + 0.5f) / (float)(map_rows > 0 ? map_rows : 1);
   at[1] = fixed ? 0.0f : 1.0f / (float)(map_rows > 0 ? map_rows : 1);
   return found;
}

/* A Boom colormap as a colour the scene is multiplied by: the line
 * through the origin that best takes palette 0 to what the map makes of
 * it, per channel. */
void HW_ColormapTint(const unsigned char *cm, unsigned char rgb[3])
{
   int c, i;
   for (c = 0; c < 3; c++)
   {
      double sxx = 0.0, sxy = 0.0, k;
      for (i = 0; i < 256; i++)
      {
         double x = pal_rgb[i][c], y = pal_rgb[cm[i]][c];
         sxx += x * x;
         sxy += x * y;
      }
      k = sxx > 0.0 ? sxy / sxx : 1.0;
      if (k > 1.0) k = 1.0;
      if (k < 0.0) k = 0.0;
      rgb[c] = (unsigned char)(k * 255.0 + 0.5);
   }
}

unsigned HW_TexHandle(unsigned texref)
{
   int n = (int)HW_TEXREF_NUM(texref);
   switch (HW_TEXREF_KIND(texref))
   {
      case HW_TK_WALL:
         if (n <= 0 || n >= wall_n)
            return none_tex;
         if (!wall_tab[n].handle)
            hw_make_wall(n);
         return wall_tab[n].handle ? wall_tab[n].handle : none_tex;
      case HW_TK_FLAT:
         if (n < 0 || n >= flat_n)
            return none_tex;
         if (!flat_tab[n].handle)
            hw_make_flat(n);
         return flat_tab[n].handle ? flat_tab[n].handle : none_tex;
      case HW_TK_LUMP:
      {
         const hw_texinfo_t *t = HW_TexLump(n);
         return t ? t->handle : none_tex;
      }
      case HW_TK_HANDLE:
         return n ? (unsigned)n : none_tex;
      case HW_TK_WALLBRIGHT:
         if (n <= 0 || n >= wall_n)
            return none_tex;
         if (!wall_bright[n])
         {
            hw_make_wall(n);
            hw_make_wall_bright(n);
         }
         return wall_bright[n] ? wall_bright[n] : none_tex;
      case HW_TK_SKY:
         if (n <= 0 || n >= wall_n || !wall_sky)
            return none_tex;
         if (!wall_sky[n])
            hw_make_sky(n);
         return wall_sky[n] ? wall_sky[n] : none_tex;
      case HW_TK_VOXEL:
         if (n < 0 || n >= voxel_n)
            return none_tex;
         if (!voxel_tex[n])
            hw_make_voxel(n);
         return voxel_tex[n] ? voxel_tex[n] : none_tex;
      case HW_TK_FLATBRIGHT:
         if (n < 0 || n >= flat_n)
            return none_tex;
         if (!flat_bright[n])
            hw_make_flat_bright(n);
         return flat_bright[n] ? flat_bright[n] : none_tex;
      default:
         break;
   }
   return white_tex;
}

void HW_TexSize(unsigned texref, float *w, float *h)
{
   int n = (int)HW_TEXREF_NUM(texref);
   *w = *h = 64.0f;
   switch (HW_TEXREF_KIND(texref))
   {
      case HW_TK_WALL:
         if (n > 0 && n < numtextures)
         {
            *w = (float)textures[n]->width;
            *h = (float)textures[n]->height;
         }
         break;
      case HW_TK_FLAT:
         *w = *h = (float)hw_flat_dim(n);
         break;
      case HW_TK_SKY:
         if (n > 0 && n < numtextures)
         {
            *w = (float)textures[n]->width;
            *h = 200.0f;
         }
         break;
      case HW_TK_WALLBRIGHT:
         if (n > 0 && n < numtextures)
         {
            *w = (float)textures[n]->width;
            *h = (float)textures[n]->height;
         }
         break;
      default:
         break;
   }
}

/* the table a thing's sprite is drawn through, as R_DrawVisSprite picks it */
const unsigned char *HW_ThingXlat(const struct mobj_s *mo)
{
   if (mo->translation && U_DecorateTranslationOK(mo->translation))
      return mo->translation;
   if ((mo->flags & MF_TRANSLATION) && translationtables)
      return translationtables - 256 + ((mo->flags & MF_TRANSLATION) >> (MF_TRANSSHIFT - 8));
   return NULL;
}

static void hw_tables_free(void)
{
   free(voxel_tex); voxel_tex = NULL; voxel_n = 0;
   free(wall_tab); wall_tab = NULL; wall_n = 0;
   free(flat_tab); flat_tab = NULL; flat_n = 0;
   free(lump_tab); lump_tab = NULL; lump_n = 0;
   free(wall_bright); wall_bright = NULL;
   free(wall_sky); wall_sky = NULL;
   free(flat_bright); flat_bright = NULL;
}

static void hw_tables_alloc(void)
{
   hw_tables_free();
   wall_n = numtextures;
   flat_n = numflats + HW_FLAT_EXTRA;
   lump_n = numlumps;
   wall_tab = (hw_texinfo_t *)calloc((size_t)wall_n + 1, sizeof(*wall_tab));
   flat_tab = (hw_texinfo_t *)calloc((size_t)flat_n + 1, sizeof(*flat_tab));
   lump_tab = (hw_texinfo_t *)calloc((size_t)lump_n + 1, sizeof(*lump_tab));
   wall_bright = (unsigned *)calloc((size_t)wall_n + 1, sizeof(unsigned));
   wall_sky    = (unsigned *)calloc((size_t)wall_n + 1, sizeof(unsigned));
   flat_bright = (unsigned *)calloc((size_t)flat_n + 1, sizeof(unsigned));
   voxel_n = U_VoxelCount();
   voxel_tex = (unsigned *)calloc((size_t)voxel_n + 1, sizeof(unsigned));
   tex_bytes = 0;
}

void HW_TexInit(void)
{
   static const unsigned char white[4] = { 255, 255, 255, 255 };
   hw_load_palette();
   hw_tables_alloc();
   memset(xlat_tab, 0, sizeof(xlat_tab));
   hw_be->tex_reset();
   white_tex = hw_be->tex_create(1, 1, white, HW_TEX_REPEAT);
   none_tex  = white_tex;
   memcpy(texel, pal_rgb, sizeof(texel));
   if (!(hw_caps & HW_CAP_VERTEX_LIGHT))
   {
      int i, best = 0, sum = -1;
      unsigned char one[4];
      for (i = 0; i < 256; i++)
      {
         int s = pal_rgb[i][0] + pal_rgb[i][1] + pal_rgb[i][2];
         texel[i][0] = texel[i][1] = texel[i][2] = (unsigned char)i;
         if (s > sum)
         {
            sum  = s;
            best = i;
         }
      }
      one[0] = one[1] = one[2] = (unsigned char)best;
      one[3] = 255;
      none_tex = hw_be->tex_create(1, 1, one, HW_TEX_REPEAT);
      hw_make_map();
   }
}

void HW_TexFree(void)
{
   hw_tables_free();
   free(scratch);  scratch  = NULL;
   free(wider);    wider    = NULL;
   scratch_size = wider_size = 0;
}

/* what the renderer has been given */
unsigned long HW_TexBytes(void) { return tex_bytes; }

/* everything a level draws with, made before its first frame */
void HW_TexLevel(void)
{
   int i, j;
   unsigned long sprite_bytes = 0;
   int istexture, base, num;

   if (!wall_tab || wall_n != numtextures || lump_n != numlumps
         || voxel_n != U_VoxelCount()
         || tex_bytes > 384ul * 1024 * 1024)
      HW_TexInit();

   in_level_load = 1;
   for (i = 0; i < numsides; i++)
   {
      hw_make_wall(texturetranslation[sides[i].toptexture]);
      hw_make_wall(texturetranslation[sides[i].midtexture]);
      hw_make_wall(texturetranslation[sides[i].bottomtexture]);
   }
   /* A sector's flat can be changed by a script or a line at any time,
    * to one no sector starts with.  Flats are small: a WAD with a usual
    * number of them has them all made now. */
   if (numflats <= HW_FLATS_ALL)
      for (i = 0; i < flat_n && i < numflats; i++)
         hw_make_flat(i);
   for (i = 0; i < numsectors; i++)
   {
      hw_make_flat(HW_FLAT(sectors[i].floorpic));
      hw_make_flat(HW_FLAT(sectors[i].ceilingpic));
   }
   /* a script can put any wall it has the name of on a line */
   for (i = 0; ; i++)
   {
      const char *name = hexen ? P_ACSString(i) : Z_ACSString(i);
      if (!name)
         break;
      if (*name && strlen(name) <= 8 && (j = R_CheckTextureNumForName(name)) > 0)
         hw_make_wall(texturetranslation[j]);
   }
   hw_make_sky(skytexture);
   hw_make_sky(texturetranslation[skytexture]);
   if (hexen)
   {
      /* the map's two skies: lightning swaps them */
      hw_make_wall(Sky1Texture);
      hw_make_wall(Sky2Texture);
   }
   /* skies set by a transfer line */
   for (i = 0; i < numsectors; i++)
      if (sectors[i].sky & PL_SKYFLAT)
      {
         int l = (int)(sectors[i].sky & ~PL_SKYFLAT);
         if (l >= 0 && l < numlines && lines[l].sidenum[0] >= 0)
            hw_make_sky(texturetranslation[sides[lines[l].sidenum[0]].toptexture]);
      }
   /* the frames an animation or a switch will show */
   for (i = 0; P_HWAnimRange(i, &istexture, &base, &num); i++)
   {
      int used = 0;
      for (j = 0; j < num && !used; j++)
      {
         if (istexture)
            used = base + j > 0 && base + j < wall_n && wall_tab[base + j].handle;
         else
            used = base + j >= 0 && base + j < flat_n && flat_tab[base + j].handle;
      }
      for (j = 0; j < num && used; j++)
      {
         if (istexture)
            hw_make_wall(base + j);
         else
            hw_make_flat(base + j);
      }
   }
   /* and the ones an ANIMDEFS animation will */
   {
      const int *fr;
      for (i = 0; U_HWZAnim(i, &istexture, &fr, &num); i++)
      {
         int used = 0;
         for (j = 0; j < num && !used; j++)
         {
            if (istexture)
               used = fr[j] > 0 && fr[j] < wall_n && wall_tab[fr[j]].handle;
            else
               used = fr[j] >= 0 && fr[j] < flat_n && flat_tab[fr[j]].handle;
         }
         for (j = 0; j < num && used; j++)
         {
            if (istexture)
               hw_make_wall(fr[j]);
            else
               hw_make_flat(fr[j]);
         }
      }
   }
   /* and Hexen's, which are its own */
   for (i = 0; P_HexenAnimFrame(i, 0, &istexture) != -2; i++)
   {
      int fr, used = 0;
      for (j = 0; !used && (fr = P_HexenAnimFrame(i, j, &istexture)) >= 0; j++)
         used = istexture ? fr > 0 && fr < wall_n && wall_tab[fr].handle
                          : fr < flat_n && flat_tab[fr].handle;
      for (j = 0; used && (fr = P_HexenAnimFrame(i, j, &istexture)) >= 0; j++)
      {
         if (istexture)
            hw_make_wall(fr);
         else
            hw_make_flat(fr);
      }
   }
   for (i = 0; (j = P_HWSwitchTexture(i)) >= 0; i += 2)
   {
      int other = P_HWSwitchTexture(i + 1);
      if (other < 0)
         break;
      if ((j < wall_n && wall_tab[j].handle) || (other < wall_n && wall_tab[other].handle))
      {
         hw_make_wall(j);
         hw_make_wall(other);
      }
   }
   /* sprites: all of them while they fit a budget, as anything can spawn */
   for (i = firstspritelump; i <= lastspritelump; i++)
      sprite_bytes += (unsigned long)W_LumpLength(i);
   if (sprite_bytes * 4 <= 256ul * 1024 * 1024)
   {
      for (i = firstspritelump; i <= lastspritelump; i++)
         if (W_LumpLength(i) > 8)
            HW_TexLump(i);
   }
   else
   {
      thinker_t *th;
      for (th = thinkercap.next; th != &thinkercap; th = th->next)
      {
         if (th->function.arg1 == (void (*)(void *))P_MobjThinker)
         {
            const mobj_t *mo = (const mobj_t *)th;
            if ((unsigned)mo->sprite < (unsigned)numsprites)
            {
               const spritedef_t *sd = &sprites[mo->sprite];
               int f, r;
               for (f = 0; f < sd->numframes; f++)
                  for (r = 0; r < 8; r++)
                     if (sd->spriteframes[f].lump[r] >= 0)
                        HW_TexLump(firstspritelump + sd->spriteframes[f].lump[r]);
            }
         }
      }
   }
   /* the frames of every translated actor the level starts with */
   {
      thinker_t *th;
      for (th = thinkercap.next; th != &thinkercap; th = th->next)
      {
         const mobj_t *mo = (const mobj_t *)th;
         const unsigned char *xl;
         const spritedef_t *sd;
         int f, r;
         if (th->function.arg1 != (void (*)(void *))P_MobjThinker)
            continue;
         xl = HW_ThingXlat(mo);
         if (!xl || (unsigned)mo->sprite >= (unsigned)numsprites)
            continue;
         sd = &sprites[mo->sprite];
         for (f = 0; f < sd->numframes; f++)
            for (r = 0; r < 8; r++)
               if (sd->spriteframes[f].lump[r] >= 0)
                  HW_TexLumpXlat(firstspritelump + sd->spriteframes[f].lump[r], xl);
      }
   }
   /* the bright layer of every texture, flat and sprite made above */
   for (i = 1; i < wall_n; i++)
      if (wall_tab[i].handle)
         hw_make_wall_bright(i);
   for (i = 0; i < numflats && i < flat_n; i++)
      if (flat_tab[i].handle)
         hw_make_flat_bright(i);
   for (i = firstspritelump; i <= lastspritelump && i < lump_n; i++)
      if (lump_tab[i].handle)
         HW_TexLumpBright(i);
   /* the voxel models */
   for (i = 0; i < voxel_n; i++)
      hw_make_voxel(i);
   /* what a decal is drawn with */
   for (i = 0; i < U_DecalCount(); i++)
   {
      const decaldef_t *d = U_DecalDef(i);
      if (!d || d->texnum < 0)
         continue;
      if (d->pic_is_patch)
         HW_TexLump(d->texnum);
      else
         hw_make_wall(d->texnum);
   }
   in_level_load = 0;
}
