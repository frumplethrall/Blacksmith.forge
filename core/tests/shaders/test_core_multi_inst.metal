#include <metal_stdlib>
using namespace metal;

constant float kColorR [[function_constant(0)]];
constant float kColorG [[function_constant(1)]];
constant float kColorB [[function_constant(2)]];

vertex float4 vs_main(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    return float4(p[vid], 0.0f, 1.0f);
}

fragment float4 fs_main() {
    return float4(kColorR, kColorG, kColorB, 1.0f);
}
