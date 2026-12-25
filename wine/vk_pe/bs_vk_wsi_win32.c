/*
 * Blacksmith/wine/vk_pe/bs_vk_wsi_win32.c
 * Win32 PE implementation of bs_vk_wsi.h: HWND input relay, VK_KHR_win32_surface,
 * process-shared Wine singleton lifecycle, trace/diag logging, and DllMain detach.
 */
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>

#include "bs_vk_wsi.h"
#include "bs_vk_os.h"
#include "bs_abi_display_cmd_wire.h"
#include "bs_bellows_mem_ops.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Win32 Process-Singleton & Trace/Diag Logging (Wine PE only)
 * ============================================================================ */
static SRWLOCK                  g_vk_singleton_lock = SRWLOCK_INIT;
static SRWLOCK                  g_vk_create_lock    = SRWLOCK_INIT;
static void                    *g_shared_inst       = NULL;
static int                      g_shared_inst_refs  = 0;
static void                    *g_active_inst       = NULL;
static bs_vk_wsi_detach_inst_fn g_detach_inst_fn    = NULL;
static INIT_ONCE                g_vk_trace_once     = INIT_ONCE_STATIC_INIT;
static SRWLOCK                  g_vk_trace_lock     = SRWLOCK_INIT;
static FILE                    *g_vk_trace_fp       = NULL;
static FILE                    *g_vk_diag_fp        = NULL;

static BOOL CALLBACK wsi_trace_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    char path[512];
    if (bs_vk_os_getenv("MTLF_VK_TRACE", path, sizeof(path))) {
        FILE *fp = fopen(path, "w");
        if (fp) setvbuf(fp, NULL, _IONBF, 0);
        __atomic_store_n(&g_vk_trace_fp, fp, __ATOMIC_RELEASE);
    }
    if (bs_vk_os_getenv("MTLF_VK_DIAG_PATH", path, sizeof(path))) {
        FILE *fp = fopen(path, "w");
        if (fp) setvbuf(fp, NULL, _IONBF, 0);
        __atomic_store_n(&g_vk_diag_fp, fp, __ATOMIC_RELEASE);
    }
    return TRUE;
}

void bs_vk_wsi_trace_init_once(void) {
    (void)InitOnceExecuteOnce(&g_vk_trace_once, wsi_trace_init_cb, NULL, NULL);
}

int bs_vk_wsi_diag_enabled(void) {
    return __atomic_load_n(&g_vk_diag_fp, __ATOMIC_ACQUIRE) != NULL ? 1 : 0;
}

void bs_vk_wsi_tracef(const char *fmt, ...) {
    if (__builtin_expect(!fmt || !__atomic_load_n(&g_vk_trace_fp, __ATOMIC_ACQUIRE), 1)) return;
    AcquireSRWLockShared(&g_vk_trace_lock);
    FILE *fp = __atomic_load_n(&g_vk_trace_fp, __ATOMIC_ACQUIRE);
    if (fp) {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(fp, fmt, ap);
        fputc('\n', fp);
        va_end(ap);
    }
    ReleaseSRWLockShared(&g_vk_trace_lock);
}

void bs_vk_wsi_diagf(const char *fmt, ...) {
    if (__builtin_expect(!fmt || !__atomic_load_n(&g_vk_diag_fp, __ATOMIC_ACQUIRE), 1)) return;
    AcquireSRWLockShared(&g_vk_trace_lock);
    FILE *fp = __atomic_load_n(&g_vk_diag_fp, __ATOMIC_ACQUIRE);
    if (fp) {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(fp, fmt, ap);
        fputc('\n', fp);
        va_end(ap);
    }
    ReleaseSRWLockShared(&g_vk_trace_lock);
}

#define VK_TRACE(...) bs_vk_wsi_tracef(__VA_ARGS__)

/* ============================================================================
 * Display relay. Forge's display subsystem (patrons/patron_display) decides what the game's window receives and
 * queues finished Win32 commands drained via bs_vk_client_drain_display_cmds(). The relay carries each one out as
 * written: it finds the surface's top-level window and its input window (the nearest enabled one, since engines
 * put the swapchain on a disabled child viewport) and calls the Win32 function the command names.
 * Keyboard commands run on their own thread, so a game's slow low-level keyboard hook (1.5-21 ms mid-frame,
 * 2 s during level loads) never holds up the mouse.
 * ============================================================================ */
typedef BOOL (WINAPI *vk_pfn_PostMessageW_t)(HWND, UINT, WPARAM, LPARAM);
typedef UINT (WINAPI *vk_pfn_SendInput_t)(UINT, LPINPUT, int);
typedef BOOL (WINAPI *vk_pfn_SetCursorPos_t)(int, int);
typedef BOOL (WINAPI *vk_pfn_ClientToScreen_t)(HWND, LPPOINT);
typedef int  (WINAPI *vk_pfn_MapWindowPoints_t)(HWND, HWND, LPPOINT, UINT);
typedef BOOL (WINAPI *vk_pfn_SetForegroundWindow_t)(HWND);
typedef HWND (WINAPI *vk_pfn_SetFocus_t)(HWND);
typedef BOOL (WINAPI *vk_pfn_IsWindow_t)(HWND);
typedef BOOL (WINAPI *vk_pfn_IsWindowEnabled_t)(HWND);
typedef BOOL (WINAPI *vk_pfn_GetClientRect_t)(HWND, LPRECT);
typedef HWND (WINAPI *vk_pfn_GetParent_t)(HWND);
typedef HWND (WINAPI *vk_pfn_GetAncestor_t)(HWND, UINT);
typedef LONG (WINAPI *vk_pfn_GetWindowLongA_t)(HWND, int);
typedef LONG (WINAPI *vk_pfn_SetWindowLongA_t)(HWND, int, LONG);
typedef BOOL (WINAPI *vk_pfn_SetLayeredWindowAttributes_t)(HWND, COLORREF, BYTE, DWORD);
typedef DWORD (WINAPI *vk_pfn_GetWindowThreadProcessId_t)(HWND, LPDWORD);
typedef BOOL (WINAPI *vk_pfn_GetGUIThreadInfo_t)(DWORD, PGUITHREADINFO);
typedef HWND (WINAPI *vk_pfn_GetForegroundWindow_t)(void);
typedef BOOL (WINAPI *vk_pfn_AttachThreadInput_t)(DWORD, DWORD, BOOL);
typedef BOOL (WINAPI *vk_pfn_GetKeyboardState_t)(PBYTE);
typedef BOOL (WINAPI *vk_pfn_SetKeyboardState_t)(LPBYTE);
typedef int  (*vk_pfn_SDL_GetRelMouse_t)(void);

/* Ghosting a winemac.drv window: alpha 0 makes it invisible and click-through, WS_EX_NOACTIVATE keeps it from
 * activating. Without WS_EX_TRANSPARENT, so WindowFromPoint still finds the game's HWND inside Wine. */
#define VK_RELAY_GHOST_EXSTYLE ((LONG)(WS_EX_LAYERED | WS_EX_NOACTIVATE))
#define VK_RELAY_KBD_CAP       256u

typedef struct vk_relay {
    INIT_ONCE init_once;
    HWND      surface;
    HWND     top;
    HWND     input;
    HWND     ghost_async_hwnd;
    DWORD    attached_src_tid;
    DWORD    attached_ui_tid;
    vk_pfn_PostMessageW_t               pPostMessageW;
    vk_pfn_SendInput_t                  pSendInput;
    vk_pfn_SetCursorPos_t               pSetCursorPos;
    vk_pfn_ClientToScreen_t             pClientToScreen;
    vk_pfn_MapWindowPoints_t            pMapWindowPoints;
    vk_pfn_SetForegroundWindow_t        pSetForegroundWindow;
    vk_pfn_SetFocus_t                   pSetFocus;
    vk_pfn_IsWindow_t                   pIsWindow;
    vk_pfn_IsWindowEnabled_t            pIsWindowEnabled;
    vk_pfn_GetClientRect_t              pGetClientRect;
    vk_pfn_GetParent_t                  pGetParent;
    vk_pfn_GetAncestor_t                pGetAncestor;
    vk_pfn_GetWindowLongA_t             pGetWindowLongA;
    vk_pfn_SetWindowLongA_t             pSetWindowLongA;
    vk_pfn_SetLayeredWindowAttributes_t pSetLayeredWindowAttributes;
    vk_pfn_GetWindowThreadProcessId_t   pGetWindowThreadProcessId;
    vk_pfn_GetGUIThreadInfo_t           pGetGUIThreadInfo;
    vk_pfn_GetForegroundWindow_t        pGetForegroundWindow;
    vk_pfn_AttachThreadInput_t          pAttachThreadInput;
    vk_pfn_GetKeyboardState_t           pGetKeyboardState;
    vk_pfn_SetKeyboardState_t           pSetKeyboardState;
    vk_pfn_SDL_GetRelMouse_t            pSDL_GetRelMouse;
    HANDLE            kbd_thread;
    HANDLE            kbd_wake_ev;
    HANDLE            kbd_space_ev;
    volatile LONG     kbd_stop;
    volatile uint32_t kbd_head;
    volatile uint32_t kbd_tail;
    bs_display_cmd_t  kbd_ring[VK_RELAY_KBD_CAP];
} vk_relay_t;

