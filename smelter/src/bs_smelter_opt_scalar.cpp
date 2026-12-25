/*
 * Blacksmith/smelter/src/bs_smelter_opt_scalar.cpp
 * SSA scalar optimization passes on pruned RPO Smelter AIR.
 */
#include "bs_smelter_compiler_internal.hpp"
#include "bs_bellows_hash.h"
#include "bs_bellows_mem_cpp.hpp"

#include <bit>
#include <cmath>
#include <cstring>
namespace bs::mir {

bool is_pure_air_call(const Module &mod, FuncId callee) {
  if (!callee.valid() || callee.id >= mod.funcs.size()) return false;
  const uint32_t cls = classify_air_intrinsic(mod.funcs[callee.id].name);
  return cls == 2u || cls == 7u;
}

namespace {

ValueId resolve_val(bs_mem::Vec<ValueId> &remap, ValueId v) {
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

const Constant *get_const(const Module &mod, ValueId v) {
  if (!v.valid() || v.id >= mod.values.size()) return nullptr;
  const ValueDef &vd = mod.values[v.id];
  if (vd.kind != ValueKind::Constant || vd.index >= mod.constants.size()) return nullptr;
  return &mod.constants[vd.index];
}

bool get_int_const(const Module &mod, ValueId v, int64_t &out, uint32_t &bits) {
  const Constant *c = get_const(mod, v);
  if (!c) return false;
  const Type &t = mod.types[c->type.id];
  if (t.kind != TypeKind::Int) return false;
  bits = t.bits_or_count;
  if (c->kind == ConstKind::Zero) { out = 0; return true; }
  if (c->kind == ConstKind::Int)  { out = c->int_val; return true; }
  return false;
}

bool get_f32_const(const Module &mod, ValueId v, float &out) {
  const Constant *c = get_const(mod, v);
  if (!c) return false;
  const Type &t = mod.types[c->type.id];
  if (t.kind != TypeKind::Float) return false;
  if (c->kind == ConstKind::Zero)  { out = 0.0f; return true; }
  if (c->kind == ConstKind::Float) { out = std::bit_cast<float>(c->float_bits); return true; }
  return false;
}

ValueId make_int_const(Module &mod, uint32_t bits, int64_t val) {
  if (bits == 1u)  return mod.c_i1((val & 1) != 0);
  if (bits == 8u)  return mod.c_i8(static_cast<uint8_t>(val));
  if (bits == 16u) return mod.c_i16(static_cast<uint16_t>(val));
  if (bits == 32u) return mod.c_i32(static_cast<int32_t>(val));
  if (bits == 64u) return mod.c_i64(val);
  return {};
}

uint64_t mask_bits(uint64_t x, uint32_t bits) {
  return (bits >= 64u) ? x : (x & ((1ull << bits) - 1ull));
}

int64_t sext_bits(uint64_t x, uint32_t bits) {
  if (bits >= 64u) return static_cast<int64_t>(x);
  uint64_t m = 1ull << (bits - 1u);
  return static_cast<int64_t>((mask_bits(x, bits) ^ m) - m);
}

ValueId try_fold_cast_or_vec(Module &mod, const Inst &ins,
                             const bs_mem::Map<uint32_t, const Inst *> &def_map) {
  if (ins.op == Op::BitCast && ins.args.size() == 1u) {
    ValueId src = ins.args[0];
    TypeId src_ty = mod.value_type(src);
    if (src_ty == ins.type) return src;
    auto it = def_map.find(src.id);
    if (it != def_map.end() && it->second->op == Op::BitCast && it->second->args.size() == 1u) {
      if (mod.value_type(it->second->args[0]) == ins.type) return it->second->args[0];
    }
    const Type &dt = mod.types[ins.type.id];
    int64_t ci = 0;
    uint32_t bi = 0u;
    float cf = 0.0f;
    if (dt.kind == TypeKind::Float && get_int_const(mod, src, ci, bi) && bi == 32u) {
      float f = std::bit_cast<float>(static_cast<uint32_t>(ci));
      if (std::isfinite(f)) return mod.c_float(f);
    } else if (dt.kind == TypeKind::Int && dt.bits_or_count == 32u && get_f32_const(mod, src, cf)) {
      return mod.c_i32(static_cast<int32_t>(std::bit_cast<uint32_t>(cf)));
    }
    return {};
  }

  if (ins.op == Op::ExtractElement && ins.args.size() == 2u) {
    int64_t idx = 0;
    uint32_t ib = 0u;
    if (get_int_const(mod, ins.args[1], idx, ib)) {
      ValueId cur = ins.args[0];
      for (int depth = 0; depth < 8; depth++) {
        auto it = def_map.find(cur.id);
        if (it == def_map.end() || it->second->op != Op::InsertElement || it->second->args.size() != 3u) break;
        int64_t ins_idx = 0;
        uint32_t ins_b = 0u;
        if (!get_int_const(mod, it->second->args[2], ins_idx, ins_b)) break;
        if (ins_idx == idx) return it->second->args[1];
        cur = it->second->args[0];
      }
    }
    return {};
  }

  if (ins.op == Op::ExtractValue && ins.args.size() == 1u && ins.indices.size() == 1u) {
    uint32_t idx = ins.indices[0];
    ValueId cur = ins.args[0];
    for (int depth = 0; depth < 8; depth++) {
      auto it = def_map.find(cur.id);
      if (it == def_map.end() || it->second->op != Op::InsertValue || it->second->indices.size() != 1u) break;
      if (it->second->indices[0] == idx) return it->second->args[1];
      cur = it->second->args[0];
    }
    return {};
  }

  return {};
}

void compute_known_bits_binop(Op op, uint64_t wmask, uint32_t bits,
                              uint64_t kza, uint64_t koa, uint64_t kzb, uint64_t kob,
                              const Module &mod, ValueId arg1, uint64_t &kz, uint64_t &ko) {
  kz = 0ull;
  ko = 0ull;
  switch (op) {
    case Op::And:
      ko = koa & kob;
      kz = kza | kzb;
      break;
    case Op::Or:
      ko = koa | kob;
      kz = kza & kzb;
      break;
    case Op::Xor:
      ko = (koa & kzb) | (kza & kob);
      kz = (kza & kzb) | (koa & kob);
      break;
    case Op::Shl: {
      int64_t sh = 0; uint32_t shb = 0u;
      if (get_int_const(mod, arg1, sh, shb) && sh >= 0 && static_cast<uint64_t>(sh) < bits) {
        uint32_t s = static_cast<uint32_t>(sh);
        uint64_t lo_z = (s == 0u) ? 0ull : ((1ull << s) - 1ull);
        ko = koa << s;
        kz = (kza << s) | lo_z;
      }
      break;
    }
    case Op::LShr: {
      int64_t sh = 0; uint32_t shb = 0u;
      if (get_int_const(mod, arg1, sh, shb) && sh >= 0 && static_cast<uint64_t>(sh) < bits) {
        uint32_t s = static_cast<uint32_t>(sh);
        ko = koa >> s;
        kz = (kza >> s) | (wmask & ~(wmask >> s));
      }
      break;
    }
    default: break;
  }
  kz &= wmask;
  ko &= wmask;
}

void compute_known_bits(const Module &mod, const bs_mem::Map<uint32_t, const Inst *> &def_map,
                        ValueId v, uint32_t bits, uint64_t &kz, uint64_t &ko, int depth) {
  kz = 0ull;
  ko = 0ull;
  if (depth > 6 || bits == 0u || bits > 64u || !v.valid()) return;
  uint64_t wmask = mask_bits(~0ull, bits);
  int64_t cv = 0; uint32_t cb = 0u;
  if (get_int_const(mod, v, cv, cb) && cb == bits) {
    uint64_t u = mask_bits(static_cast<uint64_t>(cv), bits);
    ko = u;
    kz = (~u) & wmask;
    return;
  }
  auto it = def_map.find(v.id);
  if (it == def_map.end()) return;
  const Inst &ins = *it->second;
  if (ins.op == Op::ZExt && ins.args.size() == 1u) {
    TypeId st = mod.value_type(ins.args[0]);
    if (st.valid() && st.id < mod.types.size() && mod.types[st.id].kind == TypeKind::Int) {
      uint32_t sb = mod.types[st.id].bits_or_count;
      if (sb > 0u && sb < bits) {
        compute_known_bits(mod, def_map, ins.args[0], sb, kz, ko, depth + 1);
        kz = (kz | (wmask & ~mask_bits(~0ull, sb))) & wmask;
      }
    }
    return;
  }
  if (ins.op == Op::Trunc && ins.args.size() == 1u) {
    TypeId st = mod.value_type(ins.args[0]);
    if (st.valid() && st.id < mod.types.size() && mod.types[st.id].kind == TypeKind::Int) {
      uint32_t sb = mod.types[st.id].bits_or_count;
      if (sb > bits && sb <= 64u) {
        uint64_t skz = 0ull, sko = 0ull;
        compute_known_bits(mod, def_map, ins.args[0], sb, skz, sko, depth + 1);
        kz = skz & wmask;
        ko = sko & wmask;
      }
    }
    return;
  }
  if (ins.op == Op::Select && ins.args.size() == 3u) {
    uint64_t tkz = 0ull, tko = 0ull, fkz = 0ull, fko = 0ull;
    compute_known_bits(mod, def_map, ins.args[1], bits, tkz, tko, depth + 1);
    compute_known_bits(mod, def_map, ins.args[2], bits, fkz, fko, depth + 1);
    kz = tkz & fkz;
    ko = tko & fko;
    return;
  }
  if ((ins.op == Op::And || ins.op == Op::Or || ins.op == Op::Xor ||
       ins.op == Op::Shl || ins.op == Op::LShr) && ins.args.size() == 2u) {
    uint64_t kza = 0ull, koa = 0ull, kzb = 0ull, kob = 0ull;
    compute_known_bits(mod, def_map, ins.args[0], bits, kza, koa, depth + 1);
    if (ins.op != Op::Shl && ins.op != Op::LShr) {
      compute_known_bits(mod, def_map, ins.args[1], bits, kzb, kob, depth + 1);
    }
    compute_known_bits_binop(ins.op, wmask, bits, kza, koa, kzb, kob, mod, ins.args[1], kz, ko);
  }
}

ValueId try_fold_int_algebraic(Module &mod, const Inst &ins,
                               const bs_mem::Map<uint32_t, const Inst *> &def_map,
                               bool ha, int64_t ca, uint32_t ba,
                               bool hb, int64_t cb, uint32_t bb) {
  ValueId a = ins.args[0], b = ins.args[1];
  if (ins.op == Op::Add) {
    if (hb && cb == 0) return a;
    if (ha && ca == 0) return b;
    return {};
  }
  if (ins.op == Op::Sub) {
    if (hb && cb == 0) return a;
    if (a == b) return mod.c_zero(ins.type);
    return {};
  }
  if (ins.op == Op::Mul) {
    if ((hb && cb == 0) || (ha && ca == 0)) return mod.c_zero(ins.type);
    if (hb && cb == 1) return a;
    if (ha && ca == 1) return b;
    return {};
  }
  if (ins.op == Op::And) {
    if ((hb && cb == 0) || (ha && ca == 0)) return mod.c_zero(ins.type);
    if (hb && mask_bits(static_cast<uint64_t>(cb), bb) == mask_bits(~0ull, bb)) return a;
    if (ha && mask_bits(static_cast<uint64_t>(ca), ba) == mask_bits(~0ull, ba)) return b;
    if (a == b) return a;
  }
  if (ins.op == Op::Or) {
    if (hb && cb == 0) return a;
    if (ha && ca == 0) return b;
    if (a == b) return a;
  }
  if (ins.op == Op::Xor) {
    if (hb && cb == 0) return a;
    if (ha && ca == 0) return b;
    if (a == b) return mod.c_zero(ins.type);
  }
  if ((ins.op == Op::Shl || ins.op == Op::LShr || ins.op == Op::AShr) && hb && cb == 0) return a;
  if ((ins.op == Op::And || ins.op == Op::Or || ins.op == Op::Xor ||
       ins.op == Op::Shl || ins.op == Op::LShr) &&
      ins.type.valid() && ins.type.id < mod.types.size() &&
      mod.types[ins.type.id].kind == TypeKind::Int) {
    uint32_t bits = mod.types[ins.type.id].bits_or_count;
    if (bits >= 1u && bits <= 64u) {
      uint64_t wmask = mask_bits(~0ull, bits);
      uint64_t kza = 0ull, koa = 0ull, kzb = 0ull, kob = 0ull, kz = 0ull, ko = 0ull;
      compute_known_bits(mod, def_map, a, bits, kza, koa, 0);
      if (ins.op != Op::Shl && ins.op != Op::LShr) compute_known_bits(mod, def_map, b, bits, kzb, kob, 0);
      compute_known_bits_binop(ins.op, wmask, bits, kza, koa, kzb, kob, mod, b, kz, ko);
      if ((kz | ko) == wmask) return make_int_const(mod, bits, sext_bits(ko, bits));
      if (ins.op == Op::And && hb && ((kza | mask_bits(static_cast<uint64_t>(cb), bits)) == wmask)) return a;
      if (ins.op == Op::Or  && hb) {
        uint64_t ub = mask_bits(static_cast<uint64_t>(cb), bits);
        if ((koa & ub) == ub) return a;
      }
    }
  }
  return {};
}

ValueId try_fold_icmp_known_bits(Module &mod, const Inst &ins,
                                 const bs_mem::Map<uint32_t, const Inst *> &def_map) {
  auto pred = static_cast<ICmpPred>(ins.pred);
  if (pred != ICmpPred::Eq && pred != ICmpPred::Ne) return {};
  if (ins.args[0] == ins.args[1]) return mod.c_i1(pred == ICmpPred::Eq);
  TypeId ta = mod.value_type(ins.args[0]);
  if (!ta.valid() || ta.id >= mod.types.size() || mod.types[ta.id].kind != TypeKind::Int) return {};
  uint32_t bits = mod.types[ta.id].bits_or_count;
  if (bits == 0u || bits > 64u) return {};
  uint64_t kza = 0ull, koa = 0ull, kzb = 0ull, kob = 0ull;
  compute_known_bits(mod, def_map, ins.args[0], bits, kza, koa, 0);
  compute_known_bits(mod, def_map, ins.args[1], bits, kzb, kob, 0);
  if (((koa & kzb) | (kza & kob)) != 0ull) return mod.c_i1(pred == ICmpPred::Ne);
  return {};
}

ValueId try_fold_or_simplify(Module &mod, const Inst &ins,
                             const bs_mem::Map<uint32_t, const Inst *> &def_map, bool strict_fp) {
  if (ins.op >= Op::Add && ins.op <= Op::Xor && ins.args.size() == 2u) {
    ValueId a = ins.args[0], b = ins.args[1];
    int64_t ca = 0, cb = 0;
    uint32_t ba = 0, bb = 0;
    bool ha = get_int_const(mod, a, ca, ba);
    bool hb = get_int_const(mod, b, cb, bb);
    if (ha && hb && ba == bb && ba <= 64u) {
      uint64_t ua = mask_bits(static_cast<uint64_t>(ca), ba);
      uint64_t ub = mask_bits(static_cast<uint64_t>(cb), ba);
      int64_t  sa = sext_bits(ua, ba);
      int64_t  sb = sext_bits(ub, ba);
      uint64_t res = 0;
      bool ok = true;
      switch (ins.op) {
        case Op::Add:  res = ua + ub; break;
        case Op::Sub:  res = ua - ub; break;
        case Op::Mul:  res = ua * ub; break;
        case Op::UDiv: if (ub == 0) ok = false; else res = ua / ub; break;
        case Op::URem: if (ub == 0) ok = false; else res = ua % ub; break;
        case Op::SDiv: if (sb == 0 || (sb == -1 && sa == INT64_MIN)) ok = false; else res = static_cast<uint64_t>(sa / sb); break;
        case Op::SRem: if (sb == 0 || (sb == -1 && sa == INT64_MIN)) ok = false; else res = static_cast<uint64_t>(sa % sb); break;
        case Op::Shl:  if (ub >= ba) ok = false; else res = ua << ub; break;
        case Op::LShr: if (ub >= ba) ok = false; else res = ua >> ub; break;
        case Op::AShr: if (ub >= ba) ok = false; else res = static_cast<uint64_t>(sa >> ub); break;
        case Op::And:  res = ua & ub; break;
        case Op::Or:   res = ua | ub; break;
        case Op::Xor:  res = ua ^ ub; break;
        default: ok = false; break;
      }
      if (ok) return make_int_const(mod, ba, sext_bits(res, ba));
    }
    return try_fold_int_algebraic(mod, ins, def_map, ha, ca, ba, hb, cb, bb);
  }

  if (!strict_fp && !ins.no_fast_math && ins.op >= Op::FAdd && ins.op <= Op::FDiv && ins.args.size() == 2u) {
    ValueId a = ins.args[0], b = ins.args[1];
    float fa = 0.0f, fb = 0.0f;
    bool ha = get_f32_const(mod, a, fa);
    bool hb = get_f32_const(mod, b, fb);
    if (ha && hb) {
      float r = 0.0f;
      bool ok = true;
      switch (ins.op) {
        case Op::FAdd: r = fa + fb; break;
        case Op::FSub: r = fa - fb; break;
        case Op::FMul: r = fa * fb; break;
        case Op::FDiv: if (fb == 0.0f) ok = false; else r = fa / fb; break;
        default: ok = false; break;
      }
      if (ok && std::isfinite(r)) return mod.c_float(r);
    }
    /* Fast-math safe algebraic identities (AIR runs with fast-math enabled). */
    if (ins.op == Op::FAdd) {
      if (hb && fb == 0.0f) return a;
      if (ha && fa == 0.0f) return b;
    } else if (ins.op == Op::FSub) {
      if (hb && fb == 0.0f) return a;
    } else if (ins.op == Op::FMul) {
      if ((hb && fb == 0.0f) || (ha && fa == 0.0f)) return mod.c_zero(ins.type);
      if (hb && fb == 1.0f) return a;
      if (ha && fa == 1.0f) return b;
    } else if (ins.op == Op::FDiv) {
      if (hb && fb == 1.0f) return a;
    }
    return {};
  }

  if (ins.op == Op::ICmp && ins.args.size() == 2u) {
    int64_t ca = 0, cb = 0;
    uint32_t ba = 0, bb = 0;
    if (get_int_const(mod, ins.args[0], ca, ba) && get_int_const(mod, ins.args[1], cb, bb) && ba == bb) {
      uint64_t ua = mask_bits(static_cast<uint64_t>(ca), ba);
      uint64_t ub = mask_bits(static_cast<uint64_t>(cb), ba);
      int64_t  sa = sext_bits(ua, ba);
      int64_t  sb = sext_bits(ub, ba);
      bool r = false;
      switch (static_cast<ICmpPred>(ins.pred)) {
        case ICmpPred::Eq:  r = (ua == ub); break;
        case ICmpPred::Ne:  r = (ua != ub); break;
        case ICmpPred::UGt: r = (ua >  ub); break;
        case ICmpPred::UGe: r = (ua >= ub); break;
        case ICmpPred::ULt: r = (ua <  ub); break;
        case ICmpPred::ULe: r = (ua <= ub); break;
        case ICmpPred::SGt: r = (sa >  sb); break;
        case ICmpPred::SGe: r = (sa >= sb); break;
        case ICmpPred::SLt: r = (sa <  sb); break;
        case ICmpPred::SLe: r = (sa <= sb); break;
      }
      return mod.c_i1(r);
    }
    return try_fold_icmp_known_bits(mod, ins, def_map);
  }

  if (ins.op == Op::FCmp && ins.args.size() == 2u) {
    float fa = 0.0f, fb = 0.0f;
    if (get_f32_const(mod, ins.args[0], fa) && get_f32_const(mod, ins.args[1], fb)) {
      bool ord = !std::isnan(fa) && !std::isnan(fb);
      bool r = false;
      switch (static_cast<FCmpPred>(ins.pred)) {
        case FCmpPred::OEq: r = ord && (fa == fb); break;
        case FCmpPred::OGt: r = ord && (fa >  fb); break;
        case FCmpPred::OGe: r = ord && (fa >= fb); break;
        case FCmpPred::OLt: r = ord && (fa <  fb); break;
        case FCmpPred::OLe: r = ord && (fa <= fb); break;
        case FCmpPred::ONe: r = ord && (fa != fb); break;
        case FCmpPred::UEq: r = !ord || (fa == fb); break;
        case FCmpPred::UGt: r = !ord || (fa >  fb); break;
        case FCmpPred::UGe: r = !ord || (fa >= fb); break;
        case FCmpPred::ULt: r = !ord || (fa <  fb); break;
        case FCmpPred::ULe: r = !ord || (fa <= fb); break;
        case FCmpPred::UNe: r = !ord || (fa != fb); break;
      }
      return mod.c_i1(r);
    }
    return {};
  }

  if (ins.op == Op::Select && ins.args.size() == 3u) {
    if (ins.args[1] == ins.args[2]) return ins.args[1];
    int64_t cc = 0;
    uint32_t bc = 0;
    if (get_int_const(mod, ins.args[0], cc, bc) && bc == 1u) {
      return (cc & 1) ? ins.args[1] : ins.args[2];
    }
    return {};
  }

  return try_fold_cast_or_vec(mod, ins, def_map);
}

struct GvnKey {
  uint8_t  op;
  uint8_t  no_fast_math;
  uint32_t type_id;
  uint32_t pred;
  uint32_t callee_id;
  uint32_t n_args;
  uint32_t args[4];
  uint32_t n_idx;
  uint32_t idx[4];

  bool operator==(const GvnKey &o) const {
    if (op != o.op || no_fast_math != o.no_fast_math || type_id != o.type_id ||
        pred != o.pred || callee_id != o.callee_id || n_args != o.n_args || n_idx != o.n_idx) return false;
    for (uint32_t i = 0u; i < n_args; i++) if (args[i] != o.args[i]) return false;
    for (uint32_t i = 0u; i < n_idx; i++)  if (idx[i]  != o.idx[i])  return false;
    return true;
  }
};

struct GvnHash {
  size_t operator()(const GvnKey &k) const {
    uint64_t h = BS_HASH_FNV64_SEED;
    h = bs_hash_fnv64_u64(h, (static_cast<uint64_t>(k.op) << 1) | k.no_fast_math);
    h = bs_hash_fnv64_u64(h, k.type_id);
    h = bs_hash_fnv64_u64(h, k.pred);
    h = bs_hash_fnv64_u64(h, k.callee_id);
    h = bs_hash_fnv64_u64(h, k.n_args);
    h = bs_hash_fnv64_u64(h, k.n_idx);
    h = bs_hash_fnv64_u32s(h, k.args, k.n_args);
    h = bs_hash_fnv64_u32s(h, k.idx, k.n_idx);
    return static_cast<size_t>(h);
  }
};

bool is_gvn_pure(const Module &mod, const Inst &ins) {
  if (!ins.result.valid() || ins.args.size() > 4u || ins.indices.size() > 4u) return false;
  switch (ins.op) {
    case Op::Add: case Op::Sub: case Op::Mul: case Op::UDiv: case Op::SDiv:
    case Op::URem: case Op::SRem: case Op::Shl: case Op::LShr: case Op::AShr:
    case Op::And: case Op::Or: case Op::Xor:
    case Op::FAdd: case Op::FSub: case Op::FMul: case Op::FDiv: case Op::FRem:
    case Op::ICmp: case Op::FCmp: case Op::Select:
    case Op::Trunc: case Op::ZExt: case Op::SExt: case Op::FPToUI: case Op::FPToSI:
    case Op::UIToFP: case Op::SIToFP: case Op::FPTrunc: case Op::FPExt:
    case Op::BitCast: case Op::IntToPtr: case Op::PtrToInt:
    case Op::ExtractElement: case Op::InsertElement: case Op::ShuffleVector:
    case Op::ExtractValue: case Op::InsertValue: case Op::Gep:
      return true;
    case Op::Call:
      return is_pure_air_call(mod, ins.callee);
    default:
      return false;
  }
}

bool is_commutative(const Inst &ins) {
  switch (ins.op) {
    case Op::Add: case Op::Mul: case Op::And: case Op::Or: case Op::Xor:
    case Op::FAdd: case Op::FMul:
      return true;
    case Op::ICmp:
      return ins.pred == static_cast<uint32_t>(ICmpPred::Eq) ||
             ins.pred == static_cast<uint32_t>(ICmpPred::Ne);
    case Op::FCmp:
      return ins.pred == static_cast<uint32_t>(FCmpPred::OEq) ||
             ins.pred == static_cast<uint32_t>(FCmpPred::ONe) ||
             ins.pred == static_cast<uint32_t>(FCmpPred::UEq) ||
             ins.pred == static_cast<uint32_t>(FCmpPred::UNe);
    default:
      return false;
  }
}

bool is_side_effecting(const Module &mod, const Inst &ins) {
  switch (ins.op) {
    case Op::Store:
    case Op::IndirectCall:
    case Op::Br:
    case Op::CondBr:
    case Op::Ret:
    case Op::RetVoid:
      return true;
    case Op::Call:
      return !is_pure_air_call(mod, ins.callee);
    default:
      return false;
  }
}

bool sweep_dce(Module &mod, FuncId entry, ScalarOptStats *stats) {
  Function &fn = mod.funcs[entry.id];
  bs_mem::Vec<uint8_t> live(mod.values.size(), 0u);
  bs_mem::Vec<ValueId> wl;
  bs_mem::Map<uint32_t, const Inst *> def_of;
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.result.valid()) def_of[ins.result.id] = &ins;
    }
  }
  auto mark = [&](ValueId v) {
    if (v.valid() && v.id < live.size() && !live[v.id]) {
      live[v.id] = 1u;
      wl.push_back(v);
    }
  };
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (!is_side_effecting(mod, ins)) continue;
      if (ins.result.valid()) mark(ins.result);
      for (ValueId a : ins.args) mark(a);
    }
  }
  while (!wl.empty()) {
    ValueId v = wl.back();
    wl.pop_back();
    auto it = def_of.find(v.id);
    if (it == def_of.end()) continue;
    const Inst *ins = it->second;
    for (ValueId a : ins->args) mark(a);
    for (const PhiIncoming &in : ins->phi_in) mark(in.val);
  }
  bool removed = false;
  for (BasicBlock &bb : fn.blocks) {
    bs_mem::Vec<Inst> kept;
    kept.reserve(bb.insts.size());
    for (Inst &ins : bb.insts) {
      if (is_side_effecting(mod, ins) || (ins.result.valid() && ins.result.id < live.size() && live[ins.result.id])) {
        kept.push_back(std::move(ins));
      } else {
        removed = true;
        if (stats) stats->dce_removed++;
      }
    }
    bb.insts = std::move(kept);
  }
  return removed;
}

