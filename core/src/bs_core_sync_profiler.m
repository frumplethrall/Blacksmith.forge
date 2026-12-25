/*
 * Blacksmith/core/src/bs_core_sync_profiler.m
 * Core Lane 1 (core_sync): Metal 4 MTL4CounterHeap per-pass & per-dispatch
 * GPU timestamp profiler.
 *
 * Plain Objective-C (-std=c23 -fno-objc-arc, zero C++, zero bs_core_t
 * dependency, 100% bs_mem_ops host allocation).
 */
#include "bs_core_sync_profiler.h"
#include "bs_core_sync_lane.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <dispatch/dispatch.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BS_CORE_PASS_TIMING_MAX 1024u
#define BS_CORE_TS_MAX_DISPS    4096u
#define BS_CORE_PROF_HEAP_PAGE  4096u
#define BS_CORE_PROF_MAX_HEAPS  4u

typedef struct bs_pass_timing_rec {
    uint32_t kind; /* enum bs_core_prof_kind */
    uint32_t c0_slot;
    uint32_t c1_slot;
    uint32_t c2_slot;
    uint32_t d_slot;
    uint32_t w;
    uint32_t h;
    uint32_t load_store;
    uint32_t draws;
    uint32_t ts_start;
    uint32_t ts_end;
} bs_pass_timing_rec_t;

typedef struct bs_ts_disp_rec {
    uint16_t pass_idx;
    uint16_t ts_start;
    uint16_t ts_end;
    uint16_t is_ind;
    uint32_t pso_slot;
} bs_ts_disp_rec_t;

typedef struct bs_disp_agg {
    uint16_t pass_idx;
    uint16_t is_ind;
    uint32_t pso_slot;
    uint32_t calls;
    uint64_t ticks;
    uint64_t max_ticks;
} bs_disp_agg_t;

struct bs_core_profiler {
    id<MTLDevice>           device;
    id<MTL4CounterHeap>     ts_heaps[BS_CORE_PROF_MAX_HEAPS];
    uint32_t                ts_heap_pages;
    uint32_t                ts_heap_page_sz[BS_CORE_PROF_MAX_HEAPS];
    uint32_t                ts_heap_cap;
    uint64_t                ts_target_frame;
    uint64_t                ts_done_frame;
    uint32_t                ts_recording; /* 0=armed, 1=recording, 2=committed_wait_dump, 3=done */
    uint32_t                ts_rec_count;
    uint32_t                ts_recs_dropped;
    uint32_t                ts_idx;
    int32_t                 ts_active_rec;
    bs_pass_timing_rec_t    ts_recs[BS_CORE_PASS_TIMING_MAX];

    char                    ts_cap_path[PATH_MAX];
    bs_os_file_t           *ts_out_fp;
    uint64_t                ts_stride;
    uint32_t                ts_done_slot;
    uint64_t                ts_wall_start_ns;
    uint64_t                ts_wall_prev_ns;
    uint64_t                ts_frame_prev;
    uint64_t                ts_cpu_fb_prev;
    uint32_t                ts_disp_cnt;
    uint32_t                ts_disps_dropped;
    int                     ts_precise_disps;
    bs_ts_disp_rec_t       *ts_disps;
    uint8_t                 ts_window_active;
    uint8_t                 ts_prev_precise;
    uint64_t                ts_prev_stride;
    char                    ts_prev_cap_path[PATH_MAX];

    /* Async compute queue completion sync (lazily allocated only if async queue is profiled) */
    uint32_t                ts_is_async;
    id<MTLSharedEvent>      ts_async_ev;
    MTLSharedEventListener *ts_async_listener;
    dispatch_queue_t        ts_async_q;
    uint64_t                ts_async_val;
};

