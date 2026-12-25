/*
 * Blacksmith/smelter/src/bs_smelter_utils_expand.cpp
 * Layer 1b: Built-in GPU topology IB expander (TRIANGLE_FAN + 4 adjacency
 * topologies 5..9, direct + indirect) and YCbCr conversion AIR metallibs, plus
 * top-level build_util_metallib dispatcher (strictly acyclic -> smelter_utils_air).
 */
#include "bs_smelter_utils_internal.hpp"

namespace forge_air {
namespace {

ValueId emit_fan_read_idx(Module &mod, Builder &b, ValueId src, ValueId idx_kind,
                          ValueId sub_off, ValueId elem_idx) {
  ValueId res_al = b.alloca_entry(mod.ty_i32(), 4u);
  BlockId b_non = b.new_block(), b_c1 = b.new_block(), b_u8 = b.new_block();
  BlockId b_c2 = b.new_block(), b_u16 = b.new_block(), b_u32 = b.new_block(), b_done = b.new_block();
  ValueId sub64 = b.cast(Op::ZExt, sub_off, mod.ty_i64());
  ValueId idx64 = b.cast(Op::ZExt, elem_idx, mod.ty_i64());
  b.cond_br(b.icmp(ICmpPred::Eq, idx_kind, mod.c_i32(0)), b_non, b_c1);

  b.set_block(b_non);
  b.store(res_al, b.binop(Op::Add, sub_off, elem_idx), 4u);
  b.br(b_done);

  b.set_block(b_c1);
  b.cond_br(b.icmp(ICmpPred::Eq, idx_kind, mod.c_i32(1)), b_u8, b_c2);

  b.set_block(b_u8);
  ValueId v8 = emit_buf_load(mod, b, src, 1u, b.binop(Op::Add, sub64, idx64), mod.ty_i8(), 1u);
  b.store(res_al, b.cast(Op::ZExt, v8, mod.ty_i32()), 4u);
  b.br(b_done);

  b.set_block(b_c2);
  b.cond_br(b.icmp(ICmpPred::Eq, idx_kind, mod.c_i32(2)), b_u16, b_u32);

  b.set_block(b_u16);
  ValueId off16 = b.binop(Op::Add, sub64, b.binop(Op::Shl, idx64, mod.c_i64(1)));
  ValueId v16 = emit_buf_load(mod, b, src, 1u, off16, mod.ty_i16(), 2u);
  b.store(res_al, b.cast(Op::ZExt, v16, mod.ty_i32()), 4u);
  b.br(b_done);

  b.set_block(b_u32);
  ValueId off32 = b.binop(Op::Add, sub64, b.binop(Op::Shl, idx64, mod.c_i64(2)));
  b.store(res_al, emit_buf_load(mod, b, src, 1u, off32, mod.ty_i32(), 4u), 4u);
  b.br(b_done);

  b.set_block(b_done);
  return b.load(res_al, 4u);
}

void emit_fan_store_line(Module &mod, Builder &b, ValueId dst, ValueId dst_u32_off,
                         ValueId a, ValueId c1) {
  ValueId base = b.binop(Op::Shl, b.cast(Op::ZExt, dst_u32_off, mod.ty_i64()), mod.c_i64(2));
  emit_buf_store(mod, b, dst, 1u, base, a, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, base, mod.c_i64(4)), c1, 4u);
}

void emit_fan_store_tri(Module &mod, Builder &b, ValueId dst, ValueId dst_u32_off,
                        ValueId a, ValueId c1, ValueId c2) {
  ValueId base = b.binop(Op::Shl, b.cast(Op::ZExt, dst_u32_off, mod.ty_i64()), mod.c_i64(2));
  emit_buf_store(mod, b, dst, 1u, base, a, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, base, mod.c_i64(4)), c1, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, base, mod.c_i64(8)), c2, 4u);
}

ValueId emit_topo_decode(Module &mod, Builder &b, ValueId raw_rst) {
  ValueId t = b.binop(Op::And, b.binop(Op::LShr, raw_rst, mod.c_i32(4)), mod.c_i32(15));
  return b.select(b.icmp(ICmpPred::Eq, t, mod.c_i32(0)), mod.c_i32(5), t);
}

ValueId emit_topo_is_line(Module &mod, Builder &b, ValueId topo) {
  return b.binop(Op::Or, b.icmp(ICmpPred::Eq, topo, mod.c_i32(6)),
                 b.icmp(ICmpPred::Eq, topo, mod.c_i32(7)));
}

ValueId emit_topo_prim_count(Module &mod, Builder &b, ValueId in_cnt, ValueId topo) {
  ValueId c5 = b.select(b.icmp(ICmpPred::UGe, in_cnt, mod.c_i32(3)), b.binop(Op::Sub, in_cnt, mod.c_i32(2)), mod.c_i32(0));
  ValueId c6 = b.binop(Op::LShr, in_cnt, mod.c_i32(2));
  ValueId c7 = b.select(b.icmp(ICmpPred::UGe, in_cnt, mod.c_i32(4)), b.binop(Op::Sub, in_cnt, mod.c_i32(3)), mod.c_i32(0));
  ValueId c8 = b.binop(Op::UDiv, in_cnt, mod.c_i32(6));
  ValueId c9 = b.select(b.icmp(ICmpPred::UGe, in_cnt, mod.c_i32(6)),
                        b.binop(Op::LShr, b.binop(Op::Sub, in_cnt, mod.c_i32(4)), mod.c_i32(1)), mod.c_i32(0));
  ValueId p = b.select(b.icmp(ICmpPred::Eq, topo, mod.c_i32(6)), c6, c5);
  p = b.select(b.icmp(ICmpPred::Eq, topo, mod.c_i32(7)), c7, p);
  p = b.select(b.icmp(ICmpPred::Eq, topo, mod.c_i32(8)), c8, p);
  return b.select(b.icmp(ICmpPred::Eq, topo, mod.c_i32(9)), c9, p);
}

void emit_topo_par_prim(Module &mod, Builder &b, ValueId src, ValueId dst, ValueId idx_kind,
                        ValueId sub_off, ValueId gid, ValueId topo) {
  BlockId ln_bb = b.new_block(), tr_bb = b.new_block(), dn_bb = b.new_block();
  b.cond_br(emit_topo_is_line(mod, b, topo), ln_bb, tr_bb);

  b.set_block(ln_bb);
  ValueId is6 = b.icmp(ICmpPred::Eq, topo, mod.c_i32(6));
  ValueId i0  = b.binop(Op::Add, b.select(is6, b.binop(Op::Shl, gid, mod.c_i32(2)), gid), mod.c_i32(1));
  ValueId l0  = emit_fan_read_idx(mod, b, src, idx_kind, sub_off, i0);
  ValueId l1  = emit_fan_read_idx(mod, b, src, idx_kind, sub_off, b.binop(Op::Add, i0, mod.c_i32(1)));
  emit_fan_store_line(mod, b, dst, b.binop(Op::Shl, gid, mod.c_i32(1)), l0, l1);
  b.br(dn_bb);

  b.set_block(tr_bb);
  ValueId is8  = b.icmp(ICmpPred::Eq, topo, mod.c_i32(8));
  ValueId is9  = b.icmp(ICmpPred::Eq, topo, mod.c_i32(9));
  ValueId b6   = b.binop(Op::Mul, gid, mod.c_i32(6));
  ValueId b2   = b.binop(Op::Shl, gid, mod.c_i32(1));
  ValueId odd  = b.icmp(ICmpPred::Ne, b.binop(Op::And, gid, mod.c_i32(1)), mod.c_i32(0));
  ValueId t9_0 = b.select(odd, b.binop(Op::Add, b2, mod.c_i32(2)), b2);
  ValueId t9_1 = b.select(odd, b2, b.binop(Op::Add, b2, mod.c_i32(2)));
  ValueId t9_2 = b.binop(Op::Add, b2, mod.c_i32(4));
  ValueId k0 = b.select(is8, b6, b.select(is9, t9_0, b.binop(Op::Add, gid, mod.c_i32(1))));
  ValueId k1 = b.select(is8, b.binop(Op::Add, b6, mod.c_i32(2)),
                        b.select(is9, t9_1, b.binop(Op::Add, gid, mod.c_i32(2))));
  ValueId k2 = b.select(is8, b.binop(Op::Add, b6, mod.c_i32(4)), b.select(is9, t9_2, mod.c_i32(0)));
  ValueId v0 = emit_fan_read_idx(mod, b, src, idx_kind, sub_off, k0);
  ValueId v1 = emit_fan_read_idx(mod, b, src, idx_kind, sub_off, k1);
  ValueId v2 = emit_fan_read_idx(mod, b, src, idx_kind, sub_off, k2);
  emit_fan_store_tri(mod, b, dst, b.binop(Op::Mul, gid, mod.c_i32(3)), v0, v1, v2);
  b.br(dn_bb);

  b.set_block(dn_bb);
}

struct SerialExpandState {
  ValueId sub_al;
  ValueId a_al;
  ValueId b_al;
  ValueId c_al;
  ValueId ot_al;
};

void emit_serial_step_fan(Module &mod, Builder &b, ValueId dst, ValueId dst_base_u32,
                          ValueId max_prims, ValueId v, const SerialExpandState &st) {
  BlockId s0 = b.new_block(), ns0 = b.new_block(), s1 = b.new_block();
  BlockId em = b.new_block(), wr = b.new_block(), dn = b.new_block();
  ValueId sl = b.load(st.sub_al, 4u);
  b.cond_br(b.icmp(ICmpPred::Eq, sl, mod.c_i32(0)), s0, ns0);
  b.set_block(s0); b.store(st.a_al, v, 4u); b.store(st.sub_al, mod.c_i32(1), 4u); b.br(dn);
  b.set_block(ns0); b.cond_br(b.icmp(ICmpPred::Eq, sl, mod.c_i32(1)), s1, em);
  b.set_block(s1); b.store(st.b_al, v, 4u); b.store(st.sub_al, mod.c_i32(2), 4u); b.br(dn);
  b.set_block(em);
  ValueId ot = b.load(st.ot_al, 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, ot, max_prims), wr, dn);
  b.set_block(wr);
  ValueId uoff = b.binop(Op::Add, dst_base_u32, b.binop(Op::Mul, ot, mod.c_i32(3)));
  emit_fan_store_tri(mod, b, dst, uoff, b.load(st.b_al, 4u), v, b.load(st.a_al, 4u));
  b.store(st.ot_al, b.binop(Op::Add, ot, mod.c_i32(1)), 4u);
  b.store(st.b_al, v, 4u);
  b.br(dn);
  b.set_block(dn);
}

void emit_serial_step_line_adj(Module &mod, Builder &b, ValueId dst, ValueId dst_base_u32,
                               ValueId max_prims, ValueId topo, ValueId v, const SerialExpandState &st) {
  BlockId s0 = b.new_block(), ns0 = b.new_block(), s1 = b.new_block(), ns1 = b.new_block();
  BlockId s2 = b.new_block(), em = b.new_block(), wr = b.new_block(), adv = b.new_block(), dn = b.new_block();
  ValueId sl = b.load(st.sub_al, 4u);
  b.cond_br(b.icmp(ICmpPred::Eq, sl, mod.c_i32(0)), s0, ns0);
  b.set_block(s0); b.store(st.sub_al, mod.c_i32(1), 4u); b.br(dn);
  b.set_block(ns0); b.cond_br(b.icmp(ICmpPred::Eq, sl, mod.c_i32(1)), s1, ns1);
  b.set_block(s1); b.store(st.a_al, v, 4u); b.store(st.sub_al, mod.c_i32(2), 4u); b.br(dn);
  b.set_block(ns1); b.cond_br(b.icmp(ICmpPred::Eq, sl, mod.c_i32(2)), s2, em);
  b.set_block(s2); b.store(st.b_al, v, 4u); b.store(st.sub_al, mod.c_i32(3), 4u); b.br(dn);
  b.set_block(em);
  ValueId ot = b.load(st.ot_al, 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, ot, max_prims), wr, adv);
  b.set_block(wr);
  ValueId uoff = b.binop(Op::Add, dst_base_u32, b.binop(Op::Shl, ot, mod.c_i32(1)));
  emit_fan_store_line(mod, b, dst, uoff, b.load(st.a_al, 4u), b.load(st.b_al, 4u));
  b.store(st.ot_al, b.binop(Op::Add, ot, mod.c_i32(1)), 4u);
  b.br(adv);
  b.set_block(adv);
  ValueId is6 = b.icmp(ICmpPred::Eq, topo, mod.c_i32(6));
  b.store(st.a_al, b.load(st.b_al, 4u), 4u);
  b.store(st.b_al, v, 4u);
  b.store(st.sub_al, b.select(is6, mod.c_i32(0), mod.c_i32(3)), 4u);
  b.br(dn);
  b.set_block(dn);
}

