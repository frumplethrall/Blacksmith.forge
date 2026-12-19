#include <metal_stdlib>
using namespace metal;

[[stitchable]] float4 step_add(float4 a, float4 b) {
    return a + b;
}

[[stitchable]] float4 step_scale(float4 c) {
    return float4(c.r * 2.0f, c.g, c.b * 0.5f, 1.0f);
}

struct StVOut {
    float4 pos [[position]];
};

vertex StVOut st_vs(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    StVOut o;
    o.pos = float4(p[vid], 0.0f, 1.0f);
    return o;
}

fragment float4 st_fs(visible_function_table<float4(float4, float4)> vft [[buffer(0)]]) {
    return vft[0](float4(0.2f, 0.25f, 0.4f, 0.0f), float4(0.2f, 0.25f, 0.4f, 0.0f));
}
