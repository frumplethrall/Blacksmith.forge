/*
 * Blacksmith/forge/src/bs_forge_contracts.c
 * Direct Forge Contract Resolvers (Rev 25: forge_shader, forge_pso, forge_binding, forge_frame).
 *
 * Resolves each Forge const-table once at create/boot time straight to the box below
 * (Smelter, Tongs, Anvil, and core_shader) — ZERO forwarding wrappers, ZERO per-call lookup, ZERO globals.
 */
#include "bs_forge_binding_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_polish_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_shader_contract.h"
#include "bs_forge_temper_contract.h"
#include "bs_forge_internal.h"
#include "bs_anvil_cast_contract.h"
#include "bs_bellows_mem_ops.h"
#include "bs_core_command_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"
#include "bs_core_shader_contract.h"

int bs_forge_shader_resolve_v1(bs_forge_shader_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    const bs_core_shader_contract_v1_t *sh = bs_core_shader_get_contract_v1();
    if (!sh || sh->abi_version != BS_CORE_SHADER_CONTRACT_ABI_V1) return BS_FORGE_ERR_INVALID;

    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size                   = (uint32_t)sizeof(*out);
    out->abi_version            = BS_FORGE_SHADER_CONTRACT_ABI_V1;
    out->ctx_destroy            = bs_smelter_ctx_destroy;
    out->mod_create             = bs_smelter_mod_create;
    out->mod_destroy            = bs_smelter_mod_destroy;
    out->mod_ops_ptr            = bs_smelter_mod_ops_ptr;
    out->mod_add_fullscreen_vs  = bs_smelter_mod_add_fullscreen_vs;
    out->mod_add_const_color_fs = bs_smelter_mod_add_const_color_fs;
    out->mod_emit_metallib      = bs_smelter_mod_emit_metallib;
    out->mod_compile            = bs_smelter_mod_compile;
    out->mod_compile_gfx_pair   = bs_smelter_mod_compile_gfx_pair;
    out->note_reject            = bs_smelter_note_reject;
    out->get_util_air           = bs_smelter_get_util_air;
    out->get_stats              = bs_smelter_get_stats;
    out->dump_reject_stats      = bs_smelter_dump_reject_stats;
    out->format_reject_stats    = bs_smelter_format_reject_stats;
    out->set_shader_log_cb      = sh->set_shader_log_cb;
    out->get_build_stats        = sh->get_build_stats;
    out->submit_lib             = sh->submit_lib;
    out->destroy_lib            = sh->destroy_lib;
    out->is_lib_ready           = sh->is_lib_ready;
    out->drain_compiled         = sh->drain_compiled;
    out->flush_compiles         = sh->flush_compiles;
    return BS_FORGE_OK;
}

int bs_forge_binding_resolve_v1(bs_forge_binding_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size                            = (uint32_t)sizeof(*out);
    out->abi_version                     = BS_FORGE_BINDING_CONTRACT_ABI_V1;
    out->destroy                         = bs_tongs_destroy;
    out->plan_layout                     = bs_tongs_plan_layout;
    out->init_gpu                        = bs_tongs_init_gpu;
    out->heap_buf                        = bs_tongs_heap_buf;
    out->heap_gpu_addr                   = bs_tongs_heap_gpu_addr;
    out->table_create                    = bs_tongs_table_create;
    out->table_destroy                   = bs_tongs_table_destroy;
    out->buf_gpu_addr                    = bs_tongs_buf_gpu_addr;
    out->write_batch                     = bs_tongs_write_batch;
    out->guard_fill_slice                = bs_tongs_guard_fill_slice;
    out->table_bind                      = bs_tongs_table_bind;
    out->alloc_static                    = bs_tongs_alloc_static;
    out->free_static                     = bs_tongs_free_static;
    out->reclaim_static                  = bs_tongs_reclaim_static;
    out->get_stats                       = bs_tongs_get_stats;
    out->stream_create                   = bs_tongs_stream_create;
    out->stream_destroy                  = bs_tongs_stream_destroy;
    out->stream_begin                    = bs_tongs_stream_begin;
    out->stream_can_alloc                = bs_tongs_stream_can_alloc;
    out->stream_alloc                    = bs_tongs_stream_alloc;
    out->stream_ring_idx                 = bs_tongs_stream_ring_idx;
    out->stream_ring_epoch               = bs_tongs_stream_ring_epoch;
    out->stream_used_bytes               = bs_tongs_stream_used_bytes;
    out->stream_cap_bytes                = bs_tongs_stream_cap_bytes;
    out->stream_pass_cache_begin         = bs_tongs_stream_pass_cache_begin;
    out->stream_pass_cache_end           = bs_tongs_stream_pass_cache_end;
    out->stream_pass_cache_invalidate    = bs_tongs_stream_pass_cache_invalidate;
    out->stream_pass_cache_lookup        = bs_tongs_stream_pass_cache_lookup;
    out->stream_pass_cache_insert        = bs_tongs_stream_pass_cache_insert;
    out->stream_writer_begin             = bs_tongs_stream_writer_begin;
    out->stream_writer_push              = bs_tongs_stream_writer_push;
    out->stream_writer_push_inline_bytes = bs_tongs_stream_writer_push_inline_bytes;
    out->stream_writer_push_size_table   = bs_tongs_stream_writer_push_size_table;
    out->stream_writer_flush             = bs_tongs_stream_writer_flush;
    return BS_FORGE_OK;
}