bs_core_profiler_t *bs_core_profiler_create(id<MTLDevice> device,
                                            const char *cap_dir,
                                            int want_pass_timing,
                                            uint64_t target_frame,
                                            int is_primary,
                                            int precise_disps) {
    int want_cap_tl = (cap_dir != NULL && cap_dir[0] != '\0');
    if (!device || (!want_pass_timing && !want_cap_tl)) return NULL;

    bs_core_profiler_t *p = (bs_core_profiler_t *)bs_mem_host_calloc(NULL, 1u, sizeof(bs_core_profiler_t));
    if (!p) return NULL;
    p->device           = [device retain];
    p->ts_active_rec    = -1;
    p->ts_precise_disps = precise_disps ? 1 : 0;

    @autoreleasepool {
        uint32_t total_need = BS_CORE_PASS_TIMING_MAX * 2u + BS_CORE_TS_MAX_DISPS * 2u;
        uint32_t rem = total_need;
        uint32_t pages = 0u;
        while (rem > 0u && pages < BS_CORE_PROF_MAX_HEAPS) {
            uint32_t psz = (rem > BS_CORE_PROF_HEAP_PAGE) ? BS_CORE_PROF_HEAP_PAGE : rem;
            MTL4CounterHeapDescriptor *chd = [[MTL4CounterHeapDescriptor alloc] init];
            if (!chd) {
                for (uint32_t j = 0u; j < pages; j++) {
                    [p->ts_heaps[j] release];
                    p->ts_heaps[j] = nil;
                }
                [p->device release];
                bs_mem_host_free(NULL, p);
                return NULL;
            }
            chd.type  = MTL4CounterHeapTypeTimestamp;
            chd.count = psz;
            NSError *ch_err = nil;
            p->ts_heaps[pages] = [device newCounterHeapWithDescriptor:chd error:&ch_err];
            [chd release];
            if (!p->ts_heaps[pages]) {
                for (uint32_t j = 0u; j < pages; j++) {
                    [p->ts_heaps[j] release];
                    p->ts_heaps[j] = nil;
                }
                [p->device release];
                bs_mem_host_free(NULL, p);
                return NULL;
            }
            p->ts_heap_page_sz[pages] = psz;
            p->ts_heap_cap += psz;
            rem -= psz;
            pages++;
        }
        p->ts_heap_pages   = pages;
        p->ts_target_frame = target_frame ? target_frame : 1ull;
        p->ts_disps = (bs_ts_disp_rec_t *)bs_mem_host_calloc(NULL, BS_CORE_TS_MAX_DISPS,
                                                             sizeof(bs_ts_disp_rec_t));
        if (!p->ts_disps) {
            for (uint32_t j = 0u; j < pages; j++) {
                [p->ts_heaps[j] release];
                p->ts_heaps[j] = nil;
            }
            [p->device release];
            bs_mem_host_free(NULL, p);
            return NULL;
        }
        if (target_frame == UINT64_MAX && !want_cap_tl) {
            p->ts_recording = 3u;
        }
        if (want_cap_tl) {
            snprintf(p->ts_cap_path, sizeof(p->ts_cap_path), "%s/gpu_timeline.txt", cap_dir);
            if (is_primary) (void)bs_os_unlink(p->ts_cap_path);
            p->ts_stride        = p->ts_target_frame;
            p->ts_wall_start_ns = bs_os_uptime_ns();
            p->ts_wall_prev_ns  = p->ts_wall_start_ns;
            p->ts_frame_prev    = 0ull;
        }
    }
    return p;
}

void bs_core_profiler_destroy(bs_core_profiler_t *p, uint64_t done_n,
                              const char *icb_str, uint64_t cpu_fb_total) {
    if (!p) return;
    if (p->ts_recording == 2u) {
        bs_core_profiler_dump_if_ready(p, done_n, 1, icb_str, cpu_fb_total);
    }
    if (p->ts_out_fp) {
        (void)bs_os_file_close(p->ts_out_fp);
        p->ts_out_fp = NULL;
    }
    if (p->ts_async_q) {
        dispatch_sync(p->ts_async_q, ^{});
    }
    @autoreleasepool {
        if (p->ts_async_listener) {
            [p->ts_async_listener release];
            p->ts_async_listener = nil;
        }
        if (p->ts_async_ev) {
            [p->ts_async_ev release];
            p->ts_async_ev = nil;
        }
        if (p->ts_async_q) {
            dispatch_release(p->ts_async_q);
            p->ts_async_q = NULL;
        }
        for (uint32_t i = 0u; i < BS_CORE_PROF_MAX_HEAPS; i++) {
            if (p->ts_heaps[i]) {
                [p->ts_heaps[i] release];
                p->ts_heaps[i] = nil;
            }
        }
        if (p->device) {
            [p->device release];
            p->device = nil;
        }
    }
    if (p->ts_disps) {
        bs_mem_host_free(NULL, p->ts_disps);
        p->ts_disps = NULL;
    }
    bs_mem_host_free(NULL, p);
}

int bs_core_profiler_is_recording(const bs_core_profiler_t *p) {
    return (p && p->ts_recording == 1u) ? 1 : 0;
}

int bs_core_profiler_needs_dump(const bs_core_profiler_t *p) {
    return (p && p->ts_recording == 2u) ? 1 : 0;
}

int bs_core_profiler_is_window_active(const bs_core_profiler_t *p) {
    return (p && p->ts_window_active != 0u) ? 1 : 0;
}

uint32_t bs_core_profiler_done_slot(const bs_core_profiler_t *p) {
    return p ? p->ts_done_slot : 0u;
}

uint64_t bs_core_profiler_done_frame(const bs_core_profiler_t *p) {
    return p ? p->ts_done_frame : 0ull;
}

