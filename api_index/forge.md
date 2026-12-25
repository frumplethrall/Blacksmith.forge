# `forge/` — Plugin Services Contract, Capability Registry & 12 Direct Doorways

## What `forge/` Does

`forge/` is the **front desk of Blacksmith**. External `.patron` plugins (Vulkan, DXVK, VKD3D-Proton, Overlay, XeSS, FSR, DLSS, Spotify) and native SDK plugins never link against Core, Spine, or Window headers directly—instead, they plug into Forge and call **12 direct const-table doorways** (`forge/contract/bs_forge_*_contract.h`).

Three design ideas keep Forge both clean and fast:
1. **Zero wrapper overhead:** At boot, Forge fills each doorway table once with direct function pointers straight into the owning box underneath (for example `"forge.resource.v1"` points directly to `core_resource`, `"forge.frame.v1"` points directly to Anvil and `core_command`, and `"forge.audio.v1"` points directly to Bellows CoreAudio). After `init()`, calling a doorway function has zero string lookups and zero extra wrapper hops.
2. **One unified capability registry:** Instead of hardcoding which plugin handles Vulkan, FSR, or volumetric shadows, Patrons and Casts register versioned capabilities (`"driver.vk"`, `"polish.fsr"`, `"cast.vol"`, `"feature.overlay"`). Forge automatically resolves the winning provider by `(priority DESC, impl_version DESC)`—and honors user load-order rankings or pins from `patrons.conf`.
3. **Strict timeline separation:** `"forge.polish.v1"` creates and configures MetalFX scalers and Post-FX stages, but **intentionally excludes GPU execution**. Executing MetalFX or Post-FX always goes through `"forge.frame.v1"` (Anvil) so every GPU pass stays ordered on one timeline.

---

## 1. Plugin Contract, Event Priorities & Capability Registry (`forge/contract/bs_forge_services_contract.h`)

Every `.patron` bundle exports one C symbol (`bs_forge_plugin_get_abi_v1`) that returns a `const bs_forge_services_contract_v1_t *`. When Shopkeep loads that Patron:

- Forge calls `init(svc, &ctx)` and hands it the **`bs_forge_services_v1_t` desk**—its sole way to look up doorways (`lookup_service`), register/resolve capabilities (`register_capability` / `resolve_capability`), broadcast events (`emit_event`), run P-core background jobs (`submit_async`), or claim private worker threads under Forge's shared `16`-worker budget (`BS_FORGE_MAX_WORKERS`).
- Patrons with `service_id == 0` receive an automatic unique ID (`>= BS_FORGE_DYNAMIC_ID_BASE = 0x10000`), available in `svc->self_service_id`.
- **Declarative event priority:** Setting `.event_priority = BS_FORGE_PRIO_OVERLAY` (`100`) guarantees overlays see mouse, keyboard, and gamepad events before normal Patrons (`0`) and can swallow an event cleanly by returning `BS_FORGE_CONSUMED` (`1`).

