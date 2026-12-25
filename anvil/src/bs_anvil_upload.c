/*
 * Blacksmith/anvil/src/bs_anvil_upload.c
 * Spine Box: Anvil — Kind 6 Hardware Mipgen & Legacy DX7-DX9 GPU Unpack Timeline Emitters.
 *
 * Pure C23 leaf: ZERO calls into bs_anvil.c (strictly acyclic DAG for Gate A10f),
 * ZERO Metal/ObjC/Smelter/Core-Shader/guest-API headers, ZERO mutable globals.
 */
#include "bs_anvil_internal.h"

static constexpr uint8_t kAnvilUnpackBpp[8] = {
    3u, /* BS_ANVIL_UNPACK_RGB8_TO_RGBA8 */
    3u, /* BS_ANVIL_UNPACK_BGR8_TO_RGBA8 */
    1u, /* BS_ANVIL_UNPACK_P8_LUT_RGBA8 */
    2u, /* BS_ANVIL_UNPACK_L8A8_TO_RGBA8 */
    1u, /* BS_ANVIL_UNPACK_L8_TO_RGBA8 */
    2u, /* BS_ANVIL_UNPACK_X1R5G5B5_TO_RGBA8 */
    2u, /* BS_ANVIL_UNPACK_R5G6B5_TO_RGBA8 */
    2u, /* BS_ANVIL_UNPACK_A4R4G4B4_TO_RGBA8 */
};

static void anvil_up_stage_bar(const bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                               uint32_t after_s, uint32_t before_s) {
    if (!a || !enc || !a->deps.cmd_vt || !a->deps.cmd_vt->enc_stage_barrier) return;
    bs_core_stage_barrier_t sb = { after_s, before_s };
    a->deps.cmd_vt->enc_stage_barrier(enc, &sb);
}

