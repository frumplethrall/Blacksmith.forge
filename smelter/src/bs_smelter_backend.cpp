/*
 * Blacksmith/smelter/src/bs_smelter_backend.cpp
 * Pure Guest-Blind & Metal-Blind Smelter Spine Public C23 API Implementation.
 *
 * Implements smelter/contract/bs_smelter.h: opaque bs_smelter_ctx_t lifecycle,
 * pure-C23 opaque bs_smelter_mod_t neutral shader builder -> verified Apple AIR (.metallib),
 * built-in AIR utility kernels, and deterministic Metal 4 ArgumentTable slot/bind-map queries.
 * ZERO guest APIs/formats, ZERO Metal, ZERO Core, ZERO mutable globals (Gate A6).
 */
#include "bs_smelter.h"
#include "bs_nibbler.h"
#include "bs_smelter_ops_cpp.hpp"
#include "bs_smelter_utils_internal.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

struct bs_smelter_ctx {
  bs_mem_t             *mem;
  bs_smelter_deps_t     deps;
  bs_smelter_air_stats  air_stats;
  std::atomic<uint64_t> total_air_bytes{0ull};
  std::atomic<uint32_t> rt_queries_total{0u};
  std::atomic<uint32_t> rt_queries_specialized{0u};
};

struct bs_smelter_mod {
  bs_mem_t           *mem;
  bs::smelter::Module mod;
};

