/*
 * Blacksmith/bellows/contract/bs_bellows_os.h
 * Sealed Pure-C23 Darwin/macOS OS Primitives Owner API (Bellows).
 *
 * Sole owner of clocks, process/env queries, CPU topology/brand sysctl,
 * threads & QoS, filesystem & atomic file writes, shared-file VM mappings,
 * and dynamic library loading.
 *
 * Pure C23 public contract: ZERO Metal, ZERO Objective-C, ZERO OS headers
 * (stdio/pthread/dlfcn/sys), ZERO static inline, ZERO mutable globals.
 */
#ifndef BS_BELLOWS_OS_H
#define BS_BELLOWS_OS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__) || defined(__clang__)
#define BS_OS_PRINTF_ATTR(fmt_idx, args_idx) \
    __attribute__((format(printf, fmt_idx, args_idx)))
#else
#define BS_OS_PRINTF_ATTR(fmt_idx, args_idx)
#endif

/* Compiler-enforced opaque handles (struct bodies live strictly in bellows/src/bs_os_*.c). */
typedef struct bs_os_file   bs_os_file_t;
typedef struct bs_os_thread bs_os_thread_t;
typedef struct bs_os_dl     bs_os_dl_t;
typedef struct bs_os_proc   bs_os_proc_t;

typedef void (*bs_os_thread_fn_t)(void *ctx);
typedef int  (*bs_os_dir_cb_t)(const char *entry_name, const char *full_path, void *user_ctx);

typedef enum bs_os_qos {
    BS_OS_QOS_DEFAULT          = 0,
    BS_OS_QOS_USER_INITIATED   = 1,
    BS_OS_QOS_UTILITY          = 2,
    BS_OS_QOS_BACKGROUND       = 3,
    BS_OS_QOS_USER_INTERACTIVE = 4
} bs_os_qos_t;

typedef enum bs_os_file_mode {
    BS_OS_FILE_READ             = 0,
    BS_OS_FILE_WRITE_TRUNC      = 1,
    BS_OS_FILE_APPEND           = 2,
    BS_OS_FILE_READ_WRITE       = 3,
    BS_OS_FILE_READ_WRITE_TRUNC = 4
} bs_os_file_mode_t;

typedef enum bs_os_seek {
    BS_OS_SEEK_SET = 0,
    BS_OS_SEEK_CUR = 1,
    BS_OS_SEEK_END = 2
} bs_os_seek_t;

typedef struct bs_os_stat {
    uint64_t byte_size;
    int64_t  mtime_sec;
    uint32_t mode;
    int      is_dir;
    int      is_symlink;
} bs_os_stat_t;

typedef struct bs_os_proc_metrics {
    uint64_t cpu_time_us;          /* Cumulative user + system CPU microseconds */
    uint64_t resident_bytes;       /* Mach resident_size */
    uint64_t phys_footprint_bytes; /* Mach phys_footprint (Activity Monitor RAM) */
} bs_os_proc_metrics_t;

#define BS_OS_MAX_PERF_LEVELS 4u

typedef struct bs_os_perf_level {
    char     name[24];
    uint32_t physical_cpus;
    uint32_t logical_cpus;
} bs_os_perf_level_t;

typedef struct bs_os_hw_info {
    char               model_id[32];
    char               cpu_brand[64];
    char               os_version[32];
    uint64_t           phys_mem_bytes;
    uint32_t           cache_line_bytes;
    uint32_t           page_size_bytes;
    uint32_t           physical_cpus;
    uint32_t           logical_cpus;
    uint32_t           super_cores;
    uint32_t           perf_cores;
    uint32_t           eff_cores;
    uint32_t           perf_level_count;
    bs_os_perf_level_t perf_levels[BS_OS_MAX_PERF_LEVELS];
} bs_os_hw_info_t;

