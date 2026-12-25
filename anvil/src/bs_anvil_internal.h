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
    uint8_t  pad_[3];
    uint32_t slot;
    uint64_t handle_raw;
} anvil_heap_res_t;

#define ANVIL_TRANS_MAX_ENTRIES    64u
#define ANVIL_TRANS_HEAP_INIT_SIZE (16ull * 1024ull * 1024ull)
#define ANVIL_TRANS_HEAP_MAX_SIZE  (256ull * 1024ull * 1024ull)

typedef struct anvil_trans_entry {
    bs_tex_id tex_id;
    uint64_t  offset;
    uint64_t  size;
    uint64_t  align;
    uint64_t  last_use_seq;
    uint32_t  width;
    uint32_t  height;
    uint32_t  pixel_format;
    uint32_t  mip_levels;
    uint32_t  sample_count;
    uint32_t  usage_flags;
    uint32_t  heap_gen;
    uint16_t  gen_tag;
    uint8_t   in_use;
    uint8_t   scope_flags;
    uint8_t   is_standalone;
    uint8_t   valid;
    uint8_t   pad_[2];
} anvil_trans_entry_t;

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

/* Cold per-slot texture usage/compression/memoryless/upload policy state (kept separate from hot slots[]). */
#define ANVIL_POL_FRAME_USED_PASS     (1u << 0)
#define ANVIL_POL_FRAME_LOAD_OR_STORE (1u << 1)
#define ANVIL_POL_MEMLESS_WRITTEN     (1u << 2)
#define ANVIL_POL_FRAME_UPLOADED      (1u << 3)

typedef struct anvil_tex_policy {
    uint16_t active_usage;
    uint8_t  deferred_usage;
    uint8_t  policy_flags;
    uint8_t  clean_streak;
    uint8_t  frame_state;
    uint8_t  is_compressed;
    uint8_t  upload_streak;
    uint8_t  quiet_streak;
    uint8_t  pad_;
    uint16_t pad2_;
    uint32_t last_pass_frame;
} anvil_tex_policy_t;

_Static_assert(sizeof(anvil_tex_policy_t) == 16u, "anvil_tex_policy_t must remain 16B");

struct bs_anvil {
    bs_anvil_deps_t deps;
    bs_anvil_cfg_t  cfg;
    bs_mem_t       *host_mem;

    uint32_t frame_seq;

    /* P3b 1:1 logical -> physical texture permutation + Option A bs_tex_id table (per-slot seqlock) */
    bs_lock_t          slot_lock;
    anvil_tex_slot_t   slots[BS_ANVIL_MAX_SLOTS];
    anvil_tex_policy_t policy[BS_ANVIL_MAX_SLOTS];
    uint32_t           max_reg_slot;

    bs_lock_t cleared_lock;
    uint32_t  cleared_slots[256];
    uint32_t  cleared_cnt;
    uint8_t   cleared_overflow;

    bs_lock_t pol_track_lock;
    uint32_t  pol_cand_slots[256];
    uint32_t  pol_cand_cnt;
    uint8_t   pol_cand_overflow;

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
    uint32_t pol_lossless_live;
    uint32_t pol_memless_promoted;
    uint32_t pol_memless_demoted;
    uint32_t pol_usage_promotions;
    uint32_t pol_compression_broken;
    uint32_t pol_demote_losses;
    uint64_t fuse_exact_cnt;
    uint64_t fuse_subset_cnt;
    uint64_t fuse_superset_cnt;
    uint64_t fuse_color_maps_emitted;
    uint64_t fuse_split_shape;
    uint64_t fuse_split_clear;
    uint64_t fuse_split_tile_sram;
    uint64_t fuse_split_tvb;
    uint64_t stitch_single_enc;
    uint64_t stitch_par_chains;
    uint64_t stitch_par_cbs;
    uint64_t stitch_par_rejected;
    uint64_t hsr_epochs_reordered;
    uint64_t hsr_opaque_hoisted;
    uint64_t hsr_hazard_splits;
    uint64_t def_passes_fused;
    uint64_t def_subpasses_merged;
    uint64_t def_memless_atts;
    uint64_t def_splits_tile_sram;
    uint32_t up_lossy_live;
    uint32_t up_pad_;
    uint64_t up_promoted_shared;
    uint64_t up_demoted_private;
    uint64_t up_mipmaps_gen;
    uint64_t up_legacy_unpacks;
    uint64_t nib_prev[26];

