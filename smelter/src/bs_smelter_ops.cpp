// bs_smelter_ops.cpp: Module type/constant interning and SSA Builder helpers for Smelter.
#include "bs_smelter_compiler_internal.hpp"
#include "bs_bellows_hash.h"

#include <bit>
#include <string.h>

namespace bs::mir {

namespace {

uint32_t float_to_bits(float v) {
  return std::bit_cast<uint32_t>(v);
}

constexpr uint32_t kNoValue = UINT32_MAX;

uint64_t hash_of(const Type &t) {
  uint64_t hash = BS_HASH_FNV64_SEED;
  hash = bs_hash_fnv64_u64(hash, static_cast<uint64_t>(t.kind));
  hash = bs_hash_fnv64_u64(hash, t.bits_or_count);
  hash = bs_hash_fnv64_u64(hash, t.packed ? 1u : 0u);
  hash = bs_hash_fnv64_u64(hash, t.elem.id);
  for (TypeId field : t.fields) hash = bs_hash_fnv64_u64(hash, field.id);
  hash = bs_hash_fnv64_bytes(hash, t.name.data(), t.name.size());
  return hash;
}

uint64_t hash_of(const Constant &c) {
  uint64_t hash = BS_HASH_FNV64_SEED;
  hash = bs_hash_fnv64_u64(hash, static_cast<uint64_t>(c.kind));
  hash = bs_hash_fnv64_u64(hash, c.type.id);
  hash = bs_hash_fnv64_u64(hash, static_cast<uint64_t>(c.int_val));
  hash = bs_hash_fnv64_u64(hash, c.float_bits);
  hash = bs_hash_fnv64_u32s(hash, c.elems.data(), c.elems.size());
  return hash;
}

bool types_equal(const Type &a, const Type &b) {
  return a.kind == b.kind && a.bits_or_count == b.bits_or_count && a.packed == b.packed &&
         a.elem == b.elem && a.fields == b.fields && a.name == b.name;
}

bool consts_equal(const Constant &a, const Constant &b) {
  return a.kind == b.kind && a.type == b.type && a.int_val == b.int_val &&
         a.float_bits == b.float_bits && a.elems == b.elems;
}

// DMX-3228: a type id that is outside the module reads as no type, and its element as no type. A Builder call given
// a wrong argument then makes an instruction with no type or no operand, which verify_entry refuses: a wrong
// argument is never a crash here and never a shader that is silently wrong.
const Type *type_at(const Module &mod, TypeId t) {
  return t.valid() && t.id < mod.types.size() ? &mod.types[t.id] : nullptr;
}

TypeId elem_of(const Module &mod, TypeId t) {
  const Type *type = type_at(mod, t);
  return type ? type->elem : TypeId{};
}

// One boolean for a comparison of scalars, one per element for a comparison of vectors.
TypeId compare_type(Module &mod, ValueId lhs) {
  const Type *type = type_at(mod, mod.value_type(lhs));
  const uint32_t lanes = (type && type->kind == TypeKind::Vector) ? type->bits_or_count : 0u;
  return lanes ? mod.ty_vec(mod.ty_i1(), lanes) : mod.ty_i1();
}

}  // namespace

// Brings the indexes up to the tables: everything added since the last lookup, or everything when a table shrank.
void Module::index_tables() {
  const bool shrank = indexed_types_ > types.size() || indexed_consts_ > constants.size() ||
                      indexed_values_ > values.size();
  if (shrank) {
    type_index_.clear();
    const_index_.clear();
    const_value_.clear();
    indexed_types_ = 0;
    indexed_consts_ = 0;
    indexed_values_ = 0;
  }
  for (; indexed_types_ < types.size(); indexed_types_++) {
    type_index_.emplace(hash_of(types[indexed_types_]), static_cast<uint32_t>(indexed_types_));
  }
  for (; indexed_consts_ < constants.size(); indexed_consts_++) {
    const_index_.emplace(hash_of(constants[indexed_consts_]), static_cast<uint32_t>(indexed_consts_));
  }
  const_value_.resize(constants.size(), kNoValue);
  for (; indexed_values_ < values.size(); indexed_values_++) {
    const ValueDef &value = values[indexed_values_];
    const bool names_a_constant = value.kind == ValueKind::Constant && value.index < const_value_.size();
    if (names_a_constant && const_value_[value.index] == kNoValue) {
      const_value_[value.index] = static_cast<uint32_t>(indexed_values_);
    }
  }
}

TypeId Module::intern_type(const Type &t) {
  index_tables();
  const uint64_t hash = hash_of(t);
  const auto range = type_index_.equal_range(hash);
  for (auto it = range.first; it != range.second; ++it) {
    if (types_equal(types[it->second], t)) return TypeId{it->second};
  }
  const uint32_t id = static_cast<uint32_t>(types.size());
  types.push_back(t);
  type_index_.emplace(hash, id);
  indexed_types_ = types.size();
  return TypeId{id};
}

TypeId Module::ty_void() {
  return intern_type(Type{TypeKind::Void, 0, false, {}, {}, {}});
}

TypeId Module::ty_i1() {
  return intern_type(Type{TypeKind::Int, 1u, false, {}, {}, {}});
}

TypeId Module::ty_i8() {
  return intern_type(Type{TypeKind::Int, 8u, false, {}, {}, {}});
}

TypeId Module::ty_i16() {
  return intern_type(Type{TypeKind::Int, 16u, false, {}, {}, {}});
}

TypeId Module::ty_i32() {
  return intern_type(Type{TypeKind::Int, 32u, false, {}, {}, {}});
}

TypeId Module::ty_i64() {
  return intern_type(Type{TypeKind::Int, 64u, false, {}, {}, {}});
}

TypeId Module::ty_half() {
  return intern_type(Type{TypeKind::Half, 0, false, {}, {}, {}});
}

TypeId Module::ty_float() {
  return intern_type(Type{TypeKind::Float, 0, false, {}, {}, {}});
}

TypeId Module::ty_vec(TypeId elem, uint32_t count) {
  return intern_type(Type{TypeKind::Vector, count, false, elem, {}, {}});
}

TypeId Module::ty_array(TypeId elem, uint32_t count) {
  Type t;
  t.kind = TypeKind::Array;
  t.elem = elem;
  t.bits_or_count = count;
  return intern_type(t);
}

TypeId Module::ty_struct(const bs_mem::Vec<TypeId> &fields, bool packed) {
  return intern_type(Type{TypeKind::Struct, 0, packed, {}, fields, {}});
}

TypeId Module::ty_opaque(bs_mem::StrView name) {
  return intern_type(Type{TypeKind::OpaqueStruct, 0, false, {}, {}, bs_mem::Str(name)});
}

TypeId Module::ty_ptr(TypeId elem, uint32_t addrspace) {
  return intern_type(Type{TypeKind::Pointer, addrspace, false, elem, {}, {}});
}

TypeId Module::ty_func(TypeId ret, const bs_mem::Vec<TypeId> &params) {
  return intern_type(Type{TypeKind::Function, 0, false, ret, params, {}});
}

ValueId Module::intern_const(const Constant &c) {
  if (!c.type.valid() || c.type.id >= types.size()) return {};
  const TypeKind tk = types[c.type.id].kind;
  if (tk == TypeKind::Void || tk == TypeKind::Function) return {};
  index_tables();
  const uint64_t hash = hash_of(c);
  const auto range = const_index_.equal_range(hash);
  for (auto it = range.first; it != range.second; ++it) {
    const bool same = consts_equal(constants[it->second], c) && const_value_[it->second] != kNoValue;
    if (same) return ValueId{const_value_[it->second]};
  }
  const uint32_t cid = static_cast<uint32_t>(constants.size());
  constants.push_back(c);
  const uint32_t vid = static_cast<uint32_t>(values.size());
  values.push_back(ValueDef{ValueKind::Constant, c.type, cid});
  index_tables();
  return ValueId{vid};
}

ValueId Module::c_zero(TypeId ty) {
  return intern_const(Constant{ConstKind::Zero, ty, 0, 0, {}});
}

ValueId Module::c_undef(TypeId ty) {
  return intern_const(Constant{ConstKind::Undef, ty, 0, 0, {}});
}

ValueId Module::c_poison(TypeId ty) {
  return intern_const(Constant{ConstKind::Poison, ty, 0, 0, {}});
}

ValueId Module::c_i1(bool v) {
  return v ? intern_const(Constant{ConstKind::Int, ty_i1(), 1, 0, {}}) : c_zero(ty_i1());
}

ValueId Module::c_i8(uint8_t v) {
  return v != 0 ? intern_const(Constant{ConstKind::Int, ty_i8(), v, 0, {}}) : c_zero(ty_i8());
}

ValueId Module::c_i16(uint16_t v) {
  return v != 0 ? intern_const(Constant{ConstKind::Int, ty_i16(), v, 0, {}}) : c_zero(ty_i16());
}

ValueId Module::c_i32(int32_t v) {
  return v != 0 ? intern_const(Constant{ConstKind::Int, ty_i32(), v, 0, {}}) : c_zero(ty_i32());
}

ValueId Module::c_i64(int64_t v) {
  return v != 0 ? intern_const(Constant{ConstKind::Int, ty_i64(), v, 0, {}}) : c_zero(ty_i64());
}

ValueId Module::c_int(TypeId int_ty, int64_t v) {
  if (!int_ty.valid() || int_ty.id >= types.size() || types[int_ty.id].kind != TypeKind::Int) {
    return ValueId{};
  }
  switch (types[int_ty.id].bits_or_count) {
    case 1u:  return c_i1(v != 0);
    case 8u:  return c_i8(static_cast<uint8_t>(v));
    case 16u: return c_i16(static_cast<uint16_t>(v));
    case 32u: return c_i32(static_cast<int32_t>(v));
    case 64u: return c_i64(v);
    default:  return ValueId{};
  }
}

ValueId Module::c_half_bits(uint16_t bits) {
  return bits != 0u ? intern_const(Constant{ConstKind::Float, ty_half(), 0, bits, {}})
                    : c_zero(ty_half());
}

ValueId Module::c_float(float v) {
  const uint32_t bits = float_to_bits(v);
  return bits != 0u ? intern_const(Constant{ConstKind::Float, ty_float(), 0, bits, {}})
                    : c_zero(ty_float());
}

ValueId Module::c_f4(float x, float y, float z, float w) {
  if (float_to_bits(x) == 0u && float_to_bits(y) == 0u &&
      float_to_bits(z) == 0u && float_to_bits(w) == 0u) {
    return c_zero(ty_f4());
  }
  return c_agg(ty_f4(), {c_float(x), c_float(y), c_float(z), c_float(w)});
}

ValueId Module::c_agg(TypeId ty, const bs_mem::Vec<ValueId> &elems) {
  bs_mem::Vec<uint32_t> cids;
  cids.reserve(elems.size());
  for (ValueId v : elems) {
    const bool constant = v.valid() && v.id < values.size() && values[v.id].kind == ValueKind::Constant;
    if (!constant) return ValueId{};  // only constants make a constant (DMX-3228)
    cids.push_back(values[v.id].index);
  }
  return intern_const(Constant{ConstKind::Aggregate, ty, 0, 0, std::move(cids)});
}

uint32_t Module::add_tg_global(bs_mem::StrView name, uint32_t byte_size, uint32_t align) {
  ThreadgroupGlobal g;
  g.name = bs_mem::Str(name);
  g.byte_size = byte_size ? byte_size : 4u;
  g.align = align ? align : 4u;
  const uint32_t idx = static_cast<uint32_t>(tg_globals.size());
  tg_globals.push_back(std::move(g));
  return idx;
}

uint32_t Module::add_func_constant(uint32_t index, FcType type, bs_mem::StrView name) {
  for (uint32_t i = 0u; i < func_constants.size(); i++) {
    if (func_constants[i].index == index && func_constants[i].type == type) return i;
  }
  const uint32_t idx = static_cast<uint32_t>(func_constants.size());
  func_constants.push_back(FunctionConstant{index, type, bs_mem::Str(name)});
  return idx;
}

FuncId Module::declare_func(bs_mem::StrView name, TypeId ret,
                            const bs_mem::Vec<TypeId> &params) {
  const TypeId fty = ty_func(ret, params);
  for (uint32_t i = 0; i < funcs.size(); i++) {
    if (funcs[i].is_decl && funcs[i].name == name && funcs[i].func_type == fty) {
      return FuncId{i};
    }
  }
  Function fn;
  fn.name = bs_mem::Str(name);
  fn.is_decl = true;
  fn.func_type = fty;
  fn.ret_type = ret;
  fn.param_types = params;
  const uint32_t id = static_cast<uint32_t>(funcs.size());
  funcs.push_back(std::move(fn));
  return FuncId{id};
}

FuncId Module::add_entry(bs_mem::StrView name, Stage stage, TypeId ret,
                         const bs_mem::Vec<TypeId> &param_types,
                         const bs_mem::Vec<ParamMeta> &param_meta,
                         const bs_mem::Vec<OutputMeta> &output_meta) {
  Function fn;
  fn.name = bs_mem::Str(name);
  fn.is_decl = false;
  fn.stage = stage;
  fn.func_type = ty_func(ret, param_types);
  fn.ret_type = ret;
  fn.param_types = param_types;
  fn.param_meta = param_meta;
  fn.output_meta = output_meta;
  fn.param_values.reserve(param_types.size());
  for (uint32_t i = 0; i < param_types.size(); i++) {
    const uint32_t vid = static_cast<uint32_t>(values.size());
    values.push_back(ValueDef{ValueKind::Param, param_types[i], i});
    fn.param_values.push_back(ValueId{vid});
  }
  const uint32_t id = static_cast<uint32_t>(funcs.size());
  funcs.push_back(std::move(fn));
  return FuncId{id};
}

TypeId Module::value_type(ValueId v) const {
  return v.valid() && v.id < values.size() ? values[v.id].type : TypeId{};
}

Builder::Builder(Module &mod, FuncId fn) : mod_(mod), fn_(fn) {
  cur_bb_ = new_block();
}

BlockId Builder::new_block() {
  Function &f = mod_.funcs[fn_.id];
  const uint32_t id = static_cast<uint32_t>(f.blocks.size());
  f.blocks.emplace_back();
  return BlockId{id};
}

ValueId Builder::param(uint32_t idx) const {
  const bs_mem::Vec<ValueId> &params = mod_.funcs[fn_.id].param_values;
  return idx < params.size() ? params[idx] : ValueId{};
}

ValueId Builder::emit(Inst inst) {
  const Type *type = type_at(mod_, inst.type);
  const bool produces = type && type->kind != TypeKind::Void;
  ValueId res;
  if (produces) {
    const uint32_t vid = static_cast<uint32_t>(mod_.values.size());
    mod_.values.push_back(ValueDef{ValueKind::Inst, inst.type, 0});
    res = ValueId{vid};
    inst.result = res;
  }
  mod_.funcs[fn_.id].blocks[cur_bb_.id].insts.push_back(std::move(inst));
  return res;
}

ValueId Builder::binop(Op op, ValueId lhs, ValueId rhs, bool no_fast_math) {
  Inst ins;
  ins.op = op;
  ins.type = mod_.value_type(lhs);
  ins.no_fast_math = no_fast_math;
  ins.args = {lhs, rhs};
  return emit(std::move(ins));
}

ValueId Builder::icmp(ICmpPred pred, ValueId lhs, ValueId rhs) {
  Inst ins;
  ins.op = Op::ICmp;
  ins.type = compare_type(mod_, lhs);
  ins.pred = static_cast<uint32_t>(pred);
  ins.args = {lhs, rhs};
  return emit(std::move(ins));
}

ValueId Builder::fcmp(FCmpPred pred, ValueId lhs, ValueId rhs, bool no_fast_math) {
  Inst ins;
  ins.op = Op::FCmp;
  ins.type = compare_type(mod_, lhs);
  ins.pred = static_cast<uint32_t>(pred);
  ins.no_fast_math = no_fast_math;
  ins.args = {lhs, rhs};
  return emit(std::move(ins));
}

ValueId Builder::select(ValueId cond, ValueId tval, ValueId fval) {
  Inst ins;
  ins.op = Op::Select;
  ins.type = mod_.value_type(tval);
  ins.args = {cond, tval, fval};
  return emit(std::move(ins));
}

ValueId Builder::cast(Op op, ValueId val, TypeId dst_ty) {
  Inst ins;
  ins.op = op;
  ins.type = dst_ty;
  ins.args = {val};
  return emit(std::move(ins));
}

ValueId Builder::coerce_int(ValueId val, TypeId dst_ty, bool is_signed) {
  const TypeId src_ty = mod_.value_type(val);
  if (!src_ty.valid() || !dst_ty.valid() || src_ty == dst_ty) return val;
  const Type *st = type_at(mod_, src_ty);
  const Type *dt = type_at(mod_, dst_ty);
  if (!st || !dt) return val;
  const Type *se = st;
  const Type *de = dt;
  if (st->kind == TypeKind::Vector || dt->kind == TypeKind::Vector) {
    if (st->kind != TypeKind::Vector || dt->kind != TypeKind::Vector ||
        st->bits_or_count != dt->bits_or_count) return val;
    se = type_at(mod_, st->elem);
    de = type_at(mod_, dt->elem);
  }
  if (!se || !de || se->kind != TypeKind::Int || de->kind != TypeKind::Int) return val;
  if (se->bits_or_count == de->bits_or_count) return val;
  if (se->bits_or_count > de->bits_or_count) return cast(Op::Trunc, val, dst_ty);
  return cast(is_signed ? Op::SExt : Op::ZExt, val, dst_ty);
}

ValueId Builder::coerce_float(ValueId val, TypeId dst_ty) {
  const TypeId src_ty = mod_.value_type(val);
  if (!src_ty.valid() || !dst_ty.valid() || src_ty == dst_ty) return val;
  const Type *st = type_at(mod_, src_ty);
  const Type *dt = type_at(mod_, dst_ty);
  if (!st || !dt) return val;
  const Type *se = st;
  const Type *de = dt;
  if (st->kind == TypeKind::Vector || dt->kind == TypeKind::Vector) {
    if (st->kind != TypeKind::Vector || dt->kind != TypeKind::Vector ||
        st->bits_or_count != dt->bits_or_count) return val;
    se = type_at(mod_, st->elem);
    de = type_at(mod_, dt->elem);
  }
  const bool s_fp = (se && (se->kind == TypeKind::Half || se->kind == TypeKind::Float));
  const bool d_fp = (de && (de->kind == TypeKind::Half || de->kind == TypeKind::Float));
  if (!s_fp || !d_fp || se->kind == de->kind) return val;
  return (se->kind == TypeKind::Float) ? cast(Op::FPTrunc, val, dst_ty) : cast(Op::FPExt, val, dst_ty);
}

ValueId Builder::coerce_to_i32(ValueId val, bool is_signed) {
  return coerce_int(val, mod_.ty_i32(), is_signed);
}

ValueId Builder::coerce_to_i16(ValueId val, bool is_signed) {
  return coerce_int(val, mod_.ty_i16(), is_signed);
}

ValueId Builder::coerce_bool(ValueId val) {
  const TypeId src_ty = mod_.value_type(val);
  const Type *st = type_at(mod_, src_ty);
  if (!st) return val;
  if (st->kind == TypeKind::Int) {
    if (st->bits_or_count == 1u) return val;
    return icmp(ICmpPred::Ne, val, mod_.c_zero(src_ty));
  }
  if (st->kind == TypeKind::Vector) {
    const Type *se = type_at(mod_, st->elem);
    if (se && se->kind == TypeKind::Int) {
      if (se->bits_or_count == 1u) return val;
      return icmp(ICmpPred::Ne, val, mod_.c_zero(src_ty));
    }
  }
  return val;
}

ValueId Builder::extract_elt_dyn(ValueId vec, ValueId idx) {
  Inst ins;
  ins.op = Op::ExtractElement;
  ins.type = elem_of(mod_, mod_.value_type(vec));
  ins.args = {vec, idx};
  return emit(std::move(ins));
}

ValueId Builder::insert_elt_dyn(ValueId vec, ValueId elt, ValueId idx) {
  Inst ins;
  ins.op = Op::InsertElement;
  ins.type = mod_.value_type(vec);
  ins.args = {vec, elt, idx};
  return emit(std::move(ins));
}

ValueId Builder::extract_elt(ValueId vec, uint32_t idx) {
  return extract_elt_dyn(vec, mod_.c_i32(static_cast<int32_t>(idx)));
}

ValueId Builder::insert_elt(ValueId vec, ValueId elt, uint32_t idx) {
  return insert_elt_dyn(vec, elt, mod_.c_i32(static_cast<int32_t>(idx)));
}

ValueId Builder::shuffle(ValueId v0, ValueId v1, const bs_mem::Vec<uint32_t> &mask) {
  Inst ins;
  ins.op = Op::ShuffleVector;
  const TypeId elem = elem_of(mod_, mod_.value_type(v0));
  ins.type = elem.valid() ? mod_.ty_vec(elem, static_cast<uint32_t>(mask.size())) : TypeId{};
  ins.args = {v0, v1};
  ins.indices = mask;
  return emit(std::move(ins));
}

ValueId Builder::extract_val(ValueId agg, uint32_t idx) {
  Inst ins;
  ins.op = Op::ExtractValue;
  const Type *at = type_at(mod_, mod_.value_type(agg));
  const bool is_struct = at && at->kind == TypeKind::Struct;
  if (is_struct && idx < at->fields.size()) ins.type = at->fields[idx];
  if (at && !is_struct) ins.type = at->elem;
  ins.args = {agg};
  ins.indices = {idx};
  return emit(std::move(ins));
}

ValueId Builder::insert_val(ValueId agg, ValueId val, uint32_t idx) {
  Inst ins;
  ins.op = Op::InsertValue;
  ins.type = mod_.value_type(agg);
  ins.args = {agg, val};
  ins.indices = {idx};
  return emit(std::move(ins));
}

ValueId Builder::gep(TypeId elem_ty, ValueId ptr, const bs_mem::Vec<ValueId> &indices) {
  Inst ins;
  ins.op = Op::Gep;
  const Type *pointer = type_at(mod_, mod_.value_type(ptr));
  ins.type = pointer ? mod_.ty_ptr(elem_ty, pointer->bits_or_count) : TypeId{};
  ins.args.reserve(1u + indices.size());
  ins.args.push_back(ptr);
  ins.args.insert(ins.args.end(), indices.begin(), indices.end());
  return emit(std::move(ins));
}

ValueId Builder::load(ValueId ptr, uint32_t align) {
  Inst ins;
  ins.op = Op::Load;
  ins.type = elem_of(mod_, mod_.value_type(ptr));
  ins.pred = align;
  ins.args = {ptr};
  return emit(std::move(ins));
}

void Builder::store(ValueId ptr, ValueId val, uint32_t align) {
  Inst ins;
  ins.op = Op::Store;
  ins.type = mod_.ty_void();
  ins.pred = align;
  ins.args = {ptr, val};
  emit(std::move(ins));
}

ValueId Builder::alloca_entry(TypeId elem_ty, uint32_t align) {
  Inst ins;
  ins.op = Op::Alloca;
  ins.type = mod_.ty_ptr(elem_ty, 0u);
  ins.pred = align ? align : 4u;
  const uint32_t vid = static_cast<uint32_t>(mod_.values.size());
  mod_.values.push_back(ValueDef{ValueKind::Inst, ins.type, 0});
  ins.result = ValueId{vid};
  auto &entry_insts = mod_.funcs[fn_.id].blocks[0].insts;
  size_t pos = 0u;
  while (pos < entry_insts.size() &&
         (entry_insts[pos].op == Op::Phi || entry_insts[pos].op == Op::Alloca ||
          entry_insts[pos].op == Op::Call)) {
    pos++;
  }
  entry_insts.insert(entry_insts.begin() + static_cast<ptrdiff_t>(pos), std::move(ins));
  return ValueId{vid};
}

ValueId Builder::addr_of_tg(uint32_t tg_index) {
  Inst ins;
  ins.op = Op::AddrOfTg;
  ins.type = mod_.ty_ptr(mod_.ty_i8(), 3u);
  ins.pred = tg_index;
  return emit(std::move(ins));
}

ValueId Builder::load_fc(uint32_t fc_index) {
  Inst ins;
  ins.op = Op::LoadFc;
  FcType ft = (fc_index < mod_.func_constants.size()) ? mod_.func_constants[fc_index].type : FcType::UInt;
  ins.type = (ft == FcType::Bool) ? mod_.ty_i8() : (ft == FcType::Float) ? mod_.ty_float() : mod_.ty_i32();
  ins.pred = fc_index;
  return emit(std::move(ins));
}

ValueId Builder::call(FuncId callee, const bs_mem::Vec<ValueId> &args, bool fast_math) {
  Inst ins;
  ins.op = Op::Call;
  ins.type = callee.valid() && callee.id < mod_.funcs.size() ? mod_.funcs[callee.id].ret_type : TypeId{};
  ins.callee = callee;
  ins.pred = fast_math ? 1u : 0u;
  ins.args = args;
  return emit(std::move(ins));
}

ValueId Builder::call_entry(FuncId callee, const bs_mem::Vec<ValueId> &args, bool fast_math) {
  Inst ins;
  ins.op = Op::Call;
  ins.type = callee.valid() && callee.id < mod_.funcs.size() ? mod_.funcs[callee.id].ret_type : TypeId{};
  ins.callee = callee;
  ins.pred = fast_math ? 1u : 0u;
  ins.args = args;
  ValueId res{};
  if (ins.type.valid() && ins.type != mod_.ty_void()) {
    const uint32_t vid = static_cast<uint32_t>(mod_.values.size());
    mod_.values.push_back(ValueDef{ValueKind::Inst, ins.type, 0});
    ins.result = ValueId{vid};
    res = ins.result;
  }
  auto &entry_insts = mod_.funcs[fn_.id].blocks[0].insts;
  size_t pos = 0u;
  while (pos < entry_insts.size() &&
         (entry_insts[pos].op == Op::Phi || entry_insts[pos].op == Op::Alloca ||
          entry_insts[pos].op == Op::Call)) {
    pos++;
  }
  entry_insts.insert(entry_insts.begin() + static_cast<ptrdiff_t>(pos), std::move(ins));
  return res;
}

ValueId Builder::indirect_call(ValueId fn_ptr, const bs_mem::Vec<ValueId> &args) {
  Inst ins;
  ins.op = Op::IndirectCall;
  const Type *pt = type_at(mod_, mod_.value_type(fn_ptr));
  const Type *ft = (pt && pt->kind == TypeKind::Pointer) ? type_at(mod_, pt->elem) : nullptr;
  ins.type = (ft && ft->kind == TypeKind::Function) ? ft->elem : TypeId{};
  ins.args.reserve(1u + args.size());
  ins.args.push_back(fn_ptr);
  for (ValueId a : args) ins.args.push_back(a);
  return emit(std::move(ins));
}

ValueId Builder::phi(TypeId ty, const bs_mem::Vec<PhiIncoming> &incoming) {
  Inst ins;
  ins.op = Op::Phi;
  ins.type = ty;
  ins.phi_in = incoming;
  return emit(std::move(ins));
}

void Builder::br(BlockId dst) {
  Inst ins;
  ins.op = Op::Br;
  ins.type = mod_.ty_void();
  ins.target0 = dst;
  emit(std::move(ins));
}

void Builder::cond_br(ValueId cond, BlockId true_bb, BlockId false_bb) {
  Inst ins;
  ins.op = Op::CondBr;
  ins.type = mod_.ty_void();
  ins.target0 = true_bb;
  ins.target1 = false_bb;
  ins.args = {cond};
  emit(std::move(ins));
}

void Builder::ret(ValueId val) {
  Inst ins;
  ins.op = Op::Ret;
  ins.type = mod_.ty_void();
  ins.args = {val};
  emit(std::move(ins));
}

void Builder::ret_void() {
  Inst ins;
  ins.op = Op::RetVoid;
  ins.type = mod_.ty_void();
  emit(std::move(ins));
}

ValueId Builder::make_f4(ValueId x, ValueId y, ValueId z, ValueId w) {
  ValueId v = insert_elt(mod_.c_undef(mod_.ty_f4()), x, 0u);
  v = insert_elt(v, y, 1u);
  v = insert_elt(v, z, 2u);
  return insert_elt(v, w, 3u);
}

ValueId Builder::make_f3(ValueId x, ValueId y, ValueId z) {
  ValueId v = insert_elt(mod_.c_undef(mod_.ty_f3()), x, 0u);
  v = insert_elt(v, y, 1u);
  return insert_elt(v, z, 2u);
}

ValueId Builder::make_f2(ValueId x, ValueId y) {
  ValueId v = insert_elt(mod_.c_undef(mod_.ty_f2()), x, 0u);
  return insert_elt(v, y, 1u);
}

ValueId Builder::air_unary(bs_mem::StrView name, ValueId x, bool fast) {
  const TypeId ty = mod_.value_type(x);
  const FuncId fn = mod_.declare_func(name, ty, {ty});
  return call(fn, {x}, fast);
}

ValueId Builder::air_binary(bs_mem::StrView name, ValueId a, ValueId b, bool fast) {
  const TypeId ty = mod_.value_type(a);
  const FuncId fn = mod_.declare_func(name, ty, {ty, ty});
  return call(fn, {a, b}, fast);
}

ValueId Builder::sample_2d_lod(ValueId tex, ValueId samp, ValueId uv2, ValueId explicit_lod) {
  return sample_2d_ext(tex, samp, uv2, mod_.c_zero(mod_.ty_i2()), true, explicit_lod, mod_.c_float(0.0f));
}

ValueId Builder::sample_2d_ext(ValueId tex, ValueId samp, ValueId uv2, ValueId offset_i2,
                               bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_f4(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_texture_2d.v4f32", ret,
      {mod_.ty_tex2d_ptr(), mod_.ty_sampler_ptr(), mod_.ty_f2(), mod_.ty_i1(),
       mod_.ty_i2(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, uv2, mod_.c_i1(true), offset_i2,
                          mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

ValueId Builder::sample_2d_array_ext(ValueId tex, ValueId samp, ValueId uv2, ValueId slice_i32,
                                     ValueId offset_i2, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_f4(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_texture_2d_array.v4f32", ret,
      {mod_.ty_tex2d_array_ptr(), mod_.ty_sampler_ptr(), mod_.ty_f2(), mod_.ty_i32(),
       mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, uv2, slice_i32, mod_.c_i1(true), offset_i2,
                          mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

namespace {

bool sv_starts_with(bs_mem::StrView s, bs_mem::StrView prefix) {
  return s.size() >= prefix.size() && s.substr(0u, prefix.size()) == prefix;
}

bool sv_contains(bs_mem::StrView s, bs_mem::StrView needle) {
  if (needle.size() == 0u || s.size() < needle.size()) return false;
  for (size_t i = 0u; i + needle.size() <= s.size(); i++) {
    if (s.substr(i, needle.size()) == needle) return true;
  }
  return false;
}

ValueId emit_sample_cube_impl(Module &mod, Builder &b, ValueId tex, ValueId samp, ValueId dir3,
                              bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod.ty_struct({mod.ty_f4(), mod.ty_i8()}, false);
  const FuncId fn = mod.declare_func(
      "air.sample_texture_cube.v4f32", ret,
      {mod.ty_texcube_ptr(), mod.ty_sampler_ptr(), mod.ty_f3(), mod.ty_i1(),
       mod.ty_float(), mod.ty_float(), mod.ty_i32()});
  ValueId res = b.call(fn, {tex, samp, dir3, mod.c_i1(explicit_lod), lod_or_bias, min_lod,
                            mod.c_i32(0)}, false);
  return b.extract_val(res, 0u);
}

ValueId emit_sample_3d_impl(Module &mod, Builder &b, ValueId tex, ValueId samp, ValueId uvw3,
                            bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod.ty_struct({mod.ty_f4(), mod.ty_i8()}, false);
  const FuncId fn = mod.declare_func(
      "air.sample_texture_3d.v4f32", ret,
      {mod.ty_tex3d_ptr(), mod.ty_sampler_ptr(), mod.ty_f3(), mod.ty_i1(),
       mod.ty_i3(), mod.ty_i1(), mod.ty_float(), mod.ty_float(), mod.ty_i32()});
  ValueId res = b.call(fn, {tex, samp, uvw3, mod.c_i1(true), mod.c_zero(mod.ty_i3()),
                            mod.c_i1(explicit_lod), lod_or_bias, min_lod, mod.c_i32(0)}, false);
  return b.extract_val(res, 0u);
}

void emit_air_barrier_impl(Module &mod, Builder &b, bs_mem::StrView name,
                           uint32_t flags, uint32_t order, uint32_t scope) {
  /* Canonical target-neutral 3-arg (flags, order, scope); smelter_apply_target lowers AIR < 2.9 to 2-arg. */
  const FuncId fn = mod.declare_func(name, mod.ty_void(), {mod.ty_i32(), mod.ty_i32(), mod.ty_i32()});
  b.call(fn, {mod.c_i32((int32_t)flags), mod.c_i32((int32_t)order), mod.c_i32((int32_t)scope)}, false);
}

ValueId emit_bit_intr_impl(Module &mod, Builder &b, bs_mem::StrView base, ValueId val, bool with_zero_undef) {
  const TypeId ty = mod.value_type(val);
  if (!ty.valid() || ty.id >= mod.types.size() || mod.types[ty.id].kind != TypeKind::Int) return ValueId{};
  bs_mem::Str nm(base);
  nm += bs_mem::to_str(mod.types[ty.id].bits_or_count);
  if (with_zero_undef) {
    const FuncId fn = mod.declare_func(nm, ty, {ty, mod.ty_i1()});
    return b.call(fn, {val, mod.c_i1(false)}, false);
  }
  const FuncId fn = mod.declare_func(nm, ty, {ty});
  return b.call(fn, {val}, false);
}

}  // namespace

uint32_t classify_air_intrinsic(bs_mem::StrView name) {
  static constexpr const char *kPurePfx[] = {
    "air.fast_", "air.dot.", "air.convert.", "air.clamp.", "air.fabs.", "air.fmin.", "air.fmax.",
    "air.fma.", "air.floor.", "air.ceil.", "air.rint.", "air.trunc.", "air.fract.",
    "air.sin.", "air.cos.", "air.tan.", "air.asin.", "air.acos.", "air.atan.", "air.atan2.",
    "air.sinh.", "air.cosh.", "air.tanh.", "air.asinh.", "air.acosh.", "air.atanh.",
    "air.exp.", "air.exp2.", "air.log.", "air.log2.", "air.pow.", "air.powr.", "air.sqrt.", "air.rsqrt.",
    "air.ldexp.", "air.popcount.", "air.clz.", "air.ctz.", "air.bitreverse.", "air.reverse_bits.", "air.pack.", "air.unpack.",
    "air.abs.", "air.smin.", "air.umin.", "air.smax.", "air.umax.", "air.mul24.",
  };
  static constexpr const char *kPureExact[] = {
    "air.get_read_sampler", "air.get_sample_position.v2f32", "air.get_null_intersection_function_table",
  };
  static constexpr const char *kSamplePfx[] = {
    "air.sample_texture_", "air.sample_depth_", "air.sample_compare_depth_",
    "air.calculate_clamped_lod_", "air.calculate_unclamped_lod_", "air.gather_",
  };
  static constexpr const char *kRoPfx[] = {
    "air.read_texture_", "air.read_depth_", "air.get_width_", "air.get_height_", "air.get_depth_",
    "air.get_array_size_", "air.get_num_mipmaps_", "air.get_num_mip_levels_", "air.get_num_samples_",
    "air.interpolate_",
  };
  static constexpr const char *kRoNonConvPfx[] = {
    "air.is_null_texture_", "air.is_null_depth_",
    "air.is_null_instance_acceleration_structure",
  };
  for (const char *p : kPurePfx)   if (sv_starts_with(name, p)) return 2u;
  for (const char *s : kPureExact) if (name == s) return 2u;
  for (const char *p : kSamplePfx) if (sv_starts_with(name, p)) return 5u;
  if (sv_contains(name, ".device_coherent.")) return 0u;
  for (const char *p : kRoNonConvPfx) if (sv_starts_with(name, p)) return 7u;
  for (const char *p : kRoPfx)     if (sv_starts_with(name, p)) return 3u;
  if (name == "air.get_function_pointer_visible_function_table") return 3u;
  if (sv_starts_with(name, "air.dfdx") || sv_starts_with(name, "air.dfdy") || sv_starts_with(name, "air.fwidth")) return 4u;
  if (name == "air.wg.barrier" || name == "air.simdgroup.barrier" ||
      sv_starts_with(name, "air.simd_") || sv_starts_with(name, "air.quad_")) return 6u;
  if (name == "air.discard_fragment") return 8u;
  return 0u;
}

bool is_air_barrier_intrinsic(bs_mem::StrView name) {
  return name == "air.wg.barrier" || name == "air.simdgroup.barrier" ||
         name == "air.atomic.fence" || sv_starts_with(name, "air.fence_texture_");
}

uint32_t expected_air_sync_atomic_arity(bs_mem::StrView name, uint8_t air_ver_minor) {
  const bool air29 = (air_ver_minor >= 9u);
  if (name == "air.wg.barrier" || name == "air.simdgroup.barrier") {
    return air29 ? 3u : 2u;
  }
  if (sv_starts_with(name, "air.atomic.global.") || sv_starts_with(name, "air.atomic.local.")) {
    if (sv_contains(name, ".load."))    return air29 ? 5u : 4u;
    if (sv_contains(name, ".cmpxchg.")) return air29 ? 8u : 7u;
    return air29 ? 6u : 5u;
  }
  return 0u;
}

ValueId Builder::sample_1d(ValueId tex, ValueId samp, ValueId u_f32) {
  const TypeId ret = mod_.ty_struct({mod_.ty_f4(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_texture_1d.v4f32", ret,
      {mod_.ty_tex1d_ptr(), mod_.ty_sampler_ptr(), mod_.ty_float(), mod_.ty_i1(),
       mod_.ty_i32(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, u_f32, mod_.c_i1(false), mod_.c_i32(0),
                          mod_.c_i1(false), mod_.c_float(0.0f), mod_.c_float(0.0f), mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

ValueId Builder::sample_cube_array(ValueId tex, ValueId samp, ValueId dir3, ValueId slice_i32,
                                   bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_f4(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_texture_cube_array.v4f32", ret,
      {mod_.ty_texcube_array_ptr(), mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_i32(),
       mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, dir3, slice_i32, mod_.c_i1(explicit_lod),
                          lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

ValueId Builder::sample_tex_generic(uint32_t dim, bool arrayed, uint8_t elem_kind, ValueId tex, ValueId samp,
                                    ValueId coord, ValueId slice_i32, bool has_off, ValueId offset_v,
                                    bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId tptr = mod_.value_type(tex);
  const TypeId vty = (elem_kind != 0u) ? mod_.ty_i4() : mod_.ty_f4();
  const TypeId ret = mod_.ty_struct({vty, mod_.ty_i8()}, false);
  const char *esuf = (elem_kind == 2u) ? ".s.v4i32" : (elem_kind == 1u) ? ".u.v4i32" : ".v4f32";
  if (dim == 0u) {
    ValueId off1 = (has_off && offset_v.valid() && mod_.value_type(offset_v) == mod_.ty_i32()) ? offset_v : mod_.c_i32(0);
    if (!arrayed) {
      const FuncId fn = mod_.declare_func(
          bs_mem::Str("air.sample_texture_1d") + esuf, ret,
          {tptr, mod_.ty_sampler_ptr(), mod_.ty_float(), mod_.ty_i1(), mod_.ty_i32(),
           mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
      return extract_val(call(fn, {tex, samp, coord, mod_.c_i1(has_off), off1,
                                   mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false), 0u);
    }
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_1d_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_float(), mod_.ty_i32(), mod_.ty_i1(), mod_.ty_i32(),
         mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, slice_i32, mod_.c_i1(has_off), off1,
                                 mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 1u) {
    ValueId off2 = (has_off && offset_v.valid() && mod_.value_type(offset_v) == mod_.ty_i2()) ? offset_v : mod_.c_zero(mod_.ty_i2());
    if (!arrayed) {
      const FuncId fn = mod_.declare_func(
          bs_mem::Str("air.sample_texture_2d") + esuf, ret,
          {tptr, mod_.ty_sampler_ptr(), mod_.ty_f2(), mod_.ty_i1(), mod_.ty_i2(),
           mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
      return extract_val(call(fn, {tex, samp, coord, mod_.c_i1(true), off2,
                                   mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false), 0u);
    }
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_2d_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f2(), mod_.ty_i32(), mod_.ty_i1(), mod_.ty_i2(),
         mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, slice_i32, mod_.c_i1(true), off2,
                                 mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 2u) {
    ValueId off3 = (has_off && offset_v.valid() && mod_.value_type(offset_v) == mod_.ty_i3()) ? offset_v : mod_.c_zero(mod_.ty_i3());
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_3d") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_i1(), mod_.ty_i3(),
         mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, mod_.c_i1(true), off3,
                                 mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 3u) {
    if (!arrayed) {
      const FuncId fn = mod_.declare_func(
          bs_mem::Str("air.sample_texture_cube") + esuf, ret,
          {tptr, mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
      return extract_val(call(fn, {tex, samp, coord, mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false), 0u);
    }
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_cube_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_i32(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, slice_i32, mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false), 0u);
  }
  return {};
}

ValueId Builder::sample_depth_generic(uint32_t dim, bool arrayed, bool is_compare, bool has_grad, ValueId dtex,
                                      ValueId samp, ValueId coord, ValueId slice_i32, ValueId dref,
                                      ValueId dx, ValueId dy, ValueId offset_i2,
                                      bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  if (dim != 1u && dim != 3u) return {};
  const TypeId tptr = mod_.value_type(dtex);
  const TypeId ret = mod_.ty_struct({mod_.ty_float(), mod_.ty_i8()}, false);
  bs_mem::Str nm = is_compare ? "air.sample_compare_depth_" : "air.sample_depth_";
  nm += (dim == 1u) ? (arrayed ? "2d_array" : "2d") : (arrayed ? "cube_array" : "cube");
  if (has_grad) nm += "_grad";
  nm += ".f32";
  TypeId cty = (dim == 1u) ? mod_.ty_f2() : mod_.ty_f3();
  bs_mem::Vec<TypeId> pts = {tptr, mod_.ty_sampler_ptr(), mod_.ty_i32(), cty};
  bs_mem::Vec<ValueId> args = {dtex, samp, mod_.c_i32(1), coord};
  if (arrayed) { pts.push_back(mod_.ty_i32()); args.push_back(slice_i32); }
  if (is_compare) { pts.push_back(mod_.ty_float()); args.push_back(dref); }
  if (has_grad) {
    pts.insert(pts.end(), {cty, cty, mod_.ty_float()});
    args.insert(args.end(), {dx, dy, min_lod});
    if (dim == 1u) { pts.insert(pts.end(), {mod_.ty_i1(), mod_.ty_i2()}); args.insert(args.end(), {mod_.c_i1(true), offset_i2}); }
  } else {
    if (dim == 1u) { pts.insert(pts.end(), {mod_.ty_i1(), mod_.ty_i2()}); args.insert(args.end(), {mod_.c_i1(true), offset_i2}); }
    pts.insert(pts.end(), {mod_.ty_i1(), mod_.ty_float(), mod_.ty_float()});
    args.insert(args.end(), {mod_.c_i1(explicit_lod), lod_or_bias, min_lod});
  }
  pts.push_back(mod_.ty_i32());
  args.push_back(mod_.c_i32(0));
  return extract_val(call(mod_.declare_func(nm, ret, pts), args, false), 0u);
}

ValueId Builder::query_lod_tex(uint32_t dim, bool arrayed, bool is_depth, ValueId tex, ValueId samp, ValueId coord) {
  if (dim == 0u) return mod_.c_zero(mod_.ty_f2());
  const char *kind_s = is_depth ? "depth_" : "texture_";
  const char *dim_s = (dim == 1u) ? (arrayed ? "2d_array" : "2d")
                    : (dim == 2u) ? "3d"
                    : (dim == 3u) ? (arrayed ? "cube_array" : "cube") : nullptr;
  if (!dim_s) return {};
  const TypeId tptr = mod_.value_type(tex);
  const TypeId cty = (dim == 1u) ? mod_.ty_f2() : mod_.ty_f3();
  bs_mem::Str suf = bs_mem::Str(kind_s) + dim_s;
  const FuncId f_cl = mod_.declare_func(bs_mem::Str("air.calculate_clamped_lod_") + suf, mod_.ty_float(),
                                        {tptr, mod_.ty_sampler_ptr(), cty, mod_.ty_i32()});
  const FuncId f_un = mod_.declare_func(bs_mem::Str("air.calculate_unclamped_lod_") + suf, mod_.ty_float(),
                                        {tptr, mod_.ty_sampler_ptr(), cty, mod_.ty_i32()});
  ValueId cl = call(f_cl, {tex, samp, coord, mod_.c_i32(0)}, true);
  ValueId un = call(f_un, {tex, samp, coord, mod_.c_i32(0)}, true);
  return make_f2(cl, un);
}

ValueId Builder::sample_grad(uint32_t dim, bool arrayed, ValueId tex, ValueId samp, ValueId coord,
                             ValueId slice_i32, ValueId ddx, ValueId ddy, ValueId min_lod,
                             ValueId offset_ivec, uint8_t elem_kind) {
  if (dim == 0u) {
    return sample_tex_generic(0u, arrayed, elem_kind, tex, samp, coord, slice_i32,
                              offset_ivec.valid() && mod_.value_type(offset_ivec) == mod_.ty_i32(),
                              offset_ivec, true, mod_.c_float(0.0f), min_lod);
  }
  const TypeId vty = (elem_kind != 0u) ? mod_.ty_i4() : mod_.ty_f4();
  const TypeId ret = mod_.ty_struct({vty, mod_.ty_i8()}, false);
  const char *esuf = (elem_kind == 2u) ? ".s.v4i32" : (elem_kind == 1u) ? ".u.v4i32" : ".v4f32";
  const TypeId tptr = mod_.value_type(tex);
  if (dim == 1u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_2d_grad") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f2(), mod_.ty_f2(), mod_.ty_f2(),
         mod_.ty_float(), mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, ddx, ddy, min_lod, mod_.c_i1(true), offset_ivec, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 1u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_2d_array_grad") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f2(), mod_.ty_i32(), mod_.ty_f2(), mod_.ty_f2(),
         mod_.ty_float(), mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, slice_i32, ddx, ddy, min_lod, mod_.c_i1(true), offset_ivec, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 2u) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_3d_grad") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_f3(), mod_.ty_f3(),
         mod_.ty_float(), mod_.ty_i1(), mod_.ty_i3(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, ddx, ddy, min_lod, mod_.c_i1(true), offset_ivec, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 3u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_cube_grad") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_f3(), mod_.ty_f3(), mod_.ty_float(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, ddx, ddy, min_lod, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 3u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.sample_texture_cube_array_grad") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_i32(), mod_.ty_f3(), mod_.ty_f3(), mod_.ty_float(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, slice_i32, ddx, ddy, min_lod, mod_.c_i32(0)}, false), 0u);
  }
  return {};
}

ValueId Builder::gather_tex(uint32_t dim, bool arrayed, bool is_depth, uint32_t elem_kind,
                            ValueId tex, ValueId samp, ValueId coord, ValueId slice_i32,
                            ValueId comp_or_dref, ValueId offset_i2) {
  const TypeId tptr = mod_.value_type(tex);
  if (is_depth) {
    const TypeId ret = mod_.ty_struct({mod_.ty_f4(), mod_.ty_i8()}, false);
    if (dim == 1u && !arrayed) {
      const FuncId fn = mod_.declare_func(
          "air.gather_compare_depth_2d.f32", ret,
          {tptr, mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f2(), mod_.ty_float(),
           mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i32()});
      return extract_val(call(fn, {tex, samp, mod_.c_i32(1), coord, comp_or_dref,
                                   mod_.c_i1(true), offset_i2, mod_.c_i32(0)}, false), 0u);
    }
    if (dim == 1u && arrayed) {
      const FuncId fn = mod_.declare_func(
          "air.gather_compare_depth_2d_array.f32", ret,
          {tptr, mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f2(), mod_.ty_i32(), mod_.ty_float(),
           mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i32()});
      return extract_val(call(fn, {tex, samp, mod_.c_i32(1), coord, slice_i32, comp_or_dref,
                                   mod_.c_i1(true), offset_i2, mod_.c_i32(0)}, false), 0u);
    }
    if (dim == 3u && !arrayed) {
      const FuncId fn = mod_.declare_func(
          "air.gather_compare_depth_cube.f32", ret,
          {tptr, mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f3(), mod_.ty_float(), mod_.ty_i32()});
      return extract_val(call(fn, {tex, samp, mod_.c_i32(1), coord, comp_or_dref, mod_.c_i32(0)}, false), 0u);
    }
    if (dim == 3u && arrayed) {
      const FuncId fn = mod_.declare_func(
          "air.gather_compare_depth_cube_array.f32", ret,
          {tptr, mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f3(), mod_.ty_i32(), mod_.ty_float(), mod_.ty_i32()});
      return extract_val(call(fn, {tex, samp, mod_.c_i32(1), coord, slice_i32, comp_or_dref, mod_.c_i32(0)}, false), 0u);
    }
    return {};
  }
  const TypeId vty = (elem_kind != 0u) ? mod_.ty_i4() : mod_.ty_f4();
  const TypeId ret = mod_.ty_struct({vty, mod_.ty_i8()}, false);
  const char *esuf = (elem_kind == 2u) ? ".s.v4i32" : (elem_kind == 1u) ? ".u.v4i32" : ".v4f32";
  if (dim == 1u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.gather_texture_2d") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f2(), mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, mod_.c_i1(true), offset_i2, comp_or_dref, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 1u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.gather_texture_2d_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f2(), mod_.ty_i32(), mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, slice_i32, mod_.c_i1(true), offset_i2, comp_or_dref, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 3u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.gather_texture_cube") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, comp_or_dref, mod_.c_i32(0)}, false), 0u);
  }
  if (dim == 3u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.gather_texture_cube_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_f3(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, samp, coord, slice_i32, comp_or_dref, mod_.c_i32(0)}, false), 0u);
  }
  return {};
}

ValueId Builder::read_tex_generic(uint32_t dim, bool arrayed, bool is_ms, uint32_t elem_kind, uint32_t tex_access,
                                  ValueId tex, ValueId coord, ValueId slice_or_sample, ValueId extra_sample, ValueId lod_i32,
                                  bool dev_coherent) {
  const FuncId get_rs = mod_.declare_func("air.get_read_sampler", mod_.ty_sampler_ptr(), {});
  ValueId rs = call(get_rs, {}, false);
  const TypeId tptr = mod_.value_type(tex);
  const TypeId vty = (elem_kind != 0u) ? mod_.ty_i4() : mod_.ty_f4();
  const TypeId ret = mod_.ty_struct({vty, mod_.ty_i8()}, false);
  const bs_mem::Str esuf = bs_mem::Str((dev_coherent && !is_ms) ? ".device_coherent" : "") +
      ((elem_kind == 2u) ? ".s.v4i32" : (elem_kind == 1u) ? ".u.v4i32" : ".v4f32");
  ValueId acc = mod_.c_i32((int32_t)tex_access);

  if (dim == 0u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_1d") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, mod_.c_i32(0), acc}, false), 0u);
  }
  if (dim == 0u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_1d_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, slice_or_sample, mod_.c_i32(0), acc}, false), 0u);
  }
  if (dim == 5u) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_buffer_1d") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, acc}, false), 0u);
  }
  if (dim == 1u && is_ms && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_2d_ms") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, slice_or_sample, acc}, false), 0u);
  }
  if (dim == 1u && is_ms && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_2d_ms_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, slice_or_sample, extra_sample, acc}, false), 0u);
  }
  if (dim == 1u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_2d") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i2(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, mod_.c_zero(mod_.ty_i2()), lod_i32, acc}, false), 0u);
  }
  if (dim == 1u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_2d_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, slice_or_sample, mod_.c_zero(mod_.ty_i2()), lod_i32, acc}, false), 0u);
  }
  if (dim == 2u) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_3d") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i3(), mod_.ty_i3(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, mod_.c_zero(mod_.ty_i3()), lod_i32, acc}, false), 0u);
  }
  if (dim == 3u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_cube") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, slice_or_sample, lod_i32, acc}, false), 0u);
  }
  if (dim == 3u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.read_texture_cube_array") + esuf, ret,
        {tptr, mod_.ty_sampler_ptr(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32()});
    return extract_val(call(fn, {tex, rs, coord, slice_or_sample, extra_sample, lod_i32, acc}, false), 0u);
  }
  return {};
}

void Builder::write_tex_generic(uint32_t dim, bool arrayed, uint32_t elem_kind, uint32_t tex_access,
                                ValueId tex, ValueId coord, ValueId slice_i32, ValueId extra_slice,
                                ValueId color_v4, ValueId lod_i32, bool dev_coherent) {
  const TypeId tptr = mod_.value_type(tex);
  const TypeId vty = (elem_kind != 0u) ? mod_.ty_i4() : mod_.ty_f4();
  const bs_mem::Str esuf = bs_mem::Str(dev_coherent ? ".device_coherent" : "") +
      ((elem_kind == 2u) ? ".s.v4i32" : (elem_kind == 1u) ? ".u.v4i32" : ".v4f32");
  ValueId acc = mod_.c_i32((int32_t)tex_access);

  if (dim == 0u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.write_texture_1d") + esuf, mod_.ty_void(),
        {tptr, mod_.ty_i32(), vty, mod_.ty_i32(), mod_.ty_i32()});
    call(fn, {tex, coord, color_v4, mod_.c_i32(0), acc}, false);
  } else if (dim == 0u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.write_texture_1d_array") + esuf, mod_.ty_void(),
        {tptr, mod_.ty_i32(), mod_.ty_i32(), vty, mod_.ty_i32(), mod_.ty_i32()});
    call(fn, {tex, coord, slice_i32, color_v4, mod_.c_i32(0), acc}, false);
  } else if (dim == 5u) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.write_texture_buffer_1d") + esuf, mod_.ty_void(),
        {tptr, mod_.ty_i32(), vty, mod_.ty_i32()});
    call(fn, {tex, coord, color_v4, acc}, false);
  } else if (dim == 1u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.write_texture_2d") + esuf, mod_.ty_void(),
        {tptr, mod_.ty_i2(), vty, mod_.ty_i32(), mod_.ty_i32()});
    call(fn, {tex, coord, color_v4, lod_i32, acc}, false);
  } else if (dim == 1u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.write_texture_2d_array") + esuf, mod_.ty_void(),
        {tptr, mod_.ty_i2(), mod_.ty_i32(), vty, mod_.ty_i32(), mod_.ty_i32()});
    call(fn, {tex, coord, slice_i32, color_v4, lod_i32, acc}, false);
  } else if (dim == 2u) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.write_texture_3d") + esuf, mod_.ty_void(),
        {tptr, mod_.ty_i3(), vty, mod_.ty_i32(), mod_.ty_i32()});
    call(fn, {tex, coord, color_v4, lod_i32, acc}, false);
  } else if (dim == 3u && !arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.write_texture_cube") + esuf, mod_.ty_void(),
        {tptr, mod_.ty_i2(), mod_.ty_i32(), vty, mod_.ty_i32(), mod_.ty_i32()});
    call(fn, {tex, coord, slice_i32, color_v4, lod_i32, acc}, false);
  } else if (dim == 3u && arrayed) {
    const FuncId fn = mod_.declare_func(
        bs_mem::Str("air.write_texture_cube_array") + esuf, mod_.ty_void(),
        {tptr, mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32(), vty, mod_.ty_i32(), mod_.ty_i32()});
    call(fn, {tex, coord, slice_i32, extra_slice, color_v4, lod_i32, acc}, false);
  }
}

