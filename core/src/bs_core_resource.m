/*
 * Blacksmith/core/src/bs_core_resource.m
 * Core Lane 2 (core_resource, boot 2): lane composition facade & pure-C23 contract tables.
 *
 * Strict one-way intra-lane DAG:
 *   bs_core_resource.m -> {bs_core_resource_heap.m, bs_core_resource_rt.m,
 *                       bs_core_resource_io.m,   bs_core_resource_assets.m,
 *                       bs_core_resource_mem.m}
 *                   -> bs_core_resource_slots.m -> bs_core_resource_formats.m + bs_core_sync.m
 */
#include "bs_core_resource_internal.h"
#include <stdio.h>

bs_core_res_t *core_resource_create(id<MTLDevice> device,
                                    id<MTL4CommandQueue> queue,
                                    bs_core_sync_t *sync,
                                    bs_nibbler_t *nibbler) {
    bs_core_res_t *res = core_res_slots_create(device, queue, sync, nibbler);
    if (!res) return NULL;
    core_res_heap_t   *heap   = core_res_heap_create();
    core_res_rt_t     *rt     = core_res_rt_create();
    core_res_io_t     *io     = core_res_io_create();
    core_res_assets_t *assets = core_res_assets_create();
    core_res_mem_t    *mem    = core_res_mem_create();
    core_res_ml_t     *ml     = core_res_ml_create();
    if (!heap || !rt || !io || !assets || !mem || !ml) {
        core_res_ml_destroy(res, ml);
        core_res_mem_destroy(res, mem);
        core_res_assets_destroy(res, assets);
        core_res_io_destroy(res, io);
        core_res_rt_destroy(res, rt);
        core_res_heap_destroy(res, heap);
        core_res_slots_destroy(res);
        return NULL;
    }
    core_res_attach_submodules(res, heap, rt, io);
    core_res_attach_assets(res, assets);
    core_res_attach_mem(res, mem);
    core_res_attach_ml(res, ml);
    core_resource_set_removed_cb(res, core_res_heap_on_removed, res);
    uint32_t extra_caps = 0u;
    core_resource_ml_populate_caps(device, &extra_caps);
    if (core_resource_io_supported(res)) extra_caps |= BS_CORE_CAP_ASYNC_IO;
    core_resource_or_cap_flags(res, extra_caps);
    return res;
}

void core_resource_destroy(bs_core_res_t *res) {
    if (!res) return;
    core_resource_reap_retired(res, UINT64_MAX);
    core_res_heap_t   *heap   = core_res_heap_sub(res);
    core_res_rt_t     *rt     = core_res_rt_sub(res);
    core_res_io_t     *io     = core_res_io_sub(res);
    core_res_assets_t *assets = core_res_assets_sub(res);
    core_res_mem_t    *mem    = core_res_mem_sub(res);
    core_res_ml_t     *ml     = core_res_ml_sub(res);
    core_resource_set_removed_cb(res, NULL, NULL);
    core_res_attach_ml(res, NULL);
    core_res_attach_mem(res, NULL);
    core_res_attach_assets(res, NULL);
    core_res_attach_submodules(res, NULL, NULL, NULL);
    core_res_ml_destroy(res, ml);
    core_res_mem_destroy(res, mem);
    core_res_assets_destroy(res, assets);
    core_res_io_destroy(res, io);
    core_res_rt_destroy(res, rt);
    core_res_heap_destroy(res, heap);
    core_res_slots_destroy(res);
}

static void core_res_vt_reap_retired(bs_core_res_t *res, uint64_t done_serial) {
    core_resource_reap_retired(res, done_serial);
    core_resource_commit_residency_if_dirty(res);
}

