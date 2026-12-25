/*
 * Blacksmith/smelter/src/bs_smelter_dom_ssa.cpp
 * Dominator tree (Cooper-Harvey-Kennedy), unreachable CFG pruning, and
 * Cytron-style SSA mem2reg alloca promotion + trivial Phi elimination.
 */
#include "bs_smelter_compiler_internal.hpp"
#include "bs_bellows_mem_cpp.hpp"

#include <algorithm>
namespace bs::mir {

namespace {

void add_unique(bs_mem::Vec<uint32_t> &v, uint32_t x) {
  for (uint32_t e : v) {
    if (e == x) return;
  }
  v.push_back(x);
}

ValueId resolve_remap(bs_mem::Vec<ValueId> &remap, ValueId v) {
  if (!v.valid() || v.id >= remap.size()) return v;
  ValueId cur = v;
  while (cur.valid() && cur.id < remap.size() && remap[cur.id] != cur) {
    cur = remap[cur.id];
  }
  ValueId walk = v;
  while (walk.valid() && walk.id < remap.size() && remap[walk.id] != cur) {
    ValueId nxt = remap[walk.id];
    remap[walk.id] = cur;
    walk = nxt;
  }
  return cur;
}

struct ByteAllocaInfo {
  ValueId val;
  uint32_t size_bytes = 0u;
  uint32_t num_words = 0u;
  bool ok = true;
  bs_mem::Vec<uint8_t> word_flags; /* bit 0 = float, bit 1 = i32 */
  bs_mem::Vec<ValueId> word_allocas;
};

struct PtrOrigin {
  uint32_t owner = UINT32_MAX;
  int64_t byte_off = 0;
};

bool get_sroa_const_i64(const Module &mod, ValueId v, int64_t &out) {
  if (!v.valid() || v.id >= mod.values.size()) return false;
  const ValueDef &vd = mod.values[v.id];
  if (vd.kind != ValueKind::Constant || vd.index >= mod.constants.size()) return false;
  const Constant &c = mod.constants[vd.index];
  if (mod.types[c.type.id].kind != TypeKind::Int) return false;
  if (c.kind == ConstKind::Zero) { out = 0; return true; }
  if (c.kind == ConstKind::Int)  { out = c.int_val; return true; }
  return false;
}

bool sroa_word_shape(const Module &mod, TypeId ty, uint32_t &n_words, bool &is_float) {
  if (!ty.valid() || ty.id >= mod.types.size()) return false;
  const Type &t = mod.types[ty.id];
  if (t.kind == TypeKind::Float) { n_words = 1u; is_float = true; return true; }
  if (t.kind == TypeKind::Int && t.bits_or_count == 32u) { n_words = 1u; is_float = false; return true; }
  if (t.kind == TypeKind::Vector && t.bits_or_count >= 2u && t.bits_or_count <= 4u && t.elem.valid()) {
    const Type &et = mod.types[t.elem.id];
    if (et.kind == TypeKind::Float) { n_words = t.bits_or_count; is_float = true; return true; }
    if (et.kind == TypeKind::Int && et.bits_or_count == 32u) {
      n_words = t.bits_or_count;
      is_float = false;
      return true;
    }
  }
  return false;
}

bool compute_gep_byte_delta(const Module &mod, const Inst &ins, int64_t &delta) {
  if (ins.args.size() < 2u) return false;
  TypeId pty = mod.value_type(ins.args[0]);
  if (!pty.valid() || mod.types[pty.id].kind != TypeKind::Pointer) return false;
  TypeId ety = mod.types[pty.id].elem;
  if (!ety.valid()) return false;
  const Type &et = mod.types[ety.id];
  int64_t idx0 = 0;
  if (!get_sroa_const_i64(mod, ins.args[1], idx0)) return false;
  if (ins.args.size() == 2u) {
    if (et.kind == TypeKind::Int && et.bits_or_count == 8u) { delta = idx0; return true; }
    if (et.kind == TypeKind::Float || (et.kind == TypeKind::Int && et.bits_or_count == 32u)) {
      delta = idx0 * 4;
      return true;
    }
    return false;
  }
  if (ins.args.size() == 3u && idx0 == 0 && et.kind == TypeKind::Array && et.elem.valid()) {
    const Type &ae = mod.types[et.elem.id];
    int64_t idx1 = 0;
    if (ae.kind == TypeKind::Int && ae.bits_or_count == 8u && get_sroa_const_i64(mod, ins.args[2], idx1)) {
      delta = idx1;
      return true;
    }
  }
  return false;
}

bool analyze_byte_alloca_uses(const Module &mod, const Function &fn,
                              bs_mem::Vec<ByteAllocaInfo> &cands,
                              bs_mem::Map<uint32_t, PtrOrigin> &ptr_map) {
  /* Fixed-point propagation across BitCast/Gep chains (typically converges in 1 pass). */
  bool grew = true;
  while (grew) {
    grew = false;
    for (const BasicBlock &bb : fn.blocks) {
      for (const Inst &ins : bb.insts) {
        if ((ins.op != Op::BitCast && ins.op != Op::Gep) || ins.args.empty() || !ins.result.valid()) continue;
        if (ptr_map.count(ins.result.id)) continue;
        auto it = ptr_map.find(ins.args[0].id);
        if (it == ptr_map.end()) continue;
        PtrOrigin orig = it->second;
        if (ins.op == Op::Gep) {
          int64_t d = 0;
          if (!compute_gep_byte_delta(mod, ins, d)) { cands[orig.owner].ok = false; continue; }
          orig.byte_off += d;
        }
        ptr_map[ins.result.id] = orig;
        grew = true;
      }
    }
  }
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      for (const PhiIncoming &in : ins.phi_in) {
        auto it = ptr_map.find(in.val.id);
        if (it != ptr_map.end()) cands[it->second.owner].ok = false;
      }
      for (size_t ai = 0u; ai < ins.args.size(); ai++) {
        auto it = ptr_map.find(ins.args[ai].id);
        if (it == ptr_map.end()) continue;
        ByteAllocaInfo &ci = cands[it->second.owner];
        if (!ci.ok) continue;
        if ((ins.op == Op::BitCast || ins.op == Op::Gep) && ai == 0u) {
          if (!ins.result.valid() || !ptr_map.count(ins.result.id)) ci.ok = false;
          continue;
        }
        if ((ins.op == Op::Load || ins.op == Op::Store) && ai == 0u) {
          TypeId acc_ty = (ins.op == Op::Load) ? ins.type
                        : (ins.args.size() >= 2u ? mod.value_type(ins.args[1]) : TypeId{});
          uint32_t nw = 0u;
          bool is_f = false;
          int64_t off = it->second.byte_off;
          if (!sroa_word_shape(mod, acc_ty, nw, is_f) || off < 0 || (off & 3) != 0 ||
              static_cast<uint64_t>(off) + static_cast<uint64_t>(nw) * 4ull > ci.size_bytes) {
            ci.ok = false;
            continue;
          }
          uint32_t w0 = static_cast<uint32_t>(off / 4);
          uint8_t bit = is_f ? 1u : 2u;
          for (uint32_t j = 0u; j < nw; j++) ci.word_flags[w0 + j] |= bit;
          continue;
        }
        ci.ok = false;
      }
    }
  }
  for (const ByteAllocaInfo &ci : cands) {
    if (ci.ok) return true;
  }
  return false;
}

