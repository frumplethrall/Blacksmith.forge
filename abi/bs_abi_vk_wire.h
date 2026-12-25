/*
 * Blacksmith/abi/bs_abi_vk_wire.h
 * Shared Pure-C23 Vulkan 1.4 wire ABI between Wine PE/ICD frontend and Vulkan Patron.
 * Disjoint kind namespace: 208..225.
 * ZERO functions, ZERO state, ZERO Metal, AppKit, Core, or Win32 headers.
 */
#ifndef BS_ABI_VK_WIRE_H
#define BS_ABI_VK_WIRE_H

#include <stdint.h>
#include "bs_abi_gpu_wire.h"

typedef struct bs_vk_bulk_ref {
    uint32_t region_id;
    uint32_t offset;
    uint32_t length;
    uint32_t flags;
} bs_vk_bulk_ref_t;

#define VK_SUBSYS_ID 20u

/* Vulkan 64-bit synthetic Buffer Device Address (BDA) bit layout shared by Wine FE & Vulkan Patron:
 *   addr = BS_BDA_VA_BASE + ((uint64_t)vbuf_slot << BS_BDA_SLOT_SHIFT) + byte_offset */
#define BS_BDA_VA_BASE                0x0001000000000000ull
#define BS_BDA_SLOT_SHIFT             32u
#define BS_BDA_OFF_MASK               0xFFFFFFFFull
#define BS_BDA_MAX_SLOTS              262144u
#define BS_BDA_RT_INST_META_SLOT      0u /* Reserved BDA slot 0: GPU uint64 (custom_idx | sbt_off<<24) table */

/* Pure Vulkan-wire constants shared with x86 Facade (zero Core/Metal/MIR header leakage!) */
#define VK_WIRE_MAX_COLOR_ATTS         8u
#define VK_WIRE_MAX_SPECS              32u
#define VK_WIRE_MAX_ENTRY_NAME         64u
#define VK_WIRE_MAX_GPSO               1450u

typedef struct vk_wire_spec_const {
    uint32_t constant_id;
    uint32_t byte_size;
    uint64_t value_u64;
} vk_wire_spec_const_t;
#define VK_WIRE_SWAPCHAIN_TEX_ID       0xFFFF0001u
#define VK_WIRE_SWAPCHAIN_TEX_BASE     0xFFFF0000u /* 0xFFFF0000..0xFFFF0007 distinct opaque swapchain image IDs */
#define VK_WIRE_PRESENT_OUT_TEX_ID     0xFFFF000Fu /* Last presented frame output (swapchain or pre-present Post-FX) */
#define VK_WIRE_RES_KIND_BUFFER        0u
#define VK_WIRE_RES_KIND_TEXTURE       1u
#define VK_WIRE_RES_KIND_SAMPLER       2u
#define VK_WIRE_RES_KIND_CPSO          5u
#define VK_WIRE_RASTER_DEPTH_BIAS_BIT  (1u << 0)
#define VK_WIRE_RASTER_DEPTH_CLIP_BIT  (1u << 1)
#define VK_WIRE_RASTER_BLEND_COLOR_BIT (1u << 2)
#define VK_WIRE_RASTER_FILL_MODE_BIT   (1u << 3)

enum vk_wire_kind {
    VK_KIND_CREATE_SWAPCHAIN    = 208u,
    VK_KIND_CREATE_BUFFER       = 209u,
    /* 210u reserved (retired VK_KIND_UPDATE_BUFFER) */
    VK_KIND_CREATE_IMAGE        = 211u,
    VK_KIND_UPLOAD_IMAGE        = 212u,
    VK_KIND_CREATE_SAMPLER      = 213u,
    VK_KIND_CREATE_SHADER       = 214u,
    VK_KIND_CREATE_PIPELINE     = 215u,
    VK_KIND_SUBMIT_CMDBUF       = 216u,
    VK_KIND_PRESENT             = 217u,
    VK_KIND_DESTROY_RES         = 218u,
    VK_KIND_ASK                 = 219u,
    VK_KIND_CREATE_COMPUTE_PIPE = 220u,
    VK_KIND_CREATE_BUFVIEW      = 221u,
    VK_KIND_CREATE_IMG_VIEW     = 222u,
    /* 223u reserved (retired VK_KIND_CREATE_DS_STENCIL) */
    VK_KIND_CREATE_SHADER_CHUNK = 224u,
    VK_KIND_DESTROY_SHADER      = 225u,
    VK_KIND_DS_CTRL             = 226u,
    VK_KIND_DS_UPDATE           = 227u,
    VK_KIND_RP_CTRL             = 228u,
    VK_KIND_MEM_CTRL            = 229u,
    VK_KIND_PIPE_CACHE_CTRL     = 230u,
    VK_KIND_HOST_IMG_TRANSITION = 231u,
    VK_KIND_QUERY_CTRL          = 232u,
    VK_KIND_EVENT_CTRL          = 233u,
    VK_KIND_FENCE_CTRL          = 234u,
    VK_KIND_CMDPOOL_CTRL        = 235u,
    VK_KIND_CMDBUF_CTRL         = 236u,
    VK_KIND_SEMAPHORE_CTRL      = 237u, /* Shot 96: MTLEvent/MTLSharedEvent timeline semaphores */
    VK_KIND_SUBMIT_QUEUE        = 238u, /* Shot 96: Queue-targeted submit (Graphics=0 / AsyncCompute=1) */
    VK_KIND_SPARSE_CTRL         = 239u, /* Shot 97: Placement sparse heap/tex/buf & vkQueueBindSparse */
    VK_KIND_RATE_MAP_CTRL       = 240u, /* Shot 98: VRS MTLRasterizationRateMap create/destroy/copy_params */
    VK_KIND_GPL_CTRL            = 241u, /* Shot 99: MTL4BinaryFunction, GPL linked PSOs & visible func tables */
    VK_KIND_RT_CTRL             = 242u, /* Shot 100: VK_KHR_acceleration_structure create/instances/isect table */
    VK_KIND_FX_CTRL             = 243u, /* Shot 101: MetalFX Spatial / Temporal / Denoised / M5 Frame Interp */
    VK_KIND_ML_CTRL             = 244u, /* Shot 102: Apple M5 MTLTensor & ML PSO lifecycle */
    VK_KIND_IO_CTRL             = 245u, /* Shot 102: Direct Async Storage I/O (MTLIOCommandQueue) */
    VK_KIND_HOST_IMG_COPY       = 246u, /* VK_EXT_host_image_copy vkCopyImageToImage (vk_cmd_copy_img_t) */
    VK_KIND_NIBBLER_EVENT       = 247u, /* BS_NIBBLER Domain 8 ("wine.vk_fe") fault event */
    VK_KIND_CREATE_RT_PIPE      = 248u  /* Wave 4B-5: VK_KHR_ray_tracing_pipeline creation */
};

/* Sub-commands packed contiguously inside a Store UMA chunk by VkCommandBuffer */
enum vk_cmd_op {
    VK_CMD_NOP             = 0u,
    VK_CMD_BEGIN_PASS      = 1u,
    VK_CMD_END_PASS        = 2u,
    VK_CMD_BIND_PIPE       = 3u,
    VK_CMD_SET_VIEWPORT    = 4u,
    VK_CMD_BIND_VB         = 5u,
    VK_CMD_BIND_IB         = 6u,
    /* 7u reserved (retired VK_CMD_BIND_DESC) */
    VK_CMD_PUSH_CONST      = 8u,
    VK_CMD_DRAW            = 9u,
    VK_CMD_DRAW_INDEXED    = 10u,
    VK_CMD_SET_SCISSOR     = 11u,
    VK_CMD_BIND_ARG        = 12u,
    VK_CMD_COPY_BUF        = 13u,
    VK_CMD_COPY_BUF_TO_IMG = 14u,
    VK_CMD_DISPATCH               = 15u,
    VK_CMD_BARRIER                = 16u,
    VK_CMD_DRAW_INDEXED_INDIRECT  = 17u,
    VK_CMD_COPY_IMG               = 18u,
    VK_CMD_SET_DYN_STATE          = 19u,
    VK_CMD_SET_RASTER_STATE       = 20u,
    VK_CMD_COPY_IMG_TO_BUF        = 21u,
    VK_CMD_DRAW_INDIRECT          = 22u,
    VK_CMD_DISPATCH_INDIRECT      = 23u,
    VK_CMD_BLIT_IMG                    = 24u,
    VK_CMD_CLEAR_ATT                   = 25u,
    /* 26u reserved (retired VK_CMD_READBACK_BUF) */
    VK_CMD_UPDATE_BUF                  = 27u,
    /* 28u reserved (retired VK_CMD_BIND_INLINE_BUF) */
    VK_CMD_DRAW_INDIRECT_COUNT         = 29u,
    VK_CMD_DRAW_INDEXED_INDIRECT_COUNT = 30u,
    /* 31u..34u reserved (retired BIND_BINDLESS_MAP, BIND_ARGBUF_SET, SET_DYN_OFFSETS, READBACK_IMG) */
    VK_CMD_FILL_BUF                    = 35u,
    VK_CMD_CLEAR_IMG                   = 36u,
    VK_CMD_RESOLVE_IMG                 = 37u,
    VK_CMD_BIND_DS_HOST                = 38u,
    VK_CMD_BEGIN_RP_HOST               = 39u,
    VK_CMD_NEXT_SUBPASS_HOST           = 40u,
    VK_CMD_END_RP_HOST                 = 41u,
    VK_CMD_BEGIN_RENDERING_HOST        = 42u,
    VK_CMD_PUSH_DESC_HOST              = 43u,
    VK_CMD_SET_RENDERING_LOCS          = 44u,
    VK_CMD_QUERY_OP                        = 45u,
    VK_CMD_EVENT_OP                        = 46u,
    VK_CMD_EXEC_SECONDARY                  = 47u,
    VK_CMD_DRAW_MESH_TASKS                 = 48u,
    VK_CMD_DRAW_MESH_TASKS_INDIRECT        = 49u,
    VK_CMD_DRAW_MESH_TASKS_INDIRECT_COUNT  = 50u,
    VK_CMD_SET_PASS_EXT                    = 51u, /* Shot 98: VRS rate map, multiview amp, sample positions */
    VK_CMD_RT_OP                           = 52u, /* Shot 100: AS build / refit / copy / compact */
    VK_CMD_FX_ENCODE                       = 53u, /* Shot 101: MetalFX upscaling / denoising / frame interpolation */
    VK_CMD_DISPATCH_ML                     = 54u, /* Shot 102: Apple M5 MTL4MachineLearningCommandEncoder dispatch */
    VK_CMD_TRACE_RAYS                      = 55u, /* Wave 4B-5: vkCmdTraceRaysKHR */
    VK_CMD_TRACE_RAYS_INDIRECT             = 56u, /* Wave 4B-5: vkCmdTraceRaysIndirectKHR */
    VK_CMD_BIND_XFB_BUFS                   = 57u, /* VK_EXT_transform_feedback: vkCmdBindTransformFeedbackBuffersEXT */
    VK_CMD_BEGIN_XFB                       = 58u, /* VK_EXT_transform_feedback: vkCmdBeginTransformFeedbackEXT */
    VK_CMD_END_XFB                         = 59u, /* VK_EXT_transform_feedback: vkCmdEndTransformFeedbackEXT */
    VK_CMD_DRAW_INDIRECT_BYTE_COUNT        = 60u  /* VK_EXT_transform_feedback: vkCmdDrawIndirectByteCountEXT */
};

/* Normalized wire pipeline bind points (0=GFX, 1=COMP, 2=RT) */
#define VK_WIRE_BP_GFX  0u
#define VK_WIRE_BP_COMP 1u
#define VK_WIRE_BP_RT   2u

typedef struct vk_cmd_hdr {
    uint16_t op;
    uint16_t size; /* Total aligned byte size including header */
} vk_cmd_hdr_t;

/* Lossless raw Vulkan barrier command — zero x86 stage filtering or magic flag bits. */
#define VK_WIRE_BARRIER_SYNC2_BIT      (1u << 0) /* 64-bit Vulkan 1.3 Synchronization2 masks */
#define VK_WIRE_BARRIER_WAIT_EVENT_BIT (1u << 1) /* Originated from vkCmdWaitEvents / vkCmdWaitEvents2 */
#define VK_WIRE_BARRIER_IMG_OVERFLOW   (1u << 2) /* img_cnt exceeded VK_WIRE_BARRIER_MAX_IMGS; treat as all images */
#define VK_WIRE_BARRIER_MAX_IMGS       16u

typedef struct vk_cmd_barrier {
    vk_cmd_hdr_t h;
    uint32_t     flags;           /* VK_WIRE_BARRIER_* */
    uint64_t     src_stage_mask;  /* raw VkPipelineStageFlags / VkPipelineStageFlags2 */
    uint64_t     dst_stage_mask;  /* raw VkPipelineStageFlags / VkPipelineStageFlags2 */
    uint64_t     src_access_mask; /* OR of raw VkAccessFlags / VkAccessFlags2 */
    uint64_t     dst_access_mask; /* OR of raw VkAccessFlags / VkAccessFlags2 */
    uint32_t     dep_flags;       /* raw VkDependencyFlags */
    uint16_t     mem_cnt;         /* raw memoryBarrierCount */
    uint16_t     buf_cnt;         /* raw bufferMemoryBarrierCount */
    uint16_t     img_cnt;         /* raw imageMemoryBarrierCount (inline slots = min(img_cnt, 16)) */
    uint16_t     event_cnt;       /* raw eventCount (for WaitEvents/2) */
    /* Followed inline by uint32_t img_slots[min(img_cnt, VK_WIRE_BARRIER_MAX_IMGS)] (padded to 8B) */
} vk_cmd_barrier_t;

typedef struct vk_cmd_bind_pipe {
    vk_cmd_hdr_t h;
    uint32_t     pso_slot;   /* Virtual GPSO ID (1..VK_MAX_HOST_GPSO-1) or Virtual CPSO ID (1..VK_MAX_HOST_CPSO-1) */
    uint32_t     is_compute; /* 0 = graphics, 1 = compute */
    uint32_t     bind_point; /* raw VkPipelineBindPoint */
} vk_cmd_bind_pipe_t;

#define VK_WIRE_VP_EXACT_COUNT_BIT 0x80000000u /* bit 31 of first_vp/first_sc for *WithCount */

typedef struct vk_cmd_viewport {
    vk_cmd_hdr_t h;
    float        x, y, w, h_vp, min_z, max_z;
    uint32_t     sc_x, sc_y, sc_w, sc_h;
    uint32_t     first_vp; /* raw firstViewport */
    uint32_t     vp_count; /* raw viewportCount (trailing float[6] for viewports 1..vp_count-1) */
} vk_cmd_viewport_t;

typedef struct vk_cmd_scissor {
    vk_cmd_hdr_t h;
    int32_t      x, y;     /* raw signed VkOffset2D */
    uint32_t     w, h_sc;
    uint32_t     first_sc; /* raw firstScissor */
    uint32_t     sc_count; /* raw scissorCount (trailing int32[2]+uint32[2] for scissors 1..sc_count-1) */
} vk_cmd_scissor_t;

typedef struct vk_cmd_bind_vb {
    vk_cmd_hdr_t h;
    uint32_t     slot;
    uint32_t     gen;
    uint32_t     byte_offset;
    uint32_t     binding;   /* raw binding index */
    uint64_t     byte_size; /* raw VkDeviceSize from BindVertexBuffers2 (0 = VK_WHOLE_SIZE / unspecified) */
} vk_cmd_bind_vb_t;

typedef struct vk_cmd_bind_ib {
    vk_cmd_hdr_t h;
    uint32_t     slot;
    uint32_t     gen;
    uint32_t     byte_offset;
    uint32_t     index_type; /* raw VkIndexType (0=UINT16, 1=UINT32, 1000265000=UINT8) */
    uint64_t     byte_size;  /* raw VkDeviceSize from BindIndexBuffer2 (0 = unspecified) */
} vk_cmd_bind_ib_t;

typedef struct vk_cmd_bind_arg {
    vk_cmd_hdr_t h;
    uint32_t     arg_kind; /* CORE_ARG_KIND_* */
    uint32_t     set_idx;  /* 0..5 */
    uint32_t     binding;  /* 0..3 */
    uint32_t     slot;
    uint32_t     gen;
    uint32_t     byte_offset;
    uint32_t     stages;
} vk_cmd_bind_arg_t;

typedef struct vk_cmd_push_const {
    vk_cmd_hdr_t h;
    uint32_t     offset;
    uint32_t     byte_len;
    uint32_t     stage_flags; /* raw VkShaderStageFlags */
    uint32_t     pl_id;       /* raw pipeline layout ID */
    /* Followed inline by byte_len payload bytes (padded to 8B) */
} vk_cmd_push_const_t;

typedef struct vk_cmd_copy_buf {
    vk_cmd_hdr_t h;
    uint32_t     src_slot;
    uint32_t     src_gen;
    uint32_t     dst_slot;
    uint32_t     dst_gen;
    uint32_t     src_offset;
    uint32_t     dst_offset;
    uint32_t     byte_size;
    uint32_t     reserved;
} vk_cmd_copy_buf_t;

/* Raw Vulkan VkBufferImageCopy forwarded verbatim — ARM64 Forge computes BC/bpp strides & expands slices */
typedef struct vk_cmd_copy_buf_to_img {
    vk_cmd_hdr_t h;
    uint32_t     src_slot;
    uint32_t     src_gen;
    uint32_t     dst_slot;
    uint32_t     dst_gen;
    uint32_t     buf_row_length; /* raw VkBufferImageCopy.bufferRowLength */
    uint64_t     buf_offset;     /* raw VkBufferImageCopy.bufferOffset */
    uint32_t     buf_img_height; /* raw VkBufferImageCopy.bufferImageHeight */
    uint32_t     aspect_mask;    /* raw VkImageSubresourceLayers.aspectMask */
    uint32_t     mip_level;      /* raw VkImageSubresourceLayers.mipLevel */
    uint32_t     base_layer;     /* raw VkImageSubresourceLayers.baseArrayLayer */
    uint32_t     layer_count;    /* raw VkImageSubresourceLayers.layerCount */
    int32_t      off_x;          /* raw imageOffset.x */
    int32_t      off_y;          /* raw imageOffset.y */
    int32_t      off_z;          /* raw imageOffset.z */
    uint32_t     ext_w;          /* raw imageExtent.width */
    uint32_t     ext_h;          /* raw imageExtent.height */
    uint32_t     ext_d;          /* raw imageExtent.depth */
    uint32_t     reserved;
} vk_cmd_copy_buf_to_img_t;

