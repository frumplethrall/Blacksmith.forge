/*
 * Blacksmith/wine/drv/src/bs_drv_input.c
 * Sealed Wine 11.23 input consumer for wineblacksmith.so.
 *
 * Single authoritative Win32 hardware input injector for Blacksmith C4:
 *   - For Vulkan games, invoked directly on the dedicated THREAD_PRIORITY_HIGHEST
 *     Win32 input thread via bs_wine_unixlib_set_hw_input_sink() (FPS-decoupled).
 *   - For GDI-only Win32 apps without a dedicated waiter, drains Forge "display.v1"
 *     commands during pProcessEvents.
 *
 * ZERO Metal, Objective-C, AppKit, or Forge internal headers.
 */
#include "bs_drv_input.h"
#include "bs_drv_display.h"
#include "bs_drv_gdi_bridge.h"
#include "bs_abi_ingress_wire.h"
#include "bs_bellows_mem_ops.h"
#include "wine/server.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

#define BS_DRV_INPUT_BATCH_CAP     64u
#define BS_DRV_INPUT_MAX_PASSES    4u
#define BS_DRV_CURSOR_SYNC_INT_NS  (100ull * 1000000ull)

typedef struct bs_drv_input_state {
    pthread_mutex_t lock;
    HWND            active_hwnd;
    uint64_t        last_cursor_sync_ns;
    int             wake_rd, wake_wr, wake_pending, key_inited;
    pthread_key_t   queue_fd_key;
} bs_drv_input_state_t;

static bs_drv_input_state_t g_input_state = {
    PTHREAD_MUTEX_INITIALIZER, NULL, 0ull, -1, -1, 0, 0, 0
};

void bs_drv_input_init_wake(void) {
    pthread_mutex_lock(&g_input_state.lock);
    int fds[2] = { -1, -1 };
    if (g_input_state.wake_rd < 0 && pipe(fds) == 0) {
        for (int i = 0; i < 2; i++) {
            (void)fcntl(fds[i], F_SETFL, O_NONBLOCK);
            (void)fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        }
        if (!g_input_state.key_inited && pthread_key_create(&g_input_state.queue_fd_key, NULL) == 0)
            g_input_state.key_inited = 1;
        g_input_state.wake_rd      = fds[0];
        g_input_state.wake_wr      = fds[1];
        g_input_state.wake_pending = 0;
    }
    pthread_mutex_unlock(&g_input_state.lock);
}

void bs_drv_input_shutdown_wake(void) {
    pthread_mutex_lock(&g_input_state.lock);
    int wr = g_input_state.wake_wr;
    int rd = g_input_state.wake_rd;
    g_input_state.wake_wr      = -1;
    g_input_state.wake_rd      = -1;
    g_input_state.wake_pending = 0;
    if (g_input_state.key_inited) {
        (void)pthread_key_delete(g_input_state.queue_fd_key);
        g_input_state.key_inited = 0;
    }
    if (wr >= 0) close(wr);
    if (rd >= 0) close(rd);
    pthread_mutex_unlock(&g_input_state.lock);
}

void bs_drv_input_on_cmd_wake(void) {
    pthread_mutex_lock(&g_input_state.lock);
    if (g_input_state.wake_wr >= 0 && !g_input_state.wake_pending) {
        g_input_state.wake_pending = 1;
        uint8_t b = 1u;
        (void)write(g_input_state.wake_wr, &b, 1u);
    }
    pthread_mutex_unlock(&g_input_state.lock);
}

void bs_drv_input_ensure_queue_fd(void) {
    int dup_rd = -1;
    pthread_mutex_lock(&g_input_state.lock);
    if (g_input_state.key_inited && g_input_state.wake_rd >= 0 &&
        pthread_getspecific(g_input_state.queue_fd_key) == NULL) {
        dup_rd = dup(g_input_state.wake_rd);
        if (dup_rd >= 0) (void)fcntl(dup_rd, F_SETFD, FD_CLOEXEC);
    }
    pthread_mutex_unlock(&g_input_state.lock);
    if (dup_rd < 0) return;

    HANDLE handle = NULL;
    int ok = (wine_server_fd_to_handle(dup_rd, GENERIC_READ | SYNCHRONIZE, 0, &handle) == 0);
    close(dup_rd);
    if (!ok) return;

    NTSTATUS status;
    SERVER_START_REQ(set_queue_fd) {
        req->handle = wine_server_obj_handle(handle);
        status = wine_server_call(req);
    } SERVER_END_REQ;
    NtClose(handle);
    if (status == STATUS_SUCCESS) {
        pthread_mutex_lock(&g_input_state.lock);
        if (g_input_state.key_inited) {
            (void)pthread_setspecific(g_input_state.queue_fd_key, (void *)(uintptr_t)1u);
        }
        pthread_mutex_unlock(&g_input_state.lock);
    }
}

