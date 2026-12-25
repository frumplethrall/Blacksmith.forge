/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_sync.c
 * Standalone Vulkan 1.4 Surface Queries, Swapchain Present, Queue Submission,
 * Semaphore (Binary + Timeline), and Fence translation unit.
 *
 * Owns private vk_sem_obj_t, vk_fence_obj_t, and vk_swapchain_obj_t.
 * Communicates with the core frontend strictly via opaque-handle bs_vk_fe_api.h.
 */
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_cmdbuf.h"
#include "bs_vk_fe_sync.h"
#include "bs_vk_os.h"
#include "bs_vk_wsi.h"

#include <stdint.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define VK_TRACE(...) bs_vk_wsi_tracef(__VA_ARGS__)
#define VK_DIAG(...)  bs_vk_wsi_diagf(__VA_ARGS__)

#define VK_SEM_INIT_PENDING 32u
typedef struct vk_sem_pend {
    uint64_t value;
    uint64_t target_frame_n;
} vk_sem_pend_t;

typedef struct vk_sem_obj {
    int               is_timeline;
    VkDevice          dev;
    volatile uint64_t counter;
    volatile uint64_t queued_val;  /* Highest timeline value signaled or submitted to serial GPU queue */
    volatile uint64_t max_pend_fn; /* Highest pending GPU target_frame_n (0 when pend_cnt == 0) */
    uint64_t          poll_mfn;      /* Guarded by sem_lock: uncommitted mfn armed for poll throttle */
    uint64_t          poll_first_ns; /* Guarded by sem_lock: monotonic ns of first poll on poll_mfn */
    uint32_t          pend_cnt;
    uint32_t          pend_cap;
    vk_sem_pend_t    *pend;
} vk_sem_obj_t;

#define VK_FENCE_MAGIC 0x46454E43u
typedef struct vk_fence_obj {
    uint32_t          magic;
    uint32_t          fence_id;        /* Forge-allocated fence ID (authoritative state lives in subsys_vk) */
    volatile uint32_t pending_submits; /* >0 while attached to an unflushed pending submit */
} vk_fence_obj_t;

typedef struct vk_pend_sem_op {
    vk_sem_obj_t *sem;
    uint64_t      val;
} vk_pend_sem_op_t;

typedef struct vk_pend_submit {
    uint64_t          sn;
    uint64_t          wait_batch_sn; /* Non-zero: fence-only tail waiting for all entries of this sn */
    VkCommandBuffer  *cbs;
    uint32_t          cb_cnt;
    vk_pend_sem_op_t *waits;
    uint32_t          wait_cnt;
    vk_pend_sem_op_t *sigs;
    uint32_t          sig_cnt;
    vk_fence_obj_t   *fence;
} vk_pend_submit_t;

typedef struct vk_swapchain_obj {
    VkDevice dev;
    uint32_t width;
    uint32_t height;
    uint32_t image_count;
    uint32_t img_idx;
    uint64_t img_present_fn[4];
} vk_swapchain_obj_t;

typedef struct vk_sync_dev_state {
    bs_vk_mutex_t     submit_lock;
    bs_vk_mutex_t     sem_lock;
    bs_vk_cond_t      sem_cv;
    uint64_t          submit_n;
    vk_pend_submit_t *pend_subs;
    volatile uint32_t pend_sub_cnt;
    uint32_t          pend_sub_cap;
} vk_sync_dev_state_t;

static void vk_pend_submit_free_members(vk_pend_submit_t *ps) {
    if (!ps) return;
    bs_mem_host_free(NULL, ps->cbs);
    bs_mem_host_free(NULL, ps->waits);
    bs_mem_host_free(NULL, ps->sigs);
    ps->cbs   = NULL;
    ps->waits = NULL;
    ps->sigs  = NULL;
}

