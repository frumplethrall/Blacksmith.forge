/*
 * Blacksmith/bellows/tests/test_bs_bellows_ipc.c
 * Real-boundary tests for Bellows AF_UNIX sockets, SCM_RIGHTS SHM, and kqueue poller.
 */
#include "bs_bellows_ipc.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int test_poller_wake_drains_cleanly(void) {
    bs_ipc_poller_t *p = bs_ipc_poller_create();
    if (!p) {
        fprintf(stderr, "[FAIL] T1: bs_ipc_poller_create failed\n");
        return 1;
    }
    bs_ipc_poller_wake(p);

    bs_ipc_event_t evs[4];
    int n1 = bs_ipc_poller_wait(p, evs, 4u, 200);
    if (n1 != 1 || evs[0].kind != BS_IPC_EV_WAKE) {
        fprintf(stderr, "[FAIL] T1: first wait expected 1 WAKE got n=%d kind=%d\n",
                n1, (n1 > 0) ? (int)evs[0].kind : -1);
        bs_ipc_poller_destroy(p);
        return 1;
    }

    /* Second wait with zero new wakes must time out (0), never re-fire WAKE in a spin */
    uint64_t t0 = bs_os_uptime_ns();
    int n2 = bs_ipc_poller_wait(p, evs, 4u, 25);
    uint64_t dt_ms = (bs_os_uptime_ns() - t0) / 1000000ull;
    bs_ipc_poller_destroy(p);
    if (n2 != 0 || dt_ms < 15ull) {
        fprintf(stderr, "[FAIL] T1: wake pipe not drained (n2=%d kind=%d dt_ms=%llu)\n",
                n2, (n2 > 0) ? (int)evs[0].kind : -1, (unsigned long long)dt_ms);
        return 1;
    }
    printf("[PASS] T1_IPC_POLLER_WAKE_DRAIN\n");
    return 0;
}

typedef struct wake_flood_ctx {
    bs_ipc_poller_t *poller;
    _Atomic uint32_t done;
} wake_flood_ctx_t;

static void wake_flood_worker(void *arg) {
    wake_flood_ctx_t *ctx = (wake_flood_ctx_t *)arg;
    /* Exceeds Darwin 16 KiB-64 KiB pipe capacity; blocking wake_pipe[1] deadlocks here. */
    for (uint32_t i = 0u; i < 80000u; i++) {
        bs_ipc_poller_wake(ctx->poller);
    }
    atomic_store_explicit(&ctx->done, 1u, memory_order_release);
}

static int test_poller_wake_nonblock_flood(void) {
    bs_ipc_poller_t *p = bs_ipc_poller_create();
    if (!p) return 1;

    wake_flood_ctx_t ctx = { p, 0u };
    bs_os_thread_t *thr = bs_os_thread_spawn(wake_flood_worker, &ctx);
    if (!thr) {
        bs_ipc_poller_destroy(p);
        return 1;
    }

    uint64_t t0 = bs_os_uptime_ns();
    int deadlocked = 0;
    while (atomic_load_explicit(&ctx.done, memory_order_acquire) == 0u) {
        if ((bs_os_uptime_ns() - t0) > 500000000ull) {
            deadlocked = 1;
            break;
        }
        bs_os_thread_yield();
    }
    if (deadlocked) {
        /* Drain poller so blocked writer can unblock and test can fail cleanly */
        bs_ipc_event_t evs[4];
        bs_ipc_poller_destroy(p);
        (void)evs;
        fprintf(stderr, "[FAIL] T2: bs_ipc_poller_wake blocked/deadlocked under flood\n");
        return 1;
    }
    bs_os_thread_join(thr);

    bs_ipc_event_t evs[4];
    int n1 = bs_ipc_poller_wait(p, evs, 4u, 200);
    int n2 = bs_ipc_poller_wait(p, evs, 4u, 15);
    bs_ipc_poller_destroy(p);
    if (n1 != 1 || evs[0].kind != BS_IPC_EV_WAKE || n2 != 0) {
        fprintf(stderr, "[FAIL] T2: post-flood drain failed (n1=%d n2=%d)\n", n1, n2);
        return 1;
    }
    printf("[PASS] T2_IPC_POLLER_WAKE_NONBLOCK_FLOOD\n");
    return 0;
}

