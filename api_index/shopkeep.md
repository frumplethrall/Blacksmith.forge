# `shopkeep/` — Composition Root, Native Host, Wine Ingress & Pre-Launch Runner

## What `shopkeep/` Does

`shopkeep/` is the **top-level coordinator of Blacksmith**—the only layer allowed to create and destroy the lower boxes (`Bellows → Nibbler → Core → Window → Spine → Forge → optional Patrons & Casts`) and tear them down in strict reverse order.

It is organized into three focused pieces, all completely decoupled from external Patron source trees (`make audit` Gate A27 `[F-SHOPKEEP-PATRON]`):
1. **`shopkeep/host/` (`blacksmith.bsmith`):** The native macOS host runtime with **zero Wine and zero Vulkan dependencies**. Native macOS apps, static recompilations, and the standalone `BlacksmithApp` link `@rpath/blacksmith.bsmith` directly.
2. **`shopkeep/ingress/` (`bs_forge_ingress.so`):** The in-process 64-bit opcode bridge that Wine/FEX Windows PE DLL shims call into—routing Display, GDI, Post-FX, Overlay, and generic out-of-tree Patron Guest RPC (`"guest.rpc.<name>"`, including Vulkan `"guest.rpc.vk"`) calls straight to whichever Patrons are loaded.
3. **`shopkeep/runner/`:** Seven pure-C23, Bellows-only pre-launch engines (zero Metal or Forge headers) that inspect `patrons.conf`, `.patron` manifests (without `dlopen`), Windows `.exe` binaries, Patron capability gaps, declarative `Shelves/`, Wine `.reg` files, and Steam/Wine launches.

---

## 1. Native Composition Root & Host Runtime (`shopkeep/host/include/bs_shopkeep_host.h`)

`bs_host_t` is the entry point for any native macOS app or test harness built against the Blacksmith SDK (`blacksmith.bsmith`).

- **Boots cleanly with zero Patrons:** Call `bs_host_create()` in headless (`BS_HOST_WINDOW_HEADLESS`), full-window (`BS_HOST_WINDOW_FULL`), or external-present (`BS_HOST_WINDOW_EXTERNAL_PRESENT`) mode. If you point `patrons_dir` / `casts_dir` at folders on disk (or call `bs_host_load_plugin` / `bs_host_load_patrons_dir`), Shopkeep dynamically loads `.patron` (`MH_BUNDLE`) and `.bsmith` (`MH_DYLIB`) bundles via Bellows `bs_os_dl_open` and honors `patrons.conf` load order and disable rules.
- **Safe native run loop & teardown:** `bs_host_run()` drives Thread-0 AppKit events and invokes your `tick_fn(host, user_ctx, frame_idx, dt_sec)` each frame until quit or `max_frames`. Before `bs_host_destroy()`, call `bs_host_fence_callbacks()` to drain in-flight event/hotkey callbacks cleanly.
- **Headless-to-window promotion:** Start headless and call `bs_host_enable_window()` later without tearing down `bs_core_t` or `bs_forge_t`.

