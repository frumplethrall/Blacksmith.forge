#include <metal_stdlib>
using namespace metal;

kernel void cs_burn(device uint *out_buf [[buffer(0)]],
                    constant uint &iters [[buffer(1)]],
                    uint tid [[thread_position_in_grid]]) {
    uint acc = tid ^ 0x9E3779B9u;
    for (uint i = 0u; i < iters; i++) {
        acc = acc * 1664525u + 1013904223u;
    }
    out_buf[tid] = acc;
}

kernel void cs_stamp(device uint *out_buf [[buffer(0)]],
                     uint tid [[thread_position_in_grid]]) {
    out_buf[tid] = 0xC0DEC0DEu + tid;
}

vertex float4 vs_tri(uint vid [[vertex_id]]) {
    float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? 3.0f : -1.0f);
    return float4(p, 0.0f, 1.0f);
}

fragment float4 fs_mag() {
    return float4(1.0f, 0.0f, 1.0f, 1.0f);
}