    /* Lock-protected Option A placement MTLHeap pool via core_memory_contract */
    bs_lock_t         heap_lock;
    bs_heap_id        heap_id;
    uint32_t          heap_storage_mode;
    uint8_t           heap_ready;
    anvil_heap_res_t *heap_res;
    uint32_t          heap_res_cnt;
    uint32_t          heap_res_cap;

    /* Lazy Private placement MTLHeap & transient texture alias cache (Kind 2) */
    bs_heap_id          trans_heap_id;
    uint64_t            trans_heap_bytes;
    uint32_t            trans_heap_gen;
    uint32_t            trans_next_tag;
    uint64_t            trans_use_seq;
    uint64_t            trans_barrier_seq;
    uint64_t            trans_last_evict_seq;
    uint64_t            trans_last_retire;
    anvil_trans_entry_t trans_entries[ANVIL_TRANS_MAX_ENTRIES];
    uint32_t            trans_active_entries;
    uint32_t            trans_cached_entries;
    uint32_t            trans_standalone_fallbacks;
    uint32_t            trans_pad_;
    uint64_t            trans_peak_logical_bytes;
    uint64_t            trans_alias_hits;
    uint64_t            trans_cache_hits;
    uint64_t            trans_alias_barriers;
    uint64_t            trans_heap_grows;
};

/* Leaf texture policy helpers (bs_anvil_tex_policy.c; strictly acyclic: never calls bs_anvil.c) */
void anvil_atomic_dec_u32(uint32_t *p);
void anvil_policy_track_cand(bs_anvil_t *a, uint32_t slot);
void anvil_policy_plan_with_bc(const bs_anvil_tex_usage_req_t *req, int is_bc,
                               bs_anvil_tex_usage_plan_t *out);
int  anvil_policy_on_register(bs_anvil_t *a, uint32_t slot, int is_bc, uint8_t slot_flags,
                              const bs_anvil_tex_usage_plan_t *plan);
void anvil_policy_on_destroy(bs_anvil_t *a, uint32_t slot);
void anvil_policy_on_end_frame(bs_anvil_t *a);

/* Leaf placement-heap helpers (bs_anvil_heap.c; strictly acyclic: never calls bs_anvil.c) */
void anvil_heap_teardown_locked(bs_anvil_t *a, uint64_t retire_serial);
void anvil_trans_teardown_locked(bs_anvil_t *a, uint64_t retire_serial);
void anvil_heap_on_end_frame(bs_anvil_t *a);
int  anvil_heap_pool_alloc_tex_leaf(bs_anvil_t *a, const struct bs_core_texture_desc *desc,
                                    bs_tex_id *out_tex, struct bs_core_heap_alloc *out_alloc);
int  anvil_heap_pool_release_tex_leaf(bs_anvil_t *a, bs_tex_id tex_id,
                                      const struct bs_core_heap_alloc *alloc,
                                      uint32_t *out_slot);

/* Pass-fusion helpers (bs_anvil_fusion.c; strict DAG: stream -> fusion -> anvil -> {policy,heap}) */
void anvil_fusion_apply_plan(struct bs_core_pass_desc *io_desc,
                             struct bs_core_pass_ext *io_ext,
                             bs_anvil_pass_ids_t *io_ids,
                             bs_pass_sig_t *io_sig,
                             uint8_t *io_has_ext,
                             const struct bs_core_pass_desc *next_desc,
                             const bs_anvil_pass_ids_t *next_ids,
                             uint32_t merged_tg_mem,
                             const bs_anvil_fusion_plan_t *plan);

#endif /* BS_ANVIL_INTERNAL_H */
