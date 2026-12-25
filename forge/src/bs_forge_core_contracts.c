/*
 * Blacksmith/forge/src/bs_forge_core_contracts.c
 * Direct A -> B Forge-to-Core Contract Resolvers (Rev 25 Kinds 5, 6 & 10:
 * forge_resource, forge_sync, forge_display, forge_polish).
 *
 * Kept strictly independent of Spine boxes (Smelter, Tongs, Anvil) so Core-only
 * Forge tests and hosts link libbs_forge.a + libbs_core.a without pulling Spine archives.
 * Resolves each const-table once at boot/create time straight into Core — ZERO wrappers,
 * ZERO per-call lookup, ZERO mutable globals.
 */
#include "bs_forge_display_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_polish_contract.h"
#include "bs_forge_pso_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_shader_contract.h"
#include "bs_forge_sync_contract.h"
#include "bs_forge_internal.h"
#include "bs_bellows_mem_ops.h"
#include "bs_core_command_contract.h"
#include "bs_core_display_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"
#include "bs_core_resource_contract.h"
#include "bs_core_shader_contract.h"
#include "bs_core_sync_contract.h"

int bs_forge_sync_resolve_v1(bs_forge_sync_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    const bs_core_sync_contract_v1_t *sc = bs_core_sync_get_contract_v1();
    if (!sc || sc->abi_version != BS_CORE_SYNC_CONTRACT_ABI_V1) return BS_FORGE_ERR_INVALID;

    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size             = (uint32_t)sizeof(*out);
    out->abi_version      = BS_FORGE_SYNC_CONTRACT_ABI_V1;
    out->poll_done        = sc->poll_done;
    out->done_serial      = sc->done_serial;
    out->submitted_serial = sc->submitted_serial;
    out->wait_frame       = sc->wait_frame;
    out->wait_compute     = sc->wait_compute;
    out->wait_idle        = sc->wait_idle;
    out->request_stop     = sc->request_stop;
    out->create_event     = sc->create_event;
    out->destroy_event    = sc->destroy_event;
    out->event_signal_cpu = sc->event_signal_cpu;
    out->event_wait_cpu   = sc->event_wait_cpu;
    out->event_value      = sc->event_value;
    out->get_stats        = sc->get_stats;
    return BS_FORGE_OK;
}

int bs_forge_display_resolve_v1(bs_forge_display_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    const bs_core_display_contract_v1_t *dc = bs_core_display_get_contract_v1();
    if (!dc || dc->abi_version != BS_CORE_DISPLAY_CONTRACT_ABI_V1) return BS_FORGE_ERR_INVALID;

    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size                     = (uint32_t)sizeof(*out);
    out->abi_version              = BS_FORGE_DISPLAY_CONTRACT_ABI_V1;
    out->resize_layer             = dc->resize_layer;
    out->present_flip             = dc->present_flip;
    out->present_copy             = dc->present_copy;
    out->commit_encoders          = dc->commit_encoders;
    out->commit_on_queue          = dc->commit_on_queue;
    out->queue_signal_event       = dc->queue_signal_event;
    out->queue_wait_event         = dc->queue_wait_event;
    out->pump_overlay_metal_layer = dc->pump_overlay_metal_layer;
    out->get_live_perf            = dc->get_live_perf;
    out->reset_live_perf          = dc->reset_live_perf;
    out->capture_begin            = dc->capture_begin;
    out->capture_end              = dc->capture_end;
    out->inspect_texture          = dc->inspect_texture;
    out->snapshot_texture         = dc->snapshot_texture;
    out->drain_probe              = dc->drain_probe;
    out->drain_present            = dc->drain_present;
    return BS_FORGE_OK;
}