void emit_serial_step_tri_adj(Module &mod, Builder &b, ValueId dst, ValueId dst_base_u32,
                              ValueId max_prims, ValueId topo, ValueId v, const SerialExpandState &st) {
  BlockId s0 = b.new_block(), ns0 = b.new_block(), s2 = b.new_block(), ns2 = b.new_block();
  BlockId ev = b.new_block(), od = b.new_block(), wr = b.new_block(), adv = b.new_block(), dn = b.new_block();
  ValueId sl = b.load(st.sub_al, 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, sl, mod.c_i32(2)), s0, ns0);
  b.set_block(s0);
  b.store(st.a_al, b.select(b.icmp(ICmpPred::Eq, sl, mod.c_i32(0)), v, b.load(st.a_al, 4u)), 4u);
  b.store(st.sub_al, b.binop(Op::Add, sl, mod.c_i32(1)), 4u);
  b.br(dn);
  b.set_block(ns0); b.cond_br(b.icmp(ICmpPred::ULt, sl, mod.c_i32(4)), s2, ns2);
  b.set_block(s2);
  b.store(st.b_al, b.select(b.icmp(ICmpPred::Eq, sl, mod.c_i32(2)), v, b.load(st.b_al, 4u)), 4u);
  b.store(st.sub_al, b.binop(Op::Add, sl, mod.c_i32(1)), 4u);
  b.br(dn);
  b.set_block(ns2); b.cond_br(b.icmp(ICmpPred::Eq, b.binop(Op::And, sl, mod.c_i32(1)), mod.c_i32(0)), ev, od);
  b.set_block(ev); b.store(st.c_al, v, 4u); b.store(st.sub_al, b.binop(Op::Add, sl, mod.c_i32(1)), 4u); b.br(dn);
  b.set_block(od);
  ValueId ot = b.load(st.ot_al, 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, ot, max_prims), wr, adv);
  b.set_block(wr);
  ValueId is9 = b.icmp(ICmpPred::Eq, topo, mod.c_i32(9));
  ValueId pid = b.binop(Op::LShr, b.binop(Op::Sub, sl, mod.c_i32(5)), mod.c_i32(1));
  ValueId odd = b.binop(Op::And, is9, b.icmp(ICmpPred::Ne, b.binop(Op::And, pid, mod.c_i32(1)), mod.c_i32(0)));
  ValueId av = b.load(st.a_al, 4u), bv = b.load(st.b_al, 4u), cv = b.load(st.c_al, 4u);
  ValueId uoff = b.binop(Op::Add, dst_base_u32, b.binop(Op::Mul, ot, mod.c_i32(3)));
  emit_fan_store_tri(mod, b, dst, uoff, b.select(odd, bv, av), b.select(odd, av, bv), cv);
  b.store(st.ot_al, b.binop(Op::Add, ot, mod.c_i32(1)), 4u);
  b.br(adv);
  b.set_block(adv);
  ValueId is8 = b.icmp(ICmpPred::Eq, topo, mod.c_i32(8));
  b.store(st.a_al, b.load(st.b_al, 4u), 4u);
  b.store(st.b_al, b.load(st.c_al, 4u), 4u);
  b.store(st.sub_al, b.select(is8, mod.c_i32(0), b.binop(Op::Add, sl, mod.c_i32(1))), 4u);
  b.br(dn);
  b.set_block(dn);
}

void emit_topo_pad_serial(Module &mod, Builder &b, ValueId dst, ValueId dst_base_u32,
                          ValueId max_prims, ValueId topo, ValueId ot_al) {
  ValueId is_ln = emit_topo_is_line(mod, b, topo);
  BlockId plp = b.new_block(), pbd = b.new_block(), pln = b.new_block(), ptr = b.new_block(), pdone = b.new_block();
  b.br(plp);
  b.set_block(plp);
  ValueId pt = b.load(ot_al, 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, pt, max_prims), pbd, pdone);
  b.set_block(pbd);
  b.cond_br(is_ln, pln, ptr);
  b.set_block(pln);
  emit_fan_store_line(mod, b, dst, b.binop(Op::Add, dst_base_u32, b.binop(Op::Shl, pt, mod.c_i32(1))),
                      mod.c_i32(-1), mod.c_i32(-1));
  b.store(ot_al, b.binop(Op::Add, pt, mod.c_i32(1)), 4u);
  b.br(plp);
  b.set_block(ptr);
  emit_fan_store_tri(mod, b, dst, b.binop(Op::Add, dst_base_u32, b.binop(Op::Mul, pt, mod.c_i32(3))),
                     mod.c_i32(-1), mod.c_i32(-1), mod.c_i32(-1));
  b.store(ot_al, b.binop(Op::Add, pt, mod.c_i32(1)), 4u);
  b.br(plp);
  b.set_block(pdone);
}

ValueId emit_topo_expand_serial(Module &mod, Builder &b, ValueId src, ValueId dst,
                                ValueId dst_base_u32, ValueId in_cnt, ValueId idx_kind,
                                ValueId sub_off, ValueId first_elem, ValueId prim_restart,
                                ValueId topo, ValueId max_prims, bool pad_to_max) {
  ValueId i_al = b.alloca_entry(mod.ty_i32(), 4u);
  SerialExpandState st = {
      b.alloca_entry(mod.ty_i32(), 4u), b.alloca_entry(mod.ty_i32(), 4u),
      b.alloca_entry(mod.ty_i32(), 4u), b.alloca_entry(mod.ty_i32(), 4u),
      b.alloca_entry(mod.ty_i32(), 4u),
  };
  b.store(i_al, mod.c_i32(0), 4u);      b.store(st.sub_al, mod.c_i32(0), 4u);
  b.store(st.a_al, mod.c_i32(0), 4u);   b.store(st.b_al, mod.c_i32(0), 4u);
  b.store(st.c_al, mod.c_i32(0), 4u);   b.store(st.ot_al, mod.c_i32(0), 4u);

  ValueId rval = b.select(b.icmp(ICmpPred::Eq, idx_kind, mod.c_i32(1)), mod.c_i32(0xFF),
                 b.select(b.icmp(ICmpPred::Eq, idx_kind, mod.c_i32(2)), mod.c_i32(0xFFFF), mod.c_i32(-1)));
  ValueId rst_topo = b.binop(Op::Or, b.icmp(ICmpPred::Eq, topo, mod.c_i32(5)),
                     b.binop(Op::Or, b.icmp(ICmpPred::Eq, topo, mod.c_i32(7)),
                                     b.icmp(ICmpPred::Eq, topo, mod.c_i32(9))));
  ValueId rst_on = b.binop(Op::And, rst_topo,
                   b.binop(Op::And, b.icmp(ICmpPred::Ne, prim_restart, mod.c_i32(0)),
                                    b.icmp(ICmpPred::Ne, idx_kind, mod.c_i32(0))));
  BlockId lp = b.new_block(), bd = b.new_block(), rst_bb = b.new_block(), nr_bb = b.new_block();
  BlockId fn_bb = b.new_block(), nf_bb = b.new_block(), ln_bb = b.new_block(), ta_bb = b.new_block();
  BlockId nxt_bb = b.new_block(), after_bb = b.new_block();
  b.br(lp);

  b.set_block(lp);
  ValueId cur_i = b.load(i_al, 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, cur_i, in_cnt), bd, after_bb);

  b.set_block(bd);
  ValueId v = emit_fan_read_idx(mod, b, src, idx_kind, sub_off, b.binop(Op::Add, first_elem, cur_i));
  b.cond_br(b.binop(Op::And, rst_on, b.icmp(ICmpPred::Eq, v, rval)), rst_bb, nr_bb);

  b.set_block(rst_bb); b.store(st.sub_al, mod.c_i32(0), 4u); b.br(nxt_bb);

  b.set_block(nr_bb); b.cond_br(b.icmp(ICmpPred::Eq, topo, mod.c_i32(5)), fn_bb, nf_bb);
  b.set_block(fn_bb); emit_serial_step_fan(mod, b, dst, dst_base_u32, max_prims, v, st); b.br(nxt_bb);
  b.set_block(nf_bb); b.cond_br(emit_topo_is_line(mod, b, topo), ln_bb, ta_bb);
  b.set_block(ln_bb); emit_serial_step_line_adj(mod, b, dst, dst_base_u32, max_prims, topo, v, st); b.br(nxt_bb);
  b.set_block(ta_bb); emit_serial_step_tri_adj(mod, b, dst, dst_base_u32, max_prims, topo, v, st); b.br(nxt_bb);

  b.set_block(nxt_bb);
  b.store(i_al, b.binop(Op::Add, cur_i, mod.c_i32(1)), 4u);
  b.br(lp);

  b.set_block(after_bb);
  ValueId final_ot = b.load(st.ot_al, 4u);
  if (pad_to_max) emit_topo_pad_serial(mod, b, dst, dst_base_u32, max_prims, topo, st.ot_al);
  return final_ot;
}

void add_fan_direct_entry(Module &mod, const bs_smelter_util_cfg_t *cfg) {
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u), i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_expand_fan_ib", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_con, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 1u, 1u, "uchar", "src_ib"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, true, 4u, 4u, "uint", "dst_ib"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 2u, false, 16u, 16u, "uint4", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), par_bb = b.new_block(), par_do = b.new_block();
  BlockId ser_bb = b.new_block(), ser_do = b.new_block(), exit_bb = b.new_block();

  ValueId src = b.param(0u), dst = b.param(1u), pc = b.param(2u);
  ValueId gid = b.extract_elt(b.param(3u), 0u);
  ValueId in_cnt   = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  ValueId idx_kind = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  ValueId sub_off  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8), mod.ty_i32(), 4u);
  ValueId raw_rst  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(12), mod.ty_i32(), 4u);
  ValueId prim_rst = b.binop(Op::And, raw_rst, mod.c_i32(1));
  ValueId topo     = emit_topo_decode(mod, b, raw_rst);
  ValueId prim_cnt = emit_topo_prim_count(mod, b, in_cnt, topo);
  b.cond_br(b.icmp(ICmpPred::Eq, prim_cnt, mod.c_i32(0)), exit_bb, work_bb);

  b.set_block(work_bb);
  ValueId use_ser = b.binop(Op::And, b.icmp(ICmpPred::Ne, prim_rst, mod.c_i32(0)),
                            b.icmp(ICmpPred::Ne, idx_kind, mod.c_i32(0)));
  b.cond_br(use_ser, ser_bb, par_bb);

  b.set_block(par_bb);
  b.cond_br(b.icmp(ICmpPred::ULt, gid, prim_cnt), par_do, exit_bb);

  b.set_block(par_do);
  emit_topo_par_prim(mod, b, src, dst, idx_kind, sub_off, gid, topo);
  b.br(exit_bb);

  b.set_block(ser_bb);
  b.cond_br(b.icmp(ICmpPred::Eq, gid, mod.c_i32(0)), ser_do, exit_bb);

  b.set_block(ser_do);
  (void)emit_topo_expand_serial(mod, b, src, dst, mod.c_i32(0), in_cnt, idx_kind,
                                sub_off, mod.c_i32(0), prim_rst, topo, prim_cnt, true);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

