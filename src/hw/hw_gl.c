/*
 * hw_gl.c: the OpenGL renderer, from OpenGL 1.1 to 4.x and OpenGL ES 2/3.
 *
 * One file, five ways of drawing the same batches, chosen by the
 * Renderer option (hw_gl_mode):
 *
 *   GL1    fixed function and client arrays; light is baked per vertex
 *   ARB2   ARB vertex and fragment programs over a vertex buffer
 *   ES2    GLSL 1.10 / GLSL ES 1.00
 *   ES3    GLSL 3.30 core / GLSL ES 3.00, a vertex array object, the
 *          stream mapped and written in place
 *   ES3.1  the same on a stream that stays mapped (buffer storage),
 *          falling back to ES3 where the context has none
 *
 * Every program is built in init; nothing is compiled at a draw.  The
 * API is declared here and resolved through the frontend's
 * get_proc_address, so the core needs no GL headers or libraries.
 */
#ifdef HAVE_HW_GL

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stddef.h>

#include "libretro.h"
#include "hw_rhi.h"

#if defined(_WIN32)
#define GLAPI_CALL __stdcall
#else
#define GLAPI_CALL
#endif

typedef unsigned int  GLenum;
typedef unsigned int  GLuint;
typedef int           GLint;
typedef int           GLsizei;
typedef unsigned int  GLbitfield;
typedef float         GLfloat;
typedef unsigned char GLboolean;
typedef unsigned char GLubyte;
typedef char          GLchar;
typedef ptrdiff_t     GLsizeiptr;
typedef ptrdiff_t     GLintptr;
typedef void         *GLsync;
typedef uint64_t      GLuint64;

#define GL_TRIANGLES 0x0004
#define GL_DEPTH_BUFFER_BIT 0x0100
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_LEQUAL 0x0203
#define GL_GEQUAL 0x0206
#define GL_ONE 1
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_CULL_FACE 0x0B44
#define GL_DEPTH_TEST 0x0B71
#define GL_STENCIL_TEST 0x0B90
#define GL_ALPHA_TEST 0x0BC0
#define GL_DITHER 0x0BD0
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_FUNC_ADD 0x8006
#define GL_MAX 0x8008
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_TEXTURE_2D 0x0DE1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_MODELVIEW 0x1700
#define GL_PROJECTION 0x1701
#define GL_RGBA 0x1908
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_EXTENSIONS 0x1F03
#define GL_MODULATE 0x2100
#define GL_TEXTURE_ENV_MODE 0x2200
#define GL_TEXTURE_ENV 0x2300
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_CLAMP 0x2900
#define GL_REPEAT 0x2901
#define GL_VERTEX_ARRAY 0x8074
#define GL_COLOR_ARRAY 0x8076
#define GL_TEXTURE_COORD_ARRAY 0x8078
#define GL_RGBA8 0x8058
#define GL_RED 0x1903
#define GL_GREEN 0x1904
#define GL_RG 0x8227
#define GL_RG8 0x822B
#define GL_LUMINANCE_ALPHA 0x190A
#define GL_LUMINANCE8_ALPHA8 0x8045
#define GL_TEXTURE_SWIZZLE_R 0x8E42
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_NUM_EXTENSIONS 0x821D
#define GL_TEXTURE0 0x84C0
#define GL_TEXTURE1 0x84C1
#define GL_VERTEX_PROGRAM_ARB 0x8620
#define GL_FRAGMENT_PROGRAM_ARB 0x8804
#define GL_PROGRAM_FORMAT_ASCII_ARB 0x8875
#define GL_PROGRAM_ERROR_POSITION_ARB 0x864B
#define GL_MAX_PROGRAM_NATIVE_ALU_INSTRUCTIONS_ARB 0x880E
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_STREAM_DRAW 0x88E0
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_DEPTH_COMPONENT24 0x81A6
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_RGBA16F 0x881A
#define GL_MAP_WRITE_BIT 0x0002
#define GL_MAP_INVALIDATE_BUFFER_BIT 0x0008
#define GL_MAP_PERSISTENT_BIT 0x0040
#define GL_MAP_COHERENT_BIT 0x0080
#define GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#define GL_SYNC_FLUSH_COMMANDS_BIT 0x0001
#define GL_TIMEOUT_EXPIRED 0x911B
#define GL_CONTEXT_PROFILE_MASK 0x9126
#define GL_CONTEXT_CORE_PROFILE_BIT 0x0001

#define GLF(ret, name, args) static ret (GLAPI_CALL *q##name) args;
#include "hw_gl_funcs.h"
#undef GLF

#define GL_SLOTS 4

enum { U_MVP = 0, U_PARAMS, U_LIGHTPLANE, U_TEX, U_MAP, U_GLOW, U_SOURCES, U_SRC, U_COUNT };

typedef struct gl_tex
{
   GLuint name;
   unsigned w, h;
} gl_tex_t;

static struct
{
   enum hw_renderer mode;
   int major, minor, core, es;
   int have_storage;
   /* what the world is drawn with, and what a light adds to it */
   GLuint program[2], vs[2], fs[2];
   GLint uniform[2][U_COUNT];
   GLuint arb_vp[2], arb_fp[2];
   unsigned arb_sources;
   GLuint vao;
   GLuint vbo[GL_SLOTS], ibo[GL_SLOTS];
   void *vmap[GL_SLOTS], *imap[GL_SLOTS];
   GLsync fence[GL_SLOTS];
   unsigned slot;
   hw_vertex_t *cpu_v;
   unsigned *cpu_i;
   unsigned cap_v, cap_i;
   GLuint store;              /* vertices kept from frame to frame */
   GLuint still[HW_STILLS];
   /* with HDR: what is drawn into, and the program that encodes it into
    * the frontend's framebuffer */
   GLuint scene, scene_tex, scene_depth;
   unsigned scene_w, scene_h;
   GLuint encode, encode_vs, encode_fs;
   GLint encode_grade, encode_tex;
   unsigned still_w, still_h;
   gl_tex_t *tex;
   unsigned ntex, tex_cap;
   unsigned width, height;
   unsigned skipped;
} gl;

enum hw_renderer hw_gl_mode = HW_R_ES2;
#ifdef HAVE_OPENGLES
int hw_gl_is_gles = 1;
#else
int hw_gl_is_gles = 0;
#endif

/* --- shaders ----------------------------------------------------------- */

static const char *const glsl_vs[] =
{
   "ATTR vec3 a_pos;\n",
   "ATTR vec2 a_uv;\n",
   "ATTR vec4 a_color;\n",
   "ATTR vec4 a_light;\n",
   "uniform mat4 u_mvp;\n",
   "uniform vec4 u_lightplane;\n",
   "VARY vec2 v_uv;\n",
   "VARY vec4 v_color;\n",
   "VARY vec4 v_light;\n",
   "#ifdef LIGHT\n",
   "VARY vec3 v_pos;\n",
   "#endif\n",
   "void main()\n",
   "{\n",
   "#ifdef LIGHT\n",
   "   v_pos = a_pos;\n",
   "#endif\n",
   "   vec4 p = vec4(a_pos, 1.0);\n",
   "   gl_Position = u_mvp * p;\n",
   "   v_uv = a_uv;\n",
   "   v_color = a_color;\n",
   "   v_light = vec4(a_light.x * 255.0, a_light.y, dot(p, u_lightplane) + a_light.z * 255.0, a_light.w);\n",
   "}\n",
   NULL
};

