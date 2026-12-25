/*
 * Blacksmith/bellows/tests/test_bs_bellows_os_capture.c
 * Real-boundary tests for Bellows bs_os_run_capture().
 */
#include "bs_bellows_os.h"

#include <stdio.h>
#include <string.h>

static int test_invalid_args(void) {
    char buf[16] = "sentinel";
    size_t len = 99u;
    const char *empty_argv[] = { NULL };
    if (bs_os_run_capture(NULL, 500u, buf, sizeof(buf), &len) != -1 || len != 0u || buf[0] != '\0') {
        fprintf(stderr, "[FAIL] T1: NULL argv guard failed\n");
        return 1;
    }
    if (bs_os_run_capture(empty_argv, 500u, buf, sizeof(buf), &len) != -1 || len != 0u) {
        fprintf(stderr, "[FAIL] T1: empty argv guard failed\n");
        return 1;
    }
    const char *missing[] = { "/nonexistent/bs_capture_probe_bin", NULL };
    if (bs_os_run_capture(missing, 500u, buf, sizeof(buf), &len) != -1) {
        fprintf(stderr, "[FAIL] T1: missing executable should return -1\n");
        return 1;
    }
    printf("[PASS] T1_INVALID_ARGS\n");
    return 0;
}

static int test_stdout_and_exit_codes(void) {
    char buf[64];
    size_t len = 0u;
    const char *echo_argv[] = { "/bin/echo", "blacksmith_ok", NULL };
    int rc = bs_os_run_capture(echo_argv, 2000u, buf, sizeof(buf), &len);
    if (rc != 0 || len != 14u || strcmp(buf, "blacksmith_ok\n") != 0) {
        fprintf(stderr, "[FAIL] T2: echo capture rc=%d len=%zu buf='%s'\n", rc, len, buf);
        return 1;
    }
    /* Truncation cap: drain child cleanly while storing at most out_cap-1 bytes */
    char tiny[6];
    rc = bs_os_run_capture(echo_argv, 2000u, tiny, sizeof(tiny), &len);
    if (rc != 0 || len != 5u || strcmp(tiny, "black") != 0) {
        fprintf(stderr, "[FAIL] T2: truncation rc=%d len=%zu tiny='%s'\n", rc, len, tiny);
        return 1;
    }
    const char *false_argv[] = { "/usr/bin/false", NULL };
    rc = bs_os_run_capture(false_argv, 2000u, buf, sizeof(buf), &len);
    if (rc != 1 || len != 0u || buf[0] != '\0') {
        fprintf(stderr, "[FAIL] T2: false exit code rc=%d len=%zu\n", rc, len);
        return 1;
    }
    printf("[PASS] T2_STDOUT_TRUNC_EXITCODE\n");
    return 0;
}

static int test_timeout_kill(void) {
    char buf[32];
    size_t len = 0u;
    const char *sleep_argv[] = { "/bin/sleep", "5", NULL };
    uint64_t t0 = bs_os_uptime_ns();
    int rc = bs_os_run_capture(sleep_argv, 120u, buf, sizeof(buf), &len);
    uint64_t dt_ms = (bs_os_uptime_ns() - t0) / 1000000ull;
    if (rc != -2 || dt_ms > 1500ull) {
        fprintf(stderr, "[FAIL] T3: timeout rc=%d dt_ms=%llu\n", rc, (unsigned long long)dt_ms);
        return 1;
    }
    printf("[PASS] T3_TIMEOUT_SIGKILL_REAP (dt_ms=%llu)\n", (unsigned long long)dt_ms);
    return 0;
}

static int test_stdout_close_before_exit_and_timeout(void) {
    char buf[32];
    size_t len = 0u;
    const char *early_eof_argv[] = {
        "/bin/sh", "-c", "exec >/dev/null; /bin/sleep 0.08; exit 9", NULL
    };
    uint64_t t0 = bs_os_uptime_ns();
    int rc = bs_os_run_capture(early_eof_argv, 70000u, buf, sizeof(buf), &len);
    uint64_t dt_ms = (bs_os_uptime_ns() - t0) / 1000000ull;
    if (rc != 9 || dt_ms > 1500ull) {
        fprintf(stderr, "[FAIL] T4: early-EOF reap rc=%d dt_ms=%llu\n", rc, (unsigned long long)dt_ms);
        return 1;
    }

    const char *early_eof_hang[] = {
        "/bin/sh", "-c", "exec >/dev/null; /bin/sleep 5", NULL
    };
    t0 = bs_os_uptime_ns();
    rc = bs_os_run_capture(early_eof_hang, 120u, buf, sizeof(buf), &len);
    dt_ms = (bs_os_uptime_ns() - t0) / 1000000ull;
    if (rc != -2 || dt_ms > 1500ull) {
        fprintf(stderr, "[FAIL] T4: early-EOF timeout rc=%d dt_ms=%llu\n", rc, (unsigned long long)dt_ms);
        return 1;
    }
    printf("[PASS] T4_CAPTURE_KQUEUE_REAP (dt_ms=%llu)\n", (unsigned long long)dt_ms);
    return 0;
}

static int test_fast_exit_no_kevent_stall(void) {
    char buf[32];
    size_t len = 0u;
    const char *true_argv[] = { "/usr/bin/true", NULL };
    uint64_t t0 = bs_os_uptime_ns();
    for (int i = 0; i < 40; i++) {
        int rc = bs_os_run_capture(true_argv, 15000u, buf, sizeof(buf), &len);
        if (rc != 0) {
            fprintf(stderr, "[FAIL] T5: iter %d rc=%d\n", i, rc);
            return 1;
        }
    }
    uint64_t dt_ms = (bs_os_uptime_ns() - t0) / 1000000ull;
    if (dt_ms > 5000ull) {
        fprintf(stderr, "[FAIL] T5: 40 fast exits stalled dt_ms=%llu (XNU EVFILT_PROC ESRCH race)\n",
                (unsigned long long)dt_ms);
        return 1;
    }
    printf("[PASS] T5_FAST_EXIT_NO_KEVENT_STALL (40 runs in %llu ms)\n", (unsigned long long)dt_ms);
    return 0;
}

int main(void) {
    int fails = 0;
    fails += test_invalid_args();
    fails += test_stdout_and_exit_codes();
    fails += test_timeout_kill();
    fails += test_stdout_close_before_exit_and_timeout();
    fails += test_fast_exit_no_kevent_stall();
    printf("BS_BELLOWS_OS_CAPTURE: fails=%d\n", fails);
    return fails ? 1 : 0;
}
