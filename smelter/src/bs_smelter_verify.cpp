// bs_mir_verify.cpp: checks an entry function before it is serialized (DMX-0580, DMX-3227). The bitcode writer
// numbers values in the order instructions are emitted and writes each operand as a distance back from its user, so
// a malformed function would serialize as wrong bitcode rather than fail. Metal's loader is no backstop: it accepts
// a branch on a non-boolean, an element index past its vector, an illegal cast and a use its definition does not
// reach, and two of those then draw (RESEARCH_DATA/RES_2026-11-21_subsystem-audit-findings). This refuses them first.
#include "bs_smelter_compiler_internal.hpp"

namespace bs::mir {

namespace {

constexpr int32_t kNotHere = -1;  // a value of another function
constexpr int32_t kAlways = -2;   // a constant or one of this entry's parameters: defined everywhere
constexpr uint32_t kHalfBits = 16u;
constexpr uint32_t kFloatBits = 32u;
constexpr uint32_t kPointerBits = 64u;

bool is_float_kind(TypeKind k) {
  return k == TypeKind::Float || k == TypeKind::Half;
}

bool is_terminator(Op op) {
  return op == Op::Br || op == Op::CondBr || op == Op::Ret || op == Op::RetVoid;
}

bool is_binop(Op op) {
  return op <= Op::FRem;
}

bool is_float_binop(Op op) {
  return op >= Op::FAdd && op <= Op::FRem;
}

bool is_cast(Op op) {
  return op >= Op::Trunc && op <= Op::PtrToInt;
}

// How many operands the instruction takes, or -1 when the count varies (Call, Gep, Phi).
int32_t operand_count(Op op) {
  if (is_binop(op) || op == Op::ICmp || op == Op::FCmp) return 2;
  switch (op) {
    case Op::Select:
    case Op::InsertElement: return 3;
    case Op::ExtractElement:
    case Op::ShuffleVector:
    case Op::InsertValue:
    case Op::Store: return 2;
    case Op::Call:
    case Op::IndirectCall:
    case Op::Gep:
    case Op::Phi: return -1;
    case Op::LoadFc:
    case Op::Alloca:
    case Op::AddrOfTg:
    case Op::Br:
    case Op::RetVoid: return 0;
    default: return 1;  // casts, ExtractValue, Load, CondBr, Ret
  }
}

struct Verifier {
  const Module &mod;
  const Function &fn;
  bs_mem::Vec<int32_t> defined_at;           // per Module value: its place among this entry's results
  bs_mem::Vec<uint32_t> block_of;            // per Module value this entry defines: the block that defines it
  bs_mem::Vec<bs_mem::Vec<uint32_t>> preds;  // per block: the blocks that branch to it
  bs_mem::Vec<bool> reachable;               // per block: whether the entry block leads to it
  bs_mem::Vec<uint64_t> dominators;          // per block, `words` words: bit d is set when block d dominates it
  size_t words = 0;
  VerifyErrCode err_code = VerifyErrCode::None;
  uint32_t cur_block = UINT32_MAX;
  uint32_t cur_inst = UINT32_MAX;
  uint32_t cur_op = 0u;
  bs_mem::Str why;

  bool fail(VerifyErrCode code, const char *what) {
    if (why.empty()) {
      err_code = code;
      if (cur_block != UINT32_MAX && cur_inst != UINT32_MAX) {
        why = "bb#" + bs_mem::to_str(cur_block) + " i#" + bs_mem::to_str(cur_inst) +
              " op=" + bs_mem::to_str(cur_op) + ": " + what;
      } else if (cur_block != UINT32_MAX) {
        why = "bb#" + bs_mem::to_str(cur_block) + ": " + what;
      } else {
        why = what;
      }
    }
    return false;
  }

  // Only after tables_ok(): every id these read is inside its table.
  TypeId type_of(ValueId v) const { return mod.values[v.id].type; }
  const Type &shape(TypeId t) const { return mod.types[t.id]; }
  const Type &shape_of(ValueId v) const { return shape(type_of(v)); }
  const Type &scalar_of(TypeId t) const { return shape(t).kind == TypeKind::Vector ? shape(shape(t).elem) : shape(t); }
  uint32_t lanes_of(TypeId t) const { return shape(t).kind == TypeKind::Vector ? shape(t).bits_or_count : 1u; }
  uint32_t bits_of(TypeId t) const;
  bool is_bool(TypeId t) const { return shape(t).kind == TypeKind::Int && shape(t).bits_or_count == 1u; }
  bool is_bool_vector(TypeId t, uint32_t lanes) const;
  bool dominates(uint32_t d, uint32_t b) const { return (dominators[b * words + d / 64u] >> (d % 64u)) & 1u; }