/* Raw Vulkan VkImageCopy forwarded verbatim — ARM64 Forge expands 2D/array/3D slices natively */
typedef struct vk_cmd_copy_img {
    vk_cmd_hdr_t h;
    uint32_t     src_slot;
    uint32_t     src_gen;
    uint32_t     dst_slot;
    uint32_t     dst_gen;
    uint32_t     src_mip;         /* raw srcSubresource.mipLevel */
    uint32_t     src_base_layer;  /* raw srcSubresource.baseArrayLayer */
    uint32_t     src_layer_count; /* raw srcSubresource.layerCount */
    uint32_t     dst_mip;         /* raw dstSubresource.mipLevel */
    uint32_t     dst_base_layer;  /* raw dstSubresource.baseArrayLayer */
    uint32_t     dst_layer_count; /* raw dstSubresource.layerCount */
    int32_t      src_x;           /* raw srcOffset.x */
    int32_t      src_y;           /* raw srcOffset.y */
    int32_t      src_z;           /* raw srcOffset.z */
    int32_t      dst_x;           /* raw dstOffset.x */
    int32_t      dst_y;           /* raw dstOffset.y */
    int32_t      dst_z;           /* raw dstOffset.z */
    uint32_t     ext_w;           /* raw extent.width */
    uint32_t     ext_h;           /* raw extent.height */
    uint32_t     ext_d;           /* raw extent.depth */
    uint32_t     src_aspect;      /* raw srcSubresource.aspectMask */
    uint32_t     dst_aspect;      /* raw dstSubresource.aspectMask */
} vk_cmd_copy_img_t;

/* Raw Vulkan VkBufferImageCopy forwarded verbatim — ARM64 Forge computes BC/bpp strides & expands slices */
typedef struct vk_cmd_copy_img_to_buf {
    vk_cmd_hdr_t h;
    uint32_t     src_slot;
    uint32_t     src_gen;
    uint32_t     dst_slot;
    uint32_t     dst_gen;
    uint32_t     buf_row_length; /* raw VkBufferImageCopy.bufferRowLength */
    uint64_t     buf_offset;     /* raw VkBufferImageCopy.bufferOffset */
    uint32_t     buf_img_height; /* raw VkBufferImageCopy.bufferImageHeight */
    uint32_t     aspect_mask;    /* raw VkImageSubresourceLayers.aspectMask */
    uint32_t     mip_level;      /* raw VkImageSubresourceLayers.mipLevel */
    uint32_t     base_layer;     /* raw VkImageSubresourceLayers.baseArrayLayer */
    uint32_t     layer_count;    /* raw VkImageSubresourceLayers.layerCount */
    int32_t      off_x;          /* raw imageOffset.x */
    int32_t      off_y;          /* raw imageOffset.y */
    int32_t      off_z;          /* raw imageOffset.z */
    uint32_t     ext_w;          /* raw imageExtent.width */
    uint32_t     ext_h;          /* raw imageExtent.height */
    uint32_t     ext_d;          /* raw imageExtent.depth */
    uint32_t     reserved;
} vk_cmd_copy_img_to_buf_t;

typedef struct vk_cmd_dispatch_indirect {
    vk_cmd_hdr_t h;
    uint32_t     buf_slot;
    uint32_t     buf_gen;
    uint32_t     byte_offset;
    uint32_t     reserved;
} vk_cmd_dispatch_indirect_t;

/* Raw Vulkan VkImageBlit + VkFilter forwarded verbatim — ARM64 Forge computes mip dims, UVs, flips & elision */
typedef struct vk_cmd_blit_img {
    vk_cmd_hdr_t h;
    uint32_t     src_slot;
    uint32_t     src_gen;
    uint32_t     dst_slot;
    uint32_t     dst_gen;
    uint32_t     filter;          /* raw VkFilter (0=NEAREST, 1=LINEAR) */
    uint32_t     src_mip;         /* raw srcSubresource.mipLevel */
    uint32_t     src_base_layer;  /* raw srcSubresource.baseArrayLayer */
    uint32_t     src_layer_count; /* raw srcSubresource.layerCount */
    uint32_t     dst_mip;         /* raw dstSubresource.mipLevel */
    uint32_t     dst_base_layer;  /* raw dstSubresource.baseArrayLayer */
    uint32_t     dst_layer_count; /* raw dstSubresource.layerCount */
    int32_t      src_x0;          /* raw srcOffsets[0].x */
    int32_t      src_y0;          /* raw srcOffsets[0].y */
    int32_t      src_z0;          /* raw srcOffsets[0].z */
    int32_t      src_x1;          /* raw srcOffsets[1].x */
    int32_t      src_y1;          /* raw srcOffsets[1].y */
    int32_t      src_z1;          /* raw srcOffsets[1].z */
    int32_t      dst_x0;          /* raw dstOffsets[0].x */
    int32_t      dst_y0;          /* raw dstOffsets[0].y */
    int32_t      dst_z0;          /* raw dstOffsets[0].z */
    int32_t      dst_x1;          /* raw dstOffsets[1].x */
    int32_t      dst_y1;          /* raw dstOffsets[1].y */
    int32_t      dst_z1;          /* raw dstOffsets[1].z */
} vk_cmd_blit_img_t;

typedef struct vk_cmd_clear_att {
    vk_cmd_hdr_t h;
    uint32_t     aspect_mask;      /* bit0 = color, bit1 = depth, bit2 = stencil */
    uint32_t     color_attachment; /* raw VkClearAttachment.colorAttachment */
    uint32_t     base_layer;       /* raw VkClearRect.baseArrayLayer */
    uint32_t     layer_count;      /* raw VkClearRect.layerCount */
    int32_t      rect_x, rect_y;   /* raw signed VkOffset2D */
    uint32_t     rect_w, rect_h;
    float        rgba[4];
    float        depth;
    uint32_t     stencil;
} vk_cmd_clear_att_t;

typedef struct vk_cmd_update_buf {
    vk_cmd_hdr_t    h;
    uint32_t        dst_slot;
    uint32_t        dst_gen;
    uint32_t        dst_offset;
    uint32_t        byte_size;
    bs_vk_bulk_ref_t data_ref;
} vk_cmd_update_buf_t;

typedef struct vk_cmd_fill_buf {
    vk_cmd_hdr_t h;
    uint32_t     dst_slot;
    uint32_t     dst_gen;
    uint64_t     dst_offset;
    uint64_t     byte_size; /* raw VkDeviceSize (including VK_WHOLE_SIZE resolved natively on ARM64) */
    uint32_t     fill_u32;
    uint32_t     reserved;
} vk_cmd_fill_buf_t;

typedef struct vk_cmd_clear_img {
    vk_cmd_hdr_t h;
    uint32_t     img_slot;
    uint32_t     img_gen;
    uint32_t     is_depth;    /* 0 = color, 1 = depth/stencil */
    uint32_t     aspect_mask; /* bit0=color, bit1=depth, bit2=stencil */
    uint32_t     width;
    uint32_t     height;
    uint32_t     color_fmt;   /* raw VkFormat (ARM64 subsys_vk translates to Metal pixel format) */
    uint32_t     base_mip;
    uint32_t     mip_count;
    uint32_t     base_layer;
    uint32_t     layer_count;
    float        rgba[4];
    float        depth;
    uint32_t     stencil;
} vk_cmd_clear_img_t;

/* Raw Vulkan VkImageResolve forwarded verbatim — ARM64 Forge inspects sample_count & expands slices */
typedef struct vk_cmd_resolve_img {
    vk_cmd_hdr_t h;
    uint32_t     src_slot;
    uint32_t     src_gen;
    uint32_t     dst_slot;
    uint32_t     dst_gen;
    uint32_t     src_mip;         /* raw srcSubresource.mipLevel */
    uint32_t     src_base_layer;  /* raw srcSubresource.baseArrayLayer */
    uint32_t     src_layer_count; /* raw srcSubresource.layerCount */
    uint32_t     dst_mip;         /* raw dstSubresource.mipLevel */
    uint32_t     dst_base_layer;  /* raw dstSubresource.baseArrayLayer */
    uint32_t     dst_layer_count; /* raw dstSubresource.layerCount */
    int32_t      src_x;           /* raw srcOffset.x */
    int32_t      src_y;           /* raw srcOffset.y */
    int32_t      src_z;           /* raw srcOffset.z */
    int32_t      dst_x;           /* raw dstOffset.x */
    int32_t      dst_y;           /* raw dstOffset.y */
    int32_t      dst_z;           /* raw dstOffset.z */
    uint32_t     ext_w;           /* raw extent.width */
    uint32_t     ext_h;           /* raw extent.height */
    uint32_t     ext_d;           /* raw extent.depth */
    uint32_t     src_aspect;      /* raw srcSubresource.aspectMask */
    uint32_t     dst_aspect;      /* raw dstSubresource.aspectMask */
} vk_cmd_resolve_img_t;

typedef struct vk_cmd_draw_indirect_count {
    vk_cmd_hdr_t h;
    uint32_t     buf_slot;
    uint32_t     buf_gen;
    uint32_t     byte_offset;
    uint32_t     cnt_slot;
    uint32_t     cnt_gen;
    uint32_t     cnt_offset;
    uint32_t     max_draw_count;
    uint32_t     stride;
} vk_cmd_draw_indirect_count_t;

/* Compact host-managed descriptor set bind (24B + optional raw Vulkan set IDs & dynamic offsets) */
#define VK_BIND_DS_FLAG_MULTI 0x2000u
typedef struct vk_cmd_bind_ds_host {
    vk_cmd_hdr_t h;
    uint16_t     set_idx;   /* firstSet (0..7) */
    uint16_t     flags;     /* bits8..11=raw VkPipelineBindPoint, bit12=has_stage_flags, bit13=VK_BIND_DS_FLAG_MULTI */
    uint32_t     ds_id;     /* 1..16383 when bit13==0; set_count when bit13==1 */
    uint32_t     pl_id;     /* ARM64 host PipelineLayout ID (1..4095, 0 = none) */
    uint32_t     dyn_count; /* Trailing uint32_t raw Vulkan dynamic offsets */
    /* bit13==0: inline uint32_t dyn_offsets[dyn_count] (padded to 8B)
     * bit13==1: inline uint32_t ds_ids[ds_id], followed by uint32_t dyn_offsets[dyn_count] (padded to 8B) */
} vk_cmd_bind_ds_host_t;

/* Pure Vulkan push descriptor command — ARM64 subsys_vk updates push shadow & packs Metal ArgBuf/slots */
typedef struct vk_cmd_push_desc_host {
    vk_cmd_hdr_t h;
    uint32_t     pl_id;
    uint16_t     set_idx;
    uint16_t     write_count;
    uint32_t     iub_bytes;
    uint32_t     bind_point; /* raw VkPipelineBindPoint (or raw stage_flags when high bit 0x80000000u set) */
    /* Followed inline by vk_ds_write_ent_t[write_count] then iub_payload[iub_bytes] (8B aligned) */
} vk_cmd_push_desc_host_t;

typedef struct vk_cmd_dispatch {
    vk_cmd_hdr_t h;
    uint32_t     gx, gy, gz;
    uint32_t     base_x, base_y, base_z; /* raw baseGroupX/Y/Z from vkCmdDispatchBase */
    uint32_t     reserved;
} vk_cmd_dispatch_t;

typedef struct vk_cmd_draw {
    vk_cmd_hdr_t h;
    uint32_t     vertex_count;
    uint32_t     instance_count;
    uint32_t     first_vertex;
    uint32_t     first_instance;
} vk_cmd_draw_t;

typedef struct vk_cmd_draw_indexed {
    vk_cmd_hdr_t h;
    uint32_t     index_count;
    uint32_t     instance_count;
    uint32_t     first_index;
    int32_t      vertex_offset;
    uint32_t     first_instance;
    uint32_t     reserved;
} vk_cmd_draw_indexed_t;

typedef struct vk_cmd_draw_indexed_indirect {
    vk_cmd_hdr_t h;
    uint32_t     buf_slot;
    uint32_t     buf_gen;
    uint32_t     byte_offset;
    uint32_t     draw_count;
    uint32_t     stride;
    uint32_t     reserved;
} vk_cmd_draw_indexed_indirect_t;

typedef struct vk_cmd_draw_mesh_tasks {
    vk_cmd_hdr_t h;
    uint32_t     gx;
    uint32_t     gy;
    uint32_t     gz;
} vk_cmd_draw_mesh_tasks_t;

#define VK_DYN_CULL_BIT           (1u << 0)
#define VK_DYN_FRONT_FACE_BIT     (1u << 1)
#define VK_DYN_PRIM_TYPE_BIT      (1u << 2)
#define VK_DYN_DEPTH_TEST_BIT     (1u << 3)
#define VK_DYN_DEPTH_WRITE_BIT    (1u << 4)
#define VK_DYN_DEPTH_OP_BIT       (1u << 5)
#define VK_DYN_STENCIL_REF_BIT    (1u << 6)
#define VK_DYN_RASTER_DISCARD_BIT  (1u << 7)
#define VK_DYN_VB_STRIDE_BIT       (1u << 8)
#define VK_DYN_STENCIL_CMP_MASK_BIT (1u << 9)
#define VK_DYN_STENCIL_WR_MASK_BIT  (1u << 10)
#define VK_DYN_STENCIL_ENABLE_BIT   (1u << 11)
#define VK_DYN_STENCIL_OP_BIT       (1u << 12)
#define VK_DYN_LINE_WIDTH_BIT       (1u << 13)
#define VK_DYN_DEPTH_BOUNDS_BIT     (1u << 14)
#define VK_DYN_DEPTH_BOUNDS_EN_BIT  (1u << 15)
#define VK_DYN_PRIM_RESTART_BIT     (1u << 16)
#define VK_DYN_LINE_STIPPLE_BIT     (1u << 17)
#define VK_DYN_RT_STACK_SIZE_BIT    (1u << 18)

typedef struct vk_cmd_set_dyn_state {
    vk_cmd_hdr_t h;
    uint32_t     mask;
    uint32_t     cull_mode;
    uint32_t     front_face;
    uint32_t     prim_type;
    uint32_t     depth_test;
    uint32_t     depth_write;
    uint32_t     depth_op;
    uint32_t     stencil_ref;
    uint32_t     raster_discard;
    uint32_t     vb_stride_mask;
    uint32_t     vb_strides[16];
    uint32_t     stencil_enable;
    uint32_t     stencil_op_pack; /* face(2) | fail(3)<<2 | pass(3)<<5 | dfail(3)<<8 | cmp(3)<<11 */
    float        line_width;
    float        depth_bounds_min;
    float        depth_bounds_max;
    uint32_t     depth_bounds_enable;
    uint32_t     prim_restart_enable;
    uint32_t     line_stipple_factor;
    uint32_t     line_stipple_pattern;
    uint32_t     rt_stack_size;
} vk_cmd_set_dyn_state_t;

typedef struct vk_cmd_set_rendering_locs {
    vk_cmd_hdr_t h;
    uint32_t     is_input_indices; /* 0 = attachment locations, 1 = input attachment indices */
    uint32_t     count;
    uint32_t     locs[VK_WIRE_MAX_COLOR_ATTS];
    uint32_t     depth_idx;
    uint32_t     stencil_idx;
} vk_cmd_set_rendering_locs_t;

typedef struct vk_host_img_transition_pkt {
    uint32_t tex_slot;
    uint32_t tex_gen;
    uint32_t old_layout;
    uint32_t new_layout;
    uint32_t aspect_mask;
    uint32_t base_mip;
    uint32_t mip_count;
    uint32_t base_layer;
    uint32_t layer_count;
    uint32_t reserved;
} vk_host_img_transition_pkt_t;

typedef struct vk_ask_pipe_cache_has_payload {
    uint32_t             is_compute;
    uint32_t             mod0;
    uint32_t             mod1;
    uint32_t             spec0_cnt;
    uint32_t             spec1_cnt;
    uint32_t             cache_valid;
    uint32_t             cache_had_init;
    uint32_t             cache_built_cnt;
    vk_wire_spec_const_t spec0[VK_WIRE_MAX_SPECS];
    vk_wire_spec_const_t spec1[VK_WIRE_MAX_SPECS];
} vk_ask_pipe_cache_has_payload_t;

typedef struct vk_cmd_set_raster_state {
    vk_cmd_hdr_t h;
    uint32_t     mask; /* CORE_RASTER_*_BIT; bit 4 = depth_bias_enable toggle */
    float        depth_bias;
    float        slope_scale;
    float        bias_clamp;
    uint32_t     depth_clip_clamp;
    uint32_t     fill_mode_lines;
    uint32_t     depth_bias_enable;
    float        blend_rgba[4];
} vk_cmd_set_raster_state_t;

