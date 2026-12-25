// bs_mir_bitcode.cpp: serializes one mir::Module entry function into wrapped Apple AIR
// LLVM bitcode (0x0B17C0DE wrapper + BC\xC0\xDE bitstream + 16-byte alignment padding).
#include "bs_smelter_compiler_internal.hpp"
#include "bs_smelter_bitstream.hpp"

#include <algorithm>
#include <string.h>

namespace bs::mir {

namespace {

// Metal 4.0 AIR 2.8 (macOS 26+) baseline and AIR 2.9 (macOS 27.2+) opt-in,
// empirically verified via tools/smelter_probe_air_abi.sh + Apple air-validate.
static_assert(BS_OSX_DEPLOYMENT_MAJOR >= 26, "Metal 4.0 AIR 2.8 requires macOS 26+");
constexpr char kAirTriple28[] = "air64_v28-apple-macosx26.0.0";
constexpr char kAirTriple29[] = "air64_v29-apple-macosx27.2.0";
constexpr char kAirDataLayout[] =
    "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-"
    "v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-"
    "v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32";
constexpr uint64_t kFastMathAll = 0xFEu;
// nnan(0x02) | ninf(0x04) | nsz(0x08) | arcp(0x10) | afn(0x40): clears contract(0x20) & reassoc(0x80)
// matching Apple `xcrun metal -fpreserve-invariance` bit-for-bit.
constexpr uint64_t kFastMathPreserveInv = 0x5Eu;

uint32_t encode_align(uint32_t align) {
  if (align == 0u) return 0u;
  uint32_t lg = 0u;
  while ((align >> lg) > 1u) {
    lg++;
  }
  return lg + 1u;
}

struct LlvmOpCodeEntry {
  Op      op;
  uint8_t code;
};

constexpr size_t kBinopBase = static_cast<size_t>(Op::Add);
constexpr size_t kBinopCount = static_cast<size_t>(Op::FRem) - kBinopBase + 1u;
constexpr LlvmOpCodeEntry kLlvmBinopTable[kBinopCount] = {
  { Op::Add,  0u  },
  { Op::Sub,  1u  },
  { Op::Mul,  2u  },
  { Op::UDiv, 3u  },
  { Op::SDiv, 4u  },
  { Op::URem, 5u  },
  { Op::SRem, 6u  },
  { Op::Shl,  7u  },
  { Op::LShr, 8u  },
  { Op::AShr, 9u  },
  { Op::And,  10u },
  { Op::Or,   11u },
  { Op::Xor,  12u },
  { Op::FAdd, 0u  },
  { Op::FSub, 1u  },
  { Op::FMul, 2u  },
  { Op::FDiv, 4u  },
  { Op::FRem, 6u  },
};

constexpr size_t kCastBase = static_cast<size_t>(Op::Trunc);
constexpr size_t kCastCount = static_cast<size_t>(Op::PtrToInt) - kCastBase + 1u;
constexpr LlvmOpCodeEntry kLlvmCastTable[kCastCount] = {
  { Op::Trunc,    0u  },
  { Op::ZExt,     1u  },
  { Op::SExt,     2u  },
  { Op::FPToUI,   3u  },
  { Op::FPToSI,   4u  },
  { Op::UIToFP,   5u  },
  { Op::SIToFP,   6u  },
  { Op::FPTrunc,  7u  },
  { Op::FPExt,    8u  },
  { Op::BitCast,  11u },
  { Op::IntToPtr, 10u },
  { Op::PtrToInt, 9u  },
};

template <size_t N>
consteval bool verify_op_code_table(const LlvmOpCodeEntry (&tbl)[N], size_t base) {
  for (size_t i = 0; i < N; ++i) {
    if (static_cast<size_t>(tbl[i].op) != base + i) return false;
  }
  return true;
}
static_assert(verify_op_code_table(kLlvmBinopTable, kBinopBase), "kLlvmBinopTable order drift");
static_assert(verify_op_code_table(kLlvmCastTable, kCastBase), "kLlvmCastTable order drift");

uint32_t llvm_binop_code(Op op) {
  const size_t idx = static_cast<size_t>(op) - kBinopBase;
  return (idx < kBinopCount) ? kLlvmBinopTable[idx].code : 0u;
}

uint32_t llvm_cast_code(Op op) {
  const size_t idx = static_cast<size_t>(op) - kCastBase;
  return (idx < kCastCount) ? kLlvmCastTable[idx].code : 11u;
}

// Local serialization state for emitting one entry function into a standalone AIR bitcode unit.
struct BcEmitter {
  const Module &mod;
  FuncId entry_id;
  BitstreamWriter bw;
  // DMX-0580: the metadata block's records are rendered here before the constants block is written, so every
  // constant the metadata names has its value id by then. Nothing keeps a list of them by hand.
  BitstreamWriter md;
  bool types_frozen = false;   // the type table is written: a new type now would have no record
  bool consts_frozen = false;  // the constants block is written: a new constant now would shift every value id
  bool broken = false;         // a type or constant arrived too late: no bytes are returned

  BcEmitter(const Module &m, FuncId entry) : mod(m), entry_id(entry) {}

  // String table (STRTAB_BLOCK id=23)
  bs_mem::Str strtab;
  std::pair<uint64_t, uint64_t> add_str(bs_mem::StrView s) {
    const uint64_t off = strtab.size();
    strtab.append(s.data(), s.size());
    return {off, s.size()};
  }

  // Extra bitcode-only types appended after mod.types
  struct ExtraType {
    enum Kind : uint8_t { Metadata, Ptr, Array, Vec, Int, Float } kind;
    uint32_t a = 0;
    uint32_t b = 0;
  };
  bs_mem::Vec<ExtraType> extra_types;
  uint32_t tid_i32 = UINT32_MAX;
  uint32_t tid_i8 = UINT32_MAX;
  uint32_t tid_float = UINT32_MAX;
  uint32_t tid_metadata = UINT32_MAX;
  uint32_t tid_sdk_arr = UINT32_MAX;
  uint32_t tid_entry_ptr = UINT32_MAX;
  bs_mem::Vec<uint32_t> fc_val_tids;
  bs_mem::Vec<uint32_t> fc_ptr_tids;
  bs_mem::Vec<uint32_t> tg_arr_tids;

  // Active function constants, threadgroup globals, allocas, and called declarations
  bool uses_fc = false;
  bool uses_tg = false;
  bool uses_alloca = false;
  bs_mem::Vec<FuncId> active_decls;

  // Value ID maps
  bs_mem::Vec<uint32_t> fc_global_vid;
  bs_mem::Vec<uint32_t> tg_global_vid;
  uint32_t alloca_one_vid = UINT32_MAX;
  uint32_t zero_i32_vid = UINT32_MAX;
  uint32_t entry_vid = 0;
  bs_mem::Vec<uint32_t> decl_vid;
  bs_mem::Vec<uint32_t> mod_const_vid;   // indexed by Module::constants index
  bs_mem::Vec<uint32_t> value_to_vid;    // indexed by Module::values index
  bs_mem::Vec<uint32_t> shuffle_vid;     // per-inst shuffle mask constant vid (flat)

  // Extra module constants (for metadata / FC undefs / shuffle masks)
  struct ExtraConst {
    enum Kind : uint8_t { Int, Zero, Undef, Agg, DataU32 } kind;
    uint32_t tid = 0;
    int64_t ival = 0;
    bs_mem::Vec<uint32_t> elems;
    uint32_t vid = 0;
  };
  bs_mem::Vec<ExtraConst> extra_consts;
  uint32_t next_vid = 0;

  // Metadata tracking (1-based IDs for METADATA_NODE)
  uint32_t md_count = 0;

  uint32_t add_extra_type(ExtraType et) {
    for (uint32_t i = 0; i < extra_types.size(); i++) {
      if (extra_types[i].kind == et.kind && extra_types[i].a == et.a && extra_types[i].b == et.b) {
        return static_cast<uint32_t>(mod.types.size()) + i;
      }
    }
    if (types_frozen) broken = true;
    const uint32_t idx = static_cast<uint32_t>(mod.types.size() + extra_types.size());
    extra_types.push_back(et);
    return idx;
  }

  uint32_t find_or_add_int_type(uint32_t bits) {
    for (uint32_t i = 0; i < mod.types.size(); i++) {
      if (mod.types[i].kind == TypeKind::Int && mod.types[i].bits_or_count == bits) return i;
    }
    return add_extra_type(ExtraType{ExtraType::Int, bits, 0});
  }

  uint32_t find_or_add_float_type() {
    for (uint32_t i = 0; i < mod.types.size(); i++) {
      if (mod.types[i].kind == TypeKind::Float) return i;
    }
    return add_extra_type(ExtraType{ExtraType::Float, 0, 0});
  }

