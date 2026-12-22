#version 450
/* screen.vert: one triangle over the view, for mv.frag. */
layout(set = 0, binding = 0, std140) uniform Block
{
   mat4 reproj;
   vec4 ndc;         /* uv to clip space: scale xy, offset zw */
   vec4 uvrect;      /* uv to the depth image: scale xy, offset zw */
   vec4 size;        /* the view in pixels */
} u;

layout(location = 0) out vec2 v_uv;

void main()
{
   vec2 uv = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
   v_uv = uv;
   gl_Position = vec4(uv * u.ndc.xy + u.ndc.zw, 0.0, 1.0);
}