/* Ring A Wire Packets (x86/x64 vulkan-1.dll -> ARM64 subsys_vk) */
enum vk_ask_query_type {
    VK_ASK_PROPS             = 1u,
    VK_ASK_PIPE_CACHE_SIZE   = 2u,
    VK_ASK_PIPE_CACHE_DATA   = 3u,
    VK_ASK_SURFACE_CAPS      = 4u,
    VK_ASK_PIPE_CACHE_HAS    = 5u,
    VK_ASK_PIPE_CACHE_UPLOAD = 6u,
    VK_ASK_DSL_SUPPORT       = 7u,
    VK_ASK_IMG_MEM_REQ       = 8u,
    VK_ASK_BUF_MEM_REQ       = 9u,
    VK_ASK_IMG_SUBRES_LAYOUT = 10u,
    VK_ASK_CAPS_BLOB         = 11u,
    VK_ASK_IMG_FMT_PROPS     = 12u,
    VK_ASK_BUF_BDA           = 13u,
    VK_ASK_FMT_PROPS         = 14u,
    VK_ASK_QUERY_RESULTS     = 15u,
    VK_ASK_EVENT_STATUS      = 16u,
    VK_ASK_WAIT_COMPILE      = 17u,
    VK_ASK_FENCE_CREATE      = 18u,
    VK_ASK_FENCE_STATUS      = 19u,
    VK_ASK_CMDPOOL_CREATE    = 20u,
    /* 21u retired: pNext chain filled directly via typed bs_vk_fe_pnext_* */
    VK_ASK_ALLOC_ID          = 22u,
    VK_ASK_SYNC_COMMIT       = 23u,
    VK_ASK_DESCPOOL_CREATE   = 24u,
    VK_ASK_DS_ALLOC          = 25u,
    VK_ASK_SEM_VALUE         = 26u, /* Shot 96: Query MTLSharedEvent timeline semaphore value */
    VK_ASK_SPARSE_TILE       = 27u, /* Shot 97: Query sparse tile dimensions & page bytes */
    VK_ASK_RATE_MAP_SIZE     = 28u, /* Shot 98: Query VRS rate map physical size & param buffer size */
    VK_ASK_RT_SIZES          = 29u, /* Shot 100: Query BLAS/TLAS build & scratch sizes */
    VK_ASK_MEM_BUDGET        = 30u, /* Query live process-wide Metal/bs_mem GPU heap budget & usage */
    VK_ASK_HOST_IMG_READ     = 31u, /* VK_EXT_host_image_copy vkCopyImageToMemory via bs_mem + anvil */
    VK_ASK_RT_GROUP_HANDLES  = 32u, /* Wave 4B-5: vkGetRayTracingShaderGroupHandlesKHR */
    VK_ASK_RT_AS_ADDR        = 33u  /* Wave 4B-5: vkGetAccelerationStructureDeviceAddressKHR */
};

enum vk_alloc_id_kind {
    VK_ALLOC_ID_DSL    = 1u,
    VK_ALLOC_ID_SHADER = 2u,
    VK_ALLOC_ID_CMDBUF = 3u,
    VK_ALLOC_ID_TEX    = 4u,
    VK_ALLOC_ID_RP     = 5u,
    VK_ALLOC_ID_FB     = 6u,
    VK_ALLOC_ID_PL     = 7u,
    VK_ALLOC_ID_GPSO   = 8u,
    VK_ALLOC_ID_CPSO   = 9u,
    VK_ALLOC_ID_RT_PSO = 10u,
    VK_ALLOC_ID_QPOOL  = 11u,
    VK_ALLOC_ID_EVENT  = 12u,
    VK_ALLOC_ID_BUF    = 13u,
    VK_ALLOC_ID_MEM    = 14u,
    VK_ALLOC_ID_SMP    = 15u,
    VK_ALLOC_ID_RT_AS  = 16u
};

enum vk_alloc_id_mode {
    VK_ALLOC_ID_MODE_NORMAL = 0u,
    VK_ALLOC_ID_MODE_TOP    = 1u,
    VK_ALLOC_ID_MODE_CLAIM  = 2u
};

/* Raw Vulkan descriptor payloads for Forge-computed memory requirements & subresource layouts */
typedef struct vk_ask_mem_req_in {
    uint32_t kind;         /* 0 = buffer, 1 = image */
    uint32_t format;       /* raw VkFormat */
    uint32_t image_type;   /* raw VkImageType */
    uint32_t tiling;       /* raw VkImageTiling */
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t mip_levels;
    uint32_t array_layers;
    uint32_t sample_count;
    uint32_t usage;        /* raw usage flags */
    uint32_t flags;        /* raw create flags */
    uint64_t byte_size;    /* raw VkBufferCreateInfo.size */
    uint32_t plane_aspect; /* optional VkImagePlaneMemoryRequirementsInfo.planeAspect (0 = whole) */
    uint32_t reserved;
} vk_ask_mem_req_in_t;

typedef struct vk_ans_mem_req_pkt {
    uint32_t qid;
    uint32_t memory_type_bits;
    uint64_t size;
    uint64_t alignment;
} vk_ans_mem_req_pkt_t;

typedef struct vk_ask_subres_layout_in {
    uint32_t format;        /* raw VkFormat */
    uint32_t image_type;    /* raw VkImageType */
    uint32_t width;         /* base image width */
    uint32_t height;        /* base image height */
    uint32_t depth;         /* base image depth */
    uint32_t mip_levels;    /* total mipLevels */
    uint32_t array_layers;  /* total arrayLayers */
    uint32_t aspect_mask;   /* raw VkImageAspectFlags */
    uint32_t mip_level;     /* target mipLevel */
    uint32_t array_layer;   /* target arrayLayer */
    uint32_t reg_w;         /* optional host-copy region extent (0 = full mip) */
    uint32_t reg_h;
    uint32_t reg_d;
    uint32_t mem_row_len;   /* optional host-copy memoryRowLength (0 = reg_w) */
    uint32_t mem_img_h;     /* optional host-copy memoryImageHeight (0 = reg_h) */
    uint32_t layer_count;   /* optional host-copy layerCount (0 = 1) */
    uint32_t img_flags;     /* raw VkImageCreateFlags (e.g. VK_WIRE_IMG_CREATE_DISJOINT) */
    uint32_t reserved;
} vk_ask_subres_layout_in_t;

typedef struct vk_ans_subres_layout_pkt {
    uint32_t qid;
    uint32_t reserved;
    uint64_t offset;
    uint64_t size;
    uint64_t row_pitch;
    uint64_t array_pitch;
    uint64_t depth_pitch;
} vk_ans_subres_layout_pkt_t;

typedef struct vk_ask_pkt {
    uint32_t        qid;
    uint32_t        query_type; /* vk_ask_query_type */
    uint32_t        arg0;       /* DATA: cap | CACHE_HAS: vs/cs_mod_id | ALLOC_ID: vk_alloc_id_kind */
    uint32_t        arg1;       /* SIZE/DATA: empty_only | CACHE_HAS: fs_mod_id | ALLOC_ID: pool_id or vk_alloc_id_mode */
    bs_vk_bulk_ref_t bulk_ref;   /* Optional UMA buffer for bulk answers (e.g. VK_ASK_PIPE_CACHE_DATA) */
    char            proc_name[64]; /* Guest executable basename for host-side driver quirks */
    uint64_t        aux_u64;    /* CACHE_HAS: spec hash | ALLOC_ID (CLAIM): wanted slot ID */
} vk_ask_pkt_t;

typedef struct vk_ans_cache_pkt {
    uint32_t qid;
    uint32_t status;      /* SIZE/DATA: 0=ok, 1=incomplete, 2=err | CACHE_HAS: 0=hit, 1=miss | ALLOC_ID: 0=ok, 2=err */
    uint32_t byte_size;   /* SIZE/DATA: bytes | ALLOC_ID: host-owned generation (>=1 for gen pools, 0 otherwise) */
    uint32_t entry_count; /* CACHE: entry count | ALLOC_ID: allocated host slot ID */
} vk_ans_cache_pkt_t;

#define VK_DS_ALLOC_INLINE_MAX  64u
#define VK_DS_ALLOC_HAS_VAR_BIT 0x80000000u
typedef struct vk_ans_ds_alloc_pkt {
    uint32_t qid;
    int32_t  vk_result; /* 0 = VK_SUCCESS, -1000069000 = VK_ERROR_OUT_OF_POOL_MEMORY */
    uint32_t count;
    uint32_t reserved;
    uint32_t ds_ids[VK_DS_ALLOC_INLINE_MAX];
} vk_ans_ds_alloc_pkt_t;

typedef struct vk_ans_sync_pkt {
    uint32_t qid;
    uint32_t status;       /* 0 = ok / VK_SUCCESS, 1 = VK_NOT_READY, 2 = err */
    uint64_t committed_fn; /* Forge's authoritative monotonic frame/sync sequence number */
    uint64_t wait_fn;      /* Authoritative done_up_to_n target to wait for (0 = no wait) */
} vk_ans_sync_pkt_t;

typedef struct vk_ans_mem_budget_pkt {
    uint32_t qid;
    uint32_t reserved;
    uint64_t heap_budget;
    uint64_t heap_usage;
} vk_ans_mem_budget_pkt_t;

typedef struct vk_ans_surface_caps_pkt {
    uint32_t qid;
    uint32_t current_w;
    uint32_t current_h;
    uint32_t min_w;
    uint32_t min_h;
    uint32_t max_w;
    uint32_t max_h;
    uint32_t display_w;
    uint32_t display_h;
    uint32_t refresh_hz;
    uint32_t min_image_count;
    uint32_t max_image_count;
    uint32_t supported_usage;
    uint32_t format_count;
    uint32_t formats[8];       /* raw VkFormat */
    uint32_t color_spaces[8];  /* raw VkColorSpaceKHR */
    uint32_t present_mode_count;
    uint32_t present_modes[4]; /* raw VkPresentModeKHR */
} vk_ans_surface_caps_pkt_t;

typedef struct vk_pipe_cache_ctrl_pkt {
    uint32_t        op;        /* 1 = LOAD initial VkPipelineCache blob into ARM64 pipeline cache */
    uint32_t        byte_size;
    bs_vk_bulk_ref_t data_ref;
} vk_pipe_cache_ctrl_pkt_t;

/* Format capability class encoded by ARM64 Forge
 * (0=unsupported, 1=vertex-only, 2=color+storage, 3=sampled-only/bc, 4=depth-stencil, 5=color-no-storage) */
enum vk_fmt_cap_class {
    VK_FMT_CAP_NONE             = 0u,
    VK_FMT_CAP_VERTEX           = 1u,
    VK_FMT_CAP_COLOR            = 2u,
    VK_FMT_CAP_BC               = 3u,
    VK_FMT_CAP_DS               = 4u,
    VK_FMT_CAP_COLOR_NO_STORAGE = 5u
};

/* ARM64 Forge feature bitmasks unpacked verbatim by the Metal-blind x86 Facade */
#define VK_FEAT_CORE_ROBUST_BUF              (1ull << 0)
#define VK_FEAT_CORE_LARGE_POINTS            (1ull << 1)
#define VK_FEAT_CORE_SAMPLER_ANISO           (1ull << 2)
#define VK_FEAT_CORE_FILL_NON_SOLID          (1ull << 3)
#define VK_FEAT_CORE_TESSELLATION            (1ull << 4)
#define VK_FEAT_CORE_FULL_DRAW_UINT32        (1ull << 5)
#define VK_FEAT_CORE_FRAG_STORES_ATOMICS     (1ull << 6)
#define VK_FEAT_CORE_VERT_STORES_ATOMICS     (1ull << 7)
#define VK_FEAT_CORE_INDEPENDENT_BLEND       (1ull << 8)
#define VK_FEAT_CORE_DUAL_SRC_BLEND          (1ull << 9)
#define VK_FEAT_CORE_DRAW_IND_FIRST_INST     (1ull << 10)
#define VK_FEAT_CORE_MULTI_DRAW_IND          (1ull << 11)
#define VK_FEAT_CORE_DEPTH_CLAMP             (1ull << 12)
#define VK_FEAT_CORE_DEPTH_BIAS_CLAMP        (1ull << 13)
#define VK_FEAT_CORE_IMAGE_CUBE_ARRAY        (1ull << 14)
#define VK_FEAT_CORE_SAMPLE_RATE_SHADING     (1ull << 15)
#define VK_FEAT_CORE_TEX_COMP_BC             (1ull << 16)
#define VK_FEAT_CORE_SHADER_CLIP_DIST        (1ull << 17)
#define VK_FEAT_CORE_SHADER_CULL_DIST        (1ull << 18)
#define VK_FEAT_CORE_DYN_IDX_UBO             (1ull << 19)
#define VK_FEAT_CORE_DYN_IDX_SAMPLED_IMG     (1ull << 20)
#define VK_FEAT_CORE_DYN_IDX_SSBO            (1ull << 21)
#define VK_FEAT_CORE_DYN_IDX_STORAGE_IMG     (1ull << 22)
#define VK_FEAT_CORE_IMAGE_GATHER_EXT        (1ull << 23)
#define VK_FEAT_CORE_STORAGE_IMG_EXT_FMT     (1ull << 24)
#define VK_FEAT_CORE_STORAGE_IMG_RD_NO_FMT   (1ull << 25)
#define VK_FEAT_CORE_STORAGE_IMG_WR_NO_FMT   (1ull << 26)
#define VK_FEAT_CORE_SHADER_INT16            (1ull << 27)
#define VK_FEAT_CORE_SHADER_INT64            (1ull << 28)
#define VK_FEAT_CORE_OCCLUSION_PRECISE       (1ull << 29)
#define VK_FEAT_CORE_DEPTH_BOUNDS            (1ull << 30)
#define VK_FEAT_CORE_INHERITED_QUERIES       (1ull << 31)
#define VK_FEAT_CORE_ALPHA_TO_ONE            (1ull << 32)
#define VK_FEAT_CORE_VAR_MULTISAMPLE         (1ull << 33)
#define VK_FEAT_CORE_SHADER_MIN_LOD          (1ull << 34)
#define VK_FEAT_CORE_MULTI_VIEWPORT          (1ull << 35)
#define VK_FEAT_CORE_SHADER_FLOAT64          (1ull << 36)
#define VK_FEAT_CORE_TEX_COMP_ETC2           (1ull << 37)
#define VK_FEAT_CORE_TEX_COMP_ASTC_LDR       (1ull << 38)
#define VK_FEAT_CORE_GEOMETRY_SHADER         (1ull << 39)
#define VK_FEAT_CORE_TESS_GEOM_POINT_SIZE    (1ull << 40)
#define VK_FEAT_CORE_PIPELINE_STATISTICS     (1ull << 41)
#define VK_FEAT_CORE_WIDE_LINES              (1ull << 42)
#define VK_FEAT_CORE_LOGIC_OP                (1ull << 43)

#define VK_FEAT_V11_STORAGE_16               (1u << 0)
#define VK_FEAT_V11_MULTIVIEW                (1u << 1)
#define VK_FEAT_V11_VAR_POINTERS             (1u << 2)
#define VK_FEAT_V11_YCBCR                    (1u << 3)
#define VK_FEAT_V11_DRAW_PARAMS              (1u << 4)
#define VK_FEAT_V11_MULTIVIEW_GS             (1u << 5)
#define VK_FEAT_V11_MULTIVIEW_TESS           (1u << 6)

#define VK_FEAT_V12_MIRROR_CLAMP             (1u << 0)
#define VK_FEAT_V12_DRAW_IND_COUNT           (1u << 1)
#define VK_FEAT_V12_STORAGE_8                (1u << 2)
#define VK_FEAT_V12_FLOAT16_INT8             (1u << 3)
#define VK_FEAT_V12_DESC_INDEXING            (1u << 4)
#define VK_FEAT_V12_SCALAR_BLOCK_LAYOUT      (1u << 5)
#define VK_FEAT_V12_IMAGELESS_FB             (1u << 6)
#define VK_FEAT_V12_UBO_STD_LAYOUT           (1u << 7)
#define VK_FEAT_V12_SUBGROUP_EXT_TYPES       (1u << 8)
#define VK_FEAT_V12_SEP_DS_LAYOUTS           (1u << 9)
#define VK_FEAT_V12_HOST_QUERY_RESET         (1u << 10)
#define VK_FEAT_V12_TIMELINE_SEMAPHORE       (1u << 11)
#define VK_FEAT_V12_BUFFER_DEVICE_ADDR       (1u << 12)
#define VK_FEAT_V12_VULKAN_MEM_MODEL         (1u << 13)
#define VK_FEAT_V12_SUBGROUP_BCAST_DYN       (1u << 14)
#define VK_FEAT_V12_SHADER_OUT_VP_LAYER      (1u << 15)
#define VK_FEAT_V12_SAMPLER_MINMAX           (1u << 16)
#define VK_FEAT_V12_BDA_CAPTURE_REPLAY       (1u << 17)

#define VK_FEAT_V13_ROBUST_IMAGE_ACCESS      (1u << 0)
#define VK_FEAT_V13_INLINE_UNIFORM_BLOCK     (1u << 1)
#define VK_FEAT_V13_PIPE_CACHE_CONTROL       (1u << 2)
#define VK_FEAT_V13_PRIVATE_DATA             (1u << 3)
#define VK_FEAT_V13_DEMOTE_HELPER            (1u << 4)
#define VK_FEAT_V13_TERMINATE_INVOCATION     (1u << 5)
#define VK_FEAT_V13_SUBGROUP_SIZE_CTRL       (1u << 6)
#define VK_FEAT_V13_SYNC2                    (1u << 7)
#define VK_FEAT_V13_ZERO_INIT_WG_MEM         (1u << 8)
#define VK_FEAT_V13_DYNAMIC_RENDERING        (1u << 9)
#define VK_FEAT_V13_INT_DOT_PRODUCT          (1u << 10)
#define VK_FEAT_V13_MAINTENANCE4             (1u << 11)
#define VK_FEAT_V13_EXT_DYN_STATE            (1u << 12)
#define VK_FEAT_V13_EXT_DYN_STATE_2          (1u << 13)
#define VK_FEAT_V13_TEXEL_BUF_ALIGN          (1u << 14)
#define VK_FEAT_V13_TEX_COMP_ASTC_HDR        (1u << 15)

