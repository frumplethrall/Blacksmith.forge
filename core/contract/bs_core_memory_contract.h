/*
 * Blacksmith/core/contract/bs_core_memory_contract.h
 * Pure-C23 Core Memory Contract — slim facet of Core Lane 2 (core_resource, boot 2).
 *
 * Handed to Tongs and Anvil (never Smelter; Patrons use forge_resource -> core_resource_contract).
 * Shares core_resource's single handle table, single MTLResidencySet, and single
 * core_sync-keyed deferred retire queue.
 *
 * ZERO Metal, Objective-C, Swift, C++, Forge, or guest-API headers.
 */
#ifndef BS_CORE_MEMORY_CONTRACT_H
#define BS_CORE_MEMORY_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_abi_polish_types.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_MEMORY_CONTRACT_ABI_V1 1u

typedef struct bs_core_res bs_core_res_t;

typedef struct bs_core_memory_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Returns 1 if handle is live and out was populated, 0 if invalid/stale. */
    int      (*get_buf_meta)(const bs_core_res_t *res, bs_buf_id buf_id, bs_core_res_meta_t *out);
    int      (*get_tex_meta)(const bs_core_res_t *res, bs_tex_id tex_id, bs_core_res_meta_t *out);
    uint64_t (*guard_buf_addr)(const bs_core_res_t *res);
    uint64_t (*placeholder_tex_rid)(const bs_core_res_t *res);
    void     (*commit_residency)(bs_core_res_t *res);
    void       (*reap_retired)(bs_core_res_t *res, uint64_t done_serial);
    bs_buf_id  (*create_buf)(bs_core_res_t *res, uint64_t byte_size,
                             const void *init_data, uint32_t init_len);
    int        (*update_buf)(bs_core_res_t *res, bs_buf_id buf_id, uint32_t dst_offset,
                             const void *src_data, uint32_t byte_size);
    bs_tex_id  (*create_tex)(bs_core_res_t *res, const bs_core_texture_desc_t *desc);
    void       (*destroy_buf)(bs_core_res_t *res, bs_buf_id buf_id, uint64_t retire_serial);
    void       (*destroy_tex)(bs_core_res_t *res, bs_tex_id tex_id, uint64_t retire_serial);

    bs_heap_id (*create_heap)(bs_core_res_t *res, const bs_core_heap_desc_t *desc);
    void       (*destroy_heap)(bs_core_res_t *res, bs_heap_id heap_id, uint64_t retire_serial);
    int        (*heap_alloc_range)(bs_core_res_t *res, bs_heap_id heap_id,
                                   uint64_t byte_size, uint64_t align,
                                   bs_core_heap_alloc_t *out_alloc);
    int        (*heap_free_range)(bs_core_res_t *res, bs_heap_id heap_id,
                                  const bs_core_heap_alloc_t *alloc);
    int        (*heap_stats)(const bs_core_res_t *res, bs_heap_id heap_id,
                             bs_core_heap_stats_t *out_stats);
    int        (*heap_buf_size_align)(const bs_core_res_t *res, uint64_t byte_size,
                                      uint32_t storage_mode, bs_core_size_align_t *out_sa);
    int        (*heap_tex_size_align)(const bs_core_res_t *res, const bs_core_texture_desc_t *desc,
                                      uint32_t storage_mode, bs_core_size_align_t *out_sa);
    bs_buf_id  (*create_buf_on_heap)(bs_core_res_t *res, bs_heap_id heap_id,
                                     uint64_t heap_offset, uint64_t byte_size,
                                     const void *init_data, uint32_t init_len);
    bs_tex_id  (*create_tex_on_heap)(bs_core_res_t *res, bs_heap_id heap_id,
                                     uint64_t heap_offset, const bs_core_texture_desc_t *desc);
    int        (*make_buf_aliasable)(const bs_core_res_t *res, bs_buf_id buf_id);
    int        (*make_tex_aliasable)(const bs_core_res_t *res, bs_tex_id tex_id);
    void       (*get_budget_usage)(const bs_core_res_t *res,
                                   uint64_t *out_budget, uint64_t *out_usage);
    int        (*heap_plan_lifetimes)(const bs_polish_pfx_heap_req_t *reqs, uint32_t count,
                                      bs_polish_pfx_heap_plan_t *out_plan);
    uint32_t   (*fmt_strip_srgb)(uint32_t mtl_fmt);
    int        (*heap_plan_intervals)(const bs_core_heap_interval_t *reqs, uint32_t count,
                                      uint64_t *out_offsets, uint8_t *out_aliases,
                                      uint64_t *out_total_bytes, uint32_t *out_aliased_count);
} bs_core_memory_contract_v1_t;

const bs_core_memory_contract_v1_t *bs_core_memory_get_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_MEMORY_CONTRACT_H */
