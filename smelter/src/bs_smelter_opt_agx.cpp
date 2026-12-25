/*
 * Blacksmith/smelter/src/bs_smelter_opt_agx.cpp
 * Apple Silicon AGX-targeted AIR optimization passes.
 */
#include "bs_smelter_compiler_internal.hpp"
#include "bs_bellows_mem_cpp.hpp"

#include <bit>
#include <cmath>
#include <cstring>
namespace bs::mir {

namespace {

bs_mem::Str fma_suffix_for(const Module &mod, TypeId ty) {
  if (!ty.valid() || ty.id >= mod.types.size()) return "";
  const Type &t = mod.types[ty.id];
  if (t.kind == TypeKind::Float) return "f32";
  if (t.kind == TypeKind::Half)  return "f16";
  if (t.kind == TypeKind::Vector && t.bits_or_count >= 2u && t.bits_or_count <= 4u && t.elem.valid()) {
    const Type &et = mod.types[t.elem.id];
    if (et.kind == TypeKind::Float) return "v" + bs_mem::to_str(t.bits_or_count) + "f32";
    if (et.kind == TypeKind::Half)  return "v" + bs_mem::to_str(t.bits_or_count) + "f16";
  }
  return "";
}

bool try_neg_const_f32(Module &mod, ValueId v, ValueId &out_neg) {
  if (!v.valid() || v.id >= mod.values.size()) return false;
  const ValueDef &vd = mod.values[v.id];
  if (vd.kind != ValueKind::Constant || vd.index >= mod.constants.size()) return false;
  const Constant &c = mod.constants[vd.index];
  const Type &t = mod.types[c.type.id];
  if (t.kind == TypeKind::Float) {
    float f = 0.0f;
    if (c.kind == ConstKind::Float) f = std::bit_cast<float>(c.float_bits);
    else if (c.kind != ConstKind::Zero) return false;
    if (!std::isfinite(f)) return false;
    out_neg = mod.c_float(-f);
    return true;
  }
  return false;
}

bool is_barrier_call(const Module &mod, const Inst &ins) {
  if (ins.op != Op::Call || !ins.callee.valid() || ins.callee.id >= mod.funcs.size()) return false;
  return is_air_barrier_intrinsic(mod.funcs[ins.callee.id].name);
}

bool touches_memory_or_sync(const Module &mod, const Inst &ins) {
  if (ins.op == Op::Load || ins.op == Op::Store || ins.op == Op::Alloca ||
      ins.op == Op::IndirectCall) return true;
  if (ins.op == Op::Call) return !is_pure_air_call(mod, ins.callee);
  return false;
}

bool match_single_use_fmul(const Function &fn, const bs_mem::Vec<uint32_t> &use_count,
                           const bs_mem::Map<uint32_t, std::pair<uint32_t, uint32_t>> &fmul_def,
                           uint32_t bi, ValueId v, ValueId &ma, ValueId &mb,
                           uint32_t &mbi, uint32_t &mii) {
  auto it = fmul_def.find(v.id);
  if (it == fmul_def.end()) return false;
  if (v.id >= use_count.size() || use_count[v.id] != 1u) return false;
  if (it->second.first != bi) return false;
  const Inst &mi = fn.blocks[it->second.first].insts[it->second.second];
  if (mi.op != Op::FMul || mi.args.size() != 2u || mi.no_fast_math) return false;
  ma = mi.args[0];
  mb = mi.args[1];
  mbi = it->second.first;
  mii = it->second.second;
  return true;
}

void collect_fmul_defs(const Function &fn, bs_mem::Vec<uint32_t> &use_count,
                       bs_mem::Map<uint32_t, std::pair<uint32_t, uint32_t>> &fmul_def) {
  for (uint32_t bi = 0u; bi < fn.blocks.size(); bi++) {
    const auto &insts = fn.blocks[bi].insts;
    for (uint32_t ii = 0u; ii < insts.size(); ii++) {
      const Inst &ins = insts[ii];
      for (ValueId a : ins.args) {
        if (a.valid() && a.id < use_count.size()) use_count[a.id]++;
      }
      for (const PhiIncoming &in : ins.phi_in) {
        if (in.val.valid() && in.val.id < use_count.size()) use_count[in.val.id]++;
      }
      if (ins.op == Op::FMul && ins.result.valid() && ins.args.size() == 2u) {
        fmul_def[ins.result.id] = {bi, ii};
      }
    }
  }
}

void fuse_fma_pass(Module &mod, FuncId entry, AgxOptStats *stats) {
  if (fn_preserves_position_invariance(mod.funcs[entry.id]) || mod.funcs[entry.id].float_ctrl_mask != 0u) return;
  const Function &fn = mod.funcs[entry.id];
  bs_mem::Vec<uint32_t> use_count(mod.values.size(), 0u);
  bs_mem::Map<uint32_t, std::pair<uint32_t, uint32_t>> fmul_def;
  collect_fmul_defs(fn, use_count, fmul_def);

  bs_mem::Vec<bs_mem::Vec<uint8_t>> dead_fmul(fn.blocks.size());
  for (size_t bi = 0u; bi < fn.blocks.size(); bi++) {
    dead_fmul[bi].assign(fn.blocks[bi].insts.size(), 0u);
  }

  bool any_fused = false;
  for (uint32_t bi = 0u; bi < mod.funcs[entry.id].blocks.size(); bi++) {
    const size_t n_insts = mod.funcs[entry.id].blocks[bi].insts.size();
    for (size_t ii = 0u; ii < n_insts; ii++) {
      const Inst &ins = mod.funcs[entry.id].blocks[bi].insts[ii];
      if ((ins.op != Op::FAdd && ins.op != Op::FSub) || ins.args.size() != 2u ||
          !ins.result.valid() || ins.no_fast_math) continue;
      bs_mem::Str suf = fma_suffix_for(mod, ins.type);
      if (suf.empty()) continue;

      ValueId ma, mb, addend;
      uint32_t mbi = 0u, mii = 0u;
      bool matched = false;
      if (ins.op == Op::FAdd) {
        if (match_single_use_fmul(mod.funcs[entry.id], use_count, fmul_def, bi, ins.args[0], ma, mb, mbi, mii)) {
          addend = ins.args[1];
          matched = true;
        } else if (match_single_use_fmul(mod.funcs[entry.id], use_count, fmul_def, bi, ins.args[1], ma, mb, mbi, mii)) {
          addend = ins.args[0];
          matched = true;
        }
      } else if (ins.op == Op::FSub) {
        ValueId neg_c;
        if (match_single_use_fmul(mod.funcs[entry.id], use_count, fmul_def, bi, ins.args[0], ma, mb, mbi, mii) &&
            try_neg_const_f32(mod, ins.args[1], neg_c)) {
          addend = neg_c;
          matched = true;
        }
      }
      if (!matched) continue;

      TypeId ty = ins.type;
      FuncId fma_fn = mod.declare_func("air.fma." + suf, ty, {ty, ty, ty});
      Inst &cur = mod.funcs[entry.id].blocks[bi].insts[ii];
      cur.op = Op::Call;
      cur.callee = fma_fn;
      cur.pred = 1u;
      cur.args = {ma, mb, addend};
      dead_fmul[mbi][mii] = 1u;
      any_fused = true;
      if (stats) stats->fma_fused++;
    }
  }
  if (!any_fused) return;

  Function &fn_c = mod.funcs[entry.id];
  for (size_t bi = 0u; bi < fn_c.blocks.size(); bi++) {
    auto &insts = fn_c.blocks[bi].insts;
    bs_mem::Vec<Inst> kept;
    kept.reserve(insts.size());
    for (size_t ii = 0u; ii < insts.size(); ii++) {
      if (!dead_fmul[bi][ii]) kept.push_back(std::move(insts[ii]));
    }
    insts = std::move(kept);
  }
}

void elide_redundant_barriers(Module &mod, FuncId entry, AgxOptStats *stats) {
  Function &fn = mod.funcs[entry.id];
  for (BasicBlock &bb : fn.blocks) {
    bool has_prev = false;
    FuncId prev_callee{};
    bs_mem::Vec<ValueId> prev_args;
    bs_mem::Vec<Inst> kept;
    kept.reserve(bb.insts.size());
    for (Inst &ins : bb.insts) {
      if (is_barrier_call(mod, ins)) {
        if (has_prev && ins.callee == prev_callee && ins.args == prev_args) {
          if (stats) stats->barriers_elided++;
          continue;
        }
        has_prev = true;
        prev_callee = ins.callee;
        prev_args = ins.args;
        kept.push_back(std::move(ins));
        continue;
      }
      if (touches_memory_or_sync(mod, ins)) has_prev = false;
      kept.push_back(std::move(ins));
    }
    bb.insts = std::move(kept);
  }
}

bool sv_starts(const bs_mem::Str &s, const char *pfx) {
  size_t i = 0u;
  while (pfx[i] != '\0') {
    if (i >= s.size() || s[i] != pfx[i]) return false;
    i++;
  }
  return true;
}

bool get_agx_const_i32(const Module &mod, ValueId v, int64_t &out) {
  if (!v.valid() || v.id >= mod.values.size()) return false;
  const ValueDef &vd = mod.values[v.id];
  if (vd.kind != ValueKind::Constant || vd.index >= mod.constants.size()) return false;
  const Constant &c = mod.constants[vd.index];
  if (mod.types[c.type.id].kind != TypeKind::Int) return false;
  if (c.kind == ConstKind::Zero) { out = 0; return true; }
  if (c.kind == ConstKind::Int)  { out = c.int_val; return true; }
  return false;
}

uint32_t agx_type_byte_size(const Module &mod, TypeId ty, int depth = 0) {
  if (depth > 8 || !ty.valid() || ty.id >= mod.types.size()) return 0u;
  const Type &t = mod.types[ty.id];
  if (t.kind == TypeKind::Int) return (t.bits_or_count + 7u) / 8u;
  if (t.kind == TypeKind::Half) return 2u;
  if (t.kind == TypeKind::Float) return 4u;
  if (t.kind == TypeKind::Pointer) return 8u;
  if (t.kind == TypeKind::Vector || t.kind == TypeKind::Array) {
    uint32_t eb = agx_type_byte_size(mod, t.elem, depth + 1);
    return (eb > 0u && t.bits_or_count > 0u) ? (eb * t.bits_or_count) : 0u;
  }
  return 0u;
}

/* Traces a texture handle back to either a discrete param or a constant-offset ArgBuf load. */
bool trace_tex_origin(const Module &mod, const bs_mem::Map<uint32_t, const Inst *> &def_map,
                      ValueId tex_val, uint64_t &out_key, uint32_t &out_root_param) {
  out_key = 0ull;
  out_root_param = UINT32_MAX;
  if (!tex_val.valid() || tex_val.id >= mod.values.size()) return false;
  if (mod.values[tex_val.id].kind == ValueKind::Param) {
    out_root_param = tex_val.id;
    out_key = (1ull << 62) | tex_val.id;
    return true;
  }
  auto it = def_map.find(tex_val.id);
  if (it == def_map.end() || it->second->op != Op::Load || it->second->args.empty()) return false;
  ValueId ptr = it->second->args[0];
  int64_t total_off = 0;
  bool is_const_off = true;
  for (int depth = 0; depth < 16; depth++) {
    if (!ptr.valid() || ptr.id >= mod.values.size()) return false;
    if (mod.values[ptr.id].kind == ValueKind::Param) {
      out_root_param = ptr.id;
      if (!is_const_off || total_off < 0 || total_off > 0xFFFFFFFFll) return false;
      out_key = (2ull << 62) | (static_cast<uint64_t>(ptr.id) << 32) | static_cast<uint32_t>(total_off);
      return true;
    }
    auto pit = def_map.find(ptr.id);
    if (pit == def_map.end()) return false;
    const Inst *pins = pit->second;
    if (pins->op == Op::BitCast && !pins->args.empty()) {
      ptr = pins->args[0];
    } else if (pins->op == Op::Gep && pins->args.size() >= 2u) {
      int64_t d = 0;
      TypeId base_ty = mod.value_type(pins->args[0]);
      uint32_t esz = (base_ty.valid() && base_ty.id < mod.types.size() &&
                      mod.types[base_ty.id].kind == TypeKind::Pointer)
                         ? agx_type_byte_size(mod, mod.types[base_ty.id].elem)
                         : 0u;
      if (pins->args.size() != 2u || esz == 0u || !get_agx_const_i32(mod, pins->args[1], d)) {
        is_const_off = false;
      } else {
        total_off += d * static_cast<int64_t>(esz);
      }
      ptr = pins->args[0];
    } else {
      return false;
    }
  }
  return false;
}

constexpr uint8_t kReachSync = 1u << 0;
constexpr uint8_t kReachRead = 1u << 1;

bool is_tex_read_intrinsic(const bs_mem::Str &nm) {
  static constexpr const char *kReadPrefixes[] = {
      "air.read_texture_", "air.read_depth_", "air.sample_texture_",
      "air.sample_depth_", "air.sample_compare_depth_", "air.gather_",
  };
  for (const char *pfx : kReadPrefixes) {
    if (sv_starts(nm, pfx)) return true;
  }
  return false;
}

bool is_sync_or_atomic_intrinsic(const bs_mem::Str &nm) {
  return nm == "air.wg.barrier" || nm == "air.simdgroup.barrier" ||
         sv_starts(nm, "air.atomic.") || sv_starts(nm, "air.atomic_");
}

uint8_t inst_reach_bit(const Module &mod, const Inst &ins) {
  if (ins.op == Op::IndirectCall) return static_cast<uint8_t>(kReachSync | kReachRead);
  if (ins.op != Op::Call || !ins.callee.valid() || ins.callee.id >= mod.funcs.size()) return 0u;
  const Function &callee = mod.funcs[ins.callee.id];
  if (!callee.is_decl) return static_cast<uint8_t>(kReachSync | kReachRead);
  const bs_mem::Str &nm = callee.name;
  if (is_sync_or_atomic_intrinsic(nm)) return kReachSync;
  if (is_tex_read_intrinsic(nm)) return kReachRead;
  return 0u;
}

/* Computes per-block backward CFG reachability of sync/atomic ops and texture/depth reads. */
void compute_post_reach_masks(const Module &mod, const Function &fn, bs_mem::Vec<uint8_t> &out_mask) {
  const size_t n_bb = fn.blocks.size();
  bs_mem::Vec<uint8_t> gen(n_bb, 0u);
  bs_mem::Vec<uint8_t> in_mask(n_bb, 0u);
  out_mask.assign(n_bb, 0u);
  for (size_t bi = 0u; bi < n_bb; bi++) {
    uint8_t g = 0u;
    for (const Inst &ins : fn.blocks[bi].insts) g |= inst_reach_bit(mod, ins);
    gen[bi] = g;
    in_mask[bi] = g;
  }
  bool changed = true;
  while (changed) {
    changed = false;
    for (size_t bi = n_bb; bi-- > 0u;) {
      const auto &insts = fn.blocks[bi].insts;
      uint8_t om = 0u;
      if (!insts.empty()) {
        const Inst &term = insts.back();
        if (term.op == Op::Br && term.target0.valid() && term.target0.id < n_bb) {
          om |= in_mask[term.target0.id];
        } else if (term.op == Op::CondBr) {
          if (term.target0.valid() && term.target0.id < n_bb) om |= in_mask[term.target0.id];
          if (term.target1.valid() && term.target1.id < n_bb) om |= in_mask[term.target1.id];
        }
      }
      uint8_t im = static_cast<uint8_t>(gen[bi] | om);
      if (om != out_mask[bi] || im != in_mask[bi]) {
        out_mask[bi] = om;
        in_mask[bi] = im;
        changed = true;
      }
    }
  }
}

void elide_write_only_tex_fences(Module &mod, FuncId entry, AgxOptStats *stats) {
  Function &fn = mod.funcs[entry.id];
  bs_mem::Map<uint32_t, const Inst *> def_map;
  bool any_fence = false;
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.result.valid()) def_map[ins.result.id] = &ins;
      if (ins.op == Op::Call && ins.callee.valid() && ins.callee.id < mod.funcs.size() &&
          sv_starts(mod.funcs[ins.callee.id].name, "air.fence_texture_")) {
        any_fence = true;
      }
    }
  }
  if (!any_fence) return;

  bs_mem::Set<uint64_t> read_keys;
  bs_mem::Set<uint32_t> dyn_read_roots;
  bool has_unrooted_read = false;
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.op != Op::Call || !ins.callee.valid() || ins.callee.id >= mod.funcs.size() || ins.args.empty()) continue;
      if (!is_tex_read_intrinsic(mod.funcs[ins.callee.id].name)) continue;
      uint64_t key = 0ull;
      uint32_t root = UINT32_MAX;
      if (trace_tex_origin(mod, def_map, ins.args[0], key, root)) {
        read_keys.insert(key);
      } else if (root != UINT32_MAX) {
        dyn_read_roots.insert(root);
      } else {
        has_unrooted_read = true;
      }
    }
  }
  if (has_unrooted_read) return;

  bs_mem::Vec<uint8_t> out_mask;
  compute_post_reach_masks(mod, fn, out_mask);

  bs_mem::Vec<bs_mem::Vec<uint8_t>> drop(fn.blocks.size());
  bool any_drop = false;
  for (size_t bi = 0u; bi < fn.blocks.size(); bi++) {
    const auto &insts = fn.blocks[bi].insts;
    drop[bi].assign(insts.size(), 0u);
    uint8_t after = out_mask[bi];
    for (size_t ii = insts.size(); ii-- > 0u;) {
      const Inst &ins = insts[ii];
      if (ins.op == Op::Call && ins.callee.valid() && ins.callee.id < mod.funcs.size() &&
          !ins.args.empty() && sv_starts(mod.funcs[ins.callee.id].name, "air.fence_texture_")) {
        uint64_t key = 0ull;
        uint32_t root = UINT32_MAX;
        if ((after & (kReachSync | kReachRead)) == 0u &&
            trace_tex_origin(mod, def_map, ins.args[0], key, root) &&
            read_keys.find(key) == read_keys.end() &&
            dyn_read_roots.find(root) == dyn_read_roots.end()) {
          drop[bi][ii] = 1u;
          any_drop = true;
          if (stats) stats->barriers_elided++;
        }
      } else {
        after |= inst_reach_bit(mod, ins);
      }
    }
  }
  if (!any_drop) return;
  for (size_t bi = 0u; bi < fn.blocks.size(); bi++) {
    auto &insts = fn.blocks[bi].insts;
    bs_mem::Vec<Inst> kept;
    kept.reserve(insts.size());
    for (size_t ii = 0u; ii < insts.size(); ii++) {
      if (!drop[bi][ii]) kept.push_back(std::move(insts[ii]));
    }
    insts = std::move(kept);
  }
}

