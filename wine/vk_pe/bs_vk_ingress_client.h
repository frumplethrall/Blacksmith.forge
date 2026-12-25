/*
 * Blacksmith/wine/vk_pe/bs_vk_ingress_client.h
 * Sealed Pure-C11 Direct In-Process Ingress Client for Wine PE vulkan-1.dll.
 *
 * Replaces all legacy Ring A/B, mtlf_port, mtlf_store, and bs_m*.bin transport
 * with direct in-process calls into bs_forge_ingress.dll -> bs_forge_ingress.so
 * -> bs_forge_ingress on the exact calling thread.
 *
 * ZERO static inline functions. ZERO mutable globals. ZERO wayback includes.
 */
#ifndef BS_VK_INGRESS_CLIENT_H
#define BS_VK_INGRESS_CLIENT_H

#include <stdint.h>
#include "bs_abi_vk_wire.h"
struct bs_display_cmd;

#ifdef __cplusplus
extern "C" {
#endif

#define BS_VK_CLI_OK            0
#define BS_VK_CLI_ERR_INVALID  -1
#define BS_VK_CLI_ERR_NOMEM    -2
#define BS_VK_CLI_ERR_FAILED   -3

typedef struct bs_vk_client bs_vk_client_t;

typedef struct bs_vk_handle {
    uint32_t slot;
    uint32_t gen;
} bs_vk_handle_t;

typedef struct bs_vk_uma_chunk {
    uint8_t *base;
    uint32_t pool_offset;
    uint32_t capacity;
    uint32_t cursor;
    uint32_t chunk_id;
} bs_vk_uma_chunk_t;

typedef struct bs_vk_uma_stats {
    uint32_t total_chunks;
    uint32_t free_chunks;
    uint32_t retired_chunks_pending;
    uint32_t staging_bytes_used;
    uint32_t staging_bytes_total;
    uint32_t persistent_bytes_used;
    uint32_t persistent_bytes_total;
} bs_vk_uma_stats_t;

typedef struct bs_vk_client_cfg {
    uint32_t    uma_mb;
    uint32_t    width;
    uint32_t    height;
    uint32_t    windowed;
    uint32_t    disable_vsync;
    uint32_t    async_workers;
    uint32_t    enable_profile;
    const char *window_title;
    const char *display_state_path;
    const char *pso_cache_path;
} bs_vk_client_cfg_t;

/* Dependency-injected ingress transport vtable (Win32 PE DLL bridge vs Darwin direct ingress). */
typedef struct bs_vk_transport_ops {
    void *(*open)(const bs_vk_client_cfg_t *cfg, uint32_t uma_bytes);
    int   (*dispatch)(void *ctx, uint32_t op, void *args);
    void  (*close)(void *ctx);
    void  (*shutdown_for_exit)(void *ctx);
} bs_vk_transport_ops_t;

const bs_vk_transport_ops_t *bs_vk_transport_default_ops(void);

/* Lifecycle */
bs_vk_client_t *bs_vk_client_create_with_transport(const bs_vk_client_cfg_t *cfg,
                                                   const bs_vk_transport_ops_t *ops);
/* Attach to an already-open borrowed transport handle (skips ops->open();
 * takes ownership of borrowed_t_ctx and invokes ops->close() on error or destroy). */
bs_vk_client_t *bs_vk_client_create_borrowed(void *borrowed_t_ctx,
                                             const bs_vk_transport_ops_t *ops);
bs_vk_client_t *bs_vk_client_create(const bs_vk_client_cfg_t *cfg);
void            bs_vk_client_retain(bs_vk_client_t *cli);
void            bs_vk_client_destroy(bs_vk_client_t *cli);
void            bs_vk_client_shutdown_for_exit(bs_vk_client_t *cli);

/* Shared monotonic mirror of host's committed_fn across all instances on this client */
void            bs_vk_client_note_forge_seq(bs_vk_client_t *cli, uint64_t seq);
uint64_t        bs_vk_client_last_forge_seq(const bs_vk_client_t *cli);

/* Direct synchronous Vulkan op execution over the injected transport */
int      bs_vk_client_exec(bs_vk_client_t *cli, uint32_t vk_kind,
                           const void *in_body, uint32_t in_len,
                           void *out_reply, uint32_t out_cap, uint32_t *out_len);

/* Serialized one-way Vulkan packet submission (internal port mutex, zero scratch copy) */
int      bs_vk_client_send_pkt(bs_vk_client_t *cli, uint32_t vk_kind,
                               const void *pkt, uint32_t len);
int      bs_vk_client_send_pkt_batch(bs_vk_client_t *cli, uint32_t vk_kind,
                                     const void *pkts, uint32_t elem_bytes, uint32_t count);
void     bs_vk_client_send_destroy_res(bs_vk_client_t *cli, uint32_t slot_kind,
                                       uint32_t slot, uint32_t gen);

/* Direct zero-copy Metal 4 UMA memory & buffer pointers (ZERO bs_m*.bin files) */
void    *bs_vk_client_map_mem_uma(bs_vk_client_t *cli, uint32_t mem_id, uint64_t *out_byte_size);
void    *bs_vk_client_map_buf_uma(bs_vk_client_t *cli, uint32_t vbuf_id, uint64_t *out_byte_size);

/* Parallel per-VkCommandBuffer Metal 4 recording & single ordered commit */
uint32_t bs_vk_client_rec_create(bs_vk_client_t *cli);
void     bs_vk_client_rec_destroy(bs_vk_client_t *cli, uint32_t rec_handle);
int      bs_vk_client_exec_parallel(bs_vk_client_t *cli, uint32_t rec_handle,
                                    const void *cmd_bytes, uint32_t cmd_len);
int      bs_vk_client_commit_parallel(bs_vk_client_t *cli, const uint32_t *rec_handles,
                                      uint32_t rec_count, uint64_t frame_n);

/* GPU completion watermark & waits */
uint64_t bs_vk_client_done_frame(const bs_vk_client_t *cli);
int      bs_vk_client_wait_frame(bs_vk_client_t *cli, uint64_t target_frame_n, uint32_t timeout_ms);
int      bs_vk_client_wait_frame_ex(bs_vk_client_t *cli, uint64_t target_frame_n,
                                    uint32_t timeout_ms, uint32_t *out_flags);
int      bs_vk_client_wait_idle(bs_vk_client_t *cli, uint32_t timeout_ms);

/* Direct display subsystem notifications & Win32 command drain */
void     bs_vk_client_disp_surface(bs_vk_client_t *cli, uint32_t hwnd, uint32_t facts);
int      bs_vk_client_disp_attach_layer(bs_vk_client_t *cli, uint64_t metal_layer_ptr,
                                        uint32_t disable_vsync, uint32_t flags,
                                        uint32_t *out_w, uint32_t *out_h);
void     bs_vk_client_disp_swapchain(bs_vk_client_t *cli, uint32_t width, uint32_t height);
void     bs_vk_client_disp_present(bs_vk_client_t *cli, uint32_t sdl_relative);
uint32_t bs_vk_client_disp_drain(bs_vk_client_t *cli, struct bs_display_cmd *out_cmds, uint32_t max_cmds);
int      bs_vk_client_disp_wait(bs_vk_client_t *cli, struct bs_display_cmd *out_cmds,
                                uint32_t max_cmds, uint32_t timeout_ms);
void     bs_vk_client_disp_wake(bs_vk_client_t *cli);

/* In-process zero-copy Metal 4 UMA pool manager (staging, persistent, cmd chunks) */
void          *bs_vk_client_alloc_staging(bs_vk_client_t *cli, uint32_t bytes, uint32_t align,
                                          uint64_t retire_frame, bs_vk_bulk_ref_t *out_ref);
void          *bs_vk_client_alloc_staging_pinned(bs_vk_client_t *cli, uint32_t bytes, uint32_t align,
                                                 uint64_t retire_frame, bs_vk_bulk_ref_t *out_ref,
                                                 uint64_t *out_pin);
void           bs_vk_client_unpin_staging(bs_vk_client_t *cli, uint64_t pin);
void           bs_vk_client_unpin_staging_at(bs_vk_client_t *cli, uint64_t pin, uint64_t min_retire_frame);
void          *bs_vk_client_alloc_persistent(bs_vk_client_t *cli, uint32_t bytes, uint32_t align,
                                             bs_vk_bulk_ref_t *out_ref);
void           bs_vk_client_retire_persistent(bs_vk_client_t *cli, const bs_vk_bulk_ref_t *ref,
                                              uint64_t retire_frame);
int            bs_vk_client_acquire_chunk(bs_vk_client_t *cli, bs_vk_uma_chunk_t *out_chunk);
void           bs_vk_client_retire_chunk(bs_vk_client_t *cli, const bs_vk_uma_chunk_t *chunk,
                                         uint64_t retire_frame);
void           bs_vk_client_retire_up_to(bs_vk_client_t *cli, uint64_t done_frame);
void           bs_vk_client_get_uma_stats(bs_vk_client_t *cli, bs_vk_uma_stats_t *out_stats);
uint32_t       bs_vk_client_uma_bytes(const bs_vk_client_t *cli);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_INGRESS_CLIENT_H */