void add_fan_ind_entry(Module &mod, const bs_smelter_util_cfg_t *cfg) {
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u), i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_expand_fan_ind", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_dev, i8p_con, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 1u, 1u, "uchar", "src_ib"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, false, 4u, 4u, "uint", "src_ind"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, true, 4u, 4u, "uint", "dst_scratch"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 2u, false, 32u, 4u, "FanIndPC", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), idx_bb = b.new_block(), non_bb = b.new_block();
  BlockId exp_chk = b.new_block(), exp_do = b.new_block(), wr_bb = b.new_block(), exit_bb = b.new_block();

  ValueId src_ib = b.param(0u), src_ind = b.param(1u), dst = b.param(2u), pc = b.param(3u);
  ValueId di = b.extract_elt(b.param(4u), 0u);
  ValueId dcnt = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::UGe, di, dcnt), exit_bb, work_bb);

  b.set_block(work_bb);
  ValueId stride = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  ValueId ikind  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8), mod.ty_i32(), 4u);
  ValueId ib_sub = emit_buf_load(mod, b, pc, 2u, mod.c_i32(12), mod.ty_i32(), 4u);
  ValueId max_tr = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_i32(), 4u);
  ValueId raw_r  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(20), mod.ty_i32(), 4u);
  ValueId dib_u  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(24), mod.ty_i32(), 4u);
  ValueId ind_so = emit_buf_load(mod, b, pc, 2u, mod.c_i32(28), mod.ty_i32(), 4u);
  ValueId prst   = b.binop(Op::And, raw_r, mod.c_i32(1));
  ValueId topo   = emit_topo_decode(mod, b, raw_r);
  ValueId out_v  = b.select(emit_topo_is_line(mod, b, topo), mod.c_i32(2), mod.c_i32(3));

  ValueId sb = b.binop(Op::Add, b.cast(Op::ZExt, ind_so, mod.ty_i64()),
                       b.binop(Op::Mul, b.cast(Op::ZExt, di, mod.ty_i64()), b.cast(Op::ZExt, stride, mod.ty_i64())));
  ValueId raw_c = emit_buf_load(mod, b, src_ind, 1u, sb, mod.ty_i32(), 4u);
  ValueId inst  = emit_buf_load(mod, b, src_ind, 1u, b.binop(Op::Add, sb, mod.c_i64(4)), mod.ty_i32(), 4u);
  ValueId fel   = emit_buf_load(mod, b, src_ind, 1u, b.binop(Op::Add, sb, mod.c_i64(8)), mod.ty_i32(), 4u);
  ValueId w3    = emit_buf_load(mod, b, src_ind, 1u, b.binop(Op::Add, sb, mod.c_i64(12)), mod.ty_i32(), 4u);
  ValueId voff_al = b.alloca_entry(mod.ty_i32(), 4u), finst_al = b.alloca_entry(mod.ty_i32(), 4u);
  ValueId ot_al   = b.alloca_entry(mod.ty_i32(), 4u);
  b.store(ot_al, mod.c_i32(0), 4u);
  b.cond_br(b.icmp(ICmpPred::Ne, ikind, mod.c_i32(0)), idx_bb, non_bb);

  b.set_block(idx_bb);
  b.store(voff_al, w3, 4u);
  b.store(finst_al, emit_buf_load(mod, b, src_ind, 1u, b.binop(Op::Add, sb, mod.c_i64(16)), mod.ty_i32(), 4u), 4u);
  b.br(exp_chk);

  b.set_block(non_bb);
  b.store(voff_al, mod.c_i32(0), 4u); b.store(finst_al, w3, 4u); b.br(exp_chk);

  b.set_block(exp_chk);
  ValueId idx_start = b.binop(Op::Mul, di, b.binop(Op::Mul, max_tr, out_v));
  ValueId active = b.binop(Op::And, b.icmp(ICmpPred::UGt, emit_topo_prim_count(mod, b, raw_c, topo), mod.c_i32(0)),
                   b.binop(Op::And, b.icmp(ICmpPred::Ne, inst, mod.c_i32(0)), b.icmp(ICmpPred::Ne, max_tr, mod.c_i32(0))));
  b.cond_br(active, exp_do, wr_bb);

  b.set_block(exp_do);
  ValueId ot = emit_topo_expand_serial(mod, b, src_ib, dst, b.binop(Op::Add, dib_u, idx_start),
                                       raw_c, ikind, ib_sub, fel, prst, topo, max_tr, false);
  b.store(ot_al, ot, 4u); b.br(wr_bb);

  b.set_block(wr_bb);
  ValueId fin_ot = b.load(ot_al, 4u);
  ValueId out_ic = b.binop(Op::Mul, fin_ot, out_v);
  ValueId out_in = b.select(b.icmp(ICmpPred::Ne, fin_ot, mod.c_i32(0)), inst, mod.c_i32(0));
  ValueId db = b.binop(Op::Mul, b.cast(Op::ZExt, di, mod.ty_i64()), mod.c_i64(20));
  emit_buf_store(mod, b, dst, 1u, db, out_ic, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, db, mod.c_i64(4)),  out_in, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, db, mod.c_i64(8)),  idx_start, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, db, mod.c_i64(12)), b.load(voff_al, 4u), 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, db, mod.c_i64(16)), b.load(finst_al, 4u), 4u);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

bs_mem::Vec<uint8_t> build_fan_ib_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  add_fan_direct_entry(mod, cfg);
  add_fan_ind_entry(mod, cfg);
  return emit_metallib(mod);
}

struct YcbcrEntrySpec {
  const char *name;
  bool        src_arr;
  bool        dst_arr;
};

struct YcbcrAxisTaps {
  ValueId i0;
  ValueId i1;
  ValueId w1;
};

ParamMeta make_ycbcr_tex_pm(uint32_t loc, bool arrayed, bool writable, const char *aname) {
  ParamMeta pm;
  pm.kind       = arrayed ? ParamKind::Texture2DArray : ParamKind::Texture2D;
  pm.location   = loc;
  pm.tex_access = writable ? 2u : 1u;
  pm.type_name  = arrayed ? (writable ? "texture2d_array<float, write>" : "texture2d_array<float, read>")
                          : (writable ? "texture2d<float, write>" : "texture2d<float, read>");
  pm.arg_name   = aname;
  return pm;
}

ValueId emit_ycbcr_clamp_i32(Module &mod, Builder &b, ValueId v, ValueId hi_excl) {
  ValueId max_v = b.binop(Op::Sub, hi_excl, mod.c_i32(1));
  ValueId lo_ok = b.select(b.icmp(ICmpPred::SLt, v, mod.c_i32(0)), mod.c_i32(0), v);
  return b.select(b.icmp(ICmpPred::SGt, lo_ok, max_v), max_v, lo_ok);
}

YcbcrAxisTaps emit_ycbcr_axis_taps(Module &mod, Builder &b, ValueId coord, ValueId cdim,
                                   ValueId is_sub, ValueId is_mid, ValueId is_lin) {
  ValueId half = b.binop(Op::LShr, coord, mod.c_i32(1));
  ValueId odd  = b.icmp(ICmpPred::Ne, b.binop(Op::And, coord, mod.c_i32(1)), mod.c_i32(0));
  ValueId mid_i0 = b.select(odd, half, b.binop(Op::Sub, half, mod.c_i32(1)));
  ValueId mid_i1 = b.select(odd, b.binop(Op::Add, half, mod.c_i32(1)), half);
  ValueId mid_w1 = b.select(odd, mod.c_float(0.25f), mod.c_float(0.75f));
  ValueId cos_i1 = b.binop(Op::Add, half, mod.c_i32(1));
  ValueId cos_w1 = b.select(odd, mod.c_float(0.5f), mod.c_float(0.0f));
  ValueId lin_i0 = b.select(is_mid, mid_i0, half);
  ValueId lin_i1 = b.select(is_mid, mid_i1, cos_i1);
  ValueId lin_w1 = b.select(is_mid, mid_w1, cos_w1);
  ValueId sub_i0 = b.select(is_lin, lin_i0, half);
  ValueId sub_i1 = b.select(is_lin, lin_i1, half);
  ValueId sub_w1 = b.select(is_lin, lin_w1, mod.c_float(0.0f));
  ValueId raw_i0 = b.select(is_sub, sub_i0, coord);
  ValueId raw_i1 = b.select(is_sub, sub_i1, coord);
  return {
      emit_ycbcr_clamp_i32(mod, b, raw_i0, cdim),
      emit_ycbcr_clamp_i32(mod, b, raw_i1, cdim),
      b.select(is_sub, sub_w1, mod.c_float(0.0f)),
  };
}

ValueId emit_ycbcr_read_cbcr(Module &mod, Builder &b, bool src_arr,
                             ValueId tex0, ValueId tex1, ValueId tex2,
                             ValueId layout, ValueId cx, ValueId cy,
                             ValueId slice, ValueId mip) {
  ValueId xy = b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_i2()), cx, 0u), cy, 1u);
  ValueId res_al = b.alloca_entry(mod.ty_f2(), 8u);
  BlockId b_3p = b.new_block(), b_not3 = b.new_block(), b_2p = b.new_block();
  BlockId b_pk = b.new_block(), b_done = b.new_block();
  b.cond_br(b.icmp(ICmpPred::Eq, layout, mod.c_i32(2)), b_3p, b_not3);

  b.set_block(b_3p);
  ValueId u3 = b.extract_elt(b.read_tex_generic(1u, src_arr, false, 0u, 1u, tex1, xy, slice, mod.c_i32(0), mip), 0u);
  ValueId v3 = b.extract_elt(b.read_tex_generic(1u, src_arr, false, 0u, 1u, tex2, xy, slice, mod.c_i32(0), mip), 0u);
  b.store(res_al, b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_f2()), v3, 0u), u3, 1u), 8u);
  b.br(b_done);

  b.set_block(b_not3);
  b.cond_br(b.icmp(ICmpPred::Eq, layout, mod.c_i32(1)), b_2p, b_pk);

  b.set_block(b_2p);
  ValueId uv2 = b.read_tex_generic(1u, src_arr, false, 0u, 1u, tex1, xy, slice, mod.c_i32(0), mip);
  ValueId cr2 = b.extract_elt(uv2, 1u), cb2 = b.extract_elt(uv2, 0u);
  b.store(res_al, b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_f2()), cr2, 0u), cb2, 1u), 8u);
  b.br(b_done);

  b.set_block(b_pk);
  ValueId pk = b.read_tex_generic(1u, src_arr, false, 0u, 1u, tex0, xy, slice, mod.c_i32(0), mip);
  ValueId is_g8 = b.icmp(ICmpPred::Eq, layout, mod.c_i32(3));
  ValueId crp = b.select(is_g8, b.extract_elt(pk, 3u), b.extract_elt(pk, 2u));
  ValueId cbp = b.select(is_g8, b.extract_elt(pk, 1u), b.extract_elt(pk, 0u));
  b.store(res_al, b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_f2()), crp, 0u), cbp, 1u), 8u);
  b.br(b_done);

  b.set_block(b_done);
  return b.load(res_al, 8u);
}

ValueId emit_ycbcr_lerp_f2(Module &mod, Builder &b, ValueId a, ValueId c, ValueId t) {
  ValueId t2 = b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_f2()), t, 0u), t, 1u);
  return b.binop(Op::FAdd, a, b.binop(Op::FMul, b.binop(Op::FSub, c, a), t2));
}

