/*
 * Blacksmith/bellows/contract/bs_bellows_iosurface.h
 * Sealed Pure-C23 Darwin IOSurface Owner API (Bellows).
 *
 * Owns raw IOSurface create/lock/unlock, Mach-port IPC export/import, and
 * canonical sRGB/EDR color-space tagging (IOSurface is Darwin/IOKit, not Metal).
 * ZERO Metal, ZERO Objective-C, ZERO static inline functions, ZERO mutable globals.
 *
 * Wrapping an IOSurface as an MTLTexture remains in Core (core_resource / bs_mem.h).
 */
#ifndef BS_BELLOWS_IOSURFACE_H
#define BS_BELLOWS_IOSURFACE_H

#include "bs_bellows_mem_ops.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_mem_iosurface  bs_mem_iosurface_t;
typedef struct bs_temper_profile bs_temper_profile_t;

enum {
    BS_IOSURF_FMT_RGBA8   = 70u,
    BS_IOSURF_FMT_BGRA8   = 80u,
    BS_IOSURF_FMT_RGBA16F = 115u,
};

bs_mem_iosurface_t *bs_mem_iosurface_create(bs_mem_t *mem, uint32_t width, uint32_t height,
                                            uint32_t pixel_format);
bs_mem_iosurface_t *bs_mem_iosurface_create_for_temper(bs_mem_t *mem,
                                                       const bs_temper_profile_t *temper,
                                                       uint32_t width, uint32_t height,
                                                       uint32_t pixel_format);
bs_mem_iosurface_t *bs_mem_iosurface_from_mach_port(bs_mem_t *mem, uint32_t mach_port);
uint32_t            bs_mem_iosurface_create_mach_port(const bs_mem_iosurface_t *surf);
void                bs_mem_iosurface_release_mach_port(uint32_t mach_port);
void               *bs_mem_iosurface_lock(bs_mem_iosurface_t *surf, uint32_t readonly,
                                          uint32_t *out_pitch);
void                bs_mem_iosurface_unlock(bs_mem_iosurface_t *surf, uint32_t readonly);
void               *bs_mem_iosurface_ref(const bs_mem_iosurface_t *surf);
void                bs_mem_iosurface_get_info(const bs_mem_iosurface_t *surf,
                                              uint32_t *out_w, uint32_t *out_h,
                                              uint32_t *out_pitch);
void                bs_mem_iosurface_destroy(bs_mem_iosurface_t *surf);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_IOSURFACE_H */
