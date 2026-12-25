/*
 * Blacksmith/smelter/src/bs_smelter_compiler_internal.hpp
 * Smelter-private compiler pass, verifier, linker, bitcode emitter, and stats declarations.
 *
 * Sealed strictly inside smelter/src/ (Constitutional Gate #6 — zero compilation on Patrons).
 * Never exposed in smelter/contract/ or included by any Patron or Kit.
 */
#ifndef BS_SMELTER_COMPILER_INTERNAL_HPP
#define BS_SMELTER_COMPILER_INTERNAL_HPP

#include "bs_bellows_lock.h"
#include "bs_bellows_os.h"
#include "bs_smelter_ops_cpp.hpp"

struct bs_nibbler;

struct ScopedBsLock {
  bs_lock_t &lk;
  explicit ScopedBsLock(bs_lock_t &m) : lk(m) { bs_lock_lock(&lk); }
  ~ScopedBsLock() { bs_lock_unlock(&lk); }
  ScopedBsLock(const ScopedBsLock &) = delete;
  ScopedBsLock &operator=(const ScopedBsLock &) = delete;
};

struct bs_smelter_air_stats {
  bs_mem_t *own_mem = nullptr;
  struct Bucket {
    char        reason[32];
    uint32_t    code;
    uint32_t    line;
    uint32_t    stage;
    uint32_t    count;
    char        detail[96];
  };
  mutable bs_lock_t  mtx = BS_LOCK_INIT;
  Bucket             buckets[128];
  uint32_t           used = 0u;
  uint32_t           rej_total = 0u;
  uint32_t           ok_total = 0u;
};

namespace bs::mir {

uint32_t classify_air_intrinsic(bs_mem::StrView name);
bool is_air_barrier_intrinsic(bs_mem::StrView name);
uint32_t expected_air_sync_atomic_arity(bs_mem::StrView name, uint8_t air_ver_minor);
bool fn_preserves_position_invariance(const Function &fn);

enum class VerifyErrCode : uint32_t {
  None           = 0u,
  NoBody         = 1u,
  TypeOrder      = 2u,
  ConstType      = 3u,
  ConstOrder     = 4u,
  ValType        = 5u,
  ValConst       = 6u,
  FnType         = 7u,
  ParamMismatch  = 8u,
  NoTerm         = 9u,
  BadTarget      = 10u,
  BackToEntry    = 11u,
  BadOperand     = 12u,
  ForeignValue   = 13u,
  UseBeforeDef   = 14u,
  NotDominated   = 15u,
  PhiEmpty       = 16u,
  PhiBadBlock    = 17u,
  PhiType        = 18u,
  PhiNotPred     = 19u,
  PhiPathDom     = 20u,
  PhiMissingPred = 21u,
  ArgCount       = 22u,
  NonPhiIncoming = 23u,
  ResultType     = 24u,
  ArithType      = 25u,
  CmpType        = 26u,
  SelectType     = 27u,
  CastIllegal    = 28u,
  IndexType      = 29u,
  ElemType       = 30u,
  ShuffleType    = 31u,
  MemberType     = 32u,
  MemOp          = 33u,
  CallOp         = 34u,
  CondBrType     = 35u,
  RetType        = 36u,
  MidTerm        = 37u,
  PhiOrder       = 38u,
};

struct VerifyReport {
  VerifyErrCode code  = VerifyErrCode::None;
  uint32_t      block = UINT32_MAX;
  uint32_t      inst  = UINT32_MAX;
  uint32_t      op    = 0u;
  bs_mem::Str   detail;
};

bool verify_entry_report(const Module &mod, FuncId entry, VerifyReport *rep);
bool verify_entry(const Module &mod, FuncId entry, bs_mem::Str *why = nullptr);
bs_mem::Vec<uint8_t> emit_entry_bitcode(const Module &mod, FuncId entry);
bs_mem::Vec<uint8_t> emit_metallib(const Module &mod);

/* CFG canonicalization, dominator tree, mem2reg SSA promotion */
void clean_and_canonicalize_cfg(Module &mod, FuncId entry);
void prune_unreachable_blocks(Module &mod, FuncId entry);

struct DomTree {
  uint32_t num_blocks = 0u;
  bs_mem::Vec<bs_mem::Vec<uint32_t>> preds;
  bs_mem::Vec<bs_mem::Vec<uint32_t>> succs;
  bs_mem::Vec<uint32_t> rpo;
  bs_mem::Vec<uint32_t> rpo_idx;
  bs_mem::Vec<uint32_t> idom;
  bs_mem::Vec<bs_mem::Vec<uint32_t>> children;
};

DomTree build_dom_tree(const Function &fn);
void promote_allocas_to_ssa(Module &mod, FuncId entry);
bool sroa_byte_allocas(Module &mod, FuncId entry);

/* Scalar SSA optimization */
struct ScalarOptStats {
  uint32_t folded = 0u;
  uint32_t gvn_hits = 0u;
  uint32_t dce_removed = 0u;
  uint32_t cfg_folded = 0u;
};

bool is_pure_air_call(const Module &mod, FuncId callee);
void run_scalar_opt(Module &mod, FuncId entry, ScalarOptStats *stats = nullptr);

/* Apple Silicon AGX optimization */
struct AgxOptStats {
  uint32_t fma_fused = 0u;
  uint32_t barriers_elided = 0u;
  uint32_t wg_hint_set = 0u;
  uint32_t rt_queries_total = 0u;
  uint32_t rt_queries_specialized = 0u;
  uint32_t discards_stripped = 0u;
};

uint32_t strip_fragment_discards(Module &mod, FuncId entry);
void legalize_agx_null_checks(Module &mod, FuncId entry);
void legalize_agx_byte_allocas(Module &mod, FuncId entry);
void legalize_agx_pos_inf(Module &mod, FuncId entry);
void run_agx_opt(Module &mod, FuncId entry, uint32_t wg_total_threads, AgxOptStats *stats = nullptr);

/* Cross-stage VS+FS SSA linker */
struct GfxLinkOpts {
  uint32_t color_att_mask = 0u;
  uint32_t provoking_flat_mask = 0u;
  uint32_t opt_level = 2u;
};

struct GfxLinkResult {
  uint32_t vs_pruned_outs = 0u;
  uint32_t fs_synth_ins = 0u;
  uint32_t vs_coerced_outs = 0u;
  uint32_t fs_pruned_rts = 0u;
  uint16_t final_color_mask = 0u;
  bool     has_user_varyings = false;
};

bool link_gfx_air_pair(Module &vs_mod, FuncId vs_fn,
                       Module &fs_mod, FuncId fs_fn,
                       const GfxLinkOpts &opts, GfxLinkResult *out_res = nullptr);

}  // namespace bs::mir

namespace forge_air {

using namespace bs::mir;

bool     air_record_reject(bs_smelter_air_stats *st, uint32_t stage,
                           const char *reason, uint32_t code, uint32_t line,
                           const char *detail = nullptr);
void     air_record_ok(bs_smelter_air_stats *st);
void     air_dump_reject_stats(const bs_smelter_air_stats *st, struct bs_nibbler *nibbler);
uint32_t air_format_reject_stats(const bs_smelter_air_stats *st, char *out_buf, uint32_t out_cap);

}  // namespace forge_air

#endif /* BS_SMELTER_COMPILER_INTERNAL_HPP */
