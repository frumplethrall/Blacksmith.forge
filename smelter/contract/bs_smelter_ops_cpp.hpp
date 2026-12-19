/*
 * Blacksmith/smelter/contract/bs_smelter_ops_cpp.hpp
 * Grandfathered C++20 Neutral Shader Op Data-Builder Contract (Module & SSA Builder ONLY).
 *
 * Strictly guest-blind, Metal-blind, with zero compiler passes (no optimization, verification,
 * linking, or bitcode emission passes — those are sealed inside smelter/src/ behind
 * forge/contract/bs_forge_shader_contract.h). Shared strictly between smelter/src/ and
 * grandfathered C++20 Patron Kits until the pinned C23 rewrite. Never shipped in public SDK.
 */
#ifndef BS_SMELTER_OPS_CPP_HPP
#define BS_SMELTER_OPS_CPP_HPP

#include "bs_bellows_mem_cpp.hpp"
#include "bs_smelter.h"

#include <stdint.h>

namespace bs::mir {

// Strong typed IDs prevent mixing Type/Value/Block/Func/Global namespaces at compile time.
struct TypeId {
  uint32_t id = UINT32_MAX;
  bool valid() const { return id != UINT32_MAX; }
  bool operator==(const TypeId &o) const { return id == o.id; }
  bool operator!=(const TypeId &o) const { return id != o.id; }
};

struct ValueId {
  uint32_t id = UINT32_MAX;
  bool valid() const { return id != UINT32_MAX; }
  bool operator==(const ValueId &o) const { return id == o.id; }
  bool operator!=(const ValueId &o) const { return id != o.id; }
};

struct BlockId {
  uint32_t id = UINT32_MAX;
  bool valid() const { return id != UINT32_MAX; }
  bool operator==(const BlockId &o) const { return id == o.id; }
  bool operator!=(const BlockId &o) const { return id != o.id; }
};

struct FuncId {
  uint32_t id = UINT32_MAX;
  bool valid() const { return id != UINT32_MAX; }
  bool operator==(const FuncId &o) const { return id == o.id; }
  bool operator!=(const FuncId &o) const { return id != o.id; }
};

enum class TypeKind : uint8_t {
  Void,
  Int,
  Half,
  Float,
  Vector,
  Array,
  Struct,
  OpaqueStruct,
  Pointer,
  Function,
};

struct Type {
  TypeKind kind = TypeKind::Void;
  uint32_t bits_or_count = 0;  // Int bitwidth, Vector/Array count, Pointer addrspace
  bool packed = false;
  TypeId elem;                 // Vector/Array/Pointer elem, or Function return type
  bs_mem::Vec<TypeId> fields;  // Struct fields or Function params
  bs_mem::Str name;            // OpaqueStruct / named struct name
};

enum class ConstKind : uint8_t {
  Zero,
  Undef,
  Poison,
  Int,
  Float,
  Aggregate,
};

struct Constant {
  ConstKind kind = ConstKind::Zero;
  TypeId type;
  int64_t int_val = 0;
  uint32_t float_bits = 0;
  bs_mem::Vec<uint32_t> elems;  // indices into Module::constants
};

enum class Op : uint8_t {
  // Integer & bitwise binops
  Add, Sub, Mul, UDiv, SDiv, URem, SRem, Shl, LShr, AShr, And, Or, Xor,
  // Floating-point binops (fast-math enabled)
  FAdd, FSub, FMul, FDiv, FRem,
  // Comparisons & select
  ICmp, FCmp, Select,
  // Casts
  Trunc, ZExt, SExt, FPToUI, FPToSI, UIToFP, SIToFP, FPTrunc, FPExt, BitCast, IntToPtr, PtrToInt,
  // Vector & aggregate ops
  ExtractElement, InsertElement, ShuffleVector, ExtractValue, InsertValue,
  // Memory & function constants
  Load, Store, Gep, LoadFc, Alloca, AddrOfTg,
  // Calls & control flow
  Call, IndirectCall, Phi, Br, CondBr, Ret, RetVoid,
};

enum class ICmpPred : uint8_t {
  Eq = 32, Ne = 33, UGt = 34, UGe = 35, ULt = 36, ULe = 37,
  SGt = 38, SGe = 39, SLt = 40, SLe = 41,
};

enum class FCmpPred : uint8_t {
  OEq = 1, OGt = 2, OGe = 3, OLt = 4, OLe = 5, ONe = 6,
  UEq = 9, UGt = 10, UGe = 11, ULt = 12, ULe = 13, UNe = 14,
};

struct PhiIncoming {
  ValueId val;
  BlockId block;
};

struct Inst {
  Op op = Op::RetVoid;
  TypeId type;
  ValueId result;
  uint32_t pred = 0;      // ICmpPred / FCmpPred / Load align / Fc index / Call fast-math flag
  bool no_fast_math = false; // Omit fast-math flags (NoContraction, exact fp ordering compares)
  FuncId callee;
  BlockId target0;
  BlockId target1;
  bs_mem::Vec<ValueId> args;
  bs_mem::Vec<uint32_t> indices;  // ExtractValue/InsertValue/ShuffleVector mask
  bs_mem::Vec<PhiIncoming> phi_in;
};

struct BasicBlock {
  bs_mem::Vec<Inst> insts;
};

enum class Stage : uint8_t {
  Vertex = 0,
  Fragment = 1,
  Kernel = 2,
  Visible = 4,
  Intersection = 6,
  Mesh = 7,
  Object = 8,
};

enum class Interp : uint8_t {
  Perspective,
  NoPerspective,
  Flat,
};

enum class ParamKind : uint8_t {
  VertexId,
  InstanceId,
  BaseVertex,
  BaseInstance,
  ThreadPosInGrid,
  ThreadgroupPosInGrid,
  ThreadPosInThreadgroup,
  ThreadIndexInThreadgroup,
  ThreadsPerThreadgroup,
  ThreadgroupsPerGrid,
  ThreadsPerGrid,
  ThreadIndexInSimdgroup,
  ThreadsPerSimdgroup,
  SimdgroupIndexInThreadgroup,
  SimdgroupsPerThreadgroup,
  FrontFacing,
  Position,
  SampleId,
  SampleMaskIn,
  PointCoord,
  RenderTargetArrayIndex,
  ViewportArrayIndex,
  FragmentInput,
  Buffer,
  Texture1D,
  Texture1DArray,
  TextureBuffer,
  Texture2D,
  Texture2DArray,
  TextureCube,
  TextureCubeArray,
  Texture3D,
  Texture2DMS,
  Texture2DMSArray,
  Sampler,
  AccelStruct,
  VisibleFunctionTable,
  IntersectionFunctionTable,
  VisibleInput,
  BarycentricCoord,
  UserInstanceId,
  PrimitiveId,
  GeometryId,
  InstanceIdRt,
  RayOrigin,
  RayDirection,
  RayMinDistance,
  RayMaxDistance,
  RayDistance,
  RayFrontFacing,
  RayPayload,
  MeshGridProperties,
  MeshObject,
  RenderTargetIn,
};

struct ParamMeta {
  ParamKind kind = ParamKind::Buffer;
  Interp interp = Interp::Perspective;
  bool centroid = false;
  bool sample = false;
  bool interp_fn = false;
  TypeId interp_val_ty{};
  uint32_t location = 0;
  uint32_t addrspace = 2;
  uint32_t elem_size = 4;
  uint32_t elem_align = 4;
  bool writable = false;
  uint8_t tex_access = 0;
  bs_mem::Str semantic;
  bs_mem::Str type_name;
  bs_mem::Str arg_name;
};

enum class OutputKind : uint8_t {
  Position,
  VertexOutput,
  PointSize,
  ClipDistance,
  RenderTarget,
  DepthAny,
  SampleMask,
  VisibleOutput,
  AcceptIntersection,
  IsectDistance,
  MeshVertexData,
  MeshPrimitiveData,
  RenderTargetArrayIndex,
  ViewportArrayIndex,
  PrimitiveCulled,
};

struct OutputMeta {
  OutputKind kind = OutputKind::RenderTarget;
  uint32_t index = 0;
  uint32_t dual_src_index = 0;
  bool invariant = false;
  bs_mem::Str semantic;
  bs_mem::Str type_name;
  bs_mem::Str arg_name;
};

enum class FcType : uint8_t {
  UInt = 0x21,
  Int = 0x1D,
  Float = 0x03,
  Bool = 0x35,
};

struct FunctionConstant {
  uint32_t index = 0;
  FcType type = FcType::UInt;
  bs_mem::Str name;
};

enum class ValueKind : uint8_t {
  Constant,
  Param,
  Inst,
};

struct ValueDef {
  ValueKind kind = ValueKind::Constant;
  TypeId type;
  uint32_t index = 0;
};

struct Function {
  bs_mem::Str name;
  bool is_decl = false;
  Stage stage = Stage::Fragment;
  TypeId func_type;
  TypeId ret_type;
  bs_mem::Vec<TypeId> param_types;
  bs_mem::Vec<ValueId> param_values;
  bs_mem::Vec<ParamMeta> param_meta;
  bs_mem::Vec<OutputMeta> output_meta;
  bs_mem::Vec<BasicBlock> blocks;
  uint32_t max_wg_size = 0u;
  bool early_fragment_tests = false;
  uint8_t float_ctrl_mask = 0u;
  bool isect_is_bbox = false;
  bool isect_world_space = false;
  uint32_t mesh_max_verts = 3u;
  uint32_t mesh_max_prims = 1u;
  uint8_t  mesh_topology = 0u;
  bs_mem::Vec<OutputMeta> mesh_vtx_attrs;
  bs_mem::Vec<OutputMeta> mesh_prim_attrs;
};

struct ThreadgroupGlobal {
  bs_mem::Str name;
  uint32_t byte_size = 4u;
  uint32_t align = 16u;
};

struct Module {
  uint8_t air_ver_minor   = 8u;
  uint8_t metal_ver_major = 4u;
  uint8_t metal_ver_minor = 0u;
  bs_mem::Vec<Type> types;
  bs_mem::Vec<Constant> constants;
  bs_mem::Vec<ValueDef> values;
  bs_mem::Vec<Function> funcs;
  bs_mem::Vec<FunctionConstant> func_constants;
  bs_mem::Vec<ThreadgroupGlobal> tg_globals;