static const char *const glsl_fs[] =
{
   "uniform sampler2D u_tex;\n",
   "uniform sampler2D u_map;\n",
   "#ifdef HDR\n",
   "uniform float u_glow;\n",
   "#endif\n",
   "uniform vec4 u_params;\n",
   "VARY vec2 v_uv;\n",
   "VARY vec4 v_color;\n",
   "VARY vec4 v_light;\n",
   "void main()\n",
   "{\n",
   "   vec4 t = TEX(u_tex, v_uv);\n",
   "   float light = min(v_light.x + u_params.w, 255.0);\n",
   "   float level = clamp(60.5 - light * 0.25 - 1280.0 / max(v_light.z, 1.0), 0.0, 31.0) * (1.0 - v_light.y);\n",
   "   vec3 m = TEX(u_map, vec2(t.r * 0.99609375 + 0.001953125, u_params.y + level * u_params.z)).rgb;\n",
   "   float a = t.a * v_color.a;\n",
   "   if (a < u_params.x)\n",
   "      discard;\n",
   "   vec3 c = mix(t.rgb, m, v_light.w);\n",
   "   if (abs(v_light.w - 0.5) < 0.25)\n",
   "      c = vec3(1.0);\n",
   "   c *= v_color.rgb;\n",
   "#ifdef HDR\n",
   "   if (v_light.y > 0.5 && abs(v_light.x - 1.0) < 0.5)\n",
   "   {\n",
   "      c *= u_glow;\n",
   "      a *= 1.0078125;\n",
   "   }\n",
   "#endif\n",
   "   FRAG = vec4(c, a);\n",
   "}\n",
   NULL
};

/* shaders/light.frag */
static const char *const glsl_light_fs[] =
{
   "uniform sampler2D u_tex;\n",
   "uniform sampler2D u_map;\n",
   "uniform vec4 u_params;\n",
   "uniform float u_count;\n",
   "uniform vec4 u_src[SOURCES * 3];\n",
   "VARY vec2 v_uv;\n",
   "VARY vec4 v_color;\n",
   "VARY vec4 v_light;\n",
   "VARY vec3 v_pos;\n",
   "vec4 source(vec4 at, vec4 hue, vec4 axis)\n",
   "{\n",
   "   vec3 d = v_pos - at.xyz;\n",
   "   d.xy -= axis.xy * clamp(dot(d.xy, axis.xy), 0.0, axis.z);\n",
   "   d.xy *= clamp(2.0 - axis.w, 0.0, 1.0);\n",
   "   float q = dot(d, d);\n",
   "   return hue * max(1.0 - mix(q, sqrt(q), min(axis.w, 1.0)) * at.w, 0.0);\n",
   "}\n",
   "void main()\n",
   "{\n",
   "   vec4 t = TEX(u_tex, v_uv);\n",
   "   vec4 sum = vec4(0.0);\n",
   "   for (int i = 0; i < SOURCES; i++)\n",
   "   {\n",
   "      if (float(i) >= u_count)\n",
   "         break;\n",
   "      sum += source(u_src[i * 3], u_src[i * 3 + 1], u_src[i * 3 + 2]);\n",
   "   }\n",
   "   if (min(t.a - 0.5, sum.w - 0.001) < 0.0)\n",
   "      discard;\n",
   "   float light = v_light.x + u_params.w;\n",
   "   float dark = 60.5 - 1280.0 / max(v_light.z, 1.0);\n",
   "   vec2 level = clamp(vec2(dark) - min(vec2(light, light + sum.w), vec2(255.0)) * 0.25, vec2(0.0), vec2(31.0));\n",
   "   float x = t.r * 0.99609375 + 0.001953125;\n",
   "   vec3 m = TEX(u_map, vec2(x, u_params.y + level.y * u_params.z)).rgb\n",
   "          - TEX(u_map, vec2(x, u_params.y + level.x * u_params.z)).rgb;\n",
   "   vec3 c = mix(t.rgb * (level.x - level.y) * 0.03125, max(m, vec3(0.0)), v_light.w);\n",
   "   FRAG = vec4(c * v_color.rgb + sum.rgb, 1.0);\n",
   "}\n",
   NULL
};

/* shaders/screen.vert and encode.frag */
static const char *const glsl_encode_vs[] =
{
   "void main()\n",
   "{\n",
   "   vec2 uv = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n",
   "   gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);\n",
   "}\n",
   NULL
};

static const char *const glsl_encode_fs[] =
{
   "uniform sampler2D u_scene;\n",
   "uniform mat4 u_grade;\n",
   "void main()\n",
   "{\n",
   "   vec4 s = texelFetch(u_scene, ivec2(gl_FragCoord.xy), 0);\n",
   "   vec3 c = pow(clamp(s.rgb, vec3(0.0), vec3(s.a > 1.00390625 ? 100.0 : 1.0)), vec3(2.4)) * u_grade[0].w;\n",
   "   vec3 l = u_grade[0].xyz * c.r + u_grade[1].xyz * c.g + u_grade[2].xyz * c.b;\n",
   "   vec3 over = max(l - vec3(u_grade[1].w), vec3(0.0));\n",
   "   l = max(min(l, vec3(u_grade[1].w)) + u_grade[2].w * (vec3(1.0) - exp(-over / u_grade[2].w)), vec3(0.0));\n",
   "   vec3 y = pow(min(l / 10000.0, vec3(1.0)), vec3(0.1593017578125));\n",
   "   FRAG = vec4(pow((vec3(0.8359375) + 18.8515625 * y) / (vec3(1.0) + 18.6875 * y), vec3(78.84375)), 1.0);\n",
   "}\n",
   NULL
};

static const char *const arb_vs[] =
{
   "!!ARBvp1.0\n",
   "PARAM m0 = program.local[0];\n",
   "PARAM m1 = program.local[1];\n",
   "PARAM m2 = program.local[2];\n",
   "PARAM m3 = program.local[3];\n",
   "PARAM lp = program.local[4];\n",
   "TEMP l, q;\n",
   "DP4 result.position.x, m0, vertex.position;\n",
   "DP4 result.position.y, m1, vertex.position;\n",
   "DP4 result.position.z, m2, vertex.position;\n",
   "DP4 result.position.w, m3, vertex.position;\n",
   "MOV result.texcoord[0], vertex.texcoord[0];\n",
   "MOV result.color, vertex.color;\n",
   "MOV l, vertex.attrib[6];\n",
   "MUL l.yw, l, 0.00392156862;\n",
   "DP4 q.x, lp, vertex.position;\n",
   "ADD l.z, l.z, q.x;\n",
   "MOV result.texcoord[1], l;\n",
   "END\n",
   NULL
};

static const char *const arb_fs[] =
{
   "!!ARBfp1.0\n",
   "PARAM p = program.local[0];\n",
   "TEMP t, l, m;\n",
   "TEX t, fragment.texcoord[0], texture[0], 2D;\n",
   "MUL t.a, t.a, fragment.color.a;\n",
   "SUB l.x, t.a, p.x;\n",
   "KIL l.x;\n",
   "ADD l.x, fragment.texcoord[1].x, p.w;\n",
   "MIN l.x, l.x, 255.0;\n",
   "MAD l.x, l.x, -0.25, 60.5;\n",
   "MAX l.y, fragment.texcoord[1].z, 1.0;\n",
   "RCP l.y, l.y;\n",
   "MAD l.x, l.y, -1280.0, l.x;\n",
   "MAX l.x, l.x, 0.0;\n",
   "MIN l.x, l.x, 31.0;\n",
   "SUB l.y, 1.0, fragment.texcoord[1].y;\n",
   "MUL l.y, l.x, l.y;\n",
   "MAD l.y, l.y, p.z, p.y;\n",
   "MAD l.x, t.x, 0.99609375, 0.001953125;\n",
   "TEX m, l, texture[1], 2D;\n",
   "LRP t.rgb, fragment.texcoord[1].w, m, t;\n",
   "SUB l.x, fragment.texcoord[1].w, 0.5;\n",
   "ABS l.x, l.x;\n",
   "SUB l.x, l.x, 0.25;\n",
   "CMP t.rgb, l.x, 1.0, t;\n",
   "MUL result.color.rgb, t, fragment.color;\n",
   "MOV result.color.a, t.a;\n",
   "END\n",
   NULL
};