namespace {

constexpr const char *kSmelterStageShort[BS_SMELTER_STAGE_RCALL + 1u] = {
  "VS", "FS", "CS", "TCS", "TES", "TASK", "MESH", "GS",
  "RGEN", "RCHIT", "RMISS", "RAHIT", "RINT", "RCALL"
};

struct SmelterBackendStation {
  bs_nibbler_t *nib;
  const char   *station;
  uint32_t      thresh_us;
  uint32_t      slot;
  uint32_t      gen;
  const char   *op;
  uint64_t      t0;
  SmelterBackendStation(const bs_smelter_ctx_t *ctx, const char *st, uint32_t th_us,
                        uint32_t sl, uint32_t gn, const char *fn)
      : nib(ctx ? ctx->deps.nibbler : nullptr), station(st), thresh_us(th_us),
        slot(sl), gen(gn), op(fn), t0(bs_nibbler_station_begin(nib)) {}
  ~SmelterBackendStation() {
    if (__builtin_expect(t0 != 0ull, 0)) {
      bs_nibbler_station_end(nib, "engine.dair", station, thresh_us, t0, slot, gen, op);
    }
  }
};

void legalize_air_target_intrinsics(bs::smelter::Module &mod) {
  if (mod.air_ver_minor >= 9u) return;
  const size_t nfuncs = mod.funcs.size();
  for (size_t fi = 0u; fi < nfuncs; fi++) {
    if (mod.funcs[fi].is_decl) continue;
    for (size_t bi = 0u; bi < mod.funcs[fi].blocks.size(); bi++) {
      for (size_t ii = 0u; ii < mod.funcs[fi].blocks[bi].insts.size(); ii++) {
        bs::smelter::Inst &ins = mod.funcs[fi].blocks[bi].insts[ii];
        if (ins.op != bs::smelter::Op::Call || !ins.callee.valid() ||
            ins.callee.id >= mod.funcs.size()) {
          continue;
        }
        const bs::smelter::Function &cf = mod.funcs[ins.callee.id];
        if (!cf.is_decl) continue;
        const uint32_t exp28 = bs::smelter::expected_air_sync_atomic_arity(cf.name, mod.air_ver_minor);
        if (exp28 == 0u || ins.args.size() != exp28 + 1u || cf.param_types.size() != exp28 + 1u) {
          continue;
        }
        const bool is_bar = (cf.name == "air.wg.barrier" || cf.name == "air.simdgroup.barrier");
        const size_t drop_idx = is_bar ? 1u : (ins.args.size() - 2u);
        bs_mem::Str name = cf.name;
        const bs::smelter::TypeId ret = cf.ret_type;
        bs_mem::Vec<bs::smelter::TypeId> new_pts;
        bs_mem::Vec<bs::smelter::ValueId> new_args;
        new_pts.reserve(exp28);
        new_args.reserve(exp28);
        for (size_t k = 0u; k < ins.args.size(); k++) {
          if (k == drop_idx) continue;
          new_pts.push_back(cf.param_types[k]);
          new_args.push_back(ins.args[k]);
        }
        const bs::smelter::FuncId fn28 = mod.declare_func(name, ret, new_pts);
        mod.funcs[fi].blocks[bi].insts[ii].callee = fn28;
        mod.funcs[fi].blocks[bi].insts[ii].args   = std::move(new_args);
      }
    }
  }
}

void smelter_apply_target(bs::smelter::Module &mod, uint32_t target_air_ver,
                          uint8_t *out_amin, uint8_t *out_mmaj, uint8_t *out_mmin) {
  if (target_air_ver == BS_SMELTER_TARGET_M41_AIR29) {
    mod.air_ver_minor   = 9u;
    mod.metal_ver_major = 4u;
    mod.metal_ver_minor = 1u;
  } else if (target_air_ver == BS_SMELTER_TARGET_M40_AIR29) {
    mod.air_ver_minor   = 9u;
    mod.metal_ver_major = 4u;
    mod.metal_ver_minor = 0u;
  } else {
    mod.air_ver_minor   = 8u;
    mod.metal_ver_major = 4u;
    mod.metal_ver_minor = 0u;
  }
  legalize_air_target_intrinsics(mod);
  if (out_amin) *out_amin = mod.air_ver_minor;
  if (out_mmaj) *out_mmaj = mod.metal_ver_major;
  if (out_mmin) *out_mmin = mod.metal_ver_minor;
}

const char *smelter_classify_reject_reason(uint32_t stage, const char *reason) {
  if (reason && (strncmp(reason, "verify", 6u) == 0 ||
                 strncmp(reason, "link_verify", 11u) == 0 ||
                 strcmp(reason, "emit_empty") == 0)) {
    return "mir_verify_fail";
  }
  if (reason && strcmp(reason, "link_gfx_pair") == 0) return "link_gfx_fail";
  if (reason && (strcmp(reason, "emit_cap") == 0 || strcmp(reason, "emit_copy_out") == 0 ||
                 strcmp(reason, "tess_emit_cap") == 0 || strcmp(reason, "gs_emit_cap") == 0)) {
    return "emit_buf_overflow";
  }
  if (stage == BS_SMELTER_STAGE_TES || stage == BS_SMELTER_STAGE_TCS || stage == BS_SMELTER_STAGE_GS) {
    return "tess_gs_reject";
  }
  return "shader_reject";
}

void smelter_note_reject(bs_smelter_ctx_t *ctx, uint32_t stage, uint32_t wc, const char *reason,
                         uint32_t code, uint32_t line, const char *detail, const char *op) {
  const char *r = reason ? reason : "other";
  const char *d = detail ? detail : "";
  if (!ctx) return;
  if (ctx->deps.nibbler) {
    const char *st_nm = (stage <= BS_SMELTER_STAGE_RCALL) ? kSmelterStageShort[stage] : "?";
    bs_nibbler_fault(ctx->deps.nibbler, "engine.dair", BS_NIB_LEVEL_ERROR,
                     smelter_classify_reject_reason(stage, r), op ? op : __func__,
                     wc, line, BS_NIB_FMT_STR_U32, st_nm, code);
  }
  (void)forge_air::air_record_reject(&ctx->air_stats, stage, r, code, line, d);
  if (ctx->deps.reject_fn) {
    bs_smelter_reject_info_t info{ stage, code, line, wc, r, d };
    ctx->deps.reject_fn(ctx->deps.cb_ctx, &info);
  }
  if (ctx->deps.log_fn && ((ctx->deps.flags & BS_SMELTER_CTX_FLAG_TRACE_REJECTS) != 0u)) {
    char msg[256];
    if (d[0] != '\0') {
      snprintf(msg, sizeof(msg), "smelter reject stage=%u reason=%s code=%u line=%u detail=%s",
               stage, r, code, line, d);
    } else {
      snprintf(msg, sizeof(msg), "smelter reject stage=%u reason=%s code=%u line=%u",
               stage, r, code, line);
    }
    ctx->deps.log_fn(ctx->deps.cb_ctx, 1, msg);
  }
}

bs::smelter::FuncId smelter_find_entry(const bs::smelter::Module &mod) {
  for (uint32_t i = 0u; i < mod.funcs.size(); i++) {
    if (!mod.funcs[i].is_decl) return bs::smelter::FuncId{i};
  }
  return {};
}

int smelter_verify_fn(bs_smelter_ctx_t *ctx, const bs::smelter::Module &mod, bs::smelter::FuncId fn,
                      uint32_t stage, uint32_t wc, const char *tag, uint32_t line, const char *op) {
  bs::smelter::VerifyReport vrep;
  if (bs::smelter::verify_entry_report(mod, fn, &vrep)) return BS_SMELTER_OK;
  if (ctx && ctx->deps.nibbler && ((ctx->deps.flags & BS_SMELTER_CTX_FLAG_TRACE_REJECTS) != 0u)) {
    const char *st_nm = (stage <= BS_SMELTER_STAGE_RCALL) ? kSmelterStageShort[stage] : "?";
    bs_nibbler_fault(ctx->deps.nibbler, "engine.dair", BS_NIB_LEVEL_WARN, "air_verify_trace",
                     op ? op : __func__, wc, line, BS_NIB_FMT_STR_U32, st_nm, (uint32_t)vrep.code);
  }
  smelter_note_reject(ctx, stage, wc, tag, (uint32_t)vrep.code, line, vrep.detail.c_str(), op);
  return BS_SMELTER_ERR_VERIFY;
}

uint8_t smelter_collect_fs_tbdr_flags(const bs::smelter::Module &mod) {
  uint8_t flags = 0u;
  for (const bs::smelter::Function &fn : mod.funcs) {
    if (fn.is_decl || fn.stage != bs::smelter::Stage::Fragment) continue;
    if (fn.early_fragment_tests) flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_EARLY_Z);
    for (const bs::smelter::ParamMeta &pm : fn.param_meta) {
      if (pm.kind == bs::smelter::ParamKind::PrimitiveId) {
        flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_PRIM_ID);
      }
    }
    for (const bs::smelter::OutputMeta &om : fn.output_meta) {
      if (om.kind == bs::smelter::OutputKind::DepthAny) {
        flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_DEPTH_OUT);
      } else if (om.kind == bs::smelter::OutputKind::SampleMask) {
        flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_SAMPLE_MASK);
      }
    }
    for (const bs::smelter::BasicBlock &bb : fn.blocks) {
      for (const bs::smelter::Inst &ins : bb.insts) {
        if (ins.op == bs::smelter::Op::Call) {
          if (!ins.callee.valid() || ins.callee.id >= mod.funcs.size()) {
            flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_SIDE_EFFECTS);
            continue;
          }
          const bs_mem::Str &nm = mod.funcs[ins.callee.id].name;
          if (nm == "air.discard_fragment") {
            flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_DISCARD);
          } else {
            uint32_t cls = bs::smelter::classify_air_intrinsic(nm);
            if (cls == 0u || (cls == 6u && bs::smelter::is_air_barrier_intrinsic(nm))) {
              flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_SIDE_EFFECTS);
            }
          }
        } else if (ins.op == bs::smelter::Op::IndirectCall) {
          flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_SIDE_EFFECTS);
        } else if (ins.op == bs::smelter::Op::Store && !ins.args.empty()) {
          bs::smelter::TypeId pty = mod.value_type(ins.args[0]);
          if (!pty.valid() || pty.id >= mod.types.size() ||
              mod.types[pty.id].kind != bs::smelter::TypeKind::Pointer ||
              mod.types[pty.id].bits_or_count != 0u) {
            flags |= static_cast<uint8_t>(BS_SMELTER_FS_FLAG_SIDE_EFFECTS);
          }
        }
      }
    }
  }
  return flags;
}

