#version 450
/* light.frag: what one dynamic light adds to a surface.  It raises the
 * surface's light level by its strength, less by the square of the
 * distance, and what that is worth in the light table is added, and with
 * it the light's hue as one flat colour, as the software renderer does. */
layout(set = 0, binding = 0, std140) uniform Block
{
   mat4 mvp;
   vec4 lightplane;
   vec4 params;      /* world.frag's */
   vec4 at;          /* where the light is, and 1 / its radius squared */
   vec4 hue;         /* at the light itself; w: the levels it adds there */
} u;
layout(set = 1, binding = 0) uniform sampler2D u_tex;
#ifndef MAP_BINDING
#define MAP_BINDING 0
#endif
layout(set = 2, binding = MAP_BINDING) uniform sampler2D u_map;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_light;
layout(location = 3) in vec3 v_from;

layout(location = 0) out vec4 o_color;

void main()
{
   vec4 t = texture(u_tex, v_uv);
   float f = 1.0 - dot(v_from, v_from) * u.at.w;
   if (min(t.a - 0.5, f) < 0.0)
      discard;
   float light = v_light.x + u.params.w;
   float dark = 60.5 - 1280.0 / max(v_light.z, 1.0);
   vec2 level = clamp(vec2(dark) - min(vec2(light, light + f * u.hue.w), vec2(255.0)) * 0.25, vec2(0.0), vec2(31.0));
   float x = t.r * 0.99609375 + 0.001953125;
   vec3 m = texture(u_map, vec2(x, u.params.y + level.y * u.params.z)).rgb
          - texture(u_map, vec2(x, u.params.y + level.x * u.params.z)).rgb;
   vec3 c = mix(t.rgb * (level.x - level.y) * 0.03125, max(m, vec3(0.0)), v_light.w);
   o_color = vec4(c * v_color.rgb + u.hue.rgb * f, 1.0);
}