/* light.vert and light.frag; what is not arb_vs is its last lines */
static const char *const arb_light_vs[] =
{
   "!!ARBvp1.0\n",
   "PARAM m0 = program.local[0];\n",
   "PARAM m1 = program.local[1];\n",
   "PARAM m2 = program.local[2];\n",
   "PARAM m3 = program.local[3];\n",
   "PARAM lp = program.local[4];\n",
   "TEMP l, q;\n",
   "DP4 result.position.x, m0, vertex.position;\n",
   "DP4 result.position.y, m1, vertex.position;\n",
   "DP4 result.position.z, m2, vertex.position;\n",
   "DP4 result.position.w, m3, vertex.position;\n",
   "MOV result.texcoord[0], vertex.texcoord[0];\n",
   "MOV result.color, vertex.color;\n",
   "MOV l, vertex.attrib[6];\n",
   "MUL l.yw, l, 0.00392156862;\n",
   "DP4 q.x, lp, vertex.position;\n",
   "ADD l.z, l.z, q.x;\n",
   "MOV result.texcoord[1], l;\n",
   "MOV result.texcoord[2], vertex.position;\n",
   "END\n",
   NULL
};

/* the sources are three parameters each, from the second on, and what is
 * between these two is there once for each (gl_arb_light) */
static const char *const arb_light_fs[] =
{
   "!!ARBfp1.0\n",
   "PARAM p = program.local[0];\n",
   "TEMP t, l, m, n, s;\n",
   "TEX t, fragment.texcoord[0], texture[0], 2D;\n",
   "MOV s, 0.0;\n",
   NULL
};

static const char arb_light_src[] =
   "SUB m, fragment.texcoord[2], program.local[%u];\n"
   "MOV n, program.local[%u];\n"
   "MUL l.x, m.x, n.x;\n"
   "MAD l.x, m.y, n.y, l.x;\n"
   "MAX l.x, l.x, 0.0;\n"
   "MIN l.x, l.x, n.z;\n"
   "MAD m.xy, -n, l.x, m;\n"
   "SUB_SAT l.y, 2.0, n.w;\n"
   "MUL m.xy, m, l.y;\n"
   "DP3 l.x, m, m;\n"
   "ADD l.y, l.x, 0.000001;\n"
   "RSQ l.y, l.y;\n"
   "RCP l.y, l.y;\n"
   "MIN n.w, n.w, 1.0;\n"
   "LRP l.x, n.w, l.y, l.x;\n"
   "MOV n, program.local[%u];\n"
   "MAD_SAT l.x, -l.x, n.w, 1.0;\n"
   "MAD s, program.local[%u], l.x, s;\n";

static const char *const arb_light_fs_end[] =
{
   "SUB l.x, t.a, 0.5;\n",
   "SUB l.y, s.w, 0.001;\n",
   "MIN l.x, l.x, l.y;\n",
   "KIL l.x;\n",
   "ADD l.x, fragment.texcoord[1].x, p.w;\n",
   "ADD l.y, l.x, s.w;\n",
   "MIN l, l, 255.0;\n",
   "MAX n.x, fragment.texcoord[1].z, 1.0;\n",
   "RCP n.x, n.x;\n",
   "MAD n.x, n.x, -1280.0, 60.5;\n",
   "MAD l, l, -0.25, n.x;\n",
   "MAX l, l, 0.0;\n",
   "MIN l, l, 31.0;\n",
   "SUB s.w, l.x, l.y;\n",
   "MAD l, l, p.z, p.y;\n",
   "MAD n.x, t.x, 0.99609375, 0.001953125;\n",
   "MOV n.y, l.y;\n",
   "TEX m, n, texture[1], 2D;\n",
   "MOV n.y, l.x;\n",
   "TEX n, n, texture[1], 2D;\n",
   "SUB m, m, n;\n",
   "MAX m, m, 0.0;\n",
   "MUL t.rgb, t, s.w;\n",
   "MUL t.rgb, t, 0.03125;\n",
   "LRP t.rgb, fragment.texcoord[1].w, m, t;\n",
   "MUL t.rgb, t, fragment.color;\n",
   "ADD result.color.rgb, t, s;\n",
   "MOV result.color.a, 1.0;\n",
   "END\n",
   NULL
};

/* --- start ------------------------------------------------------------- */

/* a function pointer and an object pointer are not each other's in C89:
 * the entry point is copied into its slot */
static void gl_bind(void *slot, const char *name)
{
   retro_proc_address_t p = hw_render_cb.get_proc_address(name);
   memcpy(slot, &p, sizeof(p));
}

/* the lines of a shader as one string, in buf */
static const char *gl_join(const char *const *lines, char *buf, size_t size)
{
   size_t n = 0;
   buf[0] = 0;
   for (; *lines; lines++)
   {
      size_t len = strlen(*lines);
      if (n + len + 1 > size)
         break;
      memcpy(buf + n, *lines, len + 1);
      n += len;
   }
   return buf;
}

static void gl_load(void)
{
#define GLF(ret, name, args) \
   gl_bind(&q##name, #name);
#include "hw_gl_funcs.h"
#undef GLF
   /* the names they went by before they were core */
   if (!qglGenBuffers)
   {
      gl_bind(&qglGenBuffers, "glGenBuffersARB");
      gl_bind(&qglBindBuffer, "glBindBufferARB");
      gl_bind(&qglBufferData, "glBufferDataARB");
      gl_bind(&qglBufferSubData, "glBufferSubDataARB");
      gl_bind(&qglDeleteBuffers, "glDeleteBuffersARB");
   }
   if (!qglBindFramebuffer)
      gl_bind(&qglBindFramebuffer, "glBindFramebufferEXT");
   if (!qglActiveTexture)
   {
      gl_bind(&qglActiveTexture, "glActiveTextureARB");
      gl_bind(&qglClientActiveTexture, "glClientActiveTextureARB");
   }
   if (!qglBufferStorage)
      gl_bind(&qglBufferStorage, "glBufferStorageEXT");
   if (!qglVertexAttribPointer)
   {
      gl_bind(&qglVertexAttribPointer, "glVertexAttribPointerARB");
      gl_bind(&qglEnableVertexAttribArray, "glEnableVertexAttribArrayARB");
      gl_bind(&qglDisableVertexAttribArray, "glDisableVertexAttribArrayARB");
   }
}

static int gl_has_ext(const char *name)
{
   size_t len = strlen(name);
   if (gl.major >= 3 && qglGetStringi)
   {
      GLint n = 0, i;
      qglGetIntegerv(GL_NUM_EXTENSIONS, &n);
      for (i = 0; i < n; i++)
      {
         const char *e = (const char *)qglGetStringi(GL_EXTENSIONS, (GLuint)i);
         if (e && !strcmp(e, name))
            return 1;
      }
      return 0;
   }
   else
   {
      const char *e = (const char *)qglGetString(GL_EXTENSIONS);
      while (e && (e = strstr(e, name)) != NULL)
      {
         if (e[len] == ' ' || e[len] == 0)
            return 1;
         e += len;
      }
   }
   return 0;
}

static GLuint gl_shader(GLenum type, const char *prelude, const char *define, const char *const *lines)
{
   const char *parts[3];
   char src[2048];
   GLint ok = 0;
   GLuint s = qglCreateShader(type);
   parts[0] = prelude;
   parts[1] = define;
   parts[2] = gl_join(lines, src, sizeof(src));
   qglShaderSource(s, 3, parts, NULL);
   qglCompileShader(s);
   qglGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok)
   {
      char log[512];
      log[0] = 0;
      qglGetShaderInfoLog(s, sizeof(log), NULL, log);
      hw_log("prboom: gl shader: %s\n", log);
      qglDeleteShader(s);
      return 0;
   }
   return s;
}

