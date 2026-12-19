#version 450
layout(location = 0) in vec4 v_col;
layout(location = 1) flat in uvec2 v_meta;
layout(location = 2) flat in float v_tag;
layout(location = 0) out vec4 out_col;

void main() {
    float z = (float(v_meta.x ^ v_meta.y) + v_tag) * 0.0;
    out_col = vec4(v_col.rgb + vec3(z), 1.0);
}