typedef void (*bs_drv_cmd_fn_t)(const bs_display_cmd_t *cmd, HWND *active_hwnd);

static void drv_cmd_attach(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    /* Win32 HWND handles are 32-bit values, sign-extended on 64-bit (matching bs_vk_wsi_win32.c). */
    *active_hwnd = (HWND)(intptr_t)(int32_t)cmd->a;
}

static void drv_cmd_send_key(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    INPUT in;
    (void)bs_mem_zero(NULL, &in, sizeof(in));
    in.type       = INPUT_KEYBOARD;
    in.ki.wVk     = (WORD)cmd->a;
    in.ki.wScan   = (WORD)cmd->b;
    in.ki.dwFlags = (DWORD)cmd->c;
    NtUserSendHardwareInput(*active_hwnd, 0, &in, 0);
}

static void drv_cmd_post_msg(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    if (*active_hwnd) {
        NtUserPostMessage(*active_hwnd, cmd->a, (WPARAM)cmd->b, (LPARAM)(uintptr_t)cmd->c);
    }
}

static void drv_cmd_cursor_to(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    POINT pt = { cmd->x, cmd->y };
    int gdi_mode = (*active_hwnd && !bs_drv_gdi_has_dedicated_waiter());
    int32_t wx = 0, wy = 0;
    if (gdi_mode && bs_drv_gdi_get_window_origin(*active_hwnd, &wx, &wy)) {
        pt.x = wx + cmd->x;
        pt.y = wy + cmd->y;
    } else if (*active_hwnd) {
        NtUserClientToScreen(*active_hwnd, &pt);
    }
    int32_t raw_dx = (int32_t)cmd->b;
    int32_t raw_dy = (int32_t)cmd->c;
    if (raw_dx != 0 || raw_dy != 0 || gdi_mode) {
        INPUT in;
        struct raw_mouse raw;
        (void)bs_mem_zero(NULL, &in, sizeof(in));
        (void)bs_mem_zero(NULL, &raw, sizeof(raw));
        in.type        = INPUT_MOUSE;
        in.mi.dwFlags  = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE | MOUSEEVENTF_MOVE_NOCOALESCE;
        in.mi.dx       = pt.x;
        in.mi.dy       = pt.y;
        if (raw_dx != 0 || raw_dy != 0) {
            raw.count      = 1u;
            raw.data[0].x  = raw_dx;
            raw.data[0].y  = raw_dy;
            NtUserSendHardwareInput(*active_hwnd, SEND_HWMSG_RAWINPUT, &in, (LPARAM)&raw);
        } else {
            NtUserSendHardwareInput(*active_hwnd, 0, &in, 0);
        }
        return;
    }
    NtUserSetCursorPos(pt.x, pt.y);
}

static void drv_cmd_cursor_to_batch(const bs_display_cmd_t *cmds, uint32_t count, HWND hwnd) {
    if (!cmds || count == 0u) return;
    if (count == 1u) {
        drv_cmd_cursor_to(&cmds[0], &hwnd);
        return;
    }
    bs_display_cmd_t merged = cmds[count - 1u];
    int64_t sum_dx = 0, sum_dy = 0;
    for (uint32_t i = 0u; i < count; i++) {
        sum_dx += (int32_t)cmds[i].b;
        sum_dy += (int32_t)cmds[i].c;
    }
    merged.b = (uint32_t)(int32_t)sum_dx;
    merged.c = (uint32_t)(int32_t)sum_dy;
    drv_cmd_cursor_to(&merged, &hwnd);
}

