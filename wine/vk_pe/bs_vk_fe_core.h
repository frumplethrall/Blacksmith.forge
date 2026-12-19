/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_core.h
 * Layer-2 narrow core frontend boundary (Instance, PhysicalDevice, Device lifecycle,
 * DIP substate slot registry, Forge ASK/Sync transport, profiling).
 * ZERO internal object/state struct bodies, ZERO mutexes, ZERO remote lock wrappers.
 */
#ifndef BS_VK_FE_CORE_H
#define BS_VK_FE_CORE_H

#include <vulkan/vulkan.h>
#include "bs_vk_ingress_client.h"
#include "bs_abi_vk_wire.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Minimum non-sentinel pointer value for heap-allocated Vulkan object handles */
#define BS_VK_MIN_PTR_HANDLE ((uintptr_t)0x1000u)

/* Dependency-inverted opaque domain substate registry */
#define BS_VK_FE_DEV_SUB_RES   0u
#define BS_VK_FE_DEV_SUB_SYNC  1u
#define BS_VK_FE_DEV_SUB_PRIV  2u
#define BS_VK_FE_DEV_SUB_DBG   3u
#define BS_VK_FE_DEV_SUB_MAX   4u

#define BS_VK_FE_INST_SUB_RES  0u
#define BS_VK_FE_INST_SUB_RT   1u
#define BS_VK_FE_INST_SUB_DBG  2u
#define BS_VK_FE_INST_SUB_DESC 3u
#define BS_VK_FE_INST_SUB_PIPE 4u
#define BS_VK_FE_INST_SUB_MAX  5u

typedef void *(*bs_vk_fe_sub_ctor_fn)(void);
typedef void  (*bs_vk_fe_sub_dtor_fn)(void *state);

typedef struct bs_vk_fe_swap_cfg_in {
    uint32_t width;
    uint32_t height;
    uint32_t req_width;
    uint32_t req_height;
} bs_vk_fe_swap_cfg_in_t;

typedef struct bs_vk_fe_swap_cfg_out {
    uint32_t windowed;
    uint32_t flags;
} bs_vk_fe_swap_cfg_out_t;

/* Instance / PhysicalDevice queries & commands */
VkResult         bs_vk_fe_create_instance_with_transport(const VkInstanceCreateInfo *pCreateInfo,
                                                         const bs_vk_transport_ops_t *ops,
                                                         void *borrowed_transport_ctx,
                                                         int force_headless,
                                                         VkInstance *pInstance);
VkResult         bs_vk_fe_create_host_surface(VkInstance inst, VkSurfaceKHR *pSurface);
VkPhysicalDevice bs_vk_fe_inst_phys_dev(VkInstance inst);
int              bs_vk_fe_inst_has_ext(VkInstance inst, const char *ext_name);
int              bs_vk_fe_dev_has_ext(VkDevice dev, const char *ext_name);
void             bs_vk_fe_inst_attach_native_window(VkInstance inst, void *native_handle);
void             bs_vk_fe_phys_fmt_feats(VkPhysicalDevice pd, VkFormat fmt,
                                         uint64_t *lin, uint64_t *opt, uint64_t *buf);
uint32_t         bs_vk_fe_phys_sample_counts(VkPhysicalDevice pd);
void             bs_vk_fe_phys_mem_props_budget(VkPhysicalDevice pd,
                                                VkPhysicalDeviceMemoryProperties *out_mp,
                                                uint64_t *out_budget, uint64_t *out_usage);
int              bs_vk_fe_phys_surface_caps(VkPhysicalDevice pd, vk_ans_surface_caps_pkt_t *out_sc);
int              bs_vk_fe_phys_surface_extent(VkPhysicalDevice pd, VkSurfaceKHR surf,
                                              uint32_t *out_w, uint32_t *out_h);

/* Device core transport, staging, queries & DIP substates */
bs_vk_client_t  *bs_vk_fe_dev_cli(VkDevice dev);
void            *bs_vk_fe_alloc_staging_retry(VkDevice dev, uint32_t bytes, uint32_t align,
                                              uint64_t lead, bs_vk_bulk_ref_t *out_ref);
void            *bs_vk_fe_alloc_staging_pinned_retry(VkDevice dev, uint32_t bytes, uint32_t align,
                                                     uint64_t lead, bs_vk_bulk_ref_t *out_ref,
                                                     uint64_t *out_pin);
void            *bs_vk_fe_staging_alloc(VkDevice dev, uint32_t bytes, uint32_t align,
                                        uint64_t lead, uint32_t min_free_chunks,
                                        bs_vk_bulk_ref_t *out_ref);
