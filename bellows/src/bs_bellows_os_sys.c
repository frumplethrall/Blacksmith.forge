/*
 * Blacksmith/bellows/src/bs_bellows_os_sys.c
 * Bellows pure-C23 Darwin/macOS system owner: clocks, process/env, CPU sysctl,
 * threads & QoS, and dynamic library loading.
 *
 * ZERO Metal, ZERO Objective-C, ZERO Core/Nibbler upward deps,
 * ZERO mutable globals (Gate A6a), ZERO raw libc memory primitives (Gate A21).
 */
#include "bs_bellows_os.h"
#include "bs_bellows_mem_ops.h"

#include <crt_externs.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <poll.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

struct bs_os_thread {
    pthread_t         thr;
    bs_os_thread_fn_t fn;
    void             *ctx;
};

struct bs_os_dl {
    void *handle;
};

static const int kProcWatchSigs[3] = { SIGTERM, SIGINT, SIGHUP };

struct bs_os_proc {
    pid_t            pid;
    int              kq;
    int              pgroup;
    int              watch_sigs;
    int              proc_exiting;
    int              reaped;
    int              exit_code;
    struct sigaction old_acts[3];
};

static const qos_class_t kQosTable[5] = {
    QOS_CLASS_DEFAULT,          /* BS_OS_QOS_DEFAULT */
    QOS_CLASS_USER_INITIATED,   /* BS_OS_QOS_USER_INITIATED */
    QOS_CLASS_UTILITY,          /* BS_OS_QOS_UTILITY */
    QOS_CLASS_BACKGROUND,       /* BS_OS_QOS_BACKGROUND */
    QOS_CLASS_USER_INTERACTIVE, /* BS_OS_QOS_USER_INTERACTIVE */
};

uint64_t bs_os_uptime_ns(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

double bs_os_uptime_ms(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * 1e-6;
}

double bs_os_mach_ns_per_tick(void) {
    mach_timebase_info_data_t tb = { 0u, 0u };
    mach_timebase_info(&tb);
    return (tb.denom > 0u) ? ((double)tb.numer / (double)tb.denom) : 1.0;
}

int bs_os_format_local_time(char *out_buf, size_t cap, const char *fmt) {
    if (!out_buf || cap == 0u || !fmt || fmt[0] == '\0') return -1;
    out_buf[0] = '\0';
    time_t now = time(nullptr);
    struct tm tm_buf;
    (void)bs_mem_zero(nullptr, &tm_buf, sizeof(tm_buf));
    if (!localtime_r(&now, &tm_buf)) return -1;
    size_t n = strftime(out_buf, cap, fmt, &tm_buf);
    if (n == 0u) {
        out_buf[0] = '\0';
        return -1;
    }
    return 0;
}

uint32_t bs_os_pid(void) {
    return (uint32_t)getpid();
}

uint32_t bs_os_uid(void) {
    return (uint32_t)getuid();
}

int bs_os_pid_alive(uint32_t pid) {
    if (pid == 0u || pid > (uint32_t)INT32_MAX) return 0;
    return (kill((pid_t)pid, 0) == 0 || errno != ESRCH) ? 1 : 0;
}

int bs_os_user_temp_dir(char *out_buf, size_t cap) {
    if (!out_buf || cap < 8u) return -1;
    out_buf[0] = '\0';
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, out_buf, cap);
    if (n > 1u && n <= cap) {
        size_t len = strlen(out_buf);
        while (len > 1u && out_buf[len - 1u] == '/') out_buf[--len] = '\0';
        return 0;
    }
    out_buf[0] = '\0';
    return -1;
}

void bs_os_sample_proc_metrics(bs_os_proc_metrics_t *out) {
    if (!out) return;
    (void)bs_mem_zero(nullptr, out, sizeof(*out));
    struct rusage_info_v4 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0) {
        mach_timebase_info_data_t tb = { 1u, 1u };
        (void)mach_timebase_info(&tb);
        uint64_t ticks = ri.ri_user_time + ri.ri_system_time;
        uint64_t ns    = (tb.denom > 0u)
                             ? (uint64_t)((__uint128_t)ticks * (uint64_t)tb.numer / (uint64_t)tb.denom)
                             : ticks;
        out->cpu_time_us          = ns / 1000ull;
        out->resident_bytes       = ri.ri_resident_size;
        out->phys_footprint_bytes = ri.ri_phys_footprint;
    }
}

