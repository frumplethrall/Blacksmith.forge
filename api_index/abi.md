# `abi/` — Shared Types, Handles & Wire Formats

## What `abi/` Does

`abi/` is the shared vocabulary at the very bottom of Blacksmith. Every box—from Core and Spine engines up to Shopkeep, Wine frontends, and external `.patron` plugins—can include `abi/` headers safely because they contain **only plain C23 types, enums, and constants**: no functions, no global state, no Metal headers, and no OS calls (they include only `<stdint.h>`, `<stddef.h>`, `<stdbool.h>`, or sibling `bs_abi_*.h` files).

Keeping shared facts here solves a common architecture problem: Core never needs to know about Vulkan or Direct3D, and external Patrons never need to include Objective-C or another Patron's source tree just to pass a texture handle, pixel format, window event, or service vtable across a boundary.

---

## 1. Opaque GPU Handles & Fast TBDR Hints (`abi/bs_abi_handles.h`)

Instead of passing raw Objective-C `id<MTLBuffer>` or `id<MTLTexture>` pointers around—which would leak Metal into C code and risk use-after-free bugs—Core hands back tiny **64-bit value-type handles** such as `bs_buf_id`, `bs_tex_id`, `bs_pso_id`, and `bs_event_id`.

- **`raw == 0` means invalid.** Always check handles with `BS_TEX_ID_IS_VALID(h)` (or `BS_ID_IS_VALID(h)`).
- **Stale handles are caught automatically.** Each handle packs a slot index (`[31:0]`) and a 24-bit generation counter (`[55:32]`), so destroying a resource and reusing its slot never silently touches the wrong object.
- **Zero-lookup TBDR hints on `bs_pso_id`.** Render pipeline handles stamp 8 bits of immutable metadata into `[63:56]` (opaque vs. discard vs. blended lane, depth write, mesh shader, rasterizer off). That lets Anvil classify draws for Apple Silicon's tile-based GPU without locking or querying Core on the hot draw path.

```c
bs_tex_id tex = res->vt->create_tex(res->res, &desc);
if (!BS_TEX_ID_IS_VALID(tex)) return -1;

/* Zero-lookup TBDR lane read inside Anvil's draw path */
uint8_t lane = BS_PSO_ID_TBDR_LANE(pso);
if (lane == BS_PSO_TBDR_LANE_OPAQUE) { /* front-to-back HSR friendly */ }
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_gpu_addr_t` / `bs_gpu_res_id_t` / `BS_ID_IS_VALID` / `bs_event_id` / `BS_EVENT_ID_IS_VALID` / `bs_buf_id` / `BS_BUF_ID_IS_VALID` / `bs_tex_id` / `BS_TEX_ID_IS_VALID` / `bs_heap_id` / `BS_HEAP_ID_IS_VALID` / `bs_smp_id` | `abi/bs_abi_handles.h` | Generation-tagged opaque value-struct GPU handles (`raw == 0` invalid) and raw 64-bit GPU virtual address / Tier-2 resource ID types for Sync and Resource lanes. | Passing raw `id<MTL*>` pointers, caller-chosen `(slot, gen)` pairs, or duplicating handle structs across contract headers. |
| `BS_SMP_ID_IS_VALID` / `bs_as_id` / `BS_AS_ID_IS_VALID` / `bs_view_pool_id` / `BS_VIEW_POOL_ID_IS_VALID` / `bs_rate_map_id` / `BS_RATE_MAP_ID_IS_VALID` / `bs_io_file_id` / `BS_IO_FILE_ID_IS_VALID` / `bs_tensor_id` / `BS_TENSOR_ID_IS_VALID` / `bs_fx_id` | `abi/bs_abi_handles.h` | Opaque generation-tagged handles and validity predicates for samplers, RT acceleration structures, view pools, VRS rate maps, async IO files, ML tensors, and MetalFX scalers. | Raw `MTLAccelerationStructure`/`MTLTensor`/`MTL4FX*` pointers or caller-indexed slot integers across contracts. |
| `BS_FX_ID_IS_VALID` / `bs_lib_id` / `BS_LIB_ID_IS_VALID` / `bs_pso_id` / `BS_PSO_ID_IS_VALID` / `bs_cpso_id` / `BS_CPSO_ID_IS_VALID` / `bs_ds_id` / `BS_DS_ID_IS_VALID` / `bs_bin_func_id` / `BS_BIN_FUNC_ID_IS_VALID` / `bs_vft_id` | `abi/bs_abi_handles.h` | Opaque generation-tagged handles and validity predicates for compiled libraries, render/compute PSOs, depth-stencil states, binary functions, and visible function tables. | Raw `id<MTLLibrary>`/`id<MTL*PipelineState>` pointers or private handle typedefs inside Forge/Spine/Core headers. |
| `BS_VFT_ID_IS_VALID` / `bs_tile_pso_id` / `BS_TILE_PSO_ID_IS_VALID` / `bs_ift_id` / `BS_IFT_ID_IS_VALID` / `bs_ml_pso_id` / `BS_ML_PSO_ID_IS_VALID` | `abi/bs_abi_handles.h` | Opaque generation-tagged handles and validity predicates for TBDR tile PSOs, RT intersection function tables, and Metal 4 ML pipeline states. | Raw `MTLIntersectionFunctionTable` or `MTL4MachineLearningPipelineState` pointers across contracts. |
| `BS_PSO_TBDR_SHIFT` / `BS_PSO_TBDR_MASK` / `BS_PSO_TBDR_LANE_MASK` / `BS_PSO_TBDR_LANE_OPAQUE` / `BS_PSO_TBDR_LANE_DISCARD` / `BS_PSO_TBDR_LANE_BLENDED` / `BS_PSO_TBDR_LANE_SPECIAL` | `abi/bs_abi_handles.h` | Immutable zero-lookup TBDR lane bitfield layout and 2-bit lane IDs (`OPAQUE`/`DISCARD`/`BLENDED`/`SPECIAL`) stamped in `bs_pso_id.raw[63:56]`. | Sidecar PSO metadata tables or cross-Spine Smelter/Core queries inside Anvil's hot draw loop. |
| `BS_PSO_TBDR_FLAG_DISCARD` / `BS_PSO_TBDR_FLAG_BLENDED` / `BS_PSO_TBDR_FLAG_DEPTH_WR` / `BS_PSO_TBDR_FLAG_FLEX_MAP` / `BS_PSO_TBDR_FLAG_MESH` / `BS_PSO_TBDR_FLAG_RAST_OFF` / `BS_PSO_ID_TBDR_META` / `BS_PSO_ID_TBDR_LANE` | `abi/bs_abi_handles.h` | Zero-lookup TBDR hazard/mode flags (`DISCARD`, `BLENDED`, `DEPTH_WR`, `FLEX_MAP`, `MESH`, `RAST_OFF`) and extractors on `bs_pso_id` handles. | Shifting `bs_pso_id.raw` manually or querying Core PSO slots to classify TBDR draw lanes. |

---

## 2. Pass Signatures & Hardware Binding Limits (`abi/bs_abi_pass_sig.h`, `abi/bs_abi_binding.h`)

These two headers describe the **shape of a render pass** and the **hard ceilings of Apple Metal 4 hardware**:

- **`bs_pass_sig_t`** records up to 8 color formats, depth/stencil formats, sample count, and whether rasterization is enabled, plus a precomputed 64-bit `hash`. Anvil compares two pass signatures to decide whether two adjacent render passes can safely be merged into one tile pass (saving a full VRAM round-trip on Apple Silicon).
- **`bs_abi_binding.h`** defines only Apple Metal 4's real hardware ceilings—`31` buffer slots, `128` texture slots, `16` sampler slots, `31` vertex attributes, and `31` vertex buffer layouts—plus `bs_spec_const_t` for passing scalar shader specialization constants (`bool`, 8/16/32-bit ints, half, float). Guest-specific slot layouts (like Vulkan's push-constant buffer index) stay private inside their own Patron.

```c
bs_spec_const_t sc = { .index = 0u, .type = BS_SPEC_UINT32 };
uint32_t mode = 2u;
bs_mem_copy(NULL, sc.value, sizeof(sc.value), &mode, sizeof(mode));
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_ABI_MAX_COLOR_ATTS` / `bs_pass_sig_t` | `abi/bs_abi_pass_sig.h` | Render-pass / PSO attachment format, sample-count, and rasterization signature shared across Patrons, Smelter, Tongs, Anvil (pass fusion), and Core lanes. | Core-private `bs_core_pass_sig_t` or duplicate attachment-compatibility structs in Anvil/Patrons. |
| `BS_ABI_MAX_ARG_BUFS` / `BS_ABI_MAX_ARG_TEXS` / `BS_ABI_MAX_ARG_SMPS` / `BS_ABI_MAX_VTX_ATTRS` / `BS_ABI_MAX_VTX_BINDS` | `abi/bs_abi_binding.h` | Verified Apple Metal 4 hardware ArgumentTable (`31` buf, `128` tex, `16` smp) and vertex-descriptor (`31` attrs/layouts) scope ceilings. | Hardcoding guest slot numbers or arbitrary sub-hardware ceilings in Core, Spine, or Forge. |
| `BS_SPEC_BOOL` / `BS_SPEC_INT8` / `BS_SPEC_UINT8` / `BS_SPEC_INT16` / `BS_SPEC_UINT16` / `BS_SPEC_INT32` / `BS_SPEC_UINT32` / `BS_SPEC_HALF` / `BS_SPEC_FLOAT` / `bs_spec_const_t` | `abi/bs_abi_binding.h` | Shared hardware specialization-constant scalar type tags and packed 8-byte payload descriptor shared by Core, Smelter, Forge, and Patrons. | Including `core/include/bs_core_abi.h` from Smelter or Patrons solely for specialization-constant descriptors. |

---

## 3. Neutral Pixel Formats & Pipeline Enums (`abi/bs_abi_formats.h`)

Every graphics API has its own numbering for pixel formats, vertex formats, blend factors, and depth compare ops. Instead of copying byte-size and block-dimension tables in five different places, `bs_abi_formats.h` stores one canonical X-macro list (`BS_PIXEL_FORMAT_LIST` and `BS_VERTEX_FORMAT_LIST`).

Core expands that list to map neutral formats to `MTLPixelFormat`, Anvil uses it to compute tile memory budgets, and each Patron translates its guest API (`VkFormat` or `DXGI_FORMAT`) into these neutral enums.

```c
/* Expand an O(1) lookup table of pixel format facts at compile time */
static constexpr bs_pixel_fmt_info_t kFmtInfo[] = {
#define X(name, b, bw, bh, dt, fl) [name] = { b, bw, bh, dt, fl },
    BS_PIXEL_FORMAT_LIST(X)
#undef X
};
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_tex_kind_t` / `bs_tex_dtype_t` / `bs_fmt_flag_bits_t` / `bs_pixel_fmt_info_t` / `BS_PIXEL_FORMAT_LIST` / `bs_pixel_format_t` / `bs_vertex_fmt_info_t` / `BS_VERTEX_FORMAT_LIST` / `bs_vertex_format_t` | `abi/bs_abi_formats.h` | Platform- and guest-neutral pixel/vertex format enums and header-only X-macro fact tables (block bytes, block width/height, dtype, flags, vertex stride/components). | Leaking raw Apple `MTLPixelFormat`/`MTLVertexFormat` values across contracts or duplicating byte-size/block-dim tables. |
| `bs_blend_factor_t` / `bs_blend_op_t` / `bs_compare_func_t` / `bs_stencil_op_t` / `bs_cull_mode_t` / `bs_winding_t` / `bs_prim_type_t` / `bs_index_type_t` / `bs_load_op_t` / `bs_store_op_t` / `bs_color_write_mask_t` / `bs_stage_bits_t` | `abi/bs_abi_formats.h` | Platform- and guest-neutral blend, compare, stencil, raster, primitive, load/store, write-mask, and stage-barrier enums (plus `bs_swizzle_t`). | Hardcoding Metal or Vulkan enum integers across Forge, Spine, Casts, or Core contract headers. |

---

## 4. Display Metrics, Display Wire Protocol & HUD Snapshot (`abi/bs_abi_display_*.h`, `abi/bs_abi_hud_snapshot.h`)

These four small headers carry display and performance state across process and layer boundaries:

- **`bs_display_metrics_t`** holds live screen and window pixel sizes, refresh rate, fullscreen/headless flags, and macOS `display_id`.
- **`bs_display_cmd_t`** is the wire packet used between `display.patron`, Shopkeep Ingress, and Wine's macOS display driver to forward focus, cursor, keyboard, and raw mouse events.
- **`bs_display_state_file_t`** (`BSDP` v2, up to 256 display modes) is written atomically by `window/` so Wine's `EnumDisplaySettings` sees the exact resolutions and refresh rates of the user's Mac display.
- **`bs_hud_snapshot_t`** holds the active Hardware Temper machine summary (`temper_tag`, `temper_overridden`), latest FPS, 1% low, frame/GPU ms, CPU %, VRAM/RAM, and a 128-sample frame-time graph published by Nibbler and drawn by the on-screen Profiler HUD.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_display_metrics_t` | `abi/bs_abi_display_metrics.h` | Live host display & window pixel metrics (`display_w/h`, `refresh_hz`, `window_w/h`, fullscreen/headless/vsync flags, `display_id`) shared across `window/`, Core, Forge, and Patrons. | Duplicating display geometry structs or reading `NSWindow`/`NSScreen` directly outside `window/`. |
| `BS_DISPLAY_SDL_REL_UNKNOWN` / `BS_DISPLAY_FACT_WINEMAC` / `BS_DISPLAY_FACT_SDL` / `BS_DISPLAY_FACT_HEADLESS` / `BS_DISPLAY_FACT_GDI` / `BS_DISPLAY_KEYSTATE_DOWN` / `BS_DISPLAY_KEYSTATE_UP` / `BS_DISPLAY_KEYSTATE_GENERIC_UP` / `bs_display_op` / `bs_display_cmd_t` | `abi/bs_abi_display_cmd_wire.h` | Display & input wire command opcodes, surface environment flags, and `bs_display_cmd_t` payload shared between `display.patron`, Wine driver, and PE WSI. | Including `shopkeep/ingress/include/` from Patrons or duplicating display-command structs across Wine and Forge. |
| `BS_DISPLAY_STATE_MAGIC` / `BS_DISPLAY_STATE_VER` / `BS_DISPLAY_MAX_MODES` / `bs_display_mode_desc_t` / `bs_display_state_file_t` | `abi/bs_abi_display_state_wire.h` | Binary display-state wire file format shared between `window/` (atomic publisher) and `Blacksmith.vineyard` display driver (consumer). | Duplicating display-mode wire structs or ad-hoc IPC file formats between `window/` and Wine display drivers. |
| `BS_HUD_GRAPH_SAMPLES` / `bs_hud_snapshot_t` | `abi/bs_abi_hud_snapshot.h` | Shared HUD telemetry snapshot layout (Temper machine identity, GPU/CPU labels, FPS/frametime stats, VRAM/RAM, 128-sample graph) published by Nibbler and pulled by `core_display`/`window/`. | Duplicating HUD structs in `window/` or Forge headers, or pushing Core-owned structs into Nibbler. |

---

## 5. Post-FX & Polish Descriptors (`abi/bs_abi_polish_types.h`)

Blacksmith's built-in Two-Lane Post-FX pipeline splits screen-space effects into two lanes tuned for Apple Silicon:

- **Lane 2 (multi-scale pyramids):** Bloom, SMAA anti-aliasing, and Motion Blur, using transient heap-aliased intermediate textures.
- **Lane 1 (single-pass / tile SRAM):** CAS sharpening, ACES/AgX/Neutral tonemapping, tetrahedral 3D `.cube` LUTs, SDR-to-EDR headroom boost (for XDR/HDR displays), film grain/vignette/dither, and custom AIR point ops—all tracked by an explicit 4-state color-space machine (Linear HDR → Display Linear → sRGB / HDR10 PQ) and split cleanly around Frame Generation (`PRE_FRAMEGEN` / `POST_FRAMEGEN`).

Patrons and hosts configure these stages through `"forge.polish.v1"` using the fixed-size POD structs below, while Anvil executes them on the GPU timeline.

```c
bs_polish_pfx_stage_params_t tm = {0};
tm.tonemap.op          = BS_POLISH_PFX_TONEMAP_ACES;
tm.tonemap.exposure    = 1.0f;
tm.tonemap.white_point = 4.0f;
polish->vt->pfx_configure_stage(polish->polish, BS_POLISH_PFX_STAGE_TONEMAP, 1u, &tm);
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_POLISH_PFX_MAX_STAGES` / `BS_POLISH_PFX_MAX_HEAP_REQS` / `BS_POLISH_PFX_MAX_CUSTOM_FNS` / `BS_POLISH_PFX_PYR_MAX_MIPS` / `BS_POLISH_PFX_PYR_MAX_TAPS` / `bs_polish_pfx_color_space` / `bs_polish_pfx_phase` / `bs_polish_pfx_stage_kind` / `bs_polish_pfx_tonemap_op` / `bs_polish_pfx_gamut_mode` / `bs_polish_pfx_takeover_kind` | `abi/bs_abi_polish_types.h` | Shared pure-C23 PostFX limits, color-space FSM, FrameGen phase, stage kind, tonemap, gamut, and automatic takeover enums (zero `(slot, gen)`). | Legacy `FORGE_PFX_*`/`BS_POSTFX_*` enum duplicates across Core, Anvil, Forge, and Patrons. |
| `bs_polish_pfx_bloom_params_t` / `bs_polish_pfx_smaa_params_t` / `bs_polish_pfx_mblur_params_t` / `bs_polish_pfx_cas_params_t` / `bs_polish_pfx_tonemap_params_t` / `bs_polish_pfx_lut3d_params_t` / `bs_polish_pfx_edr_params_t` / `bs_polish_pfx_finish_params_t` / `bs_polish_pfx_custom_params_t` / `bs_polish_pfx_stage_params_t` / `bs_polish_pfx_stage_desc_t` | `abi/bs_abi_polish_types.h` | Fixed-size pure-C23 per-stage PostFX parameter PODs, tagged union, and stage descriptor shared by `core_polish`, `forge_polish`, and Patrons. | Parallel `forge_postfx_*_params_t` and `bs_postfx_*_params_t` parameter structs. |
| `bs_polish_pfx_heap_req_t` / `bs_polish_pfx_heap_plan_t` / `bs_polish_pfx_exec_plan_t` / `bs_polish_pfx_frame_desc_t` / `bs_polish_pfx_stats_t` / `bs_polish_pfx_pyramid_desc_t` / `bs_polish_pfx_mblur_takeover_desc_t` / `bs_polish_pfx_takeover_desc_t` | `abi/bs_abi_polish_types.h` | Pure-C23 placed-heap lifetime plan, frame execution plan/metadata, stats, and pyramid/MBlur takeover PODs (Option A handles pass separately). | Legacy `bs_mem_heap_plan_t`, `forge_postfx_frame_desc_t`, or `(slot, gen)` takeover structs. |

---

## 6. Window, Input, Cursor, Gamepad & Overlay Events (`abi/bs_abi_window_types.h`)

Whenever the user resizes the window, presses a key, moves a hardware mouse (`GCMouse` raw deltas), plugs in a controller (up to 4 players), or hits a Blacksmith hotkey (`Ctrl+Cmd+H/P/L/K`), `window/` packages that event into these pure-C23 structs and delivers it through Forge's `on_event()` callback. Overlay descriptors and picture-rect geometry also live here so `overlay.patron` never needs to include `window/include/`.

```c
static int my_on_event(void *ctx, uint32_t kind, const void *body, uint32_t len) {
    if (kind == BS_FORGE_EVENT_WINDOW && len >= sizeof(bs_window_event_t)) {
        const bs_window_event_t *we = (const bs_window_event_t *)body;
        if (we->event_type == BS_WINDOW_EVENT_RESIZE) { /* handle we->w x we->h */ }
    }
    return BS_FORGE_OK;
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_WINDOW_OK` / `BS_WINDOW_EVENT_RESIZE` / `BS_WINDOW_EVENT_CLOSE` / `BS_WINDOW_EVENT_FOCUS` / `bs_window_event_t` / `bs_input_event_t` / `BS_GAMEPAD_MAX_PLAYERS` / `bs_gamepad_state_t` / `bs_gamepad_event_t` / `BS_CURSOR_MAX_DIM` / `bs_cursor_snapshot_t` / `bs_cursor_debug_state_t` | `abi/bs_abi_window_types.h` | Pure-C23 window/input/gamepad/cursor PODs and status/event enums shared across `window/`, Forge `"host.window.v1"`, and Patrons without `window/include/`. | Including `window/include/bs_window.h` from Patrons or Forge contracts solely for event/cursor/gamepad POD types. |
| `BS_WINDOW_MAX_OVERLAYS` / `bs_overlay_id_t` / `BS_OVERLAY_KIND_METAL_LAYER` / `BS_OVERLAY_KIND_IOSURFACE` / `BS_OVERLAY_KIND_HUD` / `BS_OVERLAY_ANCHOR_FULL_PICTURE` / `BS_OVERLAY_ANCHOR_CUSTOM_RECT` / `BS_OVERLAY_ANCHOR_COUNT` / `bs_window_rect_t` / `bs_overlay_desc_t` | `abi/bs_abi_window_types.h` | Pure-C23 overlay slot ID, kind/anchor enums, picture-rect geometry, and overlay descriptor POD shared across `window/`, Forge, and `overlay.patron`. | Including `window/include/bs_window_overlay.h` from Patrons or Forge contracts solely for overlay POD types. |
| `BS_WINDOW_HOTKEY_HUD_TOGGLE` / `BS_WINDOW_HOTKEY_HUD_RESET` / `BS_WINDOW_HOTKEY_HUD_CYCLE_POS` / `BS_WINDOW_HOTKEY_NIBBLER_CAPTURE` / `BS_WINDOW_HOTKEY_FRAME_CAPTURE` | `abi/bs_abi_window_types.h` | Standard macOS hotkey action IDs (`1..5`, defaults `Ctrl+Cmd+H/Shift+H/P/L/K`) delivered from `window/` through Shopkeep and `BS_FORGE_EVENT_HOTKEY`. | Hardcoding raw macOS virtual keycodes or private hotkey integers across Shopkeep or Patrons. |
| `BS_WINDOW_HOTKEY_COUNT` / `BS_WINDOW_KEYCODE_UNBOUND` / `BS_WINDOW_MOD_NONE` / `BS_WINDOW_MOD_CMD` / `BS_WINDOW_MOD_CTRL` / `BS_WINDOW_MOD_OPT` / `BS_WINDOW_MOD_SHIFT` / `bs_window_hotkey_bind_t` / `bs_window_hotkey_table_t` | `abi/bs_abi_window_types.h` | Dynamic Nibbler/HUD hotkey modifier bitmask, unbound sentinel, binding POD, and 5-slot table shared across window/, Shopkeep, and SDK apps. | Hardcoding fixed Ctrl+Cmd virtual keycodes or inventing separate hotkey config structs in external apps. |
| `BS_PATRON_HOTKEY_STEM_MAX` / `BS_PATRON_HOTKEY_ACTION_MAX` / `BS_PATRON_HOTKEY_LABEL_MAX` / `BS_PATRON_HOTKEY_MAX_PER` / `BS_PATRON_HOTKEY_TABLE_MAX` / `bs_patron_hotkey_event_t` / `bs_patron_hotkey_entry_t` / `bs_window_patron_hotkey_table_t` | `abi/bs_abi_window_types.h` | Pure-C23 declarative Patron hotkey limits, event payload (`BS_FORGE_EVENT_PATRON_HOTKEY`), binding entry, and 64-slot host table. | Tracking manual modifier key state inside Patrons or hardcoding Patron shortcuts in Shopkeep or external apps. |

---

## 7. Shared GPU & Ingress Wire Payloads (`abi/bs_abi_gpu_wire.h`, `abi/bs_abi_ingress_wire.h`)

Windows games running under Wine talk to Blacksmith across an ABI boundary (Windows PE DLLs → Shopkeep Ingress → macOS Patrons). These two headers define fixed-width, architecture-safe request structs so both sides agree on exact field layouts:

- **`bs_abi_gpu_wire.h`** holds hardware Ray Tracing (BLAS/TLAS build, instances, intersection tables), MetalFX scaler/encode descriptors, Metal 4 ML tensor/pipeline descriptors, and async storage IO requests.
- **`bs_abi_ingress_wire.h`** holds shared Shopkeep Ingress PE bridge symbols, status/window enums, 936B startup POD, and GDI flush/blit descriptors (vendor upscalers own their own Guest RPC wire structs out of tree via `"guest.rpc.<name>"`).

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_CORE_INDEX_U16` / `BS_CORE_INDEX_U32` / `BS_CORE_MAX_VIEWPORTS` / `bs_core_sample_pos_t` / `bs_core_vtx_amp_view_mapping_t` / `BS_CORE_RT_MAX_ACCEL_STRUCTS` / `BS_CORE_RT_MAX_GEOMS` / `BS_CORE_RT_MAX_EXT_GEOMS` / `bs_core_rt_as_sizes_t` / `bs_core_rt_tri_geom_t` / `bs_core_rt_build_desc_t` / `bs_core_rt_instance_t` | `abi/bs_abi_gpu_wire.h` | Shared pure-C23 viewport, sample-position, vertex-amplification, and hardware ray-tracing acceleration-structure wire PODs/limits. | Including `core/include/bs_core_abi.h` from Wine PE/ICD or duplicating RT wire structs across layers. |
| `BS_CORE_RT_GEOM_TRIANGLES` / `BS_CORE_RT_GEOM_AABBS` / `BS_CORE_RT_GEOM_FLAG_OPAQUE` / `BS_CORE_RT_GEOM_FLAG_NO_DUP_ANYHIT` | `abi/bs_abi_gpu_wire.h` | Hardware RT BLAS geometry-type tags and per-geometry opaque / no-duplicate-any-hit invocation flags (`bs_core_rt_tri_geom_t.opaque`). | Hardcoding `0/1` geometry flags or dropping `VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR` across Wine FE and Core RT. |
| `bs_core_rt_isect_table_desc_t` / `BS_CORE_FX_SPATIAL` / `BS_CORE_FX_TEMPORAL` / `BS_CORE_FX_TEMPORAL_DENOISED` / `BS_CORE_FX_FRAME_INTERP` / `bs_core_fx_desc_t` / `bs_core_fx_encode_t` / `bs_core_tensor_desc_t` / `bs_core_ml_pso_desc_t` / `bs_core_ml_dispatch_t` / `bs_core_io_load_buf_t` / `bs_core_io_load_tex_t` | `abi/bs_abi_gpu_wire.h` | Shared pure-C23 RT intersection-table, MetalFX scaler/encode, ML tensor/PSO/dispatch, and async storage IO wire PODs. | Including `core/include/bs_core_abi.h` from Wine PE/ICD shims or duplicating MetalFX/ML/IO wire descriptors. |
| `P_GDI_FLUSH_BOTTOM_UP` / `P_GDI_FLUSH_OPAQUE_ALPHA` / `P_GDI_FLUSH_PRESENT` / `p_gdi_rect_t` / `p_gdi_flush_desc_t` / `p_gdi_blit_desc_t` | `abi/bs_abi_ingress_wire.h` | Shared pure-C23 GDI flush/blit wire flags and fixed-width payload descriptors. | Including external `gdi.patron` headers from Wine drivers or duplicating GDI wire structs. |
| `BS_INGRESS_ABI_VERSION` / `BS_INGRESS_MAX_PATRON_CHANNELS` / `BS_INGRESS_PATRON_CAP_MAX` / `BS_INGRESS_PE_DLL_NAME` / `BS_INGRESS_PE_SYM_START` / `BS_INGRESS_PE_SYM_DISPATCH` / `BS_INGRESS_PE_SYM_STOP` / `bs_ingress_pe_start_args_t` / `bs_ingress_pe_start_fn_t` / `bs_ingress_pe_dispatch_fn_t` / `bs_ingress_pe_stop_fn_t` | `abi/bs_abi_ingress_wire.h` | Canonical Win32 PE ingress DLL/export names, ABI/channel limits, 936B startup POD, and PE bridge entry typedefs shared across Blacksmith, SDK, and Patrons. | Hardcoding "bs_forge_ingress.dll", legacy C2 PE export names, or duplicating 936B startup structs in Wine/SDK/Patrons. |
| `BS_INGRESS_OK` / `BS_INGRESS_ERR_INVALID` / `BS_INGRESS_ERR_NOMEM` / `BS_INGRESS_ERR_FULL` / `BS_INGRESS_ERR_FAILED` / `BS_INGRESS_ERR_MISSING_CAP` / `BS_INGRESS_WINDOW_HEADLESS` / `BS_INGRESS_WINDOW_FULL` / `BS_INGRESS_WINDOW_GDI_ONLY` | `abi/bs_abi_ingress_wire.h` | Shared Shopkeep Ingress wire status codes (including missing Patron capability) and windowing mode selectors (HEADLESS/FULL/GDI_ONLY). | Hardcoding raw negative error integers or duplicating window-mode values across Wine PE bridges, SDK, and Patrons. |
| `BS_INGRESS_OP_DISP_SURFACE` / `BS_INGRESS_OP_DISP_SWAPCHAIN` / `BS_INGRESS_OP_DISP_PRESENT` / `BS_INGRESS_OP_DISP_WAIT_CMDS` / `BS_INGRESS_OP_DISP_WAKE` / `BS_INGRESS_OP_DISP_INJECT_INPUT` / `BS_INGRESS_OP_CORE_GET_UMA` / `BS_INGRESS_OP_CORE_SET_UMA` / `BS_INGRESS_OP_DISP_ATTACH_LAYER` / `BS_INGRESS_OP_PATRON_BIND` / `BS_INGRESS_OP_PATRON_CALL` / `BS_INGRESS_OP_PATRON_BATCH` | `abi/bs_abi_ingress_wire.h` | Canonical Shopkeep Ingress wire opcodes for Display, external Metal layer, Core UMA, GDI, Post-FX, Overlays, and generic Patron Guest RPC (`20..102`). | Hardcoding raw opcode numbers (`20..102`) in Wine PE bridges, Blacksmith SDK, or out-of-tree Patrons. |
| `bs_ingress_disp_surface_t` / `bs_ingress_disp_swapchain_t` / `bs_ingress_disp_present_t` / `bs_ingress_disp_wait_t` / `bs_ingress_disp_input_t` / `BS_INGRESS_DISP_LAYER_FLAG_DETACH` / `bs_ingress_disp_attach_layer_t` | `abi/bs_abi_ingress_wire.h` | Fixed-width Display & input ingress wire payloads for surface attach, swapchain resize, present, command wait, input injection, and external Metal layer attach. | Duplicating display wire PODs in Blacksmith SDK, Win32 Patron display bridges, or macOS WSI adapters. |
| `BS_INGRESS_UNIX_SO_NAME` / `BS_INGRESS_UNIX_SYM_DISPATCH` / `BS_INGRESS_UNIX_SYM_SET_SINK` / `BS_INGRESS_UNIX_SYM_SET_WAKE` / `BS_INGRESS_UNIX_SYM_HAS_WAITER` / `bs_ingress_unix_dispatch_fn_t` / `bs_ingress_hw_input_sink_fn_t` / `bs_ingress_set_hw_input_sink_fn_t` / `bs_ingress_cmd_wake_fn_t` / `bs_ingress_set_cmd_wake_cb_fn_t` / `bs_ingress_has_dedicated_waiter_fn_t` | `abi/bs_abi_ingress_wire.h` | Canonical UnixLib ingress library/dlsym symbol names and callback typedefs shared across bs_forge_ingress.so and out-of-tree Wine drivers. | Including private wine/include/bs_wine_abi.h or hardcoding bs_wine_unixlib_* symbol strings in out-of-tree drivers. |
| `bs_ingress_handle_arg_t` / `bs_ingress_disp_drain_t` / `BS_INGRESS_CURSOR_MAX_DIM` / `BS_INGRESS_CURSOR_MODE_HIDDEN` / `BS_INGRESS_CURSOR_MODE_CUSTOM` / `BS_INGRESS_CURSOR_MODE_SYSTEM` / `BS_INGRESS_CURSOR_CLIP_NONE` / `BS_INGRESS_CURSOR_CLIP_WINDOW` / `BS_INGRESS_CURSOR_CLIP_LOCK` / `bs_ingress_disp_cursor_t` / `bs_ingress_disp_cursor_clip_t` | `abi/bs_abi_ingress_wire.h` | Fixed-width generic handle, display command drain, hardware cursor bitmap/mode, and cursor-clip ingress wire PODs and enums. | Including private shopkeep/ingress/include/bs_shopkeep_ingress.h from out-of-tree Wine drivers for cursor or drain payloads. |
| `bs_ingress_gdi_create_t` / `bs_ingress_gdi_resize_t` / `bs_ingress_gdi_flush_t` / `bs_ingress_gdi_title_t` / `bs_ingress_gdi_frame_t` / `bs_ingress_gdi_destroy_t` / `BS_INGRESS_OVERLAY_KIND_CPU_BGRA` / `bs_ingress_overlay_create_t` / `bs_ingress_overlay_flag_t` / `bs_ingress_overlay_upload_bgra_t` / `bs_ingress_overlay_rect_t` | `abi/bs_abi_ingress_wire.h` | Fixed-width GDI window surface lifecycle/flush and CPU-BGRA overlay ingress wire payloads shared across Shopkeep Ingress and Wine drivers. | Including private shopkeep/ingress/include/bs_shopkeep_ingress.h or duplicating GDI/overlay wire structs in out-of-tree drivers. |
| `bs_ingress_uma_info_t` / `BS_INGRESS_PTR_MASK_IN` / `BS_INGRESS_PTR_MASK_OUT` / `bs_ingress_patron_bind_t` / `bs_ingress_patron_call_t` / `bs_ingress_patron_batch_t` | `abi/bs_abi_ingress_wire.h` | Fixed-width UMA query, bidirectional WoW64 ptr_mask macros (0..15 in, 16..31 out), and generic Patron Guest RPC bind/call/batch wire PODs. | Duplicating UMA or Guest RPC bind/call/batch structs and WoW64 ptr_mask bit shifts in Blacksmith SDK or Patrons. |

---

## 8. Vulkan 1.4 Wire Protocol & Shared Patron Service Vtables (`abi/bs_abi_vk_wire.h`, `abi/bs_abi_patron_services.h`)

- **`bs_abi_vk_wire.h`** defines the binary command stream, resource/pipeline packets, RT serialization headers, BDA virtual-address bit layout, transform-feedback opcodes, and borrowed Khronos factory (`bs_vk_khronos_factory_v1_t`) shared between `wine/vk_pe/`, `blacksmith_vk_khronos.bsmith`, and external `vk.patron`.
- **`bs_abi_patron_services.h`** defines the 4 shared versioned service vtables that Shopkeep and peer Patrons speak to each other—for example, `dxvk.patron` and `vkd3d.patron` look up `"vk.v1"` (`p_vk_service_v1_t`) at runtime to borrow Vulkan without ever touching `vk.patron`'s source repo, and `spotify.patron` looks up `"overlay.v1"` (`p_overlay_service_v1_t`) to draw its widget.

```c
/* Example: how vkd3d.patron borrows Vulkan from vk.patron with zero cross-repo includes */
const p_vk_service_v1_t *vk =
    (const p_vk_service_v1_t *)svc->lookup_service(svc->host_ctx, P_VK_SERVICE_NAME);
p_vk_khronos_bridge_v1_t bridge = {0};
if (vk && vk->get_khronos_bridge(vk->ctx, &bridge) == BS_FORGE_OK) {
    /* Call bridge.create_borrowed_instance(...) on the same host bs_core_t */
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_vk_bulk_ref_t` / `VK_SUBSYS_ID` / `VK_WIRE_MAX_COLOR_ATTS` / `VK_WIRE_MAX_SPECS` / `vk_wire_spec_const_t` / `VK_WIRE_SWAPCHAIN_TEX_ID` / `VK_KIND_CREATE_SWAPCHAIN` / `VK_KIND_SUBMIT_CMDBUF` / `VK_KIND_PRESENT` / `VK_KIND_ASK` / `vk_nibbler_event_pkt_t` | `abi/bs_abi_vk_wire.h` | Shared pure-C23 Vulkan 1.4 command-stream, resource, pipeline, RT/FX/ML/IO, and Nibbler-event wire protocol between Wine PE/ICD and `vk.patron`. | Including external `vk.patron` headers or `core/include/bs_core_abi.h` from Wine PE/ICD frontends. |
| `VK_BS_DRIVER_UUID_INIT` / `VK_BS_RT_SERIAL_UUID_INIT` / `VK_RT_SERIAL_MAGIC` / `VK_RT_SERIAL_VERSION` / `VK_QTYPE_RT_COMPACT` / `VK_QTYPE_RT_SERIAL_SIZE` / `VK_QTYPE_RT_SERIAL_BLAS_PTRS` / `VK_QTYPE_RT_AS_SIZE` / `VK_RT_OP_SERIALIZE` / `VK_RT_OP_DESERIALIZE` / `vk_rt_serial_hdr_t` / `vk_rt_serial_payload_t` | `abi/bs_abi_vk_wire.h` | Canonical Vulkan 1.4 driver/RT-serialization UUIDs, RT query-type constants, serialize/deserialize cmd ops, and Vulkan 38.7.2 56B header + 40B payload PODs. | Duplicating driver UUID literals, RT query-type integers, or ad-hoc serialized AS headers across Wine PE/ICD and `vk.patron`. |
| `BS_BDA_VA_BASE` / `BS_BDA_SLOT_SHIFT` / `BS_BDA_OFF_MASK` / `BS_BDA_MAX_SLOTS` / `BS_BDA_RT_INST_META_SLOT` / `VK_WIRE_COMP_FLAG_DISPATCH_BASE` / `VK_FEAT_V14_RAY_TRACING_MAINT1` / `VK_TRACE_RAYS_IND_FLAG_INDIRECT2` / `VK_FEAT_V14_RAY_TRACING_POS_FETCH` / `VK_RT_BUILD_FLAG_ALLOW_DATA_ACCESS` / `VK_FEAT_V14_DEPTH_CLIP_ENABLE` | `abi/bs_abi_vk_wire.h` | Vulkan 64-bit BDA layout, RT instance-meta, compute `DISPATCH_BASE`, and RT maint1 / pos-fetch / depth-clip-enable wire flags shared strictly by Wine FE and `vk.patron`. | Placing Vulkan BDA layouts or Vulkan wire feature/build flags in guest-blind `abi/bs_abi_binding.h`, Smelter, Forge, or Core. |
| `VK_FEAT_V14_ROBUSTNESS2_BUF` / `VK_FEAT_V14_NULL_DESCRIPTOR` / `VK_WIRE_ROBUST_UBO` / `VK_WIRE_ROBUST_SSBO` / `VK_WIRE_ROBUST_VTX` / `VK_WIRE_ROBUST_NULL_TEX` / `VK_DS_WRITE_FLAG_HAS_SAMPLER` / `VK_DS_WRITE_FLAG_EXPLICIT_NULL` | `abi/bs_abi_vk_wire.h` | Vulkan `VK_EXT_robustness2` feature bits, per-stage robustness wire flags (asserted == `BS_SMELTER_ROBUST_*`), and descriptor-write sampler/explicit-null flags. | Hardcoding descriptor-write flag bits or scattering `VK_EXT_robustness2` capability/pipeline bits outside `abi/bs_abi_vk_wire.h`. |
| `VK_FEAT_V14_TRANSFORM_FEEDBACK` / `VK_FEAT_V14_GEOMETRY_STREAMS` / `VK_QTYPE_XFB_STREAM` / `VK_XFB_MAX_BINDINGS` / `VK_XFB_MAX_STREAMS` / `VK_CMD_BIND_XFB_BUFS` / `VK_CMD_BEGIN_XFB` / `VK_CMD_END_XFB` / `VK_CMD_DRAW_INDIRECT_BYTE_COUNT` / `vk_cmd_bind_xfb_bufs_t` / `vk_cmd_xfb_state_t` / `vk_cmd_draw_ind_byte_cnt_t` | `abi/bs_abi_vk_wire.h` | Vulkan `VK_EXT_transform_feedback` feature bits, stream-query type, binding/stream limits, and wire command PODs shared by Wine FE and `vk.patron`. | Duplicating transform-feedback wire structs, query-type IDs, or binding limits across Wine PE/ICD and `vk.patron`. |
| `BS_VK_BORROWED_ABI_V1` / `BS_VK_KHRONOS_FACTORY_SYM` / `bs_vk_abi_proc_fn_t` / `bs_vk_abi_gipa_fn_t` / `bs_vk_borrowed_backend_v1_t` / `bs_vk_khronos_factory_v1_t` / `VK_WIRE_MAX_INST_EXTS` / `VK_WIRE_MAX_DEV_EXTS` | `abi/bs_abi_vk_wire.h` | Borrowed Khronos frontend DIP factory contract and wire extension table capacity bounds (`32` inst, `160` dev) for `vk_wire_caps_blob_t`. | Hardcoding `16u`/`96u` extension caps across Wine FE and `vk.patron`, or double-booting Shopkeep/Core. |
| `VK_FEAT_CORE_PIPELINE_STATISTICS` / `VK_QTYPE_PIPELINE_STATISTICS` / `VK_PSTAT_MASK_ALL` / `VK_FEAT_CORE_WIDE_LINES` / `VK_FEAT_CORE_LOGIC_OP` / `VK_WIRE_IMG_CREATE_EXTERNAL` / `VK_FE_NIB_WAIT_RETRY` / `VK_FEAT_V14_MUTABLE_DESC_TYPE` / `VK_FEAT_EXT_ROBUSTNESS2_IMG` | `abi/bs_abi_vk_wire.h` | Core `pipelineStatisticsQuery`/`wideLines`/`logicOp`, `mutable_descriptor_type`/`robustImageAccess2` bits, pstat mask, external-image flag, wait-retry code. | Hardcoding `query_type == 1u`, `0x7FFu`, `wideLines`/`logicOp`/mutable/robustness2/external-image flags, or ad-hoc wait-retry codes. |
| `VK_RPC_CAP_NAME` / `VK_RPC_MAX_PAR_RECS` / `VK_RPC_OP_REC_CREATE` / `VK_RPC_OP_REC_DESTROY` / `VK_RPC_OP_EXEC_PARALLEL` / `VK_RPC_OP_COMMIT_PARALLEL` / `VK_RPC_OP_MAP_BUF_UMA` / `VK_RPC_OP_MAP_MEM_UMA` / `VK_RPC_OP_READBACK_TEX` / `VK_RPC_OP_FLUSH_COMPILES` | `abi/bs_abi_vk_wire.h` | Dynamic `"guest.rpc.vk"` channel name, max parallel recorders, and auxiliary RPC sub-ops (`1001..1008`) routed over `BS_INGRESS_OP_PATRON_CALL`. | Retired hardcoded `BS_INGRESS_OP_VK_*` or `BS_INGRESS_OP_CORE_READBACK_TEX` ingress opcodes in `shopkeep/ingress/`. |
| `vk_rpc_exec_parallel_in_t` / `vk_rpc_commit_parallel_in_t` / `vk_rpc_map_uma_out_t` / `vk_rpc_readback_tex_in_t` | `abi/bs_abi_vk_wire.h` | Fixed-width pointer-first PODs for `"guest.rpc.vk"` parallel recording, UMA mapping, and texture readback with bidirectional WoW64 `ptr_mask` support. | Retired `bs_ingress_vk_*_t` or `bs_ingress_readback_tex_t` structs inside `bs_shopkeep_ingress.h`. |
| `VK_ALLOC_ID_DSL` / `VK_ALLOC_ID_SHADER` / `VK_ALLOC_ID_CMDBUF` / `VK_ALLOC_ID_TEX` / `VK_ALLOC_ID_RP` / `VK_ALLOC_ID_FB` / `VK_ALLOC_ID_PL` / `VK_ALLOC_ID_GPSO` / `VK_ALLOC_ID_CPSO` / `VK_ALLOC_ID_RT_PSO` | `abi/bs_abi_vk_wire.h` | Host-owned `VK_ASK_ALLOC_ID` object kinds (1..10: DSL, shader, cmdbuf, tex, renderpass, framebuffer, pipeline layout, and gfx/compute/RT PSOs). | Client-local per-`VkInstance` ID pools in `wine/vk_pe/` that collide across multi-instance processes. |
| `VK_ALLOC_ID_QPOOL` / `VK_ALLOC_ID_EVENT` / `VK_ALLOC_ID_BUF` / `VK_ALLOC_ID_MEM` / `VK_ALLOC_ID_SMP` / `VK_ALLOC_ID_RT_AS` / `VK_ALLOC_ID_MODE_NORMAL` / `VK_ALLOC_ID_MODE_TOP` / `VK_ALLOC_ID_MODE_CLAIM` | `abi/bs_abi_vk_wire.h` | Host-owned `VK_ASK_ALLOC_ID` resource kinds (11..16: query pool, event, buffer, memory, sampler, RT AS) and normal/top/exclusive-claim modes. | Client-local generational slot pools or non-exclusive `opaqueCaptureAddress` claims in `wine/vk_pe/`. |
| `P_DISPLAY_PATRON_ID` / `P_DISPLAY_SERVICE_NAME` / `p_display_cmd_cb_t` / `p_display_service_v1_t` / `P_GDI_PATRON_ID` / `P_GDI_SERVICE_NAME` / `P_GDI_MAX_SURFACES` / `p_gdi_surface_info_t` / `p_gdi_present_cb_t` / `p_gdi_service_v1_t` | `abi/bs_abi_patron_services.h` | Pure-C23 `"display.v1"` and `"gdi.v1"` capability service vtable shapes and PODs shared across Shopkeep and Patrons without Patron tree includes. | Including external `display.patron` or `gdi.patron` headers from Shopkeep or peer Patrons. |
| `P_VK_PATRON_ID` / `P_VK_SERVICE_NAME` / `P_VK_KHRONOS_BRIDGE_ABI_V1` / `p_vk_proc_fn_t` / `p_vk_get_instance_proc_addr_fn_t` / `p_vk_khronos_bridge_v1_t` / `p_vk_rec_ctx_t` / `p_vk_shader_stats_t` / `p_vk_rg_stats_t` / `p_vk_service_v1_t` | `abi/bs_abi_patron_services.h` | Pure-C23 `"vk.v1"` Vulkan 1.4 service vtable, borrowed Khronos bridge, parallel rec handle, and shader/RG stats PODs. | Including external `vk.patron` headers from Shopkeep, `dxvk.patron`, or `vkd3d.patron`. |
| `P_OVERLAY_PATRON_ID` / `P_OVERLAY_SERVICE_NAME` / `P_OVERLAY_ABI_V1` / `P_OVERLAY_PLUGIN_ABI_V1` / `P_OVERLAY_PLUGIN_EXPORT_SYMBOL` / `p_ovl_rect_t` / `p_overlay_viewport_t` / `p_overlay_create_desc_t` / `p_overlay_frame_map_t` / `p_overlay_gpu_tex_t` / `p_overlay_plugin_v1_t` / `p_overlay_service_v1_t` | `abi/bs_abi_patron_services.h` | Pure-C23 `"overlay.v1"` service vtable, in-process overlay plugin ABI, viewport/input/stats PODs, and surface/input enums. | Including external `overlay.patron` headers from Shopkeep, SDK hosts, or peer Patrons. |
| `P_DXGI_SERVICE_NAME` / `P_DXGI_ABI_V1` / `P_DXGI_MAX_SWAPCHAINS` / `P_DXGI_MAX_BUFFERS` / `P_DXGI_MAX_MODES` / `P_DXGI_SC_FLAG_CPU_UPLOAD` / `P_DXGI_PRESENT_NO_SCANOUT` | `abi/bs_abi_patron_services.h` | Pure-C23 `"dxgi.v1"` service constants, ring/mode limits, and swapchain upload/scanout flags for agnostic DXGI consumers. | Coupling `dxgi.dll` to Vulkan or duplicating DXGI swapchain constants across Direct3D Patrons. |
| `p_dxgi_adapter_desc_t` / `p_dxgi_vmem_info_t` / `p_dxgi_output_desc_t` / `p_dxgi_mode_desc_t` / `p_dxgi_swapchain_desc_t` / `p_dxgi_backbuffer_t` / `p_dxgi_frame_stats_t` / `p_dxgi_service_v1_t` | `abi/bs_abi_patron_services.h` | Pure-C23 renderer-agnostic `"dxgi.v1"` adapter, VRAM, output, mode, Option A swapchain backbuffer, and service vtable PODs. | Duplicating adapter/output/swapchain state inside D3D10/D3D11/D3D12 Patrons or cross-including `display.patron`. |

---

## 9. Hardware-Family Temper Profiles & Feature Fences (`abi/bs_abi_temper.h`)

A **Temper** describes the real capabilities, limits, CPU core topology, RAM, and feature fences of the active Apple Silicon hardware (or an explicit developer override preset). Placing these fixed-width PODs in `abi/` lets Bellows, Core, Forge, Shopkeep, external `.patron` plugins, and `BlacksmithApp` share one hardware profile vocabulary with zero upward includes.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_TEMPER_ABI_VERSION` / `BS_TEMPER_MAX_PERF_LEVELS` / `BS_TEMPER_TEX_DIM_1D` / `BS_TEMPER_TEX_DIM_2D` / `BS_TEMPER_TEX_DIM_3D` / `BS_TEMPER_TEX_DIM_CUBE` / `BS_TEMPER_TEX_DIM_2D_ARRAY` / `bs_temper_exec_mode_t` / `BS_TEMPER_MODE_UNSUPPORTED` / `BS_TEMPER_MODE_SW_EMULATE` / `BS_TEMPER_MODE_NATIVE_HW` / `BS_TEMPER_FEAT_BIT` | `abi/bs_abi_temper.h` | Temper ABI version, perf-level cap, texture-dim kind tags, execution-path mode enum (`UNSUPPORTED`/`SW_EMULATE`/`NATIVE_HW`), and feature bit macro. | Hardcoding per-chip buffer/texture ceilings or ad-hoc native-vs-emulation booleans across boxes or Patrons. |
| `bs_temper_feature_t` / `BS_TEMPER_FEAT_RAYTRACING_API` / `BS_TEMPER_FEAT_RAYTRACING_HW` / `BS_TEMPER_FEAT_MESH_SHADERS` / `BS_TEMPER_FEAT_DYNAMIC_CACHING` / `BS_TEMPER_FEAT_TENSOR_NEURAL` / `BS_TEMPER_FEAT_PLACEMENT_SPARSE` / `BS_TEMPER_FEAT_LOSSY_COMPRESSION` / `BS_TEMPER_FEAT_COUNT` / `bs_temper_perf_level_t` / `bs_temper_profile_t` / `bs_temper_preset_info_t` | `abi/bs_abi_temper.h` | Canonical Apple Silicon feature-fence enum, CPU cluster POD, immutable resolved Temper profile snapshot, and built-in chip catalog preset descriptor. | Scattering per-chip hardware spec structs or duplicating Apple GPU family feature flags outside `abi/bs_abi_temper.h`. |
| `BS_TEMPER_GPU_TYPE_INTEGRATED` / `BS_TEMPER_GPU_TYPE_DISCRETE` / `bs_temper_win_gpu_t` / `bs_temper_win_gpu_preset_t` | `abi/bs_abi_temper.h` | Single-source Windows/guest GPU identity POD (RTX 5060/5070/5080 PCI IDs, drivers, UMA-clamped VRAM) and preset catalog entry embedded on `bs_temper_profile_t`. | Hardcoding NVIDIA/Apple PCI vendor/device IDs or private GPU spoof tables inside Patrons or apps. |

---

## 10. Generic Out-of-Tree Patron Guest RPC Contract (`abi/bs_abi_guest_rpc.h`)

Any external `.patron` plugin can expose a high-speed guest RPC channel (`"guest.rpc.<name>"`) through Forge's capability registry without adding hardcoded opcodes to Blacksmith. Shopkeep Ingress binds the capability once to an integer channel ID and dispatches synchronous calls and 8-byte-aligned command batches in O(1) with zero locks on the hot path.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_GUEST_RPC_ABI_V1` / `BS_GUEST_RPC_CAP_PREFIX` / `BS_GUEST_RPC_BATCH_MAGIC` / `BS_GUEST_RPC_BATCH_HDR_ALIGN` / `bs_guest_rpc_batch_hdr_t` / `bs_guest_rpc_call_fn_t` / `bs_guest_rpc_batch_fn_t` / `bs_guest_rpc_service_v1_t` | `abi/bs_abi_guest_rpc.h` | Pure-C23 versioned Guest RPC vtable (`call` + optional `exec_batch`) and 8-byte-aligned batch packet header shared by external Patrons and Shopkeep Ingress. | Adding per-Patron custom ingress opcodes to Blacksmith or inventing ad-hoc Wine-to-Patron wire transports. |

---

## 11. 4-Part Versioning Control & ABI Generation (`abi/bs_abi_version.h`)

Single numeric source of truth for Blacksmith's 4-part `M.A.F.P` version (`Maturity.ABI.Feature.Fix`), monotonic positive Mach-O `BS_ABI_GEN`, and 2-ABI-generation maintenance window (`BS_ABI_SUPPORT_WINDOW`). `Makefile`, `blacksmith-sdk.pc`, `bs-patron-pack`, window titles, the Profiler HUD, Nibbler `manifest.json`, and `bs_host_get_version()` all derive from this header.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_VER_MATURITY` / `BS_VER_ABI` / `BS_VER_FEATURE` / `BS_VER_FIX` / `BS_VER_STRING` / `BS_ABI_GEN` / `BS_ABI_SUPPORT_WINDOW` / `BS_VER_PACK4` / `bs_version_t` / `bs_version_info_t` | `abi/bs_abi_version.h` | Pure-C23 single-source 4-part `M.A.F.P` constants, Mach-O `BS_ABI_GEN`, 2-gen support window, 8/8/8/8 packer, and runtime version PODs. | Hardcoding `"1.0.0"` / `"Blacksmith C4"` version strings across Makefiles, headers, HUD, or apps. |
| `bs_version_compat_t` / `BS_VER_COMPAT_OK` / `BS_VER_COMPAT_ERR_INVALID` / `BS_VER_COMPAT_ERR_ABI_SPLIT` / `BS_VER_COMPAT_ERR_FEATURE_MIN` / `bs_version_support_t` / `BS_VER_SUPPORT_ACTIVE` / `BS_VER_SUPPORT_FEATURE_FROZE` / `BS_VER_SUPPORT_EOL_LEGACY` / `BS_VER_SUPPORT_FUTURE` | `abi/bs_abi_version.h` | Pure-C23 ABI compatibility gate status codes (`OK`/`ABI_SPLIT`/`FEATURE_MIN`) and 2-generation maintenance lifecycle states (`ACTIVE`/`FEATURE_FROZE`/`EOL_LEGACY`). | Ad-hoc integer version comparisons or custom lifecycle enums in Shopkeep, Patrons, or apps. |

---

## 12. Universal Configuration Manager Paths (`abi/bs_abi_config.h`)

Header-only canonical folder kinds (`Blacksmith`, `Patrons`, `Forge`, `Logs`, `WINE` + derived subfolders) and resolved `bs_config_paths_t` snapshot shared by Shopkeep, Forge, Patrons, and apps.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_CONFIG_ABI_V1` / `BS_CONFIG_PATH_MAX` / `BS_CONFIG_TEMPER_MAX` / `BS_CONFIG_PRIMARY_DIR_COUNT` / `BS_CONFIG_CUSTOM_BIT` / `bs_config_dir_kind_t` / `BS_CONFIG_DIR_BLACKSMITH` / `BS_CONFIG_DIR_PATRONS` / `BS_CONFIG_DIR_FORGE` / `BS_CONFIG_DIR_LOGS` / `BS_CONFIG_DIR_WINE` / `bs_config_paths_t` | `abi/bs_abi_config.h` | Pure-C23 Universal Config ABI version, path/temper caps, 5 primary folder kinds, custom-override mask macro, and resolved path + Windows GPU snapshot POD. | Duplicating `HOME + "Library/Application Support/Blacksmith"` joins or ad-hoc folder/GPU-temper structs across boxes and Patrons. |
| `BS_CONFIG_DIR_CONFIG` / `BS_CONFIG_DIR_SHELVES` / `BS_CONFIG_DIR_CASTS` / `BS_CONFIG_DIR_SDK` / `BS_CONFIG_DIR_CACHE` / `BS_CONFIG_DIR_COUNT` | `abi/bs_abi_config.h` | Pure-C23 derived managed folder slot kinds (`Config`, `Shelves`, `Casts`, `SDK`, `Cache`) and total slot count on `bs_config_paths_t`. | Hardcoding `/Config`, `/Shelves`, `/Casts`, `/SDK`, or `/Cache` suffixes outside Universal Configuration Manager. |

---

## 13. Patron Graphics Output Self-Test Contract (`abi/bs_abi_selftest.h`)

Header-only versioned `"selftest.gfx.<stem>"` capability contract, animated frame request, per-stage pixel/fault report, and sequential showcase config/report PODs shared across Shopkeep, Patrons, and apps.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_SELFTEST_GFX_ABI_V1` / `BS_SELFTEST_GFX_CAP_PREFIX` / `BS_SELFTEST_MAX_STAGES` / `bs_selftest_err_kind_t` / `BS_SELFTEST_ERR_NONE` / `BS_SELFTEST_ERR_BOOT` / `BS_SELFTEST_ERR_MISSING_DEP` / `BS_SELFTEST_ERR_ORDER` / `BS_SELFTEST_ERR_RENDER` / `BS_SELFTEST_ERR_BLACK_FRAME` / `BS_SELFTEST_ERR_NAN_INF` / `BS_SELFTEST_ERR_FAULTS` | `abi/bs_abi_selftest.h` | Self-test ABI version, capability prefix, stage cap, and structured error categories (`BS_SELFTEST_ERR_CRASH` included) for human-readable diagnostics. | Hardcoding per-Patron test entry points or raw integer error codes across Shopkeep and apps. |
| `BS_SELFTEST_ERR_CRASH` / `bs_selftest_gfx_frame_req_t` / `bs_selftest_gfx_stage_result_t` / `bs_selftest_gfx_service_v1_t` / `bs_selftest_showcase_cfg_t` / `bs_selftest_showcase_report_t` | `abi/bs_abi_selftest.h` | Animated frame request, per-Patron pixel/fault verdict, `"selftest.gfx.*"` capability vtable, and live windowed/headless showcase config & report PODs. | Duplicating PNG/pixel readback harnesses inside individual Patrons or coupling Shopkeep to `p_*` test headers. |
