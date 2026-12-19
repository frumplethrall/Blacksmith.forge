#version 460
#extension GL_EXT_ray_tracing : require
#extension GL_EXT_ray_tracing_position_fetch : require
layout(location = 0) rayPayloadInEXT vec4 payload[6];
void main() {
    for (int i = 0; i < 3; i++) payload[3 + i] = vec4(gl_HitTriangleVertexPositionsEXT[i], 2.0);
}
