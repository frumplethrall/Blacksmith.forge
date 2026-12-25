/*
 * Blacksmith/core/shaders/bs_core_polish_pfx_lane2.metal
 * Core Lane 5 (core_polish): build-time AOT Lane 2 multi-scale pyramid kernels
 * (SPD Bloom, SMAA 1x Edge/Blend, and Motion Blur TileMax/NeighborMax/Gather + TBDR VS/FS).
 */
#include <metal_stdlib>
using namespace metal;

struct BloomSpdParams {
    uint  src_w, src_h, in_space, mip_count;
    float threshold, soft_knee, pad0, pad1;
    uint  mw[4];
    uint  mh[4];
    uint  mw4, mh4, pad2, pad3;
};

struct BloomUpParams {
    uint  dst_w, dst_h, src_w, src_h;
    float inv_dst_w, inv_dst_h, scatter, pad0;
};

static inline float pfx_l2_srgb1(float x) {
    x = max(x, 0.0f);
    return (x <= 0.04045f) ? (x / 12.92f) : pow((x + 0.055f) / 1.055f, 2.4f);
}

static inline float3 pfx_l2_prefilter(float3 c, float thresh, float knee) {
    c = max(c, float3(0.0f));
    float br = max(c.r, max(c.g, c.b));
    float k = max(thresh * knee, 1e-4f);
    float soft = clamp(br - thresh + k, 0.0f, 2.0f * k);
    soft = (soft * soft) / (4.0f * k);
    float contrib = max(soft, br - thresh) / max(br, 1e-4f);
    return c * max(contrib, 0.0f);
}

static inline float pfx_karis_w(float3 c) {
    float l = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
    return 1.0f / (1.0f + max(l, 0.0f));
}

/* 1-Dispatch SPD Multi-Mip Downsample: generates up to 5 mips in TG SRAM. */
static inline float pfx_l2_pq_eotf1(float pq) {
    float p   = pow(saturate(pq), 1.0f / 78.84375f);
    float num = max(p - 0.8359375f, 0.0f);
    float den = max(18.8515625f - 18.6875f * p, 1e-6f);
    return pow(num / den, 1.0f / 0.1593017578125f) * (10000.0f / 203.0f);
}

static inline float3 pfx_l2_pq_to_ext_srgb(float3 pq) {
    float3 r2020 = float3(pfx_l2_pq_eotf1(pq.r), pfx_l2_pq_eotf1(pq.g), pfx_l2_pq_eotf1(pq.b));
    return float3(
         1.6604910f * r2020.r - 0.5876411f * r2020.g - 0.0728499f * r2020.b,
        -0.1245505f * r2020.r + 1.1328999f * r2020.g - 0.0083494f * r2020.b,
        -0.0181508f * r2020.r - 0.1005789f * r2020.g + 1.1187297f * r2020.b);
}

