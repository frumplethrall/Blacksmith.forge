#include <metal_stdlib>
using namespace metal;

vertex float4 f6_vs(uint vid [[vertex_id]]) {
    return float4((vid == 1u) ? 1.0f : -1.0f, (vid == 2u) ? 1.0f : -1.0f, 0.0f, 1.0f);
}