uint32_t agx_rt_query_root(const bs_mem::Map<uint32_t, const Inst *> &def_map, ValueId v,
                           bool *out_truncated = nullptr) {
  if (out_truncated) *out_truncated = false;
  ValueId cur = v;
  for (int depth = 0; depth < 32 && cur.valid(); depth++) {
    auto it = def_map.find(cur.id);
    if (it == def_map.end()) return cur.id;
    const Inst &ins = *it->second;
    if ((ins.op == Op::BitCast || ins.op == Op::Gep) && !ins.args.empty()) {
      cur = ins.args[0];
      continue;
    }
    return cur.id;
  }
  if (cur.valid()) {
    auto it = def_map.find(cur.id);
    if (it != def_map.end() && (it->second->op == Op::BitCast || it->second->op == Op::Gep)) {
      if (out_truncated) *out_truncated = true;
      return UINT32_MAX;
    }
    return cur.id;
  }
  return UINT32_MAX;
}

void agx_mark_all_rt_aabb(bs_mem::Map<uint32_t, uint8_t> &q_aabb) {
  for (auto &kv : q_aabb) kv.second = 1u;
}

bool agx_is_aabb_query_intrinsic(const bs_mem::Str &nm) {
  return sv_starts(nm, "air.commit_bounding_box_intersection_") ||
         sv_starts(nm, "air.is_candidate_non_opaque_bounding_box_") ||
         sv_starts(nm, "air.get_candidate_intersection_type_");
}

