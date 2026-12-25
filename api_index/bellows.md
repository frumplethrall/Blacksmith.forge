# `bellows/` — macOS System Calls, Host Memory, IPC & Audio

## What `bellows/` Does

`bellows/` is the **only box in Blacksmith allowed to talk directly to macOS (Darwin/POSIX)**. Whenever any other box—or an external `.patron` plugin—needs a lock, a thread, a clock, a file, a hash, a chunk of CPU RAM, a child process, a local socket, an `IOSurface`, or real-time audio output, it goes through Bellows instead of calling raw `malloc`, `fopen`, `pthread_mutex_lock`, `dlopen`, or `AudioUnit` directly.

Keeping every OS call inside one pure-C23 box (`libbs_bellows.a`, zero Metal, zero Objective-C) pays off in three practical ways:
1. **No surprise macOS pitfalls:** Locks automatically use Apple's priority-donating `os_unfair_lock`, waits use kernel futexes with zero busy-spinning, and file writes use crash-safe temp-file + `fsync` + atomic rename.
2. **One place to track memory and leaks:** Every host allocation and copy flows through `bs_mem_host_*`, so live and peak CPU memory numbers stay accurate across the entire process.
3. **Clean builds for every box:** Because Bellows headers never pull in `<pthread.h>`, `<stdio.h>`, `<sys/socket.h>`, or `<AudioToolbox/AudioToolbox.h>`, callers stay portable C23 with clean compiler fences (`make audit` Gate A27 `F-OS`).

---

## 1. Locks & Zero-Spin Thread Waits (`bellows/contract/bs_bellows_lock.h`, `bellows/contract/bs_bellows_futex.h`)

Blacksmith separates **owning a critical section** from **waiting for a condition**:

- **`bs_lock_t`** is a tiny 4-byte non-recursive mutex backed by XNU's `os_unfair_lock`. Because it is zero-initialized (`BS_LOCK_INIT` or `calloc`), you never have to call an init or destroy function. If a low-priority thread holds a `bs_lock_t` that a high-priority render thread needs, macOS automatically boosts the holder's priority (kernel turnstile priority donation) to prevent hitches.
- **`bs_rwlock_t`** is an opaque reader-writer lock for tables that are read often and updated rarely.
- **`bs_waitword_t`** is an 8-byte zero-initialized EventCount futex backed by `os_sync_wait_on_address`. You pass it a predicate callback; if the predicate is already true, it returns immediately with zero syscalls. Otherwise it sleeps straight in the kernel with **zero spinning**. Waking a `bs_waitword_t` when nobody is waiting costs ~0.7 ns and makes zero syscalls.

> **Rule of thumb:** Never build a mutex out of `bs_waitword_t` (it has no priority donation), and never re-lock a `bs_lock_t` on a thread that already holds it.

```c
typedef struct work_queue {
    bs_lock_t     lock;
    bs_waitword_t ww;
    int           ready;
} work_queue_t;

static int is_ready(void *ctx) {
    work_queue_t *q = (work_queue_t *)ctx;
    bs_lock_lock(&q->lock);
    int ok = q->ready;
    bs_lock_unlock(&q->lock);
    return ok;
}

/* Producer thread */
bs_lock_lock(&q->lock);
q->ready = 1;
bs_lock_unlock(&q->lock);
bs_waitword_wake_one(&q->ww); /* ~0.7 ns no-op if nobody is sleeping */

/* Consumer thread (blocks cleanly with zero spin until is_ready returns non-zero) */
int rc = bs_waitword_wait(&q->ww, is_ready, q, BS_FUTEX_INFINITE);
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_lock_t` / `BS_LOCK_INIT` / `bs_lock_lock` / `bs_lock_trylock` / `bs_lock_unlock` / `bs_rwlock_t` / `bs_rwlock_create` / `bs_rwlock_destroy` / `bs_rwlock_rdlock` / `bs_rwlock_wrlock` / `bs_rwlock_unlock` | `bellows/contract/bs_bellows_lock.h` | 4-byte zero-init `os_unfair_lock` mutex (`bs_lock_t`) and opaque Bellows-allocated reader-writer lock (`bs_rwlock_t`). | `pthread_mutex_t`, `pthread_rwlock_t`, `std::mutex`, raw `<os/lock.h>`, `OSAllocatedUnfairLock`, or spinlocks. |
| `bs_waitword_t` / `BS_WAITWORD_INIT` / `BS_FUTEX_INFINITE` / `BS_FUTEX_OK` / `BS_FUTEX_TIMEOUT` / `BS_FUTEX_INVALID` / `bs_wait_pred_fn` / `bs_waitword_wait` / `bs_waitword_wake_one` / `bs_waitword_wake_all` | `bellows/contract/bs_bellows_futex.h` | 8-byte zero-initializable EventCount futex backed by `os_sync_wait_on_address` for Mesa-style predicate waits with zero spinning and lock-free wake short-circuit. | `pthread_cond_t`, `usleep()`/`nanosleep()` polling loops, or spin-waits. |

