#version 450
/* mv.frag: motion vectors for the frontend's temporal upscaler, from the
 * depth the frame left and the two frames' view matrices: where the
 * surface at this pixel was a frame ago, in pixels, that minus this (the
 * way parallel-dc's motion pass and the upscalers have it). */
layout(set = 0, binding = 0, std140) uniform Block
{
   mat4 reproj;
   vec4 ndc;
   vec4 uvrect;
   vec4 size;
} u;
layout(set = 1, binding = 0) uniform sampler2D u_depth;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_mv;

void main()
{
   float d = texture(u_depth, v_uv * u.uvrect.xy + u.uvrect.zw).r;
   vec2 now = v_uv * u.ndc.xy + u.ndc.zw;
   vec4 was = u.reproj * vec4(now, d, 1.0);
   vec2 prev = was.xy / max(was.w, 0.0001);
   o_mv = vec4((prev - now) / u.ndc.xy * u.size.xy, 0.0, 0.0);
}
