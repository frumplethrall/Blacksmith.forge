/*
 * Blacksmith/smelter/src/bs_smelter_utils_air.cpp
 * Layer 0: AIR lowering stats/trace helpers, typed buffer load/store & scalar
 * helpers, and built-in blit/clear/indirect-clamp Apple AIR metallib builders.
 */
#include "bs_smelter_utils_internal.hpp"
#include "bs_nibbler.h"
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>

namespace forge_air {

bool air_record_reject(bs_smelter_air_stats *st, uint32_t stage,
                       const char *reason, uint32_t code, uint32_t line,
                       const char *detail) {
  if (!st) return false;
  ScopedBsLock lk(st->mtx);
  st->rej_total++;
  const char *r = reason ? reason : "other";
  for (uint32_t i = 0u; i < st->used; i++) {
    auto &b = st->buckets[i];
    if (b.stage == stage && b.code == code && b.line == line && std::strcmp(b.reason, r) == 0) {
      b.count++;
      if (b.detail[0] == '\0' && detail && detail[0] != '\0') {
        snprintf(b.detail, sizeof(b.detail), "%s", detail);
      }
      return false;
    }
  }
  if (st->used < 128u) {
    auto &b = st->buckets[st->used++];
    snprintf(b.reason, sizeof(b.reason), "%s", r);
    b.code   = code;
    b.line   = line;
    b.stage  = stage;
    b.count  = 1u;
    if (detail && detail[0] != '\0') snprintf(b.detail, sizeof(b.detail), "%s", detail);
    else b.detail[0] = '\0';
    return true;
  }
  return false;
}

void air_record_ok(bs_smelter_air_stats *st) {
  if (!st) return;
  ScopedBsLock lk(st->mtx);
  st->ok_total++;
}

static const char *air_stage_tag(uint32_t stage) {
  static const char *const kTags[14] = {
    "VS", "FS", "CS", "TCS", "TES", "TASK", "MESH", "GS",
    "RGEN", "RCHIT", "RMISS", "RAHIT", "RINT", "RCALL"
  };
  return (stage < 14u) ? kTags[stage] : "UNK";
}

uint32_t air_format_reject_stats(const bs_smelter_air_stats *stats, char *out_buf, uint32_t out_cap) {
  if (!out_buf || out_cap == 0u) return 0u;
  out_buf[0] = '\0';
  if (!stats) return 0u;
  ScopedBsLock lk(stats->mtx);
  if (stats->ok_total == 0u && stats->rej_total == 0u) return 0u;
  bs_mem::Vec<bs_smelter_air_stats::Bucket> sorted(stats->buckets, stats->buckets + stats->used);
  bs_mem::sort(sorted.begin(), sorted.end(), [](const bs_smelter_air_stats::Bucket &a, const bs_smelter_air_stats::Bucket &b) {
    return a.count > b.count;
  });
  uint32_t off = 0u;
  int n = snprintf(out_buf, out_cap, "bs_smelter: ok=%u rejected=%u (top reasons):\n",
                   stats->ok_total, stats->rej_total);
  if (n > 0) off = ((uint32_t)n < out_cap) ? (uint32_t)n : (out_cap - 1u);
  size_t lim = std::min<size_t>(sorted.size(), 32u);
  for (size_t i = 0u; i < lim && off + 1u < out_cap; i++) {
    int m = (sorted[i].detail[0] != '\0')
        ? snprintf(out_buf + off, out_cap - off, "  [%-5s] %-22s code=%-6u line=%-5u count=%-5u detail=\"%s\"\n",
                   air_stage_tag(sorted[i].stage), sorted[i].reason,
                   sorted[i].code, sorted[i].line, sorted[i].count, sorted[i].detail)
        : snprintf(out_buf + off, out_cap - off, "  [%-5s] %-22s code=%-6u line=%-5u count=%u\n",
                   air_stage_tag(sorted[i].stage), sorted[i].reason,
                   sorted[i].code, sorted[i].line, sorted[i].count);
    if (m <= 0) break;
    off += ((uint32_t)m < out_cap - off) ? (uint32_t)m : (out_cap - 1u - off);
  }
  out_buf[off] = '\0';
  return off;
}

void air_dump_reject_stats(const bs_smelter_air_stats *stats, struct bs_nibbler *nibbler) {
  if (!stats || !nibbler) return;
  uint32_t ok_total = 0u, rej_total = 0u;
  bs_mem::Vec<bs_smelter_air_stats::Bucket> sorted;
  {
    ScopedBsLock lk(stats->mtx);
    ok_total = stats->ok_total;
    rej_total = stats->rej_total;
    if (ok_total == 0u && rej_total == 0u) return;
    sorted.assign(stats->buckets, stats->buckets + stats->used);
  }
  bs_mem::sort(sorted.begin(), sorted.end(), [](const bs_smelter_air_stats::Bucket &a, const bs_smelter_air_stats::Bucket &b) {
    return a.count > b.count;
  });
  bs_nibbler_fault(nibbler, "engine.dair", BS_NIB_LEVEL_INFO, "reject_summary", __func__,
                   ok_total, rej_total, BS_NIB_FMT_U32, "buckets", (uint32_t)sorted.size());
  size_t lim = std::min<size_t>(sorted.size(), 32u);
  for (size_t i = 0u; i < lim; i++) {
    /* detail_tag must have static .rodata lifetime for Nibbler's async E-core ring. */
    bs_nibbler_fault(nibbler, "engine.dair", BS_NIB_LEVEL_INFO, "reject_bucket", __func__,
                     sorted[i].count, sorted[i].line, BS_NIB_FMT_STR_U32,
                     air_stage_tag(sorted[i].stage), sorted[i].code);
  }
}

static bool air_coherent_scalar_suf(const Type &t, bs_mem::Str &out) {
  if (t.kind == TypeKind::Half)  { out += "f16"; return true; }
  if (t.kind == TypeKind::Float) { out += "f32"; return true; }
  if (t.kind == TypeKind::Int && (t.bits_or_count == 8u || t.bits_or_count == 16u ||
                                  t.bits_or_count == 32u || t.bits_or_count == 64u)) {
    out += "i";
    out += bs_mem::to_str(t.bits_or_count);
    return true;
  }
  return false;
}

static bool air_coherent_type_suf(const Module &mod, TypeId ty, bs_mem::Str &out) {
  if (!ty.valid() || ty.id >= mod.types.size()) return false;
  const Type &t = mod.types[ty.id];
  if (t.kind == TypeKind::Vector && t.bits_or_count >= 2u && t.bits_or_count <= 4u &&
      t.elem.valid() && t.elem.id < mod.types.size()) {
    out = bs_mem::Str("v") + bs_mem::to_str(t.bits_or_count);
    return air_coherent_scalar_suf(mod.types[t.elem.id], out);
  }
  out.clear();
  return air_coherent_scalar_suf(t, out);
}

/* Helper: load a typed value at byte offset `byte_off` (i32 or i64) from an i8 addrspace(as)* buffer */
ValueId emit_buf_load(Module &mod, Builder &b, ValueId base_i8_ptr, uint32_t addrspace,
                      ValueId byte_off_i32, TypeId dst_ty, uint32_t align, bool dev_coherent) {
  ValueId gep_ptr = b.gep(mod.ty_i8(), base_i8_ptr, {byte_off_i32});
  TypeId pty = mod.ty_ptr(dst_ty, addrspace);
  ValueId typed_ptr = b.cast(Op::BitCast, gep_ptr, pty);
  if (dev_coherent && addrspace == 1u) {
    bs_mem::Str suf;
    if (air_coherent_type_suf(mod, dst_ty, suf)) {
      FuncId fn = mod.declare_func(bs_mem::Str("air.load.device_coherent.") + suf + ".p1" + suf,
                                   dst_ty, {pty});
      return b.call(fn, {typed_ptr}, false);
    }
  }
  return b.load(typed_ptr, align);
}

void emit_buf_store(Module &mod, Builder &b, ValueId base_i8_ptr, uint32_t addrspace,
                    ValueId byte_off_i32, ValueId val, uint32_t align, bool dev_coherent) {
  ValueId gep_ptr = b.gep(mod.ty_i8(), base_i8_ptr, {byte_off_i32});
  TypeId vty = mod.value_type(val);
  TypeId pty = mod.ty_ptr(vty, addrspace);
  ValueId typed_ptr = b.cast(Op::BitCast, gep_ptr, pty);
  if (dev_coherent && addrspace == 1u) {
    bs_mem::Str suf;
    if (air_coherent_type_suf(mod, vty, suf)) {
      FuncId fn = mod.declare_func(bs_mem::Str("air.store.device_coherent.") + suf + ".p1" + suf,
                                   mod.ty_void(), {vty, pty});
      b.call(fn, {val, typed_ptr}, false);
      return;
    }
  }
  b.store(typed_ptr, val, align);
}

ValueId emit_sat_add_u32(Module &mod, Builder &b, ValueId base, ValueId delta) {
  ValueId sum = b.binop(Op::Add, base, delta);
  return b.select(b.icmp(ICmpPred::ULt, sum, base), mod.c_i32(-1), sum);
}

ValueId emit_sat_mul_add_u32(Module &mod, Builder &b, ValueId base, ValueId idx,
                             bool idx_signed, uint32_t stride) {
  if (stride == 0u) return base;
  TypeId it = mod.value_type(idx);
  ValueId idx64 = (it == mod.ty_i64()) ? idx : b.cast(idx_signed ? Op::SExt : Op::ZExt, idx, mod.ty_i64());
  uint64_t max_idx = 0xFFFFFFFEull / (uint64_t)stride;
  ValueId idx_ok = b.icmp(ICmpPred::ULe, idx64, mod.c_i64((int64_t)max_idx));
  ValueId idx32  = b.cast(Op::Trunc, idx64, mod.ty_i32());
  ValueId delta  = b.select(idx_ok, b.binop(Op::Mul, idx32, mod.c_i32((int32_t)stride)), mod.c_i32(-1));
  return emit_sat_add_u32(mod, b, base, delta);
}

ValueId emit_buf_in_bounds(Module &mod, Builder &b, ValueId off, uint32_t access_bytes, ValueId buf_sz) {
  ValueId need  = mod.c_i32((int32_t)(access_bytes ? access_bytes : 1u));
  ValueId has_r = b.icmp(ICmpPred::UGe, buf_sz, need);
  ValueId max_o = b.binop(Op::Sub, buf_sz, need);
  return b.binop(Op::And, has_r, b.icmp(ICmpPred::ULe, off, max_o));
}

ValueId emit_fneg(Module &mod, Builder &b, ValueId v) {
  TypeId ty = mod.value_type(v);
  const Type &t = mod.types[ty.id];
  const bool is_vec = (t.kind == TypeKind::Vector);
  const TypeId ety = is_vec ? t.elem : ty;
  const TypeKind ek = mod.types[ety.id].kind;
  ValueId nz = (ek == TypeKind::Half)  ? mod.c_half_bits(0x8000u)
             : (ek == TypeKind::Float) ? mod.c_float(-0.0f)
                                       : mod.c_zero(ety);
  if (is_vec) nz = mod.c_agg(ty, bs_mem::Vec<ValueId>(t.bits_or_count, nz));
  return b.binop(Op::FSub, nz, v);
}

ValueId emit_sneg(Module &mod, Builder &b, ValueId v) {
  TypeId ty = mod.value_type(v);
  return b.binop(Op::Sub, mod.c_zero(ty), v);
}

ValueId splat_scalar(Module &mod, Builder &b, ValueId s, uint32_t count) {
  TypeId st = mod.value_type(s);
  TypeId vt = mod.ty_vec(st, count);
  ValueId v = b.insert_elt(mod.c_undef(vt), s, 0u);
  bs_mem::Vec<uint32_t> mask(count, 0u);
  return b.shuffle(v, mod.c_poison(vt), mask);
}

ValueId splat_const_i(Module &mod, Builder &b, uint32_t bits, uint32_t vec_count, int64_t val) {
  ValueId sc;
  if (bits == 8u)       sc = mod.c_i8((uint8_t)val);
  else if (bits == 16u) sc = mod.c_i16((uint16_t)val);
  else if (bits == 32u) sc = mod.c_i32((int32_t)val);
  else if (bits == 64u) sc = mod.c_i64(val);
  else return {};
  return (vec_count >= 2u) ? splat_scalar(mod, b, sc, vec_count) : sc;
}

namespace {
enum FpField : uint8_t { kFpExp = 0u, kFpMant = 1u, kFpSign = 2u };
struct FpFieldMasks { uint32_t bits; int64_t field[3]; };
constexpr FpFieldMasks kFpFieldMasks[3] = {
  { 16u, { 0x7C00ll, 0x03FFll, 0x8000ll } },
  { 32u, { 0x7F800000ll, 0x007FFFFFll, (int64_t)0x80000000ull } },
  { 64u, { 0x7FF0000000000000ll, 0x000FFFFFFFFFFFFFll, (int64_t)0x8000000000000000ull } },
};
/* A class is the AND of its terms; each term is `(bits & field) <pred> (vs_field ? field : 0)`. */
struct FpClassTerm { uint8_t field; ICmpPred pred; bool vs_field; };
struct FpClassRule { uint8_t n_terms; FpClassTerm t[2]; };
constexpr FpClassRule kFpClassRules[] = {
  /* Nan     */ { 2u, { { kFpExp, ICmpPred::Eq, true },  { kFpMant, ICmpPred::Ne, false } } },
  /* Inf     */ { 2u, { { kFpExp, ICmpPred::Eq, true },  { kFpMant, ICmpPred::Eq, false } } },
  /* Finite  */ { 1u, { { kFpExp, ICmpPred::Ne, true },  {} } },
  /* Normal  */ { 2u, { { kFpExp, ICmpPred::Ne, false }, { kFpExp, ICmpPred::Ne, true } } },
  /* SignBit */ { 1u, { { kFpSign, ICmpPred::Ne, false }, {} } },
};
static_assert(sizeof(kFpClassRules) / sizeof(kFpClassRules[0]) == static_cast<size_t>(FpClass::Count),
              "kFpClassRules must cover every FpClass in order");
}  // namespace

ValueId emit_fp_class_test(Module &mod, Builder &b, ValueId x, FpClass cls) {
  const TypeId ty = mod.value_type(x);
  const Type &t = mod.types[ty.id];
  const uint32_t vc = (t.kind == TypeKind::Vector) ? t.bits_or_count : 0u;
  const Type &et = mod.types[(vc != 0u ? t.elem : ty).id];
  const uint32_t fbits = (et.kind == TypeKind::Half) ? 16u : (et.kind == TypeKind::Float) ? 32u
                       : (et.kind == TypeKind::Int && et.bits_or_count == 64u) ? 64u : 0u;
  const FpFieldMasks *fm = nullptr;
  for (const FpFieldMasks &m : kFpFieldMasks) if (m.bits == fbits) fm = &m;
  if (fm == nullptr || cls >= FpClass::Count) return {};
  ValueId bits = x;
  if (fbits != 64u) {
    const TypeId it = (fbits == 16u) ? mod.ty_i16() : mod.ty_i32();
    bits = b.cast(Op::BitCast, x, (vc >= 2u) ? mod.ty_vec(it, vc) : it);
  }
  const FpClassRule &rule = kFpClassRules[static_cast<size_t>(cls)];
  ValueId acc;
  for (uint8_t k = 0u; k < rule.n_terms; k++) {
    const FpClassTerm &ft = rule.t[k];
    const int64_t m = fm->field[ft.field];
    ValueId term = b.icmp(ft.pred, b.binop(Op::And, bits, splat_const_i(mod, b, fbits, vc, m)),
                          splat_const_i(mod, b, fbits, vc, ft.vs_field ? m : 0ll));
    acc = (k == 0u) ? term : b.binop(Op::And, acc, term);
  }
  return acc;
}

static uint16_t f32_to_f16_bits(float v) {
  uint32_t u = std::bit_cast<uint32_t>(v);
  uint32_t sign = (u >> 16) & 0x8000u;
  uint32_t exp  = (u >> 23) & 0xFFu;
  uint32_t mant = u & 0x7FFFFFu;
  if (exp == 0xFFu) return (uint16_t)(sign | 0x7C00u | (mant ? 0x0200u : 0u));
  int32_t he = (int32_t)exp - 127 + 15;
  if (he >= 31) return (uint16_t)(sign | 0x7C00u);
  if (he <= 0) {
    if (he < -10) return (uint16_t)sign;
    mant |= 0x800000u;
    uint32_t sh = (uint32_t)(14 - he);
    return (uint16_t)(sign | ((mant + (1u << (sh - 1u))) >> sh));
  }
  uint32_t hm = (mant + 0x1000u) >> 13;
  if (hm == 0x400u) { hm = 0u; he++; if (he >= 31) return (uint16_t)(sign | 0x7C00u); }
  return (uint16_t)(sign | ((uint32_t)he << 10) | hm);
}

ValueId splat_const_f(Module &mod, Builder &b, uint32_t bits, uint32_t vec_count, float val) {
  ValueId sc;
  if (bits == 32u) sc = mod.c_float(val);
  else if (bits == 16u) sc = mod.c_half_bits(f32_to_f16_bits(val));
  else return {};
  return (vec_count >= 2u) ? splat_scalar(mod, b, sc, vec_count) : sc;
}

ValueId splat_const_bool(Module &mod, Builder &b, uint32_t vec_count, bool val) {
  ValueId sc = mod.c_i1(val);
  return (vec_count >= 2u) ? splat_scalar(mod, b, sc, vec_count) : sc;
}

ValueId emit_fdot(Module &mod, Builder &b, ValueId lhs, ValueId rhs, uint32_t count) {
  TypeId vt = mod.value_type(lhs);
  if (count >= 2u && count <= 4u && (vt == mod.ty_f2() || vt == mod.ty_f3() || vt == mod.ty_f4())) {
    const char *dn = (count == 2u) ? "air.dot.v2f32" : (count == 3u) ? "air.dot.v3f32" : "air.dot.v4f32";
    FuncId dfn = mod.declare_func(dn, mod.ty_float(), {vt, vt});
    return b.call(dfn, {lhs, rhs}, true);
  }
  if (count >= 2u && count <= 4u && vt == mod.ty_vec(mod.ty_half(), count)) {
    const char *dn = (count == 2u) ? "air.dot.v2f16" : (count == 3u) ? "air.dot.v3f16" : "air.dot.v4f16";
    FuncId dfn = mod.declare_func(dn, mod.ty_half(), {vt, vt});
    return b.call(dfn, {lhs, rhs}, true);
  }
  ValueId prod = b.binop(Op::FMul, lhs, rhs);
  ValueId sum = b.extract_elt(prod, 0u);
  for (uint32_t k = 1u; k < count; k++) sum = b.binop(Op::FAdd, sum, b.extract_elt(prod, k));
  return sum;
}

ValueId pad_to_vec4(Module &mod, Builder &b, ValueId val, bool is_int) {
  TypeId ct = mod.value_type(val);
  if (is_int) {
    if (ct == mod.ty_i4()) return val;
    if (ct != mod.ty_i3() && ct != mod.ty_i2() && ct != mod.ty_i32()) return {};
    ValueId v4 = mod.c_undef(mod.ty_i4());
    if (ct == mod.ty_i32()) {
      v4 = b.insert_elt(v4, val, 0u);
      v4 = b.insert_elt(v4, mod.c_i32(0), 1u);
      v4 = b.insert_elt(v4, mod.c_i32(0), 2u);
    } else {
      v4 = b.insert_elt(v4, b.extract_elt(val, 0u), 0u);
      v4 = b.insert_elt(v4, b.extract_elt(val, 1u), 1u);
      v4 = b.insert_elt(v4, (ct == mod.ty_i3()) ? b.extract_elt(val, 2u) : mod.c_i32(0), 2u);
    }
    return b.insert_elt(v4, mod.c_i32(1), 3u);
  }
  if (ct == mod.ty_f4()) return val;
  if (ct == mod.ty_f3())
    return b.make_f4(b.extract_elt(val, 0u), b.extract_elt(val, 1u), b.extract_elt(val, 2u), mod.c_float(1.0f));
  if (ct == mod.ty_f2())
    return b.make_f4(b.extract_elt(val, 0u), b.extract_elt(val, 1u), mod.c_float(0.0f), mod.c_float(1.0f));
  if (ct == mod.ty_float())
    return b.make_f4(val, mod.c_float(0.0f), mod.c_float(0.0f), mod.c_float(1.0f));
  return {};
}

ValueId emit_subgroup_prefix_mask(Module &mod, Builder &b, ValueId lane, bool inclusive) {
  if (inclusive) {
    return b.binop(Op::LShr, mod.c_i32(-1), b.binop(Op::Sub, mod.c_i32(31), lane));
  }
  return b.binop(Op::Sub, b.binop(Op::Shl, mod.c_i32(1), lane), mod.c_i32(1));
}

FsTriOut emit_fullscreen_tri_pos(Module &mod, Builder &b, ValueId vid, ValueId z, bool need_uv) {
  ValueId is1 = b.icmp(ICmpPred::Eq, vid, mod.c_i32(1));
  ValueId is2 = b.icmp(ICmpPred::Eq, vid, mod.c_i32(2));
  ValueId px = b.select(is1, mod.c_float(3.0f), mod.c_float(-1.0f));
  ValueId py = b.select(is2, mod.c_float(3.0f), mod.c_float(-1.0f));
  FsTriOut out;
  out.pos = b.make_f4(px, emit_fneg(mod, b, py), z, mod.c_float(1.0f));
  if (need_uv) {
    out.tx = b.select(is1, mod.c_float(2.0f), mod.c_float(0.0f));
    out.ty = b.select(is2, mod.c_float(2.0f), mod.c_float(0.0f));
  }
  return out;
}

/* ============================================================================
 * Internal Blit & Clear-Attachment Smelter AIR Metallibs
 * ============================================================================ */
struct BlitSampleSpec {
  const char *name;
  ParamKind   pkind;
  uint32_t    dim_mode; /* 0=2D, 1=2DArray, 2=3D */
  const char *tex_type;
};

struct BlitReadSpec {
  const char *name;
  ParamKind   pkind;
  uint32_t    dim;       /* 1=2D/2DA, 2=3D (read_tex_generic) */
  bool        arrayed;
  uint32_t    elem_kind; /* 0=float4, 1=uint4, 2=int4 */
  const char *tex_type;
  const char *out_type;
};

static ValueId emit_blit_calc_uv(Module &mod, Builder &b, ValueId pos, ValueId pc) {
  ValueId uvr = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_f4(), 16u);
  ValueId dr  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(32), mod.ty_f4(), 16u);
  ValueId tx  = b.binop(Op::FDiv,
                        b.binop(Op::FSub, b.extract_elt(pos, 0u), b.extract_elt(dr, 0u), true),
                        b.extract_elt(dr, 2u), true);
  ValueId ty  = b.binop(Op::FDiv,
                        b.binop(Op::FSub, b.extract_elt(pos, 1u), b.extract_elt(dr, 1u), true),
                        b.extract_elt(dr, 3u), true);
  ValueId u0  = b.extract_elt(uvr, 0u);
  ValueId v0  = b.extract_elt(uvr, 1u);
  ValueId u1  = b.extract_elt(uvr, 2u);
  ValueId v1  = b.extract_elt(uvr, 3u);
  ValueId u   = b.binop(Op::FAdd, u0, b.binop(Op::FMul, b.binop(Op::FSub, u1, u0, true), tx, true), true);
  ValueId v   = b.binop(Op::FAdd, v0, b.binop(Op::FMul, b.binop(Op::FSub, v1, v0, true), ty, true), true);
  return b.make_f2(u, v);
}