  uint32_t add_extra_const(ExtraConst ec) {
    for (const ExtraConst &e : extra_consts) {
      if (e.kind == ec.kind && e.tid == ec.tid && e.ival == ec.ival && e.elems == ec.elems) {
        return e.vid;
      }
    }
    if (consts_frozen) broken = true;
    ec.vid = next_vid++;
    extra_consts.push_back(ec);
    return ec.vid;
  }

  uint32_t add_i32_const(int32_t v) {
    if (v == 0) return add_extra_const(ExtraConst{ExtraConst::Zero, tid_i32, 0, {}, 0});
    return add_extra_const(ExtraConst{ExtraConst::Int, tid_i32, v, {}, 0});
  }

  uint32_t md_str(bs_mem::StrView s) {
    md.emit_record_str(4u, 1u, s);
    return ++md_count;
  }

  uint32_t md_val(uint32_t tid, uint32_t vid) {
    md.emit_record(4u, 2u, {tid, vid});
    return ++md_count;
  }

  uint32_t md_node(const bs_mem::Vec<uint32_t> &ops) {
    bs_mem::Vec<uint64_t> u64s(ops.begin(), ops.end());
    md.emit_record(4u, 3u, u64s.data(), u64s.size());
    return ++md_count;
  }

  void md_named(bs_mem::StrView name, const bs_mem::Vec<uint32_t> &ids_1based) {
    md.emit_record_str(4u, 4u, name);
    bs_mem::Vec<uint64_t> z;
    z.reserve(ids_1based.size());
    for (uint32_t id : ids_1based) {
      z.push_back(id - 1u);
    }
    md.emit_record(4u, 10u, z.data(), z.size());
  }

  void prepare();
  void emit_type_block();
  void emit_paramattr_blocks();
  void emit_globals_and_funcs();
  void render_metadata();
  void emit_constants_block();
  void emit_metadata_block();
  uint32_t emit_param_md(uint32_t arg_idx, const ParamMeta &pm);
  uint32_t emit_output_md(const OutputMeta &om);
  void emit_function_block();
  void emit_inst(const Inst &ins, uint32_t &cur_vid, uint32_t &shuf_cursor);
};

void BcEmitter::prepare() {
  const Function &entry = mod.funcs[entry_id.id];
  tid_i32 = find_or_add_int_type(32u);
  tid_i8 = find_or_add_int_type(8u);
  tid_float = find_or_add_float_type();
  tid_metadata = add_extra_type(ExtraType{ExtraType::Metadata, 0, 0});
  tid_sdk_arr = add_extra_type(ExtraType{ExtraType::Array, 2u, tid_i32});
  tid_entry_ptr = add_extra_type(ExtraType{ExtraType::Ptr, entry.func_type.id, 0u});

  for (const BasicBlock &bb : entry.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.op == Op::LoadFc) uses_fc = true;
      if (ins.op == Op::AddrOfTg) uses_tg = true;
      if (ins.op == Op::Alloca) uses_alloca = true;
      if (ins.op == Op::Call && mod.funcs[ins.callee.id].is_decl) {
        if (bs_mem::find(active_decls.begin(), active_decls.end(), ins.callee) == active_decls.end()) {
          active_decls.push_back(ins.callee);
        }
      }
      if (ins.op == Op::ShuffleVector) {
        add_extra_type(ExtraType{ExtraType::Vec, static_cast<uint32_t>(ins.indices.size()), tid_i32});
      }
    }
  }
  if (uses_fc) {
    for (const FunctionConstant &fc : mod.func_constants) {
      const uint32_t vt = fc.type == FcType::Bool ? tid_i8
                        : fc.type == FcType::Float ? tid_float : tid_i32;
      fc_val_tids.push_back(vt);
      fc_ptr_tids.push_back(add_extra_type(ExtraType{ExtraType::Ptr, vt, 2u}));
    }
  }
  if (uses_tg) {
    for (const ThreadgroupGlobal &tg : mod.tg_globals) {
      tg_arr_tids.push_back(add_extra_type(ExtraType{ExtraType::Array, tg.byte_size, tid_i8}));
    }
  }
}

using BcTypeEmitFn = void (*)(BitstreamWriter &bw, const Type &t);

void emit_ty_void(BitstreamWriter &bw, const Type &)   { bw.emit_record(4u, 2u, {}); }
void emit_ty_int(BitstreamWriter &bw, const Type &t)   { bw.emit_record(4u, 7u, {t.bits_or_count}); }
void emit_ty_half(BitstreamWriter &bw, const Type &)   { bw.emit_record(4u, 10u, {}); }
void emit_ty_float(BitstreamWriter &bw, const Type &)  { bw.emit_record(4u, 3u, {}); }
void emit_ty_vec(BitstreamWriter &bw, const Type &t)   { bw.emit_record(4u, 12u, {t.bits_or_count, t.elem.id}); }
void emit_ty_arr(BitstreamWriter &bw, const Type &t)   { bw.emit_record(4u, 11u, {t.bits_or_count, t.elem.id}); }
void emit_ty_ptr(BitstreamWriter &bw, const Type &t)   { bw.emit_record(4u, 8u, {t.elem.id, t.bits_or_count}); }
void emit_ty_opaque(BitstreamWriter &bw, const Type &t) {
  bw.emit_record_str(4u, 19u, t.name);
  bw.emit_record(4u, 6u, {0u});
}
void emit_ty_struct(BitstreamWriter &bw, const Type &t) {
  bs_mem::Vec<uint64_t> ops;
  ops.push_back(t.packed ? 1u : 0u);
  for (TypeId field : t.fields) ops.push_back(field.id);
  bw.emit_record(4u, 18u, ops.data(), ops.size());
}
void emit_ty_func(BitstreamWriter &bw, const Type &t) {
  bs_mem::Vec<uint64_t> ops;
  ops.push_back(0u);  // not vararg
  ops.push_back(t.elem.id);
  for (TypeId param : t.fields) ops.push_back(param.id);
  bw.emit_record(4u, 21u, ops.data(), ops.size());
}

struct BcTypeEmitEntry {
  TypeKind     kind;
  BcTypeEmitFn fn;
};

constexpr size_t kTypeKindCount = static_cast<size_t>(TypeKind::Function) + 1u;
constexpr BcTypeEmitEntry kTypeEmitTable[kTypeKindCount] = {
  { TypeKind::Void,         emit_ty_void   },
  { TypeKind::Int,          emit_ty_int    },
  { TypeKind::Half,         emit_ty_half   },
  { TypeKind::Float,        emit_ty_float  },
  { TypeKind::Vector,       emit_ty_vec    },
  { TypeKind::Array,        emit_ty_arr    },
  { TypeKind::Struct,       emit_ty_struct },
  { TypeKind::OpaqueStruct, emit_ty_opaque },
  { TypeKind::Pointer,      emit_ty_ptr    },
  { TypeKind::Function,     emit_ty_func   },
};
static_assert([]() consteval {
  for (size_t i = 0; i < kTypeKindCount; ++i) {
    if (static_cast<size_t>(kTypeEmitTable[i].kind) != i) return false;
  }
  return true;
}(), "kTypeEmitTable order drift");

void BcEmitter::emit_type_block() {
  const size_t tp = bw.enter_block(17u, 3u, 4u);
  const uint32_t total = static_cast<uint32_t>(mod.types.size() + extra_types.size());
  bw.emit_record(4u, 1u, {total});  // TYPE_CODE_NUMENTRY
  for (const Type &t : mod.types) {
    const size_t idx = static_cast<size_t>(t.kind);
    if (idx < kTypeKindCount) kTypeEmitTable[idx].fn(bw, t);
  }
  for (const ExtraType &et : extra_types) {
    switch (et.kind) {
      case ExtraType::Metadata: bw.emit_record(4u, 16u, {}); break;
      case ExtraType::Ptr: bw.emit_record(4u, 8u, {et.a, et.b}); break;
      case ExtraType::Array: bw.emit_record(4u, 11u, {et.a, et.b}); break;
      case ExtraType::Vec: bw.emit_record(4u, 12u, {et.a, et.b}); break;
      case ExtraType::Int: bw.emit_record(4u, 7u, {et.a}); break;
      case ExtraType::Float: bw.emit_record(4u, 3u, {}); break;
    }
  }
  bw.exit_block(tp, 4u);
  types_frozen = true;
}

struct FpAttrSpec {
  const char *key;
  const char *val;
  uint8_t     mode_mask;  // b0=strict (-fno-fast-math), b1=preserve_inv, b2=fast-math
};

constexpr FpAttrSpec kEntryFpAttrTable[] = {
  { "approx-func-fp-math",            "true",  0x6u },
  { "invariance-late-contract",       nullptr, 0x2u },
  { "invariance-late-reassoc",        nullptr, 0x2u },
  { "invariance-late-unsafe-fp-math", nullptr, 0x2u },
  { "no-builtins",                    nullptr, 0x7u },
  { "no-infs-fp-math",                "true",  0x6u },
  { "no-nans-fp-math",                "true",  0x6u },
  { "no-signed-zeros-fp-math",        "true",  0x6u },
  { "no-trapping-math",               "true",  0x7u },
  { "unsafe-fp-math",                 "true",  0x4u },
};

