/*
 * Blacksmith/bellows/tests/test_bs_bellows_os_proc.c
 * Real-boundary tests for Bellows symlinks, atomic file copy, env mutation,
 * and kqueue-backed opaque child process lifecycle (including EVFILT_SIGNAL).
 */
#include "bs_bellows_os.h"
#include "bs_bellows_mem_ops.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int make_scratch_dir(char *out, size_t cap) {
    char tmp_root[512];
    if (bs_os_user_temp_dir(tmp_root, sizeof(tmp_root)) != 0) {
        (void)snprintf(tmp_root, sizeof(tmp_root), "/tmp");
    }
    int n = snprintf(out, cap, "%s/bs_os_proc_test_%u", tmp_root, bs_os_pid());
    if (n <= 0 || (size_t)n >= cap) return -1;
    (void)bs_os_remove_tree(out);
    return bs_os_mkdir_p(out);
}

static int test_symlinks(const char *dir) {
    char link_p[640], sub_dir[640], reg_p[640], rd[128];
    (void)snprintf(link_p, sizeof(link_p), "%s/sym", dir);
    (void)snprintf(sub_dir, sizeof(sub_dir), "%s/subdir", dir);
    (void)snprintf(reg_p, sizeof(reg_p), "%s/regular", dir);
    if (bs_os_mkdir_p(sub_dir) != 0) return 1;
    if (bs_os_write_file_atomic(reg_p, "abc", 3u) != 0) return 1;

    if (bs_os_symlink("/target/one", link_p, 0) != 0) {
        fprintf(stderr, "[FAIL] T1: initial symlink create failed\n");
        return 1;
    }
    if (bs_os_symlink("/target/two", link_p, 0) == 0) {
        fprintf(stderr, "[FAIL] T1: non-replace symlink unexpectedly succeeded\n");
        return 1;
    }
    if (bs_os_readlink(link_p, rd, sizeof(rd)) != 0 || strcmp(rd, "/target/one") != 0) {
        fprintf(stderr, "[FAIL] T1: readlink got '%s'\n", rd);
        return 1;
    }
    /* Truncation guard: cap too small must fail closed */
    char tiny[6];
    if (bs_os_readlink(link_p, tiny, sizeof(tiny)) == 0 || tiny[0] != '\0') {
        fprintf(stderr, "[FAIL] T1: readlink truncation did not fail closed\n");
        return 1;
    }
    /* Atomic replace over existing symlink and regular file */
    if (bs_os_symlink("/target/two", link_p, 1) != 0 ||
        bs_os_readlink(link_p, rd, sizeof(rd)) != 0 || strcmp(rd, "/target/two") != 0) {
        fprintf(stderr, "[FAIL] T1: atomic symlink replace failed ('%s')\n", rd);
        return 1;
    }
    if (bs_os_symlink("/target/three", reg_p, 1) != 0 ||
        bs_os_readlink(reg_p, rd, sizeof(rd)) != 0 || strcmp(rd, "/target/three") != 0) {
        fprintf(stderr, "[FAIL] T1: atomic symlink replace over regular file failed\n");
        return 1;
    }
    /* Replacing a directory must fail safely without deleting it */
    if (bs_os_symlink("/target/dir", sub_dir, 1) == 0 || !bs_os_path_exists(sub_dir)) {
        fprintf(stderr, "[FAIL] T1: symlink replace over directory was not rejected\n");
        return 1;
    }
    printf("[PASS] T1_SYMLINK_READLINK\n");
    return 0;
}

static int test_copy_file(const char *dir) {
    char src[640], dst[640], sub[640];
    (void)snprintf(src, sizeof(src), "%s/src_exec.bin", dir);
    (void)snprintf(dst, sizeof(dst), "%s/dst_exec.bin", dir);
    (void)snprintf(sub, sizeof(sub), "%s/subdir", dir);

    const char payload[] = "blacksmith_copy_payload_0123456789";
    if (bs_os_write_file_atomic(src, payload, sizeof(payload) - 1u) != 0 ||
        bs_os_chmod(src, 0755u) != 0) {
        return 1;
    }
    if (bs_os_copy_file(src, dst) != 0) {
        fprintf(stderr, "[FAIL] T2: copy_file failed\n");
        return 1;
    }
    size_t len = 0u;
    char *got = (char *)bs_os_read_file_alloc(NULL, dst, 4096u, &len);
    bs_os_stat_t st;
    int st_rc = bs_os_stat(dst, &st);
    int bad = (!got || len != sizeof(payload) - 1u || strcmp(got, payload) != 0 ||
               st_rc != 0 || (st.mode & 0111u) == 0u);
    bs_mem_host_free(NULL, got);
    if (bad) {
        fprintf(stderr, "[FAIL] T2: copied bytes or mode mismatch\n");
        return 1;
    }
    if (bs_os_copy_file(sub, dst) == 0) {
        fprintf(stderr, "[FAIL] T2: copy_file must reject directories\n");
        return 1;
    }
    printf("[PASS] T2_COPY_FILE_ATOMIC\n");
    return 0;
}