static int gl_link(int n, const char *pv, const char *pf)
{
   static const char *names[U_COUNT] = { "u_mvp", "u_params", "u_lightplane", "u_tex", "u_map", "u_glow",
      "u_count", "u_src" };
   GLint ok = 0;
   int i;
   gl.vs[n] = gl_shader(GL_VERTEX_SHADER, pv, n ? "#define LIGHT\n" : "", glsl_vs);
   gl.fs[n] = gl_shader(GL_FRAGMENT_SHADER, pf,
         gl.mode == HW_R_ES2 ? "#define SOURCES 4\n" : "#define SOURCES 8\n", n ? glsl_light_fs : glsl_fs);
   if (!gl.vs[n] || !gl.fs[n])
      return 0;
   gl.program[n] = qglCreateProgram();
   qglAttachShader(gl.program[n], gl.vs[n]);
   qglAttachShader(gl.program[n], gl.fs[n]);
   qglBindAttribLocation(gl.program[n], 0, "a_pos");
   qglBindAttribLocation(gl.program[n], 1, "a_uv");
   qglBindAttribLocation(gl.program[n], 2, "a_color");
   qglBindAttribLocation(gl.program[n], 3, "a_light");
   qglLinkProgram(gl.program[n]);
   qglGetProgramiv(gl.program[n], GL_LINK_STATUS, &ok);
   if (!ok)
   {
      char log[512];
      log[0] = 0;
      qglGetProgramInfoLog(gl.program[n], sizeof(log), NULL, log);
      hw_log("prboom: gl program: %s\n", log);
      return 0;
   }
   for (i = 0; i < U_COUNT; i++)
      gl.uniform[n][i] = qglGetUniformLocation(gl.program[n], names[i]);
   return 1;
}

static int gl_build_glsl(void)
{
   const char *pv, *pf;
   GLint ok = 0;

   if (gl.mode == HW_R_ES2)
   {
      if (gl.es)
      {
         pv = "#version 100\ninvariant gl_Position;\n#define ATTR attribute\n#define VARY varying\n";
         pf = "#version 100\nprecision highp float;\n#define VARY varying\n"
              "#define TEX texture2D\n#define FRAG gl_FragColor\n";
      }
      else
      {
         pv = "#version 110\n#define ATTR attribute\n#define VARY varying\n";
         pf = "#version 110\n#define VARY varying\n"
              "#define TEX texture2D\n#define FRAG gl_FragColor\n";
      }
   }
   else if (gl.es)
   {
      pv = "#version 300 es\ninvariant gl_Position;\n#define ATTR in\n#define VARY out\n";
      pf = "#version 300 es\nprecision highp float;\n#define VARY in\n"
           "#define TEX texture\nout vec4 o_color;\n#define FRAG o_color\n";
   }
   else
   {
      pv = "#version 330 core\ninvariant gl_Position;\n#define ATTR in\n#define VARY out\n";
      pf = hw_hdr ? "#version 330 core\n#define HDR\n#define VARY in\n"
           "#define TEX texture\nout vec4 o_color;\n#define FRAG o_color\n"
           : "#version 330 core\n#define VARY in\n"
           "#define TEX texture\nout vec4 o_color;\n#define FRAG o_color\n";
   }
   if (!gl_link(0, pv, pf) || !gl_link(1, pv, pf))
      return 0;
   if (!hw_hdr)
      return 1;
   gl.encode_vs = gl_shader(GL_VERTEX_SHADER, pv, "", glsl_encode_vs);
   gl.encode_fs = gl_shader(GL_FRAGMENT_SHADER, pf, "", glsl_encode_fs);
   if (!gl.encode_vs || !gl.encode_fs)
      return 0;
   gl.encode = qglCreateProgram();
   qglAttachShader(gl.encode, gl.encode_vs);
   qglAttachShader(gl.encode, gl.encode_fs);
   qglLinkProgram(gl.encode);
   qglGetProgramiv(gl.encode, GL_LINK_STATUS, &ok);
   if (!ok)
      return 0;
   gl.encode_grade = qglGetUniformLocation(gl.encode, "u_grade");
   gl.encode_tex   = qglGetUniformLocation(gl.encode, "u_scene");
   return 1;
}

static int gl_arb(GLuint program, GLenum type, const char *const *lines)
{
   GLint pos = -1;
   char src[2048];
   qglBindProgramARB(type, program);
   qglProgramStringARB(type, GL_PROGRAM_FORMAT_ASCII_ARB,
         (GLsizei)strlen(gl_join(lines, src, sizeof(src))), src);
   qglGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &pos);
   if (pos == -1)
      return 1;
   hw_log("prboom: ARB %s program error at %d\n",
         type == GL_VERTEX_PROGRAM_ARB ? "vertex" : "fragment", pos);
   return 0;
}

/* the lights' program, for as many sources as the GPU runs itself: one
 * past its limits would be run by the driver */
static int gl_arb_light(GLuint program)
{
   char src[4096], *at;
   GLint pos = -1, alu = 0;
   unsigned i;
   qglBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, program);
   qglGetProgramivARB(GL_FRAGMENT_PROGRAM_ARB, GL_MAX_PROGRAM_NATIVE_ALU_INSTRUCTIONS_ARB, &alu);
   gl.arb_sources = alu >= 128 ? 4 : 2;
   gl_join(arb_light_fs, src, sizeof(src));
   for (i = 0; i < gl.arb_sources; i++)
   {
      unsigned l = 1 + i * 3;
      at = src + strlen(src);
      sprintf(at, arb_light_src, l, l + 2, l, l + 1);
   }
   at = src + strlen(src);
   gl_join(arb_light_fs_end, at, sizeof(src) - (size_t)(at - src));
   qglProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB,
         (GLsizei)strlen(src), src);
   qglGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &pos);
   if (pos == -1)
      return 1;
   hw_log("prboom: ARB light program error at %d\n", pos);
   return 0;
}

static int gl_build_arb(void)
{
   if (!qglGenProgramsARB || !qglProgramStringARB || !qglGetProgramivARB)
      return 0;
   qglGenProgramsARB(2, gl.arb_vp);
   qglGenProgramsARB(2, gl.arb_fp);
   return gl_arb(gl.arb_vp[0], GL_VERTEX_PROGRAM_ARB, arb_vs)
      && gl_arb(gl.arb_fp[0], GL_FRAGMENT_PROGRAM_ARB, arb_fs)
      && gl_arb(gl.arb_vp[1], GL_VERTEX_PROGRAM_ARB, arb_light_vs)
      && gl_arb_light(gl.arb_fp[1]);
}

static void gl_free_streams(void)
{
   unsigned i;
   if (gl.core && gl.vao)
      qglBindVertexArray(gl.vao);
   for (i = 0; i < GL_SLOTS; i++)
   {
      if (gl.vmap[i] && qglUnmapBuffer)
      {
         qglBindBuffer(GL_ARRAY_BUFFER, gl.vbo[i]);
         qglUnmapBuffer(GL_ARRAY_BUFFER);
         qglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl.ibo[i]);
         qglUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
      }
      gl.vmap[i] = gl.imap[i] = NULL;
      if (gl.fence[i] && qglDeleteSync)
         qglDeleteSync(gl.fence[i]);
      gl.fence[i] = NULL;
      if (gl.vbo[i]) qglDeleteBuffers(1, &gl.vbo[i]);
      if (gl.ibo[i]) qglDeleteBuffers(1, &gl.ibo[i]);
      gl.vbo[i] = gl.ibo[i] = 0;
   }
   if (gl.core && gl.vao)
      qglBindVertexArray(0);
   if (gl.store) qglDeleteBuffers(1, &gl.store);
   gl.store = 0;
   free(gl.cpu_v); gl.cpu_v = NULL;
   free(gl.cpu_i); gl.cpu_i = NULL;
}