int              bs_vk_fe_ask_host_sync(VkDevice dev, const vk_ask_pkt_t *req,
                                        void *ans, uint32_t ans_cap, uint32_t *out_len);
int              bs_vk_fe_ask_query(VkDevice dev, uint32_t query_type, uint32_t arg0,
                                    uint32_t arg1, uint64_t aux_u64,
                                    const bs_vk_bulk_ref_t *ref,
                                    void *ans, uint32_t ans_size);
int              bs_vk_fe_ask_cache_ok(VkDevice dev, uint32_t query_type, uint32_t arg0,
                                       uint32_t arg1, uint64_t aux_u64,
                                       const bs_vk_bulk_ref_t *ref,
                                       vk_ans_cache_pkt_t *out_ans);
void             bs_vk_fe_store_ensure_free_chunks(VkDevice dev, uint32_t need);
uint32_t         bs_vk_fe_alloc_id(VkDevice dev, uint32_t kind);
uint32_t         bs_vk_fe_alloc_id_ex(VkDevice dev, uint32_t kind, uint32_t arg1);
const void      *bs_vk_fe_find_pnext_const(const void *pNext, VkStructureType sType);
void            *bs_vk_fe_find_pnext_mut(void *pNext, VkStructureType sType);
void            *bs_vk_fe_check_magic_handle(uint64_t raw_handle, uint32_t expected_magic);
VkResult         bs_vk_fe_enum_prepare(uint32_t *pCount, void *pOut, uint32_t total,
                                       uint32_t *out_n);
int              bs_vk_fe_remaining_wait_ms(uint64_t timeout_ns, uint64_t start_ns,
                                            uint32_t *out_ms);
int              bs_vk_fe_wait_frame_timeout(VkDevice dev, uint64_t target_fn,
                                             uint64_t timeout_ns, uint64_t start_ns);
int              bs_vk_fe_wait_frame_timeout_ex(VkDevice dev, uint64_t target_fn,
                                                uint64_t timeout_ns, uint64_t start_ns,
                                                uint32_t *out_flags);
void             bs_vk_fe_retire_completed(VkDevice dev);
int              bs_vk_fe_dev_mem_type_is_host_visible(VkDevice dev, uint32_t mem_type);
void             bs_vk_fe_dev_render_area_granularity(VkDevice dev, VkExtent2D *out_gran);
uint32_t         bs_vk_fe_dev_feat_v14(VkDevice dev);
int              bs_vk_fe_dev_robust_buf(VkDevice dev);
void             bs_vk_fe_query_mem_req(VkDevice dev, const vk_ask_mem_req_in_t *in,
                                        VkMemoryRequirements *out);
void             bs_vk_fe_query_img_mem_req(VkDevice dev, uint32_t img_id,
                                            VkMemoryRequirements *out);
void             bs_vk_fe_query_img_mem_req_plane(VkDevice dev, uint32_t img_id,
                                                  uint32_t plane_aspect,
                                                  VkMemoryRequirements *out);
void             bs_vk_fe_fill_mem_req2_pnext(VkMemoryRequirements2 *req);
void             bs_vk_fe_query_subres_layout(VkDevice dev, const vk_ask_subres_layout_in_t *in,
                                              VkSubresourceLayout *out);
void             bs_vk_fe_query_subres_layout_id(VkDevice dev, uint32_t img_id,
                                                 const vk_ask_subres_layout_in_t *in,
                                                 VkSubresourceLayout *out);

void            *bs_vk_fe_inst_substate(VkInstance inst, uint32_t slot,
                                        bs_vk_fe_sub_ctor_fn ctor, bs_vk_fe_sub_dtor_fn dtor);
void            *bs_vk_fe_dev_substate(VkDevice dev, uint32_t slot,
                                       bs_vk_fe_sub_ctor_fn ctor, bs_vk_fe_sub_dtor_fn dtor);
void            *bs_vk_fe_dev_inst_substate(VkDevice dev, uint32_t slot,
                                            bs_vk_fe_sub_ctor_fn ctor, bs_vk_fe_sub_dtor_fn dtor);

