/*
 * Blacksmith/smelter/src/bs_smelter_link_opt.cpp
 * Smelter Cross-Stage Graphics Linker (VS <-> FS SSA module).
 */
#include "bs_smelter_compiler_internal.hpp"
#include "bs_bellows_mem_cpp.hpp"

#include <cstdlib>
namespace bs::mir {

namespace {

bool is_int_scalar_or_vec(const Module &mod, TypeId ty) {
  if (!ty.valid() || ty.id >= mod.types.size()) return false;
  const Type &t = mod.types[ty.id];
  if (t.kind == TypeKind::Int) return true;
  if (t.kind == TypeKind::Vector && t.elem.valid()) {
    return mod.types[t.elem.id].kind == TypeKind::Int;
  }
  return false;
}

int parse_user_loc(const bs_mem::Str &sem) {
  const char *pfx = "user(locn";
  if (sem.rfind(pfx, 0) != 0) return -1;
  const char *p = sem.c_str() + 9;
  if (*p < '0' || *p > '9') return -1;
  uint32_t v = 0u;
  while (*p >= '0' && *p <= '9') {
    uint32_t d = static_cast<uint32_t>(*p++ - '0');
    if (v > (0x7FFFFFFFu - d) / 10u) return -1;
    v = v * 10u + d;
  }
  if (*p != ')' || p[1] != '\0') return -1;
  return static_cast<int>(v);
}

/* Replicate a TypeId from src_mod inside dst_mod (scalar or vector). */
TypeId clone_simple_type(const Module &src, TypeId st, Module &dst) {
  const Type &t = src.types[st.id];
  switch (t.kind) {
    case TypeKind::Float: return dst.ty_float();
    case TypeKind::Half:  return dst.ty_half();
    case TypeKind::Int:
      if (t.bits_or_count == 1u)  return dst.ty_i1();
      if (t.bits_or_count == 8u)  return dst.ty_i8();
      if (t.bits_or_count == 16u) return dst.ty_i16();
      if (t.bits_or_count == 32u) return dst.ty_i32();
      if (t.bits_or_count == 64u) return dst.ty_i64();
      return {};
    case TypeKind::Vector: {
      TypeId de = clone_simple_type(src, t.elem, dst);
      return de.valid() ? dst.ty_vec(de, t.bits_or_count) : TypeId{};
    }
    default:
      return {};
  }
}

void describe_scalar_or_vec(const Module &mod, TypeId ty, TypeId &out_elem, uint32_t &out_lanes) {
  const Type &t = mod.types[ty.id];
  if (t.kind == TypeKind::Vector) {
    out_elem = t.elem;
    out_lanes = t.bits_or_count;
  } else {
    out_elem = ty;
    out_lanes = 1u;
  }
}

ValueId push_link_inst(Module &mod, bs_mem::Vec<Inst> &insts, Inst ins) {
  uint32_t vid = static_cast<uint32_t>(mod.values.size());
  mod.values.push_back(ValueDef{ValueKind::Inst, ins.type, 0u});
  ins.result = ValueId{vid};
  insts.push_back(std::move(ins));
  return ValueId{vid};
}

ValueId emit_coerce_elem(Module &mod, bs_mem::Vec<Inst> &insts, ValueId x, TypeId de) {
  TypeId xt = mod.value_type(x);
  if (xt == de) return x;
  const Type &xts = mod.types[xt.id];
  const Type &dts = mod.types[de.id];
  auto emit_op = [&](Op op) -> ValueId {
    Inst c;
    c.op = op;
    c.type = de;
    c.args = {x};
    return push_link_inst(mod, insts, std::move(c));
  };
  if ((xts.kind == TypeKind::Float && dts.kind == TypeKind::Int && dts.bits_or_count == 32u) ||
      (xts.kind == TypeKind::Int && xts.bits_or_count == 32u && dts.kind == TypeKind::Float) ||
      (xts.kind == TypeKind::Half && dts.kind == TypeKind::Int && dts.bits_or_count == 16u) ||
      (xts.kind == TypeKind::Int && xts.bits_or_count == 16u && dts.kind == TypeKind::Half))
    return emit_op(Op::BitCast);
  if (xts.kind == TypeKind::Half && dts.kind == TypeKind::Float) return emit_op(Op::FPExt);
  if (xts.kind == TypeKind::Float && dts.kind == TypeKind::Half) return emit_op(Op::FPTrunc);
  if (xts.kind == TypeKind::Int && dts.kind == TypeKind::Int && xts.bits_or_count != dts.bits_or_count)
    return emit_op((xts.bits_or_count > dts.bits_or_count) ? Op::Trunc : Op::ZExt);
  return mod.c_zero(de);
}

/* Emit coercion instructions into `insts` to adapt `val` (src_ty) -> `dst_ty`. */
ValueId emit_coerce_value(Module &mod, bs_mem::Vec<Inst> &insts, ValueId val, TypeId dst_ty) {
  TypeId src_ty = mod.value_type(val);
  if (src_ty == dst_ty) return val;

  TypeId se, de;
  uint32_t sl = 1u, dl = 1u;
  describe_scalar_or_vec(mod, src_ty, se, sl);
  describe_scalar_or_vec(mod, dst_ty, de, dl);

  auto get_lane = [&](uint32_t i) -> ValueId {
    if (i < sl) {
      if (sl == 1u) return val;
      Inst ex;
      ex.op = Op::ExtractElement;
      ex.type = se;
      ex.args = {val, mod.c_i32(static_cast<int32_t>(i))};
      return push_link_inst(mod, insts, std::move(ex));
    }
    if (i == 3u && mod.types[de.id].kind == TypeKind::Float) return mod.c_float(1.0f);
    return mod.c_zero(de);
  };

  if (dl == 1u) {
    return emit_coerce_elem(mod, insts, get_lane(0u), de);
  }
  ValueId acc = mod.c_undef(dst_ty);
  for (uint32_t i = 0u; i < dl; i++) {
    ValueId el = emit_coerce_elem(mod, insts, get_lane(i), de);
    Inst ins;
    ins.op = Op::InsertElement;
    ins.type = dst_ty;
    ins.args = {acc, el, mod.c_i32(static_cast<int32_t>(i))};
    acc = push_link_inst(mod, insts, std::move(ins));
  }
  return acc;
}

/* Rewrites all Op::Ret instructions in `fn` to keep `keep_old_idx` with optional coercion to `new_types`. */
void rewrite_function_returns(Module &mod, FuncId fn_id,
                              const bs_mem::Vec<uint32_t> &keep_old_idx,
                              const bs_mem::Vec<TypeId> &new_types,
                              const bs_mem::Vec<OutputMeta> &new_metas) {
  Function &fn = mod.funcs[fn_id.id];
  const bool old_was_struct = (fn.output_meta.size() > 1u);
  const TypeId old_ret_ty = fn.ret_type;

  TypeId new_ret_ty;
  if (new_types.empty()) {
    new_ret_ty = mod.ty_void();
  } else if (new_types.size() == 1u) {
    new_ret_ty = new_types[0];
  } else {
    new_ret_ty = mod.ty_struct(new_types, false);
  }
  TypeId new_fn_ty = mod.ty_func(new_ret_ty, fn.param_types);

  /* Re-fetch fn reference after mod.ty_* allocations */
  Function &fn2 = mod.funcs[fn_id.id];
  fn2.ret_type = new_ret_ty;
  fn2.func_type = new_fn_ty;
  fn2.output_meta = new_metas;

  for (BasicBlock &bb : fn2.blocks) {
    if (bb.insts.empty()) continue;
    Inst &term = bb.insts.back();
    if (term.op != Op::Ret) continue;
    ValueId old_ret = term.args[0];
    bb.insts.pop_back();

    if (new_types.empty()) {
      Inst rv;
      rv.op = Op::RetVoid;
      rv.type = mod.ty_void();
      bb.insts.push_back(std::move(rv));
      continue;
    }

    auto extract_old = [&](uint32_t old_field) -> ValueId {
      if (!old_was_struct) return old_ret;
      TypeId fty = mod.types[old_ret_ty.id].fields[old_field];
      uint32_t vid = static_cast<uint32_t>(mod.values.size());
      mod.values.push_back(ValueDef{ValueKind::Inst, fty, 0u});
      Inst ex;
      ex.op = Op::ExtractValue;
      ex.type = fty;
      ex.result = ValueId{vid};
      ex.args = {old_ret};
      ex.indices = {old_field};
      bb.insts.push_back(std::move(ex));
      return ValueId{vid};
    };

    ValueId out_val;
    if (new_types.size() == 1u) {
      out_val = emit_coerce_value(mod, bb.insts, extract_old(keep_old_idx[0]), new_types[0]);
    } else {
      out_val = mod.c_undef(new_ret_ty);
      for (uint32_t ni = 0u; ni < new_types.size(); ni++) {
        ValueId fv = emit_coerce_value(mod, bb.insts, extract_old(keep_old_idx[ni]), new_types[ni]);
        uint32_t vid = static_cast<uint32_t>(mod.values.size());
        mod.values.push_back(ValueDef{ValueKind::Inst, new_ret_ty, 0u});
        Inst iv;
        iv.op = Op::InsertValue;
        iv.type = new_ret_ty;
        iv.result = ValueId{vid};
        iv.args = {out_val, fv};
        iv.indices = {ni};
        bb.insts.push_back(std::move(iv));
        out_val = ValueId{vid};
      }
    }
    Inst r;
    r.op = Op::Ret;
    r.type = mod.ty_void();
    r.args = {out_val};
    bb.insts.push_back(std::move(r));
  }
}

void replace_value_uses(Function &fn, ValueId from, ValueId to) {
  for (BasicBlock &bb : fn.blocks) {
    for (Inst &ins : bb.insts) {
      for (ValueId &a : ins.args) {
        if (a == from) a = to;
      }
      for (PhiIncoming &in : ins.phi_in) {
        if (in.val == from) in.val = to;
      }
    }
  }
}

bool is_val_used_in_fn(const Function &fn, ValueId target) {
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      for (ValueId a : ins.args) {
        if (a == target) return true;
      }
      for (const PhiIncoming &in : ins.phi_in) {
        if (in.val == target) return true;
      }
    }
  }
  return false;
}