int bs_core_profiler_begin_window(bs_core_profiler_t *p, const char *out_path, int precise_disps) {
    if (!p || !out_path || out_path[0] == '\0' || p->ts_heap_pages == 0u) return -1;
    if (p->ts_out_fp) {
        (void)bs_os_file_close(p->ts_out_fp);
        p->ts_out_fp = NULL;
    }
    if (!p->ts_window_active) {
        snprintf(p->ts_prev_cap_path, sizeof(p->ts_prev_cap_path), "%s", p->ts_cap_path);
        p->ts_prev_stride  = p->ts_stride;
        p->ts_prev_precise = (uint8_t)(p->ts_precise_disps ? 1u : 0u);
    }
    snprintf(p->ts_cap_path, sizeof(p->ts_cap_path), "%s", out_path);
    (void)bs_os_unlink(p->ts_cap_path);
    p->ts_window_active = 1u;
    p->ts_precise_disps = precise_disps ? 1 : 0;
    p->ts_stride        = 1ull;
    p->ts_target_frame  = 0ull;
    p->ts_recording     = 0u;
    return 0;
}

void bs_core_profiler_end_window(bs_core_profiler_t *p, uint64_t done_n,
                                 const char *icb_str, uint64_t cpu_fb_total) {
    if (!p || !p->ts_window_active) return;
    if (p->ts_recording == 2u) {
        bs_core_profiler_dump_if_ready(p, done_n, 1, icb_str, cpu_fb_total);
    }
    if (p->ts_out_fp) {
        (void)bs_os_file_close(p->ts_out_fp);
        p->ts_out_fp = NULL;
    }
    snprintf(p->ts_cap_path, sizeof(p->ts_cap_path), "%s", p->ts_prev_cap_path);
    p->ts_stride           = p->ts_prev_stride;
    p->ts_precise_disps    = (int)p->ts_prev_precise;
    p->ts_prev_cap_path[0] = '\0';
    p->ts_window_active    = 0u;
    if (p->ts_cap_path[0] != '\0' && p->ts_stride > 0ull) {
        p->ts_target_frame = done_n + p->ts_stride;
        p->ts_recording    = 0u;
    } else {
        p->ts_recording = 3u;
    }
}

static inline id<MTL4CounterHeap> profiler_heap_for(const bs_core_profiler_t *p, uint32_t idx, uint32_t *out_local) {
    uint32_t page = idx / BS_CORE_PROF_HEAP_PAGE;
    uint32_t loc  = idx % BS_CORE_PROF_HEAP_PAGE;
    if (!p || page >= p->ts_heap_pages || loc >= p->ts_heap_page_sz[page]) return nil;
    if (out_local) *out_local = loc;
    return p->ts_heaps[page];
}

void bs_core_profiler_maybe_begin_frame(bs_core_profiler_t *p, uint64_t next_frame_n) {
    if (!p || p->ts_heap_pages == 0u || p->ts_recording != 0u || next_frame_n < p->ts_target_frame) return;
    for (uint32_t i = 0u; i < p->ts_heap_pages; i++) {
        [p->ts_heaps[i] invalidateCounterRange:NSMakeRange(0, p->ts_heap_page_sz[i])];
    }
    p->ts_recording     = 1u;
    p->ts_rec_count     = 0u;
    p->ts_recs_dropped  = 0u;
    p->ts_idx           = 0u;
    p->ts_active_rec    = -1;
    p->ts_disp_cnt      = 0u;
    p->ts_disps_dropped = 0u;
    p->ts_is_async      = 0u;
}

void bs_core_profiler_mark_committed(bs_core_profiler_t *p, uint64_t frame_n, uint32_t cur_slot) {
    if (p && __builtin_expect(p->ts_recording == 1u, 0)) {
        p->ts_recording  = 2u;
        p->ts_done_frame = frame_n;
        p->ts_done_slot  = cur_slot;
    }
}

void bs_core_profiler_signal_async(bs_core_profiler_t *p, id<MTL4CommandQueue> queue) {
    if (!p || !queue || p->ts_recording != 2u) return;
    @autoreleasepool {
        if (!p->ts_async_ev) {
            p->ts_async_ev = [p->device newSharedEvent];
            if (!p->ts_async_ev) return;
            p->ts_async_q = dispatch_queue_create("com.blacksmith.prof.async", DISPATCH_QUEUE_SERIAL);
            if (p->ts_async_q) {
                p->ts_async_listener = [[MTLSharedEventListener alloc] initWithDispatchQueue:p->ts_async_q];
            }
        }
        p->ts_async_val++;
        p->ts_is_async = 1u;
        [queue signalEvent:p->ts_async_ev value:p->ts_async_val];
    }
}

static void profiler_wait_async_event(bs_core_profiler_t *p) {
    if (!p || !p->ts_async_ev) return;
    (void)core_sync_wait_shared_event(p->ts_async_ev, p->ts_async_listener,
                                      p->ts_async_val, 2000u, NULL);
}