void push_attr_str_kv(bs_mem::Vec<uint64_t> &ops, const char *k, const char *v) {
  ops.push_back(v ? 4u : 3u);
  for (const char *p = k; *p; p++) ops.push_back(static_cast<uint8_t>(*p));
  ops.push_back(0u);
  if (v) {
    for (const char *p = v; *p; p++) ops.push_back(static_cast<uint8_t>(*p));
    ops.push_back(0u);
  }
}

void append_entry_fp_math_attrs(bs_mem::Vec<uint64_t> &g1, const Function &entry) {
  const uint8_t bit = (entry.float_ctrl_mask != 0u) ? 0x1u
                    : (fn_preserves_position_invariance(entry) ? 0x2u : 0x4u);
  for (const FpAttrSpec &a : kEntryFpAttrTable) {
    if ((a.mode_mask & bit) != 0u) push_attr_str_kv(g1, a.key, a.val);
  }
}

static bool entry_fn_is_readonly(const Module &mod, const Function &entry) {
  for (const ParamMeta &pm : entry.param_meta) {
    if (pm.kind == ParamKind::Buffer && pm.writable) return false;
    if ((pm.kind == ParamKind::Texture1D || pm.kind == ParamKind::Texture1DArray || pm.kind == ParamKind::TextureBuffer ||
         pm.kind == ParamKind::Texture2D || pm.kind == ParamKind::Texture2DArray ||
         pm.kind == ParamKind::TextureCube || pm.kind == ParamKind::TextureCubeArray ||
         pm.kind == ParamKind::Texture3D || pm.kind == ParamKind::Texture2DMS ||
         pm.kind == ParamKind::Texture2DMSArray) &&
        pm.tex_access >= 2u) {
      return false;
    }
  }
  for (const BasicBlock &bb : entry.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.op == Op::Store || ins.op == Op::Alloca || ins.op == Op::AddrOfTg ||
          ins.op == Op::IndirectCall) {
        return false;
      }
      if (ins.op == Op::Call) {
        const Function &cf = mod.funcs[ins.callee.id];
        uint32_t al = cf.is_decl ? classify_air_intrinsic(cf.name) : 0u;
        if (!cf.is_decl || al == 0u || al == 6u || al == 8u) return false;
      }
    }
  }
  return true;
}

void BcEmitter::emit_paramattr_blocks() {
  const Function &entry = mod.funcs[entry_id.id];
  const bool entry_readonly = entry_fn_is_readonly(mod, entry);

  // PARAMATTR_GROUP_BLOCK (id=10, abw=3)
  const size_t gp = bw.enter_block(10u, 3u, 4u);

  // Group 1: Entry function attributes (nounwind, convergent, willreturn, nofree, mustprogress [, readonly] + fast-math)
  bs_mem::Vec<uint64_t> g1 = {1u, 0xFFFFFFFFu, 0u, 18u, 0u, 43u, 0u, 61u, 0u, 62u, 0u, 70u};
  if (entry_readonly) {
    g1.push_back(0u);
    g1.push_back(21u /*readonly*/);
  }
  append_entry_fp_math_attrs(g1, entry);
  bw.emit_record(4u, 3u, g1.data(), g1.size());

  // Group 2: Pure math intrinsic fn attrs (readnone, nounwind, willreturn, nofree, nosync, mustprogress)
  bw.emit_record(4u, 3u, {2u, 0xFFFFFFFFu, 0u, 18u, 0u, 20u, 0u, 61u, 0u, 62u, 0u, 63u, 0u, 70u});
  // Group 3: Read-only texture intrinsic fn attrs (argmemonly, convergent, nounwind, readonly, willreturn, nofree, mustprogress)
  bw.emit_record(4u, 3u, {3u, 0xFFFFFFFFu, 0u, 18u, 0u, 21u, 0u, 43u, 0u, 45u, 0u, 61u, 0u, 62u, 0u, 70u});
  // Group 4: Param 1 (texture/TLAS handle) nocapture readonly
  bw.emit_record(4u, 3u, {4u, 1u, 0u, 11u, 0u, 21u});
  // Group 5: Convergent pure intrinsic fn attrs (dfdx/dfdy/fwidth: readnone, convergent, nounwind, willreturn, nofree, mustprogress)
  bw.emit_record(4u, 3u, {5u, 0xFFFFFFFFu, 0u, 18u, 0u, 20u, 0u, 43u, 0u, 61u, 0u, 62u, 0u, 70u});
  // Group 6: Param 2 (sampler handle) nocapture readonly for sample/gather texture intrinsics
  bw.emit_record(4u, 3u, {6u, 2u, 0u, 11u, 0u, 21u});
  // Group 7: Convergent barrier / simd intrinsic fn attrs (nounwind, convergent, willreturn, mustprogress)
  bw.emit_record(4u, 3u, {7u, 0xFFFFFFFFu, 0u, 18u, 0u, 43u, 0u, 61u, 0u, 70u});
  // Group 8: Non-convergent read-only handle query (air.is_null_*: argmemonly, nounwind, readonly, willreturn, nofree, mustprogress)
  bw.emit_record(4u, 3u, {8u, 0xFFFFFFFFu, 0u, 18u, 0u, 21u, 0u, 45u, 0u, 61u, 0u, 62u, 0u, 70u});
  // Group 9: Fragment discard intrinsic (air.discard_fragment: nounwind, willreturn, mustprogress)
  bw.emit_record(4u, 3u, {9u, 0xFFFFFFFFu, 0u, 18u, 0u, 61u, 0u, 70u});

  // Per-parameter groups for entry function buffers/textures/samplers
  bs_mem::Vec<uint64_t> entry_groups = {1u};
  uint32_t next_gid = 10u;
  for (uint32_t i = 0u; i < entry.param_meta.size(); i++) {
    const ParamMeta &pm = entry.param_meta[i];
    if (pm.kind == ParamKind::Buffer) {
      bs_mem::Vec<uint64_t> pg = {next_gid, i + 1u, 0u, 11u /*nocapture*/};
      if (!pm.writable) {
        pg.push_back(0u);
        pg.push_back(21u /*readonly*/);
        push_attr_str_kv(pg, "air-buffer-no-alias", nullptr);
      }
      bw.emit_record(4u, 3u, pg.data(), pg.size());
      entry_groups.push_back(next_gid++);
    } else if (pm.kind == ParamKind::Sampler ||
               ((pm.kind == ParamKind::Texture1D || pm.kind == ParamKind::Texture1DArray || pm.kind == ParamKind::TextureBuffer ||
                 pm.kind == ParamKind::Texture2D || pm.kind == ParamKind::Texture2DArray ||
                 pm.kind == ParamKind::TextureCube || pm.kind == ParamKind::TextureCubeArray ||
                 pm.kind == ParamKind::Texture3D || pm.kind == ParamKind::Texture2DMS ||
                 pm.kind == ParamKind::Texture2DMSArray) &&
                pm.tex_access <= 1u)) {
      bw.emit_record(4u, 3u, {next_gid, i + 1u, 0u, 11u /*nocapture*/, 0u, 21u /*readonly*/});
      entry_groups.push_back(next_gid++);
    }
  }
  bw.exit_block(gp, 4u);

  // PARAMATTR_BLOCK (id=9, abw=3) - 1-based list indices:
  // 1=entry, 2=pure math, 3=ro tex, 4=conv pure, 5=sample/gather, 6=barrier/simd, 7=is_null, 8=discard
  const size_t ap = bw.enter_block(9u, 3u, 4u);
  bw.emit_record(4u, 2u, entry_groups.data(), entry_groups.size());
  bw.emit_record(4u, 2u, {2u});
  bw.emit_record(4u, 2u, {3u, 4u});
  bw.emit_record(4u, 2u, {5u});
  bw.emit_record(4u, 2u, {3u, 4u, 6u});
  bw.emit_record(4u, 2u, {7u});
  bw.emit_record(4u, 2u, {8u, 4u});
  bw.emit_record(4u, 2u, {9u});
  bw.exit_block(ap, 4u);
}