static int gl_set_capacity(unsigned nv, unsigned ni, unsigned ns)
{
   unsigned i;
   gl_free_streams();
   gl.cap_v = nv;
   gl.cap_i = ni;
   if (ns)
   {
      qglGenBuffers(1, &gl.store);
      qglBindBuffer(GL_ARRAY_BUFFER, gl.store);
      qglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)ns * (GLsizeiptr)sizeof(hw_vertex_t),
            NULL, GL_DYNAMIC_DRAW);
      qglBindBuffer(GL_ARRAY_BUFFER, 0);
   }
   /* a core context has no element binding outside a vertex array object */
   if (gl.core)
      qglBindVertexArray(gl.vao);
   if (gl.mode == HW_R_ES31 && gl.have_storage)
   {
      GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
      for (i = 0; i < GL_SLOTS; i++)
      {
         qglGenBuffers(1, &gl.vbo[i]);
         qglGenBuffers(1, &gl.ibo[i]);
         qglBindBuffer(GL_ARRAY_BUFFER, gl.vbo[i]);
         qglBufferStorage(GL_ARRAY_BUFFER, (GLsizeiptr)nv * (GLsizeiptr)sizeof(hw_vertex_t), NULL, flags);
         gl.vmap[i] = qglMapBufferRange(GL_ARRAY_BUFFER, 0,
               (GLsizeiptr)nv * (GLsizeiptr)sizeof(hw_vertex_t), flags);
         qglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl.ibo[i]);
         qglBufferStorage(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)ni * 4, NULL, flags);
         gl.imap[i] = qglMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr)ni * 4, flags);
         if (!gl.vmap[i] || !gl.imap[i])
            return 0;
      }
      qglBindVertexArray(0);
      qglBindBuffer(GL_ARRAY_BUFFER, 0);
      return 1;
   }
   if (gl.mode != HW_R_GL1)
   {
      qglGenBuffers(1, &gl.vbo[0]);
      qglGenBuffers(1, &gl.ibo[0]);
   }
   if (gl.core)
   {
      qglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl.ibo[0]);
      qglBindVertexArray(0);
      return 1;        /* mapped each frame */
   }
   gl.cpu_v = (hw_vertex_t *)malloc(sizeof(hw_vertex_t) * (size_t)nv);
   gl.cpu_i = (unsigned *)malloc(sizeof(unsigned) * (size_t)ni);
   return gl.cpu_v && gl.cpu_i;
}

/* whether the context is a core profile's, which has none of what the
 * modes below ES3 draw with */
static int gl_core_profile(void)
{
   GLint mask = 0;
   if (gl.es || gl.major < 3 || (gl.major == 3 && gl.minor < 2))
      return 0;
   qglGetIntegerv(GL_CONTEXT_PROFILE_MASK, &mask);
   return (mask & GL_CONTEXT_CORE_PROFILE_BIT) != 0;
}

static int gl_init(void)
{
   const char *ver;

   memset(&gl, 0, sizeof(gl));
   gl_load();
   if (!qglGetString || !qglDrawElements)
      return 0;
   ver = (const char *)qglGetString(GL_VERSION);
   if (!ver)
      return 0;
   gl.es = strstr(ver, "OpenGL ES") != NULL;
   {
      const char *p = ver;
      while (*p && (*p < '0' || *p > '9'))
         p++;
      sscanf(p, "%d.%d", &gl.major, &gl.minor);
   }
   gl.mode = hw_gl_mode;
   hw_gl_is_gles = gl.es;

   /* a mode the context cannot carry steps down to one it can */
   if (gl.mode == HW_R_ES31 || gl.mode == HW_R_ES3)
   {
      if (gl.major < 3 || !qglCreateShader || !qglGenVertexArrays || !qglMapBufferRange)
      {
         if (gl_core_profile())
         {
            hw_log("prboom: this core profile context lacks what ES3 draws with\n");
            return 0;
         }
         gl.mode = HW_R_ES2;
      }
   }
   if (gl.mode == HW_R_ES31)
   {
      gl.have_storage = qglBufferStorage && qglFenceSync
         && qglClientWaitSync && qglDeleteSync
         && ((!gl.es && (gl.major > 4 || (gl.major == 4 && gl.minor >= 4)))
               || gl_has_ext(gl.es ? "GL_EXT_buffer_storage" : "GL_ARB_buffer_storage"));
   }
   if (gl.mode == HW_R_ES2 && (!qglCreateShader || !qglGenBuffers))
      gl.mode = gl.es ? HW_R_ES2 : HW_R_ARB2;
   if (gl.mode == HW_R_ARB2 && (gl.es || !qglGenProgramsARB || !qglGenBuffers || !qglVertexAttribPointer
            || !gl_has_ext("GL_ARB_fragment_program")))
      gl.mode = gl.es ? HW_R_ES2 : HW_R_GL1;
   if (gl.mode == HW_R_GL1 && (gl.es || !qglVertexPointer))
      return 0;
   gl.core = (gl.mode == HW_R_ES3 || gl.mode == HW_R_ES31);
   if (hw_hdr && (gl.es || !gl.core || !qglGenFramebuffers || !qglFramebufferRenderbuffer
            || !qglRenderbufferStorage || !qglDrawArrays || !qglBlendEquationSeparate))
   {
      hw_log("prboom: this context cannot draw HDR\n");
      return 0;
   }

   hw_log("prboom: OpenGL %s (%s), drawing as %s\n", ver,
         (const char *)qglGetString(GL_RENDERER),
         gl.mode == HW_R_GL1 ? "GL 1.x fixed function" :
         gl.mode == HW_R_ARB2 ? "ARB2 programs" :
         gl.mode == HW_R_ES2 ? "ES2 (GLSL 1.10)" :
         gl.mode == HW_R_ES3 ? "ES3 (GLSL 3.30)" :
         gl.have_storage ? "ES3.1 (persistent stream)" : "ES3.1 (mapped stream)");

   if (gl.mode == HW_R_ARB2)
   {
      if (!gl_build_arb())
         return 0;
   }
   else if (gl.mode != HW_R_GL1)
   {
      if (!gl_build_glsl())
         return 0;
   }
   if (gl.core)
      qglGenVertexArrays(1, &gl.vao);
   hw_gl_mode = gl.mode;
   return 1;
}

static void gl_tex_reset(void)
{
   unsigned i;
   for (i = 0; i < gl.ntex; i++)
      qglDeleteTextures(1, &gl.tex[i].name);
   gl.ntex = 0;
}

static int gl_set_stills(unsigned w, unsigned h)
{
   int i;
   GLint clamp = (gl.major == 1 && gl.minor < 2 && !gl.es) ? GL_CLAMP : GL_CLAMP_TO_EDGE;
   gl.still_w = gl.still_h = 0;
   if (!qglCopyTexSubImage2D)
      return 0;
   for (i = 0; i < HW_STILLS; i++)
   {
      if (!gl.still[i])
         qglGenTextures(1, &gl.still[i]);
      qglBindTexture(GL_TEXTURE_2D, gl.still[i]);
      qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp);
      qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp);
      qglTexImage2D(GL_TEXTURE_2D, 0, hw_hdr ? GL_RGBA16F : gl.es ? GL_RGBA : GL_RGBA8, (GLsizei)w, (GLsizei)h, 0,
            GL_RGBA, hw_hdr ? GL_FLOAT : GL_UNSIGNED_BYTE, NULL);
   }
   qglBindTexture(GL_TEXTURE_2D, 0);
   gl.still_w = w;
   gl.still_h = h;
   return 1;
}

