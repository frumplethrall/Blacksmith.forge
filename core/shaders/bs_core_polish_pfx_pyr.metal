/*
 * Blacksmith/core/shaders/bs_core_polish_pfx_pyr.metal
 * Core Lane 5 (core_polish): build-time AOT automatic takeover kernels
 * (SPD multi-mip bloom downsample, separable blur, and SPD box reduction).
 */
#include <metal_stdlib>
using namespace metal;

struct PyrDownParams {
    uint src_w, src_h, mip_count, pad0;
    uint mw[4];
    uint mh[4];
    uint mw4, mh4, mw5, mh5;
};

/* 1-Dispatch SPD Multi-Mip Downsample: reads mip0 (src_tex) and emits mips 1..5 in TG SRAM. */
kernel void pfx_pyr_spd_down(
    texture2d<float, access::sample> src_tex [[texture(0)]],
    texture2d<float, access::write>  mip1    [[texture(1)]],
    texture2d<float, access::write>  mip2    [[texture(2)]],
    texture2d<float, access::write>  mip3    [[texture(3)]],
    texture2d<float, access::write>  mip4    [[texture(4)]],
    texture2d<float, access::write>  mip5    [[texture(5)]],
    constant PyrDownParams          &p       [[buffer(0)]],
    sampler                          lin_smp [[sampler(0)]],
    uint2                            gid     [[thread_position_in_grid]],
    uint2                            lid     [[thread_position_in_threadgroup]],
    uint2                            tgid    [[threadgroup_position_in_grid]]) {
    threadgroup half4 s[16][16];
    float2 inv_m1 = float2(1.0f / float(max(p.mw[0], 1u)), 1.0f / float(max(p.mh[0], 1u)));
    float2 uv = (float2(gid) + 0.5f) * inv_m1;
    float2 tx = float2(1.0f / float(max(p.src_w, 1u)), 1.0f / float(max(p.src_h, 1u)));
    /* 5-tap rotated box average matching classic game bloom downsamplers */
    float3 c  = src_tex.sample(lin_smp, uv, level(0)).rgb;
    float3 c0 = src_tex.sample(lin_smp, uv + tx * float2( 0.86f,  0.50f), level(0)).rgb;
    float3 c1 = src_tex.sample(lin_smp, uv + tx * float2(-0.50f,  0.86f), level(0)).rgb;
    float3 c2 = src_tex.sample(lin_smp, uv + tx * float2(-0.86f, -0.50f), level(0)).rgb;
    float3 c3 = src_tex.sample(lin_smp, uv + tx * float2( 0.50f, -0.86f), level(0)).rgb;
    float3 v1 = max((c + c0 + c1 + c2 + c3) * 0.2f, float3(0.0f));
    if (p.mip_count >= 2u && gid.x < p.mw[0] && gid.y < p.mh[0]) mip1.write(float4(v1, 1.0f), gid);
    s[lid.y][lid.x] = half4(half3(v1), half(1.0h));
    threadgroup_barrier(mem_flags::mem_threadgroup);

    if (p.mip_count >= 3u && lid.x < 8u && lid.y < 8u) {
        uint2 q1 = tgid * 8u + lid;
        float3 a = 0.25f * (float3(s[lid.y * 2u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u][lid.x * 2u + 1u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u + 1u].rgb));
        if (q1.x < p.mw[1] && q1.y < p.mh[1]) mip2.write(float4(a, 1.0f), q1);
        s[lid.y][lid.x] = half4(half3(a), half(1.0h));
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (p.mip_count >= 4u && lid.x < 4u && lid.y < 4u) {
        uint2 q2 = tgid * 4u + lid;
        float3 a = 0.25f * (float3(s[lid.y * 2u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u][lid.x * 2u + 1u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u + 1u].rgb));
        if (q2.x < p.mw[2] && q2.y < p.mh[2]) mip3.write(float4(a, 1.0f), q2);
        s[lid.y][lid.x] = half4(half3(a), half(1.0h));
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (p.mip_count >= 5u && lid.x < 2u && lid.y < 2u) {
        uint2 q3 = tgid * 2u + lid;
        float3 a = 0.25f * (float3(s[lid.y * 2u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u][lid.x * 2u + 1u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u + 1u].rgb));
        if (q3.x < p.mw[3] && q3.y < p.mh[3]) mip4.write(float4(a, 1.0f), q3);
        s[lid.y][lid.x] = half4(half3(a), half(1.0h));
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (p.mip_count >= 6u && lid.x == 0u && lid.y == 0u) {
        float3 a = 0.25f * (float3(s[0][0].rgb) + float3(s[0][1].rgb) +
                            float3(s[1][0].rgb) + float3(s[1][1].rgb));
        if (tgid.x < p.mw4 && tgid.y < p.mh4) mip5.write(float4(a, 1.0f), tgid);
    }
}

struct PyrBlurParams {
    uint   dst_w, dst_h, tap_count, has_accum;
    float  src_inv_w, src_inv_h, step_x, step_y;
    float  uv_min_x, uv_min_y, uv_max_x, uv_max_y;
    float  acc_inv_w, acc_inv_h, scale, pad0;
    float4 weights[4];
    float4 offsets[4];
};

kernel void pfx_pyr_sep_blur(
    texture2d<float, access::sample> src_tex   [[texture(0)]],
    texture2d<float, access::sample> accum_tex [[texture(1)]],
    texture2d<float, access::write>  dst_tex   [[texture(2)]],
    constant PyrBlurParams          &p         [[buffer(0)]],
    sampler                          lin_smp   [[sampler(0)]],
    uint2                            gid       [[thread_position_in_grid]]) {
    if (gid.x >= p.dst_w || gid.y >= p.dst_h) return;
    float2 uv = (float2(gid) + 0.5f) * float2(p.src_inv_w, p.src_inv_h);
    float2 st = float2(p.step_x * p.src_inv_w, p.step_y * p.src_inv_h);
    float2 uv_lo = float2(p.uv_min_x, p.uv_min_y);
    float2 uv_hi = float2(p.uv_max_x, p.uv_max_y);
    float3 sum = float3(0.0f);
    uint n = min(p.tap_count, 16u);
    for (uint i = 0u; i < n; i++) {
        float w = p.weights[i >> 2u][i & 3u];
        float o = p.offsets[i >> 2u][i & 3u];
        float2 suv = clamp(uv + st * o, uv_lo, uv_hi);
        sum += src_tex.sample(lin_smp, suv, level(0)).rgb * w;
    }
    float3 res = sum * p.scale;
    if (p.has_accum != 0u) {
        float2 auv = (float2(gid) + 0.5f) * float2(p.acc_inv_w, p.acc_inv_h);
        res += accum_tex.sample(lin_smp, auv, level(0)).rgb;
    }
    dst_tex.write(float4(max(res, float3(0.0f)), 1.0f), gid);
}

struct PyrReduceParams {
    uint src_w, src_h, dst_w, dst_h;
};

/* 1-Dispatch SPD Box Reduction: reduces arbitrary src_w x src_h -> dst_w x dst_h in 1 TG per dst texel. */
kernel void pfx_pyr_spd_reduce(
    texture2d<float, access::read>  src_tex [[texture(0)]],
    texture2d<float, access::write> dst_tex [[texture(1)]],
    constant PyrReduceParams       &p       [[buffer(0)]],
    uint2                           lid     [[thread_position_in_threadgroup]],
    uint2                           tgid    [[threadgroup_position_in_grid]]) {
    threadgroup float4 s[256];
    if (tgid.x >= p.dst_w || tgid.y >= p.dst_h) return;
    uint x0 = (tgid.x * p.src_w) / p.dst_w;
    uint x1 = max(((tgid.x + 1u) * p.src_w) / p.dst_w, x0 + 1u);
    uint y0 = (tgid.y * p.src_h) / p.dst_h;
    uint y1 = max(((tgid.y + 1u) * p.src_h) / p.dst_h, y0 + 1u);
    x1 = min(x1, p.src_w);
    y1 = min(y1, p.src_h);
    float4 acc = float4(0.0f);
    for (uint y = y0 + lid.y; y < y1; y += 16u) {
        for (uint x = x0 + lid.x; x < x1; x += 16u) {
            acc += src_tex.read(uint2(x, y));
        }
    }
    uint flat = lid.y * 16u + lid.x;
    s[flat] = acc;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint stride = 128u; stride > 0u; stride >>= 1u) {
        if (flat < stride) s[flat] += s[flat + stride];
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
    if (flat == 0u) {
        float tot = float(max((x1 - x0) * (y1 - y0), 1u));
        dst_tex.write(s[0] / tot, tgid);
    }
}
