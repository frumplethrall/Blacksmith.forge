/*
 * Blacksmith/smelter/contract/bs_smelter.h
 * Spine Box: Guest-Blind & Metal-Blind Shader Compiler -> Apple Metal 4.0 AIR 2.8/2.9 (.metallib).
 *
 * Pure C23 — ZERO Metal, ObjC, AppKit, Win32, guest-API, Core, bs_forge, or env-var dependencies.
 * Lowers neutral shader modules and built-in utility kernels directly into validated Apple AIR
 * binaries in Bellows host memory. Guest front-end shader decoders live inside their owning
 * Patron Kits, never in Smelter.
 *
 * Opaque handles (typedef struct foo foo_t), explicit Dependency Injection at create time,
 * Tell-Don't-Ask commands, ZERO mutable globals (Gate A6), ZERO static inline (Gate A7).
 */
#ifndef BS_SMELTER_H
#define BS_SMELTER_H

#include "bs_abi_binding.h"
#include "bs_bellows_mem_ops.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_SMELTER_OK            0
#define BS_SMELTER_ERR_INVALID  -120
#define BS_SMELTER_ERR_REJECTED -121
#define BS_SMELTER_ERR_OVERFLOW -122
#define BS_SMELTER_ERR_VERIFY   -123

#define BS_SMELTER_STAGE_VS     0u
#define BS_SMELTER_STAGE_FS     1u
#define BS_SMELTER_STAGE_CS     2u
#define BS_SMELTER_STAGE_TCS    3u
#define BS_SMELTER_STAGE_TES    4u
#define BS_SMELTER_STAGE_TASK   5u
#define BS_SMELTER_STAGE_MESH   6u
#define BS_SMELTER_STAGE_GS     7u
#define BS_SMELTER_STAGE_RGEN   8u
#define BS_SMELTER_STAGE_RCHIT  9u
#define BS_SMELTER_STAGE_RMISS  10u
#define BS_SMELTER_STAGE_RAHIT  11u
#define BS_SMELTER_STAGE_RINT   12u
#define BS_SMELTER_STAGE_RCALL  13u

/* Target Metal 4.0 AIR version selector (smelter_bitcode / smelter_metallib) */
#define BS_SMELTER_TARGET_M40_AIR28 0u /* Default: air64_v28-apple-macosx26.0.0, VERS=(2,8,4,0) */
#define BS_SMELTER_TARGET_M40_AIR29 1u /* macOS 27+: air64_v29-apple-macosx27.2.0, VERS=(2,9,4,0) */
#define BS_SMELTER_TARGET_M41_AIR29 2u /* macOS 27+: air64_v29-apple-macosx27.2.0, VERS=(2,9,4,1) */

/* Monotonic Smelter binary/ABI cache epoch (single source of truth for shader & PSO caches). */
#define BS_SMELTER_CACHE_EPOCH      50u

#define BS_SMELTER_CTX_FLAG_TRACE_REJECTS (1u << 0)
#define BS_SMELTER_CTX_FLAG_STRICT_VERIFY (1u << 1)

#define BS_SMELTER_ROBUST_UBO      (1u << 0)
#define BS_SMELTER_ROBUST_SSBO     (1u << 1)
#define BS_SMELTER_ROBUST_VTX      (1u << 2)
#define BS_SMELTER_ROBUST_NULL_TEX (1u << 3)

/* Post-optimization fragment TBDR facts emitted on bs_smelter_artifact_t::fs_tbdr_flags. */
#define BS_SMELTER_FS_FLAG_DISCARD      (1u << 0) /* Live air.discard_fragment remains post-opt */
#define BS_SMELTER_FS_FLAG_DEPTH_OUT    (1u << 1) /* Writes fragment depth (OutputKind::DepthAny) */
#define BS_SMELTER_FS_FLAG_SAMPLE_MASK  (1u << 2) /* Writes fragment sample mask (OutputKind::SampleMask) */
#define BS_SMELTER_FS_FLAG_EARLY_Z      (1u << 3) /* Emits [[early_fragment_tests]] AIR metadata */
#define BS_SMELTER_FS_FLAG_SIDE_EFFECTS (1u << 4) /* Non-pure write/atomic call or device/tg store */
#define BS_SMELTER_FS_FLAG_PRIM_ID      (1u << 5) /* Declares [[primitive_id]] (air.primitive_id) */