static void gl_deinit(void)
{
   int i;
   gl_tex_reset();
   if (gl.still[0])
      qglDeleteTextures(HW_STILLS, gl.still);
   if (gl.scene)
   {
      qglDeleteFramebuffers(1, &gl.scene);
      qglDeleteTextures(1, &gl.scene_tex);
      qglDeleteRenderbuffers(1, &gl.scene_depth);
   }
   if (gl.encode)
   {
      qglDeleteProgram(gl.encode);
      qglDeleteShader(gl.encode_vs);
      qglDeleteShader(gl.encode_fs);
   }
   free(gl.tex);
   gl.tex = NULL;
   gl.tex_cap = 0;
   gl_free_streams();
   for (i = 0; i < 2; i++)
   {
      if (gl.program[i]) qglDeleteProgram(gl.program[i]);
      if (gl.vs[i])      qglDeleteShader(gl.vs[i]);
      if (gl.fs[i])      qglDeleteShader(gl.fs[i]);
   }
   if (gl.arb_vp[0])
   {
      qglDeleteProgramsARB(2, gl.arb_vp);
      qglDeleteProgramsARB(2, gl.arb_fp);
   }
   if (gl.vao)
      qglDeleteVertexArrays(1, &gl.vao);
   if (gl.skipped)
      hw_log("prboom: gl frames not drawn for want of a stream slot: %u\n", gl.skipped);
   memset(&gl, 0, sizeof(gl));
}

static int gl_pairs(void);

static unsigned gl_tex_create(unsigned w, unsigned h, const unsigned char *rgba,
      unsigned flags)
{
   gl_tex_t *t;
   GLint wrap = (flags & HW_TEX_REPEAT) ? GL_REPEAT
      : (gl.major == 1 && gl.minor < 2 && !gl.es) ? GL_CLAMP : GL_CLAMP_TO_EDGE;
   GLint filter = (flags & HW_TEX_LINEAR) ? GL_LINEAR : GL_NEAREST;

   if (gl.ntex == gl.tex_cap)
   {
      gl.tex_cap = gl.tex_cap ? gl.tex_cap * 2 : 4096;
      gl.tex = (gl_tex_t *)realloc(gl.tex, sizeof(gl_tex_t) * gl.tex_cap);
      if (!gl.tex)
         return 0;
   }
   t = &gl.tex[gl.ntex];
   t->w = w;
   t->h = h;
   qglGenTextures(1, &t->name);
   qglBindTexture(GL_TEXTURE_2D, t->name);
   qglPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
   qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
   qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
   qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
   if (flags & HW_TEX_PAIRS)
   {
      GLenum fmt = GL_LUMINANCE_ALPHA;
      GLint  in  = gl.es ? GL_LUMINANCE_ALPHA : GL_LUMINANCE8_ALPHA8;
      if (gl_pairs() == 1)
      {
         int i;
         for (i = 0; i < 4; i++)
            qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R + i, i < 3 ? GL_RED : GL_GREEN);
         fmt = GL_RG;
         in  = GL_RG8;
      }
      qglPixelStorei(GL_UNPACK_ALIGNMENT, 2);
      qglTexImage2D(GL_TEXTURE_2D, 0, in, (GLsizei)w, (GLsizei)h, 0, fmt, GL_UNSIGNED_BYTE, rgba);
      qglPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   }
   else
      qglTexImage2D(GL_TEXTURE_2D, 0, gl.es ? GL_RGBA : GL_RGBA8, (GLsizei)w, (GLsizei)h, 0,
            GL_RGBA, GL_UNSIGNED_BYTE, rgba);
   return ++gl.ntex;
}

static void gl_tex_update(unsigned tex, const unsigned char *rgba,
      unsigned y0, unsigned rows)
{
   gl_tex_t *t;
   if (!tex || tex > gl.ntex)
      return;
   t = &gl.tex[tex - 1];
   if (y0 >= t->h || rows > t->h - y0)
      return;
   qglBindTexture(GL_TEXTURE_2D, t->name);
   qglPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   qglTexSubImage2D(GL_TEXTURE_2D, 0, 0, (GLint)y0, (GLsizei)t->w, (GLsizei)rows,
         GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}

/* How this version takes HW_TEX_PAIRS: 1 as red and green, told to a shader
 * otherwise, 2 as luminance and alpha, which are just that, 0 not at all. */
static int gl_pairs(void)
{
   if (gl.es ? gl.major >= 3 : gl.major > 3 || (gl.major == 3 && gl.minor >= 3))
      return 1;
   return gl.core ? 0 : 2;
}

/* --- the frame --------------------------------------------------------- */

static int gl_frame_begin(unsigned width, unsigned height,
      hw_vertex_t **vertices, unsigned **indices)
{
   gl.width  = width;
   gl.height = height;
   if (gl.vmap[0])
   {
      /* the slot drawn from longest ago; its fence is looked at, never
       * waited for, and while the GPU still reads it no frame is drawn.
       * The flush is for a frontend that presents nothing meanwhile:
       * without it the fence might never get to the GPU. */
      unsigned slot = (gl.slot + 1) % GL_SLOTS;
      if (gl.fence[slot])
      {
         if (qglClientWaitSync(gl.fence[slot], GL_SYNC_FLUSH_COMMANDS_BIT, 0) == GL_TIMEOUT_EXPIRED)
         {
            gl.skipped++;
            return 0;
         }
         qglDeleteSync(gl.fence[slot]);
         gl.fence[slot] = NULL;
      }
      gl.slot = slot;
      *vertices = (hw_vertex_t *)gl.vmap[gl.slot];
      *indices  = (unsigned *)gl.imap[gl.slot];
      return 1;
   }
   gl.slot = 0;
   if (gl.core)
   {
      GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT;
      qglBindBuffer(GL_ARRAY_BUFFER, gl.vbo[0]);
      qglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)gl.cap_v * (GLsizeiptr)sizeof(hw_vertex_t),
            NULL, GL_STREAM_DRAW);
      *vertices = (hw_vertex_t *)qglMapBufferRange(GL_ARRAY_BUFFER, 0,
            (GLsizeiptr)gl.cap_v * (GLsizeiptr)sizeof(hw_vertex_t), flags);
      qglBindVertexArray(gl.vao);
      qglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl.ibo[0]);
      qglBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)gl.cap_i * 4, NULL, GL_STREAM_DRAW);
      *indices = (unsigned *)qglMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0,
            (GLsizeiptr)gl.cap_i * 4, flags);
      qglBindVertexArray(0);
      qglBindBuffer(GL_ARRAY_BUFFER, 0);
      return *vertices && *indices;
   }
   *vertices = gl.cpu_v;
   *indices  = gl.cpu_i;
   return gl.cpu_v && gl.cpu_i;
}

static void gl_set_state(int state)
{
   int depth = state != HW_ST_SKYBG && state != HW_ST_2D;
   int write = state == HW_ST_SKYMASK || state == HW_ST_OPAQUE || state == HW_ST_MASKED;
   int added = state == HW_ST_ADD || state == HW_ST_LIGHT;
   int blend = state == HW_ST_TRANS || state == HW_ST_2D || added;
   GLboolean colour = state != HW_ST_SKYMASK;

   if (depth) qglEnable(GL_DEPTH_TEST); else qglDisable(GL_DEPTH_TEST);
   qglDepthMask((GLboolean)write);
   qglColorMask(colour, colour, colour, colour);
   if (blend)
   {
      qglEnable(GL_BLEND);
      qglBlendFunc(GL_SRC_ALPHA, added ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
      if (hw_hdr)
         qglBlendEquationSeparate(GL_FUNC_ADD, GL_MAX);   /* what glows stays marked */
   }
   else
      qglDisable(GL_BLEND);
}

static float gl_alpha_ref(int state)
{
   switch (state)
   {
      case HW_ST_MASKED: return 0.5f;
      case HW_ST_TRANS:
      case HW_ST_ADD:
      case HW_ST_2D:     return 1.0f / 255.0f;
      default:           break;
   }
   return 0.0f;
}

/* the vertices, from the array buffer bound, or from memory */
static void gl_pointers(const hw_vertex_t *base)
{
   GLsizei stride = (GLsizei)sizeof(hw_vertex_t);
   if (gl.mode == HW_R_GL1 || gl.mode == HW_R_ARB2)
   {
      qglVertexPointer(3, GL_FLOAT, stride, (const char *)base + offsetof(hw_vertex_t, x));
      qglTexCoordPointer(2, GL_FLOAT, stride, (const char *)base + offsetof(hw_vertex_t, u));
      qglColorPointer(4, GL_UNSIGNED_BYTE, stride, (const char *)base + offsetof(hw_vertex_t, r));
      if (gl.mode == HW_R_ARB2)
         qglVertexAttribPointer(6, 4, GL_UNSIGNED_BYTE, 0, stride, (const char *)base + offsetof(hw_vertex_t, light));
      return;
   }
   qglVertexAttribPointer(0, 3, GL_FLOAT, 0, stride, (const char *)0 + offsetof(hw_vertex_t, x));
   qglVertexAttribPointer(1, 2, GL_FLOAT, 0, stride, (const char *)0 + offsetof(hw_vertex_t, u));
   qglVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, 1, stride, (const char *)0 + offsetof(hw_vertex_t, r));
   qglVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, 1, stride, (const char *)0 + offsetof(hw_vertex_t, light));
}