void Builder::fence_tex_generic(uint32_t dim, bool arrayed, ValueId tex) {
  struct FenceSpec { uint8_t dim; bool arrayed; const char *name; };
  static constexpr FenceSpec kFenceTbl[] = {
    { 0u, false, "air.fence_texture_1d"         },
    { 0u, true,  "air.fence_texture_1d_array"   },
    { 1u, false, "air.fence_texture_2d"         },
    { 1u, true,  "air.fence_texture_2d_array"   },
    { 2u, false, "air.fence_texture_3d"         },
    { 3u, false, "air.fence_texture_cube"       },
    { 3u, true,  "air.fence_texture_cube_array" },
    { 5u, false, "air.fence_texture_buffer_1d"  },
  };
  const bool arr = (dim == 2u || dim == 5u) ? false : arrayed;
  for (const FenceSpec &fs : kFenceTbl) {
    if (fs.dim == dim && fs.arrayed == arr) {
      const FuncId fn = mod_.declare_func(fs.name, mod_.ty_void(), {mod_.value_type(tex)});
      call(fn, {tex}, false);
      return;
    }
  }
}

ValueId Builder::tex_query_i32(bs_mem::StrView fn_name, ValueId tex, ValueId lod_or_invalid) {
  const TypeId tptr = mod_.value_type(tex);
  if (lod_or_invalid.valid()) {
    const FuncId fn = mod_.declare_func(fn_name, mod_.ty_i32(), {tptr, mod_.ty_i32()});
    return call(fn, {tex, lod_or_invalid}, false);
  }
  const FuncId fn = mod_.declare_func(fn_name, mod_.ty_i32(), {tptr});
  return call(fn, {tex}, false);
}