static int test_setenv_unsetenv(void) {
    const char *k = "BS_TEST_BELLOWS_ENV_VAR";
    if (bs_os_setenv(NULL, "1", 1) == 0 || bs_os_setenv("", "1", 1) == 0 ||
        bs_os_setenv("BAD=NAME", "1", 1) == 0 || bs_os_setenv(k, NULL, 1) == 0) {
        fprintf(stderr, "[FAIL] T3: invalid setenv args accepted\n");
        return 1;
    }
    (void)bs_os_unsetenv(k);
    if (bs_os_setenv(k, "first", 0) != 0 || strcmp(bs_os_getenv(k), "first") != 0) {
        fprintf(stderr, "[FAIL] T3: setenv initial failed\n");
        return 1;
    }
    if (bs_os_setenv(k, "second", 0) != 0 || strcmp(bs_os_getenv(k), "first") != 0) {
        fprintf(stderr, "[FAIL] T3: setenv overwrite=0 mutated existing value\n");
        return 1;
    }
    if (bs_os_setenv(k, "second", 1) != 0 || strcmp(bs_os_getenv(k), "second") != 0) {
        fprintf(stderr, "[FAIL] T3: setenv overwrite=1 failed\n");
        return 1;
    }
    if (bs_os_unsetenv(k) != 0 || bs_os_getenv(k) != NULL) {
        fprintf(stderr, "[FAIL] T3: unsetenv failed\n");
        return 1;
    }
    printf("[PASS] T3_SETENV_UNSETENV\n");
    return 0;
}

static int test_proc_cwd_env_log(const char *dir) {
    char sub[640], log_p[640], real_sub[640];
    (void)snprintf(sub, sizeof(sub), "%s/work_cwd", dir);
    (void)snprintf(log_p, sizeof(log_p), "%s/child.log", dir);
    if (bs_os_mkdir_p(sub) != 0 || bs_os_realpath(sub, real_sub, sizeof(real_sub)) != 0) return 1;

    const char *argv[] = { "/bin/sh", "-c", "pwd; echo ENV=$BS_CHILD_TOKEN; exit 7", NULL };
    const char *envp[] = { "PATH=/usr/bin:/bin", "BS_CHILD_TOKEN=forge42", NULL };
    bs_os_proc_desc_t desc = {
        .argv     = argv,
        .envp     = envp,
        .cwd      = sub,
        .log_path = log_p,
        .flags    = BS_OS_PROC_NONE
    };
    bs_os_proc_t *p = bs_os_proc_spawn(&desc);
    if (!p || bs_os_proc_pid(p) == 0u) {
        fprintf(stderr, "[FAIL] T4: proc_spawn failed\n");
        return 1;
    }
    int exit_code = -1, sig = 0;
    bs_os_proc_wait_rc_t rc = bs_os_proc_wait(p, 5000u, &exit_code, &sig);
    bs_os_proc_destroy(p);
    if (rc != BS_OS_PROC_EXITED || exit_code != 7 || sig != 0) {
        fprintf(stderr, "[FAIL] T4: wait rc=%d exit=%d sig=%d\n", (int)rc, exit_code, sig);
        return 1;
    }
    size_t len = 0u;
    char *out = (char *)bs_os_read_file_alloc(NULL, log_p, 4096u, &len);
    int bad = (!out || strstr(out, real_sub) == NULL || strstr(out, "ENV=forge42") == NULL);
    bs_mem_host_free(NULL, out);
    if (bad) {
        fprintf(stderr, "[FAIL] T4: child cwd/env log verification failed\n");
        return 1;
    }
    printf("[PASS] T4_PROC_CWD_ENV_LOG\n");
    return 0;
}

