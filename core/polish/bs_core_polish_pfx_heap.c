/*
 * Blacksmith/core/polish/bs_core_polish_pfx_heap.c
 * Layer 1a (Core Lane 5): Pure-C23 Option A placed-heap allocator, batch compute
 * PSO installer, Option A command-binding helpers, and placed-heap alias self-test.
 *
 * Calls strictly downward via Core Lane 1-4 pure-C23 contracts + Bellows + Nibbler.
 * ZERO ObjC, ZERO Metal headers, ZERO bs_core_t, ZERO F-OS symbols, ZERO raw libc mem.
 */
#include "bs_core_polish_pfx_internal.h"

#include <stdio.h>
#include <string.h>

uint64_t core_polish_pfx_align_up(uint64_t v, uint64_t a) {
    if (a <= 1ull) return v;
    return (v + a - 1ull) & ~(a - 1ull);
}

uint64_t core_polish_pfx_next_retire_serial(const core_polish_pfx_t *pfx) {
    if (!pfx || !pfx->sync || !pfx->sync_vt || !pfx->sync_vt->submitted_serial) return 0ull;
    return pfx->sync_vt->submitted_serial(pfx->sync) + 1ull;
}

void core_polish_pfx_destroy_tex_list(core_polish_pfx_t *pfx, bs_tex_id *ids,
                                      uint32_t count, uint64_t retire_serial) {
    if (!pfx || !pfx->res || !pfx->mem_vt || !pfx->mem_vt->destroy_tex || !ids) return;
    for (uint32_t i = 0u; i < count; i++) {
        if (BS_TEX_ID_IS_VALID(ids[i])) {
            pfx->mem_vt->destroy_tex(pfx->res, ids[i], retire_serial);
            ids[i].raw = 0ull;
        }
    }
}

void core_polish_pfx_destroy_all_placed(core_polish_pfx_t *pfx, uint64_t retire_serial) {
    if (!pfx) return;
    core_polish_pfx_destroy_tex_list(pfx, pfx->l2_bloom, PFX_BLOOM_MAX_MIPS, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->l2_smaa_edge, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->l2_smaa_weight, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->l2_mb_tilemax, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->l2_mb_nmax, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->l2_mb_gather, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, pfx->alias_tex, 2u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, pfx->pyr_mip, BS_POLISH_PFX_PYR_MAX_MIPS, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->pyr_htmp, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->pyr_reduce, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->mb_tk_tile, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->mb_tk_nmax, 1u, retire_serial);
    core_polish_pfx_destroy_tex_list(pfx, &pfx->mb_tk_out, 1u, retire_serial);
    pfx->l2_heap_gen    = 0u;
    pfx->alias_heap_gen = 0u;
    pfx->pyr_b_heap_gen = 0u;
    pfx->pyr_r_heap_gen = 0u;
    pfx->mb_tk_heap_gen = 0u;
}

int core_polish_pfx_plan_heap_lifetimes(const bs_polish_pfx_heap_req_t *reqs,
                                        uint32_t count,
                                        bs_polish_pfx_heap_plan_t *out_plan) {
    const bs_core_memory_contract_v1_t *mv = bs_core_memory_get_contract_v1();
    if (!mv || !mv->heap_plan_lifetimes) return BS_CORE_ERR_INVALID;
    return mv->heap_plan_lifetimes(reqs, count, out_plan);
}

int core_polish_pfx_ensure_linear_sampler(core_polish_pfx_t *pfx) {
    if (!pfx || !pfx->res || !pfx->res_vt || !pfx->res_vt->create_smp) return BS_CORE_ERR_INVALID;
    if (BS_SMP_ID_IS_VALID(pfx->smp_linear)) return BS_CORE_OK;
    bs_core_sampler_desc_t sd;
    (void)bs_mem_zero(NULL, &sd, sizeof(sd));
    sd.min_mag_linear = 1u;
    sd.addr_clamp     = 1u;
    bs_smp_id sid = pfx->res_vt->create_smp(pfx->res, &sd);
    if (!BS_SMP_ID_IS_VALID(sid)) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                         0u, 0u, BS_NIB_FMT_U32, "stage", 1u);
        return BS_CORE_ERR_DEVICE;
    }
    pfx->smp_linear = sid;
    return BS_CORE_OK;
}