void synth_missing_interp_uses(Module &mod, Function &fn, ValueId pv) {
  bs_mem::Vec<std::pair<ValueId, TypeId>> dead_res;
  for (BasicBlock &bb : fn.blocks) {
    bs_mem::Vec<Inst> kept;
    kept.reserve(bb.insts.size());
    for (Inst &ins : bb.insts) {
      if (ins.op == Op::Call && !ins.args.empty() && ins.args[0] == pv) {
        if (ins.result.valid()) dead_res.push_back({ins.result, ins.type});
        continue;
      }
      kept.push_back(std::move(ins));
    }
    bb.insts = std::move(kept);
  }
  for (const auto &dr : dead_res) {
    ValueId def_v = (dr.second == mod.ty_f4()) ? mod.c_f4(0.0f, 0.0f, 0.0f, 1.0f) : mod.c_zero(dr.second);
    replace_value_uses(fn, dr.first, def_v);
  }
}

struct FsNeed {
  TypeId      fs_ty;
  bs_mem::Str type_name;
};

bool link_fs_params(Module &fs_mod, FuncId fs_fn,
                    const bs_mem::Set<bs_mem::Str> &prod_sems,
                    uint32_t zero_bi_mask,
                    const GfxLinkOpts &opts,
                    bs_mem::Map<bs_mem::Str, FsNeed> &fs_needed,
                    GfxLinkResult &res) {
  bool changed = false;
  bs_mem::Vec<TypeId>    kept_ptypes;
  bs_mem::Vec<ValueId>   kept_pvals;
  bs_mem::Vec<ParamMeta> kept_pmetas;

  const size_t nparams = fs_mod.funcs[fs_fn.id].param_meta.size();
  for (size_t pi = 0u; pi < nparams; pi++) {
    ParamMeta pm = fs_mod.funcs[fs_fn.id].param_meta[pi];
    TypeId    pt = fs_mod.funcs[fs_fn.id].param_types[pi];
    ValueId   pv = fs_mod.funcs[fs_fn.id].param_values[pi];
    if (((pm.kind == ParamKind::RenderTargetArrayIndex) && ((zero_bi_mask & 1u) != 0u)) ||
        ((pm.kind == ParamKind::ViewportArrayIndex)     && ((zero_bi_mask & 2u) != 0u))) {
      replace_value_uses(fs_mod.funcs[fs_fn.id], pv, fs_mod.c_zero(pt));
      changed = true;
      res.fs_synth_ins++;
      continue;
    }
    if (pm.kind == ParamKind::FragmentInput) {
      if (!is_val_used_in_fn(fs_mod.funcs[fs_fn.id], pv)) {
        changed = true;
        continue;
      }
      TypeId eff_pt = (pm.interp_fn && pm.interp_val_ty.valid()) ? pm.interp_val_ty : pt;
      if (!prod_sems.count(pm.semantic)) {
        if (pm.interp_fn) {
          synth_missing_interp_uses(fs_mod, fs_mod.funcs[fs_fn.id], pv);
        } else {
          ValueId def_v = (eff_pt == fs_mod.ty_f4()) ? fs_mod.c_f4(0.0f, 0.0f, 0.0f, 1.0f)
                                                     : fs_mod.c_zero(eff_pt);
          replace_value_uses(fs_mod.funcs[fs_fn.id], pv, def_v);
        }
        changed = true;
        res.fs_synth_ins++;
        continue;
      }
      int loc = parse_user_loc(pm.semantic);
      if (is_int_scalar_or_vec(fs_mod, eff_pt) ||
          (!pm.interp_fn && loc >= 0 && loc < 32 &&
           ((opts.provoking_flat_mask & (1u << (uint32_t)loc)) != 0u))) {
        pm.interp = Interp::Flat;
      }
      fs_needed[pm.semantic] = FsNeed{eff_pt, pm.type_name};
      res.has_user_varyings = true;
    }
    kept_ptypes.push_back(pt);
    kept_pvals.push_back(pv);
    kept_pmetas.push_back(std::move(pm));
  }

  if (changed) {
    TypeId nfty = fs_mod.ty_func(fs_mod.funcs[fs_fn.id].ret_type, kept_ptypes);
    Function &fs = fs_mod.funcs[fs_fn.id];
    fs.param_types  = std::move(kept_ptypes);
    fs.param_values = std::move(kept_pvals);
    fs.param_meta   = std::move(kept_pmetas);
    fs.func_type    = nfty;
  } else {
    fs_mod.funcs[fs_fn.id].param_meta = std::move(kept_pmetas);
  }
  return changed;
}

