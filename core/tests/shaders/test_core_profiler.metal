#include <metal_stdlib>
using namespace metal;

kernel void k_async_prof(device uint *out [[buffer(0)]],
                         uint id [[thread_position_in_grid]]) {
    uint acc = id;
    for (uint i = 0u; i < 64u; i++) {
        acc = acc * 1664525u + 1013904223u;
    }
    out[id] = acc;
}

kernel void k_p8(device uint *b [[buffer(0)]],
                 uint tid [[thread_position_in_grid]]) {
    b[tid] = tid;
}

struct IcbVOut {
    float4 pos [[position]];
    float4 col;
};

vertex IcbVOut vs_icb(uint vid [[vertex_id]], uint iid [[instance_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    IcbVOut o;
    o.pos = float4(p[vid % 3u], 0.0f, 1.0f);
    o.col = float4(float(iid & 255u) / 255.0f, float((iid >> 8) & 255u) / 255.0f, 0.5f, 1.0f);
    return o;
}

fragment float4 fs_icb(IcbVOut in [[stage_in]]) {
    return in.col;
}

kernel void k_fast(device uint *b [[buffer(0)]],
                   uint tid [[thread_position_in_grid]]) {
    b[tid] = tid;
}

kernel void k_heavy(device uint *b [[buffer(0)]],
                    uint tid [[thread_position_in_grid]]) {
    uint acc = tid;
    for (uint i = 0u; i < 4000u; i++) {
        acc = acc * 1664525u + 1013904223u;
    }
    b[tid & 255u] = acc;
}

vertex float4 vs_p10(uint vid [[vertex_id]]) {
    (void)vid;
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
}

fragment float4 fs_p10() {
    return float4(1.0f, 0.0f, 0.0f, 1.0f);
}

vertex float4 vs_p11(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    return float4(p[vid % 3u], 0.0f, 1.0f);
}

fragment float4 fs_p11(constant uint *u [[buffer(0)]],
                       texture3d<float> t3 [[texture(2)]],
                       sampler s [[sampler(0)]]) {
    return t3.sample(s, float3(0.5f)) + float4(float(u[0]) * 0.001f);
}
