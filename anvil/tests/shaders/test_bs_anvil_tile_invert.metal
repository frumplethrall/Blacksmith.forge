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

vertex float4 vs_anvil_fsq(uint vid [[vertex_id]]) {
    float2 pos[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    return float4(pos[vid % 3u], 0.0f, 1.0f);
}

fragment float4 fs_anvil_solid_blue() {
    return float4(0.0f, 0.0f, 1.0f, 1.0f);
}

struct AnvilMrtOut {
    float4 c0 [[color(0)]];
    float4 c1 [[color(1)]];
};

fragment AnvilMrtOut fs_anvil_mrt_rg() {
    AnvilMrtOut o;
    o.c0 = float4(1.0f, 0.0f, 0.0f, 1.0f);
    o.c1 = float4(0.0f, 1.0f, 0.0f, 1.0f);
    return o;
}