static int pfx_ensure_placed_heap(core_polish_pfx_t *pfx, uint64_t min_bytes) {
    if (BS_HEAP_ID_IS_VALID(pfx->heap_id) && pfx->heap_bytes >= min_bytes) return BS_CORE_OK;
    if (!pfx->res || !pfx->mem_vt || !pfx->mem_vt->create_heap) return BS_CORE_ERR_INVALID;
    uint64_t want = (min_bytes < 4ull * 1024ull * 1024ull)
                        ? (4ull * 1024ull * 1024ull)
                        : core_polish_pfx_align_up(min_bytes, 1024ull * 1024ull);
    bs_core_heap_desc_t hd;
    (void)bs_mem_zero(NULL, &hd, sizeof(hd));
    hd.byte_size    = want;
    hd.heap_type    = BS_CORE_HEAP_TYPE_PLACEMENT;
    hd.storage_mode = BS_CORE_HEAP_STORAGE_PRIVATE;
    bs_heap_id hid = pfx->mem_vt->create_heap(pfx->res, &hd);
    if (!BS_HEAP_ID_IS_VALID(hid)) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                         0u, 0u, BS_NIB_FMT_U32, "want_kb", (uint32_t)(want >> 10));
        return BS_CORE_ERR_DEVICE;
    }
    uint64_t retire = core_polish_pfx_next_retire_serial(pfx);
    core_polish_pfx_destroy_all_placed(pfx, retire);
    if (BS_HEAP_ID_IS_VALID(pfx->heap_id)) {
        pfx->mem_vt->destroy_heap(pfx->res, pfx->heap_id, retire);
    }
    pfx->heap_id                = hid;
    pfx->heap_bytes             = want;
    pfx->heap_gen               = (pfx->heap_gen + 1u == 0u) ? 1u : (pfx->heap_gen + 1u);
    pfx->heap_owner             = 0u;
    pfx->stats.heap_total_bytes = want;
    return BS_CORE_OK;
}

int core_polish_pfx_tex_group_add(core_polish_pfx_t *pfx, pfx_tex_group_t *g,
                                  bs_tex_id *dst_id, uint32_t width, uint32_t height,
                                  uint32_t mtl_fmt, uint32_t first_pass, uint32_t last_pass) {
    if (!pfx || !pfx->res || !pfx->mem_vt || !pfx->mem_vt->heap_tex_size_align ||
        !g || !dst_id || g->count >= BS_POLISH_PFX_MAX_HEAP_REQS ||
        width == 0u || height == 0u || mtl_fmt == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    bs_core_texture_desc_t td;
    (void)bs_mem_zero(NULL, &td, sizeof(td));
    td.width        = width;
    td.height       = height;
    td.pixel_format = mtl_fmt;
    td.mip_levels   = 1u;
    td.sample_count = 1u;
    td.usage_flags  = 1u | 4u; /* ShaderRead | ShaderWrite */
    bs_core_size_align_t sa;
    (void)bs_mem_zero(NULL, &sa, sizeof(sa));
    if (pfx->mem_vt->heap_tex_size_align(pfx->res, &td, BS_CORE_HEAP_STORAGE_PRIVATE, &sa) != BS_CORE_OK ||
        sa.size == 0ull) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                         mtl_fmt, width, BS_NIB_FMT_U32, "height", height);
        return BS_CORE_ERR_DEVICE;
    }
    uint32_t idx = g->count++;
    g->tds[idx]             = td;
    g->dst_ids[idx]         = dst_id;
    g->reqs[idx].byte_size  = sa.size;
    g->reqs[idx].align      = sa.align ? sa.align : PFX_HEAP_ALIGN_DEF;
    g->reqs[idx].first_pass = first_pass;
    g->reqs[idx].last_pass  = last_pass;
    return BS_CORE_OK;
}

