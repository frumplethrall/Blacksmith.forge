/*
 * Blacksmith/wine/drv/src/bs_drv_display.c
 * Encapsulated Wine display mode enumeration, ClipCursor forwarding, and sealed
 * in-process hardware cursor export for wineblacksmith.so (ZERO .cursor files).
 */
#include "bs_drv_display.h"
#include "bs_drv_gdi_bridge.h"
#include "bs_abi_display_state_wire.h"
#include "bs_shopkeep_ingress.h"
#include "bs_bellows_mem_ops.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define BS_DRV_CURSOR_MAX_PIXELS (BS_INGRESS_CURSOR_MAX_DIM * BS_INGRESS_CURSOR_MAX_DIM)

typedef struct bs_drv_cursor_track {
    pthread_mutex_t lock;
    int             last_showing;        /* -1 unknown, 0 hidden, 1 showing */
    int             last_custom_visible; /* 1 when custom visible RGBA cursor active */
    uint32_t        raw_clip_mode;       /* BS_INGRESS_CURSOR_CLIP_* from Win32 ClipCursor */
    uint32_t        eff_clip_mode;       /* Effective clip mode last dispatched to Forge */
    HCURSOR         last_handle;
    int             log_state;           /* 0 unchecked, 1 disabled, 2 enabled */
    int             virt_mode_active;    /* 1 after ChangeDisplaySettings switches virtual surface */
    uint32_t        virt_w;
    uint32_t        virt_h;
    uint32_t        virt_hz;
} bs_drv_cursor_track_t;

static bs_drv_cursor_track_t g_cursor_track = {
    PTHREAD_MUTEX_INITIALIZER, -1, 0, BS_INGRESS_CURSOR_CLIP_NONE, BS_INGRESS_CURSOR_CLIP_NONE, NULL, 0,
    0, 0u, 0u, 0u
};

static void cursor_track_record(int showing, int custom_visible, HCURSOR handle) {
    pthread_mutex_lock(&g_cursor_track.lock);
    g_cursor_track.last_showing        = showing;
    g_cursor_track.last_custom_visible = custom_visible;
    g_cursor_track.last_handle         = handle;
    pthread_mutex_unlock(&g_cursor_track.lock);
}

static int drv_is_raw_mouse_registered(void) {
    RAWINPUTDEVICE devs[16];
    UINT count = (UINT)(sizeof(devs) / sizeof(devs[0]));
    UINT ret = NtUserGetRegisteredRawInputDevices(devs, &count, sizeof(RAWINPUTDEVICE));
    if (ret == (UINT)-1) return 0;
    if (ret > count) ret = count;
    for (UINT i = 0u; i < ret; i++) {
        if (devs[i].usUsagePage == 0x01u && devs[i].usUsage == 0x02u) return 1;
    }
    return 0;
}

static uint32_t drv_publish_effective_clip(int force_emit) {
    int raw_mouse = drv_is_raw_mouse_registered();
    pthread_mutex_lock(&g_cursor_track.lock);
    uint32_t eff = g_cursor_track.raw_clip_mode;
    /* Games using Raw Mouse Input (e.g. statically-linked SDL2 / GLFW / Quake II RTX) confine
     * the cursor with full-window ClipCursor(&client_rect) without calling ShowCursor(FALSE)
     * or 1x1 lock; upgrade to LOCK unless the game explicitly shows a custom menu cursor. */
    if (eff == BS_INGRESS_CURSOR_CLIP_WINDOW && raw_mouse && !g_cursor_track.last_custom_visible) {
        eff = BS_INGRESS_CURSOR_CLIP_LOCK;
    }
    int changed = (eff != g_cursor_track.eff_clip_mode) ? 1 : 0;
    g_cursor_track.eff_clip_mode = eff;
    pthread_mutex_unlock(&g_cursor_track.lock);

    if (force_emit || changed) {
        bs_ingress_disp_cursor_clip_t arg;
        (void)bs_mem_zero(NULL, &arg, sizeof(arg));
        arg.mode = eff;
        (void)bs_drv_gdi_dispatch_ingress(BS_INGRESS_OP_DISP_SET_CURSOR_CLIP, &arg);
    }
    return eff;
}

