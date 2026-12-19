# `anvil/` — Apple Silicon TBDR Render Graph & GPU Timeline Owner

## What `anvil/` Does

Desktop PC GPUs write render targets straight to VRAM after every draw. Apple Silicon GPUs are **Tile-Based Deferred Renderers (TBDR)**: they keep active color and depth pixels inside fast on-chip **Tile SRAM** (`32 KiB` default imageblock budget, queried per Apple GPU family at boot) and only pay memory bandwidth when a render pass loads from or stores back to unified memory.

`anvil/` (`libbs_anvil.a`, pure C23) is Blacksmith's **render graph and sole owner of GPU timeline order**. Every render pass, barrier, blit, upload, tile dispatch, MetalFX upscale, and Post-FX pass goes through Anvil so Apple Silicon stays in fast on-chip memory as long as possible:
- **Fuses matching render passes:** Merges back-to-back passes whenever their `bs_pass_sig_t` signatures match (`abi/bs_abi_pass_sig.h`) and Tile-SRAM + Tiler Vertex Buffer (TVB) budgets still fit—eliminating full-screen store/reload round-trips.
- **Elides dead loads, dead stores, and zero-draw clears:** Folds deferred clears directly into the next render pass's `LoadActionClear` (instead of opening throwaway clear passes) and promotes transient targets to `MTLStorageModeMemoryless`.
- **Turns whole-texture copies into O(1) swaps (P3b registry):** Tracks logical-to-physical texture handles so compatible full-texture copies (like ping-pong render targets) become zero-copy handle swaps instead of GPU blits.
- **Orders parallel recording streams and MetalFX/Post-FX:** Keeps zero per-frame recording state on `bs_anvil_t`. Parallel threads record tagged op-packets into private `bs_anvil_stream_t` handles, and `bs_anvil_merge_streams()` replays them onto `core_command` and `core_polish` in exact submission order.

---

## 1. Format Facts, Pass Fusion, Tile-SRAM Budgets & HSR Buckets (`anvil/contract/bs_anvil.h`)

These stateless helpers let Anvil, Forge, and Patrons make fast TBDR decisions in O(1) with zero locks or Metal calls:

- **Table-driven pixel format facts (`bs_anvil_fmt_block_info`, `bs_anvil_fmt_bpp`, `bs_anvil_fmt_strip_srgb`):** Compile-time `constexpr` tables covering uncompressed formats (`0..255`), BC1–BC7, EAC/ETC2, and ASTC block dimensions—used by both Anvil and Casts.
- **Pass fusion & Tile-SRAM/TVB gates (`bs_anvil_pass_sig_can_fuse`, `bs_anvil_tile_budget_fits_for`, `bs_anvil_stream_set_tvb_limit`):** Ensures two adjacent passes are merged only when their color/depth/stencil formats, sample count, and rasterization mode match *and* their combined color bytes/pixel + threadgroup memory fits in on-chip Tile SRAM without overflowing the GPU's tiler vertex buffer.
- **Zero-lookup HSR classification (`bs_anvil_pso_tbdr_lane`, `bs_anvil_hsr_bucket`):** Reads the immutable 2-bit TBDR lane stamped into `bs_pso_id.raw[63:56]` (`OPAQUE`, `DISCARD`, `BLENDED`, `SPECIAL`) so opaque front-to-back draws maximize Apple Silicon's Hidden Surface Removal (HSR) while alpha-test (`discard`) and blended draws are tracked accurately.

