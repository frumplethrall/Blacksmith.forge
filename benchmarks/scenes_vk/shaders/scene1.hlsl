// wayback/benchmarks/scenes_vk/shaders/scene1.hlsl
// Scene 1 (Forward Lit Corridor) shaders, written once in HLSL: the same work as the old Scenes benchmark's
// kShadowMSL and kCorridorMSL (benchmarks/scenes_bench/src/hal_runner.mm, run_scene1). Compiled to SPIR-V by dxc
// for Vulkan; the same source can later be compiled to DXBC for a Direct3D 11 runner.
//
// Entry points: shadow_vs (depth-only shadow pass, no pixel shader), corridor_vs + corridor_ps (lit pass that samples
// the albedo texture and the shadow map).
//
// Built twice: as is, and with -DVARIANT=1, which adds VARIANT_K (a tiny marker constant, about 1e-8, that changes no
// pixel) to each shader. vk_compile_scene.exe rewrites that constant to a new value on every run, so the variant's
// SPIR-V is new to every cache (the Forge's, MetalCore's and Metal's) while the compiler is already warm.
#ifndef VARIANT
#define VARIANT 0
#endif
#define VARIANT_K 1.2345678e-8

struct FrameU {
    float4x4 vp;
    float4x4 lvp;
    float4x4 model;
    float4   cam;
    float4   ldir;
    float4   p;
};

[[vk::binding(0, 0)]] cbuffer Frame : register(b0) { FrameU u; };
[[vk::binding(1, 0)]] Texture2D<float4> albedo_tex : register(t0);
[[vk::binding(2, 0)]] Texture2D<float>  shadow_tex : register(t1);
[[vk::binding(3, 0)]] SamplerState      samp       : register(s0);

struct VIn {
    [[vk::location(0)]] float3 pos  : POSITION;
    [[vk::location(1)]] float3 norm : NORMAL;
    [[vk::location(2)]] float2 uv   : TEXCOORD0;
};

struct VOut {
    float4 pos        : SV_Position;
    float3 wn         : TEXCOORD0;
    float3 wp         : TEXCOORD1;
    float2 uv         : TEXCOORD2;
    float4 shadow_pos : TEXCOORD3;
};

float4 shadow_vs(VIn i) : SV_Position {
    float4 p = mul(u.lvp, mul(u.model, float4(i.pos, 1.0)));
#if VARIANT
    p.z += VARIANT_K;
#endif
    return p;
}

VOut corridor_vs(VIn i) {
    VOut o;
    float4 wp = mul(u.model, float4(i.pos, 1.0));
    o.wp = wp.xyz;
    o.wn = normalize(mul(u.model, float4(i.norm, 0.0)).xyz);
    o.uv = i.uv;
#if VARIANT
    o.uv += VARIANT_K;
#endif
    o.pos = mul(u.vp, wp);
    o.shadow_pos = mul(u.lvp, wp);
    return o;
}

float4 corridor_ps(VOut i) : SV_Target0 {
    float3 n = normalize(i.wn);
    float3 l = normalize(-u.ldir.xyz);
    float ndotl = max(dot(n, l), 0.05);
    float3 sc = i.shadow_pos.xyz / max(i.shadow_pos.w, 1e-4);
    float2 suv = sc.xy * 0.5 + 0.5;
    suv.y = 1.0 - suv.y;
    float lit = 1.0;
    if (suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0 && sc.z <= 1.0) {
        float sd = shadow_tex.Sample(samp, suv);
        lit = (sc.z - 0.004 <= sd) ? 1.0 : 0.28;
    }
    float3 base = albedo_tex.Sample(samp, i.uv).rgb;
    float rim = pow(1.0 - max(dot(n, normalize(u.cam.xyz - i.wp)), 0.0), 3.0);
    float3 portal_tint = (u.p.w > 0.5) ? float3(0.25, 0.78, 1.0) : float3(1.0, 1.0, 1.0);
    float3 col = base * (0.14 + ndotl * lit * 0.92) * portal_tint + rim * float3(0.18, 0.45, 0.95);
#if VARIANT
    col += VARIANT_K;
#endif
    return float4(col, 1.0);
}