void agx_scan_rt_query_uses(const Module &mod, const Function &fn,
                            const bs_mem::Map<uint32_t, const Inst *> &def_map,
                            bs_mem::Map<uint32_t, uint8_t> &q_aabb) {
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      for (const PhiIncoming &in : ins.phi_in) {
        bool trunc = false;
        auto it = q_aabb.find(agx_rt_query_root(def_map, in.val, &trunc));
        if (trunc) { agx_mark_all_rt_aabb(q_aabb); return; }
        if (it != q_aabb.end()) it->second = 1u;
      }
      if (ins.op == Op::BitCast) continue;
      if (ins.op == Op::Gep) {
        if (!ins.args.empty()) {
          bool trunc = false;
          auto it = q_aabb.find(agx_rt_query_root(def_map, ins.args[0], &trunc));
          if (trunc) { agx_mark_all_rt_aabb(q_aabb); return; }
          if (it != q_aabb.end()) {
            for (size_t ai = 1u; ai < ins.args.size(); ai++) {
              int64_t idx = 0;
              if (!get_agx_const_i32(mod, ins.args[ai], idx) || idx != 0) it->second = 1u;
            }
          }
        }
        continue;
      }
      if (ins.op == Op::Call && ins.callee.valid() && ins.callee.id < mod.funcs.size()) {
        const bs_mem::Str &nm = mod.funcs[ins.callee.id].name;
        const bool is_air = sv_starts(nm, "air.");
        const bool is_aabb = is_air && agx_is_aabb_query_intrinsic(nm);
        for (size_t ai = 0u; ai < ins.args.size(); ai++) {
          bool trunc = false;
          uint32_t root = agx_rt_query_root(def_map, ins.args[ai], &trunc);
          if (trunc) { agx_mark_all_rt_aabb(q_aabb); return; }
          auto it = q_aabb.find(root);
          if (it == q_aabb.end()) {
            if (is_aabb && ai == 0u) { agx_mark_all_rt_aabb(q_aabb); return; }
            continue;
          }
          if (!is_air || ai != 0u || is_aabb) it->second = 1u;
        }
        continue;
      }
      for (ValueId a : ins.args) {
        bool trunc = false;
        auto it = q_aabb.find(agx_rt_query_root(def_map, a, &trunc));
        if (trunc) { agx_mark_all_rt_aabb(q_aabb); return; }
        if (it != q_aabb.end()) it->second = 1u;
      }
    }
  }
}