typedef enum bs_os_proc_flag {
    BS_OS_PROC_NONE          = 0u,
    BS_OS_PROC_QUIET         = 1u << 0, /* stdout & stderr -> /dev/null */
    BS_OS_PROC_NEW_PGROUP    = 1u << 1, /* POSIX_SPAWN_SETPGROUP (pgid = child pid) */
    BS_OS_PROC_WATCH_TERMSIG = 1u << 2  /* kqueue EVFILT_SIGNAL for SIGTERM/SIGINT/SIGHUP */
} bs_os_proc_flag_t;

typedef enum bs_os_proc_wait_rc {
    BS_OS_PROC_EXITED   = 0,  /* child exited or died by signal; out_exit_code set */
    BS_OS_PROC_TIMEOUT  = 1,  /* timeout_ms elapsed; child still running */
    BS_OS_PROC_SIGNALED = 2,  /* parent received watched termination signal; out_sig set */
    BS_OS_PROC_ERR      = -1
} bs_os_proc_wait_rc_t;

typedef struct bs_os_proc_desc {
    const char *const *argv;     /* NULL-terminated; argv[0] = executable path */
    const char *const *envp;     /* NULL = inherit current environ */
    const char        *cwd;      /* NULL = inherit cwd */
    const char        *log_path; /* NULL = inherit stdio (unless QUIET); non-NULL = append stdout+stderr */
    uint32_t           flags;    /* bitmask of bs_os_proc_flag_t */
} bs_os_proc_desc_t;

/* ---- Monotonic Clocks, Process, Environment & CPU Topology ---- */
uint64_t    bs_os_uptime_ns(void);
double      bs_os_uptime_ms(void);
double      bs_os_mach_ns_per_tick(void);
int         bs_os_format_local_time(char *out_buf, size_t cap, const char *fmt);
uint32_t    bs_os_pid(void);
uint32_t    bs_os_uid(void);
int         bs_os_pid_alive(uint32_t pid);
int         bs_os_user_temp_dir(char *out_buf, size_t cap);
void        bs_os_sample_proc_metrics(bs_os_proc_metrics_t *out);
const char *bs_os_getenv(const char *name);
int         bs_os_setenv(const char *name, const char *value, int overwrite);
int         bs_os_unsetenv(const char *name);
char      **bs_os_env_build_merged(const char *const *overrides, uint32_t override_count);
void        bs_os_env_free(char **envp);
int         bs_os_is_main_thread(void);
void        bs_os_cpu_topology(uint32_t *out_non_eff, uint32_t *out_super);
uint32_t    bs_os_logical_cpu_count(void);
uint32_t    bs_os_page_size(void);
uint64_t    bs_os_phys_mem_bytes(void);
int         bs_os_cpu_brand(char *out_buf, size_t cap);
int         bs_os_product_version(char *out_buf, size_t cap);
int         bs_os_query_hw_info(bs_os_hw_info_t *out);
int         bs_os_run_cmd(const char *const *argv);
int         bs_os_run_quiet(const char *const *argv);
int         bs_os_run_capture(const char *const *argv, uint32_t timeout_ms,
                              char *out_buf, size_t out_cap, size_t *out_len);
bs_os_proc_t        *bs_os_proc_spawn(const bs_os_proc_desc_t *desc);
uint32_t             bs_os_proc_pid(const bs_os_proc_t *proc);
bs_os_proc_wait_rc_t bs_os_proc_wait(bs_os_proc_t *proc, uint32_t timeout_ms,
                                     int *out_exit_code, int *out_sig);
int                  bs_os_proc_terminate(bs_os_proc_t *proc, int force_kill);
void                 bs_os_proc_destroy(bs_os_proc_t *proc);
void        bs_os_exit(int code);

/* ---- Threads & Darwin QoS ---- */
bs_os_thread_t *bs_os_thread_spawn(bs_os_thread_fn_t fn, void *ctx);
void            bs_os_thread_join(bs_os_thread_t *t);
void            bs_os_thread_set_qos(bs_os_qos_t qos, int rel_prio);
void            bs_os_thread_yield(void);