void bs_core_profiler_begin_pass(bs_core_profiler_t *p, id<MTL4CommandBuffer> cb,
                                 uint32_t kind, uint32_t c0, uint32_t c1, uint32_t c2,
                                 uint32_t d, uint32_t w, uint32_t h, uint32_t ls) {
    if (!p || !cb || __builtin_expect(p->ts_recording != 1u, 1)) return;
    if (p->ts_rec_count >= BS_CORE_PASS_TIMING_MAX || p->ts_heap_cap < 2u ||
        p->ts_idx > p->ts_heap_cap - 2u) {
        p->ts_recs_dropped++;
        return;
    }
    uint32_t ri = p->ts_rec_count++;
    bs_pass_timing_rec_t *r = &p->ts_recs[ri];
    r->kind       = (kind < BS_CORE_PROF_KIND_COUNT) ? kind : BS_CORE_PROF_KIND_REND;
    r->c0_slot    = c0;
    r->c1_slot    = c1;
    r->c2_slot    = c2;
    r->d_slot     = d;
    r->w          = w;
    r->h          = h;
    r->load_store = ls;
    r->draws      = 0u;
    r->ts_start   = p->ts_idx++;
    r->ts_end     = p->ts_idx++;
    p->ts_active_rec = (int32_t)ri;
    uint32_t loc = 0u;
    id<MTL4CounterHeap> heap = profiler_heap_for(p, r->ts_start, &loc);
    if (heap) [cb writeTimestampIntoHeap:heap atIndex:loc];
}

void bs_core_profiler_tag_pass_barrier(bs_core_profiler_t *p, uint32_t bar_kind) {
    if (p && __builtin_expect(p->ts_recording == 1u && p->ts_active_rec >= 0 &&
                              (uint32_t)p->ts_active_rec < p->ts_rec_count &&
                              (uint32_t)p->ts_active_rec < BS_CORE_PASS_TIMING_MAX, 0)) {
        p->ts_recs[p->ts_active_rec].load_store |= (bar_kind << 16);
    }
}

void bs_core_profiler_end_pass(bs_core_profiler_t *p, id<MTL4CommandBuffer> cb, uint32_t draws) {
    if (!p || !cb || __builtin_expect(p->ts_recording != 1u || p->ts_active_rec < 0 ||
                                      (uint32_t)p->ts_active_rec >= p->ts_rec_count ||
                                      (uint32_t)p->ts_active_rec >= BS_CORE_PASS_TIMING_MAX, 1)) return;
    bs_pass_timing_rec_t *r = &p->ts_recs[p->ts_active_rec];
    r->draws = draws;
    uint32_t loc = 0u;
    id<MTL4CounterHeap> h = profiler_heap_for(p, r->ts_end, &loc);
    if (h) [cb writeTimestampIntoHeap:h atIndex:loc];
    p->ts_active_rec = -1;
}

int32_t bs_core_profiler_begin_disp(bs_core_profiler_t *p, id<MTL4ComputeCommandEncoder> enc,
                                    uint32_t pso_slot, uint16_t is_ind) {
    if (!p || !enc || __builtin_expect(p->ts_recording != 1u || !p->ts_disps || !p->ts_cap_path[0], 1)) return -1;
    if (p->ts_disp_cnt >= BS_CORE_TS_MAX_DISPS || p->ts_heap_cap < 2u ||
        p->ts_idx > p->ts_heap_cap - 2u || p->ts_idx > (uint32_t)UINT16_MAX - 2u) {
        p->ts_disps_dropped++;
        return -1;
    }
    uint32_t di = p->ts_disp_cnt++;
    bs_ts_disp_rec_t *dr = &p->ts_disps[di];
    dr->pass_idx = (uint16_t)(p->ts_active_rec >= 0 ? (p->ts_active_rec + 1) : 0);
    dr->ts_start = (uint16_t)(p->ts_idx++);
    dr->ts_end   = (uint16_t)(p->ts_idx++);
    dr->is_ind   = is_ind;
    dr->pso_slot = pso_slot;
    MTL4TimestampGranularity gran = p->ts_precise_disps
                                        ? MTL4TimestampGranularityPrecise
                                        : MTL4TimestampGranularityRelaxed;
    uint32_t loc = 0u;
    id<MTL4CounterHeap> h = profiler_heap_for(p, dr->ts_start, &loc);
    if (h) {
        [enc writeTimestampWithGranularity:gran
                                  intoHeap:h
                                   atIndex:loc];
    }
    return (int32_t)di;
}

