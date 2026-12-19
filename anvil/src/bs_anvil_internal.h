/*
 * Blacksmith/anvil/src/bs_anvil_internal.h
 * Private intra-box declarations shared strictly between bs_anvil.c and bs_anvil_stream.c.
 * NEVER included outside anvil/src/.
 */
#ifndef BS_ANVIL_INTERNAL_H
#define BS_ANVIL_INTERNAL_H

#include "bs_anvil_cast_contract.h"
#include "bs_anvil.h"
#include "bs_bellows_lock.h"
#include "bs_nibbler.h"
#include "bs_core_command_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"

#include <stddef.h>
#include <stdint.h>

typedef struct anvil_heap_res {
    uint8_t  is_tex;
    uint8_t  pad_[7];
    uint64_t handle_raw;
} anvil_heap_res_t;

/* 32-byte cache-packed P3b texture slot (4 slots per 128B Apple Silicon cache line). */
typedef struct anvil_tex_slot {
    uint32_t seq;      /* per-slot seqlock */
    uint16_t w;
    uint16_t h;
    uint16_t fmt;
    uint16_t rev_slot; /* logical slot currently owning physical backing == index */
    uint8_t  mips;
    uint8_t  samples;
    uint8_t  flags;
    uint8_t  _pad;
    uint64_t map;      /* (gen << 32) | phys */
    uint64_t tid;      /* bs_tex_id.raw */
} anvil_tex_slot_t;

_Static_assert(sizeof(anvil_tex_slot_t) == 32u, "anvil_tex_slot_t must remain 32B cache-packed");

struct bs_anvil {
    bs_anvil_deps_t deps;
    bs_anvil_cfg_t  cfg;
    bs_mem_t       *host_mem;

    uint32_t frame_seq;

    /* P3b 1:1 logical -> physical texture permutation + Option A bs_tex_id table (per-slot seqlock) */
    anvil_tex_slot_t slots[BS_ANVIL_MAX_SLOTS];
    uint32_t         max_reg_slot;

    bs_lock_t cleared_lock;
    uint32_t  cleared_slots[256];
    uint32_t  cleared_cnt;
    uint8_t   cleared_overflow;

    /* Atomic TBDR / timeline stats (updated across streams lock-free) */
    uint32_t tbdr_loads_elided;
    uint32_t tbdr_stores_elided;
    uint32_t tbdr_memoryless_tex;
    uint64_t passes_fused;
    uint64_t polish_ops_executed;
    uint64_t streams_merged;
    uint64_t fusion_splits_tbdr;
    uint64_t p3b_swaps;
    uint64_t cross_fmt_bounces;
    uint64_t nib_prev[6];

    /* Lock-protected Option A placement MTLHeap pool via core_memory_contract */
    bs_lock_t         heap_lock;
    bs_heap_id        heap_id;
    uint32_t          heap_storage_mode;
    uint8_t           heap_ready;
    anvil_heap_res_t *heap_res;
    uint32_t          heap_res_cnt;
    uint32_t          heap_res_cap;
};

#endif /* BS_ANVIL_INTERNAL_H */
