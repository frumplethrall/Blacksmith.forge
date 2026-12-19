/*
 * test_bs_wine_lsteamclient32.c
 *
 * 32-bit WoW64 (i386) Wine E2E regression test for guest_window-aware
 * aarch64-unix/lsteamclient.so under BlacksmithWINE's 0x8000000000 guest window.
 *
 * Exercises both directions of ptr32<T> translation against native macOS
 * Steam.AppBundle steamclient.dylib:
 *   - Guest32 -> Host64: steamclient_init (g_tmppath, SteamAppId, IgnoreChildProcesses),
 *     CreateInterface (version string + int *return_code), Steam_IsKnownInterface,
 *     ISteamClient017::GetISteamUtils, and get_unix_buffer destination copy.
 *   - Host64 -> Guest32: repeated ISteamUtils009::GetSteamUILanguage() hitting
 *     lsteamclient's buffer_cache and writing a guest-window pointer back via ptr32::operator=.
 */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

typedef void *(__cdecl *fn_create_interface_t)(const char *name, int *rc);
typedef int8_t (__cdecl *fn_is_known_iface_t)(const char *version);
typedef void (__cdecl *fn_release_tls_t)(int thread_exit);

typedef int32_t (__attribute__((thiscall)) *fn_create_pipe_t)(void *self);
typedef int8_t  (__attribute__((thiscall)) *fn_release_pipe_t)(void *self, int32_t pipe);
typedef void *  (__attribute__((thiscall)) *fn_get_utils_t)(void *self, int32_t pipe, const char *ver);
typedef const char *(__attribute__((thiscall)) *fn_get_str_t)(void *self);
typedef uint32_t (__attribute__((thiscall)) *fn_get_u32_t)(void *self);