void BcEmitter::emit_globals_and_funcs() {
  const char *triple = (mod.air_ver_minor >= 9u) ? kAirTriple29 : kAirTriple28;
  bw.emit_record_str(3u, 2u, triple);
  bw.emit_record_str(3u, 3u, kAirDataLayout);
  if (uses_fc && !mod.func_constants.empty()) {
    bw.emit_record_str(3u, 5u, "air.fc_initializer");  // MODULE_CODE_SECTIONNAME (index 1)
  }

  // Reserve VIDs for globals + functions, then compute undef init VIDs for FCs & TG globals.
  const uint32_t num_fc = uses_fc ? static_cast<uint32_t>(mod.func_constants.size()) : 0u;
  const uint32_t num_tg = uses_tg ? static_cast<uint32_t>(mod.tg_globals.size()) : 0u;
  const uint32_t num_funcs = 1u + static_cast<uint32_t>(active_decls.size());
  next_vid = num_fc + num_tg + num_funcs;

  // Map Module::constants into VIDs right after globals + functions.
  mod_const_vid.assign(mod.constants.size(), UINT32_MAX);
  value_to_vid.assign(mod.values.size(), UINT32_MAX);
  for (uint32_t i = 0; i < mod.constants.size(); i++) {
    mod_const_vid[i] = next_vid++;
  }
  for (uint32_t i = 0; i < mod.values.size(); i++) {
    if (mod.values[i].kind == ValueKind::Constant) {
      value_to_vid[i] = mod_const_vid[mod.values[i].index];
    }
  }

  // Pre-allocate FC & TG undef constants (so GLOBALVAR records can reference their initid).
  bs_mem::Vec<uint32_t> fc_init_vid(num_fc, 0u);
  for (uint32_t i = 0; i < num_fc; i++) {
    fc_init_vid[i] = add_extra_const(ExtraConst{ExtraConst::Undef, fc_val_tids[i], 0, {}, 0});
  }
  bs_mem::Vec<uint32_t> tg_init_vid(num_tg, 0u);
  for (uint32_t i = 0; i < num_tg; i++) {
    tg_init_vid[i] = add_extra_const(ExtraConst{ExtraConst::Undef, tg_arr_tids[i], 0, {}, 0});
  }
  if (uses_alloca) alloca_one_vid = add_i32_const(1);
  if (uses_tg) zero_i32_vid = add_i32_const(0);

  // Emit GLOBALVAR records for function constants.
  fc_global_vid.resize(num_fc);
  for (uint32_t i = 0; i < num_fc; i++) {
    const FunctionConstant &fc = mod.func_constants[i];
    const char *tag = (fc.type == FcType::Bool) ? "b" : (fc.type == FcType::Float) ? "f" : (fc.type == FcType::Int) ? "i" : "j";
    const bs_mem::Str sym =
        "_Z" + bs_mem::to_str(fc.name.size()) + fc.name + ".MTL_FC_INIT_" +
        bs_mem::to_str(fc.index) + "_" + tag;
    const auto [soff, slen] = add_str(sym);
    const uint32_t align = fc.type == FcType::Bool ? 1u : 4u;
    // isconst_as: (addrspace=2 << 2) | explicit_type(2) | isconst(1) = 11
    bw.emit_record(3u, 7u, {soff, slen, fc_val_tids[i], 11u, fc_init_vid[i] + 1u,
                            19u /*linkonce_odr*/, encode_align(align), 1u /*section*/,
                            1u /*hidden*/, 0u, 2u /*local_unnamed_addr*/,
                            1u /*externally_initialized*/, 0u, 0u, 0u, 0u});
    fc_global_vid[i] = i;
  }

  // Emit GLOBALVAR records for threadgroup (addrspace 3) shared arrays.
  tg_global_vid.resize(num_tg);
  for (uint32_t i = 0; i < num_tg; i++) {
    const ThreadgroupGlobal &tg = mod.tg_globals[i];
    const auto [soff, slen] = add_str(tg.name);
    // isconst_as: (addrspace=3 << 2) | explicit_type(2) | isconst(0) = 14
    bw.emit_record(3u, 7u, {soff, slen, tg_arr_tids[i], 14u, tg_init_vid[i] + 1u,
                            3u /*internal*/, encode_align(tg.align), 0u /*section*/,
                            0u /*default vis*/, 0u, 1u /*unnamed_addr*/,
                            0u, 0u, 0u, 0u, 0u});
    tg_global_vid[i] = num_fc + i;
  }

  // Emit MODULE_CODE_FUNCTION for entry function (paramattr = 1).
  const Function &entry = mod.funcs[entry_id.id];
  const auto [eoff, elen] = add_str(entry.name);
  entry_vid = num_fc + num_tg;
  bw.emit_record(3u, 8u, {eoff, elen, entry.func_type.id, 0u, 0u /*def*/, 0u, 1u /*paramattr*/, 0u,
                          0u, 0u, 0u, 2u, 0u, 0u, 0u, 0u, 0u, 0u, 0u});

  // Emit MODULE_CODE_FUNCTION for active @air.* declarations with matching paramattr list.
  decl_vid.resize(active_decls.size());
  for (uint32_t i = 0; i < active_decls.size(); i++) {
    const Function &d = mod.funcs[active_decls[i].id];
    const auto [doff, dlen] = add_str(d.name);
    const uint32_t pattr = classify_air_intrinsic(d.name);
    decl_vid[i] = num_fc + num_tg + 1u + i;
    bw.emit_record(3u, 8u, {doff, dlen, d.func_type.id, 0u, 1u /*proto*/, 0u, pattr, 0u,
                            0u, 0u, 0u, 2u, 0u, 0u, 0u, 0u, 0u, 0u, 0u});
  }

  // Pre-allocate shuffle mask constants for entry instructions.
  for (const BasicBlock &bb : entry.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.op == Op::ShuffleVector) {
        const uint32_t vtid = add_extra_type(
            ExtraType{ExtraType::Vec, static_cast<uint32_t>(ins.indices.size()), tid_i32});
        const uint32_t sv = add_extra_const(
            ExtraConst{ExtraConst::DataU32, vtid, 0, ins.indices, 0});
        shuffle_vid.push_back(sv);
      }
    }
  }
}

void BcEmitter::emit_constants_block() {
  const size_t cp = bw.enter_block(11u, 3u, 4u);
  uint32_t cur_tid = UINT32_MAX;
  auto set_type = [&](uint32_t tid) {
    if (cur_tid != tid) {
      bw.emit_record(4u, 1u, {tid});
      cur_tid = tid;
    }
  };

  for (const Constant &c : mod.constants) {
    set_type(c.type.id);
    switch (c.kind) {
      case ConstKind::Zero: bw.emit_record(4u, 2u, {}); break;
      case ConstKind::Undef: bw.emit_record(4u, 3u, {}); break;
      case ConstKind::Poison: bw.emit_record(4u, 26u, {}); break;
      case ConstKind::Int: bw.emit_record(4u, 4u, {BitstreamWriter::encode_svbr(c.int_val)}); break;
      case ConstKind::Float: bw.emit_record(4u, 6u, {c.float_bits}); break;
      case ConstKind::Aggregate: {
        bs_mem::Vec<uint64_t> ops;
        ops.reserve(c.elems.size());
        for (uint32_t cid : c.elems) {
          ops.push_back(mod_const_vid[cid]);
        }
        bw.emit_record(4u, 7u, ops.data(), ops.size());
        break;
      }
    }
  }

  for (const ExtraConst &ec : extra_consts) {
    set_type(ec.tid);
    switch (ec.kind) {
      case ExtraConst::Zero: bw.emit_record(4u, 2u, {}); break;
      case ExtraConst::Undef: bw.emit_record(4u, 3u, {}); break;
      case ExtraConst::Int: bw.emit_record(4u, 4u, {BitstreamWriter::encode_svbr(ec.ival)}); break;
      case ExtraConst::Agg: {
        bs_mem::Vec<uint64_t> ops(ec.elems.begin(), ec.elems.end());
        bw.emit_record(4u, 7u, ops.data(), ops.size());
        break;
      }
      case ExtraConst::DataU32: {
        bs_mem::Vec<uint64_t> ops(ec.elems.begin(), ec.elems.end());
        bw.emit_record(4u, 22u, ops.data(), ops.size());
        break;
      }
    }
  }
  bw.exit_block(cp, 4u);
  consts_frozen = true;
}

struct ParamMdEntry;
using ParamMdFn = void (*)(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                           const ParamMeta &pm, const ParamMdEntry &spec);

struct ParamMdEntry {
  ParamKind   kind;
  ParamMdFn   fn;
  const char *tag;
  const char *access;
};

constexpr const char *kTexAccessStr[4] = {
  "air.sample", "air.read", "air.write", "air.read_write"
};

constexpr const char *kMeshTopoStr[3] = {
  "air.triangle", "air.line", "air.point"
};

void emit_param_tag_only(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                         const ParamMeta &, const ParamMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
}

void emit_param_pos(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                    const ParamMeta &, const ParamMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_str("air.center"));
  n.push_back(e.md_str("air.no_perspective"));
}

void emit_param_frag_in(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                        const ParamMeta &pm, const ParamMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_str(pm.semantic));
  if (pm.interp == Interp::Flat) {
    n.push_back(e.md_str("air.flat"));
  } else {
    const char *loc_tag = pm.interp_fn ? "air.interpolation_function"
                        : pm.sample    ? "air.sample"
                        : pm.centroid  ? "air.centroid"
                                       : "air.center";
    n.push_back(e.md_str(loc_tag));
    n.push_back(e.md_str(pm.interp == Interp::NoPerspective ? "air.no_perspective"
                                                            : "air.perspective"));
  }
}