static BOOL CALLBACK vk_relay_init_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)ctx;
    vk_relay_t *r = (vk_relay_t *)param;
    HMODULE u32 = GetModuleHandleA("user32.dll");
    if (!u32) u32 = LoadLibraryA("user32.dll");
    if (!u32) return TRUE;
    r->pPostMessageW               = (vk_pfn_PostMessageW_t)(void *)GetProcAddress(u32, "PostMessageW");
    r->pSendInput                  = (vk_pfn_SendInput_t)(void *)GetProcAddress(u32, "SendInput");
    r->pSetCursorPos               = (vk_pfn_SetCursorPos_t)(void *)GetProcAddress(u32, "SetCursorPos");
    r->pClientToScreen             = (vk_pfn_ClientToScreen_t)(void *)GetProcAddress(u32, "ClientToScreen");
    r->pMapWindowPoints            = (vk_pfn_MapWindowPoints_t)(void *)GetProcAddress(u32, "MapWindowPoints");
    r->pSetForegroundWindow        = (vk_pfn_SetForegroundWindow_t)(void *)GetProcAddress(u32, "SetForegroundWindow");
    r->pSetFocus                   = (vk_pfn_SetFocus_t)(void *)GetProcAddress(u32, "SetFocus");
    r->pIsWindow                   = (vk_pfn_IsWindow_t)(void *)GetProcAddress(u32, "IsWindow");
    r->pIsWindowEnabled            = (vk_pfn_IsWindowEnabled_t)(void *)GetProcAddress(u32, "IsWindowEnabled");
    r->pGetClientRect              = (vk_pfn_GetClientRect_t)(void *)GetProcAddress(u32, "GetClientRect");
    r->pGetParent                  = (vk_pfn_GetParent_t)(void *)GetProcAddress(u32, "GetParent");
    r->pGetAncestor                = (vk_pfn_GetAncestor_t)(void *)GetProcAddress(u32, "GetAncestor");
    r->pGetWindowLongA             = (vk_pfn_GetWindowLongA_t)(void *)GetProcAddress(u32, "GetWindowLongA");
    r->pSetWindowLongA             = (vk_pfn_SetWindowLongA_t)(void *)GetProcAddress(u32, "SetWindowLongA");
    r->pSetLayeredWindowAttributes =
        (vk_pfn_SetLayeredWindowAttributes_t)(void *)GetProcAddress(u32, "SetLayeredWindowAttributes");
    r->pGetWindowThreadProcessId   =
        (vk_pfn_GetWindowThreadProcessId_t)(void *)GetProcAddress(u32, "GetWindowThreadProcessId");
    r->pGetGUIThreadInfo           = (vk_pfn_GetGUIThreadInfo_t)(void *)GetProcAddress(u32, "GetGUIThreadInfo");
    r->pGetForegroundWindow        = (vk_pfn_GetForegroundWindow_t)(void *)GetProcAddress(u32, "GetForegroundWindow");
    r->pAttachThreadInput          = (vk_pfn_AttachThreadInput_t)(void *)GetProcAddress(u32, "AttachThreadInput");
    r->pGetKeyboardState           = (vk_pfn_GetKeyboardState_t)(void *)GetProcAddress(u32, "GetKeyboardState");
    r->pSetKeyboardState           = (vk_pfn_SetKeyboardState_t)(void *)GetProcAddress(u32, "SetKeyboardState");
    /* Disable Wine's legacy SPI_SETMOUSE 2x acceleration threshold for PE SendInput fallback. */
    int no_accel[3] = { 0, 0, 0 };
    (void)SystemParametersInfoA(SPI_SETMOUSE, 0u, no_accel, 0u);
    return TRUE;
}

static void vk_relay_init(vk_relay_t *r) {
    if (r) (void)InitOnceExecuteOnce(&r->init_once, vk_relay_init_once_cb, r, NULL);
}

static HWND vk_relay_hwnd(uint32_t h) {
    return (HWND)(intptr_t)(int32_t)h; /* Win32 handles are 32-bit values, sign-extended on 64-bit */
}

static HWND vk_relay_resolve_input(const vk_relay_t *r, HWND start) {
    HWND cur = start;
    for (int depth = 0; depth < 16 && cur; depth++) {
        int disabled = 0;
        if (r->pIsWindowEnabled && !r->pIsWindowEnabled(cur)) disabled = 1;
        else if (r->pGetWindowLongA && (r->pGetWindowLongA(cur, GWL_STYLE) & WS_DISABLED)) disabled = 1;
        if (!disabled) return cur;
        HWND par = r->pGetParent ? r->pGetParent(cur) : NULL;
        if (!par || par == cur) break;
        if (r->pIsWindow && !r->pIsWindow(par)) break;
        cur = par;
    }
    return cur ? cur : (r->top ? r->top : start);
}

static HWND vk_relay_input(vk_relay_t *r) {
    HWND ih = __atomic_load_n(&r->input, __ATOMIC_ACQUIRE);
    if (ih && (!r->pIsWindow || r->pIsWindow(ih))) return ih;
    HWND sh = __atomic_load_n(&r->surface, __ATOMIC_ACQUIRE);
    if (sh && (!r->pIsWindow || r->pIsWindow(sh))) {
        HWND resolved = vk_relay_resolve_input(r, sh);
        __atomic_store_n(&r->input, resolved, __ATOMIC_RELEASE);
        return resolved;
    }
    return __atomic_load_n(&r->top, __ATOMIC_ACQUIRE);
}

static HWND vk_relay_top(const vk_relay_t *r) {
    HWND t = __atomic_load_n(&r->top, __ATOMIC_ACQUIRE);
    return t ? t : __atomic_load_n(&r->surface, __ATOMIC_ACQUIRE);
}

static POINT vk_relay_point_in(const vk_relay_t *r, HWND target, int32_t x, int32_t y) {
    POINT pt = { (LONG)x, (LONG)y };
    if (target && r->surface && target != r->surface && r->pMapWindowPoints) {
        r->pMapWindowPoints(r->surface, target, &pt, 1u);
    }
    return pt;
}

typedef struct vk_relay_ghost_arg {
    HWND                                hwnd;
    vk_pfn_SetWindowLongA_t             pSetWindowLongA;
    vk_pfn_GetWindowLongA_t             pGetWindowLongA;
    vk_pfn_SetLayeredWindowAttributes_t pSetLayeredWindowAttributes;
} vk_relay_ghost_arg_t;

static DWORD WINAPI vk_relay_ghost_thread(LPVOID p) {
    vk_relay_ghost_arg_t *a = (vk_relay_ghost_arg_t *)p;
    if (!a) return 0u;
    LONG ex = a->pGetWindowLongA(a->hwnd, GWL_EXSTYLE);
    if ((ex & VK_RELAY_GHOST_EXSTYLE) != VK_RELAY_GHOST_EXSTYLE) {
        a->pSetWindowLongA(a->hwnd, GWL_EXSTYLE, ex | VK_RELAY_GHOST_EXSTYLE);
        a->pSetLayeredWindowAttributes(a->hwnd, 0, 0, LWA_ALPHA);
    }
    bs_mem_host_free(NULL, a);
    return 0u;
}

/* From a thread that does not own the window (a render thread inside vkCreateWin32SurfaceKHR while the UI
 * thread waits on it), the style change goes to a short-lived worker so it never deadlocks on a cross-thread
 * SendMessage. */