/* what the frame leaves in the store, from its stream: on the GPU where
 * the stream is there alone */
static void gl_store_copies(const hw_keep_t *k, unsigned n)
{
   GLsizeiptr size = (GLsizeiptr)sizeof(hw_vertex_t);
   unsigned i;
   if (gl.cpu_v)
   {
      qglBindBuffer(GL_ARRAY_BUFFER, gl.store);
      for (i = 0; i < n; i++)
         qglBufferSubData(GL_ARRAY_BUFFER, (GLintptr)k[i].to * size, (GLsizeiptr)k[i].count * size,
               gl.cpu_v + k[i].from);
      return;
   }
   qglBindBuffer(0x8F36 /* GL_COPY_READ_BUFFER */, gl.vbo[gl.slot]);
   qglBindBuffer(0x8F37 /* GL_COPY_WRITE_BUFFER */, gl.store);
   for (i = 0; i < n; i++)
      qglCopyBufferSubData(0x8F36, 0x8F37, (GLintptr)k[i].from * size, (GLintptr)k[i].to * size,
            (GLsizeiptr)k[i].count * size);
   qglBindBuffer(0x8F36, 0);
   qglBindBuffer(0x8F37, 0);
}

/* what is drawn into with HDR; the frame's size changed: an event */
static int gl_scene_make(unsigned w, unsigned h)
{
   if (!gl.scene)
   {
      qglGenFramebuffers(1, &gl.scene);
      qglGenTextures(1, &gl.scene_tex);
      qglGenRenderbuffers(1, &gl.scene_depth);
   }
   qglBindTexture(GL_TEXTURE_2D, gl.scene_tex);
   qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   qglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   qglTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_FLOAT, NULL);
   qglBindRenderbuffer(GL_RENDERBUFFER, gl.scene_depth);
   qglRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, (GLsizei)w, (GLsizei)h);
   qglBindRenderbuffer(GL_RENDERBUFFER, 0);
   qglBindFramebuffer(GL_FRAMEBUFFER, gl.scene);
   qglFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl.scene_tex, 0);
   qglFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, gl.scene_depth);
   gl.scene_w = w;
   gl.scene_h = h;
   return qglCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

/* the frame as HDR10, from what was drawn, into the frontend's framebuffer */
static void gl_encode(const hw_frame_t *f)
{
   qglBindFramebuffer(GL_FRAMEBUFFER, (GLuint)hw_render_cb.get_current_framebuffer());
   qglViewport(0, 0, (GLsizei)f->width, (GLsizei)f->height);
   qglDisable(GL_DEPTH_TEST);
   qglDisable(GL_BLEND);
   qglDepthMask(0);
   qglColorMask(1, 1, 1, 1);
   qglUseProgram(gl.encode);
   qglUniformMatrix4fv(gl.encode_grade, 1, 0, f->grade);
   qglUniform1i(gl.encode_tex, 0);
   qglBindTexture(GL_TEXTURE_2D, gl.scene_tex);
   qglDrawArrays(GL_TRIANGLES, 0, 3);
}