ValueId emit_ycbcr_reconstruct_cbcr(Module &mod, Builder &b, bool src_arr,
                                    ValueId tex0, ValueId tex1, ValueId tex2,
                                    ValueId layout, ValueId flags, ValueId x, ValueId y,
                                    ValueId cw, ValueId ch, ValueId slice, ValueId mip) {
  ValueId sub_x = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(1)), mod.c_i32(0));
  ValueId sub_y = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(2)), mod.c_i32(0));
  ValueId mid_x = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(4)), mod.c_i32(0));
  ValueId mid_y = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(8)), mod.c_i32(0));
  ValueId lin   = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(16)), mod.c_i32(0));
  YcbcrAxisTaps tx = emit_ycbcr_axis_taps(mod, b, x, cw, sub_x, mid_x, lin);
  YcbcrAxisTaps ty = emit_ycbcr_axis_taps(mod, b, y, ch, sub_y, mid_y, lin);

  ValueId out_al = b.alloca_entry(mod.ty_f2(), 8u);
  BlockId b_lin = b.new_block(), b_near = b.new_block(), b_done = b.new_block();
  ValueId do_lin = b.binop(Op::And, lin, b.binop(Op::Or, sub_x, sub_y));
  b.cond_br(do_lin, b_lin, b_near);

  b.set_block(b_near);
  b.store(out_al, emit_ycbcr_read_cbcr(mod, b, src_arr, tex0, tex1, tex2, layout, tx.i0, ty.i0, slice, mip), 8u);
  b.br(b_done);

  b.set_block(b_lin);
  ValueId s00 = emit_ycbcr_read_cbcr(mod, b, src_arr, tex0, tex1, tex2, layout, tx.i0, ty.i0, slice, mip);
  ValueId s10 = emit_ycbcr_read_cbcr(mod, b, src_arr, tex0, tex1, tex2, layout, tx.i1, ty.i0, slice, mip);
  ValueId s01 = emit_ycbcr_read_cbcr(mod, b, src_arr, tex0, tex1, tex2, layout, tx.i0, ty.i1, slice, mip);
  ValueId s11 = emit_ycbcr_read_cbcr(mod, b, src_arr, tex0, tex1, tex2, layout, tx.i1, ty.i1, slice, mip);
  ValueId top = emit_ycbcr_lerp_f2(mod, b, s00, s10, tx.w1);
  ValueId bot = emit_ycbcr_lerp_f2(mod, b, s01, s11, tx.w1);
  b.store(out_al, emit_ycbcr_lerp_f2(mod, b, top, bot, ty.w1), 8u);
  b.br(b_done);

  b.set_block(b_done);
  return b.load(out_al, 8u);
}

ValueId emit_ycbcr_swizzle_ch(Module &mod, Builder &b, ValueId sw, ValueId ident,
                              ValueId r, ValueId g, ValueId bl, ValueId a) {
  ValueId v = b.select(b.icmp(ICmpPred::Eq, sw, mod.c_i32(1)), mod.c_float(0.0f), ident);
  v = b.select(b.icmp(ICmpPred::Eq, sw, mod.c_i32(2)), mod.c_float(1.0f), v);
  v = b.select(b.icmp(ICmpPred::Eq, sw, mod.c_i32(3)), r, v);
  v = b.select(b.icmp(ICmpPred::Eq, sw, mod.c_i32(4)), g, v);
  v = b.select(b.icmp(ICmpPred::Eq, sw, mod.c_i32(5)), bl, v);
  return b.select(b.icmp(ICmpPred::Eq, sw, mod.c_i32(6)), a, v);
}

ValueId emit_ycbcr_apply_swizzle(Module &mod, Builder &b, ValueId rgba, ValueId pack) {
  ValueId r = b.extract_elt(rgba, 0u), g = b.extract_elt(rgba, 1u);
  ValueId bl = b.extract_elt(rgba, 2u), a = b.extract_elt(rgba, 3u);
  ValueId sr = emit_ycbcr_swizzle_ch(mod, b, b.binop(Op::And, pack, mod.c_i32(15)), r, r, g, bl, a);
  ValueId sg = emit_ycbcr_swizzle_ch(mod, b, b.binop(Op::And, b.binop(Op::LShr, pack, mod.c_i32(4)), mod.c_i32(15)), g, r, g, bl, a);
  ValueId sb = emit_ycbcr_swizzle_ch(mod, b, b.binop(Op::And, b.binop(Op::LShr, pack, mod.c_i32(8)), mod.c_i32(15)), bl, r, g, bl, a);
  ValueId sa = emit_ycbcr_swizzle_ch(mod, b, b.binop(Op::And, b.binop(Op::LShr, pack, mod.c_i32(12)), mod.c_i32(15)), a, r, g, bl, a);
  ValueId o = b.insert_elt(mod.c_undef(mod.ty_f4()), sr, 0u);
  o = b.insert_elt(o, sg, 1u);
  o = b.insert_elt(o, sb, 2u);
  return b.insert_elt(o, sa, 3u);
}

ValueId emit_ycbcr_dot_row(Builder &b, ValueId r, ValueId g, ValueId bl, ValueId row) {
  ValueId t0 = b.binop(Op::FMul, r, b.extract_elt(row, 0u));
  ValueId t1 = b.binop(Op::FMul, g, b.extract_elt(row, 1u));
  ValueId t2 = b.binop(Op::FMul, bl, b.extract_elt(row, 2u));
  return b.binop(Op::FAdd, b.binop(Op::FAdd, t0, t1), b.binop(Op::FAdd, t2, b.extract_elt(row, 3u)));
}

void add_ycbcr_entry(Module &mod, const bs_smelter_util_cfg_t *cfg, const YcbcrEntrySpec &sp) {
  TypeId t_src = sp.src_arr ? mod.ty_tex2d_array_ptr() : mod.ty_tex2d_ptr();
  TypeId t_dst = sp.dst_arr ? mod.ty_tex2d_array_ptr() : mod.ty_tex2d_ptr();
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry(
      sp.name, Stage::Kernel, mod.ty_void(),
      {t_src, t_src, t_src, t_dst, i8p_con, mod.ty_i3()},
      {make_ycbcr_tex_pm(util_tex_slot(cfg, 0u), sp.src_arr, false, "tex0"),
       make_ycbcr_tex_pm(util_tex_slot(cfg, 1u), sp.src_arr, false, "tex1"),
       make_ycbcr_tex_pm(util_tex_slot(cfg, 2u), sp.src_arr, false, "tex2"),
       make_ycbcr_tex_pm(util_tex_slot(cfg, 3u), sp.dst_arr, true, "dst_tex"),
       make_buf_pm(util_buf_slot(cfg, 0u), 2u, false, 96u, 16u, "YcbcrPC", "pc"),
       make_gid_pm()},
      {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), b_sgl = b.new_block(), b_ycc = b.new_block();
  BlockId b_xform = b.new_block(), exit_bb = b.new_block();

  ValueId tex0 = b.param(0u), tex1 = b.param(1u), tex2 = b.param(2u);
  ValueId dst  = b.param(3u), pc   = b.param(4u), gid  = b.param(5u);
  ValueId x = b.extract_elt(gid, 0u), y = b.extract_elt(gid, 1u), z = b.extract_elt(gid, 2u);
  ValueId dw = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  ValueId dh = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  ValueId dl = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8), mod.ty_i32(), 4u);
  ValueId in_b = b.binop(Op::And, b.icmp(ICmpPred::ULt, x, dw),
                         b.binop(Op::And, b.icmp(ICmpPred::ULt, y, dh), b.icmp(ICmpPred::ULt, z, dl)));
  b.cond_br(in_b, work_bb, exit_bb);

  b.set_block(work_bb);
  ValueId src_slc = b.binop(Op::Add, emit_buf_load(mod, b, pc, 2u, mod.c_i32(12), mod.ty_i32(), 4u), z);
  ValueId src_mip = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_i32(), 4u);
  ValueId dst_mip = emit_buf_load(mod, b, pc, 2u, mod.c_i32(20), mod.ty_i32(), 4u);
  ValueId layout  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(24), mod.ty_i32(), 4u);
  ValueId flags   = emit_buf_load(mod, b, pc, 2u, mod.c_i32(28), mod.ty_i32(), 4u);
  ValueId cw      = emit_buf_load(mod, b, pc, 2u, mod.c_i32(32), mod.ty_i32(), 4u);
  ValueId ch      = emit_buf_load(mod, b, pc, 2u, mod.c_i32(36), mod.ty_i32(), 4u);
  ValueId raw_al  = b.alloca_entry(mod.ty_f4(), 16u);
  ValueId xy      = b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_i2()), x, 0u), y, 1u);
  b.cond_br(b.icmp(ICmpPred::Eq, layout, mod.c_i32(0)), b_sgl, b_ycc);

  b.set_block(b_sgl);
  b.store(raw_al, b.read_tex_generic(1u, sp.src_arr, false, 0u, 1u, tex0, xy, src_slc, mod.c_i32(0), src_mip), 16u);
  b.br(b_xform);

  b.set_block(b_ycc);
  ValueId is_pk = b.icmp(ICmpPred::UGe, layout, mod.c_i32(3));
  ValueId lx    = b.select(is_pk, b.binop(Op::LShr, x, mod.c_i32(1)), x);
  ValueId lxy   = b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_i2()), lx, 0u), y, 1u);
  ValueId p0    = b.read_tex_generic(1u, sp.src_arr, false, 0u, 1u, tex0, lxy, src_slc, mod.c_i32(0), src_mip);
  ValueId odd_x = b.icmp(ICmpPred::Ne, b.binop(Op::And, x, mod.c_i32(1)), mod.c_i32(0));
  ValueId gp3   = b.select(odd_x, b.extract_elt(p0, 2u), b.extract_elt(p0, 0u));
  ValueId gp4   = b.select(odd_x, b.extract_elt(p0, 3u), b.extract_elt(p0, 1u));
  ValueId luma  = b.select(is_pk, b.select(b.icmp(ICmpPred::Eq, layout, mod.c_i32(3)), gp3, gp4), b.extract_elt(p0, 0u));
  ValueId cbcr  = emit_ycbcr_reconstruct_cbcr(mod, b, sp.src_arr, tex0, tex1, tex2,
                                              layout, flags, x, y, cw, ch, src_slc, src_mip);
  ValueId yv = b.insert_elt(mod.c_undef(mod.ty_f4()), b.extract_elt(cbcr, 0u), 0u);
  yv = b.insert_elt(yv, luma, 1u);
  yv = b.insert_elt(yv, b.extract_elt(cbcr, 1u), 2u);
  b.store(raw_al, b.insert_elt(yv, mod.c_float(1.0f), 3u), 16u);
  b.br(b_xform);

  b.set_block(b_xform);
  ValueId csw = emit_buf_load(mod, b, pc, 2u, mod.c_i32(40), mod.ty_i32(), 4u);
  ValueId vsw = emit_buf_load(mod, b, pc, 2u, mod.c_i32(44), mod.ty_i32(), 4u);
  ValueId sw0 = emit_ycbcr_apply_swizzle(mod, b, b.load(raw_al, 16u), csw);
  ValueId r0  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(48), mod.ty_f4(), 16u);
  ValueId r1  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(64), mod.ty_f4(), 16u);
  ValueId r2  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(80), mod.ty_f4(), 16u);
  ValueId sr = b.extract_elt(sw0, 0u), sg = b.extract_elt(sw0, 1u), sb = b.extract_elt(sw0, 2u);
  ValueId col = b.insert_elt(mod.c_undef(mod.ty_f4()), emit_ycbcr_dot_row(b, sr, sg, sb, r0), 0u);
  col = b.insert_elt(col, emit_ycbcr_dot_row(b, sr, sg, sb, r1), 1u);
  col = b.insert_elt(col, emit_ycbcr_dot_row(b, sr, sg, sb, r2), 2u);
  col = b.insert_elt(col, b.extract_elt(sw0, 3u), 3u);
  ValueId out = emit_ycbcr_apply_swizzle(mod, b, col, vsw);
  b.write_tex_generic(1u, sp.dst_arr, 0u, 2u, dst, xy, z, mod.c_i32(0), out, dst_mip);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

