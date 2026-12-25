# `nibbler/` — Lock-Free Logger, Latency Profiler, Watchdog & `.nibble` Archives

## What `nibbler/` Does

`nibbler/` is Blacksmith's **single telemetry, logging, and diagnostics engine** (`libbs_nibbler.a`). Instead of letting render or present threads write text files, format strings, or call macOS process-metric syscalls—all of which cause frame hitches—Nibbler separates **recording** from **formatting and disk I/O**:

- **On hot threads (render, present, shader compile):** Calling `bs_nibbler_fault`, `bs_nibbler_station_end`, or `bs_nibbler_add_counter` simply drops a fixed **64-byte binary record** (one cache line) into a lock-free **4,096-slot MPSC ring buffer**. Because no formatting happens on the caller's thread, all tag strings (`domain`, `reason`, `op`, `detail_tag`, `station`, `name`) must be static string literals (`.rodata`) or `__func__`.
- **On the background E-core thread (`QOS_CLASS_UTILITY`):** One efficiency-core thread drains the ring, formats detail strings, tracks up to 32 domains, 512 fault keys, 64 latency stations (with 64-bucket HDR-lite p50/p95/p99 histograms), and 128 named counters, runs 60-frame memory-leak/retire-stall/pipeline-thrash/CPU watchdogs, and writes a single crash-safe **`.nibble` ZIP archive**.
- **Lossless under fault storms:** If a bug fires a million faults per second and fills the 4,096-slot ring, fault records and lag alerts spill into a **128-slot lock-free atomic overflow coalescing table** so zero faults are lost. Non-lag station samples and counters drop gracefully (`station_drops`/`counter_drops`) instead of blocking the game.
- **Three live modes (zero cost when off):**
  - `BS_NIBBLER_OFF` (`0`): 0% overhead—no HUD, no E-core thread, taps exit after one atomic load.
  - `BS_NIBBLER_PROFILE` (`1`): Profiler HUD only (FPS, frame time, memory)—still no E-core logging thread.
  - `BS_NIBBLER_CAPTURE` (`2`): Lazily starts the E-core thread, opens the session `.nibble` archive, and enables full fault logging, station histograms, named counters, and 60-frame watchdogs (`Ctrl+Cmd+L` toggles capture in-app).

---

## 1. Write-Only Tap Contract & HUD Snapshot (`nibbler/contract/bs_nibbler_contract.h`)

Nibbler is built so that **a diagnostics failure can never crash or slow down Blacksmith**, and **Nibbler never calls upward into Core or Window**:

- **Shopkeep** is the only box that calls `bs_nibbler_create()` and `bs_nibbler_destroy()`.
- **Forge, Spine (`smelter/`, `tongs/`, `anvil/`), Casts (`casts/`), and Core (`core/`)** receive the sealed const `bs_nibbler_tap_contract_v1_t` table, which exposes write-only telemetry taps and the lock-free seqlock HUD snapshot (`publish_hud_snapshot` / `read_hud_snapshot`)—zero constructors or destructors.
- **External Patrons (`<name>.patron`)** obtain the host's `bs_nibbler_t *` via Forge (`bs_forge_lookup_nibbler_v1(svc)`) and call `bs_nibbler_fault`, `bs_nibbler_add_counter`, or the session `.nibble` archive helpers without ever constructing a Nibbler instance.

```c
/* Shopkeep / Core Display: publish or pull the latest Profiler HUD snapshot lock-free */
bs_hud_snapshot_t snap = {0};
if (tap->read_hud_snapshot(nib, &snap)) {
    /* snap.fps, snap.frame_ms, snap.gpu_ms, snap.graph_ms[] are tear-free */
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_NIBBLER_TAP_CONTRACT_ABI_V1` / `bs_nibbler_tap_contract_v1_t` / `bs_nibbler_get_tap_contract_v1` | `nibbler/contract/bs_nibbler_contract.h` | Const write-only tap and seqlock HUD snapshot pull vtable injected by Shopkeep into Forge, Spine, Casts, and Core (zero constructors/destructors). | Calling `bs_nibbler_create`/`destroy` outside Shopkeep, or pushing HUD updates directly into `core_display`. |