  TypeId ty_void();
  TypeId ty_i1();
  TypeId ty_i8();
  TypeId ty_i16();
  TypeId ty_i32();
  TypeId ty_i64();
  TypeId ty_half();
  TypeId ty_float();
  TypeId ty_vec(TypeId elem, uint32_t count);
  TypeId ty_f2() { return ty_vec(ty_float(), 2u); }
  TypeId ty_f3() { return ty_vec(ty_float(), 3u); }
  TypeId ty_f4() { return ty_vec(ty_float(), 4u); }
  TypeId ty_i2() { return ty_vec(ty_i32(), 2u); }
  TypeId ty_i3() { return ty_vec(ty_i32(), 3u); }
  TypeId ty_i4() { return ty_vec(ty_i32(), 4u); }
  TypeId ty_array(TypeId elem, uint32_t count);
  TypeId ty_struct(const bs_mem::Vec<TypeId> &fields, bool packed = false);
  TypeId ty_opaque(bs_mem::StrView name);
  TypeId ty_ptr(TypeId elem, uint32_t addrspace);
  TypeId ty_func(TypeId ret, const bs_mem::Vec<TypeId> &params);
  TypeId ty_tex1d_ptr() { return ty_ptr(ty_opaque("struct._texture_1d_t"), 1u); }
  TypeId ty_tex1d_array_ptr() { return ty_ptr(ty_opaque("struct._texture_1d_array_t"), 1u); }
  TypeId ty_texbuf_1d_ptr() { return ty_ptr(ty_opaque("struct._texture_buffer_1d_t"), 1u); }
  TypeId ty_tex2d_ptr() { return ty_ptr(ty_opaque("struct._texture_2d_t"), 1u); }
  TypeId ty_depth2d_ptr() { return ty_ptr(ty_opaque("struct._depth_2d_t"), 1u); }
  TypeId ty_depth2d_array_ptr() { return ty_ptr(ty_opaque("struct._depth_2d_array_t"), 1u); }
  TypeId ty_tex2d_array_ptr() { return ty_ptr(ty_opaque("struct._texture_2d_array_t"), 1u); }
  TypeId ty_texcube_ptr() { return ty_ptr(ty_opaque("struct._texture_cube_t"), 1u); }
  TypeId ty_texcube_array_ptr() { return ty_ptr(ty_opaque("struct._texture_cube_array_t"), 1u); }
  TypeId ty_depthcube_ptr() { return ty_ptr(ty_opaque("struct._depth_cube_t"), 1u); }
  TypeId ty_depthcube_array_ptr() { return ty_ptr(ty_opaque("struct._depth_cube_array_t"), 1u); }
  TypeId ty_tex3d_ptr() { return ty_ptr(ty_opaque("struct._texture_3d_t"), 1u); }
  TypeId ty_tex2d_ms_ptr() { return ty_ptr(ty_opaque("struct._texture_2d_ms_t"), 1u); }
  TypeId ty_depth2d_ms_ptr() { return ty_ptr(ty_opaque("struct._depth_2d_ms_t"), 1u); }
  TypeId ty_tex2d_ms_array_ptr() { return ty_ptr(ty_opaque("struct._texture_2d_ms_array_t"), 1u); }
  TypeId ty_sampler_ptr() { return ty_ptr(ty_opaque("struct._sampler_t"), 2u); }
  TypeId ty_tlas_ptr() { return ty_ptr(ty_opaque("struct._instance_acceleration_structure_t"), 1u); }
  TypeId ty_vft_ptr() { return ty_ptr(ty_opaque("struct._visible_function_table_t"), 1u); }
  TypeId ty_ift_ptr() { return ty_ptr(ty_opaque("struct._intersection_function_table_t"), 1u); }
  TypeId ty_ray_query_ptr() { return ty_ptr(ty_opaque("struct._intersection_query_t"), 0u); }
  TypeId ty_mgp_ptr() { return ty_ptr(ty_opaque("struct._mesh_grid_properties_t"), 3u); }
  TypeId ty_mesh_ptr() { return ty_ptr(ty_opaque("struct._mesh_t"), 7u); }
  TypeId ty_interpolant_ptr() { return ty_ptr(ty_opaque("struct._interpolant_t"), 1u); }