void emit_param_loc_res(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                        const ParamMeta &pm, const ParamMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_str("air.location_index"));
  n.push_back(e.md_val(e.tid_i32, e.add_i32_const(static_cast<int32_t>(pm.location))));
  n.push_back(e.md_val(e.tid_i32, e.add_i32_const(1)));
  if (spec.access) n.push_back(e.md_str(spec.access));
}

void emit_param_texture(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                        const ParamMeta &pm, const ParamMdEntry &spec) {
  emit_param_loc_res(e, n, pm, spec);
  n.push_back(e.md_str(kTexAccessStr[pm.tex_access < 4u ? pm.tex_access : 0u]));
}

void emit_param_buf(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                    const ParamMeta &pm, const ParamMdEntry &spec) {
  auto m_i32 = [&](int32_t v) { return e.md_val(e.tid_i32, e.add_i32_const(v)); };
  emit_param_loc_res(e, n, pm, spec);
  n.push_back(e.md_str(pm.writable ? "air.read_write" : "air.read"));
  n.push_back(e.md_str("air.address_space"));
  n.push_back(m_i32(static_cast<int32_t>(pm.addrspace)));
  n.push_back(e.md_str("air.arg_type_size"));
  n.push_back(m_i32(static_cast<int32_t>(pm.elem_size)));
  n.push_back(e.md_str("air.arg_type_align_size"));
  n.push_back(m_i32(static_cast<int32_t>(pm.elem_align)));
}

void emit_param_ray_payload(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                            const ParamMeta &pm, const ParamMdEntry &spec) {
  auto m_i32 = [&](int32_t v) { return e.md_val(e.tid_i32, e.add_i32_const(v)); };
  uint32_t words = (pm.elem_size + 3u) / 4u;
  if (words == 0u) words = 1u;
  uint32_t info = e.md_node({m_i32(0), m_i32(4), m_i32(static_cast<int32_t>(words)),
                             e.md_str("uint"), e.md_str("words")});
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_str("air.struct_type_info"));
  n.push_back(info);
  n.push_back(e.md_str("air.arg_type_size"));
  n.push_back(m_i32(static_cast<int32_t>(words * 4u)));
  n.push_back(e.md_str("air.arg_type_align_size"));
  n.push_back(m_i32(static_cast<int32_t>(pm.elem_align ? pm.elem_align : 4u)));
}

void emit_param_mesh_obj(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                         const ParamMeta &, const ParamMdEntry &spec) {
  auto m_i32 = [&](int32_t v) { return e.md_val(e.tid_i32, e.add_i32_const(v)); };
  const Function &entry = e.mod.funcs[e.entry_id.id];
  bs_mem::Vec<uint32_t> va, pa;
  for (const OutputMeta &om : entry.mesh_vtx_attrs) va.push_back(e.emit_output_md(om));
  for (const OutputMeta &om : entry.mesh_prim_attrs) pa.push_back(e.emit_output_md(om));
  const char *topo = kMeshTopoStr[entry.mesh_topology < 3u ? entry.mesh_topology : 0u];
  uint32_t mt = e.md_node({e.md_str("air.mesh_type_info"), e.md_node(va), e.md_node(pa),
                           m_i32(static_cast<int32_t>(entry.mesh_max_verts)),
                           m_i32(static_cast<int32_t>(entry.mesh_max_prims)),
                           e.md_str(topo)});
  n.push_back(e.md_str(spec.tag));
  n.push_back(mt);
}

void emit_param_rt_in(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                      const ParamMeta &pm, const ParamMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_val(e.tid_i32, e.add_i32_const(static_cast<int32_t>(pm.location))));
}

constexpr size_t kParamKindCount = static_cast<size_t>(ParamKind::RenderTargetIn) + 1u;
constexpr ParamMdEntry kParamMdTable[kParamKindCount] = {
  { ParamKind::VertexId,                    emit_param_tag_only,    "air.vertex_id",                        nullptr          },
  { ParamKind::InstanceId,                  emit_param_tag_only,    "air.instance_id",                      nullptr          },
  { ParamKind::BaseVertex,                  emit_param_tag_only,    "air.base_vertex",                      nullptr          },
  { ParamKind::BaseInstance,                emit_param_tag_only,    "air.base_instance",                    nullptr          },
  { ParamKind::ThreadPosInGrid,             emit_param_tag_only,    "air.thread_position_in_grid",          nullptr          },
  { ParamKind::ThreadgroupPosInGrid,        emit_param_tag_only,    "air.threadgroup_position_in_grid",     nullptr          },
  { ParamKind::ThreadPosInThreadgroup,      emit_param_tag_only,    "air.thread_position_in_threadgroup",   nullptr          },
  { ParamKind::ThreadIndexInThreadgroup,    emit_param_tag_only,    "air.thread_index_in_threadgroup",      nullptr          },
  { ParamKind::ThreadsPerThreadgroup,       emit_param_tag_only,    "air.threads_per_threadgroup",          nullptr          },
  { ParamKind::ThreadgroupsPerGrid,         emit_param_tag_only,    "air.threadgroups_per_grid",            nullptr          },
  { ParamKind::ThreadsPerGrid,              emit_param_tag_only,    "air.threads_per_grid",                 nullptr          },
  { ParamKind::ThreadIndexInSimdgroup,      emit_param_tag_only,    "air.thread_index_in_simdgroup",        nullptr          },
  { ParamKind::ThreadsPerSimdgroup,         emit_param_tag_only,    "air.threads_per_simdgroup",            nullptr          },
  { ParamKind::SimdgroupIndexInThreadgroup, emit_param_tag_only,    "air.simdgroup_index_in_threadgroup",   nullptr          },
  { ParamKind::SimdgroupsPerThreadgroup,    emit_param_tag_only,    "air.simdgroups_per_threadgroup",       nullptr          },
  { ParamKind::FrontFacing,                 emit_param_tag_only,    "air.front_facing",                     nullptr          },
  { ParamKind::Position,                    emit_param_pos,         "air.position",                         nullptr          },
  { ParamKind::SampleId,                    emit_param_tag_only,    "air.sample_id",                        nullptr          },
  { ParamKind::SampleMaskIn,                emit_param_tag_only,    "air.sample_mask_in",                   nullptr          },
  { ParamKind::PointCoord,                  emit_param_tag_only,    "air.point_coord",                      nullptr          },
  { ParamKind::RenderTargetArrayIndex,      emit_param_tag_only,    "air.render_target_array_index",        nullptr          },
  { ParamKind::ViewportArrayIndex,          emit_param_tag_only,    "air.viewport_array_index",             nullptr          },
  { ParamKind::FragmentInput,               emit_param_frag_in,     "air.fragment_input",                   nullptr          },
  { ParamKind::Buffer,                      emit_param_buf,         "air.buffer",                           nullptr          },
  { ParamKind::Texture1D,                   emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::Texture1DArray,              emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::TextureBuffer,               emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::Texture2D,                   emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::Texture2DArray,              emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::TextureCube,                 emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::TextureCubeArray,            emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::Texture3D,                   emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::Texture2DMS,                 emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::Texture2DMSArray,            emit_param_texture,     "air.texture",                          nullptr          },
  { ParamKind::Sampler,                     emit_param_loc_res,     "air.sampler",                          nullptr          },
  { ParamKind::AccelStruct,                 emit_param_loc_res,     "air.instance_acceleration_structure",  "air.read"       },
  { ParamKind::VisibleFunctionTable,        emit_param_loc_res,     "air.visible_function_table",           "air.read"       },
  { ParamKind::IntersectionFunctionTable,   emit_param_loc_res,     "air.intersection_function_table",      "air.read_write" },
  { ParamKind::VisibleInput,                emit_param_tag_only,    "air.visible_input",                    nullptr          },
  { ParamKind::BarycentricCoord,            emit_param_tag_only,    "air.barycentric_coord",                nullptr          },
  { ParamKind::UserInstanceId,              emit_param_tag_only,    "air.user_instance_id",                 nullptr          },
  { ParamKind::PrimitiveId,                 emit_param_tag_only,    "air.primitive_id",                     nullptr          },
  { ParamKind::GeometryId,                  emit_param_tag_only,    "air.geometry_id",                      nullptr          },
  { ParamKind::InstanceIdRt,                emit_param_tag_only,    "air.instance_id",                      nullptr          },
  { ParamKind::RayOrigin,                   emit_param_tag_only,    "air.origin",                           nullptr          },
  { ParamKind::RayDirection,                emit_param_tag_only,    "air.direction",                        nullptr          },
  { ParamKind::RayMinDistance,              emit_param_tag_only,    "air.min_distance",                     nullptr          },
  { ParamKind::RayMaxDistance,              emit_param_tag_only,    "air.max_distance",                     nullptr          },
  { ParamKind::RayDistance,                 emit_param_tag_only,    "air.distance",                         nullptr          },
  { ParamKind::RayFrontFacing,              emit_param_tag_only,    "air.front_facing",                     nullptr          },
  { ParamKind::RayPayload,                  emit_param_ray_payload, "air.payload",                          nullptr          },
  { ParamKind::MeshGridProperties,          emit_param_tag_only,    "air.mesh_grid_properties",             nullptr          },
  { ParamKind::MeshObject,                  emit_param_mesh_obj,    "air.mesh",                             nullptr          },
  { ParamKind::RenderTargetIn,              emit_param_rt_in,       "air.render_target",                    nullptr          },
};

