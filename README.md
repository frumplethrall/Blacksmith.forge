# Blacksmith Forge (`frumplethrall/Blacksmith.forge`)

**Blacksmith Forge** is the core Apple Silicon **Metal 4** graphics runtime, shader compiler, render graph, and plugin platform powering [Blacksmith](https://github.com/frumplethrall/Blacksmith).

Out of the box, Forge is **100% independent of Wine, FEX, Vulkan, Direct3D, Win32, optional plugins, and desktop UI code**. It boots a Metal 4 device, opens a macOS window, compiles binary Apple AIR shaders, schedules Tile-Based Deferred Rendering (TBDR) passes, plays real-time CoreAudio, and shuts down cleanly with **zero plugins installed**.

- **Current Version:** `0.4.1.1` (`BS_ABI_GEN = 4`)
- **Platform:** Apple Silicon macOS (Metal 4.0 / 4.1, arm64)
- **Languages:** Pure C23 core, plain manual-retain-count Objective-C (`.m`) sealed inside `core/`, Swift `@_cdecl` window shell (`window/`), grandfathered C++20 inside `smelter/`

---

## How Blacksmith Forge Works (Workshop Architecture)

Blacksmith is built as a strict one-way stack of single-owner **boxes**. Calls only ever flow **downward** through sealed C23 contracts—no box reaches into another box's internals, and Metal/AppKit never leak outside `core/` and `window/`.

```mermaid
flowchart TD
    APP["Blacksmith Desktop App / Native Recomp\n(frumplethrall/Blacksmith)"]
    PAT["Optional .patron Plugins (11 external repos)\nvk · dxvk · vkd3d · d3d8 · display · gdi · overlay · spotify · dlss · fsr · xess"]
    SK["Shopkeep (shopkeep/)\nHost Runtime (blacksmith.bsmith) · Wine Ingress · Pre-Launch Runner"]
    FG["Forge (forge/)\nPlugin Desk · 4-Domain Capability Registry · 11 Direct Doorways"]
    SP["Rendering Spine & Casts\nSmelter (AIR Compiler) · Tongs (Tier-2 Descriptors) · Anvil (TBDR Graph) · vol.bsmith"]
    CW["Apple Framework Boundary\ncore/ (6 Metal 4 Lanes) · window/ (Swift AppKit, Overlays, GCMouse, Gamepads)"]
    FD["Pure-C23 Foundation\nabi/ (17 Headers) · bellows/ (macOS OS, Host Mem, IPC, CoreAudio) · nibbler/ (.nibble Logs)"]

    APP --> SK
    PAT --> FG
    SK --> FG
    SK --> CW
    FG --> SP
    FG --> CW
    SP --> CW
    CW --> FD
    SP --> FD
    FG --> FD
```

### Inside the 6 Metal 4 Core Lanes

Only `core/` talks to Metal 4 and MetalFX, and calls inside `core/` follow a strict acyclic graph:

```mermaid
flowchart LR
    POL["core_polish\n(MetalFX + Two-Lane Post-FX)"]
    DSP["core_display\n(CAMetalLayer + Flip Magazine)"]
    CMD["core_command\n(Metal 4 Encoders + GPU ICB)"]
    SHD["core_shader\n(AIR .metallib + Async PSO Pool)"]
    RES["core_resource\n(All GPU Memory, Heaps, RT, Tensors)"]
    SYN["core_sync\n(MTLSharedEvent + Slab Pools + Profiler)"]

    POL --> CMD
    DSP --> CMD
    CMD --> SHD
    SHD --> RES
    RES --> SYN
```

---

## Key Capabilities

- **Smelter (`smelter/`):** Guest-blind shader compiler that lowers neutral shader modules and **22** parameterized utility kernels directly into binary **Apple Metal 4 AIR (`.metallib`)**—zero SPIRV-Cross and zero runtime MSL text compilation.
- **Tongs (`tongs/`):** Metal Tier-2 Argument Buffer planner and UMA descriptor heap engine with lock-free per-recording-stream ring slices, 128-entry pass caches, and 64-entry auto-flushing batch writers.
- **Anvil (`anvil/`):** Apple Silicon TBDR render graph and sole GPU timeline owner—fuses matching `bs_pass_sig_t` passes in on-chip Tile SRAM, folds deferred clears, performs O(1) whole-texture handle swaps, manages transient placement heaps, and orders MetalFX/Post-FX execution.
- **Core Polish (`core/polish/`):** Sole `<MetalFX/MetalFX.h>` owner (Spatial, Temporal, Temporal-Denoised, Frame Interpolation) plus built-in Two-Lane Post-FX (ACES/AgX tonemapping, CAS sharpening, `.cube` 3D LUTs, Bloom, SMAA, Motion Blur, SDR→EDR boost).
- **Hardware Tempers (`forge.temper.v1`):** Probes the exact Apple Silicon chip (`Apple7`–`Apple11+`), CPU clusters, RAM, and live Metal 4 limits at boot—and supports downward-only developer overrides (`BLACKSMITH_TEMPER=apple_m1`, etc.) for cross-Mac verification.
- **Nibbler (`nibbler/`):** Lock-free 64-byte MPSC fault/telemetry ring drained on a background efficiency core into crash-safe PKZIP 2.0 **`.nibble`** archives, with 0% overhead when off.
- **Bellows (`bellows/`):** Sole owner of macOS/Darwin OS calls (turnstile `os_unfair_lock`, zero-spin futexes, tracked host memory, raw `IOSurface`, atomic files, `posix_spawn`/`kqueue` processes, `AF_UNIX`/`SCM_RIGHTS` IPC, and lock-free CoreAudio PCM output).

---

## The Blacksmith Repository Ecosystem

Blacksmith is split into clean, single-purpose repositories under **`frumplethrall`** with a strict one-way build graph:

```mermaid
flowchart LR
    F["Blacksmith.forge\n(This Repo: Engine & Runtime)"]
    S["Blacksmith.sdk\n(SDK, Tools, Docs, Examples)"]
    P["Blacksmith.<name>.patron\n(11 Drop-In Plugins)"]
    SH["Blacksmith.shelves\n(Runtime & Storefront Recipes)"]
    A["Blacksmith\n(Desktop App & Masterlist)"]

    F -->|"sdk-payload"| S
    S -->|"build dep"| P
    S -->|"build dep"| A
    F -. "Runtime + vol.bsmith\nupdates" .-> A
    SH -. "Shelf updates" .-> A
    P -. "Patron updates" .-> A
```

| Repository | Purpose |
| :--- | :--- |
| **[frumplethrall/Blacksmith](https://github.com/frumplethrall/Blacksmith)** | macOS desktop app (`Blacksmith.app`), canonical `masterlist.json`, 1-click updates, Wine 11.23 patch series, and NotProton setup |
| **[frumplethrall/Blacksmith.forge](https://github.com/frumplethrall/Blacksmith.forge)** | This repo — Metal 4 engine, runtime (`Blacksmith-Runtime-<ver>.zip`), `vol.bsmith` Cast, and Core SDK payload |
| **[frumplethrall/Blacksmith.sdk](https://github.com/frumplethrall/Blacksmith.sdk)** | Standalone C23/C++20 SDK, `blacksmith-sdk.mk`, `bs-patron-pack`, `bs-patron-winegen`, examples, and all 7 developer guides |
| **[frumplethrall/Blacksmith.shelves](https://github.com/frumplethrall/Blacksmith.shelves)** | Declarative runtime & storefront Shelf recipes (`shelf_mono`, `shelf_steam`) |
| **`frumplethrall/Blacksmith.<name>.patron`** | 11 independent `.patron` plugins: `vk`, `dxvk`, `vkd3d`, `d3d8`, `display`, `gdi`, `overlay`, `spotify`, `dlss`, `fsr`, `xess` |

---

## Quick Start (Build, Audit & Test)

### Requirements
- Apple Silicon Mac running macOS with Xcode Command Line Tools (`clang` / `swiftc` / Metal 4 SDK)
- Optional (for Wine PE ingress/Vulkan DLLs): `mstorsjo/llvm-mingw` (`arm64ec-w64-mingw32-gcc` & `i686-w64-mingw32-gcc`)

### Common Commands

```sh
# 1. Build core libraries, host runtime (blacksmith.bsmith), Casts, and Wine bridges
make all

# 2. Package pre-compiled runtime distribution and Core SDK payload
make runtime sdk-payload

# 3. Run all 28 architectural & hygiene audit gates (runs before tests)
make audit

# 4. Run all standalone 0-Patron GPU & unit suites with Metal API Validation enabled
MTL_DEBUG_LAYER=1 make test

# 5. Stage signed release artifacts (Runtime zip, SDK-Payload tarball, vol.bsmith)
make release
```

---

## Release Artifacts & Valid Source Verification

Every `Blacksmith.forge` GitHub Release ships a SHA-256-stamped [blacksmith-source.json](blacksmith-source.json) (`kind = "core"`) alongside three release artifacts:
- `Blacksmith-Runtime-<ver>.zip` — Downloaded directly into `~/Library/Application Support/Blacksmith/Runtime/` by the Blacksmith desktop app
- `Blacksmith-Forge-SDK-Payload-<ver>.tar.gz` — Consumed by `frumplethrall/Blacksmith.sdk` to build the standalone SDK
- `vol.bsmith` — Standalone Volumetric Shadow Cast module

---

## Documentation & Internals

- **Developer & Patron SDK Guides:** Maintained in [frumplethrall/Blacksmith.sdk](https://github.com/frumplethrall/Blacksmith.sdk) (`ARCHITECTURE.md`, `API_REFERENCE.md`, `RECOMP_SDK_GUIDE.md`, `WINE_PATRON_BRIDGE_GUIDE.md`, `OVERLAY_PLUGIN_GUIDE.md`, `VERSIONING.md`, `SOURCE_AND_MASTERLIST_SPEC.md`).
- **Internal API Map:** See [API_INDEX.md](API_INDEX.md) and `api_index/*.md` for every box's live public symbols (verified automatically by Gate A14).