ValueId sroa_alloc_val(Module &mod, TypeId ty) {
  uint32_t vid = static_cast<uint32_t>(mod.values.size());
  mod.values.push_back(ValueDef{ValueKind::Inst, ty, 0u});
  return ValueId{vid};
}

void emit_sroa_load(Module &mod, bs_mem::Vec<Inst> &out, const Inst &orig,
                    const ByteAllocaInfo &ci, uint32_t w0) {
  uint32_t nw = 0u;
  bool is_f = false;
  (void)sroa_word_shape(mod, orig.type, nw, is_f);
  TypeId want_ety = is_f ? mod.ty_float() : mod.ty_i32();
  ValueId vec = (nw > 1u) ? mod.c_undef(orig.type) : ValueId{};
  for (uint32_t j = 0u; j < nw; j++) {
    ValueId slot = ci.word_allocas[w0 + j];
    TypeId slot_ety = mod.types[mod.value_type(slot).id].elem;
    bool need_bc = (slot_ety != want_ety);
    Inst ld;
    ld.op = Op::Load;
    ld.type = slot_ety;
    ld.pred = 4u;
    ld.args = {slot};
    ld.result = (nw == 1u && !need_bc) ? orig.result : sroa_alloc_val(mod, slot_ety);
    ValueId wv = ld.result;
    out.push_back(std::move(ld));
    if (need_bc) {
      Inst bc;
      bc.op = Op::BitCast;
      bc.type = want_ety;
      bc.args = {wv};
      bc.result = (nw == 1u) ? orig.result : sroa_alloc_val(mod, want_ety);
      wv = bc.result;
      out.push_back(std::move(bc));
    }
    if (nw > 1u) {
      Inst ie;
      ie.op = Op::InsertElement;
      ie.type = orig.type;
      ie.args = {vec, wv, mod.c_i32(static_cast<int32_t>(j))};
      ie.result = (j + 1u == nw) ? orig.result : sroa_alloc_val(mod, orig.type);
      vec = ie.result;
      out.push_back(std::move(ie));
    }
  }
}

