#version 450
layout(location = 0) in vec4 in_pos;
layout(location = 1) in vec4 in_col;

out gl_PerVertex {
    layout(xfb_buffer = 0, xfb_offset = 0, xfb_stride = 32) vec4 gl_Position;
};
layout(location = 0, xfb_buffer = 0, xfb_offset = 16, xfb_stride = 32) out vec4 out_col;
layout(location = 1, xfb_buffer = 1, xfb_offset = 0,  xfb_stride = 16) out uvec2 out_meta;
layout(location = 2, xfb_buffer = 1, xfb_offset = 8,  xfb_stride = 16) out float out_tag;

void main() {
    gl_Position = in_pos;
    out_col     = in_col;
    out_meta    = uvec2(uint(gl_VertexIndex) + 100u, uint(gl_InstanceIndex) + 200u);
    out_tag     = float(gl_VertexIndex) * 2.5 + 1.0;
}
