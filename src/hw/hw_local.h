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
#define HW_TK_VOXEL   7u   /* a voxel model's runs of colour, by model */
#define HW_TEXREF(kind, num) (((kind) << 28) | (unsigned)(num))
#define HW_TEXREF_KIND(r) ((r) >> 28)
#define HW_TEXREF_NUM(r)  ((r) & 0x0fffffffu)
#define HW_TEX_WHITE   HW_TEXREF(HW_TK_SPECIAL, 0)
#define HW_TEX_OVERLAY HW_TEXREF(HW_TK_SPECIAL, 1)

typedef struct hw_prim
{
   unsigned texref;
   unsigned first;          /* absolute vertex index */
   unsigned short count;    /* a fan of count vertices */
   unsigned char state;
   unsigned char view;
   float order;             /* translucent: distance; 2D: sequence */
   unsigned key_hi, key_lo; /* where it sorts, made when the frame is gathered */
} hw_prim_t;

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
   unsigned char cm[3];     /* the view's Boom colormap, as a colour */
} hw_view_t;

extern hw_view_t hw_view;
extern const hw_backend_t *hw_be;
extern unsigned hw_caps;       /* hw_be's, once its context is up */

/* hw_main.c */
hw_vertex_t *HW_Alloc(hw_ctx_t *c, unsigned texref, int state, int view,
      unsigned nverts, float order);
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
void HW_TexFree(void);
unsigned HW_TexHandle(unsigned texref);        /* main thread: makes on a miss */
const hw_texinfo_t *HW_TexLump(int lump);      /* main thread: makes on a miss */
struct mobj_s;
const unsigned char *HW_ThingXlat(const struct mobj_s *mo);
const hw_texinfo_t *HW_TexLumpXlat(int lump, const unsigned char *xlat);
void HW_ColormapTint(const unsigned char *cm, unsigned char rgb[3]);
void HW_TexSize(unsigned texref, float *w, float *h); /* any thread */
void HW_TintForPalette(int pal, float rgba[4]);

/* hw_scene.c */
void HW_SceneLevel(void);
void HW_SceneFree(void);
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
} hw_portal_cam_t;
/* the cameras of the portals in the scene just collected; how many, at
 * most `max` */
int HW_ScenePortals(hw_portal_cam_t *cam, int max);
extern int *hw_vis_subs;
extern int hw_num_vis_subs;
extern struct mobj_s **hw_vis_things;
extern int hw_num_vis_things;
/* any thread: the walls and planes of hw_vis_subs[first], [first + step] ... */
void HW_SceneSubsectors(hw_ctx_t *c, int first, int last, int step);
/* main thread */
void HW_SceneThings(hw_ctx_t *c);
void HW_SceneDecals(hw_ctx_t *c);
/* the camera of the 3D skybox the view's sky shows, if it shows one */
int  HW_SceneSkyCamera(fixed_t *x, fixed_t *y, fixed_t *z, unsigned *angle);
const hw_texinfo_t *HW_TexLumpBright(int lump);
void HW_SceneSky(hw_ctx_t *c, float vx, float vy, float vw, float vh);
void HW_ScenePSprites(hw_ctx_t *c, float vx, float vy, float vw, float vh);

#endif