void emit_sroa_store(Module &mod, bs_mem::Vec<Inst> &out, const Inst &orig,
                     const ByteAllocaInfo &ci, uint32_t w0) {
  ValueId val = orig.args[1];
  TypeId val_ty = mod.value_type(val);
  uint32_t nw = 0u;
  bool is_f = false;
  (void)sroa_word_shape(mod, val_ty, nw, is_f);
  TypeId src_ety = is_f ? mod.ty_float() : mod.ty_i32();
  for (uint32_t j = 0u; j < nw; j++) {
    ValueId wv = val;
    if (nw > 1u) {
      Inst ee;
      ee.op = Op::ExtractElement;
      ee.type = src_ety;
      ee.args = {val, mod.c_i32(static_cast<int32_t>(j))};
      ee.result = sroa_alloc_val(mod, src_ety);
      wv = ee.result;
      out.push_back(std::move(ee));
    }
    ValueId slot = ci.word_allocas[w0 + j];
    TypeId slot_ety = mod.types[mod.value_type(slot).id].elem;
    if (slot_ety != src_ety) {
      Inst bc;
      bc.op = Op::BitCast;
      bc.type = slot_ety;
      bc.args = {wv};
      bc.result = sroa_alloc_val(mod, slot_ety);
      wv = bc.result;
      out.push_back(std::move(bc));
    }
    Inst st;
    st.op = Op::Store;
    st.type = mod.ty_void();
    st.pred = 4u;
    st.args = {slot, wv};
    out.push_back(std::move(st));
  }
}

void ensure_remap_size(bs_mem::Vec<ValueId> &remap, size_t n) {
  const uint32_t old_n = static_cast<uint32_t>(remap.size());
  if (n <= old_n) return;
  remap.resize(n);
  for (uint32_t v = old_n; v < n; v++) remap[v] = ValueId{v};
}

void eliminate_trivial_phis(Module &mod, Function &fn, bs_mem::Vec<ValueId> &remap) {
  bool phi_changed = true;
  while (phi_changed) {
    phi_changed = false;
    for (BasicBlock &bb : fn.blocks) {
      bs_mem::Vec<Inst> kept;
      kept.reserve(bb.insts.size());
      for (Inst &ins : bb.insts) {
        if (ins.op == Op::Phi) {
          ValueId uniq;
          bool trivial = true;
          for (PhiIncoming &in : ins.phi_in) {
            in.val = resolve_remap(remap, in.val);
            if (in.val == ins.result) continue;
            if (!uniq.valid()) uniq = in.val;
            else if (uniq != in.val) { trivial = false; break; }
          }
          if (trivial) {
            ValueId repl = uniq.valid() ? uniq : mod.c_zero(ins.type);
            ensure_remap_size(remap, mod.values.size());
            if (ins.result.valid() && ins.result.id < remap.size()) remap[ins.result.id] = repl;
            phi_changed = true;
            continue;
          }
        }
        kept.push_back(std::move(ins));
      }
      bb.insts = std::move(kept);
    }
    if (phi_changed) {
      for (BasicBlock &bb : fn.blocks) {
        for (Inst &ins : bb.insts) {
          for (ValueId &a : ins.args) a = resolve_remap(remap, a);
          for (PhiIncoming &in : ins.phi_in) in.val = resolve_remap(remap, in.val);
        }
      }
    }
  }
}

}  // namespace

