/*
 * hw_local.h: shared by the scene builder's files (hw_main.c, hw_tex.c,
 * hw_scene.c).  Nothing here is seen by a renderer.
 */
#ifndef HW_LOCAL_H
#define HW_LOCAL_H

#include "hw_rhi.h"
#include "../doomtype.h"
#include "../m_fixed.h"
#include "../r_defs.h"
#include "../r_dynlight.h"

#define HW_F(x) ((float)(x) * (1.0f / 65536.0f))

/* a texture named by what it is; hw_main.c turns it into a renderer's
 * handle on the main thread */
#define HW_TK_SPECIAL 0u
#define HW_TK_WALL    1u
#define HW_TK_FLAT    2u
#define HW_TK_LUMP    3u
#define HW_TK_HANDLE  4u   /* the renderer's handle itself */
#define HW_TK_WALLBRIGHT 5u /* a wall texture's brightmapped texels alone */
#define HW_TK_FLATBRIGHT 6u
#define HW_TK_SKY     8u   /* a wall texture as the patch it is made of: R_HackedSkyPatch */
#define HW_TK_VOXEL   7u   /* a voxel model's runs of colour, by model */
#define HW_TEXREF(kind, num) (((kind) << 28) | (unsigned)(num))
#define HW_TEXREF_KIND(r) ((r) >> 28)
#define HW_TEXREF_NUM(r)  ((r) & 0x0fffffffu)
#define HW_TEX_WHITE   HW_TEXREF(HW_TK_SPECIAL, 0)
#define HW_TEX_OVERLAY HW_TEXREF(HW_TK_SPECIAL, 1)
#define HW_TEX_START   HW_TEXREF(HW_TK_SPECIAL, 2)  /* the stills */
#define HW_TEX_END     HW_TEXREF(HW_TK_SPECIAL, 3)

typedef struct hw_prim
{
   unsigned texref;
   unsigned first;          /* absolute vertex index */
   unsigned short count;    /* a fan of count vertices, or HW_QUADS and as many in quads */
   unsigned char state;
   unsigned char view;
   float order;             /* translucent: distance; 2D: sequence; HW_ST_LIGHT:
                             * which of its slice's sets */
   unsigned key_hi, key_lo; /* where it sorts, made when the frame is gathered */
   struct hw_prim *next;    /* the next with the same key, or NULL */
} hw_prim_t;

#define HW_QUADS 0x8000u
/* the flat an animation shows now; a texture used as a flat has a number
 * past the table's end, and is not animated */
/* those past the WAD's own by their picture: the numbers are a level's */
#define HW_FLAT(pic) ((pic) < numflats ? flattranslation[pic] : numflats + R_SyntheticPicture(pic))
/* what the things leave of the slice they are in, for the weapon, the 2D
 * layer and a tint, which come after them */
#define HW_LAST_VERTS 8192u
#define HW_KEEP_CTX 17         /* contexts that may build */
#define HW_VIEW_NEAR 4.0f
/* hw_put's `bright` for what gives off light of its own: drawn as 255 is,
 * and in HDR above white.  The vertices have it as a light level of 1,
 * which means nothing to what is bright and else never occurs. */
#define HW_GLOWS 2
/* hw_vertex_t.mapped of what is drawn in one colour through a texture's
 * holes; OpenGL 1.x multiplies the texture all the same */
#define HW_SHAPE 128
/* the distance the weapon is lit for: level 240 - 4 n is row n there */
#define HW_PSP_AHEAD 2560.0f
#define HW_IN_STORE 0x80000000u  /* in hw_prim_t.first: of the store */

/* A prim kept from frame to frame: seen from the side of the point p
 * that n points to. */
typedef struct hw_kprim
{
   unsigned texref;
   unsigned first;
   unsigned short count;
   unsigned char state;
   unsigned char lit;       /* dynamic lights add to it */
   unsigned char moves;     /* its texture is the number of an animation */
   float px, py, pz, nx, ny, nz;  /* a wall's pz is its foot */
   float zhi;               /* and this its head */
   float ox, oy;            /* where its distance is taken, when it blends */
} hw_kprim_t;

