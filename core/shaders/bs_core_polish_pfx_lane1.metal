/*
 * Blacksmith/core/shaders/bs_core_polish_pfx_lane1.metal
 * Core Lane 5 (core_polish): build-time AOT Lane 1 fused PostFX compute kernel
 * (specialized via 12 function constants + Metal 4 VFT binary-linked custom point op)
 * and Apple Silicon TBDR imageblock tile fast-path kernel.
 */
#include <metal_stdlib>
using namespace metal;

constant bool kHasBloom       [[function_constant(0)]];
constant bool kHasMblurInline [[function_constant(1)]];
constant bool kHasTonemap     [[function_constant(2)]];
constant bool kHasSmaa        [[function_constant(3)]];
constant bool kHasCas         [[function_constant(4)]];
constant bool kHasLut3d       [[function_constant(5)]];
constant bool kHasEdr         [[function_constant(6)]];
constant bool kHasFinish      [[function_constant(7)]];
constant uint kInSpace        [[function_constant(8)]];
constant uint kOutSpace       [[function_constant(9)]];
constant uint kHaloRadius     [[function_constant(10)]];
constant bool kHasCustomOp    [[function_constant(11)]];

struct PfxLane1Params {
    uint  width, height, frame_index, active_mask;
    float inv_w, inv_h, exposure, white_point;
    uint  tonemap_op, lut_dim, gamut_mode, mblur_samples;
    float bloom_intensity, cas_sharpness, lut_strength, edr_headroom;
    float edr_knee, edr_sat, vig_strength, vig_radius;
    float grain_strength, dither_bits, mblur_shutter, mblur_max_r;
    float mblur_soft_z, mblur_scale_x, mblur_scale_y, mblur_rev_z;
    uint  in_space, out_space, pad0, pad1;
    float custom_p[8];
};

static inline float pfx_lin_to_srgb1(float x) {
    x = max(x, 0.0f);
    return (x <= 0.0031308f) ? (x * 12.92f) : (1.055f * pow(x, 1.0f / 2.4f) - 0.055f);
}

static inline float3 pfx_lin_to_srgb(float3 c) {
    return float3(pfx_lin_to_srgb1(c.r), pfx_lin_to_srgb1(c.g), pfx_lin_to_srgb1(c.b));
}

static inline float pfx_srgb_to_lin1(float x) {
    x = max(x, 0.0f);
    return (x <= 0.04045f) ? (x / 12.92f) : pow((x + 0.055f) / 1.055f, 2.4f);
}

static inline float3 pfx_srgb_to_lin(float3 c) {
    return float3(pfx_srgb_to_lin1(c.r), pfx_srgb_to_lin1(c.g), pfx_srgb_to_lin1(c.b));
}

static inline float3 pfx_tonemap_aces(float3 x) {
    x = max(x, float3(0.0f));
    return saturate((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f));
}

static inline float3 pfx_tonemap_agx(float3 x) {
    x = max(x, float3(1e-6f));
    float3 v = clamp((log2(x) + 12.47393f) / 16.5f, 0.0f, 1.0f);
    float3 v2 = v * v;
    float3 v4 = v2 * v2;
    float3 y = 15.5f * v4 * v2 - 40.14f * v4 * v + 31.96f * v4 -
               6.868f * v2 * v + 0.4298f * v2 + 0.1191f * v - 0.00232f;
    return saturate(pow(saturate(y), float3(2.2f)));
}

static inline float3 pfx_tonemap_neutral(float3 x) {
    x = max(x, float3(0.0f));
    float start = 0.76f;
    float d = 1.0f - start;
    float peak = max(x.r, max(x.g, x.b));
    if (peak <= start) return x;
    float new_peak = 1.0f - (d * d) / (peak + d - start);
    return x * (new_peak / max(peak, 1e-5f));
}

static inline float3 pfx_apply_tonemap(float3 c, constant PfxLane1Params &p) {
    c *= max(p.exposure, 0.0f);
    if (p.tonemap_op == 1u) return pfx_tonemap_aces(c);
    if (p.tonemap_op == 2u) return pfx_tonemap_agx(c);
    if (p.tonemap_op == 3u) return pfx_tonemap_neutral(c);
    return saturate(c);
}