static ValueId emit_blit_clamp_coord(Module &mod, Builder &b, ValueId uv_c, ValueId dim_u) {
  ValueId dim_f = b.cast(Op::UIToFP, dim_u, mod.ty_float());
  ValueId sc    = b.binop(Op::FMul, uv_c, dim_f, true);
  ValueId fl    = b.air_unary("air.floor.f32", sc, false);
  ValueId ci    = b.cast(Op::FPToSI, fl, mod.ty_i32());
  ValueId max_c = b.binop(Op::Sub, dim_u, mod.c_i32(1));
  ValueId c0    = b.select(b.icmp(ICmpPred::SLt, ci, mod.c_i32(0)), mod.c_i32(0), ci);
  return b.select(b.icmp(ICmpPred::SGt, c0, max_c), max_c, c0);
}

static TypeId blit_tex_ptr_type(Module &mod, ParamKind pk) {
  if (pk == ParamKind::Texture2DArray) return mod.ty_tex2d_array_ptr();
  if (pk == ParamKind::Texture3D)      return mod.ty_tex3d_ptr();
  return mod.ty_tex2d_ptr();
}

static void emit_blit_fs_sample(Module &mod, TypeId i8p_con, const ParamMeta &pm_pos,
                                const ParamMeta &pm_pc, uint32_t tex_loc, uint32_t smp_loc,
                                const BlitSampleSpec &sp) {
  ParamMeta pm_tex;
  pm_tex.kind = sp.pkind; pm_tex.location = tex_loc;
  pm_tex.type_name = sp.tex_type; pm_tex.arg_name = "src_tex";
  ParamMeta pm_smp;
  pm_smp.kind = ParamKind::Sampler; pm_smp.location = smp_loc;
  pm_smp.type_name = "sampler"; pm_smp.arg_name = "src_smp";
  OutputMeta om0;
  om0.kind = OutputKind::RenderTarget; om0.index = 0u;
  om0.type_name = "float4"; om0.arg_name = "color";
  TypeId tptr = blit_tex_ptr_type(mod, sp.pkind);
  FuncId fs = mod.add_entry(sp.name, Stage::Fragment, mod.ty_f4(),
                            {mod.ty_f4(), tptr, mod.ty_sampler_ptr(), i8p_con},
                            {pm_pos, pm_tex, pm_smp, pm_pc}, {om0});
  Builder b(mod, fs);
  ValueId pos = b.param(0u), tex = b.param(1u), smp = b.param(2u), pc = b.param(3u);
  ValueId uv  = emit_blit_calc_uv(mod, b, pos, pc);
  ValueId mip = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_float(), 4u);
  ValueId col;
  if (sp.dim_mode == 1u) {
    ValueId slc = emit_buf_load(mod, b, pc, 2u, mod.c_i32(28), mod.ty_i32(), 4u);
    col = b.sample_2d_array_ext(tex, smp, uv, slc, mod.c_zero(mod.ty_i2()), true, mip, mod.c_float(0.0f));
  } else if (sp.dim_mode == 2u) {
    ValueId sw  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(20), mod.ty_float(), 4u);
    ValueId uvw = b.make_f3(b.extract_elt(uv, 0u), b.extract_elt(uv, 1u), sw);
    col = b.sample_3d_lod(tex, smp, uvw, mip);
  } else {
    col = b.sample_2d_lod(tex, smp, uv, mip);
  }
  b.ret(col);
}

