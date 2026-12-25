/*
 * Blacksmith/core/src/bs_core_resource_internal.h
 * Private intra-lane Objective-C declarations shared strictly among core_resource*.m.
 * NEVER included by .mm files, other Core lanes, Forge, Patrons, or tests.
 *
 * Strict one-way intra-lane DAG:
 *   bs_core_resource.m -> {bs_core_resource_heap.m, bs_core_resource_rt.m, bs_core_resource_io.m}
 *                   -> bs_core_resource_slots.m -> bs_core_sync.m
 */
#ifndef BS_CORE_RESOURCE_INTERNAL_H
#define BS_CORE_RESOURCE_INTERNAL_H

#include "bs_core_resource_lane.h"
#include "bs_core_sync_lane.h"
#include "bs_core_sync_pool.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct core_res_heap   core_res_heap_t;
typedef struct core_res_rt     core_res_rt_t;
typedef struct core_res_io     core_res_io_t;
typedef struct core_res_assets core_res_assets_t;
typedef struct core_res_mem    core_res_mem_t;
typedef struct core_res_ml     core_res_ml_t;

/* Layer 2.0: bs_core_resource_slots.m internal hooks */
bs_core_res_t *core_res_slots_create(id<MTLDevice> device,
                                     id<MTL4CommandQueue> queue,
                                     bs_core_sync_t *sync,
                                     bs_nibbler_t *nibbler);
void           core_res_slots_destroy(bs_core_res_t *res);
void           core_res_attach_submodules(bs_core_res_t *res,
                                          core_res_heap_t *heap,
                                          core_res_rt_t *rt,
                                          core_res_io_t *io);
void           core_res_attach_assets(bs_core_res_t *res, core_res_assets_t *assets);
void           core_res_attach_mem(bs_core_res_t *res, core_res_mem_t *mem);
void           core_res_attach_ml(bs_core_res_t *res, core_res_ml_t *ml);
int            core_res_activate_bindless_self(bs_core_res_t *res, uint32_t slot_count);

id<MTLDevice> NS_RETURNS_NOT_RETAINED        core_res_device(const bs_core_res_t *res);
id<MTL4CommandQueue> NS_RETURNS_NOT_RETAINED core_res_queue(const bs_core_res_t *res);
bs_core_sync_t                              *core_res_sync(const bs_core_res_t *res);
bs_nibbler_t                                *core_res_nibbler(const bs_core_res_t *res);
core_res_heap_t                             *core_res_heap_sub(const bs_core_res_t *res);
core_res_rt_t                               *core_res_rt_sub(const bs_core_res_t *res);
core_res_io_t                               *core_res_io_sub(const bs_core_res_t *res);
core_res_assets_t                           *core_res_assets_sub(const bs_core_res_t *res);
core_res_mem_t                              *core_res_mem_sub(const bs_core_res_t *res);
core_res_ml_t                               *core_res_ml_sub(const bs_core_res_t *res);
void core_res_get_sparse_hooks(const bs_core_res_t *res,
                               bs_lock_t **out_queue_lock,
                               core_resource_sparse_post_cb_t *out_post_cb,
                               void **out_post_ctx);
void core_res_report_zero_dim(const bs_core_res_t *res, int is_tex,
                              uint32_t w, uint32_t h, const char *op);

void core_res_slots_get_caps(const bs_core_res_t *res, bs_core_caps_t *out_caps);
bs_core_caps_t *core_res_slots_caps_mut(bs_core_res_t *res);
int  core_res_pool_get_buf_meta(const bs_core_res_t *res, bs_buf_id buf_id, bs_core_res_meta_t *out);
int  core_res_pool_get_tex_meta(const bs_core_res_t *res, bs_tex_id tex_id, bs_core_res_meta_t *out);
int  core_res_pool_get_smp_meta(const bs_core_res_t *res, bs_smp_id smp_id, bs_core_res_meta_t *out);
void core_res_pool_destroy_buf(bs_core_res_t *res, bs_buf_id buf_id, uint64_t retire_serial);
void core_res_pool_destroy_tex(bs_core_res_t *res, bs_tex_id tex_id, uint64_t retire_serial);
void core_res_pool_destroy_smp(bs_core_res_t *res, bs_smp_id smp_id, uint64_t retire_serial);

