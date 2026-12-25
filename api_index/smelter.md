# `smelter/` — Guest-Blind Shader Compiler to Apple Metal 4 AIR

## What `smelter/` Does

`smelter/` is Blacksmith's **shader compiler** (`libbs_smelter.a`). It takes neutral shader modules and lowers them directly into binary **Apple Metal 4 AIR (`.metallib`)** bytes in CPU memory—without ever touching Metal, Objective-C, SPIRV-Cross, or generating Metal Shading Language (MSL) text at runtime.

Two core design choices make Smelter fast and clean:
1. **100% guest-blind:** Smelter knows nothing about Vulkan, SPIR-V, or Direct3D (`make audit` Gate A4e locks zero SPIR-V inside `smelter/`). Each guest Patron (like external `vk.patron`) decodes its own bytecode into Smelter's neutral ops, and hands that module to Smelter through Forge's `"forge.shader.v1"` doorway.
2. **All optimization and verification live in one place:** Every shader entry function runs through the same compiler pipeline inside `smelter/src/`: target intrinsic normalization → CFG cleanup → SSA promotion (`mem2reg`) → scalar optimizations (`O1`) → optional opaque discard stripping → Apple GPU (`AGX`) optimizations (`O2`) → CFG/AGX legalization (null-check hoisting, byte-alloca promotion, clip-space `±inf` sanitization) → optional automatic `[[early_fragment_tests]]` promotion → structural verification → binary `.metallib` emission. Grandfathered C++20 Patron Kits build neutral IR using `smelter/contract/bs_smelter_ops_cpp.hpp` (data-builder only; all passes stay sealed in `smelter/src/`).

---

## 1. Compiler Lifecycle, Targets, TBDR Flags & Diagnostics (`smelter/contract/bs_smelter.h`)

Shopkeep creates a single `bs_smelter_ctx_t` at startup (injecting Bellows host memory and Nibbler telemetry taps) and exposes it to Patrons through `"forge.shader.v1"`.

- **All 14 pipeline stages supported:** Vertex (`VS`), Fragment (`FS`), Compute (`CS`), Tessellation (`TCS`/`TES`), Mesh shading (`TASK`/`MESH`), Geometry (`GS`), and Hardware Ray Tracing (`RGEN`, `RCHIT`, `RMISS`, `RAHIT`, `RINT`, `RCALL`).
- **Metal 4.0 / 4.1 targets:** Choose between `BS_SMELTER_TARGET_M40_AIR28` (default Metal 4.0 / AIR 2.8), `BS_SMELTER_TARGET_M40_AIR29`, and `BS_SMELTER_TARGET_M41_AIR29`. `BS_SMELTER_CACHE_EPOCH` (`50u`) bumps whenever Smelter's output ABI changes so on-disk shader and PSO caches automatically invalidate stale entries.
- **Built-in reject tracking:** Every compiler or verifier failure is bucketed by `(stage, reason, code, line)` so you can inspect top failure causes with `bs_smelter_get_stats` or `bs_smelter_format_reject_stats` without scraping logs.