int bs_forge_frame_resolve_v1(bs_forge_frame_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (bs_forge_frame_resolve_core_v1(out) != BS_FORGE_OK) return BS_FORGE_ERR_INVALID;
    out->fmt_block_info             = bs_anvil_fmt_block_info;
    out->fmt_bpp                    = bs_anvil_fmt_bpp;
    out->fmt_strip_srgb             = bs_anvil_fmt_strip_srgb;
    out->pass_sig_can_fuse          = bs_anvil_pass_sig_can_fuse;
    out->pass_sig_can_fuse_ex       = bs_anvil_pass_sig_can_fuse_ex;
    out->imageblock_bpp             = bs_anvil_imageblock_bpp;
    out->tile_budget_fits           = bs_anvil_tile_budget_fits;
    out->tile_budget_fits_for       = bs_anvil_tile_budget_fits_for;
    out->hsr_bucket                 = bs_anvil_hsr_bucket;
    out->pso_tbdr_lane              = bs_anvil_pso_tbdr_lane;
    out->destroy                    = bs_anvil_destroy;
    out->cast_get_contract_v1       = bs_anvil_cast_get_contract_v1;
    out->end_frame                  = bs_anvil_end_frame;
    out->get_stats                  = bs_anvil_get_stats;
    out->register_tex               = bs_anvil_register_tex;
    out->register_tex_view          = bs_anvil_register_tex_view;
    out->destroy_tex                = bs_anvil_destroy_tex;
    out->mark_tex_cleared           = bs_anvil_mark_tex_cleared;
    out->set_tex_pinned             = bs_anvil_set_tex_pinned;
    out->resolve_tex                = bs_anvil_resolve_tex;
    out->get_tex_info               = bs_anvil_get_tex_info;
    out->tex_is_remapped            = bs_anvil_tex_is_remapped;
    out->tex_is_memoryless          = bs_anvil_tex_is_memoryless;
    out->copy_tex                   = bs_anvil_copy_tex;
    out->heap_pool_init             = bs_anvil_heap_pool_init;
    out->heap_pool_alloc_buf        = bs_anvil_heap_pool_alloc_buf;
    out->heap_pool_alloc_tex        = bs_anvil_heap_pool_alloc_tex;
    out->heap_pool_release_buf      = bs_anvil_heap_pool_release_buf;
    out->heap_pool_release_tex      = bs_anvil_heap_pool_release_tex;
    out->heap_pool_stats            = bs_anvil_heap_pool_stats;
    out->optimize_pass_ops          = bs_anvil_optimize_pass_ops;
    out->stream_create              = bs_anvil_stream_create;
    out->stream_destroy             = bs_anvil_stream_destroy;
    out->stream_reset               = bs_anvil_stream_reset;
    out->stream_get_stats           = bs_anvil_stream_get_stats;
    out->stream_defer_clear         = bs_anvil_stream_defer_clear;
    out->stream_consume_clear       = bs_anvil_stream_consume_clear;
    out->stream_defer_depth_clear   = bs_anvil_stream_defer_depth_clear;
    out->stream_defer_stencil_clear = bs_anvil_stream_defer_stencil_clear;
    out->stream_consume_depth_clear = bs_anvil_stream_consume_depth_clear;
    out->stream_has_pending_clears  = bs_anvil_stream_has_pending_clears;
    out->stream_can_defer_clear     = bs_anvil_stream_can_defer_clear;
    out->stream_pending_color_count = bs_anvil_stream_pending_color_count;
    out->stream_pending_color_slot  = bs_anvil_stream_pending_color_slot;
    out->stream_pending_depth_info  = bs_anvil_stream_pending_depth_info;
    out->stream_flush_clears        = bs_anvil_stream_flush_clears;
    out->stream_rec_pass_begin      = bs_anvil_stream_rec_pass_begin;
    out->stream_rec_pass_end        = bs_anvil_stream_rec_pass_end;
    out->stream_rec_barrier         = bs_anvil_stream_rec_barrier;
    out->stream_rec_stage_barrier   = bs_anvil_stream_rec_stage_barrier;
    out->stream_rec_intrapass_barrier = bs_anvil_stream_rec_intrapass_barrier;
    out->stream_rec_producer_barrier  = bs_anvil_stream_rec_producer_barrier;
    out->stream_rec_blit_copy       = bs_anvil_stream_rec_blit_copy;
    out->stream_rec_upload_buf      = bs_anvil_stream_rec_upload_buf;
    out->stream_rec_tex_bounce      = bs_anvil_stream_rec_tex_bounce;
    out->stream_rec_tile_dispatch   = bs_anvil_stream_rec_tile_dispatch;
    out->stream_rec_polish_fx       = bs_anvil_stream_rec_polish_fx;
    out->stream_rec_polish_postfx   = bs_anvil_stream_rec_polish_postfx;
    out->stream_rec_polish_takeover = bs_anvil_stream_rec_polish_takeover;
    out->stream_note_hsr_draw       = bs_anvil_stream_note_hsr_draw;
    out->stream_set_tvb_limit       = bs_anvil_stream_set_tvb_limit;
    out->stream_note_pso_draw       = bs_anvil_stream_note_pso_draw;
    out->stream_execute             = bs_anvil_stream_execute;
    out->merge_streams              = bs_anvil_merge_streams;
    out->emit_begin_pass            = bs_anvil_emit_begin_pass;
    out->emit_end_pass              = bs_anvil_emit_end_pass;
    out->emit_barrier               = bs_anvil_emit_barrier;
    out->emit_stage_barrier         = bs_anvil_emit_stage_barrier;
    out->emit_intrapass_barrier     = bs_anvil_emit_intrapass_barrier;
    out->emit_producer_barrier      = bs_anvil_emit_producer_barrier;
    out->emit_blit_copy             = bs_anvil_emit_blit_copy;
    out->emit_upload_buf            = bs_anvil_emit_upload_buf;
    out->emit_tile_dispatch         = bs_anvil_emit_tile_dispatch;
    out->get_tile_size              = bs_anvil_get_tile_size;
    out->emit_polish_fx             = bs_anvil_emit_polish_fx;
    out->emit_polish_postfx         = bs_anvil_emit_polish_postfx;
    out->emit_polish_takeover       = bs_anvil_emit_polish_takeover;
    out->emit_polish_alias_selftest = bs_anvil_emit_polish_alias_selftest;
    return BS_FORGE_OK;
}

