/*
 * Blacksmith/casts/contract/bs_cast_vol.h
 * Casts (Rev 25 Kind 11): Volumetric & Block-Compressed Storage Aliasing Cast.
 *
 * Pure C23 — calls Anvil strictly through bs_anvil_cast_contract.h, Bellows host
 * memory, and Nibbler write-only taps; NEVER includes core/ headers or touches
 * Metal directly. Anvil allocates & owns Cast scratch buffers and declared
 * shadow textures via core_memory_contract.
 */
#ifndef BS_CAST_VOL_H
#define BS_CAST_VOL_H

#include "bs_anvil_cast_contract.h"
#include "bs_abi_handles.h"
#include "bs_bellows_mem_ops.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CAST_VOL_OK                 0
#define BS_CAST_VOL_ERR_INVALID        -80
#define BS_CAST_VOL_ERR_FULL           -81

#define BS_CAST_VOL_MAX_VOLUMES        128u
#define BS_CAST_VOL_DEFAULT_SCRATCH_SZ (2u * 1024u * 1024u) /* 2 MiB bounded streaming scratch */

/* Metal pixel format raw constants for RG32Uint / RGBA32Uint shadow volumes */
#define BS_CAST_VOL_MTL_RG32_UINT      103u
#define BS_CAST_VOL_MTL_RGBA32_UINT    123u

struct bs_nibbler;

/* Opaque handles — definitions live strictly inside casts/src/bs_cast_vol.c */
typedef struct bs_cast_vol       bs_cast_vol_t;
typedef struct bs_cast_vol_entry bs_cast_vol_entry_t;

typedef struct bs_cast_vol_deps {
    struct bs_anvil                   *anvil;         /* Optional in headless unit tests */
    const bs_anvil_cast_contract_v1_t *cast_vt;       /* Required: bs_anvil_cast_get_contract_v1() */
    struct bs_nibbler                 *nibbler;       /* Optional write-only Nibbler tap */
    bs_mem_t                          *host_mem;      /* Optional Bellows host-memory handle */
    uint32_t                           scratch_bytes; /* 0 -> 2 MiB default; non-zero clamped >= 4096B (256B-aligned) */
    uint32_t                           reserved;
} bs_cast_vol_deps_t;

typedef struct bs_cast_vol_desc {
    uint32_t parent_mtl_fmt; /* Compressed MTLPixelFormat value (BC/ETC2/EAC/ASTC) */
    uint32_t width;          /* Parent mip-0 width */
    uint32_t height;         /* Parent mip-0 height */
    uint32_t depth;          /* Parent mip-0 depth >= 1 (3D depth when is_3d != 0) */
    uint32_t array_layers;   /* >= 1 (2D array/cube layers when is_3d == 0) */
    uint32_t mip_levels;     /* Number of mips covered by this shadow (>= 1) */
    uint32_t is_3d;          /* 1 = 3D volume, 0 = 2D / 2DArray */
    uint32_t base_mip;       /* Parent base mip level (0 for full/mip-0 chain) */
} bs_cast_vol_desc_t;

typedef struct bs_cast_vol_shadow_info {
    uint64_t  shadow_tag;
    bs_tex_id shadow_tex;
    uint32_t  shadow_mtl_fmt;
    uint32_t  shadow_width;
    uint32_t  shadow_height;
    uint32_t  depth;
    uint32_t  array_layers;
    uint32_t  mip_levels;
    uint8_t   block_bytes;
    uint8_t   is_3d;
} bs_cast_vol_shadow_info_t;

typedef struct bs_cast_vol_stats {
    uint64_t volumes_registered;
    uint64_t syncs_to_parent;
    uint64_t syncs_to_shadow;
    uint64_t slices_copied_to_parent;
    uint64_t slices_copied_to_shadow;
    uint32_t active_volumes;
    uint32_t reserved;
} bs_cast_vol_stats_t;

/* Pure compressed/texel alias classifier (API-agnostic via anvil_cast_contract). */
int bs_cast_vol_is_block_texel_alias(const bs_anvil_cast_contract_v1_t *cast_vt,
                                     uint32_t parent_mtl_fmt, uint32_t view_mtl_fmt);

/* Lifecycle: create/destroy opaque volumetric Cast plugged onto Anvil. */
bs_cast_vol_t *bs_cast_vol_create(const bs_cast_vol_deps_t *deps);
void           bs_cast_vol_destroy(bs_cast_vol_t *v);

/* Fast read-only queries & shadow descriptor builder. */
int  bs_cast_vol_has_volumes(const bs_cast_vol_t *v);
int  bs_cast_vol_is_scratch_ready(const bs_cast_vol_t *v);
int  bs_cast_vol_get_shadow_info(const bs_cast_vol_entry_t *e, bs_cast_vol_shadow_info_t *out);
void bs_cast_vol_get_stats(const bs_cast_vol_t *v, bs_cast_vol_stats_t *out);
int  bs_cast_vol_build_shadow_tex_desc(const bs_anvil_cast_contract_v1_t *cast_vt,
                                       const bs_cast_vol_desc_t *desc,
                                       bs_anvil_cast_tex_desc_t *out_desc);