bs_mem::Vec<uint8_t> build_ycbcr_metallib(const bs_smelter_util_cfg_t *cfg) {
  static constexpr YcbcrEntrySpec kSpecs[4] = {
    { "cs_ycbcr_2d_2d",   false, false },
    { "cs_ycbcr_2da_2d",  true,  false },
    { "cs_ycbcr_2d_2da",  false, true  },
    { "cs_ycbcr_2da_2da", true,  true  },
  };
  Module mod;
  for (const YcbcrEntrySpec &sp : kSpecs) {
    add_ycbcr_entry(mod, cfg, sp);
  }
  return emit_metallib(mod);
}

/* Unified Metal 4 RT pipeline compute entry: dispatches SBT[rgen] Stage::Visible via RtEnv. */
bs_mem::Vec<uint8_t> build_rt_entry_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p0 = mod.ty_ptr(mod.ty_i8(), 0u);
  TypeId i8p1 = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p2 = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry(util_entry_name(cfg, 0u, "cs_rt_dispatch"), Stage::Kernel, mod.ty_void(),
                            {i8p2, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 2u, false, 256u, 16u, "RtEnv", "rt_env"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId chk_bb = b.new_block(), run_bb = b.new_block(), exit_bb = b.new_block();
  ValueId env = b.param(0u), gid = b.param(1u);
  ValueId gx = b.extract_elt(gid, 0u), gy = b.extract_elt(gid, 1u), gz = b.extract_elt(gid, 2u);
  ValueId lw = emit_buf_load(mod, b, env, 2u, mod.c_i32(176), mod.ty_i32(), 4u);
  ValueId lh = emit_buf_load(mod, b, env, 2u, mod.c_i32(180), mod.ty_i32(), 4u);
  ValueId ld = emit_buf_load(mod, b, env, 2u, mod.c_i32(184), mod.ty_i32(), 4u);
  ValueId in_b = b.binop(Op::And, b.icmp(ICmpPred::ULt, gx, lw),
                 b.binop(Op::And, b.icmp(ICmpPred::ULt, gy, lh), b.icmp(ICmpPred::ULt, gz, ld)));
  ValueId rgen64 = emit_buf_load(mod, b, env, 2u, mod.c_i32(112), mod.ty_i64(), 8u);
  b.cond_br(b.binop(Op::And, in_b, b.icmp(ICmpPred::Ne, rgen64, mod.c_i64(0))), chk_bb, exit_bb);

  b.set_block(chk_bb);
  ValueId rp = b.cast(Op::IntToPtr, rgen64, i8p1);
  ValueId magic = emit_buf_load(mod, b, rp, 1u, mod.c_i32(0), mod.ty_i32(), 4u);
  ValueId gidx  = emit_buf_load(mod, b, rp, 1u, mod.c_i32(24), mod.ty_i32(), 4u);
  ValueId vcnt  = emit_buf_load(mod, b, env, 2u, mod.c_i32(168), mod.ty_i32(), 4u);
  ValueId ok    = b.binop(Op::And, b.icmp(ICmpPred::Eq, magic, mod.c_i32(0x42535254)),
                          b.icmp(ICmpPred::ULt, gidx, vcnt));
  b.cond_br(ok, run_bb, exit_bb);

  b.set_block(run_bb);
  TypeId pl_ty  = mod.ty_array(mod.ty_i8(), 16u);
  TypeId ctx_ty = mod.ty_array(mod.ty_i8(), 384u);
  ValueId pl_al  = b.alloca_entry(pl_ty, 16u);
  ValueId ctx_al = b.alloca_entry(ctx_ty, 16u);
  b.store(pl_al, mod.c_zero(pl_ty), 16u);
  b.store(ctx_al, mod.c_zero(ctx_ty), 16u);
  ValueId pl  = b.cast(Op::BitCast, pl_al, i8p0);
  ValueId ctx = b.cast(Op::BitCast, ctx_al, i8p0);
  emit_buf_store(mod, b, ctx, 0u, mod.c_i32(0),  gx, 4u);
  emit_buf_store(mod, b, ctx, 0u, mod.c_i32(4),  gy, 4u);
  emit_buf_store(mod, b, ctx, 0u, mod.c_i32(8),  gz, 4u);
  emit_buf_store(mod, b, ctx, 0u, mod.c_i32(12), mod.c_i32(0), 4u);
  emit_buf_store(mod, b, ctx, 0u, mod.c_i32(16), lw, 4u);
  emit_buf_store(mod, b, ctx, 0u, mod.c_i32(20), lh, 4u);
  emit_buf_store(mod, b, ctx, 0u, mod.c_i32(24), ld, 4u);
  emit_buf_store(mod, b, ctx, 0u, mod.c_i32(320), b.binop(Op::Add, rgen64, mod.c_i64(32)), 8u);
  ValueId vft = emit_buf_load(mod, b, env, 2u, mod.c_i32(104), mod.ty_vft_ptr(), 8u);
  FuncId get_fp = mod.declare_func("air.get_function_pointer_visible_function_table",
                                   i8p0, {mod.ty_vft_ptr(), mod.ty_i32()});
  ValueId fp_raw = b.call(get_fp, {vft, gidx}, false);
  ValueId fp = b.cast(Op::BitCast, fp_raw, mod.ty_ptr(mod.ty_func(mod.ty_void(), {i8p0, i8p0, i8p2}), 0u));
  b.indirect_call(fp, {pl, ctx, env});
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
  return emit_metallib(mod);
}

/* Outward IEEE-754 ULP expansion of an AABB bound (FTZ-safe at 0, preserves inf/NaN). */
ValueId emit_expand_f32_bound(Module &mod, Builder &b, ValueId u, ValueId ulp, bool is_max) {
  ValueId sign_bit = b.binop(Op::And, u, mod.c_i32(int32_t(0x80000000u)));
  ValueId abs_u    = b.binop(Op::And, u, mod.c_i32(0x7FFFFFFF));
  ValueId is_neg   = b.icmp(ICmpPred::Ne, sign_bit, mod.c_i32(0));
  ValueId is_spec  = b.icmp(ICmpPred::UGe, abs_u, mod.c_i32(0x7F800000));
  ValueId is_tiny  = b.icmp(ICmpPred::ULt, abs_u, mod.c_i32(0x00800000));
  ValueId tiny_res = mod.c_i32(is_max ? 0x00800000 : int32_t(0x80800000u));

  ValueId up_raw  = b.binop(Op::Add, abs_u, ulp);
  ValueId up_mag  = b.select(b.icmp(ICmpPred::UGe, up_raw, mod.c_i32(0x7F800000)),
                             mod.c_i32(0x7F7FFFFF), up_raw);
  ValueId away_u  = b.binop(Op::Or, sign_bit, up_mag);

  ValueId dn_lim  = b.binop(Op::Add, mod.c_i32(0x00800000), ulp);
  ValueId dn_zero = b.icmp(ICmpPred::ULe, abs_u, dn_lim);
  ValueId dn_mag  = b.binop(Op::Sub, abs_u, ulp);
  ValueId tow_u   = b.select(dn_zero, mod.c_i32(0), b.binop(Op::Or, sign_bit, dn_mag));

  ValueId away_c  = is_max ? b.icmp(ICmpPred::Eq, sign_bit, mod.c_i32(0)) : is_neg;
  ValueId norm_u  = b.select(away_c, away_u, tow_u);
  return b.select(is_spec, u, b.select(is_tiny, tiny_res, norm_u));
}

/* Conservatively ULP-pads active AABBs and repacks arbitrary stride into tight 24B Metal AABBs. */
void add_rt_aabb_pad_entry(Module &mod, const bs_smelter_util_cfg_t *cfg) {
  TypeId i8p1 = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p2 = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_rt_aabb_pad", Stage::Kernel, mod.ty_void(),
                            {i8p1, i8p1, i8p2, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 24u, 4u, "uint", "src_aabb"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, true,  24u, 4u, "uint", "dst_aabb"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 2u, false, 16u, 4u, "uint", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();
  ValueId src = b.param(0u), dst = b.param(1u), pc = b.param(2u);
  ValueId idx = b.extract_elt(b.param(3u), 0u);
  ValueId cnt = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, idx, cnt), work_bb, exit_bb);

  b.set_block(work_bb);
  ValueId stride = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  ValueId ulp    = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8), mod.ty_i32(), 4u);
  ValueId idx64  = b.cast(Op::ZExt, idx, mod.ty_i64());
  ValueId sbase  = b.binop(Op::Mul, idx64, b.cast(Op::ZExt, stride, mod.ty_i64()));
  ValueId dbase  = b.binop(Op::Mul, idx64, mod.c_i64(24));

  ValueId u[6], f[6];
  for (uint32_t k = 0u; k < 6u; k++) {
    ValueId off = b.binop(Op::Add, sbase, mod.c_i64(int64_t(k * 4u)));
    u[k] = emit_buf_load(mod, b, src, 1u, off, mod.ty_i32(), 4u);
    f[k] = b.cast(Op::BitCast, u[k], mod.ty_float());
  }
  ValueId ok_x = b.fcmp(FCmpPred::OLe, f[0], f[3], true);
  ValueId ok_y = b.fcmp(FCmpPred::OLe, f[1], f[4], true);
  ValueId ok_z = b.fcmp(FCmpPred::OLe, f[2], f[5], true);
  ValueId act  = b.binop(Op::And, ok_x, b.binop(Op::And, ok_y, ok_z));
  for (uint32_t k = 0u; k < 6u; k++) {
    ValueId padded = emit_expand_f32_bound(mod, b, u[k], ulp, k >= 3u);
    ValueId out_u  = b.select(act, padded, u[k]);
    emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, dbase, mod.c_i64(int64_t(k * 4u))), out_u, 4u);
  }
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

/* Shared indirect ray-tracing grid/threadgroup sizing into RtEnv+176 and MTLDispatchThreadsIndirectArguments. */
void emit_rt_ind_dims_store(Module &mod, Builder &b, ValueId dst_env, ValueId dst_arg,
                            ValueId w, ValueId h, ValueId d, ValueId extra_empty) {
  ValueId z = mod.c_i32(0), one = mod.c_i32(1);
  ValueId empty = b.binop(Op::Or, extra_empty,
                  b.binop(Op::Or, b.icmp(ICmpPred::Eq, w, z),
                  b.binop(Op::Or, b.icmp(ICmpPred::Eq, h, z), b.icmp(ICmpPred::Eq, d, z))));
  ValueId ew = b.select(empty, z, w), eh = b.select(empty, z, h), ed = b.select(empty, z, d);
  emit_buf_store(mod, b, dst_env, 1u, mod.c_i32(176), ew, 4u);
  emit_buf_store(mod, b, dst_env, 1u, mod.c_i32(180), eh, 4u);
  emit_buf_store(mod, b, dst_env, 1u, mod.c_i32(184), ed, 4u);
  ValueId gw = b.select(empty, one, w), gh = b.select(empty, one, h), gd = b.select(empty, one, d);
  ValueId is_1d = b.binop(Op::And, b.icmp(ICmpPred::Eq, gh, one), b.icmp(ICmpPred::Eq, gd, one));
  ValueId tx1 = b.select(b.icmp(ICmpPred::ULt, gw, mod.c_i32(32)), gw, mod.c_i32(32));
  ValueId tx2 = b.select(b.icmp(ICmpPred::ULt, gw, mod.c_i32(8)),  gw, mod.c_i32(8));
  ValueId ty2 = b.select(b.icmp(ICmpPred::ULt, gh, mod.c_i32(4)),  gh, mod.c_i32(4));
  ValueId tgx = b.select(is_1d, tx1, tx2);
  ValueId tgy = b.select(is_1d, one, ty2);
  emit_buf_store(mod, b, dst_arg, 1u, mod.c_i32(0),  gw,  4u);
  emit_buf_store(mod, b, dst_arg, 1u, mod.c_i32(4),  gh,  4u);
  emit_buf_store(mod, b, dst_arg, 1u, mod.c_i32(8),  gd,  4u);
  emit_buf_store(mod, b, dst_arg, 1u, mod.c_i32(12), tgx, 4u);
  emit_buf_store(mod, b, dst_arg, 1u, mod.c_i32(16), tgy, 4u);
  emit_buf_store(mod, b, dst_arg, 1u, mod.c_i32(20), one, 4u);
}