ValueId Builder::sample_cube(ValueId tex, ValueId samp, ValueId dir3,
                             ValueId lod_bias, ValueId min_lod) {
  return emit_sample_cube_impl(mod_, *this, tex, samp, dir3, false, lod_bias, min_lod);
}

ValueId Builder::sample_cube_lod(ValueId tex, ValueId samp, ValueId dir3, ValueId explicit_lod) {
  return emit_sample_cube_impl(mod_, *this, tex, samp, dir3, true, explicit_lod, mod_.c_float(0.0f));
}

ValueId Builder::sample_3d(ValueId tex, ValueId samp, ValueId uvw3,
                           ValueId lod_bias, ValueId min_lod) {
  return emit_sample_3d_impl(mod_, *this, tex, samp, uvw3, false, lod_bias, min_lod);
}

ValueId Builder::sample_3d_lod(ValueId tex, ValueId samp, ValueId uvw3, ValueId explicit_lod) {
  return emit_sample_3d_impl(mod_, *this, tex, samp, uvw3, true, explicit_lod, mod_.c_float(0.0f));
}

ValueId Builder::read_2d(ValueId tex, ValueId coord_i2, ValueId lod_i32) {
  const FuncId get_rs = mod_.declare_func("air.get_read_sampler", mod_.ty_sampler_ptr(), {});
  ValueId rs = call(get_rs, {}, false);
  const TypeId ret = mod_.ty_struct({mod_.ty_f4(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.read_texture_2d.v4f32", ret,
      {mod_.ty_tex2d_ptr(), mod_.ty_sampler_ptr(), mod_.ty_i2(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, rs, coord_i2, mod_.c_zero(mod_.ty_i2()), lod_i32, mod_.c_i32(1)}, false);
  return extract_val(res, 0u);
}

void Builder::write_2d(ValueId tex, ValueId coord_i2, ValueId color_f4, ValueId lod_i32) {
  const FuncId fn = mod_.declare_func(
      "air.write_texture_2d.v4f32", mod_.ty_void(),
      {mod_.ty_tex2d_ptr(), mod_.ty_i2(), mod_.ty_f4(), mod_.ty_i32(), mod_.ty_i32()});
  call(fn, {tex, coord_i2, color_f4, lod_i32, mod_.c_i32(2)}, false);
}

ValueId Builder::read_2d_int(ValueId tex, ValueId coord_i2, ValueId lod_i32, bool is_signed, uint32_t tex_access) {
  const FuncId get_rs = mod_.declare_func("air.get_read_sampler", mod_.ty_sampler_ptr(), {});
  ValueId rs = call(get_rs, {}, false);
  const TypeId ret = mod_.ty_struct({mod_.ty_i4(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      is_signed ? "air.read_texture_2d.s.v4i32" : "air.read_texture_2d.u.v4i32", ret,
      {mod_.ty_tex2d_ptr(), mod_.ty_sampler_ptr(), mod_.ty_i2(), mod_.ty_i2(), mod_.ty_i32(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, rs, coord_i2, mod_.c_zero(mod_.ty_i2()), lod_i32, mod_.c_i32((int32_t)tex_access)}, false);
  return extract_val(res, 0u);
}

void Builder::write_2d_int(ValueId tex, ValueId coord_i2, ValueId color_i4, ValueId lod_i32, bool is_signed) {
  const FuncId fn = mod_.declare_func(
      is_signed ? "air.write_texture_2d.s.v4i32" : "air.write_texture_2d.u.v4i32", mod_.ty_void(),
      {mod_.ty_tex2d_ptr(), mod_.ty_i2(), mod_.ty_i4(), mod_.ty_i32(), mod_.ty_i32()});
  call(fn, {tex, coord_i2, color_i4, lod_i32, mod_.c_i32(3)}, false);
}

ValueId Builder::sample_depth_2d_ext(ValueId tex, ValueId samp, ValueId uv2, ValueId offset_i2,
                                     bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_float(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_depth_2d.f32", ret,
      {mod_.ty_depth2d_ptr(), mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f2(), mod_.ty_i1(),
       mod_.ty_i2(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, mod_.c_i32(1), uv2, mod_.c_i1(true), offset_i2,
                          mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

ValueId Builder::sample_compare_depth_2d_ext(ValueId tex, ValueId samp, ValueId uv2, ValueId dref, ValueId offset_i2,
                                             bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_float(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_compare_depth_2d.f32", ret,
      {mod_.ty_depth2d_ptr(), mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f2(), mod_.ty_float(),
       mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, mod_.c_i32(1), uv2, dref, mod_.c_i1(true), offset_i2,
                          mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

ValueId Builder::sample_depth_2d_array(ValueId tex, ValueId samp, ValueId uv2, ValueId slice_i32, ValueId offset_i2,
                                       bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_float(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_depth_2d_array.f32", ret,
      {mod_.ty_depth2d_array_ptr(), mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f2(), mod_.ty_i32(),
       mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, mod_.c_i32(1), uv2, slice_i32, mod_.c_i1(true), offset_i2,
                          mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

ValueId Builder::sample_compare_depth_2d_array(ValueId tex, ValueId samp, ValueId uv2, ValueId slice_i32, ValueId dref,
                                               ValueId offset_i2, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_float(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_compare_depth_2d_array.f32", ret,
      {mod_.ty_depth2d_array_ptr(), mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f2(), mod_.ty_i32(),
       mod_.ty_float(), mod_.ty_i1(), mod_.ty_i2(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, mod_.c_i32(1), uv2, slice_i32, dref, mod_.c_i1(true), offset_i2,
                          mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

ValueId Builder::sample_compare_depth_cube(ValueId tex, ValueId samp, ValueId dir3, ValueId dref,
                                           bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_float(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_compare_depth_cube.f32", ret,
      {mod_.ty_depthcube_ptr(), mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f3(),
       mod_.ty_float(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, mod_.c_i32(1), dir3, dref,
                          mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

ValueId Builder::sample_compare_depth_cube_array(ValueId tex, ValueId samp, ValueId dir3, ValueId slice_i32, ValueId dref,
                                                 bool explicit_lod, ValueId lod_or_bias, ValueId min_lod) {
  const TypeId ret = mod_.ty_struct({mod_.ty_float(), mod_.ty_i8()}, false);
  const FuncId fn = mod_.declare_func(
      "air.sample_compare_depth_cube_array.f32", ret,
      {mod_.ty_depthcube_array_ptr(), mod_.ty_sampler_ptr(), mod_.ty_i32(), mod_.ty_f3(), mod_.ty_i32(),
       mod_.ty_float(), mod_.ty_i1(), mod_.ty_float(), mod_.ty_float(), mod_.ty_i32()});
  ValueId res = call(fn, {tex, samp, mod_.c_i32(1), dir3, slice_i32, dref,
                          mod_.c_i1(explicit_lod), lod_or_bias, min_lod, mod_.c_i32(0)}, false);
  return extract_val(res, 0u);
}

void Builder::wg_barrier(uint32_t flags, uint32_t order, uint32_t scope) {
  emit_air_barrier_impl(mod_, *this, "air.wg.barrier", flags, order, scope);
}

void Builder::simdgroup_barrier(uint32_t flags, uint32_t order, uint32_t scope) {
  emit_air_barrier_impl(mod_, *this, "air.simdgroup.barrier", flags, order, scope);
}

void Builder::atomic_fence(uint32_t mem_flags, uint32_t order, uint32_t scope) {
  const FuncId fn = mod_.declare_func("air.atomic.fence", mod_.ty_void(),
                                      {mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32()});
  call(fn, {mod_.c_i32((int32_t)mem_flags), mod_.c_i32((int32_t)order), mod_.c_i32((int32_t)scope)}, false);
}

/* Canonical target-neutral AIR 2.9 atomic forms (..., order, scope, mem_flags=0, i1 volatile);
 * smelter_apply_target drops mem_flags right before i1 when targeting AIR < 2.9. */
ValueId Builder::atomic_load_i32(ValueId ptr_i32, uint32_t addrspace, uint32_t scope) {
  const bs_mem::Str nm = (addrspace == 3u) ? "air.atomic.local.load.i32" : "air.atomic.global.load.i32";
  const FuncId fn = mod_.declare_func(nm, mod_.ty_i32(),
                                      {mod_.value_type(ptr_i32), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i1()});
  return call(fn, {ptr_i32, mod_.c_i32(0), mod_.c_i32((int32_t)scope), mod_.c_i32(0), mod_.c_i1(true)}, false);
}

void Builder::atomic_store_i32(ValueId ptr_i32, uint32_t addrspace, ValueId val_i32, uint32_t scope) {
  const bs_mem::Str nm = (addrspace == 3u) ? "air.atomic.local.store.i32" : "air.atomic.global.store.i32";
  const FuncId fn = mod_.declare_func(nm, mod_.ty_void(),
                                      {mod_.value_type(ptr_i32), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i1()});
  call(fn, {ptr_i32, val_i32, mod_.c_i32(0), mod_.c_i32((int32_t)scope), mod_.c_i32(0), mod_.c_i1(true)}, false);
}

ValueId Builder::atomic_rmw_i32(bs_mem::StrView op_suffix, ValueId ptr_i32, uint32_t addrspace,
                                ValueId val_i32, uint32_t scope) {
  bs_mem::Str nm = (addrspace == 3u) ? "air.atomic.local." : "air.atomic.global.";
  nm.append(op_suffix);
  const FuncId fn = mod_.declare_func(nm, mod_.ty_i32(),
                                      {mod_.value_type(ptr_i32), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i1()});
  return call(fn, {ptr_i32, val_i32, mod_.c_i32(0), mod_.c_i32((int32_t)scope), mod_.c_i32(0), mod_.c_i1(true)}, false);
}

ValueId Builder::atomic_rmw_f32(bs_mem::StrView op_suffix, ValueId ptr_f32, uint32_t addrspace,
                                ValueId val_f32, uint32_t scope) {
  bs_mem::Str nm = (addrspace == 3u) ? "air.atomic.local." : "air.atomic.global.";
  nm.append(op_suffix);
  const FuncId fn = mod_.declare_func(nm, mod_.ty_float(),
                                      {mod_.value_type(ptr_f32), mod_.ty_float(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i1()});
  return call(fn, {ptr_f32, val_f32, mod_.c_i32(0), mod_.c_i32((int32_t)scope), mod_.c_i32(0), mod_.c_i1(true)}, true);
}

ValueId Builder::atomic_cmpxchg_i32(ValueId ptr_i32, uint32_t addrspace, ValueId expected_i32,
                                    ValueId desired_i32, uint32_t scope) {
  ValueId slot = alloca_entry(mod_.ty_i32(), 4u);
  store(slot, expected_i32, 4u);
  const bs_mem::Str nm = (addrspace == 3u) ? "air.atomic.local.cmpxchg.weak.i32" : "air.atomic.global.cmpxchg.weak.i32";
  const FuncId fn = mod_.declare_func(
      nm, mod_.ty_i32(),
      {mod_.value_type(ptr_i32), mod_.ty_ptr(mod_.ty_i32(), 0u), mod_.ty_i32(),
       mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_i1()});
  BlockId loop_bb = new_block();
  BlockId done_bb = new_block();
  br(loop_bb);
  set_block(loop_bb);
  ValueId ret = call(fn, {ptr_i32, slot, desired_i32, mod_.c_i32(0), mod_.c_i32(0),
                          mod_.c_i32((int32_t)scope), mod_.c_i32(0), mod_.c_i1(true)}, false);
  ValueId cur = load(slot, 4u);
  /* Weak CAS can fail spuriously while leaving *slot == expected; retry until success or mismatch. */
  ValueId failed = icmp(ICmpPred::Ne, ret, expected_i32);
  ValueId spurious = icmp(ICmpPred::Eq, cur, expected_i32);
  ValueId retry = binop(Op::And, failed, spurious);
  cond_br(retry, loop_bb, done_bb);
  set_block(done_bb);
  return cur;
}

ValueId Builder::simd_is_first() {
  const FuncId fn = mod_.declare_func("air.simd_is_first", mod_.ty_i1(), {});
  return call(fn, {}, false);
}

ValueId Builder::simd_is_helper_thread() {
  const FuncId fn = mod_.declare_func("air.simd_is_helper_thread", mod_.ty_i1(), {});
  return call(fn, {}, false);
}

ValueId Builder::simd_all(ValueId cond_i1) {
  const FuncId fn = mod_.declare_func("air.simd_all", mod_.ty_i1(), {mod_.ty_i1()});
  return call(fn, {cond_i1}, false);
}

ValueId Builder::simd_any(ValueId cond_i1) {
  const FuncId fn = mod_.declare_func("air.simd_any", mod_.ty_i1(), {mod_.ty_i1()});
  return call(fn, {cond_i1}, false);
}

ValueId Builder::simd_ballot(ValueId cond_i1) {
  const FuncId fn = mod_.declare_func("air.simd_ballot.i64", mod_.ty_i64(), {mod_.ty_i1()});
  return call(fn, {cond_i1}, false);
}

ValueId Builder::simd_unary(bs_mem::StrView op_prefix, bs_mem::StrView suffix, ValueId val) {
  const TypeId ty = mod_.value_type(val);
  bs_mem::Str nm(op_prefix);
  nm.append(suffix);
  const FuncId fn = mod_.declare_func(nm, ty, {ty});
  return call(fn, {val}, false);
}

ValueId Builder::simd_lane_op(bs_mem::StrView op_prefix, bs_mem::StrView suffix, ValueId val, ValueId lane_i16) {
  const TypeId ty = mod_.value_type(val);
  bs_mem::Str nm(op_prefix);
  nm.append(suffix);
  const FuncId fn = mod_.declare_func(nm, ty, {ty, mod_.ty_i16()});
  return call(fn, {val, lane_i16}, false);
}

ValueId Builder::quad_shuffle_xor(bs_mem::StrView suffix, ValueId val, ValueId mask_i16) {
  return simd_lane_op("air.quad_shuffle_xor.", suffix, val, mask_i16);
}

ValueId Builder::bit_popcount(ValueId val) {
  return emit_bit_intr_impl(mod_, *this, "air.popcount.i", val, false);
}

ValueId Builder::bit_reverse(ValueId val) {
  return emit_bit_intr_impl(mod_, *this, "air.reverse_bits.i", val, false);
}

ValueId Builder::bit_ctz(ValueId val) {
  return emit_bit_intr_impl(mod_, *this, "air.ctz.i", val, true);
}

ValueId Builder::bit_clz(ValueId val) {
  return emit_bit_intr_impl(mod_, *this, "air.clz.i", val, true);
}

ValueId Builder::bit_popcount_i32(ValueId val_i32) { return bit_popcount(val_i32); }
ValueId Builder::bit_ctz_i32(ValueId val_i32) { return bit_ctz(val_i32); }
ValueId Builder::bit_clz_i32(ValueId val_i32) { return bit_clz(val_i32); }

void Builder::discard_fragment() {
  const FuncId fn = mod_.declare_func("air.discard_fragment", mod_.ty_void(), {});
  call(fn, {}, false);
}

void Builder::mesh_set_grid_props(ValueId mgp, ValueId tgs_i3) {
  const FuncId fn = mod_.declare_func("air.set_threadgroups_per_grid_mesh_properties",
                                      mod_.ty_void(), {mod_.ty_mgp_ptr(), mod_.ty_i3()});
  call(fn, {mgp, tgs_i3}, false);
}

void Builder::mesh_set_prim_count(ValueId mesh, ValueId cnt_i32) {
  const FuncId fn = mod_.declare_func("air.set_primitive_count_mesh",
                                      mod_.ty_void(), {mod_.ty_mesh_ptr(), mod_.ty_i32()});
  call(fn, {mesh, cnt_i32}, false);
}

void Builder::mesh_set_position(ValueId mesh, ValueId vidx_i32, ValueId pos_f4) {
  const FuncId fn = mod_.declare_func("air.set_position_mesh",
                                      mod_.ty_void(), {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_f4()});
  call(fn, {mesh, vidx_i32, pos_f4}, false);
}

void Builder::mesh_set_point_size(ValueId mesh, ValueId vidx_i32, ValueId psize_f32) {
  const FuncId fn = mod_.declare_func("air.set_point_size_mesh",
                                      mod_.ty_void(), {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_float()});
  call(fn, {mesh, vidx_i32, psize_f32}, false);
}

void Builder::mesh_set_clip_distance(ValueId mesh, ValueId plane_i32, ValueId vidx_i32, ValueId val_f32) {
  const FuncId fn = mod_.declare_func("air.set_clip_distance_mesh",
                                      mod_.ty_void(), {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_i32(), mod_.ty_float()});
  call(fn, {mesh, plane_i32, vidx_i32, val_f32}, false);
}

void Builder::mesh_set_index(ValueId mesh, ValueId idx_pos_i32, ValueId vidx_i8) {
  const FuncId fn = mod_.declare_func("air.set_index_mesh",
                                      mod_.ty_void(), {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_i8()});
  call(fn, {mesh, idx_pos_i32, vidx_i8}, false);
}

void Builder::mesh_set_vtx_data(bs_mem::StrView suffix, ValueId mesh, uint32_t attr_idx,
                                ValueId vidx_i32, ValueId val) {
  bs_mem::Str nm = "air.set_vertex_data_mesh.";
  nm.append(suffix);
  const FuncId fn = mod_.declare_func(nm, mod_.ty_void(),
                                      {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_i32(), mod_.value_type(val)});
  call(fn, {mesh, mod_.c_i32((int32_t)attr_idx), vidx_i32, val}, false);
}

void Builder::mesh_set_prim_data(bs_mem::StrView suffix, ValueId mesh, uint32_t attr_idx,
                                 ValueId pidx_i32, ValueId val) {
  bs_mem::Str nm = "air.set_primitive_data_mesh.";
  nm.append(suffix);
  const FuncId fn = mod_.declare_func(nm, mod_.ty_void(),
                                      {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_i32(), mod_.value_type(val)});
  call(fn, {mesh, mod_.c_i32((int32_t)attr_idx), pidx_i32, val}, false);
}

void Builder::mesh_set_layer(ValueId mesh, ValueId pidx_i32, ValueId layer_i32) {
  const FuncId fn = mod_.declare_func("air.set_render_target_array_index_mesh.i32",
                                      mod_.ty_void(), {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_i32()});
  call(fn, {mesh, pidx_i32, layer_i32}, false);
}

void Builder::mesh_set_viewport(ValueId mesh, ValueId pidx_i32, ValueId vp_i32) {
  const FuncId fn = mod_.declare_func("air.set_viewport_array_index_mesh.i32",
                                      mod_.ty_void(), {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_i32()});
  call(fn, {mesh, pidx_i32, vp_i32}, false);
}

void Builder::mesh_set_culled(ValueId mesh, ValueId pidx_i32, ValueId cull_i1) {
  const FuncId fn = mod_.declare_func("air.set_primitive_culled_mesh",
                                      mod_.ty_void(), {mod_.ty_mesh_ptr(), mod_.ty_i32(), mod_.ty_i1()});
  call(fn, {mesh, pidx_i32, cull_i1}, false);
}

ValueId Builder::get_sample_position(ValueId sample_id_i32) {
  const FuncId fn = mod_.declare_func("air.get_sample_position.v2f32",
                                      mod_.ty_f2(), {mod_.ty_i32(), mod_.ty_i32()});
  return call(fn, {sample_id_i32, mod_.c_i32(0)}, false);
}

ValueId Builder::interp_frag_in(ValueId interp_ptr, TypeId val_ty, uint8_t mode, bool nopersp, ValueId arg) {
  static constexpr const char *kModeStr[4] = { "center", "centroid", "sample", "offset" };
  if (!interp_ptr.valid() || !val_ty.valid() || val_ty.id >= mod_.types.size() || mode > 3u) return {};
  const Type &t = mod_.types[val_ty.id];
  const bool is_vec = (t.kind == TypeKind::Vector);
  const Type *etp = is_vec ? type_at(mod_, t.elem) : &t;
  if (!etp) return {};
  const Type &et = *etp;
  const char *es = (et.kind == TypeKind::Half) ? "f16" : (et.kind == TypeKind::Float) ? "f32" : nullptr;
  if (!es) return {};
  bs_mem::Str suf = is_vec ? (bs_mem::Str("v") + bs_mem::to_str(t.bits_or_count) + es) : bs_mem::Str(es);
  bs_mem::Str nm = bs_mem::Str("air.interpolate_") + kModeStr[mode] +
                   (nopersp ? "_no_perspective." : "_perspective.") + suf;
  bs_mem::Vec<TypeId> pty = { mod_.ty_interpolant_ptr() };
  bs_mem::Vec<ValueId> av = { interp_ptr };
  if (mode == 2u) { pty.push_back(mod_.ty_i32()); av.push_back(coerce_to_i32(arg)); }
  else if (mode == 3u) { pty.push_back(mod_.ty_f2()); av.push_back(arg); }
  const FuncId fn = mod_.declare_func(nm, val_ty, pty);
  return call(fn, av, false);
}

bool fn_preserves_position_invariance(const Function &fn) {
  if (fn.stage == Stage::Vertex || fn.stage == Stage::Mesh) return true;
  for (const OutputMeta &om : fn.output_meta) {
    if (om.kind == OutputKind::Position && om.invariant) return true;
  }
  return false;
}

ValueId extract_vec_elem(Module &mod, Builder &b, ValueId vec, int32_t comp, ValueId dyn_comp) {
  if (!vec.valid()) return vec;
  const Type *vtp = type_at(mod, mod.value_type(vec));
  if (!vtp) return vec;
  const Type &vt = *vtp;
  if (comp >= 0) {
    if (vt.kind != TypeKind::Vector) return vec;
    if (static_cast<uint32_t>(comp) >= vt.bits_or_count) return mod.c_zero(vt.elem);
    return b.extract_elt(vec, static_cast<uint32_t>(comp));
  }
  if (dyn_comp.valid()) {
    const uint32_t vc = (vt.kind == TypeKind::Vector) ? vt.bits_or_count : 1u;
    if (vt.kind != TypeKind::Vector || vc <= 1u) return vec;
    const ValueId iv = b.coerce_to_i32(dyn_comp);
    ValueId ev = b.extract_elt(vec, 0u);
    for (uint32_t k = 1u; k < vc; k++) {
      ev = b.select(b.icmp(ICmpPred::Eq, iv, mod.c_i32(static_cast<int32_t>(k))), b.extract_elt(vec, k), ev);
    }
    return ev;
  }
  return vec;
}

}  // namespace bs::mir