void specialize_rt_queries(Module &mod, FuncId entry, AgxOptStats *stats) {
  Function &fn = mod.funcs[entry.id];
  bs_mem::Map<uint32_t, const Inst *> def_map;
  bs_mem::Map<uint32_t, uint8_t> q_aabb;
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.result.valid()) def_map[ins.result.id] = &ins;
    }
  }
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.op != Op::Call || !ins.callee.valid() || ins.callee.id >= mod.funcs.size()) continue;
      if (ins.args.size() != 18u) continue;
      if (!sv_starts(mod.funcs[ins.callee.id].name, "air.reset_intersection_query.")) continue;
      uint32_t root = agx_rt_query_root(def_map, ins.args[0]);
      if (root != UINT32_MAX) q_aabb[root] = 0u;
    }
  }
  if (q_aabb.empty()) return;

  agx_scan_rt_query_uses(mod, fn, def_map, q_aabb);

  for (BasicBlock &bb : fn.blocks) {
    for (Inst &ins : bb.insts) {
      if (ins.op != Op::Call || !ins.callee.valid() || ins.callee.id >= mod.funcs.size()) continue;
      if (ins.args.size() != 18u) continue;
      if (!sv_starts(mod.funcs[ins.callee.id].name, "air.reset_intersection_query.")) continue;
      if (stats) stats->rt_queries_total++;
      int64_t gtype = 0;
      if (!get_agx_const_i32(mod, ins.args[12], gtype) || gtype != 3) continue;
      uint32_t root = agx_rt_query_root(def_map, ins.args[0]);
      auto it = q_aabb.find(root);
      /* Only specialize assume_geometry_type = triangle when THIS query never handles
       * AABBs and never escapes; never specialize from geom_cull alone since mixed TLASes can contain AABBs. */
      if (it != q_aabb.end() && it->second == 0u) {
        ins.args[12] = mod.c_i32(1); /* geometry_type::triangle */
        if (stats) stats->rt_queries_specialized++;
      }
    }
  }
}

struct AgxByteAllocaPlan {
  bs_mem::Vec<uint32_t>            num_words;
  bs_mem::Vec<uint8_t>             eligible;
  bs_mem::Map<uint32_t, uint32_t>  alloca_owner;
  bs_mem::Map<uint32_t, uint32_t>  i8_ptr_owner;
  bs_mem::Map<uint32_t, uint32_t>  typed_ptr_owner;
};

/* Apple AGX backend ICEs on >=256-word (>=1024B) typed i32* allocas with 256+ distinct
 * word slices (proven on graphicsfuzz maze-flatten), while <=255-word [N x i8] allocas
 * with dynamic byte GEPs silently miscompile across stages (proven on Enshrouded CS 1161
 * and graphicsfuzz discard shaders). */
constexpr uint32_t kAgxMaxWordAllocaWords = 255u;

bool agx_get_const_i64(const Module &mod, ValueId v, int64_t *out_val, bool *out_is_const) {
  *out_is_const = false;
  if (!v.valid() || v.id >= mod.values.size()) return false;
  const ValueDef &vd = mod.values[v.id];
  if (vd.kind != ValueKind::Constant || vd.index >= mod.constants.size()) return false;
  const Constant &kc = mod.constants[vd.index];
  if (kc.kind == ConstKind::Zero) { *out_is_const = true; *out_val = 0; return true; }
  if (kc.kind == ConstKind::Int)  { *out_is_const = true; *out_val = kc.int_val; return true; }
  return false;
}

bool agx_offset_aligned4(const Module &mod, const bs_mem::Map<uint32_t, const Inst *> &def_map,
                         ValueId v, int depth) {
  if (depth > 8 || !v.valid() || v.id >= mod.values.size()) return false;
  int64_t cv = 0; bool is_c = false;
  if (agx_get_const_i64(mod, v, &cv, &is_c)) return (cv & 3ll) == 0ll;
  auto it = def_map.find(v.id);
  if (it == def_map.end()) return false;
  const Inst &ins = *it->second;
  if (ins.op == Op::Shl && ins.args.size() == 2u) {
    int64_t sh = 0; bool sc = false;
    return agx_get_const_i64(mod, ins.args[1], &sh, &sc) && sh >= 2ll;
  }
  if ((ins.op == Op::Mul || ins.op == Op::And) && ins.args.size() == 2u) {
    return agx_offset_aligned4(mod, def_map, ins.args[0], depth + 1) ||
           agx_offset_aligned4(mod, def_map, ins.args[1], depth + 1);
  }
  if ((ins.op == Op::Add || ins.op == Op::Sub || ins.op == Op::Or) && ins.args.size() == 2u) {
    return agx_offset_aligned4(mod, def_map, ins.args[0], depth + 1) &&
           agx_offset_aligned4(mod, def_map, ins.args[1], depth + 1);
  }
  if (ins.op == Op::Select && ins.args.size() == 3u) {
    return agx_offset_aligned4(mod, def_map, ins.args[1], depth + 1) &&
           agx_offset_aligned4(mod, def_map, ins.args[2], depth + 1);
  }
  if ((ins.op == Op::ZExt || ins.op == Op::SExt) && ins.args.size() == 1u) {
    return agx_offset_aligned4(mod, def_map, ins.args[0], depth + 1);
  }
  return false;
}