static void emit_blit_fs_read(Module &mod, TypeId i8p_con, const ParamMeta &pm_pos,
                              const ParamMeta &pm_pc, uint32_t tex_loc, const BlitReadSpec &sp) {
  ParamMeta pm_tex;
  pm_tex.kind = sp.pkind; pm_tex.location = tex_loc; pm_tex.tex_access = 1u;
  pm_tex.type_name = sp.tex_type; pm_tex.arg_name = "src_tex";
  OutputMeta om0;
  om0.kind = OutputKind::RenderTarget; om0.index = 0u;
  om0.type_name = sp.out_type; om0.arg_name = "color";
  TypeId rty  = (sp.elem_kind != 0u) ? mod.ty_i4() : mod.ty_f4();
  TypeId tptr = blit_tex_ptr_type(mod, sp.pkind);
  FuncId fs = mod.add_entry(sp.name, Stage::Fragment, rty,
                            {mod.ty_f4(), tptr, i8p_con},
                            {pm_pos, pm_tex, pm_pc}, {om0});
  Builder b(mod, fs);
  ValueId pos   = b.param(0u), tex = b.param(1u), pc = b.param(2u);
  ValueId uv    = emit_blit_calc_uv(mod, b, pos, pc);
  ValueId mip_u = emit_buf_load(mod, b, pc, 2u, mod.c_i32(24), mod.ty_i32(), 4u);
  ValueId w_dim = emit_buf_load(mod, b, pc, 2u, mod.c_i32(48), mod.ty_i32(), 4u);
  ValueId h_dim = emit_buf_load(mod, b, pc, 2u, mod.c_i32(52), mod.ty_i32(), 4u);
  ValueId ix    = emit_blit_clamp_coord(mod, b, b.extract_elt(uv, 0u), w_dim);
  ValueId iy    = emit_blit_clamp_coord(mod, b, b.extract_elt(uv, 1u), h_dim);
  ValueId coord;
  ValueId slc = mod.c_i32(0);
  if (sp.dim == 2u) {
    ValueId sw    = emit_buf_load(mod, b, pc, 2u, mod.c_i32(20), mod.ty_float(), 4u);
    ValueId d_dim = emit_buf_load(mod, b, pc, 2u, mod.c_i32(56), mod.ty_i32(), 4u);
    ValueId iz    = emit_blit_clamp_coord(mod, b, sw, d_dim);
    coord = b.insert_elt(b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_i3()), ix, 0u), iy, 1u), iz, 2u);
  } else {
    coord = b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_i2()), ix, 0u), iy, 1u);
    if (sp.arrayed) slc = emit_buf_load(mod, b, pc, 2u, mod.c_i32(28), mod.ty_i32(), 4u);
  }
  b.ret(b.read_tex_generic(sp.dim, sp.arrayed, false, sp.elem_kind, 1u, tex, coord, slc, mod.c_i32(0), mip_u));
}

uint32_t util_buf_slot(const bs_smelter_util_cfg_t *cfg, uint32_t idx) {
  if (cfg && idx < 8u && cfg->buf_slots[idx] < BS_ABI_MAX_ARG_BUFS) {
    return (uint32_t)cfg->buf_slots[idx];
  }
  return idx;
}

uint32_t util_tex_slot(const bs_smelter_util_cfg_t *cfg, uint32_t idx) {
  if (cfg && idx < 4u && cfg->tex_slots[idx] < BS_ABI_MAX_ARG_TEXS) {
    return (uint32_t)cfg->tex_slots[idx];
  }
  return idx;
}

uint32_t util_smp_slot(const bs_smelter_util_cfg_t *cfg, uint32_t idx) {
  if (cfg && idx < 4u && cfg->smp_slots[idx] < BS_ABI_MAX_ARG_SMPS) {
    return (uint32_t)cfg->smp_slots[idx];
  }
  return idx;
}

const char *util_entry_name(const bs_smelter_util_cfg_t *cfg, uint32_t idx, const char *def_name) {
  if (cfg && idx < 4u && cfg->entry_names[idx] && cfg->entry_names[idx][0] != '\0') {
    return cfg->entry_names[idx];
  }
  return def_name;
}

bs_mem::Vec<uint8_t> build_blit_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);

  ParamMeta pm_vid;
  pm_vid.kind = ParamKind::VertexId; pm_vid.type_name = "uint"; pm_vid.arg_name = "vid";
  OutputMeta om_pos;
  om_pos.kind = OutputKind::Position; om_pos.type_name = "float4"; om_pos.arg_name = "pos";
  FuncId vs = mod.add_entry("vs_blit", Stage::Vertex, mod.ty_f4(),
                            {mod.ty_i32()}, {pm_vid}, {om_pos});
  {
    Builder b(mod, vs);
    b.ret(emit_fullscreen_tri_pos(mod, b, b.param(0u), mod.c_float(0.0f), false).pos);
  }

  ParamMeta pm_pos;
  pm_pos.kind = ParamKind::Position; pm_pos.type_name = "float4"; pm_pos.arg_name = "pos";
  ParamMeta pm_pc;
  pm_pc.kind = ParamKind::Buffer; pm_pc.location = util_buf_slot(cfg, 0u); pm_pc.addrspace = 2u;
  pm_pc.elem_size = 64u; pm_pc.elem_align = 16u; pm_pc.type_name = "BlitPC"; pm_pc.arg_name = "pc";

  static constexpr BlitSampleSpec kSampleSpecs[3] = {
    { "fs_blit",     ParamKind::Texture2D,      0u, "texture2d<float>"       },
    { "fs_blit_2da", ParamKind::Texture2DArray, 1u, "texture2d_array<float>" },
    { "fs_blit_3d",  ParamKind::Texture3D,      2u, "texture3d<float>"       },
  };
  static constexpr BlitReadSpec kReadSpecs[9] = {
    { "fs_blit_n",     ParamKind::Texture2D,      1u, false, 0u, "texture2d<float, read>",       "float4" },
    { "fs_blit_u",     ParamKind::Texture2D,      1u, false, 1u, "texture2d<uint, read>",        "uint4"  },
    { "fs_blit_i",     ParamKind::Texture2D,      1u, false, 2u, "texture2d<int, read>",         "int4"   },
    { "fs_blit_2da_n", ParamKind::Texture2DArray, 1u, true,  0u, "texture2d_array<float, read>", "float4" },
    { "fs_blit_2da_u", ParamKind::Texture2DArray, 1u, true,  1u, "texture2d_array<uint, read>",  "uint4"  },
    { "fs_blit_2da_i", ParamKind::Texture2DArray, 1u, true,  2u, "texture2d_array<int, read>",   "int4"   },
    { "fs_blit_3d_n",  ParamKind::Texture3D,      2u, false, 0u, "texture3d<float, read>",       "float4" },
    { "fs_blit_3d_u",  ParamKind::Texture3D,      2u, false, 1u, "texture3d<uint, read>",        "uint4"  },
    { "fs_blit_3d_i",  ParamKind::Texture3D,      2u, false, 2u, "texture3d<int, read>",         "int4"   },
  };
  uint32_t tex_loc = util_tex_slot(cfg, 0u), smp_loc = util_smp_slot(cfg, 0u);
  for (const BlitSampleSpec &sp : kSampleSpecs) emit_blit_fs_sample(mod, i8p_con, pm_pos, pm_pc, tex_loc, smp_loc, sp);
  for (const BlitReadSpec &sp : kReadSpecs)     emit_blit_fs_read(mod, i8p_con, pm_pos, pm_pc, tex_loc, sp);
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_clear_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_const = mod.ty_ptr(mod.ty_i8(), 2u);

  ParamMeta vs_pm0;
  vs_pm0.kind = ParamKind::VertexId;
  vs_pm0.type_name = "uint";
  vs_pm0.arg_name = "vid";
  ParamMeta vs_pm1;
  vs_pm1.kind = ParamKind::Buffer;
  vs_pm1.location = util_buf_slot(cfg, 0u);
  vs_pm1.addrspace = 2u;
  vs_pm1.elem_size = 32u;
  vs_pm1.elem_align = 16u;
  vs_pm1.type_name = "ClearPC";
  vs_pm1.arg_name = "pc";
  OutputMeta vs_om0;
  vs_om0.kind = OutputKind::Position;
  vs_om0.type_name = "float4";
  vs_om0.arg_name = "pos";

  FuncId vs = mod.add_entry("vs_clear", Stage::Vertex, mod.ty_f4(),
                            {mod.ty_i32(), i8p_const}, {vs_pm0, vs_pm1}, {vs_om0});
  {
    Builder b(mod, vs);
    ValueId vid = b.param(0u);
    ValueId pc = b.param(1u);
    ValueId depth = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_float(), 4u);
    FsTriOut tri = emit_fullscreen_tri_pos(mod, b, vid, depth, false);
    b.ret(tri.pos);
  }

  OutputMeta fs_om0;
  fs_om0.kind = OutputKind::RenderTarget;
  fs_om0.index = 0u;
  fs_om0.type_name = "float4";
  fs_om0.arg_name = "color";
  FuncId fs = mod.add_entry("fs_clear", Stage::Fragment, mod.ty_f4(),
                            {i8p_const}, {vs_pm1}, {fs_om0});
  {
    Builder b(mod, fs);
    ValueId pc = b.param(0u);
    ValueId rgba = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_f4(), 16u);
    b.ret(rgba);
  }

  TypeId ty_i4 = mod.ty_vec(mod.ty_i32(), 4u);
  OutputMeta fs_om_u = fs_om0;
  fs_om_u.type_name = "uint4";
  FuncId fs_u = mod.add_entry("fs_clear_u32", Stage::Fragment, ty_i4,
                              {i8p_const}, {vs_pm1}, {fs_om_u});
  {
    Builder b(mod, fs_u);
    ValueId pc = b.param(0u);
    ValueId rgba = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), ty_i4, 16u);
    b.ret(rgba);
  }

  OutputMeta fs_om_i = fs_om0;
  fs_om_i.type_name = "int4";
  FuncId fs_i = mod.add_entry("fs_clear_i32", Stage::Fragment, ty_i4,
                              {i8p_const}, {vs_pm1}, {fs_om_i});
  {
    Builder b(mod, fs_i);
    ValueId pc = b.param(0u);
    ValueId rgba = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), ty_i4, 16u);
    b.ret(rgba);
  }

  return emit_metallib(mod);
}

