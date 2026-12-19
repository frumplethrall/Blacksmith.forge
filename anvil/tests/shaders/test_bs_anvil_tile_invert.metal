#include <metal_stdlib>
using namespace metal;

struct TileColor {
    float4 color [[color(0)]];
};

kernel void tile_invert(
    imageblock<TileColor, imageblock_layout_implicit> img,
    ushort2 lid [[thread_position_in_threadgroup]],
    threadgroup uint *scratch [[threadgroup(0)]]) {
    if (lid.x == 0u && lid.y == 0u) {
        scratch[0] = 1u;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    float4 c = img.read(lid).color;
    TileColor tc;
    tc.color = float4(1.0f - c.r, 1.0f - c.g, 1.0f - c.b, 1.0f);
    img.write(tc, lid);
}
