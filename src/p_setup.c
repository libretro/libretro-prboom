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
 *  Do all the WAD I/O, get map description,
 *  set up initial state and misc. LUTs.
 *
 *-----------------------------------------------------------------------------*/

#include <math.h>
#include <stddef.h>
#include <stdarg.h>
#include <ctype.h>

#include "p_saveg.h"
#include "config.h"
#include "doomstat.h"
#include "hexen/sn_sonix.h"
#include "hexen/p_anim.h"
#include "hexen/p_acs.h"
#include "hexen/p_spec_hexen.h"
#include "hexen/po_man.h"
#include "p_zacs.h"
#include "p_conversation.h"
#include "m_bbox.h"
#include "m_argv.h"
#include "g_game.h"
#include "w_wad.h"
#include <encodings/crc32.h>
#include "r_main.h"
#include "r_things.h"
#include "r_sky.h"
#include "p_maputl.h"
#include "p_map.h"
#include "hw/hw_rhi.h"
#include "p_setup.h"
#include "p_user.h"
#include "r_decal.h"
#include "u_zanimdefs.h"
#include "u_voxel.h"
#include "u_zsecact.h"
#include "p_ffloor.h"
#include "p_spec.h"
#include "map_format.h"
#include "udmf.h"
#include "p_vslope.h"
#include "p_skybox.h"
#include "p_sectorportal.h"
#include "p_lineportal.h"
#include <encodings/deflate.h>
#include "p_tick.h"
#include "p_enemy.h"
#include "hexen/p_lightning.h"
#include "s_sound.h"
#include "lprintf.h" //jff 10/6/98 for debug outputs
#include "v_video.h"
#include "r_demo.h"
#include "r_fps.h"
#include "u_musinfo.h"

//
// MAP related Lookup tables.
// Store VERTEXES, LINEDEFS, SIDEDEFS, etc.
//

int      numvertexes = 0;
vertex_t *vertexes = NULL;

int      numsegs = 0;
seg_t    *segs = NULL;

int      numsectors = 0;
sector_t *sectors = NULL;

int      numsubsectors = 0;
subsector_t *subsectors = NULL;
dbool level_setup_failed = FALSE;  /* set by P_SetupLevel on an unloadable map */
int      numnodes = 0;
node_t   *nodes = NULL;

int      numlines = 0;
line_t   *lines = NULL;

degenmobj_t *line_org = NULL;   /* where each sounds from: its middle */

int      numsides = 0;
side_t   *sides = NULL;


////////////////////////////////////////////////////////////////////////////////////////////
// figgi 08/21/00 -- constants and globals for glBsp support

#define GL_VERT_OFFSET  4

int     firstglvertex = 0;
dbool   forceOldBsp   = FALSE;

int nodes_glbsp; // version of GLBSP nodes detected, or 0
int nodes_zdbsp; // version of ZDBSP nodes detected, or 0
static dbool nodes_deepbsp; /* the lumps of DeePBSP, with 32-bit numbers */

// figgi 08/21/00 -- glSegs
typedef struct
{
  unsigned short  v1;    // start vertex    (16 bit)
  unsigned short  v2;    // end vertex      (16 bit)
  unsigned short  linedef; // linedef, or -1 for minisegs
  short     side;  // side on linedef: 0 for right, 1 for left
  unsigned short  partner; // corresponding partner seg, or -1 on one-sided walls
} glseg_t;

// fixed 32 bit gl_vert format v2.0+ (glBsp 1.91)
typedef struct
{
  fixed_t x,y;
} mapglvertex_t;

enum
{
   ML_GL_LABEL=0,  // A separator name, GL_ExMx or GL_MAPxx
   ML_GL_VERTS,     // Extra Vertices
   ML_GL_SEGS,     // Segs, from linedefs & minisegs
   ML_GL_SSECT,    // SubSectors, list of segs
   ML_GL_NODES     // GL BSP nodes
};


static float fast_sqrt(float n)
{
#if defined(NO_FAST_SQRT)
  return sqrtf(n);
#else
	float		prev = 0.0f;
	float		cur  = 1.0f;

	if (n == 0)
		return 0;

	while (prev != cur)
	{
		prev = cur;
		cur  = 0.5 * (prev + (n / prev));
	}

	return cur;
#endif
}

//
// P_GetNodesVersion
//

// read identifier (a 4 byte string at the start of a lump)
// passed a lump number and a pointer to 4-byte buffer
// returns NULL if it can't be read, otherwise returns the buffer
static void *ReadIdentifier(int lumpnum, void *buffer)
{
  const void *lump;

  if (W_LumpLength(lumpnum) >= 4
      && (lump = W_CacheLumpNum(lumpnum)))
  {
    memmove(buffer, lump, 4);
    W_UnlockLumpNum(lumpnum);
    return buffer;
  }
  return NULL;
}

// check GL lumps are present (cf. P_CheckLevel)
static dbool   CheckForGLBSPLumps(int gl_lumpnum)
{
  static const char *names[] = { "GL_VERT", "GL_SEGS", "GL_SSECT", "GL_NODES" };
  int i, e;

  for (i = 0, e = ML_GL_VERTS; e <= ML_GL_NODES; i++, e++)
    if (gl_lumpnum + e >= numlumps
        || strncasecmp(lumpinfo[gl_lumpnum + e].name, names[i], 8))
      return FALSE;

  return TRUE;
}

// check for existence of GL (glbsp) nodes and return their version
static int GetGLBSPNodesVersion(int gl_lumpnum)
{
  char vert_id[4], seg_id[4];

  if (ReadIdentifier(gl_lumpnum + ML_GL_VERTS, vert_id))
  {
    if (memcmp(vert_id, "gNd5", 4) == 0)
      return 5;
    else if (memcmp(vert_id, "gNd4", 4) == 0)
      return 4;
    else if (memcmp(vert_id, "gNd2", 4) == 0)
    {
      // version 2 or 3; for 3, the segs start with gNd3
      if (ReadIdentifier(gl_lumpnum + ML_GL_SEGS, seg_id))
      {
        if (memcmp(seg_id, "gNd3", 4) == 0)
          return 3;
        else if (memcmp(seg_id, "gNd", 3) == 0)
          return 0; // unrecognised identifier
      }
      return 2; // no segs identifier, so version 2
    }
    else if (memcmp(vert_id, "gNd", 3) == 0)
      return 0; // unrecognised identifier
  }
  // no vertexes identifier, so version 1
  return 1;
}

// Examine ordinary map nodes, looking for ZDBSP extensions. Return:
// 0: unknown or original BSP
// 1/2: uncompressed/compressed extended (XNOD/ZNOD)
// 3/4: uncompressed/compressed GL (XGLN/ZGLN)
// 5/6: uncompressed/compressed GL2 (XGL2/ZGL2)
static int GetZDBSPNodesVersion(int lumpnum)
{
  char node_id[4], ssec_id[4];

  if (ReadIdentifier(lumpnum + ML_NODES, node_id))
  {
    if (memcmp(node_id, "XNOD", 4) == 0)
      return 1;
    else if (memcmp(node_id, "ZNOD", 4) == 0)
      return 2;
  }
  if (ReadIdentifier(lumpnum + ML_SSECTORS, ssec_id))
  {
    if (memcmp(ssec_id, "XGLN", 4) == 0)
      return 3;
    else if (memcmp(ssec_id, "ZGLN", 4) == 0)
      return 4;
    else if (memcmp(ssec_id, "XGL2", 4) == 0)
      return 5;
    else if (memcmp(ssec_id, "ZGL2", 4) == 0)
      return 6;
  }
  return 0;
}

/* What begins the NODES of a map with more of them, or of segs, than 15
 * and 16 bits count (Eviternity II's MAP24 and MAP36). */
static dbool P_HasDeePBSPNodes(int lump)
{
  char id[8];
  return lump < numlumps && W_ReadLumpHead(lump, id, sizeof(id))
      && !memcmp(id, "xNd4\0\0\0\0", 8);
}

static int32_t rd32s(const uint8_t *p)
{
  return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8)
       | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static int rd16s(const uint8_t *p)
{
  return (int16_t)(p[0] | (p[1] << 8));
}

// P_GetNodesVersion
// sets nodes_glbsp and nodes_zdbsp from Check{GL,ZD}BSPNodesVersion
// sets level_error on unknown/unsupported data
static void P_GetNodesVersion(int lumpnum, int gl_lumpnum)
{
  int version;
  int valid_gl = 0, valid_bsp = 0;

  nodes_glbsp = nodes_zdbsp = 0; // reset from previous map
  nodes_deepbsp = P_HasDeePBSPNodes(lumpnum + ML_NODES);

  // check for GL nodes, if available/compatible
  if (gl_lumpnum > lumpnum // A map's GL nodes are unlikely to preceed it.
      && !forceOldBsp // FIXME why isn't this a comp_option?
      && compatibility_level >= prboom_2_compatibility)
  {
    if (!CheckForGLBSPLumps(gl_lumpnum)) // do all required lumps exist?
      lprintf(LO_WARN,
              "P_GetNodesVersion: missing or invalid GLBSP nodes\n");
    else
    {
      // All lumps exist - try to read them, and get the version.
      switch (version = GetGLBSPNodesVersion(gl_lumpnum))
      {
      case 1: case 2:
        // supported versions of GL nodes are v1 and v2 (don't forget v1!)
        nodes_glbsp = version;
        valid_gl = 1;
        break;

      case 3: case 4: case 5:
        // unsupported version of GL nodes - try to fall back to BSP
        lprintf(LO_WARN,
                "P_GetNodesVersion: GLBSP v%d nodes not supported\n",
                version);
        break;

      default:
        lprintf(LO_WARN,
                "P_GetNodesVersion: unknown GLBSP nodes version\n");
        break;
      }
    }
  }

  switch (version = GetZDBSPNodesVersion(lumpnum))
  {
  case 3: case 4: case 5: case 6:
    lprintf(LO_WARN,
            "P_GetNodesVersion: ZDBSP %cGL%c nodes not supported\n",
            ((version % 2 == 1) ? 'X' : 'Z'), ((version >= 5) ? '2' : 'N'));
    break;

  case 0:
  case 1: // XNOD
  case 2: /* ZNOD: the same, compressed */
    nodes_zdbsp = version != 0;
    valid_bsp = 1;
    break;
  }

  /* Nothing usable.  I_Error only reports here, so saying so and
   * carrying on left P_SetupLevel to run the classic subsector / node /
   * seg loaders over lumps the switches above have just identified as
   * something else -- a ZDBSP GL image parsed as vanilla subsectors,
   * which is a crash rather than a bad render.  Decline the level
   * instead; G_DoLoadLevel already acts on the flag. */
  if (!valid_gl && !valid_bsp)
  {
    I_Error("P_GetNodesVersion: cannot find supported nodes");
    level_setup_failed = TRUE;
  }
}

////////////////////////////////////////////////////////////////////////////////////////////


// BLOCKMAP
// Created from axis aligned bounding box
// of the map, a rectangular array of
// blocks of size ...
// Used to speed up collision detection
// by spatial subdivision in 2D.
//
// Blockmap size.

int       bmapwidth, bmapheight;  // size in mapblocks

// killough 3/1/98: remove blockmap limit internally:
long      *blockmap;              // was short -- killough

// offsets in blockmap are from here
long      *blockmaplump;          // was short -- killough

fixed_t   bmaporgx, bmaporgy;     // origin of block map

mobj_t    **blocklinks;           // for thing chains

//
// REJECT
// For fast sight rejection.
// Speeds up enemy AI by skipping detailed
//  LineOf Sight calculation.
// Without the special effect, this could
// be used as a PVS lookup as well.
//

static int rejectlump = -1;// cph - store reject lump num if cached
const uint8_t *rejectmatrix; // cph - const*

// Maintain single and multi player starting spots.

// 1/11/98 killough: Remove limit on deathmatch starts
mapthing_t *deathmatchstarts;      // killough
size_t     num_deathmatchstarts;   // killough

mapthing_t *deathmatch_p;
mapthing_t playerstarts[MAX_PLAYER_STARTS][MAXPLAYERS];

/*
=================
=
= P_LoadVertexes
=
=================
*/
static void P_LoadVertexes (int lump)
{
  const mapvertex_t *data;
  int i;
  mapvertex_t *ml;
  vertex_t *li;

  numvertexes = W_LumpLength(lump) / sizeof(mapvertex_t);
  vertexes = Z_Malloc(numvertexes*sizeof(vertex_t),PU_LEVEL,0);
  data = (const mapvertex_t *)W_CacheLumpNum(lump);

  ml = (mapvertex_t*)data;
  li = vertexes;
  /* Copy and convert vertex coordinates,
   * internal representation as fixed.
   * (Here and at every SHORT()/mapthing coordinate conversion:
   * *FRACUNIT rather than <<FRACBITS, because the operands are
   * negative for most map geometry and left-shifting a negative
   * value is undefined (C99 6.5.7).  The multiply compiles to the
   * same shift with defined semantics.) */
  for (i=0; i < numvertexes; i++, li++, ml++)
  {
     li->x = SHORT(ml->x)*FRACUNIT;
     li->y = SHORT(ml->y)*FRACUNIT;
  }

  /* Free buffer memory. */
  W_UnlockLumpNum(lump);
}

/*******************************************
 * Name     : P_LoadVertexes2        *
 * modified : 09/18/00, adapted for PrBoom *
 * author   : figgi              *
 * what   : support for gl nodes       *
 *******************************************/

// figgi -- FIXME: Automap showes wrong zoom boundaries when starting game
//           when P_LoadVertexes2 is used with classic BSP nodes.

static void P_LoadVertexes2(int lump, int gllump)
{
  const uint8_t      *gldata;
  int                 i;
  const mapvertex_t*  ml;

  firstglvertex = W_LumpLength(lump) / sizeof(mapvertex_t);
  numvertexes   = W_LumpLength(lump) / sizeof(mapvertex_t);

  if (gllump >= 0)  // check for glVertices
  {
    gldata = W_CacheLumpNum(gllump);

    if (nodes_glbsp == 2) // 32 bit GL_VERT format (16.16 fixed)
    {
      const mapglvertex_t*  mgl;

      numvertexes += (W_LumpLength(gllump) - GL_VERT_OFFSET)/sizeof(mapglvertex_t);
      vertexes   = Z_Malloc (numvertexes*sizeof(vertex_t),PU_LEVEL,0);
      mgl      = (const mapglvertex_t *) (gldata + GL_VERT_OFFSET);

      for (i = firstglvertex; i < numvertexes; i++)
      {
        vertexes[i].x = mgl->x;
        vertexes[i].y = mgl->y;
        mgl++;
      }
    }
    else
    {
      numvertexes += W_LumpLength(gllump)/sizeof(mapvertex_t);
      vertexes     = Z_Malloc (numvertexes*sizeof(vertex_t),PU_LEVEL,0);
      ml       = (const mapvertex_t *)gldata;

      for (i = firstglvertex; i < numvertexes; i++)
      {
        vertexes[i].x = SHORT(ml->x)*FRACUNIT;
        vertexes[i].y = SHORT(ml->y)*FRACUNIT;
        ml++;
      }
    }
    W_UnlockLumpNum(gllump);
  }

  ml = (const mapvertex_t*) W_CacheLumpNum(lump);

  for (i=0; i < firstglvertex; i++)
  {
    vertexes[i].x = SHORT(ml->x)*FRACUNIT;
    vertexes[i].y = SHORT(ml->y)*FRACUNIT;
    ml++;
  }
  W_UnlockLumpNum(lump);
}


/*******************************************
 * created  : 08/13/00             *
 * modified : 09/18/00, adapted for PrBoom *
 * author   : figgi              *
 * what   : basic functions needed for   *
 *            computing  gl nodes      *
 *******************************************/

static int checkGLVertex(int num)
{
  if (num & 0x8000)
    num = (num&0x7FFF)+firstglvertex;
  return num;
}


static float GetDistance(int dx, int dy)
{
  float fx = (float)(dx)/FRACUNIT, fy = (float)(dy)/FRACUNIT;
  return fast_sqrt(fx*fx + fy*fy);
}


static int GetOffset(vertex_t *v1, vertex_t *v2)
{
  float a, b;
  int r;
  a = (float)WRAP_SUB(v1->x, v2->x) / (float)FRACUNIT;
  b = (float)WRAP_SUB(v1->y, v2->y) / (float)FRACUNIT;
  r = (int)(fast_sqrt(a*a+b*b) * (float)FRACUNIT);
  return r;
}



/*
=================
=
= P_LoadSegs
=
=================
*/

static void P_LoadSegs (int lump)
{
  int  i;
  const uint8_t *data; // cph - const
  /* DeePBSP's have both vertices as 32 bits, and are else the same */
  const int size = nodes_deepbsp ? 16 : (int)sizeof(mapseg_t);
  const int rest = nodes_deepbsp ? 8 : 4;

  numsegs = W_LumpLength(lump) / size;
  segs = Z_Calloc(numsegs,sizeof(seg_t),PU_LEVEL,0);
  data = (const uint8_t *)W_CacheLumpBytes(lump); // cph - wad lump handling updated

  if ((!data) || (!numsegs))
  {
    I_Error("P_LoadSegs: no segs in level");
    level_setup_failed = TRUE;
  }

  for (i=0; i<numsegs; i++)
    {
      seg_t *li = segs+i;
      const uint8_t *ml = data + (size_t)i * size;
      const unsigned int v1 = nodes_deepbsp ? (unsigned int)rd32s(ml)
                                            : (uint16_t)rd16s(ml);
      const unsigned int v2 = nodes_deepbsp ? (unsigned int)rd32s(ml + 4)
                                            : (uint16_t)rd16s(ml + 2);
      const unsigned int linedef = (uint16_t)rd16s(ml + rest + 2);
      const int side = rd16s(ml + rest + 4);
      line_t *ldef;

      /* Every index below comes out of the lump.  The extended-node
       * parsers check theirs; this path, which every vanilla map takes,
       * checked none -- and side indexes sidenum[], a two-element array,
       * so a seg claiming side 5000 reads well past the linedef. */
      if (   v1 >= (unsigned int)numvertexes
          || v2 >= (unsigned int)numvertexes
          || linedef >= (unsigned int)numlines
          || side < 0 || side > 1)
      {
        I_Error("P_LoadSegs: seg %i names vertex/linedef/side outside the "
                "map", i);
        level_setup_failed = TRUE;
        return;
      }

      li->v1 = &vertexes[v1];
      li->v2 = &vertexes[v2];

      li->miniseg = FALSE; // figgi -- there are no minisegs in classic BSP nodes
      li->length  = GetDistance(WRAP_SUB(li->v2->x, li->v1->x), WRAP_SUB(li->v2->y, li->v1->y));
      /* *65536, not <<16: seg angles/offsets are negative shorts on
       * most maps and shifting them is undefined; the multiply wraps
       * to the identical bit pattern (-32768*65536 == INT_MIN). */
      li->angle = rd16s(ml + rest)*65536;
      li->offset = rd16s(ml + rest + 6)*65536;
      ldef = &lines[linedef];
      li->linedef = ldef;

      /* cph 2006/09/30 - our frontsector can be the second side of the
       * linedef, so must check for NO_INDEX in case we are incorrectly
       * referencing the back of a 1S line.  The sidedef pointer must
       * respect the same check: &sides[NO_INDEX] is a wild non-NULL
       * pointer that P_GroupLines' NULL test cannot catch (chex3.wad's
       * nodes put a seg on the back of a one-sided line, issue #86).
       * Substitute sidedef 0, after killough's linedef fixups -- a
       * wrong texture in a broken spot beats a crash, and it keeps the
       * subsector -> sector resolution alive when this is the
       * subsector's only seg. */
      if (ldef->sidenum[side] == NO_INDEX)
      {
        lprintf(LO_WARN, "P_LoadSegs: front of seg %i has no sidedef\n", i);
        li->sidedef = &sides[0];
        li->frontsector = sides[0].sector;
      }
      else
      {
        li->sidedef = &sides[ldef->sidenum[side]];
        li->frontsector = sides[ldef->sidenum[side]].sector;
      }

      if (ldef->flags & ML_TWOSIDED && ldef->sidenum[side^1]!=NO_INDEX)
        li->backsector = sides[ldef->sidenum[side^1]].sector;
      else
        li->backsector = 0;
    }

  W_UnlockLumpBytes(lump); // cph - release the data
}

