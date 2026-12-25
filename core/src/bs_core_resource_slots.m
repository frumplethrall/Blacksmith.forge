/*
 * Blacksmith/core/src/bs_core_resource_slots.m
 * Core Lane 2 (core_resource, boot 2): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Single owner of:
 *   - MTLResidencySet bulk tracking & IOGPUGroupMemory-safe deferred removal
 *   - core_sync-keyed deferred destruction ring + overflow queue
 *   - 1x1 RGBA8 placeholder texture, 256 KiB zeroed guard buffer, default sampler, bindless table
 *   - C23 striped Option A resource handle pools (bs_buf_id, bs_tex_id, bs_smp_id)
 *   - Metal pixel-format facts & MTLTextureDescriptor builder
 *
 * Calls down strictly to core_sync and Bellows host memory (bs_mem_host_*).
 */
#include "bs_core_resource_internal.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_mem_ops.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>

#define CORE_RES_SLOT_STRIPES   64u
#define CORE_RES_CAPS_IN_FLIGHT 3u
#define CORE_RES_RETIRE_CAP     4096u
#define CORE_RES_GUARD_BYTES    (256u * 1024u)
#define CORE_RES_KIND_CAP       20u
#define CORE_RES_MAP_INIT_CAP   512u
#define CORE_RES_BATCH_CAP      256u
#define CORE_RES_REAP_STACK_CAP 64u

enum res_map_state {
    RES_MAP_EMPTY     = 0u,
    RES_MAP_LIVE      = 1u,
    RES_MAP_TOMBSTONE = 2u
};

struct res_live_ent {
    const void       *key;
    id<MTLAllocation> root;
    uint32_t          refcnt;
    uint8_t           committed;
    uint8_t           state;
};

struct res_live_map {
    struct res_live_ent *slots;
    size_t               cap;
    size_t               live;
    size_t               used;
};

struct res_rem_ent {
    const void       *key;
    id<MTLAllocation> root;
    uint8_t           state;
};

struct res_rem_map {
    struct res_rem_ent *slots;
    size_t              cap;
    size_t              live;
    size_t              used;
};

struct res_ptr_vec {
    const void **items;
    size_t       count;
    size_t       cap;
};

struct res_retire_ent {
    id       obj;
    uint32_t slot_kind;
    uint32_t slot;
    uint32_t gen;
    uint64_t retire_serial;
    uint64_t buf_bytes;
};

struct res_retire_vec {
    struct res_retire_ent *items;
    size_t                 count;
    size_t                 cap;
};

struct res_slot_entry {
    uint32_t seq;           /* Seqlock: even = stable, odd = writer active under stripe lock */
    uint32_t gen;
    uint32_t parent_slot;
    uint32_t bindless_slot;
    uint32_t bindless_gen;
    uint8_t  alive;
    uint8_t  tex_kind;
    uint8_t  tex_dtype;
    uint8_t  res_flags;
    uint64_t gpu_id;
    uint64_t byte_len;
    void    *cpu_ptr;
    id       obj;
};

struct bs_core_res {
    id<MTLDevice>               device;
    id<MTL4CommandQueue>        queue;
    bs_core_sync_t             *sync;
    bs_nibbler_t               *nibbler;
    id<MTLResidencySet>         residency;
    bs_lock_t                   residency_lock;
    alignas(128) core_padded_lock_t slot_locks[CORE_RES_SLOT_STRIPES];

    id<MTLTexture>              placeholder_tex;
    id<MTLBuffer>               guard_buf;
    id<MTLSamplerState>         default_sampler;
    uint64_t                    placeholder_tex_rid;
    uint64_t                    guard_buf_addr;
    uint64_t                    guard_buf_len;
    uint64_t                    default_sampler_rid;

    id<MTLBuffer>               bindless_table_buf;
    MTLResourceID              *bindless_table_cpu;
    uint32_t                   *bindless_owner_gen;
    uint64_t                    bindless_gpu_addr;
    int                         bindless_active;
    uint32_t                    bindless_slot_cap;

    core_slot_pool_t            buffers;
    core_slot_pool_t            textures;
    core_slot_pool_t            samplers;

    struct res_retire_ent       retire_ring[CORE_RES_RETIRE_CAP];
    uint32_t                    retire_head;
    uint32_t                    retire_tail;
    struct res_retire_vec       retire_ovf;
    uint32_t                    retire_pending_cnt;

    int                         residency_dirty;
    struct res_live_map         res_live;
    struct res_ptr_vec          res_pending_add;
    struct res_rem_map          res_pending_rem;
    struct res_ptr_vec          res_pending_rem_keys;

    uint32_t                    live_by_kind[CORE_RES_KIND_CAP];
    uint32_t                    live_iosurf_tex;
    uint32_t                    tex_high_water;
    uint32_t                    live_objects;
    uint64_t                    residency_commits;
    uint64_t                    objects_retired;
    uint64_t                    assets_installed;
    uint64_t                    stale_installs_rejected;
    uint64_t                    live_buf_bytes;

    core_resource_removed_cb_t      on_res_removed;
    void                           *on_res_removed_ctx;
    core_resource_zero_dim_cb_t     zero_dim_cb;
    void                           *zero_dim_ctx;
    bs_lock_t                 *sparse_queue_lock;
    core_resource_sparse_post_cb_t  sparse_post_cb;
    void                           *sparse_post_ctx;
    core_res_heap_t                *heap_sub;
    core_res_rt_t              *rt_sub;
    core_res_io_t              *io_sub;
    core_res_assets_t          *assets_sub;
    core_res_mem_t             *mem_sub;
    core_res_ml_t              *ml_sub;
    bs_core_caps_t              caps;
};

/* Lookup table replacing legacy switch in bs_slots_needs_residency (indexed by BS_CORE_SLOT_*). */
static constexpr uint8_t kKindNeedsResidency[CORE_RES_KIND_CAP] = {
    [BS_CORE_SLOT_BUFFER]           = 1u,
    [BS_CORE_SLOT_TEXTURE]          = 1u,
    [BS_CORE_SLOT_HEAP]             = 1u,
    [BS_CORE_SLOT_VIS_FUNC_TABLE]   = 1u,
    [BS_CORE_SLOT_ACCEL_STRUCT]     = 1u,
    [BS_CORE_SLOT_ISECT_FUNC_TABLE] = 1u,
    [BS_CORE_SLOT_TENSOR]           = 1u,
    [BS_CORE_SLOT_ML_PSO]           = 1u,
};

/* ============================================================================
 * C23 Open-Addressing Pointer Maps & Dynamic Arrays (bs_mem_host_* backed)
 * ============================================================================ */

static size_t res_ptr_hash(const void *p) {
    return (size_t)bs_hash_mix64((uint64_t)(uintptr_t)p);
}

static int res_live_rehash(struct res_live_map *m, size_t new_cap) {
    struct res_live_ent *ns = (struct res_live_ent *)bs_mem_host_calloc(NULL, new_cap, sizeof(*ns));
    if (!ns) return 0;
    size_t mask = new_cap - 1u;
    for (size_t i = 0u; i < m->cap; i++) {
        if (m->slots[i].state != RES_MAP_LIVE) continue;
        size_t idx = res_ptr_hash(m->slots[i].key) & mask;
        while (ns[idx].state == RES_MAP_LIVE) idx = (idx + 1u) & mask;
        ns[idx] = m->slots[i];
    }
    bs_mem_host_free(NULL, m->slots);
    m->slots = ns;
    m->cap   = new_cap;
    m->used  = m->live;
    return 1;
}

static struct res_live_ent *res_live_find(struct res_live_map *m, const void *key) {
    if (!m || !m->slots || m->cap == 0u) return NULL;
    size_t mask = m->cap - 1u;
    size_t idx  = res_ptr_hash(key) & mask;
    for (size_t probe = 0u; probe < m->cap; probe++) {
        struct res_live_ent *e = &m->slots[idx];
        if (e->state == RES_MAP_EMPTY) return NULL;
        if (e->state == RES_MAP_LIVE && e->key == key) return e;
        idx = (idx + 1u) & mask;
    }
    return NULL;
}

static int res_live_insert(struct res_live_map *m, const void *key,
                           id<MTLAllocation> root, uint8_t committed) {
    if (m->cap == 0u) {
        if (!res_live_rehash(m, CORE_RES_MAP_INIT_CAP)) return 0;
    } else if ((m->used + 1u) * 10u >= m->cap * 7u) {
        size_t next_cap = (m->live * 2u >= m->cap) ? (m->cap * 2u) : m->cap;
        if (!res_live_rehash(m, next_cap)) return 0;
    }
    size_t mask  = m->cap - 1u;
    size_t idx   = res_ptr_hash(key) & mask;
    size_t first_tomb = m->cap;
    for (size_t probe = 0u; probe < m->cap; probe++) {
        struct res_live_ent *e = &m->slots[idx];
        if (e->state == RES_MAP_EMPTY) {
            size_t dst = (first_tomb < m->cap) ? first_tomb : idx;
            if (dst == idx) m->used++;
            m->slots[dst].key       = key;
            m->slots[dst].root      = [root retain];
            m->slots[dst].refcnt    = 1u;
            m->slots[dst].committed = committed;
            m->slots[dst].state     = RES_MAP_LIVE;
            m->live++;
            return 1;
        }
        if (e->state == RES_MAP_TOMBSTONE && first_tomb == m->cap) {
            first_tomb = idx;
        }
        idx = (idx + 1u) & mask;
    }
    return 0;
}

static void res_live_erase_ent(struct res_live_map *m, struct res_live_ent *e) {
    if (!m || !e || e->state != RES_MAP_LIVE) return;
    [e->root release];
    e->root      = nil;
    e->key       = NULL;
    e->refcnt    = 0u;
    e->committed = 0u;
    e->state     = RES_MAP_TOMBSTONE;
    if (m->live > 0u) m->live--;
}

static void res_live_destroy(struct res_live_map *m) {
    if (!m) return;
    for (size_t i = 0u; i < m->cap; i++) {
        if (m->slots[i].state == RES_MAP_LIVE && m->slots[i].root) {
            [m->slots[i].root release];
        }
    }
    bs_mem_host_free(NULL, m->slots);
    m->slots = NULL;
    m->cap   = 0u;
    m->live  = 0u;
    m->used  = 0u;
}

static int res_rem_rehash(struct res_rem_map *m, size_t new_cap) {
    struct res_rem_ent *ns = (struct res_rem_ent *)bs_mem_host_calloc(NULL, new_cap, sizeof(*ns));
    if (!ns) return 0;
    size_t mask = new_cap - 1u;
    for (size_t i = 0u; i < m->cap; i++) {
        if (m->slots[i].state != RES_MAP_LIVE) continue;
        size_t idx = res_ptr_hash(m->slots[i].key) & mask;
        while (ns[idx].state == RES_MAP_LIVE) idx = (idx + 1u) & mask;
        ns[idx] = m->slots[i];
    }
    bs_mem_host_free(NULL, m->slots);
    m->slots = ns;
    m->cap   = new_cap;
    m->used  = m->live;
    return 1;
}

