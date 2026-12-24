#version 450
/* encode.frag: the frame as HDR10. What the renderers drew is the picture
 * as the software renderer's palette has it, white at 1 and what glows
 * above that; here it becomes light, in the frontend's primaries, rolled
 * off toward the display's peak, and that ST.2084 (PQ) code values:
 * VID_EncodeHDR10's steps.  Light added to a surface ends at white, as it
 * does in 8 bits: only where alpha is above 1 did something glow. */
layout(set = 0, binding = 0, std140) uniform Block
{
   mat4 grade;       /* xyz: what red, green and blue light are there;
                      * w: paper white in nits, the roll-off's knee, its range */
   vec4 ndc;
   vec4 uvrect;
   vec4 size;
} u;
layout(set = 1, binding = 0) uniform sampler2D u_scene;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main()
{
   vec4 s = texelFetch(u_scene, ivec2(gl_FragCoord.xy), 0);
   vec3 c = pow(clamp(s.rgb, vec3(0.0), vec3(s.a > 1.00390625 ? 100.0 : 1.0)), vec3(2.4)) * u.grade[0].w;
   vec3 l = u.grade[0].xyz * c.r + u.grade[1].xyz * c.g + u.grade[2].xyz * c.b;
   vec3 over = max(l - vec3(u.grade[1].w), vec3(0.0));
   l = max(min(l, vec3(u.grade[1].w)) + u.grade[2].w * (vec3(1.0) - exp(-over / u.grade[2].w)), vec3(0.0));
   vec3 y = pow(min(l / 10000.0, vec3(1.0)), vec3(0.1593017578125));
   o_color = vec4(pow((vec3(0.8359375) + 18.8515625 * y) / (vec3(1.0) + 18.6875 * y), vec3(78.84375)), 1.0);
}