const char *bs_os_getenv(const char *name) {
    if (!name || name[0] == '\0') return NULL;
    return getenv(name);
}

int bs_os_setenv(const char *name, const char *value, int overwrite) {
    if (!name || name[0] == '\0' || strchr(name, '=') != NULL || !value) return -1;
    return (setenv(name, value, overwrite ? 1 : 0) == 0) ? 0 : -1;
}

int bs_os_unsetenv(const char *name) {
    if (!name || name[0] == '\0' || strchr(name, '=') != NULL) return -1;
    return (unsetenv(name) == 0) ? 0 : -1;
}

static size_t os_env_parse_key(const char *entry, const char **out_key, int *out_is_unset) {
    if (!entry || entry[0] == '\0') return 0u;
    if (entry[0] == '!') {
        const char *k = entry + 1;
        size_t len = strlen(k);
        if (len == 0u || strchr(k, '=') != NULL) return 0u;
        *out_key = k;
        *out_is_unset = 1;
        return len;
    }
    const char *eq = strchr(entry, '=');
    if (!eq || eq == entry) return 0u;
    *out_key = entry;
    *out_is_unset = 0;
    return (size_t)(eq - entry);
}

static int os_env_overrides_have_key(const char *const *overrides, uint32_t start,
                                     uint32_t count, const char *key, size_t klen) {
    for (uint32_t i = start; i < count; i++) {
        const char *ok = NULL;
        int is_unset = 0;
        size_t olen = os_env_parse_key(overrides[i], &ok, &is_unset);
        (void)is_unset;
        if (olen == klen && strncmp(ok, key, klen) == 0) return 1;
    }
    return 0;
}

static char *os_env_dup_str(const char *s) {
    size_t n = strlen(s) + 1u;
    char *copy = (char *)bs_mem_host_alloc(NULL, n, 8u);
    if (!copy) return NULL;
    (void)bs_mem_copy(NULL, copy, n, s, n);
    return copy;
}

void bs_os_env_free(char **envp) {
    if (!envp) return;
    for (size_t i = 0u; envp[i] != NULL; i++) {
        bs_mem_host_free(NULL, envp[i]);
    }
    bs_mem_host_free(NULL, envp);
}

char **bs_os_env_build_merged(const char *const *overrides, uint32_t override_count) {
    if (override_count > 0u && !overrides) return NULL;
    char *const *base = *_NSGetEnviron();
    size_t base_cnt = 0u;
    if (base) {
        while (base[base_cnt] != NULL) base_cnt++;
    }
    size_t cap = base_cnt + (size_t)override_count + 1u;
    char **out = (char **)bs_mem_host_calloc(NULL, cap, sizeof(char *));
    if (!out) return NULL;

    size_t n = 0u;
    for (size_t i = 0u; i < base_cnt; i++) {
        const char *bk = NULL;
        int is_unset = 0;
        size_t klen = os_env_parse_key(base[i], &bk, &is_unset);
        if (klen == 0u || is_unset) continue;
        if (os_env_overrides_have_key(overrides, 0u, override_count, bk, klen)) continue;
        char *dup = os_env_dup_str(base[i]);
        if (!dup) { bs_os_env_free(out); return NULL; }
        out[n++] = dup;
    }
    for (uint32_t i = 0u; i < override_count; i++) {
        const char *ok = NULL;
        int is_unset = 0;
        size_t klen = os_env_parse_key(overrides[i], &ok, &is_unset);
        if (klen == 0u || is_unset) continue;
        if (os_env_overrides_have_key(overrides, i + 1u, override_count, ok, klen)) continue;
        char *dup = os_env_dup_str(overrides[i]);
        if (!dup) { bs_os_env_free(out); return NULL; }
        out[n++] = dup;
    }
    out[n] = NULL;
    return out;
}

