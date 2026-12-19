/*
 * Blacksmith/forge/contract/bs_forge_runtime_contract.h
 * Sealed Pure-C23 Patron-Safe Forge Runtime Contract Helpers.
 *
 * Exposes ABI-checked doorway lookups ("forge.*.v1", "host.window.v1",
 * "forge.nibbler.v1"), declarative environment config parsing, Forge-mediated
 * Spine/Cast constructors, monotonic clock, CPU topology, and fast serial waits
 * without exposing host lifecycle (bs_forge_create/destroy) or Core headers.
 *
 * ZERO Metal, Objective-C, Swift, C++, Core, Window, or Shopkeep headers.
 * ZERO static inline functions; ZERO mutable globals.
 */
#ifndef BS_FORGE_RUNTIME_CONTRACT_H
#define BS_FORGE_RUNTIME_CONTRACT_H

#include "bs_forge_services_contract.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Canonical Forge environment parsing (zero getenv() in Spine/Casts — Gate A10b).
 * - bs_forge_env_bool: unset/empty -> default_val; "0"/"false"/"no"/"off" (ci) -> 0; else -> 1.
 * - bs_forge_env_u32: unset/empty/negative/non-numeric -> default_val; base-10 clamped to UINT32_MAX.
 * - bs_forge_env_path: non-empty env string or NULL.
 * - bs_forge_env_parse_f32_tuple: parses colon-separated finite floats into out_vals[0..max_vals-1],
 *   leaving unparseable or missing slots untouched; returns count of parsed float fields. */
int         bs_forge_env_bool(const char *name, int default_val);
uint32_t    bs_forge_env_u32(const char *name, uint32_t default_val);
const char *bs_forge_env_path(const char *name);
uint32_t    bs_forge_env_parse_f32_tuple(const char *val, float *out_vals, uint32_t max_vals);

/* Declarative table-driven Forge environment config loader.
 * Populates fields in dst_struct from an immutable spec table with bounds/alignment checks. */
typedef enum bs_forge_env_kind {
    BS_FORGE_ENV_BOOL     = 0u, /* int field: bs_forge_env_bool(name, default_u32 != 0) */
    BS_FORGE_ENV_BOOL_INV = 1u, /* int field: !bs_forge_env_bool(name, default_u32 != 0) */
    BS_FORGE_ENV_U32      = 2u, /* uint32_t field: bs_forge_env_u32(name, default_u32), optional max_u32 clamp */
    BS_FORGE_ENV_PATH_BUF = 3u  /* char[field_size] field: env path or default_str */
} bs_forge_env_kind_t;

typedef struct bs_forge_env_spec {
    const char *name;
    uint32_t    kind;        /* bs_forge_env_kind_t */
    uint32_t    offset;      /* offsetof(cfg_t, field) */
    uint32_t    field_size;  /* sizeof(field) */
    uint32_t    default_u32; /* default for BOOL / BOOL_INV / U32 */
    uint32_t    max_u32;     /* optional upper clamp for U32 (0 = unclamped) */
    const char *default_str; /* optional fallback string for PATH_BUF */
} bs_forge_env_spec_t;

void        bs_forge_env_load_table(void *dst_struct, size_t dst_size,
                                    const bs_forge_env_spec_t *specs, uint32_t count);

/* Canonical Forge doorway lookups, frame waits, CPU topology & monotonic clock. */
#define BS_FORGE_SERVICE_NIBBLER_V1 "forge.nibbler.v1"

struct bs_core_sync;
struct bs_nibbler;
struct bs_anvil;
struct bs_cast_vol;
struct bs_cast_vol_service_v1;
struct bs_tongs;
struct bs_tongs_cfg;
struct bs_smelter_ctx;
struct bs_smelter_deps;
struct bs_forge_sync_contract_v1;
struct bs_forge_shader_contract_v1;
struct bs_forge_sync_service_v1;
struct bs_forge_display_service_v1;
struct bs_forge_polish_service_v1;
struct bs_forge_frame_service_v1;
struct bs_forge_resource_service_v1;
struct bs_forge_pso_service_v1;
struct bs_forge_shader_service_v1;
struct bs_forge_window_service_v1;
struct bs_forge_audio_service_v1;
struct bs_forge_temper_service_v1;
struct bs_forge_config_service_v1;

const struct bs_forge_sync_service_v1     *bs_forge_lookup_sync_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_display_service_v1  *bs_forge_lookup_display_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_polish_service_v1   *bs_forge_lookup_polish_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_frame_service_v1    *bs_forge_lookup_frame_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_resource_service_v1 *bs_forge_lookup_resource_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_pso_service_v1      *bs_forge_lookup_pso_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_shader_service_v1   *bs_forge_lookup_shader_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_window_service_v1   *bs_forge_lookup_window_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_audio_service_v1    *bs_forge_lookup_audio_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_temper_service_v1   *bs_forge_lookup_temper_v1(const bs_forge_services_v1_t *svc);
const struct bs_forge_config_service_v1   *bs_forge_lookup_config_v1(const bs_forge_services_v1_t *svc);
struct bs_nibbler                         *bs_forge_lookup_nibbler_v1(const bs_forge_services_v1_t *svc);

struct bs_anvil    *bs_forge_frame_create_anvil_v1(
    const bs_forge_services_v1_t *svc,
    void (*on_remap)(void *, uint32_t, uint32_t), void *user_ctx);
struct bs_cast_vol *bs_forge_frame_create_cast_vol_v1(
    const bs_forge_services_v1_t *svc, struct bs_anvil *anvil, uint64_t scratch_bytes,
    const struct bs_cast_vol_service_v1 **out_vt);
struct bs_tongs    *bs_forge_binding_create_tongs_v1(
    const bs_forge_services_v1_t *svc, const struct bs_tongs_cfg *cfg);
int                 bs_forge_shader_create_smelter_v1(
    const bs_forge_services_v1_t *svc, const struct bs_smelter_deps *deps,
    struct bs_smelter_ctx **out_smelter, struct bs_forge_shader_contract_v1 *out_vt);

uint64_t bs_forge_sync_wait_frame_done(
    struct bs_core_sync *sync, const struct bs_forge_sync_contract_v1 *vt,
    uint64_t target_frame, uint32_t timeout_ms);
void     bs_forge_cpu_topology(uint32_t *out_non_eff_cores, uint32_t *out_super_cores);
uint64_t bs_forge_now_ns(void);
uint64_t bs_forge_now_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_RUNTIME_CONTRACT_H */