---

## 2. Faults, Station Dwell Timers, Named Counters & Watchdogs (`nibbler/contract/bs_nibbler.h`)

This is the everyday API used across Core, Spine, Shopkeep, and external Patrons:

- **Faults (`bs_nibbler_fault`, `bs_nibbler_fault_ex`, `bs_nibbler_fault_custom`):** Report errors, warnings, or info events with built-in E-core detail formatters (`BS_NIB_FMT_HEX`, `U32`, `I32`, `U16_PAIR`, `HI8_LO24`, `STR_U32`, or a custom callback)—no `snprintf` on the hot thread.
- **Station dwell timers (`bs_nibbler_station_begin`, `bs_nibbler_station_end`, `bs_nibbler_emit_station`):** Bracket any operation you want to profile. When mode is not `BS_NIBBLER_CAPTURE`, `bs_nibbler_station_begin` returns `0` immediately; in capture mode, Nibbler records p50/p95/p99 latency histograms and emits a lag warning if duration exceeds `default_thresh_us`.
- **Named counters (`bs_nibbler_add_counter`, `bs_nibbler_get_counter_stats`):** Track lock-free per-domain counts (for example cache hits, coalesced passes, or fallback triggers).
- **60-frame health watchdogs (`bs_nibbler_emit_frame`, `bs_nibbler_emit_teardown_leak`, `bs_nibbler_emit_recreate`):** Automatically detect 5 consecutive windows of monotonic memory/handle growth (leaks), stalled GPU retire queues, pass/asset thrashing, CPU spikes, and leftover handles at teardown.
- **Bit-packed contract matchers (`bs_nibble128_t`, `bs_nibble2b64_t`):** Compare 32 texture kinds (4 bits/slot) or 32 data types (2 bits/slot) in a few bitwise instructions—used by Core to verify bound textures match a shader's reflection manifest in O(1) time.

