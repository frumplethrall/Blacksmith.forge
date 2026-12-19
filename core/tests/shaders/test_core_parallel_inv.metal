#include <metal_stdlib>
using namespace metal;

struct InvVOut {
    float4 pos [[position, invariant]];
};

vertex InvVOut vs_inv(uint vid [[vertex_id]]) {
    (void)vid;
    InvVOut o;
    o.pos = float4(0.0f, 0.0f, 0.0f, 1.0f);
    return o;
}

fragment float4 fs_inv() {
    return float4(1.0f);
}
