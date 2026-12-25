/*
 * Blacksmith/core/src/bs_core_resource_lane.h
 * Core-private Objective-C interface for Core Lane 2 (core_resource, boot 2).
 *
 * Consumed strictly by higher Core lanes (.m / unconverted .mm) and the
 * composition root (bs_core.mm today, Shopkeep later). Pure C23/Objective-C
 * declarations (zero C++) with explicit ARC/MRC ownership annotations so both
 * -fno-objc-arc .m and -fobjc-arc .mm files can include it safely.
 */
#ifndef BS_CORE_RESOURCE_LANE_H
#define BS_CORE_RESOURCE_LANE_H

#include "bs_core_resource_contract.h"
#include "bs_core_sync_contract.h"
#include "bs_abi_temper.h"
#include "bs_nibbler.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*core_resource_removed_cb_t)(void *user_ctx, id obj);
typedef void (*core_resource_zero_dim_cb_t)(void *user_ctx, int is_tex,
                                            uint32_t w, uint32_t h, const char *op);

/* Boot / teardown (called by composition root immediately after core_sync_create) */
bs_core_res_t *core_resource_create(id<MTLDevice> device,
                                    id<MTL4CommandQueue> queue,
                                    bs_core_sync_t *sync,
                                    bs_nibbler_t *nibbler);
void           core_resource_destroy(bs_core_res_t *res);
void           core_resource_set_removed_cb(bs_core_res_t *res,
                                            core_resource_removed_cb_t cb,
                                            void *user_ctx);
void           core_resource_set_zero_dim_cb(bs_core_res_t *res,
                                             core_resource_zero_dim_cb_t cb,
                                             void *user_ctx);
void           core_resource_or_cap_flags(bs_core_res_t *res, uint32_t flags);
int            core_resource_apply_temper_fence(bs_core_res_t *res,
                                                const bs_temper_profile_t *profile);

/* Guard pack, bindless table, and residency identity */
uint64_t    core_resource_guard_buf_addr(const bs_core_res_t *res);
uint64_t    core_resource_guard_buf_len(const bs_core_res_t *res);
uint64_t    core_resource_placeholder_tex_rid(const bs_core_res_t *res);
uint64_t    core_resource_default_sampler_rid(const bs_core_res_t *res);
uint64_t    core_resource_bindless_addr(const bs_core_res_t *res);
int         core_resource_bindless_is_active(const bs_core_res_t *res);
const void *core_resource_residency_token(const bs_core_res_t *res);

/* Single-owner MTLResidencySet & core_sync-keyed deferred retire queue */
void core_resource_add_residency(bs_core_res_t *res, id<MTLAllocation> alloc);
void core_resource_remove_residency(bs_core_res_t *res, id<MTLAllocation> alloc);
void core_resource_attach_queue(bs_core_res_t *res, id<MTL4CommandQueue> queue);
void core_resource_detach_queue(bs_core_res_t *res, id<MTL4CommandQueue> queue);
void core_resource_commit_residency_if_dirty(bs_core_res_t *res);
void core_resource_retire_obj(bs_core_res_t *res,
                              id obj,
                              uint32_t slot_kind,
                              uint32_t slot,
                              uint32_t gen,
                              uint64_t retire_serial);
void core_resource_reap_retired(bs_core_res_t *res, uint64_t done_serial);

/* Slot lifecycle accounting hooks (shared by Option A pools and legacy .mm bridge) */
int      core_resource_prepare_obj(bs_core_res_t *res, uint32_t slot_kind, id new_obj);
void     core_resource_abort_prepare(bs_core_res_t *res,
                                     uint32_t slot_kind,
                                     id new_obj,
                                     int added_residency);
void     core_resource_commit_install(bs_core_res_t *res,
                                      uint32_t slot_kind,
                                      uint32_t slot,
                                      uint32_t new_gen,
                                      id new_obj,
                                      id old_obj,
                                      uint32_t old_gen);
void     core_resource_retire_destroyed(bs_core_res_t *res,
                                        uint32_t slot_kind,
                                        uint32_t slot,
                                        uint32_t gen,
                                        id obj,
                                        uint64_t retire_serial);
void     core_resource_release_on_teardown(bs_core_res_t *res, uint32_t slot_kind, id obj);
void     core_resource_note_live_obj(bs_core_res_t *res);
void     core_resource_get_health(const bs_core_res_t *res, bs_core_res_health_t *out);
void     core_resource_scan_live_ranges(const bs_core_res_t *res,
                                        uint32_t first_slot[20],
                                        uint32_t last_slot[20]);