int bs_os_is_main_thread(void) {
    return pthread_main_np() ? 1 : 0;
}

void bs_os_cpu_topology(uint32_t *out_non_eff, uint32_t *out_super) {
    bs_os_hw_info_t hw;
    uint32_t non_eff = 0u, super_c = 0u;
    if (bs_os_query_hw_info(&hw) == 0) {
        for (uint32_t i = 0u; i < hw.perf_level_count && i < BS_OS_MAX_PERF_LEVELS; i++) {
            const bs_os_perf_level_t *lv = &hw.perf_levels[i];
            if (strcmp(lv->name, "Efficiency") == 0 || lv->logical_cpus == 0u) continue;
            if (i == 0u) super_c = lv->logical_cpus;
            non_eff += lv->logical_cpus;
        }
    }
    if (non_eff == 0u) {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        non_eff = (ncpu > 0) ? (uint32_t)ncpu : 2u;
    }
    if (super_c == 0u) super_c = non_eff;
    if (out_non_eff) *out_non_eff = non_eff;
    if (out_super)   *out_super   = super_c;
}

uint32_t bs_os_page_size(void) {
    long ps = sysconf(_SC_PAGESIZE);
    if (ps > 0 && ps <= (long)UINT32_MAX) return (uint32_t)ps;
    return 16384u;
}

uint32_t bs_os_logical_cpu_count(void) {
    int ncpu = 0;
    size_t sz = sizeof(ncpu);
    if (sysctlbyname("hw.logicalcpu", &ncpu, &sz, NULL, 0) == 0 && ncpu > 0) {
        return (uint32_t)ncpu;
    }
    return 1u;
}

uint64_t bs_os_phys_mem_bytes(void) {
    uint64_t mem_bytes = 0ull;
    size_t mem_len = sizeof(mem_bytes);
    if (sysctlbyname("hw.memsize", &mem_bytes, &mem_len, NULL, 0) == 0 && mem_bytes > 0ull) {
        return mem_bytes;
    }
    return 0ull;
}

int bs_os_cpu_brand(char *out_buf, size_t cap) {
    if (!out_buf || cap == 0u) return -1;
    out_buf[0] = '\0';
    size_t sz = cap - 1u;
    if (sysctlbyname("machdep.cpu.brand_string", out_buf, &sz, NULL, 0) != 0) {
        out_buf[0] = '\0';
        return -1;
    }
    if (sz >= cap) sz = cap - 1u;
    out_buf[sz] = '\0';
    return (out_buf[0] != '\0') ? 0 : -1;
}

int bs_os_product_version(char *out_buf, size_t cap) {
    if (!out_buf || cap == 0u) return -1;
    out_buf[0] = '\0';
    size_t sz = cap - 1u;
    if (sysctlbyname("kern.osproductversion", out_buf, &sz, NULL, 0) != 0) {
        out_buf[0] = '\0';
        return -1;
    }
    if (sz >= cap) sz = cap - 1u;
    out_buf[sz] = '\0';
    return (out_buf[0] != '\0') ? 0 : -1;
}

static uint32_t os_sysctl_u32(const char *key, uint32_t fallback) {
    int val = 0;
    size_t sz = sizeof(val);
    if (sysctlbyname(key, &val, &sz, NULL, 0) == 0 && val > 0) return (uint32_t)val;
    return fallback;
}

static void os_sysctl_str(const char *key, char *out_buf, size_t cap) {
    if (!out_buf || cap == 0u) return;
    out_buf[0] = '\0';
    size_t sz = cap - 1u;
    if (sysctlbyname(key, out_buf, &sz, NULL, 0) != 0) {
        out_buf[0] = '\0';
        return;
    }
    if (sz >= cap) sz = cap - 1u;
    out_buf[sz] = '\0';
}

