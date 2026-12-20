#include <metal_stdlib>
#include <metal_raytracing>
using namespace metal;
using namespace metal::raytracing;

kernel void write_a(device uint *out_buf [[buffer(0)]], uint tid [[thread_position_in_grid]]) {
    if (tid < 256u) {
        out_buf[tid] = 0xCAFE0000u + tid;
    }
}

kernel void read_b_add1(const device uint *in_buf [[buffer(0)]],
                        device uint *out_buf [[buffer(1)]],
                        uint tid [[thread_position_in_grid]]) {
    if (tid < 256u) {
        out_buf[tid] = in_buf[tid] + 1u;
    }
}

struct SparseParams {
    uint tx;
    uint ty;
};

kernel void sparse_write(texture2d<float, access::write> tex [[texture(0)]],
                         device uint *sbuf [[buffer(0)]],
                         constant SparseParams &p [[buffer(1)]],
                         uint tid [[thread_position_in_grid]]) {
    if (tid == 0u) {
        tex.write(float4(42.0f / 255.0f, 137.0f / 255.0f, 211.0f / 255.0f, 1.0f), uint2(p.tx, p.ty));
    }
    if (tid < 256u) {
        sbuf[(2u * 65536u / 4u) + tid] = 0x5EA1ED00u + tid;
    }
}

kernel void sparse_read(texture2d<float, access::read> tex [[texture(0)]],
                        const device uint *sbuf [[buffer(0)]],
                        constant SparseParams &p [[buffer(1)]],
                        device uint *out_buf [[buffer(2)]],
                        uint tid [[thread_position_in_grid]]) {
    if (tid == 0u) {
        float4 mapped   = tex.read(uint2(p.tx, p.ty));
        float4 unmapped = tex.read(uint2(0u, 0u));
        out_buf[0] = (uint)round(mapped.r * 255.0f);
        out_buf[1] = (uint)round(mapped.g * 255.0f);
        out_buf[2] = (uint)round(mapped.b * 255.0f);
        out_buf[3] = (uint)round(mapped.a * 255.0f);
        out_buf[4] = (uint)round(unmapped.r * 255.0f);
        out_buf[5] = (uint)round(unmapped.g * 255.0f);
        out_buf[6] = (uint)round(unmapped.b * 255.0f);
        out_buf[7] = (uint)round(unmapped.a * 255.0f);
    }
    if (tid < 256u) {
        out_buf[8u + tid] = sbuf[(2u * 65536u / 4u) + tid];
    }
}

struct Views {
    texture2d<float> t0;
    texture2d<float> t1;
    texture2d<float> t2;
};

kernel void read_pool_views(const device Views *v [[buffer(0)]],
                            device uint *out_buf [[buffer(1)]],
                            uint tid [[thread_position_in_grid]]) {
    if (tid != 0u) {
        return;
    }
    float4 c0 = v->t0.read(uint2(2u, 2u));
    float4 c1 = v->t1.read(uint2(2u, 2u));
    float4 c2 = v->t2.read(uint2(2u, 2u));
    out_buf[0]  = (uint)round(c0.r * 255.0f); out_buf[1]  = (uint)round(c0.g * 255.0f);
    out_buf[2]  = (uint)round(c0.b * 255.0f); out_buf[3]  = (uint)round(c0.a * 255.0f);
    out_buf[4]  = (uint)round(c1.r * 255.0f); out_buf[5]  = (uint)round(c1.g * 255.0f);
    out_buf[6]  = (uint)round(c1.b * 255.0f); out_buf[7]  = (uint)round(c1.a * 255.0f);
    out_buf[8]  = (uint)round(c2.r * 255.0f); out_buf[9]  = (uint)round(c2.g * 255.0f);
    out_buf[10] = (uint)round(c2.b * 255.0f); out_buf[11] = (uint)round(c2.a * 255.0f);
}

struct PosVOut {
    float4 pos [[position]];
};

vertex PosVOut link_vs(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    PosVOut o;
    o.pos = float4(p[vid], 0.0f, 1.0f);
    return o;
}

