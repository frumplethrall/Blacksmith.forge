#version 450
layout(location = 0) out vec4 outColor;
void main() {
    gl_FragDepth = 0.75;
    outColor = vec4(0.0, 0.0, 1.0, 1.0);
}