bool sroa_byte_allocas(Module &mod, FuncId entry) {
  if (!entry.valid() || entry.id >= mod.funcs.size()) return false;
  Function &fn = mod.funcs[entry.id];
  if (fn.blocks.empty()) return false;
  bs_mem::Vec<ByteAllocaInfo> cands;
  bs_mem::Map<uint32_t, PtrOrigin> ptr_map;
  for (const Inst &ins : fn.blocks[0].insts) {
    if (ins.op != Op::Alloca || !ins.result.valid() || !ins.type.valid() || ins.type.id >= mod.types.size()) continue;
    const Type &pt = mod.types[ins.type.id];
    if (pt.kind != TypeKind::Pointer || !pt.elem.valid() || pt.elem.id >= mod.types.size()) continue;
    const Type &at = mod.types[pt.elem.id];
    if (at.kind != TypeKind::Array || !at.elem.valid() || at.elem.id >= mod.types.size()) continue;
    const Type &et = mod.types[at.elem.id];
    if (et.kind != TypeKind::Int || et.bits_or_count != 8u) continue;
    if (at.bits_or_count == 0u || at.bits_or_count > 1024u || (at.bits_or_count & 3u) != 0u) continue;
    uint32_t idx = static_cast<uint32_t>(cands.size());
    ByteAllocaInfo info;
    info.val = ins.result;
    info.size_bytes = at.bits_or_count;
    info.num_words = at.bits_or_count / 4u;
    info.word_flags.assign(info.num_words, 0u);
    cands.push_back(std::move(info));
    ptr_map[ins.result.id] = PtrOrigin{idx, 0};
  }
  if (cands.empty() || !analyze_byte_alloca_uses(mod, fn, cands, ptr_map)) return false;

  bs_mem::Vec<Inst> new_allocas;
  for (ByteAllocaInfo &ci : cands) {
    if (!ci.ok) continue;
    ci.word_allocas.resize(ci.num_words);
    for (uint32_t w = 0u; w < ci.num_words; w++) {
      if (ci.word_flags[w] == 0u) continue;
      TypeId ety = (ci.word_flags[w] == 1u) ? mod.ty_float() : mod.ty_i32();
      TypeId pty = mod.ty_ptr(ety, 0u);
      Inst al;
      al.op = Op::Alloca;
      al.type = pty;
      al.pred = 4u;
      al.result = sroa_alloc_val(mod, pty);
      ci.word_allocas[w] = al.result;
      new_allocas.push_back(std::move(al));
    }
  }

  for (size_t bi = 0u; bi < fn.blocks.size(); bi++) {
    auto &insts = fn.blocks[bi].insts;
    bs_mem::Vec<Inst> out;
    out.reserve(insts.size() + (bi == 0u ? new_allocas.size() : 0u));
    if (bi == 0u) {
      for (Inst &al : new_allocas) out.push_back(std::move(al));
    }
    for (Inst &ins : insts) {
      if (ins.op == Op::Alloca && ins.result.valid()) {
        auto it = ptr_map.find(ins.result.id);
        if (it != ptr_map.end() && cands[it->second.owner].ok) continue;
      }
      if ((ins.op == Op::BitCast || ins.op == Op::Gep) && ins.result.valid()) {
        auto it = ptr_map.find(ins.result.id);
        if (it != ptr_map.end() && cands[it->second.owner].ok) continue;
      }
      if ((ins.op == Op::Load || ins.op == Op::Store) && !ins.args.empty()) {
        auto it = ptr_map.find(ins.args[0].id);
        if (it != ptr_map.end() && cands[it->second.owner].ok) {
          uint32_t w0 = static_cast<uint32_t>(it->second.byte_off / 4);
          if (ins.op == Op::Load) emit_sroa_load(mod, out, ins, cands[it->second.owner], w0);
          else emit_sroa_store(mod, out, ins, cands[it->second.owner], w0);
          continue;
        }
      }
      out.push_back(std::move(ins));
    }
    insts = std::move(out);
  }
  return true;
}