void bs_core_profiler_end_disp(bs_core_profiler_t *p, id<MTL4ComputeCommandEncoder> enc, int32_t di) {
    if (!p || !enc || !p->ts_disps ||
        __builtin_expect(di < 0 || (uint32_t)di >= p->ts_disp_cnt ||
                         (uint32_t)di >= BS_CORE_TS_MAX_DISPS || p->ts_recording != 1u, 1)) return;
    const bs_ts_disp_rec_t *dr = &p->ts_disps[di];
    MTL4TimestampGranularity gran = p->ts_precise_disps
                                        ? MTL4TimestampGranularityPrecise
                                        : MTL4TimestampGranularityRelaxed;
    uint32_t loc = 0u;
    id<MTL4CounterHeap> h = profiler_heap_for(p, dr->ts_end, &loc);
    if (h) {
        [enc writeTimestampWithGranularity:gran
                                  intoHeap:h
                                   atIndex:loc];
    }
}

static int disp_agg_comes_before(const bs_disp_agg_t *a, const bs_disp_agg_t *b) {
    if (a->ticks != b->ticks) return a->ticks > b->ticks;
    if (a->calls != b->calls) return a->calls > b->calls;
    if (a->pass_idx != b->pass_idx) return a->pass_idx < b->pass_idx;
    return a->pso_slot < b->pso_slot;
}

static void disp_agg_sift_down(bs_disp_agg_t *arr, size_t root, size_t n) {
    for (;;) {
        size_t left = root * 2u + 1u;
        if (left >= n) break;
        size_t best = left;
        size_t right = left + 1u;
        /* Max-heap under reverse order so heapsort yields ascending disp_agg_comes_before order. */
        if (right < n && disp_agg_comes_before(&arr[best], &arr[right])) {
            best = right;
        }
        if (!disp_agg_comes_before(&arr[root], &arr[best])) break;
        bs_disp_agg_t tmp = arr[root];
        arr[root] = arr[best];
        arr[best] = tmp;
        root = best;
    }
}

static void disp_agg_heapsort(bs_disp_agg_t *arr, size_t n) {
    if (n < 2u) return;
    for (size_t i = n / 2u; i > 0u; i--) {
        disp_agg_sift_down(arr, i - 1u, n);
    }
    for (size_t end = n - 1u; end > 0u; end--) {
        bs_disp_agg_t tmp = arr[0];
        arr[0]   = arr[end];
        arr[end] = tmp;
        disp_agg_sift_down(arr, 0u, end);
    }
}

typedef struct bs_ts_special_name {
    uint32_t tag;
    char     label[12];
} bs_ts_special_name_t;

static constexpr bs_ts_special_name_t kTsSpecialPsoNames[] = {
    { BS_CORE_TS_PSO_ICB_PLAIN, "icb_plain" },
    { BS_CORE_TS_PSO_ICB_DID,   "icb_did  " },
    { BS_CORE_TS_PSO_RT_BLAS,   "rt_blas  " },
    { BS_CORE_TS_PSO_RT_TLAS,   "rt_tlas  " },
    { BS_CORE_TS_PSO_RT_REFIT,  "rt_refit " },
    { BS_CORE_TS_PSO_RT_COPY,   "rt_copy  " },
    { BS_CORE_TS_PSO_BLIT,      "blit     " },
};

static void profiler_format_op_label(uint32_t pso_slot, uint16_t is_ind, char *buf, size_t cap) {
    for (size_t i = 0u; i < sizeof(kTsSpecialPsoNames) / sizeof(kTsSpecialPsoNames[0]); i++) {
        if (kTsSpecialPsoNames[i].tag == pso_slot) {
            snprintf(buf, cap, "%s", kTsSpecialPsoNames[i].label);
            return;
        }
    }
    snprintf(buf, cap, "pso=%-4u%s", pso_slot, is_ind ? "(I)" : "   ");
}

