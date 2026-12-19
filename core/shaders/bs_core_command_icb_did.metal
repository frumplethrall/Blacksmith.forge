/*
 * Blacksmith/core/shaders/bs_core_command_icb_did.metal
 * Core Lane 4 (core_command): build-time AOT GPU-encoded DrawID ICB compaction kernels.
 */
#include <metal_stdlib>
using namespace metal;

struct IcbArg { command_buffer cmd_buf [[id(0)]]; };
struct IcbEncPc { uint stride_u32; uint entry_idx; uint flags; uint reserved; };
struct IcbFusedPc { uint max_cnt; uint valid_cnt; uint stride_u32; uint entry_idx; uint flags; uint icb_cap; uint pad0; uint pad1; };
struct DidBindBlock { device const uint *ptrs[31]; uint mask; uint draw_id_slot; };

static inline primitive_type decode_prim(uint p) {
    switch (p) {
        case 0u: return primitive_type::point;
        case 1u: return primitive_type::line;
        case 2u: return primitive_type::line_strip;
        case 4u: return primitive_type::triangle_strip;
        default: return primitive_type::triangle;
    }
}

static inline void bind_all(thread render_command &cmd, constant DidBindBlock &blk,
                            device const uint *did_buf, uint gid) {
    uint m = blk.mask;
    while (m != 0u) {
        uint b = ctz(m);
        m &= (m - 1u);
        cmd.set_vertex_buffer(blk.ptrs[b], b);
        cmd.set_fragment_buffer(blk.ptrs[b], b);
    }
    uint did_idx = (gid < 65536u) ? gid : 0u;
    if (blk.draw_id_slot < 31u) cmd.set_vertex_buffer(did_buf + did_idx * 4u, blk.draw_id_slot);
}

kernel void cs_encode_icb_did_idx(
    constant IcbArg &icb [[buffer(0)]],
    device const uint *raw_ind [[buffer(1)]],
    device const uint *ib_u32 [[buffer(2)]],
    constant IcbEncPc &pc [[buffer(3)]],
    device const uint *did_buf [[buffer(4)]],
    constant DidBindBlock &blk [[buffer(5)]],
    device const uint2 *ranges [[buffer(6)]],
    device const uint4 *meta [[buffer(7)]],
    device const uint *blk_cnt [[buffer(8)]],
    device const uint *blk_off [[buffer(9)]],
    uint tg_id [[threadgroup_position_in_grid]],
    uint lid [[thread_position_in_threadgroup]],
    uint simd_id [[simdgroup_index_in_threadgroup]],
    uint simd_lane [[thread_index_in_simdgroup]]) {
    if (blk_cnt[tg_id] == 0u) return;
    uint2 rng = ranges[pc.entry_idx];
    uint icb_base = rng.x;
    uint live_cap = rng.y;
    uint raw_cnt = meta[pc.entry_idx].x;
    uint gid = tg_id * 256u + lid;
    uint live = 0u, ic = 0u, inst = 0u, first_idx = 0u, base_inst = 0u;
    int base_vtx = 0;
    if (gid < raw_cnt) {
        device const uint *e = raw_ind + gid * pc.stride_u32;
        ic = e[0]; inst = e[1];
        if (ic != 0u && inst != 0u) {
            live = 1u;
            first_idx = e[2]; base_vtx = as_type<int>(e[3]); base_inst = e[4];
        }
    }
    uint lane_off = simd_prefix_exclusive_sum(live);
    uint sg_sum = simd_sum(live);
    threadgroup uint tg_sg[16];
    if (lid < 16u) tg_sg[lid] = 0u;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (simd_lane == 0u && simd_id < 16u) tg_sg[simd_id] = sg_sum;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lid == 0u) {
        uint run = 0u;
        for (uint k = 0u; k < 16u; k++) { uint v = tg_sg[k]; tg_sg[k] = run; run += v; }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (!live) return;
    uint dst_idx = blk_off[tg_id] + ((simd_id < 16u) ? tg_sg[simd_id] : 0u) + lane_off;
    if (dst_idx >= live_cap) return;
    render_command cmd(icb.cmd_buf, icb_base + dst_idx);
    bind_all(cmd, blk, did_buf, gid);
    primitive_type pt = decode_prim(pc.flags & 7u);
    if (pc.flags & 8u) {
        cmd.draw_indexed_primitives(pt, ic, ib_u32 + first_idx, inst, base_vtx, base_inst);
    } else {
        device const ushort *ib_u16 = reinterpret_cast<device const ushort *>(ib_u32);
        cmd.draw_indexed_primitives(pt, ic, ib_u16 + first_idx, inst, base_vtx, base_inst);
    }
}