/* Opt-in compile specialization flags for bs_smelter_{mod_compile,gfx_link}_opts_t. */
#define BS_SMELTER_COMPILE_FLAG_STRIP_DISCARD (1u << 0) /* Strip air.discard_fragment calls (opaque pass variant) */
#define BS_SMELTER_COMPILE_FLAG_AUTO_EARLY_Z  (1u << 1) /* Promote early_fragment_tests when safe post-opt */

typedef struct bs_smelter_ctx bs_smelter_ctx_t;
typedef struct bs_smelter_mod bs_smelter_mod_t;
struct bs_nibbler;

typedef struct bs_smelter_reject_info {
    uint32_t    stage;
    uint32_t    code;       /* VerifyErrCode or frontend subcode (never blind 0 for verifier failures) */
    uint32_t    line;
    uint32_t    word_count;
    const char *reason;     /* Short tag, e.g. "verify", "emit_cap" */
    const char *detail;     /* Human-readable diagnostic detail ("" if none) */
} bs_smelter_reject_info_t;

typedef struct bs_smelter_deps {
    bs_mem_t          *mem;           /* Optional unified bs_mem owner (NULL -> direct Bellows host alloc) */
    struct bs_nibbler *nibbler;       /* Optional shared BS_NIBBLER Engine for telemetry taps */
    void             (*log_fn)(void *cb_ctx, int level, const char *msg);
    void             (*reject_fn)(void *cb_ctx, const bs_smelter_reject_info_t *info);
    void              *cb_ctx;
    uint32_t           target_air_ver; /* BS_SMELTER_TARGET_* (0 = Metal 4.0 / AIR 2.8) */
    uint32_t           opt_level;      /* 0 = O0, 1 = O1, 2 = O2 AGX (default) */
    uint32_t           flags;          /* BS_SMELTER_CTX_FLAG_* */
} bs_smelter_deps_t;

typedef struct bs_smelter_artifact {
    uint32_t byte_len;          /* Emitted Apple Metal 4.0 AIR (.metallib) size */
    uint32_t wg_size[3];        /* Resolved local workgroup size */
    uint16_t color_out_mask;    /* Bitmask of written [[color(0..7)]] (0x100u = valid) */
    uint8_t  air_ver_minor;     /* 8 = AIR 2.8, 9 = AIR 2.9 */
    uint8_t  metal_ver_major;   /* 4 = Metal 4.x */
    uint8_t  metal_ver_minor;   /* 0 = Metal 4.0, 1 = Metal 4.1 */
    uint8_t  used_ovf;
    uint8_t  used_pull_vtx;
    uint8_t  has_user_varyings;
    uint8_t  used_bindless;
    uint8_t  used_bda;
    uint8_t  used_disc_ts;      /* 1 if emitted entry function binds any discrete [[texture]]/[[sampler]] */
    uint8_t  fs_tbdr_flags;     /* BS_SMELTER_FS_FLAG_* post-optimization fragment TBDR facts */
} bs_smelter_artifact_t;

typedef struct bs_smelter_stats {
    uint32_t compiled_ok;
    uint32_t rejected;
    uint64_t total_air_bytes;
    uint32_t target_air_ver;
    uint32_t opt_level;
    uint32_t rt_queries_total;
    uint32_t rt_queries_specialized;
} bs_smelter_stats_t;