static void vk_relay_ghost(vk_relay_t *r) {
    HWND hwnd = vk_relay_top(r);
    if (!hwnd || !r->pIsWindow || !r->pIsWindow(hwnd)) return;
    if (!r->pGetWindowLongA || !r->pSetWindowLongA || !r->pSetLayeredWindowAttributes) return;
    LONG ex = r->pGetWindowLongA(hwnd, GWL_EXSTYLE);
    if ((ex & VK_RELAY_GHOST_EXSTYLE) == VK_RELAY_GHOST_EXSTYLE) return;
    DWORD tid = r->pGetWindowThreadProcessId ? r->pGetWindowThreadProcessId(hwnd, NULL) : 0u;
    if (tid != 0u && tid != GetCurrentThreadId()) {
        if (r->ghost_async_hwnd == hwnd) return;
        r->ghost_async_hwnd = hwnd;
        vk_relay_ghost_arg_t *a = (vk_relay_ghost_arg_t *)bs_mem_host_alloc(NULL, sizeof(*a), 16u);
        if (!a) return;
        a->hwnd                        = hwnd;
        a->pSetWindowLongA             = r->pSetWindowLongA;
        a->pGetWindowLongA             = r->pGetWindowLongA;
        a->pSetLayeredWindowAttributes = r->pSetLayeredWindowAttributes;
        HANDLE ht = CreateThread(NULL, 0, vk_relay_ghost_thread, a, 0, NULL);
        if (ht) CloseHandle(ht);
        else bs_mem_host_free(NULL, a);
        return;
    }
    r->pSetWindowLongA(hwnd, GWL_EXSTYLE, ex | VK_RELAY_GHOST_EXSTYLE);
    r->pSetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
}

/* Wine routes a SendInput key to the game when its foreground window and focus are the game's. */
static int vk_relay_wine_routes_keys(const vk_relay_t *r, HWND tgt, HWND top) {
    if (!tgt || !r->pGetWindowThreadProcessId || !r->pGetGUIThreadInfo) return 0;
    HWND fg      = r->pGetForegroundWindow ? r->pGetForegroundWindow() : NULL;
    HWND fg_root = (fg && r->pGetAncestor) ? r->pGetAncestor(fg, GA_ROOT) : fg;
    if (!fg || !(fg == tgt || fg == top || fg_root == top)) return 0;
    DWORD ui_tid = r->pGetWindowThreadProcessId(tgt, NULL);
    if (ui_tid == 0u) return 0;
    GUITHREADINFO gti;
    (void)bs_mem_zero(NULL, &gti, sizeof(gti));
    gti.cbSize = (DWORD)sizeof(gti);
    if (!r->pGetGUIThreadInfo(ui_tid, &gti) || !gti.hwndFocus) return 0;
    HWND froot = r->pGetAncestor ? r->pGetAncestor(gti.hwndFocus, GA_ROOT) : gti.hwndFocus;
    return (gti.hwndFocus == tgt || gti.hwndFocus == top || froot == top) ? 1 : 0;
}

static void vk_relay_key_now(vk_relay_t *r, const bs_display_cmd_t *c) {
    if (c->op == BS_DISPLAY_OP_SEND_KEY) {
        if (!r->pSendInput) return;
        INPUT ki;
        (void)bs_mem_zero(NULL, &ki, sizeof(ki));
        ki.type       = INPUT_KEYBOARD;
        ki.ki.wVk     = (WORD)c->a;
        ki.ki.wScan   = (WORD)c->b;
        ki.ki.dwFlags = (DWORD)c->c;
        r->pSendInput(1u, &ki, (int)sizeof(ki));
        return;
    }
    HWND tgt = vk_relay_input(r);
    HWND top = vk_relay_top(r);
    if (!tgt || !r->pPostMessageW || vk_relay_wine_routes_keys(r, tgt, top)) return;
    DWORD ui_tid = r->pGetWindowThreadProcessId ? r->pGetWindowThreadProcessId(tgt, NULL) : 0u;
    DWORD my_tid = GetCurrentThreadId();
    int attach_needed = (ui_tid != 0u && ui_tid != my_tid && r->pAttachThreadInput &&
                         (r->attached_src_tid != my_tid || r->attached_ui_tid != ui_tid));
    if (attach_needed) {
        if (r->attached_src_tid == my_tid && r->attached_ui_tid != 0u) {
            (void)r->pAttachThreadInput(my_tid, r->attached_ui_tid, FALSE);
            r->attached_src_tid = 0u;
            r->attached_ui_tid  = 0u;
        }
        if (r->pAttachThreadInput(my_tid, ui_tid, TRUE)) {
            r->attached_src_tid = my_tid;
            r->attached_ui_tid  = ui_tid;
        }
    }
    BYTE kst[256];
    if (r->pGetKeyboardState && r->pSetKeyboardState && r->pGetKeyboardState(kst)) {
        BYTE vk  = (BYTE)c->x;
        BYTE gvk = (BYTE)c->b;
        if ((uint32_t)c->y & BS_DISPLAY_KEYSTATE_DOWN) {
            kst[vk]  |= 0x80u;
            kst[gvk] |= 0x80u;
        }
        if ((uint32_t)c->y & BS_DISPLAY_KEYSTATE_UP) kst[vk] &= (BYTE)~0x80u;
        if ((uint32_t)c->y & BS_DISPLAY_KEYSTATE_GENERIC_UP) kst[gvk] &= (BYTE)~0x80u;
        r->pSetKeyboardState(kst);
    }
    r->pPostMessageW(tgt, (UINT)c->a, (WPARAM)c->b, (LPARAM)(DWORD)c->c);
}

static DWORD WINAPI vk_relay_kbd_thread_main(LPVOID arg) {
    vk_relay_t *r = (vk_relay_t *)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    while (!__atomic_load_n(&r->kbd_stop, __ATOMIC_ACQUIRE)) {
        uint32_t tail = __atomic_load_n(&r->kbd_tail, __ATOMIC_RELAXED);
        uint32_t head = __atomic_load_n(&r->kbd_head, __ATOMIC_ACQUIRE);
        if (tail != head) {
            bs_display_cmd_t c = r->kbd_ring[tail & (VK_RELAY_KBD_CAP - 1u)];
            __atomic_store_n(&r->kbd_tail, tail + 1u, __ATOMIC_RELEASE);
            if (r->kbd_space_ev) SetEvent(r->kbd_space_ev);
            vk_relay_key_now(r, &c);
            continue;
        }
        WaitForSingleObject(r->kbd_wake_ev, INFINITE);
    }
    DWORD my_tid = GetCurrentThreadId();
    if (r->pAttachThreadInput && r->attached_src_tid == my_tid && r->attached_ui_tid != 0u) {
        (void)r->pAttachThreadInput(my_tid, r->attached_ui_tid, FALSE);
        r->attached_src_tid = 0u;
        r->attached_ui_tid  = 0u;
    }
    return 0u;
}

static void vk_relay_start_kbd_thread(vk_relay_t *r) {
    if (r->kbd_thread) return;
    vk_relay_init(r);
    __atomic_store_n(&r->kbd_stop, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&r->kbd_head, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&r->kbd_tail, 0u, __ATOMIC_RELAXED);
    if (!r->kbd_wake_ev) r->kbd_wake_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!r->kbd_space_ev) r->kbd_space_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (r->kbd_wake_ev) r->kbd_thread = CreateThread(NULL, 0, vk_relay_kbd_thread_main, r, 0, NULL);
}

static int vk_relay_stop_kbd_thread(vk_relay_t *r) {
    int clean = 1;
    if (r->kbd_thread) {
        __atomic_store_n(&r->kbd_stop, 1, __ATOMIC_RELEASE);
        if (r->kbd_wake_ev) SetEvent(r->kbd_wake_ev);
        DWORD wr = WaitForSingleObject(r->kbd_thread, 3000u);
        if (wr != WAIT_OBJECT_0) clean = 0;
        CloseHandle(r->kbd_thread);
        r->kbd_thread = NULL;
    }
    if (clean && r->kbd_wake_ev) { CloseHandle(r->kbd_wake_ev); r->kbd_wake_ev = NULL; }
    if (clean && r->kbd_space_ev) { CloseHandle(r->kbd_space_ev); r->kbd_space_ev = NULL; }
    return clean;
}

