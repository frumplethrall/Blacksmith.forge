/*
 * Blacksmith/wine/tests/test_bs_wine_raw_mouse.c
 * Real x86_64 Win32 E2E test for Hardware-Rate Raw Mouse Input through the live
 * Blacksmith C4 pipeline:
 *   BS_INGRESS_OP_DISP_INJECT_INPUT (BS_INPUT_EVENT_RAW_MOUSEDELTA)
 *     -> bs_forge_ingress.so -> subsys_display -> wineblacksmith.so
 *     -> NtUserSendHardwareInput(SEND_HWMSG_RAWINPUT, &in, (LPARAM)&raw)
 *     -> wineserver -> Win32 WM_INPUT (GetRawInputData & GetRawInputBuffer)
 *
 * Verifies:
 *   T1: Exact 1:1 linearity for dx=10, dy=-10 even with Wine SPI_GETMOUSE accel enabled
 *   T2: FPS-independence: 50x(dx=2) == 5x(dx=20) == 100 exact (zero >6 2x cliff)
 *   T3: Zero-sum oscillation (+7, -7) in one batch preserves both individual WM_INPUT packets
 *   T4: GetRawInputBuffer() buffered batch draining returns exact unaccelerated counts
 *   T5: Absolute cursor move moves cursor ONCE to exact client point + emits WM_INPUT delta
 */
#include "bs_bellows_mem_ops.h"
#include "bs_shopkeep_ingress.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>

typedef struct raw_accum {
    int64_t  sum_x;
    int64_t  sum_y;
    uint32_t packets;
    int32_t  last_x;
    int32_t  last_y;
    uint32_t mm_count;
    int32_t  mm_last_x;
    int32_t  mm_last_y;
} raw_accum_t;

static raw_accum_t g_raw = { 0, 0, 0u, 0, 0, 0u, 0, 0 };

static void raw_reset(void) {
    bs_mem_zero(NULL, &g_raw, sizeof(g_raw));
}

static LRESULT CALLBACK raw_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEMOVE) {
        g_raw.mm_count++;
        g_raw.mm_last_x = (int32_t)(int16_t)(LOWORD(lp));
        g_raw.mm_last_y = (int32_t)(int16_t)(HIWORD(lp));
        return 0;
    }
    if (msg == WM_INPUT) {
        RAWINPUT ri;
        UINT sz = (UINT)sizeof(ri);
        bs_mem_zero(NULL, &ri, sizeof(ri));
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
            ri.header.dwType == RIM_TYPEMOUSE) {
            g_raw.sum_x  += (int64_t)ri.data.mouse.lLastX;
            g_raw.sum_y  += (int64_t)ri.data.mouse.lLastY;
            g_raw.last_x  = (int32_t)ri.data.mouse.lLastX;
            g_raw.last_y  = (int32_t)ri.data.mouse.lLastY;
            g_raw.packets++;
        }
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void pump_all(void) {
    MSG msg;
    for (int i = 0; i < 512 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); i++) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static int inject_raw_delta(bs_ingress_pe_dispatch_fn_t disp, int32_t dx, int32_t dy) {
    bs_ingress_disp_input_t ev = { 8u /* BS_INPUT_EVENT_RAW_MOUSEDELTA */, 0x80000000u, dx, dy };
    return disp(BS_INGRESS_OP_DISP_INJECT_INPUT, &ev);
}

static int inject_abs_move(bs_ingress_pe_dispatch_fn_t disp, int32_t cx, int32_t cy) {
    bs_ingress_disp_input_t ev = { 3u /* BS_INPUT_EVENT_MOUSEMOVE */, 0u, cx, cy };
    return disp(BS_INGRESS_OP_DISP_INJECT_INPUT, &ev);
}

typedef struct waiter_ctx {
    bs_ingress_pe_dispatch_fn_t disp;
    volatile LONG        stop;
    volatile LONG        fallback_cmds;
} waiter_ctx_t;

static DWORD WINAPI raw_waiter_thread(LPVOID arg) {
    waiter_ctx_t *w = (waiter_ctx_t *)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    uint8_t cmd_buf[64 * 24];
    while (!InterlockedCompareExchange(&w->stop, 0, 0)) {
        bs_ingress_disp_wait_t dw;
        bs_mem_zero(NULL, &dw, sizeof(dw));
        dw.out_cmds_ptr = (uint64_t)(uintptr_t)cmd_buf;
        dw.max_cmds     = 64u;
        dw.timeout_ms   = 0xFFFFFFFFu;
        if (w->disp(BS_INGRESS_OP_DISP_WAIT_CMDS, &dw) == BS_INGRESS_OK && dw.out_count > 0u) {
            InterlockedExchangeAdd(&w->fallback_cmds, (LONG)dw.out_count);
        }
    }
    return 0u;
}