typedef enum bs_smelter_util_kind {
    BS_SMELTER_UTIL_NOOP_GFX      = 1u,
    BS_SMELTER_UTIL_NOOP_CS       = 2u,
    BS_SMELTER_UTIL_NOOP_MESH     = 3u,
    BS_SMELTER_UTIL_NOOP_TESS     = 4u,
    BS_SMELTER_UTIL_TESS_IND      = 5u,
    BS_SMELTER_UTIL_IND_CLAMP     = 6u,
    BS_SMELTER_UTIL_FILL_BUF      = 7u,
    BS_SMELTER_UTIL_DREZ          = 8u,
    BS_SMELTER_UTIL_BLIT          = 9u,
    BS_SMELTER_UTIL_CLEAR         = 10u,
    BS_SMELTER_UTIL_CLEAR_MRT     = 11u,
    BS_SMELTER_UTIL_STANDIN_GFX   = 12u,
    BS_SMELTER_UTIL_STANDIN_MESH  = 13u,
    BS_SMELTER_UTIL_WIDEN_U8_IB   = 14u,
    BS_SMELTER_UTIL_QUERY_COPY    = 15u,
    BS_SMELTER_UTIL_RT_INST_XFORM = 16u,
    BS_SMELTER_UTIL_IREZ          = 17u,
    BS_SMELTER_UTIL_FAN_IB        = 18u,
    BS_SMELTER_UTIL_YCBCR         = 19u,
    BS_SMELTER_UTIL_RT_ENTRY      = 20u,
    BS_SMELTER_UTIL_RT_IND        = 21u,
    BS_SMELTER_UTIL_REPACK_TEX    = 22u,
    BS_SMELTER_UTIL_UNPACK_LEGACY = 23u
} bs_smelter_util_kind_t;

bs_smelter_ctx_t *bs_smelter_ctx_create(const bs_smelter_deps_t *deps);
void              bs_smelter_ctx_destroy(bs_smelter_ctx_t *ctx);

/* Pure-C23 opaque neutral shader module builder -> verified Apple AIR (.metallib). */
typedef struct bs_smelter_mod_compile_opts {
    uint32_t    stage;          /* BS_SMELTER_STAGE_* */
    uint32_t    word_count;     /* Optional front-end diagnostic word count */
    uint32_t    wg_total;       /* Compute threadgroup total threads (0 if N/A) */
    uint32_t    opt_level;      /* 0 = O0, 1 = O1 scalar, 2 = O2 AGX */
    uint32_t    target_air_ver; /* BS_SMELTER_TARGET_* */
    uint32_t    strict_verify;  /* 1 = verify after SSA, scalar opt, and AGX opt */
    const char *ssa_tag;        /* Optional override reject tag for pre-opt verify */
    const char *fin_tag;        /* Optional override reject tag for post-opt verify */
    uint32_t    compile_flags;  /* BS_SMELTER_COMPILE_FLAG_* */
} bs_smelter_mod_compile_opts_t;

typedef struct bs_smelter_gfx_link_opts {
    uint32_t color_att_mask;      /* Active color attachments bitmask (0 = keep all FS RTs) */
    uint32_t provoking_flat_mask; /* Extra varying locations forced [[flat]] */
    uint32_t opt_level;           /* 0..2 */
    uint32_t target_air_ver;      /* BS_SMELTER_TARGET_* */
    uint32_t strict_verify;       /* 1 = strict per-pass verification */
    uint32_t vs_word_count;       /* Optional diagnostic word count */
    uint32_t fs_word_count;       /* Optional diagnostic word count */
    uint32_t compile_flags;       /* BS_SMELTER_COMPILE_FLAG_* (applied to FS) */
} bs_smelter_gfx_link_opts_t;

typedef struct bs_smelter_gfx_link_result {
    uint32_t vs_pruned_outs;
    uint32_t fs_synth_ins;
    uint32_t vs_coerced_outs;
    uint32_t fs_pruned_rts;
    uint16_t final_color_mask;
    uint8_t  has_user_varyings;
    uint8_t  pad_;
} bs_smelter_gfx_link_result_t;

