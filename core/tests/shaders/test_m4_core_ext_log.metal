#include <metal_stdlib>
#include <metal_logging>
using namespace metal;

constant uint kMul    [[function_constant(0)]];
constant bool kInvert [[function_constant(1)]];

kernel void spec_cs(device uint *out_buf [[buffer(0)]], uint tid [[thread_position_in_grid]]) {
    if (tid < 16u) {
        uint v = (tid + 1u) * kMul;
        out_buf[tid] = kInvert ? (1000u - v) : v;
    }
    if (tid == 0u && kMul == 3u && !kInvert) {
        os_log_default.log("bs_shot82_val=%u", 42u);
    }
}

struct SpecVOut {
    float4 pos [[position]];
};

vertex SpecVOut spec_vs(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    SpecVOut o;
    o.pos = float4(p[vid], 0.0f, 1.0f);
    return o;
}

fragment float4 spec_fs() {
    return kInvert ? float4(1.0f, 0.0f, 1.0f, 1.0f) : float4(0.0f, 1.0f, 0.0f, 1.0f);
}