/* a subsector whose prims were made to be kept, this frame */
typedef struct hw_built
{
   int sub;
   unsigned serial;
   unsigned v0, nv;         /* its vertices in the stream */
   unsigned k0, nk;         /* its prims in the slice's kp */
} hw_built_t;

/* What adds light to a surface, together: dynamic lights, glowing lines
 * (R_GlowLineGet), or a glowing flat and the height it is at. */
#define HW_SRC_LIGHT 0u
#define HW_SRC_LINE  (1u << 28)
#define HW_SRC_FLAT  (2u << 28)
typedef struct hw_srcset
{
   struct { unsigned what; float at; } src[HW_SOURCES];
   unsigned char n, view;
   short slot;              /* the frame's hw_light_t, + 1, once it has one */
} hw_srcset_t;
#define HW_SETS 512

/* one per thread that builds: its slice of the frame's vertex stream */
typedef struct hw_ctx
{
   hw_vertex_t *v;
   unsigned vbase, vcount, vcap;
   hw_prim_t *prims;
   unsigned nprims, pcap;
   unsigned spills;
   float seq;
   int view;                /* the view its scene prims draw in */
   /* prims being made to keep go here and not to prims */
   unsigned gaps;           /* a wall of what is being built left some (hw_seg_gaps) */
   int keeping, keep_failed;
   hw_kprim_t face;         /* what the next of them is seen from */
   hw_kprim_t *kp;
   unsigned nkp, kpcap;
   hw_built_t *built;
   unsigned nbuilt, builtcap;
   unsigned kept_drawn;     /* subsectors, from the store */
   int num_lit;             /* the lights that may reach what is drawn, -1: any */
   unsigned char lit[DL_MAX_ACTIVE];
   hw_srcset_t sets[HW_SETS];
   unsigned nsets;
} hw_ctx_t;

typedef struct hw_view
{
   float x, y, z;
   float fx, fy, fz;        /* forward */
   float rx, ry;            /* right, horizontal */
   float tan_h, tan_v;
   float yaw, pitch;
   int extralight;
   int fullbright;          /* light amplification */
   int bake;                /* HW_CAP_VERTEX_LIGHT */
   int flash;               /* extralight in levels, where the renderer adds it */
   unsigned char cm[3];     /* the view's Boom colormap, as a colour, where it is not in the light table */
} hw_view_t;

extern hw_view_t hw_view;
extern const hw_backend_t *hw_be;
extern unsigned hw_sources;    /* how many it takes in one hw_light_t */
extern unsigned hw_caps;       /* hw_be's, once its context is up */

/* hw_main.c */
hw_vertex_t *HW_Alloc(hw_ctx_t *c, unsigned texref, int state, int view,
      unsigned nverts, float order);
/* the brightness of a light level at a distance: the shaders' */
float HW_LightFactor(int light, float dist);

/* hw_tex.c */
/* A voxel model's texture: every run of voxels is a column of texels one
 * wide, the runs side by side in bands as tall as a run can be.  Gives
 * the texture's size and a band's height; run s is at x = s % w, from
 * y = (s / w) * band. */
void HW_VoxelAtlas(int numslabs, int zsiz, int *w, int *h, int *band);
typedef struct hw_texinfo
{
   unsigned handle;
   short w, h, left, top;
} hw_texinfo_t;
void HW_TexInit(void);
void HW_TexLevel(void);
unsigned long HW_TexBytes(void);
void HW_TexFree(void);
unsigned HW_TexHandle(unsigned texref);        /* main thread: makes on a miss */
const hw_texinfo_t *HW_TexLump(int lump);      /* main thread: makes on a miss */
struct mobj_s;
const unsigned char *HW_ThingXlat(const struct mobj_s *mo);
const hw_texinfo_t *HW_TexLumpXlat(int lump, const unsigned char *xlat);
const hw_texinfo_t *HW_TexLumpMade(int lump, const unsigned char *xlat);      /* any thread: NULL on a miss */
/* the light table, and where in it a view with these colormaps starts
 * and how far a row is; 0 when it has not got them */