```c
/* External Patron: report a fault, time a slow station, and bump a counter */
bs_nibbler_t *nib = bs_forge_lookup_nibbler_v1(svc);

bs_nibbler_fault(nib, "patron.vk", BS_NIB_LEVEL_WARN, "oob_binding",
                 __func__, slot, gen, BS_NIB_FMT_U32, "bind", bind_idx);

uint64_t t0 = bs_nibbler_station_begin(nib);
compile_pipeline();
bs_nibbler_station_end(nib, "patron.vk", "pso_compile",
                       2000u /* warn if > 2 ms */, t0, slot, gen, __func__);

bs_nibbler_add_counter(nib, "patron.vk", "pso_cache_hits", 1ull);

/* O(1) 32-slot texture-kind contract check */
bs_nibble128_t req, bound;
bs_nibble128_reset(&req);
bs_nibble128_reset(&bound);
bs_nibble128_set(&req, 3u, 2u);
bs_nibble128_set(&bound, 3u, 2u);
uint32_t bad_mask = bs_nibble128_mismatch_mask(&bound, &req); /* 0 = clean */
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_nibbler_level_t` / `BS_NIB_LEVEL_ERROR` / `BS_NIB_LEVEL_WARN` / `BS_NIB_LEVEL_INFO` | `nibbler/contract/bs_nibbler.h` | Canonical Nibbler severity levels carried in lock-free 64-byte MPSC fault records (`ERROR`/`WARN`/`INFO`). | Synchronous `stderr` logging, custom severity enums, or non-Nibbler print macros. |
| `BS_NIBBLE128_MAX_SLOTS` / `bs_nibble128_t` / `bs_nibble128_reset` / `bs_nibble128_set` / `bs_nibble128_get` / `bs_nibble128_mismatch_mask` / `bs_nibble128_unbound_mask` / `bs_nibble2b64_t` / `bs_nibble2b64_reset` / `bs_nibble2b64_set` / `bs_nibble2b64_get` / `bs_nibble2b64_mismatch_mask` | `nibbler/contract/bs_nibbler.h` | Pure bit-packed 32-slot x 4-bit texture-kind and 32-slot x 2-bit data-type contract matchers for O(1) manifest validation. | Per-slot loops checking texture kinds/dtypes or separate binding-mismatch bitset helpers. |
| `BS_NIBBLER_MAX_BUCKETS` / `BS_NIBBLER_LEAK_METRICS` / `BS_NIBBLER_LEAK_WINDOW_DEFAULT_MS` / `BS_NIBBLER_LEAK_WINDOW_NO_FLOOR` / `BS_NIBBLER_OFF` / `BS_NIBBLER_PROFILE` / `BS_NIBBLER_CAPTURE` / `BS_NIB_SUMMARY_TOGGLE_OFF` / `BS_NIB_SUMMARY_TEARDOWN` / `BS_NIB_SUMMARY_MANUAL` / `BS_NIB_METRIC_HOST_MB` / `BS_NIB_FMT_HEX` | `nibbler/contract/bs_nibbler.h` | Observability mode enums (`OFF`/`PROFILE`/`CAPTURE`), summary reasons, leak-metric IDs, and built-in `BS_NIB_FMT_*` detail codecs. | Defining custom per-box mode flags, metric ID enums, or external `*_nib_fmt_detail` formatters. |
| `bs_nibbler_t` / `bs_nibbler_create_desc_t` / `bs_nibbler_event_t` / `bs_nibbler_event_cb_t` / `bs_nibbler_detail_fmt_cb_t` / `bs_nibbler_create` / `bs_nibbler_destroy` / `bs_nibbler_set_gpu_label` / `bs_nibbler_set_mode` / `bs_nibbler_get_mode` / `bs_nibbler_flush` / `bs_nibbler_now_ns` | `nibbler/contract/bs_nibbler.h` | Opaque Nibbler engine lifecycle (Shopkeep-owned), 3-mode runtime control, flush barrier, and monotonic clock helper (`bs_nibbler_now_ns` internal only). | Constructing `bs_nibbler_t` inside Patrons/Spine/Core, or polling for E-core log drain completion. |
| `bs_nibbler_frame_sample_t` / `bs_nibbler_fault` / `bs_nibbler_fault_ex` / `bs_nibbler_fault_custom` / `bs_nibbler_station_begin` / `bs_nibbler_station_end` / `bs_nibbler_emit_station` / `bs_nibbler_wants_frame_sample` / `bs_nibbler_emit_frame` / `bs_nibbler_emit_teardown_leak` / `bs_nibbler_emit_recreate` / `bs_nibbler_request_summary` | `nibbler/contract/bs_nibbler.h` | Lock-free MPSC ring write-only taps for faults, station dwell timers, 60-frame health watchdogs, teardown leaks, and resource recreations. | Parallel `*_nibbler.*` wrappers, registration tables, or logging/file I/O on hot render threads. |
| `bs_nibbler_counter_stats_t` / `bs_nibbler_add_counter` / `bs_nibbler_get_counter_stats` | `nibbler/contract/bs_nibbler.h` | Lock-free named counter accumulator (0 overhead when OFF; static .rodata domain/name) and read-only session/total counter snapshot. | Ad-hoc per-box diagnostic counters, hot-thread logging, or parallel telemetry accumulators. |
| `bs_nibbler_stats_t` / `bs_nibbler_station_stats_t` / `bs_nibbler_proc_metrics_t` / `bs_nibbler_publish_hud_snapshot` / `bs_nibbler_read_hud_snapshot` / `bs_nibbler_get_stats` / `bs_nibbler_get_station_stats` / `bs_nibbler_sample_proc_metrics` | `nibbler/contract/bs_nibbler.h` | Lock-free seqlock HUD snapshot publish/pull (`abi/bs_abi_hud_snapshot.h`), per-domain/station stats (incl. p50/p95/p99 & ring drops), and Bellows proc metrics. | Calling Core/Window from Nibbler, locking HUD reads, or calling `proc_pid_rusage`/`task_info` directly. |

