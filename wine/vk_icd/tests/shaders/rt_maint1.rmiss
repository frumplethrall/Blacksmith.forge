#version 460
#extension GL_EXT_ray_tracing : require
#extension GL_EXT_ray_cull_mask : require

layout(location = 0) rayPayloadInEXT uint payload;

void main() {
    payload = 0x2000u | uint(gl_CullMaskEXT);
}