int core_polish_pfx_place_heap_group(core_polish_pfx_t *pfx, pfx_tex_group_t *g,
                                     bs_polish_pfx_heap_plan_t *out_plan) {
    if (!pfx || !pfx->res || !pfx->mem_vt || !g ||
        g->count == 0u || g->count > BS_POLISH_PFX_MAX_HEAP_REQS) {
        return BS_CORE_ERR_INVALID;
    }
    bs_polish_pfx_heap_plan_t plan;
    if (pfx->mem_vt->heap_plan_lifetimes(g->reqs, g->count, &plan) != BS_CORE_OK) {
        return BS_CORE_ERR_INVALID;
    }
    int rc = pfx_ensure_placed_heap(pfx, plan.total_bytes);
    if (rc != BS_CORE_OK) return rc;
    if (plan.total_bytes > pfx->stats.heap_peak_bytes) {
        pfx->stats.heap_peak_bytes = plan.total_bytes;
    }
    bs_tex_id created[BS_POLISH_PFX_MAX_HEAP_REQS];
    (void)bs_mem_zero(NULL, created, sizeof(created));
    for (uint32_t i = 0u; i < g->count; i++) {
        created[i] = pfx->mem_vt->create_tex_on_heap(pfx->res, pfx->heap_id, plan.offsets[i], &g->tds[i]);
        if (!BS_TEX_ID_IS_VALID(created[i])) {
            core_polish_pfx_destroy_tex_list(pfx, created, i, 0ull);
            bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                             g->count, i, BS_NIB_FMT_U32, "step", 2u);
            return BS_CORE_ERR_DEVICE;
        }
    }
    uint64_t retire = core_polish_pfx_next_retire_serial(pfx);
    for (uint32_t i = 0u; i < g->count; i++) {
        if (BS_TEX_ID_IS_VALID(*g->dst_ids[i])) {
            pfx->mem_vt->destroy_tex(pfx->res, *g->dst_ids[i], retire);
        }
        *g->dst_ids[i] = created[i];
    }
    pfx->heap_placed_dirty = 1u;
    if (out_plan) (void)bs_mem_copy(NULL, out_plan, sizeof(*out_plan), &plan, sizeof(plan));
    return BS_CORE_OK;
}

void core_polish_pfx_switch_heap_owner(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                       uint8_t new_owner) {
    if (pfx->heap_owner != 0u && (pfx->heap_owner != new_owner || pfx->heap_placed_dirty != 0u)) {
        bs_core_stage_barrier_t sb = {
            BS_CORE_STAGE_DISPATCH_BIT | BS_CORE_STAGE_FRAGMENT_BIT | BS_CORE_STAGE_BLIT_BIT,
            BS_CORE_STAGE_DISPATCH_BIT | BS_CORE_STAGE_FRAGMENT_BIT | BS_CORE_STAGE_BLIT_BIT
        };
        pfx->cmd_vt->enc_stage_barrier(enc, &sb);
        pfx->cmd_vt->enc_intrapass_barrier(enc,
            BS_CORE_STAGE_DISPATCH_BIT | BS_CORE_STAGE_BLIT_BIT,
            BS_CORE_STAGE_DISPATCH_BIT | BS_CORE_STAGE_BLIT_BIT,
            BS_CORE_VIS_OPT_DEVICE | BS_CORE_VIS_OPT_RESOURCE_ALIAS);
        pfx->stats.resource_alias_barriers++;
    }
    pfx->heap_owner        = new_owner;
    pfx->heap_placed_dirty = 0u;
}

int core_polish_pfx_install_compute_batch(core_polish_pfx_t *pfx,
                                          const uint8_t *air_bytes, uint32_t air_len,
                                          bs_lib_id *out_lib,
                                          const pfx_compute_pso_spec_t *specs, uint32_t count) {
    if (!pfx || !pfx->shader || !pfx->sh_vt || !air_bytes || air_len == 0u ||
        !out_lib || !specs || count == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    bs_lib_id lib = pfx->sh_vt->submit_lib(pfx->shader, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                           air_bytes, air_len);
    if (!BS_LIB_ID_IS_VALID(lib)) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                         air_len, count, BS_NIB_FMT_U32, "step", 3u);
        return BS_CORE_ERR_DEVICE;
    }
    bs_core_compute_pso_desc_t cd;
    (void)bs_mem_zero(NULL, &cd, sizeof(cd));
    cd.wg_z = 1u;
    for (uint32_t i = 0u; i < count; i++) {
        cd.wg_x = specs[i].wg_x;
        cd.wg_y = specs[i].wg_y;
        snprintf(cd.cs_entry, sizeof(cd.cs_entry), "%s", specs[i].entry);
        bs_cpso_id cid = pfx->sh_vt->submit_cpso(pfx->shader, &cd, lib, NULL, 0u);
        if (!BS_CPSO_ID_IS_VALID(cid)) {
            for (uint32_t j = 0u; j < i; j++) {
                pfx->sh_vt->destroy_cpso(pfx->shader, *specs[j].out_id, 0ull);
                specs[j].out_id->raw = 0ull;
            }
            pfx->sh_vt->destroy_lib(pfx->shader, lib, 0ull);
            bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                             i, count, BS_NIB_FMT_U32, "step", 4u);
            return BS_CORE_ERR_DEVICE;
        }
        *specs[i].out_id = cid;
    }
    pfx->sh_vt->flush_compiles(pfx->shader);
    *out_lib = lib;
    pfx->stats.cached_psos += count;
    return BS_CORE_OK;
}