struct OutputMdEntry;
using OutputMdFn = void (*)(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                            const OutputMeta &om, const OutputMdEntry &spec);

struct OutputMdEntry {
  OutputKind  kind;
  OutputMdFn  fn;
  const char *tag;
};

void emit_out_tag_only(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                       const OutputMeta &, const OutputMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
}

void emit_out_pos(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                  const OutputMeta &om, const OutputMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  if (om.invariant) n.push_back(e.md_str("air.invariant"));
}

void emit_out_semantic(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                       const OutputMeta &om, const OutputMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_str(om.semantic));
}

void emit_out_clip_dist(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                        const OutputMeta &om, const OutputMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_str("air.clip_distance_array_size"));
  n.push_back(e.md_val(e.tid_i32, e.add_i32_const(static_cast<int32_t>(om.index))));
}

void emit_out_render_target(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                            const OutputMeta &om, const OutputMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_val(e.tid_i32, e.add_i32_const(static_cast<int32_t>(om.index))));
  n.push_back(e.md_val(e.tid_i32, e.add_i32_const(static_cast<int32_t>(om.dual_src_index))));
}

void emit_out_depth_any(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                        const OutputMeta &, const OutputMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_str("air.depth_qualifier"));
  n.push_back(e.md_str("air.any"));
}

void emit_out_mesh_data(BcEmitter &e, bs_mem::Vec<uint32_t> &n,
                        const OutputMeta &om, const OutputMdEntry &spec) {
  n.push_back(e.md_str(spec.tag));
  n.push_back(e.md_val(e.tid_i32, e.add_i32_const(static_cast<int32_t>(om.index))));
  n.push_back(e.md_str(om.semantic));
}

constexpr size_t kOutputKindCount = static_cast<size_t>(OutputKind::PrimitiveCulled) + 1u;
constexpr OutputMdEntry kOutputMdTable[kOutputKindCount] = {
  { OutputKind::Position,               emit_out_pos,           "air.position"                  },
  { OutputKind::VertexOutput,           emit_out_semantic,      "air.vertex_output"             },
  { OutputKind::PointSize,              emit_out_tag_only,      "air.point_size"                },
  { OutputKind::ClipDistance,           emit_out_clip_dist,     "air.clip_distance"             },
  { OutputKind::RenderTarget,           emit_out_render_target, "air.render_target"             },
  { OutputKind::DepthAny,               emit_out_depth_any,     "air.depth"                     },
  { OutputKind::SampleMask,             emit_out_tag_only,      "air.sample_mask"               },
  { OutputKind::VisibleOutput,          emit_out_tag_only,      "air.visible_output"            },
  { OutputKind::AcceptIntersection,     emit_out_tag_only,      "air.accept_intersection"       },
  { OutputKind::IsectDistance,          emit_out_tag_only,      "air.distance"                  },
  { OutputKind::MeshVertexData,         emit_out_mesh_data,     "air.mesh_vertex_data"          },
  { OutputKind::MeshPrimitiveData,      emit_out_mesh_data,     "air.mesh_primitive_data"       },
  { OutputKind::RenderTargetArrayIndex, emit_out_tag_only,      "air.render_target_array_index" },
  { OutputKind::ViewportArrayIndex,     emit_out_tag_only,      "air.viewport_array_index"      },
  { OutputKind::PrimitiveCulled,        emit_out_tag_only,      "air.primitive_culled"          },
};

template <typename Entry, size_t N>
consteval bool verify_kind_md_table(const Entry (&tbl)[N]) {
  for (size_t i = 0; i < N; ++i) {
    if (static_cast<size_t>(tbl[i].kind) != i || !tbl[i].fn || !tbl[i].tag) return false;
  }
  return true;
}
static_assert(verify_kind_md_table(kParamMdTable), "kParamMdTable order/null drift");
static_assert(verify_kind_md_table(kOutputMdTable), "kOutputMdTable order/null drift");

uint32_t BcEmitter::emit_param_md(uint32_t arg_idx, const ParamMeta &pm) {
  bs_mem::Vec<uint32_t> n;
  n.push_back(md_val(tid_i32, add_i32_const(static_cast<int32_t>(arg_idx))));
  const size_t idx = static_cast<size_t>(pm.kind);
  if (idx < kParamKindCount) kParamMdTable[idx].fn(*this, n, pm, kParamMdTable[idx]);
  n.push_back(md_str("air.arg_type_name"));
  n.push_back(md_str(pm.type_name));
  if (!pm.arg_name.empty()) {
    n.push_back(md_str("air.arg_name"));
    n.push_back(md_str(pm.arg_name));
  }
  return md_node(n);
}

uint32_t BcEmitter::emit_output_md(const OutputMeta &om) {
  bs_mem::Vec<uint32_t> n;
  const size_t idx = static_cast<size_t>(om.kind);
  if (idx < kOutputKindCount) kOutputMdTable[idx].fn(*this, n, om, kOutputMdTable[idx]);
  n.push_back(md_str("air.arg_type_name"));
  n.push_back(md_str(om.type_name));
  if (!om.arg_name.empty()) {
    n.push_back(md_str("air.arg_name"));
    n.push_back(md_str(om.arg_name));
  }
  return md_node(n);
}

void BcEmitter::render_metadata() {
  auto m_i32 = [&](int32_t v) { return md_val(tid_i32, add_i32_const(v)); };

  const uint32_t sdk_vid = add_extra_const(
      ExtraConst{ExtraConst::Agg, tid_sdk_arr, 0, {add_i32_const(27), add_i32_const(2)}, 0});
  const uint32_t f0 = md_node({m_i32(2), md_str("SDK Version"), md_val(tid_sdk_arr, sdk_vid)});
  const uint32_t f1 = md_node({m_i32(1), md_str("wchar_size"), m_i32(4)});
  const uint32_t f2 = md_node({m_i32(7), md_str("air.max_device_buffers"), m_i32(31)});
  const uint32_t f3 = md_node({m_i32(7), md_str("air.max_constant_buffers"), m_i32(31)});
  const uint32_t f4 = md_node({m_i32(7), md_str("air.max_threadgroup_buffers"), m_i32(31)});
  const uint32_t f5 = md_node({m_i32(7), md_str("air.max_textures"), m_i32(128)});
  const uint32_t f6 = md_node({m_i32(7), md_str("air.max_read_write_textures"), m_i32(8)});
  const uint32_t f7 = md_node({m_i32(7), md_str("air.max_samplers"), m_i32(16)});
  const uint32_t air_ver = md_node({m_i32(2), m_i32(static_cast<int32_t>(mod.air_ver_minor)), m_i32(0)});
  const uint32_t lang_ver = md_node({md_str("Metal"),
                                     m_i32(static_cast<int32_t>(mod.metal_ver_major)),
                                     m_i32(static_cast<int32_t>(mod.metal_ver_minor)),
                                     m_i32(0)});
  const Function &entry = mod.funcs[entry_id.id];
  const bool preserve_inv = fn_preserves_position_invariance(entry) || (entry.float_ctrl_mask != 0u);
  const uint32_t opt0 = md_node({md_str("air.compile.denorms_disable")});
  const uint32_t opt1 = md_node({md_str(preserve_inv ? "air.compile.fast_math_disable"
                                                     : "air.compile.fast_math_enable")});
  bs_mem::Vec<uint32_t> out_mds;
  for (const OutputMeta &meta : entry.output_meta) {
    out_mds.push_back(emit_output_md(meta));
  }
  bs_mem::Vec<uint32_t> in_mds;
  bool has_rt_in = false;
  for (uint32_t i = 0; i < entry.param_meta.size(); i++) {
    if (entry.param_meta[i].kind == ParamKind::RenderTargetIn) has_rt_in = true;
    in_mds.push_back(emit_param_md(i, entry.param_meta[i]));
  }
  bs_mem::Vec<uint32_t> entry_md = {md_val(tid_entry_ptr, entry_vid),
                                    md_node(out_mds), md_node(in_mds)};
  if (entry.stage == Stage::Kernel && entry.max_wg_size > 0u) {
    entry_md.push_back(md_node({md_str("air.max_work_group_size"),
                                m_i32(static_cast<int32_t>(entry.max_wg_size))}));
  } else if (entry.stage == Stage::Intersection) {
    entry_md.push_back(md_str(entry.isect_is_bbox ? "air.bounding_box" : "air.triangle"));
    entry_md.push_back(md_str("air.instancing"));
    if (!entry.isect_is_bbox) entry_md.push_back(md_str("air.triangle_data"));
    if (entry.isect_world_space) entry_md.push_back(md_str("air.world_space_data"));
  } else if (entry.stage == Stage::Fragment && entry.early_fragment_tests) {
    entry_md.push_back(md_str("early_fragment_tests"));
  }
  const uint32_t fn_md = md_node(entry_md);

  bs_mem::Vec<uint32_t> fc_mds;
  if (uses_fc) {
    for (uint32_t i = 0; i < mod.func_constants.size(); i++) {
      const FunctionConstant &fc = mod.func_constants[i];
      const char *tname = fc.type == FcType::Bool ? "bool"
                        : fc.type == FcType::Float ? "float"
                        : fc.type == FcType::Int ? "int" : "uint";
      fc_mds.push_back(md_node({md_val(fc_ptr_tids[i], fc_global_vid[i]),
                                md_str(tname), md_str(fc.name),
                                m_i32(static_cast<int32_t>(fc.index))}));
    }
  }

  md_named("llvm.module.flags", {f0, f1, f2, f3, f4, f5, f6, f7});
  md_named("air.version", {air_ver});
  md_named("air.language_version", {lang_ver});
  bs_mem::Vec<uint32_t> comp_opts = {opt0, opt1};
  if (has_rt_in) comp_opts.push_back(md_node({md_str("air.compile.framebuffer_fetch_enable")}));
  md_named("air.compile_options", comp_opts);
  if (!fc_mds.empty()) md_named("air.function_constants", fc_mds);
  const char *stage_md = entry.stage == Stage::Vertex ? "air.vertex"
                       : entry.stage == Stage::Kernel ? "air.kernel"
                       : entry.stage == Stage::Visible ? "air.visible"
                       : entry.stage == Stage::Intersection ? "air.intersection"
                       : entry.stage == Stage::Mesh ? "air.mesh"
                       : entry.stage == Stage::Object ? "air.object"
                                                      : "air.fragment";
  md_named(stage_md, {fn_md});
}