```c
/* Minimal Patron init(): look up Forge doorways and register a capability */
static int my_patron_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    const bs_forge_resource_service_v1_t *res = bs_forge_lookup_resource_v1(svc);
    const bs_forge_frame_service_v1_t    *frm = bs_forge_lookup_frame_v1(svc);
    if (!res || !frm) return BS_FORGE_ERR_NOENT;

    bs_cap_desc_v1_t cap = {
        .size          = (uint32_t)sizeof(bs_cap_desc_v1_t),
        .domain        = BS_CAP_DOMAIN_FEATURE,
        .cap_name      = "feature.my_widget",
        .provider_name = "my_widget.1.0",
        .impl_version  = BS_CAP_VERSION(1u, 0u, 0u),
        .priority      = BS_CAP_PRIO_DROPIN,
        .abi_version   = 1u,
        .service_ptr   = &my_widget_vt,
    };
    int rc = svc->register_capability(svc->host_ctx, svc->self_service_id, &cap);
    if (rc != BS_FORGE_OK) return rc;

    *out_ctx = my_ctx;
    return BS_FORGE_OK;
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_FORGE_ABI_VERSION` / `BS_FORGE_MAX_WORKERS` / `BS_FORGE_DYNAMIC_ID_BASE` / `BS_CAP_NAME_MAX` / `BS_FORGE_CONSUMED` / `BS_FORGE_OK` / `BS_FORGE_ERR_INVALID` / `BS_FORGE_ERR_DUP_ID` / `BS_FORGE_ERR_FULL` / `BS_FORGE_ERR_NOMEM` / `BS_FORGE_ERR_NOENT` / `BS_FORGE_ERR_CONFLICT` | `forge/contract/bs_forge_services_contract.h` | Pure-C23 Forge contract ABI version, P-core worker cap, dynamic service-ID base (`0x10000`), cap name bound, and status codes (`BS_FORGE_CONSUMED` halts event propagation). | Legacy `bs_forge_subsys_abi.h` or custom per-Patron status enums. |
| `BS_FORGE_EVENT_WINDOW` / `BS_FORGE_EVENT_INPUT` / `BS_FORGE_EVENT_GPU_FAULT` / `BS_FORGE_EVENT_SHUTDOWN` / `BS_FORGE_EVENT_GAMEPAD` / `BS_FORGE_EVENT_HOTKEY` / `BS_FORGE_EVENT_PATRON_HOTKEY` / `BS_FORGE_EVENT_USER_BASE` | `forge/contract/bs_forge_services_contract.h` | Standard host, input, gamepad, core HUD hotkey, declarative Patron hotkey, and lifecycle event kinds delivered via `on_event()`. | Hardcoding custom input watchers or ad-hoc event enums across Patrons. |
| `BS_FORGE_PRIO_OVERLAY` / `BS_FORGE_PRIO_NORMAL` / `BS_FORGE_PRIO_FALLBACK` / `bs_forge_services_v1_t` / `bs_forge_services_contract_v1_t` | `forge/contract/bs_forge_services_contract.h` | Declarative event priority tiers, outbound Forge services desk (`self_service_id`), and Patron registration contract. | Legacy `bs_forge_subsys_abi_v1_t`, registration-order input priority hacks, or ad-hoc plugin registration structs. |
| `BS_CAP_DOMAIN_ANY` / `BS_CAP_DOMAIN_CAST` / `BS_CAP_DOMAIN_POLISH` / `BS_CAP_DOMAIN_DRIVER` / `BS_CAP_DOMAIN_FEATURE` / `BS_CAP_PRIO_FALLBACK` / `BS_CAP_PRIO_BUILTIN` / `BS_CAP_PRIO_DROPIN` / `BS_CAP_PRIO_OVERRIDE` / `BS_CAP_VERSION` / `bs_cap_desc_v1_t` / `bs_cap_info_v1_t` | `forge/contract/bs_forge_services_contract.h` | Unified drag-and-drop capability domains, priority tiers, semantic version macro, and provider descriptor/info resolved by `(priority DESC, impl_version DESC)`. | Per-layer duplicate plugin registries, hardcoded provider switches, or registration-order upgrade hacks. |

---

## 2. The 12 Direct Service Doorways & Patron-Safe Runtime Helpers (`forge/contract/bs_forge_*_contract.h`, `forge/include/bs_forge.h`)

Here is what each of Forge's **12 doorways** exposes so you can pick the right one immediately:

- **`"forge.shader.v1"`** (`bs_forge_lookup_shader_v1`): Compile neutral shader modules and 23 built-in utility kernels via Smelter, and submit/destroy Apple AIR `.metallib` libraries in `core_shader`.
- **`"forge.pso.v1"`** (`bs_forge_lookup_pso_v1`): Build render, mesh, compute, linked, stitched, tile, multiview, RT function-table, and Metal 4 ML pipelines plus depth-stencil states in `core_shader`.
- **`bs_forge_binding_contract.h`** (`bs_forge_binding_create_tongs_v1`): Create and drive a Tongs Tier-2 descriptor heap, flat GPU pointer tables, and lock-free per-stream descriptor rings.
- **`"forge.frame.v1"`** (`bs_forge_lookup_frame_v1`): Record render passes, barriers, blits, uploads, MetalFX/Post-FX execution, and draws/dispatches/RT-AS/readbacks through Anvil + `core_command`.
- **`"forge.sync.v1"`** (`bs_forge_lookup_sync_v1`): Poll or wait on GPU completion serials and manage `bs_event_id` GPU/CPU events in `core_sync`.
- **`"forge.display.v1"`** (`bs_forge_lookup_display_v1`): Resize `CAMetalLayer`, present frames (`present_flip` / `present_copy`), commit graphics/compute queues, capture GPU frames, and inspect textures in `core_display`.
- **`"forge.polish.v1"`** (`bs_forge_lookup_polish_v1`): Create/destroy MetalFX scalers, query Halton jitter/render sizes, and configure Two-Lane Post-FX stages, `.cube` LUTs, CAS, and bypass (execution goes via `"forge.frame.v1"`).
- **`"forge.resource.v1"`** (`bs_forge_lookup_resource_v1`): Patrons' sole GPU-memory doorway—buffers, textures, views, IOSurface wrap, samplers, placement/sparse heaps, dynamic bindless, VRS rate maps, RT AS, async IO, ML tensors, and live host UMA pool queries.
- **`"host.window.v1"`** (`bs_forge_lookup_window_v1`): Tell-Don't-Ask host window, cursor, gamepad/rumble, Profiler HUD tags, and overlay compositor channels published by Shopkeep.
- **`"forge.audio.v1"`** (`bs_forge_lookup_audio_v1`): Lock-free SPSC real-time CoreAudio PCM output streams backed by Bellows.
- **`"forge.temper.v1"`** (`bs_forge_lookup_temper_v1`): Active Apple Silicon hardware Temper profile, feature fences (`NATIVE_HW` / `SW_EMULATE` / `UNSUPPORTED`), buffer/texture clamps, and dev overrides.
- **`"forge.config.v1"`** (`bs_forge_lookup_config_v1`): Canonical Blacksmith folder paths (`Blacksmith`, `Patrons`, `Forge`, `Logs`, `WINE`) and safe logical display labels.

In addition, **`bs_forge_runtime_contract.h`** gives Patrons safe, ABI-checked lookup helpers, declarative environment-variable parsing (`bs_forge_env_load_table`—zero raw `getenv`), Forge-mediated Anvil/Tongs/Cast/Smelter creation, CPU topology queries, and monotonic clocks (`bs_forge_now_ns` / `bs_forge_now_ms`). Only Shopkeep includes `forge/include/bs_forge.h` to host and govern `bs_forge_t`.