static int test_socket_shm_and_poller_lifecycle(void) {
    char tmp[256], dir[384], sock[448];
    if (bs_os_user_temp_dir(tmp, sizeof(tmp)) != 0) (void)snprintf(tmp, sizeof(tmp), "/tmp");
    (void)snprintf(dir, sizeof(dir), "%s/bs_ipc_t3_%u", tmp, bs_os_pid());
    (void)snprintf(sock, sizeof(sock), "%s/t.sock", dir);
    (void)bs_os_remove_tree(dir);
    if (bs_os_mkdir_p(dir) != 0) return 1;

    bs_ipc_poller_t *p = bs_ipc_poller_create();
    bs_ipc_listener_t *srv = bs_ipc_listen(sock, 4u, 0600u);
    bs_ipc_shm_t *shm_tx = bs_ipc_shm_create(dir, 4096u);
    if (!p || !srv || !shm_tx || bs_ipc_poller_add_listener(p, srv, srv) != 0) {
        fprintf(stderr, "[FAIL] T3: setup failed\n");
        bs_ipc_shm_destroy(shm_tx);
        bs_ipc_listener_close(srv);
        bs_ipc_poller_destroy(p);
        (void)bs_os_remove_tree(dir);
        return 1;
    }
    uint32_t *tx_u32 = (uint32_t *)bs_ipc_shm_data(shm_tx);
    tx_u32[0] = 0xB1AC5F01u;

    bs_ipc_conn_t *cli = bs_ipc_connect(sock);
    bs_ipc_event_t evs[4];
    int na = cli ? bs_ipc_poller_wait(p, evs, 4u, 500) : -1;
    bs_ipc_conn_t *acc = (na == 1 && evs[0].kind == BS_IPC_EV_ACCEPT) ? bs_ipc_accept(srv) : NULL;
    int ok = (cli != NULL && acc != NULL && bs_ipc_poller_add_conn(p, acc, acc) == 0);

    uint32_t msg_tx = 0x12345678u, msg_rx = 0u;
    bs_ipc_fd_t *rx_fd = NULL;
    if (ok) {
        ok = (bs_ipc_send_all(cli, &msg_tx, sizeof(msg_tx), bs_ipc_shm_fd(shm_tx)) == 0);
    }
    if (ok) {
        int nr = bs_ipc_poller_wait(p, evs, 4u, 500);
        ok = (nr == 1 && evs[0].kind == BS_IPC_EV_READ &&
              bs_ipc_recv_all(acc, &msg_rx, sizeof(msg_rx), &rx_fd) == 0 &&
              msg_rx == msg_tx && rx_fd != NULL);
    }
    bs_ipc_shm_t *shm_rx = ok ? bs_ipc_shm_map_fd(rx_fd, 4096u, 0) : NULL;
    if (!ok && rx_fd) bs_ipc_fd_close(rx_fd);
    ok = ok && (shm_rx != NULL && ((const uint32_t *)bs_ipc_shm_data(shm_rx))[0] == 0xB1AC5F01u);

    bs_ipc_conn_close(cli);
    if (ok) {
        int ne = bs_ipc_poller_wait(p, evs, 4u, 500);
        ok = (ne == 1 && evs[0].kind == BS_IPC_EV_EOF);
    }

    bs_ipc_shm_destroy(shm_rx);
    bs_ipc_shm_destroy(shm_tx);
    bs_ipc_conn_close(acc);
    bs_ipc_listener_close(srv);
    bs_ipc_poller_destroy(p);
    (void)bs_os_remove_tree(dir);
    if (!ok) {
        fprintf(stderr, "[FAIL] T3: socket/SHM/SCM_RIGHTS/EOF lifecycle failed\n");
        return 1;
    }
    printf("[PASS] T3_IPC_SOCKET_SHM_SCM_RIGHTS\n");
    return 0;
}

int main(void) {
    int fails = 0;
    fails += test_poller_wake_drains_cleanly();
    fails += test_poller_wake_nonblock_flood();
    fails += test_socket_shm_and_poller_lifecycle();
    printf("BS_BELLOWS_IPC: fails=%d\n", fails);
    return fails ? 1 : 0;
}