/* Register a compressed parent volume. When opt_ext_shadow_tex.raw == 0 and anvil != NULL,
 * Anvil allocates and owns the Option A writable RG32Uint/RGBA32Uint shadow texture. */
bs_cast_vol_entry_t *bs_cast_vol_register(bs_cast_vol_t *v,
                                          const bs_cast_vol_desc_t *desc,
                                          uint64_t parent_tag,
                                          bs_tex_id parent_tex,
                                          uint64_t shadow_tag,
                                          bs_tex_id opt_ext_shadow_tex,
                                          int *out_reused);

bs_cast_vol_entry_t *bs_cast_vol_find_by_parent(bs_cast_vol_t *v, uint64_t parent_tag);
bs_cast_vol_entry_t *bs_cast_vol_find_by_parent_mip(bs_cast_vol_t *v, uint64_t parent_tag,
                                                    uint32_t base_mip, uint32_t mip_levels);

/* Unregister parent volume. Destroys Anvil-owned shadow texture if owned; returns prior tag/tex. */
int bs_cast_vol_unregister_parent(bs_cast_vol_t *v, uint64_t parent_tag,
                                  uint64_t *out_shadow_tag, bs_tex_id *out_shadow_tex);

/* Mark dirty mip ranges when compute writes shadow or transfer updates parent. */
void bs_cast_vol_mark_shadow_written(bs_cast_vol_t *v, uint64_t shadow_tag,
                                     uint32_t base_mip, uint32_t mip_count);
void bs_cast_vol_mark_parent_written(bs_cast_vol_t *v, uint64_t parent_tag,
                                     uint32_t base_mip, uint32_t mip_count);

/* Flush dirty shadow <-> parent compressed volumes via Anvil chunked blit copies. */
uint32_t bs_cast_vol_sync_to_parent_all(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc);
uint32_t bs_cast_vol_sync_to_shadow_all(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc);
uint32_t bs_cast_vol_sync_for_compute(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc,
                                      int has_bound_vol_shadow);

/* Versioned service table published by drag-and-drop Cast bundle vol.bsmith ("cast.vol"). */
#define BS_CAST_VOL_ABI_V1       1u
#define BS_CAST_VOL_CAP_NAME     "cast.vol"
#define BS_CAST_VOL_SERVICE_NAME "cast.vol.v1"

typedef struct bs_cast_vol_service_v1 {
    uint32_t size;
    uint32_t abi_version;
    int (*is_block_texel_alias)(const bs_anvil_cast_contract_v1_t *cast_vt,
                                uint32_t parent_mtl_fmt, uint32_t view_mtl_fmt);
    bs_cast_vol_t *(*create)(const bs_cast_vol_deps_t *deps);
    void (*destroy)(bs_cast_vol_t *v);
    int  (*has_volumes)(const bs_cast_vol_t *v);
    int  (*is_scratch_ready)(const bs_cast_vol_t *v);
    int  (*get_shadow_info)(const bs_cast_vol_entry_t *e, bs_cast_vol_shadow_info_t *out);
    void (*get_stats)(const bs_cast_vol_t *v, bs_cast_vol_stats_t *out);
    int  (*build_shadow_tex_desc)(const bs_anvil_cast_contract_v1_t *cast_vt,
                                  const bs_cast_vol_desc_t *desc,
                                  bs_anvil_cast_tex_desc_t *out_desc);
    bs_cast_vol_entry_t *(*register_vol)(bs_cast_vol_t *v, const bs_cast_vol_desc_t *desc,
                                         uint64_t parent_tag, bs_tex_id parent_tex,
                                         uint64_t shadow_tag, bs_tex_id opt_ext_shadow_tex,
                                         int *out_reused);
    bs_cast_vol_entry_t *(*find_by_parent)(bs_cast_vol_t *v, uint64_t parent_tag);
    int  (*unregister_parent)(bs_cast_vol_t *v, uint64_t parent_tag,
                              uint64_t *out_shadow_tag, bs_tex_id *out_shadow_tex);
    void (*mark_shadow_written)(bs_cast_vol_t *v, uint64_t shadow_tag,
                                uint32_t base_mip, uint32_t mip_count);
    void (*mark_parent_written)(bs_cast_vol_t *v, uint64_t parent_tag,
                                uint32_t base_mip, uint32_t mip_count);
    uint32_t (*sync_to_parent_all)(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc);
    uint32_t (*sync_to_shadow_all)(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc);
    uint32_t (*sync_for_compute)(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc,
                                 int has_bound_vol_shadow);
    bs_cast_vol_entry_t *(*find_by_parent_mip)(bs_cast_vol_t *v, uint64_t parent_tag,
                                               uint32_t base_mip, uint32_t mip_levels);
} bs_cast_vol_service_v1_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_CAST_VOL_H */