static void core_res_vt_get_health(const bs_core_res_t *res, bs_core_res_health_t *out) {
    if (!out) return;
    core_resource_get_health(res, out);
    if (!res) return;
    core_res_mem_telemetry_t tel;
    core_resource_mem_get_telemetry(res, &tel);
    out->internal_bufs_created  = tel.internal_bufs_created;
    out->internal_buf_bytes     = tel.internal_buf_bytes;
    out->lane_inline_cache_hits = tel.lane_inline_cache_hits;
    out->lane_ring_overflows    = tel.lane_ring_overflows;
    out->lane_uma_nocopy_blits  = tel.lane_uma_nocopy_blits;
    out->lane_uma_stage_blits   = tel.lane_uma_stage_blits;
    out->lane_uma_nocopy_rbs    = tel.lane_uma_nocopy_rbs;
}

static int core_res_vt_get_device_id(const bs_core_res_t *res, char *out_name, size_t name_cap,
                                     char *out_arch, size_t arch_cap) {
    if (out_name && name_cap > 0u) out_name[0] = '\0';
    if (out_arch && arch_cap > 0u) out_arch[0] = '\0';
    id<MTLDevice> dev = core_res_device(res);
    if (!dev) return BS_CORE_ERR_INVALID;
    @autoreleasepool {
        if (out_name && name_cap > 0u) {
            NSString *n = dev.name;
            if (n && n.UTF8String) (void)snprintf(out_name, name_cap, "%s", n.UTF8String);
        }
        if (out_arch && arch_cap > 0u) {
            if (@available(macOS 13.0, *)) {
                NSString *a = dev.architecture.name;
                if (a && a.UTF8String) (void)snprintf(out_arch, arch_cap, "%s", a.UTF8String);
            }
        }
    }
    return BS_CORE_OK;
}

static const bs_core_memory_contract_v1_t kCoreMemoryContractV1 = {
    .size                = (uint32_t)sizeof(bs_core_memory_contract_v1_t),
    .abi_version         = BS_CORE_MEMORY_CONTRACT_ABI_V1,
    .get_buf_meta        = core_res_pool_get_buf_meta,
    .get_tex_meta        = core_res_pool_get_tex_meta,
    .guard_buf_addr      = core_resource_guard_buf_addr,
    .placeholder_tex_rid = core_resource_placeholder_tex_rid,
    .commit_residency    = core_resource_commit_residency_if_dirty,
    .reap_retired        = core_res_vt_reap_retired,
    .create_buf          = core_res_assets_vt_create_buf,
    .update_buf          = core_res_assets_vt_update_buf,
    .create_tex          = core_res_assets_vt_create_tex,
    .destroy_buf         = core_res_pool_destroy_buf,
    .destroy_tex         = core_res_pool_destroy_tex,
    .create_heap         = core_res_heap_vt_create,
    .destroy_heap        = core_res_heap_vt_destroy,
    .heap_alloc_range    = core_res_heap_vt_alloc_range,
    .heap_free_range     = core_res_heap_vt_free_range,
    .heap_stats          = core_res_heap_vt_stats,
    .heap_buf_size_align = core_res_heap_vt_buf_sa,
    .heap_tex_size_align = core_res_heap_vt_tex_sa,
    .create_buf_on_heap  = core_res_heap_vt_create_buf,
    .create_tex_on_heap  = core_res_heap_vt_create_tex,
    .make_buf_aliasable  = core_res_heap_vt_make_buf_aliasable,
    .make_tex_aliasable  = core_res_heap_vt_make_tex_aliasable,
    .get_budget_usage    = core_res_mem_vt_budget_usage,
    .heap_plan_lifetimes = core_res_heap_vt_plan_lifetimes,
    .fmt_strip_srgb      = core_resource_fmt_strip_srgb,
    .heap_plan_intervals = core_res_heap_vt_plan_intervals,
};