/* Layer 2.1a: bs_core_resource_heap.m */
core_res_heap_t *core_res_heap_create(void);
void             core_res_heap_destroy(bs_core_res_t *res, core_res_heap_t *h);
void             core_res_heap_on_removed(void *user_ctx, id obj);
bs_heap_id       core_res_heap_vt_create(bs_core_res_t *res, const bs_core_heap_desc_t *desc);
void             core_res_heap_vt_destroy(bs_core_res_t *res, bs_heap_id heap_id, uint64_t retire_serial);
int              core_res_heap_vt_alloc_range(bs_core_res_t *res, bs_heap_id heap_id,
                                              uint64_t byte_size, uint64_t align,
                                              bs_core_heap_alloc_t *out_alloc);
int              core_res_heap_vt_free_range(bs_core_res_t *res, bs_heap_id heap_id,
                                             const bs_core_heap_alloc_t *alloc);
int              core_res_heap_vt_stats(const bs_core_res_t *res, bs_heap_id heap_id,
                                        bs_core_heap_stats_t *out_stats);
int              core_res_heap_vt_buf_sa(const bs_core_res_t *res, uint64_t byte_size,
                                         uint32_t storage_mode, bs_core_size_align_t *out_sa);
int              core_res_heap_vt_tex_sa(const bs_core_res_t *res, const bs_core_texture_desc_t *desc,
                                         uint32_t storage_mode, bs_core_size_align_t *out_sa);
bs_buf_id        core_res_heap_vt_create_buf(bs_core_res_t *res, bs_heap_id heap_id,
                                             uint64_t heap_offset, uint64_t byte_size,
                                             const void *init_data, uint32_t init_len);
bs_tex_id        core_res_heap_vt_create_tex(bs_core_res_t *res, bs_heap_id heap_id,
                                             uint64_t heap_offset, const bs_core_texture_desc_t *desc);
int              core_res_heap_vt_make_buf_aliasable(const bs_core_res_t *res, bs_buf_id buf_id);
int              core_res_heap_vt_make_tex_aliasable(const bs_core_res_t *res, bs_tex_id tex_id);
int              core_res_heap_vt_plan_lifetimes(const bs_polish_pfx_heap_req_t *reqs,
                                                 uint32_t count,
                                                 bs_polish_pfx_heap_plan_t *out_plan);
int              core_res_heap_vt_plan_intervals(const bs_core_heap_interval_t *reqs,
                                                 uint32_t count, uint64_t *out_offsets,
                                                 uint8_t *out_aliases, uint64_t *out_total_bytes,
                                                 uint32_t *out_aliased_count);
uint32_t         core_resource_fmt_strip_srgb(uint32_t mtl_fmt);
int              core_res_heap_vt_query_sparse_tile(const bs_core_res_t *res, uint32_t pixel_format,
                                                    uint32_t sample_count, uint32_t sparse_page_size,
                                                    bs_core_sparse_tile_info_t *out_info);
bs_tex_id        core_res_heap_vt_create_sparse_tex(bs_core_res_t *res,
                                                    const bs_core_sparse_texture_desc_t *desc);
bs_buf_id        core_res_heap_vt_create_sparse_buf(bs_core_res_t *res,
                                                    const bs_core_sparse_buffer_desc_t *desc);
int              core_res_heap_vt_update_sparse_tex(bs_core_res_t *res, bs_tex_id tex_id,
                                                    bs_heap_id heap_id,
                                                    const bs_core_sparse_tex_op_t *ops,
                                                    uint32_t op_count);
int              core_res_heap_vt_update_sparse_buf(bs_core_res_t *res, bs_buf_id buf_id,
                                                    bs_heap_id heap_id,
                                                    const bs_core_sparse_buf_op_t *ops,
                                                    uint32_t op_count);

