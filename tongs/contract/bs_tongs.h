/*
 * Blacksmith/tongs/contract/bs_tongs.h
 * Spine Box: Tongs — Tier-2 Descriptor Heap & Argument-Table Packing Engine (Rev 25 Kind 8).
 *
 * Pure C23 — ZERO Metal, ObjC, AppKit, Win32, Vulkan, Direct3D, or Core internal headers.
 * Single source of truth for Tier-2 Metal Argument Buffer layout planning, static + per-stream
 * pre-sliced frame-ring descriptor heaps on UMA buffers (via core_memory_contract), batched
 * descriptor writes, and flat GPU pointer tables (via core_command_contract).
 *
 * Concurrency [A4]: bs_tongs_t holds NO per-frame or per-recording state; every recording stream
 * owns a disjoint pre-sliced sub-range of the frame ring, its own pass cache, and its own batched
 * writer inside bs_tongs_stream_t.
 */
#ifndef BS_TONGS_H
#define BS_TONGS_H

#include "bs_abi_handles.h"
#include "bs_bellows_mem_ops.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_TONGS_OK           0
#define BS_TONGS_ERR_INVALID -70
#define BS_TONGS_ERR_FULL    -71
#define BS_TONGS_ERR_NOMEM   -72

#define BS_TONGS_MAX_BINDINGS       1024u
#define BS_TONGS_MAX_BATCH          64u
#define BS_TONGS_MAX_TABLES         512u
#define BS_TONGS_MAX_FRAMES         8u
#define BS_TONGS_MAX_ARGBUF_SLOTS   32768u
#define BS_TONGS_MAX_INLINE_BYTES   256u
#define BS_TONGS_MAX_SCALAR_DYN     32u
#define BS_TONGS_MAX_SIZE_TBL_SLOTS 1024u

#define BS_TONGS_TABLE_FLAG_ZERO_FILL  0u
#define BS_TONGS_TABLE_FLAG_GUARD_FILL 1u

struct bs_core_res;
struct bs_core_memory_contract_v1;
struct bs_core_cmd;
struct bs_core_cmd_enc;
struct bs_core_cmd_contract_v1;
struct bs_nibbler;

typedef struct bs_tongs        bs_tongs_t;
typedef struct bs_tongs_stream bs_tongs_stream_t;

/* Descriptor entry kinds (1:1 with Core Argument Buffer entry kinds; 8 bytes each). */
typedef enum bs_tongs_kind {
    BS_TONGS_KIND_BUFFER           = 0u, /* 64-bit MTLBuffer.gpuAddress + extra_u64 */
    BS_TONGS_KIND_TEXTURE          = 1u, /* 64-bit MTLTexture.gpuResourceID */
    BS_TONGS_KIND_SAMPLER          = 2u, /* 64-bit MTLSamplerState.gpuResourceID */
    BS_TONGS_KIND_RAW_U64          = 3u, /* 64-bit inline metadata / buffer length */
    BS_TONGS_KIND_VIS_FUNC_TABLE   = 4u, /* 64-bit MTLVisibleFunctionTable.gpuResourceID */
    BS_TONGS_KIND_ACCEL_STRUCT     = 5u, /* 64-bit MTLAccelerationStructure.gpuResourceID */
    BS_TONGS_KIND_ISECT_FUNC_TABLE = 6u, /* 64-bit MTLIntersectionFunctionTable.gpuResourceID */
    BS_TONGS_KIND_TENSOR           = 7u, /* 64-bit MTLTensor.gpuResourceID */
    BS_TONGS_KIND_BINDLESS_TEX     = 8u  /* 64-bit Core bindless texture table address */
} bs_tongs_kind_t;

typedef struct bs_tongs_entry {
    uint32_t kind;        /* bs_tongs_kind_t */
    uint32_t byte_offset; /* Byte offset in destination buffer (relative in stream writer) */
    uint64_t handle_raw;  /* Option A bs_*_id.raw (0 = guard/default) */
    uint64_t extra_u64;   /* Buffer offset or raw 64-bit payload */
    uint32_t diag_slot;   /* Optional diagnostic slot tag */
    uint32_t diag_gen;    /* Optional diagnostic generation tag */
} bs_tongs_entry_t;

/* ---- Tier-2 Argument Buffer Layout Planner ---- */
typedef enum bs_tongs_decl_kind {
    BS_TONGS_DECL_RESOURCE         = 0u, /* 1 slot per element (buffer/tex/sampler/accel) */
    BS_TONGS_DECL_COMBINED_SAMPLER = 1u, /* 2 slots per element (tex[0..N-1], smp[N..2N-1]) */
    BS_TONGS_DECL_INLINE_BLOCK     = 2u, /* 16B-aligned inline uniform bytes (<=256 B) */
    BS_TONGS_DECL_BINDLESS_TABLE   = 3u, /* 1 ptr slot (+ 1 sampler slot if BINDLESS_SAMPLER) */
    BS_TONGS_DECL_DYNAMIC_BUFFER   = 4u  /* 1 slot per element; tracked in dyn/scalar_dyn */
} bs_tongs_decl_kind_t;