static void drv_cmd_send_raw_mouse_batch(const bs_display_cmd_t *cmds, uint32_t count, HWND hwnd) {
    if (!cmds || count == 0u) return;
    uint32_t i = 0u;
    while (i < count) {
        struct raw_mouse raw;
        (void)bs_mem_zero(NULL, &raw, sizeof(raw));
        int32_t sum_dx = 0, sum_dy = 0;
        while (i < count && raw.count < 64u) {
            raw.data[raw.count].x = cmds[i].x;
            raw.data[raw.count].y = cmds[i].y;
            sum_dx += cmds[i].x;
            sum_dy += cmds[i].y;
            raw.count++;
            i++;
        }
        INPUT in;
        (void)bs_mem_zero(NULL, &in, sizeof(in));
        in.type       = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_MOVE_NOCOALESCE;
        in.mi.dx      = sum_dx;
        in.mi.dy      = sum_dy;
        NtUserSendHardwareInput(hwnd, SEND_HWMSG_RAWINPUT, &in, (LPARAM)&raw);
    }
}

static void drv_cmd_send_raw_mouse(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    drv_cmd_send_raw_mouse_batch(cmd, 1u, *active_hwnd);
}

static void drv_cmd_send_mouse(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    INPUT in;
    (void)bs_mem_zero(NULL, &in, sizeof(in));
    in.type         = INPUT_MOUSE;
    in.mi.dwFlags   = (DWORD)cmd->a;
    if (in.mi.dwFlags & MOUSEEVENTF_MOVE) {
        /* Wine 11.23 accum_mouse_motion() holds pure MOUSEEVENTF_MOVE in thread-local
         * info->mouse_motion until MOUSEEVENTF_MOVE_NOCOALESCE or a discrete event arrives. */
        in.mi.dwFlags |= MOUSEEVENTF_MOVE_NOCOALESCE;
    }
    in.mi.mouseData = (DWORD)cmd->b;
    in.mi.dx        = cmd->x;
    in.mi.dy        = cmd->y;
    NtUserSendHardwareInput(*active_hwnd, 0, &in, 0);
}

static void drv_cmd_post_input(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    if (*active_hwnd) {
        LPARAM lp = MAKELPARAM((uint16_t)cmd->x, (uint16_t)cmd->y);
        NtUserPostMessage(*active_hwnd, cmd->a, (WPARAM)cmd->b, lp);
    }
}

static void drv_cmd_post_wheel(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    if (*active_hwnd) {
        POINT pt = { cmd->x, cmd->y };
        NtUserClientToScreen(*active_hwnd, &pt);
        LPARAM lp = MAKELPARAM((uint16_t)pt.x, (uint16_t)pt.y);
        NtUserPostMessage(*active_hwnd, WM_MOUSEWHEEL, (WPARAM)cmd->b, lp);
    }
}

static void drv_cmd_set_foreground(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    (void)cmd;
    if (*active_hwnd) NtUserSetForegroundWindow(*active_hwnd);
}

static void drv_cmd_set_focus(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    (void)cmd;
    if (*active_hwnd) NtUserSetFocus(*active_hwnd);
}

static const bs_drv_cmd_fn_t k_drv_cmd_ops[] = {
    [BS_DISPLAY_OP_ATTACH]         = drv_cmd_attach,
    [BS_DISPLAY_OP_SEND_KEY]       = drv_cmd_send_key,
    [BS_DISPLAY_OP_POST_KEY]       = drv_cmd_post_msg,
    [BS_DISPLAY_OP_SEND_MOUSE]     = drv_cmd_send_mouse,
    [BS_DISPLAY_OP_CURSOR_TO]      = drv_cmd_cursor_to,
    [BS_DISPLAY_OP_POST_INPUT]     = drv_cmd_post_input,
    [BS_DISPLAY_OP_POST_INPUT_RAW] = drv_cmd_post_msg,
    [BS_DISPLAY_OP_POST_WHEEL]     = drv_cmd_post_wheel,
    [BS_DISPLAY_OP_POST_TOP]       = drv_cmd_post_msg,
    [BS_DISPLAY_OP_SET_FOREGROUND] = drv_cmd_set_foreground,
    [BS_DISPLAY_OP_SET_FOCUS]      = drv_cmd_set_focus,
    [BS_DISPLAY_OP_SEND_RAW_MOUSE] = drv_cmd_send_raw_mouse,
};