bool link_vs_outputs(Module &vs_mod, FuncId vs_fn,
                     const Module &fs_mod,
                     const bs_mem::Map<bs_mem::Str, FsNeed> &fs_needed,
                     GfxLinkResult &res) {
  const Function &vs = vs_mod.funcs[vs_fn.id];
  const bool old_struct = (vs.output_meta.size() > 1u);
  bs_mem::Vec<uint32_t>   keep_idx;
  bs_mem::Vec<TypeId>     new_types;
  bs_mem::Vec<OutputMeta> new_metas;
  bool vs_changed = false;

  for (uint32_t i = 0u; i < vs.output_meta.size(); i++) {
    OutputMeta om = vs.output_meta[i];
    TypeId cur_ty = old_struct ? vs_mod.types[vs.ret_type.id].fields[i] : vs.ret_type;
    if (om.kind == OutputKind::VertexOutput) {
      auto nit = fs_needed.find(om.semantic);
      if (nit == fs_needed.end()) {
        vs_changed = true;
        res.vs_pruned_outs++;
        continue;
      }
      TypeId want_ty = clone_simple_type(fs_mod, nit->second.fs_ty, vs_mod);
      if (want_ty.valid() && want_ty != cur_ty) {
        cur_ty = want_ty;
        om.type_name = nit->second.type_name;
        vs_changed = true;
        res.vs_coerced_outs++;
      } else if (want_ty.valid() && om.type_name != nit->second.type_name) {
        om.type_name = nit->second.type_name;
        vs_changed = true;
      }
    }
    keep_idx.push_back(i);
    new_types.push_back(cur_ty);
    new_metas.push_back(std::move(om));
  }
  if (vs_changed) {
    rewrite_function_returns(vs_mod, vs_fn, keep_idx, new_types, new_metas);
  }
  return vs_changed;
}