---

## 2. Hashing & Cryptographic Digests (`bellows/contract/bs_bellows_hash.h`)

Instead of scattering inline FNV-1a loops, CRC tables, or `<CommonCrypto/CommonDigest.h>` calls across the codebase, Bellows owns one shared set of hashing tools:

- **Streaming FNV-1a (`bs_hash_fnv32_bytes`, `bs_hash_fnv64_*`, `bs_hash128_*`):** Deterministic across runs and safe for cache keys; start with `BS_HASH_FNV32_SEED` or `BS_HASH_FNV64_SEED` and chain chunks together.
- **Fast in-memory hashes (`bs_hash_mix64`, `bs_hash_combine64`, `bs_hash_fast64`):** SplitMix64 mixing and ARM64 hardware-accelerated `fast64` for in-memory hash tables (do not persist `fast64` to disk).
- **Hardware IEEE CRC-32 (`bs_hash_crc32_bytes`):** Uses ARM64 CRC instructions (`0xEDB88320`)—powers Nibbler's `.nibble` ZIP archives.
- **SHA-256 (`bs_hash_sha256`, `bs_hash_sha256_u64`):** Chunk-safe even for buffers larger than 4 GiB—powers shader deduplication and Shelf package verification.

```c
/* Streaming 64-bit FNV-1a cache key */
uint64_t key = bs_hash_fnv64_u64(BS_HASH_FNV64_SEED, width);
key = bs_hash_fnv64_u64(key, height);

/* Hardware-accelerated IEEE CRC-32 */
uint32_t crc = bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, payload, payload_len);

/* Cryptographic SHA-256 digest */
uint8_t sha[BS_HASH_SHA256_LEN];
bs_hash_sha256(payload, payload_len, sha);
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `BS_HASH_FNV32_SEED` / `BS_HASH_FNV64_SEED` / `BS_HASH_CRC32_SEED` / `BS_HASH_SHA256_LEN` / `bs_hash_fnv32_bytes` / `bs_hash_fnv64_bytes` / `bs_hash_fnv64_u64` / `bs_hash_fnv64_u32s` / `bs_hash_fnv64_cstr` / `bs_hash128_u64` / `bs_hash128_bytes` | `bellows/contract/bs_bellows_hash.h` | Single-source-of-truth streaming 32-bit, 64-bit, and dual-lane 128-bit FNV-1a hash primitives with canonical seed constants. | Inline FNV-1a loops or hardcoded FNV primes/offsets across boxes. |
| `bs_hash_mix64` / `bs_hash_combine64` / `bs_hash_fast64` / `bs_hash_crc32_bytes` / `bs_sha256_ctx_t` / `bs_hash_sha256_init` / `bs_hash_sha256_update` / `bs_hash_sha256_final` / `bs_hash_sha256` / `bs_hash_sha256_u64` | `bellows/contract/bs_bellows_hash.h` | SplitMix64 mixer, ARM64 hardware `fast64` and IEEE CRC-32, and one-shot or streaming chunk-safe CommonCrypto SHA-256 + 64-bit fold. | Direct `<CommonCrypto/CommonDigest.h>`, custom CRC32 tables, whole-file SHA-256 buffers, or ad-hoc bit mixers. |

---

## 3. Host Memory, Scratch Pool & C++20 Containers (`bellows/contract/bs_bellows_mem_*.h*`)

All **CPU (host)** memory in Blacksmith belongs to Bellows (GPU memory belongs to Core's `core_resource`):

- **Tracked heap & VM memory (`bs_bellows_mem_ops.h`):** Replaces `malloc`, `calloc`, `realloc`, `free`, `mmap`, `memcpy`, `memset`, `memcmp`, and `memchr`. Passing an optional `bs_mem_t *` context records live bytes, peak bytes, allocation counts, and copied bytes (`bs_mem_host_get_stats`); passing `NULL` is always safe when you do not need per-instance accounting. `bs_mem_copy` requires the destination capacity (`dst_cap`) so out-of-bounds copies are rejected before writing. `bs_mem_host_vm_alloc` allocates 16 KiB Apple Silicon page-aligned virtual memory (used for zero-copy UMA GPU pools).
- **Per-thread scratch bump pool (`bs_bellows_mem_scratch.h`):** Gives each calling thread its own 2 MiB bump buffer (up to 512 KiB per allocation) via a per-instance `pthread_key_t` with zero global variables. Great for short-lived temporary structs or descriptors that would otherwise churn the heap—when a thread's 2 MiB buffer fills up, it wraps cleanly to the start, and exiting threads recycle their buffer back to the pool.
- **Grandfathered C++20 containers (`bs_bellows_mem_cpp.hpp`):** Drop-in replacements (`bs_mem::Vec`, `Unique`, `Shared`, `StrView`, `create`/`destroy`) that route 100% of allocations through `bs_bellows_mem_ops.h` with zero C++ STL heap calls. Kept strictly for Smelter and `vk.patron`'s SPIR-V kit until their C23 rewrite—do not add new C++ code.

```c
bs_mem_t *mem = bs_mem_host_ctx_create();
uint8_t *buf = (uint8_t *)bs_mem_host_calloc(mem, 1u, 4096u);
if (buf && bs_mem_copy(mem, buf, 4096u, src, src_len) == BS_CORE_OK) {
    bs_mem_host_stats_t st = {0};
    bs_mem_host_get_stats(mem, &st); /* st.host_bytes_live >= 4096 */
}
bs_mem_host_free(mem, buf);
bs_mem_host_ctx_destroy(mem);
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_mem_t` / `bs_mem_host_stats_t` / `bs_mem_host_ctx_create` / `bs_mem_host_ctx_destroy` / `bs_mem_host_get_stats` | `bellows/contract/bs_bellows_mem_ops.h` | Opaque Bellows host memory counter context lifecycle and live/peak/copy byte telemetry snapshot. | Legacy `bs_mem_create_host_only`/`bs_mem_destroy_host_only` or core-side host byte counters. |
| `bs_mem_host_alloc` / `bs_mem_host_calloc` / `bs_mem_host_realloc` / `bs_mem_host_free` / `bs_mem_host_vm_alloc` / `bs_mem_host_vm_free` / `bs_mem_copy` / `bs_mem_zero` / `bs_mem_fill` / `bs_mem_cmp` / `bs_mem_find` | `bellows/contract/bs_bellows_mem_ops.h` | Sole owner of aligned host/PE heap & 16 KiB page-VM allocations (`malloc`/`VirtualAlloc`/`mmap` with byte counters) and bounds-checked byte ops. | Raw `malloc`/`calloc`/`realloc`/`free`, `VirtualAlloc`/`VirtualFree`, `memcpy`/`memmove`/`memset`/`memcmp`/`memchr`. |
| `bs_scratch_pool_t` / `bs_scratch_pool_create` / `bs_scratch_pool_destroy` / `bs_scratch_pool_alloc` | `bellows/contract/bs_bellows_mem_scratch.h` | Opaque per-instance, per-thread host scratch bump pool backed by `pthread_key_t` and refcounted thread buffers with zero mutable globals. | Static thread-local scratch arrays, direct `pthread_key_t`, or unpooled temporary heap allocations. |
| `copy_obj` / `zero_obj` / `fill_n` / `swap_val` / `StrView` / `create` / `destroy` / `Unique` / `Shared` / `Vec` | `bellows/contract/bs_bellows_mem_cpp.hpp` | Grandfathered C++20 memory/container templates routed 100% through `bs_bellows_mem_ops.h` (solely for Smelter / `kit_spirv` until their C23 rewrite; no new C++). | C++ STL `<vector>`/`<string>`/`<memory>`/`<map>` or global `operator new`/`delete`. |

---

## 4. Raw Darwin IOSurface & Mach Port IPC (`bellows/contract/bs_bellows_iosurface.h`)

An `IOSurface` is macOS's kernel-backed shared pixel buffer—it lets CoreAnimation, Metal, and even separate processes (like companion overlay apps) share the exact same GPU/CPU image with zero copies. Because `IOSurface` is a Darwin/IOKit object rather than a Metal object, Bellows owns creating, locking, color-space tagging (sRGB for `RGBA8`/`BGRA8`, Extended Dynamic Range for `RGBA16F`), and exporting/importing Mach ports. Core's `core_resource` wraps a `bs_mem_iosurface_t *` into a `MTLTexture` whenever Metal needs to draw to it.

```c
bs_mem_iosurface_t *surf = bs_mem_iosurface_create(mem, 1280u, 720u, BS_IOSURF_FMT_BGRA8);
if (surf) {
    uint32_t pitch = 0u;
    void *pixels = bs_mem_iosurface_lock(surf, 0u /* write */, &pitch);
    if (pixels) {
        bs_mem_zero(mem, pixels, (uint64_t)pitch * 720u);
        bs_mem_iosurface_unlock(surf, 0u);
    }
    bs_mem_iosurface_destroy(surf);
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_mem_iosurface_t` / `bs_mem_iosurface_create` / `bs_mem_iosurface_create_for_temper` / `bs_mem_iosurface_from_mach_port` / `bs_mem_iosurface_create_mach_port` / `bs_mem_iosurface_release_mach_port` / `bs_mem_iosurface_lock` / `bs_mem_iosurface_unlock` / `bs_mem_iosurface_ref` / `bs_mem_iosurface_get_info` / `bs_mem_iosurface_destroy` | `bellows/contract/bs_bellows_iosurface.h` | Opaque Darwin IOSurface lifecycle with live hardware max/alignment, optional Temper clamp, sRGB/EDR color-space tagging, CPU lock, and Mach-port IPC. | Direct `<IOSurface/IOSurface.h>`, hardcoded 16K/64B IOSurface bounds, or ad-hoc `mach_port_deallocate` calls. |
| `BS_IOSURF_FMT_RGBA8` / `BS_IOSURF_FMT_BGRA8` / `BS_IOSURF_FMT_RGBA16F` | `bellows/contract/bs_bellows_iosurface.h` | Named pixel-format tags for `bs_mem_iosurface_create` (sRGB RGBA8/BGRA8 and EDR RGBA16F). | Hardcoding magic FourCC or Metal format integers when creating IOSurfaces. |

---

## 5. Darwin/macOS OS Primitives (`bellows/contract/bs_bellows_os.h`)

This header is Blacksmith's complete macOS system library. Every handle (`bs_os_file_t`, `bs_os_thread_t`, `bs_os_dl_t`, `bs_os_proc_t`) is opaque so POSIX and Mach structs never leak into callers:

- **Clocks & System Info:** Monotonic nanosecond/millisecond uptime (`CLOCK_UPTIME_RAW`), Mach tick scale, local timestamps, process CPU/RAM metrics (`proc_pid_rusage`—matching Activity Monitor's physical footprint), Apple Silicon P-core/E-core CPU topology, CPU brand, macOS version, RAM size, and environment get/set/unset.
- **Threads & QoS:** Spawn/join opaque threads and set macOS Quality-of-Service classes (`BS_OS_QOS_USER_INTERACTIVE` down to `BS_OS_QOS_BACKGROUND`, e.g., Nibbler pins its drain thread to `BS_OS_QOS_UTILITY` so it stays on efficiency cores).
- **Files, Directories & Atomic Writes:** Stat, `mkdir -p`, symlink-safe recursive removal (`bs_os_remove_tree`), sorted directory scans (`bs_os_dir_scan`), whole-file reads, buffered file I/O (passing `NULL` to `bs_os_file_write`/`puts`/`printf` writes to `stderr`), shared-file `mmap`, and crash-safe `bs_os_write_file_atomic` (`O_EXCL` temp file + `fsync` + atomic rename).
- **Child Processes (`bs_os_proc_*`, `bs_os_run_capture`):** Spawns child processes with `posix_spawn` (custom `argv`/`envp`/`cwd`/log file, optional new process group) and waits with macOS `kqueue` (`EVFILT_PROC` + single-watcher foreground `EVFILT_SIGNAL`)—no polling loops and no global mutable state.
- **Dynamic Libraries & Raw Compression:** Opaque `dlopen`/`dlsym`/`dlclose` (`bs_os_dl_*`) for loading `.patron`/`.bsmith` bundles, plus isolated RFC 1951 raw DEFLATE/INFLATE (`bs_os_deflate_raw`/`bs_os_inflate_raw`) backed by `/usr/lib/libz.1.dylib` in its own selective-archive TU so binaries that do not compress files never link `libz`.

```c
/* Crash-safe config write + dynamic bundle load */
const char *cfg = "vk\noverlay\n";
(void)bs_os_write_file_atomic("/tmp/patrons.conf", cfg, 11u);

bs_os_dl_t *dl = bs_os_dl_open("~/Library/Application Support/Blacksmith/Patrons/vk.patron/Contents/MacOS/vk");
if (dl) {
    void *entry = bs_os_dl_sym(dl, "bs_forge_plugin_get_abi_v1");
    (void)entry;
    bs_os_dl_close(dl);
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_os_file_t` / `bs_os_thread_t` / `bs_os_dl_t` / `bs_os_thread_fn_t` / `bs_os_qos_t` / `bs_os_file_mode_t` / `bs_os_stat_t` / `bs_os_proc_metrics_t` / `bs_os_uptime_ns` / `bs_os_uptime_ms` / `bs_os_mach_ns_per_tick` / `bs_os_pid` | `bellows/contract/bs_bellows_os.h` | Opaque OS handle types, QoS/file-mode/stat/proc-metrics contracts, monotonic `CLOCK_UPTIME_RAW` clocks, Mach timebase conversion, and process ID query. | Direct `clock_gettime_nsec_np`, `mach_timebase_info`, `getpid()`, or leaking `FILE*`/`pthread_t`/`struct stat` across headers. |
| `bs_os_format_local_time` / `bs_os_sample_proc_metrics` / `bs_os_getenv` / `bs_os_is_main_thread` / `bs_os_cpu_topology` / `bs_os_logical_cpu_count` / `bs_os_cpu_brand` / `bs_os_product_version` / `bs_os_thread_spawn` / `bs_os_thread_join` / `bs_os_thread_set_qos` / `bs_os_thread_yield` | `bellows/contract/bs_bellows_os.h` | Local time format, single-owner `proc_pid_rusage`, env, Thread-0, Apple Silicon CPU/macOS version sysctl, and opaque thread spawn/join/QoS/yield. | Direct `localtime_r`/`strftime`, `proc_pid_rusage`, `getenv`, `pthread_*`, `sched_yield`, or `sysctlbyname` calls. |
| `bs_os_stat` / `bs_os_unlink` / `bs_os_rename` / `bs_os_read_prefix` / `bs_os_write_file_atomic` / `bs_os_file_open` / `bs_os_file_write` / `bs_os_file_puts` / `bs_os_file_printf` / `bs_os_stdout_printf` / `bs_os_file_flush` / `bs_os_file_close` | `bellows/contract/bs_bellows_os.h` | Filesystem stat/unlink/rename, prefix read, atomic write, opaque file/stderr I/O (`NULL` -> `stderr`), and `stdout` printf. | Direct `stat`/`unlink`/`rename`, `printf`, or `fopen`/`fread`/`fwrite`/`fputs`/`fflush`/`fclose` outside Bellows. |
| `BS_OS_QOS_USER_INTERACTIVE` / `bs_os_dir_cb_t` / `bs_os_getcwd` / `bs_os_mkdir_p` / `bs_os_path_writable` / `bs_os_dir_scan` / `bs_os_map_shared_file` / `bs_os_unmap` / `bs_os_dl_open` / `bs_os_dl_sym` / `bs_os_dl_sym_default` / `bs_os_dl_close` | `bellows/contract/bs_bellows_os.h` | Interactive QoS, CWD/mkdir/writable/sorted dir scan, shared-file `mmap`/`munmap` VM owner, and opaque `dlopen`/`dlsym`/`RTLD_DEFAULT`/`dlclose` loader. | Direct `getcwd`/`mkdir`/`access`/`opendir`/`readdir`, `mmap`/`munmap`, or `dlopen`/`dlsym`/`dlclose` outside Bellows. |
| `bs_os_seek_t` / `BS_OS_SEEK_SET` / `BS_OS_SEEK_CUR` / `BS_OS_SEEK_END` / `bs_os_phys_mem_bytes` / `bs_os_run_cmd` / `bs_os_run_quiet` / `bs_os_exit` / `bs_os_path_exists` / `bs_os_path_executable` / `bs_os_realpath` / `bs_os_dir_scan_all` | `bellows/contract/bs_bellows_os.h` | Seek enum, RAM query, `posix_spawn` runners, process `exit`, path exists/exec/`realpath`, and full directory scan. | Direct `sysctlbyname("hw.memsize")`, `posix_spawn`/`fork`/`exit`, `access`/`realpath`, or `opendir`/`readdir` loops. |
| `bs_os_uid` / `bs_os_pid_alive` / `bs_os_user_temp_dir` / `bs_os_chmod` / `bs_os_lstat` / `bs_os_truncate` / `bs_os_read_file_alloc` / `bs_os_write_temp_file` / `bs_os_file_read` / `bs_os_file_gets` / `bs_os_file_seek` / `bs_os_file_tell` | `bellows/contract/bs_bellows_os.h` | UID, PID liveness, Darwin user temp dir, chmod, lstat, truncate, whole-file alloc read, unique temp write, and buffered read/line/seek/tell. | Direct `getuid`, `kill(pid,0)`, `confstr`, `chmod`, `lstat`, `truncate`, `mkstemp`, or raw `fread`/`fgets`/`fseek`/`ftell` outside Bellows. |
| `bs_os_remove_tree` / `bs_os_run_capture` / `bs_os_symlink` / `bs_os_readlink` / `bs_os_copy_file` / `bs_os_setenv` / `bs_os_unsetenv` / `bs_os_env_build_merged` / `bs_os_env_free` | `bellows/contract/bs_bellows_os.h` | Recursive tree remove, timeout capture, atomic symlink/readlink/copy, process env set/unset, and non-mutating child `envp` merge/free. | Direct `NSFileManager`, `popen()`, `symlink`/`readlink`/`cp`, or mutating global `environ` before spawning child processes. |
| `bs_os_proc_t` / `bs_os_proc_flag_t` / `BS_OS_PROC_NONE` / `BS_OS_PROC_QUIET` / `BS_OS_PROC_NEW_PGROUP` / `BS_OS_PROC_WATCH_TERMSIG` / `bs_os_proc_wait_rc_t` / `BS_OS_PROC_EXITED` / `BS_OS_PROC_TIMEOUT` / `BS_OS_PROC_SIGNALED` / `BS_OS_PROC_ERR` / `bs_os_proc_desc_t` | `bellows/contract/bs_bellows_os.h` | Opaque child-process handle, spawn/wait flags (`QUIET`/`NEW_PGROUP`/`WATCH_TERMSIG`), wait status enum, and spawn descriptor. | Exposing raw `pid_t`, `sigaction`, `kqueue`, or `posix_spawn` structs outside Bellows. |
| `bs_os_proc_spawn` / `bs_os_proc_pid` / `bs_os_proc_wait` / `bs_os_proc_terminate` / `bs_os_proc_destroy` | `bellows/contract/bs_bellows_os.h` | `posix_spawn` + Darwin `kqueue` (`EVFILT_PROC`/`EVFILT_SIGNAL`) child process lifecycle with custom cwd/env/log and zero mutable globals. | Direct `fork`/`exec`/`waitpid`/`kill`/`sigaction` or polling loops outside Bellows. |
| `BS_OS_FILE_READ_WRITE` / `BS_OS_FILE_READ_WRITE_TRUNC` / `bs_os_file_open_locked` / `bs_os_file_truncate` / `bs_os_deflate_raw` / `bs_os_inflate_raw` | `bellows/contract/bs_bellows_os.h` | Read-write file modes, non-blocking exclusive locked open (`flock`), open-handle `ftruncate`, and selective-archive raw DEFLATE/INFLATE via `libz`. | Direct `<zlib.h>`, `flock()`/`O_EXLOCK`, `ftruncate(fileno(...))`, or linking `-lz` into non-compression targets. |
| `BS_OS_MAX_PERF_LEVELS` / `bs_os_perf_level_t` / `bs_os_hw_info_t` / `bs_os_query_hw_info` / `bs_os_page_size` | `bellows/contract/bs_bellows_os.h` | Single-owner Darwin sysctl/POSIX hardware probe: model ID, CPU brand, macOS version, RAM, cache line, live VM page size, and CPU core clusters. | Direct `sysctlbyname("hw.model"/"hw.cachelinesize"/"hw.perflevel*")` or hardcoded `16384` page size outside Bellows. |

---

## 6. Local IPC, Event Poller & Shared Memory (`bellows/contract/bs_bellows_ipc.h`)

Companion processes—such as external widgets connecting to `overlay.patron`—talk to Blacksmith over local Unix domain sockets and unlinked shared-memory buffers. Bellows wraps all of that behind five opaque handles so callers never touch raw file descriptors or `kevent` structs:

- **Sockets (`bs_ipc_listener_t`, `bs_ipc_conn_t`):** Listen, accept, connect, send/receive reliably, and attach an opaque file descriptor (`bs_ipc_fd_t`) via `SCM_RIGHTS` in the same message.
- **Event Poller (`bs_ipc_poller_t`):** Wraps macOS `kqueue` plus an internal self-pipe so another thread can cleanly wake `bs_ipc_poller_wait` (`bs_ipc_poller_wake`) without timeouts or polling.
- **Shared Memory (`bs_ipc_shm_t`):** Creates an anonymous unlinked file-backed mapping, lets you pass its `bs_ipc_fd_t` over a socket to a peer process, and lets the peer map it with `bs_ipc_shm_map_fd`.

```c
bs_ipc_poller_t   *poller = bs_ipc_poller_create();
bs_ipc_listener_t *srv    = bs_ipc_listen("/tmp/my_widget.sock", 8u, 0600u);
bs_ipc_poller_add_listener(poller, srv, srv);

bs_ipc_event_t evs[8];
int n = bs_ipc_poller_wait(poller, evs, 8u, 100 /* ms */);
for (int i = 0; i < n; i++) {
    if (evs[i].kind == BS_IPC_EV_ACCEPT) {
        bs_ipc_conn_t *cli = bs_ipc_accept(srv);
        if (cli) bs_ipc_poller_add_conn(poller, cli, cli);
    }
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_ipc_listener_t` / `bs_ipc_conn_t` / `bs_ipc_poller_t` / `bs_ipc_shm_t` / `bs_ipc_fd_t` / `bs_ipc_ev_kind_t` / `BS_IPC_EV_WAKE` / `BS_IPC_EV_ACCEPT` / `BS_IPC_EV_READ` / `BS_IPC_EV_EOF` / `bs_ipc_event_t` | `bellows/contract/bs_bellows_ipc.h` | Opaque AF_UNIX listener, connection, kqueue poller, SHM, and passed-fd handles plus event-kind enum and poller event POD. | Exposing raw socket/pipe/kqueue fds, `struct kevent`, or `<sys/socket.h>`/`<sys/un.h>` in headers outside Bellows. |
| `bs_ipc_listen` / `bs_ipc_listener_close` / `bs_ipc_accept` / `bs_ipc_connect` / `bs_ipc_conn_close` / `bs_ipc_send_all` / `bs_ipc_send_nonblock` / `bs_ipc_recv_all` / `bs_ipc_fd_close` | `bellows/contract/bs_bellows_ipc.h` | AF_UNIX stream socket listen/accept/connect, reliable and non-blocking sends, SCM_RIGHTS descriptor passing/recv, and opaque fd close. | Direct `socket`/`bind`/`listen`/`accept`/`connect`/`sendmsg`/`recvmsg`/`setsockopt`/`fcntl` calls outside Bellows. |
| `bs_ipc_poller_create` / `bs_ipc_poller_destroy` / `bs_ipc_poller_add_listener` / `bs_ipc_poller_add_conn` / `bs_ipc_poller_wake` / `bs_ipc_poller_wait` | `bellows/contract/bs_bellows_ipc.h` | kqueue + self-pipe event multiplexer supporting listener/connection registration, thread-safe wakeups, and timed wait. | Direct `kqueue`/`kevent`/`pipe`/`poll`/`select` loops or raw wakeup pipes outside Bellows. |
| `bs_ipc_shm_create` / `bs_ipc_shm_map_fd` / `bs_ipc_shm_fd` / `bs_ipc_shm_release_fd` / `bs_ipc_shm_data` / `bs_ipc_shm_size` / `bs_ipc_shm_destroy` | `bellows/contract/bs_bellows_ipc.h` | Unlinked fd-backed shared memory creation, passed-fd mapping, fd export/release after transfer, data pointer/size access, and unmap. | Direct `mkstemp`/`ftruncate`/`mmap`/`munmap` or `shm_open`/`shm_unlink` IPC buffers outside Bellows. |

---

## 7. Real-Time CoreAudio PCM Output (`bellows/contract/bs_bellows_audio.h`)

Audio callbacks on macOS run on a hard real-time thread: taking a lock, allocating memory, or making a syscall there causes audible clicks and dropouts. Bellows solves this by putting a **lock-free, power-of-two single-producer / single-consumer (SPSC) ring buffer** in front of macOS CoreAudio (`kAudioUnitSubType_DefaultOutput`).

- **Simple streaming:** Configure sample rate (`8000`–`192000` Hz, default `48000`), channels (`1`–`8`, default `2`), format (`BS_AUDIO_FMT_F32` or `BS_AUDIO_FMT_S16`), and ring size (default ~40 ms), then push interleaved PCM frames from your game or Patron thread with `bs_audio_stream_push`.
- **Safe real-time controls:** Pause/resume, adjust linear gain (`[0.0, 4.0]`), flush queued frames without stopping hardware, and inspect `queued_frames`/`free_frames` for audio/video sync.
- **Deterministic headless testing:** Pass `BS_AUDIO_FLAG_NULL_SINK` and call `bs_audio_stream_pull_f32` to run the exact same lock-free ring, gain, pause, flush, and underrun code path with zero audio hardware attached.

> **For Patrons:** External `.patron` plugins access this same engine through Forge's `"forge.audio.v1"` doorway (`bs_forge_lookup_audio_v1`) rather than linking AudioToolbox themselves.

```c
bs_audio_stream_desc_t desc = {
    .sample_rate = 48000u,
    .channels    = 2u,
    .fmt         = BS_AUDIO_FMT_F32,
};
bs_audio_stream_t *audio = bs_audio_stream_create(&desc);
if (audio) {
    bs_audio_stream_set_volume(audio, 0.8f);
    (void)bs_audio_stream_push(audio, stereo_pcm_f32, 512u);
    bs_audio_stream_destroy(audio);
}
```

| Symbols | Header | Contract | Use instead of |
| :--- | :--- | :--- | :--- |
| `bs_audio_stream_t` / `bs_audio_fmt_t` / `BS_AUDIO_FMT_F32` / `BS_AUDIO_FMT_S16` / `BS_AUDIO_FLAG_START_PAUSED` / `BS_AUDIO_FLAG_NULL_SINK` / `bs_audio_stream_desc_t` / `bs_audio_stats_t` | `bellows/contract/bs_bellows_audio.h` | Opaque CoreAudio PCM output stream handle, sample format/flag enums, stream descriptor, and real-time playback/underrun telemetry snapshot. | Direct AudioToolbox/AudioUnit/CoreAudio headers or raw audio callbacks outside Bellows. |
| `bs_audio_stream_create` / `bs_audio_stream_destroy` / `bs_audio_stream_push` / `bs_audio_stream_pull_f32` / `bs_audio_stream_flush` / `bs_audio_stream_set_paused` / `bs_audio_stream_set_volume` / `bs_audio_stream_queued_frames` / `bs_audio_stream_free_frames` / `bs_audio_stream_get_stats` | `bellows/contract/bs_bellows_audio.h` | Lock-free SPSC ring CoreAudio DefaultOutput stream lifecycle, F32/S16 PCM push, NULL-sink pull, flush, pause, gain, A/V-sync queue depth queries, and stats. | Calling AudioComponent*/AudioUnit* directly or rolling per-Patron audio threads/rings. |