ParamMeta make_buf_pm(uint32_t loc, uint32_t as, bool writable, uint32_t esz, uint32_t eal,
                      const char *tname, const char *aname) {
  ParamMeta pm;
  pm.kind = ParamKind::Buffer;
  pm.location = loc;
  pm.addrspace = as;
  pm.writable = writable;
  pm.elem_size = esz;
  pm.elem_align = eal;
  pm.type_name = tname;
  pm.arg_name = aname;
  return pm;
}

ParamMeta make_gid_pm() {
  ParamMeta pm;
  pm.kind = ParamKind::ThreadPosInGrid;
  pm.type_name = "uint3";
  pm.arg_name = "gid";
  return pm;
}

void emit_byte_cnt_ind_entry(Module &mod, const bs_smelter_util_cfg_t *cfg) {
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_byte_cnt_ind", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_con, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 4u, 4u, "uint", "src"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, true, 4u, 4u, "uint", "dst"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 2u, false, 16u, 16u, "uint4", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();
  ValueId gid = b.extract_elt(b.param(3u), 0u);
  b.cond_br(b.icmp(ICmpPred::Ne, gid, mod.c_i32(0)), exit_bb, work_bb);

  b.set_block(work_bb);
  ValueId src = b.param(0u), dst = b.param(1u), pc = b.param(2u);
  ValueId raw_cnt  = emit_buf_load(mod, b, src, 1u, mod.c_i32(0),  mod.ty_i32(), 4u);
  ValueId coff     = emit_buf_load(mod, b, pc,  2u, mod.c_i32(0),  mod.ty_i32(), 4u);
  ValueId vstride  = emit_buf_load(mod, b, pc,  2u, mod.c_i32(4),  mod.ty_i32(), 4u);
  ValueId inst_cnt = emit_buf_load(mod, b, pc,  2u, mod.c_i32(8),  mod.ty_i32(), 4u);
  ValueId first_in = emit_buf_load(mod, b, pc,  2u, mod.c_i32(12), mod.ty_i32(), 4u);
  ValueId has_b    = b.binop(Op::And, b.icmp(ICmpPred::UGt, raw_cnt, coff),
                             b.icmp(ICmpPred::Ne, vstride, mod.c_i32(0)));
  ValueId diff     = b.select(has_b, b.binop(Op::Sub, raw_cnt, coff), mod.c_i32(0));
  ValueId sdiv     = b.select(b.icmp(ICmpPred::Ne, vstride, mod.c_i32(0)), vstride, mod.c_i32(1));
  ValueId vtx_cnt  = b.select(has_b, b.binop(Op::UDiv, diff, sdiv), mod.c_i32(0));
  emit_buf_store(mod, b, dst, 1u, mod.c_i32(0),  vtx_cnt,      4u);
  emit_buf_store(mod, b, dst, 1u, mod.c_i32(4),  inst_cnt,     4u);
  emit_buf_store(mod, b, dst, 1u, mod.c_i32(8),  mod.c_i32(0), 4u);
  emit_buf_store(mod, b, dst, 1u, mod.c_i32(12), first_in,     4u);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

void emit_u32_copy_zero_entry(Module &mod, const bs_smelter_util_cfg_t *cfg) {
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_u32_copy_zero", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_con, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 4u, 4u, "uint", "src"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, true, 4u, 4u, "uint", "dst"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 2u, false, 16u, 16u, "uint4", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), copy_bb = b.new_block(), wr_bb = b.new_block();
  BlockId dup_bb = b.new_block(), exit_bb = b.new_block();
  ValueId src = b.param(0u), dst = b.param(1u), pc = b.param(2u);
  ValueId gid = b.extract_elt(b.param(3u), 0u);
  ValueId count = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::UGe, gid, count), exit_bb, work_bb);

  b.set_block(work_bb);
  ValueId op      = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0),  mod.ty_i32(), 4u);
  ValueId src_off = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8),  mod.ty_i32(), 4u);
  ValueId dst_off = emit_buf_load(mod, b, pc, 2u, mod.c_i32(12), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::Ne, op, mod.c_i32(0)), copy_bb, wr_bb);

  b.set_block(copy_bb);
  ValueId sbo = b.binop(Op::Shl, b.binop(Op::Add, src_off, gid), mod.c_i32(2));
  ValueId sld = emit_buf_load(mod, b, src, 1u, sbo, mod.ty_i32(), 4u);
  b.br(wr_bb);

  b.set_block(wr_bb);
  ValueId val = b.phi(mod.ty_i32(), {{mod.c_i32(0), work_bb}, {sld, copy_bb}});
  ValueId d_idx = b.binop(Op::Add, dst_off, gid);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Shl, d_idx, mod.c_i32(2)), val, 4u);
  b.cond_br(b.icmp(ICmpPred::Eq, op, mod.c_i32(2)), dup_bb, exit_bb);

  b.set_block(dup_bb);
  ValueId d_idx2 = b.binop(Op::Add, d_idx, mod.c_i32(4));
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Shl, d_idx2, mod.c_i32(2)), val, 4u);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
}

bs_mem::Vec<uint8_t> build_ind_clamp_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p_const = mod.ty_ptr(mod.ty_i8(), 2u);

  ParamMeta pm0;
  pm0.kind = ParamKind::Buffer; pm0.location = util_buf_slot(cfg, 0u); pm0.addrspace = 1u;
  pm0.elem_size = 4u; pm0.elem_align = 4u; pm0.type_name = "uint"; pm0.arg_name = "src";
  ParamMeta pm1;
  pm1.kind = ParamKind::Buffer; pm1.location = util_buf_slot(cfg, 1u); pm1.addrspace = 1u;
  pm1.elem_size = 4u; pm1.elem_align = 4u; pm1.type_name = "uint"; pm1.arg_name = "cnt";
  ParamMeta pm2;
  pm2.kind = ParamKind::Buffer; pm2.location = util_buf_slot(cfg, 2u); pm2.addrspace = 1u; pm2.writable = true;
  pm2.elem_size = 4u; pm2.elem_align = 4u; pm2.type_name = "uint"; pm2.arg_name = "dst";
  ParamMeta pm3;
  pm3.kind = ParamKind::Buffer; pm3.location = util_buf_slot(cfg, 3u); pm3.addrspace = 2u;
  pm3.elem_size = 16u; pm3.elem_align = 16u; pm3.type_name = "uint4"; pm3.arg_name = "pc";
  ParamMeta pm4;
  pm4.kind = ParamKind::ThreadPosInGrid; pm4.type_name = "uint3"; pm4.arg_name = "gid";

  FuncId cs = mod.add_entry("cs_clamp_indirect", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_dev, i8p_const, mod.ty_i3()},
                            {pm0, pm1, pm2, pm3, pm4}, {});
  {
    Builder b(mod, cs);
    BlockId work_bb  = b.new_block();
    BlockId loop_bb  = b.new_block();
    BlockId body_bb  = b.new_block();
    BlockId exit_bb  = b.new_block();

    ValueId src = b.param(0u), cnt = b.param(1u), dst = b.param(2u), pc = b.param(3u);
    ValueId gid = b.extract_elt(b.param(4u), 0u);
    ValueId max_draws = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
    ValueId stride_u  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
    ValueId oob = b.icmp(ICmpPred::UGe, gid, max_draws);
    b.cond_br(oob, exit_bb, work_bb);

    b.set_block(work_bb);
    ValueId raw_cnt = emit_buf_load(mod, b, cnt, 1u, mod.c_i32(0), mod.ty_i32(), 4u);
    ValueId active  = b.select(b.icmp(ICmpPred::ULt, raw_cnt, max_draws), raw_cnt, max_draws);
    ValueId is_act  = b.icmp(ICmpPred::ULt, gid, active);
    ValueId base    = b.binop(Op::Mul, gid, stride_u);
    b.br(loop_bb);

    b.set_block(loop_bb);
    uint32_t phi_idx = (uint32_t)mod.funcs[cs.id].blocks[loop_bb.id].insts.size();
    ValueId k = b.phi(mod.ty_i32(), {});
    ValueId more = b.icmp(ICmpPred::ULt, k, stride_u);
    b.cond_br(more, body_bb, exit_bb);

    b.set_block(body_bb);
    ValueId idx  = b.binop(Op::Add, base, k);
    ValueId boff = b.binop(Op::Shl, idx, mod.c_i32(2));
    ValueId sval = emit_buf_load(mod, b, src, 1u, boff, mod.ty_i32(), 4u);
    ValueId oval = b.select(is_act, sval, mod.c_i32(0));
    emit_buf_store(mod, b, dst, 1u, boff, oval, 4u);
    ValueId knext = b.binop(Op::Add, k, mod.c_i32(1));
    b.br(loop_bb);

    mod.funcs[cs.id].blocks[loop_bb.id].insts[phi_idx].phi_in = {
        {mod.c_i32(0), work_bb},
        {knext, body_bb},
    };

    b.set_block(exit_bb);
    b.ret_void();
  }
  emit_byte_cnt_ind_entry(mod, cfg);
  emit_u32_copy_zero_entry(mod, cfg);
  return emit_metallib(mod);
}

