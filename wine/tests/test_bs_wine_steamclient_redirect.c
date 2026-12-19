/*
 * test_bs_wine_steamclient_redirect.c
 *
 * Automated Wine E2E TDD test for Wine 11.23 ntdll steamclient -> lsteamclient
 * export trampoline redirect (NotProton Steam bridge compatibility).
 *
 * Built three ways from this single source:
 *   -DBUILD_MOCK_STEAMCLIENT -> steamclient64.dll (fake Valve native DLL; DllMain fails!)
 *   -DBUILD_MOCK_LSTEAMCLIENT -> lsteamclient.dll (fake NotProton bridge DLL)
 *   (default)                -> test_bs_wine_steamclient_redirect.exe
 */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>

#if defined(BUILD_MOCK_STEAMCLIENT)

__declspec(dllexport) uint32_t __cdecl CreateInterface(const char *name, int *rc) {
    (void)name;
    if (rc) *rc = -1;
    return 0xBAD00001u;
}

__declspec(dllexport) uint32_t __cdecl Steam_CreateSteamPipe(void) {
    return 0xBAD00002u;
}

__declspec(dllexport) uint32_t __cdecl UnmatchedValveExport(void) {
    return 0x11112222u;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)hinst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        /* Real native steamclient64.dll would crash or fail init in Wine;
         * ntdll's redirect must bypass this DllMain via LDR_DONT_RESOLVE_REFS. */
        return FALSE;
    }
    return TRUE;
}

#elif defined(BUILD_MOCK_LSTEAMCLIENT)

__declspec(dllexport) uint32_t __cdecl CreateInterface(const char *name, int *rc) {
    (void)name;
    if (rc) *rc = 42;
    return 0x600DF00Du;
}

__declspec(dllexport) uint32_t __cdecl Steam_CreateSteamPipe(void) {
    return 0xCAFEBABEu;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)hinst; (void)reason; (void)reserved;
    return TRUE;
}

#else

#ifdef _WIN64
#define STEAMCLIENT_DLL_NAME "steamclient64.dll"
#else
#define STEAMCLIENT_DLL_NAME "steamclient.dll"
#endif

typedef uint32_t (__cdecl *fn_create_iface_t)(const char *, int *);
typedef uint32_t (__cdecl *fn_create_pipe_t)(void);

int main(void) {
    int fails = 0;

    /* Load steamclient64.dll / steamclient.dll directly (lsteamclient.dll sits alongside it). */
    HMODULE h_steam = LoadLibraryA(STEAMCLIENT_DLL_NAME);
    if (!h_steam) {
        printf("[FAIL] LoadLibraryA(%s) failed (err=%lu) - DllMain not bypassed or missing redirect\n",
               STEAMCLIENT_DLL_NAME, (unsigned long)GetLastError());
        return 1;
    }

    fn_create_iface_t p_create = (fn_create_iface_t)(void *)(uintptr_t)GetProcAddress(h_steam, "CreateInterface");
    fn_create_pipe_t  p_pipe   = (fn_create_pipe_t)(void *)(uintptr_t)GetProcAddress(h_steam, "Steam_CreateSteamPipe");
    if (!p_create || !p_pipe) {
        printf("[FAIL] GetProcAddress missing exports: p_create=%p p_pipe=%p\n",
               (void *)p_create, (void *)p_pipe);
        return 1;
    }

    int rc = 0;
    uint32_t v1 = p_create("SteamClient020", &rc);
    if (v1 != 0x600DF00Du || rc != 42) {
        printf("[FAIL] CreateInterface returned 0x%08x (rc=%d), expected 0x600DF00D (rc=42)\n", v1, rc);
        fails++;
    } else {
        printf("[PASS] %s!CreateInterface redirected to lsteamclient.dll (0x%08x rc=%d)\n",
               STEAMCLIENT_DLL_NAME, v1, rc);
    }

    uint32_t v2 = p_pipe();
    if (v2 != 0xCAFEBABEu) {
        printf("[FAIL] Steam_CreateSteamPipe returned 0x%08x, expected 0xCAFEBABE\n", v2);
        fails++;
    } else {
        printf("[PASS] %s!Steam_CreateSteamPipe redirected to lsteamclient.dll (0x%08x)\n",
               STEAMCLIENT_DLL_NAME, v2);
    }

    if (fails == 0) {
        printf("PASS: %s -> lsteamclient.dll ntdll redirect verified\n", STEAMCLIENT_DLL_NAME);
        return 0;
    }
    return 1;
}

#endif
