#include <metal_stdlib>
using namespace metal;

vertex float4 vs_main(uint vid [[vertex_id]], device const float2 *pos [[buffer(0)]]) {
    return float4(pos[vid], 0.0f, 1.0f);
}

fragment float4 fs_main(constant float4 &col [[buffer(1)]]) {
    return col;
}

kernel void cs_fastmath(device const float *in_b [[buffer(0)]],
                        device float *out_b [[buffer(1)]],
                        uint tid [[thread_position_in_grid]]) {
    if (tid == 0u) {
        out_b[0] = in_b[0] * 0.0f;
    }
}

vertex float4 vs_reassoc(uint vid [[vertex_id]], device const float *val [[buffer(0)]]) {
    float c = (val[0] + 1e20f) - 1e20f;
    float2 tri[3] = { float2(-1.0f, -1.0f), float2(3.0f * c, -1.0f), float2(-1.0f, 3.0f) };
    return float4(tri[vid], 0.0f, 1.0f);
}

fragment float4 fs_reassoc() {
    return float4(0.0f, 1.0f, 0.0f, 1.0f);
}

kernel void k_noop(device uint *out [[buffer(0)]], uint id [[thread_position_in_grid]]) {
    if (id == 0u) {
        out[0] = 42u;
    }
}

kernel void k_write(device uint *dst [[buffer(0)]], uint id [[thread_position_in_grid]]) {
    if (id == 0u) {
        dst[0] = 100u;
    }
}

kernel void k_add(device const uint *src [[buffer(0)]],
                  device uint *dst [[buffer(1)]],
                  uint id [[thread_position_in_grid]]) {
    if (id == 0u) {
        dst[0] = src[0] + 23u;
    }
}

struct ParVOut {
    float4 pos [[position]];
    float4 col;
};

vertex ParVOut vs_order(uint vid [[vertex_id]], uint iid [[instance_id]]) {
    float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? 3.0f : -1.0f);
    ParVOut o;
    o.pos = float4(p, 0.5f, 1.0f);
    o.col = (iid == 0u) ? float4(1.0f, 0.0f, 0.0f, 1.0f)
          : (iid == 1u) ? float4(0.0f, 1.0f, 0.0f, 1.0f)
                        : float4(0.0f, 0.0f, 1.0f, 1.0f);
    return o;
}

vertex ParVOut vs_drawid(uint vid [[vertex_id]], constant uint &spvDrawIndex [[buffer(7)]]) {
    float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? 3.0f : -1.0f);
    ParVOut o;
    o.pos = float4(p, 0.5f, 1.0f);
    o.col = float4(float(spvDrawIndex * 30u) / 255.0f, 1.0f, 0.0f, 1.0f);
    return o;
}

fragment float4 fs_col(ParVOut in [[stage_in]]) {
    return in.col;
}

vertex float4 vs40(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    return float4(p[vid % 3u], 0.5f, 1.0f);
}

fragment float4 fs40() {
    return float4(0.25f, 0.5f, 0.75f, 1.0f);
}

vertex float4 vs44(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    return float4(p[vid % 3u], 0.5f, 1.0f);
}

fragment float4 fs44(constant float4 &col [[buffer(0)]]) {
    return col;
}

kernel void k_indep(device uint *out_buf [[buffer(0)]], uint id [[thread_position_in_grid]]) {
    if (id == 0u) {
        out_buf[0] = 0xCAFEBABEu;
    }
}

kernel void k_sample(texture2d<float> rt [[texture(0)]],
                     device uint *out_buf [[buffer(0)]],
                     uint id [[thread_position_in_grid]]) {
    if (id == 0u) {
        float4 c = rt.read(uint2(8u, 8u));
        uint r = (uint)(c.r * 255.0f + 0.5f);
        uint g = (uint)(c.g * 255.0f + 0.5f);
        uint b = (uint)(c.b * 255.0f + 0.5f);
        uint a = (uint)(c.a * 255.0f + 0.5f);
        out_buf[0] = r | (g << 8) | (b << 16) | (a << 24);
    }
}

kernel void k47(device uint *out_buf [[buffer(0)]], uint lid [[thread_position_in_threadgroup]]) {
    if (lid == 63u) {
        out_buf[0] = 0x47474747u;
    }
}