static struct res_rem_ent *res_rem_find(struct res_rem_map *m, const void *key) {
    if (!m || !m->slots || m->cap == 0u) return NULL;
    size_t mask = m->cap - 1u;
    size_t idx  = res_ptr_hash(key) & mask;
    for (size_t probe = 0u; probe < m->cap; probe++) {
        struct res_rem_ent *e = &m->slots[idx];
        if (e->state == RES_MAP_EMPTY) return NULL;
        if (e->state == RES_MAP_LIVE && e->key == key) return e;
        idx = (idx + 1u) & mask;
    }
    return NULL;
}

static int res_rem_insert(struct res_rem_map *m, const void *key, id<MTLAllocation> root) {
    if (res_rem_find(m, key)) return 2;
    if (m->cap == 0u) {
        if (!res_rem_rehash(m, CORE_RES_MAP_INIT_CAP)) return 0;
    } else if ((m->used + 1u) * 10u >= m->cap * 7u) {
        size_t next_cap = (m->live * 2u >= m->cap) ? (m->cap * 2u) : m->cap;
        if (!res_rem_rehash(m, next_cap)) return 0;
    }
    size_t mask       = m->cap - 1u;
    size_t idx        = res_ptr_hash(key) & mask;
    size_t first_tomb = m->cap;
    for (size_t probe = 0u; probe < m->cap; probe++) {
        struct res_rem_ent *e = &m->slots[idx];
        if (e->state == RES_MAP_EMPTY) {
            size_t dst = (first_tomb < m->cap) ? first_tomb : idx;
            if (dst == idx) m->used++;
            m->slots[dst].key   = key;
            m->slots[dst].root  = [root retain];
            m->slots[dst].state = RES_MAP_LIVE;
            m->live++;
            return 1;
        }
        if (e->state == RES_MAP_TOMBSTONE && first_tomb == m->cap) {
            first_tomb = idx;
        }
        idx = (idx + 1u) & mask;
    }
    return 0;
}

static void res_rem_erase_ent(struct res_rem_map *m, struct res_rem_ent *e) {
    if (!m || !e || e->state != RES_MAP_LIVE) return;
    [e->root release];
    e->root  = nil;
    e->key   = NULL;
    e->state = RES_MAP_TOMBSTONE;
    if (m->live > 0u) m->live--;
}

static void res_rem_clear_release(struct res_rem_map *m) {
    if (!m || !m->slots) return;
    for (size_t i = 0u; i < m->cap; i++) {
        if (m->slots[i].state == RES_MAP_LIVE && m->slots[i].root) {
            [m->slots[i].root release];
        }
        m->slots[i].root  = nil;
        m->slots[i].key   = NULL;
        m->slots[i].state = RES_MAP_EMPTY;
    }
    m->live = 0u;
    m->used = 0u;
}

static void res_rem_destroy(struct res_rem_map *m) {
    if (!m) return;
    res_rem_clear_release(m);
    bs_mem_host_free(NULL, m->slots);
    m->slots = NULL;
    m->cap   = 0u;
}

static void *res_vec_grow(void *items, size_t count, size_t *cap, size_t elem_sz,
                          size_t init_cap, const void *stack_base) {
    size_t ncap = (*cap == 0u) ? init_cap : (*cap * 2u);
    void *ni = (stack_base && items == stack_base)
                   ? bs_mem_host_alloc(NULL, ncap * elem_sz, 16u)
                   : bs_mem_host_realloc(NULL, items, ncap * elem_sz, 16u);
    if (!ni) return NULL;
    if (stack_base && items == stack_base && count > 0u) {
        (void)bs_mem_copy(NULL, ni, ncap * elem_sz, items, count * elem_sz);
    }
    *cap = ncap;
    return ni;
}

static void res_ptr_vec_push(struct res_ptr_vec *v, const void *key) {
    if (v->count >= v->cap) {
        const void **ni = (const void **)res_vec_grow(
            v->items, v->count, &v->cap, sizeof(*ni), 256u, NULL);
        if (!ni) return;
        v->items = ni;
    }
    v->items[v->count++] = key;
}

static int res_retire_vec_push(struct res_retire_vec *v, const struct res_retire_ent *ent,
                               const struct res_retire_ent *stack_base) {
    if (v->count >= v->cap) {
        struct res_retire_ent *ni = (struct res_retire_ent *)res_vec_grow(
            v->items, v->count, &v->cap, sizeof(*ni), 256u, stack_base);
        if (!ni) return 0;
        v->items = ni;
    }
    v->items[v->count++] = *ent;
    return 1;
}

static int res_alloc_vec_push(id<MTLAllocation> **buf, size_t *cnt, size_t *cap,
                              id<MTLAllocation> *stack_base, id<MTLAllocation> root) {
    if (*cnt >= *cap) {
        id<MTLAllocation> *ni = (id<MTLAllocation> *)res_vec_grow(
            *buf, *cnt, cap, sizeof(*ni), CORE_RES_BATCH_CAP, stack_base);
        if (!ni) return 0;
        *buf = ni;
    }
    (*buf)[(*cnt)++] = root;
    return 1;
}

/* ============================================================================
 * Atomic Counters, Canonical Allocation & Metal Format / Descriptor Helpers
 * ============================================================================ */