int bs_os_query_hw_info(bs_os_hw_info_t *out) {
    if (!out) return -1;
    (void)bs_mem_zero(nullptr, out, sizeof(*out));
    os_sysctl_str("hw.model", out->model_id, sizeof(out->model_id));
    (void)bs_os_cpu_brand(out->cpu_brand, sizeof(out->cpu_brand));
    (void)bs_os_product_version(out->os_version, sizeof(out->os_version));
    out->phys_mem_bytes   = bs_os_phys_mem_bytes();
    out->cache_line_bytes = os_sysctl_u32("hw.cachelinesize", 128u);
    out->page_size_bytes  = bs_os_page_size();
    out->physical_cpus    = os_sysctl_u32("hw.physicalcpu", 1u);
    out->logical_cpus     = bs_os_logical_cpu_count();

    uint32_t nlevels = os_sysctl_u32("hw.nperflevels", 0u);
    if (nlevels > BS_OS_MAX_PERF_LEVELS) nlevels = BS_OS_MAX_PERF_LEVELS;
    for (uint32_t i = 0u; i < nlevels; i++) {
        char kname[64], kpcpu[64], klcpu[64];
        (void)snprintf(kname, sizeof(kname), "hw.perflevel%u.name", i);
        (void)snprintf(kpcpu, sizeof(kpcpu), "hw.perflevel%u.physicalcpu", i);
        (void)snprintf(klcpu, sizeof(klcpu), "hw.perflevel%u.logicalcpu", i);
        bs_os_perf_level_t *lv = &out->perf_levels[out->perf_level_count];
        os_sysctl_str(kname, lv->name, sizeof(lv->name));
        lv->physical_cpus = os_sysctl_u32(kpcpu, 0u);
        lv->logical_cpus  = os_sysctl_u32(klcpu, lv->physical_cpus);
        if (lv->physical_cpus == 0u && lv->logical_cpus == 0u) continue;
        if (strcmp(lv->name, "Super") == 0) {
            out->super_cores += lv->physical_cpus;
        } else if (strcmp(lv->name, "Efficiency") == 0) {
            out->eff_cores += lv->physical_cpus;
        } else {
            out->perf_cores += lv->physical_cpus;
        }
        out->perf_level_count++;
    }
    if (out->super_cores == 0u && out->perf_cores == 0u && out->eff_cores == 0u) {
        out->perf_cores = out->physical_cpus;
    }
    return 0;
}