static int bs_drv_log_enabled(void) {
    int st = __atomic_load_n(&g_cursor_track.log_state, __ATOMIC_ACQUIRE);
    if (st != 0) return st == 2;
    const char *e = getenv("BS_WINEDRV_LOG");
    st = (e && e[0] && e[0] != '0') ? 2 : 1;
    __atomic_store_n(&g_cursor_track.log_state, st, __ATOMIC_RELEASE);
    return st == 2;
}

static void populate_devmode(DEVMODEW *dm, uint32_t w, uint32_t h, uint32_t hz) {
    (void)bs_mem_zero(NULL, dm, sizeof(*dm));
    dm->dmSize             = sizeof(*dm);
    dm->dmFields           = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_DISPLAYFLAGS;
    dm->dmBitsPerPel       = 32u;
    dm->dmPelsWidth        = w;
    dm->dmPelsHeight       = h;
    dm->dmDisplayFrequency = hz ? hz : 60u;
    dm->dmDisplayFlags     = 0u;
}

static void populate_fallback_modes(bs_display_state_file_t *st) {
    static constexpr uint32_t kFallbackStd[][2] = {
        { 640u,  480u  }, { 800u,  600u  }, { 1024u, 768u  },
        { 1280u, 720u  }, { 1366u, 768u  }, { 1600u, 900u  },
        { 1920u, 1080u }, { 2560u, 1440u }, { 3840u, 2160u },
    };
    st->display_id = 1u;
    st->display_w  = 1920u;
    st->display_h  = 1080u;
    st->refresh_hz = 60u;
    st->vendor_id  = 0x106Bu;
    st->device_id  = 0xA010u;
    snprintf(st->gpu_name, sizeof(st->gpu_name), "Blacksmith Display");
    st->mode_count = (uint32_t)(sizeof(kFallbackStd) / sizeof(kFallbackStd[0]));
    for (uint32_t i = 0u; i < st->mode_count; i++) {
        st->modes[i].w  = kFallbackStd[i][0];
        st->modes[i].h  = kFallbackStd[i][1];
        st->modes[i].hz = 60u;
    }
}

LONG bs_drv_change_display_settings(LPDEVMODEW displays, LPCWSTR primary_name,
                                    HWND hwnd, DWORD flags, LPVOID lparam) {
    (void)primary_name;
    (void)hwnd;
    (void)lparam;
    int test_only = ((flags & CDS_TEST) != 0u) ? 1 : 0;
    uint32_t vw = 0u, vh = 0u, vhz = 0u;
    int active = 0;

    pthread_mutex_lock(&g_cursor_track.lock);
    if (!displays || (displays->dmFields & (DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY)) == 0u) {
        if (!test_only) {
            g_cursor_track.virt_mode_active = 0;
            g_cursor_track.virt_w = g_cursor_track.virt_h = g_cursor_track.virt_hz = 0u;
        }
    } else {
        if (displays->dmSize < sizeof(DEVMODEW)) {
            pthread_mutex_unlock(&g_cursor_track.lock);
            return DISP_CHANGE_BADMODE;
        }
        uint32_t req_w  = (displays->dmFields & DM_PELSWIDTH)
                              ? (uint32_t)displays->dmPelsWidth : g_cursor_track.virt_w;
        uint32_t req_h  = (displays->dmFields & DM_PELSHEIGHT)
                              ? (uint32_t)displays->dmPelsHeight : g_cursor_track.virt_h;
        uint32_t req_hz = (displays->dmFields & DM_DISPLAYFREQUENCY) && displays->dmDisplayFrequency
                              ? (uint32_t)displays->dmDisplayFrequency
                              : (g_cursor_track.virt_hz ? g_cursor_track.virt_hz : 60u);
        if ((displays->dmFields & (DM_PELSWIDTH | DM_PELSHEIGHT)) != 0u &&
            (req_w < 320u || req_h < 240u || req_w > 16384u || req_h > 16384u)) {
            pthread_mutex_unlock(&g_cursor_track.lock);
            return DISP_CHANGE_BADMODE;
        }
        if (!test_only && req_w >= 320u && req_h >= 240u) {
            g_cursor_track.virt_mode_active = 1;
            g_cursor_track.virt_w           = req_w;
            g_cursor_track.virt_h           = req_h;
            g_cursor_track.virt_hz          = req_hz;
        }
    }
    vw     = g_cursor_track.virt_w;
    vh     = g_cursor_track.virt_h;
    vhz    = g_cursor_track.virt_hz;
    active = g_cursor_track.virt_mode_active;
    pthread_mutex_unlock(&g_cursor_track.lock);
    if (bs_drv_log_enabled()) {
        fprintf(stderr, "wineblacksmith: ChangeDisplaySettings active=%d %ux%u@%uHz flags=0x%x\n",
                active, vw, vh, vhz, (unsigned)flags);
    }
    return DISP_CHANGE_SUCCESSFUL;
}