kernel void cs_encode_icb_did_dir(
    constant IcbArg &icb [[buffer(0)]],
    device const uint *raw_ind [[buffer(1)]],
    device const uint *unused_ib [[buffer(2)]],
    constant IcbEncPc &pc [[buffer(3)]],
    device const uint *did_buf [[buffer(4)]],
    constant DidBindBlock &blk [[buffer(5)]],
    device const uint2 *ranges [[buffer(6)]],
    device const uint4 *meta [[buffer(7)]],
    device const uint *blk_cnt [[buffer(8)]],
    device const uint *blk_off [[buffer(9)]],
    uint tg_id [[threadgroup_position_in_grid]],
    uint lid [[thread_position_in_threadgroup]],
    uint simd_id [[simdgroup_index_in_threadgroup]],
    uint simd_lane [[thread_index_in_simdgroup]]) {
    (void)unused_ib;
    if (blk_cnt[tg_id] == 0u) return;
    uint2 rng = ranges[pc.entry_idx];
    uint icb_base = rng.x;
    uint live_cap = rng.y;
    uint raw_cnt = meta[pc.entry_idx].x;
    uint gid = tg_id * 256u + lid;
    uint live = 0u, vc = 0u, inst = 0u, first_vtx = 0u, base_inst = 0u;
    if (gid < raw_cnt) {
        device const uint *e = raw_ind + gid * pc.stride_u32;
        vc = e[0]; inst = e[1];
        if (vc != 0u && inst != 0u) {
            live = 1u;
            first_vtx = e[2]; base_inst = e[3];
        }
    }
    uint lane_off = simd_prefix_exclusive_sum(live);
    uint sg_sum = simd_sum(live);
    threadgroup uint tg_sg[16];
    if (lid < 16u) tg_sg[lid] = 0u;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (simd_lane == 0u && simd_id < 16u) tg_sg[simd_id] = sg_sum;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lid == 0u) {
        uint run = 0u;
        for (uint k = 0u; k < 16u; k++) { uint v = tg_sg[k]; tg_sg[k] = run; run += v; }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (!live) return;
    uint dst_idx = blk_off[tg_id] + ((simd_id < 16u) ? tg_sg[simd_id] : 0u) + lane_off;
    if (dst_idx >= live_cap) return;
    render_command cmd(icb.cmd_buf, icb_base + dst_idx);
    bind_all(cmd, blk, did_buf, gid);
    primitive_type pt = decode_prim(pc.flags & 7u);
    cmd.draw_primitives(pt, first_vtx, vc, inst, base_inst);
}