namespace {

OutputMeta make_pos_om(const char *aname = "pos") {
  OutputMeta om;
  om.kind = OutputKind::Position;
  om.type_name = "float4";
  om.arg_name = aname;
  return om;
}

OutputMeta make_rt_om(uint32_t idx, const char *tname, const char *aname = "c") {
  OutputMeta om;
  om.kind = OutputKind::RenderTarget;
  om.index = idx;
  om.type_name = tname;
  om.arg_name = aname;
  return om;
}

void add_noop_mesh_entries(Module &mod, const char *obj_name, const char *mesh_name,
                           const char *fs_name, bool with_payload, bool void_fs) {
  TypeId pay_struct = mod.ty_struct({mod.ty_array(mod.ty_i32(), 4u)}, false);
  TypeId pay_ptr = mod.ty_ptr(pay_struct, 6u);
  ParamMeta pm_pay;
  pm_pay.kind = ParamKind::RayPayload;
  pm_pay.addrspace = 6u;
  pm_pay.elem_size = 16u;
  pm_pay.elem_align = 4u;
  pm_pay.type_name = "_NoopPay";
  pm_pay.arg_name = "p";
  ParamMeta pm_mgp;
  pm_mgp.kind = ParamKind::MeshGridProperties;
  pm_mgp.type_name = "mesh_grid_properties";
  pm_mgp.arg_name = "mgp";
  ParamMeta pm_mesh;
  pm_mesh.kind = ParamKind::MeshObject;
  pm_mesh.type_name = "mesh<_NoopOut, void, 3, 1, triangle>";
  pm_mesh.arg_name = "m";

  if (with_payload) {
    FuncId obj = mod.add_entry(obj_name, Stage::Object, mod.ty_void(),
                               {pay_ptr, mod.ty_mgp_ptr()}, {pm_pay, pm_mgp}, {});
    Builder b(mod, obj);
    ValueId p0 = b.gep(mod.ty_i32(), b.param(0u), {mod.c_i32(0), mod.c_i32(0), mod.c_i32(0)});
    b.store(p0, mod.c_i32(0), 4u);
    b.mesh_set_grid_props(b.param(1u), mod.c_zero(mod.ty_i3()));
    b.ret_void();

    FuncId msh = mod.add_entry(mesh_name, Stage::Mesh, mod.ty_void(),
                               {pay_ptr, mod.ty_mesh_ptr()}, {pm_pay, pm_mesh}, {});
    mod.funcs[msh.id].mesh_max_verts = 3u;
    mod.funcs[msh.id].mesh_max_prims = 1u;
    mod.funcs[msh.id].mesh_topology = 0u;
    mod.funcs[msh.id].mesh_vtx_attrs = {make_pos_om("p")};
    Builder bm(mod, msh);
    bm.mesh_set_prim_count(bm.param(1u), mod.c_i32(0));
    bm.ret_void();
  } else {
    FuncId obj = mod.add_entry(obj_name, Stage::Object, mod.ty_void(),
                               {mod.ty_mgp_ptr()}, {pm_mgp}, {});
    Builder b(mod, obj);
    b.mesh_set_grid_props(b.param(0u), mod.c_zero(mod.ty_i3()));
    b.ret_void();

    FuncId msh = mod.add_entry(mesh_name, Stage::Mesh, mod.ty_void(),
                               {mod.ty_mesh_ptr()}, {pm_mesh}, {});
    mod.funcs[msh.id].mesh_max_verts = 3u;
    mod.funcs[msh.id].mesh_max_prims = 1u;
    mod.funcs[msh.id].mesh_topology = 0u;
    mod.funcs[msh.id].mesh_vtx_attrs = {make_pos_om("p")};
    Builder bm(mod, msh);
    bm.mesh_set_prim_count(bm.param(0u), mod.c_i32(0));
    bm.ret_void();
  }

  if (void_fs) {
    FuncId fs = mod.add_entry(fs_name, Stage::Fragment, mod.ty_void(), {}, {}, {});
    Builder bf(mod, fs);
    bf.ret_void();
  } else {
    FuncId fs = mod.add_entry(fs_name, Stage::Fragment, mod.ty_f4(), {}, {},
                              {make_rt_om(0u, "float4", "color")});
    Builder bf(mod, fs);
    bf.discard_fragment();
    bf.ret(mod.c_zero(mod.ty_f4()));
  }
}

bs_mem::Vec<uint8_t> build_noop_gfx_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  FuncId vs = mod.add_entry(util_entry_name(cfg, 0u, "vs_noop"), Stage::Vertex, mod.ty_f4(), {}, {}, {make_pos_om()});
  { Builder b(mod, vs); b.ret(mod.c_zero(mod.ty_f4())); }
  FuncId fs = mod.add_entry(util_entry_name(cfg, 1u, "fs_noop"), Stage::Fragment, mod.ty_f4(), {}, {},
                            {make_rt_om(0u, "float4", "color")});
  { Builder b(mod, fs); b.discard_fragment(); b.ret(mod.c_zero(mod.ty_f4())); }
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_noop_cs_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  FuncId cs = mod.add_entry(util_entry_name(cfg, 0u, "cs_noop"), Stage::Kernel, mod.ty_void(), {}, {}, {});
  { Builder b(mod, cs); b.ret_void(); }
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_noop_mesh_metallib(const bs_smelter_util_cfg_t *cfg, bool with_payload) {
  Module mod;
  add_noop_mesh_entries(mod,
                        util_entry_name(cfg, 0u, "obj_noop"),
                        util_entry_name(cfg, 1u, "mesh_noop"),
                        util_entry_name(cfg, 2u, "fs_noop"),
                        with_payload, false);
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_standin_gfx_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  FuncId vs = mod.add_entry(util_entry_name(cfg, 0u, "vs_standin"), Stage::Vertex, mod.ty_f4(), {}, {}, {make_pos_om()});
  { Builder b(mod, vs); b.ret(mod.c_f4(0.0f, 0.0f, 0.0f, 1.0f)); }
  FuncId fs = mod.add_entry(util_entry_name(cfg, 1u, "fs_standin"), Stage::Fragment, mod.ty_void(), {}, {}, {});
  { Builder b(mod, fs); b.ret_void(); }
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_standin_mesh_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  add_noop_mesh_entries(mod,
                        util_entry_name(cfg, 0u, "obj_standin"),
                        util_entry_name(cfg, 1u, "mesh_standin"),
                        util_entry_name(cfg, 2u, "fs_standin"),
                        true, true);
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_fill_buf_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_fill_buf", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_con, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, true, 4u, 4u, "uint", "dst"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 2u, false, 16u, 16u, "uint4", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();
  ValueId dst = b.param(0u), pc = b.param(1u), gid = b.extract_elt(b.param(2u), 0u);
  ValueId cnt = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, gid, cnt), work_bb, exit_bb);
  b.set_block(work_bb);
  ValueId val = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Shl, gid, mod.c_i32(2)), val, 4u);
  b.br(exit_bb);
  b.set_block(exit_bb);
  b.ret_void();
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_widen_u8_ib_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_widen_u8_ib", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_con, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 1u, 1u, "uchar", "src"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, true, 1u, 1u, "uchar", "dst"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 2u, false, 16u, 16u, "uint4", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), u8_bb = b.new_block(), u16_bb = b.new_block(), exit_bb = b.new_block();
  ValueId src = b.param(0u), dst = b.param(1u), pc = b.param(2u);
  ValueId gid = b.extract_elt(b.param(3u), 0u);
  ValueId cnt = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::ULt, gid, cnt), work_bb, exit_bb);
  b.set_block(work_bb);
  ValueId mode = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  ValueId off  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::Eq, mode, mod.c_i32(2)), u16_bb, u8_bb);
  b.set_block(u8_bb);
  ValueId v8  = emit_buf_load(mod, b, src, 1u, b.binop(Op::Add, gid, off), mod.ty_i8(), 1u);
  ValueId v16 = b.cast(Op::ZExt, v8, mod.ty_i16());
  ValueId is_ff  = b.icmp(ICmpPred::Eq, v8, mod.c_i8(0xFFu));
  ValueId en_rst = b.icmp(ICmpPred::Ne, mode, mod.c_i32(0));
  ValueId out16  = b.select(b.binop(Op::And, is_ff, en_rst), mod.c_i16(0xFFFFu), v16);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Shl, gid, mod.c_i32(1)), out16, 2u);
  b.br(exit_bb);
  b.set_block(u16_bb);
  ValueId s16 = emit_buf_load(mod, b, src, 1u, b.binop(Op::Add, b.binop(Op::Shl, gid, mod.c_i32(1)), off), mod.ty_i16(), 2u);
  ValueId out32 = b.cast(Op::ZExt, s16, mod.ty_i32());
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Shl, gid, mod.c_i32(2)), out32, 4u);
  b.br(exit_bb);
  b.set_block(exit_bb);
  b.ret_void();
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_drez_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  ParamMeta pm_vid;
  pm_vid.kind = ParamKind::VertexId; pm_vid.type_name = "uint"; pm_vid.arg_name = "vid";
  FuncId vs = mod.add_entry("vs_drez", Stage::Vertex, mod.ty_f4(),
                            {mod.ty_i32()}, {pm_vid}, {make_pos_om()});
  {
    Builder b(mod, vs);
    FsTriOut tri = emit_fullscreen_tri_pos(mod, b, b.param(0u), mod.c_float(0.0f), false);
    b.ret(tri.pos);
  }
  ParamMeta pm_pos;
  pm_pos.kind = ParamKind::Position; pm_pos.type_name = "float4"; pm_pos.arg_name = "pos";
  ParamMeta pm_tex;
  pm_tex.kind = ParamKind::Texture2DMS; pm_tex.location = util_tex_slot(cfg, 0u); pm_tex.tex_access = 1u;
  pm_tex.type_name = "depth2d_ms<float, read>"; pm_tex.arg_name = "src_tex";
  OutputMeta om_d;
  om_d.kind = OutputKind::DepthAny; om_d.type_name = "float"; om_d.arg_name = "d";
  TypeId ret_ty = mod.ty_struct({mod.ty_float()}, true);
  FuncId fs = mod.add_entry("fs_drez", Stage::Fragment, ret_ty,
                            {mod.ty_f4(), mod.ty_depth2d_ms_ptr()}, {pm_pos, pm_tex}, {om_d});
  {
    Builder b(mod, fs);
    ValueId pos = b.param(0u), tex = b.param(1u);
    ValueId xy_f2 = b.shuffle(pos, mod.c_poison(mod.ty_f4()), {0u, 1u});
    FuncId cvt = mod.declare_func("air.convert.u.v2i32.f.v2f32", mod.ty_i2(), {mod.ty_f2()});
    ValueId xy_u2 = b.call(cvt, {xy_f2}, false);
    FuncId gsmp = mod.declare_func("air.get_read_sampler", mod.ty_sampler_ptr(), {});
    ValueId smp = b.call(gsmp, {}, false);
    TypeId rd_ret = mod.ty_struct({mod.ty_float(), mod.ty_i8()}, false);
    FuncId rfn = mod.declare_func("air.read_depth_2d_ms.f32", rd_ret,
                                  {mod.ty_depth2d_ms_ptr(), mod.ty_sampler_ptr(),
                                   mod.ty_i32(), mod.ty_i2(), mod.ty_i32(), mod.ty_i32()});
    ValueId res = b.call(rfn, {tex, smp, mod.c_i32(1), xy_u2, mod.c_i32(0), mod.c_i32(1)}, false);
    ValueId d = b.extract_val(res, 0u);
    b.ret(b.insert_val(mod.c_undef(ret_ty), d, 0u));
  }
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_irez_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  ParamMeta pm_vid;
  pm_vid.kind = ParamKind::VertexId; pm_vid.type_name = "uint"; pm_vid.arg_name = "vid";
  FuncId vs = mod.add_entry("vs_irez", Stage::Vertex, mod.ty_f4(),
                            {mod.ty_i32()}, {pm_vid}, {make_pos_om()});
  {
    Builder b(mod, vs);
    b.ret(emit_fullscreen_tri_pos(mod, b, b.param(0u), mod.c_float(0.0f), false).pos);
  }
  struct IRezSpec {
    const char *name;
    bool        arrayed;
    uint32_t    elem_kind; /* 1=uint, 2=sint */
    const char *tex_type;
    const char *out_type;
  };
  static constexpr IRezSpec kSpecs[4] = {
    { "fs_irez_u",  false, 1u, "texture2d_ms<uint, read>",       "uint4" },
    { "fs_irez_i",  false, 2u, "texture2d_ms<int, read>",        "int4"  },
    { "fs_irez_ua", true,  1u, "texture2d_ms_array<uint, read>", "uint4" },
    { "fs_irez_ia", true,  2u, "texture2d_ms_array<int, read>",  "int4"  },
  };
  ParamMeta pm_pos;
  pm_pos.kind = ParamKind::Position; pm_pos.type_name = "float4"; pm_pos.arg_name = "pos";
  ParamMeta pm_pc = make_buf_pm(util_buf_slot(cfg, 0u), 2u, false, 16u, 4u, "IRezPC", "pc");
  for (const IRezSpec &sp : kSpecs) {
    ParamMeta pm_tex;
    pm_tex.kind = sp.arrayed ? ParamKind::Texture2DMSArray : ParamKind::Texture2DMS;
    pm_tex.location = util_tex_slot(cfg, 0u); pm_tex.tex_access = 1u;
    pm_tex.type_name = sp.tex_type; pm_tex.arg_name = "src_tex";
    TypeId tptr = sp.arrayed ? mod.ty_tex2d_ms_array_ptr() : mod.ty_tex2d_ms_ptr();
    FuncId fs = mod.add_entry(sp.name, Stage::Fragment, mod.ty_i4(),
                              {mod.ty_f4(), tptr, i8p_con}, {pm_pos, pm_tex, pm_pc},
                              {make_rt_om(0u, sp.out_type)});
    Builder b(mod, fs);
    ValueId pos = b.param(0u), tex = b.param(1u), pc = b.param(2u);
    ValueId xy_f2 = b.shuffle(pos, mod.c_poison(mod.ty_f4()), {0u, 1u});
    FuncId cvt = mod.declare_func("air.convert.u.v2i32.f.v2f32", mod.ty_i2(), {mod.ty_f2()});
    ValueId xy_u2 = b.call(cvt, {xy_f2}, false);
    ValueId ox = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
    ValueId oy = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8), mod.ty_i32(), 4u);
    ValueId off = b.insert_elt(b.insert_elt(mod.c_undef(mod.ty_i2()), ox, 0u), oy, 1u);
    ValueId coord = b.binop(Op::Add, xy_u2, off);
    ValueId slc = sp.arrayed ? emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u) : mod.c_i32(0);
    ValueId val = b.read_tex_generic(1u, sp.arrayed, true, sp.elem_kind, 1u,
                                     tex, coord, slc, mod.c_i32(0), mod.c_i32(0));
    b.ret(val);
  }
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_clear_mrt_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  ParamMeta pm_vid; pm_vid.kind = ParamKind::VertexId; pm_vid.type_name = "uint"; pm_vid.arg_name = "vid";
  ParamMeta pm_iid; pm_iid.kind = ParamKind::InstanceId; pm_iid.type_name = "uint"; pm_iid.arg_name = "iid";
  ParamMeta pm_pc = make_buf_pm(util_buf_slot(cfg, 0u), 2u, false, 32u, 16u, "ClearPC", "pc");

  FuncId vs = mod.add_entry("vs_clear", Stage::Vertex, mod.ty_f4(),
                            {mod.ty_i32(), i8p_con}, {pm_vid, pm_pc}, {make_pos_om()});
  {
    Builder b(mod, vs);
    ValueId depth = emit_buf_load(mod, b, b.param(1u), 2u, mod.c_i32(16), mod.ty_float(), 4u);
    b.ret(emit_fullscreen_tri_pos(mod, b, b.param(0u), depth, false).pos);
  }

  TypeId lay_ret = mod.ty_struct({mod.ty_f4(), mod.ty_i32()}, true);
  OutputMeta om_lay;
  om_lay.kind = OutputKind::RenderTargetArrayIndex; om_lay.type_name = "uint"; om_lay.arg_name = "layer";
  FuncId vsl = mod.add_entry("vs_clear_layered", Stage::Vertex, lay_ret,
                             {mod.ty_i32(), mod.ty_i32(), i8p_con},
                             {pm_vid, pm_iid, pm_pc}, {make_pos_om(), om_lay});
  {
    Builder b(mod, vsl);
    ValueId depth = emit_buf_load(mod, b, b.param(2u), 2u, mod.c_i32(16), mod.ty_float(), 4u);
    ValueId blay  = emit_buf_load(mod, b, b.param(2u), 2u, mod.c_i32(20), mod.ty_i32(), 4u);
    ValueId pos   = emit_fullscreen_tri_pos(mod, b, b.param(0u), depth, false).pos;
    ValueId lay   = b.binop(Op::Add, blay, b.param(1u));
    ValueId out   = b.insert_val(mod.c_undef(lay_ret), pos, 0u);
    out = b.insert_val(out, lay, 1u);
    b.ret(out);
  }

  const char *fnames[8] = {"fs_c0f", "fs_c1f", "fs_c2f", "fs_c3f", "fs_c4f", "fs_c5f", "fs_c6f", "fs_c7f"};
  const char *unames[8] = {"fs_c0u", "fs_c1u", "fs_c2u", "fs_c3u", "fs_c4u", "fs_c5u", "fs_c6u", "fs_c7u"};
  const char *inames[8] = {"fs_c0i", "fs_c1i", "fs_c2i", "fs_c3i", "fs_c4i", "fs_c5i", "fs_c6i", "fs_c7i"};
  for (uint32_t c = 0u; c < 8u; c++) {
    FuncId ff = mod.add_entry(fnames[c], Stage::Fragment, mod.ty_f4(),
                              {i8p_con}, {pm_pc}, {make_rt_om(c, "float4")});
    { Builder b(mod, ff); b.ret(emit_buf_load(mod, b, b.param(0u), 2u, mod.c_i32(0), mod.ty_f4(), 16u)); }
    FuncId fu = mod.add_entry(unames[c], Stage::Fragment, mod.ty_i4(),
                              {i8p_con}, {pm_pc}, {make_rt_om(c, "uint4")});
    { Builder b(mod, fu); b.ret(emit_buf_load(mod, b, b.param(0u), 2u, mod.c_i32(0), mod.ty_i4(), 16u)); }
    FuncId fi = mod.add_entry(inames[c], Stage::Fragment, mod.ty_i4(),
                              {i8p_con}, {pm_pc}, {make_rt_om(c, "int4")});
    { Builder b(mod, fi); b.ret(emit_buf_load(mod, b, b.param(0u), 2u, mod.c_i32(0), mod.ty_i4(), 16u)); }
  }
  return emit_metallib(mod);
}