static void drv_load_display_state(bs_display_state_file_t *st) {
    (void)bs_mem_zero(NULL, st, sizeof(*st));
    const char *region = getenv("MTLF_REGION");
    if (region && region[0]) {
        char path[512];
        snprintf(path, sizeof(path), "%s.display", region);
        FILE *fp = fopen(path, "rb");
        if (fp) {
            int ok = (fread(st, 1u, sizeof(*st), fp) == sizeof(*st) &&
                      st->magic == BS_DISPLAY_STATE_MAGIC &&
                      st->version == BS_DISPLAY_STATE_VER &&
                      st->display_w >= 320u && st->display_h >= 240u);
            fclose(fp);
            if (ok) return;
        }
    }
    populate_fallback_modes(st);
}

UINT bs_drv_update_display_devices(const struct gdi_device_manager *device_manager, void *param) {
    if (!device_manager) return STATUS_INVALID_PARAMETER;

    bs_display_state_file_t st;
    drv_load_display_state(&st);

    /* Apply active virtual Internal Display Surface mode (set via ChangeDisplaySettingsEx)
     * so games switch internal resolution freely without changing the macOS desktop. */
    uint32_t eff_w = st.display_w;
    uint32_t eff_h = st.display_h;
    uint32_t eff_hz = st.refresh_hz ? st.refresh_hz : 60u;
    pthread_mutex_lock(&g_cursor_track.lock);
    if (g_cursor_track.virt_mode_active &&
        g_cursor_track.virt_w >= 320u && g_cursor_track.virt_h >= 240u) {
        eff_w  = g_cursor_track.virt_w;
        eff_h  = g_cursor_track.virt_h;
        eff_hz = g_cursor_track.virt_hz ? g_cursor_track.virt_hz : eff_hz;
    }
    pthread_mutex_unlock(&g_cursor_track.lock);

    struct pci_id pci;
    (void)bs_mem_zero(NULL, &pci, sizeof(pci));
    pci.vendor = (UINT16)(st.vendor_id ? st.vendor_id : 0x106Bu);
    pci.device = (UINT16)(st.device_id ? st.device_id : 0xA010u);

    const char *gpu_name = st.gpu_name[0] ? st.gpu_name : "Blacksmith Display";
    if (device_manager->add_gpu) {
        device_manager->add_gpu(gpu_name, &pci, NULL, param);
    }

    char src_name[32];
    snprintf(src_name, sizeof(src_name), "%04x", st.display_id & 0xFFFFu);
    if (device_manager->add_source) {
        device_manager->add_source(src_name, DISPLAY_DEVICE_ATTACHED_TO_DESKTOP | DISPLAY_DEVICE_PRIMARY_DEVICE,
                                   96u, param);
    }

    struct gdi_monitor mon;
    (void)bs_mem_zero(NULL, &mon, sizeof(mon));
    mon.rc_monitor.left   = 0;
    mon.rc_monitor.top    = 0;
    mon.rc_monitor.right  = (LONG)eff_w;
    mon.rc_monitor.bottom = (LONG)eff_h;
    mon.rc_work           = mon.rc_monitor;
    if (device_manager->add_monitor) {
        device_manager->add_monitor(&mon, param);
    }

    uint32_t mcnt = st.mode_count;
    if (mcnt == 0u || mcnt > BS_DISPLAY_MAX_MODES) mcnt = 1u;
    DEVMODEW current;
    populate_devmode(&current, eff_w, eff_h, eff_hz);

    int has_eff = 0;
    for (uint32_t i = 0u; i < mcnt && st.mode_count > 0u && st.mode_count <= BS_DISPLAY_MAX_MODES; i++) {
        if (st.modes[i].w == eff_w && st.modes[i].h == eff_h && st.modes[i].hz == eff_hz) {
            has_eff = 1;
            break;
        }
    }
    uint32_t total_mcnt = mcnt + (has_eff ? 0u : 1u);
    DEVMODEW *modes = (DEVMODEW *)bs_mem_host_calloc(NULL, total_mcnt, sizeof(DEVMODEW));
    if (modes) {
        if (st.mode_count > 0u && st.mode_count <= BS_DISPLAY_MAX_MODES) {
            for (uint32_t i = 0u; i < mcnt; i++) {
                populate_devmode(&modes[i], st.modes[i].w, st.modes[i].h, st.modes[i].hz);
            }
            if (!has_eff) modes[mcnt] = current;
        } else {
            modes[0] = current;
            total_mcnt = 1u;
        }
        if (device_manager->add_modes) {
            device_manager->add_modes(&current, total_mcnt, modes, param);
        }
        bs_mem_host_free(NULL, modes);
    }

    if (bs_drv_log_enabled()) {
        fprintf(stderr, "wineblacksmith: UpdateDisplayDevices did=0x%x %ux%u@%uHz modes=%u gpu=%s\n",
                st.display_id, eff_w, eff_h, eff_hz, total_mcnt, gpu_name);
    }
    return STATUS_SUCCESS;
}

