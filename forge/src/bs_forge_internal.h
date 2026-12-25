/*
 * Blacksmith/forge/src/bs_forge_internal.h
 * Private Forge host state (strictly C23, zero Metal/ObjC/AppKit/Win32/ring headers).
 */
#ifndef BS_FORGE_INTERNAL_H
#define BS_FORGE_INTERNAL_H

#include "bs_forge.h"
#include "bs_forge_async.h"
#include "bs_forge_caps.h"
#include "bs_forge_temper.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_forge_display_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_polish_contract.h"
#include "bs_forge_pso_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_shader_contract.h"
#include "bs_forge_sync_contract.h"

#define BS_FORGE_MAX_SUBSYS        64u
#define BS_FORGE_MAX_HOST_SERVICES 16u
#define BS_FORGE_PROF_SAMPLES      4096u

typedef struct bs_forge_subsys_prof {
    uint64_t event_calls;
    uint64_t event_total_ns;
    uint64_t event_max_ns;
    uint32_t event_samples[BS_FORGE_PROF_SAMPLES];
    uint32_t event_sample_idx;

    uint64_t async_jobs;
    uint64_t async_total_ns;
    uint64_t async_max_ns;
} bs_forge_subsys_prof_t;

typedef struct bs_forge_subsys_slot {
    const bs_forge_services_contract_v1_t *abi;
    void                                  *ctx;
    uint32_t                               service_id;
    int32_t                                event_priority;
    bs_forge_subsys_prof_t                 prof;
} bs_forge_subsys_slot_t;

typedef struct bs_forge_host_svc_slot {
    char  name[48];
    void *ptr;
} bs_forge_host_svc_slot_t;

typedef struct bs_forge_pending_reg {
    uint32_t    service_id;
    const char *name;
    int         active;
} bs_forge_pending_reg_t;

struct bs_forge {
    bs_mem_t                 *mem;
    bs_forge_services_v1_t    services;
    int                       enable_profile;

    bs_rwlock_t              *reg_lock;
    bs_forge_subsys_slot_t    subsys[BS_FORGE_MAX_SUBSYS];
    bs_forge_pending_reg_t    pending_regs[BS_FORGE_MAX_SUBSYS];
    uint32_t                  event_order[BS_FORGE_MAX_SUBSYS];
    uint32_t                  subsys_count;
    uint32_t                  next_dynamic_id;
    bs_forge_host_svc_slot_t  host_svcs[BS_FORGE_MAX_HOST_SERVICES];
    uint32_t                  host_svc_count;

    bs_forge_async_t      *async_pool;
    bs_forge_caps_t       *caps;

    /* Boot-resolved direct A -> B Forge doorways (zero wrappers, zero hot-path lookup) */
    bs_forge_sync_contract_v1_t    sync_vt;
    bs_forge_sync_service_v1_t     sync_svc;
    bs_forge_display_contract_v1_t display_vt;
    bs_forge_display_service_v1_t  display_svc;
    bs_forge_polish_contract_v1_t   polish_vt;
    bs_forge_polish_service_v1_t    polish_svc;
    bs_forge_resource_contract_v1_t res_vt;
    bs_forge_resource_service_v1_t  res_svc;
    bs_forge_pso_contract_v1_t      pso_vt;
    bs_forge_pso_service_v1_t       pso_svc;
    bs_forge_shader_contract_v1_t   shader_vt;
    bs_forge_shader_service_v1_t    shader_svc;
    bs_forge_frame_contract_v1_t    frame_vt;
    bs_forge_frame_service_v1_t     frame_svc;
    bs_forge_temper_t              *temper;
    bs_forge_temper_contract_v1_t   temper_vt;
    bs_forge_temper_service_v1_t    temper_svc;
    struct bs_nibbler              *nibbler;

    /* Atomic counters & subsystem worker budget */
    uint32_t               subsys_workers_claimed;
    uint64_t               events_dispatched;
};

/* bs_forge_core_contracts.c (Spine-free Core doorway resolvers for standalone bs_forge) */
int bs_forge_shader_resolve_core_v1(bs_forge_shader_contract_v1_t *out);
int bs_forge_frame_resolve_core_v1(bs_forge_frame_contract_v1_t *out);

/* bs_forge_profile.c */
void     bs_forge_prof_record_event(bs_forge_subsys_prof_t *p, uint64_t dt_ns);
void     bs_forge_prof_record_async(bs_forge_subsys_prof_t *p, uint64_t dt_ns);

#endif /* BS_FORGE_INTERNAL_H */
