/*
 * Blacksmith/core/shaders/bs_core_display_flip.metal
 * Core Lane 6 (core_display): build-time AOT opaque-alpha IOSurface present copy kernels.
 */
#include <metal_stdlib>
using namespace metal;

static inline float3 bs_lin_to_srgb(float3 v) {
    float3 c  = clamp(v, 0.0f, 1.0f);
    float3 lo = c * 12.92f;
    float3 hi = 1.055f * pow(max(c, float3(0.0031308f)), float3(1.0f / 2.4f)) - 0.055f;
    return select(lo, hi, c > 0.0031308f);
}

kernel void bs_pres_opaque_copy(texture2d<float, access::read>  src [[texture(0)]],
                                texture2d<float, access::write> dst [[texture(1)]],
                                uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= dst.get_width() || gid.y >= dst.get_height()) return;
    float4 c = src.read(gid);
    dst.write(float4(c.rgb, 1.0f), gid);
}

kernel void bs_pres_opaque_copy_srgb(texture2d<float, access::read>  src [[texture(0)]],
                                     texture2d<float, access::write> dst [[texture(1)]],
                                     uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= dst.get_width() || gid.y >= dst.get_height()) return;
    float4 c = src.read(gid);
    dst.write(float4(bs_lin_to_srgb(c.rgb), 1.0f), gid);
}