static inline float3 pfx_lut_fetch(device const float4 *lut, uint dim, uint r, uint g, uint b) {
    return lut[(b * dim + g) * dim + r].rgb;
}

static inline float3 pfx_sample_lut3d_tetra(device const float4 *lut, uint dim, float3 uvw) {
    float3 sc = saturate(uvw) * float(dim - 1u);
    uint3 i0 = min(uint3(floor(sc)), uint3(dim - 1u));
    uint3 i1 = min(i0 + 1u, uint3(dim - 1u));
    float3 f = sc - float3(i0);
    float3 c000 = pfx_lut_fetch(lut, dim, i0.x, i0.y, i0.z);
    float3 c111 = pfx_lut_fetch(lut, dim, i1.x, i1.y, i1.z);
    float3 c1, c2;
    if (f.r >= f.g) {
        if (f.g >= f.b) {
            c1 = pfx_lut_fetch(lut, dim, i1.x, i0.y, i0.z);
            c2 = pfx_lut_fetch(lut, dim, i1.x, i1.y, i0.z);
            return (1.0f - f.r) * c000 + (f.r - f.g) * c1 + (f.g - f.b) * c2 + f.b * c111;
        } else if (f.r >= f.b) {
            c1 = pfx_lut_fetch(lut, dim, i1.x, i0.y, i0.z);
            c2 = pfx_lut_fetch(lut, dim, i1.x, i0.y, i1.z);
            return (1.0f - f.r) * c000 + (f.r - f.b) * c1 + (f.b - f.g) * c2 + f.g * c111;
        } else {
            c1 = pfx_lut_fetch(lut, dim, i0.x, i0.y, i1.z);
            c2 = pfx_lut_fetch(lut, dim, i1.x, i0.y, i1.z);
            return (1.0f - f.b) * c000 + (f.b - f.r) * c1 + (f.r - f.g) * c2 + f.g * c111;
        }
    } else {
        if (f.b >= f.g) {
            c1 = pfx_lut_fetch(lut, dim, i0.x, i0.y, i1.z);
            c2 = pfx_lut_fetch(lut, dim, i0.x, i1.y, i1.z);
            return (1.0f - f.b) * c000 + (f.b - f.g) * c1 + (f.g - f.r) * c2 + f.r * c111;
        } else if (f.b >= f.r) {
            c1 = pfx_lut_fetch(lut, dim, i0.x, i1.y, i0.z);
            c2 = pfx_lut_fetch(lut, dim, i0.x, i1.y, i1.z);
            return (1.0f - f.g) * c000 + (f.g - f.b) * c1 + (f.b - f.r) * c2 + f.r * c111;
        } else {
            c1 = pfx_lut_fetch(lut, dim, i0.x, i1.y, i0.z);
            c2 = pfx_lut_fetch(lut, dim, i1.x, i1.y, i0.z);
            return (1.0f - f.g) * c000 + (f.g - f.r) * c1 + (f.r - f.b) * c2 + f.b * c111;
        }
    }
}

static inline float3 pfx_apply_edr(float3 lin, constant PfxLane1Params &p) {
    float H = max(p.edr_headroom, 1.0f);
    float knee = clamp(p.edr_knee, 0.1f, 0.98f);
    float inv_span = 1.0f / max(1.0f - knee, 1e-4f);
    float3 c = max(lin, float3(0.0f));
    if (p.edr_sat != 1.0f) {
        float luma = dot(c, float3(0.2126f, 0.7152f, 0.0722f));
        c = max(mix(float3(luma), c, p.edr_sat), float3(0.0f));
    }
    if (H > 1.0001f) {
        float3 t = saturate((c - knee) * inv_span);
        c = c + (H - 1.0f) * (t * t);
        c = min(c, float3(H));
    }
    if (p.gamut_mode == 1u) {
        float3 p3;
        p3.r = 0.8224621f * c.r + 0.1775380f * c.g + 0.0000000f * c.b;
        p3.g = 0.0331941f * c.r + 0.9668058f * c.g + 0.0000000f * c.b;
        p3.b = 0.0170827f * c.r + 0.0723974f * c.g + 0.9105199f * c.b;
        c = max(p3, float3(0.0f));
    }
    return c;
}