/* Option A C23 resource handle pools (buffers, textures, samplers) */
bs_buf_id core_resource_install_buf(bs_core_res_t *res, id<MTLBuffer> buf);
bs_tex_id core_resource_install_tex(bs_core_res_t *res, id<MTLTexture> tex);
bs_smp_id core_resource_install_smp(bs_core_res_t *res, id<MTLSamplerState> smp);
id<MTLBuffer> NS_RETURNS_RETAINED       core_resource_copy_buf(const bs_core_res_t *res, bs_buf_id buf_id);
id<MTLBuffer> NS_RETURNS_RETAINED       core_resource_copy_buf_mapped(const bs_core_res_t *res,
                                                                      bs_buf_id buf_id,
                                                                      void **out_cpu,
                                                                      uint64_t *out_len);
id<MTLTexture> NS_RETURNS_RETAINED      core_resource_copy_tex(const bs_core_res_t *res, bs_tex_id tex_id);
id<MTLSamplerState> NS_RETURNS_RETAINED core_resource_copy_smp(const bs_core_res_t *res, bs_smp_id smp_id);
void core_resource_tex_set_view_parent(bs_core_res_t *res, bs_tex_id view_id, bs_tex_id parent_id);
void core_resource_tex_mark_written(bs_core_res_t *res, bs_tex_id tex_id);
void core_resource_tex_mark_shader_write(bs_core_res_t *res, bs_tex_id tex_id, uint8_t flags);
int  core_resource_tex_is_written(const bs_core_res_t *res, uint8_t flags, uint32_t opt_parent_slot);
void core_resource_buf_mark_written(bs_core_res_t *res, bs_buf_id buf_id);
int  core_resource_tex_swap_backing(bs_core_res_t *res, bs_tex_id tex_id,
                                    id<MTLTexture> expected_tex, id<MTLTexture> replacement_tex);
int  core_resource_tex_try_claim_probe(bs_core_res_t *res, bs_tex_id tex_id);
int  core_resource_next_written_tex(bs_core_res_t *res, uint32_t *cursor, bs_tex_id *out_tex_id);

/* Metal pixel-format facts & texture descriptor builder (single source of truth in core_resource) */
MTLTextureUsage core_resource_map_tex_usage(uint32_t usage_flags, MTLPixelFormat fmt);
MTLTextureDescriptor * NS_RETURNS_RETAINED core_resource_new_tex_desc(
    const bs_core_texture_desc_t *desc,
    int override_storage,
    MTLStorageMode forced_storage,
    MTLHazardTrackingMode hazard_mode,
    uint32_t hw_features,
    int *out_is_memoryless);
int      core_resource_fmt_supports_lossy(MTLPixelFormat fmt);
uint32_t core_resource_tex_slice_count(id<MTLTexture> tex, uint32_t mip);
uint64_t core_resource_tex_est_bytes(MTLTextureDescriptor *td);
uint8_t  core_resource_map_mtl_fmt_dtype(MTLPixelFormat fmt);
int      core_resource_fmt_is_integer(MTLPixelFormat fmt);
int      core_resource_fmt_is_ieee_float(MTLPixelFormat fmt);
void     core_resource_fmt_block_info(MTLPixelFormat fmt,
                                      uint32_t *out_block_bytes,
                                      uint32_t *out_block_w,
                                      uint32_t *out_block_h);
int      core_resource_fmt_is_rgb_texbuf_only(MTLPixelFormat fmt);
int      core_resource_fmt_supports_texbuf_read(MTLPixelFormat fmt, uint32_t cap_flags);
int      core_resource_fmt_supports_texbuf_write(MTLPixelFormat fmt);
uint8_t  core_resource_map_mtl_tex_kind(MTLTextureType tex_type);
void    *core_resource_buf_contents(id<MTLBuffer> buf);
void     core_resource_populate_hw_scope(id<MTLDevice> dev, bs_core_caps_t *caps);
void     core_resource_clamp_caps_for_temper(bs_core_caps_t *caps,
                                             const bs_temper_profile_t *p);
int      core_resource_tex_dims_fit(const bs_core_hw_scope_t *hs,
                                    const bs_core_texture_desc_t *desc,
                                    uint32_t *out_limit);