  ValueId c_zero(TypeId ty);
  ValueId c_undef(TypeId ty);
  ValueId c_poison(TypeId ty);
  ValueId c_i1(bool v);
  ValueId c_i8(uint8_t v);
  ValueId c_i16(uint16_t v);
  ValueId c_i32(int32_t v);
  ValueId c_i64(int64_t v);
  ValueId c_int(TypeId int_ty, int64_t v);
  ValueId c_half_bits(uint16_t bits);
  ValueId c_float(float v);
  ValueId c_f4(float x, float y, float z, float w);
  ValueId c_agg(TypeId ty, const bs_mem::Vec<ValueId> &elems);

  uint32_t add_tg_global(bs_mem::StrView name, uint32_t byte_size, uint32_t align = 16u);
  uint32_t add_func_constant(uint32_t index, FcType type, bs_mem::StrView name);
  FuncId declare_func(bs_mem::StrView name, TypeId ret, const bs_mem::Vec<TypeId> &params);
  FuncId add_entry(bs_mem::StrView name, Stage stage, TypeId ret,
                   const bs_mem::Vec<TypeId> &param_types,
                   const bs_mem::Vec<ParamMeta> &param_meta,
                   const bs_mem::Vec<OutputMeta> &output_meta);
  TypeId value_type(ValueId v) const;