static void vk_relay_key(vk_relay_t *r, const bs_display_cmd_t *c) {
    if (r->kbd_thread) {
        for (int attempt = 0; attempt < 2; attempt++) {
            uint32_t head = __atomic_load_n(&r->kbd_head, __ATOMIC_RELAXED);
            uint32_t tail = __atomic_load_n(&r->kbd_tail, __ATOMIC_ACQUIRE);
            if ((head - tail) < VK_RELAY_KBD_CAP) {
                r->kbd_ring[head & (VK_RELAY_KBD_CAP - 1u)] = *c;
                __atomic_store_n(&r->kbd_head, head + 1u, __ATOMIC_RELEASE);
                SetEvent(r->kbd_wake_ev);
                return;
            }
            SetEvent(r->kbd_wake_ev);
            if (attempt == 0 && r->kbd_space_ev) (void)WaitForSingleObject(r->kbd_space_ev, 50u);
        }
        return;
    }
    vk_relay_key_now(r, c);
}

static void vk_relay_attach(vk_relay_t *r, const bs_display_cmd_t *c) {
    HWND hwnd = vk_relay_hwnd(c->a);
    if (!hwnd) return;
    HWND top = r->pGetAncestor ? r->pGetAncestor(hwnd, GA_ROOT) : hwnd;
    HWND resolved_top = (top && r->pIsWindow && r->pIsWindow(top)) ? top : hwnd;
    __atomic_store_n(&r->surface, hwnd, __ATOMIC_RELEASE);
    __atomic_store_n(&r->top, resolved_top, __ATOMIC_RELEASE);
    __atomic_store_n(&r->input, vk_relay_resolve_input(r, hwnd), __ATOMIC_RELEASE);
}

static void vk_relay_send_mouse(vk_relay_t *r, const bs_display_cmd_t *c) {
    if (!r->pSendInput) return;
    INPUT mi;
    (void)bs_mem_zero(NULL, &mi, sizeof(mi));
    mi.type         = INPUT_MOUSE;
    mi.mi.dx        = (LONG)c->x;
    mi.mi.dy        = (LONG)c->y;
    mi.mi.mouseData = (DWORD)c->b;
    mi.mi.dwFlags   = (DWORD)c->a;
    r->pSendInput(1u, &mi, (int)sizeof(mi));
}

static void vk_relay_send_raw_mouse(vk_relay_t *r, const bs_display_cmd_t *c) {
    if (!r->pSendInput) return;
    INPUT mi;
    (void)bs_mem_zero(NULL, &mi, sizeof(mi));
    mi.type       = INPUT_MOUSE;
    mi.mi.dx      = (LONG)c->x;
    mi.mi.dy      = (LONG)c->y;
    mi.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_MOVE_NOCOALESCE;
    r->pSendInput(1u, &mi, (int)sizeof(mi));
}

static void vk_relay_cursor_to(vk_relay_t *r, const bs_display_cmd_t *c) {
    POINT pt = { (LONG)c->x, (LONG)c->y };
    if (r->surface && r->pClientToScreen && r->pSetCursorPos && r->pClientToScreen(r->surface, &pt)) {
        r->pSetCursorPos((int)pt.x, (int)pt.y);
    }
}

static void vk_relay_post_input(vk_relay_t *r, const bs_display_cmd_t *c) {
    HWND tgt = vk_relay_input(r);
    if (!tgt || !r->pPostMessageW) return;
    POINT pt = vk_relay_point_in(r, tgt, c->x, c->y);
    r->pPostMessageW(tgt, (UINT)c->a, (WPARAM)c->b, MAKELPARAM(pt.x, pt.y));
}

static void vk_relay_post_input_raw(vk_relay_t *r, const bs_display_cmd_t *c) {
    HWND tgt = vk_relay_input(r);
    if (tgt && r->pPostMessageW) r->pPostMessageW(tgt, (UINT)c->a, (WPARAM)c->b, (LPARAM)(DWORD)c->c);
}

static void vk_relay_post_wheel(vk_relay_t *r, const bs_display_cmd_t *c) {
    HWND tgt = vk_relay_input(r);
    if (!tgt || !r->pPostMessageW) return;
    POINT pt = vk_relay_point_in(r, tgt, c->x, c->y);
    if (r->pClientToScreen) r->pClientToScreen(tgt, &pt);
    r->pPostMessageW(tgt, WM_MOUSEWHEEL, (WPARAM)c->b, MAKELPARAM(pt.x, pt.y));
}

static void vk_relay_post_top(vk_relay_t *r, const bs_display_cmd_t *c) {
    HWND top = vk_relay_top(r);
    if (top && r->pPostMessageW) r->pPostMessageW(top, (UINT)c->a, (WPARAM)c->b, (LPARAM)(DWORD)c->c);
}

static void vk_relay_set_foreground(vk_relay_t *r, const bs_display_cmd_t *c) {
    (void)c;
    HWND top = vk_relay_top(r);
    if (top && r->pSetForegroundWindow && (!r->pIsWindow || r->pIsWindow(top))) r->pSetForegroundWindow(top);
}

static void vk_relay_set_focus(vk_relay_t *r, const bs_display_cmd_t *c) {
    (void)c;
    HWND tgt = vk_relay_input(r);
    if (tgt && r->pSetFocus) r->pSetFocus(tgt);
}

static void vk_relay_ghost_cmd(vk_relay_t *r, const bs_display_cmd_t *c) {
    (void)c;
    vk_relay_ghost(r);
}

typedef void (*vk_relay_op_fn_t)(vk_relay_t *r, const bs_display_cmd_t *c);

static const vk_relay_op_fn_t k_vk_relay_ops[] = {
    [BS_DISPLAY_OP_ATTACH]         = vk_relay_attach,
    [BS_DISPLAY_OP_SEND_KEY]       = vk_relay_key,
    [BS_DISPLAY_OP_POST_KEY]       = vk_relay_key,
    [BS_DISPLAY_OP_SEND_MOUSE]     = vk_relay_send_mouse,
    [BS_DISPLAY_OP_CURSOR_TO]      = vk_relay_cursor_to,
    [BS_DISPLAY_OP_POST_INPUT]     = vk_relay_post_input,
    [BS_DISPLAY_OP_POST_INPUT_RAW] = vk_relay_post_input_raw,
    [BS_DISPLAY_OP_POST_WHEEL]     = vk_relay_post_wheel,
    [BS_DISPLAY_OP_POST_TOP]       = vk_relay_post_top,
    [BS_DISPLAY_OP_SET_FOREGROUND] = vk_relay_set_foreground,
    [BS_DISPLAY_OP_SET_FOCUS]      = vk_relay_set_focus,
    [BS_DISPLAY_OP_GHOST]          = vk_relay_ghost_cmd,
    [BS_DISPLAY_OP_SEND_RAW_MOUSE] = vk_relay_send_raw_mouse,
};

static void vk_relay_run(vk_relay_t *r, const bs_display_cmd_t *c) {
    vk_relay_init(r);
    uint32_t n = (uint32_t)(sizeof(k_vk_relay_ops) / sizeof(k_vk_relay_ops[0]));
    if (c->op < n && k_vk_relay_ops[c->op]) k_vk_relay_ops[c->op](r, c);
}

/* ============================================================================
 * Opaque Win32 WSI / Display Controller
 * ============================================================================ */
struct bs_vk_wsi {
    bs_vk_client_t   *cli;
    int               force_headless;
    HWND              hwnd;
    vk_relay_t        relay;
    HANDLE            in_thread;
    volatile int32_t  in_thread_stop;
    int               thread_timed_out;
    bs_vk_rmutex_t    in_cs;
    int               in_cs_init;
};

static void wsi_send_surface(bs_vk_wsi_t *wsi, HWND hwnd) {
    if (!wsi || !wsi->cli) return;
    uint32_t facts = wsi->force_headless ? BS_DISPLAY_FACT_HEADLESS : 0u;
    if (GetModuleHandleA("winemac.drv") || GetModuleHandleA("winemac.dll")) facts |= BS_DISPLAY_FACT_WINEMAC;
    HMODULE sdl = GetModuleHandleA("SDL2.dll");
    if (sdl) {
        facts |= BS_DISPLAY_FACT_SDL;
        wsi->relay.pSDL_GetRelMouse =
            (vk_pfn_SDL_GetRelMouse_t)(void *)GetProcAddress(sdl, "SDL_GetRelativeMouseMode");
    }
    bs_vk_client_disp_surface(wsi->cli, (uint32_t)(uintptr_t)hwnd, facts);
}