static ValueId emit_tess_ind_active_count(Module &mod, Builder &b, ValueId cnt,
                                          ValueId pcx, ValueId pcw) {
  ValueId act_al = b.alloca_entry(mod.ty_i32(), 4u);
  b.store(act_al, pcx, 4u);
  BlockId cnt_bb = b.new_block(), done_bb = b.new_block();
  ValueId use_cnt = b.icmp(ICmpPred::Ne, b.binop(Op::And, pcw, mod.c_i32(4)), mod.c_i32(0));
  b.cond_br(use_cnt, cnt_bb, done_bb);
  b.set_block(cnt_bb);
  ValueId raw_cnt = emit_buf_load(mod, b, cnt, 1u, mod.c_i32(0), mod.ty_i32(), 4u);
  ValueId min_cnt = b.select(b.icmp(ICmpPred::ULt, raw_cnt, pcx), raw_cnt, pcx);
  b.store(act_al, min_cnt, 4u);
  b.br(done_bb);
  b.set_block(done_bb);
  return b.load(act_al, 4u);
}

static ValueId emit_tess_ind_prim_count(Module &mod, Builder &b, ValueId vc_ic, ValueId cp, ValueId topo) {
  ValueId list_p = b.binop(Op::UDiv, vc_ic, cp);
  auto sub_sat = [&](int32_t k) {
    return b.select(b.icmp(ICmpPred::UGe, vc_ic, mod.c_i32(k)), b.binop(Op::Sub, vc_ic, mod.c_i32(k - 1)), mod.c_i32(0));
  };
  ValueId tsa = b.select(b.icmp(ICmpPred::UGe, vc_ic, mod.c_i32(6)),
                         b.binop(Op::LShr, b.binop(Op::Sub, vc_ic, mod.c_i32(4)), mod.c_i32(1)), mod.c_i32(0));
  ValueId p = b.select(b.icmp(ICmpPred::Eq, topo, mod.c_i32(2)), sub_sat(2), list_p);
  p = b.select(b.binop(Op::Or, b.icmp(ICmpPred::Eq, topo, mod.c_i32(4)), b.icmp(ICmpPred::Eq, topo, mod.c_i32(5))), sub_sat(3), p);
  p = b.select(b.icmp(ICmpPred::Eq, topo, mod.c_i32(7)), sub_sat(4), p);
  return b.select(b.icmp(ICmpPred::Eq, topo, mod.c_i32(9)), tsa, p);
}