bool agx_collect_byte_allocas(const Module &mod, const Function &fn, TypeId i8p0, AgxByteAllocaPlan &p) {
  if (fn.blocks.empty()) return false;
  for (const Inst &ins : fn.blocks[0].insts) {
    if (ins.op != Op::Alloca || !ins.result.valid() || !ins.type.valid()) continue;
    if (ins.pred > 0u && ins.pred < 4u) continue;
    const Type &pt = mod.types[ins.type.id];
    if (pt.kind != TypeKind::Pointer || pt.bits_or_count != 0u || !pt.elem.valid()) continue;
    const Type &at = mod.types[pt.elem.id];
    if (at.kind != TypeKind::Array || !at.elem.valid() || at.bits_or_count == 0u || (at.bits_or_count & 3u) != 0u) continue;
    const Type &et = mod.types[at.elem.id];
    if (et.kind != TypeKind::Int || et.bits_or_count != 8u) continue;
    uint32_t words = at.bits_or_count / 4u;
    if (words > kAgxMaxWordAllocaWords) continue;
    uint32_t cid = static_cast<uint32_t>(p.num_words.size());
    p.num_words.push_back(words);
    p.eligible.push_back(1u);
    p.alloca_owner[ins.result.id] = cid;
  }
  if (p.num_words.empty()) return false;
  bs_mem::Map<uint32_t, const Inst *> def_map;
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.result.valid()) def_map[ins.result.id] = &ins;
      if (ins.op == Op::BitCast && ins.args.size() == 1u && ins.result.valid() && ins.type == i8p0) {
        auto it = p.alloca_owner.find(ins.args[0].id);
        if (it != p.alloca_owner.end()) p.i8_ptr_owner[ins.result.id] = it->second;
      }
    }
  }
  for (bool grew = true; grew; ) {
    grew = false;
    for (const BasicBlock &bb : fn.blocks) {
      for (const Inst &ins : bb.insts) {
        if (ins.op != Op::Gep || ins.args.size() != 2u || !ins.result.valid() || ins.type != i8p0) continue;
        auto it = p.i8_ptr_owner.find(ins.args[0].id);
        if (it == p.i8_ptr_owner.end() || p.i8_ptr_owner.find(ins.result.id) != p.i8_ptr_owner.end()) continue;
        if (!agx_offset_aligned4(mod, def_map, ins.args[1], 0)) { p.eligible[it->second] = 0u; continue; }
        p.i8_ptr_owner[ins.result.id] = it->second;
        grew = true;
      }
    }
  }
  return true;
}

void agx_validate_byte_allocas(const Module &mod, const Function &fn, TypeId i8p0, AgxByteAllocaPlan &p) {
  auto check_i8_use = [&](const Inst &ins, uint32_t cid, ValueId a) {
    if (ins.op == Op::Gep && ins.args.size() == 2u && ins.args[0] == a && ins.type == i8p0 &&
        ins.result.valid() && p.i8_ptr_owner.find(ins.result.id) != p.i8_ptr_owner.end()) return;
    if (ins.op == Op::BitCast && ins.args.size() == 1u && ins.args[0] == a && ins.result.valid() && ins.type.valid()) {
      const Type &dt = mod.types[ins.type.id];
      if (dt.kind == TypeKind::Pointer && dt.bits_or_count == 0u && agx_type_byte_size(mod, dt.elem) >= 4u) {
        p.typed_ptr_owner[ins.result.id] = cid;
        return;
      }
    }
    p.eligible[cid] = 0u;
  };
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      for (const PhiIncoming &in : ins.phi_in) {
        auto ia = p.alloca_owner.find(in.val.id);  if (ia != p.alloca_owner.end()) p.eligible[ia->second] = 0u;
        auto ip = p.i8_ptr_owner.find(in.val.id);  if (ip != p.i8_ptr_owner.end()) p.eligible[ip->second] = 0u;
      }
      for (ValueId a : ins.args) {
        auto ia = p.alloca_owner.find(a.id);
        if (ia != p.alloca_owner.end()) {
          if (!(ins.op == Op::BitCast && ins.args.size() == 1u && ins.args[0] == a && ins.type == i8p0)) {
            p.eligible[ia->second] = 0u;
          }
        }
        auto ip = p.i8_ptr_owner.find(a.id);
        if (ip != p.i8_ptr_owner.end()) check_i8_use(ins, ip->second, a);
      }
    }
  }
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      for (const PhiIncoming &in : ins.phi_in) {
        auto it = p.typed_ptr_owner.find(in.val.id);
        if (it != p.typed_ptr_owner.end()) p.eligible[it->second] = 0u;
      }
      for (size_t ai = 0u; ai < ins.args.size(); ai++) {
        auto it = p.typed_ptr_owner.find(ins.args[ai].id);
        if (it == p.typed_ptr_owner.end()) continue;
        bool ok = (ai == 0u && (ins.op == Op::Load || ins.op == Op::Store) && (ins.pred == 0u || ins.pred >= 4u));
        if (!ok) p.eligible[it->second] = 0u;
      }
    }
  }
}