static void dispatch_cursor_mode_only(uint32_t mode) {
    bs_ingress_disp_cursor_t cur;
    (void)bs_mem_zero(NULL, &cur, sizeof(cur));
    cur.mode = mode;
    (void)bs_drv_gdi_dispatch_ingress(BS_INGRESS_OP_DISP_SET_CURSOR, &cur);
}

static int read_1bpp_mask(HDC hdc, HBITMAP hbm_mask, uint32_t w, uint32_t rows,
                          uint8_t *out, size_t out_cap, uint32_t *out_stride) {
    if (!hdc || !hbm_mask || w == 0u || rows == 0u || !out) return 0;
    uint32_t stride = ((w + 31u) / 32u) * 4u;
    size_t need = (size_t)stride * (size_t)rows;
    if (need > out_cap) return 0;

    struct {
        BITMAPINFOHEADER hdr;
        RGBQUAD          colors[2];
    } mbi;
    (void)bs_mem_zero(NULL, &mbi, sizeof(mbi));
    mbi.hdr.biSize        = sizeof(BITMAPINFOHEADER);
    mbi.hdr.biWidth       = (LONG)w;
    mbi.hdr.biHeight      = -(LONG)rows;
    mbi.hdr.biPlanes      = 1;
    mbi.hdr.biBitCount    = 1;
    mbi.hdr.biCompression = BI_RGB;
    mbi.hdr.biSizeImage   = (DWORD)need;

    (void)bs_mem_zero(NULL, out, need);
    if (NtGdiGetDIBitsInternal(hdc, hbm_mask, 0, rows, out, (BITMAPINFO *)&mbi,
                               DIB_RGB_COLORS, 0, 0) <= 0) {
        return 0;
    }
    if (out_stride) *out_stride = stride;
    return 1;
}

