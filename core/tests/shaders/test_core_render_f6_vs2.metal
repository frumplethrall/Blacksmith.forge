#include <metal_stdlib>
using namespace metal;

vertex float4 f6_vs_other(uint vid [[vertex_id]]) {
    (void)vid;
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
}