#define VK_FEAT_V14_GLOBAL_PRIO_QUERY        (1u << 0)
#define VK_FEAT_V14_SUBGROUP_ROTATE          (1u << 1)
#define VK_FEAT_V14_FLOAT_CONTROLS2          (1u << 2)
#define VK_FEAT_V14_EXPECT_ASSUME            (1u << 3)
#define VK_FEAT_V14_LINE_RASTER              (1u << 4)
#define VK_FEAT_V14_VTX_ATTR_DIVISOR         (1u << 5)
#define VK_FEAT_V14_DYN_RENDER_LOCAL_READ    (1u << 6)
#define VK_FEAT_V14_MAINTENANCE5             (1u << 7)
#define VK_FEAT_V14_MAINTENANCE6             (1u << 8)
#define VK_FEAT_V14_PIPE_ROBUSTNESS          (1u << 9)
#define VK_FEAT_V14_HOST_IMAGE_COPY          (1u << 10)
#define VK_FEAT_V14_PUSH_DESCRIPTOR          (1u << 11)
#define VK_FEAT_V14_INDEX_TYPE_UINT8         (1u << 12)
#define VK_FEAT_V14_MESH_SHADER              (1u << 13)
#define VK_FEAT_V14_RAY_TRACING              (1u << 14)
#define VK_FEAT_V14_SAMPLE_LOCS              (1u << 15)
#define VK_FEAT_V14_METALFX                  (1u << 16)
#define VK_FEAT_V14_FRAME_INTERP             (1u << 17)
#define VK_FEAT_V14_RAY_TRACING_PIPE         (1u << 18)
#define VK_FEAT_V14_IMAGE_VIEW_MIN_LOD       (1u << 19)
#define VK_FEAT_V14_DYN_RENDER_UNUSED_ATT    (1u << 20)
#define VK_FEAT_V14_ATOMIC_FLOAT_F32         (1u << 21)
#define VK_FEAT_V14_ATOMIC_FLOAT2_F32        (1u << 22)
#define VK_FEAT_V14_ATOMIC_FLOAT2_F16        (1u << 23)
#define VK_FEAT_V14_RAY_TRACING_MAINT1       (1u << 24)
#define VK_FEAT_V14_RAY_TRACING_POS_FETCH    (1u << 25)
#define VK_FEAT_V14_DEPTH_CLIP_ENABLE        (1u << 26)
#define VK_FEAT_V14_ROBUSTNESS2_BUF          (1u << 27)
#define VK_FEAT_V14_NULL_DESCRIPTOR          (1u << 28)
#define VK_FEAT_V14_TRANSFORM_FEEDBACK       (1u << 29)
#define VK_FEAT_V14_GEOMETRY_STREAMS         (1u << 30)
#define VK_FEAT_V14_MUTABLE_DESC_TYPE        (1u << 31)

#define VK_FEAT_EXT_ROBUSTNESS2_IMG          (1u << 0)

#define VK_RT_BUILD_FLAG_VK_INSTANCES        (1u << 0) /* build_desc.reserved: inst_buf contains VkAccelerationStructureInstanceKHR[64B] */
#define VK_RT_BUILD_FLAG_PTR_ARRAY           (1u << 1) /* build_desc.reserved: inst_buf contains VkDeviceAddress[8B] pointers to instances */
#define VK_RT_BUILD_FLAG_ALLOW_DATA_ACCESS   (1u << 2) /* build_desc.reserved: BLAS embeds per-triangle 48B object-space vertex positions */
#define VK_RT_AS_ADDR_BASE                   0x600000000000ull
#define VK_MEM_OPAQUE_ADDR_BASE              0x0008000000000000ull

typedef struct vk_ans_props_pkt {
    uint32_t qid;
    uint32_t api_version;
    uint32_t driver_version;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t device_type;
    uint32_t driver_id;
    uint32_t max_image_dim_2d;
    uint32_t max_image_dim_3d;
    uint32_t max_array_layers;
    uint32_t max_mip_levels;
    uint32_t sample_counts;
    uint32_t max_push_constants;
    uint32_t subgroup_size;
    uint32_t max_color_attachments;
    uint32_t max_viewports;
    uint32_t max_vtx_attrs;
    uint32_t max_vtx_binds;
    uint32_t max_bound_desc_sets;
    uint32_t max_compute_shared_mem;
    uint32_t max_compute_wg_invocations;
    uint32_t max_uniform_buf_range;
    uint32_t max_storage_buf_range;
    uint32_t max_sampler_anisotropy;
    uint32_t min_ubo_align;
    uint32_t min_ssbo_align;
    uint32_t feature_quirks;    /* bit0 = force tessellationShader (ARM64 driver quirk) */
    uint32_t cache_disk_loaded; /* 1 if ARM64 Forge has a warm shader cache loaded on disk */
    uint32_t cache_entry_count; /* Current compiled entries in pipeline archive cache */
    uint32_t feat_v11;
    uint32_t feat_v12;
    uint32_t feat_v13;
    uint32_t feat_v14;
    uint64_t feat_core;
    uint64_t uma_heap_bytes;
    uint64_t uma_budget_bytes;
    uint32_t mem_type_count;
    uint32_t mem_type_flags[4];
    uint32_t native_fmt_bits[8]; /* 256-bit support mask for VkFormat 0..255 */
    uint32_t native_fmt_a8;      /* 1 if VK_FORMAT_A8_UNORM (1000470001) supported */
    uint32_t max_memory_allocations;  /* Authoritative ARM64 Forge VK_MAX_HOST_MEM - 1 */
    uint32_t max_sampler_allocations; /* Authoritative ARM64 Forge virtual VkSampler cap */
    uint32_t feat_ext;                /* Extended Vulkan feature bits (VK_FEAT_EXT_*) */
    uint8_t  pipeline_cache_uuid[16];
    char     device_name[64];
    char     driver_name[64];
    char     driver_info[64];
} vk_ans_props_pkt_t;

/* Authoritative ARM64 Forge capability blob transferred ONCE at startup via UMA bulk_ref (VK_ASK_CAPS_BLOB).
 * x86 Facade caches this verbatim in Store and NEVER synthesizes limits, features, format masks, or extensions. */
typedef struct vk_wire_fmt_feats {
    uint64_t linear;
    uint64_t optimal;
    uint64_t buffer;
} vk_wire_fmt_feats_t;

typedef struct vk_wire_ext_prop {
    char     name[64];
    uint32_t spec_version;
} vk_wire_ext_prop_t;

typedef struct vk_wire_qfam_prop {
    uint32_t queue_flags;
    uint32_t queue_count;
    uint32_t timestamp_valid_bits;
    uint32_t gran_w;
    uint32_t gran_h;
    uint32_t gran_d;
} vk_wire_qfam_prop_t;

typedef struct vk_wire_limits {
    uint32_t max_texel_buffer_elements;
    uint32_t max_per_stage_samplers;
    uint32_t max_per_stage_ubos;
    uint32_t max_per_stage_ssbos;
    uint32_t max_per_stage_sampled_imgs;
    uint32_t max_per_stage_storage_imgs;
    uint32_t max_per_stage_input_atts;
    uint32_t max_per_stage_resources;
    uint32_t max_desc_set_samplers;
    uint32_t max_desc_set_ubos;
    uint32_t max_desc_set_ubos_dyn;
    uint32_t max_desc_set_ssbos;
    uint32_t max_desc_set_ssbos_dyn;
    uint32_t max_desc_set_sampled_imgs;
    uint32_t max_desc_set_storage_imgs;
    uint32_t max_desc_set_input_atts;
    uint32_t max_vtx_attr_offset;
    uint32_t max_vtx_bind_stride;
    uint32_t max_tess_gen_level;
    uint32_t max_tess_patch_size;
    uint32_t max_tess_ctrl_in_comp;
    uint32_t max_tess_ctrl_out_comp;
    uint32_t max_tess_ctrl_patch_out_comp;
    uint32_t max_tess_ctrl_total_out_comp;
    uint32_t max_tess_eval_in_comp;
    uint32_t max_tess_eval_out_comp;
    uint32_t max_geom_invocations;
    uint32_t max_geom_in_comp;
    uint32_t max_geom_out_comp;
    uint32_t max_geom_out_verts;
    uint32_t max_geom_total_out_comp;
    uint32_t max_vtx_out_comp;
    uint32_t max_frag_in_comp;
    uint32_t max_compute_wg_count[3];
    uint32_t max_compute_wg_size_z;
    uint32_t storage_img_sample_counts;
    uint32_t min_texel_buf_offset_align;
    uint32_t min_mem_map_align;
    uint32_t buf_img_granularity;
    uint32_t opt_buf_copy_offset_align;
    uint32_t opt_buf_copy_row_pitch_align;
    uint32_t non_coherent_atom_size;
    float    max_sampler_lod_bias;
    uint32_t max_draw_indexed_index_val;
    uint32_t max_draw_indirect_count;
    uint32_t max_frag_dual_src_atts;
    uint32_t max_frag_combined_out_res;
    uint32_t sub_pixel_prec_bits;
    uint32_t sub_texel_prec_bits;
    uint32_t mipmap_prec_bits;
    uint32_t viewport_sub_pixel_bits;
    int32_t  min_texel_offset;
    uint32_t max_texel_offset;
    int32_t  min_texel_gather_offset;
    uint32_t max_texel_gather_offset;
    float    min_interp_offset;
    float    max_interp_offset;
    uint32_t sub_pixel_interp_offset_bits;
    uint32_t max_sample_mask_words;
    uint32_t max_clip_distances;
    uint32_t max_cull_distances;
    uint32_t max_combined_clip_cull_dist;
    uint32_t discrete_queue_priorities;
    float    point_size_range[2];
    float    line_width_range[2];
    float    point_size_granularity;
    float    line_width_granularity;
    uint32_t standard_sample_locations;
    float    timestamp_period;
    uint32_t timestamp_compute_and_gfx;
} vk_wire_limits_t;

/* Named Vulkan capability/stage bitmasks carried across the wire (0 raw hex masks) */
#define VK_WIRE_STAGE_VERTEX_BIT                  0x00000001u
#define VK_WIRE_STAGE_TESSELLATION_CONTROL_BIT    0x00000002u
#define VK_WIRE_STAGE_TESSELLATION_EVALUATION_BIT 0x00000004u
#define VK_WIRE_STAGE_GEOMETRY_BIT                0x00000008u
#define VK_WIRE_STAGE_FRAGMENT_BIT                0x00000010u
#define VK_WIRE_STAGE_COMPUTE_BIT                 0x00000020u
#define VK_WIRE_STAGE_TASK_BIT_EXT                0x00000040u
#define VK_WIRE_STAGE_MESH_BIT_EXT                0x00000080u
#define VK_WIRE_STAGE_RAYGEN_BIT_KHR              0x00000100u
#define VK_WIRE_STAGE_ANY_HIT_BIT_KHR             0x00000200u
#define VK_WIRE_STAGE_CLOSEST_HIT_BIT_KHR         0x00000400u
#define VK_WIRE_STAGE_MISS_BIT_KHR                0x00000800u
#define VK_WIRE_STAGE_INTERSECTION_BIT_KHR        0x00001000u
#define VK_WIRE_STAGE_CALLABLE_BIT_KHR            0x00002000u

#define VK_WIRE_SUBGROUP_FEATURE_BASIC_BIT            0x00000001u
#define VK_WIRE_SUBGROUP_FEATURE_VOTE_BIT             0x00000002u
#define VK_WIRE_SUBGROUP_FEATURE_ARITHMETIC_BIT       0x00000004u
#define VK_WIRE_SUBGROUP_FEATURE_BALLOT_BIT           0x00000008u
#define VK_WIRE_SUBGROUP_FEATURE_SHUFFLE_BIT          0x00000010u
#define VK_WIRE_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT 0x00000020u
#define VK_WIRE_SUBGROUP_FEATURE_CLUSTERED_BIT        0x00000040u
#define VK_WIRE_SUBGROUP_FEATURE_QUAD_BIT             0x00000080u
#define VK_WIRE_SUBGROUP_FEATURE_ROTATE_BIT           0x00000200u
#define VK_WIRE_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT 0x00000400u

#define VK_WIRE_FLOAT_INDEP_32_ONLY               0u
#define VK_WIRE_FLOAT_INDEP_ALL                   1u
#define VK_WIRE_FLOAT_INDEP_NONE                  2u
#define VK_WIRE_FLOAT_CTRL_PRESERVE_F16           (1u << 0)
#define VK_WIRE_FLOAT_CTRL_PRESERVE_F32           (1u << 1)
#define VK_WIRE_FLOAT_CTRL_DENORM_F16             (1u << 2)
#define VK_WIRE_FLOAT_CTRL_DENORM_F32             (1u << 3)
#define VK_WIRE_FLOAT_CTRL_RTE_F16                (1u << 4)
#define VK_WIRE_FLOAT_CTRL_RTE_F32                (1u << 5)
#define VK_WIRE_FLOAT_CTRL_ALL_16_32              0x3Fu
#define VK_WIRE_RESOLVE_SAMPLE_ZERO_BIT           0x00000001u

#define VK_WIRE_V14_BOOL_LOCAL_READ_DS            (1u << 0)
#define VK_WIRE_V14_BOOL_LOCAL_READ_MS            (1u << 1)
#define VK_WIRE_V14_BOOL_EARLY_COV                (1u << 2)
#define VK_WIRE_V14_BOOL_EARLY_SM                 (1u << 3)
#define VK_WIRE_V14_BOOL_DS_SWIZ_ONE              (1u << 4)
#define VK_WIRE_V14_BOOL_POLY_PT_SZ               (1u << 5)
#define VK_WIRE_V14_BOOL_NON_STRICT_1             (1u << 6)
#define VK_WIRE_V14_BOOL_NON_STRICT_W             (1u << 7)
#define VK_WIRE_V14_BOOL_BLK_TEXEL                (1u << 8)
#define VK_WIRE_V14_BOOL_FSR_CLAMP                (1u << 9)
#define VK_WIRE_V14_BOOL_IDENT_MEM_REQ            (1u << 10)

typedef struct vk_wire_ext_props {
    uint32_t conform_major, conform_minor, conform_subminor, conform_patch;
    uint32_t subgroup_supported_stages;
    uint32_t subgroup_supported_ops;
    uint32_t subgroup_quad_all_stages;
    uint32_t subgroup_req_stages;
    uint32_t max_per_set_descriptors;
    uint32_t reserved0;
    uint64_t max_memory_alloc_size;
    uint32_t denorm_independence;
    uint32_t rounding_independence;
    uint32_t float_ctrl_flags; /* bit0..5: signedZero16/32, denorm16/32, rte16/32 */
    uint32_t max_uab_in_all_pools;
    uint32_t max_per_stage_uab_samplers;
    uint32_t max_per_stage_uab_ubos;
    uint32_t max_per_stage_uab_ssbos;
    uint32_t max_per_stage_uab_sampled_imgs;
    uint32_t max_per_stage_uab_storage_imgs;
    uint32_t max_per_stage_uab_resources;
    uint32_t max_ds_uab_samplers;
    uint32_t max_ds_uab_ubos;
    uint32_t max_ds_uab_ssbos;
    uint32_t max_ds_uab_sampled_imgs;
    uint32_t max_ds_uab_storage_imgs;
    uint32_t depth_resolve_modes;
    uint32_t stencil_resolve_modes;
    uint64_t max_timeline_sem_diff;
    uint32_t max_iub_size;
    uint32_t max_per_stage_iubs;
    uint32_t max_ds_iubs;
    uint32_t reserved1;
    uint64_t max_buffer_size;
    uint32_t line_sub_pixel_prec_bits;
    uint32_t max_vtx_attrib_divisor;
    uint32_t supports_nonzero_first_inst;
    uint32_t max_push_descriptors;
    uint32_t v14_bool_flags; /* bit0=localReadDS, bit1=localReadMS, bit2=earlyCov, bit3=earlySM, bit4=dsSwizOne, bit5=polyPtSz, bit6=nonStrict1, bit7=nonStrictW, bit8=blkTexel, bit9=fsrClamp, bit10=identMemReq */
    uint32_t max_combined_img_smp_desc_cnt;
    uint32_t dot_prod_accel_mask; /* bits 0..11 for 8/4x8/16/32 U/S/M */
} vk_wire_ext_props_t;

#define VK_WIRE_MAX_INST_EXTS 32u
#define VK_WIRE_MAX_DEV_EXTS  160u

typedef struct vk_wire_caps_blob {
    uint32_t            version;
    uint32_t            default_in_flight;
    uint32_t            render_area_gran_w;
    uint32_t            render_area_gran_h;
    uint32_t            queue_family_count;
    uint32_t            dev_ext_count;
    uint32_t            inst_ext_count;
    uint32_t            reserved_hdr;
    vk_wire_qfam_prop_t queue_families[4];
    vk_wire_ext_prop_t  inst_exts[VK_WIRE_MAX_INST_EXTS];
    vk_wire_ext_prop_t  dev_exts[VK_WIRE_MAX_DEV_EXTS];
    vk_wire_limits_t    limits;
    vk_wire_ext_props_t ext_props;
    vk_wire_fmt_feats_t fmt_feats[256];
    vk_wire_fmt_feats_t fmt_a8_feats;
} vk_wire_caps_blob_t;

typedef struct vk_ask_img_fmt_props_in {
    uint32_t format;
    uint32_t image_type;
    uint32_t tiling;
    uint32_t usage;
    uint32_t flags;
    uint32_t reserved;
} vk_ask_img_fmt_props_in_t;

typedef struct vk_ans_img_fmt_props_pkt {
    uint32_t qid;
    int32_t  vk_result; /* 0 = VK_SUCCESS, -11 = VK_ERROR_FORMAT_NOT_SUPPORTED */
    uint32_t max_w;
    uint32_t max_h;
    uint32_t max_d;
    uint32_t max_mips;
    uint32_t max_layers;
    uint32_t sample_counts;
    uint64_t max_resource_size;
} vk_ans_img_fmt_props_pkt_t;

typedef struct vk_ans_fmt_props_pkt {
    uint32_t qid;
    uint32_t reserved;
    uint64_t linear;
    uint64_t optimal;
    uint64_t buffer;
} vk_ans_fmt_props_pkt_t;

typedef struct vk_ans_bda_pkt {
    uint32_t qid;
    uint32_t reserved;
    uint64_t addr;
} vk_ans_bda_pkt_t;

typedef struct vk_create_swapchain_pkt {
    uint32_t width;
    uint32_t height;
    uint32_t windowed;
    uint32_t enable_depth;
    uint32_t vk_format;       /* raw VkFormat (ARM64 Forge decides sRGB / Metal pixel format!) */
    uint32_t present_mode;    /* raw VkPresentModeKHR */
    uint32_t min_image_count; /* raw VkSwapchainCreateInfoKHR.minImageCount */
    uint32_t flags;           /* bit0 = force_readback */
    uint32_t reserved;        /* ARM64 swap_gen */
    uint32_t vk_color_space;  /* raw VkColorSpaceKHR (0=SRGB, 1000104002=EXT_SRGB_LIN, 1000104008=HDR10_PQ) */
} vk_create_swapchain_pkt_t;