int bs_forge_polish_resolve_v1(bs_forge_polish_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    const bs_core_polish_contract_v1_t *pc = bs_core_polish_get_contract_v1();
    if (!pc || pc->abi_version != BS_CORE_POLISH_CONTRACT_ABI_V1) return BS_FORGE_ERR_INVALID;

    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size                = (uint32_t)sizeof(*out);
    out->abi_version         = BS_FORGE_POLISH_CONTRACT_ABI_V1;
    out->fx_get_caps         = pc->fx_get_caps;
    out->fx_create           = pc->fx_create;
    out->fx_destroy          = pc->fx_destroy;
    out->calc_render_size    = pc->calc_render_size;
    out->jitter_phase_count  = pc->jitter_phase_count;
    out->halton_jitter       = pc->halton_jitter;
    out->mip_bias                     = pc->mip_bias;
    out->normalize_fx_encode          = pc->normalize_fx_encode;
    out->pfx_plan_heap_lifetimes      = pc->pfx_plan_heap_lifetimes;
    out->pfx_plan_frame               = pc->pfx_plan_frame;
    out->pfx_register_stage           = pc->pfx_register_stage;
    out->pfx_unregister_stage         = pc->pfx_unregister_stage;
    out->pfx_set_stage_enabled        = pc->pfx_set_stage_enabled;
    out->pfx_update_stage_params      = pc->pfx_update_stage_params;
    out->pfx_upload_lut3d             = pc->pfx_upload_lut3d;
    out->pfx_destroy_lut3d            = pc->pfx_destroy_lut3d;
    out->pfx_register_custom_point_op = pc->pfx_register_custom_point_op;
    out->pfx_configure_stage          = pc->pfx_configure_stage;
    out->pfx_load_cube_lut_text       = pc->pfx_load_cube_lut_text;
    out->pfx_set_lut_enabled          = pc->pfx_set_lut_enabled;
    out->pfx_get_cas_state            = pc->pfx_get_cas_state;
    out->pfx_set_owner_cas            = pc->pfx_set_owner_cas;
    out->pfx_set_user_bypass          = pc->pfx_set_user_bypass;
    out->pfx_get_user_bypass          = pc->pfx_get_user_bypass;
    out->pfx_get_stats                = pc->pfx_get_stats;
    return BS_FORGE_OK;
}

static void resolve_resource_mem_ops(bs_forge_resource_contract_v1_t *out,
                                     const bs_core_memory_contract_v1_t *mc) {
    out->get_buf_meta        = mc->get_buf_meta;
    out->get_tex_meta        = mc->get_tex_meta;
    out->guard_buf_addr      = mc->guard_buf_addr;
    out->placeholder_tex_rid = mc->placeholder_tex_rid;
    out->commit_residency    = mc->commit_residency;
    out->reap_retired        = mc->reap_retired;
    out->create_buf          = mc->create_buf;
    out->update_buf          = mc->update_buf;
    out->create_tex          = mc->create_tex;
    out->destroy_buf         = mc->destroy_buf;
    out->destroy_tex         = mc->destroy_tex;
    out->create_heap         = mc->create_heap;
    out->destroy_heap        = mc->destroy_heap;
    out->heap_alloc_range    = mc->heap_alloc_range;
    out->heap_free_range     = mc->heap_free_range;
    out->heap_stats          = mc->heap_stats;
    out->heap_buf_size_align = mc->heap_buf_size_align;
    out->heap_tex_size_align = mc->heap_tex_size_align;
    out->create_buf_on_heap  = mc->create_buf_on_heap;
    out->create_tex_on_heap  = mc->create_tex_on_heap;
    out->make_buf_aliasable  = mc->make_buf_aliasable;
    out->make_tex_aliasable  = mc->make_tex_aliasable;
    out->get_budget_usage    = mc->get_budget_usage;
    out->heap_plan_lifetimes = mc->heap_plan_lifetimes;
    out->fmt_strip_srgb      = mc->fmt_strip_srgb;
}