static const bs_forge_frame_tex_policy_v1_t kForgeFrameTexPolicyV1 = {
    .size                       = (uint32_t)sizeof(bs_forge_frame_tex_policy_v1_t),
    .abi_version                = BS_FORGE_FRAME_TEX_POLICY_ABI_V1,
    .plan_tex_usage             = bs_anvil_plan_tex_usage,
    .register_tex_ex            = bs_anvil_register_tex_ex,
    .tex_require_usage          = bs_anvil_tex_require_usage,
    .tex_note_pass_use          = bs_anvil_tex_note_pass_use,
    .tex_note_external_read     = bs_anvil_tex_note_external_read,
    .tex_should_promote_memless = bs_anvil_tex_should_promote_memless,
    .get_tex_policy_stats       = bs_anvil_get_tex_policy_stats,
};

const bs_forge_frame_tex_policy_v1_t *bs_forge_frame_get_tex_policy_v1(void) {
    return &kForgeFrameTexPolicyV1;
}

static const bs_forge_frame_heap_alias_v1_t kForgeFrameHeapAliasV1 = {
    .size                  = (uint32_t)sizeof(bs_forge_frame_heap_alias_v1_t),
    .abi_version           = BS_FORGE_FRAME_HEAP_ALIAS_ABI_V1,
    .heap_plan_frame       = bs_anvil_heap_plan_frame,
    .transient_acquire_tex = bs_anvil_transient_acquire_tex,
    .transient_release_tex = bs_anvil_transient_release_tex,
    .transient_get_stats   = bs_anvil_transient_get_stats,
};

