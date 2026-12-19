#include "bs_bellows_mem_ops.h"
/*
 * Blacksmith/wine/tests/test_bs_wine_gdi_window.c
 * Real x86_64 Win32 GDI E2E test verifying wineblacksmith.so -> bs_forge_ingress.so
 * -> Forge "gdi.v1" (Metal 4 GPU) -> native macOS bs_surface_window pipeline:
 *   1. RegisterClassExW + CreateWindowExW("Blacksmith GDI Test")
 *   2. ShowWindow + UpdateWindow (WM_PAINT -> FillRect with solid color)
 *   3. GetDC + FillRect + ReleaseDC + RedrawWindow (forces window_surface flush)
 *   4. SetWindowTextW("Blacksmith GDI Renamed")
 *   5. MoveWindow (move + resize)
 *   6. Real Win32 cursor & ClipCursor & ShowCursor E2E through wineblacksmith.so:
 *      - 32-bit ARGB cursor, 32-bit zero-alpha + 1bpp AND mask cursor,
 *        monochrome AND+XOR cursor, blank monochrome cursor, SetCursor(NULL),
 *        ClipCursor(1x1 LOCK / 480x300 WINDOW / NULL NONE), ShowCursor(FALSE/TRUE)
 *   7. WM_SYSCOMMAND(SC_CLOSE) -> WM_CLOSE + DestroyWindow + clean exit
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>

static int g_saw_close = 0;

static LRESULT CALLBACK test_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            HBRUSH br = CreateSolidBrush(RGB(40, 140, 240));
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, br);
            DeleteObject(br);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE:
            g_saw_close++;
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static HCURSOR make_color_cursor(uint32_t hx, uint32_t hy, int with_alpha) {
    BITMAPINFO bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = 4;
    bi.bmiHeader.biHeight      = -4;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP hcol = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hcol || !bits) return NULL;
    uint8_t *p = (uint8_t *)bits;
    bs_mem_zero(NULL, p, 4u * 4u * 4u);
    if (with_alpha) {
        p[0] = 255u; p[3] = 128u; /* BGRA with real alpha */
    } else {
        p[2] = 255u;              /* R=255, alpha=0 (Enshrouded pattern) */
        p[2 * 4u + 1u] = 200u;    /* G=200, alpha=0 */
    }
    /* 1-bpp AND mask (4x4, 2B/row aligned to WORD for CreateBitmap) */
    uint16_t mask_rows[4] = { 0x0060u, 0x00FFu, 0x00FFu, 0x00FFu };
    HBITMAP hmsk = CreateBitmap(4, 4, 1, 1, mask_rows);
    ICONINFO ii;
    bs_mem_zero(NULL, &ii, sizeof(ii));
    ii.fIcon    = FALSE;
    ii.xHotspot = hx;
    ii.yHotspot = hy;
    ii.hbmMask  = hmsk;
    ii.hbmColor = hcol;
    HCURSOR hc = CreateIconIndirect(&ii);
    if (hmsk) DeleteObject(hmsk);
    DeleteObject(hcol);
    return hc;
}

static HCURSOR make_mono_cursor(int blank) {
    /* Monochrome cursor: hbmColor == NULL, hbmMask is 4x8 (top 4 rows AND, bottom 4 rows XOR) */
    uint16_t rows[8];
    for (int i = 0; i < 4; i++) rows[i] = 0xFFFFu; /* AND = 1 (transparent) */
    for (int i = 4; i < 8; i++) rows[i] = 0x0000u; /* XOR = 0 */
    if (!blank) {
        rows[0] = 0x0030u; /* AND row 0: opaque pixels at x=0,1 */
        rows[4] = 0x0050u; /* XOR row 0: white/invert pixels */
    }
    HBITMAP hmsk = CreateBitmap(4, 8, 1, 1, rows);
    ICONINFO ii;
    bs_mem_zero(NULL, &ii, sizeof(ii));
    ii.fIcon    = FALSE;
    ii.xHotspot = blank ? 0u : 1u;
    ii.yHotspot = blank ? 0u : 1u;
    ii.hbmMask  = hmsk;
    ii.hbmColor = NULL;
    HCURSOR hc = CreateIconIndirect(&ii);
    if (hmsk) DeleteObject(hmsk);
    return hc;
}