void core_polish_pfx_set_tex_arg(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                 uint32_t idx, bs_tex_id tex_id) {
    bs_core_cmd_arg_ids_t arg;
    (void)bs_mem_zero(NULL, &arg, sizeof(arg));
    arg.arg_kind      = BS_CORE_ARG_TEXTURE;
    arg.binding_index = idx;
    arg.handle_raw    = tex_id.raw;
    if (BS_TEX_ID_IS_VALID(tex_id)) {
        arg.diag_slot = (uint32_t)(tex_id.raw & 0xFFFFFFFFull);
        arg.diag_gen  = (uint32_t)(tex_id.raw >> 32);
    }
    pfx->cmd_vt->enc_set_arg(enc, &arg);
}

void core_polish_pfx_set_buf_arg(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                 uint32_t idx, bs_buf_id buf_id, uint32_t byte_offset) {
    bs_core_cmd_arg_ids_t arg;
    (void)bs_mem_zero(NULL, &arg, sizeof(arg));
    arg.arg_kind      = BS_CORE_ARG_BUFFER;
    arg.binding_index = idx;
    arg.byte_offset   = byte_offset;
    arg.handle_raw    = buf_id.raw;
    if (BS_BUF_ID_IS_VALID(buf_id)) {
        arg.diag_slot = (uint32_t)(buf_id.raw & 0xFFFFFFFFull);
        arg.diag_gen  = (uint32_t)(buf_id.raw >> 32);
    }
    pfx->cmd_vt->enc_set_arg(enc, &arg);
}

void core_polish_pfx_set_smp_arg(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                 uint32_t idx, bs_smp_id smp_id) {
    bs_core_cmd_arg_ids_t arg;
    (void)bs_mem_zero(NULL, &arg, sizeof(arg));
    arg.arg_kind      = BS_CORE_ARG_SAMPLER;
    arg.binding_index = idx;
    arg.handle_raw    = smp_id.raw;
    if (BS_SMP_ID_IS_VALID(smp_id)) {
        arg.diag_slot = (uint32_t)(smp_id.raw & 0xFFFFFFFFull);
        arg.diag_gen  = (uint32_t)(smp_id.raw >> 32);
    }
    pfx->cmd_vt->enc_set_arg(enc, &arg);
}

void core_polish_pfx_set_vft_arg(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                 uint32_t idx, bs_vft_id vft_id) {
    bs_core_cmd_arg_ids_t arg;
    (void)bs_mem_zero(NULL, &arg, sizeof(arg));
    arg.arg_kind      = BS_CORE_ARG_VIS_FUNC_TABLE;
    arg.binding_index = idx;
    arg.handle_raw    = vft_id.raw;
    if (BS_VFT_ID_IS_VALID(vft_id)) {
        arg.diag_slot = (uint32_t)(vft_id.raw & 0xFFFFFFFFull);
        arg.diag_gen  = (uint32_t)(vft_id.raw >> 32);
    }
    pfx->cmd_vt->enc_set_arg(enc, &arg);
}

void core_polish_pfx_dispatch(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                              bs_cpso_id cpso_id, uint32_t tg_x, uint32_t tg_y,
                              uint32_t tpg_x, uint32_t tpg_y) {
    bs_core_dispatch_t dp = {
        (uint32_t)(cpso_id.raw & 0xFFFFFFFFull), (uint32_t)(cpso_id.raw >> 32),
        tg_x, tg_y, 1u, tpg_x, tpg_y, 1u
    };
    pfx->cmd_vt->enc_dispatch(enc, cpso_id, 0u, &dp);
}

void core_polish_pfx_blit_tex2d(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                bs_tex_id src_id, bs_tex_id dst_id,
                                uint32_t width, uint32_t height) {
    bs_core_blit_copy_t bc;
    bs_core_cmd_blit_ids_t bids;
    (void)bs_mem_zero(NULL, &bc, sizeof(bc));
    (void)bs_mem_zero(NULL, &bids, sizeof(bids));
    bc.copy_kind = 3u;
    bc.width     = width;
    bc.height    = height;
    bids.src_tex = src_id;
    bids.dst_tex = dst_id;
    pfx->cmd_vt->enc_blit_copy(enc, &bids, &bc);
}

static int pfx_ensure_util_psos(core_polish_pfx_t *pfx) {
    if (BS_LIB_ID_IS_VALID(pfx->lib_util)) return BS_CORE_OK;
    pfx_compute_pso_spec_t specs[2] = {
        { 8u, 8u, "pfx_fill_rgba", &pfx->cpso_fill },
        { 8u, 8u, "pfx_copy_rgba", &pfx->cpso_copy }
    };
    return core_polish_pfx_install_compute_batch(pfx, core_polish_pfx_util_air_bytes(),
                                                 core_polish_pfx_util_air_len(),
                                                 &pfx->lib_util, specs, 2u);
}

