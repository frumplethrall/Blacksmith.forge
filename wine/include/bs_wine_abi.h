/*
 * Blacksmith/wine/include/bs_wine_abi.h
 * Fixed-width C11 ABI shared between Wine PE bridge (bs_forge_ingress.dll) and
 * native macOS ARM64 Wine UnixLib (bs_forge_ingress.so).
 */
#ifndef BS_WINE_ABI_H
#define BS_WINE_ABI_H

#include "bs_abi_ingress_wire.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum bs_wine_unix_func_idx {
    BS_WINE_UNIX_START    = 0u,
    BS_WINE_UNIX_DISPATCH = 1u,
    BS_WINE_UNIX_STOP     = 2u,
};

typedef bs_ingress_pe_start_args_t bs_wine_start_args_t;

typedef struct bs_wine_dispatch_args {
    uint32_t op;         /* enum bs_ingress_op */
    int32_t  out_status; /* enum bs_ingress_status */
    uint64_t args_ptr;   /* Pointer to bs_ingress_*_t payload (or 0) */
} bs_wine_dispatch_args_t;

/* Sealed Unix-side in-process ingress entry point exported by bs_forge_ingress.so
 * for native Wine Unix drivers (e.g. wineblacksmith.so via dlsym). Lazily starts
 * the shared bs_ingress_rt_t if not yet running, or reuses the live runtime. */
typedef bs_ingress_unix_dispatch_fn_t      bs_wine_unix_dispatch_fn_t;
typedef bs_ingress_hw_input_sink_fn_t      bs_wine_hw_input_sink_fn_t;
typedef bs_ingress_set_hw_input_sink_fn_t  bs_wine_set_hw_input_sink_fn_t;
typedef bs_ingress_cmd_wake_fn_t           bs_wine_cmd_wake_fn_t;
typedef bs_ingress_set_cmd_wake_cb_fn_t    bs_wine_set_cmd_wake_cb_fn_t;
typedef bs_ingress_has_dedicated_waiter_fn_t bs_wine_has_dedicated_waiter_fn_t;

int  bs_wine_unixlib_ensure_and_dispatch(uint32_t op, void *args, uint32_t default_windowed);
void bs_wine_unixlib_set_hw_input_sink(bs_wine_hw_input_sink_fn_t sink);
void bs_wine_unixlib_set_cmd_wake_cb(bs_wine_cmd_wake_fn_t cb);
int  bs_wine_unixlib_has_dedicated_waiter(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINE_ABI_H */