void smelter_maybe_promote_early_z(bs::smelter::Module &mod, bs::smelter::FuncId fn, uint32_t compile_flags) {
  if ((compile_flags & BS_SMELTER_COMPILE_FLAG_AUTO_EARLY_Z) == 0u) return;
  if (!fn.valid() || fn.id >= mod.funcs.size()) return;
  bs::smelter::Function &f = mod.funcs[fn.id];
  if (f.is_decl || f.stage != bs::smelter::Stage::Fragment || f.early_fragment_tests) return;
  constexpr uint8_t kEarlyZBlockers = static_cast<uint8_t>(
      BS_SMELTER_FS_FLAG_DISCARD | BS_SMELTER_FS_FLAG_DEPTH_OUT |
      BS_SMELTER_FS_FLAG_SAMPLE_MASK | BS_SMELTER_FS_FLAG_SIDE_EFFECTS);
  if ((smelter_collect_fs_tbdr_flags(mod) & kEarlyZBlockers) == 0u) {
    f.early_fragment_tests = true;
  }
}

uint32_t smelter_stage_from_mir(bs::smelter::Stage st) {
  struct StageRow { bs::smelter::Stage mir; uint32_t pub; };
  static constexpr StageRow kStageMap[] = {
    { bs::smelter::Stage::Vertex,       BS_SMELTER_STAGE_VS   },
    { bs::smelter::Stage::Fragment,     BS_SMELTER_STAGE_FS   },
    { bs::smelter::Stage::Kernel,       BS_SMELTER_STAGE_CS   },
    { bs::smelter::Stage::Visible,      BS_SMELTER_STAGE_RGEN },
    { bs::smelter::Stage::Intersection, BS_SMELTER_STAGE_RINT },
    { bs::smelter::Stage::Mesh,         BS_SMELTER_STAGE_MESH },
    { bs::smelter::Stage::Object,       BS_SMELTER_STAGE_TASK },
  };
  for (const StageRow &r : kStageMap) {
    if (r.mir == st) return r.pub;
  }
  return BS_SMELTER_STAGE_VS;
}

void smelter_legalize_agx_fn(bs::smelter::Module &mod, bs::smelter::FuncId fn) {
  bs::smelter::clean_and_canonicalize_cfg(mod, fn);
  bs::smelter::legalize_agx_null_checks(mod, fn);
  bs::smelter::legalize_agx_byte_allocas(mod, fn);
  bs::smelter::legalize_agx_pos_inf(mod, fn);
}