```c
/* Shopkeep boot: create a Smelter context targeting Metal 4.0 / AIR 2.8 at O2 */
bs_smelter_deps_t deps = {
    .mem            = host_mem,
    .nibbler        = nib,
    .target_air_ver = BS_SMELTER_TARGET_M40_AIR28,
    .opt_level      = 2u, /* 0 = O0, 1 = O1 scalar, 2 = O2 AGX */
    .flags          = BS_SMELTER_CTX_FLAG_STRICT_VERIFY,
};
bs_smelter_ctx_t *smelter = bs_smelter_ctx_create(&deps);

/* Read compiler totals at any time */
bs_smelter_stats_t st = {0};
bs_smelter_get_stats(smelter, &st);
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_SMELTER_OK` / `BS_SMELTER_ERR_INVALID` / `BS_SMELTER_ERR_REJECTED` / `BS_SMELTER_ERR_OVERFLOW` / `BS_SMELTER_ERR_VERIFY` / `BS_SMELTER_TARGET_M40_AIR28` / `BS_SMELTER_TARGET_M40_AIR29` / `BS_SMELTER_TARGET_M41_AIR29` / `BS_SMELTER_CACHE_EPOCH` / `BS_SMELTER_CTX_FLAG_TRACE_REJECTS` / `BS_SMELTER_CTX_FLAG_STRICT_VERIFY` | `smelter/contract/bs_smelter.h` | Smelter return codes, AIR 2.8/2.9 target selectors, monotonic ABI cache epoch, and trace/strict-verifier context flags. | Hardcoding compiler error codes, cache epoch integers, or legacy `FORGE_DAIR_*` constants. |
| `BS_SMELTER_STAGE_VS` / `BS_SMELTER_STAGE_FS` / `BS_SMELTER_STAGE_CS` / `BS_SMELTER_STAGE_TCS` / `BS_SMELTER_STAGE_TES` / `BS_SMELTER_STAGE_TASK` / `BS_SMELTER_STAGE_MESH` / `BS_SMELTER_STAGE_GS` / `BS_SMELTER_STAGE_RGEN` / `BS_SMELTER_STAGE_RCHIT` / `BS_SMELTER_STAGE_RMISS` / `BS_SMELTER_STAGE_RCALL` | `smelter/contract/bs_smelter.h` | Canonical shader stage selectors across all 14 pipeline stages (also `BS_SMELTER_STAGE_RAHIT` and `BS_SMELTER_STAGE_RINT`). | Raw guest stage bitmasks or custom per-caller stage enums across compiler requests. |
| `bs_smelter_ctx_t` / `bs_smelter_reject_info_t` / `bs_smelter_deps_t` / `bs_smelter_stats_t` / `bs_smelter_ctx_create` / `bs_smelter_ctx_destroy` / `bs_smelter_get_stats` / `bs_smelter_dump_reject_stats` / `bs_smelter_format_reject_stats` | `smelter/contract/bs_smelter.h` | Opaque Smelter compiler lifecycle with Bellows host memory & Nibbler tap DI and read-only telemetry/reject stats. | Legacy `forge_dair_ctx_*`, global compiler state, or direct `stderr` reject printing. |

---

## 2. Neutral Shader Builder, VS+FS Linker, TBDR Specialization & 23 Utility Kernels (`smelter/contract/bs_smelter.h`)

Smelter gives both native C23 hosts and external guest Patrons four ways to produce verified Metal 4 AIR binaries:

- **Single-stage compilation (`bs_smelter_mod_compile` / `bs_smelter_mod_emit_metallib`):** Builds, optimizes, verifies every entry function, and emits `.metallib` bytes along with a `bs_smelter_artifact_t` summary (`byte_len`, `color_out_mask`, target AIR/Metal version, `used_disc_ts`, and post-optimization `fs_tbdr_flags`). Simple native hosts can even build fullscreen-triangle vertex and solid-color fragment shaders directly in pure C23 (`bs_smelter_mod_add_fullscreen_vs` / `bs_smelter_mod_add_const_color_fs`).
- **SSA Vertex + Fragment linking (`bs_smelter_mod_compile_gfx_pair`):** Links a vertex and fragment shader together before emission—pruning unused vertex outputs, synthesizing missing fragment inputs, coercing mismatched vector widths/types, dropping fragment writes to inactive color attachments, and re-running CFG/AGX legalization before final verification.
- **Apple Silicon TBDR & Robustness flags:** After optimization, Smelter reports exact fragment behavior in `fs_tbdr_flags` (`DISCARD`, `DEPTH_OUT`, `SAMPLE_MASK`, `EARLY_Z`, `SIDE_EFFECTS`, `PRIM_ID`) so Core and Anvil never have to guess. Callers can also opt into `BS_SMELTER_COMPILE_FLAG_STRIP_DISCARD` (for opaque pass variants) and `BS_SMELTER_COMPILE_FLAG_AUTO_EARLY_Z` (which promotes `[[early_fragment_tests]]` whenever it is provably safe, unlocking Apple Silicon's Hidden Surface Removal). Per-stage `BS_SMELTER_ROBUST_*` flags guard out-of-bounds UBO/SSBO/vertex reads and null texture/TLAS accesses.
- **23 built-in guest-blind utility kernels (`bs_smelter_get_util_air`):** Pre-built AIR kernels for common GPU plumbing—no-op stand-ins, blits, single/MRT clears, buffer fills, depth/index resolves, indirect draw clamping, 8-bit index widening, triangle-fan index expansion, YCbCr conversion, query copies, RT instance transforms, texture repacking, and legacy DX7–DX9 format unpacking (`BS_SMELTER_UTIL_UNPACK_LEGACY`). Passing `cfg_or_null == NULL` uses neutral `0..N` slots; Patrons can pass a `bs_smelter_util_cfg_t` to pick their own `[[buffer(N)]]` / `[[texture(N)]]` / `[[sampler(N)]]` indices and entry names.

```c
/* Build a simple fullscreen vertex + constant-color fragment shader in pure C23 */
bs_smelter_mod_t *vs = bs_smelter_mod_create(smelter);
bs_smelter_mod_add_fullscreen_vs(vs, "vs_main", 0.0f);

uint8_t vs_air[65536];
bs_smelter_artifact_t vs_art = {0};
int rc = bs_smelter_mod_emit_metallib(smelter, vs, vs_air, sizeof(vs_air), &vs_art);
bs_smelter_mod_destroy(vs);

/* Emit a built-in blit utility kernel using neutral 0..N binding slots */
uint8_t blit_air[65536];
uint32_t blit_len = bs_smelter_get_util_air(BS_SMELTER_UTIL_BLIT, nullptr,
                                            blit_air, sizeof(blit_air));
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_smelter_mod_t` / `bs_smelter_artifact_t` / `bs_smelter_util_kind_t` / `BS_SMELTER_UTIL_SLOT_DEFAULT` / `bs_smelter_util_cfg_t` / `bs_smelter_mod_create` / `bs_smelter_mod_destroy` / `bs_smelter_mod_ops_ptr` / `bs_smelter_mod_add_fullscreen_vs` / `bs_smelter_mod_add_const_color_fs` / `bs_smelter_mod_emit_metallib` / `bs_smelter_get_util_air` | `smelter/contract/bs_smelter.h` | Pure-C23 opaque neutral shader builder emitting Apple AIR `.metallib` bytes and parameterized guest-blind utility kernels (`cfg_or_null`). | Embedding raw SPIR-V/MSL strings in hosts, hardcoding guest utility slots/names in Smelter, or calling `newLibraryWithSource:`. |
| `bs_smelter_mod_compile_opts_t` / `bs_smelter_gfx_link_opts_t` / `bs_smelter_gfx_link_result_t` / `bs_smelter_mod_compile` / `bs_smelter_mod_compile_gfx_pair` / `bs_smelter_note_reject` | `smelter/contract/bs_smelter.h` | Single-owner Smelter optimize/SSA/verify/link/emit compiler pipeline for neutral `bs_smelter_mod_t` modules and VS+FS pairs, plus unified reject reporting. | Invoking Smelter SSA, CFG, scalar/AGX opt, verifier, linker, or `emit_metallib` passes inside Patrons or Kits. |
| `BS_SMELTER_FS_FLAG_DISCARD` / `BS_SMELTER_FS_FLAG_DEPTH_OUT` / `BS_SMELTER_FS_FLAG_SAMPLE_MASK` / `BS_SMELTER_FS_FLAG_EARLY_Z` / `BS_SMELTER_FS_FLAG_SIDE_EFFECTS` / `BS_SMELTER_FS_FLAG_PRIM_ID` / `BS_SMELTER_COMPILE_FLAG_STRIP_DISCARD` / `BS_SMELTER_COMPILE_FLAG_AUTO_EARLY_Z` | `smelter/contract/bs_smelter.h` | Post-optimization fragment TBDR/prim-id fact bits (`fs_tbdr_flags`) and opt-in opaque discard-strip / safe auto-`early_fragment_tests` specialization flags. | Pre-opt guest bytecode scanning for live `discard`/depth/side-effects/prim-id or manual `early_fragment_tests` patching. |
| `BS_SMELTER_ROBUST_UBO` / `BS_SMELTER_ROBUST_SSBO` / `BS_SMELTER_ROBUST_VTX` / `BS_SMELTER_ROBUST_NULL_TEX` | `smelter/contract/bs_smelter.h` | Neutral per-stage shader bounds-check and null-resource guard flags (UBO, SSBO, pull-vertex, and null texture/TLAS `@air.is_null_*` guards). | Guest-specific robustness flag literals or unguarded OOB/null resource accesses in shader frontends. |