```c
static int my_tick(bs_host_t *host, void *ctx, uint64_t frame_idx, double dt_sec) {
    (void)host; (void)ctx; (void)dt_sec;
    return (frame_idx >= 60u) ? 1 : 0; /* render 60 frames then exit cleanly */
}

bs_host_create_info_t info = {
    .size         = (uint32_t)sizeof(info),
    .abi_version  = BS_HOST_ABI_VERSION,
    .width        = 1280u,
    .height       = 720u,
    .window_mode  = BS_HOST_WINDOW_FULL,
    .window_title = "Blacksmith Demo",
    .patrons_dir  = "~/Library/Application Support/Blacksmith/Patrons",
};
bs_host_t *host = bs_host_create(&info);
if (host) {
    bs_host_run_desc_t run = { .tick_fn = my_tick, .user_ctx = nullptr, .max_frames = 0u };
    (void)bs_host_run(host, &run);
    bs_host_fence_callbacks(host, 2000u);
    bs_host_destroy(host);
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_HOST_ABI_VERSION` / `BS_HOST_SERVICE_WINDOW_V1` / `BS_HOST_WINDOW_ABI_V1` / `BS_HOST_SERVICE_FRAME_V1` / `BS_HOST_FRAME_ABI_V1` / `BS_HOST_PLUGIN_EXPORT_SYMBOL` / `bs_forge_plugin_entry_fn_t` / `BS_HOST_WINDOW_HEADLESS` / `BS_HOST_WINDOW_FULL` / `BS_HOST_WINDOW_EXTERNAL_PRESENT` / `bs_host_t` | `shopkeep/host/include/bs_shopkeep_host.h` | Shopkeep host ABI constants, dynamic plugin entry symbol, window modes, and opaque Wine/Vulkan-free composition-root handle (`blacksmith.bsmith`). | Booting `bs_window`/`bs_core`/`bs_forge` ad-hoc in native recomp apps or hardcoding plugin entry symbol names. |
| `bs_host_frame_service_v1_t` / `bs_host_window_service_v1_t` / `bs_host_create_info_t` / `bs_host_tick_fn_t` / `bs_host_run_desc_t` / `bs_host_create` / `bs_host_fence_callbacks` / `bs_host_destroy` / `bs_host_shutdown_non_appkit` / `bs_host_run` | `shopkeep/host/include/bs_shopkeep_host.h` | Host lifecycle, fenced teardown barrier, non-AppKit shutdown path, Thread-0 native run loop, and ABI-aliased host window/frame service structs. | Direct `NSApp` run loops, unfenced teardown, or calling box constructors outside Shopkeep. |
| `bs_host_register_contract` / `bs_host_load_plugin` / `bs_host_load_patrons_dir` / `bs_host_load_casts_dir` / `bs_host_lookup_service` / `bs_host_resolve_capability` / `bs_host_list_capabilities` / `bs_host_request_quit` / `bs_host_get_forge` / `bs_host_get_core` / `bs_host_get_nibbler` / `bs_host_get_anvil` | `shopkeep/host/include/bs_shopkeep_host.h` | Contract registration, Bellows-backed dynamic `.patron`/`.bsmith`/`.dylib` & `Patrons/`/`Casts/` auto-loading, unified capability resolution/enumeration, quit wakeup, and runtime handles. | Raw `dlopen`/`dlsym`/`opendir` loaders, hardcoded provider priority, or reaching into host internals. |
| `bs_host_get_display_metrics` / `bs_host_get_temper_profile` / `bs_host_get_config_paths` / `bs_host_get_uma_pool` / `bs_host_ensure_uma_pool` / `bs_host_set_external_uma_pool` / `bs_host_enable_window` / `bs_host_attach_external_layer` / `bs_host_query_layer_extent` / `bs_host_ensure_app_loop` / `bs_host_inject_input` / `bs_host_inject_gamepad` | `shopkeep/host/include/bs_shopkeep_host.h` | Display metrics, Temper profile, Universal Config paths, UMA pool, window promotion, external Metal layer attach/extent query, AppKit loop, and input injection. | Duplicating UMA allocators, probing hardware caps outside Temper, or touching `CAMetalLayer` outside Core/Host. |
| `bs_host_lookup_window_v1` / `bs_host_lookup_frame_v1` / `bs_host_load_authority_file` / `bs_host_set_patron_authority` / `bs_host_is_patron_disabled` / `bs_host_set_hotkeys` / `bs_host_load_hotkeys_file` / `bs_host_get_version` / `bs_host_set_window_title` / `bs_host_set_active_patron` / `bs_host_run_gfx_showcase` / `bs_host_run_gfx_showcase_on_host` | `shopkeep/host/include/bs_shopkeep_host.h` | Doorway lookups, `patrons.conf` authority/disable policy, hotkeys, version, window/HUD tags, and sequential live/headless Patron graphics showcase. | Including `bs_shopkeep_host.h` inside Patrons, hardcoding version strings, or duplicating test window loops. |

---

## 2. Wine / FEX In-Process Composition Root (`shopkeep/ingress/include/bs_shopkeep_ingress.h`)

Windows games running inside Wine/FEX call into Blacksmith through `bs_ingress_rt_t` using fixed-width 64-bit-clean structs (safe across x86_64, ARM64EC, and native ARM64):

