/*
 * Blacksmith/forge/src/bs_forge_host.c
 * Sealed Pure-C23 Forge Host:
 *  - Duplicate-ID-rejecting Patron contract registry
 *  - Cross-Patron versioned service discovery (zero globals)
 *  - Thread-safe unlocked event & async callback routing
 *  - Boot-resolved Option A Forge doorway publication
 */
#include "bs_forge_internal.h"
#include "bs_core.h"
#include "bs_forge_window_contract.h"
#include "bs_forge_audio_contract.h"
#include "bs_forge_config_contract.h"

#include <stdio.h>
#include <string.h>

uint64_t bs_forge_now_ns(void) {
    return bs_os_uptime_ns();
}

uint64_t bs_forge_now_ms(void) {
    return bs_os_uptime_ns() / 1000000ull;
}

void bs_forge_cpu_topology(uint32_t *out_non_eff_cores, uint32_t *out_super_cores) {
    bs_os_cpu_topology(out_non_eff_cores, out_super_cores);
}

const struct bs_forge_sync_service_v1 *bs_forge_lookup_sync_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_sync_service_v1_t *ss = (const bs_forge_sync_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_SYNC_V1);
    if (!ss || ss->abi_version != BS_FORGE_SYNC_CONTRACT_ABI_V1 ||
        ss->size < (uint32_t)sizeof(bs_forge_sync_service_v1_t) || !ss->sync || !ss->vt) {
        return NULL;
    }
    return ss;
}

const struct bs_forge_display_service_v1 *bs_forge_lookup_display_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_display_service_v1_t *ds = (const bs_forge_display_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_DISPLAY_V1);
    if (!ds || ds->abi_version != BS_FORGE_DISPLAY_CONTRACT_ABI_V1 ||
        ds->size < (uint32_t)sizeof(bs_forge_display_service_v1_t) || !ds->display || !ds->vt) {
        return NULL;
    }
    return ds;
}

const struct bs_forge_polish_service_v1 *bs_forge_lookup_polish_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_polish_service_v1_t *ps = (const bs_forge_polish_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_POLISH_V1);
    if (!ps || ps->abi_version != BS_FORGE_POLISH_CONTRACT_ABI_V1 ||
        ps->size < (uint32_t)sizeof(bs_forge_polish_service_v1_t) || !ps->polish || !ps->vt) {
        return NULL;
    }
    return ps;
}

const struct bs_forge_resource_service_v1 *bs_forge_lookup_resource_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_resource_service_v1_t *rs = (const bs_forge_resource_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_RESOURCE_V1);
    if (!rs || rs->abi_version != BS_FORGE_RESOURCE_CONTRACT_ABI_V1 ||
        rs->size < (uint32_t)sizeof(bs_forge_resource_service_v1_t) || !rs->res || !rs->vt) {
        return NULL;
    }
    return rs;
}

const struct bs_forge_pso_service_v1 *bs_forge_lookup_pso_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_pso_service_v1_t *ps = (const bs_forge_pso_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_PSO_V1);
    if (!ps || ps->abi_version != BS_FORGE_PSO_CONTRACT_ABI_V1 ||
        ps->size < (uint32_t)sizeof(bs_forge_pso_service_v1_t) || !ps->shader || !ps->vt) {
        return NULL;
    }
    return ps;
}

const struct bs_forge_shader_service_v1 *bs_forge_lookup_shader_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_shader_service_v1_t *ss = (const bs_forge_shader_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_SHADER_V1);
    if (!ss || ss->abi_version != BS_FORGE_SHADER_CONTRACT_ABI_V1 ||
        ss->size < (uint32_t)sizeof(bs_forge_shader_service_v1_t) || !ss->shader || !ss->vt) {
        return NULL;
    }
    return ss;
}

const struct bs_forge_frame_service_v1 *bs_forge_lookup_frame_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_frame_service_v1_t *fs = (const bs_forge_frame_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_FRAME_V1);
    if (!fs || fs->abi_version != BS_FORGE_FRAME_CONTRACT_ABI_V1 ||
        fs->size < (uint32_t)sizeof(bs_forge_frame_service_v1_t) ||
        (!fs->anvil && !fs->cmd) || !fs->vt) {
        return NULL;
    }
    return fs;
}

const struct bs_forge_window_service_v1 *bs_forge_lookup_window_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_window_service_v1_t *ws = (const bs_forge_window_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_WINDOW_V1);
    const uint32_t min_size = (uint32_t)offsetof(bs_forge_window_service_v1_t, set_window_title);
    if (!ws || ws->abi_version != BS_FORGE_WINDOW_CONTRACT_ABI_V1 || ws->size < min_size) {
        return NULL;
    }
    return ws;
}

