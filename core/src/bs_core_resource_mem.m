/*
 * Blacksmith/core/src/bs_core_resource_mem.m
 * Core Lane 2 (core_resource, Layer 2.1e): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Single Metal owner of:
 *   - Per-encoder staging ring lanes (3 x 8 MiB persistent MTLBuffer + FNV-1a inline dedup
 *     cache + overflow deferred retirement + readback buffer pool)
 *   - Shared UMA no-copy MTLBuffer wrapping & residency management
 *   - Internal Core Metal buffer allocation & telemetry (ICB, DrawID, snapshot readback)
 *   - Metal GPU working-set budget & allocated-size queries
 */
#include "bs_core_resource_internal.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_mem_ops.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>

#define CORE_MEM_MAX_IN_FLIGHT   3u
#define CORE_MEM_LANE_SLICE_SIZE (8u * 1024u * 1024u)
#define CORE_MEM_OVF_MIN_CHUNK   (2u * 1024u * 1024u)
#define CORE_MEM_INLINE_CACHE_SZ 1024u
#define CORE_MEM_RB_MIN_BYTES    (256u * 1024u)

struct core_res_inline_ent {
    uint64_t hash;
    uint32_t rel_off;
    uint16_t len;
    uint16_t gen;
};

struct core_res_buf_vec {
    id<MTLBuffer> *items;
    uint32_t       count;
    uint32_t       cap;
};

struct core_res_mem {
    bs_lock_t                uma_lock;
    uint32_t                 uma_seq;
    const uint8_t           *uma_pool_base;
    uint32_t                 uma_pool_bytes;
    id<MTLBuffer>            uma_nocopy_buf;
    uintptr_t                uma_nocopy_ptr;
    uint64_t                 uma_gpu_base;
    const void              *uma_nocopy_res;
    uint8_t                  uma_nocopy_ineligible;
    bs_lock_t                lanes_lock;
    core_res_staging_lane_t *lanes_head;
    core_res_staging_stats_t retired_stats;
    core_res_mem_telemetry_t telemetry;
};

struct mem_uma_snap {
    const uint8_t *base;
    uint32_t       bytes;
    id<MTLBuffer>  buf;
    uint64_t       gpu_base;
    const void    *res_tok;
};

struct core_res_staging_lane {
    bs_core_res_t             *res;
    core_res_staging_lane_t   *next_lane;
    core_res_staging_lane_t   *prev_lane;
    id<MTLBuffer>              ring_buf;
    uint8_t                   *ring_cpu_base;
    uint64_t                   ring_gpu_base;
    uint32_t                   slice_bytes;
    uint32_t                   slice_off[CORE_MEM_MAX_IN_FLIGHT];
    uint16_t                   inline_gen[CORE_MEM_MAX_IN_FLIGHT];
    struct core_res_inline_ent inline_cache[CORE_MEM_MAX_IN_FLIGHT][CORE_MEM_INLINE_CACHE_SZ];
    struct core_res_buf_vec    slice_overflows[CORE_MEM_MAX_IN_FLIGHT];
    struct core_res_buf_vec    uma_pins[CORE_MEM_MAX_IN_FLIGHT];
    id<MTLBuffer>              uma_dst_pin;
    id<MTLBuffer>              ovf_cur_buf[CORE_MEM_MAX_IN_FLIGHT];
    uint8_t                   *ovf_cur_cpu[CORE_MEM_MAX_IN_FLIGHT];
    uint64_t                   ovf_cur_gpu[CORE_MEM_MAX_IN_FLIGHT];
    uint32_t                   ovf_cur_off[CORE_MEM_MAX_IN_FLIGHT];
    uint32_t                   ovf_cur_cap[CORE_MEM_MAX_IN_FLIGHT];
    id<MTLBuffer>              rb_buf;
    core_res_staging_stats_t   stats;
};

static inline void mem_stat_inc(uint64_t *field) {
    __atomic_store_n(field, (*field) + 1ull, __ATOMIC_RELAXED);
}

