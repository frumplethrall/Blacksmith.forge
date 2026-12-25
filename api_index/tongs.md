# `tongs/` — Tier-2 Descriptor Heap & Argument-Table Engine

## What `tongs/` Does

Modern games bind thousands of buffers, textures, samplers, and ray-tracing structures per frame. On Apple Silicon (Metal Tier-2), those bindings are packed as 8-byte GPU addresses and resource IDs inside unified-memory **Argument Buffers** and bound onto a Metal 4 `MTL4ArgumentTable`.

`tongs/` (`libbs_tongs.a`, pure C23) is the single engine that plans, allocates, caches, writes, and binds those Argument Buffers for every Patron and native host:
- **Plans layouts deterministically:** Converts a list of shader bindings into exact 8-byte slot IDs and 16-byte-aligned footprints (including inline uniform blocks and runtime buffer-size tables).
- **Manages one unified GPU heap:** Splits a UMA buffer allocated from `core_memory_contract` into a **static region** (for long-lived descriptor sets, with coalescing free-list + frame-deferred retirement) and a **transient frame ring** (for per-draw dynamic updates).
- **Scales cleanly across parallel recording threads:** The shared `bs_tongs_t` instance holds **zero per-frame recording state**. Every recording thread owns its own `bs_tongs_stream_t`, which receives a disjoint, 16-byte-aligned slice of the current frame's ring (`ring_bytes_per_frame / stream_count`), a private 128-entry pass-local dedup cache, and a 64-entry auto-flushing batch writer—no locks on the hot draw path.

---

## 1. Layout Planner & Descriptor Entry Kinds (`tongs/contract/bs_tongs.h`)

Before writing any descriptors, call the stateless planner `bs_tongs_plan_layout()`. You hand it an array of `bs_tongs_binding_decl_t` items (`RESOURCE`, `COMBINED_SAMPLER`, `INLINE_BLOCK` up to 256 bytes, `BINDLESS_TABLE`, or `DYNAMIC_BUFFER`), and it computes exact 8-byte `arg_id` offsets, checks Apple's Tier-2 limits (`BS_TONGS_MAX_ARGBUF_SLOTS = 32768`), and optionally appends a 16-byte-aligned runtime `uint32_t sizes[]` table (up to 1,024 slots) for shaders that need dynamic buffer lengths.

When writing descriptors, Tongs supports all **9 Metal 4 entry kinds** (`BS_TONGS_KIND_BUFFER` through `BS_TONGS_KIND_BINDLESS_TEX`), compile-time asserted (`_Static_assert`) to match Core's `BS_CORE_ARGBUF_*` kinds 1:1.