const bs_forge_frame_heap_alias_v1_t *bs_forge_frame_get_heap_alias_v1(void) {
    return &kForgeFrameHeapAliasV1;
}

static const bs_forge_frame_pass_fusion_v1_t kForgeFramePassFusionV1 = {
    .size                            = (uint32_t)sizeof(bs_forge_frame_pass_fusion_v1_t),
    .abi_version                     = BS_FORGE_FRAME_PASS_FUSION_ABI_V1,
    .plan_pass_fusion                = bs_anvil_plan_pass_fusion,
    .emit_color_attachment_map       = bs_anvil_emit_color_attachment_map,
    .stream_rec_color_attachment_map = bs_anvil_stream_rec_color_attachment_map,
    .stream_rec_pass_begin_ex        = bs_anvil_stream_rec_pass_begin_ex,
    .get_fusion_stats                = bs_anvil_get_fusion_stats,
};

const bs_forge_frame_pass_fusion_v1_t *bs_forge_frame_get_pass_fusion_v1(void) {
    return &kForgeFramePassFusionV1;
}

static const bs_forge_frame_stream_stitch_v1_t kForgeFrameStreamStitchV1 = {
    (uint32_t)sizeof(bs_forge_frame_stream_stitch_v1_t),
    BS_FORGE_FRAME_STREAM_STITCH_ABI_V1,
    bs_anvil_plan_parallel_stitch,
    bs_anvil_merge_streams_parallel,
    bs_anvil_get_stitch_stats,
};

const bs_forge_frame_stream_stitch_v1_t *bs_forge_frame_get_stream_stitch_v1(void) {
    return &kForgeFrameStreamStitchV1;
}

static const bs_forge_frame_hsr_deferred_v1_t kForgeFrameHsrDeferredV1 = {
    (uint32_t)sizeof(bs_forge_frame_hsr_deferred_v1_t),
    BS_FORGE_FRAME_HSR_DEFERRED_ABI_V1,
    bs_anvil_plan_hsr_order,
    bs_anvil_plan_deferred_fusion,
    bs_anvil_get_hsr_deferred_stats,
};

const bs_forge_frame_hsr_deferred_v1_t *bs_forge_frame_get_hsr_deferred_v1(void) {
    return &kForgeFrameHsrDeferredV1;
}

static const bs_forge_frame_upload_policy_v1_t kForgeFrameUploadPolicyV1 = {
    (uint32_t)sizeof(bs_forge_frame_upload_policy_v1_t),
    BS_FORGE_FRAME_UPLOAD_POLICY_ABI_V1,
    bs_anvil_tex_note_upload,
    bs_anvil_tex_check_cold_demote,
    bs_anvil_emit_gen_mipmaps,
    bs_anvil_stream_rec_gen_mipmaps,
    bs_anvil_emit_unpack_tex,
    bs_anvil_stream_rec_unpack_tex,
    bs_anvil_get_upload_stats,
};

const bs_forge_frame_upload_policy_v1_t *bs_forge_frame_get_upload_policy_v1(void) {
    return &kForgeFrameUploadPolicyV1;
}

