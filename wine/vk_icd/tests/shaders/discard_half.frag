#version 450
layout(location = 0) out vec4 outColor;
void main() {
    if (gl_FragCoord.x < 4.0) discard;
    outColor = vec4(0.0, 1.0, 0.0, 1.0);
}