DomTree build_dom_tree(const Function &fn) {
  DomTree dt;
  const uint32_t n = static_cast<uint32_t>(fn.blocks.size());
  dt.num_blocks = n;
  dt.preds.resize(n);
  dt.succs.resize(n);
  for (uint32_t b = 0u; b < n; b++) {
    const BasicBlock &bb = fn.blocks[b];
    if (bb.insts.empty()) continue;
    const Inst &term = bb.insts.back();
    if (term.op == Op::Br || term.op == Op::CondBr) {
      if (term.target0.id < n) {
        add_unique(dt.succs[b], term.target0.id);
        add_unique(dt.preds[term.target0.id], b);
      }
      if (term.op == Op::CondBr && term.target1.id < n) {
        add_unique(dt.succs[b], term.target1.id);
        add_unique(dt.preds[term.target1.id], b);
      }
    }
  }

  /* Iterative postorder DFS -> reverse postorder */
  bs_mem::Vec<uint8_t> vis(n, 0u);
  bs_mem::Vec<std::pair<uint32_t, size_t>> stk;
  bs_mem::Vec<uint32_t> po;
  po.reserve(n);
  if (n > 0u) {
    vis[0] = 1u;
    stk.push_back({0u, 0u});
    while (!stk.empty()) {
      auto &top = stk.back();
      if (top.second < dt.succs[top.first].size()) {
        uint32_t nxt = dt.succs[top.first][top.second++];
        if (!vis[nxt]) {
          vis[nxt] = 1u;
          stk.push_back({nxt, 0u});
        }
      } else {
        po.push_back(top.first);
        stk.pop_back();
      }
    }
  }
  dt.rpo.assign(po.rbegin(), po.rend());
  dt.rpo_idx.assign(n, UINT32_MAX);
  for (uint32_t i = 0u; i < dt.rpo.size(); i++) dt.rpo_idx[dt.rpo[i]] = i;

  /* Cooper-Harvey-Kennedy iterative dominator tree */
  dt.idom.assign(n, UINT32_MAX);
  if (n > 0u) dt.idom[0] = 0u;
  auto intersect = [&](uint32_t b1, uint32_t b2) -> uint32_t {
    uint32_t f1 = b1, f2 = b2;
    while (f1 != f2) {
      while (dt.rpo_idx[f1] > dt.rpo_idx[f2]) f1 = dt.idom[f1];
      while (dt.rpo_idx[f2] > dt.rpo_idx[f1]) f2 = dt.idom[f2];
    }
    return f1;
  };
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t b : dt.rpo) {
      if (b == 0u) continue;
      uint32_t new_idom = UINT32_MAX;
      for (uint32_t p : dt.preds[b]) {
        if (dt.idom[p] == UINT32_MAX) continue;
        new_idom = (new_idom == UINT32_MAX) ? p : intersect(p, new_idom);
      }
      if (new_idom != UINT32_MAX && dt.idom[b] != new_idom) {
        dt.idom[b] = new_idom;
        changed = true;
      }
    }
  }

  dt.children.resize(n);
  for (uint32_t b = 1u; b < n; b++) {
    if (dt.idom[b] != UINT32_MAX && dt.idom[b] != b) {
      dt.children[dt.idom[b]].push_back(b);
    }
  }
  return dt;
}