static void profiler_dump_precise_timeline(const bs_core_profiler_t *p,
                                           const MTL4TimestampHeapEntry *entries,
                                           uint32_t copied, uint64_t first_ts,
                                           uint64_t span_ticks, double ns_per_tick,
                                           bs_os_file_t *out) {
    if (!p->ts_precise_disps || p->ts_disp_cnt == 0u || !p->ts_disps) return;
    uint32_t n_disps = (p->ts_disp_cnt <= BS_CORE_TS_MAX_DISPS) ? p->ts_disp_cnt : BS_CORE_TS_MAX_DISPS;
    uint64_t disp_sum_ticks = 0ull;
    uint64_t prev_t1 = 0ull;
    uint32_t shown = 0u;
    for (uint32_t di = 0u; di < n_disps; di++) {
        const bs_ts_disp_rec_t *dr = &p->ts_disps[di];
        if (dr->ts_start >= copied || dr->ts_end >= copied) continue;
        uint64_t t0 = entries[dr->ts_start].timestamp;
        uint64_t t1 = entries[dr->ts_end].timestamp;
        uint64_t dt = (t1 >= t0) ? (t1 - t0) : 0ull;
        disp_sum_ticks += dt;
        if (shown < 128u) {
            char lbl[24];
            profiler_format_op_label(dr->pso_slot, dr->is_ind, lbl, sizeof(lbl));
            double s_us = (t0 >= first_ts) ? (((double)(t0 - first_ts) * ns_per_tick) / 1e3) : 0.0;
            double e_us = (t1 >= first_ts) ? (((double)(t1 - first_ts) * ns_per_tick) / 1e3) : 0.0;
            double d_us = ((double)dt * ns_per_tick) / 1e3;
            double g_us = 0.0;
            if (prev_t1 > 0ull && t0 > 0ull) {
                int64_t g_ticks = (t0 >= prev_t1) ? (int64_t)(t0 - prev_t1) : -(int64_t)(prev_t1 - t0);
                g_us = ((double)g_ticks * ns_per_tick) / 1e3;
            }
            (void)bs_os_file_printf(out,
                                    "  DISP_TIMELINE: #%02u %-11s [%7.1f..%7.1f] dur=%7.1fus gap=%+7.1fus\n",
                                    (unsigned)dr->pass_idx, lbl, s_us, e_us, d_us, g_us);
            shown++;
        }
        if (t1 > 0ull) prev_t1 = t1;
    }
    double sum_ms  = ((double)disp_sum_ticks * ns_per_tick) / 1e6;
    double span_ms = ((double)span_ticks * ns_per_tick) / 1e6;
    (void)bs_os_file_printf(out,
                            "  DISP_SUMMARY: ops=%u shown=%u sum=%.3fms pass_span=%.3fms unaccounted=%+.3fms\n",
                            n_disps, shown, sum_ms, span_ms, span_ms - sum_ms);
}

static void profiler_dump_top_dispatches(const bs_core_profiler_t *p,
                                         const MTL4TimestampHeapEntry *entries,
                                         uint32_t copied,
                                         double ns_per_tick,
                                         bs_os_file_t *out) {
    if (p->ts_disp_cnt == 0u || !p->ts_disps) return;
    size_t cap = 256u;
    size_t cnt = 0u;
    bs_disp_agg_t *aggs = (bs_disp_agg_t *)bs_mem_host_alloc(NULL, (uint64_t)cap * sizeof(bs_disp_agg_t), 16u);
    if (!aggs) return;

    uint32_t n_disps = (p->ts_disp_cnt <= BS_CORE_TS_MAX_DISPS) ? p->ts_disp_cnt : BS_CORE_TS_MAX_DISPS;
    for (uint32_t di = 0u; di < n_disps; di++) {
        const bs_ts_disp_rec_t *dr = &p->ts_disps[di];
        if (dr->ts_end >= copied || dr->ts_start >= copied) continue;
        uint64_t t0 = entries[dr->ts_start].timestamp;
        uint64_t t1 = entries[dr->ts_end].timestamp;
        uint64_t dt = (t1 >= t0) ? (t1 - t0) : 0ull;
        size_t found = cnt;
        for (size_t ai = 0u; ai < cnt; ai++) {
            if (aggs[ai].pass_idx == dr->pass_idx && aggs[ai].pso_slot == dr->pso_slot) {
                found = ai;
                break;
            }
        }
        if (found == cnt) {
            if (cnt >= cap) {
                size_t new_cap = cap * 2u;
                bs_disp_agg_t *grown = (bs_disp_agg_t *)bs_mem_host_realloc(
                    NULL, aggs, (uint64_t)new_cap * sizeof(bs_disp_agg_t), 16u);
                if (!grown) break;
                aggs = grown;
                cap  = new_cap;
            }
            bs_disp_agg_t item = {
                .pass_idx  = dr->pass_idx,
                .is_ind    = dr->is_ind,
                .pso_slot  = dr->pso_slot,
                .calls     = 1u,
                .ticks     = dt,
                .max_ticks = dt,
            };
            aggs[cnt++] = item;
        } else {
            aggs[found].calls++;
            aggs[found].ticks += dt;
            if (dt > aggs[found].max_ticks) aggs[found].max_ticks = dt;
        }
    }

    disp_agg_heapsort(aggs, cnt);
    size_t lim = (cnt < 64u) ? cnt : 64u;
    for (size_t a = 0u; a < lim; a++) {
        double tot_us = ((double)aggs[a].ticks * ns_per_tick) / 1e3;
        double max_us = ((double)aggs[a].max_ticks * ns_per_tick) / 1e3;
        char lbl[24];
        profiler_format_op_label(aggs[a].pso_slot, aggs[a].is_ind, lbl, sizeof(lbl));
        (void)bs_os_file_printf(out, "  TOP_DISPATCH: #%02u %-11s calls=%-3u gpu=%7.1fus max=%6.1fus\n",
                                (unsigned)aggs[a].pass_idx, lbl, aggs[a].calls, tot_us, max_us);
    }
    bs_mem_host_free(NULL, aggs);
}