const struct bs_forge_audio_service_v1 *bs_forge_lookup_audio_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_audio_service_v1_t *as = (const bs_forge_audio_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_AUDIO_V1);
    if (!as || as->abi_version != BS_FORGE_AUDIO_CONTRACT_ABI_V1 ||
        as->size < (uint32_t)sizeof(bs_forge_audio_service_v1_t) || !as->vt) {
        return NULL;
    }
    return as;
}

const struct bs_forge_temper_service_v1 *bs_forge_lookup_temper_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_temper_service_v1_t *ts = (const bs_forge_temper_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_TEMPER_V1);
    if (!ts || ts->abi_version != BS_FORGE_TEMPER_CONTRACT_ABI_V1 ||
        ts->size < (uint32_t)sizeof(bs_forge_temper_service_v1_t) ||
        !ts->temper || !ts->profile || !ts->vt) {
        return NULL;
    }
    return ts;
}

const struct bs_forge_config_service_v1 *bs_forge_lookup_config_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_forge_config_service_v1_t *cs = (const bs_forge_config_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_FORGE_SERVICE_CONFIG_V1);
    if (!cs || cs->abi_version != BS_FORGE_CONFIG_CONTRACT_ABI_V1 ||
        cs->size < (uint32_t)sizeof(bs_forge_config_service_v1_t) ||
        !cs->paths || !cs->vt) {
        return NULL;
    }
    return cs;
}

struct bs_nibbler *bs_forge_lookup_nibbler_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    return (struct bs_nibbler *)svc->lookup_service(svc->host_ctx, BS_FORGE_SERVICE_NIBBLER_V1);
}

uint64_t bs_forge_sync_wait_frame_done(struct bs_core_sync *sync,
                                       const struct bs_forge_sync_contract_v1 *vt,
                                       uint64_t target_frame,
                                       uint32_t timeout_ms) {
    if (!sync || !vt) return 0ull;
    if (target_frame == 0ull) {
        if (vt->wait_idle) return vt->wait_idle(sync, timeout_ms);
        return vt->done_serial ? vt->done_serial(sync) : 0ull;
    }
    if (vt->done_serial) {
        uint64_t cur = vt->done_serial(sync);
        if (cur >= target_frame) return cur;
    }
    if (vt->wait_frame) {
        (void)vt->wait_frame(sync, target_frame, timeout_ms);
    } else if (vt->wait_idle) {
        return vt->wait_idle(sync, timeout_ms);
    } else if (vt->poll_done) {
        return vt->poll_done(sync);
    }
    return vt->done_serial ? vt->done_serial(sync) : 0ull;
}

static int forge_svc_submit_async(void *host_ctx, uint32_t target_subsys_id,
                                  uint32_t job_kind, const void *data, uint32_t len) {
    return bs_forge_submit_async((bs_forge_t *)host_ctx, target_subsys_id, job_kind, data, len);
}

static int forge_svc_emit_event(void *host_ctx, uint32_t event_kind,
                                const void *body, uint32_t len) {
    return bs_forge_dispatch_event((bs_forge_t *)host_ctx, event_kind, body, len);
}

static void *forge_svc_lookup_service(void *host_ctx, const char *service_name) {
    return bs_forge_lookup_service((bs_forge_t *)host_ctx, service_name);
}

static int forge_svc_register_capability(void *host_ctx, uint32_t owner_service_id,
                                         const bs_cap_desc_v1_t *desc) {
    return bs_forge_register_capability((bs_forge_t *)host_ctx, owner_service_id, desc);
}

static int forge_svc_resolve_capability(void *host_ctx, uint32_t domain, const char *cap_name,
                                        bs_cap_info_v1_t *out_info) {
    return bs_forge_resolve_capability((bs_forge_t *)host_ctx, domain, cap_name, out_info);
}

static uint32_t forge_svc_list_capabilities(void *host_ctx, uint32_t domain,
                                            const char *cap_name_or_null,
                                            bs_cap_info_v1_t *out_items, uint32_t max_items) {
    return bs_forge_list_capabilities((bs_forge_t *)host_ctx, domain, cap_name_or_null,
                                      out_items, max_items);
}