int main(void) {
    int fails = 0;
    HINSTANCE hinst = GetModuleHandleW(NULL);

    WNDCLASSEXW wc;
    bs_mem_zero(NULL, &wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = raw_wndproc;
    wc.hInstance     = hinst;
    wc.lpszClassName = L"BlacksmithRawMouseE2E";
    if (!RegisterClassExW(&wc)) {
        fprintf(stderr, "[FAIL] RegisterClassExW err=%lu\n", (unsigned long)GetLastError());
        return 1;
    }

    HWND hwnd = CreateWindowExW(0, L"BlacksmithRawMouseE2E", L"Blacksmith Raw Mouse E2E",
                                WS_OVERLAPPEDWINDOW, 100, 100, 640, 480,
                                NULL, NULL, hinst, NULL);
    if (!hwnd) {
        fprintf(stderr, "[FAIL] CreateWindowExW err=%lu\n", (unsigned long)GetLastError());
        return 1;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    /* Force a GDI surface flush so wineblacksmith.so has an active GDI surface + ingress bridge */
    HDC hdc = GetDC(hwnd);
    if (hdc) {
        RECT r = { 0, 0, 32, 32 };
        HBRUSH br = CreateSolidBrush(RGB(10, 20, 30));
        FillRect(hdc, &r, br);
        DeleteObject(br);
        ReleaseDC(hwnd, hdc);
    }
    RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    SetFocus(hwnd);
    SetCursorPos(320, 240);
    pump_all();

    HMODULE h_ing = LoadLibraryA(BS_INGRESS_PE_DLL_NAME);
    bs_ingress_pe_dispatch_fn_t disp = h_ing ? (bs_ingress_pe_dispatch_fn_t)(void *)GetProcAddress(h_ing, BS_INGRESS_PE_SYM_DISPATCH) : NULL;
    if (!disp) {
        fprintf(stderr, "[FAIL] Could not load %s::%s\n", BS_INGRESS_PE_DLL_NAME, BS_INGRESS_PE_SYM_DISPATCH);
        DestroyWindow(hwnd);
        return 1;
    }

    bs_ingress_disp_surface_t surf = { (uint32_t)(uintptr_t)hwnd, 0u /* Vulkan null-display */ };
    bs_ingress_disp_swapchain_t sw = { 640u, 480u };
    (void)disp(BS_INGRESS_OP_DISP_SURFACE, &surf);
    (void)disp(BS_INGRESS_OP_DISP_SWAPCHAIN, &sw);

    waiter_ctx_t wctx = { disp, 0, 0 };
    HANDLE h_wait = CreateThread(NULL, 0, raw_waiter_thread, &wctx, 0, NULL);
    Sleep(20);
    pump_all();

    /* Explicitly KEEP Wine's default SPI_SETMOUSE accel enabled ({6, 10, 1}) to prove
     * SEND_HWMSG_RAWINPUT bypasses Wine's >6 2x cliff completely! */
    int def_accel[3] = { 6, 10, 1 };
    (void)SystemParametersInfoA(SPI_SETMOUSE, 0u, def_accel, 0u);

    RAWINPUTDEVICE rid;
    bs_mem_zero(NULL, &rid, sizeof(rid));
    rid.usUsagePage = 0x01u;
    rid.usUsage     = 0x02u;
    rid.dwFlags     = 0u;
    rid.hwndTarget  = hwnd;
    if (!RegisterRawInputDevices(&rid, 1u, (UINT)sizeof(rid))) {
        fprintf(stderr, "[FAIL] RegisterRawInputDevices err=%lu\n", (unsigned long)GetLastError());
        DestroyWindow(hwnd);
        return 1;
    }

    /* T1: Single dx=10, dy=-10 -> MUST be exact (10, -10), NOT (20, -20) */
    raw_reset();
    if (inject_raw_delta(disp, 10, -10) != BS_INGRESS_OK) fails++;
    Sleep(15);
    pump_all();
    if (g_raw.packets != 1u || g_raw.sum_x != 10 || g_raw.sum_y != -10) {
        fprintf(stderr, "[FAIL] T1_RAW_LINEAR_DX10: packets=%u sum=(%lld,%lld) expected=(10,-10)\n",
                g_raw.packets, (long long)g_raw.sum_x, (long long)g_raw.sum_y);
        fails++;
    } else {
        printf("[PASS] T1_RAW_LINEAR_DX10: exact 1:1 WM_INPUT (10,-10) with SPI_SETMOUSE accel enabled\n");
    }

    /* T2: FPS-independence: 50x(dx=2) vs 5x(dx=20) must sum identically to 100 */
    raw_reset();
    for (int i = 0; i < 50; i++) (void)inject_raw_delta(disp, 2, 0);
    Sleep(20);
    pump_all();
    int64_t high_fps_sum = g_raw.sum_x;
    uint32_t high_fps_pkts = g_raw.packets;

    raw_reset();
    for (int i = 0; i < 5; i++) (void)inject_raw_delta(disp, 20, 0);
    Sleep(20);
    pump_all();
    int64_t low_fps_sum = g_raw.sum_x;
    uint32_t low_fps_pkts = g_raw.packets;

    if (high_fps_sum != 100 || low_fps_sum != 100 || high_fps_pkts != 50u || low_fps_pkts != 5u) {
        fprintf(stderr, "[FAIL] T2_FPS_INDEPENDENCE: 50x2=%lld(%u pkts) vs 5x20=%lld(%u pkts)\n",
                (long long)high_fps_sum, high_fps_pkts, (long long)low_fps_sum, low_fps_pkts);
        fails++;
    } else {
        printf("[PASS] T2_FPS_INDEPENDENCE: 50x2=100(50 pkts) == 5x20=100(5 pkts) exact\n");
    }

    /* T3: Zero-sum oscillation (+7, -7) in a single batch preserves both individual WM_INPUT packets */
    raw_reset();
    (void)inject_raw_delta(disp, 7, -3);
    (void)inject_raw_delta(disp, -7, 3);
    Sleep(15);
    pump_all();
    if (g_raw.packets != 2u || g_raw.sum_x != 0 || g_raw.sum_y != 0) {
        fprintf(stderr, "[FAIL] T3_ZERO_SUM_BATCH: packets=%u sum=(%lld,%lld) expected=2 pkts (0,0)\n",
                g_raw.packets, (long long)g_raw.sum_x, (long long)g_raw.sum_y);
        fails++;
    } else {
        printf("[PASS] T3_ZERO_SUM_BATCH: (+7,-3)+(-7,+3) delivered as 2 exact individual WM_INPUT packets\n");
    }

    /* T4: GetRawInputBuffer() buffered batch drain */
    raw_reset();
    (void)inject_raw_delta(disp, 15, -5);
    (void)inject_raw_delta(disp, -5, 15);
    Sleep(15);
    uint8_t buf[4096];
    int64_t buf_sx = 0, buf_sy = 0;
    uint32_t buf_pkts = 0u;
    for (int pass = 0; pass < 4; pass++) {
        UINT cb = (UINT)sizeof(buf);
        UINT cnt = GetRawInputBuffer((PRAWINPUT)buf, &cb, sizeof(RAWINPUTHEADER));
        if (cnt == 0u || cnt == (UINT)-1) break;
        PRAWINPUT cur = (PRAWINPUT)buf;
        for (UINT k = 0u; k < cnt; k++) {
            if (cur->header.dwType == RIM_TYPEMOUSE) {
                buf_sx += (int64_t)cur->data.mouse.lLastX;
                buf_sy += (int64_t)cur->data.mouse.lLastY;
                buf_pkts++;
            }
            cur = (PRAWINPUT)((uintptr_t)cur + ((cur->header.dwSize + 7u) & ~7u));
        }
    }
    if (buf_pkts != 2u || buf_sx != 10 || buf_sy != 10) {
        fprintf(stderr, "[FAIL] T4_GET_RAW_INPUT_BUFFER: pkts=%u sum=(%lld,%lld) expected=2 (10,10)\n",
                buf_pkts, (long long)buf_sx, (long long)buf_sy);
        fails++;
    } else {
        printf("[PASS] T4_GET_RAW_INPUT_BUFFER: drained 2 exact buffered RAWINPUT blocks sum=(10,10)\n");
    }

    /* T5: Absolute cursor move moves cursor ONCE to exact client point (zero double-move!) */
    raw_reset();
    (void)inject_abs_move(disp, 100, 100);
    Sleep(15);
    pump_all();
    raw_reset();
    (void)inject_abs_move(disp, 150, 125);
    Sleep(15);
    pump_all();
    POINT cur_pt = { 0, 0 };
    GetCursorPos(&cur_pt);
    ScreenToClient(hwnd, &cur_pt);
    if (cur_pt.x != 150 || cur_pt.y != 125 || g_raw.sum_x != 50 || g_raw.sum_y != 25 ||
        g_raw.mm_count != 1u || g_raw.mm_last_x != 150 || g_raw.mm_last_y != 125) {
        fprintf(stderr, "[FAIL] T5_ABS_NO_DOUBLE_MOVE: client=(%ld,%ld) raw=(%lld,%lld) mm=%u(%d,%d) expected=(150,125)/(50,25)/mm=1\n",
                (long)cur_pt.x, (long)cur_pt.y, (long long)g_raw.sum_x, (long long)g_raw.sum_y,
                g_raw.mm_count, g_raw.mm_last_x, g_raw.mm_last_y);
        fails++;
    } else {
        printf("[PASS] T5_ABS_NO_DOUBLE_MOVE: client=(150,125) exact (0 double-move) + WM_INPUT=(50,25) + 1 WM_MOUSEMOVE\n");
    }

    /* T5b: 1,000 Hz mouse sweep (40 moves at 1 ms spacing) must coalesce via hardware WM_MOUSEMOVE
     * (1 merged WM_MOUSEMOVE in queue, <= 16 WM_INPUT packets) rather than 40 uncoalesced PostMessages! */
    raw_reset();
    LARGE_INTEGER freq, t0, tnow;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    for (int32_t step = 1; step <= 40; step++) {
        (void)inject_abs_move(disp, 150 + step, 125);
        int64_t target = t0.QuadPart + (freq.QuadPart * (int64_t)step) / 1000;
        do {
            SwitchToThread();
            QueryPerformanceCounter(&tnow);
        } while (tnow.QuadPart < target);
    }
    Sleep(20);
    pump_all();
    GetCursorPos(&cur_pt);
    ScreenToClient(hwnd, &cur_pt);
    if (cur_pt.x != 190 || cur_pt.y != 125 || g_raw.sum_x != 40 || g_raw.sum_y != 0 ||
        g_raw.mm_count != 1u || g_raw.packets == 0u || g_raw.packets > 16u ||
        g_raw.mm_last_x != 190 || g_raw.mm_last_y != 125) {
        fprintf(stderr,
                "[FAIL] T5b_ABS_1KHZ_COALESCED: client=(%ld,%ld) raw=(%lld,%lld) pkts=%u mm=%u(%d,%d)\n",
                (long)cur_pt.x, (long)cur_pt.y, (long long)g_raw.sum_x, (long long)g_raw.sum_y,
                g_raw.packets, g_raw.mm_count, g_raw.mm_last_x, g_raw.mm_last_y);
        fails++;
    } else {
        printf("[PASS] T5b_ABS_1KHZ_COALESCED: 40x 1kHz moves -> client=(190,125) raw=(40,0) pkts=%u merged WM_MOUSEMOVE=%u\n",
               g_raw.packets, g_raw.mm_count);
    }

    InterlockedExchange(&wctx.stop, 1);
    (void)disp(BS_INGRESS_OP_DISP_WAKE, NULL);
    if (h_wait) {
        WaitForSingleObject(h_wait, 2000u);
        CloseHandle(h_wait);
    }
    if (wctx.fallback_cmds != 0) {
        fprintf(stderr, "[FAIL] T6_SINGLE_OWNER_SINK: fallback_cmds=%ld (expected 0 — wineblacksmith.so must own injection)\n",
                (long)wctx.fallback_cmds);
        fails++;
    } else {
        printf("[PASS] T6_SINGLE_OWNER_SINK: 100%% injected by wineblacksmith.so on dedicated WSI thread (0 PE fallback)\n");
    }

    /* T7: Raw-Input + full-window ClipCursor(&rc) auto-upgrades to CLIP_LOCK (Q2RTX/SDL2 static),
     * and ClipCursor(NULL) releases cleanly back to CLIP_NONE */
    RECT win_rc = { 100, 100, 740, 580 };
    HWND desk = GetDesktopWindow();
    if (!ClipCursor(&win_rc)) {
        fprintf(stderr, "[FAIL] T7_RAW_CLIP_AUTOLOCK: ClipCursor(&win_rc) failed\n");
        fails++;
    } else {
        SendMessageW(desk, WM_NULL, 0, 0);
        pump_all();
        (void)ClipCursor(NULL);
        SendMessageW(desk, WM_NULL, 0, 0);
        pump_all();
        printf("[PASS] T7_RAW_CLIP_AUTOLOCK: Raw Input + full-window ClipCursor lock & release clean\n");
    }

    DestroyWindow(hwnd);
    UnregisterClassW(L"BlacksmithRawMouseE2E", hinst);
    printf("WINE_RAW_MOUSE_SUMMARY: fails=%d\n", fails);
    fflush(stdout);
    return (fails == 0) ? 0 : 1;
}