bs_mem::Str mesh_data_suffix(const Module &mod, TypeId ty) {
  if (!ty.valid() || ty.id >= mod.types.size()) return {};
  const Type &t = mod.types[ty.id];
  uint32_t vc = 0u;
  const Type *et = &t;
  if (t.kind == TypeKind::Vector) {
    vc = t.bits_or_count;
    if (!t.elem.valid() || t.elem.id >= mod.types.size()) return {};
    et = &mod.types[t.elem.id];
  }
  bs_mem::Str base;
  if (et->kind == TypeKind::Float) base = "f32";
  else if (et->kind == TypeKind::Half) base = "f16";
  else if (et->kind == TypeKind::Int) {
    if (et->bits_or_count == 8u) base = "i8";
    else if (et->bits_or_count == 16u) base = "i16";
    else if (et->bits_or_count == 32u) base = "i32";
    else return {};
  } else {
    return {};
  }
  return vc ? ("v" + bs_mem::to_str(vc) + base) : base;
}

bool get_const_u32(const Module &mod, ValueId v, uint32_t &out) {
  if (!v.valid() || v.id >= mod.values.size()) return false;
  const ValueDef &vd = mod.values[v.id];
  if (vd.kind != ValueKind::Constant || vd.index >= mod.constants.size()) return false;
  const Constant &c = mod.constants[vd.index];
  if (c.kind == ConstKind::Zero) { out = 0u; return true; }
  if (c.kind == ConstKind::Int && c.int_val >= 0) { out = static_cast<uint32_t>(c.int_val); return true; }
  return false;
}