/* Layer 2.1b: bs_core_resource_rt.m */
core_res_rt_t *core_res_rt_create(void);
void           core_res_rt_destroy(bs_core_res_t *res, core_res_rt_t *rt);
bs_as_id       core_res_rt_vt_create_as(bs_core_res_t *res, uint64_t byte_size);
void           core_res_rt_vt_destroy_as(bs_core_res_t *res, bs_as_id as_id, uint64_t retire_serial);
uint64_t       core_res_rt_vt_as_gpu_id(const bs_core_res_t *res, bs_as_id as_id);
int            core_res_rt_vt_get_sizes(const bs_core_res_t *res, const bs_core_rt_build_ids_t *desc,
                                        bs_core_rt_as_sizes_t *out_sizes);
int            core_res_rt_vt_write_instances(const bs_core_res_t *res, bs_buf_id dst_buf,
                                              uint64_t byte_offset,
                                              const bs_core_rt_instance_ids_t *instances,
                                              uint32_t count);

/* Layer 2.1c: bs_core_resource_io.m */
core_res_io_t *core_res_io_create(void);
void           core_res_io_destroy(bs_core_res_t *res, core_res_io_t *io);
bs_io_file_id  core_res_io_vt_open_file(bs_core_res_t *res, const char *path);
void           core_res_io_vt_destroy_file(bs_core_res_t *res, bs_io_file_id file_id, uint64_t retire_serial);
int            core_res_io_vt_load_buffer(bs_core_res_t *res, bs_io_file_id file_id,
                                          uint64_t file_offset, bs_buf_id dst_buf,
                                          uint64_t dst_offset, uint64_t byte_size);
int            core_res_io_vt_load_texture(bs_core_res_t *res, bs_io_file_id file_id,
                                           bs_tex_id dst_tex,
                                           const bs_core_io_load_tex_t *desc);
int            core_res_io_vt_commit_and_signal(bs_core_res_t *res, bs_event_id event_id, uint64_t signal_value);
int            core_res_io_vt_wait_idle(bs_core_res_t *res, uint32_t timeout_ms);

/* Layer 2.1d: bs_core_resource_assets.m */
core_res_assets_t *core_res_assets_create(void);
void               core_res_assets_destroy(bs_core_res_t *res, core_res_assets_t *assets);
bs_buf_id          core_res_assets_vt_create_buf(bs_core_res_t *res, uint64_t byte_size,
                                                 const void *init_data, uint32_t init_len);
int                core_res_assets_vt_update_buf(bs_core_res_t *res, bs_buf_id buf_id,
                                                 uint32_t dst_offset, const void *src_data,
                                                 uint32_t byte_size);
bs_tex_id          core_res_assets_vt_create_tex(bs_core_res_t *res,
                                                 const bs_core_texture_desc_t *desc);
bs_buf_id          core_res_assets_vt_import_shared_buf(bs_core_res_t *res, const char *path,
                                                        uint64_t byte_size, uint32_t unlink_fd);
bs_buf_id          core_res_assets_vt_create_buf_nocopy(bs_core_res_t *res, void *host_ptr,
                                                        uint64_t byte_size);
bs_tex_id          core_res_assets_vt_create_tex_iosurface(bs_core_res_t *res,
                                                           const bs_core_texture_desc_t *desc,
                                                           void *iosurface_ref);
int                core_res_assets_vt_update_tex(bs_core_res_t *res, bs_tex_id tex_id,
                                                 const bs_core_upload_tex_desc_t *desc,
                                                 const void *src_data, uint32_t byte_size);
int                core_res_assets_vt_readback_tex_cpu(const bs_core_res_t *res, bs_tex_id tex_id,
                                                       uint32_t w, uint32_t h,
                                                       uint32_t bytes_per_row,
                                                       void *dst, uint32_t dst_len);
bs_tex_id          core_res_assets_vt_create_buf_tex(bs_core_res_t *res, bs_buf_id buf_id,
                                                     const bs_core_buf_tex_desc_t *desc);
bs_tex_id          core_res_assets_vt_create_tex_view(bs_core_res_t *res, bs_tex_id parent_id,
                                                      const bs_core_tex_view_desc_t *desc);
