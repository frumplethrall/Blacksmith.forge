#include <metal_stdlib>
using namespace metal;

constant uint kKey    [[function_constant(0)]];
constant uint kSalt   [[function_constant(1)]];
constant uint kRounds [[function_constant(2)]];

kernel void cs_pso_var(device float4 *o [[buffer(0)]],
                       uint i [[thread_position_in_grid]]) {
    float4 v = float4(float(i), float(i + kKey + 1u), float(i ^ (kKey * 7u + kSalt)), 1.0f);
    for (uint r = 0u; r < 24u; r++) {
        if (r < kRounds) {
            float a = 1.01f + float((kKey + r) % 13u) * 0.03f;
            float b = 0.09f * float(r + 1u);
            float c = 0.71f + float(r % 5u) * 0.07f;
            v = sin(v * a + b) + cos(v.yzwx * c);
        }
    }
    o[i] = v;
}

struct PsoVOut {
    float4 pos [[position]];
    float4 col;
};

vertex PsoVOut vs_pso_var(uint vid [[vertex_id]]) {
    PsoVOut o;
    o.pos = float4(float(vid & 1u), float(vid >> 1u), 0.0f, 1.0f);
    o.col = float4(0.05f * float(kKey + 1u), 0.11f * float(kSalt % 7u + 1u), 0.3f, 1.0f);
    return o;
}

static inline float4 pso_frag_rounds(float4 v) {
    for (uint r = 0u; r < 24u; r++) {
        if (r < kRounds) {
            float a = 0.93f + float((kKey + r) % 11u) * 0.02f;
            float b = 0.07f * float(r + 1u);
            float c = 0.67f + float(r % 4u) * 0.09f;
            v = sin(v * a + b) + cos(v.wzyx * c);
        }
    }
    return v;
}

fragment float4 fs_pso_plain(PsoVOut in [[stage_in]]) {
    return pso_frag_rounds(in.col);
}

fragment float4 fs_pso_tex(PsoVOut in [[stage_in]],
                           texture2d<float> tx [[texture(0)]]) {
    return pso_frag_rounds(in.col + tx.read(uint2(0u, 0u)));
}

vertex float4 vs_wm(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    return float4(p[vid], 0.0f, 1.0f);
}

fragment float4 fs_wm() {
    return float4(1.0f, 1.0f, 1.0f, 1.0f);
}

vertex float4 vs_lru(uint vid [[vertex_id]]) {
    (void)vid;
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
}

fragment float4 fs_lru() {
    return float4(1.0f, 0.0f, 0.0f, 1.0f);
}
