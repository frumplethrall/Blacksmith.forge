/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_pe_probe.h
 * Sealed Pure-C23 seek-based Windows PE architecture, CHPE/ARM64EC,
 * import-table, and sibling-marker inspector owned by Shopkeep.
 *
 * Uses Bellows file/dir primitives only — zero whole-file allocation so
 * large (>4 MiB / >100 MiB) game executables probe in microseconds.
 */
#ifndef BS_SHOPKEEP_PE_PROBE_H
#define BS_SHOPKEEP_PE_PROBE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum bs_pe_arch {
    BS_PE_ARCH_UNKNOWN = 0,
    BS_PE_ARCH_X86     = 1,
    BS_PE_ARCH_X64     = 2,
    BS_PE_ARCH_ARM64   = 3,
    BS_PE_ARCH_ARM64EC = 4
} bs_pe_arch_t;

typedef enum bs_pe_api_bits {
    BS_PE_API_NONE     = 0u,
    BS_PE_API_VULKAN   = 1u << 0,
    BS_PE_API_D3D8     = 1u << 1,
    BS_PE_API_D3D9     = 1u << 2,
    BS_PE_API_D3D10    = 1u << 3,
    BS_PE_API_D3D11    = 1u << 4,
    BS_PE_API_DXGI     = 1u << 5,
    BS_PE_API_OPENGL32 = 1u << 6,
    BS_PE_API_D3D12    = 1u << 7
} bs_pe_api_bits_t;

typedef struct bs_pe_probe_info {
    bs_pe_arch_t arch;
    uint16_t     machine;
    int          is_hybrid;          /* 1 if LoadConfig.CHPEMetadataPointer != 0 (ARM64EC/ARM64X) */
    uint32_t     api_mask;           /* bitmask of bs_pe_api_bits_t */
    int          has_dlss_marker;    /* 1 if exe dir contains nvngx_dlss.dll or sl.interposer.dll */
    uint32_t     import_count;       /* number of standard import DLL descriptors scanned */
    uint32_t     delay_import_count; /* number of delay-load import DLL descriptors scanned */
} bs_pe_probe_info_t;

int         bs_shopkeep_pe_probe(const char *exe_path, bs_pe_probe_info_t *out);
const char *bs_shopkeep_pe_arch_str(bs_pe_arch_t arch);
/* Extract primary Windows RT_GROUP_ICON resource from exe_path as a sorted .ico
 * (largest pixel area and bit depth first) via atomic write-if-changed.
 * Returns 1 if written/updated, 0 if existing out_ico_path already matches, -1 if none/error. */
int         bs_shopkeep_pe_extract_icon_ico(const char *exe_path, const char *out_ico_path);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_PE_PROBE_H */
