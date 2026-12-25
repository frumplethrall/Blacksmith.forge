/*
 * Blacksmith/forge/src/bs_forge_profile.c
 * Zero-global, zero-cost-when-off per-subsystem profiler and blame printer.
 */
#include "bs_forge_internal.h"
#include "bs_nibbler.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

void bs_forge_prof_record_event(bs_forge_subsys_prof_t *p, uint64_t dt_ns) {
    __atomic_fetch_add(&p->event_calls, 1ull, __ATOMIC_RELAXED);
    __atomic_fetch_add(&p->event_total_ns, dt_ns, __ATOMIC_RELAXED);
    uint64_t cur_max = __atomic_load_n(&p->event_max_ns, __ATOMIC_RELAXED);
    while (dt_ns > cur_max &&
           !__atomic_compare_exchange_n(&p->event_max_ns, &cur_max, dt_ns, 1,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    uint32_t idx = __atomic_fetch_add(&p->event_sample_idx, 1u, __ATOMIC_RELAXED);
    uint32_t sv  = (dt_ns > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)dt_ns;
    __atomic_store_n(&p->event_samples[idx & (BS_FORGE_PROF_SAMPLES - 1u)], sv, __ATOMIC_RELAXED);
}

void bs_forge_prof_record_async(bs_forge_subsys_prof_t *p, uint64_t dt_ns) {
    __atomic_fetch_add(&p->async_jobs, 1ull, __ATOMIC_RELAXED);
    __atomic_fetch_add(&p->async_total_ns, dt_ns, __ATOMIC_RELAXED);
    uint64_t cur_max = __atomic_load_n(&p->async_max_ns, __ATOMIC_RELAXED);
    while (dt_ns > cur_max &&
           !__atomic_compare_exchange_n(&p->async_max_ns, &cur_max, dt_ns, 1,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    return (va < vb) ? -1 : (va > vb ? 1 : 0);
}

typedef struct forge_prof_snap {
    uint32_t    service_id;
    const char *name;
    uint64_t    event_calls;
    uint64_t    event_total_ns;
    uint64_t    event_max_ns;
    uint32_t    sample_count;
    uint64_t    async_jobs;
    uint64_t    async_total_ns;
    uint64_t    async_max_ns;
} forge_prof_snap_t;

static void forge_prof_emit_slot(const bs_forge_t *f, bs_os_file_t *out,
                                 const forge_prof_snap_t *sn, uint32_t p99_ns) {
    char line[256];
    if (sn->event_calls > 0u) {
        if (out) {
            double mean_ns = (double)sn->event_total_ns / (double)sn->event_calls;
            (void)snprintf(line, sizeof(line),
                           "  subsys 0x%04x [%-16s] events=%-8" PRIu64 " mean=%6.1f ns  p99=%6u ns  max=%6" PRIu64 " ns",
                           sn->service_id, sn->name, sn->event_calls, mean_ns, p99_ns, sn->event_max_ns);
            (void)bs_os_file_printf(out, "%s\n", line);
        } else {
            uint32_t calls_u = (sn->event_calls > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)sn->event_calls;
            bs_nibbler_fault(f->nibbler, "forge.profile", BS_NIB_LEVEL_INFO, "subsys_events",
                             __func__, sn->service_id, p99_ns, BS_NIB_FMT_U32, "calls", calls_u);
        }
    }
    if (sn->async_jobs > 0u) {
        if (out) {
            double mean_us = ((double)sn->async_total_ns / (double)sn->async_jobs) / 1e3;
            double max_us  = (double)sn->async_max_ns / 1e3;
            (void)snprintf(line, sizeof(line),
                           "  subsys 0x%04x [%-16s] async =%-8" PRIu64 " mean=%6.2f us  max=%6.2f us",
                           sn->service_id, sn->name, sn->async_jobs, mean_us, max_us);
            (void)bs_os_file_printf(out, "%s\n", line);
        } else {
            uint64_t max_us64 = sn->async_max_ns / 1000ull;
            uint32_t max_u    = (max_us64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)max_us64;
            uint32_t jobs_u   = (sn->async_jobs > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)sn->async_jobs;
            bs_nibbler_fault(f->nibbler, "forge.profile", BS_NIB_LEVEL_INFO, "subsys_async",
                             __func__, sn->service_id, max_u, BS_NIB_FMT_U32, "jobs", jobs_u);
        }
    }
}

void bs_forge_print_profile(const bs_forge_t *f, bs_os_file_t *out) {
    if (!f) return;
    if (out) (void)bs_os_file_printf(out, "BS_FORGE PROFILE:\n");
    uint32_t *sorted = (uint32_t *)bs_mem_host_alloc(
        f->mem, (uint64_t)BS_FORGE_PROF_SAMPLES * sizeof(uint32_t), 16u);
    uint32_t total = __atomic_load_n(&f->subsys_count, __ATOMIC_ACQUIRE);
    if (total > BS_FORGE_MAX_SUBSYS) total = BS_FORGE_MAX_SUBSYS;
    for (uint32_t i = 0u; i < total; i++) {
        forge_prof_snap_t sn;
        (void)bs_mem_zero(f->mem, &sn, sizeof(sn));
        int valid = 0;
        bs_rwlock_rdlock(f->reg_lock);
        if (i < f->subsys_count && f->subsys[i].abi) {
            const bs_forge_subsys_slot_t *s = &f->subsys[i];
            const bs_forge_subsys_prof_t *p = &s->prof;
            valid             = 1;
            sn.service_id     = s->service_id;
            sn.name           = s->abi->name ? s->abi->name : "unnamed";
            sn.event_calls    = __atomic_load_n(&p->event_calls, __ATOMIC_RELAXED);
            sn.event_total_ns = __atomic_load_n(&p->event_total_ns, __ATOMIC_RELAXED);
            sn.event_max_ns   = __atomic_load_n(&p->event_max_ns, __ATOMIC_RELAXED);
            sn.async_jobs     = __atomic_load_n(&p->async_jobs, __ATOMIC_RELAXED);
            sn.async_total_ns = __atomic_load_n(&p->async_total_ns, __ATOMIC_RELAXED);
            sn.async_max_ns   = __atomic_load_n(&p->async_max_ns, __ATOMIC_RELAXED);
            if (sn.event_calls > 0u && sorted) {
                uint32_t raw_n = __atomic_load_n(&p->event_sample_idx, __ATOMIC_RELAXED);
                sn.sample_count = (raw_n < BS_FORGE_PROF_SAMPLES) ? raw_n : BS_FORGE_PROF_SAMPLES;
                for (uint32_t k = 0u; k < sn.sample_count; k++) {
                    sorted[k] = __atomic_load_n(&p->event_samples[k], __ATOMIC_RELAXED);
                }
            }
        }
        bs_rwlock_unlock(f->reg_lock);
        if (!valid) continue;
        uint32_t p99_ns = 0u;
        if (sn.sample_count > 0u && sorted) {
            qsort(sorted, sn.sample_count, sizeof(uint32_t), cmp_u32);
            p99_ns = sorted[(sn.sample_count * 99u) / 100u];
        }
        forge_prof_emit_slot(f, out, &sn, p99_ns);
    }
    if (sorted) bs_mem_host_free(f->mem, sorted);
}
