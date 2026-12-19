#version 450
layout(push_constant) uniform PC { uvec4 color; } pc;
layout(location = 0) out uvec4 out_col;
void main() {
    out_col = pc.color;
}
