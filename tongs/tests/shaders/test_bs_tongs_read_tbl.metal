#include <metal_stdlib>
using namespace metal;

kernel void cs_read_tbl(device const ulong *tbl [[buffer(27)]],
                        device ulong *out [[buffer(0)]],
                        uint id [[thread_position_in_grid]]) {
    if (id == 0u) {
        out[0] = tbl[0];
    }
}