---

## 3. Crash-Safe `.nibble` PKZIP 2.0 Archives (`nibbler/contract/bs_nibbler.h`)

Instead of scattering dozens of loose `.log`, `.json`, `.png`, and GPU profile files across a user's folder, Nibbler bundles every capture session into one standard PKZIP 2.0 archive ending in **`.nibble`** (which macOS and `/usr/bin/unzip` can also open directly):

- **Crash-safe updates:** Every `bs_nibbler_archive_commit()` rewrites the Central Directory and End-of-Central-Directory (EOCD) cleanly, overwrites tail entries in place, and compacts non-tail replacements with zero orphaned bytes—so even if a game crashes mid-session, the `.nibble` file stays valid up to the last commit.
- **Smart compression:** Compresses text/JSON with Bellows' raw RFC 1951 DEFLATE (`bs_os_deflate_raw`), automatically falls back to `STORE` for tiny (`< 64 B`) or already-compressed files like PNGs, and checks every extracted entry with ARM64 hardware IEEE CRC-32.
- **Session-bound helpers for Patrons:** External Patrons (like `vk.patron`'s `Ctrl+Cmd+K` frame capture) call `bs_nibbler_archive_write_session_entry()` or `bs_nibbler_archive_ingest_session_dir()` to tuck captured frames straight into the active session's `.nibble` file under a prefix like `frames/live_001/`.

```c
/* Write and commit a standalone .nibble archive */
bs_nibbler_archive_t *w = bs_nibbler_archive_open(mem, "/tmp/session.nibble");
if (w) {
    const char *meta = "{\"app\":\"demo\"}\n";
    (void)bs_nibbler_archive_add_bytes(w, "manifest.json", meta, 15u);
    (void)bs_nibbler_archive_commit(w);
    bs_nibbler_archive_close(w);
}

/* Read and CRC-32 verify an entry back out */
bs_nibbler_archive_t *r = bs_nibbler_archive_read_open(mem, "/tmp/session.nibble");
if (r) {
    void  *data = nullptr;
    size_t len  = 0u;
    if (bs_nibbler_archive_extract(r, "manifest.json", mem, &data, &len) == 0) {
        /* data is guaranteed null-terminated at data[len] */
        bs_mem_host_free(mem, data);
    }
    bs_nibbler_archive_read_close(r);
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_nibbler_archive_t` / `bs_nibbler_archive_entry_t` / `bs_nibbler_archive_open` / `bs_nibbler_archive_add_bytes` / `bs_nibbler_archive_add_file` / `bs_nibbler_archive_ingest_dir` / `bs_nibbler_archive_commit` / `bs_nibbler_archive_close` | `nibbler/contract/bs_nibbler.h` | Crash-safe PKZIP 2.0 `.nibble` archive writer (DEFLATE + STORE fallback, hardware IEEE CRC-32, recursive dir ingest, EOCD rewrite on commit). | Dumping loose capture folders in Finder, shelling out to `zip`, or rolling custom archive codecs. |
| `bs_nibbler_archive_read_open` / `bs_nibbler_archive_entry_count` / `bs_nibbler_archive_entry_info` / `bs_nibbler_archive_extract` / `bs_nibbler_archive_read_close` / `bs_nibbler_archive_write_session_entry` / `bs_nibbler_archive_ingest_session_dir` / `bs_nibbler_archive_get_session_path` | `nibbler/contract/bs_nibbler.h` | `.nibble` ZIP reader/extractor with CRC-32 verification and thread-safe session-bound archive writers exported via `blacksmith.bsmith`. | Shelling out to `unzip` in tests or writing Patron capture files outside Nibbler's active `.nibble` archive. |
