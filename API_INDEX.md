# Blacksmith C4 — API Index

Welcome to the map of Blacksmith's public APIs. Every part of Blacksmith is organized into a small set of **boxes**, and each box owns one clear job. Before writing a new helper, memory allocator, lock, file reader, shader pass, or GPU resource manager, use this page to find the box that already owns that feature and build on top of it instead of creating a second copy.

---

## How Blacksmith Is Put Together

Think of Blacksmith as a stack of layers where calls only ever flow **downward**:

- **At the bottom** sit shared data definitions (`abi/`), macOS system calls (`bellows/`), and logging/telemetry (`nibbler/`).
- **In the middle** sit the Metal 4 GPU executors (`core/` + `window/`) and the three rendering engines built on top of them: **Smelter** (shaders), **Tongs** (descriptors), and **Anvil** (render passes), plus optional scene passes (**Casts**).
- **At the top** sits **Forge** (the stable doorway of function tables) and **Shopkeep** (the startup host that wires everything together and loads optional plugins).
- **Outside the repo** live **Patrons** (`<name>.patron` plugins such as Vulkan, DXVK, VKD3D-Proton, Overlay, and upscalers) and **BlacksmithApp** (the macOS desktop app). Blacksmith boots and renders fine with zero Patrons installed.

---

## How to Find the Right API

1. **Match your task to a box** in the table below (for example: need a file, thread, or audio stream? Go to **Bellows**. Need a Metal buffer or texture? Go to **Forge** → **Core**).
2. **Open that box's index page** under `api_index/<box>.md` and read the feature summary and code examples before looking at raw headers.
3. **Need a new capability?** Add it to the box that owns that domain and document the new symbols in that box's `api_index/<box>.md` in the same change.

> **Table rules (enforced automatically by `make audit` Gate A14):** Every 4-column symbol table in `api_index/*.md` lists at most 12 symbols per row (`Contract <= 200` chars, `Use instead of <= 160` chars), and every listed symbol is checked live against its header so the index cannot go stale.

---

## Boxes at a Glance

| Box | What it does | Index | Live paths |
| :--- | :--- | :--- | :--- |
| **Shopkeep** | Starts and stops every box in order, drives the macOS host window and run loop (`blacksmith.bsmith`), hosts Wine/FEX ingress, and inspects Windows `.exe` files, `patrons.conf`, and Shelves before launch. | [api_index/shopkeep.md](api_index/shopkeep.md) | `shopkeep/host/`, `shopkeep/ingress/`, `shopkeep/runner/` |
| **Forge** | Exposes the plugin services contract, Patron-safe lookup/env helpers, capability registry, and 11 direct doorways (incl. `forge.temper.v1`) so Patrons talk to Blacksmith without touching internal boxes. | [api_index/forge.md](api_index/forge.md) | `forge/contract/` (13 headers), `forge/include/`, `forge/src/` |
| **Smelter** | Compiles neutral shader modules and 22 built-in utility kernels straight into Apple Metal 4 AIR `.metallib` binaries—no SPIR-V and no shader text generation. | [api_index/smelter.md](api_index/smelter.md) | `smelter/` (`libbs_smelter.a`) |
| **Tongs** | Plans and packs Metal Tier-2 descriptor heaps and argument buffers, giving parallel recording threads their own lock-free slices of a shared GPU ring. | [api_index/tongs.md](api_index/tongs.md) | `tongs/` (`libbs_tongs.a`) |
| **Anvil** | Schedules render passes for Apple Silicon's tile-based GPU (TBDR): fuses matching passes, folds redundant clears, manages transient heaps, and orders MetalFX and Post-FX passes on the GPU timeline. | [api_index/anvil.md](api_index/anvil.md) | `anvil/` (`libbs_anvil.a`) |
| **Casts** | Optional scene passes that plug into Anvil's Cast contract. Currently ships the volumetric block-compressed shadow-texture sync Cast (`vol.bsmith`). | [api_index/casts.md](api_index/casts.md) | `casts/` (`libbs_casts.a`) |
| **Core & Window** | The only layer that talks directly to Metal 4 and macOS AppKit. Six Metal 4 lanes (`core_sync`, `core_resource`, `core_shader`, `core_command`, `core_polish`, `core_display`) plus Swift `window/` for windows, overlays, raw mouse, and gamepads. | [api_index/core_lanes.md](api_index/core_lanes.md) | `core/`, `window/` |
| **Nibbler** | Non-blocking fault logger, latency profiler, leak watchdog, HUD snapshot publisher, and crash-safe `.nibble` ZIP archive writer running on a background efficiency core. | [api_index/nibbler.md](api_index/nibbler.md) | `nibbler/` (2 headers, `libbs_nibbler.a`) |
| **Bellows** | Sole owner of macOS/Darwin OS calls: locks, zero-spin waitwords, hashing, tracked host memory, raw IOSurfaces, files/processes/compression, local `AF_UNIX`/`kqueue` IPC, and real-time CoreAudio output. | [api_index/bellows.md](api_index/bellows.md) | `bellows/` (9 C23 `.h` + 1 `.hpp`, `libbs_bellows.a`) |
| **abi** | Header-only pure-C23 shared types with zero functions and zero state: opaque GPU handles, hardware limits, Temper profiles, pixel/vertex format facts, wire structs, Guest RPC vtables, versioning, and shared Patron service vtables. | [api_index/abi.md](api_index/abi.md) | `abi/` (17 headers) |

---

## Companion & External Repositories

| Component | What it does | Live location |
| :--- | :--- | :--- |
| **Blacksmith SDK (`frumplethrall/Blacksmith.sdk`)** | Standalone C23/C++20 SDK packaging, `blacksmith-sdk.mk`, `bs-patron-pack`, `bs-patron-winegen`, Wine Patron bridge runtime, developer guides, and runnable examples built from `make sdk-payload`. | Out-of-tree `BlacksmithSDK/` git repo |
| **Patrons (11 repos — `frumplethrall/Blacksmith.<name>.patron`)** | Optional drop-in `.patron` (`MH_BUNDLE`) plugins built strictly against the Blacksmith SDK: `vk`, `dxvk`, `vkd3d`, `d3d8`, `display`, `gdi`, `overlay`, `spotify`, `dlss`, `fsr`, and `xess`. | Out-of-tree `patrons/<name>.patron/` git repos |
| **Shelves (`frumplethrall/Blacksmith.shelves`)** | Declarative runtime and storefront Shelf recipes (`shelf_mono`, `shelf_steam`) installed on demand into App Support. | Out-of-tree `shelves/` git repo |
| **Blacksmith App (`frumplethrall/Blacksmith`)** | Standalone macOS desktop app, Masterlist (`masterlist.json`), Wine 11.23 patch series + MIT FEX setup, and NotProton on-demand installer linking `@rpath/blacksmith.bsmith`. | Out-of-tree `BlacksmithApp/` git repo |
| **Wine & Khronos Frontends** | Windows PE DLL shims, Wine display/input drivers, and Khronos Vulkan ICD/bridge libraries (`blacksmith_vk_icd.bsmith`, `blacksmith_vk_khronos.bsmith`) bridging Wine guests into Shopkeep Ingress or `vk.patron`. | `wine/{vk_pe,vk_icd,drv,msync,include,src}/` |
