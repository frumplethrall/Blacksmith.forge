/*
 * Blacksmith/forge/include/bs_forge.h
 * Sealed Pure-C23 Forge Host Public API.
 *
 * Opaque bs_forge_t lifecycle, subsystem registration, cross-subsystem service
 * lookup, event routing, P-core async worker pool, and latency profiling.
 */
#ifndef BS_FORGE_H
#define BS_FORGE_H

#include "bs_forge_services_contract.h"
#include "bs_forge_runtime_contract.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct bs_core;

typedef struct bs_forge bs_forge_t;

typedef struct bs_forge_create_info {
    struct bs_core         *core;            /* Optional injected Metal 4 Core instance for doorways */
    uint32_t                async_workers;   /* 0 -> dynamic scale up to min(non_eff_cores-1, 16); >0 -> cap clamped 1..16 */
    uint32_t                async_queue_cap; /* 0 -> default 1024 queued jobs */
    int                     enable_profile;  /* 0 = shipping default (0 timer overhead); 1 = per-subsys timing */
    const char             *temper_override; /* Optional dev Temper override preset ID or .temper path (else BLACKSMITH_TEMPER) */
    const char             *win_gpu_override;/* Optional Windows GPU preset ID ("rtx_5060"|"rtx_5070"|"rtx_5080", else auto/env) */
} bs_forge_create_info_t;

typedef struct bs_forge_stats {
    uint32_t subsys_count;
    uint64_t events_dispatched;
    uint64_t async_jobs_submitted;
    uint64_t async_jobs_completed;
    uint64_t async_jobs_dropped;
    uint32_t async_workers_active;
    uint32_t async_workers_peak;
    uint32_t async_workers_max;
    uint32_t subsys_workers_claimed;
} bs_forge_stats_t;

bs_forge_t *bs_forge_create(const bs_forge_create_info_t *info);
void        bs_forge_destroy(bs_forge_t *forge);

int   bs_forge_register_contract(bs_forge_t *forge, const bs_forge_services_contract_v1_t *abi);
int   bs_forge_register_contract_ex(bs_forge_t *forge, const bs_forge_services_contract_v1_t *abi,
                                    uint32_t *out_service_id);
int   bs_forge_register_host_service(bs_forge_t *forge, const char *service_name, void *service_ptr);
void  bs_forge_unregister_host_service(bs_forge_t *forge, const char *service_name);
void *bs_forge_lookup_service(bs_forge_t *forge, const char *service_name);

/* Unified capability & provider registry (Casts, Polishes, Drivers, Features). */
int      bs_forge_register_capability(bs_forge_t *forge, uint32_t owner_service_id,
                                      const bs_cap_desc_v1_t *desc);
int      bs_forge_resolve_capability(bs_forge_t *forge, uint32_t domain, const char *cap_name,
                                     bs_cap_info_v1_t *out_info);
uint32_t bs_forge_list_capabilities(bs_forge_t *forge, uint32_t domain,
                                    const char *cap_name_or_null,
                                    bs_cap_info_v1_t *out_items, uint32_t max_items);
int      bs_forge_set_patron_authority(bs_forge_t *forge,
                                       const char *const *ordered_patrons, uint32_t count);
int      bs_forge_set_cap_authority(bs_forge_t *forge, const char *cap_name,
                                    const char *patron_name_or_null);
void     bs_forge_clear_authority(bs_forge_t *forge);

int   bs_forge_dispatch_event(bs_forge_t *forge, uint32_t event_kind,
                              const void *body, uint32_t len);
int   bs_forge_submit_async(bs_forge_t *forge, uint32_t target_subsys_id,
                            uint32_t job_kind, const void *data, uint32_t len);
void  bs_forge_flush_async(bs_forge_t *forge);

struct bs_os_file;
void  bs_forge_get_stats(const bs_forge_t *forge, bs_forge_stats_t *out_stats);
void  bs_forge_print_profile(const bs_forge_t *forge, struct bs_os_file *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_H */