static uint32_t mem_uma_seq_begin_locked(core_res_mem_t *m) {
    uint32_t s = __atomic_load_n(&m->uma_seq, __ATOMIC_RELAXED);
    __atomic_store_n(&m->uma_seq, s + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return s;
}

static void mem_uma_seq_end_locked(core_res_mem_t *m, uint32_t s0) {
    __atomic_store_n(&m->uma_seq, s0 + 2u, __ATOMIC_RELEASE);
}

static void mem_uma_snap_read(const core_res_mem_t *m, struct mem_uma_snap *out) {
    for (;;) {
        uint32_t s0 = __atomic_load_n(&m->uma_seq, __ATOMIC_ACQUIRE);
        if (__builtin_expect((s0 & 1u) != 0u, 0)) continue;
        const uint8_t *base    = __atomic_load_n(&m->uma_pool_base, __ATOMIC_RELAXED);
        uint32_t       bytes   = __atomic_load_n(&m->uma_pool_bytes, __ATOMIC_RELAXED);
        uintptr_t      buf_raw = __atomic_load_n(&m->uma_nocopy_ptr, __ATOMIC_RELAXED);
        uint64_t       gbase   = __atomic_load_n(&m->uma_gpu_base, __ATOMIC_RELAXED);
        const void    *rtok    = __atomic_load_n(&m->uma_nocopy_res, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s1 = __atomic_load_n(&m->uma_seq, __ATOMIC_RELAXED);
        if (__builtin_expect(s0 == s1, 1)) {
            out->base     = base;
            out->bytes    = bytes;
            out->buf      = (id<MTLBuffer>)(void *)buf_raw;
            out->gpu_base = gbase;
            out->res_tok  = rtok;
            return;
        }
    }
}

static void mem_atomic_sub_sat(uint64_t *counter, uint64_t delta) {
    if (!counter || delta == 0ull) return;
    uint64_t cur = __atomic_load_n(counter, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(counter, &cur, (cur > delta) ? (cur - delta) : 0ull,
                                        1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static int mem_align_up32_checked(uint32_t v, uint32_t align, uint32_t *out) {
    uint64_t a = (align <= 1u) ? 1ull : (uint64_t)align;
    uint64_t r = 0ull;
    if ((a & (a - 1ull)) == 0ull) {
        r = ((uint64_t)v + (a - 1ull)) & ~(a - 1ull);
    } else {
        uint64_t rem = (uint64_t)v % a;
        r = rem ? ((uint64_t)v + (a - rem)) : (uint64_t)v;
    }
    if (r > (uint64_t)UINT32_MAX) return 0;
    *out = (uint32_t)r;
    return 1;
}

static int buf_vec_push(struct core_res_buf_vec *v, id<MTLBuffer> buf) {
    if (v->count == v->cap) {
        uint32_t ncap = v->cap ? (v->cap * 2u) : 8u;
        id<MTLBuffer> *ni = (id<MTLBuffer> *)bs_mem_host_realloc(
            NULL, v->items, (uint64_t)ncap * sizeof(*ni), 16u);
        if (!ni) return 0;
        v->items = ni;
        v->cap   = ncap;
    }
    v->items[v->count++] = buf; /* adopts caller's +1 */
    return 1;
}

/* ============================================================================
 * Lifecycle, Budget, Telemetry & UMA No-Copy Ownership
 * ============================================================================ */

core_res_mem_t *core_res_mem_create(void) {
    core_res_mem_t *m = (core_res_mem_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*m));
    if (!m) return NULL;
    m->uma_lock   = (bs_lock_t)BS_LOCK_INIT;
    m->lanes_lock = (bs_lock_t)BS_LOCK_INIT;
    return m;
}

void core_res_mem_destroy(bs_core_res_t *res, core_res_mem_t *m) {
    if (!m) return;
    @autoreleasepool {
        bs_lock_lock(&m->uma_lock);
        uint32_t s0 = mem_uma_seq_begin_locked(m);
        id<MTLBuffer> buf = m->uma_nocopy_buf;
        m->uma_nocopy_buf = nil;
        __atomic_store_n(&m->uma_nocopy_ptr, (uintptr_t)0, __ATOMIC_RELAXED);
        __atomic_store_n(&m->uma_gpu_base, 0ull, __ATOMIC_RELAXED);
        __atomic_store_n(&m->uma_nocopy_res, (const void *)NULL, __ATOMIC_RELAXED);
        __atomic_store_n(&m->uma_pool_base, (const uint8_t *)NULL, __ATOMIC_RELAXED);
        __atomic_store_n(&m->uma_pool_bytes, 0u, __ATOMIC_RELAXED);
        m->uma_nocopy_ineligible = 0u;
        mem_uma_seq_end_locked(m, s0);
        bs_lock_unlock(&m->uma_lock);
        if (buf) {
            if (res) core_resource_remove_residency(res, buf);
            [buf release];
        }
    }
    bs_mem_host_free(NULL, m);
}

void core_res_mem_vt_budget_usage(const bs_core_res_t *res,
                                  uint64_t *out_budget, uint64_t *out_usage) {
    uint64_t budget = 0ull, usage = 0ull;
    id<MTLDevice> dev = core_res_device(res);
    if (dev) {
        budget = (uint64_t)[dev recommendedMaxWorkingSetSize];
        usage  = (uint64_t)[dev currentAllocatedSize];
    }
    if (out_budget) *out_budget = budget;
    if (out_usage)  *out_usage  = usage;
}

void core_resource_mem_get_telemetry(const bs_core_res_t *res, core_res_mem_telemetry_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    core_res_mem_t *m = core_res_mem_sub(res);
    if (!m) return;
    out->internal_bufs_created = __atomic_load_n(&m->telemetry.internal_bufs_created, __ATOMIC_RELAXED);
    out->internal_buf_bytes    = __atomic_load_n(&m->telemetry.internal_buf_bytes, __ATOMIC_RELAXED);

    bs_lock_lock(&m->lanes_lock);
    uint64_t inl = m->retired_stats.inline_cache_hits;
    uint64_t ovf = m->retired_stats.ring_overflows;
    uint64_t unb = m->retired_stats.uma_nocopy_blits;
    uint64_t usb = m->retired_stats.uma_stage_blits;
    uint64_t unr = m->retired_stats.uma_nocopy_rbs;
    for (const core_res_staging_lane_t *l = m->lanes_head; l; l = l->next_lane) {
        inl += __atomic_load_n(&l->stats.inline_cache_hits, __ATOMIC_RELAXED);
        ovf += __atomic_load_n(&l->stats.ring_overflows, __ATOMIC_RELAXED);
        unb += __atomic_load_n(&l->stats.uma_nocopy_blits, __ATOMIC_RELAXED);
        usb += __atomic_load_n(&l->stats.uma_stage_blits, __ATOMIC_RELAXED);
        unr += __atomic_load_n(&l->stats.uma_nocopy_rbs, __ATOMIC_RELAXED);
    }
    bs_lock_unlock(&m->lanes_lock);

    out->lane_inline_cache_hits = inl;
    out->lane_ring_overflows    = ovf;
    out->lane_uma_nocopy_blits  = unb;
    out->lane_uma_stage_blits   = usb;
    out->lane_uma_nocopy_rbs    = unr;
}

void core_res_mem_vt_set_uma_pool(bs_core_res_t *res, const uint8_t *base, uint32_t byte_len) {
    core_res_mem_t *m = core_res_mem_sub(res);
    if (!m) return;
    id<MTLBuffer> old_buf = nil;
    bs_lock_lock(&m->uma_lock);
    if (m->uma_pool_base != base || m->uma_pool_bytes != byte_len) {
        uint32_t s0 = mem_uma_seq_begin_locked(m);
        old_buf = m->uma_nocopy_buf;
        m->uma_nocopy_buf = nil;
        __atomic_store_n(&m->uma_nocopy_ptr, (uintptr_t)0, __ATOMIC_RELAXED);
        __atomic_store_n(&m->uma_gpu_base, 0ull, __ATOMIC_RELAXED);
        __atomic_store_n(&m->uma_nocopy_res, (const void *)NULL, __ATOMIC_RELAXED);
        __atomic_store_n(&m->uma_pool_base, base, __ATOMIC_RELAXED);
        __atomic_store_n(&m->uma_pool_bytes, byte_len, __ATOMIC_RELAXED);
        m->uma_nocopy_ineligible = 0u;
        mem_uma_seq_end_locked(m, s0);
    }
    bs_lock_unlock(&m->uma_lock);
    if (old_buf) {
        bs_core_sync_t *sync = core_res_sync(res);
        const bs_core_sync_contract_v1_t *svt = bs_core_sync_get_contract_v1();
        uint64_t sub_n  = sync ? svt->submitted_serial(sync) : 0ull;
        uint64_t done_n = sync ? svt->done_serial(sync) : 0ull;
        if (sub_n > done_n) {
            core_resource_note_live_obj(res);
            core_resource_retire_obj(res, old_buf, BS_CORE_SLOT_BUFFER, 0u, 0u, sub_n);
        } else {
            core_resource_remove_residency(res, old_buf);
        }
        [old_buf release];
    }
}

void core_resource_mem_clear_uma_if_eq(bs_core_res_t *res, const uint8_t *base) {
    core_res_mem_t *m = core_res_mem_sub(res);
    if (!m || !base) return;
    struct mem_uma_snap snap;
    mem_uma_snap_read(m, &snap);
    if (snap.base == base) core_res_mem_vt_set_uma_pool(res, NULL, 0u);
}

const void *core_res_mem_vt_get_uma_pool(const bs_core_res_t *res, uint32_t *out_bytes) {
    if (out_bytes) *out_bytes = 0u;
    const core_res_mem_t *m = core_res_mem_sub(res);
    if (!m) return NULL;
    struct mem_uma_snap snap;
    mem_uma_snap_read(m, &snap);
    if (!snap.base || snap.bytes == 0u) return NULL;
    if (out_bytes) *out_bytes = snap.bytes;
    return snap.base;
}

const void *core_res_mem_vt_uma_ptr(const bs_core_res_t *res, uint32_t offset, uint32_t length) {
    const core_res_mem_t *m = core_res_mem_sub(res);
    if (!m || length == 0u) return NULL;
    struct mem_uma_snap snap;
    mem_uma_snap_read(m, &snap);
    if (snap.base && (uint64_t)offset + (uint64_t)length <= (uint64_t)snap.bytes) {
        return snap.base + offset;
    }
    return NULL;
}

static id<MTLBuffer> NS_RETURNS_RETAINED mem_copy_uma_nocopy(bs_core_res_t *res,
                                                             const uint8_t **out_base,
                                                             uint32_t *out_bytes,
                                                             uint64_t *out_gpu_base) {
    *out_base     = NULL;
    *out_bytes    = 0u;
    *out_gpu_base = 0ull;
    core_res_mem_t *m = core_res_mem_sub(res);
    id<MTLDevice> dev = core_res_device(res);
    if (!m || !dev) return nil;
    const void *cur_res = core_resource_residency_token(res);

    bs_lock_lock(&m->uma_lock);
    const uint8_t *base = m->uma_pool_base;
    uint32_t byte_len   = m->uma_pool_bytes;
    if (!base || byte_len == 0u) {
        bs_lock_unlock(&m->uma_lock);
        return nil;
    }
    *out_base  = base;
    *out_bytes = byte_len;
    if (!m->uma_nocopy_buf && !m->uma_nocopy_ineligible) {
        uintptr_t addr = (uintptr_t)base;
        if ((addr & 0x3FFFu) == 0u && (byte_len & 0x3FFFu) == 0u) {
            id<MTLBuffer> nb = [dev newBufferWithBytesNoCopy:(void *)base
                                                      length:byte_len
                                                     options:MTLResourceStorageModeShared
                                                 deallocator:nil];
            if (nb) {
                if (cur_res) core_resource_add_residency(res, nb);
                uint32_t s0 = mem_uma_seq_begin_locked(m);
                m->uma_nocopy_buf = nb;
                __atomic_store_n(&m->uma_nocopy_ptr, (uintptr_t)(void *)nb, __ATOMIC_RELAXED);
                __atomic_store_n(&m->uma_gpu_base, (uint64_t)nb.gpuAddress, __ATOMIC_RELAXED);
                __atomic_store_n(&m->uma_nocopy_res, cur_res, __ATOMIC_RELAXED);
                mem_uma_seq_end_locked(m, s0);
            } else {
                m->uma_nocopy_ineligible = 1u;
            }
        } else {
            m->uma_nocopy_ineligible = 1u;
        }
    }
    id<MTLBuffer> buf = m->uma_nocopy_buf;
    if (buf && cur_res && m->uma_nocopy_res != cur_res) {
        core_resource_add_residency(res, buf);
        uint32_t s0 = mem_uma_seq_begin_locked(m);
        __atomic_store_n(&m->uma_nocopy_res, cur_res, __ATOMIC_RELAXED);
        mem_uma_seq_end_locked(m, s0);
    }
    id<MTLBuffer> ret = buf ? [buf retain] : nil;
    *out_gpu_base     = ret ? m->uma_gpu_base : 0ull;
    bs_lock_unlock(&m->uma_lock);
    return ret;
}

/* ============================================================================
 * Internal Core Metal Buffer Allocator (ICB, DrawID, Staging, Readback)
 * ============================================================================ */

id<MTLBuffer> NS_RETURNS_RETAINED core_resource_mem_alloc_mtl_buf(bs_core_res_t *res,
                                                                  uint64_t bytes,
                                                                  MTLResourceOptions opts,
                                                                  int add_residency) {
    core_res_mem_t *m = core_res_mem_sub(res);
    id<MTLDevice> dev = core_res_device(res);
    if (!m || !dev || bytes == 0ull) return nil;
    id<MTLBuffer> buf = [dev newBufferWithLength:(NSUInteger)bytes options:opts];
    if (!buf) return nil;
    if (add_residency) core_resource_add_residency(res, buf);
    __atomic_fetch_add(&m->telemetry.internal_bufs_created, 1ull, __ATOMIC_RELAXED);
    __atomic_fetch_add(&m->telemetry.internal_buf_bytes, (uint64_t)buf.length, __ATOMIC_RELAXED);
    return buf;
}

void core_resource_mem_free_mtl_buf(bs_core_res_t *res, id<MTLBuffer> buf, int remove_residency) {
    core_res_mem_t *m = core_res_mem_sub(res);
    if (!m || !buf) return;
    mem_atomic_sub_sat(&m->telemetry.internal_buf_bytes, (uint64_t)buf.length);
    if (remove_residency) core_resource_remove_residency(res, buf);
}

/* ============================================================================
 * Per-Encoder Staging Ring Lane (3 x 8 MiB + Inline Dedup + Overflow + Readback)
 * ============================================================================ */

static void lane_slice_fill(core_res_staging_slice_t *out, id<MTLBuffer> buf, uint8_t *cpu,
                            uint64_t gpu, uint32_t off, uint8_t is_uma, uint8_t is_ovf) {
    out->buf           = buf;
    out->cpu_ptr       = cpu;
    out->gpu_addr      = gpu;
    out->offset        = off;
    out->is_uma_nocopy = is_uma;
    out->is_overflow   = is_ovf;
}

core_res_staging_lane_t *core_resource_mem_lane_create(bs_core_res_t *res) {
    if (!res || !core_res_device(res)) return NULL;
    core_res_staging_lane_t *lane = (core_res_staging_lane_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*lane));
    if (!lane) return NULL;
    for (uint32_t s = 0u; s < CORE_MEM_MAX_IN_FLIGHT; s++) lane->inline_gen[s] = 1u;
    lane->res         = res;
    lane->slice_bytes = CORE_MEM_LANE_SLICE_SIZE;

    @autoreleasepool {
        uint64_t total_bytes = (uint64_t)CORE_MEM_MAX_IN_FLIGHT * (uint64_t)lane->slice_bytes;
        lane->ring_buf = core_resource_mem_alloc_mtl_buf(res, total_bytes, MTLResourceStorageModeShared, 1);
        if (!lane->ring_buf) {
            bs_mem_host_free(NULL, lane);
            return NULL;
        }
        lane->ring_cpu_base = (uint8_t *)core_resource_buf_contents(lane->ring_buf);
        lane->ring_gpu_base = (uint64_t)lane->ring_buf.gpuAddress;
    }
    core_res_mem_t *m = core_res_mem_sub(res);
    if (m) {
        bs_lock_lock(&m->lanes_lock);
        lane->next_lane = m->lanes_head;
        if (m->lanes_head) m->lanes_head->prev_lane = lane;
        m->lanes_head = lane;
        bs_lock_unlock(&m->lanes_lock);
    }
    return lane;
}

static void lane_release_overflows(core_res_staging_lane_t *lane, uint32_t slice_idx,
                                   int defer_if_inflight) {
    if (!lane || slice_idx >= CORE_MEM_MAX_IN_FLIGHT) return;
    lane->ovf_cur_buf[slice_idx] = nil;
    lane->ovf_cur_cpu[slice_idx] = NULL;
    lane->ovf_cur_gpu[slice_idx] = 0ull;
    lane->ovf_cur_off[slice_idx] = 0u;
    lane->ovf_cur_cap[slice_idx] = 0u;
    struct core_res_buf_vec *ovfs = &lane->slice_overflows[slice_idx];
    if (ovfs->count == 0u) return;
    bs_core_res_t *res   = lane->res;
    bs_core_sync_t *sync = core_res_sync(res);
    const bs_core_sync_contract_v1_t *svt = bs_core_sync_get_contract_v1();
    uint64_t sub_n  = (defer_if_inflight && sync) ? svt->submitted_serial(sync) : 0ull;
    uint64_t done_n = (defer_if_inflight && sync) ? svt->done_serial(sync) : 0ull;
    int inflight    = (defer_if_inflight && res && sub_n > done_n) ? 1 : 0;
    for (uint32_t i = 0u; i < ovfs->count; i++) {
        id<MTLBuffer> ov = ovfs->items[i];
        if (!ov) continue;
        if (inflight) {
            core_resource_mem_free_mtl_buf(res, ov, 0);
            core_resource_note_live_obj(res);
            core_resource_retire_obj(res, ov, BS_CORE_SLOT_BUFFER, 0u, 0u, sub_n);
        } else {
            core_resource_mem_free_mtl_buf(res, ov, 1);
        }
        [ov release];
    }
    ovfs->count = 0u;
}

static void lane_retire_or_drop_uma(bs_core_res_t *res, id<MTLBuffer> buf,
                                    int defer_if_inflight, int plus_one_serial) {
    if (!res || !buf) return;
    bs_core_sync_t *sync = core_res_sync(res);
    const bs_core_sync_contract_v1_t *svt = bs_core_sync_get_contract_v1();
    uint64_t sub_n  = (defer_if_inflight && sync) ? svt->submitted_serial(sync) : 0ull;
    uint64_t done_n = (defer_if_inflight && sync) ? svt->done_serial(sync) : 0ull;
    if (defer_if_inflight && (plus_one_serial || sub_n > done_n)) {
        uint64_t rser = plus_one_serial ? (sub_n + 1ull) : sub_n;
        core_resource_note_live_obj(res);
        core_resource_retire_obj(res, buf, BS_CORE_SLOT_BUFFER, 0u, 0u, rser);
    } else {
        core_resource_remove_residency(res, buf);
    }
    [buf release];
}

static void lane_release_uma_pins(core_res_staging_lane_t *lane, uint32_t slice_idx,
                                  int defer_if_inflight) {
    if (!lane || slice_idx >= CORE_MEM_MAX_IN_FLIGHT) return;
    struct core_res_buf_vec *pins = &lane->uma_pins[slice_idx];
    for (uint32_t i = 0u; i < pins->count; i++) {
        lane_retire_or_drop_uma(lane->res, pins->items[i], defer_if_inflight, 0);
    }
    pins->count = 0u;
}

static int lane_pin_uma_slice(core_res_staging_lane_t *lane, uint32_t slice_idx, id<MTLBuffer> buf) {
    struct core_res_buf_vec *pins = &lane->uma_pins[slice_idx];
    if (pins->count > 0u && pins->items[pins->count - 1u] == buf) return 1;
    id<MTLBuffer> held = [buf retain];
    core_resource_add_residency(lane->res, held);
    if (!buf_vec_push(pins, held)) {
        core_resource_remove_residency(lane->res, held);
        [held release];
        return 0;
    }
    return 1;
}

static void lane_pin_uma_dst(core_res_staging_lane_t *lane, id<MTLBuffer> buf) {
    if (lane->uma_dst_pin == buf) return;
    id<MTLBuffer> old = lane->uma_dst_pin;
    core_resource_add_residency(lane->res, buf);
    lane->uma_dst_pin = [buf retain];
    if (old) lane_retire_or_drop_uma(lane->res, old, 1, 1);
}

void core_resource_mem_lane_destroy(core_res_staging_lane_t *lane) {
    if (!lane) return;
    core_res_mem_t *m = core_res_mem_sub(lane->res);
    if (m) {
        bs_lock_lock(&m->lanes_lock);
        if (lane->prev_lane) lane->prev_lane->next_lane = lane->next_lane;
        else if (m->lanes_head == lane) m->lanes_head = lane->next_lane;
        if (lane->next_lane) lane->next_lane->prev_lane = lane->prev_lane;
        lane->prev_lane = NULL;
        lane->next_lane = NULL;
        m->retired_stats.ring_allocs       += lane->stats.ring_allocs;
        m->retired_stats.ring_overflows    += lane->stats.ring_overflows;
        m->retired_stats.inline_cache_hits += lane->stats.inline_cache_hits;
        m->retired_stats.uma_nocopy_blits  += lane->stats.uma_nocopy_blits;
        m->retired_stats.uma_stage_blits   += lane->stats.uma_stage_blits;
        m->retired_stats.uma_nocopy_rbs    += lane->stats.uma_nocopy_rbs;
        bs_lock_unlock(&m->lanes_lock);
    }
    @autoreleasepool {
        for (uint32_t s = 0u; s < CORE_MEM_MAX_IN_FLIGHT; s++) {
            lane_release_overflows(lane, s, 1);
            bs_mem_host_free(NULL, lane->slice_overflows[s].items);
            lane->slice_overflows[s].items = NULL;
            lane->slice_overflows[s].cap   = 0u;
            lane_release_uma_pins(lane, s, 1);
            bs_mem_host_free(NULL, lane->uma_pins[s].items);
            lane->uma_pins[s].items = NULL;
            lane->uma_pins[s].cap   = 0u;
        }
        if (lane->uma_dst_pin) {
            lane_retire_or_drop_uma(lane->res, lane->uma_dst_pin, 1, 0);
            lane->uma_dst_pin = nil;
        }
        if (lane->rb_buf) {
            core_resource_mem_free_mtl_buf(lane->res, lane->rb_buf, 1);
            [lane->rb_buf release];
            lane->rb_buf = nil;
        }
        if (lane->ring_buf) {
            core_resource_mem_free_mtl_buf(lane->res, lane->ring_buf, 1);
            [lane->ring_buf release];
            lane->ring_buf = nil;
        }
        lane->ring_cpu_base = NULL;
        lane->ring_gpu_base = 0ull;
    }
    bs_mem_host_free(NULL, lane);
}

void core_resource_mem_lane_reset_slice(core_res_staging_lane_t *lane, uint32_t slice_idx) {
    if (!lane || slice_idx >= CORE_MEM_MAX_IN_FLIGHT) return;
    lane_release_overflows(lane, slice_idx, 0);
    lane_release_uma_pins(lane, slice_idx, 0);
    lane->slice_off[slice_idx] = 0u;
    if (++lane->inline_gen[slice_idx] == 0u) {
        (void)bs_mem_zero(NULL, lane->inline_cache[slice_idx], sizeof(lane->inline_cache[slice_idx]));
        lane->inline_gen[slice_idx] = 1u;
    }
}

int core_resource_mem_lane_alloc(core_res_staging_lane_t *lane, uint32_t slice_idx,
                                 uint32_t bytes, uint32_t align,
                                 core_res_staging_slice_t *out) {
    if (!lane || !out || slice_idx >= CORE_MEM_MAX_IN_FLIGHT || bytes == 0u) return 0;
    if (!lane->res || !lane->ring_buf) return 0;

    uint32_t eff_align = (align > 0u) ? align : 16u;
    uint32_t rel = 0u;
    if (mem_align_up32_checked(lane->slice_off[slice_idx], eff_align, &rel) &&
        __builtin_expect((uint64_t)rel + (uint64_t)bytes <= (uint64_t)lane->slice_bytes, 1)) {
        uint32_t abs_off = slice_idx * lane->slice_bytes + rel;
        lane->slice_off[slice_idx] = rel + bytes;
        mem_stat_inc(&lane->stats.ring_allocs);
        lane_slice_fill(out, lane->ring_buf, lane->ring_cpu_base + abs_off,
                        lane->ring_gpu_base + (uint64_t)abs_off, abs_off, 0u, 0u);
        return 1;
    }

    if (lane->ovf_cur_buf[slice_idx]) {
        uint32_t orel = 0u;
        if (mem_align_up32_checked(lane->ovf_cur_off[slice_idx], eff_align, &orel) &&
            (uint64_t)orel + (uint64_t)bytes <= (uint64_t)lane->ovf_cur_cap[slice_idx]) {
            lane->ovf_cur_off[slice_idx] = orel + bytes;
            mem_stat_inc(&lane->stats.ring_overflows);
            lane_slice_fill(out, lane->ovf_cur_buf[slice_idx],
                            lane->ovf_cur_cpu[slice_idx] + orel,
                            lane->ovf_cur_gpu[slice_idx] + (uint64_t)orel, orel, 0u, 1u);
            return 1;
        }
    }

    uint32_t alloc_sz = 0u;
    if (!mem_align_up32_checked(bytes, 16u, &alloc_sz)) return 0;
    uint32_t chunk_sz = (alloc_sz < CORE_MEM_OVF_MIN_CHUNK) ? CORE_MEM_OVF_MIN_CHUNK : alloc_sz;
    id<MTLBuffer> ov = core_resource_mem_alloc_mtl_buf(lane->res, (uint64_t)chunk_sz,
                                                       MTLResourceStorageModeShared, 1);
    if (!ov) return 0;
    if (!buf_vec_push(&lane->slice_overflows[slice_idx], ov)) {
        core_resource_mem_free_mtl_buf(lane->res, ov, 1);
        [ov release];
        return 0;
    }
    uint8_t *ocpu = (uint8_t *)core_resource_buf_contents(ov);
    uint64_t ogpu = (uint64_t)ov.gpuAddress;
    lane->ovf_cur_buf[slice_idx] = ov;
    lane->ovf_cur_cpu[slice_idx] = ocpu;
    lane->ovf_cur_gpu[slice_idx] = ogpu;
    lane->ovf_cur_off[slice_idx] = bytes;
    lane->ovf_cur_cap[slice_idx] = chunk_sz;
    mem_stat_inc(&lane->stats.ring_overflows);
    lane_slice_fill(out, ov, ocpu, ogpu, 0u, 0u, 1u);
    return 1;
}

int core_resource_mem_lane_alloc_inline(core_res_staging_lane_t *lane, uint32_t slice_idx,
                                        const void *data, uint32_t bytes,
                                        core_res_staging_slice_t *out) {
    if (!lane || !data || !out || slice_idx >= CORE_MEM_MAX_IN_FLIGHT || bytes == 0u) return 0;
    const uint8_t *payload = (const uint8_t *)data;
    uint32_t slice_base    = slice_idx * lane->slice_bytes;
    uint64_t phash         = 0ull;
    uint16_t cur_gen       = lane->inline_gen[slice_idx];

    if (bytes <= 256u && lane->ring_cpu_base && lane->ring_gpu_base) {
        phash = bs_hash_fast64(payload, bytes);
        if (phash == 0ull) phash = 1ull;
        uint32_t base = (uint32_t)(phash & (CORE_MEM_INLINE_CACHE_SZ - 1u));
        struct core_res_inline_ent *tbl = lane->inline_cache[slice_idx];
        uint32_t cur_off = lane->slice_off[slice_idx];
        for (uint32_t k = 0u; k < 4u; k++) {
            const struct core_res_inline_ent *ce = &tbl[(base + k) & (CORE_MEM_INLINE_CACHE_SZ - 1u)];
            if (ce->gen == cur_gen && ce->hash == phash && ce->len == bytes &&
                ce->rel_off + (uint32_t)ce->len <= cur_off &&
                bs_mem_cmp(lane->ring_cpu_base + slice_base + ce->rel_off, payload, ce->len) == 0) {
                uint32_t abs_off = slice_base + ce->rel_off;
                mem_stat_inc(&lane->stats.inline_cache_hits);
                lane_slice_fill(out, lane->ring_buf, lane->ring_cpu_base + abs_off,
                                lane->ring_gpu_base + (uint64_t)abs_off, abs_off, 0u, 0u);
                return 1;
            }
        }
    }

    if (!core_resource_mem_lane_alloc(lane, slice_idx, bytes, 16u, out)) return 0;
    (void)bs_mem_copy(NULL, out->cpu_ptr, bytes, payload, bytes);

    if (phash != 0ull && !out->is_overflow && out->offset >= slice_base) {
        uint32_t base = (uint32_t)(phash & (CORE_MEM_INLINE_CACHE_SZ - 1u));
        struct core_res_inline_ent *tbl = lane->inline_cache[slice_idx];
        uint32_t dst = base;
        uint32_t oldest_off = UINT32_MAX;
        for (uint32_t k = 0u; k < 4u; k++) {
            uint32_t idx = (base + k) & (CORE_MEM_INLINE_CACHE_SZ - 1u);
            if (tbl[idx].gen != cur_gen) { dst = idx; break; }
            if (tbl[idx].rel_off < oldest_off) {
                oldest_off = tbl[idx].rel_off;
                dst = idx;
            }
        }
        tbl[dst].hash    = phash;
        tbl[dst].rel_off = out->offset - slice_base;
        tbl[dst].len     = (uint16_t)bytes;
        tbl[dst].gen     = cur_gen;
    }
    return 1;
}

int core_resource_mem_lane_stage_copy(core_res_staging_lane_t *lane, uint32_t slice_idx,
                                      const void *src, uint32_t bytes, uint32_t align,
                                      core_res_staging_slice_t *out) {
    if (!lane || !src || !out || slice_idx >= CORE_MEM_MAX_IN_FLIGHT || bytes == 0u) return 0;
    if (!core_resource_mem_lane_alloc(lane, slice_idx, bytes, (align > 0u) ? align : 256u, out)) {
        return 0;
    }
    (void)bs_mem_copy(NULL, out->cpu_ptr, bytes, src, bytes);
    mem_stat_inc(&lane->stats.uma_stage_blits);
    return 1;
}

int core_resource_mem_lane_stage_upload(core_res_staging_lane_t *lane, uint32_t slice_idx,
                                        const void *src, uint32_t bytes, uint32_t align,
                                        core_res_staging_slice_t *out) {
    if (!lane || !src || !out || slice_idx >= CORE_MEM_MAX_IN_FLIGHT || bytes == 0u) return 0;
    const uint8_t *base = NULL;
    uint32_t pool_bytes = 0u;
    uint64_t gpu_base   = 0ull;
    id<MTLBuffer> ubuf  = mem_copy_uma_nocopy(lane->res, &base, &pool_bytes, &gpu_base);
    if (ubuf && base &&
        (const uint8_t *)src >= base &&
        (uint64_t)((const uint8_t *)src - base) + (uint64_t)bytes <= (uint64_t)pool_bytes) {
        uint32_t uma_off = (uint32_t)((const uint8_t *)src - base);
        if ((uma_off & 15u) == 0u && lane_pin_uma_slice(lane, slice_idx, ubuf)) {
            mem_stat_inc(&lane->stats.uma_nocopy_blits);
            lane_slice_fill(out, ubuf, (uint8_t *)base + uma_off,
                            gpu_base + (uint64_t)uma_off, uma_off, 1u, 0u);
            [ubuf release];
            return 1;
        }
    }
    [ubuf release];
    return core_resource_mem_lane_stage_copy(lane, slice_idx, src, bytes, align, out);
}

int core_resource_mem_lane_stage_uma_offset(core_res_staging_lane_t *lane, uint32_t slice_idx,
                                            uint32_t uma_offset, uint32_t bytes, uint32_t align,
                                            core_res_staging_slice_t *out) {
    if (!lane || !out || slice_idx >= CORE_MEM_MAX_IN_FLIGHT || bytes == 0u) return 0;
    const uint8_t *base = NULL;
    uint32_t pool_bytes = 0u;
    uint64_t gpu_base   = 0ull;
    id<MTLBuffer> ubuf  = mem_copy_uma_nocopy(lane->res, &base, &pool_bytes, &gpu_base);
    if (!base || (uint64_t)uma_offset + (uint64_t)bytes > (uint64_t)pool_bytes) {
        [ubuf release];
        return 0;
    }
    if (ubuf && (uma_offset & 15u) == 0u && lane_pin_uma_slice(lane, slice_idx, ubuf)) {
        mem_stat_inc(&lane->stats.uma_nocopy_blits);
        lane_slice_fill(out, ubuf, (uint8_t *)base + uma_offset,
                        gpu_base + (uint64_t)uma_offset, uma_offset, 1u, 0u);
        [ubuf release];
        return 1;
    }
    [ubuf release];
    return core_resource_mem_lane_stage_copy(lane, slice_idx, base + uma_offset, bytes, align, out);
}

int core_resource_mem_lane_acquire_uma_dst(core_res_staging_lane_t *lane, uint32_t uma_offset,
                                           uint32_t bytes, uint32_t min_align,
                                           core_res_staging_slice_t *out) {
    if (!lane || !out || bytes == 0u) return 0;
    if (min_align > 1u && (uma_offset & (min_align - 1u)) != 0u) return 0;
    const uint8_t *base = NULL;
    uint32_t pool_bytes = 0u;
    uint64_t gpu_base   = 0ull;
    id<MTLBuffer> ubuf  = mem_copy_uma_nocopy(lane->res, &base, &pool_bytes, &gpu_base);
    if (!ubuf || !base || (uint64_t)uma_offset + (uint64_t)bytes > (uint64_t)pool_bytes) {
        [ubuf release];
        return 0;
    }
    lane_pin_uma_dst(lane, ubuf);
    mem_stat_inc(&lane->stats.uma_nocopy_rbs);
    lane_slice_fill(out, ubuf, (uint8_t *)base + uma_offset,
                    gpu_base + (uint64_t)uma_offset, uma_offset, 1u, 0u);
    [ubuf release];
    return 1;
}

id<MTLBuffer> NS_RETURNS_NOT_RETAINED core_resource_mem_lane_acquire_readback(
    core_res_staging_lane_t *lane, uint32_t min_bytes) {
    if (!lane || min_bytes == 0u || !lane->res) return nil;
    if (!lane->rb_buf || lane->rb_buf.length < min_bytes) {
        if (lane->rb_buf) {
            core_resource_mem_free_mtl_buf(lane->res, lane->rb_buf, 1);
            [lane->rb_buf release];
            lane->rb_buf = nil;
        }
        uint64_t alloc_sz = (min_bytes < CORE_MEM_RB_MIN_BYTES) ? CORE_MEM_RB_MIN_BYTES : min_bytes;
        lane->rb_buf = core_resource_mem_alloc_mtl_buf(lane->res, alloc_sz, MTLResourceStorageModeShared, 1);
        if (!lane->rb_buf) return nil;
    }
    return lane->rb_buf;
}

void core_resource_mem_lane_get_stats(const core_res_staging_lane_t *lane,
                                      core_res_staging_stats_t *out) {
    if (!lane || !out) return;
    (void)bs_mem_copy(NULL, out, sizeof(*out), &lane->stats, sizeof(lane->stats));
}
