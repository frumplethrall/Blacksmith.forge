#version 450
layout(push_constant) uniform PC { vec4 color; } pc;
layout(location = 0) out vec4 out_col;
void main() {
    out_col = pc.color;
}
