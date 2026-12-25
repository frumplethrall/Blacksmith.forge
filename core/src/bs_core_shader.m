/*
 * Blacksmith/core/src/bs_core_shader.m
 * Core Lane 3 (core_shader): lane composition facade & pure-C23 contract table.
 *
 * Strict one-way intra-lane DAG:
 *   bs_core_shader.m -> {bs_core_shader_pool.m, bs_core_shader_ext.m}
 *                 -> {bs_core_shader_slots.m, bs_core_shader_jobs.m, bs_core_shader_build.m, bs_core_shader_ring.m}
 *                 -> bs_core_shader_reflect.m -> core_resource + core_sync
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_mem_ops.h"

static void core_shader_vt_get_build_stats(const bs_core_shader_t *sh,
                                           bs_core_shader_build_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!sh) return;
    core_shader_build_fill_stats(sh->build, out);
    core_shader_jobs_fill_stats(sh->jobs, out);
    core_shader_pool_add_fail_stats(sh->pool, out);
}

bs_core_shader_t *core_shader_create(id<MTLDevice> device,
                                     bs_core_res_t *res,
                                     bs_nibbler_t *nibbler,
                                     const core_shader_cfg_t *cfg) {
    if (!device || !res) return NULL;
    bs_core_shader_t *sh = (bs_core_shader_t *)bs_mem_host_calloc(
        NULL, 1u, sizeof(struct bs_core_shader));
    if (!sh) return NULL;
    sh->device          = [device retain];
    sh->res             = res;
    sh->nibbler         = nibbler;
    sh->pso_cache_epoch = cfg ? cfg->pso_cache_epoch : 0u;
    sh->hw_scope_lock   = (bs_lock_t)BS_LOCK_INIT;
    if (cfg) (void)bs_mem_copy(NULL, &sh->hw_scope, sizeof(sh->hw_scope),
                               &cfg->hw_scope, sizeof(cfg->hw_scope));
    sh->build           = core_shader_build_create(device, nibbler, cfg);
    sh->jobs            = sh->build
        ? core_shader_jobs_create(cfg ? (int)cfg->no_specialize : 0,
                                  cfg ? (int)cfg->pso_timing : 0)
        : NULL;
    sh->slots           = sh->jobs  ? core_shader_slots_create(res) : NULL;
    sh->ext             = sh->slots ? core_shader_ext_create(device, res) : NULL;
    sh->pool            = sh->ext   ? core_shader_pool_create(sh, cfg) : NULL;
    if (!sh->build || !sh->jobs || !sh->slots || !sh->ext || !sh->pool) {
        core_shader_destroy(sh);
        return NULL;
    }
    return sh;
}

void core_shader_apply_temper_fence(bs_core_shader_t *sh, const bs_temper_profile_t *profile) {
    if (!sh || !profile) return;
    if (sh->res) {
        bs_core_caps_t caps;
        (void)bs_mem_zero(NULL, &caps, sizeof(caps));
        bs_core_resource_get_contract_v1()->get_caps(sh->res, &caps);
        bs_lock_lock(&sh->hw_scope_lock);
        (void)bs_mem_copy(NULL, &sh->hw_scope, sizeof(sh->hw_scope),
                          &caps.hw_scope, sizeof(caps.hw_scope));
        bs_lock_unlock(&sh->hw_scope_lock);
    }
    if (sh->pool) core_shader_pool_apply_temper(sh->pool, profile);
}

void core_shader_shutdown_pool(bs_core_shader_t *sh) {
    if (!sh) return;
    core_shader_pool_shutdown(sh);
}

void core_shader_destroy(bs_core_shader_t *sh) {
    if (!sh) return;
    core_shader_pool_shutdown(sh);
    core_shader_pool_t  *p  = sh->pool;
    core_shader_ext_t   *ex = sh->ext;
    core_shader_slots_t *st = sh->slots;
    core_shader_jobs_t  *j  = sh->jobs;
    core_shader_build_t *b  = sh->build;
    sh->pool    = NULL;
    sh->ext     = NULL;
    sh->slots   = NULL;
    sh->jobs    = NULL;
    sh->build   = NULL;
    sh->nibbler = NULL;
    core_shader_pool_destroy(p);
    core_shader_ext_destroy(ex);
    core_shader_slots_destroy(st);
    core_shader_jobs_destroy(j);
    core_shader_build_destroy(b);
    [sh->device release];
    sh->device = nil;
    bs_mem_host_free(NULL, sh);
}

static const bs_core_shader_contract_v1_t kCoreShaderContractV1 = {
    .size                 = (uint32_t)sizeof(bs_core_shader_contract_v1_t),
    .abi_version          = BS_CORE_SHADER_CONTRACT_ABI_V1,
    .set_shader_log_cb    = core_shader_build_vt_set_log_cb,
    .get_build_stats      = core_shader_vt_get_build_stats,
    .submit_lib           = core_shader_pool_vt_submit_lib,
    .submit_pso           = core_shader_pool_vt_submit_pso,
    .submit_mesh_pso      = core_shader_pool_vt_submit_mesh_pso,
    .submit_cpso          = core_shader_pool_vt_submit_cpso,
    .destroy_lib          = core_shader_slots_vt_destroy_lib,
    .destroy_pso          = core_shader_slots_vt_destroy_pso,
    .destroy_cpso         = core_shader_slots_vt_destroy_cpso,
    .is_lib_ready         = core_shader_slots_vt_is_lib_ready,
    .is_pso_ready         = core_shader_slots_vt_is_pso_ready,
    .is_cpso_ready        = core_shader_slots_vt_is_cpso_ready,
    .fail_pso             = core_shader_pool_vt_fail_pso,
    .fail_cpso            = core_shader_pool_vt_fail_cpso,
    .drain_compiled       = core_shader_pool_vt_drain_compiled,
    .flush_compiles       = core_shader_pool_vt_flush_compiles,
    .cpso_max_threads     = core_shader_slots_vt_cpso_max_threads,
    .note_present         = core_shader_pool_vt_note_present,
    .request_stop         = core_shader_pool_vt_request_stop,
    .create_ds            = core_shader_ext_vt_create_ds,
    .destroy_ds           = core_shader_ext_vt_destroy_ds,
    .compile_bin_func     = core_shader_ext_vt_compile_bin_func,
    .destroy_bin_func     = core_shader_ext_vt_destroy_bin_func,
    .is_bin_func_ready    = core_shader_ext_vt_is_bin_func_ready,
    .create_linked_pso    = core_shader_ext_vt_create_linked_pso,
    .create_linked_cpso   = core_shader_ext_vt_create_linked_cpso,
    .create_stitched_pso  = core_shader_ext_vt_create_stitched_pso,
    .create_tile_pso      = core_shader_ext_vt_create_tile_pso,
    .destroy_tile_pso     = core_shader_ext_vt_destroy_tile_pso,
    .is_tile_pso_ready    = core_shader_ext_vt_is_tile_pso_ready,
    .create_multiview_pso = core_shader_ext_vt_create_multiview_pso,
    .create_vft           = core_shader_ext_vt_create_vft,
    .destroy_vft          = core_shader_ext_vt_destroy_vft,
    .create_ift                 = core_shader_ext_vt_create_ift,
    .destroy_ift                = core_shader_ext_vt_destroy_ift,
    .install_ml_pso             = core_shader_ext_vt_install_ml_pso,
    .destroy_ml_pso             = core_shader_ext_vt_destroy_ml_pso,
    .ml_pso_intermediates_bytes = core_shader_ext_vt_ml_pso_inter_bytes,
};

const bs_core_shader_contract_v1_t *bs_core_shader_get_contract_v1(void) {
    return &kCoreShaderContractV1;
}