ValueId emit_util_bda_to_gpu(Module &mod, Builder &b, const bs_smelter_util_cfg_t *cfg,
                             ValueId bda_tbl, ValueId va, ValueId sz) {
  ValueId z64 = mod.c_i64(0);
  uint64_t va_base  = (cfg && cfg->bda_max_slots > 0u) ? cfg->bda_va_base    : 0ull;
  uint32_t va_shift = (cfg && cfg->bda_max_slots > 0u) ? cfg->bda_slot_shift : 0u;
  uint64_t va_mask  = (cfg && cfg->bda_max_slots > 0u) ? cfg->bda_off_mask   : 0ull;
  uint32_t va_max   = (cfg && cfg->bda_max_slots > 0u) ? cfg->bda_max_slots  : 0u;
  ValueId active = b.binop(Op::And, b.icmp(ICmpPred::Ne, va, z64), b.icmp(ICmpPred::Ne, sz, z64));
  if (va_max == 0u) return b.select(active, va, z64);
  ValueId bbase  = mod.c_i64((int64_t)va_base);
  ValueId rel    = b.binop(Op::Sub, va, bbase);
  ValueId bslot  = b.binop(Op::LShr, rel, mod.c_i64((int64_t)va_shift));
  ValueId in_bda = b.binop(Op::And, active,
                   b.binop(Op::And, b.icmp(ICmpPred::UGe, va, bbase),
                   b.binop(Op::And, b.icmp(ICmpPred::UGt, bslot, z64),
                                    b.icmp(ICmpPred::ULt, bslot, mod.c_i64((int64_t)va_max)))));
  ValueId sslot  = b.select(in_bda, bslot, z64);
  ValueId gbase  = emit_buf_load(mod, b, bda_tbl, 1u, b.binop(Op::Shl, sslot, mod.c_i64(3)), mod.ty_i64(), 8u);
  ValueId ok     = b.binop(Op::And, in_bda, b.icmp(ICmpPred::Ne, gbase, z64));
  ValueId gaddr  = b.binop(Op::Add, gbase, b.binop(Op::And, rel, mod.c_i64((int64_t)va_mask)));
  return b.select(ok, gaddr, z64);
}

/* Translates GPU-sourced 104B Indirect2 SBT regions + dimensions into RtEnv and indirect dispatch args. */
void add_rt_ind2_entry(Module &mod, const bs_smelter_util_cfg_t *cfg) {
  TypeId i8p1 = mod.ty_ptr(mod.ty_i8(), 1u);
  FuncId cs = mod.add_entry("cs_rt_trace_ind2", Stage::Kernel, mod.ty_void(),
                            {i8p1, i8p1, i8p1, i8p1, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 104u, 8u, "ulong", "src_ind2"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, true,  256u, 16u, "RtEnv", "dst_env"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, true,  24u,  4u, "uint",  "dst_arg"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 1u, false, 8u,   8u, "ulong", "bda_tbl"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();
  ValueId src = b.param(0u), dst_env = b.param(1u), dst_arg = b.param(2u), bda_tbl = b.param(3u);
  b.cond_br(b.icmp(ICmpPred::Eq, b.extract_elt(b.param(4u), 0u), mod.c_i32(0)), work_bb, exit_bb);

  b.set_block(work_bb);
  struct SbtCopySpec { int32_t src_va, src_sz, src_st, env_va, env_meta; };
  static constexpr SbtCopySpec kSbtSpecs[4] = {
    {  0,  8, -1, 112,  -1 }, /* rgen */
    { 16, 24, 32, 120, 144 }, /* miss */
    { 40, 48, 56, 128, 152 }, /* hit  */
    { 64, 72, 80, 136, 160 }, /* call */
  };
  ValueId z64 = mod.c_i64(0), hi32 = mod.c_i64(0xFFFFFFFFll), rgen_gpu = z64;
  for (uint32_t k = 0u; k < 4u; k++) {
    const SbtCopySpec &sp = kSbtSpecs[k];
    ValueId va  = emit_buf_load(mod, b, src, 1u, mod.c_i32(sp.src_va), mod.ty_i64(), 8u);
    ValueId sz  = emit_buf_load(mod, b, src, 1u, mod.c_i32(sp.src_sz), mod.ty_i64(), 8u);
    ValueId gpu = emit_util_bda_to_gpu(mod, b, cfg, bda_tbl, va, sz);
    emit_buf_store(mod, b, dst_env, 1u, mod.c_i32(sp.env_va), gpu, 8u);
    if (k == 0u) rgen_gpu = gpu;
    if (sp.env_meta >= 0) {
      ValueId st   = emit_buf_load(mod, b, src, 1u, mod.c_i32(sp.src_st), mod.ty_i64(), 8u);
      ValueId st32 = b.binop(Op::And, st, hi32);
      ValueId sz32 = b.select(b.icmp(ICmpPred::UGt, sz, hi32), hi32, sz);
      ValueId meta = b.select(b.icmp(ICmpPred::Ne, gpu, z64),
                              b.binop(Op::Or, st32, b.binop(Op::Shl, sz32, mod.c_i64(32))), z64);
      emit_buf_store(mod, b, dst_env, 1u, mod.c_i32(sp.env_meta), meta, 8u);
    }
  }
  ValueId w = emit_buf_load(mod, b, src, 1u, mod.c_i32(88), mod.ty_i32(), 4u);
  ValueId h = emit_buf_load(mod, b, src, 1u, mod.c_i32(92), mod.ty_i32(), 4u);
  ValueId d = emit_buf_load(mod, b, src, 1u, mod.c_i32(96), mod.ty_i32(), 4u);
  emit_rt_ind_dims_store(mod, b, dst_env, dst_arg, w, h, d, b.icmp(ICmpPred::Eq, rgen_gpu, z64));
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

/* Loads one component (0=x, 1=y, 2=z) of a neutral BS_CORE_RT_VTX_FMT_* vertex without OOB reads. */
ValueId emit_rt_pos_load_comp(Module &mod, Builder &b, ValueId vb, ValueId voff64,
                              ValueId fmt, uint32_t comp) {
  ValueId zf = mod.c_float(0.0f);
  BlockId f32_bb = b.new_block(), w16_bb = b.new_block(), dn_bb = b.new_block();
  BlockId zero_bb{};
  if (comp == 2u) {
    zero_bb = b.new_block();
    BlockId load_bb = b.new_block();
    ValueId safe_fmt = b.select(b.icmp(ICmpPred::ULt, fmt, mod.c_i32(32)), fmt, mod.c_i32(31));
    ValueId has_z = b.binop(Op::And, b.icmp(ICmpPred::ULt, fmt, mod.c_i32(8)),
                            b.icmp(ICmpPred::Ne,
                                   b.binop(Op::And, b.binop(Op::LShr, mod.c_i32(0xA5), safe_fmt), mod.c_i32(1)),
                                   mod.c_i32(0)));
    b.cond_br(has_z, load_bb, zero_bb);
    b.set_block(zero_bb);
    b.br(dn_bb);
    b.set_block(load_bb);
  }
  b.cond_br(b.icmp(ICmpPred::ULt, fmt, mod.c_i32(2)), f32_bb, w16_bb);

  b.set_block(f32_bb);
  ValueId v_f32 = emit_buf_load(mod, b, vb, 1u, b.binop(Op::Add, voff64, mod.c_i64(int64_t(comp * 4u))),
                                mod.ty_float(), 4u);
  b.br(dn_bb);

  b.set_block(w16_bb);
  ValueId r16   = emit_buf_load(mod, b, vb, 1u, b.binop(Op::Add, voff64, mod.c_i64(int64_t(comp * 2u))),
                                mod.ty_i16(), 2u);
  ValueId v_f16 = b.cast(Op::FPExt, b.cast(Op::BitCast, r16, mod.ty_half()), mod.ty_float());
  ValueId v_sn  = b.air_binary("air.fmax.f32",
                               b.binop(Op::FMul, b.cast(Op::SIToFP, r16, mod.ty_float()),
                                       mod.c_float(1.0f / 32767.0f)),
                               mod.c_float(-1.0f), false);
  ValueId v_un  = b.binop(Op::FMul, b.cast(Op::UIToFP, r16, mod.ty_float()),
                          mod.c_float(1.0f / 65535.0f));
  ValueId v_16  = b.select(b.icmp(ICmpPred::ULt, fmt, mod.c_i32(4)), v_f16,
                           b.select(b.icmp(ICmpPred::ULt, fmt, mod.c_i32(6)), v_sn, v_un));
  b.br(dn_bb);

  b.set_block(dn_bb);
  if (comp == 2u) return b.phi(mod.ty_float(), {{zf, zero_bb}, {v_f32, f32_bb}, {v_16, w16_bb}});
  return b.phi(mod.ty_float(), {{v_f32, f32_bb}, {v_16, w16_bb}});
}

/* Resolves vertex index (idx_kind: 0=none, 1=u16, 2=u32) for triangle corner tri*3+corner. */
ValueId emit_rt_pos_vtx_idx(Module &mod, Builder &b, ValueId ib, ValueId idx_kind, ValueId elem_idx) {
  BlockId none_bb = b.new_block(), idx_bb = b.new_block(), u16_bb = b.new_block();
  BlockId u32_bb  = b.new_block(), dn_bb  = b.new_block();
  b.cond_br(b.icmp(ICmpPred::Eq, idx_kind, mod.c_i32(0)), none_bb, idx_bb);

  b.set_block(none_bb);
  b.br(dn_bb);

  b.set_block(idx_bb);
  ValueId e64 = b.cast(Op::ZExt, elem_idx, mod.ty_i64());
  b.cond_br(b.icmp(ICmpPred::Eq, idx_kind, mod.c_i32(1)), u16_bb, u32_bb);

  b.set_block(u16_bb);
  ValueId i16 = emit_buf_load(mod, b, ib, 1u, b.binop(Op::Shl, e64, mod.c_i64(1)), mod.ty_i16(), 2u);
  ValueId u16 = b.cast(Op::ZExt, i16, mod.ty_i32());
  b.br(dn_bb);

  b.set_block(u32_bb);
  ValueId u32 = emit_buf_load(mod, b, ib, 1u, b.binop(Op::Shl, e64, mod.c_i64(2)), mod.ty_i32(), 4u);
  b.br(dn_bb);

  b.set_block(dn_bb);
  return b.phi(mod.ty_i32(), {{elem_idx, none_bb}, {u16, u16_bb}, {u32, u32_bb}});
}

/* Optionally applies 3x4 row-major float matrix from xform_buf and writes float4(x,y,z,0) to dst_off. */
void emit_rt_pos_xform_store(Module &mod, Builder &b, ValueId xform, ValueId has_xf,
                             ValueId dst, ValueId dst_off, ValueId x, ValueId y, ValueId z) {
  BlockId xf_bb = b.new_block(), id_bb = b.new_block(), st_bb = b.new_block();
  b.cond_br(b.icmp(ICmpPred::Ne, has_xf, mod.c_i32(0)), xf_bb, id_bb);

  b.set_block(xf_bb);
  ValueId tx[3];
  for (uint32_t r = 0u; r < 3u; r++) {
    ValueId m0 = emit_buf_load(mod, b, xform, 1u, mod.c_i32(int32_t(r * 16u + 0u)),  mod.ty_float(), 4u);
    ValueId m1 = emit_buf_load(mod, b, xform, 1u, mod.c_i32(int32_t(r * 16u + 4u)),  mod.ty_float(), 4u);
    ValueId m2 = emit_buf_load(mod, b, xform, 1u, mod.c_i32(int32_t(r * 16u + 8u)),  mod.ty_float(), 4u);
    ValueId m3 = emit_buf_load(mod, b, xform, 1u, mod.c_i32(int32_t(r * 16u + 12u)), mod.ty_float(), 4u);
    ValueId s0 = b.binop(Op::FAdd, b.binop(Op::FMul, m0, x), b.binop(Op::FMul, m1, y));
    tx[r]      = b.binop(Op::FAdd, s0, b.binop(Op::FAdd, b.binop(Op::FMul, m2, z), m3));
  }
  b.br(st_bb);

  b.set_block(id_bb);
  b.br(st_bb);

  b.set_block(st_bb);
  ValueId ox = b.phi(mod.ty_float(), {{tx[0], xf_bb}, {x, id_bb}});
  ValueId oy = b.phi(mod.ty_float(), {{tx[1], xf_bb}, {y, id_bb}});
  ValueId oz = b.phi(mod.ty_float(), {{tx[2], xf_bb}, {z, id_bb}});
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, dst_off, mod.c_i64(0)),  ox, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, dst_off, mod.c_i64(4)),  oy, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, dst_off, mod.c_i64(8)),  oz, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, dst_off, mod.c_i64(12)), mod.c_float(0.0f), 4u);
}

