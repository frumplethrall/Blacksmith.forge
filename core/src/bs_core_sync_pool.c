/*
 * Blacksmith/core/src/bs_core_sync_pool.c
 * Core Lane 1 (rank 0): Pure-C23 dynamically growable geometric-slab handle pool.
 *
 * Zero Objective-C, zero Metal, zero mutable globals; 100% Bellows host memory & locks.
 */
#include "bs_core_sync_pool.h"
#include "bs_bellows_mem_ops.h"
#include <stddef.h>

void core_slot_pool_init(core_slot_pool_t *p, uint32_t elem_size,
                         uint32_t base_shift, uint32_t slot_kind) {
    if (!p) return;
    (void)bs_mem_zero(NULL, p, sizeof(*p));
    if (base_shift < 4u)  base_shift = 4u;
    if (base_shift > 16u) base_shift = 16u;
    p->elem_size  = elem_size;
    p->base_shift = base_shift;
    p->next_fresh = 1u;
    p->slot_kind  = slot_kind;
    p->alloc_lock = (bs_lock_t)BS_LOCK_INIT;
}

void core_slot_pool_destroy(core_slot_pool_t *p) {
    if (!p) return;
    for (uint32_t i = 0u; i < CORE_SLOT_POOL_MAX_SLABS; i++) {
        void *slab = p->slabs[i];
        p->slabs[i] = NULL;
        bs_mem_host_free(NULL, slab);
    }
    bs_mem_host_free(NULL, p->free_stack);
    p->free_stack = NULL;
    p->free_cap   = 0u;
    p->free_top   = 0u;
    p->cap        = 0u;
    p->next_fresh = 1u;
}

static int pool_grow_slab_locked(core_slot_pool_t *p, uint32_t slot) {
    uint32_t slab_idx   = 0u;
    uint32_t slab_elems = 0u;
    uint32_t new_cap    = 0u;
    if (p->cap == 0u) {
        slab_idx   = 0u;
        slab_elems = 1u << p->base_shift;
        new_cap    = slab_elems;
    } else {
        uint32_t q = slot >> p->base_shift;
        slab_idx   = 32u - (uint32_t)__builtin_clz(q);
        uint32_t sh = p->base_shift + slab_idx;
        if (slab_idx >= CORE_SLOT_POOL_MAX_SLABS || sh > 28u) return 0;
        slab_elems = 1u << (sh - 1u);
        new_cap    = 1u << sh;
    }
    if (slab_idx >= CORE_SLOT_POOL_MAX_SLABS || new_cap > CORE_SLOT_POOL_MAX_SLOTS) return 0;
    void *mem = bs_mem_host_calloc(NULL, slab_elems, p->elem_size);
    if (!mem) return 0;
    __atomic_store_n(&p->slabs[slab_idx], mem, __ATOMIC_RELEASE);
    __atomic_store_n(&p->cap, new_cap, __ATOMIC_RELEASE);
    return 1;
}

uint32_t core_slot_pool_alloc(core_slot_pool_t *p) {
    if (!p || p->elem_size == 0u) return 0u;
    uint32_t slot = 0u;
    bs_lock_lock(&p->alloc_lock);
    if (p->free_top > 0u) {
        slot = p->free_stack[--p->free_top];
    } else if (p->next_fresh < CORE_SLOT_POOL_MAX_SLOTS) {
        uint32_t cand = p->next_fresh;
        if (cand < p->cap || pool_grow_slab_locked(p, cand)) {
            slot = cand;
            __atomic_store_n(&p->next_fresh, cand + 1u, __ATOMIC_RELEASE);
        }
    }
    bs_lock_unlock(&p->alloc_lock);
    return slot;
}

void core_slot_pool_free(core_slot_pool_t *p, uint32_t slot) {
    if (!p || slot == 0u) return;
    bs_lock_lock(&p->alloc_lock);
    if (slot < p->next_fresh) {
        if (p->free_top >= p->free_cap) {
            uint32_t ncap = (p->free_cap == 0u) ? (1u << p->base_shift) : (p->free_cap * 2u);
            if (ncap > CORE_SLOT_POOL_MAX_SLOTS) ncap = CORE_SLOT_POOL_MAX_SLOTS;
            if (ncap > p->free_cap) {
                uint32_t *grown = (uint32_t *)bs_mem_host_realloc(
                    NULL, p->free_stack, (uint64_t)ncap * sizeof(uint32_t), 16u);
                if (grown) {
                    p->free_stack = grown;
                    p->free_cap   = ncap;
                }
            }
        }
        if (p->free_stack && p->free_top < p->free_cap) {
            p->free_stack[p->free_top++] = slot;
        }
    }
    bs_lock_unlock(&p->alloc_lock);
}

void *core_slot_pool_at(const core_slot_pool_t *p, uint32_t slot) {
    if (!p || slot == 0u) return NULL;
    uint32_t cap = __atomic_load_n(&p->cap, __ATOMIC_ACQUIRE);
    if (slot >= cap) return NULL;
    uint32_t q        = slot >> p->base_shift;
    uint32_t slab_idx = (q == 0u) ? 0u : (32u - (uint32_t)__builtin_clz(q));
    uint32_t offset   = (slab_idx == 0u) ? slot : (slot - (1u << (p->base_shift + slab_idx - 1u)));
    /* pool_grow_slab_locked stores slabs[slab_idx] before releasing cap, so relaxed is ordered. */
    uint8_t *base     = (uint8_t *)__atomic_load_n(&p->slabs[slab_idx], __ATOMIC_RELAXED);
    return base ? (void *)(base + (size_t)offset * (size_t)p->elem_size) : NULL;
}

uint32_t core_slot_pool_high_water(const core_slot_pool_t *p) {
    return p ? __atomic_load_n(&p->next_fresh, __ATOMIC_ACQUIRE) : 1u;
}