kernel void pfx_bloom_spd_down(
    texture2d<float, access::read>  src_tex [[texture(0)]],
    texture2d<float, access::write> mip0    [[texture(1)]],
    texture2d<float, access::write> mip1    [[texture(2)]],
    texture2d<float, access::write> mip2    [[texture(3)]],
    texture2d<float, access::write> mip3    [[texture(4)]],
    texture2d<float, access::write> mip4    [[texture(5)]],
    constant BloomSpdParams        &p       [[buffer(0)]],
    uint2                           gid     [[thread_position_in_grid]],
    uint2                           lid     [[thread_position_in_threadgroup]],
    uint2                           tgid    [[threadgroup_position_in_grid]]) {
    threadgroup half4 s[16][16];
    uint2 sdim = uint2(p.src_w, p.src_h);
    uint2 b0 = gid * 2u;
    float3 c00 = src_tex.read(min(b0 + uint2(0u, 0u), sdim - 1u)).rgb;
    float3 c10 = src_tex.read(min(b0 + uint2(1u, 0u), sdim - 1u)).rgb;
    float3 c01 = src_tex.read(min(b0 + uint2(0u, 1u), sdim - 1u)).rgb;
    float3 c11 = src_tex.read(min(b0 + uint2(1u, 1u), sdim - 1u)).rgb;
    if (p.in_space == 2u) {
        c00 = float3(pfx_l2_srgb1(c00.r), pfx_l2_srgb1(c00.g), pfx_l2_srgb1(c00.b));
        c10 = float3(pfx_l2_srgb1(c10.r), pfx_l2_srgb1(c10.g), pfx_l2_srgb1(c10.b));
        c01 = float3(pfx_l2_srgb1(c01.r), pfx_l2_srgb1(c01.g), pfx_l2_srgb1(c01.b));
        c11 = float3(pfx_l2_srgb1(c11.r), pfx_l2_srgb1(c11.g), pfx_l2_srgb1(c11.b));
    } else if (p.in_space == 3u) {
        c00 = pfx_l2_pq_to_ext_srgb(c00);
        c10 = pfx_l2_pq_to_ext_srgb(c10);
        c01 = pfx_l2_pq_to_ext_srgb(c01);
        c11 = pfx_l2_pq_to_ext_srgb(c11);
    }
    c00 = pfx_l2_prefilter(c00, p.threshold, p.soft_knee);
    c10 = pfx_l2_prefilter(c10, p.threshold, p.soft_knee);
    c01 = pfx_l2_prefilter(c01, p.threshold, p.soft_knee);
    c11 = pfx_l2_prefilter(c11, p.threshold, p.soft_knee);
    float w00 = pfx_karis_w(c00), w10 = pfx_karis_w(c10);
    float w01 = pfx_karis_w(c01), w11 = pfx_karis_w(c11);
    float3 v0 = (c00 * w00 + c10 * w10 + c01 * w01 + c11 * w11) / max(w00 + w10 + w01 + w11, 1e-4f);
    if (gid.x < p.mw[0] && gid.y < p.mh[0]) mip0.write(float4(v0, 1.0f), gid);
    s[lid.y][lid.x] = half4(half3(v0), half(1.0h));
    threadgroup_barrier(mem_flags::mem_threadgroup);

    if (p.mip_count >= 2u && lid.x < 8u && lid.y < 8u) {
        uint2 q1 = tgid * 8u + lid;
        float3 a = 0.25f * (float3(s[lid.y * 2u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u][lid.x * 2u + 1u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u + 1u].rgb));
        if (q1.x < p.mw[1] && q1.y < p.mh[1]) mip1.write(float4(a, 1.0f), q1);
        s[lid.y][lid.x] = half4(half3(a), half(1.0h));
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (p.mip_count >= 3u && lid.x < 4u && lid.y < 4u) {
        uint2 q2 = tgid * 4u + lid;
        float3 a = 0.25f * (float3(s[lid.y * 2u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u][lid.x * 2u + 1u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u + 1u].rgb));
        if (q2.x < p.mw[2] && q2.y < p.mh[2]) mip2.write(float4(a, 1.0f), q2);
        s[lid.y][lid.x] = half4(half3(a), half(1.0h));
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (p.mip_count >= 4u && lid.x < 2u && lid.y < 2u) {
        uint2 q3 = tgid * 2u + lid;
        float3 a = 0.25f * (float3(s[lid.y * 2u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u][lid.x * 2u + 1u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u].rgb) +
                            float3(s[lid.y * 2u + 1u][lid.x * 2u + 1u].rgb));
        if (q3.x < p.mw[3] && q3.y < p.mh[3]) mip3.write(float4(a, 1.0f), q3);
        s[lid.y][lid.x] = half4(half3(a), half(1.0h));
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (p.mip_count >= 5u && lid.x == 0u && lid.y == 0u) {
        float3 a = 0.25f * (float3(s[0][0].rgb) + float3(s[0][1].rgb) +
                            float3(s[1][0].rgb) + float3(s[1][1].rgb));
        if (tgid.x < p.mw4 && tgid.y < p.mh4) mip4.write(float4(a, 1.0f), tgid);
    }
}

/* 9-Tap Bilinear Tent Upsample blended in-place (zero extra ping-pong buffer) */
kernel void pfx_bloom_tent_up(
    texture2d<float, access::sample>     src_mip [[texture(0)]],
    texture2d<float, access::read_write> dst_mip [[texture(1)]],
    constant BloomUpParams              &p       [[buffer(0)]],
    sampler                              lin_smp [[sampler(0)]],
    uint2                                gid     [[thread_position_in_grid]]) {
    if (gid.x >= p.dst_w || gid.y >= p.dst_h) return;
    float2 uv = (float2(gid) + 0.5f) * float2(p.inv_dst_w, p.inv_dst_h);
    float2 d  = float2(1.0f / max(float(p.src_w), 1.0f), 1.0f / max(float(p.src_h), 1.0f));
    float3 tent =
        (src_mip.sample(lin_smp, uv + float2(-d.x, -d.y)).rgb +
         src_mip.sample(lin_smp, uv + float2( d.x, -d.y)).rgb +
         src_mip.sample(lin_smp, uv + float2(-d.x,  d.y)).rgb +
         src_mip.sample(lin_smp, uv + float2( d.x,  d.y)).rgb) * (1.0f / 16.0f) +
        (src_mip.sample(lin_smp, uv + float2( 0.0f, -d.y)).rgb +
         src_mip.sample(lin_smp, uv + float2( 0.0f,  d.y)).rgb +
         src_mip.sample(lin_smp, uv + float2(-d.x,  0.0f)).rgb +
         src_mip.sample(lin_smp, uv + float2( d.x,  0.0f)).rgb) * (2.0f / 16.0f) +
        src_mip.sample(lin_smp, uv).rgb * (4.0f / 16.0f);
    float4 base = dst_mip.read(gid);
    dst_mip.write(float4(base.rgb + tent * p.scatter, 1.0f), gid);
}

/* SMAA 1x Perceptual Edge Detection + Analytical Blending Weights */
struct SmaaParams {
    uint  width, height, in_space, max_steps;
    float threshold, pad0, pad1, pad2;
};

static inline float pfx_smaa_luma(float3 c, uint in_space) {
    if (in_space == 3u) {
        c = pfx_l2_pq_to_ext_srgb(c);
        c = max(c, float3(0.0f));
        c = c / (1.0f + c);
    } else if (in_space == 0u) {
        c = max(c, float3(0.0f));
        c = c / (1.0f + c);
    }
    if (in_space != 2u) {
        c = max(c, float3(0.0f));
        c = pow(saturate(c), float3(1.0f / 2.2f));
    }
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

kernel void pfx_smaa_edge(
    texture2d<float, access::read>  src_tex [[texture(0)]],
    texture2d<float, access::write> edges   [[texture(1)]],
    constant SmaaParams            &p       [[buffer(0)]],
    uint2                           gid     [[thread_position_in_grid]]) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    int2 d = int2(int(p.width), int(p.height));
    int2 g = int2(gid);
    float L   = pfx_smaa_luma(src_tex.read(uint2(g)).rgb, p.in_space);
    float Ll  = pfx_smaa_luma(src_tex.read(uint2(clamp(g + int2(-1, 0), int2(0), d - 1))).rgb, p.in_space);
    float Lt  = pfx_smaa_luma(src_tex.read(uint2(clamp(g + int2( 0,-1), int2(0), d - 1))).rgb, p.in_space);
    float Lr  = pfx_smaa_luma(src_tex.read(uint2(clamp(g + int2( 1, 0), int2(0), d - 1))).rgb, p.in_space);
    float Lb  = pfx_smaa_luma(src_tex.read(uint2(clamp(g + int2( 0, 1), int2(0), d - 1))).rgb, p.in_space);
    float Lll = pfx_smaa_luma(src_tex.read(uint2(clamp(g + int2(-2, 0), int2(0), d - 1))).rgb, p.in_space);
    float Ltt = pfx_smaa_luma(src_tex.read(uint2(clamp(g + int2( 0,-2), int2(0), d - 1))).rgb, p.in_space);
    float dl = abs(L - Ll);
    float dt = abs(L - Lt);
    float max_d = max(max(dl, dt), max(abs(L - Lr), abs(L - Lb)));
    max_d = max(max_d, max(abs(Ll - Lll), abs(Lt - Ltt)));
    float thr = max(p.threshold, 0.02f);
    float el = (dl >= thr && dl >= 0.5f * max_d) ? 1.0f : 0.0f;
    float et = (dt >= thr && dt >= 0.5f * max_d) ? 1.0f : 0.0f;
    edges.write(float4(el, et, 0.0f, 1.0f), gid);
}

static inline float2 pfx_smaa_area(float d1, float d2, float c1, float c2) {
    float span = max(d1 + d2 + 1.0f, 1.0f);
    if (c1 < 0.5f && c2 < 0.5f) return float2(0.0f);
    float t = (d1 + 0.5f) / span;
    if (c1 > 0.5f && c2 > 0.5f) {
        float a = (t < 0.5f) ? (0.5f - t) : 0.0f;
        float b = (t >= 0.5f) ? (t - 0.5f) : 0.0f;
        return saturate(float2(a, b));
    }
    if (c1 > 0.5f) return float2(saturate(0.5f * (1.0f - t)), 0.0f);
    return float2(0.0f, saturate(0.5f * t));
}

kernel void pfx_smaa_blend(
    texture2d<float, access::read>  edges   [[texture(0)]],
    texture2d<float, access::write> weights [[texture(1)]],
    constant SmaaParams            &p       [[buffer(0)]],
    uint2                           gid     [[thread_position_in_grid]]) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    int2 dim = int2(int(p.width), int(p.height));
    int2 g = int2(gid);
    float2 e = edges.read(gid).rg;
    float4 w = float4(0.0f);
    int steps = clamp(int(p.max_steps), 4, 32);
    if (e.g > 0.5f) {
        int dl = 0, dr = 0;
        while (dl < steps && g.x - dl - 1 >= 0 && edges.read(uint2(g.x - dl - 1, g.y)).g > 0.5f) dl++;
        while (dr < steps && g.x + dr + 1 < dim.x && edges.read(uint2(g.x + dr + 1, g.y)).g > 0.5f) dr++;
        int lx = max(g.x - dl, 0);
        int rx = min(g.x + dr + 1, dim.x - 1);
        float cl_up = edges.read(uint2(lx, max(g.y - 1, 0))).r;
        float cl_dn = edges.read(uint2(lx, g.y)).r;
        float cr_up = edges.read(uint2(rx, max(g.y - 1, 0))).r;
        float cr_dn = edges.read(uint2(rx, g.y)).r;
        float2 a_top = pfx_smaa_area(float(dl), float(dr), cl_up, cr_up);
        float2 a_bot = pfx_smaa_area(float(dl), float(dr), cl_dn, cr_dn);
        w.x = max(a_top.x, a_top.y);
        w.y = max(a_bot.x, a_bot.y);
    }
    if (e.r > 0.5f) {
        int du = 0, dd = 0;
        while (du < steps && g.y - du - 1 >= 0 && edges.read(uint2(g.x, g.y - du - 1)).r > 0.5f) du++;
        while (dd < steps && g.y + dd + 1 < dim.y && edges.read(uint2(g.x, g.y + dd + 1)).r > 0.5f) dd++;
        int uy = max(g.y - du, 0);
        int dy = min(g.y + dd + 1, dim.y - 1);
        float cu_l = edges.read(uint2(max(g.x - 1, 0), uy)).g;
        float cu_r = edges.read(uint2(g.x, uy)).g;
        float cd_l = edges.read(uint2(max(g.x - 1, 0), dy)).g;
        float cd_r = edges.read(uint2(g.x, dy)).g;
        float2 a_lft = pfx_smaa_area(float(du), float(dd), cu_l, cd_l);
        float2 a_rgt = pfx_smaa_area(float(du), float(dd), cu_r, cd_r);
        w.z = max(a_lft.x, a_lft.y);
        w.w = max(a_rgt.x, a_rgt.y);
    }
    weights.write(w, gid);
}

/* Unified Motion Blur Pipeline (mode=0: Lane 2 raw vel+depth; mode=1: packed vel+depth takeover) */
struct MBlurParams {
    uint  width, height, tiles_w, tiles_h;
    float shutter, max_r, soft_z, scale_x;
    float scale_y, rev_z;
    uint  samples, mode;
    float half_bias, speed_scale, step_scale, pad0;
    float uv_min_x, uv_min_y, uv_max_x, uv_max_y;
};

static inline float2 mb_decode_mv(float2 enc, float half_bias) {
    float2 v = (enc - float2(half_bias)) * 2.0f;
    return float2((v.x * v.x) * (v.x > 0.0f ? 1.0f : -1.0f),
                  (v.y * v.y) * (v.y > 0.0f ? 1.0f : -1.0f));
}

kernel void pfx_mblur_tilemax(
    texture2d<float, access::read>  vel_tx  [[texture(0)]],
    texture2d<float, access::write> tilemax [[texture(1)]],
    constant MBlurParams           &p       [[buffer(0)]],
    uint2                           lid     [[thread_position_in_threadgroup]],
    uint2                           tgid    [[threadgroup_position_in_grid]],
    uint                            simd_id [[simdgroup_index_in_threadgroup]],
    uint                            lane_id [[thread_index_in_simdgroup]],
    uint                            simd_per_tg [[simdgroups_per_threadgroup]]) {
    if (tgid.x >= p.tiles_w || tgid.y >= p.tiles_h) return;
    uint x0 = (p.mode == 0u) ? (tgid.x * 16u) : ((tgid.x * p.width) / p.tiles_w);
    uint x1 = (p.mode == 0u) ? min(x0 + 16u, p.width) : (((tgid.x + 1u) * p.width) / p.tiles_w);
    uint y0 = (p.mode == 0u) ? (tgid.y * 16u) : ((tgid.y * p.height) / p.tiles_h);
    uint y1 = (p.mode == 0u) ? min(y0 + 16u, p.height) : (((tgid.y + 1u) * p.height) / p.tiles_h);
    if (x1 <= x0) x1 = min(x0 + 1u, p.width);
    if (y1 <= y0) y1 = min(y0 + 1u, p.height);
    float4 best = float4(0.0f);
    float  best_k = -1.0f;
    if (p.mode != 0u) {
        float4 r0 = vel_tx.read(uint2(x0, y0), 0);
        if (isfinite(r0.z)) {
            best   = float4(isfinite(r0.x) ? r0.x : 0.0f,
                            isfinite(r0.y) ? r0.y : 0.0f,
                            r0.z, 0.0f);
            best_k = r0.z;
        }
    }
    for (uint y = y0 + lid.y; y < y1; y += 16u) {
        for (uint x = x0 + lid.x; x < x1; x += 16u) {
            float4 raw = vel_tx.read(uint2(x, y), 0);
            if (p.mode == 0u) {
                float2 v = raw.xy * float2(p.scale_x, p.scale_y) * p.shutter;
                float l2 = dot(v, v);
                if (isfinite(l2) && l2 > best_k) {
                    best_k = l2;
                    best = float4(v, l2, 1.0f);
                }
            } else {
                if (isfinite(raw.z) && raw.z > best_k) {
                    best_k = raw.z;
                    best = float4(isfinite(raw.x) ? raw.x : 0.0f,
                                  isfinite(raw.y) ? raw.y : 0.0f,
                                  raw.z, 0.0f);
                }
            }
        }
    }
    float sm = simd_max(best_k);
    simd_vote::vote_t bm = simd_vote::vote_t(simd_ballot(best_k == sm));
    uint  wl = (bm != 0u) ? uint(ctz(bm)) : 0u;
    float4 sb = float4(simd_shuffle(best.x, wl), simd_shuffle(best.y, wl),
                       simd_shuffle(best.z, wl), simd_shuffle(best_k, wl));
    threadgroup float4 s_warp[32];
    if (lane_id == 0u && simd_id < 32u) s_warp[simd_id] = sb;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lid.x == 0u && lid.y == 0u) {
        uint nw = min(max(simd_per_tg, 1u), 32u);
        float4 fin = s_warp[0];
        for (uint w = 1u; w < nw; w++) {
            if (s_warp[w].w > fin.w) fin = s_warp[w];
        }
        if (p.mode == 0u) {
            float l = sqrt(max(fin.w, 0.0f));
            float2 v = fin.xy;
            if (l > p.max_r) v *= (p.max_r / l);
            tilemax.write(float4(v, min(l, p.max_r), 1.0f), tgid);
        } else {
            tilemax.write(float4(fin.xyz, 0.0f), tgid);
        }
    }
}

kernel void pfx_mblur_neighbormax(
    texture2d<float, access::read>  tilemax [[texture(0)]],
    texture2d<float, access::write> nmax    [[texture(1)]],
    constant MBlurParams           &p       [[buffer(0)]],
    uint2                           gid     [[thread_position_in_grid]]) {
    if (gid.x >= p.tiles_w || gid.y >= p.tiles_h) return;
    int2 lim = int2(int(p.tiles_w) - 1, int(p.tiles_h) - 1);
    int2 g   = int2(gid);
    if (p.mode == 0u) {
        float2 best = float2(0.0f);
        float best_l2 = 0.0f;
        for (int oy = -1; oy <= 1; oy++) {
            for (int ox = -1; ox <= 1; ox++) {
                float2 v = tilemax.read(uint2(clamp(g + int2(ox, oy), int2(0), lim)), 0).xy;
                float l2 = dot(v, v);
                if (l2 > best_l2) {
                    best_l2 = l2;
                    best = v;
                }
            }
        }
        nmax.write(float4(best, sqrt(best_l2), 1.0f), gid);
    } else {
        float3 maxVel = tilemax.read(uint2(g), 0).xyz;
        const int2 card[4] = { int2(0, -1), int2(-1, 0), int2(1, 0), int2(0, 1) };
        for (uint i = 0u; i < 4u; i++) {
            float3 v = tilemax.read(uint2(clamp(g + card[i], int2(0), lim)), 0).xyz;
            if (v.z > maxVel.z) maxVel = v;
        }
        const int2 diag[4] = { int2(-1, -1), int2(1, -1), int2(-1, 1), int2(1, 1) };
        for (uint i = 0u; i < 4u; i++) {
            float3 v = tilemax.read(uint2(clamp(g + diag[i], int2(0), lim)), 0).xyz;
            if (v.z > maxVel.z) {
                float2 dv = mb_decode_mv(v.xy, p.half_bias);
                if (dot(dv, float2(diag[i])) > 0.0f) maxVel = v;
            }
        }
        nmax.write(float4(maxVel, 0.0f), gid);
    }
}

static inline half4 mb_gather_packed_pixel(
    float2                           frag_xy,
    float2                           uv,
    texture2d<float, access::sample> color_tex,
    texture2d<float, access::sample> enc_tex,
    texture2d<float, access::sample> neigh_tex,
    sampler                          lin_smp,
    constant MBlurParams            &p) {
    float2 uv_lo = float2(p.uv_min_x, p.uv_min_y);
    float2 uv_hi = float2(p.uv_max_x, p.uv_max_y);
    float2 m2 = fmod(frag_xy, float2(2.0f));
    float  j2 = (-0.25f + 0.5f * m2.x) * (-1.0f + 2.0f * m2.y);
    float2 ti = float2(1.0f / float(max(p.tiles_w, 1u)), 1.0f / float(max(p.tiles_h, 1u)));
    float  rn = fract(29156.4765625f * sin(dot(uv, float2(34.4830017f, 89.6370010f)))) - 0.5f;
    float2 jit = (abs(fract(frag_xy * ti) - float2(0.5f)) * 2.0f) *
                 select(float2(0.0f, 1.0f), float2(1.0f, 0.0f), bool2(j2 < 0.0f)) * rn * ti;
    float4 n_raw = neigh_tex.sample(lin_smp, uv + jit, level(0.0f));
    float2 v_tile = mb_decode_mv(n_raw.xy, p.half_bias);
    half4  c0 = half4(color_tex.sample(lin_smp, fast::clamp(uv, uv_lo, uv_hi), level(0.0f)));
    if (dot(v_tile, v_tile) < 1e-8f) return c0;
    float2 step_v = v_tile * p.step_scale;
    float4 e0 = enc_tex.sample(lin_smp, uv, level(0.0f));
    float  len0 = (e0.z * e0.z) * p.speed_scale;
    float  dep0 = e0.w;
    float  inv_step = rsqrt(dot(step_v, step_v) + 1e-12f);
    half4  acc = c0;
    half   wsum = half(1.0h);
    uint   pairs = min(p.samples, 16u);
    for (uint k = 1u; k <= pairs; ++k) {
        float  fk = float(k);
        float  bias_k = -(fk - 1.0f);
        float2 dv = step_v * (fk + j2);
        float2 uvp = fast::clamp(uv + dv, uv_lo, uv_hi);
        float2 uvn = fast::clamp(uv - dv, uv_lo, uv_hi);
        float4 ep = enc_tex.sample(lin_smp, uvp, level(0.0f));
        float4 en = enc_tex.sample(lin_smp, uvn, level(0.0f));
        float  lp = (ep.z * ep.z) * p.speed_scale;
        float  dp = ep.w;
        float  ln = (en.z * en.z) * p.speed_scale;
        float  dn = en.w;
        float  wn_val = dot(fast::clamp(float2(0.5f) + float2(1.0f, -1.0f) * (dn - dep0),
                                        float2(0.0f), float2(1.0f)),
                            fast::clamp(float2(len0, ln) * inv_step + float2(bias_k),
                                        float2(0.0f), float2(1.0f)));
        bool2  cond = bool2(ln > lp, dp > dn);
        float  wp_val = all(cond) ? wn_val :
                        dot(fast::clamp(float2(0.5f) + float2(1.0f, -1.0f) * (dp - dep0),
                                        float2(0.0f), float2(1.0f)),
                            fast::clamp(float2(len0, lp) * inv_step + float2(bias_k),
                                        float2(0.0f), float2(1.0f)));
        if (wp_val >= 1.0f) {
            acc += half4(color_tex.sample(lin_smp, uvp, level(0.0f)));
            wsum += half(1.0h);
        }
        float wn_fin = any(cond) ? wn_val : wp_val;
        if (wn_fin >= 1.0f) {
            acc += half4(color_tex.sample(lin_smp, uvn, level(0.0f)));
            wsum += half(1.0h);
        }
    }
    return acc / wsum;
}

kernel void pfx_mblur_gather(
    texture2d<float, access::sample> src_tex  [[texture(0)]],
    texture2d<float, access::write>  dst_tex  [[texture(1)]],
    texture2d<float, access::sample> nmax     [[texture(2)]],
    texture2d<float, access::sample> depth_tx [[texture(3)]],
    texture2d<float, access::sample> vel_tx   [[texture(4)]],
    constant MBlurParams            &p        [[buffer(0)]],
    sampler                          lin_smp  [[sampler(0)]],
    uint2                            gid      [[thread_position_in_grid]]) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    if (p.mode != 0u) {
        float2 frag_xy = float2(gid) + 0.5f;
        float2 uv = frag_xy / float2(float(p.width), float(p.height));
        half4 res = mb_gather_packed_pixel(frag_xy, uv, src_tex, vel_tx, nmax, lin_smp, p);
        dst_tex.write(float4(res), gid);
        return;
    }
    int2 dims = int2(int(p.width), int(p.height));
    float4 px = src_tex.read(gid);
    float2 v_dom = nmax.read(gid / 16u).xy;
    float v_len = length(v_dom);
    if (v_len > 0.5f) {
        float zc = depth_tx.read(gid).r;
        float2 vc = vel_tx.read(gid).xy * float2(p.scale_x, p.scale_y) * p.shutter;
        float vc_len = min(length(vc), p.max_r);
        int S = clamp(int(p.samples), 5, 15);
        float4 acc = px;
        float wsum = 1.0f;
        float soft_z = max(p.soft_z, 0.001f);
        for (int i = 0; i < S; i++) {
            float t = (float(i) + 0.5f) / float(S) * 2.0f - 1.0f;
            int2 sc = clamp(int2(round(float2(gid) + v_dom * t)), int2(0), dims - 1);
            float4 cs = src_tex.read(uint2(sc));
            float zs = depth_tx.read(uint2(sc)).r;
            float2 vs = vel_tx.read(uint2(sc)).xy * float2(p.scale_x, p.scale_y) * p.shutter;
            float vs_len = min(length(vs), p.max_r);
            float dist = abs(t) * v_len;
            float fg = (p.rev_z > 0.5f) ? saturate((zs - zc) / soft_z + 1.0f) : saturate((zc - zs) / soft_z + 1.0f);
            float bg = (p.rev_z > 0.5f) ? saturate((zc - zs) / soft_z + 1.0f) : saturate((zs - zc) / soft_z + 1.0f);
            float w_fg = fg * saturate(1.0f - dist / max(vs_len + 0.5f, 0.5f));
            float w_bg = bg * saturate(1.0f - dist / max(vc_len + 0.5f, 0.5f));
            float w = max(w_fg, w_bg);
            acc += cs * w;
            wsum += w;
        }
        px = acc / max(wsum, 1e-4f);
    }
    dst_tex.write(px, gid);
}

struct MbVsOut {
    float4 pos [[position]];
    float2 uv;
};

vertex MbVsOut pfx_mblur_vs(uint vid [[vertex_id]]) {
    MbVsOut o;
    float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? -3.0f : 1.0f);
    o.pos = float4(p, 0.0f, 1.0f);
    o.uv  = float2(p.x * 0.5f + 0.5f, 0.5f - p.y * 0.5f);
    return o;
}

fragment half4 pfx_mblur_gather_fs(
    MbVsOut                          in        [[stage_in]],
    texture2d<float, access::sample> color_tex [[texture(0)]],
    texture2d<float, access::sample> enc_tex   [[texture(1)]],
    texture2d<float, access::sample> neigh_tex [[texture(2)]],
    constant MBlurParams            &p         [[buffer(0)]],
    sampler                          lin_smp   [[sampler(0)]]) {
    return mb_gather_packed_pixel(in.pos.xy, in.uv, color_tex, enc_tex, neigh_tex, lin_smp, p);
}