static int bs_os_run_impl(const char *const *argv, int quiet) {
    if (!argv || !argv[0] || argv[0][0] == '\0') return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_t *fap = NULL;
    if (quiet) {
        if (posix_spawn_file_actions_init(&fa) != 0) return -1;
        (void)posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        (void)posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
        fap = &fa;
    }
    pid_t pid = -1;
    char **envp = *_NSGetEnviron();
    int rc = posix_spawn(&pid, argv[0], fap, NULL, (char *const *)argv, envp);
    if (fap) (void)posix_spawn_file_actions_destroy(fap);
    if (rc != 0 || pid <= 0) return -1;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int bs_os_run_cmd(const char *const *argv) {
    return bs_os_run_impl(argv, 0);
}

int bs_os_run_quiet(const char *const *argv) {
    return bs_os_run_impl(argv, 1);
}

static int bs_os_rem_ms(uint64_t deadline_ns) {
    if (deadline_ns == 0ull) return -1;
    uint64_t now = bs_os_uptime_ns();
    if (now >= deadline_ns) return 0;
    uint64_t rem = (deadline_ns - now + 999999ull) / 1000000ull;
    return (rem > 60000ull) ? 60000 : (int)rem;
}

static int bs_os_reap_child(pid_t pid, uint64_t deadline_ns, int timed_out) {
    int st = 0;
    if (!timed_out && deadline_ns > 0ull) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (r < 0 && errno != EINTR) return -1;
        int kq = kqueue();
        if (kq >= 0) {
            (void)fcntl(kq, F_SETFD, FD_CLOEXEC);
            struct kevent pev;
            EV_SET(&pev, (uintptr_t)pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
            if (kevent(kq, &pev, 1, NULL, 0, NULL) == 0) {
                for (;;) {
                    r = waitpid(pid, &st, WNOHANG);
                    if (r == pid) {
                        (void)close(kq);
                        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
                    }
                    if (r < 0 && errno != EINTR) {
                        (void)close(kq);
                        return -1;
                    }
                    uint64_t now = bs_os_uptime_ns();
                    if (now >= deadline_ns) {
                        timed_out = 1;
                        break;
                    }
                    uint64_t rem_ns = deadline_ns - now;
                    struct timespec ts = { (time_t)(rem_ns / 1000000000ull),
                                           (long)(rem_ns % 1000000000ull) };
                    struct kevent ev;
                    int n = kevent(kq, NULL, 0, &ev, 1, &ts);
                    if (n < 0 && errno == EINTR) continue;
                    if (n == 0) {
                        if (waitpid(pid, &st, WNOHANG) == pid) {
                            (void)close(kq);
                            return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
                        }
                        timed_out = 1;
                        break;
                    }
                    /* n > 0: EV_ONESHOT NOTE_EXIT fired (child is exiting) — break to
                     * blocking waitpid() below instead of re-entering an empty kqueue.
                     * n < 0: kqueue error — also break to blocking waitpid() below. */
                    break;
                }
            }
            (void)close(kq);
        }
    }
    if (timed_out) {
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        return -2;
    }
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int bs_os_drain_capture_fd(int fd, uint64_t deadline_ns,
                                  char *out_buf, size_t out_cap, size_t *out_used) {
    size_t used = 0u;
    size_t max_store = (out_buf && out_cap > 0u) ? (out_cap - 1u) : 0u;
    char tmp[1024];
    for (;;) {
        int rem = bs_os_rem_ms(deadline_ns);
        if (deadline_ns > 0ull && rem <= 0) {
            if (out_used) *out_used = used;
            return -2;
        }
        struct pollfd pfd = { fd, POLLIN, 0 };
        int pr = poll(&pfd, 1u, rem);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            if (deadline_ns > 0ull && bs_os_uptime_ns() < deadline_ns) continue;
            if (out_used) *out_used = used;
            return -2;
        }
        for (;;) {
            ssize_t n = read(fd, tmp, sizeof(tmp));
            if (n > 0) {
                size_t avail = (used < max_store) ? (max_store - used) : 0u;
                size_t take  = ((size_t)n < avail) ? (size_t)n : avail;
                if (take > 0u) {
                    (void)bs_mem_copy(NULL, out_buf + used, avail, tmp, take);
                    used += take;
                }
                continue;
            }
            if (n == 0) {
                if (out_used) *out_used = used;
                return 0;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (out_used) *out_used = used;
            return 0;
        }
    }
    if (out_used) *out_used = used;
    return 0;
}

int bs_os_run_capture(const char *const *argv, uint32_t timeout_ms,
                      char *out_buf, size_t out_cap, size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (out_buf && out_cap > 0u) out_buf[0] = '\0';
    if (!argv || !argv[0] || argv[0][0] == '\0') return -1;

    int pfd[2] = { -1, -1 };
    if (pipe(pfd) != 0) return -1;
    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[0], F_SETFL, O_NONBLOCK);

    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        return -1;
    }
    (void)posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    (void)posix_spawn_file_actions_adddup2(&fa, pfd[1], STDOUT_FILENO);
    (void)posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    (void)posix_spawn_file_actions_addclose(&fa, pfd[0]);
    (void)posix_spawn_file_actions_addclose(&fa, pfd[1]);

    pid_t pid = -1;
    char **envp = *_NSGetEnviron();
    int rc = posix_spawn(&pid, argv[0], &fa, NULL, (char *const *)argv, envp);
    (void)posix_spawn_file_actions_destroy(&fa);
    (void)close(pfd[1]);
    if (rc != 0 || pid <= 0) {
        (void)close(pfd[0]);
        return -1;
    }

    uint64_t deadline_ns = (timeout_ms > 0u)
                               ? (bs_os_uptime_ns() + (uint64_t)timeout_ms * 1000000ull)
                               : 0ull;
    size_t used = 0u;
    int drain_rc = bs_os_drain_capture_fd(pfd[0], deadline_ns, out_buf, out_cap, &used);
    (void)close(pfd[0]);
    if (out_buf && out_cap > 0u) out_buf[used] = '\0';
    if (out_len) *out_len = used;
    return bs_os_reap_child(pid, deadline_ns, drain_rc == -2);
}