static uint32_t forge_svc_claim_workers(void *host_ctx, uint32_t desired_workers) {
    bs_forge_t *f = (bs_forge_t *)host_ctx;
    if (!f || desired_workers == 0u) return 0u;
    uint32_t cur = __atomic_load_n(&f->subsys_workers_claimed, __ATOMIC_ACQUIRE);
    for (;;) {
        if (cur >= BS_FORGE_MAX_WORKERS) return 0u;
        uint32_t avail = BS_FORGE_MAX_WORKERS - cur;
        uint32_t grant = (desired_workers < avail) ? desired_workers : avail;
        if (__atomic_compare_exchange_n(&f->subsys_workers_claimed, &cur, cur + grant,
                                        1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return grant;
        }
    }
}

static void forge_svc_release_workers(void *host_ctx, uint32_t count) {
    bs_forge_t *f = (bs_forge_t *)host_ctx;
    if (!f || count == 0u) return;
    uint32_t cur = __atomic_load_n(&f->subsys_workers_claimed, __ATOMIC_ACQUIRE);
    for (;;) {
        uint32_t next = (count >= cur) ? 0u : (cur - count);
        if (__atomic_compare_exchange_n(&f->subsys_workers_claimed, &cur, next,
                                        1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return;
        }
    }
}

static void forge_dispatch_async_job(void *ctx, uint32_t target_subsys_id,
                                     uint32_t job_kind, const void *data, uint32_t len) {
    bs_forge_t *f = (bs_forge_t *)ctx;
    if (!f) return;
    int (*fn)(void *, uint32_t, const void *, uint32_t) = NULL;
    void *sub_ctx = NULL;
    bs_forge_subsys_prof_t *prof = NULL;
    bs_rwlock_rdlock(f->reg_lock);
    for (uint32_t i = 0u; i < f->subsys_count; i++) {
        bs_forge_subsys_slot_t *s = &f->subsys[i];
        if (s->abi && s->service_id == target_subsys_id && s->abi->on_async_job) {
            fn      = s->abi->on_async_job;
            sub_ctx = s->ctx;
            prof    = &s->prof;
            break;
        }
    }
    bs_rwlock_unlock(f->reg_lock);
    if (!fn) return;
    uint64_t t0 = f->enable_profile ? bs_forge_now_ns() : 0ull;
    (void)fn(sub_ctx, job_kind, data, len);
    if (f->enable_profile) {
        bs_forge_prof_record_async(prof, bs_forge_now_ns() - t0);
    }
}

static void forge_init_core_doorways(bs_forge_t *f, bs_core_t *core) {
    if (!f || !core) return;
    struct bs_core_sync *sl = bs_core_get_sync_lane(core);
    if (sl && bs_forge_sync_resolve_v1(&f->sync_vt) == BS_FORGE_OK) {
        f->sync_svc.size        = (uint32_t)sizeof(f->sync_svc);
        f->sync_svc.abi_version = BS_FORGE_SYNC_CONTRACT_ABI_V1;
        f->sync_svc.sync        = sl;
        f->sync_svc.vt          = &f->sync_vt;
    }
    struct bs_core_display *dl = bs_core_get_display_lane(core);
    if (dl && bs_forge_display_resolve_v1(&f->display_vt) == BS_FORGE_OK) {
        f->display_svc.size        = (uint32_t)sizeof(f->display_svc);
        f->display_svc.abi_version = BS_FORGE_DISPLAY_CONTRACT_ABI_V1;
        f->display_svc.display     = dl;
        f->display_svc.vt          = &f->display_vt;
    }
    struct bs_core_polish *pl = bs_core_get_polish_lane(core);
    if (pl && bs_forge_polish_resolve_v1(&f->polish_vt) == BS_FORGE_OK) {
        f->polish_svc.size        = (uint32_t)sizeof(f->polish_svc);
        f->polish_svc.abi_version = BS_FORGE_POLISH_CONTRACT_ABI_V1;
        f->polish_svc.polish      = pl;
        f->polish_svc.vt          = &f->polish_vt;
    }
    struct bs_core_res *rl = bs_core_get_res_lane(core);
    if (rl && bs_forge_resource_resolve_v1(&f->res_vt) == BS_FORGE_OK) {
        f->res_svc.size        = (uint32_t)sizeof(f->res_svc);
        f->res_svc.abi_version = BS_FORGE_RESOURCE_CONTRACT_ABI_V1;
        f->res_svc.res         = rl;
        f->res_svc.vt          = &f->res_vt;
    }
    struct bs_core_shader *shl = bs_core_get_shader_lane(core);
    if (shl && bs_forge_pso_resolve_v1(&f->pso_vt) == BS_FORGE_OK) {
        f->pso_svc.size        = (uint32_t)sizeof(f->pso_svc);
        f->pso_svc.abi_version = BS_FORGE_PSO_CONTRACT_ABI_V1;
        f->pso_svc.shader      = shl;
        f->pso_svc.vt          = &f->pso_vt;
    }
    if (shl && bs_forge_shader_resolve_core_v1(&f->shader_vt) == BS_FORGE_OK) {
        f->shader_svc.size        = (uint32_t)sizeof(f->shader_svc);
        f->shader_svc.abi_version = BS_FORGE_SHADER_CONTRACT_ABI_V1;
        f->shader_svc.shader      = shl;
        f->shader_svc.smelter     = NULL;
        f->shader_svc.vt          = &f->shader_vt;
    }
    struct bs_core_cmd *cl = bs_core_get_cmd_lane(core);
    if (cl) {
        (void)bs_mem_zero(NULL, &f->frame_vt, sizeof(f->frame_vt));
        if (bs_forge_frame_resolve_core_v1(&f->frame_vt) == BS_FORGE_OK) {
            f->frame_svc.size        = (uint32_t)sizeof(f->frame_svc);
            f->frame_svc.abi_version = BS_FORGE_FRAME_CONTRACT_ABI_V1;
            f->frame_svc.anvil       = NULL;
            f->frame_svc.cmd         = cl;
            f->frame_svc.vt          = &f->frame_vt;
        }
    }
    f->nibbler = bs_core_get_nibbler(core);
}

bs_forge_t *bs_forge_create(const bs_forge_create_info_t *info) {
    bs_forge_create_info_t cfg;
    if (info) cfg = *info;
    else (void)bs_mem_zero(NULL, &cfg, sizeof(cfg));

    bs_mem_t *mem = NULL;
    bs_forge_t *f = (bs_forge_t *)bs_mem_host_calloc(mem, 1u, sizeof(*f));
    if (!f) return NULL;
    f->mem = mem;

    f->enable_profile = cfg.enable_profile ? 1 : 0;
    f->next_dynamic_id = BS_FORGE_DYNAMIC_ID_BASE;
    f->services.size           = (uint32_t)sizeof(f->services);
    f->services.abi_version    = BS_FORGE_ABI_VERSION;
    f->services.host_ctx       = f;
    f->services.submit_async    = forge_svc_submit_async;
    f->services.emit_event      = forge_svc_emit_event;
    f->services.lookup_service  = forge_svc_lookup_service;
    f->services.claim_workers       = forge_svc_claim_workers;
    f->services.release_workers     = forge_svc_release_workers;
    f->services.register_capability = forge_svc_register_capability;
    f->services.resolve_capability  = forge_svc_resolve_capability;
    f->services.list_capabilities   = forge_svc_list_capabilities;
    forge_init_core_doorways(f, cfg.core);

    f->reg_lock = bs_rwlock_create(mem);
    if (!f->reg_lock) {
        bs_mem_host_free(mem, f);
        return NULL;
    }

    f->temper = bs_forge_temper_create(mem, cfg.core, cfg.temper_override, cfg.win_gpu_override);
    if (!f->temper || bs_forge_temper_resolve_v1(&f->temper_vt) != BS_FORGE_OK) {
        bs_forge_temper_destroy(f->temper);
        bs_rwlock_destroy(f->reg_lock);
        bs_mem_host_free(mem, f);
        return NULL;
    }
    f->temper_svc.size        = (uint32_t)sizeof(f->temper_svc);
    f->temper_svc.abi_version = BS_FORGE_TEMPER_CONTRACT_ABI_V1;
    f->temper_svc.temper      = f->temper;
    f->temper_svc.profile     = f->temper_vt.get_profile(f->temper);
    f->temper_svc.vt          = &f->temper_vt;

    const bs_temper_profile_t *tp = f->temper_svc.profile;
    if (cfg.core && tp) {
        (void)bs_core_apply_temper_fence(cfg.core, tp);
    }

    uint32_t super_cores = (tp && tp->super_cores) ? tp->super_cores
                         : ((tp && tp->perf_cores) ? tp->perf_cores : 1u);
    uint32_t max_w = (cfg.async_workers > 0u && (!tp || !tp->is_overridden))
                         ? cfg.async_workers
                         : f->temper_vt.recommend_workers(f->temper, cfg.async_workers);
    if (max_w > BS_FORGE_MAX_WORKERS) max_w = BS_FORGE_MAX_WORKERS;
    if (max_w == 0u) max_w = 1u;
    uint32_t min_w = (max_w >= 2u) ? 2u : 1u;
    uint32_t qcap  = cfg.async_queue_cap ? cfg.async_queue_cap : 1024u;

    f->async_pool = bs_forge_async_create(min_w, max_w, super_cores, qcap,
                                          forge_dispatch_async_job, f);
    if (!f->async_pool) {
        bs_forge_temper_destroy(f->temper);
        bs_rwlock_destroy(f->reg_lock);
        bs_mem_host_free(mem, f);
        return NULL;
    }

    f->caps = bs_forge_caps_create(mem);
    if (!f->caps) {
        bs_forge_async_destroy(f->async_pool);
        bs_forge_temper_destroy(f->temper);
        bs_rwlock_destroy(f->reg_lock);
        bs_mem_host_free(mem, f);
        return NULL;
    }
    return f;
}

void bs_forge_destroy(bs_forge_t *f) {
    if (!f) return;

    /* Stop all async worker threads before tearing down any subsystem context. */
    bs_forge_async_destroy(f->async_pool);
    f->async_pool = NULL;

    /* Shut down subsystems in reverse registration order and reclaim owned capabilities. */
    for (uint32_t i = f->subsys_count; i > 0u; i--) {
        bs_forge_subsys_slot_t *s = &f->subsys[i - 1u];
        uint32_t sid = s->service_id;
        if (s->abi && s->abi->shutdown) {
            s->abi->shutdown(s->ctx);
        }
        if (sid != 0u && f->caps) {
            bs_forge_caps_release_owner(f->caps, sid);
        }
        s->abi        = NULL;
        s->ctx        = NULL;
        s->service_id = 0u;
    }
    f->subsys_count = 0u;

    bs_forge_temper_destroy(f->temper);
    f->temper = NULL;
    bs_forge_caps_destroy(f->caps);
    f->caps = NULL;

    bs_rwlock_destroy(f->reg_lock);
    f->reg_lock = NULL;
    bs_mem_host_free(f->mem, f);
}

static int forge_has_conflict_locked(const bs_forge_t *f, uint32_t service_id, const char *name) {
    for (uint32_t i = 0u; i < f->subsys_count; i++) {
        const bs_forge_subsys_slot_t *s = &f->subsys[i];
        if (!s->abi) continue;
        if (service_id != 0u && s->service_id == service_id) return 1;
        if (name && name[0] && s->abi->name && s->abi->name[0] &&
            strcmp(s->abi->name, name) == 0) {
            return 1;
        }
    }
    for (uint32_t i = 0u; i < BS_FORGE_MAX_SUBSYS; i++) {
        const bs_forge_pending_reg_t *p = &f->pending_regs[i];
        if (!p->active) continue;
        if (service_id != 0u && p->service_id == service_id) return 1;
        if (name && name[0] && p->name && p->name[0] && strcmp(p->name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

static uint32_t forge_pick_dynamic_id_locked(bs_forge_t *f) {
    for (;;) {
        uint32_t cand = __atomic_fetch_add(&f->next_dynamic_id, 1u, __ATOMIC_RELAXED);
        if (cand < BS_FORGE_DYNAMIC_ID_BASE) continue;
        if (!forge_has_conflict_locked(f, cand, NULL)) return cand;
    }
}

static int forge_reserve_pending_locked(bs_forge_t *f, uint32_t req_id, const char *name,
                                        uint32_t *out_id, uint32_t *out_pidx) {
    uint32_t active_pending = 0u;
    int free_idx = -1;
    for (uint32_t i = 0u; i < BS_FORGE_MAX_SUBSYS; i++) {
        if (f->pending_regs[i].active) active_pending++;
        else if (free_idx < 0) free_idx = (int)i;
    }
    if (f->subsys_count + active_pending >= BS_FORGE_MAX_SUBSYS || free_idx < 0) {
        return BS_FORGE_ERR_FULL;
    }
    if (forge_has_conflict_locked(f, req_id, name)) {
        return BS_FORGE_ERR_DUP_ID;
    }
    uint32_t assigned = (req_id != 0u) ? req_id : forge_pick_dynamic_id_locked(f);
    f->pending_regs[free_idx].service_id = assigned;
    f->pending_regs[free_idx].name       = name;
    f->pending_regs[free_idx].active     = 1;
    *out_id   = assigned;
    *out_pidx = (uint32_t)free_idx;
    return BS_FORGE_OK;
}

static void forge_insert_event_order_locked(bs_forge_t *f, uint32_t slot_idx, int32_t prio) {
    uint32_t pos = f->subsys_count;
    while (pos > 0u && f->subsys[f->event_order[pos - 1u]].event_priority < prio) {
        f->event_order[pos] = f->event_order[pos - 1u];
        pos--;
    }
    f->event_order[pos] = slot_idx;
}

int bs_forge_register_contract_ex(bs_forge_t *f, const bs_forge_services_contract_v1_t *abi,
                                  uint32_t *out_service_id) {
    if (out_service_id) *out_service_id = 0u;
    const uint32_t min_size = (uint32_t)offsetof(bs_forge_services_contract_v1_t, event_priority);
    if (!f || !abi || abi->size < min_size ||
        abi->abi_version != BS_FORGE_ABI_VERSION || !abi->init || !abi->shutdown) {
        return BS_FORGE_ERR_INVALID;
    }
    const uint32_t prio_end =
        (uint32_t)(offsetof(bs_forge_services_contract_v1_t, event_priority) + sizeof(int32_t));
    const int32_t prio = (abi->size >= prio_end) ? abi->event_priority : BS_FORGE_PRIO_NORMAL;

    /* Reserve ID, name, and slot capacity atomically before running unlocked init(). */
    uint32_t assigned_id = 0u;
    uint32_t pidx = 0u;
    bs_rwlock_wrlock(f->reg_lock);
    int rrc = forge_reserve_pending_locked(f, abi->service_id, abi->name, &assigned_id, &pidx);
    bs_rwlock_unlock(f->reg_lock);
    if (rrc != BS_FORGE_OK) return rrc;

    if (f->caps && assigned_id != 0u) {
        bs_forge_caps_bind_owner(f->caps, assigned_id, abi->name);
    }
    bs_forge_services_v1_t local_svc = f->services;
    local_svc.self_service_id = assigned_id;
    void *ctx = NULL;
    int rc = abi->init(&local_svc, &ctx);
    if (rc != BS_FORGE_OK) {
        bs_rwlock_wrlock(f->reg_lock);
        f->pending_regs[pidx].active     = 0;
        f->pending_regs[pidx].service_id = 0u;
        f->pending_regs[pidx].name       = NULL;
        bs_rwlock_unlock(f->reg_lock);
        if (f->caps && assigned_id != 0u) {
            bs_forge_caps_release_owner(f->caps, assigned_id);
        }
        return rc;
    }

    bs_rwlock_wrlock(f->reg_lock);
    f->pending_regs[pidx].active     = 0;
    f->pending_regs[pidx].service_id = 0u;
    f->pending_regs[pidx].name       = NULL;
    uint32_t slot_idx = f->subsys_count;
    if (slot_idx >= BS_FORGE_MAX_SUBSYS) {
        bs_rwlock_unlock(f->reg_lock);
        abi->shutdown(ctx);
        if (f->caps && assigned_id != 0u) bs_forge_caps_release_owner(f->caps, assigned_id);
        return BS_FORGE_ERR_FULL;
    }
    bs_forge_subsys_slot_t *slot = &f->subsys[slot_idx];
    (void)bs_mem_zero(f->mem, slot, sizeof(*slot));
    slot->abi            = abi;
    slot->ctx            = ctx;
    slot->service_id     = assigned_id;
    slot->event_priority = prio;
    forge_insert_event_order_locked(f, slot_idx, prio);
    __atomic_store_n(&f->subsys_count, slot_idx + 1u, __ATOMIC_RELEASE);
    bs_rwlock_unlock(f->reg_lock);
    if (out_service_id) *out_service_id = assigned_id;
    return BS_FORGE_OK;
}

int bs_forge_register_contract(bs_forge_t *f, const bs_forge_services_contract_v1_t *abi) {
    return bs_forge_register_contract_ex(f, abi, NULL);
}

int bs_forge_register_host_service(bs_forge_t *f, const char *service_name, void *service_ptr) {
    if (!f || !service_name || !service_name[0] || !service_ptr ||
        strlen(service_name) >= sizeof(f->host_svcs[0].name)) {
        return BS_FORGE_ERR_INVALID;
    }
    bs_rwlock_wrlock(f->reg_lock);
    for (uint32_t i = 0u; i < f->host_svc_count; i++) {
        if (strcmp(f->host_svcs[i].name, service_name) == 0) {
            bs_rwlock_unlock(f->reg_lock);
            return BS_FORGE_ERR_DUP_ID;
        }
    }
    if (f->host_svc_count >= BS_FORGE_MAX_HOST_SERVICES) {
        bs_rwlock_unlock(f->reg_lock);
        return BS_FORGE_ERR_FULL;
    }
    bs_forge_host_svc_slot_t *sl = &f->host_svcs[f->host_svc_count++];
    snprintf(sl->name, sizeof(sl->name), "%s", service_name);
    sl->ptr = service_ptr;
    bs_rwlock_unlock(f->reg_lock);
    return BS_FORGE_OK;
}

void bs_forge_unregister_host_service(bs_forge_t *f, const char *service_name) {
    if (!f || !service_name || !service_name[0]) return;
    bs_rwlock_wrlock(f->reg_lock);
    for (uint32_t i = 0u; i < f->host_svc_count; i++) {
        if (strcmp(f->host_svcs[i].name, service_name) == 0) {
            for (uint32_t j = i + 1u; j < f->host_svc_count; j++) {
                f->host_svcs[j - 1u] = f->host_svcs[j];
            }
            f->host_svc_count--;
            break;
        }
    }
    bs_rwlock_unlock(f->reg_lock);
}

void *bs_forge_lookup_service(bs_forge_t *f, const char *service_name) {
    if (!f || !service_name || !service_name[0]) return NULL;
    void *found = NULL;
    struct { void *(*query_fn)(void *, const char *); void *ctx; } qsnap[BS_FORGE_MAX_SUBSYS];
    uint32_t qcount = 0u;
    bs_rwlock_rdlock(f->reg_lock);
    for (uint32_t i = 0u; i < f->host_svc_count; i++) {
        if (strcmp(f->host_svcs[i].name, service_name) == 0) {
            found = f->host_svcs[i].ptr;
            break;
        }
    }
    if (!found) {
        const struct { const char *name; int ready; void *ptr; } doorways[9] = {
            { BS_FORGE_SERVICE_SYNC_V1,     f->sync_svc.sync != NULL,       &f->sync_svc },
            { BS_FORGE_SERVICE_DISPLAY_V1,  f->display_svc.display != NULL, &f->display_svc },
            { BS_FORGE_SERVICE_POLISH_V1,   f->polish_svc.polish != NULL,   &f->polish_svc },
            { BS_FORGE_SERVICE_RESOURCE_V1, f->res_svc.res != NULL,         &f->res_svc },
            { BS_FORGE_SERVICE_PSO_V1,      f->pso_svc.shader != NULL,      &f->pso_svc },
            { BS_FORGE_SERVICE_SHADER_V1,   f->shader_svc.shader != NULL,   &f->shader_svc },
            { BS_FORGE_SERVICE_FRAME_V1,    f->frame_svc.cmd != NULL,       &f->frame_svc },
            { BS_FORGE_SERVICE_TEMPER_V1,   f->temper_svc.temper != NULL,   &f->temper_svc },
            { BS_FORGE_SERVICE_NIBBLER_V1,  f->nibbler != NULL,             f->nibbler },
        };
        for (uint32_t i = 0u; i < 9u; i++) {
            if (doorways[i].ready && strcmp(service_name, doorways[i].name) == 0) {
                found = doorways[i].ptr;
                break;
            }
        }
    }
    for (uint32_t i = 0u; !found && i < f->subsys_count; i++) {
        const bs_forge_services_contract_v1_t *abi = f->subsys[i].abi;
        if (abi && abi->query_service && qcount < BS_FORGE_MAX_SUBSYS) {
            qsnap[qcount].query_fn = abi->query_service;
            qsnap[qcount].ctx      = f->subsys[i].ctx;
            qcount++;
        }
    }
    bs_rwlock_unlock(f->reg_lock);
    for (uint32_t i = 0u; !found && i < qcount; i++) {
        found = qsnap[i].query_fn(qsnap[i].ctx, service_name);
    }
    return found;
}

int bs_forge_register_capability(bs_forge_t *f, uint32_t owner_service_id,
                                 const bs_cap_desc_v1_t *desc) {
    if (!f || !f->caps) return BS_FORGE_ERR_INVALID;
    return bs_forge_caps_register(f->caps, owner_service_id, desc);
}

int bs_forge_resolve_capability(bs_forge_t *f, uint32_t domain, const char *cap_name,
                                bs_cap_info_v1_t *out_info) {
    if (!f || !f->caps) return BS_FORGE_ERR_INVALID;
    return bs_forge_caps_resolve(f->caps, domain, cap_name, out_info);
}

uint32_t bs_forge_list_capabilities(bs_forge_t *f, uint32_t domain,
                                    const char *cap_name_or_null,
                                    bs_cap_info_v1_t *out_items, uint32_t max_items) {
    if (!f || !f->caps) return 0u;
    return bs_forge_caps_list(f->caps, domain, cap_name_or_null, out_items, max_items);
}

int bs_forge_set_patron_authority(bs_forge_t *f,
                                  const char *const *ordered_patrons, uint32_t count) {
    if (!f || !f->caps) return BS_FORGE_ERR_INVALID;
    return bs_forge_caps_set_authority(f->caps, ordered_patrons, count);
}

int bs_forge_set_cap_authority(bs_forge_t *f, const char *cap_name,
                               const char *patron_name_or_null) {
    if (!f || !f->caps) return BS_FORGE_ERR_INVALID;
    return bs_forge_caps_set_cap_pin(f->caps, cap_name, patron_name_or_null);
}

void bs_forge_clear_authority(bs_forge_t *f) {
    if (!f || !f->caps) return;
    bs_forge_caps_clear_authority(f->caps);
}

int bs_forge_dispatch_event(bs_forge_t *f, uint32_t event_kind,
                            const void *body, uint32_t len) {
    if (!f) return BS_FORGE_ERR_INVALID;
    __atomic_fetch_add(&f->events_dispatched, 1ull, __ATOMIC_RELAXED);

    struct {
        int (*on_event)(void *, uint32_t, const void *, uint32_t);
        void                   *ctx;
        bs_forge_subsys_prof_t *prof;
    } snap[BS_FORGE_MAX_SUBSYS];
    uint32_t count = 0u;
    bs_rwlock_rdlock(f->reg_lock);
    for (uint32_t i = 0u; i < f->subsys_count && count < BS_FORGE_MAX_SUBSYS; i++) {
        bs_forge_subsys_slot_t *s = &f->subsys[f->event_order[i]];
        if (!s->abi || !s->abi->on_event) continue;
        snap[count].on_event = s->abi->on_event;
        snap[count].ctx      = s->ctx;
        snap[count].prof     = &s->prof;
        count++;
    }
    bs_rwlock_unlock(f->reg_lock);

    int first_err = BS_FORGE_OK;
    for (uint32_t i = 0u; i < count; i++) {
        uint64_t t0 = f->enable_profile ? bs_forge_now_ns() : 0ull;
        int rc = snap[i].on_event(snap[i].ctx, event_kind, body, len);
        if (f->enable_profile) {
            bs_forge_prof_record_event(snap[i].prof, bs_forge_now_ns() - t0);
        }
        if (rc == BS_FORGE_CONSUMED) {
            first_err = BS_FORGE_CONSUMED;
            break;
        }
        if (rc != BS_FORGE_OK && first_err == BS_FORGE_OK) {
            first_err = rc;
        }
    }
    return first_err;
}

int bs_forge_submit_async(bs_forge_t *f, uint32_t target_subsys_id,
                          uint32_t job_kind, const void *data, uint32_t len) {
    if (!f) return BS_FORGE_ERR_INVALID;
    return bs_forge_async_enqueue(f->async_pool, target_subsys_id, job_kind, data, len);
}

void bs_forge_flush_async(bs_forge_t *f) {
    if (!f) return;
    bs_forge_async_flush(f->async_pool);
}

void bs_forge_get_stats(const bs_forge_t *f, bs_forge_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(f ? f->mem : NULL, out, sizeof(*out));
    if (!f) return;
    bs_forge_async_stats_t as;
    bs_forge_async_get_stats(f->async_pool, &as);
    out->subsys_count           = __atomic_load_n(&f->subsys_count, __ATOMIC_ACQUIRE);
    out->events_dispatched      = __atomic_load_n(&f->events_dispatched, __ATOMIC_RELAXED);
    out->async_jobs_submitted   = as.jobs_submitted;
    out->async_jobs_completed   = as.jobs_completed;
    out->async_jobs_dropped     = as.jobs_dropped;
    out->async_workers_active   = as.workers_active;
    out->async_workers_peak     = as.workers_peak;
    out->async_workers_max      = as.workers_max;
    out->subsys_workers_claimed = __atomic_load_n(&f->subsys_workers_claimed, __ATOMIC_ACQUIRE);
}