struct bs_anvil *bs_forge_frame_create_anvil_v1(const bs_forge_services_v1_t *svc,
                                                void (*on_remap)(void *, uint32_t, uint32_t),
                                                void *user_ctx) {
    if (!svc) return NULL;
    const bs_forge_resource_service_v1_t *rs = bs_forge_lookup_resource_v1(svc);
    const bs_forge_frame_service_v1_t    *fs = bs_forge_lookup_frame_v1(svc);
    const bs_forge_polish_service_v1_t   *ps = bs_forge_lookup_polish_v1(svc);
    if (!rs || !fs || !fs->cmd) return NULL;

    const bs_core_cmd_contract_v1_t *cmd_in =
        (svc->lookup_service && svc->host_ctx)
            ? (const bs_core_cmd_contract_v1_t *)svc->lookup_service(svc->host_ctx, "core.cmd.v1")
            : NULL;
    bs_anvil_deps_t ad;
    (void)bs_mem_zero(NULL, &ad, sizeof(ad));
    ad.res       = rs->res;
    ad.mem_vt    = bs_core_memory_get_contract_v1();
    ad.cmd       = fs->cmd;
    ad.cmd_vt    = (cmd_in && cmd_in->size >= sizeof(*cmd_in) &&
                    cmd_in->abi_version == BS_CORE_CMD_CONTRACT_ABI_V1)
                       ? cmd_in : bs_core_cmd_get_contract_v1();
    ad.polish    = ps ? ps->polish : NULL;
    ad.polish_vt = bs_core_polish_get_contract_v1();
    ad.nibbler   = bs_forge_lookup_nibbler_v1(svc);
    ad.host_mem  = NULL;
    bs_anvil_cfg_t cfg = { on_remap, user_ctx, 0u, 0u };
    const bs_forge_temper_service_v1_t *ts = bs_forge_lookup_temper_v1(svc);
    if (ts && ts->profile) {
        cfg.max_tile_mem_bytes       = ts->profile->max_tile_mem_bytes;
        cfg.max_color_bpp_per_sample = ts->profile->max_color_bpp_per_sample;
    } else if (rs->vt && rs->vt->get_caps) {
        bs_core_caps_t caps;
        (void)bs_mem_zero(NULL, &caps, sizeof(caps));
        rs->vt->get_caps(rs->res, &caps);
        cfg.max_tile_mem_bytes       = caps.hw_scope.max_tile_mem_bytes;
        cfg.max_color_bpp_per_sample = caps.hw_scope.max_color_bpp_per_sample;
    }
    return bs_anvil_create(&ad, &cfg);
}

struct bs_tongs *bs_forge_binding_create_tongs_v1(const bs_forge_services_v1_t *svc,
                                                  const struct bs_tongs_cfg *cfg) {
    if (!svc || !cfg) return NULL;
    const bs_forge_temper_service_v1_t *ts = bs_forge_lookup_temper_v1(svc);
    if (ts && ts->profile && ts->profile->max_buffer_bytes > 0ull) {
        uint32_t frames = cfg->ring_frame_count ? cfg->ring_frame_count : 1u;
        uint64_t ring_total = 0ull, heap_total = 0ull;
        if (__builtin_mul_overflow((uint64_t)cfg->ring_bytes_per_frame, (uint64_t)frames, &ring_total) ||
            __builtin_add_overflow((uint64_t)cfg->static_total_bytes, ring_total, &heap_total) ||
            heap_total > ts->profile->max_buffer_bytes) {
            return NULL;
        }
    }
    const bs_forge_resource_service_v1_t *rs = bs_forge_lookup_resource_v1(svc);
    const bs_forge_frame_service_v1_t    *fs = bs_forge_lookup_frame_v1(svc);

    bs_tongs_deps_t td = {
        rs ? rs->res : NULL, bs_core_memory_get_contract_v1(),
        fs ? fs->cmd : NULL, bs_core_cmd_get_contract_v1(),
        bs_forge_lookup_nibbler_v1(svc), NULL
    };
    return bs_tongs_create(&td, cfg);
}

int bs_forge_shader_create_smelter_v1(const bs_forge_services_v1_t *svc,
                                      const struct bs_smelter_deps *deps,
                                      struct bs_smelter_ctx **out_smelter,
                                      struct bs_forge_shader_contract_v1 *out_vt) {
    if (!out_smelter || !out_vt) return BS_FORGE_ERR_INVALID;
    *out_smelter = NULL;
    if (bs_forge_shader_resolve_v1(out_vt) != BS_FORGE_OK) return BS_FORGE_ERR_INVALID;
    bs_smelter_deps_t eff;
    (void)bs_mem_zero(NULL, &eff, sizeof(eff));
    if (deps) {
        (void)bs_mem_copy(NULL, &eff, sizeof(eff), deps, sizeof(*deps));
    } else {
        eff.target_air_ver = BS_SMELTER_TARGET_M40_AIR28;
        eff.opt_level      = 2u;
    }
    if (!eff.nibbler && svc) eff.nibbler = bs_forge_lookup_nibbler_v1(svc);
    bs_smelter_ctx_t *sm = bs_smelter_ctx_create(&eff);
    if (!sm) return BS_FORGE_ERR_NOMEM;
    *out_smelter = sm;
    return BS_FORGE_OK;
}