void bs_drv_input_apply_cmd(const bs_display_cmd_t *cmd, HWND *active_hwnd) {
    if (!cmd || !active_hwnd) return;
    uint32_t n = (uint32_t)(sizeof(k_drv_cmd_ops) / sizeof(k_drv_cmd_ops[0]));
    if (cmd->op < n && k_drv_cmd_ops[cmd->op]) {
        k_drv_cmd_ops[cmd->op](cmd, active_hwnd);
    }
}

static void drv_maybe_sync_cursor_info(void) {
    uint64_t now_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_lock(&g_input_state.lock);
    int need_sync = (now_ns >= g_input_state.last_cursor_sync_ns + BS_DRV_CURSOR_SYNC_INT_NS) ? 1 : 0;
    if (need_sync) g_input_state.last_cursor_sync_ns = now_ns;
    pthread_mutex_unlock(&g_input_state.lock);
    if (need_sync) bs_drv_sync_cursor_info();
}

uint32_t bs_drv_input_inject_batch(const void *cmds_ptr, uint32_t count) {
    if (!cmds_ptr || count == 0u) return 0u;
    const bs_display_cmd_t *cmds = (const bs_display_cmd_t *)cmds_ptr;

    pthread_mutex_lock(&g_input_state.lock);
    HWND cur = g_input_state.active_hwnd;
    pthread_mutex_unlock(&g_input_state.lock);

    int attached = 0;
    for (uint32_t i = 0u; i < count; ) {
        if (cmds[i].op == BS_DISPLAY_OP_SEND_RAW_MOUSE) {
            uint32_t run = 1u;
            while (i + run < count && cmds[i + run].op == BS_DISPLAY_OP_SEND_RAW_MOUSE) {
                run++;
            }
            drv_cmd_send_raw_mouse_batch(&cmds[i], run, cur);
            i += run;
            continue;
        }
        if (cmds[i].op == BS_DISPLAY_OP_CURSOR_TO) {
            uint32_t run = 1u;
            while (i + run < count && cmds[i + run].op == BS_DISPLAY_OP_CURSOR_TO) {
                run++;
            }
            drv_cmd_cursor_to_batch(&cmds[i], run, cur);
            i += run;
            continue;
        }
        if (cmds[i].op == BS_DISPLAY_OP_ATTACH) attached = 1;
        bs_drv_input_apply_cmd(&cmds[i], &cur);
        i++;
    }

    if (attached) {
        pthread_mutex_lock(&g_input_state.lock);
        g_input_state.active_hwnd = cur;
        pthread_mutex_unlock(&g_input_state.lock);
    }
    drv_maybe_sync_cursor_info();
    return count;
}

BOOL bs_drv_process_events(DWORD mask) {
    (void)mask;
    drv_maybe_sync_cursor_info();
    int has_fd = 0;
    pthread_mutex_lock(&g_input_state.lock);
    has_fd = (g_input_state.key_inited && g_input_state.wake_rd >= 0 &&
              pthread_getspecific(g_input_state.queue_fd_key) != NULL);
    if (has_fd) {
        uint8_t sink[64];
        while (read(g_input_state.wake_rd, sink, sizeof(sink)) > 0) {}
        g_input_state.wake_pending = 0;
    }
    pthread_mutex_unlock(&g_input_state.lock);
    if (!bs_drv_gdi_has_active_surfaces() || bs_drv_gdi_has_dedicated_waiter()) {
        return has_fd ? TRUE : FALSE;
    }

    bs_display_cmd_t batch[BS_DRV_INPUT_BATCH_CAP];
    uint32_t more = 0u;
    for (uint32_t pass = 0u; pass < BS_DRV_INPUT_MAX_PASSES; pass++) {
        bs_ingress_disp_drain_t dr;
        (void)bs_mem_zero(NULL, &dr, sizeof(dr));
        dr.out_cmds_ptr = (uint64_t)(uintptr_t)batch;
        dr.max_cmds     = BS_DRV_INPUT_BATCH_CAP;
        if (bs_drv_gdi_dispatch_ingress(BS_INGRESS_OP_DISP_DRAIN_CMDS, &dr) != BS_INGRESS_OK ||
            dr.out_count == 0u) break;
        (void)bs_drv_input_inject_batch(batch, dr.out_count);
        more = (dr.out_count == BS_DRV_INPUT_BATCH_CAP) ? 1u : 0u;
        if (!more) break;
    }
    return (!more && has_fd) ? TRUE : FALSE;
}
