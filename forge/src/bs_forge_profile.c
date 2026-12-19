/*
 * Blacksmith/forge/src/bs_forge_profile.c
 * Zero-global, zero-cost-when-off per-subsystem profiler and blame printer.
 */
#include "bs_forge_internal.h"
#include "bs_nibbler.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void bs_forge_prof_record_event(bs_forge_subsys_prof_t *p, uint64_t dt_ns) {
    __atomic_fetch_add(&p->event_calls, 1ull, __ATOMIC_RELAXED);
    __atomic_fetch_add(&p->event_total_ns, dt_ns, __ATOMIC_RELAXED);
    uint64_t cur_max = __atomic_load_n(&p->event_max_ns, __ATOMIC_RELAXED);
    while (dt_ns > cur_max &&
           !__atomic_compare_exchange_n(&p->event_max_ns, &cur_max, dt_ns, 1,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    uint32_t idx = __atomic_fetch_add(&p->event_sample_idx, 1u, __ATOMIC_RELAXED);
    p->event_samples[idx & (BS_FORGE_PROF_SAMPLES - 1u)] =
        (dt_ns > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)dt_ns;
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

void bs_forge_print_profile(const bs_forge_t *f, bs_os_file_t *out) {
    if (!f) return;
    if (out) (void)bs_os_file_printf(out, "BS_FORGE PROFILE:\n");
    for (uint32_t i = 0u; i < f->subsys_count; i++) {
        const bs_forge_subsys_slot_t *s = &f->subsys[i];
        if (!s->abi) continue;
        const bs_forge_subsys_prof_t *p = &s->prof;
        char line[256];
        if (p->event_calls > 0u) {
            uint32_t n = (p->event_sample_idx < BS_FORGE_PROF_SAMPLES)
                         ? p->event_sample_idx : BS_FORGE_PROF_SAMPLES;
            uint32_t sorted[BS_FORGE_PROF_SAMPLES];
            (void)bs_mem_copy(f->mem, sorted, sizeof(sorted), p->event_samples, (uint64_t)n * sizeof(uint32_t));
            qsort(sorted, n, sizeof(uint32_t), cmp_u32);
            uint32_t p99_ns = n > 0u ? sorted[(n * 99u) / 100u] : 0u;
            if (out) {
                double mean_ns = (double)p->event_total_ns / (double)p->event_calls;
                (void)snprintf(line, sizeof(line),
                               "  subsys 0x%04x [%-16s] events=%-8" PRIu64 " mean=%6.1f ns  p99=%6u ns  max=%6" PRIu64 " ns",
                               s->service_id, s->abi->name ? s->abi->name : "unnamed",
                               p->event_calls, mean_ns, p99_ns, p->event_max_ns);
                (void)bs_os_file_printf(out, "%s\n", line);
            } else {
                uint32_t calls_u = (p->event_calls > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)p->event_calls;
                bs_nibbler_fault(f->nibbler, "forge.profile", BS_NIB_LEVEL_INFO, "subsys_events",
                                 __func__, s->service_id, p99_ns, BS_NIB_FMT_U32, "calls", calls_u);
            }
        }
        if (p->async_jobs > 0u) {
            if (out) {
                double mean_us = ((double)p->async_total_ns / (double)p->async_jobs) / 1e3;
                double max_us  = (double)p->async_max_ns / 1e3;
                (void)snprintf(line, sizeof(line),
                               "  subsys 0x%04x [%-16s] async =%-8" PRIu64 " mean=%6.2f us  max=%6.2f us",
                               s->service_id, s->abi->name ? s->abi->name : "unnamed",
                               p->async_jobs, mean_us, max_us);
                (void)bs_os_file_printf(out, "%s\n", line);
            } else {
                uint64_t max_us64 = p->async_max_ns / 1000ull;
                uint32_t max_u    = (max_us64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)max_us64;
                uint32_t jobs_u   = (p->async_jobs > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)p->async_jobs;
                bs_nibbler_fault(f->nibbler, "forge.profile", BS_NIB_LEVEL_INFO, "subsys_async",
                                 __func__, s->service_id, max_u, BS_NIB_FMT_U32, "jobs", jobs_u);
            }
        }
    }
}