bool run_gvn_pass(Module &mod, FuncId entry, bs_mem::Vec<ValueId> &remap, ScalarOptStats *stats) {
  DomTree dt = build_dom_tree(mod.funcs[entry.id]);
  Function &fn_g = mod.funcs[entry.id];
  remap.resize(mod.values.size());
  for (uint32_t i = 0u; i < remap.size(); i++) remap[i] = ValueId{i};

  bs_mem::Map<GvnKey, ValueId, GvnHash> vn_table;
  struct GvnFrame {
    uint32_t b;
    size_t child_idx;
    bs_mem::Vec<GvnKey> inserted;
    bool entered;
  };
  bool gvn_changed = false;
  bs_mem::Vec<GvnFrame> stk;
  stk.push_back({0u, 0u, {}, false});
  while (!stk.empty()) {
    GvnFrame &fr = stk.back();
    if (!fr.entered) {
      fr.entered = true;
      for (Inst &ins : fn_g.blocks[fr.b].insts) {
        for (ValueId &a : ins.args) a = resolve_val(remap, a);
        if (!is_gvn_pure(mod, ins)) continue;
        GvnKey k{};
        k.op = static_cast<uint8_t>(ins.op);
        k.no_fast_math = ins.no_fast_math ? 1u : 0u;
        k.type_id = ins.type.id;
        k.pred = ins.pred;
        k.callee_id = (ins.op == Op::Call) ? ins.callee.id : 0u;
        k.n_args = static_cast<uint32_t>(ins.args.size());
        for (uint32_t i = 0u; i < k.n_args; i++) k.args[i] = ins.args[i].id;
        if (k.n_args == 2u && is_commutative(ins) && k.args[0] > k.args[1]) {
          bs_mem::swap_val(k.args[0], k.args[1]);
        }
        k.n_idx = static_cast<uint32_t>(ins.indices.size());
        for (uint32_t i = 0u; i < k.n_idx; i++) k.idx[i] = ins.indices[i];
        auto it = vn_table.find(k);
        if (it != vn_table.end()) {
          remap[ins.result.id] = it->second;
          gvn_changed = true;
          if (stats) stats->gvn_hits++;
        } else {
          vn_table.emplace(k, ins.result);
          fr.inserted.push_back(k);
        }
      }
    }
    if (fr.child_idx < dt.children[fr.b].size()) {
      uint32_t ch = dt.children[fr.b][fr.child_idx++];
      stk.push_back({ch, 0u, {}, false});
    } else {
      for (const GvnKey &k : fr.inserted) vn_table.erase(k);
      stk.pop_back();
    }
  }
  if (!gvn_changed) return false;
  for (BasicBlock &bb : fn_g.blocks) {
    bs_mem::Vec<Inst> kept;
    kept.reserve(bb.insts.size());
    for (Inst &ins : bb.insts) {
      if (ins.result.valid() && ins.result.id < remap.size() && remap[ins.result.id] != ins.result) {
        continue;
      }
      for (ValueId &a : ins.args) a = resolve_val(remap, a);
      for (PhiIncoming &in : ins.phi_in) in.val = resolve_val(remap, in.val);
      kept.push_back(std::move(ins));
    }
    bb.insts = std::move(kept);
  }
  return true;
}

}  // namespace