int smelter_optimize_and_verify_fn(bs_smelter_ctx_t *ctx, bs::smelter::Module &mod, bs::smelter::FuncId fn,
                                   uint32_t stage, uint32_t wc, uint32_t wg_total,
                                   uint32_t opt_level, bool strict_verify, uint32_t compile_flags,
                                   const char *ssa_tag, const char *fin_tag, const char *op) {
  bs::smelter::clean_and_canonicalize_cfg(mod, fn);
  bs::smelter::promote_allocas_to_ssa(mod, fn);
  if (strict_verify) {
    int rc = smelter_verify_fn(ctx, mod, fn, stage, wc, ssa_tag ? ssa_tag : "verify_ssa", __LINE__, op);
    if (rc != BS_SMELTER_OK) return rc;
  }
  if (opt_level >= 1u) {
    bs::smelter::run_scalar_opt(mod, fn);
    if (strict_verify) {
      int rc = smelter_verify_fn(ctx, mod, fn, stage, wc, "verify_opt", __LINE__, op);
      if (rc != BS_SMELTER_OK) return rc;
    }
  }
  if (stage == BS_SMELTER_STAGE_FS && (compile_flags & BS_SMELTER_COMPILE_FLAG_STRIP_DISCARD) != 0u) {
    if (bs::smelter::strip_fragment_discards(mod, fn) > 0u) {
      if (opt_level >= 1u) bs::smelter::run_scalar_opt(mod, fn);
      bs::smelter::clean_and_canonicalize_cfg(mod, fn);
      if (strict_verify) {
        int rc = smelter_verify_fn(ctx, mod, fn, stage, wc, "verify_strip_discard", __LINE__, op);
        if (rc != BS_SMELTER_OK) return rc;
      }
    }
  }
  if (opt_level >= 2u) {
    bs::smelter::AgxOptStats agx_st{};
    bs::smelter::run_agx_opt(mod, fn, wg_total, &agx_st);
    if (ctx && agx_st.rt_queries_total > 0u) {
      ctx->rt_queries_total.fetch_add(agx_st.rt_queries_total, std::memory_order_relaxed);
    }
    if (ctx && agx_st.rt_queries_specialized > 0u) {
      ctx->rt_queries_specialized.fetch_add(agx_st.rt_queries_specialized, std::memory_order_relaxed);
    }
    if (strict_verify) {
      int rc = smelter_verify_fn(ctx, mod, fn, stage, wc, "verify_agx", __LINE__, op);
      if (rc != BS_SMELTER_OK) return rc;
    }
  }
  smelter_legalize_agx_fn(mod, fn);
  if (stage == BS_SMELTER_STAGE_FS) smelter_maybe_promote_early_z(mod, fn, compile_flags);
  return smelter_verify_fn(ctx, mod, fn, stage, wc, fin_tag ? fin_tag : "verify", __LINE__, op);
}

int smelter_optimize_and_verify_mod(bs_smelter_ctx_t *ctx, bs::smelter::Module &mod,
                                    uint32_t stage, uint32_t wc, uint32_t wg_total,
                                    uint32_t opt_level, bool strict_verify, uint32_t compile_flags,
                                    const char *ssa_tag, const char *fin_tag, const char *op) {
  uint32_t entries = 0u;
  for (uint32_t i = 0u; i < mod.funcs.size(); i++) {
    if (mod.funcs[i].is_decl) continue;
    uint32_t fn_stage = (entries == 0u) ? stage : smelter_stage_from_mir(mod.funcs[i].stage);
    entries++;
    int rc = smelter_optimize_and_verify_fn(ctx, mod, bs::smelter::FuncId{i}, fn_stage, wc, wg_total,
                                            opt_level, strict_verify, compile_flags, ssa_tag, fin_tag, op);
    if (rc != BS_SMELTER_OK) return rc;
  }
  if (entries == 0u) {
    smelter_note_reject(ctx, stage, wc, "emit_empty", 0u, __LINE__, nullptr, op);
    return BS_SMELTER_ERR_INVALID;
  }
  return BS_SMELTER_OK;
}

int smelter_emit_mod_bytes(bs_smelter_ctx_t *ctx, const bs::smelter::Module &mod,
                           uint32_t stage, uint32_t wc, uint8_t *out_air, uint32_t out_cap,
                           uint32_t *out_len, const char *op) {
  bs_mem::Vec<uint8_t> bytes = bs::smelter::emit_metallib(mod);
  if (bytes.empty()) {
    smelter_note_reject(ctx, stage, wc, "emit_empty", 0u, __LINE__, nullptr, op);
    return BS_SMELTER_ERR_VERIFY;
  }
  if (bytes.size() > (size_t)out_cap) {
    smelter_note_reject(ctx, stage, wc, "emit_cap", (uint32_t)bytes.size(), __LINE__, nullptr, op);
    return BS_SMELTER_ERR_OVERFLOW;
  }
  uint32_t written = forge_air::copy_out(ctx->mem, bytes, out_air, out_cap);
  if (written == 0u) {
    smelter_note_reject(ctx, stage, wc, "emit_copy_out", out_cap, __LINE__, nullptr, op);
    return BS_SMELTER_ERR_OVERFLOW;
  }
  forge_air::air_record_ok(&ctx->air_stats);
  ctx->total_air_bytes.fetch_add((uint64_t)written, std::memory_order_relaxed);
  if (out_len) *out_len = written;
  return BS_SMELTER_OK;
}