static inline float pfx_hash12(uint2 p, uint f) {
    uint h = p.x * 1664525u + p.y * 1013904223u + f * 374761393u;
    h ^= (h >> 15u);
    h *= 2246822519u;
    h ^= (h >> 13u);
    return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

static inline float3 pfx_apply_finish(float3 c, uint2 gid, constant PfxLane1Params &p) {
    if (p.vig_strength > 0.0f) {
        float2 uv = (float2(gid) + 0.5f) * float2(p.inv_w, p.inv_h) * 2.0f - 1.0f;
        float d = length(uv) / max(p.vig_radius, 0.05f);
        float v = saturate(1.0f - p.vig_strength * d * d);
        c *= v;
    }
    if (p.grain_strength > 0.0f) {
        float n = (pfx_hash12(gid, p.frame_index) - 0.5f) * 2.0f;
        c = max(c + n * p.grain_strength, float3(0.0f));
    }
    if (p.dither_bits >= 4.0f) {
        float r0 = pfx_hash12(gid, p.frame_index);
        float r1 = pfx_hash12(gid + uint2(17u, 31u), p.frame_index + 1u);
        float tpdf = (r0 + r1 - 1.0f) / (exp2(p.dither_bits) - 1.0f);
        c = max(c + tpdf, float3(0.0f));
    }
    return c;
}

static inline float pfx_pq_eotf1(float n) {
    n = saturate(n);
    float p = pow(n, 1.0f / 78.84375f);
    float num = max(p - 0.8359375f, 0.0f);
    float den = max(18.8515625f - 18.6875f * p, 1e-6f);
    return pow(num / den, 1.0f / 0.1593017578125f) * (10000.0f / 203.0f);
}

static inline float3 pfx_hdr10_pq_to_ext_srgb(float3 pq) {
    float3 r2020 = float3(pfx_pq_eotf1(pq.r), pfx_pq_eotf1(pq.g), pfx_pq_eotf1(pq.b));
    float3 ext;
    ext.r =  1.6604910f * r2020.r - 0.5876411f * r2020.g - 0.0728499f * r2020.b;
    ext.g = -0.1245505f * r2020.r + 1.1328999f * r2020.g - 0.0083494f * r2020.b;
    ext.b = -0.0181508f * r2020.r - 0.1005789f * r2020.g + 1.1187297f * r2020.b;
    return ext;
}

static inline float pfx_pq_oetf1(float ext_val) {
    float y   = clamp(ext_val * (203.0f / 10000.0f), 0.0f, 1.0f);
    float ym  = pow(y, 0.1593017578125f);
    float num = 0.8359375f + 18.8515625f * ym;
    float den = 1.0f + 18.6875f * ym;
    return pow(num / den, 78.84375f);
}

static inline float3 pfx_ext_srgb_to_hdr10_pq(float3 ext) {
    float3 r2020;
    r2020.r = max(0.6274039f * ext.r + 0.3292830f * ext.g + 0.0433131f * ext.b, 0.0f);
    r2020.g = max(0.0690973f * ext.r + 0.9195404f * ext.g + 0.0113623f * ext.b, 0.0f);
    r2020.b = max(0.0163914f * ext.r + 0.0880133f * ext.g + 0.8955953f * ext.b, 0.0f);
    return float3(pfx_pq_oetf1(r2020.r), pfx_pq_oetf1(r2020.g), pfx_pq_oetf1(r2020.b));
}

static inline float3 pfx_ensure_linear(float3 c, thread uint &sp) {
    if (sp == 2u) {
        sp = 0u;
        return pfx_srgb_to_lin(c);
    }
    if (sp == 3u) {
        sp = 1u;
        return pfx_hdr10_pq_to_ext_srgb(c);
    }
    return c;
}

static inline float3 pfx_convert_space(float3 c, uint from_sp, uint to_sp) {
    if (from_sp == to_sp) return c;
    if (from_sp == 3u) {
        c = pfx_hdr10_pq_to_ext_srgb(c);
        from_sp = 1u;
        if (from_sp == to_sp) return c;
    }
    if (to_sp == 3u) {
        if (from_sp == 2u) c = pfx_srgb_to_lin(c);
        return pfx_ext_srgb_to_hdr10_pq(c);
    }
    if (from_sp == 2u && to_sp != 2u) return pfx_srgb_to_lin(c);
    if (from_sp != 2u && to_sp == 2u) return pfx_lin_to_srgb(saturate(c));
    return c;
}

static inline float3 pfx_cas_filter(float3 c, float3 n, float3 s, float3 w, float3 e,
                                    float3 nw, float3 ne, float3 sw, float3 se, float sharp) {
    float3 mn = min(c, min(min(n, s), min(w, e)));
    float3 mx = max(c, max(max(n, s), max(w, e)));
    float3 mn2 = min(mn, min(min(nw, ne), min(sw, se)));
    float3 mx2 = max(mx, max(max(nw, ne), max(sw, se)));
    mn = 0.5f * (mn + mn2);
    mx = 0.5f * (mx + mx2);
    float3 amp = sqrt(saturate(min(mn, 2.0f - mx) / max(mx, float3(1e-4f))));
    float peak = -1.0f / mix(8.0f, 5.0f, saturate(sharp));
    float3 wt = amp * peak;
    float3 rcp_w = 1.0f / max(1.0f + 4.0f * wt, float3(0.15f));
    return saturate((c + wt * (n + s + w + e)) * rcp_w);
}

using PfxCustomFn = half4(half4, constant float *);

kernel void pfx_lane1_fused(
    texture2d<float, access::read>       src_tex    [[texture(0)]],
    texture2d<float, access::write>      dst_tex    [[texture(1)]],
    texture2d<float, access::sample>     bloom_tx   [[texture(2)]],
    texture2d<float, access::read>       smaa_w     [[texture(3)]],
    texture2d<float, access::read>       mb_nmax    [[texture(4)]],
    texture2d<float, access::read>       depth_tx   [[texture(5)]],
    texture2d<float, access::read>       vel_tx     [[texture(6)]],
    constant PfxLane1Params             &p          [[buffer(0)]],
    device const float4                 *lut3d      [[buffer(1)]],
    visible_function_table<PfxCustomFn>  custom_vft [[buffer(2), function_constant(kHasCustomOp)]],
    sampler                              lin_smp    [[sampler(0)]],
    uint2                                gid        [[thread_position_in_grid]],
    uint2                                lid        [[thread_position_in_threadgroup]],
    uint2                                tgid       [[threadgroup_position_in_grid]]) {
    (void)mb_nmax;
    (void)depth_tx;
    (void)vel_tx;
    threadgroup half4 tile[20][20];
    int2 dims = int2(int(p.width), int(p.height));
    float4 px = float4(0.0f, 0.0f, 0.0f, 1.0f);
    uint cur_sp = kInSpace;

    if (kHaloRadius == 0u) {
        if (gid.x >= p.width || gid.y >= p.height) return;
        px = src_tex.read(gid);
        if (kHasMblurInline) {
            float2 v_dom = mb_nmax.read(gid / 16u).xy;
            float v_len = length(v_dom);
            if (v_len > 0.5f) {
                float zc = depth_tx.read(gid).r;
                float2 vc = vel_tx.read(gid).xy * float2(p.mblur_scale_x, p.mblur_scale_y) * p.mblur_shutter;
                float vc_len = min(length(vc), p.mblur_max_r);
                int S = clamp(int(p.mblur_samples), 5, 15);
                float4 acc = px;
                float wsum = 1.0f;
                float soft_z = max(p.mblur_soft_z, 0.001f);
                for (int i = 0; i < S; i++) {
                    float t = (float(i) + 0.5f) / float(S) * 2.0f - 1.0f;
                    int2 sc = clamp(int2(round(float2(gid) + v_dom * t)), int2(0), dims - 1);
                    float4 cs = src_tex.read(uint2(sc));
                    float zs = depth_tx.read(uint2(sc)).r;
                    float2 vs = vel_tx.read(uint2(sc)).xy * float2(p.mblur_scale_x, p.mblur_scale_y) * p.mblur_shutter;
                    float vs_len = min(length(vs), p.mblur_max_r);
                    float dist = abs(t) * v_len;
                    float fg = (p.mblur_rev_z > 0.5f) ? saturate((zs - zc) / soft_z + 1.0f) : saturate((zc - zs) / soft_z + 1.0f);
                    float bg = (p.mblur_rev_z > 0.5f) ? saturate((zc - zs) / soft_z + 1.0f) : saturate((zs - zc) / soft_z + 1.0f);
                    float w_fg = fg * saturate(1.0f - dist / max(vs_len + 0.5f, 0.5f));
                    float w_bg = bg * saturate(1.0f - dist / max(vc_len + 0.5f, 0.5f));
                    float w = max(w_fg, w_bg);
                    acc += cs * w;
                    wsum += w;
                }
                px = acc / max(wsum, 1e-4f);
            }
        }
        if (kHasBloom) {
            px.rgb = pfx_ensure_linear(px.rgb, cur_sp);
            float2 uv = (float2(gid) + 0.5f) * float2(p.inv_w, p.inv_h);
            px.rgb += bloom_tx.sample(lin_smp, uv).rgb * p.bloom_intensity;
        }
        if (kHasTonemap) {
            px.rgb = pfx_ensure_linear(px.rgb, cur_sp);
            px.rgb = pfx_apply_tonemap(px.rgb, p);
            cur_sp = 1u;
        }
    } else {
        int R = int(kHaloRadius);
        int tile_dim = 16 + 2 * R;
        int2 base = int2(tgid * 16u) - int2(R, R);
        uint flat = lid.y * 16u + lid.x;
        uint total = uint(tile_dim * tile_dim);
        for (uint idx = flat; idx < total; idx += 256u) {
            int tx = int(idx % uint(tile_dim));
            int ty = int(idx / uint(tile_dim));
            int2 sc = clamp(base + int2(tx, ty), int2(0, 0), dims - int2(1, 1));
            float4 c = src_tex.read(uint2(sc));
            uint sp = kInSpace;
            if (kHasBloom) {
                c.rgb = pfx_ensure_linear(c.rgb, sp);
                float2 uv = (float2(sc) + 0.5f) * float2(p.inv_w, p.inv_h);
                c.rgb += bloom_tx.sample(lin_smp, uv).rgb * p.bloom_intensity;
            }
            if (kHasTonemap) {
                c.rgb = pfx_ensure_linear(c.rgb, sp);
                c.rgb = pfx_apply_tonemap(c.rgb, p);
                sp = 1u;
            }
            if (kHasSmaa) {
                c.rgb = pfx_convert_space(c.rgb, sp, 1u);
            } else if (kHasCas) {
                c.rgb = pfx_convert_space(c.rgb, sp, 2u);
            }
            tile[ty][tx] = half4(c);
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);

        if (kHasSmaa) {
            int cas_r = kHasCas ? 1 : 0;
            int inner_dim = 16 + 2 * cas_r;
            int2 inner_base = int2(tgid * 16u) - int2(cas_r, cas_r);
            uint inner_tot = uint(inner_dim * inner_dim);
            float4 smaa_out[2];
            int2 smaa_pos[2];
            uint smaa_cnt = 0u;
            for (uint idx = flat; idx < inner_tot; idx += 256u) {
                int ix = int(idx % uint(inner_dim));
                int iy = int(idx / uint(inner_dim));
                int tx = ix + 1;
                int ty = iy + 1;
                int2 sc = clamp(inner_base + int2(ix, iy), int2(0, 0), dims - int2(1, 1));
                float4 a;
                a.x = smaa_w.read(uint2(clamp(sc + int2(1, 0), int2(0), dims - 1))).w;
                a.y = smaa_w.read(uint2(clamp(sc + int2(0, 1), int2(0), dims - 1))).y;
                a.wz = smaa_w.read(uint2(sc)).xz;
                float4 cur = float4(tile[ty][tx]);
                if (dot(a, float4(1.0f)) > 1e-5f) {
                    bool h = max(a.x, a.z) > max(a.y, a.w);
                    float4 nb0 = h ? float4(tile[ty][tx + 1]) : float4(tile[ty + 1][tx]);
                    float4 nb1 = h ? float4(tile[ty][tx - 1]) : float4(tile[ty - 1][tx]);
                    float2 w2  = h ? float2(a.x, a.z) : float2(a.y, a.w);
                    float sum  = max(w2.x + w2.y, 1e-5f);
                    w2 /= sum;
                    float4 c0 = mix(cur, nb0, saturate(h ? a.x : a.y));
                    float4 c1 = mix(cur, nb1, saturate(h ? a.z : a.w));
                    cur = w2.x * c0 + w2.y * c1;
                }
                if (kHasCas) cur.rgb = pfx_lin_to_srgb(saturate(cur.rgb));
                smaa_out[smaa_cnt] = cur;
                smaa_pos[smaa_cnt] = int2(tx, ty);
                smaa_cnt++;
            }
            threadgroup_barrier(mem_flags::mem_threadgroup);
            for (uint k = 0u; k < smaa_cnt; k++) {
                tile[smaa_pos[k].y][smaa_pos[k].x] = half4(smaa_out[k]);
            }
            threadgroup_barrier(mem_flags::mem_threadgroup);
            cur_sp = kHasCas ? 2u : 1u;
        } else {
            cur_sp = kHasCas ? 2u : cur_sp;
        }

        if (gid.x >= p.width || gid.y >= p.height) return;
        int cx = int(lid.x) + R;
        int cy = int(lid.y) + R;
        px = float4(tile[cy][cx]);
        if (kHasCas) {
            float3 c  = px.rgb;
            float3 n  = float3(tile[cy - 1][cx].rgb);
            float3 s  = float3(tile[cy + 1][cx].rgb);
            float3 w  = float3(tile[cy][cx - 1].rgb);
            float3 e  = float3(tile[cy][cx + 1].rgb);
            float3 nw = float3(tile[cy - 1][cx - 1].rgb);
            float3 ne = float3(tile[cy - 1][cx + 1].rgb);
            float3 sw = float3(tile[cy + 1][cx - 1].rgb);
            float3 se = float3(tile[cy + 1][cx + 1].rgb);
            px.rgb = pfx_cas_filter(c, n, s, w, e, nw, ne, sw, se, p.cas_sharpness);
            cur_sp = 2u;
        }
    }

    if (kHasLut3d && p.lut_dim >= 2u) {
        px.rgb = pfx_convert_space(px.rgb, cur_sp, 2u);
        cur_sp = 2u;
        float3 graded = pfx_sample_lut3d_tetra(lut3d, p.lut_dim, px.rgb);
        px.rgb = mix(px.rgb, graded, saturate(p.lut_strength));
    }

    if (kHasCustomOp) {
        px = float4(custom_vft[0](half4(px), p.custom_p));
    }

    if (kHasEdr) {
        px.rgb = pfx_convert_space(px.rgb, cur_sp, 1u);
        cur_sp = 1u;
        px.rgb = pfx_apply_edr(px.rgb, p);
    }
    px.rgb = pfx_convert_space(px.rgb, cur_sp, kOutSpace);
    if (kHasFinish) {
        px.rgb = pfx_apply_finish(px.rgb, gid, p);
    }
    dst_tex.write(px, gid);
}

struct PfxTileColor {
    float4 color [[color(0)]];
};

kernel void pfx_lane1_tile(
    imageblock<PfxTileColor, imageblock_layout_implicit> img,
    ushort2                 lid   [[thread_position_in_threadgroup]],
    uint2                   gid   [[thread_position_in_grid]],
    constant PfxLane1Params &p    [[buffer(0)]],
    device const float4     *lut3d [[buffer(1)]]) {
    PfxTileColor tc = img.read(lid);
    float4 px = tc.color;
    uint cur_sp = p.in_space;
    if ((p.active_mask & (1u << 2u)) != 0u) {
        px.rgb = pfx_ensure_linear(px.rgb, cur_sp);
        px.rgb = pfx_apply_tonemap(px.rgb, p);
        cur_sp = 1u;
    }
    if ((p.active_mask & (1u << 5u)) != 0u && p.lut_dim >= 2u) {
        px.rgb = pfx_convert_space(px.rgb, cur_sp, 2u);
        cur_sp = 2u;
        float3 graded = pfx_sample_lut3d_tetra(lut3d, p.lut_dim, px.rgb);
        px.rgb = mix(px.rgb, graded, saturate(p.lut_strength));
    }
    if ((p.active_mask & (1u << 6u)) != 0u) {
        px.rgb = pfx_convert_space(px.rgb, cur_sp, 1u);
        cur_sp = 1u;
        px.rgb = pfx_apply_edr(px.rgb, p);
    }
    px.rgb = pfx_convert_space(px.rgb, cur_sp, p.out_space);
    if ((p.active_mask & (1u << 7u)) != 0u) {
        px.rgb = pfx_apply_finish(px.rgb, gid, p);
    }
    tc.color = px;
    img.write(tc, lid);
}