static uint64_t wsi_pump_host_events(bs_vk_wsi_t *wsi) {
    if (!wsi || !wsi->cli) return 0ull;
    uint64_t handled = 0ull;
    bs_display_cmd_t cmds[64];
    for (;;) {
        uint32_t n = bs_vk_client_disp_drain(wsi->cli, cmds, 64u);
        if (n == 0u) break;
        for (uint32_t i = 0u; i < n; i++) {
            vk_relay_run(&wsi->relay, &cmds[i]);
        }
        handled += n;
        if (n < 64u) break;
    }
    return handled;
}

static DWORD WINAPI wsi_input_thread_main(LPVOID arg) {
    bs_vk_wsi_t *wsi = (bs_vk_wsi_t *)arg;
    if (!wsi) return 0u;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    bs_display_cmd_t cmds[64];
    while (!__atomic_load_n(&wsi->in_thread_stop, __ATOMIC_ACQUIRE)) {
        int n = bs_vk_client_disp_wait(wsi->cli, cmds, 64u, 0xFFFFFFFFu);
        if (n < 0) break;
        for (uint32_t i = 0u; i < (uint32_t)n; i++) {
            vk_relay_run(&wsi->relay, &cmds[i]);
        }
    }
    return 0u;
}

static void wsi_start_input_thread(bs_vk_wsi_t *wsi) {
    if (!wsi || wsi->force_headless || !wsi->hwnd || !wsi->cli || wsi->thread_timed_out) return;
    if (wsi->in_cs_init) bs_vk_rmutex_lock(&wsi->in_cs);
    if (!__atomic_load_n(&wsi->in_thread, __ATOMIC_ACQUIRE)) {
        vk_relay_start_kbd_thread(&wsi->relay);
        __atomic_store_n(&wsi->in_thread_stop, 0, __ATOMIC_RELEASE);
        HANDLE th = CreateThread(NULL, 0, wsi_input_thread_main, wsi, 0, NULL);
        __atomic_store_n(&wsi->in_thread, th, __ATOMIC_RELEASE);
    }
    if (wsi->in_cs_init) bs_vk_rmutex_unlock(&wsi->in_cs);
}

static int wsi_stop_input_threads(bs_vk_wsi_t *wsi) {
    if (!wsi) return 1;
    HANDLE th = NULL;
    if (wsi->in_cs_init) bs_vk_rmutex_lock(&wsi->in_cs);
    __atomic_store_n(&wsi->in_thread_stop, 1, __ATOMIC_RELEASE);
    th = __atomic_exchange_n(&wsi->in_thread, NULL, __ATOMIC_ACQ_REL);
    if (wsi->in_cs_init) bs_vk_rmutex_unlock(&wsi->in_cs);

    int clean = 1;
    if (th) {
        bs_vk_client_disp_wake(wsi->cli);
        DWORD wr = WaitForSingleObject(th, 3000u);
        if (wr != WAIT_OBJECT_0) {
            wsi->thread_timed_out = 1;
            clean = 0;
        }
        CloseHandle(th);
    }
    if (!vk_relay_stop_kbd_thread(&wsi->relay)) {
        wsi->thread_timed_out = 1;
        clean = 0;
    }
    return (clean && !wsi->thread_timed_out) ? 1 : 0;
}

bs_vk_wsi_t *bs_vk_wsi_create(bs_vk_client_t *cli, int force_headless) {
    bs_vk_wsi_t *wsi = (bs_vk_wsi_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*wsi));
    if (!wsi) return NULL;
    if (cli) bs_vk_client_retain(cli);
    wsi->cli            = cli;
    wsi->force_headless = force_headless;
    InitOnceInitialize(&wsi->relay.init_once);
    bs_vk_rmutex_init(&wsi->in_cs);
    wsi->in_cs_init     = 1;
    return wsi;
}

void bs_vk_wsi_mark_stopped(bs_vk_wsi_t *wsi) {
    if (!wsi) return;
    __atomic_store_n(&wsi->in_thread_stop, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&wsi->relay.kbd_stop, 1, __ATOMIC_RELEASE);
}

void bs_vk_wsi_stop_input(bs_vk_wsi_t *wsi) {
    (void)wsi_stop_input_threads(wsi);
}

void bs_vk_wsi_destroy(bs_vk_wsi_t *wsi) {
    if (!wsi) return;
    if (!wsi_stop_input_threads(wsi)) return;
    if (wsi->cli) {
        bs_vk_client_destroy(wsi->cli);
        wsi->cli = NULL;
    }
    if (wsi->in_cs_init) {
        bs_vk_rmutex_destroy(&wsi->in_cs);
        wsi->in_cs_init = 0;
    }
    bs_mem_host_free(NULL, wsi);
}

void bs_vk_wsi_on_swapchain(bs_vk_wsi_t *wsi, uint32_t width, uint32_t height) {
    if (!wsi || !wsi->cli) return;
    bs_vk_client_disp_swapchain(wsi->cli, width, height);
    wsi_start_input_thread(wsi);
}

void bs_vk_wsi_on_present(bs_vk_wsi_t *wsi) {
    if (!wsi || !wsi->cli || !wsi->hwnd) return;
    vk_pfn_SDL_GetRelMouse_t rel = wsi->relay.pSDL_GetRelMouse;
    uint32_t sdl_rel = rel ? (uint32_t)rel() : BS_DISPLAY_SDL_REL_UNKNOWN;
    bs_vk_client_disp_present(wsi->cli, sdl_rel);
}

void bs_vk_wsi_nudge(bs_vk_wsi_t *wsi) {
    if (!wsi || !wsi->cli || __atomic_load_n(&wsi->in_thread, __ATOMIC_ACQUIRE)) return;
    (void)wsi_pump_host_events(wsi);
}

int bs_vk_wsi_query_extent(bs_vk_wsi_t *wsi, uint32_t *out_w, uint32_t *out_h) {
    if (!wsi || !wsi->hwnd || !out_w || !out_h) return 0;
    vk_relay_init(&wsi->relay);
    if (wsi->relay.pIsWindow && !wsi->relay.pIsWindow(wsi->hwnd)) return 0;
    if (!wsi->relay.pGetClientRect) return 0;
    RECT rc;
    (void)bs_mem_zero(NULL, &rc, sizeof(rc));
    if (!wsi->relay.pGetClientRect(wsi->hwnd, &rc)) return 0;
    LONG w = rc.right - rc.left;
    LONG h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return 0;
    *out_w = (uint32_t)w;
    *out_h = (uint32_t)h;
    return 1;
}

static void *wsi_obtain_shared_inst(bs_vk_wsi_create_inst_fn create_fn,
                                    bs_vk_wsi_destroy_inst_fn destroy_fn,
                                    bs_vk_wsi_detach_inst_fn detach_fn,
                                    int ref_delta) {
    bs_vk_wsi_trace_init_once();
    AcquireSRWLockExclusive(&g_vk_singleton_lock);
    void *ex = __atomic_load_n(&g_shared_inst, __ATOMIC_RELAXED);
    if (ex) {
        g_shared_inst_refs += ref_delta;
        if (ref_delta > 0) {
            __atomic_store_n(&g_active_inst, ex, __ATOMIC_RELEASE);
            __atomic_store_n(&g_detach_inst_fn, detach_fn, __ATOMIC_RELEASE);
        }
        ReleaseSRWLockExclusive(&g_vk_singleton_lock);
        return ex;
    }
    ReleaseSRWLockExclusive(&g_vk_singleton_lock);

    if (!create_fn) return NULL;
    /* Serialize first-time instance creation so concurrent probes never build
     * a throwaway loser client whose destroy_fn() calls bs_ingress_pe_stop() on the winner. */
    AcquireSRWLockExclusive(&g_vk_create_lock);
    AcquireSRWLockExclusive(&g_vk_singleton_lock);
    ex = __atomic_load_n(&g_shared_inst, __ATOMIC_RELAXED);
    if (ex) {
        g_shared_inst_refs += ref_delta;
        if (ref_delta > 0) {
            __atomic_store_n(&g_active_inst, ex, __ATOMIC_RELEASE);
            __atomic_store_n(&g_detach_inst_fn, detach_fn, __ATOMIC_RELEASE);
        }
        ReleaseSRWLockExclusive(&g_vk_singleton_lock);
        ReleaseSRWLockExclusive(&g_vk_create_lock);
        return ex;
    }
    ReleaseSRWLockExclusive(&g_vk_singleton_lock);

    void *inst = create_fn();
    if (!inst) {
        ReleaseSRWLockExclusive(&g_vk_create_lock);
        return NULL;
    }

    AcquireSRWLockExclusive(&g_vk_singleton_lock);
    ex = __atomic_load_n(&g_shared_inst, __ATOMIC_RELAXED);
    if (ex) {
        g_shared_inst_refs += ref_delta;
        if (ref_delta > 0) {
            __atomic_store_n(&g_active_inst, ex, __ATOMIC_RELEASE);
            __atomic_store_n(&g_detach_inst_fn, detach_fn, __ATOMIC_RELEASE);
        }
        ReleaseSRWLockExclusive(&g_vk_singleton_lock);
        ReleaseSRWLockExclusive(&g_vk_create_lock);
        if (destroy_fn) destroy_fn(inst);
        return ex;
    }
    __atomic_store_n(&g_shared_inst, inst, __ATOMIC_RELEASE);
    g_shared_inst_refs += ref_delta;
    __atomic_store_n(&g_active_inst, inst, __ATOMIC_RELEASE);
    __atomic_store_n(&g_detach_inst_fn, detach_fn, __ATOMIC_RELEASE);
    ReleaseSRWLockExclusive(&g_vk_singleton_lock);
    ReleaseSRWLockExclusive(&g_vk_create_lock);
    return inst;
}

