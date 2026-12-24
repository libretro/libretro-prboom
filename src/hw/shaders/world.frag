#version 450
/* world.frag: a texture of palette numbers through the game's own light
 * table, or one of colours as it is; times colour, the alpha test. */
layout(set = 0, binding = 0, std140) uniform Block
{
   mat4 mvp;
   vec4 lightplane;
   vec4 params;      /* x: alpha reference; the table's: y: first row,
                      * z: a row, 0 to stay there; w: light added to all */
} u;
layout(set = 1, binding = 0) uniform sampler2D u_tex;
/* Direct3D has the two side by side (compile.sh) */
#ifndef MAP_BINDING
#define MAP_BINDING 0
#endif
layout(set = 2, binding = MAP_BINDING) uniform sampler2D u_map;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec4 v_light;

layout(location = 0) out vec4 o_color;

void main()
{
   vec4 t = texture(u_tex, v_uv);
   /* a light level, falling off with distance through the 32 colormaps;
    * the half is for software's dropping fractions of one */
   float light = min(v_light.x + u.params.w, 255.0);
   float level = clamp(60.5 - light * 0.25 - 1280.0 / max(v_light.z, 1.0), 0.0, 31.0) * (1.0 - v_light.y);
   vec3 m = texture(u_map, vec2(t.r * 0.99609375 + 0.001953125, u.params.y + level * u.params.z)).rgb;
   float a = t.a * v_color.a;
   if (a < u.params.x)
      discard;
   o_color = vec4(mix(t.rgb, m, v_light.w) * v_color.rgb, a);
}
