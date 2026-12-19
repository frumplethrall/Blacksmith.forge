/*
 * Blacksmith/forge/contract/bs_forge_shader_contract.h
 * Forge Doorway: forge_shader -> Smelter + core_shader (Rev 25 Kind 7).
 *
 * Pure-C23 const function-pointer table resolved at create time straight into
 * Smelter (neutral shader module emission & utility AIR) and core_shader (Metal 4
 * library submission & lifecycle) with ZERO forwarding wrappers and ZERO per-call lookup.
 *
 * ZERO Metal, Objective-C, Swift, C++, SPIR-V, or Core internal headers.
 */
#ifndef BS_FORGE_SHADER_CONTRACT_H
#define BS_FORGE_SHADER_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_smelter.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_SHADER_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_SHADER_V1      "forge.shader.v1"

struct bs_core_shader;

typedef struct bs_forge_shader_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Direct Smelter neutral shader ops (resolved straight into libbs_smelter.a) */
    void              (*ctx_destroy)(bs_smelter_ctx_t *ctx);
    bs_smelter_mod_t *(*mod_create)(bs_smelter_ctx_t *ctx);
    void              (*mod_destroy)(bs_smelter_mod_t *mod);
    void             *(*mod_ops_ptr)(bs_smelter_mod_t *mod);
    int               (*mod_add_fullscreen_vs)(bs_smelter_mod_t *mod,
                                               const char *entry_name, float ndc_z);
    int               (*mod_add_const_color_fs)(bs_smelter_mod_t *mod,
                                                const char *entry_name, const float rgba[4]);
    int               (*mod_emit_metallib)(bs_smelter_ctx_t *ctx, bs_smelter_mod_t *mod,
                                           uint8_t *out_air, uint32_t out_cap,
                                           bs_smelter_artifact_t *out_art);
    int               (*mod_compile)(bs_smelter_ctx_t *ctx, bs_smelter_mod_t *mod,
                                     const bs_smelter_mod_compile_opts_t *opts,
                                     uint8_t *out_air, uint32_t out_cap,
                                     bs_smelter_artifact_t *out_art);
    int               (*mod_compile_gfx_pair)(bs_smelter_ctx_t *ctx,
                                              bs_smelter_mod_t *vs_mod,
                                              bs_smelter_mod_t *fs_mod,
                                              const bs_smelter_gfx_link_opts_t *opts,
                                              uint8_t *out_vs_air, uint32_t vs_cap,
                                              bs_smelter_artifact_t *out_vs_art,
                                              uint8_t *out_fs_air, uint32_t fs_cap,
                                              bs_smelter_artifact_t *out_fs_art,
                                              bs_smelter_gfx_link_result_t *out_link);
    void              (*note_reject)(bs_smelter_ctx_t *ctx, uint32_t stage,
                                     uint32_t word_count, const char *reason,
                                     uint32_t code, uint32_t line,
                                     const char *detail, const char *op);
    uint32_t          (*get_util_air)(bs_smelter_util_kind_t kind,
                                      const bs_smelter_util_cfg_t *cfg_or_null,
                                      uint8_t *out_air, uint32_t out_cap);
    void              (*get_stats)(const bs_smelter_ctx_t *ctx,
                                   bs_smelter_stats_t *out_stats);
    void              (*dump_reject_stats)(const bs_smelter_ctx_t *ctx);
    uint32_t          (*format_reject_stats)(const bs_smelter_ctx_t *ctx,
                                             char *out_buf, uint32_t out_cap);

    /* Direct core_shader library submission, log callback, stats & lifecycle (zero wrappers) */
    int       (*set_shader_log_cb)(struct bs_core_shader *sh, bs_core_shader_log_fn_t cb,
                                   void *user_ctx, uint32_t min_level);
    void      (*get_build_stats)(const struct bs_core_shader *sh, bs_core_shader_build_stats_t *out);
    bs_lib_id (*submit_lib)(struct bs_core_shader *sh, uint32_t is_air_flags,
                            uint32_t msl_ver, const void *code_bytes, uint32_t code_len);
    void      (*destroy_lib)(struct bs_core_shader *sh, bs_lib_id lid, uint64_t retire_serial);
    int       (*is_lib_ready)(const struct bs_core_shader *sh, bs_lib_id lid);
    uint32_t  (*drain_compiled)(struct bs_core_shader *sh);
    void      (*flush_compiles)(struct bs_core_shader *sh);
} bs_forge_shader_contract_v1_t;

/* Boot-published Smelter + Core Shader doorway ("forge.shader.v1"). */
typedef struct bs_forge_shader_service_v1 {
    uint32_t                             size;
    uint32_t                             abi_version; /* BS_FORGE_SHADER_CONTRACT_ABI_V1 */
    struct bs_core_shader               *shader;
    bs_smelter_ctx_t                    *smelter;
    const bs_forge_shader_contract_v1_t *vt;
} bs_forge_shader_service_v1_t;

/* Populates `out` at boot/create time with direct Smelter & core_shader pointers. Returns 0 on OK. */
int bs_forge_shader_resolve_v1(bs_forge_shader_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_SHADER_CONTRACT_H */