void run_scalar_opt(Module &mod, FuncId entry, ScalarOptStats *stats) {
  if (!entry.valid() || entry.id >= mod.funcs.size()) return;
  for (int iter = 0; iter < 5; iter++) {
    bool changed = false;
    bool cfg_changed = false;
    Function &fn = mod.funcs[entry.id];
    if (fn.blocks.empty()) return;

    bs_mem::Vec<ValueId> remap(mod.values.size());
    for (uint32_t i = 0u; i < remap.size(); i++) remap[i] = ValueId{i};

    /* Pass A: Constant folding, algebraic simplification, and constant CondBr folding (RPO). */
    bs_mem::Map<uint32_t, const Inst *> def_map;
    for (BasicBlock &bb : fn.blocks) {
      for (Inst &ins : bb.insts) {
        for (ValueId &a : ins.args) a = resolve_val(remap, a);
        for (PhiIncoming &in : ins.phi_in) in.val = resolve_val(remap, in.val);

        if (ins.op == Op::CondBr && !ins.args.empty()) {
          int64_t cc = 0;
          uint32_t bc = 0;
          if (get_int_const(mod, ins.args[0], cc, bc) && bc == 1u) {
            ins.target0 = (cc & 1) ? ins.target0 : ins.target1;
            ins.target1 = BlockId{};
            ins.op = Op::Br;
            ins.args.clear();
            cfg_changed = true;
            changed = true;
            if (stats) stats->cfg_folded++;
          }
          continue;
        }
        if (ins.op == Op::Phi) {
          ValueId uniq;
          bool trivial = true;
          for (const PhiIncoming &in : ins.phi_in) {
            if (in.val == ins.result) continue;
            if (!uniq.valid()) uniq = in.val;
            else if (uniq != in.val) { trivial = false; break; }
          }
          if (trivial && uniq.valid()) {
            remap[ins.result.id] = uniq;
            changed = true;
            continue;
          }
        }
        if (ins.result.valid()) {
          const bool strict_fp = (fn.float_ctrl_mask != 0u) || fn_preserves_position_invariance(fn);
          ValueId simp = try_fold_or_simplify(mod, ins, def_map, strict_fp);
          if (simp.valid() && simp != ins.result) {
            if (mod.values.size() > remap.size()) {
              uint32_t old_sz = static_cast<uint32_t>(remap.size());
              remap.resize(mod.values.size());
              for (uint32_t v = old_sz; v < remap.size(); v++) remap[v] = ValueId{v};
            }
            remap[ins.result.id] = simp;
            changed = true;
            if (stats) stats->folded++;
            continue;
          }
          def_map[ins.result.id] = &ins;
        }
      }
    }

    /* Apply remaps across all blocks (covers Phi back-edges). */
    if (changed) {
      for (BasicBlock &bb : fn.blocks) {
        bs_mem::Vec<Inst> kept;
        kept.reserve(bb.insts.size());
        for (Inst &ins : bb.insts) {
          if (ins.result.valid() && ins.result.id < remap.size() && remap[ins.result.id] != ins.result) {
            continue;
          }
          for (ValueId &a : ins.args) a = resolve_val(remap, a);
          for (PhiIncoming &in : ins.phi_in) in.val = resolve_val(remap, in.val);
          kept.push_back(std::move(ins));
        }
        bb.insts = std::move(kept);
      }
    }
    if (cfg_changed) prune_unreachable_blocks(mod, entry);

    /* Pass B: Dominator-scoped GVN / CSE (non-recursive DFS over dominator tree). */
    if (run_gvn_pass(mod, entry, remap, stats)) changed = true;

    /* Pass C: Dead Code Elimination. */
    if (sweep_dce(mod, entry, stats)) changed = true;

    /* Re-run byte-array SROA once constant folding exposes constant GEP offsets (e.g. add(0, off)). */
    if (iter == 0 && sroa_byte_allocas(mod, entry)) {
      promote_allocas_to_ssa(mod, entry);
      changed = true;
    }

    if (!changed) break;
  }
}

}  // namespace bs::mir
