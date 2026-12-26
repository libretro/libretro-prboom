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
   vec4 count;       /* x: how many sources there are (UNROLL, COLUMNS: always all) */
#ifdef COLUMNS
   vec4 src[13];     /* dx9_light_columns */
#else
   vec4 src[SOURCES * 3];     /* hw_light_t */
#endif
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

#ifdef COLUMNS
/* Four sources side by side, for the 64 instructions shader model 2 has:
 * a register is one number of each of them, and what a pixel has no say in
 * is worked out beforehand.  It is source() below four times. */
vec4 sources()
{
   vec4 dx = v_pos.xxxx - u.src[0];
   vec4 dy = v_pos.yyyy - u.src[1];
   vec4 dz = v_pos.zzzz - u.src[2];
   vec4 along = clamp(dx * u.src[3] + dy * u.src[4], vec4(0.0), u.src[5]);
   dx = (dx - u.src[3] * along) * u.src[6];
   dy = (dy - u.src[4] * along) * u.src[6];
   vec4 q = dx * dx + dy * dy + dz * dz;
   vec4 f = max(1.0 - q * u.src[7] - sqrt(q) * u.src[8], vec4(0.0));
   return vec4(dot(f, u.src[9]), dot(f, u.src[10]), dot(f, u.src[11]), dot(f, u.src[12]));
}
/* there is one level of the table, and shader model 2 cannot name it */
#define MAP_AT(at) texture(u_map, at)
#else
#define MAP_AT(at) textureLod(u_map, at, 0.0)

vec4 source(vec4 at, vec4 hue, vec4 axis)
{
   vec3 d = v_pos - at.xyz;
   d.xy -= axis.xy * clamp(dot(d.xy, axis.xy), 0.0, axis.z);
   d.xy *= clamp(2.0 - axis.w, 0.0, 1.0);
   float q = dot(d, d);
   return hue * max(1.0 - mix(q, sqrt(q), min(axis.w, 1.0)) * at.w, 0.0);
}
#endif

void main()
{
   vec4 t = texture(u_tex, v_uv);
   vec4 sum;
#ifdef COLUMNS
   sum = sources();
#elif defined(UNROLL)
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
   vec3 m = MAP_AT(vec2(x, u.params.y + level.y * u.params.z)).rgb
          - MAP_AT(vec2(x, u.params.y + level.x * u.params.z)).rgb;
   vec3 c = mix(t.rgb * (level.x - level.y) * 0.03125, max(m, vec3(0.0)), v_light.w);
   o_color = vec4(c * v_color.rgb + sum.rgb, 1.0);
}