uint16_t smelter_collect_color_mask(const bs::smelter::Module &mod) {
  uint16_t mask = 0u;
  bool any_fs = false;
  for (const bs::smelter::Function &fn : mod.funcs) {
    if (fn.is_decl || fn.stage != bs::smelter::Stage::Fragment) continue;
    any_fs = true;
    for (const bs::smelter::OutputMeta &om : fn.output_meta) {
      if (om.kind == bs::smelter::OutputKind::RenderTarget && om.index < 8u) {
        mask |= static_cast<uint16_t>(1u << om.index);
      }
    }
  }
  return any_fs ? static_cast<uint16_t>(0x100u | mask) : 0u;
}

uint8_t smelter_collect_disc_ts(const bs::smelter::Module &mod) {
  for (const bs::smelter::Function &fn : mod.funcs) {
    if (fn.is_decl) continue;
    for (const bs::smelter::ParamMeta &pm : fn.param_meta) {
      if (pm.kind >= bs::smelter::ParamKind::Texture1D && pm.kind <= bs::smelter::ParamKind::Sampler) {
        return 1u;
      }
    }
  }
  return 0u;
}

void smelter_fill_pair_artifacts(const bs::smelter::Module &vs_mod, const bs::smelter::Module &fs_mod,
                                 const bs::smelter::GfxLinkResult &lres, uint32_t vlen, uint32_t flen,
                                 uint8_t amin, uint8_t mmaj, uint8_t mmin,
                                 bs_smelter_artifact_t *out_vs_art, bs_smelter_artifact_t *out_fs_art,
                                 bs_smelter_gfx_link_result_t *out_link) {
  if (out_link) {
    out_link->vs_pruned_outs    = lres.vs_pruned_outs;
    out_link->fs_synth_ins      = lres.fs_synth_ins;
    out_link->vs_coerced_outs   = lres.vs_coerced_outs;
    out_link->fs_pruned_rts     = lres.fs_pruned_rts;
    out_link->final_color_mask  = lres.final_color_mask;
    out_link->has_user_varyings = lres.has_user_varyings ? 1u : 0u;
  }
  if (out_vs_art) {
    out_vs_art->byte_len          = vlen;
    out_vs_art->air_ver_minor     = amin;
    out_vs_art->metal_ver_major   = mmaj;
    out_vs_art->metal_ver_minor   = mmin;
    out_vs_art->has_user_varyings = lres.has_user_varyings ? 1u : 0u;
    out_vs_art->used_disc_ts      = smelter_collect_disc_ts(vs_mod);
  }
  if (out_fs_art) {
    out_fs_art->byte_len          = flen;
    out_fs_art->color_out_mask    = lres.final_color_mask;
    out_fs_art->air_ver_minor     = amin;
    out_fs_art->metal_ver_major   = mmaj;
    out_fs_art->metal_ver_minor   = mmin;
    out_fs_art->has_user_varyings = lres.has_user_varyings ? 1u : 0u;
    out_fs_art->used_disc_ts      = smelter_collect_disc_ts(fs_mod);
    out_fs_art->fs_tbdr_flags     = smelter_collect_fs_tbdr_flags(fs_mod);
  }
}

}  // namespace