```c
/* Check whether two adjacent passes can safely merge in on-chip Tile SRAM */
uint32_t tile_bytes = 0u;
if (bs_anvil_pass_sig_can_fuse(&sig_a, &sig_b) &&
    bs_anvil_tile_budget_fits_for(anvil, &sig_a, 0u /* tg_mem_bytes */, &tile_bytes)) {
    /* Merging avoids a full-resolution VRAM store + reload */
}

/* Zero-lookup HSR draw tracking from a bs_pso_id handle */
uint32_t lane = bs_anvil_pso_tbdr_lane(pso_id);
bs_anvil_stream_note_pso_draw(stream, pso_id, prim_count);
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_ANVIL_OK` / `BS_ANVIL_ERR_INVALID` / `BS_ANVIL_ERR_NOMEM` / `BS_ANVIL_ERR_FULL` / `BS_ANVIL_MAX_SLOTS` / `BS_ANVIL_MAX_PEND_CLR` / `BS_ANVIL_MAX_TILE_IB` / `BS_ANVIL_TEX_VALID` / `BS_ANVIL_TEX_IS_VIEW` / `BS_ANVIL_TEX_HAS_VIEWS` / `BS_ANVIL_TEX_CLEARED` / `BS_ANVIL_TEX_MEMORYLESS` | `anvil/contract/bs_anvil.h` | Anvil status codes, slot/clear/32 KiB TBDR imageblock limits, and texture registry flag bits. | Legacy `FORGE_RG_*` constants or hardcoding TBDR imageblock/clear limits across Patrons. |
| `BS_ANVIL_TEX_PINNED` / `bs_anvil_hsr_bucket_t` / `BS_ANVIL_HSR_OPAQUE` / `BS_ANVIL_HSR_ALPHA_TEST` / `BS_ANVIL_HSR_TRANSPARENT` / `bs_anvil_op_kind_t` / `bs_anvil_fmt_block_info` / `bs_anvil_fmt_bpp` / `bs_anvil_fmt_strip_srgb` / `bs_anvil_pass_sig_can_fuse` / `bs_anvil_imageblock_bpp` / `bs_anvil_hsr_bucket` | `anvil/contract/bs_anvil.h` | Stateless O(1) table-driven Metal pixel-format bpp/block/sRGB facts, exact `bs_pass_sig_t` fusion predicate [A2], TBDR imageblock bpp, and HSR bucket classifier. | Legacy 53-case `forge_rg_mtl_fmt_bpp` switch, ad-hoc pass fusion checks, or custom format tables. |
| `BS_ANVIL_OP_PASS_BEGIN` / `BS_ANVIL_OP_PASS_END` / `BS_ANVIL_OP_BARRIER` / `BS_ANVIL_OP_STAGE_BARRIER` / `BS_ANVIL_OP_INTRAPASS_BARRIER` / `BS_ANVIL_OP_PRODUCER_BARRIER` / `BS_ANVIL_OP_BLIT_COPY` / `BS_ANVIL_OP_UPLOAD_BUF` / `BS_ANVIL_OP_TEX_BOUNCE` / `BS_ANVIL_OP_TILE_DISPATCH` / `BS_ANVIL_OP_POLISH_FX` / `BS_ANVIL_OP_POLISH_POSTFX` | `anvil/contract/bs_anvil.h` | Tagged GPU timeline op-packet kinds recorded on `bs_anvil_stream_t` [A1] and dispatched via Anvil's function-pointer table (plus `BS_ANVIL_OP_POLISH_TAKEOVER`/`COUNT`). | Ad-hoc command queues or out-of-band MetalFX/PostFX encoder calls bypassing Anvil's timeline. |
| `BS_ANVIL_OP_POLISH_TAKEOVER` / `BS_ANVIL_OP_COUNT` | `anvil/contract/bs_anvil.h` | PostFX automatic takeover op-packet kind (`BLOOM_BLUR`, `REDUCE`, `MBLUR`) and total Anvil op-packet table entry count [A1]. | Calling `core_polish_contract->pfx_execute_takeover` directly outside Anvil. |
| `BS_ANVIL_MAX_COLOR_BPP_PER_SAMPLE` / `BS_ANVIL_TVB_SPLIT_WEIGHT_DEFAULT` / `bs_anvil_pso_tbdr_lane` / `bs_anvil_tile_budget_fits` / `bs_anvil_tile_budget_fits_for` / `bs_anvil_pass_sig_can_fuse_ex` / `bs_anvil_stream_set_tvb_limit` / `bs_anvil_stream_note_pso_draw` | `anvil/contract/bs_anvil.h` | Zero-lookup `bs_pso_id` TBDR lane read (`abi/bs_abi_handles.h`), default & per-instance hardware-scope tile-SRAM/bpp budget checks, TVB split limit, and PSO draw tracking. | Querying Smelter/Core for PSO TBDR lane bits or hardcoding a single GPU family's Tile-SRAM/bpp limits. |

---

## 2. Shared Instance, P3b Texture Registry & Placement Heap Pool (`anvil/contract/bs_anvil.h`)

A shared `bs_anvil_t` instance (booted by Shopkeep and surfaced via `"forge.frame.v1"`) owns two cross-frame resources:

