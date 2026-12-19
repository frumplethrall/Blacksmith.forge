#include <metal_stdlib>
#include <metal_raytracing>
using namespace metal;
using namespace metal::raytracing;

struct HitOut {
    uint  hit;
    uint  prim;
    float dist;
    float u;
    float v;
    uint  inst;
};

kernel void trace_rays(instance_acceleration_structure tlas [[buffer(0)]],
                       device HitOut *out_hits [[buffer(1)]],
                       uint tid [[thread_position_in_grid]]) {
    if (tid >= 2u) {
        return;
    }
    ray r;
    r.origin       = (tid == 0u) ? float3(0.5f, 0.5f, -1.0f) : float3(5.0f, 5.0f, -1.0f);
    r.direction    = float3(0.0f, 0.0f, 1.0f);
    r.min_distance = 0.001f;
    r.max_distance = 100.0f;
    intersector<triangle_data, instancing> isect;
    auto res = isect.intersect(r, tlas);
    HitOut h = { 0u, 0u, 0.0f, 0.0f, 0.0f, 0u };
    if (res.type == intersection_type::triangle) {
        h.hit  = 1u;
        h.prim = res.primitive_id;
        h.dist = res.distance;
        h.u    = res.triangle_barycentric_coord.x;
        h.v    = res.triangle_barycentric_coord.y;
        h.inst = res.instance_id;
    }
    out_hits[tid] = h;
}

constant uint kColorSel [[function_constant(0)]];

struct MVOut {
    float4 pos [[position]];
};

using MeshOut = metal::mesh<MVOut, void, 3, 1, metal::topology::triangle>;

[[mesh]] void ms_spec_tri(MeshOut out_mesh, uint lid [[thread_index_in_threadgroup]]) {
    if (lid == 0u) {
        out_mesh.set_primitive_count(1u);
        MVOut v0; v0.pos = float4(-1.0f, -1.0f, 0.0f, 1.0f);
        MVOut v1; v1.pos = float4( 3.0f, -1.0f, 0.0f, 1.0f);
        MVOut v2; v2.pos = float4(-1.0f,  3.0f, 0.0f, 1.0f);
        out_mesh.set_vertex(0, v0);
        out_mesh.set_vertex(1, v1);
        out_mesh.set_vertex(2, v2);
        out_mesh.set_index(0, 0);
        out_mesh.set_index(1, 1);
        out_mesh.set_index(2, 2);
    }
}

fragment float4 fs_spec_mesh(MVOut in [[stage_in]]) {
    (void)in;
    if (kColorSel == 1u) {
        return float4(1.0f, 0.0f, 0.0f, 1.0f);
    }
    if (kColorSel == 2u) {
        return float4(0.0f, 0.0f, 1.0f, 1.0f);
    }
    return float4(0.0f, 1.0f, 0.0f, 1.0f);
}

vertex MVOut vs_noatt(uint vid [[vertex_id]]) {
    MVOut o;
    float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? 3.0f : -1.0f);
    o.pos = float4(p, 0.5f, 1.0f);
    return o;
}

fragment void fs_noatt(MVOut in [[stage_in]], device uint *out [[buffer(0)]]) {
    uint2 xy = uint2(in.pos.xy);
    if (xy.x == 200u && xy.y == 200u) {
        out[0] = 0xCAFEBABEu;
    }
}

[[mesh]] void ms_discard(MeshOut out_mesh,
                         device uint *out_buf [[buffer(0)]],
                         uint tid [[thread_index_in_threadgroup]]) {
    if (tid == 0u) {
        out_buf[0] = 0x12345678u;
        out_mesh.set_primitive_count(1u);
        MVOut v0; v0.pos = float4(-1.0f, -1.0f, 0.25f, 1.0f);
        MVOut v1; v1.pos = float4( 3.0f, -1.0f, 0.25f, 1.0f);
        MVOut v2; v2.pos = float4(-1.0f,  3.0f, 0.25f, 1.0f);
        out_mesh.set_vertex(0, v0);
        out_mesh.set_vertex(1, v1);
        out_mesh.set_vertex(2, v2);
        out_mesh.set_index(0, 0);
        out_mesh.set_index(1, 1);
        out_mesh.set_index(2, 2);
    }
}

vertex float4 vs_only(uint vid [[vertex_id]]) {
    float2 p = float2((vid == 1u) ? 2.0f : -1.0f, (vid == 2u) ? 2.0f : -1.0f);
    return float4(p, 0.5f, 1.0f);
}

struct BlSlot {
    texture_buffer<float, access::read> t;
};

kernel void cs_bl_read(device uint *out [[buffer(0)]],
                       constant uint &idx [[buffer(1)]],
                       device const BlSlot *tbl [[buffer(2)]]) {
    float4 v = tbl[idx].t.read(0u);
    uint r = uint(v.r * 255.0f + 0.5f);
    uint g = uint(v.g * 255.0f + 0.5f);
    uint b = uint(v.b * 255.0f + 0.5f);
    uint a = uint(v.a * 255.0f + 0.5f);
    out[0] = r | (g << 8) | (b << 16) | (a << 24);
}

vertex float4 vs_tri(uint vid [[vertex_id]]) {
    float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? -3.0f : 1.0f);
    return float4(p, 0.0f, 1.0f);
}

fragment float4 fs_long_prefix_thirty_two_chars_RED___00() {
    return float4(1.0f, 0.0f, 0.0f, 1.0f);
}

fragment float4 fs_long_prefix_thirty_two_chars_GREEN_01() {
    return float4(0.0f, 1.0f, 0.0f, 1.0f);
}

fragment float4 fs_quarter_alpha() {
    return float4(1.0f, 0.0f, 0.0f, 0.25f);
}

vertex float4 vs_wb(uint vid [[vertex_id]]) {
    float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? -3.0f : 1.0f);
    return float4(p, 0.0f, 1.0f);
}

fragment float4 fs_blue() {
    return float4(0.0f, 0.0f, 1.0f, 1.0f);
}

fragment float4 fs_green() {
    return float4(0.0f, 1.0f, 0.0f, 1.0f);
}

struct TileImg {
    float4 c [[color(0)]];
};

kernel void tile_paint_green(imageblock<TileImg, imageblock_layout_implicit> img,
                             ushort2 tid [[thread_position_in_threadgroup]]) {
    img.write(TileImg{ float4(0.0f, 1.0f, 0.0f, 1.0f) }, tid);
}

kernel void cs_noop(device uint *b [[buffer(0)]]) {
    b[0] = 1u;
}

kernel void k_t2(device uint *o [[buffer(0)]], uint id [[thread_position_in_grid]]) {
    o[id] = id;
}

kernel void cs_read_u32_slot30(device uint *out [[buffer(0)]],
                               constant uint &val [[buffer(30)]]) {
    out[0] = val;
}