static double profiler_ns_per_tick(id<MTLDevice> device, uint64_t *out_freq) {
    uint64_t freq = 0ull;
    if ([device respondsToSelector:@selector(queryTimestampFrequency)]) {
        freq = (uint64_t)[device queryTimestampFrequency];
    }
    if (out_freq) *out_freq = freq;
    if (freq > 0ull) return 1e9 / (double)freq;
    return bs_os_mach_ns_per_tick();
}

static uint32_t profiler_resolve_entries(const bs_core_profiler_t *p, MTL4TimestampHeapEntry *entries) {
    uint32_t copied = 0u;
    for (uint32_t pg = 0u; pg < p->ts_heap_pages && copied < p->ts_idx; pg++) {
        uint32_t rem = p->ts_idx - copied;
        uint32_t cnt = (rem > p->ts_heap_page_sz[pg]) ? p->ts_heap_page_sz[pg] : rem;
        NSData *data = [p->ts_heaps[pg] resolveCounterRange:NSMakeRange(0, cnt)];
        if (!data || data.length < cnt * sizeof(MTL4TimestampHeapEntry)) return 0u;
        (void)bs_mem_copy(NULL, &entries[copied],
                          (uint64_t)cnt * sizeof(MTL4TimestampHeapEntry),
                          data.bytes, (uint64_t)cnt * sizeof(MTL4TimestampHeapEntry));
        copied += cnt;
    }
    return copied;
}

