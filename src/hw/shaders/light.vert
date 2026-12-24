#version 450
/* light.vert: what world.vert drew, once more for the light that falls on
 * it (light.frag).  The position must come out the same to the bit. */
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
layout(location = 3) out vec3 v_pos;
invariant gl_Position;

void main()
{
   vec4 p = vec4(a_pos, 1.0);
   gl_Position = u.mvp * p;
   v_uv    = a_uv;
   v_color = a_color;
   v_light = vec4(a_light.x * 255.0, a_light.y, dot(p, u.lightplane) + a_light.z * 255.0, a_light.w);
   v_pos   = a_pos;
}