typedef struct vk_create_buf_pkt {
    uint32_t slot;
    uint32_t gen;
    uint32_t byte_size;
    uint32_t usage;
} vk_create_buf_pkt_t;

/* Raw Vulkan image creation bit values (Vulkan spec numeric values — zero Vulkan headers needed in Forge).
 * x86 Facade forwards pure Vulkan VkImageCreateInfo facts; ARM64 subsys_vk owns 100% of Apple Silicon /
 * MetalCore usage_flags, AGX lossless-compression deferral, TBDR Memoryless, and Tier-2 BC LRU policy. */
#define VK_WIRE_IMG_USAGE_TRANSFER_SRC  0x00000001u
#define VK_WIRE_IMG_USAGE_TRANSFER_DST  0x00000002u
#define VK_WIRE_IMG_USAGE_SAMPLED       0x00000004u
#define VK_WIRE_IMG_USAGE_STORAGE       0x00000008u
#define VK_WIRE_IMG_USAGE_COLOR_ATT     0x00000010u
#define VK_WIRE_IMG_USAGE_DEPTH_ATT     0x00000020u
#define VK_WIRE_IMG_USAGE_TRANSIENT_ATT 0x00000040u
#define VK_WIRE_IMG_CREATE_MUTABLE_FMT    0x00000008u
#define VK_WIRE_IMG_CREATE_CUBE_COMPAT    0x00000010u
#define VK_WIRE_IMG_CREATE_EXTENDED_USAGE 0x00000100u
#define VK_WIRE_IMG_CREATE_DISJOINT       0x00000200u
#define VK_WIRE_IMG_CREATE_EXTERNAL       0x80000000u
#define VK_WIRE_ASPECT_COLOR              0x00000001u
#define VK_WIRE_ASPECT_DEPTH              0x00000002u
#define VK_WIRE_ASPECT_STENCIL            0x00000004u
#define VK_WIRE_ASPECT_PLANE_0            0x00000010u
#define VK_WIRE_ASPECT_PLANE_1            0x00000020u
#define VK_WIRE_ASPECT_PLANE_2            0x00000040u
#define VK_WIRE_IMG_TYPE_3D               2u
#define VK_WIRE_IMG_TILING_LINEAR         1u

typedef struct vk_create_img_pkt {
    uint32_t slot;
    uint32_t gen;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format; /* raw VkFormat (ARM64 subsys_vk translates to Metal pixel format) */
    uint32_t mip_levels;
    uint32_t vk_usage;     /* raw VkImageUsageFlags */
    uint32_t vk_flags;     /* raw VkImageCreateFlags */
    uint32_t array_layers; /* raw VkImageCreateInfo.arrayLayers */
    uint32_t image_type;   /* raw VkImageType (0=1D, 1=2D, 2=3D) */
    uint32_t tiling;       /* raw VkImageTiling (0=OPTIMAL, 1=LINEAR) */
    uint32_t reserved;     /* bits 0..7 = sample_count, bits 8..23 = depth (3D) */
} vk_create_img_pkt_t;

/* Raw Vulkan host image upload packet — ARM64 Forge computes BC/bpp strides & expands slices */
typedef struct vk_upload_img_pkt {
    uint32_t        slot;
    uint32_t        gen;
    int32_t         dst_x;
    int32_t         dst_y;
    int32_t         dst_z;
    uint32_t        width;
    uint32_t        height;
    uint32_t        depth;
    uint32_t        mip_level;
    uint32_t        base_layer;
    uint32_t        layer_count;
    uint32_t        mem_row_len; /* raw VkMemoryToImageCopy.memoryRowLength (0 = tightly packed) */
    uint32_t        mem_img_h;   /* raw VkMemoryToImageCopy.memoryImageHeight (0 = tightly packed) */
    uint32_t        aspect_mask; /* raw VkImageSubresourceLayers.aspectMask */
    bs_vk_bulk_ref_t data_ref;
} vk_upload_img_pkt_t;

/* Raw Vulkan VkSamplerCreateInfo packet — ARM64 subsys_vk translates to MetalCore sampler ABI. */
typedef struct vk_create_sampler_pkt {
    uint32_t slot;
    uint32_t gen;
    uint32_t mag_filter;     /* raw VkFilter (0=NEAREST, 1=LINEAR) */
    uint32_t min_filter;     /* raw VkFilter */
    uint32_t mipmap_mode;    /* raw VkSamplerMipmapMode (0=NEAREST, 1=LINEAR) */
    uint32_t addr_u;         /* raw VkSamplerAddressMode */
    uint32_t addr_v;         /* raw VkSamplerAddressMode */
    uint32_t addr_w;         /* raw VkSamplerAddressMode */
    uint32_t border_color;   /* raw VkBorderColor */
    uint32_t aniso_enable;   /* raw VkBool32 */
    float    max_anisotropy;
    float    min_lod;
    float    max_lod;
    uint32_t has_ci;         /* 1 when VkSamplerCreateInfo was non-NULL */
    uint32_t compare_enable; /* raw VkBool32 */
    uint32_t compare_op;     /* raw VkCompareOp (0..7) */
    float    mip_lod_bias;   /* raw VkSamplerCreateInfo.mipLodBias (Metal 4 lodBias) */
    uint32_t reduction_mode; /* raw VkSamplerReductionMode (0=WEIGHTED_AVERAGE, 1=MIN, 2=MAX) */
    uint32_t unnormalized;   /* raw VkBool32 VkSamplerCreateInfo.unnormalizedCoordinates */
} vk_create_sampler_pkt_t;

typedef struct vk_create_shader_pkt {
    uint32_t        mod_id;     /* 1..65535 */
    uint32_t        word_count;
    bs_vk_bulk_ref_t spv_ref;
} vk_create_shader_pkt_t;

typedef struct vk_create_shader_chunk_pkt {
    uint32_t        mod_id;
    uint32_t        total_words;
    uint32_t        word_offset;
    uint32_t        chunk_words;
    bs_vk_bulk_ref_t spv_ref;
} vk_create_shader_chunk_pkt_t;

typedef struct vk_destroy_shader_pkt {
    uint32_t mod_id;
    uint32_t reserved;
} vk_destroy_shader_pkt_t;

/* Raw Vulkan graphics pipeline dynamic state bits forwarded verbatim to ARM64 Forge */
#define VK_WIRE_DYN_VIEWPORT             (1ull << 0)
#define VK_WIRE_DYN_SCISSOR              (1ull << 1)
#define VK_WIRE_DYN_DEPTH_BIAS           (1ull << 2)
#define VK_WIRE_DYN_BLEND_CONSTANTS      (1ull << 3)
#define VK_WIRE_DYN_STENCIL_CMP_MASK     (1ull << 4)
#define VK_WIRE_DYN_STENCIL_WR_MASK      (1ull << 5)
#define VK_WIRE_DYN_STENCIL_REF          (1ull << 6)
#define VK_WIRE_DYN_VTX_INPUT_STRIDE     (1ull << 7)
#define VK_WIRE_DYN_CULL_MODE            (1ull << 8)
#define VK_WIRE_DYN_FRONT_FACE           (1ull << 9)
#define VK_WIRE_DYN_PRIMITIVE_TOPOLOGY   (1ull << 10)
#define VK_WIRE_DYN_DEPTH_TEST_ENABLE    (1ull << 11)
#define VK_WIRE_DYN_DEPTH_WRITE_ENABLE   (1ull << 12)
#define VK_WIRE_DYN_DEPTH_COMPARE_OP     (1ull << 13)
#define VK_WIRE_DYN_DEPTH_BOUNDS_ENABLE  (1ull << 14)
#define VK_WIRE_DYN_STENCIL_TEST_ENABLE  (1ull << 15)
#define VK_WIRE_DYN_STENCIL_OP           (1ull << 16)
#define VK_WIRE_DYN_RASTER_DISCARD       (1ull << 17)
#define VK_WIRE_DYN_DEPTH_BIAS_ENABLE    (1ull << 18)
#define VK_WIRE_DYN_PRIM_RESTART_ENABLE  (1ull << 19)
#define VK_WIRE_DYN_LINE_WIDTH           (1ull << 20)
#define VK_WIRE_DYN_DEPTH_BOUNDS         (1ull << 21)
#define VK_WIRE_DYN_LINE_STIPPLE         (1ull << 22)
#define VK_WIRE_DYN_VP_WITH_COUNT        (1ull << 23)
#define VK_WIRE_DYN_SC_WITH_COUNT        (1ull << 24)
#define VK_WIRE_DYN_SAMPLE_LOCATIONS     (1ull << 25)

#define VK_COMPILE_FENCE_SLOTS           4096u
#define VK_FENCE_NONE                    0xFFFFFFFFu

typedef struct vk_wire_vtx_bind {
    uint32_t binding;
    uint32_t stride;
    uint32_t input_rate; /* raw VkVertexInputRate (0=VERTEX, 1=INSTANCE) */
    uint32_t divisor;    /* raw VkVertexInputBindingDivisorDescription.divisor (0 = none/1, 0xFFFFFFFF = divisor 0) */
} vk_wire_vtx_bind_t;

typedef struct vk_wire_vtx_attr {
    uint32_t location;
    uint32_t binding;
    uint32_t vk_format; /* raw VkFormat */
    uint32_t offset;
} vk_wire_vtx_attr_t;

typedef struct vk_wire_stencil_op {
    uint32_t fail_op;       /* raw VkStencilOp */
    uint32_t pass_op;       /* raw VkStencilOp */
    uint32_t depth_fail_op; /* raw VkStencilOp */
    uint32_t compare_op;    /* raw VkCompareOp */
    uint32_t compare_mask;
    uint32_t write_mask;
    uint32_t reference;
    uint32_t reserved;
} vk_wire_stencil_op_t;

typedef struct vk_wire_blend_att {
    uint32_t blend_enable;      /* raw VkBool32 */
    uint32_t src_color_factor;  /* raw VkBlendFactor */
    uint32_t dst_color_factor;  /* raw VkBlendFactor */
    uint32_t color_blend_op;    /* raw VkBlendOp */
    uint32_t src_alpha_factor;  /* raw VkBlendFactor */
    uint32_t dst_alpha_factor;  /* raw VkBlendFactor */
    uint32_t alpha_blend_op;    /* raw VkBlendOp */
    uint32_t color_write_mask;  /* raw VkColorComponentFlags */
} vk_wire_blend_att_t;

typedef struct vk_wire_vp {
    float x, y, w, h, min_z, max_z;
} vk_wire_vp_t;

typedef struct vk_wire_sc {
    int32_t  x, y;
    uint32_t w, h;
} vk_wire_sc_t;

/* Complete raw Vulkan VkGraphicsPipelineCreateInfo state forwarded verbatim to ARM64 Forge at creation time.
 * Zero repacking, zero Metal enums, zero x86 shadow state! */
typedef struct vk_wire_gfx_pipe_desc {
    uint32_t               vgpso_id;
    uint32_t               vs_mod_id;
    uint32_t               fs_mod_id;
    uint32_t               vs_spec_count;
    uint32_t               fs_spec_count;
    vk_wire_spec_const_t   vs_specs[VK_WIRE_MAX_SPECS];
    vk_wire_spec_const_t   fs_specs[VK_WIRE_MAX_SPECS];

    /* Raw VkPipelineVertexInputStateCreateInfo */
    uint32_t               vtx_bind_count;
    uint32_t               vtx_attr_count;
    vk_wire_vtx_bind_t     vtx_binds[16];
    vk_wire_vtx_attr_t     vtx_attrs[16];

    /* Raw VkPipelineInputAssemblyStateCreateInfo */
    uint32_t               topology;            /* raw VkPrimitiveTopology */
    uint32_t               prim_restart_enable; /* raw VkBool32 primitiveRestartEnable */

    /* Raw VkPipelineViewportStateCreateInfo */
    uint32_t               has_vp;
    uint32_t               has_sc;
    float                  vp_x, vp_y, vp_w, vp_h, vp_min_z, vp_max_z;
    int32_t                sc_x, sc_y;
    uint32_t               sc_w, sc_h;

    /* Raw VkPipelineRasterizationStateCreateInfo */
    uint32_t               has_raster;
    uint32_t               depth_clamp_enable;
    uint32_t               rasterizer_discard_enable;
    uint32_t               polygon_mode; /* raw VkPolygonMode */
    uint32_t               cull_mode;    /* raw VkCullModeFlags */
    uint32_t               front_face;   /* raw VkFrontFace */
    uint32_t               depth_bias_enable;
    float                  depth_bias_const;
    float                  depth_bias_clamp;
    float                  depth_bias_slope;
    float                  line_width;
    uint32_t               line_raster_mode; /* raw VkLineRasterizationMode */

    /* Raw VkPipelineMultisampleStateCreateInfo */
    uint32_t               sample_count; /* raw VkSampleCountFlagBits */
    uint32_t               alpha_to_coverage_enable;
    uint32_t               alpha_to_one_enable;

    /* Raw VkPipelineDepthStencilStateCreateInfo */
    uint32_t               has_ds;
    uint32_t               depth_test_enable;
    uint32_t               depth_write_enable;
    uint32_t               depth_compare_op; /* raw VkCompareOp */
    uint32_t               depth_bounds_test_enable;
    float                  min_depth_bounds;
    float                  max_depth_bounds;
    uint32_t               stencil_test_enable;
    vk_wire_stencil_op_t   stencil_front;
    vk_wire_stencil_op_t   stencil_back;

    /* Raw VkPipelineColorBlendStateCreateInfo */
    uint32_t               has_blend;
    uint32_t               blend_att_count;
    vk_wire_blend_att_t    blend_atts[VK_WIRE_MAX_COLOR_ATTS];
    float                  blend_constants[4];

    /* Raw VkPipelineDynamicStateCreateInfo */
    uint64_t               dyn_state_mask; /* VK_WIRE_DYN_* */

    /* Layout / RenderPass / DynamicRendering */
    uint32_t               pl_id;
    uint32_t               rp_id;
    uint32_t               subpass;
    uint32_t               has_dyn_ren;
    uint32_t               dyn_color_count;
    uint32_t               dyn_color_formats[VK_WIRE_MAX_COLOR_ATTS]; /* raw VkFormat */

    /* Raw Tessellation stages & VkPipelineTessellationStateCreateInfo */
    uint32_t               tcs_mod_id;
    uint32_t               tes_mod_id;
    uint32_t               tcs_spec_count;
    uint32_t               tes_spec_count;
    vk_wire_spec_const_t   tcs_specs[VK_WIRE_MAX_SPECS];
    vk_wire_spec_const_t   tes_specs[VK_WIRE_MAX_SPECS];
    uint32_t               patch_control_points; /* raw VkPipelineTessellationStateCreateInfo.patchControlPoints */
    uint32_t               tess_domain_origin;   /* raw VkTessellationDomainOrigin (0=UPPER_LEFT, 1=LOWER_LEFT) */

    /* Raw VK_EXT_mesh_shader stages (mutually exclusive with VS/TCS/TES) */
    uint32_t               task_mod_id;
    uint32_t               mesh_mod_id;
    uint32_t               task_spec_count;
    uint32_t               mesh_spec_count;
    vk_wire_spec_const_t   task_specs[VK_WIRE_MAX_SPECS];
    vk_wire_spec_const_t   mesh_specs[VK_WIRE_MAX_SPECS];

    /* Raw Geometry Shader stage */
    uint32_t               gs_mod_id;
    uint32_t               gs_spec_count;
    vk_wire_spec_const_t   gs_specs[VK_WIRE_MAX_SPECS];

    /* Optional SPIR-V OpEntryPoint names (VkPipelineShaderStageCreateInfo::pName) */
    char                   vs_entry_name[VK_WIRE_MAX_ENTRY_NAME];
    char                   fs_entry_name[VK_WIRE_MAX_ENTRY_NAME];
    char                   tcs_entry_name[VK_WIRE_MAX_ENTRY_NAME];
    char                   tes_entry_name[VK_WIRE_MAX_ENTRY_NAME];
    char                   task_entry_name[VK_WIRE_MAX_ENTRY_NAME];
    char                   mesh_entry_name[VK_WIRE_MAX_ENTRY_NAME];
    char                   gs_entry_name[VK_WIRE_MAX_ENTRY_NAME];
    uint8_t                vs_robust_flags;
    uint8_t                fs_robust_flags;
    uint8_t                tcs_robust_flags;
    uint8_t                tes_robust_flags;
    uint8_t                task_robust_flags;
    uint8_t                mesh_robust_flags;
    uint8_t                gs_robust_flags;
    uint8_t                sample_shading;
    uint32_t               sample_mask_kill; /* ~pSampleMask[0] (0 = all samples enabled) */
    uint32_t               view_mask;        /* VkPipelineRenderingCreateInfo / RP subpass viewMask */
    uint32_t               vp_count;         /* raw pViewportState->viewportCount (0..16) */
    uint32_t               sc_count;         /* raw pViewportState->scissorCount (0..16) */
    vk_wire_vp_t           extra_vps[BS_CORE_MAX_VIEWPORTS - 1u];
    vk_wire_sc_t           extra_scs[BS_CORE_MAX_VIEWPORTS - 1u];
    uint8_t                sample_locs_enable;   /* VkPipelineSampleLocationsStateCreateInfoEXT */
    uint8_t                sample_locs_count;    /* 0..8 */
    uint8_t                has_depth_clip_state; /* 1 if VkPipelineRasterizationDepthClipStateCreateInfoEXT present */
    uint8_t                depth_clip_enable;    /* VkPipelineRasterizationDepthClipStateCreateInfoEXT::depthClipEnable */
    bs_core_sample_pos_t   sample_locs[8];
    uint32_t               rasterization_stream; /* VkPipelineRasterizationStateStreamCreateInfoEXT::rasterizationStream (0..3) */
    uint8_t                logic_op_enable;      /* VkPipelineColorBlendStateCreateInfo::logicOpEnable */
    uint8_t                logic_op;             /* VkPipelineColorBlendStateCreateInfo::logicOp (0..15) */
    uint8_t                pad_logic[2];
} vk_wire_gfx_pipe_desc_t;

/* Per-stage pipeline robustness flags (asserted == BS_SMELTER_ROBUST_* in p_vk_gfx_pipes.c) */
#define VK_WIRE_ROBUST_UBO      (1u << 0)
#define VK_WIRE_ROBUST_SSBO     (1u << 1)
#define VK_WIRE_ROBUST_VTX      (1u << 2)
#define VK_WIRE_ROBUST_NULL_TEX (1u << 3)

