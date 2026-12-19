/*
 * Blacksmith/forge/src/bs_forge_cast_contracts.c
 * Selective-archive Forge factory for Casts (Rev 25 Kind 3 / Kind 11).
 *
 * Isolates Cast construction (bs_cast_vol_create) inside its own archive member
 * so targets linking libbs_forge.a without libbs_casts.a (e.g. Spine-only
 * tests) pull zero Cast symbols, while Patrons never directly construct Casts
 * or wire anvil_cast_contract themselves.
 *
 * Pure C23; ZERO mutable globals; ZERO Core/Metal headers.
 */
#include "bs_forge.h"

#include "bs_anvil_cast_contract.h"
#include "bs_cast_vol.h"

#include <stddef.h>

static const bs_cast_vol_service_v1_t kBuiltinCastVolSvc = {
    (uint32_t)sizeof(bs_cast_vol_service_v1_t),
    BS_CAST_VOL_ABI_V1,
    bs_cast_vol_is_block_texel_alias,
    bs_cast_vol_create,
    bs_cast_vol_destroy,
    bs_cast_vol_has_volumes,
    bs_cast_vol_is_scratch_ready,
    bs_cast_vol_get_shadow_info,
    bs_cast_vol_get_stats,
    bs_cast_vol_build_shadow_tex_desc,
    bs_cast_vol_register,
    bs_cast_vol_find_by_parent,
    bs_cast_vol_unregister_parent,
    bs_cast_vol_mark_shadow_written,
    bs_cast_vol_mark_parent_written,
    bs_cast_vol_sync_to_parent_all,
    bs_cast_vol_sync_to_shadow_all,
    bs_cast_vol_sync_for_compute,
    bs_cast_vol_find_by_parent_mip,
};

struct bs_cast_vol *bs_forge_frame_create_cast_vol_v1(const bs_forge_services_v1_t *svc,
                                                      struct bs_anvil *anvil,
                                                      uint64_t scratch_bytes,
                                                      const bs_cast_vol_service_v1_t **out_vt) {
    if (out_vt) *out_vt = NULL;
    if (!svc) return NULL; /* anvil may be NULL in headless Forge/Patron unit harnesses */
    const bs_anvil_cast_contract_v1_t *cast_vt = bs_anvil_cast_get_contract_v1();
    if (!cast_vt || cast_vt->abi_version != BS_ANVIL_CAST_CONTRACT_ABI_V1) return NULL;

    const bs_cast_vol_service_v1_t *vt = &kBuiltinCastVolSvc;
    if (svc->size >= (uint32_t)sizeof(bs_forge_services_v1_t) && svc->resolve_capability && svc->host_ctx) {
        bs_cap_info_v1_t info;
        if (svc->resolve_capability(svc->host_ctx, BS_CAP_DOMAIN_CAST, BS_CAST_VOL_CAP_NAME,
                                    &info) == BS_FORGE_OK &&
            info.service_ptr) {
            const bs_cast_vol_service_v1_t *cand = (const bs_cast_vol_service_v1_t *)info.service_ptr;
            if (cand->size >= (uint32_t)sizeof(*cand) &&
                cand->abi_version == BS_CAST_VOL_ABI_V1 &&
                cand->create) {
                vt = cand;
            }
        }
    }

    bs_cast_vol_deps_t vd = {
        .anvil         = anvil,
        .cast_vt       = cast_vt,
        .nibbler       = bs_forge_lookup_nibbler_v1(svc),
        .host_mem      = NULL,
        .scratch_bytes = (scratch_bytes > 0ull) ? scratch_bytes : BS_CAST_VOL_DEFAULT_SCRATCH_SZ,
    };
    bs_cast_vol_t *v = vt->create(&vd);
    if (v && out_vt) *out_vt = vt;
    return v;
}