#define BS_TONGS_DECL_FLAG_NEEDS_SIZE_TABLE 1u
#define BS_TONGS_DECL_FLAG_BINDLESS_SAMPLER 2u

typedef struct bs_tongs_binding_decl {
    uint32_t kind;  /* bs_tongs_decl_kind_t */
    uint32_t count; /* Element count (or byte length for INLINE_BLOCK) */
    uint32_t flags; /* BS_TONGS_DECL_FLAG_* */
} bs_tongs_binding_decl_t;

typedef struct bs_tongs_slot_out {
    uint16_t arg_id;
    uint16_t arg_smp_id;
    uint16_t arg_span;
    uint16_t reserved;
} bs_tongs_slot_out_t;

typedef struct bs_tongs_layout_plan {
    uint32_t total_slots;      /* Total 8-byte ArgBuf IDs (excluding size-table slot) */
    uint32_t total_bytes;      /* 16-byte aligned total byte footprint */
    uint32_t size_table_id;    /* ArgBuf ID for runtime size-table ptr (0 if unused) */
    uint32_t size_table_off;   /* 16-byte aligned byte offset of uint32_t sizes[] */
    uint32_t dyn_count;        /* Total dynamic buffer descriptors */
    uint32_t scalar_dyn_count; /* Dynamic buffer bindings with count == 1 */
    uint32_t fits_argbuf;      /* 1 if valid Tier-2 ArgBuf layout, 0 if limits exceeded */
} bs_tongs_layout_plan_t;

typedef struct bs_tongs_deps {
    struct bs_core_res                      *res;      /* core_resource lane handle */
    const struct bs_core_memory_contract_v1 *mem_vt;   /* Slim core_memory_contract vtable */
    struct bs_core_cmd                      *cmd;      /* core_command lane handle */
    const struct bs_core_cmd_contract_v1    *cmd_vt;   /* core_command vtable */
    struct bs_nibbler                       *nibbler;  /* Optional Nibbler write-only tap */
    bs_mem_t                                *host_mem; /* Optional Bellows host mem owner */
} bs_tongs_deps_t;

typedef struct bs_tongs_cfg {
    uint32_t static_reserve_bytes; /* Leading guard reservation inside static region */
    uint32_t static_total_bytes;   /* Total static region size in bytes */
    uint32_t ring_bytes_per_frame; /* Transient ring slice size per in-flight frame */
    uint32_t ring_frame_count;     /* Number of in-flight frame rings (1..8) */
} bs_tongs_cfg_t;

typedef struct bs_tongs_stats {
    uint32_t static_used_bytes;
    uint32_t static_total_bytes;
    uint32_t static_free_bytes;
    uint32_t static_pending_retire_bytes;
    uint64_t static_allocs;
    uint64_t static_reclaimed_bytes;
    uint64_t ring_allocs;
    uint64_t ring_wraps;
    uint64_t pass_cache_hits;
    uint64_t pass_cache_misses;
} bs_tongs_stats_t;

typedef struct bs_tongs_pass_key {
    uint64_t handle;    /* Caller-owned descriptor-set identity */
    uint64_t dyn_hash;  /* Hash of dynamic buffer offsets (0 when dyn_count == 0) */
    uint32_t version;   /* Caller mutation version */
    uint32_t set_idx;   /* Logical descriptor set index */
    uint32_t dyn_count; /* Number of dynamic buffer offsets */
    uint32_t tex_epoch; /* Resource rebind epoch (checked iff check_tex != 0) */
    uint8_t  check_tex; /* 1 = require tex_epoch match; 0 = ignore tex_epoch */
    uint8_t  pad_[3];
} bs_tongs_pass_key_t;

/* Pure layout planner (stateless). */
int bs_tongs_plan_layout(const bs_tongs_binding_decl_t *decls, uint32_t decl_count,
                         bs_tongs_slot_out_t *out_slots, bs_tongs_layout_plan_t *out_plan);

/* Shared Tongs lifecycle (Shopkeep-owned in full C4). */
bs_tongs_t *bs_tongs_create(const bs_tongs_deps_t *deps, const bs_tongs_cfg_t *cfg);
void        bs_tongs_destroy(bs_tongs_t *tongs, uint64_t retire_serial);
int         bs_tongs_init_gpu(bs_tongs_t *tongs);
bs_buf_id   bs_tongs_heap_buf(const bs_tongs_t *tongs);
uint64_t    bs_tongs_heap_gpu_addr(const bs_tongs_t *tongs);