static int bs_os_decode_wait_status(int st) {
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return -1;
}

static void bs_os_proc_restore_sigwatch(bs_os_proc_t *p) {
    if (!p) return;
    for (int i = 0; i < p->watch_sigs && i < 3; i++) {
        if (p->old_acts[i].sa_handler != SIG_IGN) {
            (void)sigaction(kProcWatchSigs[i], &p->old_acts[i], NULL);
        }
    }
    p->watch_sigs = 0;
}

static int bs_os_proc_install_sigwatch(bs_os_proc_t *p, posix_spawnattr_t *attr, short *sp_flags) {
    struct sigaction ign;
    (void)bs_mem_zero(NULL, &ign, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);

    sigset_t sigdef;
    sigemptyset(&sigdef);
    struct kevent evs[3];
    for (int i = 0; i < 3; i++) {
        if (sigaction(kProcWatchSigs[i], &ign, &p->old_acts[i]) != 0) {
            bs_os_proc_restore_sigwatch(p);
            return -1;
        }
        p->watch_sigs = i + 1;
        sigaddset(&sigdef, kProcWatchSigs[i]);
        EV_SET(&evs[i], (uintptr_t)kProcWatchSigs[i], EVFILT_SIGNAL,
               EV_ADD | EV_CLEAR, 0u, 0, NULL);
    }
    if (kevent(p->kq, evs, 3, NULL, 0, NULL) != 0) {
        bs_os_proc_restore_sigwatch(p);
        return -1;
    }
    if (posix_spawnattr_setsigdefault(attr, &sigdef) != 0) {
        bs_os_proc_restore_sigwatch(p);
        return -1;
    }
    *sp_flags = (short)(*sp_flags | POSIX_SPAWN_SETSIGDEF);
    return 0;
}

static int bs_os_proc_setup_fa(const bs_os_proc_desc_t *desc, posix_spawn_file_actions_t *fa) {
    if (desc->cwd && desc->cwd[0] != '\0') {
        if (posix_spawn_file_actions_addchdir(fa, desc->cwd) != 0) return -1;
    }
    if (desc->log_path && desc->log_path[0] != '\0') {
        if (posix_spawn_file_actions_addopen(fa, STDOUT_FILENO, desc->log_path,
                                             O_WRONLY | O_CREAT | O_APPEND, 0644) != 0 ||
            posix_spawn_file_actions_adddup2(fa, STDOUT_FILENO, STDERR_FILENO) != 0) {
            return -1;
        }
    } else if ((desc->flags & BS_OS_PROC_QUIET) != 0u) {
        if (posix_spawn_file_actions_addopen(fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) != 0 ||
            posix_spawn_file_actions_addopen(fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0) != 0) {
            return -1;
        }
    }
    return 0;
}

