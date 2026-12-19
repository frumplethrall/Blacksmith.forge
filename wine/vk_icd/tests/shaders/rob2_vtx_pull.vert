#version 450
layout(location = 0) in vec4 in_col;
layout(location = 0) out vec4 v_col;

void main() {
    vec2 pos[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
    int idx = gl_VertexIndex % 3;
    gl_Position = vec4(pos[idx], 0.5, 1.0);
    v_col = in_col;
}
