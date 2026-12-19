/*
 * Blacksmith/forge/contract/bs_forge_binding_contract.h
 * Forge Doorway: forge_binding -> Tongs (Rev 25 Kind 8).
 *
 * Pure-C23 const function-pointer table resolved at boot/create time straight into
 * Tongs (Tier-2 descriptor heaps, per-recording-stream ring slices [A4], batched writes,
 * flat GPU pointer tables, and ArgumentTable binding) with ZERO forwarding wrappers and
 * ZERO per-call lookup.
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, or Core internal headers.
 */
#ifndef BS_FORGE_BINDING_CONTRACT_H
#define BS_FORGE_BINDING_CONTRACT_H

#include "bs_abi_handles.h"
#include "bs_tongs.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_BINDING_CONTRACT_ABI_V1 1u

struct bs_core_cmd_enc;

typedef struct bs_forge_binding_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Layout planner & shared Tongs lifecycle / heap / flat GPU table operations */
    void      (*destroy)(bs_tongs_t *tongs, uint64_t retire_serial);
    int       (*plan_layout)(const bs_tongs_binding_decl_t *decls, uint32_t decl_count,
                             bs_tongs_slot_out_t *out_slots, bs_tongs_layout_plan_t *out_plan);
    int       (*init_gpu)(bs_tongs_t *tongs);
    bs_buf_id (*heap_buf)(const bs_tongs_t *tongs);
    uint64_t  (*heap_gpu_addr)(const bs_tongs_t *tongs);
    int       (*table_create)(bs_tongs_t *tongs, uint32_t entry_count, uint32_t flags,
                              bs_buf_id *out_buf);
    void      (*table_destroy)(bs_tongs_t *tongs, bs_buf_id buf_id, uint64_t retire_serial);
    int       (*buf_gpu_addr)(const bs_tongs_t *tongs, bs_buf_id buf_id, uint64_t *out_gpu_addr);
    int       (*write_batch)(bs_tongs_t *tongs, bs_buf_id dst_buf,
                             const bs_tongs_entry_t *entries, uint32_t count);
    int       (*guard_fill_slice)(bs_tongs_t *tongs, bs_buf_id dst_buf,
                                  uint32_t dst_byte_off, uint32_t byte_len);
    int       (*table_bind)(bs_tongs_t *tongs, struct bs_core_cmd_enc *enc,
                            uint32_t binding_index, bs_buf_id buf_id, uint32_t byte_offset);
    int       (*alloc_static)(bs_tongs_t *tongs, uint32_t byte_size, uint32_t *out_offset);
    int       (*free_static)(bs_tongs_t *tongs, uint32_t offset,
                             uint32_t byte_size, uint64_t retire_frame);
    uint32_t  (*reclaim_static)(bs_tongs_t *tongs, uint64_t done_frame);
    void      (*get_stats)(const bs_tongs_t *tongs, bs_tongs_stats_t *out_stats);

    /* Per-recording-stream handle [A4]: disjoint ring slices, pass cache & batch writer */
    bs_tongs_stream_t *(*stream_create)(bs_tongs_t *tongs);
    void               (*stream_destroy)(bs_tongs_stream_t *stream);
    uint32_t           (*stream_begin)(bs_tongs_stream_t *stream, uint32_t frame_idx,
                                       uint32_t stream_idx, uint32_t stream_count);
    int                (*stream_can_alloc)(const bs_tongs_stream_t *stream, uint32_t byte_size);
    int                (*stream_alloc)(bs_tongs_stream_t *stream, uint32_t byte_size,
                                       uint32_t *out_offset, uint32_t *out_ring_idx,
                                       uint32_t *out_epoch);
    uint32_t           (*stream_ring_idx)(const bs_tongs_stream_t *stream);
    uint32_t           (*stream_ring_epoch)(const bs_tongs_stream_t *stream, uint32_t ring_idx);
    uint32_t           (*stream_used_bytes)(const bs_tongs_stream_t *stream);
    uint32_t           (*stream_cap_bytes)(const bs_tongs_stream_t *stream);
    void               (*stream_pass_cache_begin)(bs_tongs_stream_t *stream);
    void               (*stream_pass_cache_end)(bs_tongs_stream_t *stream);
    void               (*stream_pass_cache_invalidate)(bs_tongs_stream_t *stream);
    int                (*stream_pass_cache_lookup)(bs_tongs_stream_t *stream,
                                                   const bs_tongs_pass_key_t *key,
                                                   uint32_t *out_offset);
    void               (*stream_pass_cache_insert)(bs_tongs_stream_t *stream,
                                                   const bs_tongs_pass_key_t *key,
                                                   uint32_t heap_offset);
    int                (*stream_writer_begin)(bs_tongs_stream_t *stream, bs_buf_id dst_buf,
                                              uint32_t base_offset);
    int                (*stream_writer_push)(bs_tongs_stream_t *stream,
                                             const bs_tongs_entry_t *rel_entry);
    int                (*stream_writer_push_inline_bytes)(bs_tongs_stream_t *stream,
                                                          uint32_t arg_id, uint32_t arg_span,
                                                          const uint8_t *data, uint32_t byte_len);
    int                (*stream_writer_push_size_table)(bs_tongs_stream_t *stream,
                                                        uint32_t size_table_id,
                                                        uint32_t size_table_off,
                                                        const uint32_t *sizes, uint32_t slot_count);
    int                (*stream_writer_flush)(bs_tongs_stream_t *stream);
} bs_forge_binding_contract_v1_t;

/* Populates `out` at boot/create time with direct Tongs pointers. Returns 0 on OK. */
int bs_forge_binding_resolve_v1(bs_forge_binding_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_BINDING_CONTRACT_H */