```c
bs_tongs_binding_decl_t decls[2] = {
    { .kind = BS_TONGS_DECL_RESOURCE,         .count = 1u, .flags = 0u },
    { .kind = BS_TONGS_DECL_COMBINED_SAMPLER, .count = 4u, .flags = 0u },
};
bs_tongs_slot_out_t    slots[2] = {0};
bs_tongs_layout_plan_t plan     = {0};

if (bs_tongs_plan_layout(decls, 2u, slots, &plan) == BS_TONGS_OK && plan.fits_argbuf) {
    /* slots[0]: 1 resource ID; slots[1]: 4 texture IDs + 4 sampler IDs;
     * plan.total_bytes is 16-byte aligned and ready to allocate in the heap. */
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_TONGS_OK` / `BS_TONGS_ERR_INVALID` / `BS_TONGS_ERR_FULL` / `BS_TONGS_ERR_NOMEM` / `BS_TONGS_MAX_BINDINGS` / `BS_TONGS_MAX_BATCH` / `BS_TONGS_MAX_TABLES` / `BS_TONGS_MAX_FRAMES` / `BS_TONGS_MAX_ARGBUF_SLOTS` / `BS_TONGS_MAX_INLINE_BYTES` / `BS_TONGS_MAX_SCALAR_DYN` / `BS_TONGS_MAX_SIZE_TBL_SLOTS` | `tongs/contract/bs_tongs.h` | Tongs status codes and Tier-2 Argument Buffer batch, binding, frame-ring, inline-block, dynamic-buffer, and size-table capacity constants. | Hardcoding descriptor batch/slot limits or legacy `FORGE_DESC_*` constants across Patrons or hosts. |
| `bs_tongs_kind_t` / `BS_TONGS_KIND_BUFFER` / `BS_TONGS_KIND_TEXTURE` / `BS_TONGS_KIND_SAMPLER` / `BS_TONGS_KIND_RAW_U64` / `BS_TONGS_KIND_VIS_FUNC_TABLE` / `BS_TONGS_KIND_ACCEL_STRUCT` / `BS_TONGS_KIND_ISECT_FUNC_TABLE` / `BS_TONGS_KIND_TENSOR` / `BS_TONGS_KIND_BINDLESS_TEX` / `bs_tongs_entry_t` | `tongs/contract/bs_tongs.h` | Option A 64-bit descriptor entry kinds and descriptor write records (`handle_raw`, `extra_u64`, `byte_offset`) matching Core Argument Buffer kinds 1:1. | Passing legacy `(slot, gen)` `bs_core_argbuf_entry_t` structs or raw GPU pointers into descriptor writers. |
| `bs_tongs_decl_kind_t` / `BS_TONGS_DECL_RESOURCE` / `BS_TONGS_DECL_COMBINED_SAMPLER` / `BS_TONGS_DECL_INLINE_BLOCK` / `BS_TONGS_DECL_BINDLESS_TABLE` / `BS_TONGS_DECL_DYNAMIC_BUFFER` / `BS_TONGS_DECL_FLAG_NEEDS_SIZE_TABLE` / `BS_TONGS_DECL_FLAG_BINDLESS_SAMPLER` / `bs_tongs_binding_decl_t` / `bs_tongs_slot_out_t` / `bs_tongs_layout_plan_t` / `bs_tongs_plan_layout` | `tongs/contract/bs_tongs.h` | Stateless pure-C23 Tier-2 Argument Buffer layout planner assigning deterministic 8-byte IDs, 16-byte aligned inline/size-table footprints, and fit checks. | Ad-hoc per-Patron Argument Buffer offset arithmetic or duplicating descriptor-set layout rules. |

---

## 2. Shared Descriptor Heap, Flat GPU Tables & Static Allocator (`tongs/contract/bs_tongs.h`)

A single `bs_tongs_t` instance (created through Forge via `bs_forge_binding_create_tongs_v1` in `forge/contract/bs_forge_runtime_contract.h`) owns:

- **The main UMA descriptor heap (`bs_tongs_init_gpu`, `bs_tongs_heap_buf`):** Allocated through `core_memory_contract`, with the static reserve region `[0 .. static_reserve_bytes)` automatically guard-filled with Core's safe guard buffer address so an uninitialized static descriptor read never faults the GPU (dynamic ring slices are written on demand or guard-filled via `bs_tongs_guard_fill_slice`).
- **Flat GPU indirection tables (`bs_tongs_table_create`, `bs_tongs_table_bind`):** Creates standalone 8-byte-entry UMA tables (for example BDA address maps or bindless indirection tables), optionally guard-filled (`BS_TONGS_TABLE_FLAG_GUARD_FILL`), and binds them straight onto a Metal 4 `MTL4ArgumentTable` slot (`0..30`).
- **Static region allocator (`bs_tongs_alloc_static`, `bs_tongs_free_static`, `bs_tongs_reclaim_static`):** Allocates long-lived descriptor blocks with a coalescing free-list. Passing a non-zero `retire_frame` to `bs_tongs_free_static` defers recycling until the GPU completes that frame (`bs_tongs_reclaim_static(tongs, done_frame)`), preventing use-after-free while the GPU is still reading old descriptors.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_tongs_t` / `bs_tongs_deps_t` / `bs_tongs_cfg_t` / `bs_tongs_stats_t` / `BS_TONGS_TABLE_FLAG_ZERO_FILL` / `BS_TONGS_TABLE_FLAG_GUARD_FILL` / `bs_tongs_create` / `bs_tongs_destroy` / `bs_tongs_init_gpu` / `bs_tongs_heap_buf` / `bs_tongs_heap_gpu_addr` / `bs_tongs_get_stats` | `tongs/contract/bs_tongs.h` | Opaque shared Tongs lifecycle (Shopkeep-owned), UMA descriptor-heap creation/guard-fill via `core_memory_contract`, Option A heap handle, and heap stats. | Legacy `forge_desc_heap_*`, hardcoded internal buffer slots (`VK_INT_DESC_HEAP_BUF`), or `bs_mem_buf_create_internal`. |
| `bs_tongs_table_create` / `bs_tongs_table_destroy` / `bs_tongs_buf_gpu_addr` / `bs_tongs_write_batch` / `bs_tongs_guard_fill_slice` / `bs_tongs_table_bind` / `bs_tongs_alloc_static` / `bs_tongs_free_static` / `bs_tongs_reclaim_static` | `tongs/contract/bs_tongs.h` | Option A flat GPU pointer/indirection tables (zero/guard-filled), chunked batched writes, direct UMA guard-fill, ArgumentTable binding, and static region allocator. | Direct `bs_core_write_argbuf` loops, hardcoded BDA/bindless slots, or custom free-list allocators. |

---

## 3. Lock-Free Per-Stream Ring, Pass Cache & Batched Writer (`tongs/contract/bs_tongs.h`)

To record commands on multiple CPU threads with zero lock contention, give each recording worker its own `bs_tongs_stream_t`:

1. Call `bs_tongs_stream_begin(stream, frame_idx, stream_idx, stream_count)` at the start of recording. Tongs carves out that worker's own disjoint, 16-byte-aligned sub-range of the current frame's transient ring and advances its ring epoch.
2. Check the stream's private **128-entry pass cache** (`bs_tongs_stream_pass_cache_lookup`) before re-packing the same descriptor set twice in one render pass (validated against set version, dynamic-offset hash, and texture rebind epoch).
3. On a cache miss, bump-allocate from the stream slice (`bs_tongs_stream_alloc`), push entries, inline bytes, and buffer-size tables into the **64-entry auto-flushing batch writer** (`bs_tongs_stream_writer_*`), flush once, and bind with `bs_tongs_table_bind()`.

```c
/* Worker thread: lock-free descriptor ring alloc + batched write + bind */
uint32_t epoch = bs_tongs_stream_begin(stream, frame_idx, worker_idx, worker_count);
(void)epoch;