void *bs_vk_wsi_acquire_inst(bs_vk_wsi_create_inst_fn create_fn,
                             bs_vk_wsi_destroy_inst_fn destroy_fn,
                             bs_vk_wsi_detach_inst_fn detach_fn) {
    return wsi_obtain_shared_inst(create_fn, destroy_fn, detach_fn, 1);
}

int bs_vk_wsi_release_inst(void *inst, int keep_host) {
    if (!inst) return BS_VK_WSI_RELEASE_KEEP;
    AcquireSRWLockExclusive(&g_vk_singleton_lock);
    if (inst == __atomic_load_n(&g_shared_inst, __ATOMIC_RELAXED)) {
        if (g_shared_inst_refs > 0) g_shared_inst_refs--;
        if (g_shared_inst_refs > 0) {
            ReleaseSRWLockExclusive(&g_vk_singleton_lock);
            return BS_VK_WSI_RELEASE_KEEP;
        }
        if (keep_host) {
            /* Keep single process-wide Blacksmith connection alive across probe/re-init
             * VkInstances, but let caller stop the idle DISP_WAIT_CMDS input thread. */
            ReleaseSRWLockExclusive(&g_vk_singleton_lock);
            return BS_VK_WSI_RELEASE_IDLE;
        }
        __atomic_store_n(&g_shared_inst, NULL, __ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&g_active_inst, __ATOMIC_RELAXED) == inst) {
        __atomic_store_n(&g_active_inst, NULL, __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_vk_singleton_lock);
    return BS_VK_WSI_RELEASE_DESTROY;
}

void *bs_vk_wsi_ensure_probe_inst(bs_vk_wsi_create_inst_fn create_fn,
                                  bs_vk_wsi_destroy_inst_fn destroy_fn,
                                  bs_vk_wsi_detach_inst_fn detach_fn) {
    void *ex = __atomic_load_n(&g_shared_inst, __ATOMIC_ACQUIRE);
    if (ex) return ex;
    return wsi_obtain_shared_inst(create_fn, destroy_fn, detach_fn, 0);
}

void *bs_vk_wsi_get_shared_inst(void) {
    return __atomic_load_n(&g_shared_inst, __ATOMIC_ACQUIRE);
}

int bs_vk_wsi_default_headless(void) {
    return 0;
}

void bs_vk_wsi_pin_module(const void *symbol_addr) {
    if (!symbol_addr) return;
    HMODULE hSelf = NULL;
    (void)GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                             (LPCSTR)symbol_addr, &hSelf);
}

int bs_vk_wsi_allow_inst_ext(const char *ext_name) {
    if (!ext_name) return 0;
    if (strcmp(ext_name, "VK_EXT_metal_surface") == 0) return 0;
    return 1;
}

uint32_t bs_vk_wsi_platform_inst_exts(const char **out_names, uint32_t *out_vers, uint32_t cap) {
    (void)out_names; (void)out_vers; (void)cap;
    return 0u;
}

int bs_vk_wsi_allow_dev_ext(const char *ext_name) {
    (void)ext_name;
    return 1;
}

int bs_vk_wsi_extmem_supported(void) {
    return 1;
}

/* ============================================================================
 * Win32 D3DKMT External-Memory Handle Bridge (Wine win32u / wow64win ABI)
 * ============================================================================ */
typedef struct bs_d3dkmt_open_adapter_luid {
    LUID     adapter_luid;
    uint32_t h_adapter;
} bs_d3dkmt_open_adapter_luid_t;
_Static_assert(offsetof(bs_d3dkmt_open_adapter_luid_t, h_adapter) == 8u &&
               sizeof(bs_d3dkmt_open_adapter_luid_t) == 12u, "D3DKMT_OPENADAPTERFROMLUID ABI");

typedef struct bs_d3dkmt_close_adapter {
    uint32_t h_adapter;
} bs_d3dkmt_close_adapter_t;

typedef struct bs_d3dkmt_create_device {
    union {
        uint32_t h_adapter;
        void    *p_adapter;
    };
    uint32_t flags;
    uint32_t h_device;
    void    *p_cmd_buf;
    uint32_t cmd_buf_sz;
    void    *p_alloc_list;
    uint32_t alloc_list_sz;
    void    *p_patch_list;
    uint32_t patch_list_sz;
} bs_d3dkmt_create_device_t;
_Static_assert(offsetof(bs_d3dkmt_create_device_t, h_device) == (sizeof(void *) == 4u ? 0x08u : 0x0Cu),
               "D3DKMT_CREATEDEVICE ABI");

typedef struct bs_d3dkmt_destroy_device {
    uint32_t h_device;
} bs_d3dkmt_destroy_device_t;

typedef struct bs_d3dkmt_std_alloc {
    uint32_t type;
    size_t   size;
    uint32_t flags;
} bs_d3dkmt_std_alloc_t;
_Static_assert(offsetof(bs_d3dkmt_std_alloc_t, size)  == (sizeof(void *) == 4u ? 0x04u : 0x08u) &&
               offsetof(bs_d3dkmt_std_alloc_t, flags) == (sizeof(void *) == 4u ? 0x08u : 0x10u),
               "D3DKMT_CREATESTANDARDALLOCATION ABI");

typedef struct bs_d3dddi_alloc_info2 {
    uint32_t    h_allocation;
    const void *p_system_mem;
    void       *p_private_driver_data;
    uint32_t    private_driver_data_size;
    uint32_t    vidpn_source_id;
    uint32_t    flags;
    uint64_t    gpu_va;
    uintptr_t   priority;
    uintptr_t   reserved[5];
} bs_d3dddi_alloc_info2_t;
_Static_assert(offsetof(bs_d3dddi_alloc_info2_t, gpu_va)   == (sizeof(void *) == 4u ? 0x18u : 0x28u) &&
               offsetof(bs_d3dddi_alloc_info2_t, priority) == (sizeof(void *) == 4u ? 0x20u : 0x30u) &&
               sizeof(bs_d3dddi_alloc_info2_t)             == (sizeof(void *) == 4u ? 0x38u : 0x60u),
               "D3DDDI_ALLOCATIONINFO2 ABI");

typedef struct bs_d3dkmt_create_alloc {
    uint32_t    h_device;
    uint32_t    h_resource;
    uint32_t    h_global_share;
    const void *p_priv_rt_data;
    uint32_t    priv_rt_data_sz;
    void       *p_std_alloc;
    uint32_t    priv_drv_data_sz;
    uint32_t    num_allocations;
    void       *p_alloc_info2;
    uint32_t    flags;
    uint64_t    h_priv_rt_res;
} bs_d3dkmt_create_alloc_t;
_Static_assert(offsetof(bs_d3dkmt_create_alloc_t, p_alloc_info2) == (sizeof(void *) == 4u ? 0x20u : 0x30u) &&
               offsetof(bs_d3dkmt_create_alloc_t, flags)         == (sizeof(void *) == 4u ? 0x24u : 0x38u) &&
               offsetof(bs_d3dkmt_create_alloc_t, h_priv_rt_res) == (sizeof(void *) == 4u ? 0x28u : 0x40u),
               "D3DKMT_CREATEALLOCATION ABI");