/* Queue / Forge sync / Swapchain / Profiling commands */
VkDevice         bs_vk_fe_queue_dev(VkQueue queue);
VkQueue          bs_vk_fe_dev_default_queue(VkDevice dev);
uint64_t         bs_vk_fe_dev_next_present_n(VkDevice dev);
uint64_t         bs_vk_fe_dev_present_n(VkDevice dev);
uint64_t         bs_vk_fe_dev_live_retire_epoch(VkDevice dev, uint64_t lead);
void             bs_vk_fe_sync_drain(VkDevice dev);
uint64_t         bs_vk_fe_sync_commit_present(VkDevice dev, uint32_t in_flight, uint64_t *out_wait_fn);
uint64_t         bs_vk_fe_sync_commit_submit(VkDevice dev, uint32_t force_advance,
                                             uint64_t min_seq, uint64_t *out_wait_fn);
uint64_t         bs_vk_fe_dev_last_forge_seq(VkDevice dev);
void             bs_vk_fe_dev_note_forge_seq(VkDevice dev, uint64_t seq);
void             bs_vk_fe_dev_swapchain_config(VkDevice dev, const bs_vk_fe_swap_cfg_in_t *in,
                                               bs_vk_fe_swap_cfg_out_t *out);
void             bs_vk_fe_dev_wsi_nudge(VkDevice dev);
void             bs_vk_fe_dev_wsi_on_present(VkDevice dev, uint32_t *out_in_flight);
#define BS_VK_FE_ASK_HIST_CAP 40u

typedef enum bs_vk_fe_prof_bucket {
    BS_VK_FE_PROF_SUBMIT    = 0u,
    BS_VK_FE_PROF_DRAIN     = 1u,
    BS_VK_FE_PROF_COMMIT    = 2u,
    BS_VK_FE_PROF_FENCE_ASK = 3u,
    BS_VK_FE_PROF_FENCE_GPU = 4u,
    BS_VK_FE_PROF_END_CB    = 5u,
    BS_VK_FE_PROF_ACQUIRE   = 6u,
    BS_VK_FE_PROF_COUNT     = 7u
} bs_vk_fe_prof_bucket_t;

uint64_t         bs_vk_fe_dev_prof_begin(VkDevice dev);
void             bs_vk_fe_dev_prof_end(VkDevice dev, uint32_t bucket, uint64_t t_start_ns);
uint64_t         bs_vk_fe_dev_prof_submit_begin(VkDevice dev);
void             bs_vk_fe_dev_prof_submit_end(VkDevice dev, uint64_t t_start_ns);
#define BS_VK_FE_PAR_OP_HIST_CAP 64u

typedef struct bs_vk_fe_par_stats {
    uint64_t end_cb_total;
    uint64_t skip_non_onetime;
    uint64_t skip_empty;
    uint64_t eligible;
    uint64_t encoded_ok;
    uint64_t reject_no_dyn_rp;
    uint64_t reject_op_cnt;
    uint64_t reject_op_other;
    uint64_t reject_op_hist[BS_VK_FE_PAR_OP_HIST_CAP];
} bs_vk_fe_par_stats_t;

enum bs_vk_fe_par_outcome {
    BS_VK_FE_PAR_SKIP_NON_ONETIME = 0,
    BS_VK_FE_PAR_SKIP_EMPTY       = 1,
    BS_VK_FE_PAR_ELIGIBLE         = 2,
    BS_VK_FE_PAR_ENCODED_OK       = 3,
    BS_VK_FE_PAR_REJECT_NO_DYN_RP = 4,
    BS_VK_FE_PAR_REJECT_OP        = 5
};

uint64_t         bs_vk_fe_dev_prof_present_begin(VkDevice dev, uint64_t pn);
void             bs_vk_fe_dev_prof_present_end(VkDevice dev, uint64_t t_wait_start_ns,
                                               uint64_t t_wait_end_ns, uint64_t fn);
void             bs_vk_fe_dev_prof_par_encode(VkDevice dev, uint32_t outcome, uint16_t reject_op);
void             bs_vk_fe_dev_get_par_stats(VkDevice dev, bs_vk_fe_par_stats_t *out);
void             bs_vk_fe_nibbler_emit_inst(VkInstance inst, uint32_t code, uint32_t op_id,
                                            uint32_t slot, uint32_t gen, uint32_t detail_u);
void             bs_vk_fe_nibbler_emit_dev(VkDevice dev, uint32_t code, uint32_t op_id,
                                           uint32_t slot, uint32_t gen, uint32_t detail_u);
VkAccelerationStructureKHR bs_vk_fe_as_pack(uint32_t slot, uint32_t gen);
void             bs_vk_fe_as_unpack(VkAccelerationStructureKHR handle,
                                    uint32_t *out_slot, uint32_t *out_gen);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_FE_CORE_H */