/* Heaps, placed allocations, aliasing, and sparse resources (bs_core_resource_heap.m) */
typedef void (*core_resource_sparse_post_cb_t)(void *user_ctx);
void core_resource_set_sparse_hooks(bs_core_res_t *res,
                                    bs_lock_t *queue_lock,
                                    core_resource_sparse_post_cb_t post_cb,
                                    void *post_ctx);
id<MTLHeap> NS_RETURNS_RETAINED core_resource_copy_heap(const bs_core_res_t *res, bs_heap_id heap_id);
int core_resource_update_sparse_tex_mappings(bs_core_res_t *res,
                                             id<MTLTexture> tex,
                                             bs_heap_id heap_id,
                                             const bs_core_sparse_tex_op_t *ops,
                                             uint32_t op_count,
                                             bs_lock_t *queue_lock,
                                             core_resource_sparse_post_cb_t post_cb,
                                             void *post_ctx);
int core_resource_update_sparse_buf_mappings(bs_core_res_t *res,
                                             id<MTLBuffer> buf,
                                             bs_heap_id heap_id,
                                             const bs_core_sparse_buf_op_t *ops,
                                             uint32_t op_count,
                                             bs_lock_t *queue_lock,
                                             core_resource_sparse_post_cb_t post_cb,
                                             void *post_ctx);

/* Hardware Ray Tracing acceleration structures (bs_core_resource_rt.m) */
typedef id<MTLBuffer> NS_RETURNS_RETAINED (*core_resource_buf_lookup_cb_t)(void *user_ctx,
                                                                           uint32_t slot,
                                                                           uint32_t gen);
typedef bs_as_id (*core_resource_as_resolve_cb_t)(void *user_ctx, uint32_t slot, uint32_t gen);
id<MTLAccelerationStructure> NS_RETURNS_RETAINED core_resource_copy_as(const bs_core_res_t *res,
                                                                       bs_as_id as_id);
MTL4AccelerationStructureDescriptor * NS_RETURNS_RETAINED core_resource_rt_new_mtl4_desc_ids(
    const bs_core_res_t *res,
    const bs_core_rt_build_ids_t *desc,
    int for_sizes_only);
MTL4AccelerationStructureDescriptor * NS_RETURNS_RETAINED core_resource_rt_new_mtl4_desc(
    const bs_core_res_t *res,
    const bs_core_rt_build_desc_t *desc,
    int for_sizes_only,
    core_resource_buf_lookup_cb_t buf_cb,
    void *cb_ctx);
int core_resource_rt_get_sizes(const bs_core_res_t *res,
                               const bs_core_rt_build_desc_t *desc,
                               core_resource_buf_lookup_cb_t buf_cb,
                               void *cb_ctx,
                               bs_core_rt_as_sizes_t *out_sizes);
int core_resource_rt_write_instances(const bs_core_res_t *res,
                                     void *dst_cpu,
                                     uint64_t dst_len,
                                     uint64_t byte_offset,
                                     const bs_core_rt_instance_t *instances,
                                     uint32_t count,
                                     core_resource_as_resolve_cb_t as_cb,
                                     void *cb_ctx);

/* Direct Async Storage IO (bs_core_resource_io.m) */
int core_resource_io_supported(const bs_core_res_t *res);
int core_resource_io_load_buffer(bs_core_res_t *res,
                                 bs_io_file_id file_id,
                                 uint64_t file_offset,
                                 id<MTLBuffer> dst_buf,
                                 uint64_t dst_offset,
                                 uint64_t byte_size);
int core_resource_io_load_texture(bs_core_res_t *res,
                                  bs_io_file_id file_id,
                                  const bs_core_io_load_tex_t *desc,
                                  id<MTLTexture> dst_tex);

/* VRS Rate Maps (bs_core_resource_assets.m) */
id<MTLRasterizationRateMap> NS_RETURNS_RETAINED core_resource_copy_rate_map(
    const bs_core_res_t *res, bs_rate_map_id rm_id);

/* Apple M5 Neural Accelerator Tensors (bs_core_resource_ml.m) */
void core_resource_ml_populate_caps(id<MTLDevice> device, uint32_t *io_cap_flags);
id<MTLTensor> NS_RETURNS_RETAINED core_resource_copy_tensor(const bs_core_res_t *res,
                                                            bs_tensor_id tid);

/* Staging Ring Lanes, UMA No-Copy, Internal Metal Buffers & Telemetry (bs_core_resource_mem.m) */
typedef struct core_res_staging_lane core_res_staging_lane_t;