typedef struct vk_create_pipeline_pkt {
    uint32_t        vgpso_id;   /* Virtual graphics PSO ID (1..VK_MAX_HOST_GPSO-1) */
    uint32_t        fence_slot; /* Index into compile fence slab, or VK_FENCE_NONE */
    uint32_t        desc_bytes; /* sizeof(vk_wire_gfx_pipe_desc_t) */
    uint32_t        reserved;
    bs_vk_bulk_ref_t desc_ref;   /* UMA ref to vk_wire_gfx_pipe_desc_t */
} vk_create_pipeline_pkt_t;

#define VK_WIRE_COMP_FLAG_DISPATCH_BASE (1u << 0)

typedef struct vk_create_compute_pipe_pkt {
    uint32_t               pso_slot;   /* Virtual compute PSO ID (1..VK_MAX_HOST_CPSO-1) */
    uint32_t               pso_gen;
    uint32_t               cs_mod_id;
    uint32_t               spec_count;
    vk_wire_spec_const_t   specs[VK_WIRE_MAX_SPECS];
    uint32_t               pl_id;      /* >0 -> resolve Metal ArgBuf/bind_map from ARM64 host_pls[pl_id] */
    uint32_t               fence_slot; /* Index into compile fence slab, or VK_FENCE_NONE */
    char                   cs_entry_name[VK_WIRE_MAX_ENTRY_NAME];
    uint32_t               robust_flags; /* VK_WIRE_ROBUST_* */
    uint32_t               comp_flags;   /* VK_WIRE_COMP_FLAG_* */
} vk_create_compute_pipe_pkt_t;

typedef struct vk_create_bufview_pkt {
    uint32_t tex_slot;
    uint32_t tex_gen;
    uint32_t buf_slot;
    uint32_t buf_gen;
    uint32_t byte_offset;
    uint32_t texel_count;
    uint32_t pixel_format;
    uint32_t reserved;
} vk_create_bufview_pkt_t;

typedef struct vk_wire_ycbcr_cfg {
    uint8_t  enabled;
    uint8_t  model;          /* raw VkSamplerYcbcrModelConversion (0..4) */
    uint8_t  range;          /* raw VkSamplerYcbcrRange (0..1) */
    uint8_t  x_chroma;       /* raw VkChromaLocation (0..1) */
    uint8_t  y_chroma;       /* raw VkChromaLocation (0..1) */
    uint8_t  chroma_filter;  /* raw VkFilter (0..1) */
    uint8_t  force_explicit; /* raw VkBool32 */
    uint8_t  pad0;
    uint16_t conv_swizzle;   /* packed VkComponentSwizzle: r | (g<<4) | (b<<8) | (a<<12) */
    uint16_t pad1;
    uint32_t conv_format;    /* raw VkFormat from VkSamplerYcbcrConversionCreateInfo */
} vk_wire_ycbcr_cfg_t;

typedef struct vk_create_img_view_pkt {
    uint32_t            slot;
    uint32_t            gen;
    uint32_t            src_slot;
    uint32_t            src_gen;
    uint32_t            pixel_format; /* raw VkFormat (0 = VK_FORMAT_UNDEFINED -> inherit parent) */
    uint32_t            tex_type;     /* raw VkImageViewType (0..6) */
    uint32_t            base_mip;
    uint32_t            mip_count;
    uint32_t            base_layer;
    uint32_t            layer_count;
    uint32_t            swizzle;      /* packed raw VkComponentSwizzle: r | (g<<4) | (b<<8) | (a<<12) */
    uint32_t            reserved;     /* raw VkImageAspectFlags */
    vk_wire_ycbcr_cfg_t ycbcr;        /* optional VkSamplerYcbcrConversionInfo */
    float               min_lod;      /* optional VkImageViewMinLodCreateInfoEXT (0.0f = default) */
} vk_create_img_view_pkt_t;

/* Sentinel cmd_ref.region_id in vk_submit_cmdbuf_pkt_t indicating cmd_bytes holds a Forge-owned cb_id. */
#define VK_SUBMIT_REGION_FORGE_CB 0xFFFFu

typedef struct vk_submit_cmdbuf_pkt {
    bs_vk_bulk_ref_t cmd_ref;
    uint32_t        cmd_bytes;
    uint32_t        reserved;
} vk_submit_cmdbuf_pkt_t;

/* Shot 96: Cross-queue timeline semaphore / GPU event control & queue-targeted submit */
enum vk_sem_ctrl_op {
    VK_SEM_CTRL_CREATE       = 1u,
    VK_SEM_CTRL_DESTROY      = 2u,
    VK_SEM_CTRL_SIGNAL_CPU   = 3u,
    VK_SEM_CTRL_WAIT_CPU     = 4u,
    VK_SEM_CTRL_QUEUE_SIGNAL = 5u,
    VK_SEM_CTRL_QUEUE_WAIT   = 6u
};

typedef struct vk_sem_ctrl_pkt {
    uint32_t op;         /* vk_sem_ctrl_op */
    uint32_t sem_id;     /* 1..255 */
    uint32_t sem_gen;
    uint32_t flags;      /* BS_CORE_EVENT_GPU_ONLY / BS_CORE_EVENT_SHARED */
    uint32_t queue_idx;  /* BS_CORE_QUEUE_GRAPHICS / BS_CORE_QUEUE_COMPUTE */
    uint32_t timeout_ms;
    uint64_t value;
} vk_sem_ctrl_pkt_t;

typedef struct vk_submit_queue_pkt {
    bs_vk_bulk_ref_t cmd_ref;
    uint32_t         cmd_bytes;
    uint32_t         queue_idx;      /* BS_CORE_QUEUE_GRAPHICS (0) or BS_CORE_QUEUE_COMPUTE (1) */
    uint32_t         wait_sem_id;    /* 0 = none */
    uint32_t         wait_sem_gen;
    uint32_t         signal_sem_id;  /* 0 = none */
    uint32_t         signal_sem_gen;
    uint64_t         wait_value;
    uint64_t         signal_value;
} vk_submit_queue_pkt_t;

/* Shot 97: Placement sparse heap, sparse buffer/texture creation, and vkQueueBindSparse */
enum vk_sparse_ctrl_op {
    VK_SPARSE_CTRL_CREATE_HEAP = 1u,
    VK_SPARSE_CTRL_CREATE_BUF  = 2u,
    VK_SPARSE_CTRL_CREATE_TEX  = 3u,
    VK_SPARSE_CTRL_BIND_BUF    = 4u,
    VK_SPARSE_CTRL_BIND_TEX    = 5u,
    VK_SPARSE_CTRL_DESTROY_HEAP = 6u
};

typedef struct vk_sparse_ctrl_pkt {
    uint32_t op;               /* vk_sparse_ctrl_op */
    uint32_t slot;
    uint32_t gen;
    uint32_t heap_slot;
    uint32_t heap_gen;
    uint32_t sparse_page_size; /* BS_CORE_SPARSE_PAGE_16K / 64K / 256K */
    uint32_t width;
    uint32_t height;
    uint32_t vk_format;
    uint32_t vk_usage;
    uint32_t mode;             /* BS_CORE_SPARSE_MAP / UNMAP */
    uint32_t ox, oy, oz;
    uint32_t sx, sy, sz;
    uint32_t mip_level;
    uint32_t slice;
    uint32_t heap_tile_offset;
    uint32_t reserved;
    uint64_t byte_size;
} vk_sparse_ctrl_pkt_t;

/* Shot 98: VRS Rate Map control & extended render-pass state (VRS, Multiview, Sample Positions) */
enum vk_rate_map_ctrl_op {
    VK_RATE_MAP_CTRL_CREATE      = 1u,
    VK_RATE_MAP_CTRL_DESTROY     = 2u,
    VK_RATE_MAP_CTRL_COPY_PARAMS = 3u
};

typedef struct vk_rate_map_ctrl_pkt {
    uint32_t op;           /* vk_rate_map_ctrl_op */
    uint32_t slot;
    uint32_t gen;
    uint32_t screen_w;
    uint32_t screen_h;
    uint32_t sample_w;
    uint32_t sample_h;
    uint32_t layer_count;  /* 1..4 */
    uint32_t dst_buf_slot;
    uint32_t dst_buf_gen;
    uint64_t byte_offset;
    float    horiz_rates[16];
    float    vert_rates[16];
} vk_rate_map_ctrl_pkt_t;

#define VK_PASS_EXT_FLAG_SAMPLE_LOCS_ONLY 1u

typedef struct vk_cmd_set_pass_ext {
    vk_cmd_hdr_t                   h;
    uint32_t                       rate_map_slot;
    uint32_t                       rate_map_gen;
    uint32_t                       rt_array_len;
    uint32_t                       sample_pos_count; /* 0, 2, 4, or 8 */
    uint32_t                       vtx_amp_count;    /* 0 or 1..8 */
    uint32_t                       reserved;         /* VK_PASS_EXT_FLAG_* */
    bs_core_sample_pos_t           sample_positions[8];
    bs_core_vtx_amp_view_mapping_t vtx_amp_mappings[8];
} vk_cmd_set_pass_ext_t;

/* Shot 99: VK_EXT_graphics_pipeline_library (MTL4BinaryFunction + Linked PSO + Visible Function Tables) */
enum vk_gpl_ctrl_op {
    VK_GPL_CTRL_INSTALL_LIB      = 1u,
    VK_GPL_CTRL_COMPILE_BIN_FUNC = 2u,
    VK_GPL_CTRL_LINK_PSO         = 3u,
    VK_GPL_CTRL_CREATE_VFT       = 4u,
    VK_GPL_CTRL_DESTROY_BIN      = 5u,
    VK_GPL_CTRL_DESTROY_VFT      = 6u
};

typedef struct vk_gpl_ctrl_pkt {
    uint32_t         op;        /* vk_gpl_ctrl_op */
    uint32_t         slot;
    uint32_t         gen;
    uint32_t         lib_slot;
    uint32_t         lib_gen;
    uint32_t         pso_slot;
    uint32_t         pso_gen;
    uint32_t         vk_format;
    uint32_t         msl_ver;
    uint32_t         options;
    uint32_t         bin_count;
    uint32_t         stage_mask;
    uint32_t         bin_slots[8];
    uint32_t         bin_gens[8];
    char             entry0[48]; /* VS or function entry */
    char             entry1[48]; /* FS or binary name */
    bs_vk_bulk_ref_t code_ref;
} vk_gpl_ctrl_pkt_t;

/* Shot 100: VK_KHR_acceleration_structure & VK_KHR_ray_query control & GPU command packets */
enum vk_rt_ctrl_op {
    VK_RT_CTRL_CREATE_AS          = 1u,
    VK_RT_CTRL_WRITE_INSTANCES    = 2u,
    VK_RT_CTRL_CREATE_ISECT_TABLE = 3u,
    VK_RT_CTRL_DESTROY_AS         = 4u,
    VK_RT_CTRL_DESTROY_ISECT      = 5u
};

typedef struct vk_rt_ctrl_pkt {
    uint32_t         op;
    uint32_t         slot;
    uint32_t         gen;
    uint32_t         dst_buf_slot;
    uint32_t         dst_buf_gen;
    uint32_t         count;
    uint64_t         byte_size;
    uint64_t         byte_offset;
    bs_vk_bulk_ref_t payload_ref; /* bs_core_rt_instance_t[] or bs_core_rt_isect_table_desc_t */
} vk_rt_ctrl_pkt_t;

enum vk_rt_cmd_op_kind {
    VK_RT_OP_BUILD                 = 1u,
    VK_RT_OP_REFIT                 = 2u,
    VK_RT_OP_COPY                  = 3u,
    VK_RT_OP_WRITE_COMPACTED_SZ    = 4u,
    VK_RT_OP_COMPACT               = 5u,
    VK_RT_OP_WRITE_COMPACTED_QUERY = 6u,
    VK_RT_OP_SERIALIZE             = 7u,
    VK_RT_OP_DESERIALIZE           = 8u
};

/* Canonical Blacksmith Vulkan 1.4 driver UUID (matches VkPhysicalDeviceIDProperties::driverUUID)
 * and RT acceleration-structure serialization UUID (Vulkan 38.7.2). */
#define VK_BS_DRIVER_UUID_INIT \
    { 'B','L','A','C','K','S','M','I','T','H','D','R','V','1','4','1' }
#define VK_BS_RT_SERIAL_UUID_INIT \
    { 'B','S','M','T','L','4','R','T','S','E','R','V','0','0','0','1' }
#define VK_RT_SERIAL_MAGIC           0x53415342u /* "BSAS" */
#define VK_RT_SERIAL_VERSION         1u

#define VK_QTYPE_PIPELINE_STATISTICS 1u          /* VK_QUERY_TYPE_PIPELINE_STATISTICS */
#define VK_PSTAT_MASK_ALL            0x7FFu      /* Core 1.0 VkQueryPipelineStatisticFlagBits (bits 0..10) */
#define VK_QTYPE_RT_COMPACT          1000150000u /* VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR */
#define VK_QTYPE_RT_SERIAL_SIZE      1000150001u /* VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR */
#define VK_QTYPE_RT_SERIAL_BLAS_PTRS 1000386000u /* VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR */
#define VK_QTYPE_RT_AS_SIZE          1000386001u /* VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR */
#define VK_QTYPE_XFB_STREAM          1000028004u /* VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT */

/* Vulkan 38.7.2 56-byte serialized AS header, followed by uint64_t handle_array[handle_count]. */
typedef struct vk_rt_serial_hdr {
    uint8_t  driver_uuid[16];
    uint8_t  serial_uuid[16];
    uint64_t serialized_size;
    uint64_t deserialized_size;
    uint64_t handle_count;
} vk_rt_serial_hdr_t;
_Static_assert(sizeof(vk_rt_serial_hdr_t) == 56u, "vk_rt_serial_hdr_t must be 56B");

/* Blacksmith private payload immediately after handle_array[handle_count];
 * for TLAS (is_tlas != 0), followed immediately by inst_count * 64B raw VkAccelerationStructureInstanceKHR[]. */
typedef struct vk_rt_serial_payload {
    uint32_t magic;
    uint32_t version;
    uint32_t is_tlas;
    uint32_t snap_id;
    uint32_t usage_flags;
    uint32_t inst_count;
    uint32_t reserved;
    uint32_t pad0;
    uint64_t as_byte_size;
} vk_rt_serial_payload_t;
_Static_assert(sizeof(vk_rt_serial_payload_t) == 40u, "vk_rt_serial_payload_t must be 40B");

typedef struct vk_cmd_rt_op {
    vk_cmd_hdr_t            h;
    uint32_t                op;
    uint32_t                src_as_slot;
    uint32_t                src_as_gen;
    uint32_t                dst_as_slot;
    uint32_t                dst_as_gen;
    uint32_t                scratch_buf_slot;
    uint32_t                scratch_buf_gen;
    uint64_t                scratch_offset;
    bs_vk_bulk_ref_t        extra_geoms_ref; /* Non-empty when !is_tlas && build_desc.geom_count > BS_CORE_RT_MAX_GEOMS */
    bs_core_rt_build_desc_t build_desc;
} vk_cmd_rt_op_t;

/* Shot 101: MetalFX Upscaling, RT Denoising & M5 Frame Interpolation */
enum vk_fx_ctrl_op {
    VK_FX_CTRL_CREATE  = 1u,
    VK_FX_CTRL_DESTROY = 2u
};

typedef struct vk_fx_ctrl_pkt {
    uint32_t          op;    /* vk_fx_ctrl_op */
    uint32_t          flags; /* bit0 = formats in desc are VkFormat (auto-mapped to Metal) */
    bs_core_fx_desc_t desc;
} vk_fx_ctrl_pkt_t;

typedef struct vk_cmd_fx_encode {
    vk_cmd_hdr_t        h;
    bs_core_fx_encode_t params;
} vk_cmd_fx_encode_t;

/* Shot 102: Apple M5 MTLTensor & ML PSO Control + Direct Async Storage I/O */
enum vk_ml_ctrl_op {
    VK_ML_CTRL_CREATE_TENSOR  = 1u,
    VK_ML_CTRL_WRITE_TENSOR   = 2u,
    VK_ML_CTRL_READ_TENSOR    = 3u,
    VK_ML_CTRL_INSTALL_PSO    = 4u,
    VK_ML_CTRL_DESTROY_TENSOR = 5u,
    VK_ML_CTRL_DESTROY_PSO    = 6u
};

typedef struct vk_ml_ctrl_pkt {
    uint32_t              op;          /* vk_ml_ctrl_op */
    uint32_t              slot;
    uint32_t              gen;
    uint32_t              reserved;
    bs_vk_bulk_ref_t      payload_ref; /* tensor data or bs_core_ml_pso_desc_t */
    bs_core_tensor_desc_t tensor_desc; /* for VK_ML_CTRL_CREATE_TENSOR */
} vk_ml_ctrl_pkt_t;

typedef struct vk_cmd_dispatch_ml {
    vk_cmd_hdr_t          h;
    bs_core_ml_dispatch_t dispatch;
} vk_cmd_dispatch_ml_t;

enum vk_io_ctrl_op {
    VK_IO_CTRL_OPEN_FILE     = 1u,
    VK_IO_CTRL_LOAD_BUF      = 2u,
    VK_IO_CTRL_LOAD_TEX      = 3u,
    VK_IO_CTRL_COMMIT_SIGNAL = 4u,
    VK_IO_CTRL_WAIT_IDLE     = 5u,
    VK_IO_CTRL_DESTROY_FILE  = 6u
};

typedef struct vk_io_ctrl_pkt {
    uint32_t              op;           /* vk_io_ctrl_op */
    uint32_t              slot;         /* file_slot for OPEN/DESTROY; event_slot for COMMIT_SIGNAL */
    uint32_t              gen;          /* file_gen / event_gen */
    uint32_t              timeout_ms;   /* for WAIT_IDLE */
    uint64_t              signal_value; /* for COMMIT_SIGNAL */
    char                  path[256];    /* for OPEN_FILE */
    bs_core_io_load_buf_t load_buf;     /* for LOAD_BUF */
    bs_core_io_load_tex_t load_tex;     /* for LOAD_TEX */
} vk_io_ctrl_pkt_t;

