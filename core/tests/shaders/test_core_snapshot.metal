#include <metal_stdlib>
using namespace metal;

vertex float4 vs_sg(uint vid [[vertex_id]]) {
    (void)vid;
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
}

fragment float4 fs_sg() {
    return float4(1.0f, 0.0f, 0.0f, 1.0f);
}

struct VOut {
    float4 pos [[position]];
};

using MeshT = mesh<VOut, void, 3, 1, topology::triangle>;

[[mesh]] void ms_did(MeshT out_mesh,
                     device uint *out_buf [[buffer(0)]],
                     constant uint &draw_id [[buffer(5)]],
                     uint tid [[thread_index_in_threadgroup]]) {
    if (tid == 0u) {
        out_buf[0] = draw_id;
        out_mesh.set_primitive_count(0u);
    }
}