static const bs_core_resource_contract_v1_t kCoreResourceContractV1 = {
    .size                      = (uint32_t)sizeof(bs_core_resource_contract_v1_t),
    .abi_version               = BS_CORE_RESOURCE_CONTRACT_ABI_V1,
    .get_smp_meta              = core_res_pool_get_smp_meta,
    .default_sampler_rid       = core_resource_default_sampler_rid,
    .bindless_addr             = core_resource_bindless_addr,
    .get_caps                  = core_res_slots_get_caps,
    .get_health                = core_res_vt_get_health,
    .destroy_smp               = core_res_pool_destroy_smp,
    .import_shared_buf         = core_res_assets_vt_import_shared_buf,
    .create_buf_nocopy         = core_res_assets_vt_create_buf_nocopy,
    .create_tex_from_iosurface = core_res_assets_vt_create_tex_iosurface,
    .update_tex                = core_res_assets_vt_update_tex,
    .readback_tex_cpu          = core_res_assets_vt_readback_tex_cpu,
    .create_buf_tex            = core_res_assets_vt_create_buf_tex,
    .create_tex_view           = core_res_assets_vt_create_tex_view,
    .create_smp                = core_res_assets_vt_create_smp,
    .activate_bindless         = core_res_activate_bindless_self,
    .create_view_pool          = core_res_assets_vt_create_view_pool,
    .destroy_view_pool         = core_res_assets_vt_destroy_view_pool,
    .view_pool_set_tex         = core_res_assets_vt_view_pool_set_tex,
    .view_pool_set_buf_tex     = core_res_assets_vt_view_pool_set_buf_tex,
    .view_pool_copy            = core_res_assets_vt_view_pool_copy,
    .view_pool_base_id         = core_res_assets_vt_view_pool_base_id,
    .create_rate_map           = core_res_assets_vt_create_rate_map,
    .destroy_rate_map          = core_res_assets_vt_destroy_rate_map,
    .rate_map_physical_size    = core_res_assets_vt_rate_map_phys_size,
    .rate_map_copy_params      = core_res_assets_vt_rate_map_copy_params,
    .query_sparse_tile_size    = core_res_heap_vt_query_sparse_tile,
    .create_sparse_tex          = core_res_heap_vt_create_sparse_tex,
    .create_sparse_buf          = core_res_heap_vt_create_sparse_buf,
    .update_sparse_tex_mappings = core_res_heap_vt_update_sparse_tex,
    .update_sparse_buf_mappings = core_res_heap_vt_update_sparse_buf,
    .create_as                 = core_res_rt_vt_create_as,
    .destroy_as                = core_res_rt_vt_destroy_as,
    .as_gpu_id                 = core_res_rt_vt_as_gpu_id,
    .rt_get_sizes              = core_res_rt_vt_get_sizes,
    .rt_write_instances        = core_res_rt_vt_write_instances,
    .io_open_file              = core_res_io_vt_open_file,
    .io_destroy_file           = core_res_io_vt_destroy_file,
    .io_load_buffer            = core_res_io_vt_load_buffer,
    .io_load_texture           = core_res_io_vt_load_texture,
    .io_commit_and_signal      = core_res_io_vt_commit_and_signal,
    .io_wait_idle              = core_res_io_vt_wait_idle,
    .set_uma_pool              = core_res_mem_vt_set_uma_pool,
    .uma_ptr                   = core_res_mem_vt_uma_ptr,
    .tensor_size_align         = core_res_ml_vt_tensor_sa,
    .create_tensor             = core_res_ml_vt_create_tensor,
    .destroy_tensor            = core_res_ml_vt_destroy_tensor,
    .tensor_write              = core_res_ml_vt_tensor_write,
    .tensor_read               = core_res_ml_vt_tensor_read,
    .get_device_id             = core_res_vt_get_device_id,
    .get_uma_pool              = core_res_mem_vt_get_uma_pool,
};

const bs_core_memory_contract_v1_t *bs_core_memory_get_contract_v1(void) {
    return &kCoreMemoryContractV1;
}

const bs_core_resource_contract_v1_t *bs_core_resource_get_contract_v1(void) {
    return &kCoreResourceContractV1;
}

int core_resource_apply_temper_fence(bs_core_res_t *res, const bs_temper_profile_t *profile) {
    bs_core_caps_t *caps = core_res_slots_caps_mut(res);
    if (!caps || !profile) return BS_CORE_ERR_INVALID;
    core_resource_clamp_caps_for_temper(caps, profile);
    return BS_CORE_OK;
}