typedef struct core_res_staging_slice {
    __unsafe_unretained id<MTLBuffer> buf;
    uint8_t                          *cpu_ptr;
    uint64_t                          gpu_addr;
    uint32_t                          offset;
    uint8_t                           is_uma_nocopy;
    uint8_t                           is_overflow;
} core_res_staging_slice_t;

typedef struct core_res_staging_stats {
    uint64_t uma_nocopy_blits;
    uint64_t uma_stage_blits;
    uint64_t uma_nocopy_rbs;
    uint64_t ring_allocs;
    uint64_t ring_overflows;
    uint64_t inline_cache_hits;
} core_res_staging_stats_t;

#ifndef BS_CORE_RES_MEM_TELEMETRY_T_DEFINED
#define BS_CORE_RES_MEM_TELEMETRY_T_DEFINED
typedef struct core_res_mem_telemetry {
    uint64_t internal_bufs_created;
    uint64_t internal_buf_bytes;
    uint64_t lane_inline_cache_hits;
    uint64_t lane_ring_overflows;
    uint64_t lane_uma_nocopy_blits;
    uint64_t lane_uma_stage_blits;
    uint64_t lane_uma_nocopy_rbs;
} core_res_mem_telemetry_t;
#endif

void core_resource_mem_get_telemetry(const bs_core_res_t *res, core_res_mem_telemetry_t *out);
void core_resource_mem_clear_uma_if_eq(bs_core_res_t *res, const uint8_t *base);
id<MTLBuffer> NS_RETURNS_RETAINED core_resource_mem_alloc_mtl_buf(bs_core_res_t *res,
                                                                  uint64_t bytes,
                                                                  MTLResourceOptions opts,
                                                                  int add_residency);
void core_resource_mem_free_mtl_buf(bs_core_res_t *res, id<MTLBuffer> buf, int remove_residency);
id<MTLTexture> NS_RETURNS_RETAINED core_resource_alloc_mtl_tex(bs_core_res_t *res,
                                                               MTLTextureDescriptor *desc);
id<MTLTexture> NS_RETURNS_RETAINED core_resource_wrap_iosurface_mtl_tex(bs_core_res_t *res,
                                                                        MTLTextureDescriptor *desc,
                                                                        void *iosurface_ref,
                                                                        uint32_t plane);

core_res_staging_lane_t *core_resource_mem_lane_create(bs_core_res_t *res);
void                     core_resource_mem_lane_destroy(core_res_staging_lane_t *lane);
void                     core_resource_mem_lane_reset_slice(core_res_staging_lane_t *lane,
                                                            uint32_t slice_idx);
int                      core_resource_mem_lane_alloc(core_res_staging_lane_t *lane,
                                                      uint32_t slice_idx, uint32_t bytes,
                                                      uint32_t align,
                                                      core_res_staging_slice_t *out);
int                      core_resource_mem_lane_alloc_inline(core_res_staging_lane_t *lane,
                                                             uint32_t slice_idx,
                                                             const void *data, uint32_t bytes,
                                                             core_res_staging_slice_t *out);
int                      core_resource_mem_lane_stage_upload(core_res_staging_lane_t *lane,
                                                             uint32_t slice_idx,
                                                             const void *src, uint32_t bytes,
                                                             uint32_t align,
                                                             core_res_staging_slice_t *out);
int                      core_resource_mem_lane_stage_copy(core_res_staging_lane_t *lane,
                                                           uint32_t slice_idx,
                                                           const void *src, uint32_t bytes,
                                                           uint32_t align,
                                                           core_res_staging_slice_t *out);
int                      core_resource_mem_lane_stage_uma_offset(core_res_staging_lane_t *lane,
                                                                 uint32_t slice_idx,
                                                                 uint32_t uma_offset,
                                                                 uint32_t bytes, uint32_t align,
                                                                 core_res_staging_slice_t *out);
int                      core_resource_mem_lane_acquire_uma_dst(core_res_staging_lane_t *lane,
                                                                uint32_t uma_offset,
                                                                uint32_t bytes, uint32_t min_align,
                                                                core_res_staging_slice_t *out);
id<MTLBuffer> NS_RETURNS_NOT_RETAINED core_resource_mem_lane_acquire_readback(
    core_res_staging_lane_t *lane, uint32_t min_bytes);
void                     core_resource_mem_lane_get_stats(const core_res_staging_lane_t *lane,
                                                          core_res_staging_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_RESOURCE_LANE_H */