static void resolve_resource_ext_ops(bs_forge_resource_contract_v1_t *out,
                                     const bs_core_resource_contract_v1_t *rc) {
    out->get_smp_meta               = rc->get_smp_meta;
    out->default_sampler_rid        = rc->default_sampler_rid;
    out->bindless_addr              = rc->bindless_addr;
    out->get_caps                   = rc->get_caps;
    out->get_health                 = rc->get_health;
    out->destroy_smp                = rc->destroy_smp;
    out->import_shared_buf          = rc->import_shared_buf;
    out->create_buf_nocopy          = rc->create_buf_nocopy;
    out->create_tex_from_iosurface  = rc->create_tex_from_iosurface;
    out->update_tex                 = rc->update_tex;
    out->readback_tex_cpu           = rc->readback_tex_cpu;
    out->create_buf_tex             = rc->create_buf_tex;
    out->create_tex_view            = rc->create_tex_view;
    out->create_smp                 = rc->create_smp;
    out->activate_bindless          = rc->activate_bindless;
    out->create_view_pool           = rc->create_view_pool;
    out->destroy_view_pool          = rc->destroy_view_pool;
    out->view_pool_set_tex          = rc->view_pool_set_tex;
    out->view_pool_set_buf_tex      = rc->view_pool_set_buf_tex;
    out->view_pool_copy             = rc->view_pool_copy;
    out->view_pool_base_id          = rc->view_pool_base_id;
    out->create_rate_map            = rc->create_rate_map;
    out->destroy_rate_map           = rc->destroy_rate_map;
    out->rate_map_physical_size     = rc->rate_map_physical_size;
    out->rate_map_copy_params       = rc->rate_map_copy_params;
    out->query_sparse_tile_size     = rc->query_sparse_tile_size;
    out->create_sparse_tex          = rc->create_sparse_tex;
    out->create_sparse_buf          = rc->create_sparse_buf;
    out->update_sparse_tex_mappings = rc->update_sparse_tex_mappings;
    out->update_sparse_buf_mappings = rc->update_sparse_buf_mappings;
    out->create_as                  = rc->create_as;
    out->destroy_as                 = rc->destroy_as;
    out->as_gpu_id                  = rc->as_gpu_id;
    out->rt_get_sizes               = rc->rt_get_sizes;
    out->rt_write_instances         = rc->rt_write_instances;
    out->io_open_file               = rc->io_open_file;
    out->io_destroy_file            = rc->io_destroy_file;
    out->io_load_buffer             = rc->io_load_buffer;
    out->io_load_texture            = rc->io_load_texture;
    out->io_commit_and_signal       = rc->io_commit_and_signal;
    out->io_wait_idle               = rc->io_wait_idle;
    out->set_uma_pool               = rc->set_uma_pool;
    out->uma_ptr                    = rc->uma_ptr;
    out->tensor_size_align          = rc->tensor_size_align;
    out->create_tensor              = rc->create_tensor;
    out->destroy_tensor             = rc->destroy_tensor;
    out->tensor_write               = rc->tensor_write;
    out->tensor_read                = rc->tensor_read;
    out->get_uma_pool               = rc->get_uma_pool;
}

int bs_forge_resource_resolve_v1(bs_forge_resource_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    const bs_core_memory_contract_v1_t *mc = bs_core_memory_get_contract_v1();
    const bs_core_resource_contract_v1_t *rc = bs_core_resource_get_contract_v1();
    if (!mc || mc->abi_version != BS_CORE_MEMORY_CONTRACT_ABI_V1 ||
        !rc || rc->abi_version != BS_CORE_RESOURCE_CONTRACT_ABI_V1) {
        return BS_FORGE_ERR_INVALID;
    }

    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size        = (uint32_t)sizeof(*out);
    out->abi_version = BS_FORGE_RESOURCE_CONTRACT_ABI_V1;
    resolve_resource_mem_ops(out, mc);
    resolve_resource_ext_ops(out, rc);
    return BS_FORGE_OK;
}

int bs_forge_pso_resolve_v1(bs_forge_pso_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    const bs_core_shader_contract_v1_t *sh = bs_core_shader_get_contract_v1();
    if (!sh || sh->abi_version != BS_CORE_SHADER_CONTRACT_ABI_V1) return BS_FORGE_ERR_INVALID;

    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size                       = (uint32_t)sizeof(*out);
    out->abi_version                = BS_FORGE_PSO_CONTRACT_ABI_V1;
    out->submit_pso                 = sh->submit_pso;
    out->submit_mesh_pso            = sh->submit_mesh_pso;
    out->submit_cpso                = sh->submit_cpso;
    out->destroy_pso                = sh->destroy_pso;
    out->destroy_cpso               = sh->destroy_cpso;
    out->is_pso_ready               = sh->is_pso_ready;
    out->is_cpso_ready              = sh->is_cpso_ready;
    out->fail_pso                   = sh->fail_pso;
    out->fail_cpso                  = sh->fail_cpso;
    out->drain_compiled             = sh->drain_compiled;
    out->flush_compiles             = sh->flush_compiles;
    out->cpso_max_threads           = sh->cpso_max_threads;
    out->create_ds                  = sh->create_ds;
    out->destroy_ds                 = sh->destroy_ds;
    out->compile_bin_func           = sh->compile_bin_func;
    out->destroy_bin_func           = sh->destroy_bin_func;
    out->is_bin_func_ready          = sh->is_bin_func_ready;
    out->create_linked_pso          = sh->create_linked_pso;
    out->create_linked_cpso         = sh->create_linked_cpso;
    out->create_stitched_pso        = sh->create_stitched_pso;
    out->create_tile_pso            = sh->create_tile_pso;
    out->destroy_tile_pso           = sh->destroy_tile_pso;
    out->is_tile_pso_ready          = sh->is_tile_pso_ready;
    out->create_multiview_pso       = sh->create_multiview_pso;
    out->create_vft                 = sh->create_vft;
    out->destroy_vft                = sh->destroy_vft;
    out->create_ift                 = sh->create_ift;
    out->destroy_ift                = sh->destroy_ift;
    out->install_ml_pso             = sh->install_ml_pso;
    out->destroy_ml_pso             = sh->destroy_ml_pso;
    out->ml_pso_intermediates_bytes = sh->ml_pso_intermediates_bytes;
    return BS_FORGE_OK;
}

