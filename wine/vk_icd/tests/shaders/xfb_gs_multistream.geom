#version 450
layout(points) in;
layout(triangle_strip, max_vertices = 9) out;

layout(location = 0) in uint v_id[];

layout(stream = 0, location = 1, xfb_buffer = 0, xfb_offset = 0, xfb_stride = 16) out vec4 out_s0;

layout(stream = 1, xfb_buffer = 1, xfb_stride = 32) out gl_PerVertex {
    layout(xfb_offset = 0) vec4 gl_Position;
};
layout(stream = 1, location = 0, xfb_buffer = 1, xfb_offset = 16, xfb_stride = 32) out vec4 out_col1;

void main() {
    float id = float(v_id[0]);

    /* Stream 0: emit 2 triangles (6 vertices) -> XFB buffer 0 only (not rasterized). */
    for (int t = 0; t < 2; t++) {
        for (int v = 0; v < 3; v++) {
            out_s0 = vec4(id, float(t), float(v), 10.0 + float(t * 3 + v));
            EmitStreamVertex(0);
        }
        EndStreamPrimitive(0);
    }

    /* Stream 1: emit 1 fullscreen triangle (3 vertices) -> XFB buffer 1 AND rasterized via rasterizationStream=1. */
    vec2 tri[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
    vec4 teal = vec4(64.0 / 255.0, 192.0 / 255.0, 128.0 / 255.0, 1.0);
    for (int v = 0; v < 3; v++) {
        gl_Position = vec4(tri[v], 0.5, 1.0);
        out_col1    = teal;
        EmitStreamVertex(1);
    }
    EndStreamPrimitive(1);
}