/*******************************************
 * Name     : P_LoadGLSegs           *
 * created  : 08/13/00             *
 * modified : 09/18/00, adapted for PrBoom *
 * author   : figgi              *
 * what   : support for gl nodes       *
 *******************************************/
static void P_LoadGLSegs(int lump)
{
  int     i;
  const glseg_t   *ml;
  line_t    *ldef;

  numsegs = W_LumpLength(lump) / sizeof(glseg_t);
  segs = Z_Malloc(numsegs * sizeof(seg_t), PU_LEVEL, 0);
  memset(segs, 0, numsegs * sizeof(seg_t));
  ml = (const glseg_t*)W_CacheLumpNum(lump);

  if ((!ml) || (!numsegs))
  {
    I_Error("P_LoadGLSegs: no glsegs in level");
    level_setup_failed = TRUE;
  }

  for(i = 0; i < numsegs; i++)
  {             // check for gl-vertices
    if (   checkGLVertex(SHORT(ml->v1)) >= numvertexes
        || checkGLVertex(SHORT(ml->v2)) >= numvertexes
        || checkGLVertex(SHORT(ml->v1)) < 0 || checkGLVertex(SHORT(ml->v2)) < 0
        || (ml->linedef != (unsigned short)-1
            && (ml->linedef >= numlines || ml->side < 0 || ml->side > 1)))
    {
      I_Error("P_LoadGLSegs: seg %i names vertex/linedef/side outside the map", i);
      level_setup_failed = TRUE;
      return;
    }
    segs[i].v1 = &vertexes[checkGLVertex(SHORT(ml->v1))];
    segs[i].v2 = &vertexes[checkGLVertex(SHORT(ml->v2))];

    if(ml->linedef != (unsigned short)-1) // skip minisegs
    {
      ldef = &lines[ml->linedef];
      segs[i].linedef = ldef;
      segs[i].miniseg = FALSE;
      segs[i].angle = R_PointToAngle2(segs[i].v1->x,segs[i].v1->y,segs[i].v2->x,segs[i].v2->y);

      /* missing side: substitute sidedef 0, as in P_LoadSegs (issue #86) */
      if (ldef->sidenum[ml->side] == NO_INDEX)
      {
        lprintf(LO_WARN, "P_LoadGLSegs: front of seg %i has no sidedef\n", i);
        segs[i].sidedef = &sides[0];
        segs[i].frontsector = sides[0].sector;
      }
      else
      {
        segs[i].sidedef = &sides[ldef->sidenum[ml->side]];
        segs[i].frontsector = sides[ldef->sidenum[ml->side]].sector;
      }
      segs[i].length  = GetDistance(WRAP_SUB(segs[i].v2->x, segs[i].v1->x), WRAP_SUB(segs[i].v2->y, segs[i].v1->y));
      if (ldef->flags & ML_TWOSIDED)
        segs[i].backsector = sides[ldef->sidenum[ml->side^1]].sector;
      else
        segs[i].backsector = 0;

      if (ml->side)
        segs[i].offset = GetOffset(segs[i].v1, ldef->v2);
      else
        segs[i].offset = GetOffset(segs[i].v1, ldef->v1);
    }
    else
    {
      segs[i].miniseg = TRUE;
      segs[i].angle  = 0;
      segs[i].offset  = 0;
      segs[i].length  = 0;
      segs[i].linedef = NULL;
      segs[i].sidedef = NULL;
      segs[i].frontsector = NULL;
      segs[i].backsector  = NULL;
    }
    ml++;
  }
  W_UnlockLumpNum(lump);
}

//
// P_LoadSubsectors
//
// killough 5/3/98: reformatted, cleaned up

static void P_LoadSubsectors (int lump)
{
  const uint8_t *data;
  int  i;
  /* DeePBSP's have the first seg as 32 bits */
  const int size = nodes_deepbsp ? 6 : (int)sizeof(mapsubsector_t);
  subsector_t *ss;

  numsubsectors = W_LumpLength (lump) / size;
  subsectors = Z_Calloc(numsubsectors,sizeof(subsector_t),PU_LEVEL,0);
  data = (const uint8_t *)W_CacheLumpBytes(lump);

  if ((!data) || (!numsubsectors))
  {
    I_Error("P_LoadSubsectors: no subsectors in level");
    level_setup_failed = TRUE;
  }

  ss = subsectors;
  for (i=0; i<numsubsectors; i++, ss++)
  {
    const uint8_t *ms = data + (size_t)i * size;
    ss->numlines  = (uint16_t)rd16s(ms);
    ss->firstline = nodes_deepbsp ? rd32s(ms + 2) : (uint16_t)rd16s(ms + 2);
  }

  W_UnlockLumpBytes(lump); // cph - release the data
}

/*
=================
=
= P_LoadSectors
=
=================
*/

static void P_LoadSectors (int lump)
{
  const uint8_t *data; // cph - const*
  int  i;

  numsectors = W_LumpLength (lump) / sizeof(mapsector_t);
  sectors = Z_Calloc (numsectors,sizeof(sector_t),PU_LEVEL,0);
  data = W_CacheLumpNum (lump); // cph - wad lump handling updated
  R_StartSyntheticFlats();

  for (i=0; i<numsectors; i++)
    {
      sector_t *ss = sectors + i;
      const mapsector_t *ms = (const mapsector_t *) data + i;

      // [kb] for R_FixWiggle()
		ss->cachedheight = 0;
      ss->floorheight = SHORT(ms->floorheight)*FRACUNIT;
      ss->ceilingheight = SHORT(ms->ceilingheight)*FRACUNIT;
      ss->floorpic = R_FlatNumForName(ms->floorpic);
      ss->ceilingpic = R_FlatNumForName(ms->ceilingpic);
      ss->lightlevel = SHORT(ms->lightlevel);
      ss->special = SHORT(ms->special);
      ss->oldspecial = SHORT(ms->special);
      ss->tag = SHORT(ms->tag);
      ss->thinglist = NULL;
      ss->touching_thinglist = NULL;            // phares 3/14/98

      ss->nextsec = -1; //jff 2/26/98 add fields to support locking out
      ss->prevsec = -1; // stair retriggering until build completes

      // killough 3/7/98:
      ss->floor_xoffs = 0;
      ss->floor_yoffs = 0;      // floor and ceiling flats offsets
      ss->ceiling_xoffs = 0;
      ss->ceiling_yoffs = 0;
      ss->heightsec = -1;       // sector used to get floor and ceiling height
      ss->floorlightsec = -1;   // sector used to get floor lighting
      // killough 3/7/98: end changes

      // killough 4/11/98 sector used to get ceiling lighting:
      ss->ceilinglightsec = -1;

      // killough 4/4/98: colormaps:
      ss->bottommap = ss->midmap = ss->topmap = 0;

      // killough 10/98: sky textures coming from sidedefs:
      ss->sky = 0;
    }

  W_UnlockLumpNum(lump); // cph - release the data
  R_LevelSyntheticFlats();
}

/*
=================
=
= P_LoadNodes
=
=================
*/

static dbool P_NodeChildrenInRange(const node_t *node, int nnodes);

static void P_LoadNodes (int lump)
{
  const uint8_t *data; // cph - const*
  int  i;
  /* DeePBSP's come after eight bytes and have the children as 32 bits */
  const int size = nodes_deepbsp ? 32 : (int)sizeof(mapnode_t);

  numnodes = (W_LumpLength (lump) - (nodes_deepbsp ? 8 : 0)) / size;
  nodes = Z_Malloc (numnodes*sizeof(node_t),PU_LEVEL,0);
  data = W_CacheLumpBytes (lump); // cph - wad lump handling updated
  if (data && nodes_deepbsp)
    data += 8;

  if ((!data) || (!numnodes))
  {
    // allow trivial maps
    if (numsubsectors == 1)
      lprintf(LO_INFO,
          "P_LoadNodes: trivial map (no nodes, one subsector)\n");
    else
    {
      I_Error("P_LoadNodes: no nodes in level");
      level_setup_failed = TRUE;
    }
  }

  for (i=0; i<numnodes; i++)
    {
      node_t *no = nodes + i;
      const uint8_t *mn = data + (size_t)i * size;
      int j;

      no->x = rd16s(mn)*FRACUNIT;
      no->y = rd16s(mn + 2)*FRACUNIT;
      no->dx = rd16s(mn + 4)*FRACUNIT;
      no->dy = rd16s(mn + 6)*FRACUNIT;

      for (j=0 ; j<2 ; j++)
        {
          int k;
          no->children[j] = nodes_deepbsp
                          ? (unsigned int)rd32s(mn + 24 + j * 4)
                          : (uint16_t)rd16s(mn + 24 + j * 2);

          // account for children's promotion to 32 bits
          if (nodes_deepbsp)
            ; /* they are */
          else if (no->children[j] == 0xffff)
            no->children[j] = 0xffffffff;
          else if (no->children[j] & 0x8000) // old NF_SUBSECTOR
            no->children[j] = (no->children[j] &~ 0x8000) | NF_SUBSECTOR;

          for (k=0 ; k<4 ; k++)
            no->bbox[j][k] = rd16s(mn + 8 + (j * 4 + k) * 2)*FRACUNIT;
        }

      /* R_PointInSubsector walks these before anything else touches the
       * level; the extended parsers check them, this one did not. */
      if (!P_NodeChildrenInRange(no, numnodes))
      {
        I_Error("P_LoadNodes: node %i names a missing child", i);
        level_setup_failed = TRUE;
        return;
      }
    }

  W_UnlockLumpBytes(lump); // cph - release the data
}

/* Both return FALSE on a lump that does not describe what it claims;
 * P_LoadUDMFNodes then declines the level. */
static dbool P_LoadXNOD(const uint8_t *data, int len);
static dbool P_LoadXGLNodes(const uint8_t *data, int len, int glver);

/* Every read below is preceded by a check that the bytes are there, and
 * every count by a check that the records it promises fit in what is
 * left.  The node lump is content: its counts and indices are supplied
 * by whoever built the wad, and until now len was decremented on each
 * read and never tested, so a truncated or hostile lump walked off the
 * end of it.  The index checks that did exist raised I_Error, which
 * only reports in this port, so the read they guarded went ahead
 * anyway. */
/* The lump's records are not machine words -- an XNOD seg is 11 bytes --
 * so every field after the first sits at whatever alignment the record
 * before it left.  Casting the byte pointer to int/short and
 * dereferencing is undefined, and on the strict-alignment targets
 * libretro builds for it faults or returns a rotated word rather than
 * the value.  Assemble from bytes instead, which also states the
 * little-endian on-disk order outright instead of leaving it to
 * LONG()/SHORT() and the host's endianness. */
#define XNOD_U32(p) ((uint32_t)(p)[0]        | ((uint32_t)(p)[1] << 8) | \
                    ((uint32_t)(p)[2] << 16) | ((uint32_t)(p)[3] << 24))
#define XNOD_U16(p) ((uint16_t)((uint32_t)(p)[0] | ((uint32_t)(p)[1] << 8)))

#define XNOD_NEED(n)  do { if ((int64_t)(n) > (int64_t)len) return FALSE; } while (0)
#define XNOD_COUNT(c, recsz) \
   do { if ((c) < 0 || (int64_t)(c) * (int64_t)(recsz) > (int64_t)len) return FALSE; } while (0)

/* P_DecompressZNodes -- inflate a zlib-compressed (Z*) extended-node lump
 * into a freshly allocated buffer.  The compressed ZDBSP node formats are
 * the uncompressed payload wrapped in standard zlib (RFC 1950); decompress
 * here, then the same X* parser runs over the result.  The decompressed
 * size is not stored, so grow the output buffer as inflate fills it.
 * Returns a malloc'd buffer (caller frees) and writes its length to *outlen,
 * or NULL on failure. */
static uint8_t *P_DecompressZNodes(const uint8_t *in, int inlen, int *outlen)
{
  void    *zs;
  uint8_t *out;
  size_t   cap, used, in_left;
  int      r;

  if (inlen <= 0)
    return NULL;

  /* First guess at the inflated size; grown on demand below.  size_t math
   * avoids the int overflow a very large lump could otherwise hit. */
  cap = (size_t)inlen * 4;
  if (cap < 4096)
    cap = 4096;
  out = (uint8_t *)malloc(cap);
  if (!out)
    return NULL;

  zs = rinflate_new(15);                        /* zlib-wrapped stream */
  if (!zs)
  {
    free(out);
    return NULL;
  }

  /* Inflate, doubling the output buffer each time it fills before the
   * stream ends.  rinflate suspends (NEXT) when the output window is
   * exhausted; re-present the remaining input and a fresh window each
   * iteration. */
  used    = 0;
  in_left = (size_t)inlen;
  for (;;)
  {
    size_t rd = 0, wr = 0;

    rinflate_set_in(zs, in + ((size_t)inlen - in_left), in_left);
    rinflate_set_out(zs, out + used, cap - used);
    r        = rinflate_process(zs, &rd, &wr);
    in_left -= rd;
    used    += wr;

    if (r == RDEFLATE_PROCESS_END)
      break;
    if (r != RDEFLATE_PROCESS_NEXT || (rd == 0 && wr == 0 && used < cap))
    {
      rinflate_free(zs);                        /* malformed or truncated */
      free(out);
      return NULL;
    }
    if (used == cap)
    {
      uint8_t *grown = (uint8_t *)realloc(out, cap * 2);
      if (!grown)
      {
        rinflate_free(zs);
        free(out);
        return NULL;
      }
      out  = grown;
      cap *= 2;
    }
  }

  rinflate_free(zs);
  *outlen = (int)used;
  return out;
}

/* P_LoadUDMFNodes -- dispatch a ZDBSP extended-node lump by signature.
 *
 * Recognises all eight ZDBSP formats: the non-GL XNOD/ZNOD and the GL
 * XGLN/XGL2/XGL3 (and their Z-compressed counterparts).  Uncompressed
 * lumps are parsed in place; compressed ones are inflated first.  Returns
 * TRUE on success, FALSE if the signature is unknown or decompression
 * fails (the caller then declines the level). */
static dbool P_LoadUDMFNodes(int lump)
{
  const uint8_t *lumpdata = W_CacheLumpBytes(lump);
  int lumplen = W_LumpLength(lump);
  char id[4];
  dbool compressed = FALSE;
  int glver = -1;            /* -1 == non-GL (XNOD), else GL version 1..3 */
  uint8_t *decomp = NULL;
  const uint8_t *data;
  int len;

  if (lumplen < 4 || !lumpdata)
  {
    W_UnlockLumpBytes(lump);
    return FALSE;
  }
  memcpy(id, lumpdata, 4);

  if      (!memcmp(id, "XNOD", 4)) { glver = -1; compressed = FALSE; }
  else if (!memcmp(id, "ZNOD", 4)) { glver = -1; compressed = TRUE;  }
  else if (!memcmp(id, "XGLN", 4)) { glver =  1; compressed = FALSE; }
  else if (!memcmp(id, "ZGLN", 4)) { glver =  1; compressed = TRUE;  }
  else if (!memcmp(id, "XGL2", 4)) { glver =  2; compressed = FALSE; }
  else if (!memcmp(id, "ZGL2", 4)) { glver =  2; compressed = TRUE;  }
  else if (!memcmp(id, "XGL3", 4)) { glver =  3; compressed = FALSE; }
  else if (!memcmp(id, "ZGL3", 4)) { glver =  3; compressed = TRUE;  }
  else
  {
    W_UnlockLumpBytes(lump);
    return FALSE;            /* unknown node format */
  }

  if (compressed)
  {
    /* The 4-byte signature is not part of the zlib stream; inflate the
     * remainder.  The parsers now expect data already past the signature,
     * so the inflated body is handed straight to them -- no extra copy. */
    int dlen = 0;
    decomp = P_DecompressZNodes(lumpdata + 4, lumplen - 4, &dlen);
    if (!decomp)
    {
      W_UnlockLumpBytes(lump);
      return FALSE;
    }
    data = decomp;
    len  = dlen;
  }
  else
  {
    /* Skip the signature; parsers expect post-header data. */
    data = lumpdata + 4;
    len  = lumplen - 4;
  }

  {
    dbool ok = (glver < 0) ? P_LoadXNOD(data, len)
                           : P_LoadXGLNodes(data, len, glver);

    if (decomp)
      free(decomp);
    W_UnlockLumpBytes(lump);
    return ok;
  }
}

