#include <metal_stdlib>
using namespace metal;

kernel void k_dedup(device uint *out [[buffer(0)]],
                    uint id [[thread_position_in_grid]]) {
    out[id] = id + 2u;
}