static LONG WINAPI lsc_veh(EXCEPTION_POINTERS *ep) {
    if (ep && ep->ExceptionRecord &&
        ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        fprintf(stderr, "[FAULT] EXCEPTION_ACCESS_VIOLATION addr=%p info0=%lu info1=0x%lx\n",
                ep->ExceptionRecord->ExceptionAddress,
                (unsigned long)ep->ExceptionRecord->ExceptionInformation[0],
                (unsigned long)ep->ExceptionRecord->ExceptionInformation[1]);
        fflush(stderr);
        ExitProcess(99);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(void) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    AddVectoredExceptionHandler(1, lsc_veh);

    if (sizeof(void *) != 4u) {
        fprintf(stderr, "[FAIL] expected 32-bit i386 guest, got ptr_bits=%u\n",
                (unsigned)(sizeof(void *) * 8u));
        return 1;
    }

    /* Populate Windows env vars copied into wow64_steamclient_init_params (ptr32<const char *>). */
    SetEnvironmentVariableA("SteamAppId", "480");
    SetEnvironmentVariableA("IgnoreChildProcesses", "1");

    HMODULE h_lsc = LoadLibraryA("lsteamclient.dll");
    if (!h_lsc) {
        fprintf(stderr, "[FAIL] LoadLibraryA(lsteamclient.dll) failed (err=%lu)\n",
                (unsigned long)GetLastError());
        return 1;
    }

    fn_create_interface_t p_create =
        (fn_create_interface_t)(void *)(uintptr_t)GetProcAddress(h_lsc, "CreateInterface");
    fn_is_known_iface_t p_known =
        (fn_is_known_iface_t)(void *)(uintptr_t)GetProcAddress(h_lsc, "Steam_IsKnownInterface");
    fn_release_tls_t p_release_tls =
        (fn_release_tls_t)(void *)(uintptr_t)GetProcAddress(h_lsc, "Steam_ReleaseThreadLocalMemory");
    if (!p_create || !p_known || !p_release_tls) {
        fprintf(stderr, "[FAIL] missing lsteamclient.dll exports (create=%p known=%p tls=%p)\n",
                (void *)p_create, (void *)p_known, (void *)p_release_tls);
        return 1;
    }

    int rc = -12345;
    void *client = p_create("SteamClient017", &rc);
    if (!client) {
        fprintf(stderr, "[FAIL] CreateInterface(SteamClient017) returned NULL (rc=%d)\n", rc);
        return 1;
    }
    printf("[PASS] T1: CreateInterface(SteamClient017) -> client=%p rc=%d (ptr_bits=32)\n",
           client, rc);

    int bad_rc = -12345;
    void *missing = p_create("NonExistentInterface999", &bad_rc);
    int8_t known_yes = p_known("SteamClient017");
    if (missing != NULL || bad_rc == -12345 || !known_yes) {
        fprintf(stderr, "[FAIL] T2: negative CreateInterface / IsKnownInterface mismatch (missing=%p bad_rc=%d known=%d)\n",
                missing, bad_rc, (int)known_yes);
        return 1;
    }
    printf("[PASS] T2: CreateInterface(NonExistentInterface999) -> NULL (rc=%d) IsKnownInterface=%d\n",
           bad_rc, (int)known_yes);

    void **client_vt = *(void ***)client;
    fn_create_pipe_t p_create_pipe = (fn_create_pipe_t)(uintptr_t)client_vt[0];
    fn_release_pipe_t p_release_pipe = (fn_release_pipe_t)(uintptr_t)client_vt[1];
    fn_get_utils_t p_get_utils = (fn_get_utils_t)(uintptr_t)client_vt[9];

    int32_t pipe = p_create_pipe(client);
    printf("[INFO] CreateSteamPipe() -> pipe=%d\n", (int)pipe);
    if (pipe > 0) {
        void *utils = p_get_utils(client, pipe, "SteamUtils009");
        if (!utils) {
            fprintf(stderr, "[FAIL] T3: GetISteamUtils(SteamUtils009) returned NULL\n");
            p_release_pipe(client, pipe);
            return 1;
        }
        void **utils_vt = *(void ***)utils;
        fn_get_str_t p_get_country = (fn_get_str_t)(uintptr_t)utils_vt[4];
        fn_get_u32_t p_get_appid   = (fn_get_u32_t)(uintptr_t)utils_vt[9];
        fn_get_str_t p_get_lang    = (fn_get_str_t)(uintptr_t)utils_vt[23];
        uint32_t appid = p_get_appid(utils);
        const char *country = p_get_country(utils);
        /* Reset steamclient.dylib's TLS string arena before each call so both calls
         * return the identical 64-bit host pointer, exercising wow64_steamclient_get_unix_buffer's
         * buffer_cache hit and ptr32::operator= guest-window strip writeback. */
        p_release_tls(1);
        const char *lang1 = p_get_lang(utils);
        p_release_tls(1);
        const char *lang2 = p_get_lang(utils);
        if (!country || !country[0] || !lang1 || !lang1[0] || !lang2 || strcmp(lang1, lang2) != 0) {
            fprintf(stderr, "[FAIL] T3: ISteamUtils009 string mismatch (country=%p lang1=%p lang2=%p)\n",
                    (const void *)country, (const void *)lang1, (const void *)lang2);
            p_release_pipe(client, pipe);
            return 1;
        }
        if (lang1 != lang2) {
            fprintf(stderr, "[FAIL] T3: get_unix_buffer ptr32::operator= cache hit mismatch (%p vs %p)\n",
                    (const void *)lang1, (const void *)lang2);
            p_release_pipe(client, pipe);
            return 1;
        }
        printf("[PASS] T3: ISteamUtils009 appid=%u country=\"%s\" lang=\"%s\" ptr32_cache_hit=%p\n",
               (unsigned)appid, country, lang1, (const void *)lang2);
        p_release_pipe(client, pipe);
    } else {
        printf("[INFO] T3: Steam client offline (pipe=0); skipping live pipe call\n");
    }

    p_release_tls(0);
    printf("PASS: 32-bit WoW64 lsteamclient.so guest_window E2E verified\n");
    return 0;
}