```c
/* Declarative environment-variable loading inside a Patron (zero raw getenv()) */
typedef struct my_cfg {
    int      enable_cache;
    uint32_t max_threads;
} my_cfg_t;

static const bs_forge_env_spec_t kMyEnvSpecs[] = {
    { "MY_PATRON_CACHE",   BS_FORGE_ENV_BOOL, offsetof(my_cfg_t, enable_cache), sizeof(int),      1u, 0u,  nullptr },
    { "MY_PATRON_THREADS", BS_FORGE_ENV_U32,  offsetof(my_cfg_t, max_threads),  sizeof(uint32_t), 4u, 16u, nullptr },
};
my_cfg_t cfg = {0};
bs_forge_env_load_table(&cfg, sizeof(cfg), kMyEnvSpecs, 2u);
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_FORGE_SHADER_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_SHADER_V1` / `bs_forge_shader_contract_v1_t` / `bs_forge_shader_service_v1_t` / `bs_forge_shader_resolve_v1` | `forge/contract/bs_forge_shader_contract.h` | Direct const doorway resolving at boot straight into Smelter (neutral ops, compile/link, utility AIR, stats) and `core_shader` (lib lifecycle, log cb, build stats). | Calling Smelter or `core_shader` directly from Patrons, or writing forwarding wrapper functions. |
| `BS_FORGE_PSO_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_PSO_V1` / `bs_forge_pso_contract_v1_t` / `bs_forge_pso_service_v1_t` / `bs_forge_pso_resolve_v1` | `forge/contract/bs_forge_pso_contract.h` | Direct A->B doorway resolving straight into `core_shader` for render, mesh, compute, linked, stitched, tile, multiview, RT, and ML PSO lifecycle. | Including `core/contract/bs_core_shader_contract.h` in Patrons or adding Spine/wrapper hops for PSOs. |
| `BS_FORGE_BINDING_CONTRACT_ABI_V1` / `bs_forge_binding_contract_v1_t` / `bs_forge_binding_resolve_v1` | `forge/contract/bs_forge_binding_contract.h` | Direct zero-wrapper const doorway resolving at boot straight into Tongs (destroy, Tier-2 layout planner, descriptor heaps, flat tables, and per-stream rings [A4]). | Calling Tongs or core_command directly from Patrons, or legacy `forge_desc.h` helpers. |
| `BS_FORGE_FRAME_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_FRAME_V1` / `bs_forge_frame_contract_v1_t` / `bs_forge_frame_service_v1_t` / `bs_forge_frame_resolve_v1` | `forge/contract/bs_forge_frame_contract.h` | Direct doorway into Anvil (TBDR graph, fusion [A2], heaps, op-packets [A1]/[A4]) and `core_command` encoder/draw/dispatch/RT-AS/stats/readback/`enc_profile_frame`. | Calling Anvil, `core_command`/`core_polish`, or legacy `bs_core_hal_v1_t` / `forge_rg.h` from Patrons. |
| `BS_FORGE_FRAME_TEX_POLICY_ABI_V1` / `bs_forge_frame_tex_policy_v1_t` / `bs_forge_frame_get_tex_policy_v1` | `forge/contract/bs_forge_frame_contract.h` | Zero-overflow const doorway into Anvil's texture usage planner, lazy ShaderWrite/PFV promotion, and history-guided memoryless policy. | Growing bs_forge_frame_contract_v1_t or duplicating texture policy heuristics inside Patrons. |
| `BS_FORGE_FRAME_HEAP_ALIAS_ABI_V1` / `bs_forge_frame_heap_alias_v1_t` / `bs_forge_frame_get_heap_alias_v1` | `forge/contract/bs_forge_frame_contract.h` | Zero-overflow const doorway into Anvil's placement-heap frame planner and transient texture aliasing engine. | Calling bs_anvil_transient_* directly from Patrons or allocating standalone transient RTs. |
| `BS_FORGE_FRAME_PASS_FUSION_ABI_V1` / `bs_forge_frame_pass_fusion_v1_t` / `bs_forge_frame_get_pass_fusion_v1` | `forge/contract/bs_forge_frame_contract.h` | Zero-overflow const doorway into Anvil's subset/superset pass-fusion planner, color-map emitters, and fusion stats. | Duplicating MRT-subset pass-fusion logic inside Patrons or growing bs_forge_frame_contract_v1_t. |
| `BS_FORGE_FRAME_STREAM_STITCH_ABI_V1` / `bs_forge_frame_stream_stitch_v1_t` / `bs_forge_frame_get_stream_stitch_v1` | `forge/contract/bs_forge_frame_contract.h` | Zero-overflow const doorway into Anvil's parallel Suspending/Resuming stitch planner, multi-CB stream stitcher, and stitch stats. | Calling bs_anvil_*_parallel directly from Patrons or opening isolated worker CB passes. |
| `BS_FORGE_FRAME_HSR_DEFERRED_ABI_V1` / `bs_forge_frame_hsr_deferred_v1_t` / `bs_forge_frame_get_hsr_deferred_v1` | `forge/contract/bs_forge_frame_contract.h` | Zero-overflow const doorway into Anvil's active HSR draw bucketing, deferred subpass fusion planner, and telemetry. | Calling bs_anvil_plan_hsr_order or bs_anvil_plan_deferred_fusion directly from Patrons. |
| `BS_FORGE_FRAME_UPLOAD_POLICY_ABI_V1` / `bs_forge_frame_upload_policy_v1_t` / `bs_forge_frame_get_upload_policy_v1` | `forge/contract/bs_forge_frame_contract.h` | Zero-overflow const doorway into Anvil's hot/cold upload policy, hardware mipgen, legacy GPU unpack, and telemetry. | Calling bs_anvil_tex_note_upload, bs_anvil_emit_gen_mipmaps, or bs_anvil_emit_unpack_tex directly from Patrons. |
| `BS_FORGE_SYNC_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_SYNC_V1` / `bs_forge_sync_contract_v1_t` / `bs_forge_sync_service_v1_t` / `bs_forge_sync_resolve_v1` | `forge/contract/bs_forge_sync_contract.h` | Direct A->B const doorway resolving straight into core_sync for GPU completion serials, kernel waits, and Option A `bs_event_id` lifecycle. | Calling `bs_core_sync_contract.h` or legacy HAL `poll_done`/`wait_frame`/`wait_idle`/`create_event` in Patrons. |
| `BS_FORGE_DISPLAY_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_DISPLAY_V1` / `bs_forge_display_contract_v1_t` / `bs_forge_display_service_v1_t` / `bs_forge_display_resolve_v1` | `forge/contract/bs_forge_display_contract.h` | Direct A->B doorway straight into core_display for resize, flip/copy present, queue commits/events, live perf, capture, texture inspect/snapshot, and probe/present drains. | Calling `bs_core_display_contract.h` or legacy HAL `present_copy`/`commit`/`inspect_texture` in Patrons or hosts. |
| `BS_FORGE_POLISH_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_POLISH_V1` / `bs_forge_polish_contract_v1_t` / `bs_forge_polish_service_v1_t` / `bs_forge_polish_resolve_v1` | `forge/contract/bs_forge_polish_contract.h` | Direct A->B doorway into core_polish for MetalFX scalers/math and PostFX stages/config/.cube LUT/CAS/bypass/planner/stats (zero GPU execute [A1]; execution goes via `forge_frame`). | Calling `bs_core_polish_contract.h`, legacy `forge_upscale.h`, or `forge_postfx.h`/`bs_subsys_postfx.h` from Patrons. |
| `BS_FORGE_RESOURCE_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_RESOURCE_V1` / `bs_forge_resource_contract_v1_t` / `bs_forge_resource_service_v1_t` / `bs_forge_resource_resolve_v1` | `forge/contract/bs_forge_resource_contract.h` | Direct A->B doorway into core_resource combining base memory/heap ops and full resource ops (caps, views, IOSurface, sparse, RT sizes/instances, async IO, tensors, UMA pool, health). | Calling `bs_core_resource_contract.h`, `bs_core_memory_contract.h`, or legacy `bs_mem_{buf,tex,heap}_*` in Patrons. |
| `BS_FORGE_SERVICE_WINDOW_V1` / `BS_FORGE_WINDOW_CONTRACT_ABI_V1` / `bs_forge_window_service_v1_t` | `forge/contract/bs_forge_window_contract.h` | Tell-Don't-Ask host window, cursor, HUD, gamepad, and overlay compositor service contract (`"host.window.v1"`) published by Shopkeep at boot. | Including `shopkeep/host/include/bs_shopkeep_host.h` or raw `bs_window_t*` inside Patrons or SDK plugins. |
| `BS_FORGE_AUDIO_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_AUDIO_V1` / `bs_forge_audio_contract_v1_t` / `bs_forge_audio_service_v1_t` / `bs_forge_audio_resolve_v1` | `forge/contract/bs_forge_audio_contract.h` | Direct A->B const doorway resolving at boot straight into Bellows CoreAudio PCM output (create, destroy, push, pull_f32, flush, pause, volume, queue depth, stats). | Calling `bs_audio_stream_*` or AudioToolbox directly from Patrons, or writing forwarding wrappers. |
| `BS_FORGE_TEMPER_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_TEMPER_V1` / `bs_forge_temper_t` / `bs_forge_temper_contract_v1_t` / `bs_forge_temper_service_v1_t` / `bs_forge_temper_resolve_v1` | `forge/contract/bs_forge_temper_contract.h` | Direct const doorway (`"forge.temper.v1"`) exposing resolved Apple Silicon Temper profile, feature fences, buffer/tex bounds, worker hints, and presets. | Hardcoding per-chip buffer/texture ceilings, probing `sysctl`/`MTLDevice` in Patrons, or duplicating chip tables. |
| `BS_FORGE_CONFIG_CONTRACT_ABI_V1` / `BS_FORGE_SERVICE_CONFIG_V1` / `bs_forge_config_contract_v1_t` / `bs_forge_config_service_v1_t` | `forge/contract/bs_forge_config_contract.h` | Direct const doorway (`"forge.config.v1"`) exposing canonical Blacksmith folder paths (`Blacksmith`, `Patrons`, `Forge`, `Logs`, `WINE`) and safe display labels. | Duplicating `HOME + "Library/Application Support/Blacksmith"` path builders inside external Patrons. |
| `bs_forge_lookup_shader_v1` / `bs_forge_lookup_pso_v1` / `bs_forge_lookup_sync_v1` / `bs_forge_lookup_display_v1` / `bs_forge_lookup_polish_v1` / `bs_forge_lookup_frame_v1` / `bs_forge_lookup_resource_v1` / `bs_forge_lookup_window_v1` / `bs_forge_lookup_audio_v1` / `bs_forge_lookup_temper_v1` / `BS_FORGE_SERVICE_NIBBLER_V1` / `bs_forge_lookup_nibbler_v1` | `forge/contract/bs_forge_runtime_contract.h` | Patron-safe ABI-checked doorway lookups (`"forge.*.v1"`, `"host.window.v1"`, `"forge.nibbler.v1"`) without exposing `bs_forge.h`/`bs_core.h`. | Including `forge/include/bs_forge.h` or `shopkeep/host/include/bs_shopkeep_host.h` in Patrons, or unchecked `lookup_service` casts. |
| `bs_forge_lookup_config_v1` / `bs_forge_sync_wait_frame_done` / `bs_forge_now_ns` / `bs_forge_now_ms` | `forge/contract/bs_forge_runtime_contract.h` | ABI-checked `"forge.config.v1"` doorway lookup, fast completion-serial wait, and monotonic uptime clocks for Patrons. | Unchecked config casts, polling loops, direct `clock_gettime_nsec_np`, or including `forge/include/bs_forge.h` in Patrons. |
| `bs_forge_env_bool` / `bs_forge_env_u32` / `bs_forge_env_path` / `bs_forge_env_parse_f32_tuple` / `bs_forge_env_kind_t` / `bs_forge_env_spec_t` / `bs_forge_env_load_table` / `bs_forge_frame_create_anvil_v1` / `bs_forge_frame_create_cast_vol_v1` / `bs_forge_binding_create_tongs_v1` / `bs_forge_shader_create_smelter_v1` / `bs_forge_cpu_topology` | `forge/contract/bs_forge_runtime_contract.h` | Patron-safe declarative env parsing, Forge-mediated Spine/Cast (with `"cast.vol"` vtable)/Smelter factories, and CPU topology queries. | Direct `getenv()`, constructing Spine/Cast/Smelter objects in Patrons, or including `forge/include/bs_forge.h` from Patrons. |
| `bs_forge_t` / `bs_forge_create_info_t` / `bs_forge_stats_t` / `bs_forge_create` / `bs_forge_destroy` / `bs_forge_register_host_service` / `bs_forge_unregister_host_service` / `bs_forge_lookup_service` | `forge/include/bs_forge.h` | Host-only Forge lifecycle, opaque handle, create/stats structs, and direct host service registration/discovery. | Constructing Forge state directly or reaching into `bs_forge_internal.h`. |
| `bs_forge_dispatch_event` / `bs_forge_submit_async` / `bs_forge_flush_async` / `bs_forge_get_stats` / `bs_forge_print_profile` | `forge/include/bs_forge.h` | Host-only priority event broadcast, P-core async job dispatch/flush, live stats, and per-Patron latency profiler output. | Ad-hoc event loops, custom worker threads, or raw profile scraping. |
| `bs_forge_register_contract` / `bs_forge_register_contract_ex` / `bs_forge_register_capability` / `bs_forge_resolve_capability` / `bs_forge_list_capabilities` / `bs_forge_set_patron_authority` / `bs_forge_set_cap_authority` / `bs_forge_clear_authority` | `forge/include/bs_forge.h` | Host contract registration, capability resolution/enumeration, and user Patron Load Authority ranking + per-capability pins. | Legacy `bs_forge_register_subsys`, hardcoded provider switches, or ad-hoc per-Patron priority flags. |