typedef struct bs_d3dkmt_destroy_alloc2 {
    uint32_t        h_device;
    uint32_t        h_resource;
    const uint32_t *ph_alloc_list;
    uint32_t        alloc_count;
    uint32_t        flags;
} bs_d3dkmt_destroy_alloc2_t;
_Static_assert(offsetof(bs_d3dkmt_destroy_alloc2_t, flags) == (sizeof(void *) == 4u ? 0x10u : 0x14u),
               "D3DKMT_DESTROYALLOCATION2 ABI");

typedef struct bs_nt_unicode_str {
    uint16_t  Length;
    uint16_t  MaximumLength;
    uint16_t *Buffer;
} bs_nt_unicode_str_t;

typedef struct bs_nt_obj_attr {
    uint32_t             Length;
    HANDLE               RootDirectory;
    bs_nt_unicode_str_t *ObjectName;
    uint32_t             Attributes;
    void                *SecurityDescriptor;
    void                *SecurityQualityOfService;
} bs_nt_obj_attr_t;
_Static_assert(sizeof(bs_nt_obj_attr_t) == (sizeof(void *) == 4u ? 24u : 48u), "OBJECT_ATTRIBUTES ABI");

typedef LONG (WINAPI *pfn_d3dkmt_open_adapter_luid_t)(bs_d3dkmt_open_adapter_luid_t *);
typedef LONG (WINAPI *pfn_d3dkmt_close_adapter_t)(const bs_d3dkmt_close_adapter_t *);
typedef LONG (WINAPI *pfn_d3dkmt_create_device_t)(bs_d3dkmt_create_device_t *);
typedef LONG (WINAPI *pfn_d3dkmt_destroy_device_t)(const bs_d3dkmt_destroy_device_t *);
typedef LONG (WINAPI *pfn_d3dkmt_create_alloc2_t)(bs_d3dkmt_create_alloc_t *);
typedef LONG (WINAPI *pfn_d3dkmt_destroy_alloc2_t)(const bs_d3dkmt_destroy_alloc2_t *);
typedef LONG (WINAPI *pfn_d3dkmt_share_objects_t)(UINT, const uint32_t *, bs_nt_obj_attr_t *, DWORD, HANDLE *);
typedef BOOL (WINAPI *pfn_compare_obj_handles_t)(HANDLE, HANDLE);

struct bs_vk_wsi_extmem {
    SRWLOCK                        lock;
    int                            init_done;
    int                            ready;
    uint32_t                       h_adapter;
    uint32_t                       h_device;
    void                          *dummy_page;
    uint64_t                       dummy_page_sz;
    pfn_d3dkmt_open_adapter_luid_t pOpenAdapterFromLuid;
    pfn_d3dkmt_close_adapter_t     pCloseAdapter;
    pfn_d3dkmt_create_device_t     pCreateDevice;
    pfn_d3dkmt_destroy_device_t    pDestroyDevice;
    pfn_d3dkmt_create_alloc2_t     pCreateAllocation2;
    pfn_d3dkmt_destroy_alloc2_t    pDestroyAllocation2;
    pfn_d3dkmt_share_objects_t     pShareObjects;
};

void bs_vk_wsi_parse_win32_mem_pnext(const void *pNext, bs_vk_wsi_win32_mem_pnext_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    const VkBaseInStructure *cur = (const VkBaseInStructure *)pNext;
    for (uint32_t hops = 0u; cur && hops < 128u; hops++, cur = cur->pNext) {
        if (cur->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR) {
            const VkImportMemoryWin32HandleInfoKHR *im = (const VkImportMemoryWin32HandleInfoKHR *)cur;
            out->import_type   = (uint32_t)im->handleType;
            out->import_handle = (uint64_t)(uintptr_t)im->handle;
            out->import_name   = (const uint16_t *)im->name;
        } else if (cur->sType == VK_STRUCTURE_TYPE_EXPORT_MEMORY_WIN32_HANDLE_INFO_KHR) {
            const VkExportMemoryWin32HandleInfoKHR *ex = (const VkExportMemoryWin32HandleInfoKHR *)cur;
            out->export_sec_attr = (const void *)ex->pAttributes;
            out->export_access   = (uint32_t)ex->dwAccess;
            out->export_name     = (const uint16_t *)ex->name;
        }
    }
}

static int wsi_extmem_ensure_ready(bs_vk_wsi_extmem_t *em) {
    if (em->init_done) return em->ready;
    em->init_done = 1;
    HMODULE gdi = GetModuleHandleA("gdi32.dll");
    if (!gdi) gdi = LoadLibraryA("gdi32.dll");
    if (!gdi) return 0;
    em->pOpenAdapterFromLuid = (pfn_d3dkmt_open_adapter_luid_t)(void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid");
    em->pCloseAdapter        = (pfn_d3dkmt_close_adapter_t)(void *)GetProcAddress(gdi, "D3DKMTCloseAdapter");
    em->pCreateDevice        = (pfn_d3dkmt_create_device_t)(void *)GetProcAddress(gdi, "D3DKMTCreateDevice");
    em->pDestroyDevice       = (pfn_d3dkmt_destroy_device_t)(void *)GetProcAddress(gdi, "D3DKMTDestroyDevice");
    em->pCreateAllocation2   = (pfn_d3dkmt_create_alloc2_t)(void *)GetProcAddress(gdi, "D3DKMTCreateAllocation2");
    em->pDestroyAllocation2  = (pfn_d3dkmt_destroy_alloc2_t)(void *)GetProcAddress(gdi, "D3DKMTDestroyAllocation2");
    em->pShareObjects        = (pfn_d3dkmt_share_objects_t)(void *)GetProcAddress(gdi, "D3DKMTShareObjects");
    if (!em->pOpenAdapterFromLuid || !em->pCreateDevice || !em->pCreateAllocation2) return 0;
    em->dummy_page = bs_mem_host_vm_alloc(NULL, 4096u, &em->dummy_page_sz);
    if (!em->dummy_page) return 0;

    static const uint8_t kLuid[8] = { 'B','S','M','T','L','4',0x01u,0x00u };
    bs_d3dkmt_open_adapter_luid_t oa;
    (void)bs_mem_zero(NULL, &oa, sizeof(oa));
    (void)bs_mem_copy(NULL, &oa.adapter_luid, sizeof(oa.adapter_luid), kLuid, sizeof(kLuid));
    if (em->pOpenAdapterFromLuid(&oa) != 0 || oa.h_adapter == 0u) return 0;

    bs_d3dkmt_create_device_t cd;
    (void)bs_mem_zero(NULL, &cd, sizeof(cd));
    cd.h_adapter = oa.h_adapter;
    if (em->pCreateDevice(&cd) != 0 || cd.h_device == 0u) {
        if (em->pCloseAdapter) {
            bs_d3dkmt_close_adapter_t ca = { oa.h_adapter };
            (void)em->pCloseAdapter(&ca);
        }
        return 0;
    }
    em->h_adapter = oa.h_adapter;
    em->h_device  = cd.h_device;
    em->ready     = 1;
    return 1;
}

bs_vk_wsi_extmem_t *bs_vk_wsi_extmem_create(void) {
    bs_vk_wsi_extmem_t *em = (bs_vk_wsi_extmem_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*em));
    if (!em) return NULL;
    InitializeSRWLock(&em->lock);
    return em;
}

void bs_vk_wsi_extmem_destroy(bs_vk_wsi_extmem_t *em) {
    if (!em) return;
    if (em->h_device != 0u && em->pDestroyDevice) {
        bs_d3dkmt_destroy_device_t dd = { em->h_device };
        (void)em->pDestroyDevice(&dd);
    }
    if (em->h_adapter != 0u && em->pCloseAdapter) {
        bs_d3dkmt_close_adapter_t ca = { em->h_adapter };
        (void)em->pCloseAdapter(&ca);
    }
    if (em->dummy_page) bs_mem_host_vm_free(NULL, em->dummy_page, em->dummy_page_sz);
    bs_mem_host_free(NULL, em);
}