- **Lock-free P3b texture registry (`bs_anvil_register_tex`, `bs_anvil_resolve_tex`, `bs_anvil_copy_tex`):** Maps logical texture slots (`0..65535`) to physical `bs_tex_id` handles behind a per-slot seqlock for tear-free concurrent reads. When `bs_anvil_copy_tex()` sees a full-surface copy between two compatible, unpinned textures where the source is not needed later (`src_used_later == 0`), it swaps their physical backing in O(1) with zero GPU work—and cleanly unswaps if either texture is later destroyed (`bs_anvil_destroy_tex`). Textures pinned by bindless tables (`bs_anvil_set_tex_pinned`) or freshly cleared (`BS_ANVIL_TEX_CLEARED`) are automatically protected from unsafe swaps.
- **Option A placement `MTLHeap` pool (`bs_anvil_heap_pool_*`):** Allocates transient buffers, render targets, and Cast-declared volumes on an aliasing placement heap via `core_memory_contract`, keeping transient GPU memory footprint low without calling Core directly.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_anvil_t` / `bs_anvil_remap_fn_t` / `bs_anvil_deps_t` / `bs_anvil_cfg_t` / `bs_anvil_tex_info_t` / `bs_anvil_stats_t` / `bs_anvil_create` / `bs_anvil_destroy` / `bs_anvil_end_frame` / `bs_anvil_get_stats` / `bs_anvil_optimize_pass_ops` | `anvil/contract/bs_anvil.h` | Opaque shared Anvil lifecycle (zero per-frame recording state), frame boundary, atomic TBDR/fusion/polish stats, and memoryless/dead-store pass optimizer. | Legacy `forge_rg_t` storing mutable recording state on the shared instance. |
| `bs_anvil_register_tex` / `bs_anvil_register_tex_view` / `bs_anvil_destroy_tex` / `bs_anvil_mark_tex_cleared` / `bs_anvil_set_tex_pinned` / `bs_anvil_resolve_tex` / `bs_anvil_get_tex_info` / `bs_anvil_tex_is_remapped` / `bs_anvil_tex_is_memoryless` / `bs_anvil_copy_tex` | `anvil/contract/bs_anvil.h` | Lock-free atomic P3b logical-to-physical texture registry carrying Option A `bs_tex_id` handles, zero-copy RT swap, pin guard, cross-format bounce, and destroy unswap. | Direct texture-to-texture blits without P3b swap or non-atomic slot remap arrays. |
| `bs_anvil_heap_pool_init` / `bs_anvil_heap_pool_alloc_buf` / `bs_anvil_heap_pool_alloc_tex` / `bs_anvil_heap_pool_release_buf` / `bs_anvil_heap_pool_release_tex` / `bs_anvil_heap_pool_stats` | `anvil/contract/bs_anvil.h` | Lock-protected Option A placement `MTLHeap` pool via `core_memory_contract` for transient buffers, render targets, and Cast-declared volumes with explicit aliasing. | Legacy `forge_rg_heap_pool_*` using `bs_mem_heap_*` or direct `core_resource` heap calls. |

---

## 3. Per-Recording-Stream Op-Packets, Deferred Clears, Merge & Cast Contract (`anvil/contract/bs_anvil.h`, `anvil/contract/bs_anvil_cast_contract.h`)

Anvil supports both **parallel deferred recording** and **direct single-stream emission**, plus a sealed contract for **Casts**:

- **Per-stream recording (`bs_anvil_stream_t`):** Each worker thread records passes, barriers, blits, buffer uploads (backed by a per-stream Bellows arena), tile dispatches, MetalFX scalers (`rec_polish_fx`), Two-Lane Post-FX (`rec_polish_postfx`), and automatic takeovers (`rec_polish_takeover`) into its own isolated stream. Deferred clears (up to 8 color attachments + depth/stencil) are held on the stream and folded straight into the next render pass's load action whenever possible—or flushed if read before a pass opens.
- **Submission-order merge (`bs_anvil_merge_streams`) & direct emitters (`bs_anvil_emit_*`):** Replays recorded streams onto `core_command` / `core_polish` in exact submission order (or emits immediately for single-threaded callers through `"forge.frame.v1"`).
- **Cast Contract (`anvil/contract/bs_anvil_cast_contract.h`):** The only GPU interface exposed to `casts/`. Casts ask Anvil for format facts (`fmt_block_info`, `fmt_bpp`), Anvil-owned Option A buffers/textures (`alloc_buf`, `alloc_tex`), and timeline-ordered copies (`emit_copy`)—so Casts never include `core/` or touch Metal.

```c
/* Record a render pass and a MetalFX upscale on a worker stream, then merge onto an encoder */
bs_anvil_stream_reset(stream);
bs_anvil_stream_rec_pass_begin(stream, &pass_sig, &pass_desc, nullptr, &pass_ids);
bs_anvil_stream_rec_pass_end(stream);
bs_anvil_stream_rec_polish_fx(stream, fx_id, &fx_ids, &fx_params);