int bs_anvil_emit_gen_mipmaps(bs_anvil_t *a, struct bs_core_cmd_enc *enc, bs_tex_id tex_id) {
    if (!a || !enc || !BS_TEX_ID_IS_VALID(tex_id) ||
        !a->deps.cmd_vt || !a->deps.cmd_vt->enc_gen_mipmaps) {
        return BS_ANVIL_ERR_INVALID;
    }
    if (a->deps.cmd_vt->enc_gen_mipmaps(enc, tex_id) != BS_CORE_OK) {
        return BS_ANVIL_ERR_INVALID;
    }
    __atomic_fetch_add(&a->up_mipmaps_gen, 1ull, __ATOMIC_RELAXED);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_unpack_tex(bs_anvil_t *a, struct bs_core_cmd_enc *enc, bs_cpso_id unpack_cpso,
                             bs_buf_id src_buf, bs_buf_id pal_buf_or_null, bs_tex_id dst_tex,
                             const bs_anvil_unpack_desc_t *desc) {
    if (!a || !enc || !desc || !BS_CPSO_ID_IS_VALID(unpack_cpso) ||
        !BS_BUF_ID_IS_VALID(src_buf) || !BS_TEX_ID_IS_VALID(dst_tex) ||
        desc->width == 0u || desc->height == 0u || desc->fmt_kind >= 8u ||
        !a->deps.cmd_vt || !a->deps.cmd_vt->enc_set_arg ||
        !a->deps.cmd_vt->enc_set_inline_bytes || !a->deps.cmd_vt->enc_dispatch) {
        return BS_ANVIL_ERR_INVALID;
    }
    bs_anvil_unpack_desc_t pc = *desc;
    if (pc.src_row_pitch == 0u) {
        pc.src_row_pitch = pc.width * (uint32_t)kAnvilUnpackBpp[pc.fmt_kind];
    }
    bs_buf_id pal = BS_BUF_ID_IS_VALID(pal_buf_or_null) ? pal_buf_or_null : src_buf;

    anvil_up_stage_bar(a, enc,
                       BS_CORE_STAGE_BLIT_BIT | BS_CORE_STAGE_FRAGMENT_BIT | BS_CORE_STAGE_DISPATCH_BIT,
                       BS_CORE_STAGE_DISPATCH_BIT);

    bs_core_cmd_arg_ids_t a_src;
    (void)bs_mem_zero(a->host_mem, &a_src, sizeof(a_src));
    a_src.arg_kind      = BS_CORE_ARG_BUFFER;
    a_src.binding_index = 0u;
    a_src.diag_slot     = 1u;
    a_src.handle_raw    = src_buf.raw;
    a->deps.cmd_vt->enc_set_arg(enc, &a_src);

    bs_core_cmd_arg_ids_t a_pal;
    (void)bs_mem_zero(a->host_mem, &a_pal, sizeof(a_pal));
    a_pal.arg_kind      = BS_CORE_ARG_BUFFER;
    a_pal.binding_index = 1u;
    a_pal.diag_slot     = 1u;
    a_pal.handle_raw    = pal.raw;
    a->deps.cmd_vt->enc_set_arg(enc, &a_pal);

    a->deps.cmd_vt->enc_set_inline_bytes(enc, 2u, &pc, (uint32_t)sizeof(pc));

    bs_core_cmd_arg_ids_t a_dst;
    (void)bs_mem_zero(a->host_mem, &a_dst, sizeof(a_dst));
    a_dst.arg_kind      = BS_CORE_ARG_TEXTURE;
    a_dst.binding_index = 0u;
    a_dst.diag_slot     = 1u;
    a_dst.handle_raw    = dst_tex.raw;
    a->deps.cmd_vt->enc_set_arg(enc, &a_dst);

    bs_core_dispatch_t dp;
    (void)bs_mem_zero(a->host_mem, &dp, sizeof(dp));
    dp.tg_x  = (pc.width  + 7u) >> 3;
    dp.tg_y  = (pc.height + 7u) >> 3;
    dp.tg_z  = 1u;
    dp.tpg_x = 8u;
    dp.tpg_y = 8u;
    dp.tpg_z = 1u;
    a->deps.cmd_vt->enc_dispatch(enc, unpack_cpso, 0u, &dp);
    __atomic_fetch_add(&a->up_legacy_unpacks, 1ull, __ATOMIC_RELAXED);

    if ((pc.flags & BS_ANVIL_UNPACK_FLAG_GEN_MIPS) != 0u) {
        anvil_up_stage_bar(a, enc, BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_STAGE_BLIT_BIT);
        int mrc = bs_anvil_emit_gen_mipmaps(a, enc, dst_tex);
        if (mrc != BS_ANVIL_OK) return mrc;
        anvil_up_stage_bar(a, enc, BS_CORE_STAGE_BLIT_BIT,
                           BS_CORE_STAGE_FRAGMENT_BIT | BS_CORE_STAGE_DISPATCH_BIT | BS_CORE_STAGE_BLIT_BIT);
    } else {
        anvil_up_stage_bar(a, enc, BS_CORE_STAGE_DISPATCH_BIT,
                           BS_CORE_STAGE_FRAGMENT_BIT | BS_CORE_STAGE_DISPATCH_BIT | BS_CORE_STAGE_BLIT_BIT);
    }
    return BS_ANVIL_OK;
}

void bs_anvil_get_upload_stats(const bs_anvil_t *a, bs_anvil_upload_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(a ? a->host_mem : NULL, out, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    if (!a) return;
    out->lossy_live        = __atomic_load_n(&a->up_lossy_live, __ATOMIC_RELAXED);
    out->promoted_shared   = __atomic_load_n(&a->up_promoted_shared, __ATOMIC_RELAXED);
    out->demoted_private   = __atomic_load_n(&a->up_demoted_private, __ATOMIC_RELAXED);
    out->mipmaps_generated = __atomic_load_n(&a->up_mipmaps_gen, __ATOMIC_RELAXED);
    out->legacy_unpacks    = __atomic_load_n(&a->up_legacy_unpacks, __ATOMIC_RELAXED);
}