void agx_rewrite_byte_allocas(Module &mod, Function &fn, const AgxByteAllocaPlan &p) {
  TypeId i32_ty = mod.ty_i32(), i32p0 = mod.ty_ptr(i32_ty, 0u);
  bs_mem::Map<uint32_t, ValueId> repl;
  for (BasicBlock &bb : fn.blocks) {
    bs_mem::Vec<Inst> out;
    out.reserve(bb.insts.size() + 8u);
    for (Inst &ins : bb.insts) {
      if (ins.op == Op::Alloca && ins.result.valid()) {
        auto ia = p.alloca_owner.find(ins.result.id);
        if (ia != p.alloca_owner.end() && p.eligible[ia->second]) {
          TypeId nty = mod.ty_ptr(mod.ty_array(i32_ty, p.num_words[ia->second]), 0u);
          ins.type = nty; mod.values[ins.result.id].type = nty;
        }
        out.push_back(std::move(ins)); continue;
      }
      if (ins.op == Op::BitCast && ins.args.size() == 1u && ins.result.valid()) {
        auto ia = p.alloca_owner.find(ins.args[0].id);
        if (ia != p.alloca_owner.end() && p.eligible[ia->second]) {
          ins.type = i32p0; mod.values[ins.result.id].type = i32p0;
          out.push_back(std::move(ins)); continue;
        }
        auto ip = p.i8_ptr_owner.find(ins.args[0].id);
        if (ip != p.i8_ptr_owner.end() && p.eligible[ip->second] && ins.type == i32p0) {
          repl[ins.result.id] = ins.args[0];
          continue;
        }
      }
      if (ins.op == Op::Gep && ins.args.size() == 2u && ins.result.valid()) {
        auto ip = p.i8_ptr_owner.find(ins.args[0].id);
        if (ip != p.i8_ptr_owner.end() && p.eligible[ip->second]) {
          int64_t cv = 0; bool is_c = false;
          agx_get_const_i64(mod, ins.args[1], &cv, &is_c);
          if (is_c) {
            ins.args[1] = mod.c_int(mod.value_type(ins.args[1]), cv / 4ll);
          } else {
            TypeId oty = mod.value_type(ins.args[1]);
            uint32_t vid = static_cast<uint32_t>(mod.values.size());
            mod.values.push_back(ValueDef{ValueKind::Inst, oty, 0u});
            Inst sh; sh.op = Op::AShr; sh.result = ValueId{vid}; sh.type = oty;
            sh.args = {ins.args[1], mod.c_int(oty, 2)};
            out.push_back(std::move(sh));
            ins.args[1] = ValueId{vid};
          }
          ins.type = i32p0; mod.values[ins.result.id].type = i32p0;
        }
      }
      out.push_back(std::move(ins));
    }
    bb.insts = std::move(out);
  }
  if (repl.empty()) return;
  for (BasicBlock &bb : fn.blocks) {
    for (Inst &ins : bb.insts) {
      for (ValueId &a : ins.args) {
        auto it = repl.find(a.id); if (it != repl.end()) a = it->second;
      }
      for (PhiIncoming &in : ins.phi_in) {
        auto it = repl.find(in.val.id); if (it != repl.end()) in.val = it->second;
      }
    }
  }
}

struct AgxNullCheckSpec {
  const char *opaque_name;
  const char *air_fn;
};

constexpr AgxNullCheckSpec kAgxNullCheckTable[] = {
  { "struct._texture_1d_t",                      "air.is_null_texture_1d"                      },
  { "struct._texture_1d_array_t",                "air.is_null_texture_1d_array"                },
  { "struct._texture_buffer_1d_t",               "air.is_null_texture_buffer_1d"               },
  { "struct._texture_2d_t",                      "air.is_null_texture_2d"                      },
  { "struct._texture_2d_array_t",                "air.is_null_texture_2d_array"                },
  { "struct._texture_2d_ms_t",                   "air.is_null_texture_2d_ms"                   },
  { "struct._texture_2d_ms_array_t",             "air.is_null_texture_2d_ms_array"             },
  { "struct._texture_3d_t",                      "air.is_null_texture_3d"                      },
  { "struct._texture_cube_t",                    "air.is_null_texture_cube"                    },
  { "struct._texture_cube_array_t",              "air.is_null_texture_cube_array"              },
  { "struct._depth_2d_t",                        "air.is_null_depth_2d"                        },
  { "struct._depth_2d_array_t",                  "air.is_null_depth_2d_array"                  },
  { "struct._depth_2d_ms_t",                     "air.is_null_depth_2d_ms"                     },
  { "struct._depth_2d_ms_array_t",               "air.is_null_depth_2d_ms_array"               },
  { "struct._depth_cube_t",                      "air.is_null_depth_cube"                      },
  { "struct._depth_cube_array_t",                "air.is_null_depth_cube_array"                },
  { "struct._instance_acceleration_structure_t", "air.is_null_instance_acceleration_structure" },
};

const char *agx_null_check_fn_for_type(const Module &mod, TypeId ty) {
  if (!ty.valid() || ty.id >= mod.types.size()) return nullptr;
  const Type &pt = mod.types[ty.id];
  if (pt.kind != TypeKind::Pointer || pt.bits_or_count != 1u || !pt.elem.valid()) return nullptr;
  const Type &et = mod.types[pt.elem.id];
  if (et.kind != TypeKind::OpaqueStruct) return nullptr;
  for (const AgxNullCheckSpec &s : kAgxNullCheckTable) {
    if (et.name == s.opaque_name) return s.air_fn;
  }
  return nullptr;
}

bool is_agx_null_check_call(const Module &mod, const Inst &ins) {
  if (ins.op != Op::Call || !ins.result.valid() || ins.args.size() != 1u) return false;
  if (!ins.callee.valid() || ins.callee.id >= mod.funcs.size()) return false;
  return classify_air_intrinsic(mod.funcs[ins.callee.id].name) == 7u;
}

ValueId agx_unwrap_null_check_arg(
    const Module &mod, const Function &fn,
    const bs_mem::Map<uint32_t, std::pair<uint32_t, uint32_t>> &def_pos,
    ValueId v, const char *&out_fn_name) {
  out_fn_name = agx_null_check_fn_for_type(mod, mod.value_type(v));
  if (!out_fn_name) return ValueId{};
  for (int depth = 0; depth < 8; depth++) {
    auto it = def_pos.find(v.id);
    if (it == def_pos.end()) break;
    const Inst &ins = fn.blocks[it->second.first].insts[it->second.second];
    if (ins.op != Op::BitCast || ins.args.size() != 1u) break;
    const char *src_fn = agx_null_check_fn_for_type(mod, mod.value_type(ins.args[0]));
    if (!src_fn) break;
    v = ins.args[0];
    out_fn_name = src_fn;
  }
  return v;
}

struct AgxNullHoistItem {
  ValueId     base;
  ValueId     new_val;
  FuncId      callee;
  const char *fn_name = nullptr;
  uint32_t    def_bb  = 0u;
  uint32_t    def_ii  = 0u;
  bool        at_top  = true;
};

struct AgxNullHoistPlan {
  bs_mem::Vec<AgxNullHoistItem>    items;
  bs_mem::Map<uint32_t, uint32_t>  old_to_item;
  bs_mem::Vec<bs_mem::Vec<uint8_t>> drop;
};