extern "C" {

bs_smelter_ctx_t *bs_smelter_ctx_create(const bs_smelter_deps_t *deps) {
  bs_mem_t *mem = deps ? deps->mem : nullptr;
  bs_smelter_ctx_t *ctx = bs_mem::create_on<bs_smelter_ctx>(mem);
  if (!ctx) return nullptr;
  ctx->mem = mem;
  bs_mem_zero(mem, &ctx->deps, sizeof(ctx->deps));
  if (deps) {
    bs_mem::copy_obj(ctx->deps, *deps, mem);
  } else {
    ctx->deps.target_air_ver = BS_SMELTER_TARGET_M40_AIR28;
    ctx->deps.opt_level      = 2u;
  }
  ctx->deps.mem = mem;
  return ctx;
}

void bs_smelter_ctx_destroy(bs_smelter_ctx_t *ctx) {
  if (!ctx) return;
  bs_mem_t *mem = ctx->mem;
  bs_mem::destroy_on(mem, ctx);
}

bs_smelter_mod_t *bs_smelter_mod_create(bs_smelter_ctx_t *ctx) {
  bs_mem_t *mem = ctx ? ctx->mem : nullptr;
  bs_smelter_mod_t *m = bs_mem::create_on<bs_smelter_mod>(mem);
  if (!m) return nullptr;
  m->mem = mem;
  smelter_apply_target(m->mod, ctx ? ctx->deps.target_air_ver : BS_SMELTER_TARGET_M40_AIR28,
                       nullptr, nullptr, nullptr);
  return m;
}

void bs_smelter_mod_destroy(bs_smelter_mod_t *mod) {
  if (!mod) return;
  bs_mem_t *mem = mod->mem;
  bs_mem::destroy_on(mem, mod);
}

void *bs_smelter_mod_ops_ptr(bs_smelter_mod_t *mod) {
  return mod ? static_cast<void *>(&mod->mod) : nullptr;
}

void bs_smelter_note_reject(bs_smelter_ctx_t *ctx, uint32_t stage, uint32_t word_count,
                            const char *reason, uint32_t code, uint32_t line,
                            const char *detail, const char *op) {
  smelter_note_reject(ctx, stage, word_count, reason, code, line, detail, op);
}

int bs_smelter_mod_add_fullscreen_vs(bs_smelter_mod_t *mod, const char *entry_name, float ndc_z) {
  if (!mod || !entry_name || entry_name[0] == '\0') return BS_SMELTER_ERR_INVALID;
  bs::smelter::Module &m = mod->mod;
  bs::smelter::ParamMeta pm0;
  pm0.kind      = bs::smelter::ParamKind::VertexId;
  pm0.type_name = "uint";
  pm0.arg_name  = "vid";
  bs::smelter::OutputMeta om0;
  om0.kind      = bs::smelter::OutputKind::Position;
  om0.type_name = "float4";
  om0.arg_name  = "pos";
  bs::smelter::FuncId vs = m.add_entry(entry_name, bs::smelter::Stage::Vertex, m.ty_f4(),
                                       {m.ty_i32()}, {pm0}, {om0});
  if (!vs.valid()) return BS_SMELTER_ERR_INVALID;
  bs::smelter::Builder b(m, vs);
  forge_air::FsTriOut tri = forge_air::emit_fullscreen_tri_pos(m, b, b.param(0u), m.c_float(ndc_z), false);
  b.ret(tri.pos);
  return BS_SMELTER_OK;
}

int bs_smelter_mod_add_const_color_fs(bs_smelter_mod_t *mod, const char *entry_name, const float rgba[4]) {
  if (!mod || !entry_name || entry_name[0] == '\0' || !rgba) return BS_SMELTER_ERR_INVALID;
  bs::smelter::Module &m = mod->mod;
  bs::smelter::OutputMeta om0;
  om0.kind      = bs::smelter::OutputKind::RenderTarget;
  om0.index     = 0u;
  om0.type_name = "float4";
  om0.arg_name  = "color";
  bs::smelter::FuncId fs = m.add_entry(entry_name, bs::smelter::Stage::Fragment, m.ty_f4(),
                                       {}, {}, {om0});
  if (!fs.valid()) return BS_SMELTER_ERR_INVALID;
  bs::smelter::Builder b(m, fs);
  b.ret(m.c_f4(rgba[0], rgba[1], rgba[2], rgba[3]));
  return BS_SMELTER_OK;
}

int bs_smelter_mod_emit_metallib(bs_smelter_ctx_t *ctx, bs_smelter_mod_t *mod,
                                 uint8_t *out_air, uint32_t out_cap,
                                 bs_smelter_artifact_t *out_art) {
  if (out_art) bs_mem_zero(ctx ? ctx->mem : nullptr, out_art, sizeof(*out_art));
  if (!ctx || !mod || !out_air || out_cap < 256u) {
    smelter_note_reject(ctx, BS_SMELTER_STAGE_VS, 0u, "invalid_mod_emit", out_cap, __LINE__, nullptr, __func__);
    return BS_SMELTER_ERR_INVALID;
  }
  SmelterBackendStation sc(ctx, "smelter_emit", 4000u, 0u, (uint32_t)mod->mod.funcs.size(), __func__);
  uint8_t amin = 8u, mmaj = 4u, mmin = 0u;
  smelter_apply_target(mod->mod, ctx->deps.target_air_ver, &amin, &mmaj, &mmin);

  uint32_t entries = 0u;
  uint32_t emit_stage = BS_SMELTER_STAGE_VS;
  for (uint32_t i = 0u; i < mod->mod.funcs.size(); i++) {
    if (mod->mod.funcs[i].is_decl) continue;
    uint32_t fn_stage = smelter_stage_from_mir(mod->mod.funcs[i].stage);
    if (entries == 0u) emit_stage = fn_stage;
    entries++;
    int vrc = smelter_verify_fn(ctx, mod->mod, bs::smelter::FuncId{i}, fn_stage, 0u, "verify", __LINE__, __func__);
    if (vrc != BS_SMELTER_OK) return vrc;
  }
  if (entries == 0u) {
    smelter_note_reject(ctx, emit_stage, 0u, "emit_empty", 0u, __LINE__, nullptr, __func__);
    return BS_SMELTER_ERR_INVALID;
  }

  uint32_t written = 0u;
  int erc = smelter_emit_mod_bytes(ctx, mod->mod, emit_stage, 0u, out_air, out_cap, &written, __func__);
  if (erc != BS_SMELTER_OK) return erc;
  if (out_art) {
    out_art->byte_len        = written;
    out_art->wg_size[0]      = 1u;
    out_art->wg_size[1]      = 1u;
    out_art->wg_size[2]      = 1u;
    out_art->color_out_mask  = smelter_collect_color_mask(mod->mod);
    out_art->air_ver_minor   = amin;
    out_art->metal_ver_major = mmaj;
    out_art->metal_ver_minor = mmin;
    out_art->used_disc_ts    = smelter_collect_disc_ts(mod->mod);
    out_art->fs_tbdr_flags   = smelter_collect_fs_tbdr_flags(mod->mod);
  }
  return BS_SMELTER_OK;
}

int bs_smelter_mod_compile(bs_smelter_ctx_t *ctx, bs_smelter_mod_t *mod,
                           const bs_smelter_mod_compile_opts_t *opts,
                           uint8_t *out_air, uint32_t out_cap,
                           bs_smelter_artifact_t *out_art) {
  if (out_art) bs_mem_zero(ctx ? ctx->mem : nullptr, out_art, sizeof(*out_art));
  uint32_t stage = opts ? opts->stage : BS_SMELTER_STAGE_VS;
  uint32_t wc    = opts ? opts->word_count : 0u;
  if (!ctx || !mod || !out_air || out_cap < 256u) {
    smelter_note_reject(ctx, stage, wc, "invalid_mod_compile", out_cap, __LINE__, nullptr, __func__);
    return BS_SMELTER_ERR_INVALID;
  }
  SmelterBackendStation sc(ctx, "dair_compile", 4000u, stage, wc, __func__);
  uint32_t target = opts ? opts->target_air_ver : ctx->deps.target_air_ver;
  uint32_t opt    = opts ? opts->opt_level : ctx->deps.opt_level;
  bool     strict = opts ? (opts->strict_verify != 0u)
                         : ((ctx->deps.flags & BS_SMELTER_CTX_FLAG_STRICT_VERIFY) != 0u);
  uint32_t cflags = opts ? opts->compile_flags : 0u;
  uint8_t amin = 8u, mmaj = 4u, mmin = 0u;
  smelter_apply_target(mod->mod, target, &amin, &mmaj, &mmin);

  int rc = smelter_optimize_and_verify_mod(ctx, mod->mod, stage, wc,
                                           opts ? opts->wg_total : 0u, opt, strict, cflags,
                                           opts ? opts->ssa_tag : nullptr,
                                           opts ? opts->fin_tag : nullptr, __func__);
  if (rc != BS_SMELTER_OK) return rc;

  uint32_t written = 0u;
  rc = smelter_emit_mod_bytes(ctx, mod->mod, stage, wc, out_air, out_cap, &written, __func__);
  if (rc != BS_SMELTER_OK) return rc;

  if (out_art) {
    out_art->byte_len        = written;
    out_art->color_out_mask  = smelter_collect_color_mask(mod->mod);
    out_art->air_ver_minor   = amin;
    out_art->metal_ver_major = mmaj;
    out_art->metal_ver_minor = mmin;
    out_art->used_disc_ts    = smelter_collect_disc_ts(mod->mod);
    out_art->fs_tbdr_flags   = smelter_collect_fs_tbdr_flags(mod->mod);
  }
  return BS_SMELTER_OK;
}

int bs_smelter_mod_compile_gfx_pair(bs_smelter_ctx_t *ctx,
                                    bs_smelter_mod_t *vs_mod,
                                    bs_smelter_mod_t *fs_mod,
                                    const bs_smelter_gfx_link_opts_t *opts,
                                    uint8_t *out_vs_air, uint32_t vs_cap,
                                    bs_smelter_artifact_t *out_vs_art,
                                    uint8_t *out_fs_air, uint32_t fs_cap,
                                    bs_smelter_artifact_t *out_fs_art,
                                    bs_smelter_gfx_link_result_t *out_link) {
  if (out_vs_art) bs_mem_zero(ctx ? ctx->mem : nullptr, out_vs_art, sizeof(*out_vs_art));
  if (out_fs_art) bs_mem_zero(ctx ? ctx->mem : nullptr, out_fs_art, sizeof(*out_fs_art));
  if (out_link)   bs_mem_zero(ctx ? ctx->mem : nullptr, out_link, sizeof(*out_link));
  uint32_t vwc = opts ? opts->vs_word_count : 0u;
  uint32_t fwc = opts ? opts->fs_word_count : 0u;
  if (!ctx || !vs_mod || !fs_mod || !out_vs_air || vs_cap < 256u || !out_fs_air || fs_cap < 256u) {
    smelter_note_reject(ctx, BS_SMELTER_STAGE_VS, vwc, "invalid_gfx_pair", vs_cap, __LINE__, nullptr, __func__);
    return BS_SMELTER_ERR_INVALID;
  }
  SmelterBackendStation sc(ctx, "smelter_link", 4000u, vwc, fwc, __func__);
  uint32_t target = opts ? opts->target_air_ver : ctx->deps.target_air_ver;
  uint32_t opt    = opts ? opts->opt_level : ctx->deps.opt_level;
  bool     strict = opts ? (opts->strict_verify != 0u)
                         : ((ctx->deps.flags & BS_SMELTER_CTX_FLAG_STRICT_VERIFY) != 0u);
  uint32_t cflags = opts ? opts->compile_flags : 0u;
  uint8_t amin = 8u, mmaj = 4u, mmin = 0u;
  smelter_apply_target(vs_mod->mod, target, &amin, &mmaj, &mmin);
  smelter_apply_target(fs_mod->mod, target, nullptr, nullptr, nullptr);

  bs::smelter::FuncId vs_fn_pre = smelter_find_entry(vs_mod->mod);
  uint32_t vs_stage = (vs_fn_pre.valid() && vs_mod->mod.funcs[vs_fn_pre.id].stage == bs::smelter::Stage::Mesh)
                          ? BS_SMELTER_STAGE_MESH : BS_SMELTER_STAGE_VS;
  int rc = smelter_optimize_and_verify_mod(ctx, vs_mod->mod, vs_stage, vwc, 0u, opt, strict, 0u, nullptr, nullptr, __func__);
  if (rc != BS_SMELTER_OK) return rc;
  rc = smelter_optimize_and_verify_mod(ctx, fs_mod->mod, BS_SMELTER_STAGE_FS, fwc, 0u, opt, strict, cflags, nullptr, nullptr, __func__);
  if (rc != BS_SMELTER_OK) return rc;

  bs::smelter::FuncId vs_fn = smelter_find_entry(vs_mod->mod);
  bs::smelter::FuncId fs_fn = smelter_find_entry(fs_mod->mod);
  bs::smelter::GfxLinkOpts lopts;
  lopts.color_att_mask      = opts ? opts->color_att_mask : 0u;
  lopts.provoking_flat_mask = opts ? opts->provoking_flat_mask : 0u;
  lopts.opt_level           = opt;
  bs::smelter::GfxLinkResult lres;
  if (!bs::smelter::link_gfx_air_pair(vs_mod->mod, vs_fn, fs_mod->mod, fs_fn, lopts, &lres)) {
    smelter_note_reject(ctx, vs_stage, vwc, "link_gfx_pair", 0u, __LINE__, nullptr, __func__);
    return BS_SMELTER_ERR_VERIFY;
  }
  smelter_legalize_agx_fn(vs_mod->mod, vs_fn);
  smelter_legalize_agx_fn(fs_mod->mod, fs_fn);
  smelter_maybe_promote_early_z(fs_mod->mod, fs_fn, cflags);
  rc = smelter_verify_fn(ctx, vs_mod->mod, vs_fn, vs_stage, vwc, "link_verify_vs", __LINE__, __func__);
  if (rc != BS_SMELTER_OK) return rc;
  rc = smelter_verify_fn(ctx, fs_mod->mod, fs_fn, BS_SMELTER_STAGE_FS, fwc, "link_verify_fs", __LINE__, __func__);
  if (rc != BS_SMELTER_OK) return rc;

  uint32_t vlen = 0u, flen = 0u;
  rc = smelter_emit_mod_bytes(ctx, vs_mod->mod, vs_stage, vwc, out_vs_air, vs_cap, &vlen, __func__);
  if (rc != BS_SMELTER_OK) return rc;
  rc = smelter_emit_mod_bytes(ctx, fs_mod->mod, BS_SMELTER_STAGE_FS, fwc, out_fs_air, fs_cap, &flen, __func__);
  if (rc != BS_SMELTER_OK) return rc;

  smelter_fill_pair_artifacts(vs_mod->mod, fs_mod->mod, lres, vlen, flen,
                              amin, mmaj, mmin, out_vs_art, out_fs_art, out_link);
  return BS_SMELTER_OK;
}

uint32_t bs_smelter_get_util_air(bs_smelter_util_kind_t kind,
                                 const bs_smelter_util_cfg_t *cfg_or_null,
                                 uint8_t *out_air, uint32_t out_cap) {
  if (!out_air || out_cap < 256u) return 0u;
  if (cfg_or_null && cfg_or_null->size != 0u && cfg_or_null->size < (uint32_t)sizeof(*cfg_or_null)) {
    return 0u;
  }
  return forge_air::copy_out(nullptr,
                             forge_air::build_util_metallib(static_cast<uint32_t>(kind), cfg_or_null),
                             out_air, out_cap);
}

void bs_smelter_get_stats(const bs_smelter_ctx_t *ctx, bs_smelter_stats_t *out_stats) {
  if (!out_stats) return;
  bs_mem_zero(ctx ? ctx->mem : nullptr, out_stats, sizeof(*out_stats));
  if (!ctx) return;
  ScopedBsLock lk(ctx->air_stats.mtx);
  out_stats->compiled_ok     = ctx->air_stats.ok_total;
  out_stats->rejected        = ctx->air_stats.rej_total;
  out_stats->total_air_bytes = ctx->total_air_bytes.load(std::memory_order_relaxed);
  out_stats->target_air_ver         = ctx->deps.target_air_ver;
  out_stats->opt_level              = ctx->deps.opt_level;
  out_stats->rt_queries_total       = ctx->rt_queries_total.load(std::memory_order_relaxed);
  out_stats->rt_queries_specialized = ctx->rt_queries_specialized.load(std::memory_order_relaxed);
}

void bs_smelter_dump_reject_stats(const bs_smelter_ctx_t *ctx) {
  if (!ctx) return;
  forge_air::air_dump_reject_stats(&ctx->air_stats, ctx->deps.nibbler);
}

uint32_t bs_smelter_format_reject_stats(const bs_smelter_ctx_t *ctx, char *out_buf, uint32_t out_cap) {
  if (!ctx) {
    if (out_buf && out_cap > 0u) out_buf[0] = '\0';
    return 0u;
  }
  return forge_air::air_format_reject_stats(&ctx->air_stats, out_buf, out_cap);
}

}  // extern "C"
