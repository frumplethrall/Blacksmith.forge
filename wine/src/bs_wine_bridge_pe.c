/*
 * Blacksmith/wine/src/bs_wine_bridge_pe.c
 * Thin ARM64EC / x86_64 Wine PE bridge DLL (bs_forge_ingress.dll).
 *
 * Binds to native macOS ARM64 aarch64-unix/bs_forge_ingress.so via Wine's
 * unix call dispatcher and exports bs_ingress_pe_start / bs_ingress_pe_dispatch / bs_ingress_pe_stop.
 *
 * On ARM64EC, uses __wine_unix_call_dispatcher_arm64ec (direct native ARM64
 * branch bypassing arm64x_check_icall) + MemoryWineLoadUnixLibByName (1002).
 * On x86_64, uses __wine_unix_call_dispatcher + MemoryWineUnixFuncs (1000)
 * with MemoryWineLoadUnixLibByName (1002) fallback.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "bs_wine_abi.h"
#include "bs_bellows_mem_ops.h"

typedef LONG NTSTATUS;
typedef uint64_t unixlib_handle_t;
typedef struct bs_unicode_string {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR  Buffer;
} bs_unicode_string_t;

typedef NTSTATUS (NTAPI *pfn_NtQueryVirtualMemory_t)(
    HANDLE process, PVOID addr, UINT info_class, PVOID buf, SIZE_T len, SIZE_T *res_len);
typedef NTSTATUS (WINAPI *pfn_wine_unix_call_dispatcher_t)(
    unixlib_handle_t handle, unsigned int code, void *args);

extern IMAGE_DOS_HEADER __ImageBase;

static unixlib_handle_t g_unix_handle = 0;

static unixlib_handle_t bs_bridge_query_unixlib(pfn_NtQueryVirtualMemory_t pNtQVM,
                                                WCHAR *buf, USHORT byte_len) {
    bs_unicode_string_t ustr;
    ustr.Length        = byte_len;
    ustr.MaximumLength = (USHORT)(byte_len + sizeof(WCHAR));
    ustr.Buffer        = buf;

    uint64_t res[2] = { 0ull, 0ull };
    /* MemoryWineLoadUnixLibByName = 1002 */
    NTSTATUS st = pNtQVM(GetCurrentProcess(), &ustr, 1002u, res, sizeof(res), NULL);
    return (st == 0) ? res[1] : 0ull;
}

static unixlib_handle_t bs_bridge_load_unixlib_by_name(pfn_NtQueryVirtualMemory_t pNtQVM) {
    WCHAR env_buf[512];
    DWORD n = GetEnvironmentVariableW(L"BS_UNIXLIB_PATH", env_buf, 512u);
    if (n > 0u && n < 496u && env_buf[0] == L'/') {
        static const WCHAR kUnixPfx[] = L"\\??\\unix";
        const USHORT pfx_n = (USHORT)((sizeof(kUnixPfx) / sizeof(WCHAR)) - 1u);
        WCHAR full_buf[512];
        (void)bs_mem_copy(NULL, full_buf, sizeof(full_buf), kUnixPfx, pfx_n * sizeof(WCHAR));
        (void)bs_mem_copy(NULL, full_buf + pfx_n,
                          sizeof(full_buf) - (size_t)pfx_n * sizeof(WCHAR),
                          env_buf, ((size_t)n + 1u) * sizeof(WCHAR));
        unixlib_handle_t h = bs_bridge_query_unixlib(
            pNtQVM, full_buf, (USHORT)((pfx_n + n) * sizeof(WCHAR)));
        if (h != 0ull) return h;
    }
    WCHAR lib_name[] = L"bs_forge_ingress";
    return bs_bridge_query_unixlib(pNtQVM, lib_name, (USHORT)(sizeof(lib_name) - sizeof(WCHAR)));
}

#if defined(__arm64ec__) || defined(_M_ARM64EC)
__attribute__((used)) void *g_bs_unix_disp_arm64ec = NULL;

static NTSTATUS __attribute__((naked, noinline))
bs_unix_call_invoke(__attribute__((unused)) unixlib_handle_t handle,
                    __attribute__((unused)) unsigned int code,
                    __attribute__((unused)) void *args) {
    __asm__ __volatile__(
        "adrp x16, g_bs_unix_disp_arm64ec\n\t"
        "ldr  x16, [x16, :lo12:g_bs_unix_disp_arm64ec]\n\t"
        "br   x16\n\t"
    );
}