static int test_proc_timeout_and_terminate(void) {
    const char *argv[] = { "/bin/sleep", "10", NULL };
    bs_os_proc_desc_t desc = {
        .argv  = argv,
        .flags = BS_OS_PROC_QUIET | BS_OS_PROC_NEW_PGROUP
    };
    bs_os_proc_t *p = bs_os_proc_spawn(&desc);
    if (!p) return 1;

    int exit_code = -1, sig = 0;
    bs_os_proc_wait_rc_t rc = bs_os_proc_wait(p, 80u, &exit_code, &sig);
    if (rc != BS_OS_PROC_TIMEOUT) {
        fprintf(stderr, "[FAIL] T5: expected TIMEOUT got %d\n", (int)rc);
        (void)bs_os_proc_terminate(p, 1);
        (void)bs_os_proc_wait(p, 2000u, NULL, NULL);
        bs_os_proc_destroy(p);
        return 1;
    }
    if (bs_os_proc_terminate(p, 0) != 0) {
        fprintf(stderr, "[FAIL] T5: terminate failed\n");
        bs_os_proc_destroy(p);
        return 1;
    }
    rc = bs_os_proc_wait(p, 3000u, &exit_code, &sig);
    bs_os_proc_destroy(p);
    if (rc != BS_OS_PROC_EXITED || exit_code != 128 + SIGTERM) {
        fprintf(stderr, "[FAIL] T5: expected EXITED(143) got rc=%d exit=%d\n", (int)rc, exit_code);
        return 1;
    }
    printf("[PASS] T5_PROC_TIMEOUT_TERMINATE\n");
    return 0;
}

static void sigterm_sender_thread(void *ctx) {
    pid_t self_pid = *(pid_t *)ctx;
    (void)usleep(60000);
    (void)kill(self_pid, SIGTERM);
}

static int test_proc_watch_termsig(void) {
    const char *argv[] = { "/bin/sleep", "10", NULL };
    bs_os_proc_desc_t desc = {
        .argv  = argv,
        .flags = BS_OS_PROC_QUIET | BS_OS_PROC_NEW_PGROUP | BS_OS_PROC_WATCH_TERMSIG
    };
    bs_os_proc_t *p = bs_os_proc_spawn(&desc);
    if (!p) return 1;

    pid_t self_pid = (pid_t)bs_os_pid();
    bs_os_thread_t *thr = bs_os_thread_spawn(sigterm_sender_thread, &self_pid);
    int exit_code = -1, sig = 0;
    bs_os_proc_wait_rc_t rc = bs_os_proc_wait(p, 3000u, &exit_code, &sig);
    bs_os_thread_join(thr);

    if (rc != BS_OS_PROC_SIGNALED || sig != SIGTERM) {
        fprintf(stderr, "[FAIL] T6: expected SIGNALED(SIGTERM) got rc=%d sig=%d\n", (int)rc, sig);
        (void)bs_os_proc_terminate(p, 1);
        (void)bs_os_proc_wait(p, 2000u, NULL, NULL);
        bs_os_proc_destroy(p);
        return 1;
    }
    /* Verify child did NOT inherit SIG_IGN (POSIX_SPAWN_SETSIGDEF) and dies on SIGTERM */
    (void)bs_os_proc_terminate(p, 0);
    rc = bs_os_proc_wait(p, 3000u, &exit_code, NULL);
    bs_os_proc_destroy(p);
    if (rc != BS_OS_PROC_EXITED || exit_code != 128 + SIGTERM) {
        fprintf(stderr, "[FAIL] T6: child did not terminate on SIGTERM (rc=%d exit=%d)\n",
                (int)rc, exit_code);
        return 1;
    }
    printf("[PASS] T6_PROC_WATCH_TERMSIG_KQUEUE\n");
    return 0;
}