static inline uint did_fused_scan_alloc(
    device const uint *raw_ind, device const uint *cnt_buf,
    device atomic_uint *cursor, device uint2 *ranges, constant IcbFusedPc &pc,
    uint lid, uint simd_id, uint simd_lane,
    threadgroup uint *tg_sg, threadgroup uint &tg_base, threadgroup uint &tg_cap,
    thread uint &out_start, thread uint &out_dst) {
    uint req = min((pc.flags & 16u) ? min(cnt_buf[0], pc.max_cnt) : pc.max_cnt, pc.valid_cnt);
    uint chunk = (req + 255u) >> 8;
    uint start = lid * chunk;
    uint end = min(start + chunk, req);
    uint mask = 0u;
    for (uint g = start; g < end; g++) {
        device const uint *e = raw_ind + g * pc.stride_u32;
        if (e[0] != 0u && e[1] != 0u) mask |= (1u << (g - start));
    }
    uint my_live = popcount(mask);
    uint lane_off = simd_prefix_exclusive_sum(my_live);
    uint sg_sum = simd_sum(my_live);
    if (lid < 16u) tg_sg[lid] = 0u;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (simd_lane == 0u && simd_id < 16u) tg_sg[simd_id] = sg_sum;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (lid == 0u) {
        uint run = 0u;
        for (uint k = 0u; k < 16u; k++) { uint v = tg_sg[k]; tg_sg[k] = run; run += v; }
        uint base = 0u, cap = 0u;
        if (run > 0u) {
            uint prev = atomic_fetch_add_explicit(cursor, run, memory_order_relaxed);
            base = prev;
            cap = (prev < pc.icb_cap) ? min(run, pc.icb_cap - prev) : 0u;
        }
        ranges[pc.entry_idx] = uint2(base, cap);
        tg_base = base;
        tg_cap = cap;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    out_start = start;
    out_dst = ((simd_id < 16u) ? tg_sg[simd_id] : 0u) + lane_off;
    return mask;
}

kernel void cs_icb_did_fused_idx(
    constant IcbArg &icb [[buffer(0)]],
    device const uint *raw_ind [[buffer(1)]],
    device const uint *ib_u32 [[buffer(2)]],
    device const uint *cnt_buf [[buffer(3)]],
    device atomic_uint *cursor [[buffer(4)]],
    device uint2 *ranges [[buffer(5)]],
    constant IcbFusedPc &pc [[buffer(6)]],
    device const uint *did_buf [[buffer(7)]],
    constant DidBindBlock &blk [[buffer(8)]],
    uint lid [[thread_position_in_threadgroup]],
    uint simd_id [[simdgroup_index_in_threadgroup]],
    uint simd_lane [[thread_index_in_simdgroup]]) {
    threadgroup uint tg_sg[16]; threadgroup uint tg_base; threadgroup uint tg_cap;
    uint start = 0u, dst = 0u;
    uint mask = did_fused_scan_alloc(raw_ind, cnt_buf, cursor, ranges, pc, lid, simd_id, simd_lane, tg_sg, tg_base, tg_cap, start, dst);
    uint cap = tg_cap, base = tg_base;
    if (mask == 0u || cap == 0u) return;
    primitive_type pt = decode_prim(pc.flags & 7u);
    while (mask != 0u) {
        uint bit = ctz(mask); mask &= (mask - 1u);
        if (dst >= cap) break;
        uint gid = start + bit;
        device const uint *e = raw_ind + gid * pc.stride_u32;
        render_command cmd(icb.cmd_buf, base + dst);
        bind_all(cmd, blk, did_buf, gid);
        if (pc.flags & 8u) cmd.draw_indexed_primitives(pt, e[0], ib_u32 + e[2], e[1], as_type<int>(e[3]), e[4]);
        else cmd.draw_indexed_primitives(pt, e[0], reinterpret_cast<device const ushort *>(ib_u32) + e[2], e[1], as_type<int>(e[3]), e[4]);
        dst++;
    }
}

kernel void cs_icb_did_fused_dir(
    constant IcbArg &icb [[buffer(0)]],
    device const uint *raw_ind [[buffer(1)]],
    device const uint *unused_ib [[buffer(2)]],
    device const uint *cnt_buf [[buffer(3)]],
    device atomic_uint *cursor [[buffer(4)]],
    device uint2 *ranges [[buffer(5)]],
    constant IcbFusedPc &pc [[buffer(6)]],
    device const uint *did_buf [[buffer(7)]],
    constant DidBindBlock &blk [[buffer(8)]],
    uint lid [[thread_position_in_threadgroup]],
    uint simd_id [[simdgroup_index_in_threadgroup]],
    uint simd_lane [[thread_index_in_simdgroup]]) {
    (void)unused_ib;
    threadgroup uint tg_sg[16]; threadgroup uint tg_base; threadgroup uint tg_cap;
    uint start = 0u, dst = 0u;
    uint mask = did_fused_scan_alloc(raw_ind, cnt_buf, cursor, ranges, pc, lid, simd_id, simd_lane, tg_sg, tg_base, tg_cap, start, dst);
    uint cap = tg_cap, base = tg_base;
    if (mask == 0u || cap == 0u) return;
    primitive_type pt = decode_prim(pc.flags & 7u);
    while (mask != 0u) {
        uint bit = ctz(mask); mask &= (mask - 1u);
        if (dst >= cap) break;
        uint gid = start + bit;
        device const uint *e = raw_ind + gid * pc.stride_u32;
        render_command cmd(icb.cmd_buf, base + dst);
        bind_all(cmd, blk, did_buf, gid);
        cmd.draw_primitives(pt, e[2], e[0], e[1], e[3]);
        dst++;
    }
}