//
// P_LoadXNOD - load uncompressed ZDBSP nodes
//
static dbool P_LoadXNOD(const uint8_t *data, int len)
{
  int i, numorgvert, numnewvert, first_seg = 0;
  vertex_t *newvert;

  /* data points just past the 4-byte signature (the dispatcher advanced it,
   * or it is the inflated body which has no signature). */
  XNOD_NEED(8);
  numorgvert = (int)XNOD_U32(data); data += 4; len -= 4;
  numnewvert = (int)XNOD_U32(data); data += 4; len -= 4;

  /* numorgvert has to match the VERTEXES lump already loaded; the
   * builder wrote it from that same map. */
  if (numorgvert != numvertexes)
    return FALSE;
  XNOD_COUNT(numnewvert, 8);

  newvert = Z_Realloc(vertexes,
                      (numorgvert+numnewvert)*sizeof(*newvert),
                      PU_LEVEL, NULL);

  for (i = 0; i < numnewvert; i++)
  {
    vertex_t *v = newvert + numorgvert + i;

    v->x = (fixed_t)XNOD_U32(data); data += 4; len -= 4;
    v->y = (fixed_t)XNOD_U32(data); data += 4; len -= 4;
  }

  if (newvert != vertexes)
  {
    for (i = 0; i < numlines; i++) {
      lines[i].v1 = newvert + (lines[i].v1 - vertexes);
      lines[i].v2 = newvert + (lines[i].v2 - vertexes);
    }
    vertexes = newvert;
  }
  newvert = vertexes + numorgvert;
  numvertexes = numorgvert + numnewvert;

  XNOD_NEED(4);
  numsubsectors = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
  XNOD_COUNT(numsubsectors, 4);
  subsectors = Z_Calloc(numsubsectors, sizeof(*subsectors), PU_LEVEL, NULL);

  for (i = 0; i < numsubsectors; i++) {
    subsectors[i].firstline = first_seg;
    subsectors[i].numlines = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
    if (subsectors[i].numlines < 0)
      return FALSE;
    first_seg = WRAP_ADD(first_seg, subsectors[i].numlines);
    if (first_seg < 0)                  /* the counts summed past INT_MAX */
      return FALSE;
  }

  XNOD_NEED(4);
  numsegs = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
  XNOD_COUNT(numsegs, 11);              /* v1 + v2 + linedef + side */
  segs = Z_Calloc(numsegs, sizeof(*segs), PU_LEVEL, NULL);

  for (i = 0; i < numsegs; i++)
  {
    unsigned int v1, v2;
    unsigned short ld;
    unsigned char side;
    seg_t *seg;
    line_t *line;

    v1 = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
    v2 = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
    ld = XNOD_U16(data); data += 2; len -= 2;
    side = *(const unsigned char *)data; data += 1; len -= 1;

    /* Indices straight out of the lump, used below to walk vertexes,
     * lines and sides.  XGL nodes checked the linedef and side (through
     * an I_Error that does not stop); the plain XNOD path checked
     * nothing at all. */
    if (v1 >= (unsigned int)numvertexes || v2 >= (unsigned int)numvertexes)
      return FALSE;
    if (ld >= numlines || side > 1)
      return FALSE;

    seg = segs + i;
    line = lines + ld;

    if (line->sidenum[side] == NO_INDEX
        || line->sidenum[side] >= numsides)
      return FALSE;

    seg->v1 = vertexes + v1;
    seg->v2 = vertexes + v2;
    seg->miniseg = FALSE;
    seg->length = GetDistance(WRAP_SUB(seg->v2->x, seg->v1->x),
                              WRAP_SUB(seg->v2->y, seg->v1->y));
    seg->angle = R_PointToAngle2(seg->v1->x, seg->v1->y,
                                 seg->v2->x, seg->v2->y);
    seg->linedef = line;
    seg->sidedef = sides + line->sidenum[side];
    seg->frontsector = seg->sidedef->sector;
    seg->backsector = ((line->flags & ML_TWOSIDED
                        && line->sidenum[side^1] != NO_INDEX)
                       ? sides[line->sidenum[side^1]].sector
                       : NULL);
    seg->offset = (fixed_t)(FRACUNIT *
      (side == 0
       // Right side - offset is distance from start of line to start of seg
       ? GetDistance(WRAP_SUB(line->v1->x, seg->v1->x), WRAP_SUB(line->v1->y, seg->v1->y))
       // Left side - offset is distance from end of line to start of seg
       : GetDistance(WRAP_SUB(line->v2->x, seg->v1->x), WRAP_SUB(line->v2->y, seg->v1->y))
      ));
  }

  XNOD_NEED(4);
  numnodes = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
  XNOD_COUNT(numnodes, 8 + 16 + 8);
  nodes = Z_Calloc(numnodes, sizeof(*nodes), PU_LEVEL, NULL);

  for (i = 0; i < numnodes; i++)
  {
    node_t *node = nodes + i;
    int j, k;

    node->x = (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;
    node->y = (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;
    node->dx = (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;
    node->dy = (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;

    for (j = 0; j < 2; j++) {
      for (k = 0; k < 4; k++) {
        node->bbox[j][k] =
          (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;
      }
    }

    for (j = 0; j < 2; j++) {
      node->children[j] = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
    }
    if (!P_NodeChildrenInRange(node, numnodes))
      return FALSE;
  }

  return TRUE;
}


/* A node's children are indices too: the high bit marks a subsector,
 * otherwise it is another node.  R_PointInSubsector walks these before
 * anything else touches the level, so an out-of-range one is dereferenced
 * long before a renderer could notice. */
static dbool P_NodeChildrenInRange(const node_t *node, int nnodes)
{
  int j;
  for (j = 0; j < 2; j++)
  {
    unsigned int c = node->children[j];
    if (c & NF_SUBSECTOR)
    {
      if ((int)(c & ~NF_SUBSECTOR) >= numsubsectors)
        return FALSE;
    }
    else if ((int)c >= nnodes)
      return FALSE;
  }
  return TRUE;
}

/* Whether no node is come to twice from the last one: what goes down the tree
 * never comes out of one that leads back to itself. */
static dbool P_NodesAreATree(void)
{
  int    j, n = 0;
  dbool  ok = TRUE;
  int   *todo;
  byte  *seen;

  if (numnodes < 1)
    return TRUE;
  todo = malloc((numnodes + 1) * sizeof(*todo));
  seen = calloc(numnodes, 1);
  if (todo && seen)
  {
    todo[n++] = numnodes - 1;
    seen[numnodes - 1] = 1;
  }
  while (n && ok)
  {
    const node_t *node = &nodes[todo[--n]];
    for (j = 0; j < 2; j++)
    {
      const unsigned int c = node->children[j];
      if (c & NF_SUBSECTOR)
        continue;
      if (seen[c])
        ok = FALSE;
      else
      {
        seen[c]   = 1;
        todo[n++] = (int) c;
      }
    }
  }
  free(todo);
  free(seen);
  return ok;
}

/* P_LoadXGLNodes -- load uncompressed ZDoom GL extended nodes.
 *
 * Handles the three uncompressed GL node formats by version:
 *   glver 1 -> XGLN : seg linedef is 16-bit, node is 16-bit
 *   glver 2 -> XGL2 : seg linedef is 32-bit, node is 16-bit
 *   glver 3 -> XGL3 : seg linedef is 32-bit, node is 32-bit fixed
 *
 * GL segs differ from plain XNOD segs in two ways that matter here:
 *  - only the seg's first vertex (v1) is stored; v2 is the *next* seg's v1
 *    within the same subsector, wrapping the last seg back to the first
 *    (subsectors are closed convex polygons);
 *  - a linedef index of all-ones marks a miniseg (a partition-line fragment
 *    with no real linedef), which the renderer skips.
 *
 * Byte-stepped rather than cast through packed structs, to stay portable
 * under MSVC C89 (matching P_LoadXNOD).
 */
static dbool P_LoadXGLNodes(const uint8_t *data, int len, int glver)
{
  int i, j;
  int numorgvert, numnewvert, first_seg = 0;
  vertex_t *newvert;
  int line_is_32 = (glver >= 2);
  int node_is_32 = (glver >= 3);
  unsigned int miniseg_sentinel = line_is_32 ? 0xffffffffu : 0xffffu;

  /* data points just past the 4-byte signature (see P_LoadXNOD note). */

  /* --- vertices: original count + builder-added vertices --- */
  XNOD_NEED(8);
  numorgvert = (int)XNOD_U32(data); data += 4; len -= 4;
  numnewvert = (int)XNOD_U32(data); data += 4; len -= 4;

  if (numorgvert != numvertexes)
    return FALSE;
  XNOD_COUNT(numnewvert, 8);

  newvert = Z_Realloc(vertexes,
                      (numorgvert + numnewvert) * sizeof(*newvert),
                      PU_LEVEL, NULL);

  for (i = 0; i < numnewvert; i++)
  {
    vertex_t *v = newvert + numorgvert + i;
    v->x = (fixed_t)XNOD_U32(data); data += 4; len -= 4;
    v->y = (fixed_t)XNOD_U32(data); data += 4; len -= 4;
  }

  if (newvert != vertexes)
  {
    for (i = 0; i < numlines; i++)
    {
      lines[i].v1 = newvert + (lines[i].v1 - vertexes);
      lines[i].v2 = newvert + (lines[i].v2 - vertexes);
    }
    vertexes = newvert;
  }
  numvertexes = numorgvert + numnewvert;

  /* --- subsectors: only the per-subsector seg count is stored; the first
   * seg index is accumulated (first subsector starts at seg 0) --- */
  XNOD_NEED(4);
  numsubsectors = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
  XNOD_COUNT(numsubsectors, 4);
  subsectors = Z_Calloc(numsubsectors, sizeof(*subsectors), PU_LEVEL, NULL);

  for (i = 0; i < numsubsectors; i++)
  {
    subsectors[i].firstline = first_seg;
    subsectors[i].numlines = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
    if (subsectors[i].numlines < 0)
      return FALSE;
    first_seg = WRAP_ADD(first_seg, subsectors[i].numlines);
    if (first_seg < 0)                  /* the counts summed past INT_MAX */
      return FALSE;
  }

  /* --- segs --- */
  XNOD_NEED(4);
  numsegs = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
  if (numsegs != first_seg)
  {
    I_Error("P_LoadXGLNodes: %d segs but subsectors total %d", numsegs, first_seg);
    return FALSE;
  }
  /* v1 + partner + linedef (2 or 4) + side */
  XNOD_COUNT(numsegs, line_is_32 ? 13 : 11);
  segs = Z_Calloc(numsegs, sizeof(*segs), PU_LEVEL, NULL);

  /* First pass: read v1 (and linedef/side), wiring each subsector's segs
   * into a closed loop by deriving v2 from the next seg's v1. */
  for (i = 0; i < numsubsectors; i++)
  {
    int firstseg = subsectors[i].firstline;
    int count    = subsectors[i].numlines;

    for (j = 0; j < count; j++)
    {
      unsigned int v1;
      unsigned int line;
      unsigned char side;
      seg_t *seg = segs + firstseg + j;

      v1 = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
      /* partner seg (the record's v2) is unused by this renderer */
      data += 4; len -= 4;
      if (line_is_32)
      {
        line = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
      }
      else
      {
        line = (unsigned short)XNOD_U16(data);
        data += 2; len -= 2;
      }
      side = *(const unsigned char *)data; data += 1; len -= 1;

      if (v1 >= (unsigned int)numvertexes)
        return FALSE;

      seg->v1 = vertexes + v1;
      /* close the polygon: this seg's v2 is the next seg's v1 (wrap last) */
      if (j == 0)
        seg[count - 1].v2 = seg->v1;
      else
        seg[-1].v2 = seg->v1;

      if (line != miniseg_sentinel)
      {
        line_t *ldef;

        if (line >= (unsigned int)numlines)
        {
          I_Error("P_LoadXGLNodes: seg references bad linedef %u", line);
          return FALSE;
        }
        ldef = lines + line;

        if (side != 0 && side != 1)
        {
          I_Error("P_LoadXGLNodes: seg references bad side %u", (unsigned int)side);
          return FALSE;
        }
        if (ldef->sidenum[side] != NO_INDEX
            && ldef->sidenum[side] >= numsides)
          return FALSE;

        seg->miniseg = FALSE;
        seg->linedef = ldef;
        /* missing side: substitute sidedef 0, as in P_LoadSegs (issue #86) */
        if (ldef->sidenum[side] == NO_INDEX)
        {
          lprintf(LO_WARN, "P_LoadXGLNodes: front of seg has no sidedef\n");
          seg->sidedef = &sides[0];
          seg->frontsector = sides[0].sector;
        }
        else
        {
          seg->sidedef = &sides[ldef->sidenum[side]];
          seg->frontsector = sides[ldef->sidenum[side]].sector;
        }
        seg->backsector = ((ldef->flags & ML_TWOSIDED)
                           && ldef->sidenum[side ^ 1] != NO_INDEX)
                          ? sides[ldef->sidenum[side ^ 1]].sector : NULL;
        seg->offset = side ? GetOffset(seg->v1, ldef->v2)
                           : GetOffset(seg->v1, ldef->v1);
      }
      else
      {
        seg->miniseg = TRUE;
        seg->linedef = NULL;
        seg->sidedef = NULL;
        seg->offset = 0;
        seg->length = 0;
        seg->frontsector = NULL;
        seg->backsector = NULL;
      }
    }

    /* Second pass over this subsector: every v2 is now known, so angles and
     * lengths can be computed for the real (non-mini) segs. */
    for (j = 0; j < count; j++)
    {
      seg_t *seg = segs + firstseg + j;
      if (!seg->miniseg)
      {
        seg->angle = R_PointToAngle2(seg->v1->x, seg->v1->y,
                                     seg->v2->x, seg->v2->y);
        seg->length = GetDistance(WRAP_SUB(seg->v2->x, seg->v1->x),
                                  WRAP_SUB(seg->v2->y, seg->v1->y));
      }
    }
  }

  /* --- nodes --- */
  XNOD_NEED(4);
  numnodes = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
  XNOD_COUNT(numnodes, (node_is_32 ? 16 : 8) + 16 + 8);
  nodes = Z_Calloc(numnodes, sizeof(*nodes), PU_LEVEL, NULL);

  for (i = 0; i < numnodes; i++)
  {
    node_t *node = nodes + i;
    int k;

    if (node_is_32)
    {
      /* XGL3: partition x/y/dx/dy are 32-bit fixed_t */
      node->x  = (fixed_t)XNOD_U32(data); data += 4; len -= 4;
      node->y  = (fixed_t)XNOD_U32(data); data += 4; len -= 4;
      node->dx = (fixed_t)XNOD_U32(data); data += 4; len -= 4;
      node->dy = (fixed_t)XNOD_U32(data); data += 4; len -= 4;
    }
    else
    {
      /* XGLN/XGL2: 16-bit partition, shifted up to fixed_t */
      node->x  = (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;
      node->y  = (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;
      node->dx = (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;
      node->dy = (short)XNOD_U16(data)*FRACUNIT; data += 2; len -= 2;
    }

    /* bounding boxes are 16-bit in all three formats */
    for (j = 0; j < 2; j++)
      for (k = 0; k < 4; k++)
      {
        node->bbox[j][k] = (short)XNOD_U16(data)*FRACUNIT;
        data += 2; len -= 2;
      }

    for (j = 0; j < 2; j++)
    {
      node->children[j] = (unsigned int)XNOD_U32(data); data += 4; len -= 4;
    }
    if (!P_NodeChildrenInRange(node, numnodes))
      return FALSE;
  }

  return TRUE;
}

/* ---- the things a load of a state has to look at ------------------------
 *
 * Nearly all of a map's are only counted there (P_SpawnMapThing), and come to
 * the same each time.  The first load notes the others, and how many it
 * counted.  P_DropMap forgets them with the rest of the map. */
static struct
{
  int      *thing;                  /* NULL: not noted */
  int       count, kills, items;
  dbool     noting;
  /* what P_SpawnMapThing goes by that is not in setup_t */
  int       nomonsters, consoleplayer;
  pclass_t  classes[MAXPLAYERS];
} things_todo;

static void P_ForgetThingsToDo(void)
{
  free(things_todo.thing);
  memset(&things_todo, 0, sizeof(things_todo));
}

static int P_ThingsToDo(int numthings)
{
  things_todo.noting = FALSE;
  if (!p_loading_state)
    return numthings;
  if (things_todo.thing && things_todo.nomonsters == (int)nomonsters
      && things_todo.consoleplayer == consoleplayer
      && !memcmp(things_todo.classes, PlayerClass, sizeof(things_todo.classes)))
  {
    totalkills += things_todo.kills;
    totalitems += things_todo.items;
    return things_todo.count;
  }
  P_ForgetThingsToDo();
  if ((things_todo.thing = (int *)malloc((numthings + 1) * sizeof(int))))
  {
    things_todo.noting        = TRUE;
    things_todo.nomonsters    = nomonsters;
    things_todo.consoleplayer = consoleplayer;
    memcpy(things_todo.classes, PlayerClass, sizeof(things_todo.classes));
  }
  return numthings;
}

/* the nth of those */
static int P_ThingToDo(int n)
{
  if (things_todo.noting)
    things_todo.thing[things_todo.count++] = n;
  else if (p_loading_state && things_todo.thing)
    return things_todo.thing[n];
  return n;
}

static void P_DoMapThing(const mapthing_t *mt)
{
  const int kills = totalkills, items = totalitems;

  p_thing_counted = FALSE;
  P_SpawnMapThing(mt);
  if (p_thing_counted && things_todo.noting)
  {
    things_todo.count--;
    things_todo.kills += totalkills - kills;
    things_todo.items += totalitems - items;
  }
}

/*
=================
=
= P_LoadThings
=
=================
*/

static void P_LoadThings (int lump)
{
  int  i, n, many;
  int  hexen_fmt = map_format.hexen;
  size_t recsize = hexen_fmt ? sizeof(hexen_mapthing_t)
                             : sizeof(mapthing_t);
  int  numthings = W_LumpLength (lump) / recsize;
  const void *data = W_CacheLumpNum (lump);

  if ((!data) || (!numthings))
    I_Error("P_LoadThings: no things in level");

  many = P_ThingsToDo(numthings);
  for (n = 0; n < many; n++)
    {
      mapthing_t mt;

      i = P_ThingToDo(n);

      if (hexen_fmt)
        {
          const hexen_mapthing_t *hmt =
            (const hexen_mapthing_t *) data + i;
          /* Translate the Hexen-format thing into the engine's mapthing_t.
           * The Hexen-only fields (tid, spawn height and the byte args) are
           * not consumed yet -- the actors, polyobject spawn-spots and ACS
           * that use them arrive in later commits; for now the common
           * placement fields are enough to spawn map things in the right
           * spot without misreading the larger record. */
          mt.x       = SHORT(hmt->x);
          mt.y       = SHORT(hmt->y);
          mt.angle   = SHORT(hmt->angle);
          mt.type    = SHORT(hmt->type);
          mt.options = SHORT(hmt->options);
          /* Stage the Hexen thing id and scripted-special arguments for
           * P_SpawnMapThing (the narrow mapthing_t cannot carry them). */
          hexen_thing_tid     = SHORT(hmt->tid);
          hexen_thing_height  = SHORT(hmt->height);
          hexen_thing_special = hmt->special;
          hexen_thing_args[0] = hmt->args[0];
          hexen_thing_args[1] = hmt->args[1];
          hexen_thing_args[2] = hmt->args[2];
          hexen_thing_args[3] = hmt->args[3];
          hexen_thing_args[4] = hmt->args[4];
        }
      else
        {
          const mapthing_t *md = (const mapthing_t *) data + i;
          mt = *md;
          mt.x = SHORT(mt.x);
          mt.y = SHORT(mt.y);
          mt.angle = SHORT(mt.angle);
          mt.type = SHORT(mt.type);
          mt.options = SHORT(mt.options);
          hexen_thing_tid = 0;
          hexen_thing_height = 0;
          hexen_thing_special = 0;
          hexen_thing_args[0] = hexen_thing_args[1] = hexen_thing_args[2] =
            hexen_thing_args[3] = hexen_thing_args[4] = 0;
        }

      /* ZDoom vertex-slope things (Vertex Floor Z 1504, Vertex Ceiling Z
       * 1505) are load-time slope markers, not world mobjs: record the
       * spawn height at the thing's vertex and consume it before the
       * doomednum lookup spams "Unknown Thing type". */
      if (hexen_fmt && (mt.type == 1504 || mt.type == 1505))
        {
          P_AddSlopeVertex(SHORT(((const hexen_mapthing_t *)data + i)->x)
                             * FRACUNIT,
                           SHORT(((const hexen_mapthing_t *)data + i)->y)
                             * FRACUNIT,
                           (fixed_t)hexen_thing_height * FRACUNIT,
                           mt.type == 1505);
          continue;
        }

      if (!P_IsDoomnumAllowed(mt.type))
        continue;

      // Do spawn all other stuff.
      P_DoMapThing(&mt);
    }

  W_UnlockLumpNum(lump); // cph - release the data
}

/* this does not compile when the halves of a line are not what r_defs.h says */
typedef char line_halves_t[sizeof(void *) != 8
   || (offsetof(line_t, v1) == 64 && sizeof(line_t) == 128) ? 1 : -1];

static void P_NewLines(void)
{
  /* each at the start of a cache line */
  lines    = Z_Calloc(numlines + 1, sizeof(*lines), PU_LEVEL, 0);
  lines    = (line_t *)(((uintptr_t)lines + 63) & ~(uintptr_t)63);
  line_org = Z_Calloc(numlines, sizeof(*line_org), PU_LEVEL, 0);
}

/*
=================
=
= P_LoadLineDefs
=
= Also counts secret lines for intermissions
=================
*/
/* Shared linedef finalization: resolve v1/v2 from vertex indices, derive
 * dx/dy, slopetype, bbox and sound origin, and apply killough's missing/
 * out-of-range sidedef fixups.  Factored out of P_LoadLineDefs so the UDMF
 * linedef loader produces byte-identical geometry post-processing.  Operates
 * purely on fields already set on ld; i is used only for warning messages. */
static void P_FinalizeLineDef(line_t *ld, int mv1,
                              int mv2, int i)
{
  vertex_t    *v1, *v2;
  degenmobj_t *org = &line_org[i];

  if (mv1 < 0 || mv1 >= numvertexes || mv2 < 0 || mv2 >= numvertexes || !numsides)
  {
    if (!level_setup_failed)
      I_Error("P_FinalizeLineDef: linedef %d names a vertex or side the map "
              "does not have", i);
    level_setup_failed = TRUE;
    return;
  }

  v1 = ld->v1 = &vertexes[mv1];
  v2 = ld->v2 = &vertexes[mv2];
  ld->dx = WRAP_SUB(v2->x, v1->x);
  ld->dy = WRAP_SUB(v2->y, v1->y);

  ld->slopetype = !ld->dx ? ST_VERTICAL : !ld->dy ? ST_HORIZONTAL :
    FixedDiv(ld->dy, ld->dx) > 0 ? ST_POSITIVE : ST_NEGATIVE;

  if (v1->x < v2->x)
    {
      ld->bbox[BOXLEFT] = v1->x;
      ld->bbox[BOXRIGHT] = v2->x;
    }
  else
    {
      ld->bbox[BOXLEFT] = v2->x;
      ld->bbox[BOXRIGHT] = v1->x;
    }
  if (v1->y < v2->y)
    {
      ld->bbox[BOXBOTTOM] = v1->y;
      ld->bbox[BOXTOP] = v2->y;
    }
  else
    {
      ld->bbox[BOXBOTTOM] = v2->y;
      ld->bbox[BOXTOP] = v1->y;
    }

  /* calculate sound origin of line to be its midpoint */
  //e6y: fix sound origin for large levels
  // no need for comp_sound test, these are only used when comp_sound = 0
  org->x = ld->bbox[BOXLEFT] / 2 + ld->bbox[BOXRIGHT] / 2;
  org->y = ld->bbox[BOXTOP] / 2 + ld->bbox[BOXBOTTOM] / 2;

  {
    /* cph 2006/09/30 - fix sidedef errors right away.
     * cph 2002/07/20 - these errors are fatal if not fixed, so apply them
     * in compatibility mode - a desync is better than a crash! */
    int j;

    for (j=0; j < 2; j++)
    {
      if (ld->sidenum[j] != NO_INDEX && ld->sidenum[j] >= numsides) {
        ld->sidenum[j] = NO_INDEX;
        lprintf(LO_WARN, "P_LoadLineDefs: linedef %d"
                " has out-of-range sidedef number\n", i);
      }
    }

    // killough 11/98: fix common wad errors (missing sidedefs):

    if (ld->sidenum[0] == NO_INDEX) {
      ld->sidenum[0] = 0;  // Substitute dummy sidedef for missing right side
      // cph - print a warning about the bug
      lprintf(LO_WARN, "P_LoadLineDefs: linedef %d"
              " missing first sidedef\n", i);
    }

    if ((ld->sidenum[1] == NO_INDEX) && (ld->flags & ML_TWOSIDED)) {
      ld->flags &= ~ML_TWOSIDED;  // Clear 2s flag for missing left side
      // cph - print a warning about the bug
      lprintf(LO_WARN, "P_LoadLineDefs: linedef %d"
              " has two-sided flag set, but no second sidedef\n", i);
    }
  }

  // killough 4/4/98: support special sidedef interpretation below
  if (ld->sidenum[0] != NO_INDEX && ld->special)
    sides[*ld->sidenum].special = ld->special;
}

static void P_LoadLineDefs (int lump)
{
  const uint8_t *data; // cph - const*
  int  i;
  int  hexen_fmt = map_format.hexen;
  size_t recsize = hexen_fmt ? sizeof(hexen_maplinedef_t)
                             : sizeof(maplinedef_t);

  numlines = W_LumpLength (lump) / recsize;
  P_NewLines();
  data = W_CacheLumpNum (lump); // cph - wad lump handling updated

  for (i=0; i<numlines; i++)
    {
      line_t *ld = lines+i;
      unsigned short mv1, mv2;

      if (hexen_fmt)
        {
          const hexen_maplinedef_t *mld =
            (const hexen_maplinedef_t *) data + i;
          int a;
          unsigned short raw = (unsigned short)SHORT(mld->flags);
          /* The hexen-format flag word shares only its low 9 bits with
           * Doom's.  Above that sit repeat-special (0x0200) and the
           * activation type (0x1C00), and ZDoom extends the word with
           * monsters-can-activate (0x2000), block-players (0x4000) and
           * block-everything (0x8000).  The engine's extended Doom bits
           * occupy the same space (Boom pass-use 0x0200, MBF21
           * block-land-monsters 0x1000 / block-players 0x2000), so the
           * raw word must not reach those readers: chex3.wad's doors
           * carry monsters-can-activate and would read as MBF21
           * block-players, fencing the player out of an open door.
           * Keep the Doom-shared bits plus repeat+SPAC (read by the
           * Hexen activation layer), translate ZDoom's hard blockers
           * onto ML_BLOCKING, and drop monsters-can-activate (the
           * activation layer has no such refinement).  The readers of
           * the in-mask Doom bits are gated on the map format. */
          ld->flags = raw & (0x01ff | ML_REPEATSPECIAL | HML_SPAC_MASK);
          if (raw & 0xc000)
            ld->flags |= ML_BLOCKING;
          /* Hexen replaces the Doom special/tag with a byte special and
           * five byte args.  Store the special and args; the dedicated
           * arg0-as-tag handling lives in the Hexen specials layer. */
          ld->special = mld->special;
          ld->tag     = 0;
          for (a = 0; a < 5; a++)
            ld->args[a] = mld->args[a];
          mv1 = (unsigned short)SHORT(mld->v1);
          mv2 = (unsigned short)SHORT(mld->v2);
          { int s0 = (unsigned short)SHORT(mld->sidenum[0]);
            int s1 = (unsigned short)SHORT(mld->sidenum[1]);
            ld->sidenum[0] = (s0 == 0xffff) ? NO_INDEX : s0;
            ld->sidenum[1] = (s1 == 0xffff) ? NO_INDEX : s1; }
        }
      else
        {
          const maplinedef_t *mld = (const maplinedef_t *) data + i;
          ld->flags   = (unsigned short)SHORT(mld->flags);
          ld->special = SHORT(mld->special);
          ld->tag     = SHORT(mld->tag);
          mv1 = (unsigned short)SHORT(mld->v1);
          mv2 = (unsigned short)SHORT(mld->v2);
          { int s0 = (unsigned short)SHORT(mld->sidenum[0]);
            int s1 = (unsigned short)SHORT(mld->sidenum[1]);
            ld->sidenum[0] = (s0 == 0xffff) ? NO_INDEX : s0;
            ld->sidenum[1] = (s1 == 0xffff) ? NO_INDEX : s1; }
        }

      P_FinalizeLineDef(ld, mv1, mv2, i);
    }

  W_UnlockLumpNum(lump); // cph - release the lump
}

// killough 4/4/98: delay using sidedefs until they are loaded
// killough 5/3/98: reformatted, cleaned up

static void P_LoadLineDefs2(int lump)
{
  int i = numlines;
  register line_t *ld = lines;
  for (;i--;ld++)
    {
      ld->frontsector = sides[ld->sidenum[0]].sector; //e6y: Can't be NO_INDEX here
      ld->backsector  = ld->sidenum[1]!=NO_INDEX ? sides[ld->sidenum[1]].sector : 0;
    }
}

//
// P_LoadSideDefs
//
// killough 4/4/98: split into two functions

static void P_LoadSideDefs (int lump)
{
  numsides = W_LumpLength(lump) / sizeof(mapsidedef_t);
  sides = Z_Calloc(numsides,sizeof(side_t),PU_LEVEL,0);
}

// killough 4/4/98: delay using texture names until
// after linedefs are loaded, to allow overloading.
// killough 5/3/98: reformatted, cleaned up

static void P_LoadSideDefs2(int lump)
{
  const uint8_t *data = W_CacheLumpNum(lump); // cph - const*, wad lump handling updated
  int  i;

  for (i=0; i<numsides; i++)
    {
      register const mapsidedef_t *msd = (const mapsidedef_t *) data + i;
      register side_t *sd = sides + i;
      register sector_t *sec;

      sd->textureoffset = SHORT(msd->textureoffset)*FRACUNIT;
      sd->rowoffset = SHORT(msd->rowoffset)*FRACUNIT;

      { /* cph 2006/09/30 - catch out-of-range sector numbers; use sector 0 instead */
        unsigned short sector_num = SHORT(msd->sector);
        if (sector_num >= numsectors) {
          lprintf(LO_WARN,"P_LoadSideDefs2: sidedef %i has out-of-range sector num %u\n", i, sector_num);
          sector_num = 0;
        }
        sd->sector = sec = &sectors[sector_num];
      }

      // killough 4/4/98: allow sidedef texture names to be overloaded
      // killough 4/11/98: refined to allow colormaps to work as wall
      // textures if invalid as colormaps but valid as textures.
      switch (sd->special)
        {
        case 242:                       // variable colormap via 242 linedef
          sd->bottomtexture =
            (sec->bottommap =   R_ColormapNumForName(msd->bottomtexture)) < 0 ?
            sec->bottommap = 0, R_TextureNumForName(msd->bottomtexture): 0 ;
          sd->midtexture =
            (sec->midmap =   R_ColormapNumForName(msd->midtexture)) < 0 ?
            sec->midmap = 0, R_TextureNumForName(msd->midtexture)  : 0 ;
          sd->toptexture =
            (sec->topmap =   R_ColormapNumForName(msd->toptexture)) < 0 ?
            sec->topmap = 0, R_TextureNumForName(msd->toptexture)  : 0 ;
          break;

        case 260: // killough 4/11/98: apply translucency to 2s normal texture
          /* The classic code reads the midtexture field as an optional
           * custom TRANMAP lump name; this renderer blends directly, so
           * the sidedef parses its textures normally. */
          sd->midtexture = R_SafeTextureNumForName(msd->midtexture, i);
          sd->toptexture = R_SafeTextureNumForName(msd->toptexture, i);
          sd->bottomtexture = R_SafeTextureNumForName(msd->bottomtexture, i);
          break;

        default:                        // normal cases
          sd->midtexture = R_SafeTextureNumForName(msd->midtexture, i);
          sd->toptexture = R_SafeTextureNumForName(msd->toptexture, i);
          sd->bottomtexture = R_SafeTextureNumForName(msd->bottomtexture, i);
          break;
        }
    }

  W_UnlockLumpNum(lump); // cph - release the lump
}

//
// jff 10/6/98
// New code added to speed up calculation of internal blockmap
// Algorithm is order of nlines*(ncols+nrows) not nlines*ncols*nrows
//

#define blkshift 7               /* places to shift rel position for cell num */
#define blkmask ((1<<blkshift)-1)/* mask for rel position within cell */
#define blkmargin 0              /* size guardband around map used */
                                 // jff 10/8/98 use guardband>0
                                 // jff 10/12/98 0 ok with + 1 in rows,cols

typedef struct linelist_t        // type used to list lines in each block
{
  long num;
  struct linelist_t *next;
} linelist_t;

/*
 * Pool allocator for the temporary per-block line lists below.  The jff
 * blockmap builder otherwise malloc()s and free()s one linelist_t per
 * (block, line) incidence.  On a map large enough to force a blockmap
 * rebuild -- e.g. a ZDoom map whose extent overflows the 16-bit on-disk
 * BLOCKMAP format, like MyHouse.pk3's MAP01 -- that is several million tiny
 * heap operations, which on some allocators (notably the Windows msvcrt
 * heap) dominate level load badly enough to look like a hang.  Every node
 * lives until the lump is built and is then discarded together, so hand the
 * nodes out of large slabs and release the slabs wholesale: millions of
 * malloc/free pairs collapse to a few hundred.
 */
#define BMAP_NODES_PER_SLAB 8192
typedef struct bmap_slab_s
{
  struct bmap_slab_s *next;
  linelist_t          nodes[BMAP_NODES_PER_SLAB];
} bmap_slab_t;
static bmap_slab_t *bmap_slabs;
static int          bmap_slab_used;
/* Generation stamp for the per-line "already added to this block" test, so
 * each linedef's pass needs only a single stamp bump instead of clearing the
 * whole done[] array.  See P_CreateBlockMap. */
static int          bmap_stamp;

static linelist_t *bmap_node_alloc(void)
{
  if (!bmap_slabs || bmap_slab_used == BMAP_NODES_PER_SLAB)
  {
    bmap_slab_t *s = malloc(sizeof(bmap_slab_t));
    s->next = bmap_slabs;
    bmap_slabs = s;
    bmap_slab_used = 0;
  }
  return &bmap_slabs->nodes[bmap_slab_used++];
}

static void bmap_pool_free(void)
{
  bmap_slab_t *s = bmap_slabs;
  while (s)
  {
    bmap_slab_t *n = s->next;
    free(s);
    s = n;
  }
  bmap_slabs = NULL;
  bmap_slab_used = 0;
}

//
// Subroutine to add a line number to a block list
// It simply returns if the line is already in the block
//

static void AddBlockLine
(
  linelist_t **lists,
  int *count,
  int *done,
  int blockno,
  long lineno
)
{
  linelist_t *l;

  if (done[blockno] == bmap_stamp)
    return;

  l = bmap_node_alloc();
  l->num = lineno;
  l->next = lists[blockno];
  lists[blockno] = l;
  count[blockno]++;
  done[blockno] = bmap_stamp;
}

//
// Actually construct the blockmap lump from the level data
//
// This finds the intersection of each linedef with the column and
// row lines at the left and bottom of each blockmap cell. It then
// adds the line to all block lists touching the intersection.
//

static void P_CreateBlockMap(void)
{
  int xorg,yorg;                 // blockmap origin (lower left)
  int nrows,ncols;               // blockmap dimensions
  linelist_t **blocklists=NULL;  // array of pointers to lists of lines
  int *blockcount=NULL;          // array of counters of line lists
  int *blockdone=NULL;           // array keeping track of blocks/line
  int NBlocks;                   // number of cells = nrows*ncols
  long linetotal=0;              // total length of all blocklists
  int i,j;
  int map_minx=INT_MAX;          // init for map limits search
  int map_miny=INT_MAX;
  int map_maxx=INT_MIN;
  int map_maxy=INT_MIN;

  /* scan for map limits, which the blockmap must enclose; the first
   * vertex may be the lowest and the highest */

  for (i=0;i<numvertexes;i++)
  {
    fixed_t t;

    if ((t=vertexes[i].x) < map_minx)
      map_minx = t;
    if (t > map_maxx)
      map_maxx = t;
    if ((t=vertexes[i].y) < map_miny)
      map_miny = t;
    if (t > map_maxy)
      map_maxy = t;
  }
  map_minx >>= FRACBITS;    // work in map coords, not fixed_t
  map_maxx >>= FRACBITS;
  map_miny >>= FRACBITS;
  map_maxy >>= FRACBITS;

  // set up blockmap area to enclose level plus margin

  xorg = map_minx-blkmargin;
  yorg = map_miny-blkmargin;
  ncols = (map_maxx+blkmargin-xorg+1+blkmask)>>blkshift;  //jff 10/12/98
  nrows = (map_maxy+blkmargin-yorg+1+blkmask)>>blkshift;  //+1 needed for
  NBlocks = ncols*nrows;                                  //map exactly 1 cell

  // create the array of pointers on NBlocks to blocklists
  // also create an array of linelist counts on NBlocks
  // finally make an array in which we can mark blocks done per line

  // CPhipps - calloc's
  blocklists = calloc(NBlocks,sizeof(linelist_t *));
  blockcount = calloc(NBlocks,sizeof(int));
  blockdone = malloc(NBlocks*sizeof(int));

  // initialize each blocklist, and enter the trailing -1 in all blocklists
  // note the linked list of lines grows backwards

  bmap_slabs = NULL;       /* start the node pool fresh for this build */
  bmap_slab_used = 0;
  /* done[] holds the stamp (line index + 1) of the last linedef added to
   * each block; 0 means none.  Cleared once here, then each linedef just
   * bumps bmap_stamp instead of re-clearing NBlocks ints -- the per-line
   * memset was O(numlines * NBlocks) and dominated load on very large maps
   * (e.g. MyHouse.pk3, NBlocks ~173k x tens of thousands of lines). */
  memset(blockdone, 0, NBlocks * sizeof(int));
  for (i=0;i<NBlocks;i++)
  {
    blocklists[i] = bmap_node_alloc();
    blocklists[i]->num = -1;
    blocklists[i]->next = NULL;
    blockcount[i]++;
  }

  // For each linedef in the wad, determine all blockmap blocks it touches,
  // and add the linedef number to the blocklists for those blocks

  for (i=0;i<numlines;i++)
  {
    int x1 = lines[i].v1->x>>FRACBITS;         // lines[i] map coords
    int y1 = lines[i].v1->y>>FRACBITS;
    int x2 = lines[i].v2->x>>FRACBITS;
    int y2 = lines[i].v2->y>>FRACBITS;
    int dx = x2-x1;
    int dy = y2-y1;
    int vert = !dx;                            // lines[i] slopetype
    int horiz = !dy;
    int spos = (dx^dy) > 0;
    int sneg = (dx^dy) < 0;
    int bx,by;                                 // block cell coords
    int minx = x1>x2? x2 : x1;                 // extremal lines[i] coords
    int maxx = x1>x2? x1 : x2;
    int miny = y1>y2? y2 : y1;
    int maxy = y1>y2? y1 : y2;

    // no blocks done for this linedef yet (bump the generation stamp; an
    // index+1 so it is never 0, the cleared/never-touched value)

    bmap_stamp = i + 1;

    // The line always belongs to the blocks containing its endpoints

    bx = (x1-xorg)>>blkshift;
    by = (y1-yorg)>>blkshift;
    AddBlockLine(blocklists,blockcount,blockdone,by*ncols+bx,i);
    bx = (x2-xorg)>>blkshift;
    by = (y2-yorg)>>blkshift;
    AddBlockLine(blocklists,blockcount,blockdone,by*ncols+bx,i);


    // For each column, see where the line along its left edge, which
    // it contains, intersects the Linedef i. Add i to each corresponding
    // blocklist.

    if (!vert)    // don't interesect vertical lines with columns
    {
      /* from the first left edge the line reaches to the last: a UDMF
       * map has no blockmap of its own, and every load makes this one */
      int last = (maxx-xorg)>>blkshift;

      for (j=(minx-xorg+blkmask)>>blkshift;j<=last;j++)
      {
        // intersection of Linedef with x=xorg+(j<<blkshift)
        // (y-y1)*dx = dy*(x-x1)
        // y = dy*(x-x1)+y1*dx;

        int x = xorg+(j<<blkshift);       // (x,y) is intersection
        int y = (int)((int64_t)dy*(x-x1)/dx)+y1;
        int yb = (y-yorg)>>blkshift;      // block row number
        int yp = (y-yorg)&blkmask;        // y position within block

        if (yb<0 || yb>nrows-1)     // outside blockmap, continue
          continue;

        // The cell that contains the intersection point is always added

        AddBlockLine(blocklists,blockcount,blockdone,ncols*yb+j,i);

        // if the intersection is at a corner it depends on the slope
        // (and whether the line extends past the intersection) which
        // blocks are hit

        if (yp==0)        // intersection at a corner
        {
          if (sneg)       //   \ - blocks x,y-, x-,y
          {
            if (yb>0 && miny<y)
              AddBlockLine(blocklists,blockcount,blockdone,ncols*(yb-1)+j,i);
            if (j>0 && minx<x)
              AddBlockLine(blocklists,blockcount,blockdone,ncols*yb+j-1,i);
          }
          else if (spos)  //   / - block x-,y-
          {
            if (yb>0 && j>0 && minx<x)
              AddBlockLine(blocklists,blockcount,blockdone,ncols*(yb-1)+j-1,i);
          }
          else if (horiz) //   - - block x-,y
          {
            if (j>0 && minx<x)
              AddBlockLine(blocklists,blockcount,blockdone,ncols*yb+j-1,i);
          }
        }
        else if (j>0 && minx<x) // else not at corner: x-,y
          AddBlockLine(blocklists,blockcount,blockdone,ncols*yb+j-1,i);
      }
    }

    // For each row, see where the line along its bottom edge, which
    // it contains, intersects the Linedef i. Add i to all the corresponding
    // blocklists.

    if (!horiz)
    {
      int last = (maxy-yorg)>>blkshift;

      for (j=(miny-yorg+blkmask)>>blkshift;j<=last;j++)
      {
        // intersection of Linedef with y=yorg+(j<<blkshift)
        // (x,y) on Linedef i satisfies: (y-y1)*dx = dy*(x-x1)
        // x = dx*(y-y1)/dy+x1;

        int y = yorg+(j<<blkshift);       // (x,y) is intersection
        int x = (int)((int64_t)dx*(y-y1)/dy)+x1;
        int xb = (x-xorg)>>blkshift;      // block column number
        int xp = (x-xorg)&blkmask;        // x position within block

        if (xb<0 || xb>ncols-1)   // outside blockmap, continue
          continue;

        // The cell that contains the intersection point is always added

        AddBlockLine(blocklists,blockcount,blockdone,ncols*j+xb,i);

        // if the intersection is at a corner it depends on the slope
        // (and whether the line extends past the intersection) which
        // blocks are hit

        if (xp==0)        // intersection at a corner
        {
          if (sneg)       //   \ - blocks x,y-, x-,y
          {
            if (j>0 && miny<y)
              AddBlockLine(blocklists,blockcount,blockdone,ncols*(j-1)+xb,i);
            if (xb>0 && minx<x)
              AddBlockLine(blocklists,blockcount,blockdone,ncols*j+xb-1,i);
          }
          else if (vert)  //   | - block x,y-
          {
            if (j>0 && miny<y)
              AddBlockLine(blocklists,blockcount,blockdone,ncols*(j-1)+xb,i);
          }
          else if (spos)  //   / - block x-,y-
          {
            if (xb>0 && j>0 && miny<y)
              AddBlockLine(blocklists,blockcount,blockdone,ncols*(j-1)+xb-1,i);
          }
        }
        else if (j>0 && miny<y) // else not on a corner: x,y-
          AddBlockLine(blocklists,blockcount,blockdone,ncols*(j-1)+xb,i);
      }
    }
  }

  // Add initial 0 to all blocklists
  // count the total number of lines (and 0's and -1's)
  // (stamp above every line's index+1 so each block is touched exactly once)

  bmap_stamp = numlines + 1;
  for (i=0,linetotal=0;i<NBlocks;i++)
  {
    AddBlockLine(blocklists,blockcount,blockdone,i,0);
    linetotal += blockcount[i];
  }

  // Create the blockmap lump

  blockmaplump = Z_Malloc(sizeof(*blockmaplump) * (4+NBlocks+linetotal),
                          PU_LEVEL, 0);
  // blockmap header

  blockmaplump[0] = bmaporgx = xorg * FRACUNIT;
  blockmaplump[1] = bmaporgy = yorg * FRACUNIT;
  blockmaplump[2] = bmapwidth  = ncols;
  blockmaplump[3] = bmapheight = nrows;

  // offsets to lists and block lists

  for (i=0;i<NBlocks;i++)
  {
    linelist_t *bl = blocklists[i];
    long offs = blockmaplump[4+i] =   // set offset to block's list
      (i? blockmaplump[4+i-1] : 4+NBlocks) + (i? blockcount[i-1] : 0);

    // add the lines in each block's list to the blockmaplump
    // (the nodes are owned by the slab pool, freed wholesale below)

    while (bl)
    {
      blockmaplump[offs++] = bl->num;
      bl = bl->next;
    }
  }

  // free all temporary storage

  bmap_pool_free();
  free (blocklists);
  free (blockcount);
  free (blockdone);
}

// jff 10/6/98
// End new code added to speed up calculation of internal blockmap

//
// P_LoadBlockMap
//
// killough 3/1/98: substantially modified to work
// towards removing blockmap limit (a wad limitation)
//
// killough 3/30/98: Rewritten to remove blockmap limit,
// though current algorithm is brute-force and unoptimal.
//

/* Is the expanded blockmap self-consistent?
 *
 * P_BlockLinesIterator indexes the offset table by cell, then walks from
 * that offset until it meets -1, using each entry as a linedef index.
 * None of that was checked against the lump: a lump under 8 bytes was
 * rebuilt and anything above it was believed, so an offset past the end,
 * a list with no terminator, or an entry naming a linedef that does not
 * exist all became a read off the end of the map or of lines[].
 *
 * Rather than test each walk, which a hostile lump can make quadratic by
 * pointing every cell at one long list, this establishes the property
 * once: every offset lands inside the list area, and every entry in that
 * area is a linedef index or a terminator, with a terminator last.  A
 * walk from any valid offset then reads only checked entries and stops
 * no later than the final one.  Linear in the lump.
 */
static dbool P_BlockMapConsistent(long count)
{
  long i, ncells;

  if (blockmaplump[2] <= 0 || blockmaplump[3] <= 0)
    return FALSE;
  ncells = blockmaplump[2] * blockmaplump[3];
  if (ncells > count - 4)
    return FALSE;

  /* The iterator skips the leading delimiter, so an offset also has to
   * leave one entry after it inside the lump. */
  for (i = 0; i < ncells; i++)
    if (blockmaplump[4 + i] < 4 + ncells || blockmaplump[4 + i] > count - 2)
      return FALSE;

  for (i = 4 + ncells; i < count; i++)
    if (blockmaplump[i] != -1
        && (blockmaplump[i] < 0 || blockmaplump[i] >= numlines))
      return FALSE;

  return blockmaplump[count - 1] == -1;
}

static void P_LoadBlockMap (int lump)
{
  long count;

  if (M_CheckParm("-blockmap") || W_LumpLength(lump)<8 || (count = W_LumpLength(lump)/2) >= 0x10000) //e6y
    P_CreateBlockMap();
  else
    {
      long i;
      // cph - const*, wad lump handling updated
      const short *wadblockmaplump = W_CacheLumpNum(lump);
      blockmaplump = Z_Malloc(sizeof(*blockmaplump) * count, PU_LEVEL, 0);

      // killough 3/1/98: Expand wad blockmap into larger internal one,
      // by treating all offsets except -1 as unsigned and zero-extending
      // them. This potentially doubles the size of blockmaps allowed,
      // because Doom originally considered the offsets as always signed.

      blockmaplump[0] = SHORT(wadblockmaplump[0]);
      blockmaplump[1] = SHORT(wadblockmaplump[1]);
      blockmaplump[2] = (long)(SHORT(wadblockmaplump[2])) & 0xffff;
      blockmaplump[3] = (long)(SHORT(wadblockmaplump[3])) & 0xffff;

      for (i=4 ; i<count ; i++)
        {
          short t = SHORT(wadblockmaplump[i]);          // killough 3/1/98
          blockmaplump[i] = t == -1 ? -1l : (long) t & 0xffff;
        }

      W_UnlockLumpNum(lump); // cph - unlock the lump

      /* A lump that does not describe a usable blockmap is treated like
       * a missing one: build the map's own.  The level stays playable,
       * which is what the short-lump path above already does. */
      if (!P_BlockMapConsistent(count))
      {
        lprintf(LO_WARN, "P_LoadBlockMap: blockmap lump is inconsistent; "
                         "building one instead\n");
        Z_Free(blockmaplump);
        blockmaplump = NULL;
        P_CreateBlockMap();
      }
      else
      {
        bmaporgx = blockmaplump[0]*FRACUNIT;
        bmaporgy = blockmaplump[1]*FRACUNIT;
        bmapwidth = blockmaplump[2];
        bmapheight = blockmaplump[3];
      }
    }

  // clear out mobj chains - CPhipps - use calloc
  blocklinks = Z_Calloc ((size_t) bmapwidth*bmapheight, sizeof(*blocklinks), PU_LEVEL, 0);
  blockmap = blockmaplump+4;
}

//
// P_LoadReject - load the reject table, padding it if it is too short
// totallines must be the number returned by P_GroupLines()
// an underflow will be padded with zeroes, or a doom.exe z_zone header
// 
// this function incorporates e6y's RejectOverrunAddInt code:
// e6y: REJECT overrun emulation code
// It's emulated successfully if the size of overflow no more than 16 bytes.
// No more desync on teeth-32.wad\teeth-32.lmp.
// http://www.doomworld.com/vb/showthread.php?s=&threadid=35214

static void P_LoadReject(int lumpnum, int totallines)
{
  unsigned int length, required;
  uint8_t *newreject;

  // dump any old cached reject lump, then cache the new one
  if (rejectlump != -1)
    W_UnlockLumpNum(rejectlump);
  rejectlump   = lumpnum;
  rejectmatrix = NULL;
  if (rejectlump < 0)     /* a UDMF map has one by name, or has none */
    return;
  rejectmatrix = W_CacheLumpNum(rejectlump);

  required = (unsigned int)(((uint64_t)numsectors * numsectors + 7) / 8);
  length = W_LumpLength(rejectlump);

  if (length >= required)
    return; // nothing to do

  /* A zero-length REJECT is a deliberate modern-wad omission (chex3, most
   * ZDoom-era maps): everything may see everything, for which no table is
   * needed.  Of 35,000 sectors it would be 150 MB of zeroes. */
  if (!length && !demo_compatibility)
  {
    W_UnlockLumpNum(rejectlump);
    rejectlump   = -1;
    rejectmatrix = NULL;
    return;
  }

  // allocate a new block and copy the reject table into it; zero the rest
  // PU_LEVEL => will be freed on level exit
  newreject = Z_Malloc(required, PU_LEVEL, NULL);
  if (length > 0)
    memcpy(newreject, rejectmatrix, length);
  rejectmatrix = (const uint8_t *)newreject;
  memset(newreject + length, 0, required - length);
  // unlock the original lump, it is no longer needed
  W_UnlockLumpNum(rejectlump);
  rejectlump = -1;

  if (demo_compatibility)
  {
    // merged in RejectOverrunAddInt(), and the 4 calls to it, here
    unsigned int rejectpad[4] = {
      0,        // size, will be filled in using totallines
      0,        // part of the header of a doom.exe z_zone block
      50,       // DOOM_CONST_PU_LEVEL
      0x1d4a11  // DOOM_CONST_ZONEID
    };
    unsigned int i, pad = 0, *src = rejectpad;
    uint8_t *dest = newreject + length;

    rejectpad[0] = ((totallines*4+3)&~3)+24; // doom.exe zone header size

    // copy at most 16 bytes from rejectpad
    // emulating a 32-bit, little-endian architecture (can't memmove)
    for (i = 0; i < required - length && i < 16; i++) { // 16 hard-coded
      if (!(i&3)) // get the next 4 bytes to copy when i=0,4,8,12
        pad = *src++;
      *dest++ = pad & 0xff; // store lowest-significant byte
      pad >>= 8; // rotate the next byte down
    }
  }
  if (length)
    lprintf(LO_WARN, "P_LoadReject: REJECT too short (%u<%u) - padded\n",
            length, required);
  else
    lprintf(LO_DEBUG, "P_LoadReject: empty REJECT padded to %u bytes\n",
            required);
}

//
// P_GroupLines
// Builds sector line lists and subsector sector numbers.
// Finds block bounding boxes for sectors.
//
// killough 5/3/98: reformatted, cleaned up
// cph 18/8/99: rewritten to avoid O(numlines * numsectors) section
// It makes things more complicated, but saves seconds on big levels
// figgi 09/18/00 -- adapted for gl-nodes

// cph - convenient sub-function
static void P_AddLineToSector(line_t* li, sector_t* sector)
{
  fixed_t *bbox = (void*)sector->blockbox;

  sector->lines[sector->linecount++] = li;
  M_AddToBox (bbox, li->v1->x, li->v1->y);
  M_AddToBox (bbox, li->v2->x, li->v2->y);
}

/*
=================
=
= P_GroupLines
=
= Builds sector line lists and subsector sector numbers
= Finds block bounding boxes for sectors
=
= Returns total lines (needed by P_LoadReject)
=================
*/
static int P_GroupLines (void)
{
   register line_t *li;
   register sector_t *sector;
   int i,j, total = numlines;

   /* look up sector number for each subsector */
   for (i=0 ; i<numsubsectors ; i++)
   {
      seg_t *seg = &segs[subsectors[i].firstline];
      subsectors[i].sector = NULL;
      for(j=0; j<subsectors[i].numlines; j++)
      {
         if(seg->sidedef)
         {
            subsectors[i].sector = seg->sidedef->sector;
            break;
         }
         seg++;
      }
      if(subsectors[i].sector == NULL)
      {
         lprintf(LO_WARN, "P_GroupLines: subsector %d is part of no sector\n", i);
         subsectors[i].sector = sectors;
      }
   }

   /* count number of lines in each sector */
   for (i=0,li=lines; i<numlines; i++, li++)
   {
      li->frontsector->linecount++;
      if (li->backsector && li->backsector != li->frontsector)
      {
         li->backsector->linecount++;
         total++;
      }
   }

   {  // allocate line tables for each sector
      line_t **linebuffer = Z_Malloc(total*sizeof(line_t *), PU_LEVEL, 0);

      // e6y: REJECT overrun emulation code
      // moved to P_LoadReject

      for (i=0, sector = sectors; i<numsectors; i++, sector++)
      {
         sector->lines = linebuffer;
         linebuffer += sector->linecount;
         sector->linecount = 0;
         M_ClearBox(sector->blockbox);
      }
   }

   // Enter those lines
   for (i=0,li=lines; i<numlines; i++, li++)
   {
      P_AddLineToSector(li, li->frontsector);
      if (li->backsector && li->backsector != li->frontsector)
         P_AddLineToSector(li, li->backsector);
   }

   for (i=0, sector = sectors; i<numsectors; i++, sector++)
   {
      fixed_t *bbox = (void*)sector->blockbox; // cph - For convenience, so
      // I can sue the old code unchanged
      int block;

      // set the degenmobj_t to the middle of the bounding box
      if (comp[comp_sound])
      {
         sector->soundorg.x = WRAP_ADD(bbox[BOXRIGHT], bbox[BOXLEFT])/2;
         sector->soundorg.y = WRAP_ADD(bbox[BOXTOP], bbox[BOXBOTTOM])/2;
      }
      else
      {
         //e6y: fix sound origin for large levels
         sector->soundorg.x = bbox[BOXRIGHT]/2+bbox[BOXLEFT]/2;
         sector->soundorg.y = bbox[BOXTOP]/2+bbox[BOXBOTTOM]/2;
      }

      // adjust bounding box to map blocks
      block = P_BlockY(bbox[BOXTOP], MAXRADIUS);
      block = block >= bmapheight ? bmapheight-1 : block;
      sector->blockbox[BOXTOP]=block;

      block = P_BlockY(bbox[BOXBOTTOM], -MAXRADIUS);
      block = block < 0 ? 0 : block;
      sector->blockbox[BOXBOTTOM]=block;

      block = P_BlockX(bbox[BOXRIGHT], MAXRADIUS);
      block = block >= bmapwidth ? bmapwidth-1 : block;
      sector->blockbox[BOXRIGHT]=block;

      block = P_BlockX(bbox[BOXLEFT], -MAXRADIUS);
      block = block < 0 ? 0 : block;
      sector->blockbox[BOXLEFT]=block;
   }

   return total; // this value is needed by the reject overrun emulation code
}

//
// killough 10/98
//
// Remove slime trails.
//
// Slime trails are inherent to Doom's coordinate system -- i.e. there is
// nothing that a node builder can do to prevent slime trails ALL of the time,
// because it's a product of the integer coodinate system, and just because
// two lines pass through exact integer coordinates, doesn't necessarily mean
// that they will intersect at integer coordinates. Thus we must allow for
// fractional coordinates if we are to be able to split segs with node lines,
// as a node builder must do when creating a BSP tree.
//
// A wad file does not allow fractional coordinates, so node builders are out
// of luck except that they can try to limit the number of splits (they might
// also be able to detect the degree of roundoff error and try to avoid splits
// with a high degree of roundoff error). But we can use fractional coordinates
// here, inside the engine. It's like the difference between square inches and
// square miles, in terms of granularity.
//
// For each vertex of every seg, check to see whether it's also a vertex of
// the linedef associated with the seg (i.e, it's an endpoint). If it's not
// an endpoint, and it wasn't already moved, move the vertex towards the
// linedef by projecting it using the law of cosines. Formula:
//
//      2        2                         2        2
//    dx  x0 + dy  x1 + dx dy (y0 - y1)  dy  y0 + dx  y1 + dx dy (x0 - x1)
//   {---------------------------------, ---------------------------------}
//                  2     2                            2     2
//                dx  + dy                           dx  + dy
//
// (x0,y0) is the vertex being moved, and (x1,y1)-(x1+dx,y1+dy) is the
// reference linedef.
//
// Segs corresponding to orthogonal linedefs (exactly vertical or horizontal
// linedefs), which comprise at least half of all linedefs in most wads, don't
// need to be considered, because they almost never contribute to slime trails
// (because then any roundoff error is parallel to the linedef, which doesn't
// cause slime). Skipping simple orthogonal lines lets the code finish quicker.
//
// Please note: This section of code is not interchangable with TeamTNT's
// code which attempts to fix the same problem.
//
// Firelines (TM) is a Rezistered Trademark of MBF Productions
//

static void P_RemoveSlimeTrails(void)         // killough 10/98
{
  uint8_t *hit = calloc(1, numvertexes);         // Hitlist for vertices
  int i;
  for (i=0; i<numsegs; i++)                   // Go through each seg
  {
    const line_t *l;

    if (segs[i].miniseg == TRUE)        //figgi -- skip minisegs
    {
      free(hit);
      return;
    }

    l = segs[i].linedef;            // The parent linedef
    if (l->dx && l->dy)                     // We can ignore orthogonal lines
    {
    vertex_t *v = segs[i].v1;
    do
      if (!hit[v - vertexes])           // If we haven't processed vertex
        {
    hit[v - vertexes] = 1;        // Mark this vertex as processed
    if (v != l->v1 && v != l->v2) // Exclude endpoints of linedefs
      { // Project the vertex back onto the parent linedef
        int64_t dx2 = (int64_t) (l->dx >> FRACBITS) * (l->dx >> FRACBITS);
        int64_t dy2 = (int64_t) (l->dy >> FRACBITS) * (l->dy >> FRACBITS);
        int64_t dxy = (int64_t) (l->dx >> FRACBITS) * (l->dy >> FRACBITS);
        int64_t s = dx2 + dy2;
        int x0 = v->x, y0 = v->y, x1 = l->v1->x, y1 = l->v1->y;
        v->x = (int)((dx2 * x0 + dy2 * x1 + dxy * WRAP_SUB(y0, y1)) / s);
        v->y = (int)((dy2 * y0 + dx2 * y1 + dxy * WRAP_SUB(x0, x1)) / s);
      }
        }  // Obsfucated C contest entry:   :)
    while ((v != segs[i].v2) && (v = segs[i].v2));
  }
    }
  free(hit);
}

/*
=================
=
= P_SetupLevel
=
=================
*/


/* UDMF level detection and named-lump resolution.
 *
 * A UDMF map's directory is  MAPxx, TEXTMAP, [ZNODES|BLOCKMAP|REJECT|
 * BEHAVIOR|DIALOGUE ...], ENDMAP -- the geometry lives in the single
 * TEXTMAP lump and the BSP in a named ZNODES lump, so the fixed
 * lumpnum+ML_* offsets used for binary maps do not apply.  These helpers
 * detect TEXTMAP at label+1 and scan label+1..ENDMAP for a named lump. */
static dbool P_LevelIsUDMF(int lumpnum)
{
  int t = lumpnum + 1;
  return (t < numlumps && !strncasecmp(lumpinfo[t].name, "TEXTMAP", 8));
}

static int P_FindUDMFLump(int lumpnum, const char *name)
{
  int i;
  for (i = lumpnum + 1; i < numlumps; i++)
  {
    if (!strncasecmp(lumpinfo[i].name, "ENDMAP", 8))
      break;
    if (!strncasecmp(lumpinfo[i].name, name, 8))
      return i;
  }
  return -1;
}

/* How many blocks of each kind a TEXTMAP has: "thing", then a brace,
 * with perhaps a comment between them. */
static void P_CountUDMF(const char *p, size_t len, size_t *count)
{
  static const char *const kind[3] = { "thing", "linedef", "sector" };
  const char *end = p + len;
  dbool word = FALSE;             /* in a word, or a number */

  for (; p < end; p++)
  {
    int k;

    if (isalnum((unsigned char)*p) || *p == '_')
    {
      for (k = 0; k < 3 && !word; k++)
      {
        size_t      w = strlen(kind[k]);
        const char *q = p + w;
        if (w > (size_t)(end - p) || strncasecmp(p, kind[k], w))
          continue;
        while (q < end && *q != '{' && (isspace((unsigned char)*q) || *q == '/'))
          if (*q++ == '/')
            while (q < end && *q != '\n')
              q++;
        if (q < end && *q == '{')
          count[k]++;
        break;
      }
      word = TRUE;
    }
    else
      word = FALSE;
  }
}

/* The most a map there is comes to, at so many bytes for each thing,
 * line and sector. */
size_t P_LargestMap(size_t thing, size_t line, size_t sector)
{
  size_t most = 0;
  int    i;

  for (i = 1; i < numlumps; i++)
  {
    size_t count[3] = { 0, 0, 0 };
    size_t need;

    if (!strncasecmp(lumpinfo[i].name, "TEXTMAP", 8))
    {
      P_CountUDMF((const char *)W_CacheLumpBytes(i), (size_t)W_LumpLength(i), count);
      W_UnlockLumpBytes(i);
    }
    else if (!strncasecmp(lumpinfo[i].name, "THINGS", 8)
          && i - ML_THINGS + ML_BLOCKMAP < numlumps
          && !strncasecmp(lumpinfo[i - ML_THINGS + ML_LINEDEFS].name, "LINEDEFS", 8)
          && !strncasecmp(lumpinfo[i - ML_THINGS + ML_SECTORS].name, "SECTORS", 8))
    {
      int at   = i - ML_THINGS;
      int more = at + ML_BLOCKMAP + 1 < numlumps
              && !strncasecmp(lumpinfo[at + ML_BLOCKMAP + 1].name, "BEHAVIOR", 8);
      count[0] = (size_t)W_LumpLength(at + ML_THINGS)   / (more ? 20 : 10);
      count[1] = (size_t)W_LumpLength(at + ML_LINEDEFS) / (more ? 16 : 14);
      count[2] = (size_t)W_LumpLength(at + ML_SECTORS)  / 26;
    }
    else
      continue;
    need = count[0] * thing + count[1] * line + count[2] * sector;
    if (need > most)
      most = need;
  }
  return most;
}

/* Resolve a map lump by its marker.  A pk3 may carry several lumps that
 * share the map's name -- ZDoom community packs routinely ship an ACS
 * library acs/<name>.o and source acs/<name>.acs beside maps/<name>.wad,
 * all of which flatten to the same 8-char lump name.  W_GetNumForName
 * returns the last (the ACS object), so prefer the occurrence that is a
 * real map header: the one immediately followed by TEXTMAP (UDMF) or
 * THINGS (binary).  Falls back to the plain lookup when none qualifies. */
static int P_FindMapMarker(const char *name)
{
  static char     last_name[9];
  static unsigned last_inits;
  static int      last;
  int i, found = -1;

  /* every load of a state asks, and there may be thousands of lumps */
  if (last_inits == w_inits && !strncasecmp(last_name, name, 8))
    return last;
  for (i = 0; i + 1 < numlumps; i++)
    if (!strncasecmp(lumpinfo[i].name, name, 8) &&
        (!strncasecmp(lumpinfo[i + 1].name, "TEXTMAP", 8) ||
         !strncasecmp(lumpinfo[i + 1].name, "THINGS", 8)))
      found = i;            /* last real marker wins (PWAD override order) */
  last = (found >= 0) ? found : W_GetNumForName(name);
  strncpy(last_name, name, 8);
  last_inits = w_inits;
  return last;
}

/* ====================================================================
 * UDMF runtime consumers (text map format).  Mirror the binary P_Load*
 * loaders against the udmf parser output; only engine-carried fields are
 * consumed (the DSDA tier -- no slopes/3D-floors/portals/ZScript).
 * ==================================================================== */

/* ------------------------------------------------------------------ */
/* Vertexes                                                            */
/* ------------------------------------------------------------------ */
static void P_LoadUDMFVertexes(void)
{
  int i;

  numvertexes = (int)udmf.num_vertices;
  vertexes = Z_Calloc(numvertexes, sizeof(vertex_t), PU_LEVEL, 0);

  for (i = 0; i < numvertexes; i++)
  {
    vertexes[i].x = udmf.vertices[i].x;
    vertexes[i].y = udmf.vertices[i].y;

    /* ZDoom UDMF vertex-slope heights: a zfloor/zceiling key on a vertex
     * feeds the same per-sector plane fit as the 1504/1505 things, keyed
     * on the vertex coordinate.  Registered here so P_SpawnVertexSlopes
     * sees them alongside any slope-vertex things. */
    if (udmf.vertices[i].zfloor_set)
      P_AddSlopeVertex(vertexes[i].x, vertexes[i].y,
                       udmf.vertices[i].zfloor, 0);
    if (udmf.vertices[i].zceiling_set)
      P_AddSlopeVertex(vertexes[i].x, vertexes[i].y,
                       udmf.vertices[i].zceiling, 1);
  }
}

/* ------------------------------------------------------------------ */
/* Sectors -- mirrors P_LoadSectors; only engine-carried fields set.   */
/* ------------------------------------------------------------------ */
static void P_LoadUDMFSectors(void)
{
  int i;

  numsectors = (int)udmf.num_sectors;
  sectors = Z_Calloc(numsectors, sizeof(sector_t), PU_LEVEL, 0);
  R_StartSyntheticFlats();

  for (i = 0; i < numsectors; i++)
  {
    sector_t *ss = sectors + i;
    const udmf_sector_t *ms = &udmf.sectors[i];

    ss->cachedheight  = 0;
    ss->floorheight   = (fixed_t)((unsigned)ms->heightfloor * FRACUNIT);
    ss->ceilingheight = (fixed_t)((unsigned)ms->heightceiling * FRACUNIT);
    ss->floorpic      = R_FlatNumForName(ms->texturefloor);
    ss->ceilingpic    = R_FlatNumForName(ms->textureceiling);
    ss->lightlevel    = (short)ms->lightlevel;
    ss->special       = (short)ms->special;
    ss->oldspecial    = (short)ms->special;
    ss->tag           = (short)ms->id;
    ss->thinglist     = NULL;
    ss->touching_thinglist = NULL;
    ss->nextsec       = -1;
    ss->prevsec       = -1;
    /* Flat panning: the UDMF xpanning/ypanning fields set the floor and
     * ceiling texture offset directly, the same field the Boom scroller
     * specials drive at runtime.  GZDoom maps the panning value straight onto
     * the plane offset with no negation (SetXOffset(floor, value)) and its
     * software flat drawer uses the same "xoffs + worldX, yoffs - worldY"
     * convention as r_plane, so a positive value converts to fixed-point map
     * units unchanged. */
    ss->floor_xoffs   = (fixed_t)(ms->xpanningfloor   * FRACUNIT);
    ss->floor_yoffs   = (fixed_t)(ms->ypanningfloor   * FRACUNIT);
    ss->ceiling_xoffs = (fixed_t)(ms->xpanningceiling * FRACUNIT);
    ss->ceiling_yoffs = (fixed_t)(ms->ypanningceiling * FRACUNIT);
    ss->heightsec     = -1;
    ss->floorlightsec = -1;
    ss->ceilinglightsec = -1;

    /* Sector friction: the UDMF frictionfactor is the per-tic momentum
     * retention in [0,1] -- the same quantity Boom stores as a 16.16 fraction
     * (ORIG_FRICTION = 0xE800 = 0.90625), so it is in Boom units
     * already.  Set friction/movefactor and the FRICTION_MASK special
     * bit that P_GetFriction gates on; that bit is an independent generalized
     * modifier, so it does not disturb the sector's ZDoom special type.
     * movefactor uses the same ice/mud split P_SpawnFriction derives for
     * linedef-driven friction.  GZDoom activates friction on frictionfactor
     * alone (SECF_FRICTION), so a present field is enough here too. */
    if (ms->friction_set)
    {
      int fr = ms->frictionfactor;
      int mf;
      if (fr > FRACUNIT) fr = FRACUNIT;
      if (fr < 0)        fr = 0;
      if (fr > ORIG_FRICTION)                    /* ice: retains momentum */
        mf = ((0x10092 - fr) * 0x70) / 0x158;
      else                                       /* mud: sheds momentum */
        mf = ((fr - 0xDB34) * 0xA) / 0x80;
      if (mf < 32) mf = 32;
      ss->friction   = fr;
      ss->movefactor = mf;
      /* Flag the sector as a friction sector.  P_SpawnSpecials translates a
       * ZDoom map's sector special, shifting ZDoom's generalized flags down by
       * 3 (ZDoom friction 0x0800 -> Boom FRICTION_MASK 0x100), so set the
       * pre-translation ZDoom bit here.  Setting FRICTION_MASK (0x100) directly
       * would be read as part of ZDoom's damage mask (0x0300) and mistranslated,
       * losing the friction flag P_GetFriction gates on. */
      ss->special    = (short)(ss->special | 0x0800);
    }

    /* ZDoom per-plane light: lightfloor/lightceiling and their absolute flags
     * are parsed but were dropped; the renderer (R_FakeFlat) now honours them. */
    ss->lightfloor            = (short)ms->lightfloor;
    ss->lightceiling          = (short)ms->lightceiling;
    ss->lightfloor_absolute   = (ms->flags & UDMF_SECF_LIGHTFLOORABSOLUTE)   ? 1 : 0;
    ss->lightceiling_absolute = (ms->flags & UDMF_SECF_LIGHTCEILINGABSOLUTE) ? 1 : 0;

  }
  R_LevelSyntheticFlats();
}

/* ------------------------------------------------------------------ */
/* SideDefs -- mirrors P_LoadSideDefs2.                                */
/* ------------------------------------------------------------------ */
static void P_LoadUDMFSideDefs(void)
{
  int i;

  numsides = (int)udmf.num_sides;
  sides = Z_Calloc(numsides, sizeof(side_t), PU_LEVEL, 0);

  for (i = 0; i < numsides; i++)
  {
    const udmf_side_t *ms = &udmf.sides[i];
    side_t *sd = sides + i;
    unsigned int sector_num;

    sd->textureoffset = (fixed_t)((unsigned)ms->offsetx * FRACUNIT);
    sd->rowoffset     = (fixed_t)((unsigned)ms->offsety * FRACUNIT);

    sector_num = (unsigned int)ms->sector;
    if (sector_num >= (unsigned int)numsectors)
    {
      lprintf(LO_WARN, "P_LoadUDMFSideDefs: sidedef %i has out-of-range sector num %u\n",
              i, sector_num);
      sector_num = 0;
    }
    sd->sector = &sectors[sector_num];

    /* UDMF stores texture names directly; no 242-colormap overload here
     * (that is a Boom binary-sidedef trick driven by the linedef special,
     * not part of the UDMF text fields). */
    sd->midtexture    = R_SafeTextureNumForName(ms->texturemiddle, i);
    sd->toptexture    = R_SafeTextureNumForName(ms->texturetop, i);
    sd->bottomtexture = R_SafeTextureNumForName(ms->texturebottom, i);
  }
}

/* ------------------------------------------------------------------ */
/* LineDefs -- fills source fields then calls the shared finalizer.    */
/* ------------------------------------------------------------------ */

/* UDMF line flags share the low Boom bit layout (BLOCKING=1 .. PASSUSE
 * =0x200).  Copy only the bits the engine's 16-bit line flags understand. */
#define UDMF_LINE_ENGINE_FLAGS \
  (UDMF_ML_BLOCKING | UDMF_ML_BLOCKMONSTERS | UDMF_ML_TWOSIDED | \
   UDMF_ML_DONTPEGTOP | UDMF_ML_DONTPEGBOTTOM | UDMF_ML_SECRET | \
   UDMF_ML_SOUNDBLOCK | UDMF_ML_DONTDRAW | UDMF_ML_MAPPED | UDMF_ML_PASSUSE)

static void P_LoadUDMFLineDefs(void)
{
  int i;

  numlines = (int)udmf.num_lines;
  P_NewLines();

  for (i = 0; i < numlines; i++)
  {
    line_t *ld = lines + i;
    const udmf_line_t *mld = &udmf.lines[i];
    int mv1, mv2;

    if (map_format.zdoom)
    {
      /* Hexen flag layout: PASSUSE (0x200) and the MBF21 bits (0x1000,
       * 0x2000) collide with REPEATSPECIAL and the SPAC field, so only
       * the low Doom bits are copied; activation is rebuilt from the
       * UDMF flags.  The Hexen model holds a single activation class:
       * pick by priority and fall back to SPAC_NONE so static specials
       * (Plane_Align, Sector_Set3DFloor, portals) stay inert -- a bare
       * flags word would read as SPAC_CROSS and fire on walkover.
       * monsteractivate is a modifier the single-slot model cannot
       * carry alongside a player activation; it maps to SPAC_MCROSS
       * only when no player activation is present. */
      int spac = SPAC_NONE;

      if (mld->flags & (UDMF_ML_PLAYERUSE | UDMF_ML_PLAYERUSEBACK))
        spac = SPAC_USE;
      else if (mld->flags & (UDMF_ML_PLAYERCROSS | UDMF_ML_ANYCROSS))
        spac = SPAC_CROSS;
      else if (mld->flags & (UDMF_ML_MONSTERCROSS | UDMF_ML_MONSTERACTIVATE))
        spac = SPAC_MCROSS;
      else if (mld->flags & UDMF_ML_IMPACT)
        spac = SPAC_IMPACT;
      else if (mld->flags & UDMF_ML_PLAYERPUSH)
        spac = SPAC_PUSH;
      else if (mld->flags & UDMF_ML_MISSILECROSS)
        spac = SPAC_PCROSS;

      ld->flags = (unsigned short)
        (mld->flags & (UDMF_LINE_ENGINE_FLAGS & ~(udmf_line_flags_t)UDMF_ML_PASSUSE));
      ld->flags |= (unsigned short)(spac << HML_SPAC_SHIFT);
      if (mld->flags & UDMF_ML_REPEATSPECIAL)
        ld->flags |= ML_REPEATSPECIAL;
      /* The SPAC field holds a single class.  ZDoom lines commonly grant a
       * monster activation alongside the player one -- most usefully a line
       * tagged both playercross and monstercross.  When the primary class is
       * player-cross and a monster-cross flag is also set, record that
       * monsters may trigger it too (monsters never "use" lines here, so only
       * the cross pairing is bridged). */
      if (spac == SPAC_CROSS &&
          (mld->flags & (UDMF_ML_MONSTERCROSS | UDMF_ML_MONSTERACTIVATE)))
        ld->flags |= ML_MONSTERSCANACTIVATE;
    }
    else
      ld->flags = (unsigned short)(mld->flags & UDMF_LINE_ENGINE_FLAGS);
    ld->special = (short)mld->special;
    /* In the Hexen/UDMF model the editor "id" is the line tag. */
    ld->tag     = (mld->id >= 0) ? mld->id : 0;
    ld->args[0] = mld->arg0;
    ld->args[1] = mld->arg1;
    ld->args[2] = mld->arg2;
    ld->args[3] = mld->arg3;
    ld->args[4] = mld->arg4;

    /* ZDoom translucent surfaces: a two-sided line with alpha < 1 (or the
     * Boom/ZDoom Translucent flag) blends its mid-texture against the scene.
     * Non-additive lines take an alpha blend (translucent = 1); additive
     * ("Add" renderstyle) lines, the map's fake light beams, take the additive
     * path (translucent = 2).  Either way the weight is the line's own alpha,
     * quantised to 0..32, so glass blends and beams glow at their true alpha
     * instead of a fixed bucket.  A 50/50 blend would dim an additive beam;
     * additive brightens, so it reads as a glow. */
    {
      const char *rs = mld->renderstyle;
      int additive = (rs[0] == 'a' || rs[0] == 'A') &&
                     (rs[1] == 'd' || rs[1] == 'D') &&
                     (rs[2] == 'd' || rs[2] == 'D');
      if (mld->alpha < 1.0f || (mld->flags & UDMF_ML_TRANSLUCENT))
      {
        int a32 = (int)(mld->alpha * 32.0f + 0.5f);
        if (a32 < 1)  a32 = 1;     /* a fully-transparent 2s line still draws */
        if (a32 > 32) a32 = 32;
        ld->translucent = additive ? 2 : 1;
        ld->alpha       = (unsigned char)a32;
      }
    }

    mv1 = mld->v1;
    mv2 = mld->v2;
    ld->sidenum[0] = (mld->sidefront >= 0) ? mld->sidefront : NO_INDEX;
    ld->sidenum[1] = (mld->sideback  >= 0) ? mld->sideback  : NO_INDEX;

    P_FinalizeLineDef(ld, mv1, mv2, i);
    if (level_setup_failed)
      return;

    /* Derive front/back sectors from the sidedefs, as P_LoadLineDefs2 does
     * for binary maps.  Sidedefs are already loaded at this point.  After
     * P_FinalizeLineDef, sidenum[0] is guaranteed valid (it substitutes the
     * dummy sidedef 0 for a missing right side). */
    ld->frontsector = sides[ld->sidenum[0]].sector;
    ld->backsector  = (ld->sidenum[1] != NO_INDEX)
                      ? sides[ld->sidenum[1]].sector : NULL;
  }
}

/* ------------------------------------------------------------------ */
/* Things -- mirrors the Hexen branch of P_LoadThings, spawning through */
/* the narrow mapthing_t plus the hexen_thing_* staging globals.        */
/* ------------------------------------------------------------------ */
static void P_LoadUDMFThings(void)
{
  int n, many = P_ThingsToDo((int)udmf.num_things);

  for (n = 0; n < many; n++)
  {
    const udmf_thing_t *dmt = &udmf.things[P_ThingToDo(n)];
    mapthing_t mt;

    /* to map units: the narrow mapthing_t carries short x/y, matching the
     * binary path */
    mt.x       = (short)(dmt->x >> FRACBITS);
    mt.y       = (short)(dmt->y >> FRACBITS);
    mt.angle   = (short)dmt->angle;
    mt.type    = (short)dmt->type;
    mt.options = 0;

    /* skill / multiplayer / ambush flags -> engine MTF_* options */
    if (dmt->flags & UDMF_TF_SKILL1) mt.options |= MTF_EASY;
    if (dmt->flags & UDMF_TF_SKILL2) mt.options |= MTF_EASY;
    if (dmt->flags & UDMF_TF_SKILL3) mt.options |= MTF_NORMAL;
    if (dmt->flags & UDMF_TF_SKILL4) mt.options |= MTF_HARD;
    if (dmt->flags & UDMF_TF_SKILL5) mt.options |= MTF_HARD;
    if (dmt->flags & UDMF_TF_AMBUSH) mt.options |= MTF_AMBUSH;
    /* UDMF uses positive single/coop/dm presence flags.  The Hexen thing
     * model (active for ZDoom-namespace maps) filters by the same
     * positive convention, so those bits pass straight through; the Doom
     * model inverts to MTF_NOTSINGLE/NOTCOOP/NOTDM (absent => "not"). */
    if (map_format.hexen)
    {
      if (dmt->flags & UDMF_TF_SINGLE) mt.options |= MTF_HEXEN_GSINGLE;
      if (dmt->flags & UDMF_TF_COOP)   mt.options |= MTF_HEXEN_GCOOP;
      if (dmt->flags & UDMF_TF_DM)     mt.options |= MTF_HEXEN_GDEATHMATCH;
      if (dmt->flags & UDMF_TF_FRIEND) mt.options |= MTF_ZDOOM_FRIENDLY;
    }
    else
    {
      if (!(dmt->flags & UDMF_TF_SINGLE)) mt.options |= MTF_NOTSINGLE;
      if (!(dmt->flags & UDMF_TF_COOP))   mt.options |= MTF_NOTCOOP;
      if (!(dmt->flags & UDMF_TF_DM))     mt.options |= MTF_NOTDM;
      if (dmt->flags & UDMF_TF_FRIEND)    mt.options |= MTF_FRIEND;
    }

    /* stage the Hexen scripted-special args for P_SpawnMapThing */
    hexen_thing_tid     = (short)dmt->id;
    hexen_thing_special = dmt->special;
    hexen_thing_args[0] = dmt->arg0;
    hexen_thing_args[1] = dmt->arg1;
    hexen_thing_args[2] = dmt->arg2;
    hexen_thing_args[3] = dmt->arg3;
    hexen_thing_args[4] = dmt->arg4;

    /* thing z-offset (items/monsters on 3D floors and ledges, decorations
     * hung from the ceiling): the binary Hexen loader stages hmt->height the
     * same way and P_SpawnMapThing adds it to the spawn Z.  UDMF holds it in
     * full precision; convert to map units, 0 when absent so it cannot
     * inherit a stale value from a previously loaded map. */
    hexen_thing_height  = (short)(dmt->height >> FRACBITS);

    /* ZDoom vertex-slope things: record the parsed height at the thing's
     * full-precision vertex coordinate and consume it before the narrow
     * mapthing_t spawn (which would truncate the position and spam
     * "Unknown Thing type"). */
    if (dmt->type == 1504 || dmt->type == 1505)
    {
      if (dmt->height_set)
        P_AddSlopeVertex(dmt->x, dmt->y, dmt->height, dmt->type == 1505);
      continue;
    }

    if (!P_IsDoomnumAllowed(mt.type))
      continue;

    P_DoMapThing(&mt);
  }
}

/* dsda_ParseUDMF and the scanner take a void-returning error callback, but
 * the engine's I_Error returns bool, so it can't be passed (or cast) without
 * tripping -Wcast-function-type.  This thin void wrapper forwards a formatted
 * message to I_Error, which aborts.  A string of the map's may be in it, of
 * any length. */
static void P_UDMFError(const char *fmt, ...)
{
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  I_Error("%s", msg);
}

/* ---- the same level again -------------------------------------------------
 *
 * A state is loaded into its level as it is when it starts, so a rewind, and
 * run-ahead each frame, sets the same one up over and over.  What comes of
 * its lumps is then the same: from the first load of a state on it is kept
 * (PU_MAP), and what the game changes of it is put back from a copy. */

/* all that the lumps, what is spawned, and what a renderer makes of them go by */
typedef struct
{
  int lump, gl_lump, episode, map, skill, compat, sound, deathmatch, netgame;
  int players;
} setup_t;

static setup_t last_setup;
static dbool   last_setup_whole;    /* and it was gone through with */

dbool p_loading_state;              /* set around the setup a state asks for */

static struct
{
  struct { void *live; size_t size; } part[4];
  size_t         line;              /* so much of each line, and last */
  unsigned char *copy;              /* of the parts; NULL: nothing is kept */
  int            reject;            /* the lump that is locked, or -1 */
  int            polyobjs;          /* the map can have them */
} kept;

static dbool P_SameSetup(int lump, int gl_lump, int episode, int map,
                         int skill)
{
  setup_t now;
  dbool   same;
  int     i;

  memset(&now, 0, sizeof(now));
  now.lump       = lump;
  now.gl_lump    = gl_lump;
  now.episode    = episode;
  now.map        = map;
  now.skill      = skill;
  now.compat     = compatibility_level;
  now.sound      = comp[comp_sound];
  now.deathmatch = deathmatch;
  now.netgame    = netgame;
  for (i = 0; i < MAXPLAYERS; i++)
    now.players |= (playeringame[i] != 0) << i;
  same = last_setup_whole && !memcmp(&now, &last_setup, sizeof(now));
  last_setup       = now;
  last_setup_whole = FALSE;
  return same;
}

static void P_DropMap(void)
{
  P_ForgetThingsToDo();
  if (!kept.copy)
    return;
  free(kept.copy);
  memset(&kept, 0, sizeof(kept));
  PO_DropMap();
  P_ForgetPlaces();
  Z_FreeTags(PU_MAP, PU_MAP);
}

int *speciallines;
int  numspeciallines;
int  numlinesides;

static void P_ListSpecialLines(void)
{
  int i, n = 0;

  numlinesides = 0;
  for (i = 0; i < numlines; i++)
  {
    n            += lines[i].special != 0;
    numlinesides += (lines[i].sidenum[0] != NO_INDEX) + (lines[i].sidenum[1] != NO_INDEX);
  }
  speciallines    = Z_Malloc((n + 1) * sizeof(*speciallines), PU_LEVEL, 0);
  numspeciallines = n;
  for (i = n = 0; i < numlines; i++)
    if (lines[i].special)
      speciallines[n++] = i;
}

/* Once the lumps are read, and before anything is spawned.  The things of a
 * UDMF map are kept where they were read to (dsda_DoneUDMF). */
static void P_KeepMap(void)
{
#ifndef MEMORY_LOW
  size_t all = 0, at = 0;
  int    i, n = 0;

#define PART(p, count) \
  kept.part[n].live = p; \
  all += kept.part[n++].size = (size_t)(count) * sizeof(*p)
  PART(sectors, numsectors);
  PART(sides, numsides);
  if (map_format.polyobjs)          /* their segs are po_man.c's to keep */
  {
    PART(vertexes, numvertexes);
    PART(subsectors, numsubsectors);
  }
#undef PART
  kept.line = map_format.polyobjs ? sizeof(*lines) : offsetof(line_t, v1);
  if (!(kept.copy = (unsigned char *)malloc(all + numlines * kept.line + 1)))
  {
    memset(&kept, 0, sizeof(kept));
    return;
  }
  for (i = 0; i < n; i++)
  {
    memcpy(kept.copy + at, kept.part[i].live, kept.part[i].size);
    at += kept.part[i].size;
  }
  for (i = 0; i < numlines; i++, at += kept.line)
    memcpy(kept.copy + at, &lines[i], kept.line);
  kept.reject   = rejectlump;
  kept.polyobjs = map_format.polyobjs;
  P_KeepSlopeVertices();
  PO_KeepMap();
  Z_MoveTag(PU_LEVEL, PU_MAP);
#endif
}

/* Without one of each there is nothing to stand in, and what comes next
 * would look at the first. */
static dbool P_MapHasParts(void)
{
  if (!level_setup_failed && (numvertexes < 1 || numsectors < 1 || numsides < 1 || numlines < 1))
  {
    I_Error("P_SetupLevel: the map has no vertexes, sectors, sides or lines");
    level_setup_failed = TRUE;
  }
  return !level_setup_failed;
}

static void P_RestoreMap(void)
{
  size_t at = 0;
  int    i;

  for (i = 0; i < 4 && kept.part[i].live; i++)
  {
    memcpy(kept.part[i].live, kept.copy + at, kept.part[i].size);
    at += kept.part[i].size;
  }
  /* (each of a size that is known here is a copy without a call) */
  if (kept.line == sizeof(*lines))
    memcpy(lines, kept.copy + at, numlines * sizeof(*lines));
  else
    for (i = 0; i < numlines; i++, at += offsetof(line_t, v1))
      memcpy(&lines[i], kept.copy + at, offsetof(line_t, v1));
  memset(blocklinks, 0, (size_t)bmapwidth * bmapheight * sizeof(*blocklinks));
  if (map_format.polyobjs)
  {
    PO_RestoreSegs();
    PO_ResetBlockMap(false);
  }
  /* its lock went when the setup began */
  if (kept.reject >= 0)
  {
    rejectlump   = kept.reject;
    rejectmatrix = W_CacheLumpNum(rejectlump);
  }
}

/* the first there is of a player's own, or of another's; NULL for none */
static const mapthing_t *P_AnyPlayerStart(int player)
{
   int p, n;

   for (n = 0; n < MAXPLAYERS; n++)
      for (p = 0; p < MAX_PLAYER_STARTS; p++)
         if (playerstarts[p][(player + n) % MAXPLAYERS].options)
            return &playerstarts[p][(player + n) % MAXPLAYERS];
   return NULL;
}

/* `named` is what MAPINFO or UMAPINFO has as the map's lump, or NULL. */
static void P_MapLumpNames(const char *named, int episode, int map,
                           char lumpname[9], char gl_lumpname[9])
{
   int mi_epi = -1, mi_map = -1;
   int mi_named    = named && named[0];
   int mi_standard = mi_named && G_ValidateMapName(named, &mi_epi, &mi_map);

   /* Load straight from the MAPINFO lump name when it is either a
    * non-standard name the MAPnn/ExMy derivation cannot express (e.g.
    * ZDCMP2), or a standard name whose map number is not launchable by
    * the numeric path (MAP00 -- which G_InitNew clamps up to map 1, so
    * the derivation below would wrongly pick MAP01). */
   if (mi_named && (!mi_standard || mi_map < 1))
   {
      /* Such maps may be UDMF carrying nodes inline (ZNODES), so no
       * separate GL_ lump applies; point gl_lumpname at a name that
       * cannot resolve. */
      strncpy(lumpname, named, 8);
      lumpname[8] = 0;
      snprintf(gl_lumpname, 9, "GL_%.5s", lumpname);
   }
   else if (gamemode == commercial)
   {
      snprintf(lumpname, 9, "map%02d", map);        // killough 1/24/98: simplify
      snprintf(gl_lumpname, 9, "gl_map%02d", map);  // figgi
   }
   else
   {
      snprintf(lumpname, 9, "E%dM%d", episode, map);   // killough 1/24/98: simplify
      snprintf(gl_lumpname, 9, "GL_E%iM%i", episode, map); // figgi
   }
}

/* A sum of what a savegame of a map goes by: its lines, sides, sectors and
 * scripts, and the things when they have polyobjects among them.  The nodes
 * may be built anew.  0 when there is no such map. */
uint32_t P_MapSum(const char *named, int episode, int map)
{
   static const char *const part[] = { "LINEDEFS", "SIDEDEFS", "VERTEXES",
      "SECTORS", "BEHAVIOR", "TEXTMAP", "THINGS" };
   static char     last_name[9];
   static unsigned last_inits;
   static uint32_t last_sum;
   char     lumpname[9], gl_lumpname[9];
   uint32_t sum = 0;
   int      i, k, end, lump, parts = 6;

   P_MapLumpNames(named, episode, map, lumpname, gl_lumpname);
   if (last_inits == w_inits && !strcasecmp(last_name, lumpname))
      return last_sum;
   lump = P_FindMapMarker(lumpname);
   if (lump < 0)
      return 0;
   end = lump + 1;
   if (P_LevelIsUDMF(lump))
      while (end < numlumps && strncasecmp(lumpinfo[end].name, "ENDMAP", 8))
         end++;
   else
      end = MIN(numlumps, lump + ML_BLOCKMAP + 2);
   for (i = lump + 1; i < end; i++)
      if (!strncasecmp(lumpinfo[i].name, "BEHAVIOR", 8))
         parts = 7;
   for (i = lump + 1; i < end; i++)
      for (k = 0; k < parts; k++)
         if (!strncasecmp(lumpinfo[i].name, part[k], 8) && W_LumpLength(i))
         {
            sum = encoding_crc32(sum, (const uint8_t *)W_CacheLumpBytes(i),
                  W_LumpLength(i));
            W_UnlockLumpBytes(i);
         }
   strcpy(last_name, lumpname);
   last_inits = w_inits;
   return last_sum = sum ? sum : 1;
}

void P_SetupLevel(int episode, int map, int playermask, skill_t skill)
{
   int   i;
   char  lumpname[9];
   int   lumpnum;

   char  gl_lumpname[9];
   int   gl_lumpnum;
   dbool udmf_level, again;

   R_StopAllInterpolations();

   level_setup_failed = FALSE;

   /* a new level invalidates any ACS view camera from the previous one */
   zacs_view_camera = NULL;
   line_args_changed = 0;
   skyview.active = 0;   /* and any 3D skybox (SkyViewpoint) from the previous map */

   /* Select the per-game map format before any linedefs/specials are
    * processed.  For Doom this installs the Doom descriptor (no behaviour
    * change); Heretic/Hexen selection is added later. */
   P_ApplyMapFormat();

   totallive = totalkills = totalitems = totalsecret = wminfo.maxfrags = 0;
  po_NumPolyobjs = 0; /* hexen */
   wminfo.partime = 180;

   for (i=0; i<MAXPLAYERS; i++)
      players[i].killcount = players[i].secretcount = players[i].itemcount = 0;

   // Initial height of PointOfView will be set by player think.
   players[consoleplayer].viewz = 1;

   // Make sure all sounds are stopped before Z_FreeTags.
   if (hexen)
      SN_StopAllSequences();
   S_Start();

   Z_ACSReset();          /* it has memory hanging off the level's */
   P_PlayersForget(NULL);
   P_ButtonsLoad(NULL, 0);   /* the switches to come out again, of its lines */
   Z_FreeTags(PU_LEVEL, PU_PURGELEVEL-1);
   if (rejectlump != -1) { // cph - unlock the reject table
      W_UnlockLumpNum(rejectlump);
      rejectlump = -1;
   }

   P_InitThinkers();
   BlockingMobj = NULL;
   U_ZSecActClear();    /* forget the previous level's sector actions */
   P_ConversationEnd();   /* close any conversation left open */
   P_ConversationClear(); /* drop the previous level's Strife dialogue */
   R_ClearDecals();     /* drop the previous level's wall decals */

   if (hexen)
      P_InitCreatureCorpseQueue();

   // if working with a devlopment map, reload it
   //    W_Reload ();     killough 1/31/98: W_Reload obsolete

   // find map name
   P_MapLumpNames(gamemapinfo ? gamemapinfo->mapname : NULL, episode, map,
                  lumpname, gl_lumpname);

   lumpnum = P_FindMapMarker(lumpname);
   gl_lumpnum = W_CheckNumForName(gl_lumpname); // figgi

   leveltime = 0; totallive = 0;

#ifndef MEMORY_LOW
   /* a state may be asked for at any time of play, and has it */
   if (lumpnum >= 0)
      P_MapSum(gamemapinfo ? gamemapinfo->mapname : NULL, episode, map);
#endif

   if (lumpnum < 0)
   {
      /* no such map, which is logged: nothing after it is one either */
      level_setup_failed = TRUE;
      P_DropMap();
      return;
   }

   // note: most of this ordering is important

   // killough 3/1/98: P_LoadBlockMap call moved down to below
   // killough 4/4/98: split load of sidedefs into two parts,
   // to allow texture names to be used in special linedefs

   /* Hexen-format maps carry a BEHAVIOR lump right after BLOCKMAP.  When the
    * Hexen game flag is set the Hexen-sized linedef/thing loaders (selected via
    * map_format) handle the larger records.  When a BEHAVIOR-bearing map turns
    * up in a Doom-game wad it is ZDoom's 'Doom-in-Hexen' format (issue #86,
    * chex3.wad): install the zdoom descriptor so the loaders use the Hexen
    * record sizes and P_SpawnMapThing filters by the positive game-mode bits.
    * Line and sector specials are ZDoom-numbered: the descriptor's executor
    * translates the ZDoom-only action specials onto the Hexen dispatchers,
    * and P_SpawnSpecials translates the sector specials onto Doom's.
    * Plane_Align (181) slopes are spawned by P_SpawnZDoomSlopes and drawn
    * as tilted visplanes like any other sloped sector. */
   if ((i = lumpnum + ML_BLOCKMAP + 1) < numlumps
         && !strncasecmp(lumpinfo[i].name, "BEHAVIOR", 8)
         && !hexen)
   {
      lprintf(LO_INFO,
              "P_SetupLevel: %s: ZDoom Doom-in-Hexen format map; "
              "specials translated (incl. Plane_Align slopes)\n", lumpname);
      P_ApplyZDoomInDoomMapFormat();
   }

   // figgi 10/19/00 -- check for gl lumps and load them
   udmf_level = P_LevelIsUDMF(lumpnum);

   P_ClearSkyboxes();           /* and last level's skybox cameras/pickers */
   P_ClearSectorPortals();      /* and last level's stacked-sector portals */
   P_ClearLinePortals();

   again = P_SameSetup(lumpnum, gl_lumpnum, episode, map, skill);
   if (!again || (kept.copy && kept.polyobjs && !PO_MapKept()))
      P_DropMap();
   if (!kept.copy)
      P_FreeSight();

   if (kept.copy)
   {
      if (udmf_level && udmf_namespace == UDMF_ZDOOM && !raven)
         P_ApplyZDoomInDoomMapFormat();
      P_RestoreSlopeVertices();
      P_RestoreMap();
      goto spawn;
   }

   P_ClearSlopeVertices();      /* drop last level's vertex-slope markers
                                 * before any vertex/thing load registers
                                 * this level's */

   if (udmf_level)
   {
      int textmap = lumpnum + 1;
      int znodes;

      /* Parse the TEXTMAP lump, then validate the node lump before
       * committing to building the level.
       *
       * Note: in this libretro core I_Error logs and *returns* (it is not
       * upstream prboom's noreturn abort), and I_SafeExit only sets a
       * deferred flag.  An unloadable map is handled by setting
       * level_setup_failed and returning here; G_DoLoadLevel sees the flag
       * and abandons the gamestate transition rather than running and
       * rendering a level that has no player start or BSP. */
      udmf_namespace = UDMF_NONE;
      dsda_ParseUDMF(W_CacheLumpBytes(textmap), W_LumpLength(textmap), P_UDMFError);
      W_UnlockLumpBytes(textmap);
      if (udmf_namespace == UDMF_NONE)
      {
         I_Error("P_SetupLevel: %s: unsupported or missing UDMF namespace", lumpname);
         level_setup_failed = TRUE;
         return;
      }

      /* ZDoom-namespace UDMF on the Doom game: Hexen-numbered specials
       * with full-width args and per-line activation flags.  Install the
       * zdoom-in-doom descriptor before the line/thing loaders run so
       * they emit Hexen-model flags (SPAC bits, positive game-mode thing
       * bits) and activation routes through the Hexen dispatchers. */
      if (udmf_namespace == UDMF_ZDOOM && !raven)
      {
         lprintf(LO_INFO,
                 "P_SetupLevel: %s: ZDoom UDMF map; "
                 "specials routed through the Hexen dispatchers\n", lumpname);
         P_ApplyZDoomInDoomMapFormat();
      }

      /* BSP: UDMF stores nodes in a named ZNODES lump.  All eight ZDBSP
       * extended-node formats are now handled -- non-GL XNOD/ZNOD and GL
       * XGLN/XGL2/XGL3, each uncompressed or zlib-compressed.  Confirm the
       * lump exists here; the actual parse (and signature dispatch) happens
       * in P_LoadUDMFNodes after the geometry is built. */
      znodes = P_FindUDMFLump(lumpnum, "ZNODES");
      if (znodes < 0)
      {
         I_Error("P_SetupLevel: %s: UDMF map has no ZNODES lump", lumpname);
         level_setup_failed = TRUE;
         return;
      }

      P_LoadUDMFVertexes();
      P_LoadUDMFSectors();
      P_LoadUDMFSideDefs();
      P_LoadUDMFLineDefs();
      if (!P_MapHasParts())
         return;
      if (!P_LoadUDMFNodes(znodes))
      {
         I_Error("P_SetupLevel: %s: ZNODES format unsupported or corrupt",
                 lumpname);
         level_setup_failed = TRUE;
         return;
      }

      {
         int bm = P_FindUDMFLump(lumpnum, "BLOCKMAP");
         if (bm >= 0 && W_LumpLength(bm) >= 8)
         {
            P_LoadBlockMap(bm);
         }
         else
         {
            /* UDMF maps usually omit BLOCKMAP.  P_CreateBlockMap builds the
             * lump and sets bmapwidth/height/org, but (unlike P_LoadBlockMap)
             * does not allocate the per-block thing-chain table, so do that
             * here -- P_SetThingPosition dereferences blocklinks. */
            P_CreateBlockMap();
            blockmap = blockmaplump + 4;
            blocklinks = Z_Calloc((size_t)bmapwidth * bmapheight,
                                  sizeof(*blocklinks), PU_LEVEL, 0);
         }
      }

      if (map_format.polyobjs)
         PO_ResetBlockMap(true);
   }
   else
   {
   P_GetNodesVersion(lumpnum,gl_lumpnum);
   if (level_setup_failed)
      return;

   if (nodes_glbsp > 0)
      P_LoadVertexes2 (lumpnum+ML_VERTEXES,gl_lumpnum+ML_GL_VERTS);
   else
      P_LoadVertexes  (lumpnum+ML_VERTEXES);
   P_LoadSectors   (lumpnum+ML_SECTORS);
   P_LoadSideDefs  (lumpnum+ML_SIDEDEFS);
   P_LoadLineDefs  (lumpnum+ML_LINEDEFS);
   if (!P_MapHasParts())
      return;
   P_LoadSideDefs2 (lumpnum+ML_SIDEDEFS);
   P_LoadLineDefs2 (lumpnum+ML_LINEDEFS);
   P_LoadBlockMap  (lumpnum+ML_BLOCKMAP);

   if (map_format.polyobjs)
      PO_ResetBlockMap(true); /* parallel polyobject collision blockmap */

   if (nodes_glbsp > 0)
   {
      P_LoadSubsectors(gl_lumpnum + ML_GL_SSECT);
      if (!level_setup_failed)
         P_LoadNodes(gl_lumpnum + ML_GL_NODES);
      if (!level_setup_failed)
         P_LoadGLSegs(gl_lumpnum + ML_GL_SEGS);
   }
   else if (nodes_zdbsp == 1)
   {
      /* Binary map with a ZDBSP extended-node lump.  The UDMF path above
       * already declines the level when the lump does not parse; this one
       * discarded the answer and carried on into P_GroupLines with
       * whatever partial geometry the parser had built. */
      if (!P_LoadUDMFNodes(lumpnum + ML_NODES))
      {
         I_Error("P_SetupLevel: extended nodes are missing or corrupt");
         level_setup_failed = TRUE;
         return;
      }
   }
   else
   {
      P_LoadSubsectors(lumpnum + ML_SSECTORS);
      if (!level_setup_failed)
         P_LoadNodes(lumpnum + ML_NODES);
      if (!level_setup_failed)
         P_LoadSegs(lumpnum + ML_SEGS);
   }

   /* Subsectors name a run of segs, but they load before the segs do,
    * so the range can only be held against numsegs here.  P_GroupLines
    * indexes segs[] by it immediately below. */
   for (i = 0; i < numsubsectors && !level_setup_failed; i++)
      if (   subsectors[i].firstline < 0
          || subsectors[i].numlines  < 0
          || subsectors[i].firstline > numsegs - subsectors[i].numlines)
      {
         I_Error("P_SetupLevel: subsector %d names segs outside the map", i);
         level_setup_failed = TRUE;
      }
   if (!level_setup_failed && !P_NodesAreATree())
   {
      I_Error("P_SetupLevel: the nodes go round in a circle");
      level_setup_failed = TRUE;
   }
   if (level_setup_failed)
      return;
   }

   // reject loading and underflow padding separated out into new function
   // P_GroupLines modified to return a number the underflow padding needs
   i = P_GroupLines();
   P_LoadReject(udmf_level ? P_FindUDMFLump(lumpnum, "REJECT")
                           : lumpnum + ML_REJECT, i);

   // e6y
   // Correction of desync on dv04-423.lmp/dv.wad
   // http://www.doomworld.com/vb/showthread.php?s=&postid=627257#post627257
   if (compatibility_level>=lxdoom_1_compatibility || M_CheckParm("-force_remove_slime_trails") > 0)
      P_RemoveSlimeTrails();    // killough 10/98: remove slime trails from wad

   P_InitSight();
   P_InitTagLists();
   P_ListSpecialLines();

   if (p_loading_state)
      P_KeepMap();

spawn:
   // Note: you don't need to clear player queue slots --
   // a much simpler fix is in g_game.c -- killough 10/98

   bodyqueslot = 0;
   P_ResetBloodQueue();

   /* cph - reset all multiplayer starts */
   memset(playerstarts,0,sizeof(playerstarts));
   deathmatch_p = deathmatchstarts;
   for (i = 0; i < MAXPLAYERS; i++)
      players[i].mo = NULL;

   P_MapStart();

   /* Reset the Heretic ambient-sound sequence list before loading things,
    * since the 1200-1299 markers register their sequences during spawn. */
   if (heretic)
      P_InitAmbientSound();

   if (heretic)
   {
      P_OpenWeapons();          /* reset firemace spot collection */
      {
         void P_InitMonsters(void);  /* heretic/p_action.c */
         P_InitMonsters();           /* reset D'Sparil boss-spot collection */
      }
   }

   if (udmf_level)
      P_LoadUDMFThings();
   else
      P_LoadThings(lumpnum+ML_THINGS);

   if (heretic)
      P_CloseWeapons();         /* place (at most) one firemace */

   /* resolve SkyPicker requests against tagged SkyViewpoints now that all
    * things (in any order) have loaded; fills sector->skybox */
   P_SpawnSkyboxes();
   P_SpawnSectorPortals();
   P_SpawnLinePortals();

   /* spawn and place the polyobjects; UDMF maps have no binary THINGS
    * lump, signalled by a negative lump number */
   if (map_format.polyobjs)
      PO_Init(udmf_level ? -1 : lumpnum + ML_THINGS);
   P_SightPolyobjs();
   dsda_DoneUDMF(kept.copy != NULL);

   /* ZDoom-namespace maps carry their ACS bytecode in a BEHAVIOR lump
    * inside the UDMF block; load it into the ZACS VM and launch the
    * OPEN scripts now that the world is populated. */
   if (map_format.zdoom && udmf_level && !raven)
   {
      if (Z_ACSLoadBehavior(P_FindUDMFLump(lumpnum, "BEHAVIOR")))
      {
         Z_ACSRunOpenScripts();
         Z_ACSRunEnterScripts(players[consoleplayer].mo);
      }
   }

   /* Strife conversation data: the global SCRIPT00 (valid on every map), then
    * the map's own SCRIPTxy, then a UDMF in-map DIALOGUE lump.  Each is parsed
    * in increasing-priority order so a later, more specific lump overrides the
    * shared one for the same speaker.  Absent lumps (every non-Strife map)
    * leave the table empty.  No game path reads the table yet, so this only
    * populates data. */
   {
      int cl;
      char scriptname[9];
      cl = W_CheckNumForName("SCRIPT00");
      if (cl >= 0)
         P_ConversationParse(W_CacheLumpNum(cl), W_LumpLength(cl));
      snprintf(scriptname, sizeof(scriptname), "SCRIPT%02d", map);
      cl = W_CheckNumForName(scriptname);
      if (cl >= 0)
         P_ConversationParse(W_CacheLumpNum(cl), W_LumpLength(cl));
      if (udmf_level)
      {
         cl = P_FindUDMFLump(lumpnum, "DIALOGUE");
         if (cl >= 0)
            P_ConversationParse(W_CacheLumpNum(cl), W_LumpLength(cl));
      }
   }

   // if deathmatch, randomly spawn the active players
   if (deathmatch)
   {
      for (i=0; i<MAXPLAYERS; i++)
         if (playeringame[i])
         {
            players[i].mo = NULL; // not needed? - done before P_LoadThings
            G_DeathMatchSpawnPlayer(i);
         }
   }
   else // if !deathmatch, check all necessary player starts actually exist
   {
      for (i=0; i<MAXPLAYERS; i++)
         if (playeringame[i] && !players[i].mo)
         {
            /* A map of Hexen need not have the start that was asked for, and
             * a player who dies there is born again on it: any will do. */
            const mapthing_t *start = P_AnyPlayerStart(i);

            if (!start)
            {
               I_Error("P_SetupLevel: missing player %d start\n", i+1);
               level_setup_failed = TRUE;
               P_MapEnd();
               return;
            }
            P_SpawnPlayer(i, start);
         }
   }

   // killough 3/26/98: Spawn icon landings:
   if (gamemode==commercial)
      P_SpawnBrainTargets();

    // load MUSINFO from the map, if it exists
    U_ParseMusInfo(lumpname);

   // clear special respawning que
   iquehead = iquetail = 0;

   // set up world state
   /* The Doom/Boom line- and sector-special spawners interpret line->special
    * as a Doom special number.  Hexen uses a completely different byte special
    * plus args encoding, so running these over a Hexen map would create
    * scrollers/movers from misread specials (and has produced wild affectee
    * indices and bad allocations).  The Hexen specials layer is a later
    * commit; until then, skip Doom special spawning on Hexen maps. */
   if (!hexen)
      P_SpawnSpecials();
   else
   {
      /* P_SpawnSpecials interprets line->special as Doom special numbers, so
       * it must not run over a Hexen map. */
      P_InitHexenTaggedLines();
      P_SpawnLineSpecials();   /* collect the scrolling walls (100-103) */
   }

   P_AttachFFloors();   /* ZDoom 3D floors; no-op off zdoom maps */


   /* The map's sectors are loaded now, so the lightning storm can scan for
    * its sky/lightning-special sectors. */
   if (hexen)
   {
      int behaviorLump = lumpnum + ML_BLOCKMAP + 1;
      if (behaviorLump < numlumps &&
          !strncasecmp(lumpinfo[behaviorLump].name, "BEHAVIOR", 8))
         P_LoadACScripts(behaviorLump);
      else
         P_LoadACScripts(-1);
      P_InitLightning();
      P_CreateTIDList();
      /* Deferred cross-map ACS scripts are replayed by SV_MapTeleport after
       * hub travel completes -- consuming them here would start them on the
       * freshly set-up level only for the hub restore to destroy their
       * thinkers and overwrite their effects (sv_save.c). */
   }
   else if (map_format.zdoom)
   {
      /* ZDoom Doom-in-Hexen: Teleport(tid) destinations are looked up by
       * thing id, and Line_SetIdentification(121) lines carry their tag in
       * args[0]; both tables hang off the freshly spawned level data. */
      P_InitHexenTaggedLines();
      P_CreateTIDList();

      /* Binary Doom-in-Hexen maps carry ACS in a BEHAVIOR lump at the
       * Hexen slot (after BLOCKMAP), not inside a UDMF block.  The UDMF
       * path above is gated on udmf_level and so misses these; load the
       * binary BEHAVIOR into the same ZACS VM here and launch its OPEN and
       * ENTER scripts.  (Hexen the game takes the earlier branch and uses
       * its own ACS engine; this is the Doom-game ZDoom case only.) */
      if (!udmf_level)
      {
         int behaviorLump = lumpnum + ML_BLOCKMAP + 1;
         if (behaviorLump < numlumps &&
             !strncasecmp(lumpinfo[behaviorLump].name, "BEHAVIOR", 8) &&
             Z_ACSLoadBehavior(behaviorLump))
         {
            Z_ACSRunOpenScripts();
            Z_ACSRunEnterScripts(players[consoleplayer].mo);
         }
      }
   }
   else if (Z_ACSHasGlobalLibs())
   {
      /* A stock Doom-format map (neither Hexen nor a ZDoom-namespace map) has
       * no BEHAVIOR of its own, but a mod may ship its scripts entirely in
       * global LOADACS libraries -- hdoom's death system does.  Load just the
       * global libraries so their scripts are reachable and run their OPEN /
       * ENTER scripts; without this the libraries load but never aggregate
       * into the active script table and stay unreachable. */
      if (Z_ACSLoadBehavior(-1))
      {
         /* Doom-format map: the active descriptor has no line-special
          * executor, so ACS calls to ChangeCamera and the like would be
          * dropped.  Wire the ZDoom executor in so those scripts take
          * effect. */
         P_EnableZDoomLineSpecials();
         Z_ACSRunOpenScripts();
         Z_ACSRunEnterScripts(players[consoleplayer].mo);
      }
   }

   P_MapEnd();

   // preload graphics
   if (precache && !again)
      R_PrecacheLevel();

   /* the hardware renderers make the level's textures and size their
    * streams here, never at a draw */
   if (again)
      HW_LevelAgain();
   else
      HW_LevelLoaded();
   last_setup_whole = TRUE;

   R_SmoothPlaying_Reset(NULL); // e6y
}

/*
=================
=
= P_Init
=
=================
*/

void P_Init (void)
{
   P_InitSwitchList();
   P_InitPicAnims();
   U_LoadAnimDefs();
   P_InitFTAnims();  /* hexen ANIMDEFS (no-op otherwise) */
   P_InitLava();     /* raven fire inflictor (no-op otherwise) */
   P_InitTerrainTypes();
   R_InitSprites(sprnames);
   U_LoadVoxels();   /* parse VOXELDEF / KVX models (needs sprnames) */
}
/*
 * 
=================
=
= P_Deinit
=
=================
*/

void P_Deinit(void)
{
   /* The thinker list heads outlive the PU_LEVEL blocks they link, so
    * drop them before the references below. */
   P_DeinitThinkers();

   P_DropMap();
   dsda_FreeUDMF();
   Z_ACSReset();
   Z_ACSInitNewGame();
   P_ClearSlopeVertices();
   P_FreeTIDList();
   last_setup_whole = FALSE;
   p_loading_state  = FALSE;

   secretexit = FALSE;
   {
      int none[2] = { 0, 0 };
      P_TorchState(none, 1);
   }

   /* rejectlump is a lump index into the wad set this session opened.
    * A session that ends with a level still loaded leaves it set, and
    * both P_LoadReject and P_SetupLevel unlock whatever it holds before
    * caching their own -- so the next session, whose lump table is a
    * different wad set with different numbering, decrements the lock
    * count of an unrelated lump.  Same reasoning as demolumpnum in
    * G_Deinit, including why there is no unlock here: the index may
    * already be stale, and W_ReleaseAllWads tears the whole lump table
    * and cache down a few steps later.
    */
   rejectlump = -1;

   /* The level geometry is PU_LEVEL, so the zone owns these blocks by
    * tag: P_SetupLevel's Z_FreeTags reclaims them at the next level
    * load and Z_Close reclaims whatever is still live at shutdown.
    * Dropping the references and the counts is all that is needed for
    * nothing to read them in between. */
   vertexes      = NULL;
   numvertexes   = 0;

   segs          = NULL;
   numsegs       = 0;

   sectors       = NULL;
   numsectors    = 0;

   subsectors    = NULL;
   numsubsectors = 0;

   nodes         = NULL;
   numnodes      = 0;

   lines         = NULL;
   line_org      = NULL;
   numlines      = 0;

   sides         = NULL;
   numsides      = 0;
}