bool mesh_calls_all_const_idx(const Module &mod, const Function &fn, const char *pfx) {
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.op != Op::Call || !ins.callee.valid() || ins.callee.id >= mod.funcs.size()) continue;
      if (mod.funcs[ins.callee.id].name.rfind(pfx, 0) != 0) continue;
      uint32_t idx = 0u;
      if (ins.args.size() != 4u || !get_const_u32(mod, ins.args[1], idx)) return false;
    }
  }
  return true;
}

struct MeshAttrRemap {
  bool     kept = false;
  uint32_t new_idx = 0u;
  TypeId   want_ty;
  FuncId   callee;
};

bool compact_mesh_attr_list(Module &mesh_mod, const Module &fs_mod,
                            bs_mem::Vec<OutputMeta> &attrs, OutputKind kind,
                            const char *call_pfx,
                            const bs_mem::Map<bs_mem::Str, FsNeed> &fs_needed,
                            bs_mem::Map<uint32_t, MeshAttrRemap> &remap,
                            GfxLinkResult &res) {
  bs_mem::Vec<OutputMeta> out;
  out.reserve(attrs.size());
  uint32_t next_idx = 0u;
  bool changed = false;

  for (OutputMeta om : attrs) {
    if (om.kind != kind) {
      out.push_back(std::move(om));
      continue;
    }
    uint32_t old_idx = om.index;
    auto nit = fs_needed.find(om.semantic);
    if (nit == fs_needed.end()) {
      remap[old_idx] = MeshAttrRemap{false, 0u, {}, {}};
      res.vs_pruned_outs++;
      changed = true;
      continue;
    }
    MeshAttrRemap mr;
    mr.kept = true;
    mr.new_idx = next_idx++;
    TypeId wt = clone_simple_type(fs_mod, nit->second.fs_ty, mesh_mod);
    bs_mem::Str sfx = wt.valid() ? mesh_data_suffix(mesh_mod, wt) : bs_mem::Str{};
    if (wt.valid() && !sfx.empty()) {
      mr.want_ty = wt;
      mr.callee = mesh_mod.declare_func(bs_mem::Str(call_pfx) + sfx, mesh_mod.ty_void(),
                                        {mesh_mod.ty_mesh_ptr(), mesh_mod.ty_i32(), mesh_mod.ty_i32(), wt});
      if (om.type_name != nit->second.type_name) {
        om.type_name = nit->second.type_name;
        changed = true;
      }
    }
    if (mr.new_idx != old_idx) {
      om.index = mr.new_idx;
      changed = true;
    }
    remap[old_idx] = mr;
    out.push_back(std::move(om));
  }
  attrs = std::move(out);
  return changed;
}