/* Unpacks BLAS triangle vertices into 48B (3 x float4) per-primitive records for Metal 4 AS primitiveData. */
void add_rt_pos_pack_entry(Module &mod, const bs_smelter_util_cfg_t *cfg) {
  TypeId i8p1 = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p2 = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_rt_pos_pack", Stage::Kernel, mod.ty_void(),
                            {i8p1, i8p1, i8p1, i8p1, i8p2, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 4u,  4u,  "uchar", "src_vb"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, false, 4u,  4u,  "uchar", "src_ib"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, false, 48u, 4u,  "float", "src_xform"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 1u, true,  48u, 16u, "float", "dst_pos"),
                             make_buf_pm(util_buf_slot(cfg, 4u), 2u, false, 20u, 4u,  "uint",  "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();
  ValueId vb = b.param(0u), ib = b.param(1u), xf = b.param(2u), dst = b.param(3u), pc = b.param(4u);
  ValueId tri = b.extract_elt(b.param(5u), 0u);
  ValueId cnt = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, tri, cnt), work_bb, exit_bb);

  b.set_block(work_bb);
  ValueId stride = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4),  mod.ty_i32(), 4u);
  ValueId ikind  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8),  mod.ty_i32(), 4u);
  ValueId vfmt   = emit_buf_load(mod, b, pc, 2u, mod.c_i32(12), mod.ty_i32(), 4u);
  ValueId has_xf = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_i32(), 4u);
  ValueId str64  = b.cast(Op::ZExt, stride, mod.ty_i64());
  ValueId dbase  = b.binop(Op::Mul, b.cast(Op::ZExt, tri, mod.ty_i64()), mod.c_i64(48));
  ValueId tri3   = b.binop(Op::Mul, tri, mod.c_i32(3));
  for (uint32_t k = 0u; k < 3u; k++) {
    ValueId vidx = emit_rt_pos_vtx_idx(mod, b, ib, ikind, b.binop(Op::Add, tri3, mod.c_i32(int32_t(k))));
    ValueId voff = b.binop(Op::Mul, b.cast(Op::ZExt, vidx, mod.ty_i64()), str64);
    ValueId vx   = emit_rt_pos_load_comp(mod, b, vb, voff, vfmt, 0u);
    ValueId vy   = emit_rt_pos_load_comp(mod, b, vb, voff, vfmt, 1u);
    ValueId vz   = emit_rt_pos_load_comp(mod, b, vb, voff, vfmt, 2u);
    emit_rt_pos_xform_store(mod, b, xf, has_xf, dst, b.binop(Op::Add, dbase, mod.c_i64(int64_t(k * 16u))),
                            vx, vy, vz);
  }
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

/* Indirect trace-rays prep (v1 + v2), AABB padding, and BLAS triangle-position pack metallib. */
bs_mem::Vec<uint8_t> build_rt_ind_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p1 = mod.ty_ptr(mod.ty_i8(), 1u);
  FuncId cs = mod.add_entry("cs_rt_trace_ind", Stage::Kernel, mod.ty_void(),
                            {i8p1, i8p1, i8p1, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 12u, 4u, "uint", "src_ind"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, true, 256u, 16u, "RtEnv", "dst_env"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, true, 24u, 4u, "uint", "dst_arg"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();
  ValueId src = b.param(0u), dst_env = b.param(1u), dst_arg = b.param(2u);
  b.cond_br(b.icmp(ICmpPred::Eq, b.extract_elt(b.param(3u), 0u), mod.c_i32(0)), work_bb, exit_bb);

  b.set_block(work_bb);
  ValueId w = emit_buf_load(mod, b, src, 1u, mod.c_i32(0), mod.ty_i32(), 4u);
  ValueId h = emit_buf_load(mod, b, src, 1u, mod.c_i32(4), mod.ty_i32(), 4u);
  ValueId d = emit_buf_load(mod, b, src, 1u, mod.c_i32(8), mod.ty_i32(), 4u);
  emit_rt_ind_dims_store(mod, b, dst_env, dst_arg, w, h, d, mod.c_i1(false));
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
  add_rt_ind2_entry(mod, cfg);
  add_rt_aabb_pad_entry(mod, cfg);
  add_rt_pos_pack_entry(mod, cfg);
  return emit_metallib(mod);
}

struct RepackEntrySpec {
  const char *name;
  uint8_t     dim;         /* 0 = 2D, 1 = 2DArray, 2 = 3D */
  bool        pack_bgr5a1; /* false = float4 copy, true = float4 -> R16Uint BGR5A1 bits */
};

ParamMeta make_repack_tex_pm(uint32_t loc, uint8_t dim, bool writable, bool is_uint, const char *aname) {
  ParamMeta pm;
  pm.kind = (dim == 2u) ? ParamKind::Texture3D
          : (dim == 1u) ? ParamKind::Texture2DArray
                        : ParamKind::Texture2D;
  pm.location   = loc;
  pm.tex_access = writable ? 2u : 1u;
  static constexpr const char *kNames[3][3] = {
    { "texture2d<float, read>",       "texture2d<float, write>",       "texture2d<uint, write>"       },
    { "texture2d_array<float, read>", "texture2d_array<float, write>", "texture2d_array<uint, write>" },
    { "texture3d<float, read>",       "texture3d<float, write>",       "texture3d<uint, write>"       },
  };
  uint32_t col = writable ? (is_uint ? 2u : 1u) : 0u;
  pm.type_name = kNames[dim < 3u ? dim : 0u][col];
  pm.arg_name  = aname;
  return pm;
}

ValueId emit_repack_unorm5(Module &mod, Builder &b, ValueId ch) {
  ValueId c0 = b.air_binary("air.fmax.f32", ch, mod.c_float(0.0f), false);
  ValueId c1 = b.air_binary("air.fmin.f32", c0, mod.c_float(1.0f), false);
  ValueId sc = b.binop(Op::FAdd, b.binop(Op::FMul, c1, mod.c_float(31.0f)), mod.c_float(0.5f));
  return b.binop(Op::And, b.cast(Op::FPToUI, sc, mod.ty_i32()), mod.c_i32(31));
}

ValueId emit_repack_bgr5a1(Module &mod, Builder &b, ValueId rgba) {
  ValueId r5 = emit_repack_unorm5(mod, b, b.extract_elt(rgba, 0u));
  ValueId g5 = emit_repack_unorm5(mod, b, b.extract_elt(rgba, 1u));
  ValueId b5 = emit_repack_unorm5(mod, b, b.extract_elt(rgba, 2u));
  ValueId a1 = b.select(b.fcmp(FCmpPred::OGe, b.extract_elt(rgba, 3u), mod.c_float(0.5f)),
                        mod.c_i32(1), mod.c_i32(0));
  ValueId pk = b.binop(Op::Or, b.binop(Op::Shl, a1, mod.c_i32(15)),
                       b.binop(Op::Or, b.binop(Op::Shl, r5, mod.c_i32(10)),
                               b.binop(Op::Or, b.binop(Op::Shl, g5, mod.c_i32(5)), b5)));
  ValueId o = b.insert_elt(mod.c_zero(mod.ty_i4()), pk, 0u);
  return o;
}

void add_repack_tex_entry(Module &mod, const bs_smelter_util_cfg_t *cfg, const RepackEntrySpec &sp) {
  TypeId t_tex = (sp.dim == 2u) ? mod.ty_tex3d_ptr()
               : (sp.dim == 1u) ? mod.ty_tex2d_array_ptr()
                                : mod.ty_tex2d_ptr();
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry(
      sp.name, Stage::Kernel, mod.ty_void(),
      {t_tex, t_tex, i8p_con, mod.ty_i3()},
      {make_repack_tex_pm(util_tex_slot(cfg, 0u), sp.dim, false, false, "src_tex"),
       make_repack_tex_pm(util_tex_slot(cfg, 1u), sp.dim, true, sp.pack_bgr5a1, "dst_tex"),
       make_buf_pm(util_buf_slot(cfg, 0u), 2u, false, 32u, 4u, "RepackPC", "pc"),
       make_gid_pm()},
      {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();
  ValueId src = b.param(0u), dst = b.param(1u), pc = b.param(2u), gid = b.param(3u);
  ValueId x = b.extract_elt(gid, 0u), y = b.extract_elt(gid, 1u), z = b.extract_elt(gid, 2u);
  ValueId dw = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  ValueId dh = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  ValueId dd = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8), mod.ty_i32(), 4u);
  ValueId in_b = b.binop(Op::And, b.icmp(ICmpPred::ULt, x, dw),
                         b.binop(Op::And, b.icmp(ICmpPred::ULt, y, dh), b.icmp(ICmpPred::ULt, z, dd)));
  b.cond_br(in_b, work_bb, exit_bb);

  b.set_block(work_bb);
  ValueId base_l  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(12), mod.ty_i32(), 4u);
  ValueId src_mip = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_i32(), 4u);
  ValueId dst_mip = emit_buf_load(mod, b, pc, 2u, mod.c_i32(20), mod.ty_i32(), 4u);
  uint32_t gdim   = (sp.dim == 2u) ? 2u : 1u;
  bool is_arr     = (sp.dim == 1u);
  ValueId coord   = (sp.dim == 2u) ? gid
                                   : b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_i2()), x, 0u), y, 1u);
  ValueId src_slc = is_arr ? b.binop(Op::Add, base_l, z) : mod.c_i32(0);
  ValueId rgba    = b.read_tex_generic(gdim, is_arr, false, 0u, 1u, src, coord, src_slc, mod.c_i32(0), src_mip);
  ValueId out_v   = sp.pack_bgr5a1 ? emit_repack_bgr5a1(mod, b, rgba) : rgba;
  b.write_tex_generic(gdim, is_arr, sp.pack_bgr5a1 ? 1u : 0u, 2u, dst, coord,
                      is_arr ? z : mod.c_i32(0), mod.c_i32(0), out_v, dst_mip);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

bs_mem::Vec<uint8_t> build_repack_tex_metallib(const bs_smelter_util_cfg_t *cfg) {
  static constexpr RepackEntrySpec kSpecs[6] = {
    { "cs_repack_f_2d",       0u, false },
    { "cs_repack_f_2da",      1u, false },
    { "cs_repack_f_3d",       2u, false },
    { "cs_repack_bgr5a1_2d",  0u, true  },
    { "cs_repack_bgr5a1_2da", 1u, true  },
    { "cs_repack_bgr5a1_3d",  2u, true  },
  };
  Module mod;
  for (const RepackEntrySpec &sp : kSpecs) {
    add_repack_tex_entry(mod, cfg, sp);
  }
  return emit_metallib(mod);
}

ValueId emit_u8_norm(Module &mod, Builder &b, ValueId u8v) {
  ValueId u32v = b.cast(Op::ZExt, u8v, mod.ty_i32());
  return b.binop(Op::FMul, b.cast(Op::UIToFP, u32v, mod.ty_float()), mod.c_float(1.0f / 255.0f));
}

