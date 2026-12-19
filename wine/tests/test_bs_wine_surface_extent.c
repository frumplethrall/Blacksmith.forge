/*
 * Blacksmith/wine/tests/test_bs_wine_surface_extent.c
 * TDD test (Shot 63): verifies VK_KHR_win32_surface contract that
 * vkGetPhysicalDeviceSurfaceCapabilitiesKHR and
 * vkGetPhysicalDeviceSurfaceCapabilities2KHR report the Win32 HWND client
 * rect (including dynamic resizes) rather than hard-reporting the physical
 * display size, while preserving headless fallback when no HWND is bound.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

static int g_fails = 0;

static void check_u32(const char *label, uint32_t got, uint32_t exp) {
    if (got != exp) {
        fprintf(stderr, "[FAIL] %s: got=%u expected=%u\n", label, got, exp);
        g_fails++;
    } else {
        printf("[PASS] %s: %u\n", label, got);
    }
}

static void check_cond(const char *label, int cond) {
    if (!cond) {
        fprintf(stderr, "[FAIL] %s\n", label);
        g_fails++;
    } else {
        printf("[PASS] %s\n", label);
    }
}

static LRESULT CALLBACK test_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int main(void) {
    HMODULE vk = LoadLibraryA("vulkan-1.dll");
    if (!vk) {
        fprintf(stderr, "[FAIL] LoadLibraryA(vulkan-1.dll) failed\n");
        return 1;
    }
    PFN_vkCreateInstance pCreateInstance =
        (PFN_vkCreateInstance)(void *)GetProcAddress(vk, "vkCreateInstance");
    PFN_vkDestroyInstance pDestroyInstance =
        (PFN_vkDestroyInstance)(void *)GetProcAddress(vk, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices pEnumPhys =
        (PFN_vkEnumeratePhysicalDevices)(void *)GetProcAddress(vk, "vkEnumeratePhysicalDevices");
    PFN_vkGetInstanceProcAddr pGipa =
        (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vk, "vkGetInstanceProcAddr");
    PFN_vkCreateWin32SurfaceKHR pCreateWin32Surface =
        (PFN_vkCreateWin32SurfaceKHR)(void *)GetProcAddress(vk, "vkCreateWin32SurfaceKHR");
    PFN_vkDestroySurfaceKHR pDestroySurface =
        (PFN_vkDestroySurfaceKHR)(void *)GetProcAddress(vk, "vkDestroySurfaceKHR");
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR pGetCaps =
        (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(void *)GetProcAddress(
            vk, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    if (!pCreateInstance || !pDestroyInstance || !pEnumPhys || !pGipa ||
        !pCreateWin32Surface || !pDestroySurface || !pGetCaps) {
        fprintf(stderr, "[FAIL] missing required Vulkan entry points\n");
        return 1;
    }

    const char *exts[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
        VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
    };
    VkApplicationInfo app;
    bs_mem_zero(NULL, &app, sizeof(app));
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 3u;
    ici.ppEnabledExtensionNames = exts;

    VkInstance inst = VK_NULL_HANDLE;
    if (pCreateInstance(&ici, NULL, &inst) != VK_SUCCESS || !inst) {
        fprintf(stderr, "[FAIL] vkCreateInstance failed\n");
        return 1;
    }

    uint32_t pcnt = 1u;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    if (pEnumPhys(inst, &pcnt, &phys) != VK_SUCCESS || pcnt < 1u || !phys) {
        fprintf(stderr, "[FAIL] vkEnumeratePhysicalDevices failed\n");
        pDestroyInstance(inst, NULL);
        return 1;
    }

    PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR pGetCaps2 =
        (PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR)(void *)pGipa(
            inst, "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
    check_cond("vkGetPhysicalDeviceSurfaceCapabilities2KHR resolved", pGetCaps2 != NULL);

    /* Case 1: No HWND bound yet (headless/fallback path must still return >0 extent). */
    VkSurfaceCapabilitiesKHR caps_no_hwnd;
    bs_mem_zero(NULL, &caps_no_hwnd, sizeof(caps_no_hwnd));
    check_u32("headless GetCaps rc", (uint32_t)pGetCaps(phys, VK_NULL_HANDLE, &caps_no_hwnd),
              (uint32_t)VK_SUCCESS);
    check_cond("headless currentExtent > 0",
               caps_no_hwnd.currentExtent.width > 0u && caps_no_hwnd.currentExtent.height > 0u);

    /* Case 2: Bind a 1280x720 Win32 HWND surface and assert exact client-rect extent. */
    WNDCLASSA wc;
    bs_mem_zero(NULL, &wc, sizeof(wc));
    wc.lpfnWndProc = test_wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "BsSurfaceExtentTestWnd";
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowExA(0, wc.lpszClassName, "ExtentTest", WS_POPUP,
                                0, 0, 1280, 720, NULL, NULL, wc.hInstance, NULL);
    check_cond("CreateWindowExA 1280x720", hwnd != NULL);
    RECT rc;
    bs_mem_zero(NULL, &rc, sizeof(rc));
    GetClientRect(hwnd, &rc);
    check_u32("HWND client width 1280", (uint32_t)(rc.right - rc.left), 1280u);
    check_u32("HWND client height 720", (uint32_t)(rc.bottom - rc.top), 720u);

    VkWin32SurfaceCreateInfoKHR sci;
    bs_mem_zero(NULL, &sci, sizeof(sci));
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hinstance = wc.hInstance;
    sci.hwnd = hwnd;

    VkSurfaceKHR surf = VK_NULL_HANDLE;
    check_u32("vkCreateWin32SurfaceKHR",
              (uint32_t)pCreateWin32Surface(inst, &sci, NULL, &surf), (uint32_t)VK_SUCCESS);

    VkSurfaceCapabilitiesKHR caps;
    bs_mem_zero(NULL, &caps, sizeof(caps));
    check_u32("GetCaps(1280x720) rc", (uint32_t)pGetCaps(phys, surf, &caps), (uint32_t)VK_SUCCESS);
    check_u32("GetCaps currentExtent.width", caps.currentExtent.width, 1280u);
    check_u32("GetCaps currentExtent.height", caps.currentExtent.height, 720u);
    check_u32("GetCaps maxImageExtent.width", caps.maxImageExtent.width, 1280u);
    check_u32("GetCaps maxImageExtent.height", caps.maxImageExtent.height, 720u);
    check_cond("GetCaps min <= cur <= max",
               caps.minImageExtent.width <= caps.currentExtent.width &&
               caps.currentExtent.width <= caps.maxImageExtent.width &&
               caps.minImageExtent.height <= caps.currentExtent.height &&
               caps.currentExtent.height <= caps.maxImageExtent.height);

    if (pGetCaps2) {
        VkPhysicalDeviceSurfaceInfo2KHR info2;
        bs_mem_zero(NULL, &info2, sizeof(info2));
        info2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR;
        info2.surface = surf;
        VkSurfaceCapabilities2KHR caps2;
        bs_mem_zero(NULL, &caps2, sizeof(caps2));
        caps2.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR;
        check_u32("GetCaps2(1280x720) rc",
                  (uint32_t)pGetCaps2(phys, &info2, &caps2), (uint32_t)VK_SUCCESS);
        check_u32("GetCaps2 currentExtent.width", caps2.surfaceCapabilities.currentExtent.width, 1280u);
        check_u32("GetCaps2 currentExtent.height", caps2.surfaceCapabilities.currentExtent.height, 720u);
    }

    /* Case 3: Resize HWND to 1024x576 and verify dynamic update. */
    SetWindowPos(hwnd, NULL, 0, 0, 1024, 576, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    bs_mem_zero(NULL, &rc, sizeof(rc));
    GetClientRect(hwnd, &rc);
    check_u32("resized HWND client width 1024", (uint32_t)(rc.right - rc.left), 1024u);
    check_u32("resized HWND client height 576", (uint32_t)(rc.bottom - rc.top), 576u);

    bs_mem_zero(NULL, &caps, sizeof(caps));
    check_u32("GetCaps(1024x576) rc", (uint32_t)pGetCaps(phys, surf, &caps), (uint32_t)VK_SUCCESS);
    check_u32("resized currentExtent.width", caps.currentExtent.width, 1024u);
    check_u32("resized currentExtent.height", caps.currentExtent.height, 576u);

    pDestroySurface(inst, surf, NULL);
    DestroyWindow(hwnd);
    pDestroyInstance(inst, NULL);

    printf("BS_WINE_SURFACE_EXTENT_SUMMARY: fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