void bs_drv_set_cursor(HWND hwnd, HCURSOR handle) {
    (void)hwnd;

    if (!handle) {
        cursor_track_record(0, 0, NULL);
        dispatch_cursor_mode_only(BS_INGRESS_CURSOR_MODE_HIDDEN);
        (void)drv_publish_effective_clip(0);
        if (bs_drv_log_enabled()) {
            fprintf(stderr, "wineblacksmith: SetCursor -> HIDDEN (hcur=%p)\n", (void *)handle);
        }
        return;
    }

    ICONINFO ii;
    (void)bs_mem_zero(NULL, &ii, sizeof(ii));
    if (!NtUserGetIconInfo(handle, &ii, NULL, NULL, NULL, 0)) {
        cursor_track_record(1, 0, handle);
        dispatch_cursor_mode_only(BS_INGRESS_CURSOR_MODE_SYSTEM);
        (void)drv_publish_effective_clip(0);
        return;
    }

    BITMAP bm;
    (void)bs_mem_zero(NULL, &bm, sizeof(bm));
    HBITMAP src_bmp = ii.hbmColor ? ii.hbmColor : ii.hbmMask;
    uint32_t w = 0u, h = 0u;
    if (src_bmp && NtGdiExtGetObjectW(src_bmp, (INT)sizeof(bm), &bm) > 0) {
        w = (uint32_t)(bm.bmWidth > 0 ? bm.bmWidth : 0);
        h = (uint32_t)(bm.bmHeight > 0 ? bm.bmHeight : 0);
        if (!ii.hbmColor && h >= 2u) h /= 2u;
    }

    int published = 0;
    if (w > 0u && h > 0u && w <= BS_INGRESS_CURSOR_MAX_DIM && h <= BS_INGRESS_CURSOR_MAX_DIM) {
        HDC hdc = NtGdiCreateCompatibleDC(0);
        if (hdc) {
            uint8_t rgba_out[BS_DRV_CURSOR_MAX_PIXELS * 4u];
            uint8_t mask_bits[(BS_INGRESS_CURSOR_MAX_DIM / 8u + 4u) * BS_INGRESS_CURSOR_MAX_DIM * 2u];
            int decoded = 0;

            if (ii.hbmColor) {
                BITMAPINFO bi;
                (void)bs_mem_zero(NULL, &bi, sizeof(bi));
                bi.bmiHeader.biSize        = sizeof(bi.bmiHeader);
                bi.bmiHeader.biWidth       = (LONG)w;
                bi.bmiHeader.biHeight      = -(LONG)h;
                bi.bmiHeader.biPlanes      = 1;
                bi.bmiHeader.biBitCount    = 32;
                bi.bmiHeader.biCompression = BI_RGB;

                uint8_t bgra[BS_DRV_CURSOR_MAX_PIXELS * 4u];
                (void)bs_mem_zero(NULL, bgra, (uint64_t)w * (uint64_t)h * 4u);
                if (NtGdiGetDIBitsInternal(hdc, ii.hbmColor, 0, h, bgra, &bi, DIB_RGB_COLORS, 0, 0) > 0) {
                    int has_alpha = 0;
                    uint32_t npix = w * h;
                    for (uint32_t i = 0u; i < npix; i++) {
                        if (bgra[i * 4u + 3u] != 0u) { has_alpha = 1; break; }
                    }
                    uint32_t mstride = 0u;
                    int has_mask = 0;
                    if (!has_alpha && ii.hbmMask) {
                        has_mask = read_1bpp_mask(hdc, ii.hbmMask, w, h, mask_bits, sizeof(mask_bits), &mstride);
                    }
                    for (uint32_t y = 0u; y < h; y++) {
                        const uint8_t *mrow = has_mask ? (mask_bits + (size_t)y * (size_t)mstride) : NULL;
                        for (uint32_t x = 0u; x < w; x++) {
                            uint32_t idx = (y * w + x) * 4u;
                            uint8_t r = bgra[idx + 2u];
                            uint8_t g = bgra[idx + 1u];
                            uint8_t b = bgra[idx + 0u];
                            uint8_t a = bgra[idx + 3u];
                            if (!has_alpha) {
                                if (mrow) {
                                    uint32_t and_bit = (mrow[x >> 3u] & (0x80u >> (x & 7u))) ? 1u : 0u;
                                    a = (and_bit == 0u || (r | g | b) != 0u) ? 255u : 0u;
                                } else {
                                    a = ((r | g | b) != 0u) ? 255u : 0u;
                                }
                            }
                            rgba_out[idx + 0u] = r;
                            rgba_out[idx + 1u] = g;
                            rgba_out[idx + 2u] = b;
                            rgba_out[idx + 3u] = a;
                        }
                    }
                    decoded = 1;
                }
            } else if (ii.hbmMask) {
                uint32_t mstride = 0u;
                if (read_1bpp_mask(hdc, ii.hbmMask, w, h * 2u, mask_bits, sizeof(mask_bits), &mstride)) {
                    const uint8_t *xor_base = mask_bits + (size_t)h * (size_t)mstride;
                    for (uint32_t y = 0u; y < h; y++) {
                        const uint8_t *arow = mask_bits + (size_t)y * (size_t)mstride;
                        const uint8_t *xrow = xor_base  + (size_t)y * (size_t)mstride;
                        for (uint32_t x = 0u; x < w; x++) {
                            uint32_t bit = 0x80u >> (x & 7u);
                            uint32_t and_b = (arow[x >> 3u] & bit) ? 1u : 0u;
                            uint32_t xor_b = (xrow[x >> 3u] & bit) ? 1u : 0u;
                            uint32_t idx = (y * w + x) * 4u;
                            if (and_b == 0u && xor_b == 0u) {
                                rgba_out[idx + 0u] = 0u;   rgba_out[idx + 1u] = 0u;
                                rgba_out[idx + 2u] = 0u;   rgba_out[idx + 3u] = 255u;
                            } else if (and_b == 0u && xor_b == 1u) {
                                rgba_out[idx + 0u] = 255u; rgba_out[idx + 1u] = 255u;
                                rgba_out[idx + 2u] = 255u; rgba_out[idx + 3u] = 255u;
                            } else if (and_b == 1u && xor_b == 0u) {
                                rgba_out[idx + 0u] = 0u;   rgba_out[idx + 1u] = 0u;
                                rgba_out[idx + 2u] = 0u;   rgba_out[idx + 3u] = 0u;
                            } else {
                                rgba_out[idx + 0u] = 0u;   rgba_out[idx + 1u] = 0u;
                                rgba_out[idx + 2u] = 0u;   rgba_out[idx + 3u] = 255u;
                            }
                        }
                    }
                    decoded = 1;
                }
            }

            NtGdiDeleteObjectApp(hdc);

            if (decoded) {
                uint32_t npix = w * h;
                uint32_t nza = 0u;
                for (uint32_t i = 0u; i < npix; i++) {
                    if (rgba_out[i * 4u + 3u] != 0u) { nza++; break; }
                }
                if (nza == 0u) {
                    /* Intentionally 100%-transparent blank Win32 HCURSOR (SDL2/KEX/Quake/DOOM):
                     * emit HIDDEN so macOS hides + center-locks instead of showing a second arrow! */
                    cursor_track_record(1, 0, handle);
                    dispatch_cursor_mode_only(BS_INGRESS_CURSOR_MODE_HIDDEN);
                } else {
                    bs_ingress_disp_cursor_t cur;
                    (void)bs_mem_zero(NULL, &cur, sizeof(cur));
                    cur.mode      = BS_INGRESS_CURSOR_MODE_CUSTOM;
                    cur.width     = w;
                    cur.height    = h;
                    cur.hotspot_x = (ii.xHotspot < w) ? ii.xHotspot : 0u;
                    cur.hotspot_y = (ii.yHotspot < h) ? ii.yHotspot : 0u;
                    cur.rgba_ptr  = (uint64_t)(uintptr_t)rgba_out;
                    cursor_track_record(1, 1, handle);
                    (void)bs_drv_gdi_dispatch_ingress(BS_INGRESS_OP_DISP_SET_CURSOR, &cur);
                }
                published = 1;
            }
        }
    }

    if (!published) {
        cursor_track_record(1, 0, handle);
        dispatch_cursor_mode_only(BS_INGRESS_CURSOR_MODE_SYSTEM);
    }
    (void)drv_publish_effective_clip(0);

    if (bs_drv_log_enabled()) {
        fprintf(stderr, "wineblacksmith: SetCursor hcur=%p %ux%u hot=(%u,%u) pub=%d\n",
                (void *)handle, w, h, (unsigned)ii.xHotspot, (unsigned)ii.yHotspot, published);
    }

    if (ii.hbmColor) NtGdiDeleteObjectApp(ii.hbmColor);
    if (ii.hbmMask)  NtGdiDeleteObjectApp(ii.hbmMask);
}