static void *vk_sync_dev_ctor(void) {
    vk_sync_dev_state_t *st = (vk_sync_dev_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return NULL;
    bs_vk_mutex_init(&st->submit_lock);
    bs_vk_mutex_init(&st->sem_lock);
    bs_vk_cond_init(&st->sem_cv);
    return st;
}

static void vk_sync_dev_dtor(void *p) {
    vk_sync_dev_state_t *st = (vk_sync_dev_state_t *)p;
    if (!st) return;
    for (uint32_t i = 0u; i < st->pend_sub_cnt; i++) {
        vk_pend_submit_free_members(&st->pend_subs[i]);
    }
    bs_mem_host_free(NULL, st->pend_subs);
    bs_vk_mutex_destroy(&st->submit_lock);
    bs_vk_mutex_destroy(&st->sem_lock);
    bs_vk_cond_destroy(&st->sem_cv);
    bs_mem_host_free(NULL, st);
}

static vk_sync_dev_state_t *vk_sync_state(VkDevice dev) {
    return (vk_sync_dev_state_t *)bs_vk_fe_dev_substate(dev, BS_VK_FE_DEV_SUB_SYNC, vk_sync_dev_ctor, vk_sync_dev_dtor);
}

static void vk_sync_sem_lock(VkDevice dev) {
    vk_sync_dev_state_t *st = vk_sync_state(dev);
    if (st) bs_vk_mutex_lock(&st->sem_lock);
}
static void vk_sync_sem_unlock(VkDevice dev) {
    vk_sync_dev_state_t *st = vk_sync_state(dev);
    if (st) bs_vk_mutex_unlock(&st->sem_lock);
}
static void vk_sync_sem_broadcast(VkDevice dev) {
    vk_sync_dev_state_t *st = vk_sync_state(dev);
    if (st) bs_vk_cond_broadcast(&st->sem_cv);
}
static void vk_sync_sem_timedwait_ms(VkDevice dev, uint32_t ms) {
    vk_sync_dev_state_t *st = vk_sync_state(dev);
    if (st) (void)bs_vk_cond_timedwait_ms(&st->sem_cv, &st->sem_lock, ms);
}
static void vk_sync_submit_lock(VkDevice dev) {
    vk_sync_dev_state_t *st = vk_sync_state(dev);
    if (st) bs_vk_mutex_lock(&st->submit_lock);
}
static void vk_sync_submit_unlock(VkDevice dev) {
    vk_sync_dev_state_t *st = vk_sync_state(dev);
    if (st) bs_vk_mutex_unlock(&st->submit_lock);
}

/* ============================================================================
 * Timeline Semaphore Retirement Helpers
 * ============================================================================ */
static int vk_sem_retire_locked(vk_sem_obj_t *so, uint64_t dw) {
    uint64_t max_done_val = 0ull;
    uint64_t rem_max = 0ull;
    int any_done = 0;
    uint32_t keep = 0u;
    for (uint32_t i = 0u; i < so->pend_cnt; i++) {
        if (so->pend[i].target_frame_n <= dw) {
            if (so->pend[i].value > max_done_val) max_done_val = so->pend[i].value;
            any_done = 1;
        } else {
            if (so->pend[i].target_frame_n > rem_max) rem_max = so->pend[i].target_frame_n;
            if (keep != i) so->pend[keep] = so->pend[i];
            keep++;
        }
    }
    so->pend_cnt = keep;
    if (rem_max == 0ull) {
        so->poll_mfn      = 0ull;
        so->poll_first_ns = 0ull;
    }
    __atomic_store_n(&so->max_pend_fn, rem_max, __ATOMIC_RELEASE);
    if (any_done) {
        uint64_t cur = __atomic_load_n(&so->counter, __ATOMIC_ACQUIRE);
        if (max_done_val > cur) {
            __atomic_store_n(&so->counter, max_done_val, __ATOMIC_RELEASE);
            return 1;
        }
    }
    return 0;
}

static void vk_sem_retire_completed(VkDevice dev, vk_sem_obj_t *so) {
    if (!so || (uintptr_t)so < BS_VK_MIN_PTR_HANDLE || !so->is_timeline) return;
    if (__atomic_load_n(&so->max_pend_fn, __ATOMIC_ACQUIRE) == 0ull) return;
    if (!dev) dev = so->dev;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    if (!cli) return;
    uint64_t dw = bs_vk_client_done_frame(cli);
    vk_sync_sem_lock(dev);
    int advanced = vk_sem_retire_locked(so, dw);
    vk_sync_sem_unlock(dev);
    if (advanced) vk_sync_sem_broadcast(dev);
}

static int vk_sem_grow_pend_locked(vk_sem_obj_t *so) {
    uint32_t ncap = so->pend_cap ? (so->pend_cap * 2u) : VK_SEM_INIT_PENDING;
    vk_sem_pend_t *np = (vk_sem_pend_t *)bs_mem_host_realloc(
        NULL, so->pend, (uint64_t)ncap * sizeof(vk_sem_pend_t), 16u);
    if (!np) return 0;
    so->pend     = np;
    so->pend_cap = ncap;
    return 1;
}

static void vk_sem_enqueue_gpu_signal(VkDevice dev, vk_sem_obj_t *so, uint64_t val, uint64_t target_fn) {
    if (!so || (uintptr_t)so < BS_VK_MIN_PTR_HANDLE || !so->is_timeline) return;
    if (!dev) dev = so->dev;
    if (target_fn == 0ull) {
        if (dev) vk_sync_sem_lock(dev);
        uint64_t cur = __atomic_load_n(&so->counter, __ATOMIC_ACQUIRE);
        if (val > cur) __atomic_store_n(&so->counter, val, __ATOMIC_RELEASE);
        if (val > __atomic_load_n(&so->queued_val, __ATOMIC_RELAXED)) __atomic_store_n(&so->queued_val, val, __ATOMIC_RELEASE);
        if (dev) { vk_sync_sem_unlock(dev); vk_sync_sem_broadcast(dev); }
        return;
    }
    vk_sem_retire_completed(dev, so);
    if (dev) vk_sync_sem_lock(dev);
    uint64_t cur = __atomic_load_n(&so->counter, __ATOMIC_ACQUIRE);
    if (val <= cur) {
        if (dev) vk_sync_sem_unlock(dev);
        return;
    }
    for (uint32_t i = 0u; i < so->pend_cnt; i++) {
        if (so->pend[i].target_frame_n == target_fn) {
            if (val > so->pend[i].value) so->pend[i].value = val;
            if (val > __atomic_load_n(&so->queued_val, __ATOMIC_RELAXED)) __atomic_store_n(&so->queued_val, val, __ATOMIC_RELEASE);
            if (target_fn > __atomic_load_n(&so->max_pend_fn, __ATOMIC_RELAXED)) __atomic_store_n(&so->max_pend_fn, target_fn, __ATOMIC_RELEASE);
            if (dev) { vk_sync_sem_unlock(dev); vk_sync_sem_broadcast(dev); }
            return;
        }
    }
    if (so->pend_cnt < so->pend_cap || vk_sem_grow_pend_locked(so)) {
        so->pend[so->pend_cnt].value          = val;
        so->pend[so->pend_cnt].target_frame_n = target_fn;
        so->pend_cnt++;
        if (val > __atomic_load_n(&so->queued_val, __ATOMIC_RELAXED)) __atomic_store_n(&so->queued_val, val, __ATOMIC_RELEASE);
        if (target_fn > __atomic_load_n(&so->max_pend_fn, __ATOMIC_RELAXED)) __atomic_store_n(&so->max_pend_fn, target_fn, __ATOMIC_RELEASE);
    } else if (val > cur) {
        __atomic_store_n(&so->counter, val, __ATOMIC_RELEASE);
        if (val > __atomic_load_n(&so->queued_val, __ATOMIC_RELAXED)) __atomic_store_n(&so->queued_val, val, __ATOMIC_RELEASE);
    }
    if (dev) { vk_sync_sem_unlock(dev); vk_sync_sem_broadcast(dev); }
}

/* ============================================================================
 * Display & Surface Queries (delegated through bs_vk_fe_api.h / bs_vk_wsi.h)
 * ============================================================================ */
VKAPI_ATTR void VKAPI_CALL vkDestroySurfaceKHR(VkInstance i, VkSurfaceKHR s, const VkAllocationCallbacks *a) {
    (void)a;
    if (i && s != VK_NULL_HANDLE) bs_vk_fe_inst_attach_native_window(i, NULL);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice p, uint32_t q,
                                                                    VkSurfaceKHR s, VkBool32 *sup) {
    (void)p; (void)q; (void)s;
    if (sup) *sup = VK_TRUE;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice p, VkSurfaceKHR s,
                                                                         VkSurfaceCapabilitiesKHR *c) {
    if (!c) return VK_SUCCESS;
    bs_mem_zero(NULL, c, sizeof(*c));
    vk_ans_surface_caps_pkt_t sc;
    bs_mem_zero(NULL, &sc, sizeof(sc));
    int sc_ok = bs_vk_fe_phys_surface_caps(p, &sc);
    c->minImageCount = (sc_ok && sc.min_image_count) ? sc.min_image_count : 2u;
    c->maxImageCount = (sc_ok && sc.max_image_count) ? sc.max_image_count : 3u;
    uint32_t ov_w = 0u, ov_h = 0u;
    int has_override = bs_vk_fe_phys_surface_extent(p, s, &ov_w, &ov_h);
    if (has_override) {
        c->currentExtent.width  = ov_w;
        c->currentExtent.height = ov_h;
    } else if (sc_ok && sc.current_w > 0u && sc.current_h > 0u) {
        c->currentExtent.width  = sc.current_w;
        c->currentExtent.height = sc.current_h;
    } else {
        c->currentExtent.width  = 0xFFFFFFFFu;
        c->currentExtent.height = 0xFFFFFFFFu;
    }
    c->minImageExtent.width  = (sc_ok && sc.min_w) ? sc.min_w : 1u;
    c->minImageExtent.height = (sc_ok && sc.min_h) ? sc.min_h : 1u;
    /* Match Win32 VK_KHR_win32_surface contract: maxImageExtent equals currentExtent
     * when bound to a live HWND/override (and Forge's authoritative max_w/max_h otherwise). */
    if (has_override) {
        c->maxImageExtent.width  = ov_w;
        c->maxImageExtent.height = ov_h;
    } else if (sc_ok && sc.max_w > 0u && sc.max_h > 0u) {
        c->maxImageExtent.width  = sc.max_w;
        c->maxImageExtent.height = sc.max_h;
    } else if (c->currentExtent.width != 0xFFFFFFFFu && c->currentExtent.height != 0xFFFFFFFFu) {
        c->maxImageExtent.width  = c->currentExtent.width;
        c->maxImageExtent.height = c->currentExtent.height;
    } else {
        c->maxImageExtent.width  = 7680u;
        c->maxImageExtent.height = 4320u;
    }
    if (c->minImageExtent.width > c->maxImageExtent.width)   c->minImageExtent.width  = c->maxImageExtent.width;
    if (c->minImageExtent.height > c->maxImageExtent.height) c->minImageExtent.height = c->maxImageExtent.height;
    VK_DIAG("SURF_CAPS cur=%ux%u disp=%ux%u@%uHz max=%ux%u",
            c->currentExtent.width, c->currentExtent.height,
            sc.display_w, sc.display_h, sc.refresh_hz,
            c->maxImageExtent.width, c->maxImageExtent.height);
    c->maxImageArrayLayers     = 1u;
    c->supportedTransforms     = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->currentTransform        = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    c->supportedUsageFlags     = (sc_ok && sc.supported_usage)
                                   ? (VkImageUsageFlags)sc.supported_usage
                                   : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceCapabilities2KHR(
    VkPhysicalDevice p, const VkPhysicalDeviceSurfaceInfo2KHR *pInfo, VkSurfaceCapabilities2KHR *pCaps) {
    if (!pInfo || !pCaps) return VK_SUCCESS;
    return vkGetPhysicalDeviceSurfaceCapabilitiesKHR(p, pInfo->surface, &pCaps->surfaceCapabilities);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice p, VkSurfaceKHR s,
                                                                    uint32_t *n, VkSurfaceFormatKHR *f) {
    (void)s;
    if (!n) return VK_SUCCESS;
    vk_ans_surface_caps_pkt_t sc;
    uint32_t total = 0u;
    if (bs_vk_fe_phys_surface_caps(p, &sc) && sc.format_count > 0u) {
        total = (sc.format_count <= 8u) ? sc.format_count : 8u;
    } else {
        sc.formats[0] = (uint32_t)VK_FORMAT_B8G8R8A8_UNORM;
        sc.color_spaces[0] = (uint32_t)VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        total = 1u;
    }
    uint32_t cnt = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(n, f, total, &cnt);
    for (uint32_t i = 0u; i < cnt; i++) {
        f[i].format     = (VkFormat)sc.formats[i];
        f[i].colorSpace = (VkColorSpaceKHR)sc.color_spaces[i];
    }
    return vr;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceFormats2KHR(
    VkPhysicalDevice p, const VkPhysicalDeviceSurfaceInfo2KHR *pInfo,
    uint32_t *pCount, VkSurfaceFormat2KHR *pFormats) {
    if (!pCount) return VK_SUCCESS;
    VkSurfaceFormatKHR tmp[8];
    uint32_t n = 8u;
    vkGetPhysicalDeviceSurfaceFormatsKHR(p, pInfo ? pInfo->surface : VK_NULL_HANDLE, &n, tmp);
    uint32_t cnt = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(pCount, pFormats, n, &cnt);
    for (uint32_t i = 0u; i < cnt; i++) pFormats[i].surfaceFormat = tmp[i];
    return vr;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice p, VkSurfaceKHR s,
                                                                         uint32_t *n, VkPresentModeKHR *m) {
    (void)s;
    if (!n) return VK_SUCCESS;
    vk_ans_surface_caps_pkt_t sc;
    uint32_t total = 0u;
    if (bs_vk_fe_phys_surface_caps(p, &sc) && sc.present_mode_count > 0u) {
        total = (sc.present_mode_count <= 4u) ? sc.present_mode_count : 4u;
    } else {
        sc.present_modes[0] = (uint32_t)VK_PRESENT_MODE_FIFO_KHR;
        total = 1u;
    }
    uint32_t cnt = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(n, m, total, &cnt);
    for (uint32_t i = 0u; i < cnt; i++) m[i] = (VkPresentModeKHR)sc.present_modes[i];
    return vr;
}

/* ============================================================================
 * Swapchain & Presentation
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR *ci,
                                                    const VkAllocationCallbacks *al, VkSwapchainKHR *pSwap) {
    (void)al;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !ci || !pSwap) return VK_ERROR_INITIALIZATION_FAILED;
    vk_swapchain_obj_t *sc = (vk_swapchain_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_swapchain_obj_t));
    if (!sc) return VK_ERROR_OUT_OF_HOST_MEMORY;
    sc->dev         = device;
    sc->width       = ci->imageExtent.width  ? ci->imageExtent.width  : 800u;
    sc->height      = ci->imageExtent.height ? ci->imageExtent.height : 600u;
    sc->image_count = (ci->minImageCount >= 2u && ci->minImageCount <= 3u) ? ci->minImageCount : 2u;
    VK_TRACE("vkCreateSwapchainKHR %ux%u imgs=%u", sc->width, sc->height, sc->image_count);
    VK_DIAG("SWAPCHAIN %ux%u fmt=%d imgs=%u usage=0x%x", sc->width, sc->height, (int)ci->imageFormat, sc->image_count, ci->imageUsage);
    bs_vk_fe_swap_cfg_in_t sc_in = { sc->width, sc->height, ci->imageExtent.width, ci->imageExtent.height };
    bs_vk_fe_swap_cfg_out_t sc_out = { 1u, 0u };
    bs_vk_fe_dev_swapchain_config(device, &sc_in, &sc_out);
    uint32_t windowed = sc_out.windowed, flags = sc_out.flags;

    vk_create_swapchain_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.width           = sc->width;
    pkt.height          = sc->height;
    pkt.windowed        = windowed;
    pkt.enable_depth    = 1u;
    pkt.vk_format       = (uint32_t)ci->imageFormat;
    pkt.present_mode    = (uint32_t)ci->presentMode;
    pkt.min_image_count = ci->minImageCount;
    pkt.flags           = flags;
    pkt.vk_color_space  = (uint32_t)ci->imageColorSpace;
    if (bs_vk_client_send_pkt(cli, VK_KIND_CREATE_SWAPCHAIN, &pkt, (uint32_t)sizeof(pkt)) != BS_VK_CLI_OK) {
        bs_mem_host_free(NULL, sc);
        return VK_ERROR_DEVICE_LOST;
    }

    *pSwap = (VkSwapchainKHR)(uintptr_t)sc;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySwapchainKHR(VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    bs_mem_host_free(NULL, (void *)(uintptr_t)s);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *imgs) {
    (void)d;
    vk_swapchain_obj_t *sc = (vk_swapchain_obj_t *)(uintptr_t)s;
    uint32_t total = (sc && sc->image_count >= 2u && sc->image_count <= 3u) ? sc->image_count : 2u;
    if (!n) return VK_SUCCESS;
    uint32_t cnt = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(n, imgs, total, &cnt);
    for (uint32_t i = 0u; i < cnt; i++) {
        imgs[i] = (VkImage)(uintptr_t)(VK_WIRE_SWAPCHAIN_TEX_BASE + i);
    }
    return vr;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice d, VkSwapchainKHR s, uint64_t to,
                                                     VkSemaphore sem, VkFence fen, uint32_t *pIdx) {
    (void)to; (void)sem;
    uint64_t t0_acq = bs_vk_fe_dev_prof_begin(d);
    vk_swapchain_obj_t *sc = (vk_swapchain_obj_t *)(uintptr_t)s;
    bs_vk_fe_dev_wsi_nudge(d);
    uint32_t total = (sc && sc->image_count >= 2u && sc->image_count <= 3u) ? sc->image_count : 2u;
    uint32_t out_idx = sc ? ((sc->img_idx++) % total) : 0u;
    VK_TRACE("vkAcquireNextImageKHR idx=%u", sc ? out_idx : 999u);
    if (pIdx) *pIdx = out_idx;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    vk_fence_obj_t *fo = (vk_fence_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)fen, VK_FENCE_MAGIC);
    if (fo && fo->fence_id != 0u && cli) {
        uint64_t prev_fn = (sc && out_idx < 4u) ? sc->img_present_fn[out_idx] : 0ull;
        uint64_t done_fn = (prev_fn > 0ull) ? bs_vk_client_done_frame(cli) : 0ull;
        vk_fence_ctrl_pkt_t fp;
        bs_mem_zero(NULL, &fp, sizeof(fp));
        fp.fence_id = fo->fence_id;
        if (prev_fn > 0ull && done_fn < prev_fn) {
            fp.op             = VK_FENCE_CTRL_BIND_FRAME;
            fp.target_frame_n = prev_fn;
        } else {
            fp.op             = VK_FENCE_CTRL_SIGNAL_NOW;
        }
        (void)bs_vk_client_send_pkt(cli, VK_KIND_FENCE_CTRL, &fp, (uint32_t)sizeof(fp));
    }
    bs_vk_fe_dev_prof_end(d, BS_VK_FE_PROF_ACQUIRE, t0_acq);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDevicePresentRectanglesKHR(
    VkPhysicalDevice physicalDevice, VkSurfaceKHR surface, uint32_t *pRectCount, VkRect2D *pRects) {
    if (!pRectCount) return VK_SUCCESS;
    VkSurfaceCapabilitiesKHR caps;
    bs_mem_zero(NULL, &caps, sizeof(caps));
    (void)vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &caps);
    uint32_t cnt = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(pRectCount, pRects, 1u, &cnt);
    if (cnt >= 1u && pRects) {
        pRects[0].offset.x = 0;
        pRects[0].offset.y = 0;
        pRects[0].extent   = caps.currentExtent;
    }
    return vr;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetDeviceGroupPresentCapabilitiesKHR(
    VkDevice device, VkDeviceGroupPresentCapabilitiesKHR *pCaps) {
    (void)device;
    if (!pCaps) return VK_SUCCESS;
    bs_mem_zero(NULL, pCaps->presentMask, sizeof(pCaps->presentMask));
    pCaps->presentMask[0] = 1u;
    pCaps->modes          = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetDeviceGroupSurfacePresentModesKHR(
    VkDevice device, VkSurfaceKHR surface, VkDeviceGroupPresentModeFlagsKHR *pModes) {
    (void)device; (void)surface;
    if (pModes) *pModes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImage2KHR(
    VkDevice device, const VkAcquireNextImageInfoKHR *pAcquireInfo, uint32_t *pImageIndex) {
    if (!pAcquireInfo) return VK_ERROR_INITIALIZATION_FAILED;
    return vkAcquireNextImageKHR(device, pAcquireInfo->swapchain, pAcquireInfo->timeout,
                                 pAcquireInfo->semaphore, pAcquireInfo->fence, pImageIndex);
}

static void vk_sync_pump_pending_submits(VkDevice dev);

VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *pPresentInfo) {
    VkDevice dev = bs_vk_fe_queue_dev(queue);
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    if (dev) vk_sync_pump_pending_submits(dev);
    uint32_t sc_cnt = pPresentInfo ? pPresentInfo->swapchainCount : 0u;
    uint64_t pn = bs_vk_fe_dev_next_present_n(dev);
    uint32_t in_flight = 2u;
    bs_vk_fe_dev_wsi_on_present(dev, &in_flight);
    uint64_t wait_fn = 0ull;
    uint64_t tc0_ns = bs_vk_fe_dev_prof_begin(dev);
    uint64_t fn = bs_vk_fe_sync_commit_present(dev, in_flight, &wait_fn);
    bs_vk_fe_dev_prof_end(dev, BS_VK_FE_PROF_COMMIT, tc0_ns);
    if (fn == 0ull) {
        if (pPresentInfo && pPresentInfo->pResults) {
            for (uint32_t i = 0u; i < sc_cnt; i++) pPresentInfo->pResults[i] = VK_ERROR_DEVICE_LOST;
        }
        return VK_ERROR_DEVICE_LOST;
    }
    if (pPresentInfo && pPresentInfo->pSwapchains && pPresentInfo->pImageIndices) {
        for (uint32_t i = 0u; i < sc_cnt; i++) {
            vk_swapchain_obj_t *sc = (vk_swapchain_obj_t *)(uintptr_t)pPresentInfo->pSwapchains[i];
            uint32_t img_i = pPresentInfo->pImageIndices[i];
            if (sc && img_i < 4u) sc->img_present_fn[img_i] = fn;
        }
    }
    if (pn <= 10ull || (pn % 200ull) == 0ull) {
        VK_TRACE("vkQueuePresentKHR present=%llu fn=%llu wait=%llu",
                 (unsigned long long)pn, (unsigned long long)fn, (unsigned long long)wait_fn);
    }

    bs_vk_fe_dev_wsi_nudge(dev);

    uint64_t tw0_ns = bs_vk_fe_dev_prof_present_begin(dev, pn);
    uint64_t tw1_ns = 0ull;
    if (wait_fn > 0ull && cli) {
        if (bs_vk_fe_wait_frame_timeout(dev, wait_fn, UINT64_MAX, 0ull) != BS_VK_CLI_OK) {
            if (pPresentInfo && pPresentInfo->pResults) {
                for (uint32_t i = 0u; i < sc_cnt; i++) pPresentInfo->pResults[i] = VK_ERROR_DEVICE_LOST;
            }
            return VK_ERROR_DEVICE_LOST;
        }
    }
    if (pPresentInfo && pPresentInfo->pResults) {
        for (uint32_t i = 0u; i < sc_cnt; i++) {
            pPresentInfo->pResults[i] = VK_SUCCESS;
        }
    }
    if (tw0_ns != 0ull) tw1_ns = bs_vk_os_time_ns();
    bs_vk_fe_dev_wsi_nudge(dev);
    bs_vk_fe_retire_completed(dev);
    bs_vk_fe_dev_prof_present_end(dev, tw0_ns, tw1_ns, fn);
    return VK_SUCCESS;
}

/* ============================================================================
 * Queue Submission, Idle, Semaphores (Binary + Timeline) & Fences
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphores(VkDevice device, const VkSemaphoreWaitInfo *pWaitInfo, uint64_t timeout);

static const VkTimelineSemaphoreSubmitInfo *vk_submit_find_timeline_info(const void *pNext) {
    return (const VkTimelineSemaphoreSubmitInfo *)bs_vk_fe_find_pnext_const(
        pNext, VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO);
}

static uint32_t vk_submit_extract_tl_ops(const VkSubmitInfo *sub, int is_wait,
                                         vk_pend_sem_op_t *dst, uint32_t cap) {
    const VkSemaphore *sems = is_wait ? sub->pWaitSemaphores : sub->pSignalSemaphores;
    uint32_t cnt            = is_wait ? sub->waitSemaphoreCount : sub->signalSemaphoreCount;
    if (cnt == 0u || !sems) return 0u;
    const VkTimelineSemaphoreSubmitInfo *ts = vk_submit_find_timeline_info(sub->pNext);
    const uint64_t *vals = ts ? (is_wait ? ts->pWaitSemaphoreValues : ts->pSignalSemaphoreValues) : NULL;
    uint32_t vcnt        = ts ? (is_wait ? ts->waitSemaphoreValueCount : ts->signalSemaphoreValueCount) : 0u;
    if (!vals || vcnt == 0u) return 0u;
    if (vcnt < cnt) cnt = vcnt;
    uint32_t out = 0u;
    for (uint32_t i = 0u; i < cnt; i++) {
        vk_sem_obj_t *so = (vk_sem_obj_t *)(uintptr_t)sems[i];
        if (so && (uintptr_t)so >= BS_VK_MIN_PTR_HANDLE && so->is_timeline) {
            if (dst && out < cap) {
                dst[out].sem = so;
                dst[out].val = vals[i];
            }
            out++;
        }
    }
    return out;
}

static void vk_submit_bind_fence_locked(bs_vk_client_t *cli, vk_fence_obj_t *fo) {
    if (!cli || !fo || fo->fence_id == 0u) return;
    vk_fence_ctrl_pkt_t fp;
    bs_mem_zero(NULL, &fp, sizeof(fp));
    fp.op       = VK_FENCE_CTRL_BIND_FRAME;
    fp.fence_id = fo->fence_id;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_FENCE_CTRL, &fp, (uint32_t)sizeof(fp));
}

static VkResult vk_sync_dispatch_submit_now(VkDevice dev, uint64_t sn,
                                            uint32_t cb_cnt, const VkCommandBuffer *cbs,
                                            const vk_pend_sem_op_t *sigs, uint32_t sc,
                                            vk_fence_obj_t *fo) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    vk_sync_submit_lock(dev);
    VkResult err = (cb_cnt > 0u && cbs) ? bs_vk_fe_cmdbuf_submit_batch(dev, sn, cb_cnt, cbs) : VK_SUCCESS;
    if (err == VK_SUCCESS && fo) vk_submit_bind_fence_locked(cli, fo);
    vk_sync_submit_unlock(dev);
    if (err != VK_SUCCESS) return err;
    if (sc > 0u && sigs) {
        uint64_t target_fn = 0ull;
        if (!bs_vk_fe_sync_commit_submit(dev, 1u, 0ull, &target_fn)) return VK_ERROR_DEVICE_LOST;
        for (uint32_t i = 0u; i < sc; i++) {
            vk_sem_enqueue_gpu_signal(dev, sigs[i].sem, sigs[i].val, target_fn);
        }
    }
    return VK_SUCCESS;
}

static int vk_sigs_unblock_earlier_locked(const vk_sync_dev_state_t *st, uint32_t limit,
                                          const vk_pend_sem_op_t *sigs, uint32_t sc) {
    if (!st || !sigs || sc == 0u) return 0;
    for (uint32_t j = 0u; j < limit; j++) {
        const vk_pend_submit_t *p = &st->pend_subs[j];
        for (uint32_t w = 0u; w < p->wait_cnt; w++) {
            for (uint32_t s = 0u; s < sc; s++) {
                if (sigs[s].sem == p->waits[w].sem && sigs[s].val >= p->waits[w].val) return 1;
            }
        }
    }
    return 0;
}

static int vk_submit_waits_ready_locked(const vk_pend_sem_op_t *waits, uint32_t wc, uint64_t dw) {
    for (uint32_t i = 0u; i < wc; i++) {
        vk_sem_obj_t *so = waits[i].sem;
        if (!so) continue;
        if (dw > 0ull) (void)vk_sem_retire_locked(so, dw);
        if (__atomic_load_n(&so->queued_val, __ATOMIC_ACQUIRE) < waits[i].val) return 0;
    }
    return 1;
}

static int vk_sync_enqueue_pending_locked(vk_sync_dev_state_t *st, const vk_pend_submit_t *in) {
    if (st->pend_sub_cnt >= st->pend_sub_cap) {
        uint32_t ncap = st->pend_sub_cap ? (st->pend_sub_cap * 2u) : 16u;
        vk_pend_submit_t *na = (vk_pend_submit_t *)bs_mem_host_realloc(
            NULL, st->pend_subs, (uint64_t)ncap * sizeof(vk_pend_submit_t), 16u);
        if (!na) return 0;
        st->pend_subs    = na;
        st->pend_sub_cap = ncap;
    }
    uint32_t idx = st->pend_sub_cnt;
    st->pend_subs[idx] = *in;
    __atomic_store_n(&st->pend_sub_cnt, idx + 1u, __ATOMIC_RELEASE);
    if (in->fence) __atomic_add_fetch(&in->fence->pending_submits, 1u, __ATOMIC_RELEASE);
    return 1;
}

static int vk_sync_pop_ready_locked(vk_sync_dev_state_t *st, uint64_t dw, vk_pend_submit_t *out) {
    uint32_t cnt = st->pend_sub_cnt;
    for (uint32_t i = 0u; i < cnt; i++) {
        const vk_pend_submit_t *e = &st->pend_subs[i];
        int ready = 1;
        if (e->wait_batch_sn != 0ull) {
            for (uint32_t j = 0u; j < i; j++) {
                if (st->pend_subs[j].sn == e->wait_batch_sn) { ready = 0; break; }
            }
        } else {
            if (i > 0u && !vk_sigs_unblock_earlier_locked(st, i, e->sigs, e->sig_cnt)) continue;
            ready = vk_submit_waits_ready_locked(e->waits, e->wait_cnt, dw);
        }
        if (ready) {
            *out = st->pend_subs[i];
            for (uint32_t k = i + 1u; k < cnt; k++) st->pend_subs[k - 1u] = st->pend_subs[k];
            __atomic_store_n(&st->pend_sub_cnt, cnt - 1u, __ATOMIC_RELEASE);
            return 1;
        }
    }
    return 0;
}

static void vk_sync_pump_pending_submits(VkDevice dev) {
    vk_sync_dev_state_t *st = vk_sync_state(dev);
    if (!st || __atomic_load_n(&st->pend_sub_cnt, __ATOMIC_ACQUIRE) == 0u) return;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    for (;;) {
        uint64_t dw = cli ? bs_vk_client_done_frame(cli) : 0ull;
        vk_pend_submit_t item;
        bs_vk_mutex_lock(&st->sem_lock);
        int got = vk_sync_pop_ready_locked(st, dw, &item);
        bs_vk_mutex_unlock(&st->sem_lock);
        if (!got) break;
        VkResult dr = vk_sync_dispatch_submit_now(dev, item.sn, item.cb_cnt, item.cbs,
                                                  item.sigs, item.sig_cnt, item.fence);
        if (dr != VK_SUCCESS) {
            bs_vk_fe_nibbler_emit_dev(dev, VK_FE_NIB_VK_ERROR, VK_FE_OP_WAIT_SEMAPHORES,
                                      (uint32_t)item.sn, item.cb_cnt, (uint32_t)dr);
        }
        if (item.fence) {
            bs_vk_mutex_lock(&st->sem_lock);
            __atomic_sub_fetch(&item.fence->pending_submits, 1u, __ATOMIC_RELEASE);
            bs_vk_mutex_unlock(&st->sem_lock);
            bs_vk_cond_broadcast(&st->sem_cv);
        }
        vk_pend_submit_free_members(&item);
    }
}

static VkResult vk_submit_defer_one(vk_sync_dev_state_t *st, uint64_t sn, const VkSubmitInfo *sub,
                                    uint32_t wc, uint32_t sc, vk_fence_obj_t *fo) {
    vk_pend_submit_t ps;
    bs_mem_zero(NULL, &ps, sizeof(ps));
    ps.sn       = sn;
    ps.cb_cnt   = (sub->pCommandBuffers) ? sub->commandBufferCount : 0u;
    ps.wait_cnt = wc;
    ps.sig_cnt  = sc;
    ps.fence    = fo;
    if (ps.cb_cnt > 0u) {
        ps.cbs = (VkCommandBuffer *)bs_mem_host_alloc(NULL, (uint64_t)ps.cb_cnt * sizeof(VkCommandBuffer), 16u);
        if (!ps.cbs) return VK_ERROR_OUT_OF_HOST_MEMORY;
        (void)bs_mem_copy(NULL, ps.cbs, (uint64_t)ps.cb_cnt * sizeof(VkCommandBuffer),
                          sub->pCommandBuffers, (uint64_t)ps.cb_cnt * sizeof(VkCommandBuffer));
    }
    if (wc > 0u) {
        ps.waits = (vk_pend_sem_op_t *)bs_mem_host_alloc(NULL, (uint64_t)wc * sizeof(vk_pend_sem_op_t), 16u);
        if (!ps.waits) { vk_pend_submit_free_members(&ps); return VK_ERROR_OUT_OF_HOST_MEMORY; }
        (void)vk_submit_extract_tl_ops(sub, 1, ps.waits, wc);
    }
    if (sc > 0u) {
        ps.sigs = (vk_pend_sem_op_t *)bs_mem_host_alloc(NULL, (uint64_t)sc * sizeof(vk_pend_sem_op_t), 16u);
        if (!ps.sigs) { vk_pend_submit_free_members(&ps); return VK_ERROR_OUT_OF_HOST_MEMORY; }
        (void)vk_submit_extract_tl_ops(sub, 0, ps.sigs, sc);
    }
    bs_vk_mutex_lock(&st->sem_lock);
    int ok = vk_sync_enqueue_pending_locked(st, &ps);
    bs_vk_mutex_unlock(&st->sem_lock);
    if (!ok) { vk_pend_submit_free_members(&ps); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    return VK_SUCCESS;
}

static VkResult vk_submit_one_nonblocking(VkDevice dev, vk_sync_dev_state_t *st, uint64_t sn,
                                          const VkSubmitInfo *sub, vk_fence_obj_t *fo, int *io_deferred) {
    uint32_t wc = vk_submit_extract_tl_ops(sub, 1, NULL, 0u);
    uint32_t sc = vk_submit_extract_tl_ops(sub, 0, NULL, 0u);
    vk_pend_sem_op_t w_stack[16], s_stack[16];
    vk_pend_sem_op_t *waits = (wc <= 16u) ? w_stack
        : (vk_pend_sem_op_t *)bs_mem_host_alloc(NULL, (uint64_t)wc * sizeof(vk_pend_sem_op_t), 16u);
    if (wc > 0u && !waits) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (wc > 0u) (void)vk_submit_extract_tl_ops(sub, 1, waits, wc);

    vk_pend_sem_op_t *sigs = (sc <= 16u) ? s_stack
        : (vk_pend_sem_op_t *)bs_mem_host_alloc(NULL, (uint64_t)sc * sizeof(vk_pend_sem_op_t), 16u);
    if (sc > 0u && !sigs) {
        if (waits && waits != w_stack) bs_mem_host_free(NULL, waits);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (sc > 0u) (void)vk_submit_extract_tl_ops(sub, 0, sigs, sc);

    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    uint64_t dw = (wc > 0u && cli) ? bs_vk_client_done_frame(cli) : 0ull;
    int ready = 1;
    if (st) {
        bs_vk_mutex_lock(&st->sem_lock);
        if (st->pend_sub_cnt > 0u && !vk_sigs_unblock_earlier_locked(st, st->pend_sub_cnt, sigs, sc)) {
            ready = 0;
        } else if (wc > 0u) {
            ready = vk_submit_waits_ready_locked(waits, wc, dw);
        }
        bs_vk_mutex_unlock(&st->sem_lock);
    }
    if (waits && waits != w_stack) bs_mem_host_free(NULL, waits);
    if (!ready && st) {
        if (sigs && sigs != s_stack) bs_mem_host_free(NULL, sigs);
        *io_deferred = 1;
        return vk_submit_defer_one(st, sn, sub, wc, sc, fo);
    }
    VkResult err = vk_sync_dispatch_submit_now(dev, sn, sub->commandBufferCount, sub->pCommandBuffers,
                                               sigs, sc, fo);
    if (sigs && sigs != s_stack) bs_mem_host_free(NULL, sigs);
    if (err == VK_SUCCESS && sc > 0u) vk_sync_pump_pending_submits(dev);
    return err;
}

static VkResult vk_submit_finalize_batch_fence(VkDevice dev, vk_sync_dev_state_t *st,
                                               uint64_t sn, vk_fence_obj_t *fo) {
    if (!fo || fo->fence_id == 0u) return VK_SUCCESS;
    vk_sync_pump_pending_submits(dev);
    int still_pend = 0;
    if (st) {
        bs_vk_mutex_lock(&st->sem_lock);
        for (uint32_t i = 0u; i < st->pend_sub_cnt; i++) {
            if (st->pend_subs[i].sn == sn) { still_pend = 1; break; }
        }
        if (still_pend) {
            vk_pend_submit_t tail;
            bs_mem_zero(NULL, &tail, sizeof(tail));
            tail.sn            = sn;
            tail.wait_batch_sn = sn;
            tail.fence         = fo;
            int ok = vk_sync_enqueue_pending_locked(st, &tail);
            bs_vk_mutex_unlock(&st->sem_lock);
            return ok ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        bs_vk_mutex_unlock(&st->sem_lock);
    }
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    vk_sync_submit_lock(dev);
    vk_submit_bind_fence_locked(cli, fo);
    vk_sync_submit_unlock(dev);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit(VkQueue queue, uint32_t submitCount,
                                             const VkSubmitInfo *pSubmits, VkFence fence) {
    VkDevice dev = bs_vk_fe_queue_dev(queue);
    vk_sync_dev_state_t *sst = vk_sync_state(dev);
    vk_fence_obj_t *fo = (vk_fence_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)fence, VK_FENCE_MAGIC);
    uint64_t sn = sst ? __atomic_add_fetch(&sst->submit_n, 1ull, __ATOMIC_RELAXED) : 0ull;
    if (sn <= 25ull || (sn % 200ull) == 0ull) {
        VK_TRACE("vkQueueSubmit sn=%llu cnt=%u tid=%llu",
                 (unsigned long long)sn, submitCount, (unsigned long long)bs_vk_os_tid());
    }
    uint64_t ts0_ns = bs_vk_fe_dev_prof_submit_begin(dev);
    if (dev) vk_sync_pump_pending_submits(dev);
    int any_deferred = 0;
    int fence_handled = 0;
    for (uint32_t s = 0u; s < submitCount && pSubmits; s++) {
        vk_fence_obj_t *sub_fo = (s + 1u == submitCount && !any_deferred) ? fo : NULL;
        if (sub_fo) fence_handled = 1;
        VkResult err = vk_submit_one_nonblocking(dev, sst, sn, &pSubmits[s], sub_fo, &any_deferred);
        if (err != VK_SUCCESS) return err;
    }
    if (fo && !fence_handled) {
        VkResult ferr = vk_submit_finalize_batch_fence(dev, sst, sn, fo);
        if (ferr != VK_SUCCESS) return ferr;
    }
    if (any_deferred && dev) vk_sync_pump_pending_submits(dev);
    bs_vk_fe_dev_prof_submit_end(dev, ts0_ns);
    return VK_SUCCESS;
}

static int vk_submit2_sum(uint32_t cnt, const VkSubmitInfo2 *subs,
                          uint32_t *out_cb, uint32_t *out_w, uint32_t *out_s) {
    uint64_t tcb = 0ull, tw = 0ull, ts = 0ull;
    for (uint32_t i = 0u; i < cnt; i++) {
        tcb += subs[i].pCommandBufferInfos ? (uint64_t)subs[i].commandBufferInfoCount : 0ull;
        tw  += subs[i].pWaitSemaphoreInfos ? (uint64_t)subs[i].waitSemaphoreInfoCount : 0ull;
        ts  += subs[i].pSignalSemaphoreInfos ? (uint64_t)subs[i].signalSemaphoreInfoCount : 0ull;
        if (tcb > 1048576ull || tw > 1048576ull || ts > 1048576ull) return 0;
    }
    *out_cb = (uint32_t)tcb; *out_w = (uint32_t)tw; *out_s = (uint32_t)ts;
    return 1;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue queue, uint32_t submitCount,
                                              const VkSubmitInfo2 *pSubmits, VkFence fence) {
    if (submitCount == 0u || !pSubmits) {
        return (fence != VK_NULL_HANDLE) ? vkQueueSubmit(queue, 0u, NULL, fence) : VK_SUCCESS;
    }
    if (submitCount > 65536u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t tot_cb = 0u, tot_w = 0u, tot_s = 0u;
    if (!vk_submit2_sum(submitCount, pSubmits, &tot_cb, &tot_w, &tot_s)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkSubmitInfo si_s[8]; VkTimelineSemaphoreSubmitInfo ts_s[8];
    VkCommandBuffer cb_s[64]; VkSemaphore w_s[64], sg_s[64];
    uint64_t wv_s[64], sv_s[64]; VkPipelineStageFlags ws_s[64];
    VkSubmitInfo *sis = (submitCount <= 8u) ? si_s : (VkSubmitInfo *)bs_mem_host_alloc(NULL, (size_t)submitCount * sizeof(*sis), 16u);
    VkTimelineSemaphoreSubmitInfo *tss = (submitCount <= 8u) ? ts_s : (VkTimelineSemaphoreSubmitInfo *)bs_mem_host_alloc(NULL, (size_t)submitCount * sizeof(*tss), 16u);
    VkCommandBuffer *cbs = (tot_cb <= 64u) ? cb_s : (VkCommandBuffer *)bs_mem_host_alloc(NULL, (size_t)tot_cb * sizeof(*cbs), 16u);
    VkSemaphore *waits = (tot_w <= 64u) ? w_s : (VkSemaphore *)bs_mem_host_alloc(NULL, (size_t)tot_w * sizeof(*waits), 16u);
    uint64_t *wvals = (tot_w <= 64u) ? wv_s : (uint64_t *)bs_mem_host_alloc(NULL, (size_t)tot_w * sizeof(*wvals), 16u);
    VkPipelineStageFlags *wstgs = (tot_w <= 64u) ? ws_s : (VkPipelineStageFlags *)bs_mem_host_alloc(NULL, (size_t)tot_w * sizeof(*wstgs), 16u);
    VkSemaphore *sigs = (tot_s <= 64u) ? sg_s : (VkSemaphore *)bs_mem_host_alloc(NULL, (size_t)tot_s * sizeof(*sigs), 16u);
    uint64_t *svals = (tot_s <= 64u) ? sv_s : (uint64_t *)bs_mem_host_alloc(NULL, (size_t)tot_s * sizeof(*svals), 16u);
    VkResult res = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (sis && tss && cbs && waits && wvals && wstgs && sigs && svals) {
        uint32_t oc = 0u, ow = 0u, os = 0u;
        for (uint32_t i = 0u; i < submitCount; i++) {
            const VkSubmitInfo2 *s2 = &pSubmits[i];
            uint32_t n = s2->pCommandBufferInfos ? s2->commandBufferInfoCount : 0u;
            uint32_t wc = s2->pWaitSemaphoreInfos ? s2->waitSemaphoreInfoCount : 0u;
            uint32_t sc = s2->pSignalSemaphoreInfos ? s2->signalSemaphoreInfoCount : 0u;
            for (uint32_t j = 0u; j < n; j++) cbs[oc + j] = s2->pCommandBufferInfos[j].commandBuffer;
            for (uint32_t j = 0u; j < wc; j++) {
                waits[ow + j] = s2->pWaitSemaphoreInfos[j].semaphore;
                wvals[ow + j] = s2->pWaitSemaphoreInfos[j].value;
                wstgs[ow + j] = (VkPipelineStageFlags)(s2->pWaitSemaphoreInfos[j].stageMask & 0xFFFFFFFFull);
            }
            for (uint32_t j = 0u; j < sc; j++) { sigs[os + j] = s2->pSignalSemaphoreInfos[j].semaphore; svals[os + j] = s2->pSignalSemaphoreInfos[j].value; }
            tss[i] = (VkTimelineSemaphoreSubmitInfo){ VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, wc, wc ? &wvals[ow] : NULL, sc, sc ? &svals[os] : NULL };
            sis[i] = (VkSubmitInfo){ VK_STRUCTURE_TYPE_SUBMIT_INFO, (wc || sc) ? &tss[i] : NULL, wc, wc ? &waits[ow] : NULL, wc ? &wstgs[ow] : NULL, n, n ? &cbs[oc] : NULL, sc, sc ? &sigs[os] : NULL };
            oc += n; ow += wc; os += sc;
        }
        res = vkQueueSubmit(queue, submitCount, sis, fence);
    }
    if (sis   && sis   != si_s) bs_mem_host_free(NULL, sis);
    if (tss   && tss   != ts_s) bs_mem_host_free(NULL, tss);
    if (cbs   && cbs   != cb_s) bs_mem_host_free(NULL, cbs);
    if (waits && waits != w_s)  bs_mem_host_free(NULL, waits);
    if (wvals && wvals != wv_s) bs_mem_host_free(NULL, wvals);
    if (wstgs && wstgs != ws_s) bs_mem_host_free(NULL, wstgs);
    if (sigs  && sigs  != sg_s) bs_mem_host_free(NULL, sigs);
    if (svals && svals != sv_s) bs_mem_host_free(NULL, svals);
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueBindSparse(VkQueue q, uint32_t c, const VkBindSparseInfo *b, VkFence f) {
    uint32_t has_binds = 0u;
    for (uint32_t i = 0u; b && i < c; i++) {
        if (b[i].bufferBindCount || b[i].imageOpaqueBindCount || b[i].imageBindCount) has_binds++;
    }
    if (has_binds > 0u) {
        bs_vk_fe_nibbler_emit_dev(bs_vk_fe_queue_dev(q), VK_FE_NIB_STUB_CALLED,
                                  VK_FE_OP_QUEUE_BIND_SPARSE, c, has_binds, c);
    }
    if (c == 0u || !b) return (f != VK_NULL_HANDLE) ? vkQueueSubmit(q, 0u, NULL, f) : VK_SUCCESS;
    if (c > 65536u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkSubmitInfo si_s[8];
    VkSubmitInfo *sis = (c <= 8u) ? si_s : (VkSubmitInfo *)bs_mem_host_alloc(NULL, (size_t)c * sizeof(*sis), 16u);
    if (!sis) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0u; i < c; i++) {
        sis[i] = (VkSubmitInfo){
            VK_STRUCTURE_TYPE_SUBMIT_INFO, b[i].pNext,
            b[i].pWaitSemaphores ? b[i].waitSemaphoreCount : 0u, b[i].pWaitSemaphores, NULL,
            0u, NULL,
            b[i].pSignalSemaphores ? b[i].signalSemaphoreCount : 0u, b[i].pSignalSemaphores
        };
    }
    VkResult res = vkQueueSubmit(q, c, sis, f);
    if (sis != si_s) bs_mem_host_free(NULL, sis);
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue queue) {
    VkDevice dev = bs_vk_fe_queue_dev(queue);
    if (dev) {
        vk_sync_pump_pending_submits(dev);
        bs_vk_fe_sync_drain(dev);
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice d) {
    if (d) {
        vk_sync_pump_pending_submits(d);
        bs_vk_fe_sync_drain(d);
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice d, const VkSemaphoreCreateInfo *c,
                                                 const VkAllocationCallbacks *a, VkSemaphore *s) {
    (void)a;
    if (!s) return VK_ERROR_INITIALIZATION_FAILED;
    vk_sem_obj_t *so = (vk_sem_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_sem_obj_t));
    if (!so) return VK_ERROR_OUT_OF_HOST_MEMORY;
    so->dev = d;
    if (c) {
        const VkSemaphoreTypeCreateInfo *ti =
            (const VkSemaphoreTypeCreateInfo *)bs_vk_fe_find_pnext_const(
                c->pNext, VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
        if (ti && ti->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE) {
            so->is_timeline = 1;
            so->counter     = ti->initialValue;
            so->queued_val  = ti->initialValue;
        }
    }
    *s = (VkSemaphore)(uintptr_t)so;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(VkDevice d, VkSemaphore s, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    if ((uintptr_t)s >= BS_VK_MIN_PTR_HANDLE) {
        vk_sem_obj_t *so = (vk_sem_obj_t *)(uintptr_t)s;
        bs_mem_host_free(NULL, so->pend);
        bs_mem_host_free(NULL, so);
    }
}

static const uint64_t kVkSemPollFlushNs = 2000000ull; /* 2.0 ms poll-flush throttle window */

static int vk_sem_poll_should_flush(VkDevice dev, vk_sem_obj_t *so, uint64_t mfn) {
    int do_flush = 0;
    vk_sync_sem_lock(dev);
    if (mfn > bs_vk_fe_dev_last_forge_seq(dev)) {
        uint64_t now_ns = bs_vk_os_time_ns();
        if (so->poll_mfn != mfn || so->poll_first_ns == 0ull) {
            so->poll_mfn      = mfn;
            so->poll_first_ns = now_ns;
        } else if (now_ns >= so->poll_first_ns && (now_ns - so->poll_first_ns) >= kVkSemPollFlushNs) {
            so->poll_first_ns = now_ns; /* Re-arm before unlock so concurrent pollers do not double-flush */
            do_flush = 1;
        }
    }
    vk_sync_sem_unlock(dev);
    return do_flush;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSemaphoreCounterValue(VkDevice device, VkSemaphore semaphore, uint64_t *pValue) {
    vk_sem_obj_t *s = (vk_sem_obj_t *)(uintptr_t)semaphore;
    VkDevice dev = device ? device : ((s && (uintptr_t)s >= BS_VK_MIN_PTR_HANDLE) ? s->dev : VK_NULL_HANDLE);
    if (dev) vk_sync_pump_pending_submits(dev);
    if (s && (uintptr_t)s >= BS_VK_MIN_PTR_HANDLE && s->is_timeline && bs_vk_fe_dev_cli(dev)) {
        vk_sem_retire_completed(dev, s);
        uint64_t mfn = __atomic_load_n(&s->max_pend_fn, __ATOMIC_ACQUIRE);
        if (mfn > bs_vk_fe_dev_last_forge_seq(dev) && vk_sem_poll_should_flush(dev, s, mfn)) {
            (void)bs_vk_fe_sync_commit_submit(dev, 0u, mfn, NULL);
            vk_sem_retire_completed(dev, s);
        }
    }
    if (pValue) *pValue = (s && (uintptr_t)s >= BS_VK_MIN_PTR_HANDLE) ? __atomic_load_n(&s->counter, __ATOMIC_ACQUIRE) : 0ull;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkSignalSemaphore(VkDevice device, const VkSemaphoreSignalInfo *pSignalInfo) {
    if (!pSignalInfo) return VK_SUCCESS;
    vk_sem_obj_t *s = (vk_sem_obj_t *)(uintptr_t)pSignalInfo->semaphore;
    if (s && (uintptr_t)s >= BS_VK_MIN_PTR_HANDLE) {
        VkDevice dev = device ? device : s->dev;
        if (dev) vk_sync_sem_lock(dev);
        uint64_t cur = __atomic_load_n(&s->counter, __ATOMIC_ACQUIRE);
        if (pSignalInfo->value > cur) {
            __atomic_store_n(&s->counter, pSignalInfo->value, __ATOMIC_RELEASE);
        }
        if (pSignalInfo->value > s->queued_val) {
            __atomic_store_n(&s->queued_val, pSignalInfo->value, __ATOMIC_RELEASE);
        }
        uint32_t keep = 0u;
        uint64_t rem_max = 0ull;
        for (uint32_t i = 0u; i < s->pend_cnt; i++) {
            if (s->pend[i].value > pSignalInfo->value) {
                if (s->pend[i].target_frame_n > rem_max) rem_max = s->pend[i].target_frame_n;
                if (keep != i) s->pend[keep] = s->pend[i];
                keep++;
            }
        }
        s->pend_cnt = keep;
        if (rem_max == 0ull) {
            s->poll_mfn      = 0ull;
            s->poll_first_ns = 0ull;
        }
        __atomic_store_n(&s->max_pend_fn, rem_max, __ATOMIC_RELEASE);
        if (dev) {
            vk_sync_sem_unlock(dev);
            vk_sync_pump_pending_submits(dev);
            vk_sync_sem_broadcast(dev);
        }
    }
    return VK_SUCCESS;
}

typedef struct vk_sem_wait_scan {
    uint32_t ready;
    uint64_t gpu_need_fn;
    int      all_have_gpu_need;
    int      any_retired;
} vk_sem_wait_scan_t;

static void vk_sem_scan_wait_locked(const VkSemaphoreWaitInfo *pWaitInfo, bs_vk_client_t *cli,
                                    uint64_t dw, int any_wait, vk_sem_wait_scan_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    out->all_have_gpu_need = 1;
    for (uint32_t i = 0u; i < pWaitInfo->semaphoreCount; i++) {
        vk_sem_obj_t *s = (vk_sem_obj_t *)(uintptr_t)pWaitInfo->pSemaphores[i];
        uint64_t want   = pWaitInfo->pValues ? pWaitInfo->pValues[i] : 0ull;
        if (s && (uintptr_t)s >= BS_VK_MIN_PTR_HANDLE && s->is_timeline && cli) {
            if (vk_sem_retire_locked(s, dw)) out->any_retired = 1;
        }
        uint64_t cur = (s && (uintptr_t)s >= BS_VK_MIN_PTR_HANDLE) ? __atomic_load_n(&s->counter, __ATOMIC_ACQUIRE) : want;
        if (cur >= want) { out->ready++; continue; }
        uint64_t best_fn = 0ull;
        if (s && (uintptr_t)s >= BS_VK_MIN_PTR_HANDLE) {
            for (uint32_t p = 0u; p < s->pend_cnt; p++) {
                if (s->pend[p].value >= want &&
                    (best_fn == 0ull || s->pend[p].target_frame_n < best_fn)) {
                    best_fn = s->pend[p].target_frame_n;
                }
            }
        }
        if (best_fn > 0ull) {
            if (any_wait) {
                if (out->gpu_need_fn == 0ull || best_fn < out->gpu_need_fn) out->gpu_need_fn = best_fn;
            } else if (best_fn > out->gpu_need_fn) {
                out->gpu_need_fn = best_fn;
            }
        } else {
            out->all_have_gpu_need = 0;
        }
    }
}

static void vk_sem_unlock_and_maybe_broadcast(VkDevice dev, int any_retired) {
    if (!dev) return;
    vk_sync_sem_unlock(dev);
    if (any_retired) vk_sync_sem_broadcast(dev);
}

static uint32_t vk_ns_to_ms_u32(uint64_t ns) {
    uint64_t ms = ns / 1000000ull;
    return (ms >= 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)ms;
}

static uint64_t vk_sync_pend_gpu_wait_fn_locked(const vk_sync_dev_state_t *st, uint64_t dw) {
    if (!st || st->pend_sub_cnt == 0u) return 0ull;
    uint64_t best = 0ull;
    for (uint32_t i = 0u; i < st->pend_sub_cnt; i++) {
        const vk_pend_submit_t *ps = &st->pend_subs[i];
        for (uint32_t w = 0u; w < ps->wait_cnt; w++) {
            const vk_sem_obj_t *so = ps->waits[w].sem;
            if (!so || !so->is_timeline) continue;
            if (__atomic_load_n(&so->queued_val, __ATOMIC_ACQUIRE) >= ps->waits[w].val) continue;
            for (uint32_t p = 0u; p < so->pend_cnt; p++) {
                uint64_t fn = so->pend[p].target_frame_n;
                if (so->pend[p].value >= ps->waits[w].val && fn > dw && (best == 0ull || fn < best)) {
                    best = fn;
                }
            }
        }
    }
    return best;
}

static const uint64_t kVkWaitRetryMinNs = 1000000000ull;  /* 1.0s: never extend short CTS/app waits */
static const uint64_t kVkWaitHardCapNs  = 10000000000ull; /* 10.0s: hard ceiling — never freeze >10s */

static void vk_wait_gpu_frame_with_retry(VkDevice dev, uint32_t op_id, uint64_t target_fn,
                                         uint64_t orig_to, uint64_t t_start_ns,
                                         uint64_t *io_eff_to, int *io_retried) {
    uint32_t wflags = 0u;
    int rc = bs_vk_fe_wait_frame_timeout_ex(dev, target_fn, *io_eff_to, t_start_ns, &wflags);
    if (rc == BS_VK_CLI_OK || *io_retried ||
        orig_to < kVkWaitRetryMinNs || orig_to >= kVkWaitHardCapNs || orig_to == UINT64_MAX) {
        return;
    }
    uint64_t cap_ns = orig_to * 2ull;
    if (cap_ns > kVkWaitHardCapNs) cap_ns = kVkWaitHardCapNs;
    uint64_t now_ns = bs_vk_os_time_ns();
    uint64_t el_ns  = (now_ns >= t_start_ns) ? (now_ns - t_start_ns) : 0ull;
    if (el_ns >= cap_ns) return;
    *io_retried = 1;
    *io_eff_to  = cap_ns;
    uint32_t rem_ms = (uint32_t)(((cap_ns - el_ns) + 999999ull) / 1000000ull);
    bs_vk_fe_nibbler_emit_dev(dev, VK_FE_NIB_WAIT_RETRY, op_id, (uint32_t)target_fn, wflags, rem_ms);
    (void)bs_vk_fe_wait_frame_timeout_ex(dev, target_fn, *io_eff_to, t_start_ns, NULL);
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphores(VkDevice device, const VkSemaphoreWaitInfo *pWaitInfo, uint64_t timeout) {
    VkDevice dev = device;
    if (!pWaitInfo || pWaitInfo->semaphoreCount == 0u) return VK_SUCCESS;
    if (!dev) {
        vk_sem_obj_t *s0 = (vk_sem_obj_t *)(uintptr_t)pWaitInfo->pSemaphores[0];
        if (s0 && (uintptr_t)s0 >= BS_VK_MIN_PTR_HANDLE) dev = s0->dev;
    }
    int any_wait = (pWaitInfo->flags & VK_SEMAPHORE_WAIT_ANY_BIT) != 0;
    uint64_t t_start_ns = (timeout > 0ull && timeout != UINT64_MAX) ? bs_vk_os_time_ns() : 0ull;
    uint64_t eff_to = timeout;
    int retried = 0;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);

    for (;;) {
        if (dev) vk_sync_pump_pending_submits(dev);
        uint64_t dw = cli ? bs_vk_client_done_frame(cli) : 0ull;
        vk_sem_wait_scan_t scan;
        if (dev) vk_sync_sem_lock(dev);
        vk_sem_scan_wait_locked(pWaitInfo, cli, dw, any_wait, &scan);

        if ((any_wait && scan.ready > 0u) || (!any_wait && scan.ready == pWaitInfo->semaphoreCount)) {
            vk_sem_unlock_and_maybe_broadcast(dev, scan.any_retired);
            return VK_SUCCESS;
        }
        uint32_t wait_ms = BS_VK_OS_WAIT_INFINITE;
        if (!bs_vk_fe_remaining_wait_ms(eff_to, t_start_ns, &wait_ms)) {
            vk_sem_unlock_and_maybe_broadcast(dev, scan.any_retired);
            if (eff_to > 0ull && dev) {
                bs_vk_fe_nibbler_emit_dev(dev, VK_FE_NIB_WAIT_TIMEOUT, VK_FE_OP_WAIT_SEMAPHORES,
                                          pWaitInfo->semaphoreCount, scan.ready, vk_ns_to_ms_u32(eff_to));
            }
            return VK_TIMEOUT;
        }
        uint64_t wait_gpu_fn = (cli && scan.gpu_need_fn > 0ull && (any_wait || scan.all_have_gpu_need))
                                   ? scan.gpu_need_fn : 0ull;
        if (cli && dev && wait_gpu_fn == 0ull) {
            wait_gpu_fn = vk_sync_pend_gpu_wait_fn_locked(vk_sync_state(dev), dw);
        }
        if (wait_gpu_fn > 0ull) {
            vk_sem_unlock_and_maybe_broadcast(dev, scan.any_retired);
            if (wait_gpu_fn > bs_vk_fe_dev_last_forge_seq(dev)) {
                (void)bs_vk_fe_sync_commit_submit(dev, 0u, wait_gpu_fn, NULL);
            }
            vk_wait_gpu_frame_with_retry(dev, VK_FE_OP_WAIT_SEMAPHORES, wait_gpu_fn,
                                         timeout, t_start_ns, &eff_to, &retried);
            continue;
        }
        if (!dev) return VK_TIMEOUT;
        if (scan.any_retired) vk_sync_sem_broadcast(dev);
        vk_sync_sem_timedwait_ms(dev, wait_ms);
        vk_sync_sem_unlock(dev);
    }
}

static void vk_send_fence_ctrl(VkDevice dev, uint32_t op, uint32_t fid, uint64_t tfn) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    if (!cli || fid == 0u) return;
    vk_fence_ctrl_pkt_t fp;
    bs_mem_zero(NULL, &fp, sizeof(fp));
    fp.op             = op;
    fp.fence_id       = fid;
    fp.target_frame_n = tfn;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_FENCE_CTRL, &fp, (uint32_t)sizeof(fp));
}

static int vk_ask_fence_status(VkDevice dev, vk_fence_obj_t *fo, uint64_t *out_tfn) {
    if (out_tfn) *out_tfn = 0ull;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    if (!cli || !bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)fo, VK_FENCE_MAGIC) || fo->fence_id == 0u) return 1;
    uint64_t dw = bs_vk_client_done_frame(cli);
    vk_ans_sync_pkt_t ans;
    if (bs_vk_fe_ask_query(dev, VK_ASK_FENCE_STATUS, fo->fence_id, 0u, dw, NULL, &ans, (uint32_t)sizeof(ans))) {
        bs_vk_fe_dev_note_forge_seq(dev, ans.committed_fn);
        if (ans.status == 0u) return 1;
        if (out_tfn) *out_tfn = ans.wait_fn;
    }
    return 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice d, const VkFenceCreateInfo *c,
                                             const VkAllocationCallbacks *a, VkFence *f) {
    (void)a;
    if (!bs_vk_fe_dev_cli(d) || !f) return VK_ERROR_INITIALIZATION_FAILED;
    vk_ans_cache_pkt_t ans;
    if (!bs_vk_fe_ask_cache_ok(d, VK_ASK_FENCE_CREATE, c ? (uint32_t)c->flags : 0u, 0u, 0ull, NULL, &ans) ||
        ans.entry_count == 0u) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    vk_fence_obj_t *fo = (vk_fence_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_fence_obj_t));
    if (!fo) {
        vk_send_fence_ctrl(d, VK_FENCE_CTRL_DESTROY, ans.entry_count, 0ull);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    fo->magic    = VK_FENCE_MAGIC;
    fo->fence_id = ans.entry_count;
    *f = (VkFence)(uintptr_t)fo;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice d, VkFence f, const VkAllocationCallbacks *a) {
    (void)a;
    vk_fence_obj_t *fo = (vk_fence_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)f, VK_FENCE_MAGIC);
    if (!fo) return;
    if (d && fo->fence_id != 0u) {
        vk_send_fence_ctrl(d, VK_FENCE_CTRL_DESTROY, fo->fence_id, 0ull);
    }
    fo->magic = 0u;
    bs_mem_host_free(NULL, fo);
}

