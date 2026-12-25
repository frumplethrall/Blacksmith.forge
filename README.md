# Blacksmith Forge (`frumplethrall/Blacksmith.forge`)

[![Latest Release](https://img.shields.io/github/v/release/frumplethrall/Blacksmith.forge?display_name=tag&label=Release)](https://github.com/frumplethrall/Blacksmith.forge/releases/latest)

**Blacksmith Forge** is the standalone Apple Silicon **Metal 4** graphics engine, binary AIR shader compiler, tile-based render graph, and plugin runtime at the center of the Blacksmith ecosystem.

Forge is the contract-bearing foundation—completely guest-blind and self-contained, with zero dependency on Wine, FEX-Emu, Vulkan, Direct3D, Win32, desktop UI code, or external plugins. It initializes Metal 4, hosts native macOS windows and CoreAudio, compiles neutral shaders directly to binary Apple Metal 4 AIR, schedules TBDR frames, and executes MetalFX and Post-FX with zero plugins installed. Native macOS applications and static recompilations link Forge directly via `blacksmith.bsmith`, while everything layered above it—desktop shells, translators, overlays, and upscalers—stays modular and replaceable behind Forge's sealed C23 doorways.

- **Platform:** Apple Silicon macOS (Metal 4)
- **License:** [PolyForm Strict License 1.0.0](LICENSE) (source-available, noncommercial)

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
- **Hardware Tempers:** Probes live Apple Silicon capabilities, memory, and Metal 4 limits at boot, with deterministic downward profile overrides for cross-hardware testing.
- **Nibbler (`nibbler/`):** Lock-free fault logger, latency profiler, and watchdog drained on an efficiency core into crash-safe `.nibble` archives, with zero overhead when inactive.
- **Bellows (`bellows/`):** Sole owner of macOS/Darwin OS primitives—locks, waitwords, tracked host memory, IOSurfaces, atomic file I/O, local IPC, and real-time CoreAudio output.

---

## Ecosystem Architecture

Forge sits at the root of a one-way build graph across the `frumplethrall` repositories:

```mermaid
flowchart LR
    F["Blacksmith.forge\n(This Repo: Engine & Runtime)"]
    S["Blacksmith.sdk\n(SDK, Tools, Docs, Examples)"]
    P["Blacksmith.<name>.patron\n(Optional Drop-In Plugins)"]
    SH["Blacksmith.shelves\n(Runtime & Storefront Recipes)"]
    V["Blacksmith.vineyard\n(Optional Wine Patches & Driver)"]
    A["Blacksmith\n(Desktop App & Masterlist)"]

    F -->|"sdk-payload"| S
    S -->|"build dep"| P
    S -->|"build dep"| V
    S -->|"build dep"| A
    F -. "Runtime + Casts" .-> A
    SH -. "Shelf Recipes" .-> A
    V -. "On-Demand Wine Setup" .-> A
    P -. "Patron Bundles" .-> A
```

| Repository | Role |
| :--- | :--- |
| **[frumplethrall/Blacksmith.forge](https://github.com/frumplethrall/Blacksmith.forge)** | This repository — Metal 4 engine, pre-compiled runtime, Casts, and Forge SDK payload |
| **[frumplethrall/Blacksmith.sdk](https://github.com/frumplethrall/Blacksmith.sdk)** | Standalone C23/C++20 SDK, build tools, examples, and developer guides |
| **[frumplethrall/Blacksmith](https://github.com/frumplethrall/Blacksmith)** | Native macOS desktop control plane (`Blacksmith.app`) and canonical `masterlist.json` |
| **[frumplethrall/Blacksmith.shelves](https://github.com/frumplethrall/Blacksmith.shelves)** | Declarative runtime and storefront Shelf recipes |
| **[frumplethrall/Blacksmith.vineyard](https://github.com/frumplethrall/Blacksmith.vineyard)** | Optional on-demand Wine 11.23 patch series, `wineblacksmith` driver, `darwin_msync`, and `lsteamclient` scripts (`LGPL-2.1-or-later`) |
| **`frumplethrall/Blacksmith.<name>.patron`** | Independent drop-in `.patron` plugins (graphics APIs, display/GDI, overlays, upscalers) |

---

## Building, Auditing & Verification

Requires Apple Silicon macOS with Xcode Command Line Tools (`clang`, `swiftc`, Metal 4 SDK). Building optional Wine PE bridges additionally requires `mstorsjo/llvm-mingw`.

```sh
make all                    # Build libraries, blacksmith.bsmith host runtime, Casts, and Wine bridges
make runtime sdk-payload    # Stage pre-compiled runtime distribution and Core SDK payload
make audit                  # Run all architectural, encapsulation, ABI, and hygiene audit gates
MTL_DEBUG_LAYER=1 make test # Run standalone 0-Patron GPU and unit test suites
make release                # Stage signed release artifacts and SHA-256 blacksmith-source.json
```

Every GitHub Release publishes a SHA-256-verified [`blacksmith-source.json`](blacksmith-source.json) alongside the pre-compiled runtime archive, Casts, and Forge SDK payload.

---

## Documentation & Licensing

- **Developer Guides:** Architecture, API Reference, Native Recomp, Wine Bridge, Overlay, Versioning, and Masterlist specifications live in [frumplethrall/Blacksmith.sdk](https://github.com/frumplethrall/Blacksmith.sdk).
- **Internal API Map:** Box-level symbol tables live in [api_index/](api_index/).
- **Blacksmith Forge (`Blacksmith.forge` / `blacksmith.bsmith`):** [PolyForm Strict License 1.0.0](LICENSE) (`PolyForm-Strict-1.0.0`, source-available) across 100% of this repository. Open to inspect, build, and run for personal and noncommercial use; redistribution, competing apps, and commercial use require written permission from the author. Upstream pull requests to `Blacksmith.forge` are welcome; studios or commercial projects interested in shipping with Forge may contact `frumplethrall` directly.
- **External Wine Support (`Blacksmith.vineyard`):** Upstream Wine, Blacksmith's Wine 11.23 patch series, the `wineblacksmith` Wine driver, `darwin_msync`, and `lsteamclient` scripts (`LGPL-2.1-or-later`) live in the separate [frumplethrall/Blacksmith.vineyard](https://github.com/frumplethrall/Blacksmith.vineyard) repository and are downloaded on demand at Wine-install time—zero LGPL or GPL code lives inside `Blacksmith.forge` (see [NOTICE](NOTICE)).
