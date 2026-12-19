/*
 * Blacksmith/core/contract/bs_core_resource_contract.h
 * Pure-C23 Core Resource Lane Contract (core_resource, Core Lane 2 / boot 2).
 *
 * Full resource table handed to forge_resource (Patrons' only GPU-memory path).
 * Extends bs_core_memory_contract.h over the same opaque bs_core_res_t instance.
 *
 * ZERO Metal, Objective-C, Swift, C++, Forge, or guest-API headers.
 */
#ifndef BS_CORE_RESOURCE_CONTRACT_H
#define BS_CORE_RESOURCE_CONTRACT_H

#include "bs_abi_handles.h"
#include "bs_core_memory_contract.h"
#include "bs_core_sync_contract.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_RESOURCE_CONTRACT_ABI_V1 1u

typedef struct bs_core_resource_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    int      (*get_smp_meta)(const bs_core_res_t *res, bs_smp_id smp_id, bs_core_res_meta_t *out);
    uint64_t (*default_sampler_rid)(const bs_core_res_t *res);
    uint64_t (*bindless_addr)(const bs_core_res_t *res);
    void          (*get_caps)(const bs_core_res_t *res, bs_core_caps_t *out_caps);
    void          (*get_health)(const bs_core_res_t *res, bs_core_res_health_t *out);
    void          (*destroy_smp)(bs_core_res_t *res, bs_smp_id smp_id, uint64_t retire_serial);

    bs_buf_id       (*import_shared_buf)(bs_core_res_t *res, const char *path,
                                         uint64_t byte_size, uint32_t unlink_fd);
    bs_buf_id       (*create_buf_nocopy)(bs_core_res_t *res, void *host_ptr, uint64_t byte_size);
    bs_tex_id       (*create_tex_from_iosurface)(bs_core_res_t *res,
                                                 const bs_core_texture_desc_t *desc,
                                                 void *iosurface_ref);
    int             (*update_tex)(bs_core_res_t *res, bs_tex_id tex_id,
                                  const bs_core_upload_tex_desc_t *desc,
                                  const void *src_data, uint32_t byte_size);
    int             (*readback_tex_cpu)(const bs_core_res_t *res, bs_tex_id tex_id,
                                        uint32_t w, uint32_t h, uint32_t bytes_per_row,
                                        void *dst, uint32_t dst_len);
    bs_tex_id       (*create_buf_tex)(bs_core_res_t *res, bs_buf_id buf_id,
                                      const bs_core_buf_tex_desc_t *desc);
    bs_tex_id       (*create_tex_view)(bs_core_res_t *res, bs_tex_id parent_id,
                                       const bs_core_tex_view_desc_t *desc);
    bs_smp_id       (*create_smp)(bs_core_res_t *res, const bs_core_sampler_desc_t *desc);
    int             (*activate_bindless)(bs_core_res_t *res, uint32_t slot_count);

    bs_view_pool_id (*create_view_pool)(bs_core_res_t *res, uint32_t view_count);
    void            (*destroy_view_pool)(bs_core_res_t *res, bs_view_pool_id pool_id,
                                         uint64_t retire_serial);
    int             (*view_pool_set_tex)(bs_core_res_t *res, bs_view_pool_id pool_id,
                                         bs_tex_id tex_id,
                                         const bs_core_view_pool_tex_desc_t *desc,
                                         uint64_t *out_rid);
    int             (*view_pool_set_buf_tex)(bs_core_res_t *res, bs_view_pool_id pool_id,
                                             bs_buf_id buf_id,
                                             const bs_core_view_pool_buf_tex_desc_t *desc,
                                             uint64_t *out_rid);
    int             (*view_pool_copy)(bs_core_res_t *res,
                                      bs_view_pool_id dst_id, uint32_t dst_index,
                                      bs_view_pool_id src_id, uint32_t src_index,
                                      uint32_t count);
    int             (*view_pool_base_id)(const bs_core_res_t *res, bs_view_pool_id pool_id,
                                         uint64_t *out_base_id);

    bs_rate_map_id  (*create_rate_map)(bs_core_res_t *res, const bs_core_rate_map_desc_t *desc);
    void            (*destroy_rate_map)(bs_core_res_t *res, bs_rate_map_id rm_id,
                                        uint64_t retire_serial);
    int             (*rate_map_physical_size)(const bs_core_res_t *res, bs_rate_map_id rm_id,
                                              uint32_t layer, uint32_t *out_w, uint32_t *out_h,
                                              bs_core_size_align_t *out_sa);
    int             (*rate_map_copy_params)(const bs_core_res_t *res, bs_rate_map_id rm_id,
                                            bs_buf_id dst_buf, uint64_t byte_offset);

    int           (*query_sparse_tile_size)(const bs_core_res_t *res, uint32_t pixel_format,
                                            uint32_t sample_count, uint32_t sparse_page_size,
                                            bs_core_sparse_tile_info_t *out_info);
    bs_tex_id     (*create_sparse_tex)(bs_core_res_t *res, const bs_core_sparse_texture_desc_t *desc);
    bs_buf_id     (*create_sparse_buf)(bs_core_res_t *res, const bs_core_sparse_buffer_desc_t *desc);
    int           (*update_sparse_tex_mappings)(bs_core_res_t *res, bs_tex_id tex_id, bs_heap_id heap_id,
                                                const bs_core_sparse_tex_op_t *ops, uint32_t op_count);
    int           (*update_sparse_buf_mappings)(bs_core_res_t *res, bs_buf_id buf_id, bs_heap_id heap_id,
                                                const bs_core_sparse_buf_op_t *ops, uint32_t op_count);

    bs_as_id      (*create_as)(bs_core_res_t *res, uint64_t byte_size);
    void          (*destroy_as)(bs_core_res_t *res, bs_as_id as_id, uint64_t retire_serial);
    uint64_t      (*as_gpu_id)(const bs_core_res_t *res, bs_as_id as_id);
    int           (*rt_get_sizes)(const bs_core_res_t *res, const bs_core_rt_build_ids_t *desc,
                                  bs_core_rt_as_sizes_t *out_sizes);
    int           (*rt_write_instances)(const bs_core_res_t *res, bs_buf_id dst_buf,
                                        uint64_t byte_offset,
                                        const bs_core_rt_instance_ids_t *instances, uint32_t count);

    bs_io_file_id (*io_open_file)(bs_core_res_t *res, const char *path);
    void          (*io_destroy_file)(bs_core_res_t *res, bs_io_file_id file_id, uint64_t retire_serial);
    int           (*io_load_buffer)(bs_core_res_t *res, bs_io_file_id file_id, uint64_t file_offset,
                                    bs_buf_id dst_buf, uint64_t dst_offset, uint64_t byte_size);
    int           (*io_load_texture)(bs_core_res_t *res, bs_io_file_id file_id, bs_tex_id dst_tex,
                                     const bs_core_io_load_tex_t *desc);
    int           (*io_commit_and_signal)(bs_core_res_t *res, bs_event_id event_id, uint64_t signal_value);
    int           (*io_wait_idle)(bs_core_res_t *res, uint32_t timeout_ms);

    void          (*set_uma_pool)(bs_core_res_t *res, const uint8_t *base, uint32_t byte_len);
    const void   *(*uma_ptr)(const bs_core_res_t *res, uint32_t offset, uint32_t length);

    int           (*tensor_size_align)(const bs_core_res_t *res, const bs_core_tensor_desc_t *desc,
                                       bs_core_size_align_t *out_sa);
    bs_tensor_id  (*create_tensor)(bs_core_res_t *res, const bs_core_tensor_desc_t *desc,
                                   bs_buf_id backing_buf);
    void          (*destroy_tensor)(bs_core_res_t *res, bs_tensor_id tid, uint64_t retire_serial);
    int           (*tensor_write)(bs_core_res_t *res, bs_tensor_id tid, const void *src,
                                  const int64_t *strides_or_null);
    int           (*tensor_read)(const bs_core_res_t *res, bs_tensor_id tid, void *dst,
                                 const int64_t *strides_or_null);
    int           (*get_device_id)(const bs_core_res_t *res, char *out_name, size_t name_cap,
                                   char *out_arch, size_t arch_cap);
    const void   *(*get_uma_pool)(const bs_core_res_t *res, uint32_t *out_bytes);
} bs_core_resource_contract_v1_t;

const bs_core_resource_contract_v1_t *bs_core_resource_get_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_RESOURCE_CONTRACT_H */