 private:
  TypeId intern_type(const Type &t);
  ValueId intern_const(const Constant &c);
  void index_tables();

  bs_mem::MultiMap<uint64_t, uint32_t> type_index_;
  bs_mem::MultiMap<uint64_t, uint32_t> const_index_;
  bs_mem::Vec<uint32_t> const_value_;
  size_t indexed_types_ = 0;
  size_t indexed_consts_ = 0;
  size_t indexed_values_ = 0;
};

class Builder {
 public:
  Builder(Module &mod, FuncId fn);

  BlockId new_block();
  void set_block(BlockId bb) { cur_bb_ = bb; }
  BlockId current_block() const { return cur_bb_; }
  ValueId param(uint32_t idx) const;

  ValueId binop(Op op, ValueId lhs, ValueId rhs, bool no_fast_math = false);
  ValueId icmp(ICmpPred pred, ValueId lhs, ValueId rhs);
  ValueId fcmp(FCmpPred pred, ValueId lhs, ValueId rhs, bool no_fast_math = false);
  ValueId select(ValueId cond, ValueId tval, ValueId fval);
  ValueId cast(Op op, ValueId val, TypeId dst_ty);
  ValueId coerce_int(ValueId val, TypeId dst_ty, bool is_signed = false);
  ValueId coerce_float(ValueId val, TypeId dst_ty);
  ValueId coerce_to_i32(ValueId val, bool is_signed = false);
  ValueId coerce_to_i16(ValueId val, bool is_signed = false);
  ValueId coerce_bool(ValueId val);
  ValueId extract_elt(ValueId vec, uint32_t idx);
  ValueId insert_elt(ValueId vec, ValueId elt, uint32_t idx);
  ValueId extract_elt_dyn(ValueId vec, ValueId idx);
  ValueId insert_elt_dyn(ValueId vec, ValueId elt, ValueId idx);
  ValueId shuffle(ValueId v0, ValueId v1, const bs_mem::Vec<uint32_t> &mask);
  ValueId extract_val(ValueId agg, uint32_t idx);
  ValueId insert_val(ValueId agg, ValueId val, uint32_t idx);
  ValueId gep(TypeId elem_ty, ValueId ptr, const bs_mem::Vec<ValueId> &indices);
  ValueId load(ValueId ptr, uint32_t align = 4u);
  void store(ValueId ptr, ValueId val, uint32_t align = 4u);
  ValueId alloca_entry(TypeId elem_ty, uint32_t align = 4u);
  ValueId addr_of_tg(uint32_t tg_index);
  ValueId load_fc(uint32_t fc_index);
  ValueId call(FuncId callee, const bs_mem::Vec<ValueId> &args, bool fast_math = false);
  ValueId call_entry(FuncId callee, const bs_mem::Vec<ValueId> &args, bool fast_math = false);
  ValueId indirect_call(ValueId fn_ptr, const bs_mem::Vec<ValueId> &args);
  ValueId phi(TypeId ty, const bs_mem::Vec<PhiIncoming> &incoming);
  void br(BlockId dst);
  void cond_br(ValueId cond, BlockId true_bb, BlockId false_bb);
  void ret(ValueId val);
  void ret_void();