bool agx_plan_null_hoists(const Module &mod, const Function &fn, AgxNullHoistPlan &plan) {
  bool any_null = false;
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (is_agx_null_check_call(mod, ins)) { any_null = true; break; }
    }
    if (any_null) break;
  }
  if (!any_null) return false;

  bs_mem::Map<uint32_t, std::pair<uint32_t, uint32_t>> def_pos;
  plan.drop.resize(fn.blocks.size());
  for (uint32_t bi = 0u; bi < fn.blocks.size(); bi++) {
    const auto &insts = fn.blocks[bi].insts;
    plan.drop[bi].assign(insts.size(), 0u);
    for (uint32_t ii = 0u; ii < insts.size(); ii++) {
      if (insts[ii].result.valid()) def_pos[insts[ii].result.id] = {bi, ii};
    }
  }

  bs_mem::Map<uint32_t, uint32_t> base_to_item;
  for (uint32_t bi = 0u; bi < fn.blocks.size(); bi++) {
    const auto &insts = fn.blocks[bi].insts;
    for (uint32_t ii = 0u; ii < insts.size(); ii++) {
      const Inst &ins = insts[ii];
      if (!is_agx_null_check_call(mod, ins)) continue;
      const char *fn_name = nullptr;
      ValueId base = agx_unwrap_null_check_arg(mod, fn, def_pos, ins.args[0], fn_name);
      if (!base.valid() || !fn_name) continue;
      auto bi_it = base_to_item.find(base.id);
      uint32_t idx = 0u;
      if (bi_it == base_to_item.end()) {
        idx = static_cast<uint32_t>(plan.items.size());
        AgxNullHoistItem item{};
        item.base = base;
        item.fn_name = fn_name;
        auto dp = def_pos.find(base.id);
        if (dp != def_pos.end()) {
          item.def_bb = dp->second.first;
          item.def_ii = dp->second.second;
          item.at_top = (fn.blocks[item.def_bb].insts[item.def_ii].op == Op::Phi);
        } else {
          item.def_bb = 0u;
          item.at_top = true;
        }
        plan.items.push_back(item);
        base_to_item[base.id] = idx;
      } else {
        idx = bi_it->second;
      }
      plan.old_to_item[ins.result.id] = idx;
      plan.drop[bi][ii] = 1u;
    }
  }
  return !plan.items.empty();
}

void agx_apply_null_hoists(Module &mod, FuncId entry, AgxNullHoistPlan &plan) {
  TypeId i1_ty = mod.ty_i1();
  for (AgxNullHoistItem &item : plan.items) {
    item.callee = mod.declare_func(item.fn_name, i1_ty, {mod.value_type(item.base)});
    uint32_t vid = static_cast<uint32_t>(mod.values.size());
    mod.values.push_back(ValueDef{ValueKind::Inst, i1_ty, 0u});
    item.new_val = ValueId{vid};
  }

  Function &fn = mod.funcs[entry.id];
  bs_mem::Vec<bs_mem::Vec<Inst>> insert_top(fn.blocks.size());
  bs_mem::Map<uint64_t, Inst> insert_after;
  for (const AgxNullHoistItem &item : plan.items) {
    Inst h{};
    h.op = Op::Call;
    h.result = item.new_val;
    h.type = i1_ty;
    h.callee = item.callee;
    h.args = {item.base};
    if (item.at_top) {
      insert_top[item.def_bb].push_back(std::move(h));
    } else {
      uint64_t key = (static_cast<uint64_t>(item.def_bb) << 32) | item.def_ii;
      insert_after[key] = std::move(h);
    }
  }

  for (uint32_t bi = 0u; bi < fn.blocks.size(); bi++) {
    auto &insts = fn.blocks[bi].insts;
    bs_mem::Vec<Inst> out;
    out.reserve(insts.size() + insert_top[bi].size() + 4u);
    bool top_flushed = insert_top[bi].empty();
    for (uint32_t ii = 0u; ii < insts.size(); ii++) {
      Inst &ins = insts[ii];
      if (!top_flushed && ins.op != Op::Phi && !(bi == 0u && ins.op == Op::Alloca)) {
        for (Inst &h : insert_top[bi]) out.push_back(std::move(h));
        top_flushed = true;
      }
      if (!plan.drop[bi][ii]) {
        for (ValueId &a : ins.args) {
          auto it = plan.old_to_item.find(a.id);
          if (it != plan.old_to_item.end()) a = plan.items[it->second].new_val;
        }
        for (PhiIncoming &in : ins.phi_in) {
          auto it = plan.old_to_item.find(in.val.id);
          if (it != plan.old_to_item.end()) in.val = plan.items[it->second].new_val;
        }
        out.push_back(std::move(ins));
      }
      auto ia = insert_after.find((static_cast<uint64_t>(bi) << 32) | ii);
      if (ia != insert_after.end()) out.push_back(std::move(ia->second));
    }
    insts = std::move(out);
  }
}

ValueId agx_new_inst_val(Module &mod, TypeId ty) {
  uint32_t vid = static_cast<uint32_t>(mod.values.size());
  mod.values.push_back(ValueDef{ValueKind::Inst, ty, 0u});
  return ValueId{vid};
}

/* Apple Silicon's homogeneous TBDR clipper treats clip-space w = ±inf as finite ±FLT_MAX
 * (rasterizing giant screen-spanning wedges instead of discarding like desktop clippers).
 * Pure integer bitwise canonicalization (bitcast -> mask -> icmp -> select -> bitcast)
 * turns pos.w == ±inf into qNaN (cleanly discarded on AGX), immune to no-infs/no-nans
 * fast-math flags while leaving every finite pos.w bit-identical. */
ValueId agx_emit_sanitize_pos_w(Module &mod, bs_mem::Vec<Inst> &out, ValueId pos_f4) {
  TypeId f4_ty  = mod.ty_f4();
  TypeId f32_ty = mod.ty_float();
  TypeId i32_ty = mod.ty_i32();
  TypeId i1_ty  = mod.ty_i1();
  if (!pos_f4.valid() || mod.value_type(pos_f4) != f4_ty) return pos_f4;

  auto push_op = [&](Op op, TypeId ty, uint32_t pred, bs_mem::Vec<ValueId> args) -> ValueId {
    ValueId r = agx_new_inst_val(mod, ty);
    Inst ins{};
    ins.op     = op;
    ins.result = r;
    ins.type   = ty;
    ins.pred   = pred;
    ins.args   = std::move(args);
    out.push_back(std::move(ins));
    return r;
  };
  ValueId w       = push_op(Op::ExtractElement, f32_ty, 0u, {pos_f4, mod.c_i32(3)});
  ValueId wb      = push_op(Op::BitCast, i32_ty, 0u, {w});
  ValueId abs_wb  = push_op(Op::And, i32_ty, 0u, {wb, mod.c_i32(0x7FFFFFFF)});
  ValueId is_inf  = push_op(Op::ICmp, i1_ty, static_cast<uint32_t>(ICmpPred::Eq),
                            {abs_wb, mod.c_i32(0x7F800000)});
  ValueId safe_wb = push_op(Op::Select, i32_ty, 0u, {is_inf, mod.c_i32(0x7FC00000), wb});
  ValueId safe_w  = push_op(Op::BitCast, f32_ty, 0u, {safe_wb});
  return push_op(Op::InsertElement, f4_ty, 0u, {pos_f4, safe_w, mod.c_i32(3)});
}

}  // namespace

