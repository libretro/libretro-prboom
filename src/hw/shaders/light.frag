#version 450
/* light.frag: what dynamic lights and what glows add to a surface.  All
 * of them together raise its light level, what that is worth in the
 * light table is added, and with it their hues as one flat colour, as the
 * software renderer does.  A light loses by the square of the distance,
 * and glow by the distance: from a flat, up or down a wall, or from the
 * line of a wall, over a floor or a ceiling. */
#ifdef UNROLL
#define SOURCES 4
#else
#define SOURCES 8
#endif
layout(set = 0, binding = 0, std140) uniform Block
{
   mat4 mvp;
   vec4 lightplane;
   vec4 params;      /* world.frag's */
   vec4 count;       /* x: how many sources there are (UNROLL: always all) */
   vec4 src[SOURCES * 3];     /* hw_light_t */
} u;
layout(set = 1, binding = 0) uniform sampler2D u_tex;
#ifndef MAP_BINDING
#define MAP_BINDING 0
#endif
layout(set = 2, binding = MAP_BINDING) uniform sampler2D u_map;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_light;
layout(location = 3) in vec3 v_pos;

layout(location = 0) out vec4 o_color;

vec4 source(vec4 at, vec4 hue, vec4 axis)
{
   vec3 d = v_pos - at.xyz;
   d.xy -= axis.xy * clamp(dot(d.xy, axis.xy), 0.0, axis.z);
   d.xy *= clamp(2.0 - axis.w, 0.0, 1.0);
   float q = dot(d, d);
   return hue * max(1.0 - mix(q, sqrt(q), min(axis.w, 1.0)) * at.w, 0.0);
}

void main()
{
   vec4 t = texture(u_tex, v_uv);
   vec4 sum;
#ifdef UNROLL
   sum = source(u.src[0], u.src[1], u.src[2]) + source(u.src[3], u.src[4], u.src[5])
       + source(u.src[6], u.src[7], u.src[8]) + source(u.src[9], u.src[10], u.src[11]);
#else
   int n = int(u.count.x) * 3;
   sum = vec4(0.0);
   for (int i = 0; i < n; i += 3)
      sum += source(u.src[i], u.src[i + 1], u.src[i + 2]);
#endif
   if (min(t.a - 0.5, sum.w - 0.001) < 0.0)
      discard;
   float light = v_light.x + u.params.w;
   float dark = 60.5 - 1280.0 / max(v_light.z, 1.0);
   vec2 level = clamp(vec2(dark) - min(vec2(light, light + sum.w), vec2(255.0)) * 0.25, vec2(0.0), vec2(31.0));
   float x = t.r * 0.99609375 + 0.001953125;
   vec3 m = textureLod(u_map, vec2(x, u.params.y + level.y * u.params.z), 0.0).rgb
          - textureLod(u_map, vec2(x, u.params.y + level.x * u.params.z), 0.0).rgb;
   vec3 c = mix(t.rgb * (level.x - level.y) * 0.03125, max(m, vec3(0.0)), v_light.w);
   o_color = vec4(c * v_color.rgb + sum.rgb, 1.0);
}
