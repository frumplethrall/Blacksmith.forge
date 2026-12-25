/*
 * Blacksmith/core/src/bs_core_command.m
 * Core Lane 4 (core_command), Layer 4.4: plain Objective-C (-std=c23 -fno-objc-arc)
 * Lane lifecycle (core_cmd_create / core_cmd_destroy) and pure-C23 const contract
 * vtable (bs_core_cmd_get_contract_v1).
 *
 * Strictly calls downward into bs_core_command_pass.m and bs_core_command_enc.m (zero cycles).
 */
#include "bs_core_command_internal.h"

bs_core_cmd_t *core_cmd_create(id<MTLDevice> device, id<MTL4CommandQueue> queue,
                               bs_core_sync_t *sync, bs_core_res_t *res,
                               bs_core_shader_t *shader, bs_nibbler_t *nibbler,
                               const core_cmd_cfg_t *cfg,
                               const core_cmd_drawable_ops_t *dops) {
    if (!device || !queue || !sync || !res || !shader) return NULL;
    bs_core_cmd_t *cmd = (bs_core_cmd_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*cmd));
    if (!cmd) return NULL;
    cmd->cb_gate = core_cmd_cb_gate_create(cmd);
    if (!cmd->cb_gate) {
        bs_mem_host_free(NULL, cmd);
        return NULL;
    }
    cmd->device         = [device retain];
    cmd->queue          = [queue retain];
    cmd->sync           = sync;
    cmd->res            = res;
    cmd->shader         = shader;
    cmd->nibbler        = nibbler;
    cmd->cfg_lock       = (bs_lock_t)BS_LOCK_INIT;
    cmd->tex_bind_epoch = 1u;
    if (cfg)  (void)bs_mem_copy(NULL, &cmd->cfg,  sizeof(cmd->cfg),  cfg,  sizeof(*cfg));
    if (dops) (void)bs_mem_copy(NULL, &cmd->dops, sizeof(cmd->dops), dops, sizeof(*dops));
    return cmd;
}

void core_cmd_set_drawable_ops(bs_core_cmd_t *cmd, const core_cmd_drawable_ops_t *dops) {
    if (!cmd) return;
    if (dops) (void)bs_mem_copy(NULL, &cmd->dops, sizeof(cmd->dops), dops, sizeof(*dops));
    else      (void)bs_mem_zero(NULL, &cmd->dops, sizeof(cmd->dops));
}

void core_cmd_set_primary_enc(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *primary) {
    if (cmd) cmd->primary_enc = primary;
}

bs_core_cmd_enc_t *core_cmd_primary_enc(const bs_core_cmd_t *cmd) {
    return cmd ? cmd->primary_enc : NULL;
}

void core_cmd_bump_tex_epoch(bs_core_cmd_t *cmd) {
    if (cmd) (void)__atomic_fetch_add(&cmd->tex_bind_epoch, 1u, __ATOMIC_RELEASE);
}

void core_cmd_apply_temper_fence(bs_core_cmd_t *cmd, uint32_t cap_flags,
                                 const bs_core_hw_scope_t *hw_scope) {
    if (!cmd) return;
    __atomic_store_n(&cmd->cfg.cap_flags, cap_flags, __ATOMIC_RELEASE);
    if (hw_scope) {
        bs_lock_lock(&cmd->cfg_lock);
        (void)bs_mem_copy(NULL, &cmd->cfg.hw_scope, sizeof(cmd->cfg.hw_scope),
                          hw_scope, sizeof(*hw_scope));
        bs_lock_unlock(&cmd->cfg_lock);
    }
}

void core_cmd_destroy(bs_core_cmd_t *cmd) {
    if (!cmd) return;
    core_cmd_cb_gate_close(cmd->cb_gate);
    core_cmd_cb_gate_release(cmd->cb_gate);
    cmd->cb_gate     = NULL;
    cmd->primary_enc = NULL;
    @autoreleasepool {
        [cmd->queue release];
        [cmd->device release];
        cmd->queue  = nil;
        cmd->device = nil;
    }
    bs_mem_host_free(NULL, cmd);
}

