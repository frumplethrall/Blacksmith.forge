/*
 * Blacksmith/forge/contract/bs_forge_temper_contract.h
 * Forge Doorway: "forge.temper.v1" — Hardware-Family Temper Profile & Feature Fences.
 *
 * Pure-C23 const function-pointer table resolving once at boot straight into
 * Blacksmith's active Apple Silicon hardware Temper (live system + Metal 4 probe,
 * with optional downward-clamped developer override via BLACKSMITH_TEMPER or
 * bs_host_create_info_t.temper_override).
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, Core, Bellows, or Shopkeep headers.
 * ZERO static inline functions; ZERO mutable globals.
 */
#ifndef BS_FORGE_TEMPER_CONTRACT_H
#define BS_FORGE_TEMPER_CONTRACT_H

#include "bs_abi_temper.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_TEMPER_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_TEMPER_V1      "forge.temper.v1"

/* Compiler-enforced opaque active Temper handle (struct body strictly in forge/src/). */
typedef struct bs_forge_temper bs_forge_temper_t;

typedef struct bs_forge_temper_contract_v1 {
    uint32_t size;
    uint32_t abi_version; /* BS_FORGE_TEMPER_CONTRACT_ABI_V1 */

    /* Immutable resolved hardware profile snapshot (valid for lifetime of bs_forge_t). */
    const bs_temper_profile_t *(*get_profile)(const bs_forge_temper_t *temper);

    /* Tell-Don't-Ask feature fence & hardware bound queries (zero caller re-implementation). */
    bs_temper_exec_mode_t (*query_feature)(const bs_forge_temper_t *temper,
                                           bs_temper_feature_t feat);
    int                   (*has_feature)(const bs_forge_temper_t *temper,
                                         bs_temper_feature_t feat);
    uint64_t              (*clamp_buffer_bytes)(const bs_forge_temper_t *temper,
                                                uint64_t requested_bytes);
    int                   (*validate_tex_dims)(const bs_forge_temper_t *temper,
                                               uint32_t dim_kind,
                                               uint32_t width, uint32_t height,
                                               uint32_t depth_or_layers);
    uint32_t              (*recommend_workers)(const bs_forge_temper_t *temper,
                                               uint32_t desired_workers);
    uint32_t              (*list_presets)(bs_temper_preset_info_t *out_items,
                                          uint32_t max_items);
    int                   (*format_summary)(const bs_forge_temper_t *temper,
                                            char *out_buf, size_t cap);
    uint32_t              (*list_win_gpu_presets)(bs_temper_win_gpu_preset_t *out_items,
                                                  uint32_t max_items);
} bs_forge_temper_contract_v1_t;

/* Boot-published direct const doorway ("forge.temper.v1"). */
typedef struct bs_forge_temper_service_v1 {
    uint32_t                             size;
    uint32_t                             abi_version; /* BS_FORGE_TEMPER_CONTRACT_ABI_V1 */
    const bs_forge_temper_t             *temper;      /* First argument to vt methods */
    const bs_temper_profile_t           *profile;     /* Direct O(1) immutable profile pointer */
    const bs_forge_temper_contract_v1_t *vt;
} bs_forge_temper_service_v1_t;

/* Populates `out` at boot with direct Forge Temper pointers (zero wrappers). Returns 0 on OK. */
int bs_forge_temper_resolve_v1(bs_forge_temper_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_TEMPER_CONTRACT_H */