bs_mem::Vec<uint8_t> build_tess_ind_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u), i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_conv_tess_indirect", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_dev, i8p_con, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 4u, 4u, "uint", "src"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, false, 4u, 4u, "uint", "cnt"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, true, 4u, 4u, "uint", "dst"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 2u, false, 32u, 16u, "uint4", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();
  ValueId src = b.param(0u), cnt = b.param(1u), dst = b.param(2u), pc = b.param(3u);
  ValueId gid = b.extract_elt(b.param(4u), 0u);
  auto ld_pc = [&](int32_t k) { return emit_buf_load(mod, b, pc, 2u, mod.c_i32(k * 4), mod.ty_i32(), 4u); };
  ValueId pcx = ld_pc(0);
  b.cond_br(b.icmp(ICmpPred::UGe, gid, pcx), exit_bb, work_bb);

  b.set_block(work_bb);
  ValueId pcy = ld_pc(1), pcz = ld_pc(2), pcw = ld_pc(3);
  ValueId active = emit_tess_ind_active_count(mod, b, cnt, pcx, pcw);
  BlockId zero_bb = b.new_block(), act_bb = b.new_block();
  BlockId idx_bb = b.new_block(), nonidx_bb = b.new_block();
  ValueId db = b.binop(Op::Shl, gid, mod.c_i32(4)); /* 16 u32s = 64B stride */
  auto st_dst = [&](int32_t k, ValueId v) {
    ValueId off = b.binop(Op::Shl, b.binop(Op::Add, db, mod.c_i32(k)), mod.c_i32(2));
    emit_buf_store(mod, b, dst, 1u, off, v, 4u);
  };
  b.cond_br(b.icmp(ICmpPred::UGe, gid, active), zero_bb, act_bb);

  b.set_block(zero_bb);
  for (int32_t k = 0; k < 16; k++) st_dst(k, mod.c_i32(0));
  b.br(exit_bb);

  b.set_block(act_bb);
  ValueId sb = b.binop(Op::Mul, gid, pcy);
  auto ld_src = [&](int32_t k) {
    ValueId off = b.binop(Op::Shl, b.binop(Op::Add, sb, mod.c_i32(k)), mod.c_i32(2));
    return emit_buf_load(mod, b, src, 1u, off, mod.ty_i32(), 4u);
  };
  ValueId cp = b.select(b.icmp(ICmpPred::UGt, pcz, mod.c_i32(1)), pcz, mod.c_i32(1));
  ValueId topo = b.binop(Op::And, b.binop(Op::LShr, pcw, mod.c_i32(4)), mod.c_i32(15));
  ValueId vc_ic = ld_src(0), inst = ld_src(1);
  ValueId patches = emit_tess_ind_prim_count(mod, b, vc_ic, cp, topo);
  ValueId has_p = b.icmp(ICmpPred::UGt, patches, mod.c_i32(0));
  ValueId has_i = b.icmp(ICmpPred::UGt, inst, mod.c_i32(0));
  ValueId obj_z = b.binop(Op::Add, b.binop(Op::And, b.binop(Op::LShr, pcw, mod.c_i32(8)), mod.c_i32(63)), mod.c_i32(1));
  st_dst(0, b.select(has_i, patches, mod.c_i32(0)));
  st_dst(1, b.select(has_p, inst, mod.c_i32(0)));
  st_dst(2, b.select(b.binop(Op::And, has_p, has_i), obj_z, mod.c_i32(0)));
  st_dst(3, mod.c_i32(0));
  ValueId db_bits = ld_pc(4);
  st_dst(12, db_bits); st_dst(13, ld_pc(5)); st_dst(14, ld_pc(6)); st_dst(15, ld_pc(7));
  ValueId is_idx = b.icmp(ICmpPred::Ne, b.binop(Op::And, pcw, mod.c_i32(1)), mod.c_i32(0));
  ValueId is_u32 = b.binop(Op::And, b.binop(Op::LShr, pcw, mod.c_i32(1)), mod.c_i32(1));
  ValueId db_flg = b.select(b.icmp(ICmpPred::Ne, db_bits, mod.c_i32(0)), mod.c_i32(2), mod.c_i32(0));
  ValueId flg3   = b.binop(Op::Or, b.binop(Op::And, b.binop(Op::LShr, pcw, mod.c_i32(3)), mod.c_i32(1)),
                           b.binop(Op::Or, b.binop(Op::Shl, topo, mod.c_i32(4)), b.binop(Op::Shl, patches, mod.c_i32(8))));
  ValueId s2 = ld_src(2), s3 = ld_src(3);
  b.cond_br(is_idx, idx_bb, nonidx_bb);

  b.set_block(idx_bb);
  st_dst(4, mod.c_i32(0)); st_dst(5, ld_src(4)); st_dst(6, s3); st_dst(7, cp);
  st_dst(8, b.binop(Op::Or, mod.c_i32(1), db_flg)); st_dst(9, is_u32); st_dst(10, s2); st_dst(11, flg3);
  b.br(exit_bb);

  b.set_block(nonidx_bb);
  st_dst(4, s2); st_dst(5, s3); st_dst(6, mod.c_i32(0)); st_dst(7, cp);
  st_dst(8, db_flg); st_dst(9, mod.c_i32(0)); st_dst(10, mod.c_i32(0)); st_dst(11, flg3);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
  return emit_metallib(mod);
}

ValueId emit_qcopy_avail_bit(Module &mod, Builder &b, ValueId gid, ValueId avail_lo, ValueId avail_hi) {
  ValueId lt32   = b.icmp(ICmpPred::ULt, gid, mod.c_i32(32));
  ValueId lt64   = b.icmp(ICmpPred::ULt, gid, mod.c_i32(64));
  ValueId sh     = b.binop(Op::And, gid, mod.c_i32(31));
  ValueId av_w   = b.select(lt32, avail_lo, avail_hi);
  ValueId av_raw = b.binop(Op::And, b.binop(Op::LShr, av_w, sh), mod.c_i32(1));
  return b.select(lt64, av_raw, mod.c_i32(0));
}

void emit_qcopy_store_u64(Module &mod, Builder &b, ValueId dst, ValueId base_u32,
                          ValueId val64, ValueId is64) {
  BlockId hi_bb = b.new_block(), done_bb = b.new_block();
  ValueId vlo = b.cast(Op::Trunc, val64, mod.ty_i32());
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Shl, base_u32, mod.c_i32(2)), vlo, 4u);
  b.cond_br(is64, hi_bb, done_bb);
  b.set_block(hi_bb);
  ValueId vhi = b.cast(Op::Trunc, b.binop(Op::LShr, val64, mod.c_i64(32)), mod.ty_i32());
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Shl, b.binop(Op::Add, base_u32, mod.c_i32(1)), mod.c_i32(2)), vhi, 4u);
  b.br(done_bb);
  b.set_block(done_bb);
}

void emit_qcopy_elem(Module &mod, Builder &b, ValueId src, ValueId dst, ValueId sidx,
                     ValueId dst_u32, ValueId has_av, ValueId is64) {
  BlockId from_bb = b.current_block(), ld_bb = b.new_block(), st_bb = b.new_block();
  b.cond_br(has_av, ld_bb, st_bb);
  b.set_block(ld_bb);
  ValueId vld = emit_buf_load(mod, b, src, 1u, b.binop(Op::Shl, sidx, mod.c_i32(3)), mod.ty_i64(), 8u);
  b.br(st_bb);
  b.set_block(st_bb);
  ValueId val64 = b.phi(mod.ty_i64(), {{vld, ld_bb}, {mod.c_i64(0), from_bb}});
  emit_qcopy_store_u64(mod, b, dst, dst_u32, val64, is64);
}

bs_mem::Vec<uint8_t> build_query_copy_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_query_copy", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_con, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 8u, 8u, "ulong", "src_vis"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, true, 4u, 4u, "uint", "dst_u32"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 2u, false, 32u, 4u, "QCopyPC", "pc"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), wr_val_bb = b.new_block(), wr_v1_bb = b.new_block();
  BlockId chk_av_bb = b.new_block(), wr_av_bb = b.new_block(), exit_bb = b.new_block();

  ValueId src = b.param(0u), dst = b.param(1u), pc = b.param(2u);
  ValueId gid = b.extract_elt(b.param(3u), 0u);
  ValueId count = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::UGe, gid, count), exit_bb, work_bb);

  b.set_block(work_bb);
  ValueId vis_base = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0),  mod.ty_i32(), 4u);
  ValueId dst_off  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8),  mod.ty_i32(), 4u);
  ValueId stride_u = emit_buf_load(mod, b, pc, 2u, mod.c_i32(12), mod.ty_i32(), 4u);
  ValueId flags    = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_i32(), 4u);
  ValueId avail_lo = emit_buf_load(mod, b, pc, 2u, mod.c_i32(20), mod.ty_i32(), 4u);
  ValueId avail_hi = emit_buf_load(mod, b, pc, 2u, mod.c_i32(24), mod.ty_i32(), 4u);
  ValueId raw_vcnt = emit_buf_load(mod, b, pc, 2u, mod.c_i32(28), mod.ty_i32(), 4u);

  ValueId is64   = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(1)), mod.c_i32(0));
  ValueId with_a = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(4)), mod.c_i32(0));
  ValueId part   = b.icmp(ICmpPred::Ne, b.binop(Op::And, flags, mod.c_i32(8)), mod.c_i32(0));
  ValueId is_v2  = b.icmp(ICmpPred::Eq, raw_vcnt, mod.c_i32(2));
  ValueId vcnt   = b.select(is_v2, mod.c_i32(2), mod.c_i32(1));
  ValueId av     = emit_qcopy_avail_bit(mod, b, gid, avail_lo, avail_hi);
  ValueId has_av = b.icmp(ICmpPred::Ne, av, mod.c_i32(0));

  ValueId elem_u = b.select(is64, mod.c_i32(2), mod.c_i32(1));
  ValueId n_out  = b.binop(Op::Add, vcnt, b.select(with_a, mod.c_i32(1), mod.c_i32(0)));
  ValueId step_u = b.select(b.icmp(ICmpPred::Ne, stride_u, mod.c_i32(0)), stride_u, b.binop(Op::Mul, elem_u, n_out));
  ValueId off    = b.binop(Op::Add, dst_off, b.binop(Op::Mul, gid, step_u));
  ValueId sbase  = b.binop(Op::Mul, b.binop(Op::Add, vis_base, gid), vcnt);
  b.cond_br(b.binop(Op::Or, has_av, part), wr_val_bb, chk_av_bb);

  b.set_block(wr_val_bb);
  emit_qcopy_elem(mod, b, src, dst, sbase, off, has_av, is64);
  b.cond_br(is_v2, wr_v1_bb, chk_av_bb);

  b.set_block(wr_v1_bb);
  emit_qcopy_elem(mod, b, src, dst, b.binop(Op::Add, sbase, mod.c_i32(1)), b.binop(Op::Add, off, elem_u), has_av, is64);
  b.br(chk_av_bb);

  b.set_block(chk_av_bb);
  b.cond_br(with_a, wr_av_bb, exit_bb);

  b.set_block(wr_av_bb);
  ValueId av_off = b.binop(Op::Add, off, b.binop(Op::Mul, vcnt, elem_u));
  emit_qcopy_store_u64(mod, b, dst, av_off, b.cast(Op::ZExt, av, mod.ty_i64()), is64);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
  return emit_metallib(mod);
}

struct RtInstSrcPtr {
  ValueId ok;
  ValueId ptr;
};

RtInstSrcPtr emit_rt_inst_resolve_src(Module &mod, Builder &b, const bs_smelter_util_cfg_t *cfg,
                                      ValueId src, ValueId bda_tbl,
                                      ValueId gid64, ValueId is_ptr_arr) {
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u);
  BlockId dir_bb = b.new_block(), ind_bb = b.new_block(), dn_bb = b.new_block();
  b.cond_br(b.icmp(ICmpPred::Ne, is_ptr_arr, mod.c_i32(0)), ind_bb, dir_bb);

  b.set_block(dir_bb);
  ValueId dir_ptr = b.gep(mod.ty_i8(), src, {b.binop(Op::Shl, gid64, mod.c_i64(6))});
  b.br(dn_bb);

  b.set_block(ind_bb);
  uint32_t va_max = (cfg && cfg->bda_max_slots > 0u) ? cfg->bda_max_slots : 0u;
  if (va_max == 0u) {
    ValueId null_p = b.cast(Op::IntToPtr, mod.c_i64(0), i8p_dev);
    b.br(dn_bb);
    b.set_block(dn_bb);
    ValueId ok_v  = b.phi(mod.ty_i1(), {{mod.c_i1(true), dir_bb}, {mod.c_i1(false), ind_bb}});
    ValueId ptr_v = b.phi(i8p_dev,     {{dir_ptr, dir_bb},        {null_p, ind_bb}});
    return { ok_v, ptr_v };
  }
  uint64_t va_base  = cfg->bda_va_base;
  uint32_t va_shift = cfg->bda_slot_shift;
  uint64_t va_mask  = cfg->bda_off_mask;
  ValueId va     = emit_buf_load(mod, b, src, 1u, b.binop(Op::Shl, gid64, mod.c_i64(3)), mod.ty_i64(), 8u);
  ValueId bbase  = mod.c_i64((int64_t)va_base);
  ValueId rel    = b.binop(Op::Sub, va, bbase);
  ValueId bslot  = b.binop(Op::LShr, rel, mod.c_i64((int64_t)va_shift));
  ValueId in_bda = b.binop(Op::And, b.icmp(ICmpPred::UGe, va, bbase),
                   b.binop(Op::And, b.icmp(ICmpPred::UGt, bslot, mod.c_i64(0)),
                                    b.icmp(ICmpPred::ULt, bslot, mod.c_i64((int64_t)va_max))));
  ValueId sslot  = b.select(in_bda, bslot, mod.c_i64(0));
  ValueId gbase  = emit_buf_load(mod, b, bda_tbl, 1u, b.binop(Op::Shl, sslot, mod.c_i64(3)), mod.ty_i64(), 8u);
  ValueId ind_ok = b.binop(Op::And, in_bda, b.icmp(ICmpPred::Ne, gbase, mod.c_i64(0)));
  ValueId gaddr  = b.binop(Op::Add, gbase, b.binop(Op::And, rel, mod.c_i64((int64_t)va_mask)));
  ValueId ind_p  = b.cast(Op::IntToPtr, gaddr, i8p_dev);
  b.br(dn_bb);

  b.set_block(dn_bb);
  ValueId ok_v  = b.phi(mod.ty_i1(), {{mod.c_i1(true), dir_bb}, {ind_ok, ind_bb}});
  ValueId ptr_v = b.phi(i8p_dev,     {{dir_ptr, dir_bb},        {ind_p, ind_bb}});
  return { ok_v, ptr_v };
}