static void gl_frame_end(const hw_frame_t *f)
{
   const hw_vertex_t *base = NULL;
   const unsigned *ibase = NULL;
   unsigned i;
   int last_state = -1, last_view = -1, last_store = 0, last_light = 0;
   unsigned last_tex = 0;
   GLsizei stride = (GLsizei)sizeof(hw_vertex_t);


   if (hw_hdr)
   {
      if (gl.scene_w == f->width && gl.scene_h == f->height)
         qglBindFramebuffer(GL_FRAMEBUFFER, gl.scene);
      else if (!gl_scene_make(f->width, f->height))
         return;
   }
   else if (qglBindFramebuffer)
      qglBindFramebuffer(GL_FRAMEBUFFER, (GLuint)hw_render_cb.get_current_framebuffer());

   /* the streams */
   if (gl.vmap[0])
   {
      qglBindBuffer(GL_ARRAY_BUFFER, gl.vbo[gl.slot]);
   }
   else if (gl.core)
   {
      qglBindBuffer(GL_ARRAY_BUFFER, gl.vbo[0]);
      qglUnmapBuffer(GL_ARRAY_BUFFER);
      qglBindVertexArray(gl.vao);
      qglUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
   }
   else if (gl.mode != HW_R_GL1)
   {
      qglBindBuffer(GL_ARRAY_BUFFER, gl.vbo[0]);
      qglBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)f->num_vertices * stride, NULL, GL_STREAM_DRAW);
      for (i = 0; i < f->num_ranges; i++)
         qglBufferSubData(GL_ARRAY_BUFFER, (GLintptr)f->range_first[i] * stride,
               (GLsizeiptr)f->range_count[i] * stride, gl.cpu_v + f->range_first[i]);
      qglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl.ibo[0]);
      qglBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)f->num_indices * 4, gl.cpu_i, GL_STREAM_DRAW);
   }
   else
   {
      base  = gl.cpu_v;
      ibase = gl.cpu_i;
   }

   qglDisable(GL_CULL_FACE);
   qglDisable(GL_SCISSOR_TEST);
   qglDisable(GL_STENCIL_TEST);
   qglDisable(GL_DITHER);
   qglViewport(0, 0, (GLsizei)f->width, (GLsizei)f->height);
   qglDepthMask(1);
   qglColorMask(1, 1, 1, 1);
   qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
   qglClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   qglDepthFunc(GL_LEQUAL);
   if (qglActiveTexture)
   {
      if (gl.mode != HW_R_GL1)
      {
         qglActiveTexture(GL_TEXTURE1);
         qglBindTexture(GL_TEXTURE_2D, f->map && f->map <= gl.ntex ? gl.tex[f->map - 1].name : 0);
      }
      qglActiveTexture(GL_TEXTURE0);
   }

   if (gl.mode == HW_R_GL1 || gl.mode == HW_R_ARB2)
   {
      qglEnable(GL_TEXTURE_2D);
      qglEnableClientState(GL_VERTEX_ARRAY);
      qglEnableClientState(GL_TEXTURE_COORD_ARRAY);
      qglEnableClientState(GL_COLOR_ARRAY);
      gl_pointers(base);
      if (gl.mode == HW_R_ARB2)
      {
         /* a generic attribute no conventional array aliases */
         qglEnableVertexAttribArray(6);
         qglEnable(GL_VERTEX_PROGRAM_ARB);
         qglEnable(GL_FRAGMENT_PROGRAM_ARB);
         qglBindProgramARB(GL_VERTEX_PROGRAM_ARB, gl.arb_vp[0]);
         qglBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, gl.arb_fp[0]);
      }
      else
      {
         qglTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
         qglEnable(GL_ALPHA_TEST);
         qglMatrixMode(GL_MODELVIEW);
         qglLoadIdentity();
         qglMatrixMode(GL_PROJECTION);
      }
   }
   else
   {
      if (gl.core)
      {
         qglBindVertexArray(gl.vao);
         qglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl.ibo[gl.slot]);
      }
      for (i = 2; i-- > 0;)
      {
         if (i && !f->num_lights)
            continue;
         qglUseProgram(gl.program[i]);
         qglUniform1i(gl.uniform[i][U_TEX], 0);
         qglUniform1i(gl.uniform[i][U_MAP], 1);
      }
      if (hw_hdr)
         qglUniform1f(gl.uniform[0][U_GLOW], f->glow);
      qglEnableVertexAttribArray(0);
      qglEnableVertexAttribArray(1);
      qglEnableVertexAttribArray(2);
      qglEnableVertexAttribArray(3);
      gl_pointers(NULL);
   }

   for (i = 0; i < f->num_batches; i++)
   {
      const hw_batch_t *b = &f->batches[i];
      if (b->state != last_state || b->view != last_view || b->light != last_light)
      {
         int lit = b->state == HW_ST_LIGHT;
         const hw_light_t *l = lit ? &f->lights[b->light] : NULL;
         float ref = gl_alpha_ref(b->state);
         const float *m = f->mvp[b->view];
         if (b->view != last_view)
         {
            if (b->view != HW_VIEW_2D)
               qglViewport(f->vp_x, (GLint)f->height - (f->vp_y + f->vp_h), f->vp_w, f->vp_h);
            else
               qglViewport(0, 0, (GLsizei)f->width, (GLsizei)f->height);
         }
         if (b->state != last_state)
            gl_set_state(b->state);
         if (gl.mode == HW_R_GL1)
         {
            qglLoadMatrixf(m);
            qglAlphaFunc(GL_GEQUAL, ref);
         }
         else if (gl.mode == HW_R_ARB2)
         {
            float row[4], p[4];
            int r;
            if (lit != (last_state == HW_ST_LIGHT))
            {
               qglBindProgramARB(GL_VERTEX_PROGRAM_ARB, gl.arb_vp[lit]);
               qglBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, gl.arb_fp[lit]);
            }
            if (lit)
            {
               for (r = 0; r < (int)gl.arb_sources * 3; r++)
                  qglProgramLocalParameter4fvARB(GL_FRAGMENT_PROGRAM_ARB, (GLuint)r + 1,
                        l->src[0].at + r * 4);
            }
            for (r = 0; r < 4; r++)
            {
               row[0] = m[r]; row[1] = m[4 + r]; row[2] = m[8 + r]; row[3] = m[12 + r];
               qglProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, (GLuint)r, row);
            }
            qglProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 4, f->lightplane[b->view]);
            p[0] = ref; HW_FRAME_LIGHT(f, b->state, b->view, p + 1);
            qglProgramLocalParameter4fvARB(GL_FRAGMENT_PROGRAM_ARB, 0, p);
         }
         else
         {
            const GLint *u = gl.uniform[lit];
            float p[3];
            if (lit != (last_state == HW_ST_LIGHT))
               qglUseProgram(gl.program[lit]);
            if (lit)
            {
               qglUniform1f(u[U_SOURCES], l->count[0]);
               qglUniform4fv(u[U_SRC], (GLsizei)l->count[0] * 3, l->src[0].at);
            }
            qglUniformMatrix4fv(u[U_MVP], 1, 0, m);
            HW_FRAME_LIGHT(f, b->state, b->view, p);
            qglUniform4f(u[U_PARAMS], ref, p[0], p[1], p[2]);
            qglUniform4f(u[U_LIGHTPLANE], f->lightplane[b->view][0], f->lightplane[b->view][1],
                  f->lightplane[b->view][2], f->lightplane[b->view][3]);
         }
         last_state = b->state;
         last_light = b->light;
         last_view  = b->view;
      }
      if (b->tex != last_tex && b->tex && (b->tex <= gl.ntex || b->tex >= HW_TEX_STILL))
      {
         qglBindTexture(GL_TEXTURE_2D, b->tex >= HW_TEX_STILL ? gl.still[b->tex - HW_TEX_STILL]
               : gl.tex[b->tex - 1].name);
         last_tex = b->tex;
      }
      if (b->store != last_store)
      {
         qglBindBuffer(GL_ARRAY_BUFFER, b->store ? gl.store : gl.vbo[gl.slot]);
         gl_pointers(NULL);
         last_store = b->store;
      }
      qglDrawElements(GL_TRIANGLES, (GLsizei)b->num_indices, GL_UNSIGNED_INT,
            (const char *)ibase + (size_t)b->first_index * 4);
   }

   if (f->num_keeps)
      gl_store_copies(f->keeps, f->num_keeps);

   if (f->grab && gl.still_w == f->width && gl.still_h == f->height)
   {
      qglBindTexture(GL_TEXTURE_2D, gl.still[f->grab - 1]);
      qglCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, (GLsizei)f->width, (GLsizei)f->height);
   }

   if (hw_hdr)
      qglBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
   if (hw_hdr && !f->unseen)
      gl_encode(f);

   /* leave the context as a frontend expects to find it */
   qglDepthMask(1);
   qglColorMask(1, 1, 1, 1);
   qglDisable(GL_DEPTH_TEST);
   qglDisable(GL_BLEND);
   if (gl.mode != HW_R_GL1)
   {
      qglActiveTexture(GL_TEXTURE1);
      qglBindTexture(GL_TEXTURE_2D, 0);
      qglActiveTexture(GL_TEXTURE0);
   }
   qglBindTexture(GL_TEXTURE_2D, 0);
   if (gl.mode == HW_R_GL1 || gl.mode == HW_R_ARB2)
   {
      if (gl.mode == HW_R_ARB2)
      {
         qglDisable(GL_VERTEX_PROGRAM_ARB);
         qglDisable(GL_FRAGMENT_PROGRAM_ARB);
         qglDisableVertexAttribArray(6);
      }
      else
      {
         qglDisable(GL_ALPHA_TEST);
         qglLoadIdentity();
         qglMatrixMode(GL_MODELVIEW);
      }
      qglDisableClientState(GL_VERTEX_ARRAY);
      qglDisableClientState(GL_TEXTURE_COORD_ARRAY);
      qglDisableClientState(GL_COLOR_ARRAY);
      qglDisable(GL_TEXTURE_2D);
   }
   else
   {
      qglDisableVertexAttribArray(0);
      qglDisableVertexAttribArray(1);
      qglDisableVertexAttribArray(2);
      qglDisableVertexAttribArray(3);
      qglUseProgram(0);
      if (gl.core)
         qglBindVertexArray(0);
   }
   if (gl.mode != HW_R_GL1)
   {
      qglBindBuffer(GL_ARRAY_BUFFER, 0);
      if (!gl.core)
         qglBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
   }
   if (gl.vmap[0])
      gl.fence[gl.slot] = qglFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

static unsigned gl_caps(void)
{
   unsigned caps = HW_CAP_STILL_FLIP;
   if (gl.mode == HW_R_GL1)
      caps |= HW_CAP_VERTEX_LIGHT;
   if (gl.major >= (gl.es ? 3 : 2))
      caps |= HW_CAP_NPOT_REPEAT;
   if (gl_pairs())
      caps |= HW_CAP_PAIRS;
   if (gl.mode != HW_R_GL1 && (!gl.core || qglCopyBufferSubData))
      caps |= HW_CAP_STORE;
   if (gl.mode == HW_R_ARB2)
      caps |= gl.arb_sources == 2 ? HW_CAP_LIGHT2 : HW_CAP_LIGHT4;
   else if (gl.mode == HW_R_ES2)
      caps |= HW_CAP_LIGHT4;
   return caps;
}

const hw_backend_t hw_backend_gl =
{
   "OpenGL",
   0,
   gl_init,
   gl_deinit,
   gl_tex_create,
   gl_tex_update,
   gl_tex_reset,
   gl_set_capacity,
   gl_set_stills,
   gl_frame_begin,
   gl_frame_end,
   gl_caps
};

#endif /* HAVE_HW_GL */