void promote_allocas_to_ssa(Module &mod, FuncId entry) {
  if (!entry.valid() || entry.id >= mod.funcs.size()) return;
  prune_unreachable_blocks(mod, entry);
  sroa_byte_allocas(mod, entry);
  Function &fn = mod.funcs[entry.id];
  const uint32_t nblocks = static_cast<uint32_t>(fn.blocks.size());
  if (nblocks == 0u) return;
  /* Step 1: Collect candidate entry-block Op::Alloca instructions. */
  bs_mem::Vec<ValueId> cand_val;
  bs_mem::Vec<TypeId>  cand_ty;
  bs_mem::Map<uint32_t, uint32_t> val_to_cand;
  for (const Inst &ins : fn.blocks[0].insts) {
    if (ins.op == Op::Alloca && ins.result.valid() && ins.type.valid() && ins.type.id < mod.types.size()) {
      const Type &pt = mod.types[ins.type.id];
      if (pt.kind == TypeKind::Pointer && pt.elem.valid()) {
        uint32_t idx = static_cast<uint32_t>(cand_val.size());
        val_to_cand[ins.result.id] = idx;
        cand_val.push_back(ins.result);
        cand_ty.push_back(pt.elem);
      }
    }
  }
  bs_mem::Vec<ValueId> remap(mod.values.size());
  for (uint32_t v = 0u; v < mod.values.size(); v++) remap[v] = ValueId{v};

  if (!cand_val.empty()) {
  /* Step 2: Check promotability (only direct Load / Store destination uses). */
  bs_mem::Vec<uint8_t> promotable(cand_val.size(), 1u);
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      for (size_t ai = 0u; ai < ins.args.size(); ai++) {
        auto it = val_to_cand.find(ins.args[ai].id);
        if (it == val_to_cand.end()) continue;
        bool ok = (ins.op == Op::Load && ai == 0u) || (ins.op == Op::Store && ai == 0u);
        if (!ok) promotable[it->second] = 0u;
      }
      for (const PhiIncoming &in : ins.phi_in) {
        auto it = val_to_cand.find(in.val.id);
        if (it != val_to_cand.end()) promotable[it->second] = 0u;
      }
    }
  }

  bs_mem::Vec<ValueId> promo_val;
  bs_mem::Vec<TypeId>  promo_ty;
  bs_mem::Map<uint32_t, uint32_t> alloca_idx;
  for (size_t i = 0u; i < cand_val.size(); i++) {
    if (!promotable[i]) continue;
    uint32_t k = static_cast<uint32_t>(promo_val.size());
    alloca_idx[cand_val[i].id] = k;
    promo_val.push_back(cand_val[i]);
    promo_ty.push_back(cand_ty[i]);
  }
  if (!promo_val.empty()) {
  const uint32_t num_p = static_cast<uint32_t>(promo_val.size());

  /* Step 3: Build dominator tree & dominance frontiers. */
  DomTree dt = build_dom_tree(fn);
  bs_mem::Vec<bs_mem::Vec<uint32_t>> df(nblocks);
  for (uint32_t b = 0u; b < nblocks; b++) {
    if (dt.preds[b].size() < 2u) continue;
    for (uint32_t p : dt.preds[b]) {
      uint32_t runner = p;
      while (runner != UINT32_MAX && runner != dt.idom[b]) {
        add_unique(df[runner], b);
        if (runner == dt.idom[runner]) break;
        runner = dt.idom[runner];
      }
    }
  }

  /* Step 4: Collect def blocks per promotable alloca and insert minimal Phis on IDF. */
  bs_mem::Vec<bs_mem::Vec<uint32_t>> def_blocks(num_p);
  for (uint32_t b = 0u; b < nblocks; b++) {
    for (const Inst &ins : fn.blocks[b].insts) {
      if (ins.op == Op::Store && !ins.args.empty()) {
        auto it = alloca_idx.find(ins.args[0].id);
        if (it != alloca_idx.end()) add_unique(def_blocks[it->second], b);
      }
    }
  }

  bs_mem::Map<uint32_t, uint32_t> phi_owner;
  bs_mem::Vec<uint32_t> has_phi_stamp(nblocks, 0u);
  bs_mem::Vec<uint32_t> in_wl_stamp(nblocks, 0u);
  for (uint32_t k = 0u; k < num_p; k++) {
    const uint32_t stamp = k + 1u;
    bs_mem::Vec<uint32_t> wl;
    for (uint32_t db : def_blocks[k]) {
      in_wl_stamp[db] = stamp;
      wl.push_back(db);
    }
    while (!wl.empty()) {
      uint32_t w = wl.back();
      wl.pop_back();
      for (uint32_t d : df[w]) {
        if (has_phi_stamp[d] == stamp) continue;
        has_phi_stamp[d] = stamp;
        uint32_t vid = static_cast<uint32_t>(mod.values.size());
        mod.values.push_back(ValueDef{ValueKind::Inst, promo_ty[k], 0u});
        Inst pi;
        pi.op = Op::Phi;
        pi.type = promo_ty[k];
        pi.result = ValueId{vid};
        fn.blocks[d].insts.insert(fn.blocks[d].insts.begin(), std::move(pi));
        phi_owner[vid] = k;
        if (in_wl_stamp[d] != stamp) {
          in_wl_stamp[d] = stamp;
          wl.push_back(d);
        }
      }
    }
  }

  /* Step 5: Preorder dominator-tree DFS rename (non-recursive stack avoids host stack limits). */
  bs_mem::Vec<bs_mem::Vec<ValueId>> def_stack(num_p);
  for (uint32_t k = 0u; k < num_p; k++) def_stack[k].push_back(mod.c_zero(promo_ty[k]));
  ensure_remap_size(remap, mod.values.size());

  bs_mem::Vec<bs_mem::Vec<uint8_t>> dead_inst(nblocks);
  for (uint32_t b = 0u; b < nblocks; b++) dead_inst[b].assign(fn.blocks[b].insts.size(), 0u);

  struct Frame {
    uint32_t b;
    size_t child_idx;
    bs_mem::Vec<uint32_t> pushed;
    bool entered;
  };
  bs_mem::Vec<Frame> dfs;
  dfs.push_back({0u, 0u, {}, false});
  while (!dfs.empty()) {
    Frame &fr = dfs.back();
    if (!fr.entered) {
      fr.entered = true;
      uint32_t b = fr.b;
      auto &insts = fn.blocks[b].insts;
      for (size_t ii = 0u; ii < insts.size(); ii++) {
        Inst &ins = insts[ii];
        if (ins.op == Op::Phi) {
          auto pit = phi_owner.find(ins.result.id);
          if (pit != phi_owner.end()) {
            def_stack[pit->second].push_back(ins.result);
            fr.pushed.push_back(pit->second);
          }
          continue;
        }
        for (ValueId &a : ins.args) a = resolve_remap(remap, a);
        if (ins.op == Op::Alloca && ins.result.valid() && alloca_idx.count(ins.result.id)) {
          dead_inst[b][ii] = 1u;
        } else if (ins.op == Op::Load && !ins.args.empty()) {
          auto it = alloca_idx.find(ins.args[0].id);
          if (it != alloca_idx.end()) {
            remap[ins.result.id] = def_stack[it->second].back();
            dead_inst[b][ii] = 1u;
          }
        } else if (ins.op == Op::Store && ins.args.size() >= 2u) {
          auto it = alloca_idx.find(ins.args[0].id);
          if (it != alloca_idx.end()) {
            def_stack[it->second].push_back(ins.args[1]);
            fr.pushed.push_back(it->second);
            dead_inst[b][ii] = 1u;
          }
        }
      }
      for (uint32_t s : dt.succs[b]) {
        for (Inst &ins : fn.blocks[s].insts) {
          if (ins.op != Op::Phi) break;
          auto pit = phi_owner.find(ins.result.id);
          if (pit != phi_owner.end()) {
            ins.phi_in.push_back({def_stack[pit->second].back(), BlockId{b}});
          }
        }
      }
    }
    if (fr.child_idx < dt.children[fr.b].size()) {
      uint32_t ch = dt.children[fr.b][fr.child_idx++];
      dfs.push_back({ch, 0u, {}, false});
    } else {
      for (uint32_t k : fr.pushed) def_stack[k].pop_back();
      dfs.pop_back();
    }
  }

  /* Post-DFS: finalize all Phi incoming operands and sweep dead Alloca/Load/Store instructions. */
  for (uint32_t b = 0u; b < nblocks; b++) {
    auto &insts = fn.blocks[b].insts;
    bs_mem::Vec<Inst> kept;
    kept.reserve(insts.size());
    for (size_t ii = 0u; ii < insts.size(); ii++) {
      if (dead_inst[b][ii]) continue;
      Inst &ins = insts[ii];
      if (ins.op == Op::Phi) {
        for (PhiIncoming &in : ins.phi_in) in.val = resolve_remap(remap, in.val);
      }
      kept.push_back(std::move(ins));
    }
    insts = std::move(kept);
  }
  } /* !promo_val.empty() */
  } /* !cand_val.empty() */

  /* Step 6: Iteratively eliminate trivial Phis (all non-self inputs equal -> replace with value). */
  eliminate_trivial_phis(mod, fn, remap);
}

}  // namespace bs::mir