fragment float4 link_fs(visible_function_table<float4()> vft [[buffer(0)]],
                        constant uint &fn_idx [[buffer(1)]]) {
    return vft[fn_idx]();
}

struct OccParams {
    float z;
    float r;
    float g;
    float b;
};

vertex PosVOut occ_vs(uint vid [[vertex_id]], constant OccParams &p [[buffer(0)]]) {
    float2 q[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    PosVOut o;
    o.pos = float4(q[vid], p.z, 1.0f);
    return o;
}

fragment float4 occ_fs(constant OccParams &p [[buffer(0)]]) {
    return float4(p.r, p.g, p.b, 1.0f);
}

struct TileColor {
    float4 color [[color(0)]];
};

kernel void tile_transform(imageblock<TileColor, imageblock_layout_implicit> img,
                           ushort2 lid [[thread_position_in_threadgroup]],
                           constant float4 &bias [[buffer(0)]],
                           threadgroup uint *scratch [[threadgroup(0)]]) {
    if (lid.x == 0u && lid.y == 0u) {
        scratch[0] = 1u;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    float4 c = img.read(lid).color;
    TileColor tc;
    tc.color = float4(1.0f - c.r, 1.0f - c.g, c.b + bias.b, 1.0f);
    img.write(tc, lid);
}

struct MvVOut {
    float4 pos [[position]];
    float4 color;
};

vertex MvVOut mv_vs(uint vid [[vertex_id]], uint amp_id [[amplification_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    MvVOut o;
    o.pos   = float4(p[vid], 0.0f, 1.0f);
    o.color = (amp_id == 0u) ? float4(1.0f, 0.0f, 0.0f, 1.0f) : float4(0.0f, 0.0f, 1.0f, 1.0f);
    return o;
}

fragment float4 mv_fs(MvVOut in [[stage_in]]) {
    return in.color;
}

vertex MvVOut vrs_vs(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    MvVOut o;
    o.pos   = float4(p[vid], 0.0f, 1.0f);
    o.color = float4(1.0f, 1.0f, 0.0f, 1.0f);
    return o;
}

kernel void fill_color(device float4 *col [[buffer(0)]], uint tid [[thread_position_in_grid]]) {
    if (tid == 0u) {
        col[0] = float4(0.2f, 0.8f, 0.6f, 1.0f);
    }
}

vertex PosVOut aq_vs(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    PosVOut o;
    o.pos = float4(p[vid], 0.0f, 1.0f);
    return o;
}

fragment float4 aq_fs(const device float4 *col [[buffer(0)]]) {
    return col[0];
}

kernel void cs_trace_empty(instance_acceleration_structure tlas [[buffer(0)]],
                           device uint *out [[buffer(1)]]) {
    ray r(float3(0.0f, 0.0f, -2.0f), float3(0.0f, 0.0f, 1.0f), 0.001f, 100.0f);
    intersector<triangle_data, instancing> isect;
    auto res = isect.intersect(r, tlas);
    out[0] = (res.type == intersection_type::none) ? 0x11111111u : 0xBAD00000u;
}

vertex float4 vs_c89(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    return float4(p[vid % 3u], 0.0f, 1.0f);
}

fragment float4 fs_c89(constant uint *u [[buffer(0)]],
                       texture3d<float> t3 [[texture(2)]],
                       sampler s [[sampler(0)]]) {
    return t3.sample(s, float3(0.5f)) + float4(float(u[0]) * 0.0f);
}

kernel void cs_c89(device uint *out [[buffer(0)]],
                   texture3d<float> t3 [[texture(2)]],
                   sampler s [[sampler(0)]]) {
    out[0] = (uint)(t3.sample(s, float3(0.5f), level(0.0f)).x * 255.0f) + 1u;
}

kernel void read_rgb_texbufs(texture_buffer<float, access::read> tb_rgb8  [[texture(0)]],
                             texture_buffer<float, access::read> tb_rgb16 [[texture(1)]],
                             texture_buffer<uint,  access::read> tb_rgb32u [[texture(2)]],
                             texture_buffer<float, access::read> tb_rgb32f [[texture(3)]],
                             device uint *out_buf [[buffer(0)]],
                             uint tid [[thread_position_in_grid]]) {
    if (tid != 0u) return;
    float4 c8  = tb_rgb8.read(1u);
    float4 c16 = tb_rgb16.read(1u);
    uint4  c3u = tb_rgb32u.read(1u);
    float4 c3f = tb_rgb32f.read(1u);
    out_buf[0]  = (uint)round(c8.r  * 255.0f); out_buf[1]  = (uint)round(c8.g  * 255.0f);
    out_buf[2]  = (uint)round(c8.b  * 255.0f); out_buf[3]  = (uint)round(c8.a  * 255.0f);
    out_buf[4]  = (uint)round(c16.r * 100.0f); out_buf[5]  = (uint)round(c16.g * 100.0f);
    out_buf[6]  = (uint)round(c16.b * 100.0f); out_buf[7]  = (uint)round(c16.a * 100.0f);
    out_buf[8]  = c3u.r; out_buf[9]  = c3u.g; out_buf[10] = c3u.b; out_buf[11] = c3u.a;
    out_buf[12] = (uint)round(c3f.r * 100.0f); out_buf[13] = (uint)round(c3f.g * 100.0f);
    out_buf[14] = (uint)round(c3f.b * 100.0f); out_buf[15] = (uint)round(c3f.a * 100.0f);
}

kernel void read_std_texbufs(texture_buffer<float, access::read> tb_rgba8 [[texture(0)]],
                             texture_buffer<float, access::read> tb_bgra8 [[texture(1)]],
                             texture_buffer<uint,  access::read> tb_r32u  [[texture(2)]],
                             texture_buffer<float, access::read> tb_f32x4 [[texture(3)]],
                             device uint *out_buf [[buffer(0)]],
                             uint tid [[thread_position_in_grid]]) {
    if (tid != 0u) return;
    float4 c0 = tb_rgba8.read(1u);
    float4 c1 = tb_bgra8.read(1u);
    uint4  c2 = tb_r32u.read(1u);
    float4 c3 = tb_f32x4.read(1u);
    out_buf[0]  = (uint)round(c0.r * 255.0f); out_buf[1]  = (uint)round(c0.g * 255.0f);
    out_buf[2]  = (uint)round(c0.b * 255.0f); out_buf[3]  = (uint)round(c0.a * 255.0f);
    out_buf[4]  = (uint)round(c1.r * 255.0f); out_buf[5]  = (uint)round(c1.g * 255.0f);
    out_buf[6]  = (uint)round(c1.b * 255.0f); out_buf[7]  = (uint)round(c1.a * 255.0f);
    out_buf[8]  = c2.r;
    out_buf[9]  = (uint)round(c3.r * 100.0f); out_buf[10] = (uint)round(c3.g * 100.0f);
    out_buf[11] = (uint)round(c3.b * 100.0f);
}

struct MinLodPoolArg {
    texture2d<float> t;
};

kernel void sample_min_lod_views(texture2d<float> v_base  [[texture(0)]],
                                 texture2d<float> v_clmp  [[texture(1)]],
                                 texture2d<float> v_frac  [[texture(2)]],
                                 const device MinLodPoolArg *vp [[buffer(0)]],
                                 device uint *out_buf [[buffer(1)]],
                                 sampler s [[sampler(0)]],
                                 uint tid [[thread_position_in_grid]]) {
    if (tid != 0u) return;
    float4 c0 = v_base.sample(s, float2(0.5f, 0.5f), level(0.0f));
    float4 c1 = v_clmp.sample(s, float2(0.5f, 0.5f), level(0.0f));
    float4 c2 = v_frac.sample(s, float2(0.5f, 0.5f), level(0.0f));
    float4 c3 = vp->t.sample(s,  float2(0.5f, 0.5f), level(0.0f));
    out_buf[0]  = (uint)round(c0.r * 255.0f); out_buf[1]  = (uint)round(c0.g * 255.0f);
    out_buf[2]  = (uint)round(c0.b * 255.0f); out_buf[3]  = (uint)round(c0.a * 255.0f);
    out_buf[4]  = (uint)round(c1.r * 255.0f); out_buf[5]  = (uint)round(c1.g * 255.0f);
    out_buf[6]  = (uint)round(c1.b * 255.0f); out_buf[7]  = (uint)round(c1.a * 255.0f);
    out_buf[8]  = (uint)round(c2.r * 255.0f); out_buf[9]  = (uint)round(c2.g * 255.0f);
    out_buf[10] = (uint)round(c2.b * 255.0f); out_buf[11] = (uint)round(c2.a * 255.0f);
    out_buf[12] = (uint)round(c3.r * 255.0f); out_buf[13] = (uint)round(c3.g * 255.0f);
    out_buf[14] = (uint)round(c3.b * 255.0f); out_buf[15] = (uint)round(c3.a * 255.0f);
}

struct CamMrtOut {
    float4 c0 [[color(0)]];
    float4 c1 [[color(1)]];
};

fragment CamMrtOut fs_cam_mrt() {
    CamMrtOut o;
    o.c0 = float4(1.0f, 0.0f, 0.0f, 1.0f);
    o.c1 = float4(0.0f, 1.0f, 0.0f, 1.0f);
    return o;
}

fragment float4 fs_cam_id() {
    return float4(0.0f, 0.0f, 1.0f, 1.0f);
}

vertex void vs_norast(uint vid [[vertex_id]]) {
    (void)vid;
}

using CamMeshOut = metal::mesh<PosVOut, void, 3, 1, metal::topology::triangle>;

[[mesh]] void mesh_cam(CamMeshOut out, uint tid [[thread_index_in_threadgroup]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    if (tid < 3u) {
        PosVOut v;
        v.pos = float4(p[tid], 0.0f, 1.0f);
        out.set_vertex(tid, v);
    }
    if (tid == 0u) {
        out.set_index(0u, 0u); out.set_index(1u, 1u); out.set_index(2u, 2u);
        out.set_primitive_count(1u);
    }
}

kernel void cs_read_tex_slot127(texture2d<float, access::read> tex [[texture(127)]],
                                device uint *out_buf [[buffer(0)]],
                                uint tid [[thread_position_in_grid]]) {
    if (tid != 0u) return;
    float4 c = tex.read(uint2(0u, 0u));
    out_buf[0] = (uint)round(c.r * 255.0f) | ((uint)round(c.g * 255.0f) << 8) |
                 ((uint)round(c.b * 255.0f) << 16) | ((uint)round(c.a * 255.0f) << 24);
}

struct HighVtxIn {
    float4 pos   [[attribute(20)]];
    float4 color [[attribute(21)]];
};

struct HighVtxOut {
    float4 pos [[position]];
    float4 color;
};

vertex HighVtxOut vs_high_vtx_attr20(HighVtxIn in [[stage_in]]) {
    HighVtxOut o;
    o.pos   = in.pos;
    o.color = in.color;
    return o;
}

fragment float4 fs_high_vtx_color(HighVtxOut in [[stage_in]]) {
    return in.color;
}

struct DualSrcOut {
    float4 c0 [[color(0), index(0)]];
    float4 c1 [[color(0), index(1)]];
};

struct Mrt2Out {
    float4 c0 [[color(0)]];
    float4 c1 [[color(1)]];
};

vertex float4 vs_dual_src_tri(uint vid [[vertex_id]]) {
    float2 p = float2((vid == 1u) ? 3.0f : -1.0f, (vid == 2u) ? 3.0f : -1.0f);
    return float4(p, 0.0f, 1.0f);
}

fragment DualSrcOut fs_dual_src_ok() {
    DualSrcOut o;
    o.c0 = float4(0.8f, 0.2f, 0.1f, 1.0f);
    o.c1 = float4(0.5f, 0.5f, 0.5f, 0.5f);
    return o;
}

fragment Mrt2Out fs_mrt_2() {
    Mrt2Out o;
    o.c0 = float4(0.2f, 0.8f, 0.3f, 1.0f);
    o.c1 = float4(0.1f, 0.2f, 0.9f, 1.0f);
    return o;
}