void BcEmitter::emit_metadata_block() {
  const size_t mp = bw.enter_block(15u, 3u, 4u);
  bw.append(md);
  bw.exit_block(mp, 4u);
}

struct BcInstEmitCtx {
  uint32_t cur_vid;
  uint32_t &shuf_cursor;
  uint64_t fmf;
};

using BcInstEmitFn = bool (*)(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &ctx);

uint64_t bc_rel(const BcEmitter &em, uint32_t cur_vid, ValueId v) {
  return static_cast<uint64_t>(cur_vid - em.value_to_vid[v.id]);
}

bool emit_op_ibinop(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 2u, {bc_rel(em, c.cur_vid, ins.args[0]), bc_rel(em, c.cur_vid, ins.args[1]), llvm_binop_code(ins.op)});
  return true;
}
bool emit_op_fbinop(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  const uint64_t a0 = bc_rel(em, c.cur_vid, ins.args[0]), a1 = bc_rel(em, c.cur_vid, ins.args[1]);
  const uint64_t op = llvm_binop_code(ins.op);
  if (ins.no_fast_math || c.fmf == 0ull) em.bw.emit_record(4u, 2u, {a0, a1, op});
  else                                   em.bw.emit_record(4u, 2u, {a0, a1, op, c.fmf});
  return true;
}
bool emit_op_icmp(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 28u, {bc_rel(em, c.cur_vid, ins.args[0]), bc_rel(em, c.cur_vid, ins.args[1]), ins.pred});
  return true;
}
bool emit_op_fcmp(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  const uint64_t a0 = bc_rel(em, c.cur_vid, ins.args[0]), a1 = bc_rel(em, c.cur_vid, ins.args[1]);
  if (ins.no_fast_math || c.fmf == 0ull) em.bw.emit_record(4u, 28u, {a0, a1, ins.pred});
  else                                   em.bw.emit_record(4u, 28u, {a0, a1, ins.pred, c.fmf});
  return true;
}
bool emit_op_select(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 29u, {bc_rel(em, c.cur_vid, ins.args[1]), bc_rel(em, c.cur_vid, ins.args[2]), bc_rel(em, c.cur_vid, ins.args[0])});
  return true;
}
bool emit_op_cast(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 3u, {bc_rel(em, c.cur_vid, ins.args[0]), ins.type.id, llvm_cast_code(ins.op)});
  return true;
}
bool emit_op_extract_elem(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 6u, {bc_rel(em, c.cur_vid, ins.args[0]), bc_rel(em, c.cur_vid, ins.args[1])});
  return true;
}
bool emit_op_insert_elem(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 7u, {bc_rel(em, c.cur_vid, ins.args[0]), bc_rel(em, c.cur_vid, ins.args[1]), bc_rel(em, c.cur_vid, ins.args[2])});
  return true;
}
bool emit_op_shuffle(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  const uint32_t mvid = em.shuffle_vid[c.shuf_cursor++];
  em.bw.emit_record(4u, 8u, {bc_rel(em, c.cur_vid, ins.args[0]), bc_rel(em, c.cur_vid, ins.args[1]), static_cast<uint64_t>(c.cur_vid - mvid)});
  return true;
}
bool emit_op_extract_val(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 26u, {bc_rel(em, c.cur_vid, ins.args[0]), ins.indices[0]});
  return true;
}
bool emit_op_insert_val(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 27u, {bc_rel(em, c.cur_vid, ins.args[0]), bc_rel(em, c.cur_vid, ins.args[1]), ins.indices[0]});
  return true;
}
bool emit_op_load(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 20u, {bc_rel(em, c.cur_vid, ins.args[0]), ins.type.id, encode_align(ins.pred), 0u});
  return true;
}
bool emit_op_store(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 44u, {bc_rel(em, c.cur_vid, ins.args[0]), bc_rel(em, c.cur_vid, ins.args[1]), encode_align(ins.pred), 0u});
  return false;
}
bool emit_op_gep(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  const uint32_t ptr_base_tid = em.mod.types[em.mod.value_type(ins.args[0]).id].elem.id;
  bs_mem::Vec<uint64_t> ops = {1u /*inbounds*/, ptr_base_tid, bc_rel(em, c.cur_vid, ins.args[0])};
  for (size_t i = 1; i < ins.args.size(); i++) ops.push_back(bc_rel(em, c.cur_vid, ins.args[i]));
  em.bw.emit_record(4u, 43u, ops.data(), ops.size());
  return true;
}
bool emit_op_load_fc(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  const uint32_t gvid = em.fc_global_vid[ins.pred];
  const uint32_t align = em.mod.func_constants[ins.pred].type == FcType::Bool ? 1u : 4u;
  em.bw.emit_record(4u, 20u, {static_cast<uint64_t>(c.cur_vid - gvid), em.fc_val_tids[ins.pred], encode_align(align), 0u});
  return true;
}
bool emit_op_alloca(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &) {
  const uint32_t elem_tid = em.mod.types[ins.type.id].elem.id;
  em.bw.emit_record(4u, 19u, {elem_tid, em.tid_i32, em.alloca_one_vid, (1u << 6) | encode_align(ins.pred ? ins.pred : 4u)});
  return true;
}
bool emit_op_addr_of_tg(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  const uint32_t gvid = em.tg_global_vid[ins.pred];
  const uint32_t atid = em.tg_arr_tids[ins.pred];
  em.bw.emit_record(4u, 43u, {1u /*inbounds*/, atid, static_cast<uint64_t>(c.cur_vid - gvid),
                              static_cast<uint64_t>(c.cur_vid - em.zero_i32_vid),
                              static_cast<uint64_t>(c.cur_vid - em.zero_i32_vid)});
  return true;
}
bool emit_op_call(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  uint32_t cvid = UINT32_MAX;
  for (size_t i = 0; i < em.active_decls.size(); i++) {
    if (em.active_decls[i] == ins.callee) { cvid = em.decl_vid[i]; break; }
  }
  if (cvid == UINT32_MAX) {
    if (ins.callee == em.entry_id) cvid = em.entry_vid;
    else { em.broken = true; return false; }
  }
  const Function &cf = em.mod.funcs[ins.callee.id];
  const uint32_t pattr = cf.is_decl ? classify_air_intrinsic(cf.name) : 0u;
  const uint64_t tail_bit = (pattr != 0u) ? 1u : 0u;
  bs_mem::Vec<uint64_t> ops;
  ops.push_back(pattr);
  if (ins.pred != 0u && !ins.no_fast_math && c.fmf != 0ull) {
    ops.push_back(0x28000u | tail_bit);
    ops.push_back(c.fmf);
  } else {
    ops.push_back(0x8000u | tail_bit);
  }
  ops.push_back(cf.func_type.id);
  ops.push_back(static_cast<uint64_t>(c.cur_vid - cvid));
  for (ValueId arg : ins.args) ops.push_back(bc_rel(em, c.cur_vid, arg));
  em.bw.emit_record(4u, 34u, ops.data(), ops.size());
  return ins.result.valid();
}
bool emit_op_indirect_call(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  const TypeId ptr_ty = em.mod.value_type(ins.args[0]);
  const uint32_t fn_ty_id = em.mod.types[ptr_ty.id].elem.id;
  bs_mem::Vec<uint64_t> ops = {0u, 0x8000u, fn_ty_id};
  for (ValueId arg : ins.args) ops.push_back(bc_rel(em, c.cur_vid, arg));
  em.bw.emit_record(4u, 34u, ops.data(), ops.size());
  return ins.result.valid();
}
bool emit_op_phi(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  bs_mem::Vec<uint64_t> ops = {ins.type.id};
  for (const PhiIncoming &in : ins.phi_in) {
    const int64_t diff = static_cast<int64_t>(c.cur_vid) - static_cast<int64_t>(em.value_to_vid[in.val.id]);
    ops.push_back(BitstreamWriter::encode_svbr(diff));
    ops.push_back(in.block.id);
  }
  em.bw.emit_record(4u, 16u, ops.data(), ops.size());
  return true;
}
bool emit_op_br(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &) {
  em.bw.emit_record(4u, 11u, {ins.target0.id});
  return false;
}
bool emit_op_cond_br(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 11u, {ins.target0.id, ins.target1.id, bc_rel(em, c.cur_vid, ins.args[0])});
  return false;
}
bool emit_op_ret(BcEmitter &em, const Inst &ins, const BcInstEmitCtx &c) {
  em.bw.emit_record(4u, 10u, {bc_rel(em, c.cur_vid, ins.args[0])});
  return false;
}
bool emit_op_ret_void(BcEmitter &em, const Inst &, const BcInstEmitCtx &) {
  em.bw.emit_record(4u, 10u, {});
  return false;
}