void legalize_agx_pos_inf(Module &mod, FuncId entry) {
  if (!entry.valid() || entry.id >= mod.funcs.size()) return;
  TypeId f4_ty = mod.ty_f4();
  Function &fn = mod.funcs[entry.id];
  if (fn.is_decl || fn.blocks.empty()) return;
  if (fn.stage == Stage::Vertex) {
    uint32_t pos_idx = UINT32_MAX;
    for (uint32_t i = 0u; i < fn.output_meta.size(); i++) {
      if (fn.output_meta[i].kind == OutputKind::Position) { pos_idx = i; break; }
    }
    if (pos_idx == UINT32_MAX || !fn.ret_type.valid() || fn.ret_type.id >= mod.types.size()) return;
    const Type &rt = mod.types[fn.ret_type.id];
    const bool direct_f4 = (fn.ret_type == f4_ty && pos_idx == 0u);
    const bool struct_f4 = (rt.kind == TypeKind::Struct && pos_idx < rt.fields.size() &&
                            rt.fields[pos_idx] == f4_ty);
    if (!direct_f4 && !struct_f4) return;
    for (BasicBlock &bb : fn.blocks) {
      if (bb.insts.empty() || bb.insts.back().op != Op::Ret || bb.insts.back().args.size() != 1u) continue;
      Inst ret = std::move(bb.insts.back());
      bb.insts.pop_back();
      ValueId rv = ret.args[0];
      if (direct_f4) {
        ret.args[0] = agx_emit_sanitize_pos_w(mod, bb.insts, rv);
      } else {
        ValueId ev = agx_new_inst_val(mod, f4_ty);
        Inst ex{}; ex.op = Op::ExtractValue; ex.result = ev; ex.type = f4_ty;
        ex.args = {rv}; ex.indices = {pos_idx};
        bb.insts.push_back(std::move(ex));
        ValueId sp = agx_emit_sanitize_pos_w(mod, bb.insts, ev);
        ValueId nv = agx_new_inst_val(mod, fn.ret_type);
        Inst in{}; in.op = Op::InsertValue; in.result = nv; in.type = fn.ret_type;
        in.args = {rv, sp}; in.indices = {pos_idx};
        bb.insts.push_back(std::move(in));
        ret.args[0] = nv;
      }
      bb.insts.push_back(std::move(ret));
    }
  } else if (fn.stage == Stage::Mesh) {
    for (BasicBlock &bb : fn.blocks) {
      bool hit = false;
      for (const Inst &ins : bb.insts) {
        if (ins.op == Op::Call && ins.args.size() == 3u && ins.callee.valid() &&
            ins.callee.id < mod.funcs.size() && mod.funcs[ins.callee.id].name == "air.set_position_mesh") {
          hit = true;
          break;
        }
      }
      if (!hit) continue;
      bs_mem::Vec<Inst> out;
      out.reserve(bb.insts.size() + 8u);
      for (Inst &ins : bb.insts) {
        if (ins.op == Op::Call && ins.args.size() == 3u && ins.callee.valid() &&
            ins.callee.id < mod.funcs.size() && mod.funcs[ins.callee.id].name == "air.set_position_mesh") {
          ins.args[2] = agx_emit_sanitize_pos_w(mod, out, ins.args[2]);
        }
        out.push_back(std::move(ins));
      }
      bb.insts = std::move(out);
    }
  }
}

/* Apple AGX backend (AGXMetalG17X) SIGSEGVs in MachineFunctionPass when many duplicate
 * @air.is_null_* calls span divergent branches alongside @air.discard_fragment().
 * Hoisting one canonical check per unique handle to its defining block (unwrapping
 * texture->depth bitcasts) keeps all null-guard semantics while avoiding the ICE. */
void legalize_agx_null_checks(Module &mod, FuncId entry) {
  if (!entry.valid() || entry.id >= mod.funcs.size()) return;
  const Function &fn = mod.funcs[entry.id];
  if (fn.is_decl || fn.blocks.empty()) return;
  AgxNullHoistPlan plan;
  if (!agx_plan_null_hoists(mod, fn, plan)) return;
  agx_apply_null_hoists(mod, entry, plan);
}

void legalize_agx_byte_allocas(Module &mod, FuncId entry) {
  if (!entry.valid() || entry.id >= mod.funcs.size()) return;
  Function &fn = mod.funcs[entry.id];
  if (fn.is_decl || fn.blocks.empty()) return;
  TypeId i8p0 = mod.ty_ptr(mod.ty_i8(), 0u);
  AgxByteAllocaPlan plan;
  if (!agx_collect_byte_allocas(mod, fn, i8p0, plan)) return;
  agx_validate_byte_allocas(mod, fn, i8p0, plan);
  bool any = false;
  for (uint8_t e : plan.eligible) { if (e) { any = true; break; } }
  if (any) agx_rewrite_byte_allocas(mod, fn, plan);
}

uint32_t strip_fragment_discards(Module &mod, FuncId entry) {
  if (!entry.valid() || entry.id >= mod.funcs.size()) return 0u;
  Function &fn = mod.funcs[entry.id];
  if (fn.is_decl || fn.stage != Stage::Fragment) return 0u;
  uint32_t stripped = 0u;
  for (BasicBlock &bb : fn.blocks) {
    bool bb_hit = false;
    for (const Inst &ins : bb.insts) {
      if (ins.op == Op::Call && ins.callee.valid() && ins.callee.id < mod.funcs.size() &&
          mod.funcs[ins.callee.id].name == "air.discard_fragment") {
        bb_hit = true;
        break;
      }
    }
    if (!bb_hit) continue;
    bs_mem::Vec<Inst> kept;
    kept.reserve(bb.insts.size());
    for (Inst &ins : bb.insts) {
      if (ins.op == Op::Call && ins.callee.valid() && ins.callee.id < mod.funcs.size() &&
          mod.funcs[ins.callee.id].name == "air.discard_fragment") {
        stripped++;
        continue;
      }
      kept.push_back(std::move(ins));
    }
    bb.insts = std::move(kept);
  }
  return stripped;
}

void run_agx_opt(Module &mod, FuncId entry, uint32_t wg_total_threads, AgxOptStats *stats) {
  if (!entry.valid() || entry.id >= mod.funcs.size()) return;
  Function &fn = mod.funcs[entry.id];
  if (fn.stage == Stage::Kernel && wg_total_threads > 0u && wg_total_threads <= 1024u) {
    fn.max_wg_size = wg_total_threads;
    if (stats) stats->wg_hint_set++;
  }
  fuse_fma_pass(mod, entry, stats);
  elide_write_only_tex_fences(mod, entry, stats);
  elide_redundant_barriers(mod, entry, stats);
  specialize_rt_queries(mod, entry, stats);
}

}  // namespace bs::mir
