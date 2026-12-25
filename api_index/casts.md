# `casts/` — Optional Scene Passes Plugged Onto Anvil

## What `casts/` Does

`casts/` holds optional, reusable GPU scene passes (`libbs_casts.a`, plus drag-and-drop Cast bundle `vol.bsmith`) that plug strictly onto **Anvil** through `anvil/contract/bs_anvil_cast_contract.h`. Casts never include `core/` headers, never touch Metal, and never allocate GPU memory directly—they describe the textures and scratch buffers they need, Anvil allocates them through `core_memory_contract`, and Anvil orders every copy on the GPU timeline.

---

## 1. Volumetric & Block-Compressed Storage Aliasing Cast (`casts/contract/bs_cast_vol.h`)

### Why This Feature Exists
Many modern Vulkan and Direct3D 12 games create a **block-compressed texture** (`BC1`–`BC7`, `ETC2`/`EAC`, or `ASTC`—often for volumetric fog/shadow maps or real-time GPU texture compression) and then create a raw uncompressed integer view (`RG32Uint` for 8-byte blocks, or `RGBA32Uint` for 16-byte blocks) so a **compute shader** can write compressed blocks straight into memory.

Apple Metal does not allow binding a block-compressed texture for compute shader writes (`texture_write`). The Volumetric Cast (`vol.bsmith`, capability `"cast.vol"`) bridges that gap automatically with zero guest-API knowledge:

1. **Detect the alias:** `bs_cast_vol_is_block_texel_alias()` checks whether a compressed parent format's block size (`8` or `16` bytes) matches the requested raw uncompressed view format's bytes-per-pixel (such as `RG32Uint` or `RGBA32Uint`).
2. **Allocate a writable shadow volume:** `bs_cast_vol_register()` tracks up to `128` active volumes (`BS_CAST_VOL_MAX_VOLUMES`) and asks Anvil to allocate a writable `RG32Uint`/`RGBA32Uint` shadow texture sized to the compressed block grid (`ceil(width / block_w) × ceil(height / block_h)`), safely clamping multi-mip chains on non-power-of-two textures. Call `bs_cast_vol_unregister_parent()` in a loop when tearing down per-mip registrations sharing one `parent_tag`.
3. **Track dirty mips & sync in bounded chunks:** Whenever a compute shader writes the shadow (`bs_cast_vol_mark_shadow_written`) or a transfer updates the compressed parent (`bs_cast_vol_mark_parent_written`), the Cast records a dirty mip bitmask. Before the opposite side reads it, `bs_cast_vol_sync_to_parent_all`, `bs_cast_vol_sync_to_shadow_all`, or `bs_cast_vol_sync_for_compute` streams only the dirty mip slices bidirectionally through a single bounded Anvil-owned scratch buffer (`BS_CAST_VOL_DEFAULT_SCRATCH_SZ` 2 MiB default, or custom `>= 4096` bytes, 256-byte slice stride) using Anvil's timeline copies, preserving dirty flags if scratch allocation or a copy fails.

> **For Patrons:** External `.patron` plugins create and use this Cast through Forge (`bs_forge_frame_create_cast_vol_v1`), which resolves `"cast.vol"` dynamically from Forge's capability registry (`vol.bsmith` or a newer drop-in override) and hands back both the `bs_cast_vol_t *` handle and its `bs_cast_vol_service_v1_t` vtable.

```c
/* Patron using the Forge-resolved "cast.vol" service vtable */
if (cast_vt->is_block_texel_alias(anvil_cast, parent_mtl_fmt, view_mtl_fmt)) {
    int reused = 0;
    bs_cast_vol_entry_t *entry = cast_vt->register_vol(
        vol, &desc, parent_tag, parent_tex, shadow_tag, (bs_tex_id){0}, &reused);

    bs_cast_vol_shadow_info_t info = {0};
    if (entry && cast_vt->get_shadow_info(entry, &info) != 0) {
        /* 1. Bind info.shadow_tex (RG32Uint or RGBA32Uint) for compute shader writes
         * 2. Mark dirty mips after dispatch, then sync compressed blocks back to parent */
        cast_vt->mark_shadow_written(vol, info.shadow_tag, 0u, 1u);
        cast_vt->sync_to_parent_all(vol, enc);
    }
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_CAST_VOL_OK` / `BS_CAST_VOL_ERR_INVALID` / `BS_CAST_VOL_ERR_FULL` / `BS_CAST_VOL_MAX_VOLUMES` / `BS_CAST_VOL_DEFAULT_SCRATCH_SZ` / `BS_CAST_VOL_MTL_RG32_UINT` / `BS_CAST_VOL_MTL_RGBA32_UINT` / `bs_cast_vol_t` / `bs_cast_vol_entry_t` / `bs_cast_vol_deps_t` / `bs_cast_vol_desc_t` / `bs_cast_vol_shadow_info_t` | `casts/contract/bs_cast_vol.h` | Status codes, capacity/scratch defaults, RG32/RGBA32 shadow format constants, opaque volumetric Cast handles, DI deps, volume desc, and shadow info PODs. | Legacy `FORGE_VOL_*` / `forge_vol_*` types or direct Core/GPU allocations inside scene passes. |
| `bs_cast_vol_stats_t` / `bs_cast_vol_is_block_texel_alias` / `bs_cast_vol_create` / `bs_cast_vol_destroy` / `bs_cast_vol_has_volumes` / `bs_cast_vol_is_scratch_ready` / `bs_cast_vol_get_shadow_info` / `bs_cast_vol_get_stats` / `bs_cast_vol_build_shadow_tex_desc` | `casts/contract/bs_cast_vol.h` | Opaque volumetric Cast lifecycle plugged onto `anvil_cast_contract`, compressed-texel alias classifier, shadow descriptor builder, and read-only telemetry. | Legacy `forge_vol_{create,destroy,get_stats,build_shadow_tex_desc}` or custom BC-alias checks. |
| `bs_cast_vol_register` / `bs_cast_vol_find_by_parent` / `bs_cast_vol_find_by_parent_mip` / `bs_cast_vol_unregister_parent` / `bs_cast_vol_mark_shadow_written` / `bs_cast_vol_mark_parent_written` / `bs_cast_vol_sync_to_parent_all` / `bs_cast_vol_sync_to_shadow_all` / `bs_cast_vol_sync_for_compute` | `casts/contract/bs_cast_vol.h` | Option A per-mip volume registration (Anvil allocates shadow textures & scratch), dirty-mip tracking, and Anvil bidirectional syncs. | Legacy `forge_vol_{register_volume,sync_*}` taking `bs_core_t`/`bs_core_hal_v1_t`/`bs_core_encoder_t`. |
| `BS_CAST_VOL_ABI_V1` / `BS_CAST_VOL_CAP_NAME` / `BS_CAST_VOL_SERVICE_NAME` / `bs_cast_vol_service_v1_t` | `casts/contract/bs_cast_vol.h` | Versioned drag-and-drop `vol.bsmith` `"cast.vol"` service table and ABI constants. | Direct static calls into Cast internals from Patrons instead of Forge `"cast.vol"` resolution. |