struct BcInstEmitEntry {
  Op           op;
  BcInstEmitFn fn;
};

constexpr size_t kInstOpCount = static_cast<size_t>(Op::RetVoid) + 1u;
constexpr BcInstEmitEntry kInstEmitTable[kInstOpCount] = {
  { Op::Add,            emit_op_ibinop       },
  { Op::Sub,            emit_op_ibinop       },
  { Op::Mul,            emit_op_ibinop       },
  { Op::UDiv,           emit_op_ibinop       },
  { Op::SDiv,           emit_op_ibinop       },
  { Op::URem,           emit_op_ibinop       },
  { Op::SRem,           emit_op_ibinop       },
  { Op::Shl,            emit_op_ibinop       },
  { Op::LShr,           emit_op_ibinop       },
  { Op::AShr,           emit_op_ibinop       },
  { Op::And,            emit_op_ibinop       },
  { Op::Or,             emit_op_ibinop       },
  { Op::Xor,            emit_op_ibinop       },
  { Op::FAdd,           emit_op_fbinop       },
  { Op::FSub,           emit_op_fbinop       },
  { Op::FMul,           emit_op_fbinop       },
  { Op::FDiv,           emit_op_fbinop       },
  { Op::FRem,           emit_op_fbinop       },
  { Op::ICmp,           emit_op_icmp         },
  { Op::FCmp,           emit_op_fcmp         },
  { Op::Select,         emit_op_select       },
  { Op::Trunc,          emit_op_cast         },
  { Op::ZExt,           emit_op_cast         },
  { Op::SExt,           emit_op_cast         },
  { Op::FPToUI,         emit_op_cast         },
  { Op::FPToSI,         emit_op_cast         },
  { Op::UIToFP,         emit_op_cast         },
  { Op::SIToFP,         emit_op_cast         },
  { Op::FPTrunc,        emit_op_cast         },
  { Op::FPExt,          emit_op_cast         },
  { Op::BitCast,        emit_op_cast         },
  { Op::IntToPtr,       emit_op_cast         },
  { Op::PtrToInt,       emit_op_cast         },
  { Op::ExtractElement, emit_op_extract_elem },
  { Op::InsertElement,  emit_op_insert_elem  },
  { Op::ShuffleVector,  emit_op_shuffle      },
  { Op::ExtractValue,   emit_op_extract_val  },
  { Op::InsertValue,    emit_op_insert_val   },
  { Op::Load,           emit_op_load         },
  { Op::Store,          emit_op_store        },
  { Op::Gep,            emit_op_gep          },
  { Op::LoadFc,         emit_op_load_fc      },
  { Op::Alloca,         emit_op_alloca       },
  { Op::AddrOfTg,       emit_op_addr_of_tg   },
  { Op::Call,           emit_op_call         },
  { Op::IndirectCall,   emit_op_indirect_call},
  { Op::Phi,            emit_op_phi          },
  { Op::Br,             emit_op_br           },
  { Op::CondBr,         emit_op_cond_br      },
  { Op::Ret,            emit_op_ret          },
  { Op::RetVoid,        emit_op_ret_void     },
};
static_assert([]() consteval {
  for (size_t i = 0; i < kInstOpCount; ++i) {
    if (static_cast<size_t>(kInstEmitTable[i].op) != i) return false;
  }
  return true;
}(), "kInstEmitTable order drift");

void BcEmitter::emit_inst(const Inst &ins, uint32_t &cur_vid, uint32_t &shuf_cursor) {
  const Function &efn = mod.funcs[entry_id.id];
  const uint64_t fmf = (efn.float_ctrl_mask != 0u) ? 0ull
                     : (fn_preserves_position_invariance(efn) ? kFastMathPreserveInv : kFastMathAll);
  const size_t idx = static_cast<size_t>(ins.op);
  if (idx < kInstOpCount && kInstEmitTable[idx].fn(*this, ins, BcInstEmitCtx{cur_vid, shuf_cursor, fmf})) {
    cur_vid++;
  }
}

void BcEmitter::emit_function_block() {
  const Function &entry = mod.funcs[entry_id.id];
  uint32_t cur_vid = next_vid;
  for (ValueId pv : entry.param_values) {
    value_to_vid[pv.id] = cur_vid++;
  }
  // Pre-assign all instruction result VIDs (enables forward references in Phi nodes).
  uint32_t pre_vid = cur_vid;
  for (const BasicBlock &bb : entry.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.result.valid()) value_to_vid[ins.result.id] = pre_vid++;
    }
  }

  const size_t fp = bw.enter_block(12u, 3u, 4u);
  bw.emit_record(4u, 1u, {entry.blocks.size()});  // FUNC_CODE_DECLAREBLOCKS
  uint32_t shuf_cursor = 0u;
  for (const BasicBlock &bb : entry.blocks) {
    for (const Inst &ins : bb.insts) {
      emit_inst(ins, cur_vid, shuf_cursor);
    }
  }
  bw.exit_block(fp, 4u);
}

}  // namespace

bs_mem::Vec<uint8_t> emit_entry_bitcode(const Module &mod, FuncId entry) {
  if (!verify_entry(mod, entry)) return {};
  BcEmitter em(mod, entry);
  em.prepare();

  const uint8_t magic[4] = {'B', 'C', 0xC0u, 0xDEu};
  em.bw.write_bytes_raw(magic, 4u);

  // IDENTIFICATION_BLOCK (id=13)
  const size_t ip = em.bw.enter_block(13u, 2u, 3u);
  em.bw.emit_record_str(3u, 1u, "Apple metal version 32023.922");
  em.bw.emit_record(3u, 2u, {0u});
  em.bw.exit_block(ip, 3u);

  // MODULE_BLOCK (id=8)
  const size_t mp = em.bw.enter_block(8u, 2u, 3u);
  em.bw.emit_record(3u, 1u, {2u});  // MODULE_CODE_VERSION = 2 (STRTAB)
  em.emit_type_block();
  em.emit_paramattr_blocks();
  em.emit_globals_and_funcs();
  em.render_metadata();
  em.emit_constants_block();
  em.emit_metadata_block();
  em.emit_function_block();
  em.bw.exit_block(mp, 3u);

  // STRTAB_BLOCK (id=23)
  const size_t sp = em.bw.enter_block(23u, 2u, 3u);
  em.bw.define_blob_abbrev(3u, 1u);
  em.bw.emit_blob_abbrev(3u, 4u, reinterpret_cast<const uint8_t *>(em.strtab.data()),
                         em.strtab.size());
  em.bw.exit_block(sp, 3u);

  if (em.broken) return {};
  const bs_mem::Vec<uint8_t> raw = em.bw.take_bytes();
  const uint32_t hdr[5] = {0x0B17C0DEu, 0u, 20u, static_cast<uint32_t>(raw.size()), 0xFFFFFFFFu};
  bs_mem::Vec<uint8_t> wrapped;
  wrapped.reserve(20u + raw.size() + 16u);
  wrapped.insert(wrapped.end(), reinterpret_cast<const uint8_t *>(hdr),
                 reinterpret_cast<const uint8_t *>(hdr) + 20u);
  wrapped.insert(wrapped.end(), raw.begin(), raw.end());
  while ((wrapped.size() & 15u) != 0u) {
    wrapped.push_back(0u);
  }
  return wrapped;
}

}  // namespace bs::mir
