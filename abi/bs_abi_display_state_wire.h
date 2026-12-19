/*
 * Blacksmith/abi/bs_abi_display_state_wire.h
 * Single source of truth for the binary display-state file format shared between
 * window/ (producer) and wine/drv/src/bs_drv_display.c (consumer) (abi/, Rev 25).
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/AppKit/Win32/Vulkan/Forge headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_DISPLAY_STATE_WIRE_H
#define BS_ABI_DISPLAY_STATE_WIRE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_DISPLAY_STATE_MAGIC 0x42534450u /* 'BSDP' */
#define BS_DISPLAY_STATE_VER   2u
#define BS_DISPLAY_MAX_MODES   256u

typedef struct bs_display_mode_desc {
    uint32_t w;
    uint32_t h;
    uint32_t hz;
} bs_display_mode_desc_t;

typedef struct bs_display_state_file {
    uint32_t               magic;
    uint32_t               version;
    uint32_t               display_id;
    uint32_t               display_w;
    uint32_t               display_h;
    uint32_t               refresh_hz;
    uint32_t               window_w;
    uint32_t               window_h;
    uint32_t               vendor_id;
    uint32_t               device_id;
    char                   gpu_name[128];
    uint32_t               mode_count;
    bs_display_mode_desc_t modes[BS_DISPLAY_MAX_MODES];
} bs_display_state_file_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_DISPLAY_STATE_WIRE_H */
