/*
 * Blacksmith/forge/contract/bs_forge_resource_contract.h
 * Forge Doorway: forge_resource -> core_resource direct A -> B (Rev 25 Kind 5).
 *
 * Pure-C23 const function-pointer table resolving once at boot/create time
 * straight into Core Lane 2 (core_resource) — Patrons' sole GPU-memory path.
 * Combines the base memory/heap/meta ops (core_memory_contract) and the full
 * resource ops (core_resource_contract) into one flat const doorway — ZERO
 * Spine hop, ZERO forwarding wrappers, ZERO per-call lookup.
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, or Core internal headers.
 */
#ifndef BS_FORGE_RESOURCE_CONTRACT_H
#define BS_FORGE_RESOURCE_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_abi_polish_types.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_RESOURCE_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_RESOURCE_V1      "forge.resource.v1"

struct bs_core_res;

typedef struct bs_forge_resource_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Direct A -> B base memory, handle metadata, residency, heaps & lifetime planning */
    int        (*get_buf_meta)(const struct bs_core_res *res, bs_buf_id buf_id,
                               bs_core_res_meta_t *out);
    int        (*get_tex_meta)(const struct bs_core_res *res, bs_tex_id tex_id,
                               bs_core_res_meta_t *out);
    uint64_t   (*guard_buf_addr)(const struct bs_core_res *res);
    uint64_t   (*placeholder_tex_rid)(const struct bs_core_res *res);
    void       (*commit_residency)(struct bs_core_res *res);
    void       (*reap_retired)(struct bs_core_res *res, uint64_t done_serial);
    bs_buf_id  (*create_buf)(struct bs_core_res *res, uint64_t byte_size,
                             const void *init_data, uint32_t init_len);
    int        (*update_buf)(struct bs_core_res *res, bs_buf_id buf_id, uint32_t dst_offset,
                             const void *src_data, uint32_t byte_size);
    bs_tex_id  (*create_tex)(struct bs_core_res *res, const bs_core_texture_desc_t *desc);
    void       (*destroy_buf)(struct bs_core_res *res, bs_buf_id buf_id, uint64_t retire_serial);
    void       (*destroy_tex)(struct bs_core_res *res, bs_tex_id tex_id, uint64_t retire_serial);

    bs_heap_id (*create_heap)(struct bs_core_res *res, const bs_core_heap_desc_t *desc);
    void       (*destroy_heap)(struct bs_core_res *res, bs_heap_id heap_id, uint64_t retire_serial);
    int        (*heap_alloc_range)(struct bs_core_res *res, bs_heap_id heap_id,
                                   uint64_t byte_size, uint64_t align,
                                   bs_core_heap_alloc_t *out_alloc);
    int        (*heap_free_range)(struct bs_core_res *res, bs_heap_id heap_id,
                                  const bs_core_heap_alloc_t *alloc);
    int        (*heap_stats)(const struct bs_core_res *res, bs_heap_id heap_id,
                             bs_core_heap_stats_t *out_stats);
    int        (*heap_buf_size_align)(const struct bs_core_res *res, uint64_t byte_size,
                                      uint32_t storage_mode, bs_core_size_align_t *out_sa);
    int        (*heap_tex_size_align)(const struct bs_core_res *res,
                                      const bs_core_texture_desc_t *desc,
                                      uint32_t storage_mode, bs_core_size_align_t *out_sa);
    bs_buf_id  (*create_buf_on_heap)(struct bs_core_res *res, bs_heap_id heap_id,
                                     uint64_t heap_offset, uint64_t byte_size,
                                     const void *init_data, uint32_t init_len);
    bs_tex_id  (*create_tex_on_heap)(struct bs_core_res *res, bs_heap_id heap_id,
                                     uint64_t heap_offset, const bs_core_texture_desc_t *desc);
    int        (*make_buf_aliasable)(const struct bs_core_res *res, bs_buf_id buf_id);
    int        (*make_tex_aliasable)(const struct bs_core_res *res, bs_tex_id tex_id);
    void       (*get_budget_usage)(const struct bs_core_res *res,
                                   uint64_t *out_budget, uint64_t *out_usage);
    int        (*heap_plan_lifetimes)(const bs_polish_pfx_heap_req_t *reqs, uint32_t count,
                                      bs_polish_pfx_heap_plan_t *out_plan);
    uint32_t   (*fmt_strip_srgb)(uint32_t mtl_fmt);

    /* Direct A -> B full resource ops: IOSurface, views, samplers, bindless, sparse, RT, IO, ML */
    int        (*get_smp_meta)(const struct bs_core_res *res, bs_smp_id smp_id,
                               bs_core_res_meta_t *out);
    uint64_t   (*default_sampler_rid)(const struct bs_core_res *res);
    uint64_t   (*bindless_addr)(const struct bs_core_res *res);
    void       (*get_caps)(const struct bs_core_res *res, bs_core_caps_t *out_caps);
    void       (*get_health)(const struct bs_core_res *res, bs_core_res_health_t *out);
    void       (*destroy_smp)(struct bs_core_res *res, bs_smp_id smp_id, uint64_t retire_serial);

    bs_buf_id  (*import_shared_buf)(struct bs_core_res *res, const char *path,
                                    uint64_t byte_size, uint32_t unlink_fd);
    bs_buf_id  (*create_buf_nocopy)(struct bs_core_res *res, void *host_ptr, uint64_t byte_size);
    bs_tex_id  (*create_tex_from_iosurface)(struct bs_core_res *res,
                                            const bs_core_texture_desc_t *desc,
                                            void *iosurface_ref);
    int        (*update_tex)(struct bs_core_res *res, bs_tex_id tex_id,
                             const bs_core_upload_tex_desc_t *desc,
                             const void *src_data, uint32_t byte_size);
    int        (*readback_tex_cpu)(const struct bs_core_res *res, bs_tex_id tex_id,
                                   uint32_t w, uint32_t h, uint32_t bytes_per_row,
                                   void *dst, uint32_t dst_len);
    bs_tex_id  (*create_buf_tex)(struct bs_core_res *res, bs_buf_id buf_id,
                                 const bs_core_buf_tex_desc_t *desc);
    bs_tex_id  (*create_tex_view)(struct bs_core_res *res, bs_tex_id parent_id,
                                  const bs_core_tex_view_desc_t *desc);
    bs_smp_id  (*create_smp)(struct bs_core_res *res, const bs_core_sampler_desc_t *desc);
    int        (*activate_bindless)(struct bs_core_res *res, uint32_t slot_count);

    bs_view_pool_id (*create_view_pool)(struct bs_core_res *res, uint32_t view_count);
    void            (*destroy_view_pool)(struct bs_core_res *res, bs_view_pool_id pool_id,
                                         uint64_t retire_serial);
    int             (*view_pool_set_tex)(struct bs_core_res *res, bs_view_pool_id pool_id,
                                         bs_tex_id tex_id,
                                         const bs_core_view_pool_tex_desc_t *desc,
                                         uint64_t *out_rid);
    int             (*view_pool_set_buf_tex)(struct bs_core_res *res, bs_view_pool_id pool_id,
                                             bs_buf_id buf_id,
                                             const bs_core_view_pool_buf_tex_desc_t *desc,
                                             uint64_t *out_rid);
    int             (*view_pool_copy)(struct bs_core_res *res,
                                      bs_view_pool_id dst_id, uint32_t dst_index,
                                      bs_view_pool_id src_id, uint32_t src_index,
                                      uint32_t count);
    int             (*view_pool_base_id)(const struct bs_core_res *res, bs_view_pool_id pool_id,
                                         uint64_t *out_base_id);

    bs_rate_map_id  (*create_rate_map)(struct bs_core_res *res,
                                       const bs_core_rate_map_desc_t *desc);
    void            (*destroy_rate_map)(struct bs_core_res *res, bs_rate_map_id rm_id,
                                        uint64_t retire_serial);
    int             (*rate_map_physical_size)(const struct bs_core_res *res, bs_rate_map_id rm_id,
                                              uint32_t layer, uint32_t *out_w, uint32_t *out_h,
                                              bs_core_size_align_t *out_sa);
    int             (*rate_map_copy_params)(const struct bs_core_res *res, bs_rate_map_id rm_id,
                                            bs_buf_id dst_buf, uint64_t byte_offset);

    int           (*query_sparse_tile_size)(const struct bs_core_res *res, uint32_t pixel_format,
                                            uint32_t sample_count, uint32_t sparse_page_size,
                                            bs_core_sparse_tile_info_t *out_info);
    bs_tex_id     (*create_sparse_tex)(struct bs_core_res *res,
                                       const bs_core_sparse_texture_desc_t *desc);
    bs_buf_id     (*create_sparse_buf)(struct bs_core_res *res,
                                       const bs_core_sparse_buffer_desc_t *desc);
    int           (*update_sparse_tex_mappings)(struct bs_core_res *res, bs_tex_id tex_id,
                                                bs_heap_id heap_id,
                                                const bs_core_sparse_tex_op_t *ops,
                                                uint32_t op_count);
    int           (*update_sparse_buf_mappings)(struct bs_core_res *res, bs_buf_id buf_id,
                                                bs_heap_id heap_id,
                                                const bs_core_sparse_buf_op_t *ops,
                                                uint32_t op_count);

    bs_as_id      (*create_as)(struct bs_core_res *res, uint64_t byte_size);
    void          (*destroy_as)(struct bs_core_res *res, bs_as_id as_id, uint64_t retire_serial);
    uint64_t      (*as_gpu_id)(const struct bs_core_res *res, bs_as_id as_id);
    int           (*rt_get_sizes)(const struct bs_core_res *res, const bs_core_rt_build_ids_t *desc,
                                  bs_core_rt_as_sizes_t *out_sizes);
    int           (*rt_write_instances)(const struct bs_core_res *res, bs_buf_id dst_buf,
                                        uint64_t byte_offset,
                                        const bs_core_rt_instance_ids_t *instances, uint32_t count);

    bs_io_file_id (*io_open_file)(struct bs_core_res *res, const char *path);
    void          (*io_destroy_file)(struct bs_core_res *res, bs_io_file_id file_id,
                                     uint64_t retire_serial);
    int           (*io_load_buffer)(struct bs_core_res *res, bs_io_file_id file_id,
                                    uint64_t file_offset, bs_buf_id dst_buf,
                                    uint64_t dst_offset, uint64_t byte_size);
    int           (*io_load_texture)(struct bs_core_res *res, bs_io_file_id file_id,
                                     bs_tex_id dst_tex, const bs_core_io_load_tex_t *desc);
    int           (*io_commit_and_signal)(struct bs_core_res *res, bs_event_id event_id,
                                          uint64_t signal_value);
    int           (*io_wait_idle)(struct bs_core_res *res, uint32_t timeout_ms);

    void          (*set_uma_pool)(struct bs_core_res *res, const uint8_t *base, uint32_t byte_len);
    const void   *(*uma_ptr)(const struct bs_core_res *res, uint32_t offset, uint32_t length);

    int           (*tensor_size_align)(const struct bs_core_res *res,
                                       const bs_core_tensor_desc_t *desc,
                                       bs_core_size_align_t *out_sa);
    bs_tensor_id  (*create_tensor)(struct bs_core_res *res, const bs_core_tensor_desc_t *desc,
                                   bs_buf_id backing_buf);
    void          (*destroy_tensor)(struct bs_core_res *res, bs_tensor_id tid,
                                    uint64_t retire_serial);
    int           (*tensor_write)(struct bs_core_res *res, bs_tensor_id tid, const void *src,
                                  const int64_t *strides_or_null);
    int           (*tensor_read)(const struct bs_core_res *res, bs_tensor_id tid, void *dst,
                                 const int64_t *strides_or_null);
    const void   *(*get_uma_pool)(const struct bs_core_res *res, uint32_t *out_bytes);
} bs_forge_resource_contract_v1_t;

/* Boot-published handle + direct const doorway ("forge.resource.v1"). */
typedef struct bs_forge_resource_service_v1 {
    uint32_t                               size;
    uint32_t                               abi_version; /* BS_FORGE_RESOURCE_CONTRACT_ABI_V1 */
    struct bs_core_res                    *res;
    const bs_forge_resource_contract_v1_t *vt;
} bs_forge_resource_service_v1_t;

/* Populates `out` at boot/create time with direct core_resource pointers (zero wrappers). Returns 0 on OK. */
int bs_forge_resource_resolve_v1(bs_forge_resource_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_RESOURCE_CONTRACT_H */