bs_smp_id          core_res_assets_vt_create_smp(bs_core_res_t *res,
                                                 const bs_core_sampler_desc_t *desc);
bs_view_pool_id    core_res_assets_vt_create_view_pool(bs_core_res_t *res, uint32_t view_count);
void               core_res_assets_vt_destroy_view_pool(bs_core_res_t *res,
                                                        bs_view_pool_id pool_id,
                                                        uint64_t retire_serial);
int                core_res_assets_vt_view_pool_set_tex(bs_core_res_t *res,
                                                        bs_view_pool_id pool_id,
                                                        bs_tex_id tex_id,
                                                        const bs_core_view_pool_tex_desc_t *desc,
                                                        uint64_t *out_rid);
int                core_res_assets_vt_view_pool_set_buf_tex(bs_core_res_t *res,
                                                            bs_view_pool_id pool_id,
                                                            bs_buf_id buf_id,
                                                            const bs_core_view_pool_buf_tex_desc_t *desc,
                                                            uint64_t *out_rid);
int                core_res_assets_vt_view_pool_copy(bs_core_res_t *res,
                                                     bs_view_pool_id dst_id, uint32_t dst_index,
                                                     bs_view_pool_id src_id, uint32_t src_index,
                                                     uint32_t count);
int                core_res_assets_vt_view_pool_base_id(const bs_core_res_t *res,
                                                        bs_view_pool_id pool_id,
                                                        uint64_t *out_base_id);
bs_rate_map_id     core_res_assets_vt_create_rate_map(bs_core_res_t *res,
                                                      const bs_core_rate_map_desc_t *desc);
void               core_res_assets_vt_destroy_rate_map(bs_core_res_t *res,
                                                       bs_rate_map_id rm_id,
                                                       uint64_t retire_serial);
int                core_res_assets_vt_rate_map_phys_size(const bs_core_res_t *res,
                                                         bs_rate_map_id rm_id, uint32_t layer,
                                                         uint32_t *out_w, uint32_t *out_h,
                                                         bs_core_size_align_t *out_sa);
int                core_res_assets_vt_rate_map_copy_params(const bs_core_res_t *res,
                                                           bs_rate_map_id rm_id,
                                                           bs_buf_id dst_buf,
                                                           uint64_t byte_offset);

/* Layer 2.1e: bs_core_resource_mem.m */
core_res_mem_t *core_res_mem_create(void);
void            core_res_mem_destroy(bs_core_res_t *res, core_res_mem_t *mem);
void            core_res_mem_vt_budget_usage(const bs_core_res_t *res,
                                             uint64_t *out_budget, uint64_t *out_usage);
void            core_res_mem_vt_set_uma_pool(bs_core_res_t *res,
                                             const uint8_t *base, uint32_t byte_len);
const void     *core_res_mem_vt_get_uma_pool(const bs_core_res_t *res, uint32_t *out_bytes);
const void     *core_res_mem_vt_uma_ptr(const bs_core_res_t *res,
                                        uint32_t offset, uint32_t length);

/* Layer 2.1f: bs_core_resource_ml.m */
core_res_ml_t *core_res_ml_create(void);
void           core_res_ml_destroy(bs_core_res_t *res, core_res_ml_t *ml);
int            core_res_ml_vt_tensor_sa(const bs_core_res_t *res,
                                        const bs_core_tensor_desc_t *desc,
                                        bs_core_size_align_t *out_sa);
bs_tensor_id   core_res_ml_vt_create_tensor(bs_core_res_t *res,
                                            const bs_core_tensor_desc_t *desc,
                                            bs_buf_id backing_buf);
void           core_res_ml_vt_destroy_tensor(bs_core_res_t *res, bs_tensor_id tid,
                                             uint64_t retire_serial);
int            core_res_ml_vt_tensor_write(bs_core_res_t *res, bs_tensor_id tid,
                                           const void *src, const int64_t *strides_or_null);
int            core_res_ml_vt_tensor_read(const bs_core_res_t *res, bs_tensor_id tid,
                                          void *dst, const int64_t *strides_or_null);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_RESOURCE_INTERNAL_H */