uint32_t off = 0u, ring_idx = 0u, alloc_epoch = 0u;
if (bs_tongs_stream_alloc(stream, plan.total_bytes, &off, &ring_idx, &alloc_epoch) == BS_TONGS_OK) {
    bs_buf_id heap = bs_tongs_heap_buf(tongs);
    bs_tongs_stream_writer_begin(stream, heap, off);

    bs_tongs_entry_t tex_ent = {
        .kind        = BS_TONGS_KIND_TEXTURE,
        .byte_offset = (uint32_t)slots[1].arg_id * 8u, /* relative to off */
        .handle_raw  = my_tex.raw,
    };
    bs_tongs_stream_writer_push(stream, &tex_ent);
    bs_tongs_stream_writer_flush(stream);

    /* Bind the packed Argument Buffer to Metal 4 ArgumentTable slot 0 */
    bs_tongs_table_bind(tongs, enc, 0u, heap, off);
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_tongs_stream_t` / `bs_tongs_stream_create` / `bs_tongs_stream_destroy` / `bs_tongs_stream_begin` / `bs_tongs_stream_can_alloc` / `bs_tongs_stream_alloc` / `bs_tongs_stream_ring_idx` / `bs_tongs_stream_ring_epoch` / `bs_tongs_stream_used_bytes` / `bs_tongs_stream_cap_bytes` | `tongs/contract/bs_tongs.h` | Per-recording-stream handle [A4] owning a disjoint pre-sliced sub-range of the frame ring for lock-free parallel descriptor allocation with zero shared instance state. | Storing frame-ring bump cursors or pass caches on shared heap instances, or using locks during descriptor recording. |
| `bs_tongs_pass_key_t` / `bs_tongs_stream_pass_cache_begin` / `bs_tongs_stream_pass_cache_end` / `bs_tongs_stream_pass_cache_invalidate` / `bs_tongs_stream_pass_cache_lookup` / `bs_tongs_stream_pass_cache_insert` / `bs_tongs_stream_writer_begin` / `bs_tongs_stream_writer_push` / `bs_tongs_stream_writer_push_inline_bytes` / `bs_tongs_stream_writer_push_size_table` / `bs_tongs_stream_writer_flush` | `tongs/contract/bs_tongs.h` | Per-stream pass-local descriptor dedup cache and auto-flushing batched descriptor writer supporting inline uniform blocks and self-referencing buffer-size tables. | Separate `forge_desc_writer_t` stack state, manual 64-entry flush loops, or cross-stream shared pass caches. |