void bs_drv_sync_cursor_info(void) {
    CURSORINFO ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.cbSize = sizeof(ci);
    if (!NtUserGetCursorInfo(&ci)) return;

    int showing = ((ci.flags & CURSOR_SHOWING) != 0 && ci.hCursor != NULL) ? 1 : 0;
    HCURSOR cur_h = showing ? ci.hCursor : NULL;
    int changed = 0;

    pthread_mutex_lock(&g_cursor_track.lock);
    if (g_cursor_track.last_showing != showing ||
        (showing && g_cursor_track.last_handle != cur_h)) {
        g_cursor_track.last_showing = showing;
        g_cursor_track.last_handle  = cur_h;
        changed = 1;
    }
    pthread_mutex_unlock(&g_cursor_track.lock);

    if (!changed) {
        (void)drv_publish_effective_clip(0);
        return;
    }
    if (!showing) {
        cursor_track_record(0, 0, NULL);
        dispatch_cursor_mode_only(BS_INGRESS_CURSOR_MODE_HIDDEN);
        (void)drv_publish_effective_clip(0);
        if (bs_drv_log_enabled()) {
            fprintf(stderr, "wineblacksmith: GetCursorInfo -> HIDDEN (flags=0x%x hcur=%p)\n",
                    (unsigned)ci.flags, (void *)ci.hCursor);
        }
    } else {
        bs_drv_set_cursor(NULL, cur_h);
    }
}

BOOL bs_drv_clip_cursor(const RECT *clip, BOOL reset) {
    uint32_t raw_mode = BS_INGRESS_CURSOR_CLIP_NONE;
    if (!reset && clip) {
        int32_t cw = (int32_t)(clip->right - clip->left);
        int32_t ch = (int32_t)(clip->bottom - clip->top);
        raw_mode = (cw <= 2 && ch <= 2) ? BS_INGRESS_CURSOR_CLIP_LOCK : BS_INGRESS_CURSOR_CLIP_WINDOW;
    }
    pthread_mutex_lock(&g_cursor_track.lock);
    g_cursor_track.raw_clip_mode = raw_mode;
    pthread_mutex_unlock(&g_cursor_track.lock);

    uint32_t eff_mode = drv_publish_effective_clip(1);
    bs_drv_sync_cursor_info();
    if (bs_drv_log_enabled()) {
        fprintf(stderr, "wineblacksmith: ClipCursor reset=%d clip=%p -> mode=%u\n",
                (int)reset, (const void *)clip, eff_mode);
    }
    return TRUE;
}
