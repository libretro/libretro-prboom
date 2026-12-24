#version 450
/* world.frag: texture times colour, Doom's light, the alpha test. */
layout(set = 0, binding = 0, std140) uniform Block
{
   mat4 mvp;
   vec4 lightplane;
   vec4 params;
} u;
layout(set = 1, binding = 0) uniform sampler2D u_tex;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec3 v_light;

layout(location = 0) out vec4 o_color;

void main()
{
   vec4 t = texture(u_tex, v_uv) * v_color;
   if (t.a < u.params.x)
      discard;
   /* a light level, falling off with distance through the 32 colormaps;
    * the quarter is for software's dropping fractions of one */
   float level = 60.25 - v_light.x * 0.25 - 1280.0 / max(v_light.z, 1.0);
   float f = max(1.0 - clamp(level, 0.0, 31.0) * 0.03125, v_light.y);
   vec3 c = t.rgb * f;
   float g = 1.0 - dot(c, vec3(0.299, 0.587, 0.114));
   c = mix(c, vec3(g), u.params.y);
   o_color = vec4(c, t.a);
}