static void core_cmd_vt_get_stats(const bs_core_cmd_t *cmd, bs_core_cmd_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!cmd) return;
    if (cmd->cfg.stat_draws_encoded)     out->draws_encoded              = __atomic_load_n(cmd->cfg.stat_draws_encoded, __ATOMIC_ACQUIRE);
    if (cmd->cfg.stat_passes_opened)     out->passes_opened              = __atomic_load_n(cmd->cfg.stat_passes_opened, __ATOMIC_ACQUIRE);
    if (cmd->cfg.stat_passes_coalesced)  out->passes_coalesced           = __atomic_load_n(cmd->cfg.stat_passes_coalesced, __ATOMIC_ACQUIRE);
    if (cmd->cfg.stat_drops_no_pso)      out->draws_dropped_no_pso       = __atomic_load_n(cmd->cfg.stat_drops_no_pso, __ATOMIC_ACQUIRE);
    if (cmd->cfg.stat_drops_no_cpso)     out->dispatches_dropped_no_cpso = __atomic_load_n(cmd->cfg.stat_drops_no_cpso, __ATOMIC_ACQUIRE);
    if (cmd->cfg.stat_standin_fallbacks) out->standin_fallbacks          = __atomic_load_n(cmd->cfg.stat_standin_fallbacks, __ATOMIC_ACQUIRE);
}

static const bs_core_cmd_contract_v1_t kCoreCmdContractV1 = {
    .size                         = (uint32_t)sizeof(bs_core_cmd_contract_v1_t),
    .abi_version                  = BS_CORE_CMD_CONTRACT_ABI_V1,
    .get_stats                    = core_cmd_vt_get_stats,
    .enc_create                   = core_cmd_enc_create,
    .enc_destroy                  = core_cmd_enc_destroy,
    .enc_primary                  = core_cmd_primary_enc,
    .enc_begin                    = core_cmd_enc_begin,
    .enc_end                      = core_cmd_enc_end,
    .enc_get_receipts             = core_cmd_enc_get_receipts,
    .enc_begin_pass               = core_cmd_pass_begin,
    .enc_end_pass                 = core_cmd_enc_end_pass,
    .enc_set_pso                  = core_cmd_enc_set_pso,
    .enc_set_ds                   = core_cmd_enc_set_ds,
    .enc_set_arg                  = core_cmd_enc_set_arg,
    .enc_set_inline_bytes         = core_cmd_enc_set_inline_bytes,
    .upload_texture               = core_cmd_upload_texture,
    .enc_draw                     = core_cmd_enc_draw,
    .enc_draw_indexed             = core_cmd_enc_draw_indexed,
    .enc_draw_indirect            = core_cmd_enc_draw_indirect,
    .enc_draw_mesh                = core_cmd_enc_draw_mesh,
    .enc_draw_mesh_indirect       = core_cmd_enc_draw_mesh_indirect,
    .write_argbuf                 = core_cmd_write_argbuf,
    .enc_set_viewport_scissor     = core_cmd_enc_set_viewport_scissor,
    .enc_set_viewports_scissors   = core_cmd_enc_set_viewports_scissors,
    .enc_set_raster_state         = core_cmd_enc_set_raster_state,
    .enc_set_visibility_mode      = core_cmd_enc_set_visibility_mode,
    .enc_set_vertex_amplification = core_cmd_enc_set_vertex_amplification,
    .enc_set_color_attachment_map = core_cmd_enc_set_color_attachment_map,
    .enc_set_tile_pso             = core_cmd_enc_set_tile_pso,
    .enc_set_tile_threadgroup_mem = core_cmd_enc_set_tile_threadgroup_mem,
    .enc_dispatch_tile            = core_cmd_enc_dispatch_tile,
    .enc_get_tile_size            = core_cmd_enc_get_tile_size,
    .enc_barrier                  = core_cmd_enc_barrier,
    .enc_stage_barrier            = core_cmd_enc_stage_barrier,
    .enc_intrapass_barrier        = core_cmd_enc_intrapass_barrier,
    .enc_producer_barrier         = core_cmd_enc_producer_barrier,
    .enc_dispatch                 = core_cmd_enc_dispatch,
    .enc_dispatch_indirect        = core_cmd_enc_dispatch_indirect,
    .enc_blit_copy                = core_cmd_enc_blit_copy,
    .enc_upload_buffer            = core_cmd_enc_upload_buffer,
    .enc_copy_tex_bounce          = core_cmd_enc_copy_tex_bounce,
    .enc_rt_build_as              = core_cmd_enc_rt_build_as_ids,
    .enc_rt_refit_as              = core_cmd_enc_rt_refit_as_ids,
    .enc_rt_copy_as               = core_cmd_enc_rt_copy_as,
    .enc_rt_write_compacted_size  = core_cmd_enc_rt_write_compacted_size,
    .enc_rt_compact_as            = core_cmd_enc_rt_compact_as,
    .enc_dispatch_ml              = core_cmd_enc_dispatch_ml,
    .readback_texture             = core_cmd_readback_texture,
    .readback_buffer              = core_cmd_readback_buffer,
    .enc_profile_frame            = core_cmd_enc_profile_frame,
    .enc_gen_mipmaps              = core_cmd_enc_gen_mipmaps,
};

const bs_core_cmd_contract_v1_t *bs_core_cmd_get_contract_v1(void) {
    return &kCoreCmdContractV1;
}