bs_smelter_mod_t *bs_smelter_mod_create(bs_smelter_ctx_t *ctx);
void              bs_smelter_mod_destroy(bs_smelter_mod_t *mod);
void             *bs_smelter_mod_ops_ptr(bs_smelter_mod_t *mod);
int               bs_smelter_mod_add_fullscreen_vs(bs_smelter_mod_t *mod,
                                                   const char *entry_name, float ndc_z);
int               bs_smelter_mod_add_const_color_fs(bs_smelter_mod_t *mod,
                                                    const char *entry_name, const float rgba[4]);
int               bs_smelter_mod_emit_metallib(bs_smelter_ctx_t *ctx, bs_smelter_mod_t *mod,
                                               uint8_t *out_air, uint32_t out_cap,
                                               bs_smelter_artifact_t *out_art);
int               bs_smelter_mod_compile(bs_smelter_ctx_t *ctx, bs_smelter_mod_t *mod,
                                         const bs_smelter_mod_compile_opts_t *opts,
                                         uint8_t *out_air, uint32_t out_cap,
                                         bs_smelter_artifact_t *out_art);
int               bs_smelter_mod_compile_gfx_pair(bs_smelter_ctx_t *ctx,
                                                  bs_smelter_mod_t *vs_mod,
                                                  bs_smelter_mod_t *fs_mod,
                                                  const bs_smelter_gfx_link_opts_t *opts,
                                                  uint8_t *out_vs_air, uint32_t vs_cap,
                                                  bs_smelter_artifact_t *out_vs_art,
                                                  uint8_t *out_fs_air, uint32_t fs_cap,
                                                  bs_smelter_artifact_t *out_fs_art,
                                                  bs_smelter_gfx_link_result_t *out_link);
void              bs_smelter_note_reject(bs_smelter_ctx_t *ctx, uint32_t stage,
                                         uint32_t word_count, const char *reason,
                                         uint32_t code, uint32_t line,
                                         const char *detail, const char *op);

#define BS_SMELTER_UTIL_SLOT_DEFAULT 0xFFu

typedef struct bs_smelter_util_cfg {
    uint32_t    size;
    uint8_t     buf_slots[8];    /* Caller-chosen [[buffer(N)]]; 0xFF -> neutral 0..N */
    uint8_t     tex_slots[4];    /* Caller-chosen [[texture(N)]]; 0xFF -> neutral 0..N */
    uint8_t     smp_slots[4];    /* Caller-chosen [[sampler(N)]]; 0xFF -> neutral 0..N */
    const char *entry_names[4];  /* Optional entry overrides; NULL -> guest-neutral defaults */
    uint64_t    bda_va_base;     /* Optional guest VA->slot base (RT_INST_XFORM); 0 -> direct only */
    uint64_t    bda_off_mask;    /* Optional guest VA offset mask */
    uint32_t    bda_slot_shift;  /* Optional guest VA slot bit-shift */
    uint32_t    bda_max_slots;   /* Optional guest VA max slot count */
} bs_smelter_util_cfg_t;

/* Emit a built-in guest-blind Apple AIR utility shader (.metallib). Returns bytes written or 0.
 * Passing cfg_or_null == NULL uses guest-neutral slots (0..N) and neutral entry names. */
uint32_t          bs_smelter_get_util_air(bs_smelter_util_kind_t kind,
                                          const bs_smelter_util_cfg_t *cfg_or_null,
                                          uint8_t *out_air, uint32_t out_cap);

/* Read-only snapshot of Smelter compiler telemetry (zero mutable globals). */
void              bs_smelter_get_stats(const bs_smelter_ctx_t *ctx,
                                       bs_smelter_stats_t *out_stats);

/* Emit sorted per-reason reject diagnostics from a context (via Nibbler "engine.dair"). */
void              bs_smelter_dump_reject_stats(const bs_smelter_ctx_t *ctx);

/* Format sorted per-reason reject diagnostics into caller buffer (NUL-terminated). */
uint32_t          bs_smelter_format_reject_stats(const bs_smelter_ctx_t *ctx,
                                                 char *out_buf, uint32_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* BS_SMELTER_H */
