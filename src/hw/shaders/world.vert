#version 450
/* world.vert: every batch the hardware renderers draw goes through this
 * and world.frag.  The Vulkan renderer carries it as SPIR-V, Direct3D 11
 * as DXBC, Direct3D 12 as DXIL and Direct3D 9 as shader model 3 and 2
 * bytecode, all made by tools/hw_shaders/compile.sh; hw_gl.c has the same
 * in GLSL and as ARB programs. */
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
layout(location = 3) in vec4 a_light;

layout(set = 0, binding = 0, std140) uniform Block
{
   mat4 mvp;
   vec4 lightplane;
   vec4 params;
} u;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec4 v_light;
#ifdef BGRA                     /* read as D3DCOLOR (hw_d3d9.c) */
#define BYTES(v) v.zyxw
#else
#define BYTES(v) v
#endif
invariant gl_Position;          /* light.vert draws over it */

void main()
{
   vec4 p = vec4(a_pos, 1.0);
   gl_Position = u.mvp * p;
   v_uv    = a_uv;
   v_color = BYTES(a_color);
   v_light = vec4(BYTES(a_light).x * 255.0, BYTES(a_light).y,
         dot(p, u.lightplane) + BYTES(a_light).z * 255.0, BYTES(a_light).w);
}