bs_os_proc_t *bs_os_proc_spawn(const bs_os_proc_desc_t *desc) {
    if (!desc || !desc->argv || !desc->argv[0] || desc->argv[0][0] == '\0') return NULL;
    bs_os_proc_t *p = (bs_os_proc_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return NULL;
    p->pid = -1;
    p->kq  = kqueue();
    if (p->kq < 0) {
        bs_mem_host_free(NULL, p);
        return NULL;
    }
    (void)fcntl(p->kq, F_SETFD, FD_CLOEXEC);

    posix_spawnattr_t attr;
    posix_spawn_file_actions_t fa;
    int attr_ok = (posix_spawnattr_init(&attr) == 0);
    int fa_ok   = attr_ok && (posix_spawn_file_actions_init(&fa) == 0);
    short sp_flags = 0;
    int ok = fa_ok && (bs_os_proc_setup_fa(desc, &fa) == 0);
    if (ok && (desc->flags & BS_OS_PROC_NEW_PGROUP) != 0u) {
        p->pgroup = 1;
        sp_flags  = (short)(sp_flags | POSIX_SPAWN_SETPGROUP);
        ok        = (posix_spawnattr_setpgroup(&attr, 0) == 0);
    }
    if (ok && (desc->flags & BS_OS_PROC_WATCH_TERMSIG) != 0u) {
        ok = (bs_os_proc_install_sigwatch(p, &attr, &sp_flags) == 0);
    }
    if (ok && sp_flags != 0) ok = (posix_spawnattr_setflags(&attr, sp_flags) == 0);

    if (ok) {
        char *const *envp = desc->envp ? (char *const *)desc->envp : *_NSGetEnviron();
        ok = (posix_spawn(&p->pid, desc->argv[0], &fa, &attr, (char *const *)desc->argv, envp) == 0 &&
              p->pid > 0);
    }
    if (fa_ok)   (void)posix_spawn_file_actions_destroy(&fa);
    if (attr_ok) (void)posix_spawnattr_destroy(&attr);
    if (!ok) {
        bs_os_proc_destroy(p);
        return NULL;
    }

    struct kevent pev;
    EV_SET(&pev, (uintptr_t)p->pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
    if (kevent(p->kq, &pev, 1, NULL, 0, NULL) != 0 && errno == ESRCH) {
        p->proc_exiting = 1;
    }
    return p;
}

uint32_t bs_os_proc_pid(const bs_os_proc_t *proc) {
    return (proc && proc->pid > 0) ? (uint32_t)proc->pid : 0u;
}

static int bs_os_proc_try_reap(bs_os_proc_t *proc) {
    if (proc->reaped) return 1;
    int st = 0;
    pid_t r = waitpid(proc->pid, &st, WNOHANG);
    if (r == proc->pid) {
        proc->reaped    = 1;
        proc->exit_code = bs_os_decode_wait_status(st);
        return 1;
    }
    return 0;
}

bs_os_proc_wait_rc_t bs_os_proc_wait(bs_os_proc_t *proc, uint32_t timeout_ms,
                                     int *out_exit_code, int *out_sig) {
    if (out_exit_code) *out_exit_code = -1;
    if (out_sig)       *out_sig       = 0;
    if (!proc || proc->pid <= 0 || proc->kq < 0) return BS_OS_PROC_ERR;
    if (bs_os_proc_try_reap(proc)) {
        if (out_exit_code) *out_exit_code = proc->exit_code;
        return BS_OS_PROC_EXITED;
    }
    if (proc->proc_exiting) {
        int st = 0;
        while (waitpid(proc->pid, &st, 0) < 0) {
            if (errno != EINTR) return BS_OS_PROC_ERR;
        }
        proc->reaped    = 1;
        proc->exit_code = bs_os_decode_wait_status(st);
        if (out_exit_code) *out_exit_code = proc->exit_code;
        return BS_OS_PROC_EXITED;
    }

    uint64_t deadline_ns = (timeout_ms > 0u)
                               ? (bs_os_uptime_ns() + (uint64_t)timeout_ms * 1000000ull)
                               : 0ull;
    for (;;) {
        struct timespec ts;
        const struct timespec *ts_ptr = NULL;
        if (deadline_ns > 0ull) {
            uint64_t now = bs_os_uptime_ns();
            uint64_t rem_ns = (now < deadline_ns) ? (deadline_ns - now) : 0ull;
            ts.tv_sec  = (time_t)(rem_ns / 1000000000ull);
            ts.tv_nsec = (long)(rem_ns % 1000000000ull);
            ts_ptr = &ts;
        }
        struct kevent ev;
        int n = kevent(proc->kq, NULL, 0, &ev, 1, ts_ptr);
        if (n < 0) {
            if (errno == EINTR) continue;
            return BS_OS_PROC_ERR;
        }
        if (n == 0) {
            if (bs_os_proc_try_reap(proc)) {
                if (out_exit_code) *out_exit_code = proc->exit_code;
                return BS_OS_PROC_EXITED;
            }
            return BS_OS_PROC_TIMEOUT;
        }
        if (ev.filter == EVFILT_SIGNAL) {
            if (out_sig) *out_sig = (int)ev.ident;
            return BS_OS_PROC_SIGNALED;
        }
        if (ev.filter == EVFILT_PROC) {
            int st = 0;
            while (waitpid(proc->pid, &st, 0) < 0) {
                if (errno != EINTR) return BS_OS_PROC_ERR;
            }
            proc->reaped    = 1;
            proc->exit_code = bs_os_decode_wait_status(st);
            if (out_exit_code) *out_exit_code = proc->exit_code;
            return BS_OS_PROC_EXITED;
        }
    }
}

int bs_os_proc_terminate(bs_os_proc_t *proc, int force_kill) {
    if (!proc || proc->pid <= 0) return -1;
    if (proc->reaped) return 0;
    pid_t target = proc->pgroup ? -proc->pid : proc->pid;
    int sig = force_kill ? SIGKILL : SIGTERM;
    return (kill(target, sig) == 0 || errno == ESRCH) ? 0 : -1;
}

void bs_os_proc_destroy(bs_os_proc_t *proc) {
    if (!proc) return;
    if (!proc->reaped && proc->pid > 0) (void)bs_os_proc_try_reap(proc);
    bs_os_proc_restore_sigwatch(proc);
    if (proc->kq >= 0) {
        (void)close(proc->kq);
        proc->kq = -1;
    }
    proc->pid = -1;
    bs_mem_host_free(NULL, proc);
}

void bs_os_exit(int code) {
    exit(code);
}

static void *bs_os_thread_trampoline(void *arg) {
    bs_os_thread_t *t = (bs_os_thread_t *)arg;
    if (t && t->fn) t->fn(t->ctx);
    return NULL;
}

bs_os_thread_t *bs_os_thread_spawn(bs_os_thread_fn_t fn, void *ctx) {
    if (!fn) return NULL;
    bs_os_thread_t *t = (bs_os_thread_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*t));
    if (!t) return NULL;
    t->fn  = fn;
    t->ctx = ctx;
    if (pthread_create(&t->thr, NULL, bs_os_thread_trampoline, t) != 0) {
        bs_mem_host_free(NULL, t);
        return NULL;
    }
    return t;
}

void bs_os_thread_join(bs_os_thread_t *t) {
    if (!t) return;
    (void)pthread_join(t->thr, NULL);
    bs_mem_host_free(NULL, t);
}

void bs_os_thread_set_qos(bs_os_qos_t qos, int rel_prio) {
    uint32_t idx = ((uint32_t)qos < 5u) ? (uint32_t)qos : 0u;
    (void)pthread_set_qos_class_self_np(kQosTable[idx], rel_prio);
}

void bs_os_thread_yield(void) {
    (void)sched_yield();
}

bs_os_dl_t *bs_os_dl_open(const char *path) {
    if (!path || path[0] == '\0') return NULL;
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) return NULL;
    bs_os_dl_t *dl = (bs_os_dl_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*dl));
    if (!dl) {
        (void)dlclose(h);
        return NULL;
    }
    dl->handle = h;
    return dl;
}

void *bs_os_dl_sym(bs_os_dl_t *dl, const char *symbol) {
    if (!dl || !dl->handle || !symbol || symbol[0] == '\0') return NULL;
    return dlsym(dl->handle, symbol);
}

void *bs_os_dl_sym_default(const char *symbol) {
    if (!symbol || symbol[0] == '\0') return NULL;
    return dlsym(RTLD_DEFAULT, symbol);
}

void bs_os_dl_close(bs_os_dl_t *dl) {
    if (!dl) return;
    if (dl->handle) {
        (void)dlclose(dl->handle);
        dl->handle = NULL;
    }
    bs_mem_host_free(NULL, dl);
}
