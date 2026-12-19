#version 450
layout(location = 0) out uint v_id;

void main() {
    gl_Position = vec4(float(gl_VertexIndex), 0.0, 0.5, 1.0);
    v_id        = uint(gl_VertexIndex);
}
