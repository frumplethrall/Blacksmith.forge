/*
 * Blacksmith/core/shaders/bs_core_polish_pfx_util.metal
 * Core Lane 5 (core_polish): build-time AOT utility kernels for placed-heap alias selftest.
 */
#include <metal_stdlib>
using namespace metal;

struct FillParams {
    float4 color;
    uint2  dims;
};

kernel void pfx_fill_rgba(
    texture2d<float, access::write> dst [[texture(0)]],
    constant FillParams            &p   [[buffer(0)]],
    uint2                           gid [[thread_position_in_grid]]) {
    if (gid.x < p.dims.x && gid.y < p.dims.y) dst.write(p.color, gid);
}

kernel void pfx_copy_rgba(
    texture2d<float, access::read>  src  [[texture(0)]],
    texture2d<float, access::write> dst  [[texture(1)]],
    constant uint2                 &dims [[buffer(0)]],
    uint2                           gid  [[thread_position_in_grid]]) {
    if (gid.x < dims.x && gid.y < dims.y) dst.write(src.read(gid), gid);
}