struct bs_core_mem;

/* ---- Filesystem, Atomic File Writes & Shared-File VM Mapping ---- */
int           bs_os_getcwd(char *out_buf, size_t cap);
int           bs_os_mkdir_p(const char *path);
int           bs_os_chmod(const char *path, uint32_t mode);
int           bs_os_path_exists(const char *path);
int           bs_os_path_writable(const char *path);
int           bs_os_path_executable(const char *path);
int           bs_os_realpath(const char *path, char *out_buf, size_t cap);
int           bs_os_dir_scan(const char *dir_path, const char *suffix_or_null,
                             bs_os_dir_cb_t cb, void *user_ctx);
int           bs_os_dir_scan_all(const char *dir_path, bs_os_dir_cb_t cb, void *user_ctx);
int           bs_os_stat(const char *path, bs_os_stat_t *out);
int           bs_os_lstat(const char *path, bs_os_stat_t *out);
int           bs_os_unlink(const char *path);
int           bs_os_remove_tree(const char *path);
int           bs_os_rename(const char *src_path, const char *dst_path);
int           bs_os_symlink(const char *target, const char *link_path, int replace);
int           bs_os_readlink(const char *link_path, char *out_buf, size_t cap);
int           bs_os_copy_file(const char *src_path, const char *dst_path);
int           bs_os_truncate(const char *path, uint64_t size);
size_t        bs_os_read_prefix(const char *path, void *dst, size_t max_bytes);
void         *bs_os_read_file_alloc(struct bs_core_mem *mem, const char *path,
                                    size_t max_bytes, size_t *out_len);
int           bs_os_write_file_atomic(const char *path, const void *data, size_t len);
int           bs_os_write_temp_file(const char *prefix, const void *data, size_t len,
                                    char *out_path, size_t out_cap);

bs_os_file_t *bs_os_file_open(const char *path, bs_os_file_mode_t mode);
bs_os_file_t *bs_os_file_open_locked(const char *path, int truncate_on_lock, int *out_busy);
size_t        bs_os_file_read(bs_os_file_t *f, void *dst, size_t len);
int           bs_os_file_gets(bs_os_file_t *f, char *buf, size_t cap);
int           bs_os_file_seek(bs_os_file_t *f, int64_t offset, bs_os_seek_t whence);
int64_t       bs_os_file_tell(bs_os_file_t *f);
size_t        bs_os_file_write(bs_os_file_t *f, const void *data, size_t len);
int           bs_os_file_puts(bs_os_file_t *f, const char *s);
int           bs_os_file_printf(bs_os_file_t *f, const char *fmt, ...) BS_OS_PRINTF_ATTR(2, 3);
int           bs_os_stdout_printf(const char *fmt, ...) BS_OS_PRINTF_ATTR(1, 2);
void          bs_os_file_flush(bs_os_file_t *f);
int           bs_os_file_truncate(bs_os_file_t *f, uint64_t size);
int           bs_os_file_close(bs_os_file_t *f);

/* ---- Raw RFC 1951 DEFLATE / INFLATE (selective-archive libz owner) ---- */
int           bs_os_deflate_raw(const void *src, size_t src_len,
                                void *dst, size_t dst_cap, size_t *out_len);
int           bs_os_inflate_raw(const void *src, size_t src_len,
                                void *dst, size_t dst_cap, size_t *out_len);

void         *bs_os_map_shared_file(const char *path, size_t byte_len, int unlink_after_map);
void          bs_os_unmap(void *ptr, size_t byte_len);

/* ---- Dynamic Library Loading ---- */
bs_os_dl_t   *bs_os_dl_open(const char *path);
void         *bs_os_dl_sym(bs_os_dl_t *dl, const char *symbol);
void         *bs_os_dl_sym_default(const char *symbol);
void          bs_os_dl_close(bs_os_dl_t *dl);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_OS_H */