  bool type_in_range(TypeId t) const { return t.valid() && t.id < mod.types.size(); }
  bool types_table_ok();
  bool constants_table_ok();
  bool values_table_ok();
  bool tables_ok();
  bool flow_graph_ok();
  void find_dominators();
  bool number_values();

  bool operand_ok(ValueId v, int32_t user_at, uint32_t user_block);
  bool phi_ok(const Inst &ins, uint32_t block);
  bool operands_ok(const Inst &ins, int32_t user_at, uint32_t block);
  bool result_ok(const Inst &ins);
  bool arithmetic_ok(const Inst &ins);
  bool compare_ok(const Inst &ins);
  bool select_ok(const Inst &ins);
  bool cast_ok(const Inst &ins);
  bool index_ok(ValueId index, uint32_t count);
  bool element_ok(const Inst &ins);
  bool shuffle_ok(const Inst &ins);
  bool member_ok(const Inst &ins);
  bool memory_ok(const Inst &ins);
  bool call_ok(const Inst &ins);
  bool types_ok(const Inst &ins);
  bool block_ok(uint32_t block, int32_t *next_result);
};

uint32_t Verifier::bits_of(TypeId t) const {
  const Type &type = shape(t);
  switch (type.kind) {
    case TypeKind::Int: return type.bits_or_count;
    case TypeKind::Half: return kHalfBits;
    case TypeKind::Float: return kFloatBits;
    case TypeKind::Pointer: return kPointerBits;
    case TypeKind::Vector: return type.bits_or_count * bits_of(type.elem);
    default: return 0u;  // nothing a cast may touch
  }
}

bool Verifier::is_bool_vector(TypeId t, uint32_t lanes) const {
  const Type &type = shape(t);
  return type.kind == TypeKind::Vector && type.bits_or_count == lanes && is_bool(type.elem);
}

// ------------------------------------------------------------ the module's tables

// A type refers only to types before it: the ids are in range and nothing below can recurse without end.
bool Verifier::types_table_ok() {
  for (size_t i = 0; i < mod.types.size(); i++) {
    const Type &type = mod.types[i];
    if (type.kind == TypeKind::Int && (type.bits_or_count == 0u || type.bits_or_count > 64u)) {
      return fail(VerifyErrCode::TypeOrder, "an integer type has an invalid bit width");
    }
    if (type.kind == TypeKind::Vector && type.bits_or_count == 0u) {
      return fail(VerifyErrCode::TypeOrder, "a vector type has zero lanes");
    }
    const bool has_elem = type.kind == TypeKind::Vector || type.kind == TypeKind::Array ||
                          type.kind == TypeKind::Pointer || type.kind == TypeKind::Function;
    if (has_elem && !(type.elem.valid() && type.elem.id < i)) {
      return fail(VerifyErrCode::TypeOrder, "a type refers to a type that isn't before it in the module");
    }
    for (TypeId field : type.fields) {
      if (!(field.valid() && field.id < i)) return fail(VerifyErrCode::TypeOrder, "a type refers to a type that isn't before it in the module");
    }
  }
  return true;
}

bool Verifier::constants_table_ok() {
  for (size_t i = 0; i < mod.constants.size(); i++) {
    const Constant &constant = mod.constants[i];
    if (!type_in_range(constant.type)) return fail(VerifyErrCode::ConstType, "a constant's type isn't in the module");
    const Type &ct = shape(constant.type);
    const TypeKind ctk = ct.kind;
    if (ctk == TypeKind::Void || ctk == TypeKind::Function) {
      return fail(VerifyErrCode::ConstType, "a constant has a non-value type");
    }
    for (uint32_t element : constant.elems) {
      if (element >= i) return fail(VerifyErrCode::ConstOrder, "a constant refers to a constant that isn't before it in the module");
    }
    if (constant.kind == ConstKind::Aggregate) {
      if (ctk == TypeKind::Vector || ctk == TypeKind::Array) {
        if (constant.elems.size() != ct.bits_or_count) return fail(VerifyErrCode::ConstType, "an aggregate constant element count doesn't match its type");
        for (uint32_t element : constant.elems) {
          if (mod.constants[element].type != ct.elem) return fail(VerifyErrCode::ConstType, "an aggregate constant element has the wrong type");
        }
      } else if (ctk == TypeKind::Struct) {
        if (constant.elems.size() != ct.fields.size()) return fail(VerifyErrCode::ConstType, "a struct constant field count doesn't match its type");
        for (size_t fi = 0; fi < ct.fields.size(); fi++) {
          if (mod.constants[constant.elems[fi]].type != ct.fields[fi]) return fail(VerifyErrCode::ConstType, "a struct constant field has the wrong type");
        }
      } else {
        return fail(VerifyErrCode::ConstType, "an aggregate constant must have vector, array, or struct type");
      }
    }
  }
  return true;
}

bool Verifier::values_table_ok() {
  for (const ValueDef &value : mod.values) {
    if (!type_in_range(value.type)) return fail(VerifyErrCode::ValType, "a value's type isn't in the module");
    if (value.kind == ValueKind::Constant && value.index >= mod.constants.size()) {
      return fail(VerifyErrCode::ValConst, "a value names a constant that isn't in the module");
    }
  }
  return true;
}

// Every id in the module's tables points inside them, so nothing after this reads out of bounds.
bool Verifier::tables_ok() {
  if (!types_table_ok() || !constants_table_ok() || !values_table_ok()) return false;
  for (const Function &function : mod.funcs) {
    if (!type_in_range(function.ret_type)) return fail(VerifyErrCode::FnType, "a function's return type isn't in the module");
    for (TypeId param : function.param_types) {
      if (!type_in_range(param)) return fail(VerifyErrCode::FnType, "a function's parameter type isn't in the module");
    }
  }
  if (fn.param_values.size() != fn.param_types.size()) return fail(VerifyErrCode::ParamMismatch, "the entry's parameters don't match its types");
  for (size_t i = 0; i < fn.param_values.size(); i++) {
    const ValueId param = fn.param_values[i];
    if (!param.valid() || param.id >= mod.values.size() || type_of(param) != fn.param_types[i]) {
      return fail(VerifyErrCode::ParamMismatch, "one of the entry's parameters has another type than the entry declares");
    }
  }
  return true;
}

// ------------------------------------------------------------ the entry's blocks

// Every block ends in one terminator whose targets exist, and nothing branches back to the entry block.
bool Verifier::flow_graph_ok() {
  preds.assign(fn.blocks.size(), {});
  for (uint32_t b = 0; b < fn.blocks.size(); b++) {
    cur_block = b;
    cur_inst = UINT32_MAX;
    const BasicBlock &bb = fn.blocks[b];
    if (bb.insts.empty() || !is_terminator(bb.insts.back().op)) return fail(VerifyErrCode::NoTerm, "a block doesn't end in a terminator");
    const Inst &last = bb.insts.back();
    if (last.op != Op::Br && last.op != Op::CondBr) continue;
    if (last.target0.id >= fn.blocks.size()) return fail(VerifyErrCode::BadTarget, "a branch to a block that isn't there");
    preds[last.target0.id].push_back(b);
    if (last.op != Op::CondBr) continue;
    if (last.target1.id >= fn.blocks.size()) return fail(VerifyErrCode::BadTarget, "a branch to a block that isn't there");
    preds[last.target1.id].push_back(b);
  }
  cur_block = UINT32_MAX;
  return preds[0].empty() || fail(VerifyErrCode::BackToEntry, "a branch back to the entry block");
}

// Which blocks every path from the entry block passes through on its way to each block.
void Verifier::find_dominators() {
  const size_t count = fn.blocks.size();
  words = (count + 63u) / 64u;
  reachable.assign(count, false);
  dominators.assign(count * words, ~0ull);
  reachable[0] = true;
  for (size_t w = 0; w < words; w++) dominators[w] = 0ull;
  dominators[0] = 1ull;
  bool changed = true;
  while (changed) {
    changed = false;
    for (uint32_t b = 1; b < count; b++) {
      bs_mem::Vec<uint64_t> row(words, ~0ull);
      bool reached = false;
      for (uint32_t pred : preds[b]) {
        if (!reachable[pred]) continue;
        reached = true;
        for (size_t w = 0; w < words; w++) row[w] &= dominators[pred * words + w];
      }
      if (!reached) continue;
      row[b / 64u] |= 1ull << (b % 64u);
      for (size_t w = 0; w < words; w++) {
        if (reachable[b] && dominators[b * words + w] == row[w]) continue;
        dominators[b * words + w] = row[w];
        changed = true;
      }
      reachable[b] = true;
    }
  }
}

bool Verifier::number_values() {
  defined_at.assign(mod.values.size(), kNotHere);
  block_of.assign(mod.values.size(), 0u);
  for (size_t i = 0; i < mod.values.size(); i++) {
    if (mod.values[i].kind == ValueKind::Constant) defined_at[i] = kAlways;
  }
  for (ValueId p : fn.param_values) {
    if (p.id >= defined_at.size() || defined_at[p.id] != kNotHere) {
      return fail(VerifyErrCode::ParamMismatch, "a parameter value ID collides with an existing value");
    }
    defined_at[p.id] = kAlways;
  }
  int32_t next = 0;
  for (uint32_t b = 0; b < fn.blocks.size(); b++) {
    for (size_t i = 0; i < fn.blocks[b].insts.size(); i++) {
      const Inst &ins = fn.blocks[b].insts[i];
      if (!ins.result.valid()) continue;
      if (ins.result.id >= defined_at.size() || defined_at[ins.result.id] != kNotHere) {
        cur_block = b;
        cur_inst = static_cast<uint32_t>(i);
        cur_op = static_cast<uint32_t>(ins.op);
        return fail(VerifyErrCode::ResultType, "duplicate or colliding instruction result value ID");
      }
      defined_at[ins.result.id] = next++;
      block_of[ins.result.id] = b;
    }
  }
  return true;
}

// ------------------------------------------------------------ operands

// An operand is a constant, a parameter, or an earlier instruction's result whose block every path to the user's
// block passes through.
bool Verifier::operand_ok(ValueId v, int32_t user_at, uint32_t user_block) {
  if (!v.valid() || v.id >= mod.values.size()) return fail(VerifyErrCode::BadOperand, "an operand names no value");
  const int32_t at = defined_at[v.id];
  if (at == kNotHere) return fail(VerifyErrCode::ForeignValue, "an operand is another function's value");
  if (at == kAlways) return true;
  if (at >= user_at) return fail(VerifyErrCode::UseBeforeDef, "a value is used before the instruction that defines it");
  const uint32_t def_block = block_of[v.id];
  if (def_block == user_block || !reachable[user_block]) return true;
  return dominates(def_block, user_block) || fail(VerifyErrCode::NotDominated, "a value is used where its definition doesn't reach");
}

// A phi has one incoming value for each block that branches to its block, each defined by the end of that block.
bool Verifier::phi_ok(const Inst &ins, uint32_t block) {
  if (!ins.args.empty()) return fail(VerifyErrCode::ArgCount, "a phi must not carry operand args");
  if (ins.phi_in.empty()) return fail(VerifyErrCode::PhiEmpty, "a phi with no incoming values");
  for (size_t i = 0; i < ins.phi_in.size(); i++) {
    const PhiIncoming &in = ins.phi_in[i];
    if (!in.val.valid() || in.val.id >= mod.values.size()) return fail(VerifyErrCode::BadOperand, "an operand names no value");
    if (defined_at[in.val.id] == kNotHere) return fail(VerifyErrCode::ForeignValue, "an operand is another function's value");
    if (in.block.id >= fn.blocks.size()) return fail(VerifyErrCode::PhiBadBlock, "a phi names a block that isn't there");
    for (size_t j = 0; j < i; j++) {
      if (ins.phi_in[j].block == in.block) return fail(VerifyErrCode::PhiBadBlock, "a phi lists a predecessor block more than once");
    }
    if (type_of(in.val) != ins.type) return fail(VerifyErrCode::PhiType, "a phi's incoming value has another type");
    bool branches_here = false;
    for (uint32_t pred : preds[block]) branches_here = branches_here || pred == in.block.id;
    if (!branches_here) return fail(VerifyErrCode::PhiNotPred, "a phi names a block that doesn't branch to it");
    const bool from_an_instruction = defined_at[in.val.id] != kAlways;
    const uint32_t def_block = block_of[in.val.id];
    if (from_an_instruction && reachable[in.block.id] && def_block != in.block.id &&
        !dominates(def_block, in.block.id)) {
      return fail(VerifyErrCode::PhiPathDom, "a phi's incoming value isn't defined on the path it arrives by");
    }
  }
  for (uint32_t pred : preds[block]) {
    bool named = false;
    for (const PhiIncoming &in : ins.phi_in) named = named || in.block.id == pred;
    if (!named) return fail(VerifyErrCode::PhiMissingPred, "a phi has no value for a block that branches to it");
  }
  return true;
}

bool Verifier::operands_ok(const Inst &ins, int32_t user_at, uint32_t block) {
  const int32_t want = operand_count(ins.op);
  if (want >= 0 && ins.args.size() != static_cast<size_t>(want)) {
    return fail(VerifyErrCode::ArgCount, "an instruction has the wrong operand count");
  }
  for (ValueId v : ins.args) {
    if (!operand_ok(v, user_at, block)) return false;
  }
  if (ins.op == Op::Phi) return phi_ok(ins, block);
  return ins.phi_in.empty() || fail(VerifyErrCode::NonPhiIncoming, "incoming values on an instruction that isn't a phi");
}

// The instruction's type is in the module, and it has a result exactly when that type isn't void.
bool Verifier::result_ok(const Inst &ins) {
  if (!type_in_range(ins.type)) return fail(VerifyErrCode::ResultType, "an instruction's type isn't in the module");
  const bool produces = shape(ins.type).kind != TypeKind::Void;
  const bool void_only = ins.op == Op::Store || is_terminator(ins.op);
  if (void_only && produces) return fail(VerifyErrCode::ResultType, "a void-only instruction cannot produce a value");
  if (produces != ins.result.valid()) return fail(VerifyErrCode::ResultType, "an instruction's result doesn't match its type");
  if (!produces) return true;
  const bool matches = ins.result.id < mod.values.size() && type_of(ins.result) == ins.type;
  return matches || fail(VerifyErrCode::ResultType, "an instruction's result doesn't match its type");
}

// ------------------------------------------------------------ types, by kind of instruction

bool Verifier::arithmetic_ok(const Inst &ins) {
  const bool same = type_of(ins.args[0]) == ins.type && type_of(ins.args[1]) == ins.type;
  if (!same) return fail(VerifyErrCode::ArithType, "a binary operation mixes types");
  const TypeKind kind = scalar_of(ins.type).kind;
  const bool ok = is_float_binop(ins.op) ? is_float_kind(kind) : (kind == TypeKind::Int);
  return ok || fail(VerifyErrCode::ArithType, "a binary operation on a type it doesn't take");
}

bool Verifier::compare_ok(const Inst &ins) {
  const TypeId operand = type_of(ins.args[0]);
  if (operand != type_of(ins.args[1])) return fail(VerifyErrCode::CmpType, "a comparison mixes types");
  const TypeKind kind = scalar_of(operand).kind;
  const bool takes = ins.op == Op::FCmp ? is_float_kind(kind) : kind == TypeKind::Int || kind == TypeKind::Pointer;
  if (!takes) return fail(VerifyErrCode::CmpType, "a comparison of a type it doesn't take");
  const uint32_t lanes = lanes_of(operand);
  const bool typed = lanes == 1u ? is_bool(ins.type) : is_bool_vector(ins.type, lanes);
  return typed || fail(VerifyErrCode::CmpType, "a comparison's result isn't one boolean per element");
}

bool Verifier::select_ok(const Inst &ins) {
  const bool same = type_of(ins.args[1]) == ins.type && type_of(ins.args[2]) == ins.type;
  if (!same) return fail(VerifyErrCode::SelectType, "a select mixes types");
  const TypeId cond = type_of(ins.args[0]);
  const bool chooses = is_bool(cond) || is_bool_vector(cond, lanes_of(ins.type));
  return chooses || fail(VerifyErrCode::SelectType, "a select on a value that isn't a boolean");
}

bool Verifier::cast_ok(const Inst &ins) {
  const TypeId from = type_of(ins.args[0]);
  const TypeKind src = scalar_of(from).kind;
  const TypeKind dst = scalar_of(ins.type).kind;
  const uint32_t src_bits = scalar_of(from).bits_or_count;
  const uint32_t dst_bits = scalar_of(ins.type).bits_or_count;
  const bool same_lanes = lanes_of(from) == lanes_of(ins.type);
  const bool integers = src == TypeKind::Int && dst == TypeKind::Int && same_lanes;
  bool legal = false;
  switch (ins.op) {
    case Op::Trunc: legal = integers && dst_bits < src_bits; break;
    case Op::ZExt:
    case Op::SExt: legal = integers && dst_bits > src_bits; break;
    case Op::FPToUI:
    case Op::FPToSI: legal = is_float_kind(src) && dst == TypeKind::Int && same_lanes; break;
    case Op::UIToFP:
    case Op::SIToFP: legal = src == TypeKind::Int && is_float_kind(dst) && same_lanes; break;
    case Op::FPTrunc: legal = src == TypeKind::Float && dst == TypeKind::Half && same_lanes; break;
    case Op::FPExt: legal = src == TypeKind::Half && dst == TypeKind::Float && same_lanes; break;
    case Op::IntToPtr: legal = shape(from).kind == TypeKind::Int && shape(ins.type).kind == TypeKind::Pointer; break;
    case Op::PtrToInt: legal = shape(from).kind == TypeKind::Pointer && shape(ins.type).kind == TypeKind::Int; break;
    default: {  // BitCast: pointer to pointer in one address space, or two non-pointers of one size
      const bool from_pointer = shape(from).kind == TypeKind::Pointer;
      const bool to_pointer = shape(ins.type).kind == TypeKind::Pointer;
      const bool one_space = shape(from).bits_or_count == shape(ins.type).bits_or_count;
      const bool one_size = bits_of(from) != 0u && bits_of(from) == bits_of(ins.type);
      legal = from_pointer || to_pointer ? from_pointer && to_pointer && one_space : one_size;
      break;
    }
  }
  return legal || fail(VerifyErrCode::CastIllegal, "a cast between types it can't convert");
}

// A vector element's index is an integer; when it is a constant it is a number inside the vector.
bool Verifier::index_ok(ValueId index, uint32_t count) {
  if (shape_of(index).kind != TypeKind::Int) return fail(VerifyErrCode::IndexType, "a vector element index that isn't an integer");
  if (mod.values[index.id].kind != ValueKind::Constant) return true;
  const Constant &constant = mod.constants[mod.values[index.id].index];
  const bool number = constant.kind == ConstKind::Int || constant.kind == ConstKind::Zero;
  const bool inside = number && constant.int_val >= 0 && constant.int_val < static_cast<int64_t>(count);
  return inside || fail(VerifyErrCode::IndexType, "a vector element index past the vector");
}

bool Verifier::element_ok(const Inst &ins) {
  const TypeId vector = type_of(ins.args[0]);
  if (shape(vector).kind != TypeKind::Vector) return fail(VerifyErrCode::ElemType, "an element of a value that isn't a vector");
  const uint32_t count = shape(vector).bits_or_count;
  if (ins.op == Op::ExtractElement) {
    if (ins.type != shape(vector).elem) return fail(VerifyErrCode::ElemType, "a vector element of another type than its vector's");
    return index_ok(ins.args[1], count);
  }
  const bool typed = ins.type == vector && type_of(ins.args[1]) == shape(vector).elem;
  if (!typed) return fail(VerifyErrCode::ElemType, "a vector element of another type than its vector's");
  return index_ok(ins.args[2], count);
}

bool Verifier::shuffle_ok(const Inst &ins) {
  const TypeId vector = type_of(ins.args[0]);
  if (shape(vector).kind != TypeKind::Vector || type_of(ins.args[1]) != vector) {
    return fail(VerifyErrCode::ShuffleType, "a shuffle of values that aren't two vectors of one type");
  }
  const Type &result = shape(ins.type);
  const bool typed = result.kind == TypeKind::Vector && result.elem == shape(vector).elem &&
                     result.bits_or_count == ins.indices.size();
  if (!typed) return fail(VerifyErrCode::ShuffleType, "a shuffle's result doesn't match its mask");
  for (uint32_t index : ins.indices) {
    if (index >= 2u * shape(vector).bits_or_count) return fail(VerifyErrCode::ShuffleType, "a shuffle index past both vectors");
  }
  return true;
}

// ExtractValue and InsertValue: one index, inside a struct or an array, and the member's type.
bool Verifier::member_ok(const Inst &ins) {
  const TypeId aggregate = type_of(ins.args[0]);
  const Type &type = shape(aggregate);
  if (ins.indices.size() != 1u) return fail(VerifyErrCode::MemberType, "a member access without exactly one index");
  const uint32_t index = ins.indices[0];
  TypeId member;
  if (type.kind == TypeKind::Struct && index < type.fields.size()) member = type.fields[index];
  if (type.kind == TypeKind::Array && index < type.bits_or_count) member = type.elem;
  if (!member.valid()) return fail(VerifyErrCode::MemberType, "a member that its struct or array doesn't have");
  if (ins.op == Op::ExtractValue) return ins.type == member || fail(VerifyErrCode::MemberType, "a member of another type than its aggregate's");
  const bool typed = ins.type == aggregate && type_of(ins.args[1]) == member;
  return typed || fail(VerifyErrCode::MemberType, "a member of another type than its aggregate's");
}

bool Verifier::memory_ok(const Inst &ins) {
  if (ins.op == Op::LoadFc) {
    if (ins.pred >= mod.func_constants.size()) return fail(VerifyErrCode::MemOp, "a function constant that isn't declared");
    const FcType ft = mod.func_constants[ins.pred].type;
    const Type &rt = shape(ins.type);
    const bool ok = (ft == FcType::Bool) ? (rt.kind == TypeKind::Int && rt.bits_or_count == 8u)
                  : (ft == FcType::Float) ? (rt.kind == TypeKind::Float)
                  : (rt.kind == TypeKind::Int && rt.bits_or_count == 32u);
    return ok || fail(VerifyErrCode::MemOp, "a function constant load type doesn't match its declaration");
  }
  if (ins.op == Op::Alloca) {
    const Type &rt = shape(ins.type);
    return (rt.kind == TypeKind::Pointer && rt.bits_or_count == 0u) || fail(VerifyErrCode::MemOp, "alloca result isn't a stack pointer");
  }
  if (ins.op == Op::AddrOfTg) {
    const Type &rt = shape(ins.type);
    const bool ok = ins.pred < mod.tg_globals.size() && rt.kind == TypeKind::Pointer &&
                    rt.bits_or_count == 3u && type_in_range(rt.elem) &&
                    shape(rt.elem).kind == TypeKind::Int && shape(rt.elem).bits_or_count == 8u;
    return ok || fail(VerifyErrCode::MemOp, "threadgroup global address isn't declared or typed as addrspace(3) i8*");
  }
  if (ins.args.empty()) return fail(VerifyErrCode::MemOp, "a memory instruction without a pointer");
  const Type &ptr = shape_of(ins.args[0]);
  if (ptr.kind != TypeKind::Pointer) {
    return fail(VerifyErrCode::MemOp, "a load, store or gep through a value that isn't a pointer");
  }
  if (ins.op == Op::Load && ptr.elem != ins.type) return fail(VerifyErrCode::MemOp, "a load of another type than its pointer's");
  if (ins.op == Op::Store && ptr.elem != type_of(ins.args[1])) {
    return fail(VerifyErrCode::MemOp, "a store of another type than its pointer's");
  }
  if (ins.op != Op::Gep) return true;
  if (ins.args.size() < 2u) return fail(VerifyErrCode::MemOp, "a gep needs at least one index");
  for (size_t i = 1; i < ins.args.size(); i++) {
    if (shape_of(ins.args[i]).kind != TypeKind::Int) return fail(VerifyErrCode::MemOp, "a gep index that isn't an integer");
  }
  const Type &result = shape(ins.type);
  const bool typed = result.kind == TypeKind::Pointer && result.bits_or_count == ptr.bits_or_count;
  return typed || fail(VerifyErrCode::MemOp, "a gep's result isn't a pointer in its pointer's address space");
}

bool Verifier::call_ok(const Inst &ins) {
  if (ins.op == Op::IndirectCall) {
    if (ins.args.empty()) return fail(VerifyErrCode::CallOp, "an indirect call without a function pointer");
    const Type &pt = shape_of(ins.args[0]);
    if (pt.kind != TypeKind::Pointer || pt.bits_or_count != 0u || !type_in_range(pt.elem)) {
      return fail(VerifyErrCode::CallOp, "an indirect call target isn't a function pointer");
    }
    const Type &ft = shape(pt.elem);
    if (ft.kind != TypeKind::Function) return fail(VerifyErrCode::CallOp, "an indirect call target isn't a function pointer");
    if (ins.args.size() != 1u + ft.fields.size()) {
      return fail(VerifyErrCode::CallOp, "an indirect call's arguments don't match its function type");
    }
    for (size_t i = 0; i < ft.fields.size(); i++) {
      if (type_of(ins.args[i + 1u]) != ft.fields[i]) return fail(VerifyErrCode::CallOp, "an indirect call's argument has another type");
    }
    return ins.type == ft.elem || fail(VerifyErrCode::CallOp, "an indirect call's result has another type than its function type returns");
  }
  if (!ins.callee.valid() || ins.callee.id >= mod.funcs.size()) return fail(VerifyErrCode::CallOp, "a call names no function");
  const Function &callee = mod.funcs[ins.callee.id];
  if (ins.args.size() != callee.param_types.size()) {
    return fail(VerifyErrCode::CallOp, "a call's arguments don't match its callee's");
  }
  if (callee.is_decl) {
    const uint32_t exp_n = expected_air_sync_atomic_arity(callee.name, mod.air_ver_minor);
    if (exp_n != 0u && ins.args.size() != exp_n) {
      return fail(VerifyErrCode::CallOp, "an AIR sync/atomic intrinsic arity does not match target AIR version");
    }
  }
  for (size_t i = 0; i < ins.args.size(); i++) {
    if (type_of(ins.args[i]) != callee.param_types[i]) return fail(VerifyErrCode::CallOp, "a call's argument has another type");
  }
  return ins.type == callee.ret_type || fail(VerifyErrCode::CallOp, "a call's result has another type than its callee returns");
}

bool Verifier::types_ok(const Inst &ins) {
  if (is_binop(ins.op)) return arithmetic_ok(ins);
  if (is_cast(ins.op)) return cast_ok(ins);
  switch (ins.op) {
    case Op::ICmp:
    case Op::FCmp: return compare_ok(ins);
    case Op::Select: return select_ok(ins);
    case Op::ExtractElement:
    case Op::InsertElement: return element_ok(ins);
    case Op::ShuffleVector: return shuffle_ok(ins);
    case Op::ExtractValue:
    case Op::InsertValue: return member_ok(ins);
    case Op::Load:
    case Op::Store:
    case Op::Gep:
    case Op::LoadFc:
    case Op::Alloca:
    case Op::AddrOfTg: return memory_ok(ins);
    case Op::Call:
    case Op::IndirectCall: return call_ok(ins);
    case Op::CondBr: return is_bool(type_of(ins.args[0])) || fail(VerifyErrCode::CondBrType, "a branch on a value that isn't a boolean");
    case Op::Ret:
      return type_of(ins.args[0]) == fn.ret_type || fail(VerifyErrCode::RetType, "a return of another type than the entry's");
    case Op::RetVoid: {
      const bool returns_nothing = shape(fn.ret_type).kind == TypeKind::Void;
      return returns_nothing || fail(VerifyErrCode::RetType, "a void return from an entry that returns a value");
    }
    default: return true;
  }
}

bool Verifier::block_ok(uint32_t block, int32_t *next_result) {
  const BasicBlock &bb = fn.blocks[block];
  cur_block = block;
  bool phis_over = false;
  for (size_t i = 0; i < bb.insts.size(); i++) {
    const Inst &ins = bb.insts[i];
    cur_inst = static_cast<uint32_t>(i);
    cur_op = static_cast<uint32_t>(ins.op);
    if (i + 1 < bb.insts.size() && is_terminator(ins.op)) {
      return fail(VerifyErrCode::MidTerm, "a terminator in the middle of a block");
    }
    if (ins.op == Op::Phi && phis_over) return fail(VerifyErrCode::PhiOrder, "a phi after another instruction of its block");
    phis_over = phis_over || ins.op != Op::Phi;
    if (!result_ok(ins) || !operands_ok(ins, *next_result, block) || !types_ok(ins)) return false;
    if (ins.result.valid()) (*next_result)++;
  }
  return true;
}

}  // namespace

bool verify_entry_report(const Module &mod, FuncId entry, VerifyReport *rep) {
  if (rep) *rep = VerifyReport{};
  bool ok = entry.valid() && entry.id < mod.funcs.size() && !mod.funcs[entry.id].is_decl &&
            !mod.funcs[entry.id].blocks.empty();
  if (!ok) {
    if (rep) {
      rep->code = VerifyErrCode::NoBody;
      rep->detail = "not an entry function with a body";
    }
    return false;
  }
  Verifier v{mod, mod.funcs[entry.id], {}, {}, {}, {}, {}, 0, VerifyErrCode::None, UINT32_MAX, UINT32_MAX, 0u, {}};
  ok = v.tables_ok() && v.flow_graph_ok();
  if (ok) {
    v.find_dominators();
    ok = v.number_values();
  }
  int32_t next_result = 0;
  for (uint32_t block = 0; ok && block < v.fn.blocks.size(); block++) {
    ok = v.block_ok(block, &next_result);
  }
  if (!ok && rep) {
    rep->code   = (v.err_code != VerifyErrCode::None) ? v.err_code : VerifyErrCode::NoBody;
    rep->block  = v.cur_block;
    rep->inst   = v.cur_inst;
    rep->op     = v.cur_op;
    rep->detail = v.why;
  }
  return ok;
}

bool verify_entry(const Module &mod, FuncId entry, bs_mem::Str *why) {
  VerifyReport rep;
  if (verify_entry_report(mod, entry, &rep)) return true;
  if (why) *why = rep.detail;
  return false;
}

}  // namespace bs::mir