  ValueId make_f4(ValueId x, ValueId y, ValueId z, ValueId w);
  ValueId make_f3(ValueId x, ValueId y, ValueId z);
  ValueId make_f2(ValueId x, ValueId y);
  ValueId air_unary(bs_mem::StrView name, ValueId x, bool fast = true);
  ValueId air_binary(bs_mem::StrView name, ValueId a, ValueId b, bool fast = true);
  ValueId sample_1d(ValueId tex, ValueId samp, ValueId u_f32);
  ValueId sample_2d_lod(ValueId tex, ValueId samp, ValueId uv2, ValueId explicit_lod);
  ValueId sample_2d_ext(ValueId tex, ValueId samp, ValueId uv2, ValueId offset_i2, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_2d_array_ext(ValueId tex, ValueId samp, ValueId uv2, ValueId slice_i32, ValueId offset_i2, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_cube(ValueId tex, ValueId samp, ValueId dir3, ValueId lod_bias, ValueId min_lod);
  ValueId sample_cube_lod(ValueId tex, ValueId samp, ValueId dir3, ValueId explicit_lod);
  ValueId sample_cube_array(ValueId tex, ValueId samp, ValueId dir3, ValueId slice_i32, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_3d(ValueId tex, ValueId samp, ValueId uvw3, ValueId lod_bias, ValueId min_lod);
  ValueId sample_3d_lod(ValueId tex, ValueId samp, ValueId uvw3, ValueId explicit_lod);
  ValueId sample_tex_generic(uint32_t dim, bool arrayed, uint8_t elem_kind, ValueId tex, ValueId samp,
                             ValueId coord, ValueId slice_i32, bool has_off, ValueId offset_v,
                             bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_depth_generic(uint32_t dim, bool arrayed, bool is_compare, bool has_grad, ValueId dtex,
                               ValueId samp, ValueId coord, ValueId slice_i32, ValueId dref,
                               ValueId dx, ValueId dy, ValueId offset_i2,
                               bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId query_lod_tex(uint32_t dim, bool arrayed, bool is_depth, ValueId tex, ValueId samp, ValueId coord);
  ValueId sample_grad(uint32_t dim, bool arrayed, ValueId tex, ValueId samp, ValueId coord, ValueId slice_i32, ValueId ddx, ValueId ddy, ValueId min_lod, ValueId offset_ivec, uint8_t elem_kind = 0u);
  ValueId gather_tex(uint32_t dim, bool arrayed, bool is_depth, uint32_t elem_kind, ValueId tex, ValueId samp, ValueId coord, ValueId slice_i32, ValueId comp_or_dref, ValueId offset_i2);
  ValueId read_2d(ValueId tex, ValueId coord_i2, ValueId lod_i32);
  void write_2d(ValueId tex, ValueId coord_i2, ValueId color_f4, ValueId lod_i32);
  ValueId read_2d_int(ValueId tex, ValueId coord_i2, ValueId lod_i32, bool is_signed, uint32_t tex_access = 3u);
  void write_2d_int(ValueId tex, ValueId coord_i2, ValueId color_i4, ValueId lod_i32, bool is_signed);
  ValueId read_tex_generic(uint32_t dim, bool arrayed, bool is_ms, uint32_t elem_kind, uint32_t tex_access,
                           ValueId tex, ValueId coord, ValueId slice_or_sample, ValueId extra_sample, ValueId lod_i32,
                           bool dev_coherent = false);
  void write_tex_generic(uint32_t dim, bool arrayed, uint32_t elem_kind, uint32_t tex_access,
                         ValueId tex, ValueId coord, ValueId slice_i32, ValueId extra_slice, ValueId color_v4, ValueId lod_i32,
                         bool dev_coherent = false);
  void fence_tex_generic(uint32_t dim, bool arrayed, ValueId tex);
  ValueId tex_query_i32(bs_mem::StrView fn_name, ValueId tex, ValueId lod_or_invalid);
  ValueId sample_depth_2d_ext(ValueId tex, ValueId samp, ValueId uv2, ValueId offset_i2, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_compare_depth_2d_ext(ValueId tex, ValueId samp, ValueId uv2, ValueId dref, ValueId offset_i2, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_depth_2d_array(ValueId tex, ValueId samp, ValueId uv2, ValueId slice_i32, ValueId offset_i2, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_compare_depth_2d_array(ValueId tex, ValueId samp, ValueId uv2, ValueId slice_i32, ValueId dref, ValueId offset_i2, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_compare_depth_cube(ValueId tex, ValueId samp, ValueId dir3, ValueId dref, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  ValueId sample_compare_depth_cube_array(ValueId tex, ValueId samp, ValueId dir3, ValueId slice_i32, ValueId dref, bool explicit_lod, ValueId lod_or_bias, ValueId min_lod);
  void wg_barrier(uint32_t flags, uint32_t order, uint32_t scope);
  void simdgroup_barrier(uint32_t flags, uint32_t order, uint32_t scope);
  void atomic_fence(uint32_t mem_flags, uint32_t order, uint32_t scope);
  ValueId atomic_load_i32(ValueId ptr_i32, uint32_t addrspace, uint32_t scope);
  void atomic_store_i32(ValueId ptr_i32, uint32_t addrspace, ValueId val_i32, uint32_t scope);
  ValueId atomic_rmw_i32(bs_mem::StrView op_suffix, ValueId ptr_i32, uint32_t addrspace, ValueId val_i32, uint32_t scope);
  ValueId atomic_rmw_f32(bs_mem::StrView op_suffix, ValueId ptr_f32, uint32_t addrspace, ValueId val_f32, uint32_t scope);
  ValueId atomic_cmpxchg_i32(ValueId ptr_i32, uint32_t addrspace, ValueId expected_i32, ValueId desired_i32, uint32_t scope);
  ValueId simd_is_first();
  ValueId simd_is_helper_thread();
  ValueId simd_all(ValueId cond_i1);
  ValueId simd_any(ValueId cond_i1);
  ValueId simd_ballot(ValueId cond_i1);
  ValueId simd_unary(bs_mem::StrView op_prefix, bs_mem::StrView suffix, ValueId val);
  ValueId simd_lane_op(bs_mem::StrView op_prefix, bs_mem::StrView suffix, ValueId val, ValueId lane_i16);
  ValueId quad_shuffle_xor(bs_mem::StrView suffix, ValueId val, ValueId mask_i16);
  ValueId bit_popcount(ValueId val);
  ValueId bit_reverse(ValueId val);
  ValueId bit_ctz(ValueId val);
  ValueId bit_clz(ValueId val);
  ValueId bit_popcount_i32(ValueId val_i32);
  ValueId bit_ctz_i32(ValueId val_i32);
  ValueId bit_clz_i32(ValueId val_i32);
  void discard_fragment();
  ValueId get_sample_position(ValueId sample_id_i32);
  ValueId interp_frag_in(ValueId interp_ptr, TypeId val_ty, uint8_t mode, bool nopersp, ValueId arg);
  void mesh_set_grid_props(ValueId mgp, ValueId tgs_i3);
  void mesh_set_prim_count(ValueId mesh, ValueId cnt_i32);
  void mesh_set_position(ValueId mesh, ValueId vidx_i32, ValueId pos_f4);
  void mesh_set_point_size(ValueId mesh, ValueId vidx_i32, ValueId psize_f32);
  void mesh_set_clip_distance(ValueId mesh, ValueId plane_i32, ValueId vidx_i32, ValueId val_f32);
  void mesh_set_index(ValueId mesh, ValueId idx_pos_i32, ValueId vidx_i8);
  void mesh_set_vtx_data(bs_mem::StrView suffix, ValueId mesh, uint32_t attr_idx, ValueId vidx_i32, ValueId val);
  void mesh_set_prim_data(bs_mem::StrView suffix, ValueId mesh, uint32_t attr_idx, ValueId pidx_i32, ValueId val);
  void mesh_set_layer(ValueId mesh, ValueId pidx_i32, ValueId layer_i32);
  void mesh_set_viewport(ValueId mesh, ValueId pidx_i32, ValueId vp_i32);
  void mesh_set_culled(ValueId mesh, ValueId pidx_i32, ValueId cull_i1);

 private:
  ValueId emit(Inst inst);

  Module &mod_;
  FuncId fn_;
  BlockId cur_bb_;
};

ValueId extract_vec_elem(Module &mod, Builder &b, ValueId vec, int32_t comp, ValueId dyn_comp);

}  // namespace bs::mir

namespace bs {
namespace smelter = mir;
}

/* Guest-blind neutral AIR data-builder helpers implemented in bs_smelter_utils_air.cpp */
namespace forge_air {

using namespace bs::mir;

ValueId emit_buf_load(Module &mod, Builder &b, ValueId base_i8_ptr, uint32_t addrspace,
                      ValueId byte_off_i32, TypeId dst_ty, uint32_t align = 4u, bool dev_coherent = false);
void    emit_buf_store(Module &mod, Builder &b, ValueId base_i8_ptr, uint32_t addrspace,
                       ValueId byte_off_i32, ValueId val, uint32_t align = 4u, bool dev_coherent = false);
ValueId emit_sat_add_u32(Module &mod, Builder &b, ValueId base, ValueId delta);
ValueId emit_sat_mul_add_u32(Module &mod, Builder &b, ValueId base, ValueId idx,
                             bool idx_signed, uint32_t stride);
ValueId emit_buf_in_bounds(Module &mod, Builder &b, ValueId off, uint32_t access_bytes, ValueId buf_sz);

ValueId emit_fneg(Module &mod, Builder &b, ValueId v);
ValueId emit_sneg(Module &mod, Builder &b, ValueId v);
ValueId splat_scalar(Module &mod, Builder &b, ValueId s, uint32_t count);
ValueId splat_const_i(Module &mod, Builder &b, uint32_t bits, uint32_t vec_count, int64_t val);
ValueId splat_const_f(Module &mod, Builder &b, uint32_t bits, uint32_t vec_count, float val);
ValueId splat_const_bool(Module &mod, Builder &b, uint32_t vec_count, bool val);

enum class FpClass : uint8_t { Nan, Inf, Finite, Normal, SignBit, Count };
ValueId emit_fp_class_test(Module &mod, Builder &b, ValueId x, FpClass cls);
ValueId emit_fdot(Module &mod, Builder &b, ValueId lhs, ValueId rhs, uint32_t count);
ValueId pad_to_vec4(Module &mod, Builder &b, ValueId val, bool is_int);
ValueId emit_subgroup_prefix_mask(Module &mod, Builder &b, ValueId lane, bool inclusive);
uint32_t copy_out(bs_mem_t *mem, const bs_mem::Vec<uint8_t> &bytes, uint8_t *out_buf, uint32_t cap);

}  // namespace forge_air

#endif /* BS_SMELTER_OPS_CPP_HPP */