bool rewrite_mesh_data_calls(Module &mod, FuncId fn_id,
                             const bs_mem::Map<uint32_t, MeshAttrRemap> &vtx_rm, bool do_vtx,
                             const bs_mem::Map<uint32_t, MeshAttrRemap> &prim_rm, bool do_prim,
                             GfxLinkResult &res) {
  bool changed = false;
  const size_t nblocks = mod.funcs[fn_id.id].blocks.size();
  for (size_t bi = 0u; bi < nblocks; bi++) {
    bs_mem::Vec<Inst> orig = std::move(mod.funcs[fn_id.id].blocks[bi].insts);
    bs_mem::Vec<Inst> out;
    out.reserve(orig.size());
    for (Inst &ins : orig) {
      if (ins.op == Op::Call && ins.callee.valid() && ins.callee.id < mod.funcs.size() && ins.args.size() == 4u) {
        const bs_mem::Str &nm = mod.funcs[ins.callee.id].name;
        const bs_mem::Map<uint32_t, MeshAttrRemap> *rm = nullptr;
        if (do_vtx && nm.rfind("air.set_vertex_data_mesh.", 0) == 0) rm = &vtx_rm;
        else if (do_prim && nm.rfind("air.set_primitive_data_mesh.", 0) == 0) rm = &prim_rm;
        uint32_t old_idx = 0u;
        if (rm && get_const_u32(mod, ins.args[1], old_idx)) {
          auto it = rm->find(old_idx);
          if (it != rm->end()) {
            if (!it->second.kept) { changed = true; continue; }
            if (it->second.want_ty.valid() && it->second.callee.valid() &&
                mod.value_type(ins.args[3]) != it->second.want_ty) {
              ins.args[3] = emit_coerce_value(mod, out, ins.args[3], it->second.want_ty);
              ins.callee  = it->second.callee;
              res.vs_coerced_outs++;
              changed = true;
            }
            if (it->second.new_idx != old_idx) {
              ins.args[1] = mod.c_i32(static_cast<int32_t>(it->second.new_idx));
              changed = true;
            }
          }
        }
      }
      out.push_back(std::move(ins));
    }
    mod.funcs[fn_id.id].blocks[bi].insts = std::move(out);
  }
  return changed;
}

bool link_mesh_outputs(Module &mesh_mod, FuncId mesh_fn,
                       const Module &fs_mod,
                       const bs_mem::Map<bs_mem::Str, FsNeed> &fs_needed,
                       GfxLinkResult &res) {
  const bool do_vtx  = mesh_calls_all_const_idx(mesh_mod, mesh_mod.funcs[mesh_fn.id], "air.set_vertex_data_mesh.");
  const bool do_prim = mesh_calls_all_const_idx(mesh_mod, mesh_mod.funcs[mesh_fn.id], "air.set_primitive_data_mesh.");
  bs_mem::Map<uint32_t, MeshAttrRemap> vtx_rm, prim_rm;
  bool changed = false;
  if (do_vtx) {
    bs_mem::Vec<OutputMeta> vattrs = std::move(mesh_mod.funcs[mesh_fn.id].mesh_vtx_attrs);
    if (compact_mesh_attr_list(mesh_mod, fs_mod, vattrs, OutputKind::MeshVertexData,
                               "air.set_vertex_data_mesh.", fs_needed, vtx_rm, res)) {
      changed = true;
    }
    mesh_mod.funcs[mesh_fn.id].mesh_vtx_attrs = std::move(vattrs);
  }
  if (do_prim) {
    bs_mem::Vec<OutputMeta> pattrs = std::move(mesh_mod.funcs[mesh_fn.id].mesh_prim_attrs);
    if (compact_mesh_attr_list(mesh_mod, fs_mod, pattrs, OutputKind::MeshPrimitiveData,
                               "air.set_primitive_data_mesh.", fs_needed, prim_rm, res)) {
      changed = true;
    }
    mesh_mod.funcs[mesh_fn.id].mesh_prim_attrs = std::move(pattrs);
  }
  if (do_vtx || do_prim) {
    if (rewrite_mesh_data_calls(mesh_mod, mesh_fn, vtx_rm, do_vtx, prim_rm, do_prim, res)) {
      changed = true;
    }
  }
  return changed;
}

