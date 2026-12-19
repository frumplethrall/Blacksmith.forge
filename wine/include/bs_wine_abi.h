/*
 * Blacksmith/wine/include/bs_wine_abi.h
 * Fixed-width C11 ABI shared between Wine PE bridge (bs_forge_ingress.dll) and
 * native macOS ARM64 Wine UnixLib (bs_forge_ingress.so).
 */
#ifndef BS_WINE_ABI_H
#define BS_WINE_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum bs_wine_unix_func_idx {
    BS_WINE_UNIX_START    = 0u,
    BS_WINE_UNIX_DISPATCH = 1u,
    BS_WINE_UNIX_STOP     = 2u,
};

typedef struct bs_wine_start_args {
    uint32_t abi_version;
    uint32_t windowed;
    uint32_t width;
    uint32_t height;
    uint32_t disable_vsync;
    uint32_t async_workers;
    uint32_t enable_profile;
    uint32_t uma_pool_bytes;
    char     window_title[128];
    char     display_state_path[256];
    char     pso_cache_path[512];
    uint64_t external_uma_ptr; /* Optional 16 KiB-aligned caller-owned UMA pool (0 = host-allocated) */
} bs_wine_start_args_t;

_Static_assert(sizeof(bs_wine_start_args_t) == 936u, "bs_wine_start_args_t ABI size");

typedef struct bs_wine_dispatch_args {
    uint32_t op;         /* enum bs_ingress_op */
    int32_t  out_status; /* enum bs_ingress_status */
    uint64_t args_ptr;   /* Pointer to bs_ingress_*_t payload (or 0) */
} bs_wine_dispatch_args_t;

/* Sealed Unix-side in-process ingress entry point exported by bs_forge_ingress.so
 * for native Wine Unix drivers (e.g. wineblacksmith.so via dlsym). Lazily starts
 * the shared bs_ingress_rt_t if not yet running, or reuses the live runtime. */
typedef int (*bs_wine_unix_dispatch_fn_t)(uint32_t op, void *args, uint32_t default_windowed);
typedef uint32_t (*bs_wine_hw_input_sink_fn_t)(const void *cmds, uint32_t count);
typedef void (*bs_wine_set_hw_input_sink_fn_t)(bs_wine_hw_input_sink_fn_t sink);
typedef int  (*bs_wine_has_dedicated_waiter_fn_t)(void);

int  bs_wine_unixlib_ensure_and_dispatch(uint32_t op, void *args, uint32_t default_windowed);
void bs_wine_unixlib_set_hw_input_sink(bs_wine_hw_input_sink_fn_t sink);
int  bs_wine_unixlib_has_dedicated_waiter(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINE_ABI_H */
