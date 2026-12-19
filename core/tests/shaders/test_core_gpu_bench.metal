#include <metal_stdlib>
using namespace metal;

vertex float4 vs_main(uint vid [[vertex_id]], device const float2 *pos [[buffer(0)]]) {
    return float4(pos[vid], 0.0f, 1.0f);
}

fragment float4 fs_green() {
    return float4(0.0f, 1.0f, 0.0f, 1.0f);
}

fragment float4 fs_red() {
    return float4(1.0f, 0.0f, 0.0f, 1.0f);
}

kernel void cs_noop(device uint *out [[buffer(0)]], uint tid [[thread_position_in_grid]]) {
    if (tid == 0u) out[0] = 1u;
}