- **Three window modes + live upgrade:** Start in `BS_INGRESS_WINDOW_HEADLESS`, `BS_INGRESS_WINDOW_GDI_ONLY` (native macOS desktop windows for Windows launchers without opening an empty black game window), or `BS_INGRESS_WINDOW_FULL`. `bs_ingress_rt_upgrade()` monotonically promotes `HEADLESS → GDI_ONLY → FULL` + UMA pool in place without restarting.
- **Single opcode dispatcher (`bs_ingress_dispatch`):** Routes opcodes for Display (`20..29`), Core waits/UMA (`30..36`), GDI (`40..47`), Post-FX (`80..88`), Overlays (`90..96`), and generic out-of-tree Patron Guest RPC (`100..102`, including Vulkan `"guest.rpc.vk"`) straight to Forge-resolved Patrons—returning `BS_INGRESS_ERR_MISSING_CAP` (`-44`) cleanly (with a one-shot Nibbler fault) if the required Patron is not installed.

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_ingress_rt_t` / `bs_ingress_create_info_t` / `bs_ingress_rt_create` / `bs_ingress_rt_upgrade` / `bs_ingress_cmd_wake_cb_t` / `bs_ingress_rt_set_cmd_wake_cb` / `bs_ingress_rt_destroy` / `bs_ingress_rt_shutdown_non_appkit` / `bs_ingress_dispatch` / `BS_INGRESS_WAIT_FLAG_GPU_SUBMITTED` / `BS_INGRESS_WAIT_FLAG_PROGRESS` / `bs_ingress_frame_arg_t` | `shopkeep/ingress/include/bs_shopkeep_ingress.h` | Opaque Wine/FEX ingress lifecycle, monotonic `HEADLESS->GDI_ONLY->FULL` upgrade, cmd-wake hook, 64-bit opcode dispatcher, and frame-wait flags. | Direct cross-boundary calls from Wine PE shims into Patrons/Core, tearing down ingress, or blind GPU wait retries. |

---

## 3. Pre-Launch Policy, Static Manifest Inspector, PE Probe, Shelves & Launcher (`shopkeep/runner/include/bs_shopkeep_*.h`)

Before a game ever launches—and whenever `BlacksmithApp` shows installed Patrons—Shopkeep uses seven lightweight, pure-C23 Bellows-only modules (zero Metal, zero Core, zero `dlopen`):

- **Patron Load Authority (`bs_shopkeep_policy.h`):** Parses `patrons.conf` load order, `!disabled` rules, and `cap:` pins, and normalizes `.patron`/`.bsmith`/`.dylib` stems (exported on `blacksmith.bsmith`).
- **Zero-`dlopen` Manifest Inspector (`bs_shopkeep_patron_manifest.h`):** Statically reads `<name>.patron/Contents/Resources/manifest.conf` (falling back to the Mach-O `__TEXT,__bs_patron` `"BSPATRN1"` section) to discover display name, version, `provides`, and `requires` without executing plugin code (exported on `blacksmith.bsmith`).
- **Seek-Based Windows PE Probe (`bs_shopkeep_pe_probe.h`):** Seeks straight to PE headers, `CHPEMetadataPointer` (distinguishing x86, x64, ARM64, and ARM64EC), standard imports, and delay-load imports (Data Directory 13) to detect Vulkan, D3D8–D3D12, DXGI, OpenGL32, and sibling DLSS markers in microseconds—even on 100+ MiB executables.
- **Pre-Launch Capability Checker (`bs_shopkeep_cap_check.h`):** Checks probed PE graphics APIs against installed Patrons (including transitive `requires` like `dxvk → driver.vk` and `patrons.conf` disables) so Blacksmith warns the user up front if a required Patron is missing or disabled.
- **Declarative Shelf Engine (`bs_shopkeep_shelf.h`):** Loads `Shelves/*/shelf.conf` packages across 4 kinds (Runners, Guest Libs, Framework Runtimes, Storefront Bridges), verifies SHA-256 digests, enforces ABI compatibility gates (`x86`/`x64`/`guest_window`/`arm64_x18`/`arm64ec_x18`), and builds a deterministic `bs_shelf_plan_t`.
- **Atomic Wine Registry Editor (`bs_shopkeep_reg.h`):** Performs byte-exact atomic upserts and rollbacks on `user.reg`/`system.reg` and seeds NGX Authenticode root certificates with zero Python subprocesses.
- **Direct Steam & Wine Launcher (`bs_shopkeep_runner.h`):** Handles Steam compat-tool verbs (`getcompatpath`, `getnativepath`, `run`, `runinprefix`, `waitforexitandrun`), Proton-compatible `steamuser` Steam Auto-Cloud profile normalization and legacy host-user migration, capability checks, atomic DLL/registry staging & unwind, VC++ 140 split guards, macOS Game Mode `.app` wrapping, and `kqueue` signal teardown.

```c
/* Pre-launch check: probe a Windows .exe and verify installed Patrons cover its APIs */
bs_pe_probe_info_t pe = {0};
if (bs_shopkeep_pe_probe("/path/to/game.exe", &pe) == 0) {
    bs_cap_check_result_t check = {0};
    int rc = bs_shopkeep_cap_check(pe.api_mask, patrons_dir,
                                   pol, &check);
    if (rc == BS_CAP_CHECK_MISSING) {
        char summary[512];
        bs_shopkeep_cap_format_summary(&check, summary, sizeof(summary));
        /* Display summary telling the user which Patrons are missing or disabled */
    }
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_CONFIG_OK` / `BS_CONFIG_ERR_INVALID` / `BS_CONFIG_ERR_NOENT` / `BS_CONFIG_ERR_IO` / `bs_shopkeep_config_anchor_dir` / `bs_shopkeep_config_default_file` / `bs_shopkeep_config_load_file` / `bs_shopkeep_config_ensure_dirs` / `bs_shopkeep_config_get_dir` / `bs_shopkeep_config_dir_key` / `bs_shopkeep_config_dir_label` | `shopkeep/runner/include/bs_shopkeep_config.h` | Pure-C23 Bellows-only Universal Config status codes, anchor/default file, `blacksmith.conf` loader, dir provisioning, and folder key/label lookups. | Hardcoding folder keys, UI labels, `blacksmith.conf` parsers, or `mkdir -p` folder trees across boxes. |
| `bs_shopkeep_config_resolve` / `bs_shopkeep_config_save_file` / `bs_shopkeep_config_format_display` / `bs_shopkeep_config_redact_text` | `shopkeep/runner/include/bs_shopkeep_config.h` | Single-source path resolver (overrides -> env -> `blacksmith.conf` -> defaults), atomic saver, safe logical display formatter, and path redactor. | Joining folder paths independently across boxes or displaying raw full host paths (`/Users/...`) in UI or status text. |
| `BS_POLICY_OK` / `BS_POLICY_ERR_INVALID` / `BS_POLICY_ERR_NOENT` / `BS_POLICY_NAME_MAX` / `BS_POLICY_CAP_MAX` / `bs_shopkeep_policy_t` / `bs_shopkeep_policy_create` / `bs_shopkeep_policy_destroy` / `bs_shopkeep_policy_normalize` / `bs_shopkeep_policy_load_file` / `bs_shopkeep_policy_set_ordered` / `bs_shopkeep_policy_is_disabled` | `shopkeep/runner/include/bs_shopkeep_policy.h` | Pure-C23 Bellows-only `patrons.conf` parser, stem normalizer (`.patron`/`.bsmith`/`.dylib`), ordered authority store, and disable predicate exported via `blacksmith.bsmith`. | Duplicating `patrons.conf` parsers in Python scripts, shell wrappers, or external apps. |
| `bs_shopkeep_policy_rank` / `bs_shopkeep_policy_get_pin` / `bs_shopkeep_policy_ordered_count` / `bs_shopkeep_policy_ordered_at` / `bs_shopkeep_policy_pin_count` / `bs_shopkeep_policy_pin_at` / `bs_shopkeep_policy_resolve_path` / `bs_shopkeep_app_data_dir` | `shopkeep/runner/include/bs_shopkeep_policy.h` | Patron authority rank lookup, `cap:` pin queries, ordered/pin enumeration, canonical `patrons.conf` lookup, and App Data Root (`BLACKSMITH_APP_DATA_DIR`) exported via `blacksmith.bsmith`. | Hardcoding `patrons.conf` or `~/Library/Application Support/Blacksmith` paths across boxes or apps. |
| `BS_HOTKEYS_OK` / `BS_HOTKEYS_ERR_INVALID` / `BS_HOTKEYS_ERR_NOENT` / `BS_HOTKEYS_ERR_IO` / `BS_HOTKEYS_ERR_CONFLICT` / `bs_shopkeep_hotkeys_defaults` / `bs_shopkeep_hotkeys_resolve_path` | `shopkeep/runner/include/bs_shopkeep_hotkeys.h` | Pure-C23 Bellows-only `hotkeys.conf` status codes, default 5-slot Nibbler/HUD bindings, and canonical path lookup exported via `blacksmith.bsmith`. | Hardcoding default keycodes or duplicating `hotkeys.conf` path resolution across runner, host, and external apps. |
| `bs_shopkeep_hotkeys_default_save_path` / `bs_shopkeep_hotkeys_load_file` / `bs_shopkeep_hotkeys_save_file` / `bs_shopkeep_hotkeys_parse_spec` / `bs_shopkeep_hotkeys_format_spec` / `bs_shopkeep_hotkeys_format_display` / `bs_shopkeep_hotkeys_action_key` / `bs_shopkeep_hotkeys_action_label` | `shopkeep/runner/include/bs_shopkeep_hotkeys.h` | Atomic conflict-checked `hotkeys.conf` loader/writer, ASCII & glyph shortcut formatter/parser, and action metadata exported via `blacksmith.bsmith`. | Duplicating keycode-name tables, conflict validation, or `hotkeys.conf` parsers in external apps or scripts. |
| `bs_shopkeep_hotkeys_patron_table_init` / `bs_shopkeep_hotkeys_load_patron_file` / `bs_shopkeep_hotkeys_merge_patron_overrides` / `bs_shopkeep_hotkeys_check_conflicts` / `bs_shopkeep_hotkeys_save_all_file` | `shopkeep/runner/include/bs_shopkeep_hotkeys.h` | Namespaced `<stem>.<action_id>` Patron hotkey override loader, merger, global core+Patron conflict checker, and unified atomic `hotkeys.conf` saver. | Creating separate per-Patron hotkey config files or skipping cross-Patron conflict checks. |
| `bs_shopkeep_version_parse` / `bs_shopkeep_version_format` / `bs_shopkeep_version_check_compat` / `bs_shopkeep_version_support_state` | `shopkeep/runner/include/bs_shopkeep_version.h` | Pure-C23 strict 4-part `M.A.F.P` parser/formatter, pre-`dlopen` ABI split & feature-floor evaluator, and 2-gen support-window classifier exported via `blacksmith.bsmith`. | Duplicating 4-part version parsers, ABI split checks, or maintenance-window math across Shopkeep, apps, or scripts. |
| `BS_PATRON_MANIFEST_OK` / `BS_PATRON_MANIFEST_ERR_INVALID` / `BS_PATRON_MANIFEST_ERR_NOENT` / `BS_PATRON_MANIFEST_MAX_CAPS` / `BS_PATRON_MANIFEST_CAP_MAX` / `bs_patron_manifest_t` / `bs_patron_test_spec_t` / `bs_patron_scan_cb_t` / `bs_shopkeep_patron_resolve_exec` / `bs_shopkeep_patron_inspect` / `bs_shopkeep_patron_inspect_test` / `bs_shopkeep_patron_scan_dir` | `shopkeep/runner/include/bs_shopkeep_patron_manifest.h` | Single-owner static `.patron`/`.bsmith`/`.dylib` manifest & `.test` profile inspector (zero `dlopen`) exported via `blacksmith.bsmith`. | Calling `dlopen` for metadata, duplicating Mach-O/stem/`.test` parsers in external apps, or scanning only flat `.dylib` files. |
| `BS_PATRON_WINE_MAX_DLLS` / `BS_PATRON_WINE_NAME_MAX` / `BS_PATRON_WINE_MAX_CAP_RULES` / `BS_PATRON_WINE_MAX_CAP_DLLS` / `BS_PATRON_WINE_MAX_AUX_RULES` / `BS_PATRON_WINE_MAX_AUX_TRIGS` / `BS_PATRON_WINE_MAX_ALIASES` / `bs_patron_wine_cap_rule_t` / `bs_patron_wine_aux_rule_t` / `bs_patron_wine_alias_t` / `bs_patron_wine_spec_t` / `bs_shopkeep_patron_inspect_wine` | `shopkeep/runner/include/bs_shopkeep_patron_manifest.h` | Static `.patron` Wine PE staging spec (`wine_dlls`, `wine_cap_dll`, `wine_fallback_cap_dll`, `wine_aux_dll`, `wine_dll_alias`, `wine_requires_staged`, `wine_cert`, `wine_gate`) inspector. | Hardcoding Patron DLLs in `Shelves/` or calling `dlopen` to inspect bundled Wine PE bridges. |
| `bs_patron_hotkey_decl_t` / `bs_patron_hotkey_spec_t` / `bs_shopkeep_patron_inspect_hotkeys` | `shopkeep/runner/include/bs_shopkeep_patron_manifest.h` | Static `.patron` `manifest.conf` hotkey declaration inspector (`hotkey = <action_id> \| <Label> \| <Default Spec>`, zero `dlopen`) exported via `blacksmith.bsmith`. | Hardcoding Patron shortcut lists in Shopkeep or external apps, or calling `dlopen` to query Patron hotkeys. |
| `bs_pe_arch_t` / `BS_PE_ARCH_UNKNOWN` / `BS_PE_ARCH_X86` / `BS_PE_ARCH_X64` / `BS_PE_ARCH_ARM64` / `BS_PE_ARCH_ARM64EC` / `bs_pe_api_bits_t` / `BS_PE_API_VULKAN` / `BS_PE_API_D3D9` / `BS_PE_API_D3D12` / `bs_pe_probe_info_t` / `bs_shopkeep_pe_probe` | `shopkeep/runner/include/bs_shopkeep_pe_probe.h` | Seek-based Bellows PE inspector detecting x86/x64/ARM64/ARM64EC (`CHPEMetadataPointer`), >4 MiB & delay-load DD[13] imports (`D3D9`-`D3D12`/`VK`), and DLSS markers. | Python `bs_pe_probe.py` subprocesses or reading entire game executables into RAM. |
| `bs_shopkeep_pe_arch_str` / `bs_shopkeep_pe_extract_icon_ico` | `shopkeep/runner/include/bs_shopkeep_pe_probe.h` | Canonical lowercase PE architecture string and seek-based Windows `RT_GROUP_ICON` `.exe` icon extractor writing sorted `.ico` files atomically. | Duplicating PE architecture tables or spawning external icon-extraction tools. |
| `BS_CAP_CHECK_OK` / `BS_CAP_CHECK_MISSING` / `BS_CAP_CHECK_ERR_INVALID` / `BS_CAP_CHECK_MAX_GAPS` / `bs_cap_gap_t` / `bs_cap_check_result_t` / `bs_shopkeep_cap_check` / `bs_shopkeep_cap_format_summary` / `bs_shopkeep_cap_format_csv` | `shopkeep/runner/include/bs_shopkeep_cap_check.h` | Pre-launch PE-API-to-Patron capability checker evaluating direct `provides`, transitive `requires`, and `patrons.conf` disable policy with zero `dlopen`. | Launching games blindly with missing driver Patrons or duplicating capability scanners in external apps or scripts. |
| `BS_SHELF_OK` / `BS_SHELF_ERR_INVALID` / `BS_SHELF_ERR_NOENT` / `BS_SHELF_ERR_ABI` / `BS_SHELF_ERR_SHA256` / `BS_SHELF_ERR_FULL` / `bs_shelf_catalog_t` / `bs_shelf_kind_t` / `BS_SHELF_KIND_RUNNER` / `BS_SHELF_KIND_GUEST_LIBS` / `BS_SHELF_KIND_RUNTIME` / `BS_SHELF_KIND_STOREFRONT` | `shopkeep/runner/include/bs_shopkeep_shelf.h` | Declarative Shelf status codes, opaque catalog handle, and 4 Shelf kinds (Runner, Guest Libs, Framework Runtime, Storefront Bridge). | Hardcoding Wine, DXVK, Mono/.NET/Java, or Steam bridge lists inside shell launchers. |
| `bs_shelf_abi_bits_t` / `BS_SHELF_ABI_X86` / `BS_SHELF_ABI_X64` / `BS_SHELF_ABI_GUEST_WINDOW` / `BS_SHELF_ABI_ARM64_X18` / `BS_SHELF_ABI_ARM64EC_X18` / `BS_SHELF_ABI_DARWIN_ARM64` / `bs_shelf_summary_t` / `bs_shelf_stage_op_t` / `bs_shelf_runtime_op_t` / `bs_shelf_reg_op_t` / `bs_shelf_env_op_t` | `shopkeep/runner/include/bs_shopkeep_shelf.h` | Shelf ABI compatibility flags (`x86`/`x64`/`guest_window`/`arm64*_x18`/`darwin_arm64`), catalog summary, and staging/runtime/registry/env op PODs. | Launching incompatible ARM64EC/x18 runtimes on `guest_window` or scattering ad-hoc env/reg structs. |
| `bs_shelf_reject_info_t` / `bs_shelf_plan_req_t` / `bs_shelf_plan_t` / `bs_shopkeep_shelf_catalog_create` / `bs_shopkeep_shelf_catalog_destroy` / `bs_shopkeep_shelf_catalog_load_dir` / `bs_shopkeep_shelf_catalog_load_file` / `bs_shopkeep_shelf_catalog_count` / `bs_shopkeep_shelf_catalog_get` / `bs_shopkeep_shelf_verify_sha256` / `bs_shopkeep_shelf_plan_launch` | `shopkeep/runner/include/bs_shopkeep_shelf.h` | Shelf ABI rejection records, catalog loader (`Shelves/*/shelf.conf`), Bellows SHA-256 verifier, and launch planner enforcing ABI, family conflict, authority, and per-arch gates. | Shell-script DLL staging loops, unverified MSI installs, or unarbitrated runtime conflicts. |
| `BS_REG_OK` / `BS_REG_ERR_INVALID` / `BS_REG_ERR_NOENT` / `BS_REG_ERR_IO` / `BS_REG_ERR_NOMEM` / `bs_reg_upsert_item_t` / `bs_shopkeep_reg_upsert` / `bs_shopkeep_reg_upsert_batch` / `bs_shopkeep_reg_restore_value` / `bs_shopkeep_reg_seed_ngx_root_json` / `bs_shopkeep_reg_seed_ngx_root_json_ex` | `shopkeep/runner/include/bs_shopkeep_reg.h` | Byte-exact atomic Wine `.reg` single/batch upsert, `__ABSENT__`/value backup & restore, and NGX Authenticode root-cert JSON seeder. | Spawning Python subprocesses to edit `user.reg`/`system.reg`, multi-pass rewrites, or non-atomic registry mutations. |
| `BS_RUNNER_OK` / `BS_RUNNER_ERR_INVALID` / `BS_RUNNER_ERR_NO_RUNNER` / `BS_RUNNER_ERR_PLAN` / `BS_RUNNER_ERR_SHA256` / `BS_RUNNER_ERR_SPAWN` / `BS_RUNNER_ERR_STAGE` / `BS_RUNNER_ERR_MISSING_CAP` / `bs_runner_verb_t` / `BS_RUNNER_VERB_GETCOMPATPATH` / `BS_RUNNER_VERB_GETNATIVEPATH` / `BS_RUNNER_VERB_RUN` | `shopkeep/runner/include/bs_shopkeep_runner.h` | Direct Wine & Steamworks launcher status codes (incl. missing Patron capability) and compat-tool verb enum (`getcompatpath`, `getnativepath`, `run`, `runinprefix`). | Shelling through NotProton's runner shim or inventing ad-hoc launch verb strings. |
| `BS_RUNNER_VERB_RUNINPREFIX` / `BS_RUNNER_VERB_WAITFOREXITANDRUN` / `bs_runner_req_t` / `bs_runner_result_t` / `bs_shopkeep_runner_parse_verb` / `bs_shopkeep_runner_exec` | `shopkeep/runner/include/bs_shopkeep_runner.h` | Direct `waitforexitandrun`/`runinprefix` launcher executing capability checks, atomic staging, VC++ 140 guard, Steamworks bridge, Game Mode `.app`, and `kqueue` unwind. | `steam-tool/run` shell scripts, `NOTPROTON_ENV_*` exports, `dd` polling loops, or raw Wine launches. |