typedef struct vk_present_pkt {
    uint32_t frame_n;
    uint32_t flags;
    uint32_t swapchain_count;
    uint32_t wait_sem_count;
    uint32_t image_index;
    uint32_t reserved;
} vk_present_pkt_t;

/* Forge-owned QueryPool & Event wire packets (zero CPU-faked queries/timestamps/events on x86) */
#define VK_MAX_HOST_QPOOL 16384u
#define VK_MAX_HOST_EVENT 32768u

enum vk_query_ctrl_op {
    VK_QUERY_CTRL_CREATE     = 1u,
    VK_QUERY_CTRL_DESTROY    = 2u,
    VK_QUERY_CTRL_HOST_RESET = 3u
};

typedef struct vk_query_ctrl_pkt {
    uint32_t op;
    uint32_t qp_id;
    uint32_t query_type; /* raw VkQueryType */
    uint32_t first;
    uint32_t count;
    uint32_t flags;      /* raw VkQueryPipelineStatisticFlags */
} vk_query_ctrl_pkt_t;

enum vk_event_ctrl_op {
    VK_EVENT_CTRL_CREATE  = 1u,
    VK_EVENT_CTRL_DESTROY = 2u,
    VK_EVENT_CTRL_SET     = 3u,
    VK_EVENT_CTRL_RESET   = 4u
};

typedef struct vk_event_ctrl_pkt {
    uint32_t op;
    uint32_t ev_id;
    uint32_t flags;
    uint32_t reserved;
} vk_event_ctrl_pkt_t;

/* Forge-owned Fence & CommandPool wire packets (zero x86 shadow state or self-answering) */
#define VK_MAX_HOST_FENCE   4096u
#define VK_MAX_HOST_CMDPOOL 4096u

enum vk_fence_ctrl_op {
    VK_FENCE_CTRL_DESTROY    = 2u,
    VK_FENCE_CTRL_RESET      = 3u,
    VK_FENCE_CTRL_SIGNAL_NOW = 4u,
    VK_FENCE_CTRL_BIND_FRAME = 5u
};

typedef struct vk_fence_ctrl_pkt {
    uint32_t op;
    uint32_t fence_id;
    uint64_t target_frame_n;
} vk_fence_ctrl_pkt_t;

enum vk_cmdpool_ctrl_op {
    VK_CMDPOOL_CTRL_DESTROY = 2u,
    VK_CMDPOOL_CTRL_RESET   = 3u
};

typedef struct vk_cmdpool_ctrl_pkt {
    uint32_t op;
    uint32_t pool_id;
    uint32_t flags;
    uint32_t reserved;
} vk_cmdpool_ctrl_pkt_t;

enum vk_cmdbuf_ctrl_op {
    VK_CMDBUF_CTRL_UPLOAD_CHUNK = 1u, /* flags bit 0 = first chunk (reset prior bytes); copy cmd_ref[0..cmd_bytes] to Forge CB */
    VK_CMDBUF_CTRL_RESET        = 2u, /* vkResetCommandBuffer / empty EndCommandBuffer: clear Forge CB bytes */
    VK_CMDBUF_CTRL_FREE         = 3u  /* vkFreeCommandBuffers: free bytes & recycle Forge CB slot */
};

typedef struct vk_cmdbuf_ctrl_pkt {
    uint32_t        op;
    uint32_t        cb_id;
    uint32_t        flags;
    uint32_t        cmd_bytes;
    bs_vk_bulk_ref_t cmd_ref;
} vk_cmdbuf_ctrl_pkt_t;

typedef struct vk_cmd_exec_secondary {
    vk_cmd_hdr_t h;
    uint32_t     cb_id;
    uint32_t     reserved;
} vk_cmd_exec_secondary_t;

enum vk_cmd_query_op_kind {
    VK_QOP_RESET           = 0u,
    VK_QOP_BEGIN           = 1u,
    VK_QOP_END             = 2u,
    VK_QOP_WRITE_TIMESTAMP = 3u,
    VK_QOP_COPY_RESULTS    = 4u
};

typedef struct vk_cmd_query_op {
    vk_cmd_hdr_t    h;
    uint32_t        op;           /* vk_cmd_query_op_kind */
    uint32_t        qp_id;
    uint32_t        first;
    uint32_t        count;
    uint32_t        flags;        /* raw VkQueryControlFlags / VkQueryResultFlags */
    uint32_t        dst_buf_slot; /* for COPY_RESULTS */
    uint32_t        dst_buf_gen;  /* for COPY_RESULTS */
    uint32_t        copy_bytes;   /* for COPY_RESULTS */
    uint32_t        stream_index; /* for VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT indexed begin/end */
    uint64_t        stage_mask;   /* raw VkPipelineStageFlags2 */
    uint64_t        dst_offset;   /* for COPY_RESULTS */
    uint64_t        stride;       /* for COPY_RESULTS */
    bs_vk_bulk_ref_t scratch_ref;  /* UMA staging space filled by Forge at execution time */
} vk_cmd_query_op_t;

typedef struct vk_cmd_event_op {
    vk_cmd_hdr_t h;
    uint32_t     ev_id;
    uint32_t     set_val;    /* 1 = set, 0 = reset */
    uint64_t     stage_mask; /* raw VkPipelineStageFlags2 */
} vk_cmd_event_op_t;

typedef struct vk_ask_query_results_in {
    uint32_t qp_id;
    uint32_t first;
    uint32_t count;
    uint32_t flags;
    uint64_t stride;
    uint64_t data_size;
} vk_ask_query_results_in_t;

typedef struct vk_ask_host_img_read_in {
    uint32_t src_slot;
    uint32_t src_gen;
    uint32_t buf_row_length;
    uint32_t buf_img_height;
    uint32_t aspect_mask;
    uint32_t mip_level;
    uint32_t base_layer;
    uint32_t layer_count;
    int32_t  off_x;
    int32_t  off_y;
    int32_t  off_z;
    uint32_t ext_w;
    uint32_t ext_h;
    uint32_t ext_d;
    uint32_t byte_size;
    uint32_t reserved;
} vk_ask_host_img_read_in_t;

typedef struct vk_destroy_res_pkt {
    uint32_t slot_kind;
    uint32_t slot;
    uint32_t gen;
    uint32_t reserved;
    uint64_t retire_after_frame;
} vk_destroy_res_pkt_t;

/* Host-side Descriptor Set, Texture Tier-2 LRU, Sampler Dedup, GPSO/CPSO LRU & Bindless Engine constants */
#define VK_MAX_HOST_DSL   32768u
#define VK_MAX_HOST_DS    262144u
#define VK_MAX_HOST_DPOOL 32768u
#define VK_MAX_HOST_PL    32768u
#define VK_MAX_HOST_TEX  65536u
#define VK_MAX_HOST_SMP  65536u
#define VK_WIRE_RESERVED_SMP_LO 380u
#define VK_WIRE_RESERVED_SMP_HI 383u /* exclusive */
#define VK_MAX_HOST_CPSO   32768u
#define VK_MAX_HOST_GPSO   32768u
#define VK_MAX_HOST_RT_PSO 1024u
#define VK_DESTROY_KIND_CPSO   5u /* Virtual compute pipeline destroy on ARM64 host */
#define VK_DESTROY_KIND_GPSO   6u /* Virtual graphics pipeline destroy on ARM64 host */
#define VK_DESTROY_KIND_RT_PSO 7u /* Virtual ray-tracing pipeline destroy on ARM64 host */

/* Wave 4B-5: VK_KHR_ray_tracing_pipeline wire contracts (32B GPU SBT handle) */
#define VK_RT_SBT_HANDLE_MAGIC       0x42535254u /* "BSRT" */
#define VK_RT_SBT_HANDLE_SIZE        32u
#define VK_RT_SBT_UNUSED             0xFFFFFFFFu
#define VK_RT_PIPE_FLAG_SKIP_TRIS    0x00000100u /* Matches SPIR-V RayFlags SkipTrianglesKHR */
#define VK_RT_PIPE_FLAG_SKIP_AABBS   0x00000200u /* Matches SPIR-V RayFlags SkipAABBsKHR */
#define VK_RT_PIPE_FLAG_DYN_STACK    0x00000400u /* Dynamic RT pipeline stack size enabled */
#define VK_RT_PIPE_FLAG_IS_LIBRARY   0x00000800u /* VK_PIPELINE_CREATE_LIBRARY_BIT_KHR */
#define VK_RT_GROUP_GENERAL          0u
#define VK_RT_GROUP_TRIANGLES_HIT    1u
#define VK_RT_GROUP_PROCEDURAL_HIT   2u
#define VK_RT_MAX_STAGES_PER_PIPE    8192u
#define VK_RT_MAX_GROUPS_PER_PIPE    8192u

typedef struct vk_rt_sbt_handle {
    uint32_t magic;           /* VK_RT_SBT_HANDLE_MAGIC */
    uint32_t pipe_id;         /* Virtual RT pipeline ID */
    uint32_t group_idx;       /* Shader group index */
    uint32_t chit_vft_idx;    /* VFT slot or VK_RT_SBT_UNUSED */
    uint32_t ahit_vft_idx;    /* VFT slot or VK_RT_SBT_UNUSED */
    uint32_t isect_vft_idx;   /* VFT slot or VK_RT_SBT_UNUSED */
    uint32_t general_vft_idx; /* VFT slot or VK_RT_SBT_UNUSED (rgen/rmiss/rcall) */
    uint32_t flags;           /* bit0 = is_procedural */
} vk_rt_sbt_handle_t;
_Static_assert(sizeof(vk_rt_sbt_handle_t) == VK_RT_SBT_HANDLE_SIZE, "vk_rt_sbt_handle_t must be 32B");

typedef struct vk_wire_rt_stage {
    uint32_t             stage;        /* BS_SMELTER_STAGE_RGEN..RCALL (8..13) */
    uint32_t             mod_id;       /* Host shader module ID */
    uint32_t             spec_count;   /* 0..VK_WIRE_MAX_SPECS */
    uint32_t             robust_flags; /* BS_SMELTER_ROBUST_* */
    vk_wire_spec_const_t specs[VK_WIRE_MAX_SPECS];
    char                 entry[VK_WIRE_MAX_ENTRY_NAME];
} vk_wire_rt_stage_t;

typedef struct vk_wire_rt_group {
    uint32_t type;        /* VK_RT_GROUP_* */
    uint32_t general_idx; /* Stage index or VK_RT_SBT_UNUSED */
    uint32_t chit_idx;    /* Stage index or VK_RT_SBT_UNUSED */
    uint32_t ahit_idx;    /* Stage index or VK_RT_SBT_UNUSED */
    uint32_t isect_idx;   /* Stage index or VK_RT_SBT_UNUSED */
    uint32_t reserved;
} vk_wire_rt_group_t;

typedef struct vk_create_rt_pipe_pkt {
    uint32_t         vrt_id;        /* Virtual RT pipeline ID (1..VK_MAX_HOST_RT_PSO-1) */
    uint32_t         pl_id;         /* Host pipeline layout ID */
    uint32_t         flags;         /* VK_RT_PIPE_FLAG_* */
    uint32_t         max_recursion; /* maxPipelineRayRecursionDepth */
    uint32_t         stage_count;   /* Precedes groups in payload_ref */
    uint32_t         group_count;
    uint32_t         payload_bytes;
    uint32_t         lib_count;     /* Trailing uint32_t lib_vrt_ids[lib_count] after groups */
    bs_vk_bulk_ref_t payload_ref;   /* vk_wire_rt_stage_t[], vk_wire_rt_group_t[], uint32_t lib_vrt_ids[] */
} vk_create_rt_pipe_pkt_t;

typedef struct vk_wire_sbt_region {
    uint64_t device_addr;
    uint64_t stride;
    uint64_t size;
} vk_wire_sbt_region_t;

typedef struct vk_cmd_trace_rays {
    vk_cmd_hdr_t         h;
    uint32_t             width;
    uint32_t             height;
    uint32_t             depth;
    vk_wire_sbt_region_t rgen;
    vk_wire_sbt_region_t miss;
    vk_wire_sbt_region_t hit;
    vk_wire_sbt_region_t call;
} vk_cmd_trace_rays_t;

#define VK_TRACE_RAYS_IND_FLAG_INDIRECT2 (1u << 0) /* indirect_addr points to VkTraceRaysIndirectCommand2KHR */

typedef struct vk_cmd_trace_rays_ind {
    vk_cmd_hdr_t         h;
    uint32_t             flags; /* VK_TRACE_RAYS_IND_FLAG_* */
    vk_wire_sbt_region_t rgen;
    vk_wire_sbt_region_t miss;
    vk_wire_sbt_region_t hit;
    vk_wire_sbt_region_t call;
    uint64_t             indirect_addr;
} vk_cmd_trace_rays_ind_t;

/* VK_EXT_transform_feedback wire commands (up to 4 XFB bindings & 4 streams) */
#define VK_XFB_MAX_BINDINGS 4u
#define VK_XFB_MAX_STREAMS  4u

typedef struct vk_cmd_bind_xfb_bufs {
    vk_cmd_hdr_t h;
    uint32_t     first_binding;
    uint32_t     binding_count;
    uint32_t     pad0;
    uint32_t     buf_slot[VK_XFB_MAX_BINDINGS];
    uint32_t     buf_gen[VK_XFB_MAX_BINDINGS];
    uint64_t     offset[VK_XFB_MAX_BINDINGS];
    uint64_t     size[VK_XFB_MAX_BINDINGS]; /* 0xFFFFFFFFFFFFFFFFull == VK_WHOLE_SIZE */
} vk_cmd_bind_xfb_bufs_t;

typedef struct vk_cmd_xfb_state {
    vk_cmd_hdr_t h;
    uint32_t     first_counter;
    uint32_t     counter_count;
    uint32_t     pad0;
    uint32_t     cnt_slot[VK_XFB_MAX_BINDINGS];
    uint32_t     cnt_gen[VK_XFB_MAX_BINDINGS];
    uint64_t     cnt_offset[VK_XFB_MAX_BINDINGS];
} vk_cmd_xfb_state_t;

typedef struct vk_cmd_draw_ind_byte_cnt {
    vk_cmd_hdr_t h;
    uint32_t     instance_count;
    uint32_t     first_instance;
    uint32_t     cnt_slot;
    uint32_t     cnt_gen;
    uint32_t     counter_offset;
    uint32_t     vertex_stride;
    uint32_t     pad0;
    uint64_t     cnt_buf_offset;
} vk_cmd_draw_ind_byte_cnt_t;

enum vk_ds_ctrl_op {
    VK_DS_CTRL_CREATE_DSL     = 1u,
    VK_DS_CTRL_DESTROY_DSL    = 2u,
    VK_DS_CTRL_ALLOC_DS       = 3u,
    VK_DS_CTRL_FREE_DS        = 4u,
    VK_DS_CTRL_COPY_DS        = 5u,
    VK_DS_CTRL_PATCH_BINDLESS = 6u,
    VK_DS_CTRL_CREATE_PL      = 7u,
    VK_DS_CTRL_DESTROY_PL     = 8u,
    VK_DS_CTRL_RESET_POOL     = 9u,
    VK_DS_CTRL_DESTROY_POOL   = 10u
};

typedef struct vk_wire_pl {
    uint32_t pl_id;
    uint32_t set_count;
    uint32_t dsl_ids[8];
} vk_wire_pl_t;

typedef struct vk_ds_ctrl_pkt {
    uint32_t        op;
    uint32_t        id0;
    uint32_t        id1;
    uint32_t        aux;
    uint32_t        aux2;
    uint32_t        reserved;
    bs_vk_bulk_ref_t data_ref;
} vk_ds_ctrl_pkt_t;

typedef struct vk_wire_dsl_decl {
    uint32_t binding;
    uint32_t desc_type;     /* raw VkDescriptorType */
    uint32_t count;         /* raw descriptorCount */
    uint32_t stage_flags;   /* raw VkShaderStageFlags */
    uint32_t binding_flags; /* raw VkDescriptorBindingFlags */
    uint16_t arg_id;        /* computed natively on ARM64 Forge (0 on wire) */
    uint16_t arg_smp_id;    /* computed natively on ARM64 Forge (0 on wire) */
    uint16_t arg_span;      /* computed natively on ARM64 Forge (0 on wire) */
    uint16_t flags;         /* computed natively on ARM64 Forge (0 on wire) */
} vk_wire_dsl_decl_t;

typedef struct vk_wire_dsl_imm {
    uint32_t binding;
    uint32_t array_elem;
    uint32_t desc_type;
    uint32_t smp_slot;
    uint32_t smp_gen;
    uint32_t reserved;
} vk_wire_dsl_imm_t;

/* Raw Vulkan VkDescriptorSetLayoutCreateInfo header — all bindless/ArgBuf policy lives on ARM64 Forge */
typedef struct vk_wire_dsl_hdr {
    uint32_t dsl_id;
    uint32_t create_flags; /* raw VkDescriptorSetLayoutCreateFlags */
    uint32_t decl_count;
    uint32_t imm_count;
    /* Followed by vk_wire_dsl_decl_t[decl_count] then vk_wire_dsl_imm_t[imm_count] */
} vk_wire_dsl_hdr_t;

typedef struct vk_wire_ds_copy {
    uint32_t src_ds_id;
    uint32_t dst_ds_id;
    uint32_t src_binding;
    uint32_t src_array_elem;
    uint32_t dst_binding;
    uint32_t dst_array_elem;
    uint32_t count;
    uint32_t reserved;
} vk_wire_ds_copy_t;

#define VK_DS_WRITE_FLAG_HAS_SAMPLER   (1u << 0) /* combined/sampler write carries explicit sampler */
#define VK_DS_WRITE_FLAG_EXPLICIT_NULL (1u << 1) /* VK_NULL_HANDLE texture/texel-buffer write (nullDescriptor) */