bs_anvil_stream_t *streams[1] = { stream };
bs_anvil_merge_streams(anvil, streams, 1u, enc);
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_anvil_stream_t` / `bs_anvil_stream_stats_t` / `bs_anvil_stream_create` / `bs_anvil_stream_destroy` / `bs_anvil_stream_reset` / `bs_anvil_stream_get_stats` / `bs_anvil_stream_defer_clear` / `bs_anvil_stream_consume_clear` / `bs_anvil_stream_defer_depth_clear` / `bs_anvil_stream_defer_stencil_clear` / `bs_anvil_stream_consume_depth_clear` / `bs_anvil_stream_flush_clears` | `anvil/contract/bs_anvil.h` | Per-recording-stream handle [A4] owning isolated op-packet storage, Bellows upload arena, stream telemetry, and deferred color/depth/stencil clear folding. | Storing pending clear queues on shared `forge_rg_t` or emitting zero-draw clear passes. |
| `bs_anvil_stream_has_pending_clears` / `bs_anvil_stream_can_defer_clear` / `bs_anvil_stream_pending_color_count` / `bs_anvil_stream_pending_color_slot` / `bs_anvil_stream_pending_depth_info` / `bs_anvil_stream_rec_pass_begin` / `bs_anvil_stream_rec_pass_end` / `bs_anvil_stream_rec_barrier` / `bs_anvil_stream_rec_stage_barrier` / `bs_anvil_stream_rec_intrapass_barrier` / `bs_anvil_stream_rec_producer_barrier` / `bs_anvil_stream_rec_blit_copy` | `anvil/contract/bs_anvil.h` | Per-stream clear-queue queries and op-packet recorders for passes (with exact `bs_pass_sig_t` fusion [A2]), barriers, and blits. | Mutating shared encoder state from parallel threads or bypassing Anvil pass/barrier ordering. |
| `bs_anvil_pass_ids_t` / `bs_anvil_blit_ids_t` / `bs_anvil_polish_fx_ids_t` / `bs_anvil_polish_pfx_ids_t` / `bs_anvil_polish_takeover_ids_t` / `bs_anvil_stream_rec_upload_buf` / `bs_anvil_stream_rec_tex_bounce` / `bs_anvil_stream_rec_tile_dispatch` / `bs_anvil_stream_rec_polish_fx` / `bs_anvil_stream_rec_polish_postfx` / `bs_anvil_stream_rec_polish_takeover` / `bs_anvil_stream_note_hsr_draw` | `anvil/contract/bs_anvil.h` | Op-packet ID bundles and recorders for uploads, bounces, tile dispatches, MetalFX/PostFX/Takeovers [A1], and HSR counting. | Direct `core_polish` execution outside Anvil or leaking `core/contract/*.h` IDs into Patrons. |
| `bs_anvil_stream_execute` / `bs_anvil_merge_streams` / `bs_anvil_emit_polish_postfx` / `bs_anvil_emit_polish_takeover` / `bs_anvil_emit_polish_alias_selftest` | `anvil/contract/bs_anvil.h` | Stream replay, submission-order multi-stream merge [A4], and immediate Option A PostFX, Takeover, and placed-heap alias selftest emitters onto `core_polish` [A1]. | Calling `core_polish->pfx_execute*` or legacy `forge_postfx_execute*` from Patrons or Forge. |
| `bs_anvil_emit_begin_pass` / `bs_anvil_emit_end_pass` / `bs_anvil_emit_barrier` / `bs_anvil_emit_stage_barrier` / `bs_anvil_emit_intrapass_barrier` / `bs_anvil_emit_producer_barrier` / `bs_anvil_emit_blit_copy` / `bs_anvil_emit_upload_buf` / `bs_anvil_emit_tile_dispatch` / `bs_anvil_get_tile_size` / `bs_anvil_emit_polish_fx` | `anvil/contract/bs_anvil.h` | Direct immediate emitters onto an active `bs_core_cmd_enc_t` for single-stream callers via `core_command_contract` and `core_polish_contract`. | Calling raw `core_command` / `core_polish` / legacy `bs_core_hal_v1_t` encoder calls from Patrons. |
| `BS_ANVIL_CAST_CONTRACT_ABI_V1` / `BS_ANVIL_CAST_TEX_SHADER_READ` / `BS_ANVIL_CAST_TEX_SHADER_WRITE` / `BS_ANVIL_CAST_TEX_FORMAT_VIEW` / `BS_ANVIL_CAST_COPY_TEX_TO_BUF` / `BS_ANVIL_CAST_COPY_BUF_TO_TEX` / `bs_anvil_cast_tex_desc_t` / `bs_anvil_cast_copy_t` / `bs_anvil_cast_contract_v1_t` / `bs_anvil_cast_get_contract_v1` | `anvil/contract/bs_anvil_cast_contract.h` | Pure-C23 Anvil contract table for Casts (`casts/`): format queries, Anvil-owned Option A buffer/texture allocation, and timeline copy emission (zero Core headers). | Allowing Casts to include `core/` headers, allocate GPU memory directly, or bypass Anvil's timeline. |