static int wsi_extmem_fill_oa(bs_nt_obj_attr_t *oa, bs_nt_unicode_str_t *us,
                              const void *sec_attr, const uint16_t *name) {
    (void)bs_mem_zero(NULL, oa, sizeof(*oa));
    oa->Length = (uint32_t)sizeof(*oa);
    if (sec_attr) {
        const SECURITY_ATTRIBUTES *sa = (const SECURITY_ATTRIBUTES *)sec_attr;
        oa->SecurityDescriptor = sa->lpSecurityDescriptor;
        if (sa->bInheritHandle) oa->Attributes |= 0x00000002u; /* OBJ_INHERIT */
    }
    if (name && name[0] != 0u) {
        size_t wlen = 0u;
        while (wlen < 32766u && name[wlen] != 0u) wlen++;
        if (name[wlen] != 0u) return 0;
        us->Length        = (uint16_t)(wlen * 2u);
        us->MaximumLength = (uint16_t)((wlen + 1u) * 2u);
        us->Buffer        = (uint16_t *)(uintptr_t)name;
        oa->ObjectName    = us;
    }
    return 1;
}

int bs_vk_wsi_extmem_alloc(bs_vk_wsi_extmem_t *em, uint64_t byte_size, int is_nt,
                           const void *sec_attr, uint32_t access, const uint16_t *name,
                           uint32_t *out_res, uint32_t *out_kmt, uint64_t *out_nt) {
    if (out_res) *out_res = 0u;
    if (out_kmt) *out_kmt = 0u;
    if (out_nt)  *out_nt  = 0ull;
    if (!em) return 0;

    AcquireSRWLockExclusive(&em->lock);
    int ok = wsi_extmem_ensure_ready(em);
    if (ok && is_nt && !em->pShareObjects) ok = 0;
    if (!ok) { ReleaseSRWLockExclusive(&em->lock); return 0; }

    if (byte_size > UINT64_MAX - 4095ull) { ReleaseSRWLockExclusive(&em->lock); return 0; }
    uint64_t psz = byte_size ? ((byte_size + 4095ull) & ~4095ull) : 4096ull;
    if (sizeof(size_t) == 4u && psz > 0x7FFF0000ull) psz = 0x7FFF0000ull;

    bs_d3dkmt_std_alloc_t std_a;
    (void)bs_mem_zero(NULL, &std_a, sizeof(std_a));
    std_a.type = 1u; /* D3DKMT_STANDARDALLOCATIONTYPE_EXISTINGHEAP */
    std_a.size = (size_t)psz;

    bs_d3dddi_alloc_info2_t ai;
    (void)bs_mem_zero(NULL, &ai, sizeof(ai));
    ai.p_system_mem = em->dummy_page;

    bs_d3dkmt_create_alloc_t ca;
    (void)bs_mem_zero(NULL, &ca, sizeof(ca));
    ca.h_device        = em->h_device;
    ca.p_std_alloc     = &std_a;
    ca.num_allocations = 1u;
    ca.p_alloc_info2   = &ai;
    ca.flags           = 0x00010023u | (is_nt ? 0x00000040u : 0u);
    LONG st = em->pCreateAllocation2(&ca);
    if (st != 0 || ca.h_resource == 0u) {
        ReleaseSRWLockExclusive(&em->lock);
        return 0;
    }
    HANDLE nt_h = NULL;
    if (is_nt) {
        bs_nt_obj_attr_t oa;
        bs_nt_unicode_str_t us;
        int oa_ok = wsi_extmem_fill_oa(&oa, &us, sec_attr, name);
        DWORD want_acc = access ? (DWORD)access : GENERIC_ALL;
        st = oa_ok ? em->pShareObjects(1u, &ca.h_resource, &oa, want_acc, &nt_h) : -1;
        if (st != 0 || !nt_h) {
            if (em->pDestroyAllocation2) {
                bs_d3dkmt_destroy_alloc2_t da = { em->h_device, ca.h_resource, NULL, 0u, 0u };
                (void)em->pDestroyAllocation2(&da);
            }
            ReleaseSRWLockExclusive(&em->lock);
            return 0;
        }
    } else if (ca.h_global_share == 0u) {
        if (em->pDestroyAllocation2) {
            bs_d3dkmt_destroy_alloc2_t da = { em->h_device, ca.h_resource, NULL, 0u, 0u };
            (void)em->pDestroyAllocation2(&da);
        }
        ReleaseSRWLockExclusive(&em->lock);
        return 0;
    }
    ReleaseSRWLockExclusive(&em->lock);
    if (out_res) *out_res = ca.h_resource;
    if (out_kmt) *out_kmt = ca.h_global_share;
    if (out_nt)  *out_nt  = (uint64_t)(uintptr_t)nt_h;
    return 1;
}

int bs_vk_wsi_extmem_dup_nt(uint64_t nt_handle, const void *sec_attr, uint32_t access, uint64_t *out_dup) {
    if (out_dup) *out_dup = 0ull;
    if (nt_handle == 0ull || !out_dup) return 0;
    BOOL inherit = (sec_attr && ((const SECURITY_ATTRIBUTES *)sec_attr)->bInheritHandle) ? TRUE : FALSE;
    HANDLE dup = NULL;
    DWORD opts = access ? 0u : DUPLICATE_SAME_ACCESS;
    if (!DuplicateHandle(GetCurrentProcess(), (HANDLE)(uintptr_t)nt_handle,
                         GetCurrentProcess(), &dup, (DWORD)access, inherit, opts) || !dup) {
        return 0;
    }
    *out_dup = (uint64_t)(uintptr_t)dup;
    return 1;
}

int bs_vk_wsi_extmem_same_nt(uint64_t a, uint64_t b) {
    if (a == 0ull || b == 0ull) return 0;
    if (a == b) return 1;
    HMODULE kb = GetModuleHandleA("kernelbase.dll");
    pfn_compare_obj_handles_t pCmp = kb ? (pfn_compare_obj_handles_t)(void *)GetProcAddress(kb, "CompareObjectHandles") : NULL;
    if (pCmp) return pCmp((HANDLE)(uintptr_t)a, (HANDLE)(uintptr_t)b) ? 1 : 0;
    return 0;
}

void bs_vk_wsi_extmem_close_nt(uint64_t nt_handle) {
    if (nt_handle != 0ull) (void)CloseHandle((HANDLE)(uintptr_t)nt_handle);
}

void bs_vk_wsi_extmem_free(bs_vk_wsi_extmem_t *em, uint32_t res_handle) {
    if (!em || res_handle == 0u) return;
    AcquireSRWLockExclusive(&em->lock);
    if (em->ready && em->h_device != 0u && em->pDestroyAllocation2) {
        bs_d3dkmt_destroy_alloc2_t da = { em->h_device, res_handle, NULL, 0u, 0u };
        (void)em->pDestroyAllocation2(&da);
    }
    ReleaseSRWLockExclusive(&em->lock);
}

void bs_vk_wsi_attach_native_window(bs_vk_wsi_t *wsi, void *native_handle) {
    HWND hwnd = (HWND)native_handle;
    if (!wsi || !hwnd) return;
    wsi->hwnd = hwnd;
    vk_relay_init(&wsi->relay);
    wsi_send_surface(wsi, hwnd);
    wsi_start_input_thread(wsi);
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)hinstDLL;
    if (fdwReason == DLL_PROCESS_DETACH) {
        void *inst = __atomic_load_n(&g_active_inst, __ATOMIC_ACQUIRE);
        bs_vk_wsi_detach_inst_fn fn = __atomic_load_n(&g_detach_inst_fn, __ATOMIC_ACQUIRE);
        if (inst) {
            int process_exit = (lpvReserved != NULL) ? 1 : 0;
            if (fn && fn(inst, process_exit) != 0) {
                return TRUE;
            }
            __atomic_store_n(&g_active_inst, NULL, __ATOMIC_RELEASE);
        }
        int locked = (lpvReserved != NULL) ? (int)TryAcquireSRWLockExclusive(&g_vk_trace_lock) : 1;
        if (lpvReserved == NULL) AcquireSRWLockExclusive(&g_vk_trace_lock);
        if (locked) {
            FILE *tfp = __atomic_exchange_n(&g_vk_trace_fp, NULL, __ATOMIC_ACQ_REL);
            if (tfp) fclose(tfp);
            FILE *dfp = __atomic_exchange_n(&g_vk_diag_fp, NULL, __ATOMIC_ACQ_REL);
            if (dfp) fclose(dfp);
            ReleaseSRWLockExclusive(&g_vk_trace_lock);
        }
    }
    return TRUE;
}