static void res_dec_u32_atomic(uint32_t *counter) {
    if (!counter) return;
    uint32_t cur = __atomic_load_n(counter, __ATOMIC_RELAXED);
    while (cur > 0u &&
           !__atomic_compare_exchange_n(counter, &cur, cur - 1u,
                                        1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static void res_sub_u64_atomic(uint64_t *counter, uint64_t delta) {
    if (!counter || delta == 0ull) return;
    uint64_t cur = __atomic_load_n(counter, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(counter, &cur, (cur > delta) ? (cur - delta) : 0ull,
                                        1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static id<MTLAllocation> NS_RETURNS_NOT_RETAINED res_canonical_tex(id<MTLTexture> t) {
    while (t.parentTexture != nil) t = t.parentTexture;
    if (t.buffer != nil) {
        id<MTLBuffer> b = t.buffer;
        return b.heap ? (id<MTLAllocation>)b.heap : (id<MTLAllocation>)b;
    }
    if (t.heap != nil) return (id<MTLAllocation>)t.heap;
    if (t.storageMode == MTLStorageModeMemoryless) return nil;
    return (id<MTLAllocation>)t;
}

static id<MTLAllocation> NS_RETURNS_NOT_RETAINED res_canonical_alloc(id<MTLAllocation> alloc) {
    if (!alloc) return nil;
    if ([alloc conformsToProtocol:@protocol(MTLTexture)]) {
        return res_canonical_tex((id<MTLTexture>)alloc);
    }
    if ([alloc conformsToProtocol:@protocol(MTLBuffer)]) {
        id<MTLBuffer> b = (id<MTLBuffer>)alloc;
        return b.heap ? (id<MTLAllocation>)b.heap : alloc;
    }
    if (@available(macOS 26.0, *)) {
        if ([alloc conformsToProtocol:@protocol(MTLTensor)]) {
            id<MTLTensor> ts = (id<MTLTensor>)alloc;
            if (ts.buffer != nil) {
                id<MTLBuffer> b = ts.buffer;
                return b.heap ? (id<MTLAllocation>)b.heap : (id<MTLAllocation>)b;
            }
            return alloc;
        }
    }
    return alloc;
}

static id<MTLAllocation> NS_RETURNS_NOT_RETAINED res_canonical_alloc_kind(uint32_t slot_kind, id obj) {
    if (!obj || slot_kind >= CORE_RES_KIND_CAP || !kKindNeedsResidency[slot_kind]) return nil;
    if (slot_kind == BS_CORE_SLOT_BUFFER) {
        id<MTLBuffer> b = (id<MTLBuffer>)obj;
        return b.heap ? (id<MTLAllocation>)b.heap : (id<MTLAllocation>)b;
    }
    if (slot_kind == BS_CORE_SLOT_TEXTURE) {
        return res_canonical_tex((id<MTLTexture>)obj);
    }
    if (slot_kind == BS_CORE_SLOT_TENSOR) {
        if (@available(macOS 26.0, *)) {
            id<MTLTensor> ts = (id<MTLTensor>)obj;
            if (ts.buffer != nil) {
                id<MTLBuffer> b = ts.buffer;
                return b.heap ? (id<MTLAllocation>)b.heap : (id<MTLAllocation>)b;
            }
        }
    }
    return (id<MTLAllocation>)obj;
}

static void res_note_kind_delta(bs_core_res_t *res, uint32_t slot_kind, id obj, int is_add) {
    if (!res || !obj) return;
    if (slot_kind < CORE_RES_KIND_CAP) {
        if (is_add) __atomic_fetch_add(&res->live_by_kind[slot_kind], 1u, __ATOMIC_RELAXED);
        else        res_dec_u32_atomic(&res->live_by_kind[slot_kind]);
    }
    if (slot_kind == BS_CORE_SLOT_TEXTURE && ((id<MTLTexture>)obj).iosurface != NULL) {
        if (is_add) __atomic_fetch_add(&res->live_iosurf_tex, 1u, __ATOMIC_RELAXED);
        else        res_dec_u32_atomic(&res->live_iosurf_tex);
    }
}

void *core_resource_buf_contents(id<MTLBuffer> buf) {
    return buf ? [buf contents] : NULL;
}

/* ============================================================================
 * Single-Owner MTLResidencySet & Deferred Retirement
 * ============================================================================ */

static void res_add_root_locked(bs_core_res_t *res, id<MTLAllocation> root) {
    if (!res || !res->residency || !root) return;
    const void *key = (const void *)root;
    struct res_live_ent *le = res_live_find(&res->res_live, key);
    if (le) {
        le->refcnt++;
        return;
    }
    struct res_rem_ent *re = res_rem_find(&res->res_pending_rem, key);
    if (re) {
        if (res_live_insert(&res->res_live, key, root, 1u)) {
            res_rem_erase_ent(&res->res_pending_rem, re);
        }
        return;
    }
    if (res_live_insert(&res->res_live, key, root, 0u)) {
        res_ptr_vec_push(&res->res_pending_add, key);
        __atomic_store_n(&res->residency_dirty, 1, __ATOMIC_RELEASE);
    }
}

static void res_remove_root_locked(bs_core_res_t *res, id<MTLAllocation> root) {
    if (!res || !res->residency || !root) return;
    const void *key = (const void *)root;
    struct res_live_ent *le = res_live_find(&res->res_live, key);
    if (!le) return;
    if (le->refcnt > 1u) {
        le->refcnt--;
        return;
    }
    if (le->committed != 0u) {
        /* Retain strong ref in res_pending_rem until AFTER [res->residency commit] finishes. */
        int ins = res_rem_insert(&res->res_pending_rem, key, le->root);
        if (ins == 1) res_ptr_vec_push(&res->res_pending_rem_keys, key);
        if (ins != 0) __atomic_store_n(&res->residency_dirty, 1, __ATOMIC_RELEASE);
    }
    res_live_erase_ent(&res->res_live, le);
}

static void res_batch_stage(id<MTLResidencySet> rs, id<MTLAllocation> *batch, size_t *bn,
                            id<MTLAllocation> root, int is_add, int *changed) {
    batch[(*bn)++] = root;
    if (*bn == CORE_RES_BATCH_CAP) {
        if (is_add) [rs addAllocations:batch count:*bn];
        else        [rs removeAllocations:batch count:*bn];
        *bn = 0u;
        *changed = 1;
    }
}

static void res_batch_flush(id<MTLResidencySet> rs, id<MTLAllocation> *batch, size_t *bn,
                            int is_add, int *changed) {
    if (*bn == 0u) return;
    if (is_add) [rs addAllocations:batch count:*bn];
    else        [rs removeAllocations:batch count:*bn];
    *bn = 0u;
    *changed = 1;
}

void core_resource_add_residency(bs_core_res_t *res, id<MTLAllocation> alloc) {
    if (!res || !alloc) return;
    id<MTLAllocation> root = res_canonical_alloc(alloc);
    if (!root) return;
    bs_lock_lock(&res->residency_lock);
    res_add_root_locked(res, root);
    bs_lock_unlock(&res->residency_lock);
}

void core_resource_remove_residency(bs_core_res_t *res, id<MTLAllocation> alloc) {
    if (!res || !alloc) return;
    id<MTLAllocation> root = res_canonical_alloc(alloc);
    if (!root) return;
    bs_lock_lock(&res->residency_lock);
    res_remove_root_locked(res, root);
    bs_lock_unlock(&res->residency_lock);
}

void core_resource_attach_queue(bs_core_res_t *res, id<MTL4CommandQueue> queue) {
    if (!res || !queue) return;
    bs_lock_lock(&res->residency_lock);
    if (res->residency) [queue addResidencySet:res->residency];
    bs_lock_unlock(&res->residency_lock);
}

void core_resource_detach_queue(bs_core_res_t *res, id<MTL4CommandQueue> queue) {
    if (!res || !queue) return;
    bs_lock_lock(&res->residency_lock);
    if (res->residency) [queue removeResidencySet:res->residency];
    bs_lock_unlock(&res->residency_lock);
}

void core_resource_commit_residency_if_dirty(bs_core_res_t *res) {
    if (!res) return;
    if (!__builtin_expect(__atomic_load_n(&res->residency_dirty, __ATOMIC_ACQUIRE), 0)) return;
    id<MTLAllocation>  rel_stack[CORE_RES_BATCH_CAP];
    id<MTLAllocation> *rel_buf = rel_stack;
    size_t             rel_cnt = 0u, rel_cap = CORE_RES_BATCH_CAP;
    @autoreleasepool {
        bs_lock_lock(&res->residency_lock);
        if (res->residency_dirty && res->residency) {
            id<MTLAllocation> batch[CORE_RES_BATCH_CAP];
            size_t bn = 0u;
            int changed = 0;
            for (size_t i = 0u; i < res->res_pending_rem_keys.count; i++) {
                struct res_rem_ent *re =
                    res_rem_find(&res->res_pending_rem, res->res_pending_rem_keys.items[i]);
                if (!re || re->state != RES_MAP_LIVE || !re->root) continue;
                id<MTLAllocation> r = re->root;
                if (res_alloc_vec_push(&rel_buf, &rel_cnt, &rel_cap, rel_stack, r)) {
                    re->root = nil; re->key = NULL; re->state = RES_MAP_TOMBSTONE;
                    if (res->res_pending_rem.live > 0u) res->res_pending_rem.live--;
                }
                res_batch_stage(res->residency, batch, &bn, r, 0, &changed);
            }
            if (res->res_pending_rem.live > 0u && res->res_pending_rem.slots) {
                for (size_t i = 0u; i < res->res_pending_rem.cap; i++) {
                    struct res_rem_ent *re = &res->res_pending_rem.slots[i];
                    if (re->state == RES_MAP_LIVE && re->root) {
                        res_batch_stage(res->residency, batch, &bn, re->root, 0, &changed);
                    }
                }
            }
            res_batch_flush(res->residency, batch, &bn, 0, &changed);
            for (size_t i = 0u; i < res->res_pending_add.count; i++) {
                struct res_live_ent *le = res_live_find(&res->res_live, res->res_pending_add.items[i]);
                if (le && le->committed == 0u) {
                    le->committed = 1u;
                    res_batch_stage(res->residency, batch, &bn, le->root, 1, &changed);
                }
            }
            res_batch_flush(res->residency, batch, &bn, 1, &changed);
            if (changed) {
                [res->residency commit];
                __atomic_fetch_add(&res->residency_commits, 1ull, __ATOMIC_RELAXED);
            }
            res->res_pending_add.count      = 0u;
            res->res_pending_rem_keys.count = 0u;
            if (res->res_pending_rem.live > 0u) {
                res_rem_clear_release(&res->res_pending_rem);
            } else if (res->res_pending_rem.slots &&
                       res->res_pending_rem.used * 2u >= res->res_pending_rem.cap) {
                (void)bs_mem_zero(NULL, res->res_pending_rem.slots,
                                  res->res_pending_rem.cap * sizeof(*res->res_pending_rem.slots));
                res->res_pending_rem.used = 0u;
            }
            __atomic_store_n(&res->residency_dirty, 0, __ATOMIC_RELEASE);
        }
        bs_lock_unlock(&res->residency_lock);
    }
    for (size_t i = 0u; i < rel_cnt; i++) [rel_buf[i] release];
    if (rel_buf != rel_stack) bs_mem_host_free(NULL, rel_buf);
}

static void res_bindless_clear_unlocked(bs_core_res_t *res, uint32_t slot, uint32_t gen) {
    if (!res || slot == 0u || !__atomic_load_n(&res->bindless_active, __ATOMIC_ACQUIRE)) return;
    if (slot >= res->bindless_slot_cap || !res->bindless_owner_gen || !res->bindless_table_cpu) return;
    bs_lock_t *lk = &res->slot_locks[slot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (res->bindless_owner_gen[slot] <= gen) {
        res->bindless_table_cpu[slot]._impl = res->placeholder_tex_rid;
        res->bindless_owner_gen[slot]       = (gen + 1u == 0u) ? 1u : (gen + 1u);
    }
    bs_lock_unlock(lk);
}

static void res_reap_finalize_ent(bs_core_res_t *res, const struct res_retire_ent *e, int release_obj) {
    if (e->slot_kind == BS_CORE_SLOT_TEXTURE && e->slot > 0u) {
        res_bindless_clear_unlocked(res, e->slot, e->gen);
    }
    res_note_kind_delta(res, e->slot_kind, e->obj, 0);
    if (e->buf_bytes > 0ull) res_sub_u64_atomic(&res->live_buf_bytes, e->buf_bytes);
    if (release_obj) [e->obj release];
    res_dec_u32_atomic(&res->live_objects);
    __atomic_fetch_add(&res->objects_retired, 1ull, __ATOMIC_RELAXED);
}

static void res_reap_finalize_batch(bs_core_res_t *res, struct res_retire_vec *reaped,
                                    const struct res_retire_ent *stack_base) {
    if (reaped->count == 0u) return;
    @autoreleasepool {
        for (size_t i = 0u; i < reaped->count; i++) {
            res_reap_finalize_ent(res, &reaped->items[i], 1);
        }
    }
    if (reaped->items != stack_base) bs_mem_host_free(NULL, reaped->items);
}

static void res_drain_one_locked(bs_core_res_t *res, struct res_retire_ent *e,
                                 struct res_retire_vec *out_reaped,
                                 const struct res_retire_ent *stack_base) {
    if (res->residency && e->obj) {
        id<MTLAllocation> root = res_canonical_alloc_kind(e->slot_kind, e->obj);
        if (root) res_remove_root_locked(res, root);
    }
    if (!res_retire_vec_push(out_reaped, e, stack_base)) {
        [e->obj release];
        res_dec_u32_atomic(&res->live_objects);
    }
    e->obj = nil;
}

static void res_reap_drain_locked(bs_core_res_t *res, uint64_t done_serial,
                                  struct res_retire_vec *out_reaped,
                                  const struct res_retire_ent *stack_base) {
    uint32_t mask = CORE_RES_RETIRE_CAP - 1u;
    uint32_t r = res->retire_head;
    while (r != res->retire_tail && res->retire_ring[r & mask].retire_serial <= done_serial) {
        res_drain_one_locked(res, &res->retire_ring[r & mask], out_reaped, stack_base);
        r++;
    }
    res->retire_head = r;
    uint32_t w = r;
    while (r != res->retire_tail) {
        struct res_retire_ent *e = &res->retire_ring[r & mask];
        if (e->retire_serial <= done_serial) {
            res_drain_one_locked(res, e, out_reaped, stack_base);
        } else {
            if (w != r) { res->retire_ring[w & mask] = *e; e->obj = nil; }
            w++;
        }
        r++;
    }
    res->retire_tail = w;

    size_t ow = 0u;
    for (size_t i = 0u; i < res->retire_ovf.count; i++) {
        struct res_retire_ent *e = &res->retire_ovf.items[i];
        if (e->retire_serial <= done_serial) {
            res_drain_one_locked(res, e, out_reaped, stack_base);
        } else {
            if (ow != i) { res->retire_ovf.items[ow] = *e; e->obj = nil; }
            ow++;
        }
    }
    res->retire_ovf.count = ow;
    uint32_t rem = (res->retire_tail - res->retire_head) + (uint32_t)res->retire_ovf.count;
    __atomic_store_n(&res->retire_pending_cnt, rem, __ATOMIC_RELEASE);
}

static void res_retire_obj_sized(bs_core_res_t *res, id obj, uint32_t slot_kind,
                                 uint32_t slot, uint32_t gen, uint64_t retire_serial,
                                 uint64_t buf_bytes) {
    if (!res || !obj) return;
    uint64_t done = (retire_serial == 0ull) ? 0ull
                    : (res->sync ? core_sync_live_done_serial(res->sync) : 0ull);
    if (retire_serial == 0ull || (res->sync && retire_serial <= done)) {
        struct res_retire_ent ent = {
            .obj = obj, .slot_kind = slot_kind, .slot = slot, .gen = gen,
            .retire_serial = retire_serial, .buf_bytes = buf_bytes
        };
        id<MTLAllocation> root = res_canonical_alloc_kind(slot_kind, obj);
        uint64_t alloc_sz = root ? (uint64_t)[(id<MTLAllocation>)obj allocatedSize] : 0ull;
        int flush_residency = 0;
        if (root && res->residency) {
            bs_lock_lock(&res->residency_lock);
            res_remove_root_locked(res, root);
            flush_residency = (alloc_sz >= (16ull << 20) && res->res_pending_rem.live > 0u) ? 1 : 0;
            bs_lock_unlock(&res->residency_lock);
        }
        res_reap_finalize_ent(res, &ent, 0);
        if (flush_residency) core_resource_commit_residency_if_dirty(res);
        return;
    }
    struct res_retire_ent ent = {
        .obj = [obj retain], .slot_kind = slot_kind, .slot = slot, .gen = gen,
        .retire_serial = retire_serial, .buf_bytes = buf_bytes
    };
    struct res_retire_ent stack_reap[CORE_RES_REAP_STACK_CAP];
    struct res_retire_vec reaped = { stack_reap, 0u, CORE_RES_REAP_STACK_CAP };
    bs_lock_lock(&res->residency_lock);
    uint32_t mask = CORE_RES_RETIRE_CAP - 1u;
    if ((res->retire_tail - res->retire_head) >= CORE_RES_RETIRE_CAP) {
        bs_lock_unlock(&res->residency_lock);
        uint64_t fresh = res->sync ? core_sync_live_done_serial(res->sync) : 0ull;
        bs_lock_lock(&res->residency_lock);
        res_reap_drain_locked(res, fresh, &reaped, stack_reap);
    }
    if ((res->retire_tail - res->retire_head) < CORE_RES_RETIRE_CAP) {
        res->retire_ring[res->retire_tail & mask] = ent;
        res->retire_tail++;
    } else {
        if (!res_retire_vec_push(&res->retire_ovf, &ent, NULL)) [ent.obj release];
    }
    uint32_t rem = (res->retire_tail - res->retire_head) + (uint32_t)res->retire_ovf.count;
    __atomic_store_n(&res->retire_pending_cnt, rem, __ATOMIC_RELEASE);
    bs_lock_unlock(&res->residency_lock);
    res_reap_finalize_batch(res, &reaped, stack_reap);
}

void core_resource_retire_obj(bs_core_res_t *res, id obj, uint32_t slot_kind,
                              uint32_t slot, uint32_t gen, uint64_t retire_serial) {
    res_retire_obj_sized(res, obj, slot_kind, slot, gen, retire_serial, 0ull);
}

void core_resource_reap_retired(bs_core_res_t *res, uint64_t done_serial) {
    if (!res || __atomic_load_n(&res->retire_pending_cnt, __ATOMIC_ACQUIRE) == 0u) return;
    struct res_retire_ent stack_reap[CORE_RES_REAP_STACK_CAP];
    struct res_retire_vec reaped = { stack_reap, 0u, CORE_RES_REAP_STACK_CAP };
    bs_lock_lock(&res->residency_lock);
    res_reap_drain_locked(res, done_serial, &reaped, stack_reap);
    bs_lock_unlock(&res->residency_lock);
    res_reap_finalize_batch(res, &reaped, stack_reap);
}

/* ============================================================================
 * Bindless Table & Slot Lifecycle Accounting Hooks
 * ============================================================================ */

static void res_update_tex_high_water(bs_core_res_t *res, uint32_t slot) {
    if (!res || slot == 0u || slot >= CORE_SLOT_POOL_MAX_SLOTS) return;
    uint32_t hw = __atomic_load_n(&res->tex_high_water, __ATOMIC_RELAXED);
    while (slot > hw &&
           !__atomic_compare_exchange_n(&res->tex_high_water, &hw, slot,
                                        1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
}

static void res_bindless_update(bs_core_res_t *res, uint32_t slot,
                                uint32_t gen, id<MTLTexture> tex) {
    if (!res || !tex || slot == 0u) return;
    if (!__atomic_load_n(&res->bindless_active, __ATOMIC_ACQUIRE)) return;
    if (slot >= res->bindless_slot_cap || !res->bindless_table_cpu || !res->bindless_owner_gen) return;
    MTLResourceID rid = tex.gpuResourceID;
    bs_lock_t *lk = &res->slot_locks[slot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (gen >= res->bindless_owner_gen[slot]) {
        res->bindless_table_cpu[slot] = rid;
        res->bindless_owner_gen[slot] = gen;
    }
    bs_lock_unlock(lk);
}

int core_res_activate_bindless_self(bs_core_res_t *res, uint32_t slot_count) {
    if (!res || !res->device || !res->placeholder_tex) return BS_CORE_ERR_INVALID;
    uint32_t min_cap = 1u << res->textures.base_shift;
    uint32_t tex_cap = __atomic_load_n(&res->textures.cap, __ATOMIC_ACQUIRE);
    uint32_t def_cap = (tex_cap > min_cap) ? tex_cap : min_cap;
    uint32_t cap     = (slot_count != 0u) ? slot_count : def_cap;
    uint64_t max_buf = res->caps.hw_scope.max_buffer_bytes;
    uint64_t max_gpu_slots = max_buf / sizeof(MTLResourceID);
    uint32_t max_host_slots = UINT32_MAX / (uint32_t)sizeof(uint32_t);
    if (cap < 2u || (uint64_t)cap > max_gpu_slots || cap > max_host_slots) {
        return BS_CORE_ERR_INVALID;
    }
    if (__atomic_load_n(&res->bindless_active, __ATOMIC_ACQUIRE)) {
        uint32_t cur_cap = __atomic_load_n(&res->bindless_slot_cap, __ATOMIC_ACQUIRE);
        return (cap <= cur_cap) ? BS_CORE_OK : BS_CORE_ERR_INVALID;
    }
    @autoreleasepool {
        uint64_t tbl_bytes = (uint64_t)cap * sizeof(MTLResourceID);
        id<MTLBuffer> buf  = [res->device newBufferWithLength:tbl_bytes options:MTLResourceStorageModeShared];
        uint32_t *ogen     = (uint32_t *)bs_mem_host_calloc(NULL, cap, sizeof(uint32_t));
        MTLResourceID *tbl = buf ? (MTLResourceID *)core_resource_buf_contents(buf) : NULL;
        if (!buf || !ogen || !tbl) {
            [buf release];
            bs_mem_host_free(NULL, ogen);
            return BS_CORE_ERR_DEVICE;
        }
        MTLResourceID ph = res->placeholder_tex.gpuResourceID;
        for (uint32_t i = 0u; i < cap; i++) tbl[i] = ph;
        bs_lock_lock(&res->residency_lock);
        if (res->bindless_active) {
            uint32_t cur_cap = res->bindless_slot_cap;
            bs_lock_unlock(&res->residency_lock);
            [buf release];
            bs_mem_host_free(NULL, ogen);
            return (cap <= cur_cap) ? BS_CORE_OK : BS_CORE_ERR_INVALID;
        }
        res->bindless_table_buf = buf;
        res->bindless_table_cpu = tbl;
        res->bindless_owner_gen = ogen;
        res->bindless_gpu_addr  = (uint64_t)buf.gpuAddress;
        __atomic_store_n(&res->bindless_slot_cap, cap, __ATOMIC_RELEASE);
        res_add_root_locked(res, buf);
        __atomic_store_n(&res->bindless_active, 1, __ATOMIC_RELEASE);
        bs_lock_unlock(&res->residency_lock);
        uint32_t tex_hw = core_slot_pool_high_water(&res->textures);
        for (uint32_t i = 1u; i < tex_hw; i++) {
            bs_lock_t *lk = &res->slot_locks[i & (CORE_RES_SLOT_STRIPES - 1u)].lock;
            bs_lock_lock(lk);
            const struct res_slot_entry *e =
                (const struct res_slot_entry *)core_slot_pool_at(&res->textures, i);
            uint32_t bslot = (e && e->obj && e->bindless_slot < cap) ? e->bindless_slot : 0u;
            uint32_t bgen  = bslot ? e->bindless_gen : 0u;
            id<MTLTexture> t = bslot ? [(id<MTLTexture>)e->obj retain] : nil;
            bs_lock_unlock(lk);
            if (t) { res_bindless_update(res, bslot, bgen, t); [t release]; }
        }
    }
    return BS_CORE_OK;
}

int core_resource_prepare_obj(bs_core_res_t *res, uint32_t slot_kind, id new_obj) {
    if (!res || !new_obj) return 0;
    id<MTLAllocation> root = res_canonical_alloc_kind(slot_kind, new_obj);
    if (!root) return 0;
    bs_lock_lock(&res->residency_lock);
    res_add_root_locked(res, root);
    bs_lock_unlock(&res->residency_lock);
    return 1;
}

void core_resource_abort_prepare(bs_core_res_t *res, uint32_t slot_kind,
                                 id new_obj, int added_residency) {
    if (!res) return;
    if (added_residency && new_obj) {
        id<MTLAllocation> root = res_canonical_alloc_kind(slot_kind, new_obj);
        if (root) {
            bs_lock_lock(&res->residency_lock);
            res_remove_root_locked(res, root);
            bs_lock_unlock(&res->residency_lock);
        }
    }
    __atomic_fetch_add(&res->stale_installs_rejected, 1ull, __ATOMIC_RELAXED);
}

void core_resource_commit_install(bs_core_res_t *res, uint32_t slot_kind,
                                  uint32_t slot, uint32_t new_gen, id new_obj,
                                  id old_obj, uint32_t old_gen) {
    if (!res) return;
    if (slot_kind == BS_CORE_SLOT_TEXTURE && new_obj && slot > 0u) {
        res_bindless_update(res, slot, new_gen, (id<MTLTexture>)new_obj);
        res_update_tex_high_water(res, slot);
    }
    if (old_obj) {
        if ((slot_kind == BS_CORE_SLOT_BUFFER || slot_kind == BS_CORE_SLOT_TEXTURE) &&
            res->on_res_removed) {
            res->on_res_removed(res->on_res_removed_ctx, old_obj);
        }
        uint64_t next_sub = res->sync
            ? (bs_core_sync_get_contract_v1()->submitted_serial(res->sync) + 1ull) : 1ull;
        core_resource_retire_obj(res, old_obj, slot_kind, slot, old_gen, next_sub);
    }
    if (new_obj) {
        res_note_kind_delta(res, slot_kind, new_obj, 1);
        __atomic_fetch_add(&res->live_objects, 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&res->assets_installed, 1ull, __ATOMIC_RELAXED);
    }
}

void core_resource_retire_destroyed(bs_core_res_t *res, uint32_t slot_kind,
                                    uint32_t slot, uint32_t gen, id obj,
                                    uint64_t retire_serial) {
    if (!res || !obj) return;
    if ((slot_kind == BS_CORE_SLOT_BUFFER || slot_kind == BS_CORE_SLOT_TEXTURE) &&
        res->on_res_removed) {
        res->on_res_removed(res->on_res_removed_ctx, obj);
    }
    core_resource_retire_obj(res, obj, slot_kind, slot, gen, retire_serial);
}

void core_resource_release_on_teardown(bs_core_res_t *res, uint32_t slot_kind, id obj) {
    if (!res || !obj) return;
    id<MTLAllocation> root = res_canonical_alloc_kind(slot_kind, obj);
    if (root) {
        bs_lock_lock(&res->residency_lock);
        res_remove_root_locked(res, root);
        bs_lock_unlock(&res->residency_lock);
    }
    res_note_kind_delta(res, slot_kind, obj, 0);
    res_dec_u32_atomic(&res->live_objects);
}

void core_resource_note_live_obj(bs_core_res_t *res) {
    if (!res) return;
    __atomic_fetch_add(&res->live_objects, 1u, __ATOMIC_RELAXED);
}

/* ============================================================================
 * Option A C23 Striped Resource Pools (buffers, textures, samplers)
 * ============================================================================ */

static uint32_t res_seq_begin_locked(struct res_slot_entry *e) {
    uint32_t s = __atomic_load_n(&e->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&e->seq, s + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return s;
}

static void res_seq_end_locked(struct res_slot_entry *e, uint32_t s0) {
    __atomic_store_n(&e->seq, s0 + 2u, __ATOMIC_RELEASE);
}

static void res_pool_destroy(bs_core_res_t *res, core_slot_pool_t *p) {
    if (!p) return;
    uint32_t hw = core_slot_pool_high_water(p);
    for (uint32_t i = 1u; i < hw; i++) {
        struct res_slot_entry *e = (struct res_slot_entry *)core_slot_pool_at(p, i);
        if (!e) continue;
        bs_lock_t *lk = &res->slot_locks[i & (CORE_RES_SLOT_STRIPES - 1u)].lock;
        bs_lock_lock(lk);
        uint32_t s0 = res_seq_begin_locked(e);
        id obj = e->obj;
        uint64_t old_bytes = (p == &res->buffers) ? e->byte_len : 0ull;
        e->obj = nil;
        __atomic_store_n(&e->alive, 0u, __ATOMIC_RELAXED);
        res_seq_end_locked(e, s0);
        bs_lock_unlock(lk);
        if (obj) {
            if (old_bytes > 0ull) res_sub_u64_atomic(&res->live_buf_bytes, old_bytes);
            core_resource_release_on_teardown(res, p->slot_kind, obj);
            [obj release];
        }
    }
    core_slot_pool_destroy(p);
}

static void res_extract_buf_meta(id<MTLBuffer> buf, bs_core_res_meta_t *m) {
    m->gpu_id      = (uint64_t)buf.gpuAddress;
    m->byte_len    = (uint64_t)buf.length;
    m->cpu_ptr     = (buf.storageMode == MTLStorageModeShared) ? core_resource_buf_contents(buf) : NULL;
    m->parent_slot = 0u;
    m->tex_kind    = BS_CORE_TK_NONE;
    m->tex_dtype   = BS_CORE_DT_ANY;
    m->res_flags   = (buf.storageMode == MTLStorageModePrivate) ? BS_CORE_RF_PRIVATE : BS_CORE_RF_WRITTEN;
}

static void res_extract_tex_meta(id<MTLTexture> tex, bs_core_res_meta_t *m) {
    m->gpu_id      = (tex.storageMode != MTLStorageModeMemoryless) ? tex.gpuResourceID._impl : 0ull;
    m->byte_len    = 0ull;
    m->cpu_ptr     = NULL;
    m->parent_slot = 0u;
    m->tex_kind    = core_resource_map_mtl_tex_kind(tex.textureType);
    m->tex_dtype   = core_resource_map_mtl_fmt_dtype(tex.pixelFormat);
    uint8_t flags  = 0u;
    if (tex.storageMode == MTLStorageModeMemoryless) {
        flags = BS_CORE_RF_MEMORYLESS | BS_CORE_RF_PRIVATE;
    } else if (tex.storageMode == MTLStorageModePrivate) {
        flags = BS_CORE_RF_PRIVATE;
        if ((tex.usage & MTLTextureUsageShaderWrite) || tex.iosurface != NULL ||
            (tex.buffer != nil && tex.buffer.storageMode == MTLStorageModeShared)) {
            flags |= BS_CORE_RF_WRITTEN;
        }
    } else {
        flags = BS_CORE_RF_WRITTEN;
    }
    if (core_resource_fmt_is_ieee_float(tex.pixelFormat)) flags |= BS_CORE_RF_IEEE_FLOAT;
    if ((tex.usage & MTLTextureUsageShaderWrite) != 0)    flags |= BS_CORE_RF_SHADER_WRITE;
    m->res_flags = flags;
}

static void res_extract_smp_meta(id<MTLSamplerState> smp, bs_core_res_meta_t *m) {
    m->gpu_id      = smp.gpuResourceID._impl;
    m->byte_len    = 0ull;
    m->cpu_ptr     = NULL;
    m->parent_slot = 0u;
    m->tex_kind    = BS_CORE_TK_NONE;
    m->tex_dtype   = BS_CORE_DT_ANY;
    m->res_flags   = BS_CORE_RF_WRITTEN;
}

static uint64_t res_pool_install(bs_core_res_t *res, core_slot_pool_t *p,
                                 id obj, const bs_core_res_meta_t *meta) {
    if (!res || !p || !obj) return 0ull;
    uint32_t slot = core_slot_pool_alloc(p);
    struct res_slot_entry *e = (slot != 0u)
                                   ? (struct res_slot_entry *)core_slot_pool_at(p, slot) : NULL;
    if (!e) return 0ull;
    int added_res = core_resource_prepare_obj(res, p->slot_kind, obj);
    uint8_t flags = meta->res_flags | (added_res ? BS_CORE_RF_RESIDENT : 0u);
    uint32_t bslot = (p->slot_kind == BS_CORE_SLOT_TEXTURE) ? slot : 0u;
    uint32_t bgen  = 0u;
    bs_lock_t *lk = &res->slot_locks[slot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    uint32_t s0  = res_seq_begin_locked(e);
    uint32_t gen = e->gen + 1u;
    if (gen == 0u) gen = 1u;
    bgen             = (bslot != 0u) ? gen : 0u;
    e->obj           = [obj retain];
    e->bindless_slot = bslot;
    e->bindless_gen  = bgen;
    __atomic_store_n(&e->gen, gen, __ATOMIC_RELAXED);
    __atomic_store_n(&e->alive, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&e->parent_slot, meta->parent_slot, __ATOMIC_RELAXED);
    __atomic_store_n(&e->gpu_id, meta->gpu_id, __ATOMIC_RELAXED);
    __atomic_store_n(&e->byte_len, meta->byte_len, __ATOMIC_RELAXED);
    __atomic_store_n(&e->cpu_ptr, meta->cpu_ptr, __ATOMIC_RELAXED);
    __atomic_store_n(&e->tex_kind, meta->tex_kind, __ATOMIC_RELAXED);
    __atomic_store_n(&e->tex_dtype, meta->tex_dtype, __ATOMIC_RELAXED);
    __atomic_store_n(&e->res_flags, flags, __ATOMIC_RELAXED);
    res_seq_end_locked(e, s0);
    bs_lock_unlock(lk);
    core_resource_commit_install(res, p->slot_kind, bslot, bgen, obj, nil, 0u);
    return ((uint64_t)gen << 32) | (uint64_t)slot;
}

static id NS_RETURNS_RETAINED res_pool_copy_obj(const bs_core_res_t *res,
                                                const core_slot_pool_t *p,
                                                uint64_t raw) {
    uint32_t slot = (uint32_t)(raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(raw >> 32);
    const struct res_slot_entry *e = (res && gen != 0u)
                                         ? (const struct res_slot_entry *)core_slot_pool_at(p, slot)
                                         : NULL;
    if (!e) return nil;
    bs_lock_t *lk = (bs_lock_t *)&res->slot_locks[slot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    id obj = (e->gen == gen && e->obj) ? [e->obj retain] : nil;
    bs_lock_unlock(lk);
    return obj;
}

static int res_pool_get_meta(const bs_core_res_t *res, const core_slot_pool_t *p,
                             uint64_t raw, bs_core_res_meta_t *out) {
    if (!out) return 0;
    uint32_t slot = (uint32_t)(raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(raw >> 32);
    const struct res_slot_entry *e = (res && gen != 0u)
                                         ? (const struct res_slot_entry *)core_slot_pool_at(p, slot)
                                         : NULL;
    if (!e) {
        (void)bs_mem_zero(NULL, out, sizeof(*out));
        return 0;
    }
    for (;;) {
        uint32_t s0 = __atomic_load_n(&e->seq, __ATOMIC_ACQUIRE);
        if (__builtin_expect((s0 & 1u) != 0u, 0)) continue;
        uint32_t egen   = __atomic_load_n(&e->gen, __ATOMIC_RELAXED);
        uint8_t  alive  = __atomic_load_n(&e->alive, __ATOMIC_RELAXED);
        uint64_t gpu_id = __atomic_load_n(&e->gpu_id, __ATOMIC_RELAXED);
        uint64_t blen   = __atomic_load_n(&e->byte_len, __ATOMIC_RELAXED);
        void    *cpu    = __atomic_load_n(&e->cpu_ptr, __ATOMIC_RELAXED);
        uint32_t pslot  = __atomic_load_n(&e->parent_slot, __ATOMIC_RELAXED);
        uint8_t  tk     = __atomic_load_n(&e->tex_kind, __ATOMIC_RELAXED);
        uint8_t  dt     = __atomic_load_n(&e->tex_dtype, __ATOMIC_RELAXED);
        uint8_t  rf     = __atomic_load_n(&e->res_flags, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s1 = __atomic_load_n(&e->seq, __ATOMIC_RELAXED);
        if (__builtin_expect(s0 == s1, 1)) {
            if (__builtin_expect(egen == gen && alive != 0u, 1)) {
                out->gpu_id      = gpu_id;
                out->byte_len    = blen;
                out->cpu_ptr     = cpu;
                out->parent_slot = pslot;
                out->tex_kind    = tk;
                out->tex_dtype   = dt;
                out->res_flags   = rf;
                return 1;
            }
            (void)bs_mem_zero(NULL, out, sizeof(*out));
            return 0;
        }
    }
}

static void res_pool_destroy_handle(bs_core_res_t *res, core_slot_pool_t *p,
                                    uint64_t raw, uint64_t retire_serial) {
    uint32_t slot = (uint32_t)(raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(raw >> 32);
    struct res_slot_entry *e = (res && gen != 0u)
                                   ? (struct res_slot_entry *)core_slot_pool_at(p, slot) : NULL;
    if (!e) return;
    id old_obj = nil;
    uint32_t bslot = 0u, bgen = 0u;
    uint64_t old_bytes = 0ull;
    bs_lock_t *lk = &res->slot_locks[slot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj != nil) {
        uint32_t s0      = res_seq_begin_locked(e);
        old_obj          = e->obj;
        old_bytes        = (p == &res->buffers) ? e->byte_len : 0ull;
        bslot            = e->bindless_slot;
        bgen             = e->bindless_gen;
        e->obj           = nil;
        e->bindless_slot = 0u;
        e->bindless_gen  = 0u;
        __atomic_store_n(&e->alive, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&e->gen, (gen + 1u == 0u) ? 1u : (gen + 1u), __ATOMIC_RELAXED);
        __atomic_store_n(&e->parent_slot, 0u, __ATOMIC_RELAXED);
        __atomic_store_n(&e->gpu_id, 0ull, __ATOMIC_RELAXED);
        __atomic_store_n(&e->byte_len, 0ull, __ATOMIC_RELAXED);
        __atomic_store_n(&e->cpu_ptr, NULL, __ATOMIC_RELAXED);
        __atomic_store_n(&e->tex_kind, BS_CORE_TK_NONE, __ATOMIC_RELAXED);
        __atomic_store_n(&e->tex_dtype, BS_CORE_DT_ANY, __ATOMIC_RELAXED);
        __atomic_store_n(&e->res_flags, 0u, __ATOMIC_RELAXED);
        res_seq_end_locked(e, s0);
    }
    bs_lock_unlock(lk);
    if (old_obj) {
        if (old_bytes > 0ull) {
            if (res->on_res_removed) res->on_res_removed(res->on_res_removed_ctx, old_obj);
            res_retire_obj_sized(res, old_obj, p->slot_kind, bslot, bgen, retire_serial, old_bytes);
        } else {
            core_resource_retire_destroyed(res, p->slot_kind, bslot, bgen, old_obj, retire_serial);
        }
        [old_obj release];
        core_slot_pool_free(p, slot);
    }
}

bs_buf_id core_resource_install_buf(bs_core_res_t *res, id<MTLBuffer> buf) {
    bs_buf_id out = { 0ull };
    if (!res || !buf) return out;
    bs_core_res_meta_t m = { 0 };
    res_extract_buf_meta(buf, &m);
    out.raw = res_pool_install(res, &res->buffers, buf, &m);
    if (out.raw != 0ull && m.byte_len > 0ull) {
        __atomic_fetch_add(&res->live_buf_bytes, m.byte_len, __ATOMIC_RELAXED);
    }
    return out;
}

bs_tex_id core_resource_install_tex(bs_core_res_t *res, id<MTLTexture> tex) {
    bs_tex_id out = { 0ull };
    if (!res || !tex) return out;
    bs_core_res_meta_t m = { 0 };
    res_extract_tex_meta(tex, &m);
    out.raw = res_pool_install(res, &res->textures, tex, &m);
    return out;
}

bs_smp_id core_resource_install_smp(bs_core_res_t *res, id<MTLSamplerState> smp) {
    bs_smp_id out = { 0ull };
    if (!res || !smp) return out;
    bs_core_res_meta_t m = { 0 };
    res_extract_smp_meta(smp, &m);
    out.raw = res_pool_install(res, &res->samplers, smp, &m);
    return out;
}

id<MTLBuffer> NS_RETURNS_RETAINED core_resource_copy_buf(const bs_core_res_t *res, bs_buf_id buf_id) {
    return (id<MTLBuffer>)res_pool_copy_obj(res, res ? &res->buffers : NULL, buf_id.raw);
}

id<MTLBuffer> NS_RETURNS_RETAINED core_resource_copy_buf_mapped(const bs_core_res_t *res,
                                                                bs_buf_id buf_id,
                                                                void **out_cpu,
                                                                uint64_t *out_len) {
    if (out_cpu) *out_cpu = NULL;
    if (out_len) *out_len = 0ull;
    uint32_t slot = (uint32_t)(buf_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(buf_id.raw >> 32);
    const struct res_slot_entry *e = (res && gen != 0u)
                                         ? (const struct res_slot_entry *)core_slot_pool_at(&res->buffers, slot)
                                         : NULL;
    if (!e) return nil;
    bs_lock_t *lk = (bs_lock_t *)&res->slot_locks[slot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    id<MTLBuffer> obj = (e->gen == gen && e->obj) ? [(id<MTLBuffer>)e->obj retain] : nil;
    void    *cpu = obj ? e->cpu_ptr  : NULL;
    uint64_t len = obj ? e->byte_len : 0ull;
    bs_lock_unlock(lk);
    if (out_cpu) *out_cpu = cpu;
    if (out_len) *out_len = len;
    return obj;
}

id<MTLTexture> NS_RETURNS_RETAINED core_resource_copy_tex(const bs_core_res_t *res, bs_tex_id tex_id) {
    return (id<MTLTexture>)res_pool_copy_obj(res, res ? &res->textures : NULL, tex_id.raw);
}

id<MTLSamplerState> NS_RETURNS_RETAINED core_resource_copy_smp(const bs_core_res_t *res, bs_smp_id smp_id) {
    return (id<MTLSamplerState>)res_pool_copy_obj(res, res ? &res->samplers : NULL, smp_id.raw);
}

void core_resource_tex_set_view_parent(bs_core_res_t *res, bs_tex_id view_id, bs_tex_id parent_id) {
    uint32_t vslot = (uint32_t)(view_id.raw & 0xFFFFFFFFull);
    uint32_t vgen  = (uint32_t)(view_id.raw >> 32);
    uint32_t pslot = (uint32_t)(parent_id.raw & 0xFFFFFFFFull);
    struct res_slot_entry *ve = (res && vgen != 0u)
                                    ? (struct res_slot_entry *)core_slot_pool_at(&res->textures, vslot) : NULL;
    const struct res_slot_entry *pe = res ? (const struct res_slot_entry *)core_slot_pool_at(&res->textures, pslot) : NULL;
    if (!ve || !pe) return;
    uint8_t pfl = __atomic_load_n(&pe->res_flags, __ATOMIC_RELAXED);
    bs_lock_t *lk = &res->slot_locks[vslot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (ve->gen == vgen) {
        uint32_t s0 = res_seq_begin_locked(ve);
        __atomic_store_n(&ve->parent_slot, pslot, __ATOMIC_RELAXED);
        if (pfl & BS_CORE_RF_WRITTEN) {
            __atomic_fetch_or(&ve->res_flags, BS_CORE_RF_WRITTEN, __ATOMIC_RELAXED);
        }
        res_seq_end_locked(ve, s0);
    }
    bs_lock_unlock(lk);
}

void core_resource_tex_mark_written(bs_core_res_t *res, bs_tex_id tex_id) {
    uint32_t slot = (uint32_t)(tex_id.raw & 0xFFFFFFFFull);
    struct res_slot_entry *e = res ? (struct res_slot_entry *)core_slot_pool_at(&res->textures, slot) : NULL;
    if (!e) return;
    constexpr uint8_t kMark = (BS_CORE_RF_WRITTEN | BS_CORE_RF_PROBE_DIRTY);
    if ((__atomic_load_n(&e->res_flags, __ATOMIC_RELAXED) & kMark) != kMark) {
        __atomic_fetch_or(&e->res_flags, kMark, __ATOMIC_RELAXED);
    }
    uint32_t pslot = __atomic_load_n(&e->parent_slot, __ATOMIC_RELAXED);
    struct res_slot_entry *pe = (pslot > 0u)
                                    ? (struct res_slot_entry *)core_slot_pool_at(&res->textures, pslot) : NULL;
    if (pe && (__atomic_load_n(&pe->res_flags, __ATOMIC_RELAXED) & kMark) != kMark) {
        __atomic_fetch_or(&pe->res_flags, kMark, __ATOMIC_RELAXED);
    }
}

void core_resource_tex_mark_shader_write(bs_core_res_t *res, bs_tex_id tex_id, uint8_t flags) {
    uint32_t slot = (uint32_t)(tex_id.raw & 0xFFFFFFFFull);
    constexpr uint8_t kNeed = (BS_CORE_RF_IEEE_FLOAT | BS_CORE_RF_SHADER_WRITE);
    if (!res || (flags & (kNeed | BS_CORE_RF_PROBE_DIRTY)) != kNeed) return;
    struct res_slot_entry *e = (struct res_slot_entry *)core_slot_pool_at(&res->textures, slot);
    if (!e) return;
    __atomic_fetch_or(&e->res_flags, BS_CORE_RF_PROBE_DIRTY, __ATOMIC_RELAXED);
}

int core_resource_tex_is_written(const bs_core_res_t *res, uint8_t flags, uint32_t opt_parent_slot) {
    if (!(flags & BS_CORE_RF_PRIVATE) || (flags & BS_CORE_RF_WRITTEN)) return 1;
    if (res && opt_parent_slot > 0u) {
        const struct res_slot_entry *pe =
            (const struct res_slot_entry *)core_slot_pool_at(&res->textures, opt_parent_slot);
        if (pe && (__atomic_load_n(&pe->res_flags, __ATOMIC_RELAXED) & BS_CORE_RF_WRITTEN)) return 1;
    }
    return 0;
}

void core_resource_buf_mark_written(bs_core_res_t *res, bs_buf_id buf_id) {
    uint32_t slot = (uint32_t)(buf_id.raw & 0xFFFFFFFFull);
    struct res_slot_entry *e = res ? (struct res_slot_entry *)core_slot_pool_at(&res->buffers, slot) : NULL;
    if (!e) return;
    __atomic_fetch_or(&e->res_flags, BS_CORE_RF_WRITTEN, __ATOMIC_RELAXED);
}

int core_resource_tex_swap_backing(bs_core_res_t *res, bs_tex_id tex_id,
                                   id<MTLTexture> expected_tex, id<MTLTexture> replacement_tex) {
    uint32_t slot = (uint32_t)(tex_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(tex_id.raw >> 32);
    struct res_slot_entry *e = (res && gen != 0u && expected_tex && replacement_tex)
                                   ? (struct res_slot_entry *)core_slot_pool_at(&res->textures, slot) : NULL;
    if (!e) return 0;
    id old_obj = nil;
    uint32_t bslot = 0u, bgen = 0u;
    int swapped = 0;
    bs_lock_t *lk = &res->slot_locks[slot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj == expected_tex) {
        uint32_t s0 = res_seq_begin_locked(e);
        old_obj   = e->obj;
        e->obj    = [replacement_tex retain];
        __atomic_store_n(&e->gpu_id, replacement_tex.gpuResourceID._impl, __ATOMIC_RELAXED);
        bslot     = e->bindless_slot;
        bgen      = e->bindless_gen;
        res_seq_end_locked(e, s0);
        swapped   = 1;
    }
    bs_lock_unlock(lk);
    if (swapped) {
        [old_obj release];
        if (bslot > 0u) res_bindless_update(res, bslot, bgen, replacement_tex);
    }
    return swapped;
}

int core_resource_tex_try_claim_probe(bs_core_res_t *res, bs_tex_id tex_id) {
    uint32_t slot = (uint32_t)(tex_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(tex_id.raw >> 32);
    struct res_slot_entry *e = (res && gen != 0u)
                                   ? (struct res_slot_entry *)core_slot_pool_at(&res->textures, slot) : NULL;
    if (!e) return 0;
    constexpr uint8_t kWant = (BS_CORE_RF_PROBE_DIRTY | BS_CORE_RF_IEEE_FLOAT);
    if ((__atomic_load_n(&e->res_flags, __ATOMIC_RELAXED) & kWant) != kWant) {
        return 0;
    }
    bs_lock_t *lk = &res->slot_locks[slot & (CORE_RES_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    id<MTLTexture> tex = (e->gen == gen) ? (id<MTLTexture>)e->obj : nil;
    uint8_t rf = __atomic_load_n(&e->res_flags, __ATOMIC_RELAXED);
    id<MTLHeap> heap = tex ? tex.heap : nil;
    int is_aliased_heap = (heap != nil && (heap.type == MTLHeapTypePlacement || [tex isAliasable])) ? 1 : 0;
    int ok = (tex != nil && (rf & kWant) == kWant &&
              (rf & BS_CORE_RF_MEMORYLESS) == 0u && !is_aliased_heap &&
              tex.sampleCount == 1u && tex.textureType != MTLTextureTypeTextureBuffer &&
              (tex.usage & (MTLTextureUsageRenderTarget | MTLTextureUsageShaderWrite)) != 0u);
    if (ok || is_aliased_heap) {
        __atomic_fetch_and(&e->res_flags, (uint8_t)~BS_CORE_RF_PROBE_DIRTY, __ATOMIC_RELAXED);
    }
    bs_lock_unlock(lk);
    return ok;
}

int core_resource_next_written_tex(bs_core_res_t *res, uint32_t *cursor, bs_tex_id *out_tex_id) {
    if (!res || !cursor || !out_tex_id) return 0;
    uint32_t limit = core_slot_pool_high_water(&res->textures);
    if (limit <= 1u) return 0;
    uint32_t max_s = limit - 1u;
    uint32_t s = (*cursor >= 1u && *cursor <= max_s) ? *cursor : 1u;
    for (uint32_t step = 0u; step < max_s; step++) {
        const struct res_slot_entry *e =
            (const struct res_slot_entry *)core_slot_pool_at(&res->textures, s);
        uint32_t gen = e ? __atomic_load_n(&e->gen, __ATOMIC_RELAXED) : 0u;
        if (gen != 0u) {
            bs_tex_id cand = { ((uint64_t)gen << 32) | (uint64_t)s };
            if (core_resource_tex_try_claim_probe(res, cand)) {
                *out_tex_id = cand;
                *cursor     = (s < max_s) ? (s + 1u) : 1u;
                return 1;
            }
        }
        s = (s < max_s) ? (s + 1u) : 1u;
    }
    *cursor = 1u;
    return 0;
}

/* ============================================================================
 * Boot / Teardown & Accessors
 * ============================================================================ */

static int res_init_guard_pack(bs_core_res_t *res) {
    MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
    if (!td) return 0;
    td.textureType      = MTLTextureType2D;
    td.pixelFormat      = MTLPixelFormatRGBA8Unorm;
    td.width            = 1u;
    td.height           = 1u;
    td.mipmapLevelCount = 1u;
    td.usage            = MTLTextureUsageShaderRead;
    td.storageMode      = MTLStorageModeShared;
    res->placeholder_tex = [res->device newTextureWithDescriptor:td];
    [td release];
    if (!res->placeholder_tex) return 0;
    uint32_t px = 0xFFFFFFFFu;
    [res->placeholder_tex replaceRegion:MTLRegionMake2D(0, 0, 1, 1)
                            mipmapLevel:0
                              withBytes:&px
                            bytesPerRow:4];

    res->guard_buf = [res->device newBufferWithLength:CORE_RES_GUARD_BYTES
                                              options:MTLResourceStorageModeShared];
    if (!res->guard_buf) return 0;
    (void)bs_mem_zero(NULL, core_resource_buf_contents(res->guard_buf), CORE_RES_GUARD_BYTES);

    MTLSamplerDescriptor *dsd = [[MTLSamplerDescriptor alloc] init];
    if (!dsd) return 0;
    dsd.minFilter              = MTLSamplerMinMagFilterLinear;
    dsd.magFilter              = MTLSamplerMinMagFilterLinear;
    dsd.mipFilter              = MTLSamplerMipFilterLinear;
    dsd.sAddressMode           = MTLSamplerAddressModeClampToEdge;
    dsd.tAddressMode           = MTLSamplerAddressModeClampToEdge;
    dsd.rAddressMode           = MTLSamplerAddressModeClampToEdge;
    dsd.supportArgumentBuffers = YES;
    res->default_sampler = [res->device newSamplerStateWithDescriptor:dsd];
    [dsd release];
    if (!res->default_sampler) {
        bs_nibbler_fault(res->nibbler, "core.resource", BS_NIB_LEVEL_ERROR,
                         "default_sampler_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "kind", BS_CORE_SLOT_SAMPLER);
        return 0;
    }

    res->placeholder_tex_rid = res->placeholder_tex.gpuResourceID._impl;
    res->guard_buf_addr      = (uint64_t)res->guard_buf.gpuAddress;
    res->guard_buf_len       = (uint64_t)res->guard_buf.length;
    res->default_sampler_rid = res->default_sampler.gpuResourceID._impl;

    MTLResidencySetDescriptor *rsd = [[MTLResidencySetDescriptor alloc] init];
    if (!rsd) return 0;
    rsd.initialCapacity = 512;
    rsd.label           = @"bs.core.residency";
    NSError *err = nil;
    res->residency = [res->device newResidencySetWithDescriptor:rsd error:&err];
    [rsd release];
    if (!res->residency) {
        bs_nibbler_fault(res->nibbler, "core.resource", BS_NIB_LEVEL_ERROR,
                         "residency_set_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
        return 0;
    }
    bs_lock_lock(&res->residency_lock);
    res_add_root_locked(res, res->placeholder_tex);
    res_add_root_locked(res, res->guard_buf);
    bs_lock_unlock(&res->residency_lock);
    core_resource_commit_residency_if_dirty(res);
    [res->queue addResidencySet:res->residency];
    return 1;
}

static void res_populate_device_caps(id<MTLDevice> dev, bs_core_caps_t *caps) {
    (void)bs_mem_zero(NULL, caps, sizeof(*caps));
    caps->size                  = (uint32_t)sizeof(bs_core_caps_t);
    caps->abi_version           = BS_CORE_ABI_VERSION;
    caps->max_in_flight         = CORE_RES_CAPS_IN_FLIGHT;
    caps->max_buffer_slots      = CORE_SLOT_POOL_MAX_SLOTS;
    caps->max_texture_slots     = CORE_SLOT_POOL_MAX_SLOTS;
    caps->max_pso_slots         = CORE_SLOT_POOL_MAX_SLOTS;
    caps->max_compute_pso_slots = CORE_SLOT_POOL_MAX_SLOTS;
    caps->max_sampler_slots     = CORE_SLOT_POOL_MAX_SLOTS;
    caps->max_ds_slots          = CORE_SLOT_POOL_MAX_SLOTS;
    core_resource_populate_hw_scope(dev, caps);
}

bs_core_res_t *core_res_slots_create(id<MTLDevice> device,
                                     id<MTL4CommandQueue> queue,
                                     bs_core_sync_t *sync,
                                     bs_nibbler_t *nibbler) {
    if (!device || !queue || !sync) return NULL;
    bs_core_res_t *res = (bs_core_res_t *)bs_mem_host_alloc(NULL, sizeof(*res), 128u);
    if (!res) return NULL;
    (void)bs_mem_zero(NULL, res, sizeof(*res));
    res->device         = [device retain];
    res->queue          = [queue retain];
    res->sync           = sync;
    res->nibbler        = nibbler;
    res->residency_lock = (bs_lock_t)BS_LOCK_INIT;
    res_populate_device_caps(device, &res->caps);
    for (uint32_t i = 0u; i < CORE_RES_SLOT_STRIPES; i++) {
        res->slot_locks[i].lock = (bs_lock_t)BS_LOCK_INIT;
    }
    core_slot_pool_init(&res->buffers,  (uint32_t)sizeof(struct res_slot_entry), 8u, BS_CORE_SLOT_BUFFER);
    core_slot_pool_init(&res->textures, (uint32_t)sizeof(struct res_slot_entry), 8u, BS_CORE_SLOT_TEXTURE);
    core_slot_pool_init(&res->samplers, (uint32_t)sizeof(struct res_slot_entry), 6u, BS_CORE_SLOT_SAMPLER);
    int ok = 0;
    @autoreleasepool {
        ok = res_init_guard_pack(res);
    }
    if (!ok) {
        core_res_slots_destroy(res);
        return NULL;
    }
    return res;
}

void core_res_slots_destroy(bs_core_res_t *res) {
    if (!res) return;
    @autoreleasepool {
        core_resource_reap_retired(res, UINT64_MAX);
        res_pool_destroy(res, &res->buffers);
        res_pool_destroy(res, &res->textures);
        res_pool_destroy(res, &res->samplers);
        if (res->residency) {
            if (res->queue) [res->queue removeResidencySet:res->residency];
            [res->residency removeAllAllocations];
            [res->residency release];
            res->residency = nil;
        }
        res_rem_destroy(&res->res_pending_rem);
        res_live_destroy(&res->res_live);
        bs_mem_host_free(NULL, res->res_pending_add.items);
        bs_mem_host_free(NULL, res->res_pending_rem_keys.items);
        bs_mem_host_free(NULL, res->retire_ovf.items);
        [res->bindless_table_buf release];
        bs_mem_host_free(NULL, res->bindless_owner_gen);
        [res->placeholder_tex release];
        [res->guard_buf release];
        [res->default_sampler release];
        [res->queue release];
        [res->device release];
    }
    bs_mem_host_free(NULL, res);
}

void core_res_attach_submodules(bs_core_res_t *res, core_res_heap_t *heap,
                                core_res_rt_t *rt, core_res_io_t *io) {
    if (!res) return;
    res->heap_sub = heap;
    res->rt_sub   = rt;
    res->io_sub   = io;
}

void core_res_attach_assets(bs_core_res_t *res, core_res_assets_t *assets) {
    if (res) res->assets_sub = assets;
}

void core_res_attach_mem(bs_core_res_t *res, core_res_mem_t *mem) {
    if (res) res->mem_sub = mem;
}

void core_res_attach_ml(bs_core_res_t *res, core_res_ml_t *ml) {
    if (res) res->ml_sub = ml;
}

id<MTLDevice> NS_RETURNS_NOT_RETAINED core_res_device(const bs_core_res_t *res) {
    return res ? res->device : nil;
}

id<MTL4CommandQueue> NS_RETURNS_NOT_RETAINED core_res_queue(const bs_core_res_t *res) {
    return res ? res->queue : nil;
}

bs_core_sync_t *core_res_sync(const bs_core_res_t *res) {
    return res ? res->sync : NULL;
}

bs_nibbler_t *core_res_nibbler(const bs_core_res_t *res) {
    return res ? res->nibbler : NULL;
}

core_res_heap_t *core_res_heap_sub(const bs_core_res_t *res) {
    return res ? res->heap_sub : NULL;
}

core_res_rt_t *core_res_rt_sub(const bs_core_res_t *res) {
    return res ? res->rt_sub : NULL;
}

core_res_io_t *core_res_io_sub(const bs_core_res_t *res) {
    return res ? res->io_sub : NULL;
}

core_res_assets_t *core_res_assets_sub(const bs_core_res_t *res) {
    return res ? res->assets_sub : NULL;
}

core_res_mem_t *core_res_mem_sub(const bs_core_res_t *res) {
    return res ? res->mem_sub : NULL;
}

core_res_ml_t *core_res_ml_sub(const bs_core_res_t *res) {
    return res ? res->ml_sub : NULL;
}

void core_resource_set_removed_cb(bs_core_res_t *res, core_resource_removed_cb_t cb, void *user_ctx) {
    if (!res) return;
    res->on_res_removed     = cb;
    res->on_res_removed_ctx = user_ctx;
}

void core_resource_set_zero_dim_cb(bs_core_res_t *res, core_resource_zero_dim_cb_t cb, void *user_ctx) {
    if (!res) return;
    res->zero_dim_cb  = cb;
    res->zero_dim_ctx = user_ctx;
}

void core_res_report_zero_dim(const bs_core_res_t *res, int is_tex,
                              uint32_t w, uint32_t h, const char *op) {
    if (res && res->zero_dim_cb) {
        res->zero_dim_cb(res->zero_dim_ctx, is_tex, w, h, op);
    }
}

void core_resource_or_cap_flags(bs_core_res_t *res, uint32_t flags) {
    if (res) (void)__atomic_fetch_or(&res->caps.flags, flags, __ATOMIC_RELEASE);
}

void core_res_slots_get_caps(const bs_core_res_t *res, bs_core_caps_t *out_caps) {
    if (!out_caps) return;
    if (!res) { (void)bs_mem_zero(NULL, out_caps, sizeof(*out_caps)); return; }
    *out_caps                           = res->caps;
    out_caps->flags                     = __atomic_load_n(&res->caps.flags, __ATOMIC_ACQUIRE);
    out_caps->hw_scope.max_tensor_rank  = (out_caps->flags & BS_CORE_CAP_TENSOR) ? 16u : 0u;
}

bs_core_caps_t *core_res_slots_caps_mut(bs_core_res_t *res) {
    return res ? &res->caps : NULL;
}

void core_resource_set_sparse_hooks(bs_core_res_t *res,
                                    bs_lock_t *queue_lock,
                                    core_resource_sparse_post_cb_t post_cb,
                                    void *post_ctx) {
    if (!res) return;
    res->sparse_queue_lock = queue_lock;
    res->sparse_post_cb    = post_cb;
    res->sparse_post_ctx   = post_ctx;
}

void core_res_get_sparse_hooks(const bs_core_res_t *res,
                               bs_lock_t **out_queue_lock,
                               core_resource_sparse_post_cb_t *out_post_cb,
                               void **out_post_ctx) {
    if (out_queue_lock) *out_queue_lock = res ? res->sparse_queue_lock : NULL;
    if (out_post_cb)    *out_post_cb    = res ? res->sparse_post_cb    : NULL;
    if (out_post_ctx)   *out_post_ctx   = res ? res->sparse_post_ctx   : NULL;
}

uint64_t core_resource_guard_buf_addr(const bs_core_res_t *res) {
    return res ? res->guard_buf_addr : 0ull;
}

uint64_t core_resource_guard_buf_len(const bs_core_res_t *res) {
    return res ? res->guard_buf_len : 0ull;
}

uint64_t core_resource_placeholder_tex_rid(const bs_core_res_t *res) {
    return res ? res->placeholder_tex_rid : 0ull;
}

uint64_t core_resource_default_sampler_rid(const bs_core_res_t *res) {
    return res ? res->default_sampler_rid : 0ull;
}

uint64_t core_resource_bindless_addr(const bs_core_res_t *res) {
    if (!res) return 0ull;
    if (__atomic_load_n(&res->bindless_active, __ATOMIC_ACQUIRE) && res->bindless_gpu_addr != 0ull) {
        return res->bindless_gpu_addr;
    }
    return res->guard_buf_addr;
}

int core_resource_bindless_is_active(const bs_core_res_t *res) {
    return res ? __atomic_load_n(&res->bindless_active, __ATOMIC_ACQUIRE) : 0;
}

const void *core_resource_residency_token(const bs_core_res_t *res) {
    return (res && res->residency) ? (const void *)res->residency : NULL;
}

void core_resource_get_health(const bs_core_res_t *res, bs_core_res_health_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!res) return;
    for (uint32_t i = 0u; i < CORE_RES_KIND_CAP; i++) {
        out->live_by_kind[i] = __atomic_load_n(&res->live_by_kind[i], __ATOMIC_RELAXED);
    }
    out->live_iosurf_tex         = __atomic_load_n(&res->live_iosurf_tex, __ATOMIC_RELAXED);
    out->live_objects            = __atomic_load_n(&res->live_objects, __ATOMIC_RELAXED);
    out->residency_commits       = __atomic_load_n(&res->residency_commits, __ATOMIC_RELAXED);
    out->objects_retired         = __atomic_load_n(&res->objects_retired, __ATOMIC_RELAXED);
    out->assets_installed        = __atomic_load_n(&res->assets_installed, __ATOMIC_RELAXED);
    out->stale_installs_rejected = __atomic_load_n(&res->stale_installs_rejected, __ATOMIC_RELAXED);
    out->live_buf_bytes          = __atomic_load_n(&res->live_buf_bytes, __ATOMIC_RELAXED);
    bs_lock_t *lk = (bs_lock_t *)&res->residency_lock;
    bs_lock_lock(lk);
    out->retire_pending = res->retire_tail - res->retire_head;
    out->retire_ovf     = (uint32_t)res->retire_ovf.count;
    out->residency_live = (uint32_t)res->res_live.live;
    bs_lock_unlock(lk);
}

static void res_pool_scan_range(const bs_core_res_t *res, const core_slot_pool_t *p,
                                uint32_t *out_first, uint32_t *out_last) {
    uint32_t first = 0u, last = 0u;
    if (res && p) {
        uint32_t hw = core_slot_pool_high_water(p);
        for (uint32_t s = 1u; s < hw; s++) {
            const struct res_slot_entry *e =
                (const struct res_slot_entry *)core_slot_pool_at(p, s);
            if (!e) continue;
            bs_lock_t *lk = (bs_lock_t *)&res->slot_locks[s & (CORE_RES_SLOT_STRIPES - 1u)].lock;
            bs_lock_lock(lk);
            int alive = (e->obj != nil) ? 1 : 0;
            bs_lock_unlock(lk);
            if (alive) {
                if (first == 0u) first = s;
                last = s;
            }
        }
    }
    *out_first = first;
    *out_last  = last;
}

void core_resource_scan_live_ranges(const bs_core_res_t *res,
                                    uint32_t first_slot[20],
                                    uint32_t last_slot[20]) {
    if (!first_slot || !last_slot) return;
    (void)bs_mem_zero(NULL, first_slot, 20u * sizeof(uint32_t));
    (void)bs_mem_zero(NULL, last_slot,  20u * sizeof(uint32_t));
    if (!res) return;
    if (__atomic_load_n(&res->live_by_kind[BS_CORE_SLOT_BUFFER], __ATOMIC_RELAXED) > 0u) {
        res_pool_scan_range(res, &res->buffers,
                            &first_slot[BS_CORE_SLOT_BUFFER], &last_slot[BS_CORE_SLOT_BUFFER]);
    }
    if (__atomic_load_n(&res->live_by_kind[BS_CORE_SLOT_TEXTURE], __ATOMIC_RELAXED) > 0u) {
        res_pool_scan_range(res, &res->textures,
                            &first_slot[BS_CORE_SLOT_TEXTURE], &last_slot[BS_CORE_SLOT_TEXTURE]);
    }
    if (__atomic_load_n(&res->live_by_kind[BS_CORE_SLOT_SAMPLER], __ATOMIC_RELAXED) > 0u) {
        res_pool_scan_range(res, &res->samplers,
                            &first_slot[BS_CORE_SLOT_SAMPLER], &last_slot[BS_CORE_SLOT_SAMPLER]);
    }
}

/* ============================================================================
 * Internal Pool Bridges for bs_core_resource.m Contract Vtables
 * ============================================================================ */

int core_res_pool_get_buf_meta(const bs_core_res_t *res, bs_buf_id buf_id,
                               bs_core_res_meta_t *out) {
    return res_pool_get_meta(res, res ? &res->buffers : NULL, buf_id.raw, out);
}

int core_res_pool_get_tex_meta(const bs_core_res_t *res, bs_tex_id tex_id,
                               bs_core_res_meta_t *out) {
    return res_pool_get_meta(res, res ? &res->textures : NULL, tex_id.raw, out);
}

int core_res_pool_get_smp_meta(const bs_core_res_t *res, bs_smp_id smp_id,
                               bs_core_res_meta_t *out) {
    return res_pool_get_meta(res, res ? &res->samplers : NULL, smp_id.raw, out);
}

void core_res_pool_destroy_buf(bs_core_res_t *res, bs_buf_id buf_id, uint64_t retire_serial) {
    res_pool_destroy_handle(res, res ? &res->buffers : NULL, buf_id.raw, retire_serial);
}

void core_res_pool_destroy_tex(bs_core_res_t *res, bs_tex_id tex_id, uint64_t retire_serial) {
    res_pool_destroy_handle(res, res ? &res->textures : NULL, tex_id.raw, retire_serial);
}

void core_res_pool_destroy_smp(bs_core_res_t *res, bs_smp_id smp_id, uint64_t retire_serial) {
    res_pool_destroy_handle(res, res ? &res->samplers : NULL, smp_id.raw, retire_serial);
}