static int test_file_open_locked(const char *dir) {
    char p[512];
    (void)snprintf(p, sizeof(p), "%s/locked.bin", dir);

    int busy = 99;
    if (bs_os_file_open_locked(NULL, 1, &busy) != NULL || busy != 0) {
        fprintf(stderr, "[FAIL] T7: NULL path guard failed (busy=%d)\n", busy);
        return 1;
    }

    bs_os_file_t *f1 = bs_os_file_open_locked(p, 1, &busy);
    if (!f1 || busy != 0) {
        fprintf(stderr, "[FAIL] T7: initial locked open failed (f1=%p busy=%d)\n", (void *)f1, busy);
        if (f1) (void)bs_os_file_close(f1);
        return 1;
    }
    const char *msg = "session1_alive";
    size_t mlen = strlen(msg);
    if (bs_os_file_write(f1, msg, mlen) != mlen) {
        (void)bs_os_file_close(f1);
        return 1;
    }
    bs_os_file_flush(f1);

    /* Concurrent open must fail with busy=1 WITHOUT truncating or clobbering held file */
    busy = 0;
    bs_os_file_t *f2 = bs_os_file_open_locked(p, 1, &busy);
    if (f2 != NULL || busy != 1) {
        fprintf(stderr, "[FAIL] T7: concurrent open expected NULL+busy=1 got f2=%p busy=%d\n", (void *)f2, busy);
        if (f2) (void)bs_os_file_close(f2);
        (void)bs_os_file_close(f1);
        return 1;
    }

    /* Non-locking reader must still see intact bytes while writer holds LOCK_EX */
    char rbuf[32] = {0};
    size_t got = bs_os_read_prefix(p, rbuf, sizeof(rbuf) - 1u);
    if (got != mlen || strcmp(rbuf, msg) != 0) {
        fprintf(stderr, "[FAIL] T7: held file corrupted got=%zu '%s'\n", got, rbuf);
        (void)bs_os_file_close(f1);
        return 1;
    }
    (void)bs_os_file_close(f1);

    /* Reopen without truncate preserves content; reopen with truncate clears to 0 */
    bs_os_file_t *f3 = bs_os_file_open_locked(p, 0, &busy);
    if (!f3 || busy != 0) {
        fprintf(stderr, "[FAIL] T7: post-close open(trunc=0) failed (busy=%d)\n", busy);
        if (f3) (void)bs_os_file_close(f3);
        return 1;
    }
    char rbuf2[32] = {0};
    size_t got2 = bs_os_file_read(f3, rbuf2, mlen);
    (void)bs_os_file_close(f3);
    if (got2 != mlen || strcmp(rbuf2, msg) != 0) {
        fprintf(stderr, "[FAIL] T7: trunc=0 lost data got=%zu '%s'\n", got2, rbuf2);
        return 1;
    }

    bs_os_file_t *f4 = bs_os_file_open_locked(p, 1, &busy);
    if (!f4 || busy != 0) {
        fprintf(stderr, "[FAIL] T7: post-close open(trunc=1) failed (busy=%d)\n", busy);
        if (f4) (void)bs_os_file_close(f4);
        return 1;
    }
    bs_os_stat_t st;
    int st_ok = (bs_os_stat(p, &st) == 0 && st.byte_size == 0ull);
    (void)bs_os_file_close(f4);
    if (!st_ok) {
        fprintf(stderr, "[FAIL] T7: trunc=1 did not zero file size\n");
        return 1;
    }
    printf("[PASS] T7_FILE_OPEN_LOCKED\n");
    return 0;
}

static int test_pid_alive_bounds_and_destroy_reap(void) {
    /* Negative pid_t cast guard: UINT32_MAX / >INT32_MAX must never probe kill(-1, 0) */
    if (bs_os_pid_alive(0u) != 0 || bs_os_pid_alive(UINT32_MAX) != 0 ||
        bs_os_pid_alive(0x80000000u) != 0 || bs_os_pid_alive(bs_os_pid()) != 1) {
        fprintf(stderr, "[FAIL] T8: bs_os_pid_alive bounds check failed\n");
        return 1;
    }

    /* Destroying an unreaped already-exited proc must reap its zombie cleanly */
    const char *true_argv[] = { "/usr/bin/true", NULL };
    bs_os_proc_desc_t desc = { .argv = true_argv, .flags = BS_OS_PROC_QUIET };
    bs_os_proc_t *p = bs_os_proc_spawn(&desc);
    if (!p) return 1;
    uint32_t cpid = bs_os_proc_pid(p);
    (void)usleep(50000);
    bs_os_proc_destroy(p);
    int st = 0;
    pid_t wr = waitpid((pid_t)cpid, &st, WNOHANG);
    if (wr != -1 || errno != ECHILD) {
        fprintf(stderr, "[FAIL] T8: unreaped child leaked zombie (wr=%d errno=%d)\n", (int)wr, errno);
        return 1;
    }

    /* Overlapping WATCH_TERMSIG handles must not leave SIGTERM permanently SIG_IGN */
    const char *sleep_argv[] = { "/bin/sleep", "5", NULL };
    bs_os_proc_desc_t wdesc = {
        .argv  = sleep_argv,
        .flags = BS_OS_PROC_QUIET | BS_OS_PROC_NEW_PGROUP | BS_OS_PROC_WATCH_TERMSIG
    };
    bs_os_proc_t *p1 = bs_os_proc_spawn(&wdesc);
    bs_os_proc_t *p2 = bs_os_proc_spawn(&wdesc);
    if (!p1 || !p2) {
        if (p1) { (void)bs_os_proc_terminate(p1, 1); (void)bs_os_proc_wait(p1, 2000u, NULL, NULL); bs_os_proc_destroy(p1); }
        if (p2) { (void)bs_os_proc_terminate(p2, 1); (void)bs_os_proc_wait(p2, 2000u, NULL, NULL); bs_os_proc_destroy(p2); }
        return 1;
    }
    (void)bs_os_proc_terminate(p1, 1);
    (void)bs_os_proc_wait(p1, 2000u, NULL, NULL);
    bs_os_proc_destroy(p1);
    (void)bs_os_proc_terminate(p2, 1);
    (void)bs_os_proc_wait(p2, 2000u, NULL, NULL);
    bs_os_proc_destroy(p2);
    struct sigaction cur;
    if (sigaction(SIGTERM, NULL, &cur) != 0 || cur.sa_handler == SIG_IGN) {
        fprintf(stderr, "[FAIL] T8: SIGTERM left permanently SIG_IGN after overlapping destroy\n");
        return 1;
    }
    printf("[PASS] T8_PID_ALIVE_DESTROY_REAP_SIGWATCH\n");
    return 0;
}