static int bs_bridge_bind_unixlib(void) {
    HMODULE hnt = GetModuleHandleA("ntdll.dll");
    if (!hnt) return 0;
    pfn_NtQueryVirtualMemory_t pNtQVM =
        (pfn_NtQueryVirtualMemory_t)(void *)GetProcAddress(hnt, "NtQueryVirtualMemory");
    void **pDisp = (void **)GetProcAddress(hnt, "__wine_unix_call_dispatcher_arm64ec");
    if (!pNtQVM || !pDisp || !*pDisp) return 0;
    g_bs_unix_disp_arm64ec = *pDisp;

    g_unix_handle = bs_bridge_load_unixlib_by_name(pNtQVM);
    return (g_unix_handle != 0ull) ? 1 : 0;
}

static int bs_bridge_is_ready(void) {
    return (g_bs_unix_disp_arm64ec != NULL && g_unix_handle != 0ull);
}
#else
static pfn_wine_unix_call_dispatcher_t g_disp = NULL;

static NTSTATUS bs_unix_call_invoke(unixlib_handle_t handle, unsigned int code, void *args) {
    return g_disp(handle, code, args);
}

static int bs_bridge_bind_unixlib(void) {
    HMODULE hnt = GetModuleHandleA("ntdll.dll");
    if (!hnt) return 0;
    pfn_NtQueryVirtualMemory_t pNtQVM =
        (pfn_NtQueryVirtualMemory_t)(void *)GetProcAddress(hnt, "NtQueryVirtualMemory");
    pfn_wine_unix_call_dispatcher_t *pDispPtr =
        (pfn_wine_unix_call_dispatcher_t *)(void *)GetProcAddress(hnt, "__wine_unix_call_dispatcher");
    if (!pNtQVM || !pDispPtr || !*pDispPtr) return 0;
    g_disp = *pDispPtr;

    /* Try MemoryWineUnixFuncs = 1000 first */
    NTSTATUS st = pNtQVM((HANDLE)(intptr_t)-1, &__ImageBase, 1000u,
                         &g_unix_handle, sizeof(g_unix_handle), NULL);
    if (st == 0 && g_unix_handle != 0ull) return 1;

    /* Fallback: MemoryWineLoadUnixLibByName = 1002 */
    g_unix_handle = bs_bridge_load_unixlib_by_name(pNtQVM);
    return (g_unix_handle != 0ull) ? 1 : 0;
}

static int bs_bridge_is_ready(void) {
    return (g_disp != NULL && g_unix_handle != 0ull);
}
#endif

static void bs_bridge_stop_unixlib(void) {
    if (bs_bridge_is_ready()) {
        (void)bs_unix_call_invoke(g_unix_handle, BS_WINE_UNIX_STOP, NULL);
    }
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        return bs_bridge_bind_unixlib() ? TRUE : FALSE;
    }
    if (reason == DLL_PROCESS_DETACH && reserved != NULL) {
        bs_bridge_stop_unixlib();
    }
    return TRUE;
}

__declspec(dllexport) int bs_ingress_pe_start(const bs_ingress_pe_start_args_t *args) {
    if (!bs_bridge_is_ready()) return -1;
    bs_ingress_pe_start_args_t copy;
    if (args) (void)bs_mem_copy(NULL, &copy, sizeof(copy), args, sizeof(*args));
    else (void)bs_mem_zero(NULL, &copy, sizeof(copy));
    return (bs_unix_call_invoke(g_unix_handle, BS_WINE_UNIX_START, &copy) == 0) ? 0 : -1;
}

__declspec(dllexport) int bs_ingress_pe_dispatch(uint32_t op, void *args) {
    if (!bs_bridge_is_ready()) return -1;
    bs_wine_dispatch_args_t da;
    da.op         = op;
    da.out_status = -1;
    da.args_ptr   = (uint64_t)(uintptr_t)args;
    if (bs_unix_call_invoke(g_unix_handle, BS_WINE_UNIX_DISPATCH, &da) != 0) return -1;
    return (int)da.out_status;
}

__declspec(dllexport) void bs_ingress_pe_stop(void) {
    bs_bridge_stop_unixlib();
}