ValueId emit_bits_norm(Module &mod, Builder &b, ValueId v32, uint32_t shift, uint32_t mask, float inv) {
  ValueId sh = (shift > 0u) ? b.binop(Op::LShr, v32, mod.c_i32(static_cast<int32_t>(shift))) : v32;
  ValueId m  = b.binop(Op::And, sh, mod.c_i32(static_cast<int32_t>(mask)));
  return b.binop(Op::FMul, b.cast(Op::UIToFP, m, mod.ty_float()), mod.c_float(inv));
}

ValueId emit_pack_f4(Module &mod, Builder &b, ValueId r, ValueId g, ValueId bl, ValueId a) {
  ValueId v = b.insert_elt(mod.c_undef(mod.ty_f4()), r, 0u);
  v = b.insert_elt(v, g, 1u);
  v = b.insert_elt(v, bl, 2u);
  return b.insert_elt(v, a, 3u);
}

ValueId emit_unpack_3b(Module &mod, Builder &b, ValueId src, ValueId row_base, ValueId x64, ValueId fmt) {
  ValueId x3  = b.binop(Op::Add, b.binop(Op::Shl, x64, mod.c_i64(1)), x64);
  ValueId off = b.binop(Op::Add, row_base, x3);
  ValueId c0  = emit_u8_norm(mod, b, emit_buf_load(mod, b, src, 1u, off, mod.ty_i8(), 1u));
  ValueId c1  = emit_u8_norm(mod, b, emit_buf_load(mod, b, src, 1u, b.binop(Op::Add, off, mod.c_i64(1)), mod.ty_i8(), 1u));
  ValueId c2  = emit_u8_norm(mod, b, emit_buf_load(mod, b, src, 1u, b.binop(Op::Add, off, mod.c_i64(2)), mod.ty_i8(), 1u));
  ValueId bgr = b.icmp(ICmpPred::Eq, fmt, mod.c_i32(1));
  return emit_pack_f4(mod, b, b.select(bgr, c2, c0), c1, b.select(bgr, c0, c2), mod.c_float(1.0f));
}

ValueId emit_unpack_1b(Module &mod, Builder &b, ValueId src, ValueId pal,
                       ValueId row_base, ValueId x64, ValueId fmt) {
  ValueId b0  = emit_buf_load(mod, b, src, 1u, b.binop(Op::Add, row_base, x64), mod.ty_i8(), 1u);
  ValueId idx = b.cast(Op::ZExt, b0, mod.ty_i32());
  ValueId res = b.alloca_entry(mod.ty_f4(), 16u);
  BlockId b_p8 = b.new_block(), b_l8 = b.new_block(), b_dn = b.new_block();
  b.cond_br(b.icmp(ICmpPred::Eq, fmt, mod.c_i32(2)), b_p8, b_l8);

  b.set_block(b_p8);
  ValueId poff = b.binop(Op::Shl, b.cast(Op::ZExt, idx, mod.ty_i64()), mod.c_i64(2));
  ValueId pe   = emit_buf_load(mod, b, pal, 1u, poff, mod.ty_i32(), 4u);
  ValueId pr   = emit_bits_norm(mod, b, pe, 0u,  255u, 1.0f / 255.0f);
  ValueId pg   = emit_bits_norm(mod, b, pe, 8u,  255u, 1.0f / 255.0f);
  ValueId pb   = emit_bits_norm(mod, b, pe, 16u, 255u, 1.0f / 255.0f);
  ValueId pa   = emit_bits_norm(mod, b, pe, 24u, 255u, 1.0f / 255.0f);
  b.store(res, emit_pack_f4(mod, b, pr, pg, pb, pa), 16u);
  b.br(b_dn);

  b.set_block(b_l8);
  ValueId lum = b.binop(Op::FMul, b.cast(Op::UIToFP, idx, mod.ty_float()), mod.c_float(1.0f / 255.0f));
  b.store(res, emit_pack_f4(mod, b, lum, lum, lum, mod.c_float(1.0f)), 16u);
  b.br(b_dn);

  b.set_block(b_dn);
  return b.load(res, 16u);
}

ValueId emit_unpack_2b(Module &mod, Builder &b, ValueId src, ValueId row_base,
                       ValueId x64, ValueId fmt, ValueId flags) {
  ValueId off = b.binop(Op::Add, row_base, b.binop(Op::Shl, x64, mod.c_i64(1)));
  ValueId lo  = b.cast(Op::ZExt, emit_buf_load(mod, b, src, 1u, off, mod.ty_i8(), 1u), mod.ty_i32());
  ValueId hi  = b.cast(Op::ZExt, emit_buf_load(mod, b, src, 1u, b.binop(Op::Add, off, mod.c_i64(1)), mod.ty_i8(), 1u), mod.ty_i32());
  ValueId v16 = b.binop(Op::Or, lo, b.binop(Op::Shl, hi, mod.c_i32(8)));

  ValueId la_l = b.binop(Op::FMul, b.cast(Op::UIToFP, lo, mod.ty_float()), mod.c_float(1.0f / 255.0f));
  ValueId la_a = b.binop(Op::FMul, b.cast(Op::UIToFP, hi, mod.ty_float()), mod.c_float(1.0f / 255.0f));
  ValueId c_la = emit_pack_f4(mod, b, la_l, la_l, la_l, la_a);

  ValueId a1_on = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(1)), mod.c_i32(0));
  ValueId a1_v  = emit_bits_norm(mod, b, v16, 15u, 1u, 1.0f);
  ValueId c_555 = emit_pack_f4(mod, b, emit_bits_norm(mod, b, v16, 10u, 31u, 1.0f / 31.0f),
                               emit_bits_norm(mod, b, v16, 5u, 31u, 1.0f / 31.0f),
                               emit_bits_norm(mod, b, v16, 0u, 31u, 1.0f / 31.0f),
                               b.select(a1_on, a1_v, mod.c_float(1.0f)));
  ValueId c_565 = emit_pack_f4(mod, b, emit_bits_norm(mod, b, v16, 11u, 31u, 1.0f / 31.0f),
                               emit_bits_norm(mod, b, v16, 5u, 63u, 1.0f / 63.0f),
                               emit_bits_norm(mod, b, v16, 0u, 31u, 1.0f / 31.0f),
                               mod.c_float(1.0f));
  ValueId c_444 = emit_pack_f4(mod, b, emit_bits_norm(mod, b, v16, 8u, 15u, 1.0f / 15.0f),
                               emit_bits_norm(mod, b, v16, 4u, 15u, 1.0f / 15.0f),
                               emit_bits_norm(mod, b, v16, 0u, 15u, 1.0f / 15.0f),
                               emit_bits_norm(mod, b, v16, 12u, 15u, 1.0f / 15.0f));

  ValueId r = b.select(b.icmp(ICmpPred::Eq, fmt, mod.c_i32(5)), c_555, c_la);
  r = b.select(b.icmp(ICmpPred::Eq, fmt, mod.c_i32(6)), c_565, r);
  return b.select(b.icmp(ICmpPred::Eq, fmt, mod.c_i32(7)), c_444, r);
}

bs_mem::Vec<uint8_t> build_unpack_legacy_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_dev  = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p_con  = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry(
      util_entry_name(cfg, 0u, "cs_unpack_legacy_2d"), Stage::Kernel, mod.ty_void(),
      {i8p_dev, i8p_dev, i8p_con, mod.ty_tex2d_ptr(), mod.ty_i3()},
      {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 1u, 1u, "uchar", "src_buf"),
       make_buf_pm(util_buf_slot(cfg, 1u), 1u, false, 4u, 4u, "uint", "pal_buf"),
       make_buf_pm(util_buf_slot(cfg, 2u), 2u, false, 32u, 4u, "UnpackPC", "pc"),
       make_repack_tex_pm(util_tex_slot(cfg, 0u), 0u, true, false, "dst_tex"),
       make_gid_pm()},
      {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), b_3b = b.new_block(), b_not3 = b.new_block();
  BlockId b_1b = b.new_block(), b_2b = b.new_block(), wr_bb = b.new_block(), exit_bb = b.new_block();
  ValueId src = b.param(0u), pal = b.param(1u), pc = b.param(2u), dst = b.param(3u), gid = b.param(4u);
  ValueId x = b.extract_elt(gid, 0u), y = b.extract_elt(gid, 1u);
  ValueId fmt = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  ValueId dw  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  ValueId dh  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8), mod.ty_i32(), 4u);
  b.cond_br(b.binop(Op::And, b.icmp(ICmpPred::ULt, x, dw), b.icmp(ICmpPred::ULt, y, dh)), work_bb, exit_bb);

  b.set_block(work_bb);
  ValueId pitch   = emit_buf_load(mod, b, pc, 2u, mod.c_i32(12), mod.ty_i32(), 4u);
  ValueId soff    = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_i32(), 4u);
  ValueId dst_mip = emit_buf_load(mod, b, pc, 2u, mod.c_i32(20), mod.ty_i32(), 4u);
  ValueId flags   = emit_buf_load(mod, b, pc, 2u, mod.c_i32(28), mod.ty_i32(), 4u);
  ValueId x64     = b.cast(Op::ZExt, x, mod.ty_i64());
  ValueId row_b   = b.binop(Op::Add, b.cast(Op::ZExt, soff, mod.ty_i64()),
                            b.binop(Op::Mul, b.cast(Op::ZExt, y, mod.ty_i64()),
                                    b.cast(Op::ZExt, pitch, mod.ty_i64())));
  ValueId out_al  = b.alloca_entry(mod.ty_f4(), 16u);
  b.cond_br(b.icmp(ICmpPred::ULt, fmt, mod.c_i32(2)), b_3b, b_not3);

  b.set_block(b_3b);
  b.store(out_al, emit_unpack_3b(mod, b, src, row_b, x64, fmt), 16u);
  b.br(wr_bb);

  b.set_block(b_not3);
  ValueId is_1b = b.binop(Op::Or, b.icmp(ICmpPred::Eq, fmt, mod.c_i32(2)),
                          b.icmp(ICmpPred::Eq, fmt, mod.c_i32(4)));
  b.cond_br(is_1b, b_1b, b_2b);

  b.set_block(b_1b);
  b.store(out_al, emit_unpack_1b(mod, b, src, pal, row_b, x64, fmt), 16u);
  b.br(wr_bb);

  b.set_block(b_2b);
  b.store(out_al, emit_unpack_2b(mod, b, src, row_b, x64, fmt, flags), 16u);
  b.br(wr_bb);

  b.set_block(wr_bb);
  ValueId coord = b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_i2()), x, 0u), y, 1u);
  b.write_tex_generic(1u, false, 0u, 2u, dst, coord, mod.c_i32(0), mod.c_i32(0),
                      b.load(out_al, 16u), dst_mip);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
  return emit_metallib(mod);
}

using UtilExpandFn = bs_mem::Vec<uint8_t> (*)(const bs_smelter_util_cfg_t *);

struct UtilExpandEntry {
  uint32_t     kind;
  UtilExpandFn fn;
};

constexpr uint32_t kUtilExpandBase = 18u;
constexpr UtilExpandEntry kUtilExpandBuilders[6] = {
  { 18u, build_fan_ib_metallib        },
  { 19u, build_ycbcr_metallib         },
  { 20u, build_rt_entry_metallib      },
  { 21u, build_rt_ind_metallib        },
  { 22u, build_repack_tex_metallib    },
  { 23u, build_unpack_legacy_metallib },
};

consteval bool verify_util_expand_builders() {
  for (size_t i = 0; i < 6u; ++i) {
    if (kUtilExpandBuilders[i].kind != kUtilExpandBase + i) return false;
  }
  return true;
}
static_assert(verify_util_expand_builders(), "kUtilExpandBuilders index drift");

}  // namespace

bs_mem::Vec<uint8_t> build_util_metallib(uint32_t kind, const bs_smelter_util_cfg_t *cfg) {
  if (kind >= kUtilExpandBase && kind < kUtilExpandBase + 6u) {
    return kUtilExpandBuilders[kind - kUtilExpandBase].fn(cfg);
  }
  return build_util_core_metallib(kind, cfg);
}

}  // namespace forge_air