static int test_env_build_merged(const char *dir) {
    char log_p[640];
    (void)snprintf(log_p, sizeof(log_p), "%s/env_merged.log", dir);
    (void)bs_os_setenv("BS_TEST_M_KEEP", "orig", 1);
    (void)bs_os_setenv("BS_TEST_M_DROP", "dropme", 1);
    (void)bs_os_unsetenv("BS_TEST_M_NEW");

    const char *ovs[4] = {
        "BS_TEST_M_KEEP=v1",
        "BS_TEST_M_KEEP=v2",
        "!BS_TEST_M_DROP",
        "BS_TEST_M_NEW=added_ok",
    };
    char **envp = bs_os_env_build_merged(ovs, 4u);
    if (!envp) {
        fprintf(stderr, "[FAIL] T9: bs_os_env_build_merged returned NULL\n");
        return 1;
    }
    int parent_ok = (strcmp(bs_os_getenv("BS_TEST_M_KEEP"), "orig") == 0 &&
                     strcmp(bs_os_getenv("BS_TEST_M_DROP"), "dropme") == 0 &&
                     bs_os_getenv("BS_TEST_M_NEW") == NULL);

    const char *argv[] = {
        "/bin/sh", "-c",
        "echo KEEP=${BS_TEST_M_KEEP:-NONE}; echo DROP=${BS_TEST_M_DROP:-NONE}; echo NEW=${BS_TEST_M_NEW:-NONE}",
        NULL
    };
    bs_os_proc_desc_t desc = {
        .argv     = argv,
        .envp     = (const char *const *)envp,
        .log_path = log_p,
        .flags    = BS_OS_PROC_NONE
    };
    bs_os_proc_t *p = bs_os_proc_spawn(&desc);
    bs_os_env_free(envp);
    (void)bs_os_unsetenv("BS_TEST_M_KEEP");
    (void)bs_os_unsetenv("BS_TEST_M_DROP");
    if (!p) return 1;

    int ec = -1;
    bs_os_proc_wait_rc_t wr = bs_os_proc_wait(p, 5000u, &ec, NULL);
    bs_os_proc_destroy(p);

    size_t len = 0u;
    char *out = (char *)bs_os_read_file_alloc(NULL, log_p, 4096u, &len);
    int child_ok = (wr == BS_OS_PROC_EXITED && ec == 0 && out &&
                    strstr(out, "KEEP=v2\n") != NULL &&
                    strstr(out, "DROP=NONE\n") != NULL &&
                    strstr(out, "NEW=added_ok\n") != NULL);
    bs_mem_host_free(NULL, out);
    if (!parent_ok || !child_ok) {
        fprintf(stderr, "[FAIL] T9: parent_ok=%d child_ok=%d\n", parent_ok, child_ok);
        return 1;
    }
    printf("[PASS] T9_ENV_BUILD_MERGED_NON_MUTATING\n");
    return 0;
}

int main(void) {
    char dir[512];
    if (make_scratch_dir(dir, sizeof(dir)) != 0) {
        fprintf(stderr, "[FAIL] could not create scratch dir\n");
        return 1;
    }
    int fails = 0;
    fails += test_symlinks(dir);
    fails += test_copy_file(dir);
    fails += test_setenv_unsetenv();
    fails += test_proc_cwd_env_log(dir);
    fails += test_proc_timeout_and_terminate();
    fails += test_proc_watch_termsig();
    fails += test_file_open_locked(dir);
    fails += test_pid_alive_bounds_and_destroy_reap();
    fails += test_env_build_merged(dir);
    (void)bs_os_remove_tree(dir);
    printf("BS_BELLOWS_OS_PROC: fails=%d\n", fails);
    return fails ? 1 : 0;
}