bool link_fs_rts(Module &fs_mod, FuncId fs_fn, const GfxLinkOpts &opts,
                 GfxLinkResult &res, uint16_t &out_cmask) {
  const Function &fs = fs_mod.funcs[fs_fn.id];
  const bool old_struct = (fs.output_meta.size() > 1u);
  bs_mem::Vec<uint32_t>   keep_idx;
  bs_mem::Vec<TypeId>     new_types;
  bs_mem::Vec<OutputMeta> new_metas;
  bool changed = false;
  uint16_t cmask = 0x100u;

  for (uint32_t i = 0u; i < fs.output_meta.size(); i++) {
    const OutputMeta &om = fs.output_meta[i];
    TypeId cur_ty = old_struct ? fs_mod.types[fs.ret_type.id].fields[i] : fs.ret_type;
    if (om.kind == OutputKind::RenderTarget) {
      if (opts.color_att_mask != 0u && om.index < 32u &&
          ((opts.color_att_mask & (1u << om.index)) == 0u)) {
        changed = true;
        res.fs_pruned_rts++;
        continue;
      }
      if (om.index < 8u) cmask |= static_cast<uint16_t>(1u << om.index);
    }
    keep_idx.push_back(i);
    new_types.push_back(cur_ty);
    new_metas.push_back(om);
  }
  if (changed) {
    rewrite_function_returns(fs_mod, fs_fn, keep_idx, new_types, new_metas);
  }
  out_cmask = cmask;
  return changed;
}

}  // namespace

bool link_gfx_air_pair(Module &vs_mod, FuncId vs_fn,
                       Module &fs_mod, FuncId fs_fn,
                       const GfxLinkOpts &opts, GfxLinkResult *out_res) {
  if (!vs_fn.valid() || vs_fn.id >= vs_mod.funcs.size()) return false;
  if (!fs_fn.valid() || fs_fn.id >= fs_mod.funcs.size()) return false;

  GfxLinkResult res{};
  const bool is_mesh = (vs_mod.funcs[vs_fn.id].stage == Stage::Mesh);

  bs_mem::Set<bs_mem::Str> prod_sems;
  uint32_t zero_bi_mask = 0u;
  {
    const Function &vs = vs_mod.funcs[vs_fn.id];
    if (is_mesh) {
      bool prod_layer = false, prod_vp = false;
      for (const OutputMeta &om : vs.mesh_vtx_attrs) {
        if (om.kind == OutputKind::MeshVertexData) prod_sems.insert(om.semantic);
      }
      for (const OutputMeta &om : vs.mesh_prim_attrs) {
        if (om.kind == OutputKind::MeshPrimitiveData) prod_sems.insert(om.semantic);
        if (om.kind == OutputKind::RenderTargetArrayIndex) prod_layer = true;
        if (om.kind == OutputKind::ViewportArrayIndex)     prod_vp    = true;
      }
      if (!prod_layer) zero_bi_mask |= 1u;
      if (!prod_vp)    zero_bi_mask |= 2u;
    } else {
      for (const OutputMeta &om : vs.output_meta) {
        if (om.kind == OutputKind::VertexOutput) prod_sems.insert(om.semantic);
      }
    }
  }

  bs_mem::Map<bs_mem::Str, FsNeed> fs_needed;
  const bool fs_params_changed = link_fs_params(fs_mod, fs_fn, prod_sems, zero_bi_mask, opts, fs_needed, res);
  const bool vs_changed = is_mesh ? link_mesh_outputs(vs_mod, vs_fn, fs_mod, fs_needed, res)
                                  : link_vs_outputs(vs_mod, vs_fn, fs_mod, fs_needed, res);
  const bool fs_outs_changed = link_fs_rts(fs_mod, fs_fn, opts, res, res.final_color_mask);

  if (vs_changed && opts.opt_level >= 1u) {
    run_scalar_opt(vs_mod, vs_fn);
  }
  if ((fs_params_changed || fs_outs_changed) && opts.opt_level >= 1u) {
    run_scalar_opt(fs_mod, fs_fn);
  }

  if (out_res) *out_res = res;
  return true;
}

}  // namespace bs::mir
