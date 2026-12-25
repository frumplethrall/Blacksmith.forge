# Blacksmith Forge (`frumplethrall/Blacksmith.forge`)

**Blacksmith Forge** is the standalone Apple Silicon **Metal 4** graphics engine, binary AIR shader compiler, tile-based render graph, and plugin runtime at the center of the Blacksmith ecosystem.

Forge is the contract-bearing foundation—completely guest-blind and self-contained, with zero dependency on Wine, FEX-Emu, Vulkan, Direct3D, Win32, desktop UI code, or external plugins. It initializes Metal 4, hosts native macOS windows and CoreAudio, compiles neutral shaders directly to binary Apple Metal 4 AIR, schedules TBDR frames, and executes MetalFX and Post-FX with zero plugins installed. Native macOS applications and static recompilations link Forge directly via `blacksmith.bsmith`, while everything layered above it—desktop shells, translators, overlays, and upscalers—stays modular and replaceable behind Forge's sealed C23 doorways.

- **Version:** `0.4.5.0` (`BS_ABI_GEN = 4`)
- **Platform:** Apple Silicon macOS (`arm64`, Metal 4.0 / 4.1)
- **Implementation Boundary:** Pure C23 runtime and contracts; manual-retain-count Objective-C sealed inside `core/`; Swift C-ABI window shell inside `window/`; C++20 binary compiler inside `smelter/`
- **License:** [PolyForm Shield License 1.0.0](LICENSE) (source-available)

---

## How It Works

Forge is organized as a strict one-way stack of single-owner modules ("boxes"). Calls flow strictly downward through sealed C23 contracts—no module accesses another's internals, and Metal/AppKit never cross outside `core/` and `window/`.

```mermaid
flowchart TD
    APP["Blacksmith Desktop App / Native App / Static Recomp\n(Links blacksmith.bsmith)"]
    PAT["Optional .patron Plugins (External Repos)\nGraphics APIs · Display/GDI · Overlays · Upscalers"]
    SK["Shopkeep (shopkeep/)\nHost Lifecycle · Wine/FEX Ingress · Pre-Launch Runner"]
    FG["Forge (forge/)\nPlugin Host · Capability Registry · Direct C23 Doorways"]
    SP["Rendering Spine & Casts\nSmelter (AIR Compiler) · Tongs (Descriptors) · Anvil (TBDR Graph) · vol.bsmith"]
    CW["Apple Framework Boundary\ncore/ (6 Metal 4 Lanes) · window/ (AppKit, Overlays, Input)"]
    FD["Pure-C23 Foundation\nabi/ (Shared Types) · bellows/ (OS, Memory, IPC, Audio) · nibbler/ (Telemetry)"]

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

### The Six Metal 4 Core Lanes

Only `core/` interfaces with Metal 4 and MetalFX, enforced as an acyclic dependency graph:

```mermaid
flowchart LR
    POL["core_polish\nMetalFX + Two-Lane Post-FX"]
    DSP["core_display\nCAMetalLayer + Flip Magazine"]
    CMD["core_command\nMetal 4 Encoders + GPU ICB"]
    SHD["core_shader\nAIR .metallib + Async PSO Pool"]
    RES["core_resource\nUnified GPU Memory, Heaps & RT"]
    SYN["core_sync\nShared Events + Slab Pools + Profiler"]

    POL --> CMD
    DSP --> CMD
    CMD --> SHD
    SHD --> RES
    RES --> SYN
```

### Core Subsystems

- **Smelter (`smelter/`):** Guest-blind compiler that lowers neutral shader modules and built-in utility kernels straight to binary Apple Metal 4 AIR (`.metallib`)—eliminating SPIRV-Cross and runtime MSL text generation.
- **Tongs (`tongs/`):** Metal Tier-2 Argument Buffer planner and unified memory descriptor heap manager supporting lock-free parallel recording streams and batched descriptor updates.
- **Anvil (`anvil/`):** Apple Silicon TBDR render graph and sole GPU timeline scheduler—fusing compatible render passes in tile memory, folding redundant clears, managing transient heaps, and ordering MetalFX and Post-FX passes.
- **Core Polish (`core/polish/`):** Sole MetalFX owner (Spatial, Temporal, Temporal-Denoised, and Frame Interpolation) alongside a configurable Two-Lane Post-FX pipeline (ACES/AgX tonemapping, CAS sharpening, 3D LUTs, Bloom, SMAA, Motion Blur, SDR-to-EDR).
- **Hardware Tempers (`forge.temper.v1`):** Probes live Apple Silicon capabilities, memory, and Metal 4 limits at boot, with deterministic downward profile overrides for cross-hardware testing.
- **Nibbler (`nibbler/`):** Lock-free fault logger, latency profiler, and watchdog drained on an efficiency core into crash-safe `.nibble` archives, with zero overhead when inactive.
- **Bellows (`bellows/`):** Sole owner of macOS/Darwin OS primitives—locks, waitwords, tracked host memory, IOSurfaces, atomic file I/O, local IPC, and real-time CoreAudio output.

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
| **`frumplethrall/Blacksmith.<name>.patron`** | 11 independent `.patron` plugins: vk, dxvk, vkd3d, d3d8, display, gdi, overlay, spotify, dlss, fsr, xess |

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

- **Developer & Patron SDK Guides:** Maintained in [frumplethrall/Blacksmith.sdk](https://github.com/frumplethrall/Blacksmith.sdk) covering Architecture, API Reference, Recomp, Wine Bridge, Overlay, Versioning, and Masterlist specs.
- **Internal API Map:** See [api_index/](api_index/) for every box's live public symbols, and the top-level workspace `API_INDEX.md` router (both verified automatically by Gate A14).