static void pump_msgs(void) {
    MSG msg;
    for (int i = 0; i < 32 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); i++) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static int run_cursor_and_clip_e2e(HWND hwnd) {
    HCURSOR c_argb  = make_color_cursor(0u, 0u, 1);
    HCURSOR c_za    = make_color_cursor(1u, 2u, 0);
    HCURSOR c_mono  = make_mono_cursor(0);
    HCURSOR c_blank = make_mono_cursor(1);
    if (!c_argb || !c_za || !c_mono || !c_blank) {
        fprintf(stderr, "[FAIL] CreateIconIndirect returned NULL (%p %p %p %p)\n",
                (void *)c_argb, (void *)c_za, (void *)c_mono, (void *)c_blank);
        return 1;
    }

    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    SetFocus(hwnd);
    SetCursorPos(240, 180);
    pump_msgs();

    SetCursor(c_argb);  pump_msgs();
    SetCursor(c_za);    pump_msgs();
    SetCursor(NULL);    pump_msgs();
    SetCursor(c_mono);  pump_msgs();
    SetCursor(c_blank); pump_msgs();

    RECT r_lock = { 240, 180, 241, 181 };
    RECT r_win  = { 180, 140, 660, 440 };
    RECT got_l = { 0 }, got_w = { 0 }, got_n = { 0 };
    HWND desk = GetDesktopWindow();
    if (!ClipCursor(&r_lock)) { fprintf(stderr, "[FAIL] ClipCursor(lock)\n"); return 1; }
    (void)GetClipCursor(&got_l);
    SendMessageW(desk, WM_NULL, 0, 0); pump_msgs();
    if (!ClipCursor(&r_win))  { fprintf(stderr, "[FAIL] ClipCursor(win)\n"); return 1; }
    (void)GetClipCursor(&got_w);
    SendMessageW(desk, WM_NULL, 0, 0); pump_msgs();
    if (!ClipCursor(NULL))    { fprintf(stderr, "[FAIL] ClipCursor(NULL)\n"); return 1; }
    (void)GetClipCursor(&got_n);
    SendMessageW(desk, WM_NULL, 0, 0); pump_msgs();
    if (got_l.right - got_l.left != 1 || got_l.bottom - got_l.top != 1 ||
        got_w.right - got_w.left != 480 || got_w.bottom - got_w.top != 300 ||
        got_n.right - got_n.left < 640) {
        fprintf(stderr, "[FAIL] GetClipCursor mismatch lock=(%ldx%ld) win=(%ldx%ld) none=(%ldx%ld)\n",
                (long)(got_l.right - got_l.left), (long)(got_l.bottom - got_l.top),
                (long)(got_w.right - got_w.left), (long)(got_w.bottom - got_w.top),
                (long)(got_n.right - got_n.left), (long)(got_n.bottom - got_n.top));
        return 1;
    }

    while (ShowCursor(FALSE) >= 0) {}
    CURSORINFO ci_hid;
    bs_mem_zero(NULL, &ci_hid, sizeof(ci_hid));
    ci_hid.cbSize = sizeof(ci_hid);
    (void)GetCursorInfo(&ci_hid);
    (void)ClipCursor(NULL);
    SendMessageW(desk, WM_NULL, 0, 0); pump_msgs();
    while (ShowCursor(TRUE) < 0) {}
    SetCursor(c_argb);
    (void)ClipCursor(NULL);
    SendMessageW(desk, WM_NULL, 0, 0); pump_msgs();

    DestroyCursor(c_blank);
    DestroyCursor(c_mono);
    DestroyCursor(c_za);
    DestroyCursor(c_argb);
    return ((ci_hid.flags & CURSOR_SHOWING) == 0u) ? 0 : 1;
}

int main(void) {
    HINSTANCE hinst = GetModuleHandleW(NULL);

    WNDCLASSEXW wc;
    bs_mem_zero(NULL, &wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = test_wndproc;
    wc.hInstance     = hinst;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"BlacksmithGdiTestClass";
    if (!RegisterClassExW(&wc)) {
        fprintf(stderr, "[FAIL] RegisterClassExW err=%lu\n", (unsigned long)GetLastError());
        return 1;
    }

    HWND hwnd = CreateWindowExW(
        0,
        L"BlacksmithGdiTestClass",
        L"Blacksmith GDI Test",
        WS_OVERLAPPEDWINDOW,
        120, 100, 360, 240,
        NULL, NULL, hinst, NULL);
    if (!hwnd) {
        fprintf(stderr, "[FAIL] CreateWindowExW err=%lu\n", (unsigned long)GetLastError());
        return 1;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    /* Explicit GDI paint + flush */
    HDC hdc = GetDC(hwnd);
    if (hdc) {
        HBRUSH br = CreateSolidBrush(RGB(20, 200, 90));
        RECT r = { 16, 16, 160, 120 };
        FillRect(hdc, &r, br);
        DeleteObject(br);
        ReleaseDC(hwnd, hdc);
    }
    RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);

    SetWindowTextW(hwnd, L"Blacksmith GDI Renamed");
    MoveWindow(hwnd, 180, 140, 480, 300, TRUE);
    UpdateWindow(hwnd);

    if (run_cursor_and_clip_e2e(hwnd) != 0) {
        fprintf(stderr, "[FAIL] run_cursor_and_clip_e2e\n");
        DestroyWindow(hwnd);
        return 1;
    }

    PostMessageW(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
    MSG msg;
    for (int i = 0; i < 32 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); i++) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_saw_close == 0) {
        fprintf(stderr, "[FAIL] WM_SYSCOMMAND(SC_CLOSE) did not deliver WM_CLOSE\n");
        DestroyWindow(hwnd);
        return 1;
    }

    DestroyWindow(hwnd);
    UnregisterClassW(L"BlacksmithGdiTestClass", hinst);

    printf("WINE_GDI_WINDOW_CLIENT_OK: hwnd=%p close=%d\n", (void *)hwnd, g_saw_close);
    fflush(stdout);
    return 0;
}
