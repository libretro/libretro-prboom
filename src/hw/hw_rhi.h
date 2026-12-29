/*
 * hw_rhi.h: the line between the hardware scene builder (hw_main.c) and
 * the renderers that draw what it builds (hw_gl.c, hw_vk.c, hw_d3d9.c,
 * hw_d3d11.c, hw_d3d12.c, hw_deko3d.c, hw_metal.c).
 *
 * The builder writes one vertex stream and one index stream per frame,
 * straight into memory the renderer lends it, and a list of batches over
 * them.  A renderer knows nothing of Doom: it draws batches with one of a
 * handful of fixed states, all made when the context comes up.
 */
#ifndef HW_RHI_H
#define HW_RHI_H

#ifdef __cplusplus
extern "C" {
#endif

/* 28 bytes.  light is the sector light, 0..255; bright 255 draws at full
 * brightness whatever the distance (2D, sky, fullbright frames). */
typedef struct hw_vertex
{
   float x, y, z;
   float u, v;
   unsigned char r, g, b, a;
   unsigned char light, bright;
   unsigned char further;   /* map units its light falls off by, on top of its distance */
   unsigned char mapped;    /* 255: its texture is palette numbers, for the light table;
                             * HW_SHAPE: only the texture's shape counts, in the vertex's colour */
} hw_vertex_t;

enum hw_state
{
   HW_ST_SKYBG = 0,   /* no depth, opaque */
   HW_ST_SKYMASK,     /* depth only: holes the sky shows through */
   HW_ST_OPAQUE,      /* depth test and write */
   HW_ST_MASKED,      /* depth test and write, alpha test at 0.5 */
   HW_ST_LIGHT,       /* the two above again, for the light that falls on them (hw_light_t) */
   HW_ST_TRANS,       /* depth test, alpha blend */
   HW_ST_ADD,         /* depth test, additive */
   HW_ST_2D,          /* no depth, alpha blend */
   HW_ST_COUNT
};

/* which transform a batch draws with.  HW_VIEW_SKY is a second scene
 * behind the first (a 3D skybox): it draws in the 3D viewport, before
 * HW_VIEW_3D, and the two matrices keep to depth ranges of their own.
 * Without one it is the screen, with the depth as z, for the sky behind
 * each portal's scene but the first. */
#define HW_VIEW_3D    0
#define HW_VIEW_2D    1
#define HW_VIEW_SKY   2
/* What portals show: scenes of their own, each from the portal's
 * camera, drawn in the 3D viewport
 * after the view's opaque part and behind all of it, in a slice of the
 * depth range each.  The view leaves a portal's window undrawn, so the
 * scene shows there; HW_VIEW_SEAL + n is the view's own transform
 * again, for the window drawn to the depth alone once its scene is in,
 * which keeps the next scene out of it. */
#define HW_VIEW_PORTAL  3
#define HW_PORTAL_VIEWS 8
#define HW_VIEW_SEAL    (HW_VIEW_PORTAL + HW_PORTAL_VIEWS)
#define HW_VIEW_COUNT   (HW_VIEW_SEAL + HW_PORTAL_VIEWS)

typedef struct hw_batch
{
   unsigned tex;            /* renderer's handle, 0 is the white texture */
   unsigned short state;
   unsigned char view;
   unsigned char store;     /* 1: its indices are into the store */
   unsigned short light;    /* HW_ST_LIGHT: which of the frame's lights */
   unsigned first_index;
   unsigned num_indices;
} hw_batch_t;

/* What adds light, in the space the vertices are in: three of light.frag's
 * src, and as many sources as fall on one surface.  A renderer whose
 * shader is unrolled reads them all: those past the count are zero. */
typedef struct hw_source
{
   float at[4];             /* w: 1 / a light's radius squared, or glow's reach */
   float hue[4];            /* where it stands; w: the light levels it adds there */
   float axis[4];           /* w: 0 a light; 1 glow from a line that starts at `at`,
                             * xy its direction and z its length; 2 from a flat */
} hw_source_t;
#define HW_SOURCES 8

typedef struct hw_light
{
   float count[4];          /* x */
   hw_source_t src[HW_SOURCES];
} hw_light_t;
#define HW_LIGHTS 512

/* The store: vertices that stay with the renderer from frame to frame.
 * Nothing writes it but the copies a frame ends with, each a run of the
 * frame's own vertex stream.  They are made after the frame's draws and
 * in line with them, so a frame draws from the store as the frame before
 * it left it, and none that is still on the GPU sees it change. */
typedef struct hw_keep
{
   unsigned from, to, count;      /* vertices: of the stream, of the store */
} hw_keep_t;

/* renderer capabilities the builder shapes its output to */
#define HW_CAP_VERTEX_LIGHT   (1 << 0) /* no per-pixel light: bake it into the colour */
#define HW_CAP_CLIP_Y_DOWN    (1 << 1) /* clip space +y is down (Vulkan) */
#define HW_CAP_DEPTH_ZERO_ONE (1 << 2) /* clip space z runs 0..1 */
#define HW_CAP_NPOT_REPEAT    (1 << 3) /* a repeating texture may be any size */
#define HW_CAP_UPSCALER       (1 << 4) /* depth and motion vectors can be handed over */
#define HW_CAP_STORE          (1 << 5) /* has a store (hw_keep_t) */

#define HW_CAP_PAIRS          (1 << 10) /* takes HW_TEX_PAIRS */
#define HW_CAP_LIGHT4         (1 << 8) /* light.frag there takes four sources at a time */
#define HW_CAP_LIGHT2         (1 << 9) /* or two */
#define HW_CAP_SHOWN          (1 << 7) /* can take the last frame handed over as a still */
#define HW_CAP_STILL_FLIP     (1 << 6) /* a still's first row is the frame's last */

/* The stills: two pictures of whole frames a renderer keeps for the
 * builder, taken on the GPU from a frame as it ends (hw_frame_t.grab)
 * and drawn like a texture under these handles. */
#define HW_STILLS     2
#define HW_TEX_STILL  0xfffffff0u

#define HW_TEX_REPEAT 1
#define HW_TEX_LINEAR 2   /* the 2D layer when it is scaled by a fraction */
#define HW_TEX_PAIRS  4   /* two bytes a texel: a number, which a shader is to
                           * find in all three colours, and the alpha.  Never
                           * given to tex_update */

typedef struct hw_frame
{
   unsigned width, height;        /* the image handed to the frontend */
   int vp_x, vp_y, vp_w, vp_h;    /* 3D view inside it, top-left origin */
   float mvp[HW_VIEW_COUNT][16];  /* column-major, by view */
   unsigned views;                /* a bit for each view a batch is drawn with */
   /* the light table: 256 colours a row, 32 rows for the light levels and
    * one inverse for each colormap (HW_MapAt).  Of light: the first row
    * and a row, in the texture's height, and what is added to every light
    * level but the 2D view's. */
   unsigned map;
   float light[3];
   float light_sky;               /* the sky's row */
   int sky_again;                 /* HW_VIEW_SKY is the sky behind the portals' scenes */
   /* with hw_hdr: encode.frag's grade, column-major, and how much brighter
    * than white what glows is drawn (HW_GLOWS) */
   float grade[16];
   float glow;
   /* distance for the light: dot((x, y, z, 1), lightplane) */
   float lightplane[HW_VIEW_COUNT][4];
   const hw_batch_t *batches;
   unsigned num_batches;
   const hw_light_t *lights;      /* HW_LIGHTS at most */
   unsigned num_lights;
   unsigned num_vertices;         /* the stream's extent */
   unsigned num_indices;
   /* the parts of the vertex stream that were written, for a renderer
    * that has to copy it */
   unsigned num_ranges;
   unsigned range_first[17], range_count[17];
   const hw_keep_t *keeps;        /* into the store, after the draws */
   unsigned num_keeps;
   int grab;                      /* 1 + the still this frame becomes, or 0 */
   int take_shown;                /* the last frame handed over becomes the first still,
                                   * before this one is drawn (HW_CAP_SHOWN) */
   int unseen;                    /* drawn for that alone: not handed over */
   /* temporal upscaler, when upscale is set: the previous frame's clip
    * position of a point is reproj * (this frame's clip position) */
   int upscale;
   int upscale_reset;
   float reproj[16];
   float jitter_x, jitter_y;      /* pixels, already in mvp[0] */
} hw_frame_t;

/* the shaders' params but the first, for a state in a view */
#define HW_FRAME_LIGHT(f, state, view, to) \
   do { \
      (to)[0] = (state) == HW_ST_SKYBG || ((view) == HW_VIEW_SKY && (f)->sky_again) ? (f)->light_sky : (f)->light[0]; \
      (to)[1] = (f)->light[1]; \
      (to)[2] = (view) != HW_VIEW_2D ? (f)->light[2] : 0.0f; \
   } while (0)

typedef struct hw_backend
{
   const char *name;
   unsigned caps;
   /* the context is up: everything a draw needs is made here */
   int  (*init)(void);
   void (*deinit)(void);
   /* 32-bit pixels, bytes R,G,B,A.  Called at a load, or counted as a
    * miss.  0 on failure. */
   unsigned (*tex_create)(unsigned w, unsigned h, const unsigned char *rgba,
         unsigned flags);
   /* replace rows y0 .. y0 + rows - 1 of a texture; rgba is the first of
    * them, the texture's width to a row */
   void (*tex_update)(unsigned tex, const unsigned char *rgba,
         unsigned y0, unsigned rows);
   /* drop every texture: a new level */
   void (*tex_reset)(void);
   /* size the streams and the store; an event, never a frame */
   int  (*set_capacity)(unsigned max_vertices, unsigned max_indices,
         unsigned max_store);
   /* make the stills, for frames of a size; an event */
   int  (*set_stills)(unsigned width, unsigned height);
   /* lend the frame's streams.  0: skip the frame. */
   int  (*frame_begin)(unsigned width, unsigned height,
         hw_vertex_t **vertices, unsigned **indices);
   /* draw, and hand the image over.  The frontend's video_refresh is the
    * caller's. */
   void (*frame_end)(const hw_frame_t *frame);
   /* capabilities that are only known once init has run; NULL when caps
    * says it all */
   unsigned (*get_caps)(void);
} hw_backend_t;

/* which renderer, and for GL which mode */
enum hw_renderer
{
   HW_R_SOFTWARE = 0,
   HW_R_GL1,       /* fixed function, client arrays */
   HW_R_ARB2,      /* ARB vertex and fragment programs */
   HW_R_ES2,       /* GLSL 1.10 / GLSL ES 1.00 */
   HW_R_ES3,       /* GLSL 3.30 core / GLSL ES 3.00 */
   HW_R_ES31,      /* GL 4.3 core / GLES 3.1: persistent stream */
   HW_R_VULKAN,
   HW_R_D3D9,
   HW_R_D3D11,
   HW_R_D3D12,
   HW_R_DEKO3D,    /* Nintendo Switch and Switch 2 */
   HW_R_METAL      /* macOS, iOS and tvOS */
};

extern const hw_backend_t hw_backend_gl;
extern const hw_backend_t hw_backend_vk;
extern const hw_backend_t hw_backend_d3d9;
extern const hw_backend_t hw_backend_d3d11;
extern const hw_backend_t hw_backend_d3d12;
extern const hw_backend_t hw_backend_deko3d;
extern const hw_backend_t hw_backend_metal;

/* --- what the libretro layer gives the renderers (libretro.c) ---------- */
struct retro_hw_render_callback;
typedef int (*hw_environ_t)(unsigned cmd, void *data);
extern hw_environ_t hw_environ;
extern struct retro_hw_render_callback hw_render_cb;
void hw_log(const char *fmt, ...);
/* GL: the mode the context was made for, and what it turned out to be.
 * hw_gl.c's: a build without it, as Apple's, has neither */
extern enum hw_renderer hw_gl_mode;
extern int hw_gl_is_gles;

/* --- the builder's side, called by the game and by libretro.c ---------- */
struct player_s;
#ifndef HAVE_HW_RENDER
/* a build without the hardware renderers: the game's calls fold away */
#define hw_active 0
#define HW_Renderer() HW_R_SOFTWARE
#define HW_LevelLoaded() ((void)0)
#define HW_LevelAgain()  ((void)0)
#define HW_Shutdown() ((void)0)
#define HW_RenderPlayerView(p) ((void)(p))
#define HW_FinishFrame(s, w, h, p, ow, oh) 0
#define HW_SetScale(s) ((void)(s))
#define HW_Upscaling() 0
#define HW_Reset() ((void)0)
#define HW_GrabStart(on) ((void)0)
#define HW_WipeReady() 0
#define HW_BlendPixel(pixel, r, g, b, a) 0
#define HW_BlendRoom() ((void)0)
#define HW_MapGround(h, color) ((void)0)
#define HW_MapLine(x0, y0, x1, y1, color) ((void)0)
#define HW_WipeHeld() 0
#define HW_WipeEnd(s, w, h, p) ((void)0)
#define HW_WipeStep(y, n, layer, last) ((void)0)
#else
/* 1 while a hardware renderer draws the game */
extern int hw_active;
/* The frontend took HDR10 from this renderer (libretro.c), before its
 * context is made.  The renderer draws into half floats and hands over
 * what encode.frag makes of that; the 2D layer stays 24-bit colour. */
extern int hw_hdr;
int  HW_CanHDR(void);            /* the one selected can */
/* set by D_Display: this frame's 2D was drawn through the V_ functions
 * alone, so v_row_marks says which rows of the screen changed.  Any other
 * frame is taken to have changed all of it. */
extern int hw_plain_frame;
/* the first row of the software screen that the next view leaves alone:
 * what is over it there is what was */
extern int hw_held_from;
/* A colour (8 bits a channel) over a pixel of the software screen, a of 256
 * of it, where the scene shows there or did before the last such one: 0
 * where something solid is, which is for the caller to blend with. */
int  HW_BlendPixel(void *pixel, int r, int g, int b, int a);
void HW_BlendRoom(void);         /* a level's load: there may be some to come */
void HW_KeyArea(int w, int h);   /* the upper left of the software screen shows the scene */
/* The automap, under the 2D layer: its ground, of the first h rows, and
 * its lines, from pixel to pixel of the software screen. */
void HW_MapGround(int h, int color);
void HW_MapLine(int x0, int y0, int x1, int y1, int color);
enum hw_renderer HW_Renderer(void);
const hw_backend_t *HW_Select(enum hw_renderer r);
void HW_ContextReset(void);
void HW_ContextDestroy(void);
void HW_LevelLoaded(void);       /* textures for the level, streams sized */
void HW_LevelAgain(void);        /* or the one that is loaded, started anew */
void HW_Shutdown(void);
void HW_RenderPlayerView(struct player_s *player);
/* the frame: the scene built by HW_RenderPlayerView, if any, under the
 * software 2D layer.  Returns 0 when nothing was handed over. */
int  HW_FinishFrame(const void *screen, unsigned width, unsigned height,
      unsigned pitch, unsigned *out_w, unsigned *out_h);
void HW_SetScale(int scale);
int  HW_Upscaling(void);        /* the frontend's upscaler sets the 3D view's size */
void HW_Reset(void);             /* a cut: the upscaler's history is void */
/* The melt (f_wipe.c), from one still to another. */
void HW_GrabStart(int on);       /* a melt may follow the next frame */
int  HW_WipeReady(void);         /* there is a picture to melt from */
/* the frame just built is kept to melt to, and not shown */
void HW_WipeEnd(const void *screen, unsigned width, unsigned height, unsigned pitch);
int  HW_WipeHeld(void);          /* both are there, and nothing has taken their place */
/* the next frame is a step of the melt: how far down each of n columns
 * of the first has come, whether the software screen goes over it, and
 * whether it is the last */
void HW_WipeStep(const int *y, int n, int layer, int last);
/* counters reported at unload and gated by the test hosts */
extern unsigned hw_tex_misses;
extern unsigned hw_stream_spills;
#endif /* HAVE_HW_RENDER */

#ifdef __cplusplus
}
#endif

#endif