int bs_forge_shader_resolve_core_v1(bs_forge_shader_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    const bs_core_shader_contract_v1_t *sh = bs_core_shader_get_contract_v1();
    if (!sh || sh->abi_version != BS_CORE_SHADER_CONTRACT_ABI_V1) return BS_FORGE_ERR_INVALID;

    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size              = (uint32_t)sizeof(*out);
    out->abi_version       = BS_FORGE_SHADER_CONTRACT_ABI_V1;
    out->set_shader_log_cb = sh->set_shader_log_cb;
    out->get_build_stats   = sh->get_build_stats;
    out->submit_lib        = sh->submit_lib;
    out->destroy_lib       = sh->destroy_lib;
    out->is_lib_ready      = sh->is_lib_ready;
    out->drain_compiled    = sh->drain_compiled;
    out->flush_compiles    = sh->flush_compiles;
    return BS_FORGE_OK;
}

int bs_forge_frame_resolve_core_v1(bs_forge_frame_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    const bs_core_cmd_contract_v1_t *cc = bs_core_cmd_get_contract_v1();
    if (!cc || cc->abi_version != BS_CORE_CMD_CONTRACT_ABI_V1) return BS_FORGE_ERR_INVALID;

    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size                         = (uint32_t)sizeof(*out);
    out->abi_version                  = BS_FORGE_FRAME_CONTRACT_ABI_V1;
    out->cmd_get_stats                = cc->get_stats;
    out->enc_create                   = cc->enc_create;
    out->enc_destroy                  = cc->enc_destroy;
    out->enc_primary                  = cc->enc_primary;
    out->enc_begin                    = cc->enc_begin;
    out->enc_end                      = cc->enc_end;
    out->enc_get_receipts             = cc->enc_get_receipts;
    out->enc_set_pso                  = cc->enc_set_pso;
    out->enc_set_ds                   = cc->enc_set_ds;
    out->enc_set_arg                  = cc->enc_set_arg;
    out->enc_set_inline_bytes         = cc->enc_set_inline_bytes;
    out->upload_texture               = cc->upload_texture;
    out->enc_draw                     = cc->enc_draw;
    out->enc_draw_indexed             = cc->enc_draw_indexed;
    out->enc_draw_indirect            = cc->enc_draw_indirect;
    out->enc_draw_mesh                = cc->enc_draw_mesh;
    out->enc_draw_mesh_indirect       = cc->enc_draw_mesh_indirect;
    out->enc_set_viewport_scissor     = cc->enc_set_viewport_scissor;
    out->enc_set_viewports_scissors   = cc->enc_set_viewports_scissors;
    out->enc_set_raster_state         = cc->enc_set_raster_state;
    out->enc_set_visibility_mode      = cc->enc_set_visibility_mode;
    out->enc_set_vertex_amplification = cc->enc_set_vertex_amplification;
    out->enc_set_color_attachment_map = cc->enc_set_color_attachment_map;
    out->enc_dispatch                 = cc->enc_dispatch;
    out->enc_dispatch_indirect        = cc->enc_dispatch_indirect;
    out->enc_rt_build_as              = cc->enc_rt_build_as;
    out->enc_rt_refit_as              = cc->enc_rt_refit_as;
    out->enc_rt_copy_as               = cc->enc_rt_copy_as;
    out->enc_rt_write_compacted_size  = cc->enc_rt_write_compacted_size;
    out->enc_rt_compact_as            = cc->enc_rt_compact_as;
    out->enc_dispatch_ml              = cc->enc_dispatch_ml;
    out->readback_texture             = cc->readback_texture;
    out->readback_buffer              = cc->readback_buffer;
    out->enc_profile_frame            = cc->enc_profile_frame;
    return BS_FORGE_OK;
}