static int pfx_ensure_alias_textures(core_polish_pfx_t *pfx, uint32_t width, uint32_t height) {
    if (pfx->alias_w == width && pfx->alias_h == height &&
        BS_TEX_ID_IS_VALID(pfx->alias_tex[0]) && pfx->alias_heap_gen == pfx->heap_gen) {
        return BS_CORE_OK;
    }
    pfx_tex_group_t grp;
    (void)bs_mem_zero(NULL, &grp, sizeof(grp));
    int rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->alias_tex[0], width, height,
                                           BS_CORE_FMT_RGBA8_UNORM, 0u, 1u);
    if (rc == BS_CORE_OK) {
        rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->alias_tex[1], width, height,
                                           BS_CORE_FMT_RGBA8_UNORM, 2u, 3u);
    }
    if (rc != BS_CORE_OK) return rc;
    bs_polish_pfx_heap_plan_t hplan;
    rc = core_polish_pfx_place_heap_group(pfx, &grp, &hplan);
    if (rc != BS_CORE_OK || hplan.offsets[0] != 0ull || hplan.offsets[1] != 0ull ||
        (hplan.alias_barrier_mask & (1u << 1)) == 0u) {
        return BS_CORE_ERR_DEVICE;
    }
    pfx->alias_heap_gen = pfx->heap_gen;
    pfx->alias_w        = width;
    pfx->alias_h        = height;
    return BS_CORE_OK;
}

static void pfx_alias_fill_and_copy(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                    bs_tex_id tmp_tex, bs_tex_id out_tex,
                                    const float rgba[4], uint32_t width, uint32_t height) {
    uint32_t tg_x = (width + 7u) / 8u;
    uint32_t tg_y = (height + 7u) / 8u;
    struct { float rgba[4]; uint32_t dims[2]; uint32_t pad[2]; } fp;
    (void)bs_mem_copy(NULL, fp.rgba, sizeof(fp.rgba), rgba, 16u);
    fp.dims[0] = width; fp.dims[1] = height; fp.pad[0] = 0u; fp.pad[1] = 0u;
    uint32_t dims[4] = { width, height, 0u, 0u };

    core_polish_pfx_set_tex_arg(pfx, enc, 0u, tmp_tex);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &fp, (uint32_t)sizeof(fp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_fill, tg_x, tg_y, 8u, 8u);

    pfx->cmd_vt->enc_intrapass_barrier(enc, BS_CORE_STAGE_DISPATCH_BIT,
                                       BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_VIS_OPT_DEVICE);

    core_polish_pfx_set_tex_arg(pfx, enc, 0u, tmp_tex);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, out_tex);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, dims, 16u);
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_copy, tg_x, tg_y, 8u, 8u);
}

int core_polish_pfx_run_alias_selftest(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                       bs_tex_id out_a_id, bs_tex_id out_b_id,
                                       uint32_t width, uint32_t height) {
    if (!pfx || !enc || !BS_TEX_ID_IS_VALID(out_a_id) || !BS_TEX_ID_IS_VALID(out_b_id) ||
        width == 0u || height == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    bs_lock_lock(&pfx->lock);
    int rc = pfx_ensure_util_psos(pfx);
    if (rc == BS_CORE_OK) rc = pfx_ensure_alias_textures(pfx, width, height);
    if (rc != BS_CORE_OK) {
        bs_lock_unlock(&pfx->lock);
        return rc;
    }
    core_polish_pfx_switch_heap_owner(pfx, enc, 5u);

    const float c_red[4]  = { 1.0f, 0.0f, 0.0f, 1.0f };
    const float c_cyan[4] = { 0.0f, 200.0f / 255.0f, 1.0f, 1.0f };
    pfx_alias_fill_and_copy(pfx, enc, pfx->alias_tex[0], out_a_id, c_red, width, height);

    pfx->cmd_vt->enc_intrapass_barrier(enc, BS_CORE_STAGE_DISPATCH_BIT,
                                       BS_CORE_STAGE_DISPATCH_BIT,
                                       BS_CORE_VIS_OPT_DEVICE | BS_CORE_VIS_OPT_RESOURCE_ALIAS);
    pfx->stats.resource_alias_barriers++;

    pfx_alias_fill_and_copy(pfx, enc, pfx->alias_tex[1], out_b_id, c_cyan, width, height);
    pfx->stats.lane2_dispatches += 4ull;
    bs_lock_unlock(&pfx->lock);
    return BS_CORE_OK;
}