typedef struct vk_ds_write_ent {
    uint32_t ds_id;
    uint32_t binding;
    uint32_t array_elem;     /* byte offset for INLINE_UNIFORM_BLOCK */
    uint32_t desc_type;      /* VkDescriptorType */
    uint32_t slot;           /* buf/tex/smp slot, or IUB byte_len */
    uint32_t gen;            /* buf/tex/smp gen, or IUB payload byte offset in staging blob */
    uint32_t smp_slot;       /* combined image sampler's sampler slot */
    uint32_t smp_gen;
    uint32_t buf_offset;
    uint32_t buf_range;
    uint32_t buf_total_size; /* total buffer byte_size for spvBufferSizeBuffer */
    uint32_t flags;          /* VK_DS_WRITE_FLAG_* */
} vk_ds_write_ent_t;

typedef struct vk_ds_update_pkt {
    uint32_t        entry_count;
    uint32_t        total_bytes;
    bs_vk_bulk_ref_t data_ref;
} vk_ds_update_pkt_t;

/* Host-side RenderPass, Framebuffer & DynamicRendering Engine (Phase 4: unlimited atts/subpasses) */
#define VK_MAX_HOST_RP 32768u
#define VK_MAX_HOST_FB 32768u

enum vk_rp_ctrl_op {
    VK_RP_CTRL_CREATE_RP  = 1u,
    VK_RP_CTRL_DESTROY_RP = 2u,
    VK_RP_CTRL_CREATE_FB  = 3u,
    VK_RP_CTRL_DESTROY_FB = 4u
};

typedef struct vk_rp_ctrl_pkt {
    uint32_t        op;
    uint32_t        id0;         /* rp_id or fb_id */
    uint32_t        aux0;        /* att_count (RP or FB) */
    uint32_t        aux1;        /* sub_count (RP) */
    uint32_t        aux2;        /* width (FB) */
    uint32_t        aux3;        /* height (FB) */
    uint32_t        total_bytes;
    uint32_t        reserved;
    bs_vk_bulk_ref_t data_ref;
} vk_rp_ctrl_pkt_t;

typedef struct vk_wire_rp_att {
    uint32_t mtl_fmt;          /* raw VkFormat */
    uint32_t load_op;          /* raw VkAttachmentLoadOp (incl. VK_ATTACHMENT_LOAD_OP_NONE) */
    uint32_t store_op;         /* raw VkAttachmentStoreOp (incl. VK_ATTACHMENT_STORE_OP_NONE) */
    uint32_t stencil_load_op;  /* raw VkAttachmentLoadOp */
    uint32_t stencil_store_op; /* raw VkAttachmentStoreOp */
    uint32_t initial_layout;   /* raw VkImageLayout */
    uint32_t final_layout;     /* raw VkImageLayout */
    uint32_t samples;          /* raw VkSampleCountFlagBits */
} vk_wire_rp_att_t;

typedef struct vk_wire_rp_sub {
    uint32_t color_count;
    int32_t  color_atts[VK_WIRE_MAX_COLOR_ATTS];
    int32_t  resolve_atts[VK_WIRE_MAX_COLOR_ATTS];
    uint32_t input_count;
    int32_t  input_atts[VK_WIRE_MAX_COLOR_ATTS];
    int32_t  depth_att;
    int32_t  resolve_att; /* mirror of resolve_atts[0] for convenience */
    int32_t  depth_resolve_att;
    uint32_t depth_resolve_mode;
    uint32_t stencil_resolve_mode;
    uint32_t view_mask;
} vk_wire_rp_sub_t;

typedef struct vk_wire_rp_dep {
    uint32_t src_subpass;
    uint32_t dst_subpass;
    uint32_t src_stage_mask;
    uint32_t dst_stage_mask;
    uint32_t src_access_mask;
    uint32_t dst_access_mask;
    uint32_t dep_flags;
    int32_t  view_offset;
} vk_wire_rp_dep_t;

typedef struct vk_wire_fb_att {
    uint32_t tex_slot;
    uint32_t tex_gen;
    uint32_t mtl_fmt;
    uint16_t base_mip;
    uint16_t base_layer;
    uint16_t width;
    uint16_t height;
    uint16_t sample_count;
    uint16_t flags; /* bit0 = is_swapchain */
} vk_wire_fb_att_t;

typedef struct vk_wire_clear_val {
    uint32_t u[4]; /* Raw 16-byte VkClearValue */
} vk_wire_clear_val_t;

typedef struct vk_cmd_begin_rp_host {
    vk_cmd_hdr_t h;
    uint32_t     rp_id;
    uint32_t     fb_id;
    uint32_t     area_x;
    uint32_t     area_y;
    uint32_t     area_w;
    uint32_t     area_h;
    uint16_t     clear_count;
    uint16_t     override_att_count;
    /* Followed inline by vk_wire_clear_val_t[clear_count] then vk_wire_fb_att_t[override_att_count] */
} vk_cmd_begin_rp_host_t;

typedef struct vk_wire_dyn_att {
    uint32_t tex_slot;
    uint32_t tex_gen;
    uint32_t mtl_fmt;
    uint32_t resolve_slot;
    uint32_t resolve_gen;
    uint32_t resolve_mode; /* raw VkResolveModeFlagBits */
    uint16_t base_mip;
    uint16_t base_layer;
    uint16_t width;
    uint16_t height;
    uint16_t sample_count;
    uint16_t reserved;
    uint32_t load_op;      /* raw VkAttachmentLoadOp */
    uint32_t store_op;     /* raw VkAttachmentStoreOp */
    uint32_t clear_u[4];
} vk_wire_dyn_att_t;

typedef struct vk_cmd_begin_rendering_host {
    vk_cmd_hdr_t h;
    uint32_t     area_x;
    uint32_t     area_y;
    uint32_t     area_w;
    uint32_t     area_h;
    uint32_t     layer_count; /* raw VkRenderingInfo.layerCount */
    uint32_t     view_mask;   /* raw VkRenderingInfo.viewMask */
    uint8_t      color_count; /* 0..VK_WIRE_MAX_COLOR_ATTS */
    uint8_t      has_depth;
    uint8_t      has_stencil;
    uint8_t      reserved;
    /* Followed inline by vk_wire_dyn_att_t[color_count + has_depth + has_stencil] */
} vk_cmd_begin_rendering_host_t;

/* ============================================================================
 * Native ARM64 Host Memory & Virtual Buffer Engine (Phase 5 Zero-Copy UMA)
 * ============================================================================ */
#define VK_MAX_HOST_MEM 65536u
#define VK_MAX_HOST_BUF BS_BDA_MAX_SLOTS
#define VK_WIRE_RESERVED_BUF_LO 3500u
#define VK_WIRE_RESERVED_BUF_HI 4096u /* exclusive */

enum vk_mem_ctrl_op {
    VK_MEM_CTRL_CREATE_SHARED = 0u, /* Import shared mmap backing file -> MetalCore MTLBuffer slab */
    VK_MEM_CTRL_CREATE_DEV    = 1u, /* Record DEVICE_LOCAL VkDeviceMemory */
    VK_MEM_CTRL_DESTROY_MEM   = 2u, /* Retire shared MTLBuffer slab after GPU frame */
    VK_MEM_CTRL_BIND_BUF        = 3u, /* Bind virtual VkBuffer (vbuf_id) to (mem_id, mem_offset) */
    VK_MEM_CTRL_BIND_IMG        = 4u, /* Bind virtual VkImage (vbuf_id) to (mem_id, mem_offset) */
    VK_MEM_CTRL_SYNC_BOUND_IMG  = 5u  /* Upload linear VkImage bound to shared mem_id on ARM64 Forge */
};

typedef struct vk_mem_ctrl_pkt {
    uint32_t op;                 /* vk_mem_ctrl_op */
    uint32_t mem_id;             /* 1..VK_MAX_HOST_MEM-1 */
    uint32_t mem_gen;
    uint32_t vbuf_id;            /* For BIND_BUF/BIND_IMG: virtual buffer or image slot */
    uint32_t vbuf_gen;           /* For BIND_BUF/BIND_IMG */
    uint32_t reserved;           /* For BIND_IMG: optional plane_aspect (0=whole, 0x10/0x20/0x40=plane 0/1/2) */
    uint64_t byte_size;          /* For CREATE_SHARED / CREATE_DEV */
    uint64_t mem_offset;         /* For BIND_BUF */
    uint64_t retire_after_frame; /* For DESTROY_MEM */
    char     name[64];           /* For CREATE_SHARED: basename inside MTLF_BS_REGION_DIR */
    uint64_t host_ptr;           /* For CREATE_SHARED: optional 16 KiB-aligned caller-owned host ptr (0 = alloc) */
} vk_mem_ctrl_pkt_t;

/* ============================================================================
 * BS_NIBBLER Vulkan Frontend Event Channel (Domain 8: "wine.vk_fe")
 * ============================================================================ */
enum vk_fe_nib_code {
    VK_FE_NIB_OK               = 0u,
    VK_FE_NIB_STUB_CALLED      = 1u,
    VK_FE_NIB_UNWIRED_DYN      = 2u,
    VK_FE_NIB_VK_ERROR         = 3u,
    VK_FE_NIB_UNSUPPORTED_FEAT = 4u,
    VK_FE_NIB_WAIT_TIMEOUT     = 5u,
    VK_FE_NIB_DEBUG_ERR        = 6u,
    VK_FE_NIB_DEBUG_WARN       = 7u,
    VK_FE_NIB_WAIT_RETRY       = 8u,
    VK_FE_NIB_CODE_COUNT       = 9u
};

enum vk_fe_nib_op {
    VK_FE_OP_UNKNOWN               = 0u,
    VK_FE_OP_QUEUE_BIND_SPARSE     = 1u,
    VK_FE_OP_CMD_BUILD_AS_INDIRECT = 2u,
    VK_FE_OP_BUILD_AS_HOST         = 3u,
    VK_FE_OP_COPY_AS_HOST          = 4u,
    VK_FE_OP_COPY_AS_TO_MEM_HOST   = 5u,
    VK_FE_OP_COPY_MEM_TO_AS_HOST   = 6u,
    VK_FE_OP_CMD_COPY_AS_TO_MEM    = 7u,
    VK_FE_OP_CMD_COPY_MEM_TO_AS    = 8u,
    VK_FE_OP_DESTROY_CU_MODULE     = 9u,
    VK_FE_OP_DESTROY_CU_FUNC       = 10u,
    VK_FE_OP_CMD_CU_LAUNCH         = 11u,
    VK_FE_OP_CMD_SET_LOGIC_OP      = 12u,
    VK_FE_OP_CMD_SET_PATCH_CP      = 13u,
    VK_FE_OP_CMD_SET_DEPTH_BOUNDS  = 14u,
    VK_FE_OP_CMD_SET_DEPTH_BNDS_EN = 15u,
    VK_FE_OP_CMD_SET_LINE_WIDTH    = 16u,
    VK_FE_OP_CMD_SET_LINE_STIPPLE  = 17u,
    VK_FE_OP_CREATE_BUFFER         = 18u,
    VK_FE_OP_ALLOC_MEMORY          = 19u,
    VK_FE_OP_CREATE_IMAGE          = 20u,
    VK_FE_OP_CREATE_SAMPLER        = 21u,
    VK_FE_OP_CREATE_AS             = 22u,
    VK_FE_OP_WAIT_FENCES           = 23u,
    VK_FE_OP_WAIT_SEMAPHORES       = 24u,
    VK_FE_OP_CREATE_DEVICE         = 25u,
    VK_FE_OP_CREATE_INSTANCE       = 26u,
    VK_FE_OP_DEBUG_UTILS_MSG       = 27u,
    VK_FE_OP_DEBUG_REPORT_MSG      = 28u,
    VK_FE_OP_CREATE_SHADER_MODULE  = 29u,
    VK_FE_OP_CREATE_GFX_PIPELINES  = 30u,
    VK_FE_OP_CREATE_COMP_PIPELINES = 31u,
    VK_FE_OP_STAGING_ALLOC         = 32u,
    VK_FE_OP_COUNT                 = 33u
};

typedef struct vk_nibbler_event_pkt {
    uint32_t code;     /* enum vk_fe_nib_code */
    uint32_t op_id;    /* enum vk_fe_nib_op -> exact Vulkan API symbol name on host */
    uint32_t slot;
    uint32_t gen;
    uint32_t detail_u; /* VkResult, mask, timeout_ms, or argument detail */
} vk_nibbler_event_pkt_t;

/* ============================================================================
 * Borrowed Khronos Vulkan 1.4 Dispatch Bridge ABI (Pure C23, Zero <vulkan.h>)
 * Connects a live "vk.v1" Patron instance to the engine-free Khronos frontend
 * without booting a second Shopkeep/Core/Window or breaking [F-WINE-OUT/IN].
 * ============================================================================ */
#define BS_VK_BORROWED_ABI_V1     1u
#define BS_VK_KHRONOS_FACTORY_SYM "bs_vk_khronos_get_factory_v1"

typedef void (*bs_vk_abi_proc_fn_t)(void);
typedef bs_vk_abi_proc_fn_t (*bs_vk_abi_gipa_fn_t)(void *vk_instance, const char *name);

typedef struct bs_vk_borrowed_backend_v1 {
    uint32_t size;
    uint32_t abi_version; /* BS_VK_BORROWED_ABI_V1 */
    void    *ctx;

    int      (*get_uma_pool)(void *ctx, uint8_t **out_base, uint32_t *out_bytes);
    int      (*exec_op)(void *ctx, uint32_t vk_kind,
                        const void *in_body, uint32_t in_len,
                        void *out_reply, uint32_t out_cap, uint32_t *out_len);
    void    *(*map_mem_uma)(void *ctx, uint32_t mem_id, uint64_t *out_byte_size);
    void    *(*map_buf_uma)(void *ctx, uint32_t vbuf_id, uint64_t *out_byte_size);
    uint32_t (*rec_create)(void *ctx);
    void     (*rec_destroy)(void *ctx, uint32_t rec_handle);
    int      (*exec_parallel)(void *ctx, uint32_t rec_handle,
                              const void *cmd_bytes, uint32_t cmd_len);
    int      (*commit_parallel)(void *ctx, const uint32_t *rec_handles,
                                uint32_t rec_count, uint64_t frame_n);
    uint64_t (*done_frame)(void *ctx);
    int      (*wait_frame)(void *ctx, uint64_t target_frame_n, uint32_t timeout_ms);
    void     (*wait_idle)(void *ctx, uint32_t timeout_ms);
    uint32_t (*is_windowed)(void *ctx);
} bs_vk_borrowed_backend_v1_t;

typedef struct bs_vk_khronos_factory_v1 {
    uint32_t size;
    uint32_t abi_version; /* BS_VK_BORROWED_ABI_V1 */
    bs_vk_abi_gipa_fn_t get_instance_proc_addr;
    int (*create_borrowed_instance)(const bs_vk_borrowed_backend_v1_t *backend,
                                    const void *vk_create_info_or_null,
                                    void **out_vk_instance);
    int (*create_host_surface)(void *vk_instance, void **out_vk_surface);
    /* Shared per-host session hooks (guarded by size >= sizeof(*fac)) so
     * simultaneous borrowed VkInstances share one UMA pool allocator. */
    void *(*create_borrowed_session)(const bs_vk_borrowed_backend_v1_t *backend);
    void  (*destroy_borrowed_session)(void *session);
    int   (*create_session_instance)(void *session,
                                     const void *vk_create_info_or_null,
                                     void **out_vk_instance);
} bs_vk_khronos_factory_v1_t;

/* ============================================================================
 * Vulkan Dynamic Guest RPC Channel ("guest.rpc.vk")
 * sub_op == VK_KIND_* (208..248) dispatches directly to vk.patron exec_op;
 * sub_op == VK_RPC_OP_* (1001..1008) handles parallel recording, UMA mapping,
 * texture readback, and async shader-compile drain through BS_INGRESS_OP_PATRON_CALL.
 * ============================================================================ */
#define VK_RPC_CAP_NAME     "guest.rpc.vk"
#define VK_RPC_MAX_PAR_RECS 64u

enum vk_rpc_op {
    VK_RPC_OP_REC_CREATE      = 1001u, /* out: uint32_t rec_handle */
    VK_RPC_OP_REC_DESTROY     = 1002u, /* in:  uint32_t rec_handle */
    VK_RPC_OP_EXEC_PARALLEL   = 1003u, /* in:  vk_rpc_exec_parallel_in_t (PTR_MASK_IN(0)) */
    VK_RPC_OP_COMMIT_PARALLEL = 1004u, /* in:  vk_rpc_commit_parallel_in_t */
    VK_RPC_OP_MAP_BUF_UMA     = 1005u, /* in:  uint32_t vbuf_id; out: vk_rpc_map_uma_out_t (PTR_MASK_OUT(0)) */
    VK_RPC_OP_MAP_MEM_UMA     = 1006u, /* in:  uint32_t mem_id;  out: vk_rpc_map_uma_out_t (PTR_MASK_OUT(0)) */
    VK_RPC_OP_READBACK_TEX    = 1007u, /* in:  vk_rpc_readback_tex_in_t (PTR_MASK_IN(0)) */
    VK_RPC_OP_FLUSH_COMPILES  = 1008u, /* in:  none; out: none */
};

typedef struct vk_rpc_exec_parallel_in {
    uint64_t cmd_ptr;     /* qword 0: BS_INGRESS_PTR_MASK_IN(0) */
    uint32_t rec_handle;
    uint32_t cmd_len;
} vk_rpc_exec_parallel_in_t;

typedef struct vk_rpc_commit_parallel_in {
    uint32_t rec_count;
    uint32_t reserved;
    uint64_t frame_n;
    uint32_t rec_handles[VK_RPC_MAX_PAR_RECS];
} vk_rpc_commit_parallel_in_t;

typedef struct vk_rpc_map_uma_out {
    uint64_t host_ptr;    /* qword 0: BS_INGRESS_PTR_MASK_OUT(0) */
    uint64_t byte_size;
} vk_rpc_map_uma_out_t;

typedef struct vk_rpc_readback_tex_in {
    uint64_t dst_ptr;     /* qword 0: BS_INGRESS_PTR_MASK_IN(0) */
    uint32_t vtex_id;
    uint32_t width;
    uint32_t height;
    uint32_t bytes_per_row;
    uint32_t byte_size;
    uint32_t reserved;
} vk_rpc_readback_tex_in_t;

#endif /* BS_ABI_VK_WIRE_H */