/* Flat GPU pointer / indirection tables (BDA, bindless map, overflow) via core_memory_contract. */
int  bs_tongs_table_create(bs_tongs_t *tongs, uint32_t entry_count, uint32_t flags,
                           bs_buf_id *out_buf);
void bs_tongs_table_destroy(bs_tongs_t *tongs, bs_buf_id buf_id, uint64_t retire_serial);
int  bs_tongs_buf_gpu_addr(const bs_tongs_t *tongs, bs_buf_id buf_id, uint64_t *out_gpu_addr);

/* Batched Argument Buffer writes, guard-filling, and ArgumentTable binding. */
int  bs_tongs_write_batch(bs_tongs_t *tongs, bs_buf_id dst_buf,
                          const bs_tongs_entry_t *entries, uint32_t count);
int  bs_tongs_guard_fill_slice(bs_tongs_t *tongs, bs_buf_id dst_buf,
                               uint32_t dst_byte_off, uint32_t byte_len);
int  bs_tongs_table_bind(bs_tongs_t *tongs, struct bs_core_cmd_enc *enc,
                         uint32_t binding_index, bs_buf_id buf_id, uint32_t byte_offset);

/* Lock-protected static descriptor-heap region allocator (rejects free/retire overlaps). */
int      bs_tongs_alloc_static(bs_tongs_t *tongs, uint32_t byte_size, uint32_t *out_offset);
int      bs_tongs_free_static(bs_tongs_t *tongs, uint32_t offset,
                              uint32_t byte_size, uint64_t retire_frame);
uint32_t bs_tongs_reclaim_static(bs_tongs_t *tongs, uint64_t done_frame);
void     bs_tongs_get_stats(const bs_tongs_t *tongs, bs_tongs_stats_t *out_stats);

/* Per-recording-stream handle [A4]: pre-sliced ring sub-range, private pass cache & batch writer. */
bs_tongs_stream_t *bs_tongs_stream_create(bs_tongs_t *tongs);
void               bs_tongs_stream_destroy(bs_tongs_stream_t *stream);
uint32_t           bs_tongs_stream_begin(bs_tongs_stream_t *stream, uint32_t frame_idx,
                                         uint32_t stream_idx, uint32_t stream_count);
int                bs_tongs_stream_can_alloc(const bs_tongs_stream_t *stream, uint32_t byte_size);
int                bs_tongs_stream_alloc(bs_tongs_stream_t *stream, uint32_t byte_size,
                                         uint32_t *out_offset, uint32_t *out_ring_idx,
                                         uint32_t *out_epoch);
uint32_t           bs_tongs_stream_ring_idx(const bs_tongs_stream_t *stream);
uint32_t           bs_tongs_stream_ring_epoch(const bs_tongs_stream_t *stream, uint32_t ring_idx);
uint32_t           bs_tongs_stream_used_bytes(const bs_tongs_stream_t *stream);
uint32_t           bs_tongs_stream_cap_bytes(const bs_tongs_stream_t *stream);

void bs_tongs_stream_pass_cache_begin(bs_tongs_stream_t *stream);
void bs_tongs_stream_pass_cache_end(bs_tongs_stream_t *stream);
void bs_tongs_stream_pass_cache_invalidate(bs_tongs_stream_t *stream);
int  bs_tongs_stream_pass_cache_lookup(bs_tongs_stream_t *stream,
                                       const bs_tongs_pass_key_t *key,
                                       uint32_t *out_offset);
void bs_tongs_stream_pass_cache_insert(bs_tongs_stream_t *stream,
                                       const bs_tongs_pass_key_t *key,
                                       uint32_t heap_offset);

int  bs_tongs_stream_writer_begin(bs_tongs_stream_t *stream, bs_buf_id dst_buf,
                                  uint32_t base_offset);
int  bs_tongs_stream_writer_push(bs_tongs_stream_t *stream, const bs_tongs_entry_t *rel_entry);
int  bs_tongs_stream_writer_push_inline_bytes(bs_tongs_stream_t *stream,
                                              uint32_t arg_id, uint32_t arg_span,
                                              const uint8_t *data, uint32_t byte_len);
int  bs_tongs_stream_writer_push_size_table(bs_tongs_stream_t *stream,
                                            uint32_t size_table_id, uint32_t size_table_off,
                                            const uint32_t *sizes, uint32_t slot_count);
int  bs_tongs_stream_writer_flush(bs_tongs_stream_t *stream);

#ifdef __cplusplus
}
#endif

#endif /* BS_TONGS_H */