/* Packs 24-bit custom_idx + 24-bit sbt_off into Metal 32-bit userID (bit 31=0 inline 7-bit SBT,
 * bit 31=1 index into persistent 64-bit inst_meta table storing custom_idx | (sbt_off << 24)). */
ValueId emit_rt_inst_pack_uid(Module &mod, Builder &b, ValueId inst_meta, ValueId meta_base,
                              ValueId gid, ValueId cust_id, ValueId ift_off) {
  ValueId uid_fast = b.binop(Op::Or, cust_id,
                             b.binop(Op::Shl, b.binop(Op::And, ift_off, mod.c_i32(0x7F)), mod.c_i32(24)));
  ValueId big_sbt  = b.icmp(ICmpPred::UGe, ift_off, mod.c_i32(0x80));
  ValueId meta_idx = b.binop(Op::And, b.binop(Op::Add, meta_base, gid), mod.c_i32(0x7FFFFFFF));
  ValueId uid_tag  = b.binop(Op::Or, meta_idx, mod.c_i32(int32_t(0x80000000u)));
  BlockId wr_bb = b.new_block(), dn_bb = b.new_block();
  b.cond_br(big_sbt, wr_bb, dn_bb);

  b.set_block(wr_bb);
  ValueId ent64 = b.binop(Op::Or, b.cast(Op::ZExt, cust_id, mod.ty_i64()),
                          b.binop(Op::Shl, b.cast(Op::ZExt, ift_off, mod.ty_i64()), mod.c_i64(24)));
  ValueId moff  = b.binop(Op::Shl, b.cast(Op::ZExt, meta_idx, mod.ty_i64()), mod.c_i64(3));
  emit_buf_store(mod, b, inst_meta, 1u, moff, ent64, 8u);
  b.br(dn_bb);

  b.set_block(dn_bb);
  return b.select(big_sbt, uid_tag, uid_fast);
}

bs_mem::Vec<uint8_t> build_rt_inst_xform_metallib(const bs_smelter_util_cfg_t *cfg) {
  Module mod;
  TypeId i8p_dev = mod.ty_ptr(mod.ty_i8(), 1u);
  TypeId i8p_con = mod.ty_ptr(mod.ty_i8(), 2u);
  FuncId cs = mod.add_entry("cs_rt_inst_xform", Stage::Kernel, mod.ty_void(),
                            {i8p_dev, i8p_dev, i8p_dev, i8p_con, i8p_dev, i8p_dev, mod.ty_i3()},
                            {make_buf_pm(util_buf_slot(cfg, 0u), 1u, false, 4u, 4u, "uint", "src_inst"),
                             make_buf_pm(util_buf_slot(cfg, 1u), 1u, false, 8u, 8u, "ulong", "as_gpu_map"),
                             make_buf_pm(util_buf_slot(cfg, 2u), 1u, true, 4u, 4u, "uint", "dst_mtl_inst"),
                             make_buf_pm(util_buf_slot(cfg, 3u), 2u, false, 24u, 4u, "RtInstPC", "pc"),
                             make_buf_pm(util_buf_slot(cfg, 4u), 1u, false, 8u, 8u, "ulong", "bda_table"),
                             make_buf_pm(util_buf_slot(cfg, 5u), 1u, true, 8u, 8u, "ulong", "inst_meta"),
                             make_gid_pm()}, {});
  Builder b(mod, cs);
  BlockId work_bb = b.new_block(), exit_bb = b.new_block();

  ValueId src = b.param(0u), as_map = b.param(1u), dst = b.param(2u);
  ValueId pc = b.param(3u), bda_tbl = b.param(4u), inst_meta = b.param(5u);
  ValueId gid = b.extract_elt(b.param(6u), 0u);
  ValueId count = emit_buf_load(mod, b, pc, 2u, mod.c_i32(0), mod.ty_i32(), 4u);
  b.cond_br(b.icmp(ICmpPred::UGe, gid, count), exit_bb, work_bb);

  b.set_block(work_bb);
  ValueId max_slots  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(4),  mod.ty_i32(), 4u);
  ValueId as_base    = emit_buf_load(mod, b, pc, 2u, mod.c_i32(8),  mod.ty_i64(), 8u);
  ValueId is_ptr_arr = emit_buf_load(mod, b, pc, 2u, mod.c_i32(16), mod.ty_i32(), 4u);
  ValueId meta_base  = emit_buf_load(mod, b, pc, 2u, mod.c_i32(20), mod.ty_i32(), 4u);
  ValueId gid64      = b.cast(Op::ZExt, gid, mod.ty_i64());
  ValueId doff       = b.binop(Op::Mul, gid64, mod.c_i64(72));
  RtInstSrcPtr sp    = emit_rt_inst_resolve_src(mod, b, cfg, src, bda_tbl, gid64, is_ptr_arr);
  BlockId copy_bb = b.new_block(), zero_bb = b.new_block();
  b.cond_br(sp.ok, copy_bb, zero_bb);

  b.set_block(zero_bb);
  for (uint32_t w = 0u; w < 18u; w++) {
    emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, doff, mod.c_i64((int64_t)(w * 4u))), mod.c_i32(0), 4u);
  }
  b.br(exit_bb);

  b.set_block(copy_bb);
  /* Transpose row-major 3x4 (48B) -> Metal column-major MTLPackedFloat4x3 (48B) */
  for (uint32_t col = 0u; col < 4u; col++) {
    for (uint32_t row = 0u; row < 3u; row++) {
      ValueId dv = b.binop(Op::Add, doff, mod.c_i64((int64_t)((col * 3u + row) * 4u)));
      ValueId v  = emit_buf_load(mod, b, sp.ptr, 1u, mod.c_i32((int32_t)((row * 4u + col) * 4u)), mod.ty_i32(), 4u);
      emit_buf_store(mod, b, dst, 1u, dv, v, 4u);
    }
  }
  ValueId id_mask = emit_buf_load(mod, b, sp.ptr, 1u, mod.c_i32(48), mod.ty_i32(), 4u);
  ValueId sbt_fl  = emit_buf_load(mod, b, sp.ptr, 1u, mod.c_i32(52), mod.ty_i32(), 4u);
  ValueId as_ref  = emit_buf_load(mod, b, sp.ptr, 1u, mod.c_i32(56), mod.ty_i64(), 8u);

  ValueId ge_base = b.icmp(ICmpPred::UGe, as_ref, as_base);
  ValueId diff    = b.binop(Op::Sub, as_ref, as_base);
  ValueId in_rng  = b.binop(Op::And, ge_base, b.icmp(ICmpPred::ULt, diff, b.cast(Op::ZExt, max_slots, mod.ty_i64())));
  ValueId slot64  = b.select(in_rng, diff, mod.c_i64(0));
  ValueId map_id  = emit_buf_load(mod, b, as_map, 1u, b.binop(Op::Shl, slot64, mod.c_i64(3)), mod.ty_i64(), 8u);
  ValueId gpu_id  = b.select(in_rng, map_id, as_ref);
  ValueId active  = b.icmp(ICmpPred::Ne, gpu_id, mod.c_i64(0));

  ValueId opts    = b.binop(Op::And, b.binop(Op::LShr, sbt_fl, mod.c_i32(24)), mod.c_i32(0x0F));
  ValueId mask    = b.select(active, b.binop(Op::And, b.binop(Op::LShr, id_mask, mod.c_i32(24)), mod.c_i32(0xFF)), mod.c_i32(0));
  ValueId cust_id = b.binop(Op::And, id_mask, mod.c_i32(0x00FFFFFF));
  ValueId ift_off = b.binop(Op::And, sbt_fl, mod.c_i32(0x00FFFFFF));
  ValueId uid     = emit_rt_inst_pack_uid(mod, b, inst_meta, meta_base, gid, cust_id, ift_off);
  ValueId aid     = b.select(active, gpu_id, mod.c_i64(0));

  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, doff, mod.c_i64(48)), opts,    4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, doff, mod.c_i64(52)), mask,    4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, doff, mod.c_i64(56)), ift_off, 4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, doff, mod.c_i64(60)), uid,     4u);
  emit_buf_store(mod, b, dst, 1u, b.binop(Op::Add, doff, mod.c_i64(64)), aid,     8u);
  b.br(exit_bb);

  b.set_block(exit_bb);
  b.ret_void();
  return emit_metallib(mod);
}

bs_mem::Vec<uint8_t> build_noop_mesh_tri_metallib(const bs_smelter_util_cfg_t *cfg) { return build_noop_mesh_metallib(cfg, false); }
bs_mem::Vec<uint8_t> build_noop_mesh_pts_metallib(const bs_smelter_util_cfg_t *cfg) { return build_noop_mesh_metallib(cfg, true); }

using UtilBuildFn = bs_mem::Vec<uint8_t> (*)(const bs_smelter_util_cfg_t *);

struct UtilBuildEntry {
  uint32_t    kind;
  UtilBuildFn fn;
};

constexpr UtilBuildEntry kUtilCoreBuilders[18] = {
  {  0u, nullptr },
  {  1u, build_noop_gfx_metallib },
  {  2u, build_noop_cs_metallib },
  {  3u, build_noop_mesh_tri_metallib },
  {  4u, build_noop_mesh_pts_metallib },
  {  5u, build_tess_ind_metallib },
  {  6u, build_ind_clamp_metallib },
  {  7u, build_fill_buf_metallib },
  {  8u, build_drez_metallib },
  {  9u, build_blit_metallib },
  { 10u, build_clear_metallib },
  { 11u, build_clear_mrt_metallib },
  { 12u, build_standin_gfx_metallib },
  { 13u, build_standin_mesh_metallib },
  { 14u, build_widen_u8_ib_metallib },
  { 15u, build_query_copy_metallib },
  { 16u, build_rt_inst_xform_metallib },
  { 17u, build_irez_metallib },
};

consteval bool verify_util_core_builders() {
  for (size_t i = 0; i < sizeof(kUtilCoreBuilders) / sizeof(kUtilCoreBuilders[0]); ++i) {
    if (kUtilCoreBuilders[i].kind != i) return false;
  }
  return true;
}
static_assert(verify_util_core_builders(), "kUtilCoreBuilders index drift");

}  // namespace

bs_mem::Vec<uint8_t> build_util_core_metallib(uint32_t kind, const bs_smelter_util_cfg_t *cfg) {
  if (kind < (sizeof(kUtilCoreBuilders) / sizeof(kUtilCoreBuilders[0])) && kUtilCoreBuilders[kind].fn) {
    return kUtilCoreBuilders[kind].fn(cfg);
  }
  return {};
}

uint32_t copy_out(bs_mem_t *mem, const bs_mem::Vec<uint8_t> &bytes, uint8_t *out_buf, uint32_t cap) {
  if (bytes.empty() || !out_buf || bytes.size() > (size_t)cap) return 0u;
  if (bs_mem_copy(mem, out_buf, cap, bytes.data(), bytes.size()) != BS_CORE_OK) return 0u;
  return (uint32_t)bytes.size();
}

}  // namespace forge_air