unsigned HW_TexMap(void);
int HW_MapAt(const unsigned char *full, const unsigned char *fixed, float at[2]);
void HW_ColormapTint(const unsigned char *cm, unsigned char rgb[3]);
void HW_TexSize(unsigned texref, float *w, float *h); /* any thread */
void HW_TintForPalette(int pal, float rgba[4]);

/* hw_scene.c */
/* The level's walls and planes in the renderer's store: how many
 * vertices it wants, whether this frame may use it (set before the first
 * collect), and what the frame made for it, gathered once the scenes are
 * built. */
unsigned HW_KeepSize(void);
/* the animations: a run of pictures (p_spec.c), or a list (u_zanimdefs.c) */
int P_HWAnimRange(int i, int *istexture, int *base, int *num);
int U_HWZAnim(int i, int *istexture, const int **frames, int *num);
unsigned HW_LevelThings(void);
void HW_KeepBegin(hw_ctx_t *c, int nctx, int on);
unsigned HW_KeepGather(hw_ctx_t *c, int nctx, const hw_keep_t **list);
/* subsectors drawn from the store and made anew, for the test hosts */
extern unsigned hw_keep_drawn, hw_keep_made;
/* the most sets of sprites worked on at once, and how often one was full */
extern unsigned hw_sprite_sets, hw_sprite_full;
void HW_SceneLevel(void);
void HW_SceneFree(void);
void HW_SceneAgain(void);
/* main thread: what is in view */
/* set while the skybox's own view is collected: what it sees is not the
 * player's, and stays off the automap */
extern int hw_scene_skybox;
/* edges of the floor mesh nothing answers, with the map and not the void
 * beyond them, after a level's mesh is made: 0 is a closed mesh */
extern int hw_mesh_open;
void HW_SceneCollect(void);
/* where a portal in view is looked through from: the camera of its
 * scene, and how far that is turned from the view's */
typedef struct
{
   fixed_t  x, y, z;
   unsigned turn;
   int      horizon;        /* 1 + the sector whose planes run to the
                             * horizon there, in place of a scene */
   int      pinned;         /* and those ride the view, heights, texture and all */
} hw_portal_cam_t;
/* the cameras of the portals in the scene just collected; how many, at
 * most `max`.  The first `skies` are skyboxes some sectors in view have
 * and the view has not: they are drawn before the view. */
int HW_ScenePortals(hw_portal_cam_t *cam, int max, int *skies);
void HW_SceneHorizonSky(const hw_portal_cam_t *cam);
void HW_SceneHorizon(hw_ctx_t *c, const hw_portal_cam_t *cam);
extern int *hw_vis_subs;
extern int hw_num_vis_subs;
extern struct mobj_s **hw_vis_things;
extern int hw_num_vis_things;
/* any thread: the walls and planes of hw_vis_subs[first], [first + step] ... */
void HW_SceneSubsectors(hw_ctx_t *c, int first, int last, int step);
/* main thread */
void HW_SceneThings(hw_ctx_t *c, int threads);
void HW_SceneDecals(hw_ctx_t *c);
/* the camera of the 3D skybox the view's sky shows, if it shows one */
int  HW_SceneSkyCamera(fixed_t *x, fixed_t *y, fixed_t *z, unsigned *angle);
const hw_texinfo_t *HW_TexLumpBright(int lump);
void HW_SceneSky(hw_ctx_t *c, float vx, float vy, float vw, float vh);
/* the order of a prim of HW_SceneSkyBehind, over this, is its portal */
#define HW_SKY_BEHIND 65536
void HW_SceneSkyBehind(hw_ctx_t *c, int portal, int over, int other, float depth, float vw, float vh);
void HW_ScenePSprites(hw_ctx_t *c, float vx, float vy, float vw, float vh);

#endif