static void profiler_emit_report(bs_core_profiler_t *p, const MTL4TimestampHeapEntry *entries,
                                 uint32_t copied, uint32_t was_async,
                                 const char *icb_str, uint64_t cpu_fb_total) {
    uint32_t n_recs = (p->ts_rec_count <= BS_CORE_PASS_TIMING_MAX) ? p->ts_rec_count : BS_CORE_PASS_TIMING_MAX;
    uint64_t freq = 0ull;
    double ns_per_tick = profiler_ns_per_tick(p->device, &freq);

    uint64_t total_ticks = 0ull, first_ts = 0ull, last_ts = 0ull;
    for (uint32_t i = 0u; i < n_recs; i++) {
        const bs_pass_timing_rec_t *r = &p->ts_recs[i];
        if (r->ts_start >= copied || r->ts_end >= copied) continue;
        uint64_t t0 = entries[r->ts_start].timestamp;
        uint64_t t1 = entries[r->ts_end].timestamp;
        if (t0 > 0ull && (first_ts == 0ull || t0 < first_ts)) first_ts = t0;
        if (t1 > last_ts) last_ts = t1;
        if (t1 >= t0) total_ticks += (t1 - t0);
    }
    uint64_t span_ticks  = (last_ts >= first_ts) ? (last_ts - first_ts) : total_ticks;
    uint64_t gap_ticks   = (span_ticks > total_ticks) ? (span_ticks - total_ticks) : 0ull;
    uint64_t denom_ticks = (span_ticks > 0ull) ? span_ticks : total_ticks;

    bs_os_file_t *out = NULL;
    if (p->ts_cap_path[0]) {
        if (!p->ts_out_fp) p->ts_out_fp = bs_os_file_open(p->ts_cap_path, BS_OS_FILE_APPEND);
        if (p->ts_out_fp) out = p->ts_out_fp;
    }

    uint64_t now_ns = bs_os_uptime_ns();
    if (p->ts_wall_start_ns == 0ull) p->ts_wall_start_ns = now_ns;
    double t_sec = (double)(now_ns - p->ts_wall_start_ns) / 1e9;
    double win_fps = 0.0, win_ms = 0.0;
    if (p->ts_wall_prev_ns > 0ull && now_ns > p->ts_wall_prev_ns && p->ts_done_frame > p->ts_frame_prev) {
        double dt_s = (double)(now_ns - p->ts_wall_prev_ns) / 1e9;
        double df   = (double)(p->ts_done_frame - p->ts_frame_prev);
        win_fps = df / dt_s;
        win_ms  = (dt_s * 1000.0) / df;
    }
    p->ts_wall_prev_ns = now_ns;
    p->ts_frame_prev   = p->ts_done_frame;
    uint64_t cpu_fb_delta = cpu_fb_total - p->ts_cpu_fb_prev;
    p->ts_cpu_fb_prev     = cpu_fb_total;

    (void)bs_os_file_printf(out,
            "=== MTLF_CORE_PASS_TIMING frame=%llu t=%.2fs win_fps=%.1f win_ms=%.3f recs=%u "
            "sum=%.3fms span=%.3fms gap=%.3fms disp_mode=%s%s%s cpu_fb=%llu (freq=%lluHz) ===\n",
            (unsigned long long)p->ts_done_frame, t_sec, win_fps, win_ms, p->ts_rec_count,
            ((double)total_ticks * ns_per_tick) / 1e6,
            ((double)span_ticks  * ns_per_tick) / 1e6,
            ((double)gap_ticks   * ns_per_tick) / 1e6,
            p->ts_precise_disps ? "precise" : "relaxed",
            was_async ? " q=async_comp" : "",
            icb_str ? icb_str : "",
            (unsigned long long)cpu_fb_delta, (unsigned long long)freq);

    static const char *const kKindName[BS_CORE_PROF_KIND_COUNT] = {
        "REND", "BLIT", "COMP", "RT", "ML", "FX"
    };
    static const char *const kL[3] = { "DC", "LD", "CL" };
    static const char *const kS[3] = { "DC", "ST", "RS" };
    for (uint32_t i = 0u; i < n_recs; i++) {
        const bs_pass_timing_rec_t *r = &p->ts_recs[i];
        if (r->ts_start >= copied || r->ts_end >= copied) continue;
        uint64_t t0 = entries[r->ts_start].timestamp;
        uint64_t t1 = entries[r->ts_end].timestamp;
        uint64_t dt = (t1 >= t0) ? (t1 - t0) : 0ull;
        double us = ((double)dt * ns_per_tick) / 1e3;
        double pct = denom_ticks ? (100.0 * (double)dt / (double)denom_ticks) : 0.0;
        uint32_t cl = r->load_store & 3u;
        uint32_t cs = (r->load_store >> 4) & 3u;
        uint32_t dl = (r->load_store >> 8) & 3u;
        uint32_t ds = (r->load_store >> 12) & 3u;
        uint32_t br = (r->load_store >> 16) & 3u;
        double s_us = (t0 >= first_ts) ? (((double)(t0 - first_ts) * ns_per_tick) / 1e3) : 0.0;
        double e_us = (t1 >= first_ts) ? (((double)(t1 - first_ts) * ns_per_tick) / 1e3) : 0.0;
        (void)bs_os_file_printf(out, "  #%02u %-4s c=%u/%u/%u d=%u %ux%u draws=%-3u c=%s/%s d=%s/%s bar=%u [%6.1f..%6.1f] gpu=%7.1fus (%4.1f%%)\n",
                i + 1u, kKindName[r->kind < BS_CORE_PROF_KIND_COUNT ? r->kind : 0u],
                r->c0_slot, r->c1_slot, r->c2_slot, r->d_slot,
                r->w, r->h, r->draws,
                kL[cl < 3u ? cl : 0u], kS[cs < 3u ? cs : 0u],
                kL[dl < 3u ? dl : 0u], kS[ds < 3u ? ds : 0u],
                br, s_us, e_us, us, pct);
    }
    if (p->ts_recs_dropped > 0u || p->ts_disps_dropped > 0u) {
        (void)bs_os_file_printf(out, "  OVERFLOW: recs_dropped=%u disps_dropped=%u (cap=%u/%u)\n",
                p->ts_recs_dropped, p->ts_disps_dropped,
                BS_CORE_PASS_TIMING_MAX, BS_CORE_TS_MAX_DISPS);
    }
    profiler_dump_top_dispatches(p, entries, copied, ns_per_tick, out);
    profiler_dump_precise_timeline(p, entries, copied, first_ts, span_ticks, ns_per_tick, out);
    bs_os_file_flush(out);
}

void bs_core_profiler_dump_if_ready(bs_core_profiler_t *p, uint64_t done_n, int force,
                                    const char *icb_str, uint64_t cpu_fb_total) {
    if (!p || p->ts_recording != 2u || p->ts_heap_pages == 0u) return;
    if (p->ts_is_async && p->ts_async_ev) {
        if (!force && p->ts_async_ev.signaledValue < p->ts_async_val) return;
        if (force) profiler_wait_async_event(p);
    } else if (!force && done_n < p->ts_done_frame) {
        return;
    }
    uint32_t was_async = p->ts_is_async;
    p->ts_is_async = 0u;
    if (p->ts_stride > 0ull && !force) {
        p->ts_target_frame = p->ts_done_frame + p->ts_stride;
        p->ts_recording    = 0u;
    } else {
        p->ts_recording    = 3u;
    }
    if (p->ts_idx == 0u || p->ts_rec_count == 0u) return;

    @autoreleasepool {
        MTL4TimestampHeapEntry *entries = (MTL4TimestampHeapEntry *)bs_mem_host_alloc(
            NULL, (uint64_t)p->ts_idx * sizeof(MTL4TimestampHeapEntry), 16u);
        if (!entries) return;
        uint32_t copied = profiler_resolve_entries(p, entries);
        if (copied > 0u) {
            profiler_emit_report(p, entries, copied, was_async, icb_str, cpu_fb_total);
        }
        bs_mem_host_free(NULL, entries);
    }
}
