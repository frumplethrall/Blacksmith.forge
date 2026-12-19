#version 450
layout(push_constant) uniform PC { ivec4 color; } pc;
layout(location = 0) out ivec4 out_col;
void main() {
    out_col = pc.color;
}