typedef struct vk_fence_scan {
    uint32_t sig_cnt;
    int      any_gpu_wait;
    int      any_pending_sub;
    int      any_never_sub;
    uint64_t wait_t;
} vk_fence_scan_t;

static void vk_scan_fences(VkDevice d, uint32_t c, const VkFence *f, VkBool32 all, vk_fence_scan_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    for (uint32_t i = 0u; i < c && f; i++) {
        vk_fence_obj_t *fo = (vk_fence_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)f[i], VK_FENCE_MAGIC);
        if (fo && __atomic_load_n(&fo->pending_submits, __ATOMIC_ACQUIRE) > 0u) {
            out->any_pending_sub = 1;
            continue;
        }
        uint64_t tfn = 0ull;
        if (vk_ask_fence_status(d, fo, &tfn)) {
            out->sig_cnt++;
        } else if (tfn > 0ull) {
            out->any_gpu_wait = 1;
            if (all) {
                if (tfn > out->wait_t) out->wait_t = tfn;
            } else if (out->wait_t == 0ull || tfn < out->wait_t) {
                out->wait_t = tfn;
            }
        } else {
            out->any_never_sub = 1;
        }
    }
}

static int vk_fences_any_still_pending(uint32_t c, const VkFence *f) {
    for (uint32_t i = 0u; i < c && f; i++) {
        vk_fence_obj_t *fo = (vk_fence_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)f[i], VK_FENCE_MAGIC);
        if (fo && __atomic_load_n(&fo->pending_submits, __ATOMIC_ACQUIRE) > 0u) return 1;
    }
    return 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice d, uint32_t c, const VkFence *f,
                                               VkBool32 all, uint64_t to) {
    if (!d || c == 0u) return VK_SUCCESS;
    uint64_t t_start_ns = (to > 0ull && to != UINT64_MAX) ? bs_vk_os_time_ns() : 0ull;
    uint64_t eff_to = to;
    int retried = 0;
    for (;;) {
        vk_sync_pump_pending_submits(d);
        vk_fence_scan_t sc;
        uint64_t tf0_ns = bs_vk_fe_dev_prof_begin(d);
        vk_scan_fences(d, c, f, all, &sc);
        bs_vk_fe_dev_prof_end(d, BS_VK_FE_PROF_FENCE_ASK, tf0_ns);
        if (all ? (sc.sig_cnt == c) : (sc.sig_cnt > 0u)) {
            bs_vk_fe_retire_completed(d);
            return VK_SUCCESS;
        }
        uint32_t wait_ms = BS_VK_OS_WAIT_INFINITE;
        if (to == 0ull || (!sc.any_gpu_wait && !sc.any_pending_sub) ||
            (all && sc.any_never_sub) ||
            !bs_vk_fe_remaining_wait_ms(eff_to, t_start_ns, &wait_ms)) {
            if (eff_to > 0ull) {
                bs_vk_fe_nibbler_emit_dev(d, VK_FE_NIB_WAIT_TIMEOUT, VK_FE_OP_WAIT_FENCES,
                                          c, sc.sig_cnt, vk_ns_to_ms_u32(eff_to));
            }
            return VK_TIMEOUT;
        }
        if (sc.any_pending_sub && (all || !sc.any_gpu_wait)) {
            bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
            uint64_t dw = cli ? bs_vk_client_done_frame(cli) : 0ull;
            vk_sync_sem_lock(d);
            uint64_t dep_fn = vk_sync_pend_gpu_wait_fn_locked(vk_sync_state(d), dw);
            if (dep_fn == 0ull && vk_fences_any_still_pending(c, f)) vk_sync_sem_timedwait_ms(d, wait_ms);
            vk_sync_sem_unlock(d);
            if (dep_fn > 0ull) {
                vk_wait_gpu_frame_with_retry(d, VK_FE_OP_WAIT_FENCES, dep_fn, to, t_start_ns, &eff_to, &retried);
            }
            continue;
        }
        if (sc.wait_t > 0ull) {
            uint64_t tg0_ns = bs_vk_fe_dev_prof_begin(d);
            vk_wait_gpu_frame_with_retry(d, VK_FE_OP_WAIT_FENCES, sc.wait_t,
                                         to, t_start_ns, &eff_to, &retried);
            bs_vk_fe_dev_prof_end(d, BS_VK_FE_PROF_FENCE_GPU, tg0_ns);
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetFences(VkDevice d, uint32_t c, const VkFence *f) {
    for (uint32_t i = 0u; i < c && f; i++) {
        vk_fence_obj_t *fo = (vk_fence_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)f[i], VK_FENCE_MAGIC);
        if (fo && fo->fence_id != 0u) {
            vk_send_fence_ctrl(d, VK_FENCE_CTRL_RESET, fo->fence_id, 0ull);
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice d, VkFence f) {
    vk_fence_obj_t *fo = (vk_fence_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)f, VK_FENCE_MAGIC);
    if (!fo) return VK_SUCCESS;
    if (d) vk_sync_pump_pending_submits(d);
    if (__atomic_load_n(&fo->pending_submits, __ATOMIC_ACQUIRE) > 0u) return VK_NOT_READY;
    return vk_ask_fence_status(d, fo, NULL) ? VK_SUCCESS : VK_NOT_READY;
}
