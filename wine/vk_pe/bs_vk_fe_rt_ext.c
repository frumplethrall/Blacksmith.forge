/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_rt_ext.c
 * Vulkan 1.4 frontend domain module: VK_KHR_acceleration_structure,
 * VK_KHR_deferred_host_operations, VK_KHR_ray_query, VK_EXT_sample_locations,
 * optional VK_NVX_* shims, and PE upscaler interop helpers.
 *
 * ZERO mutable globals. Communicates with core frontend strictly via bs_vk_fe_api.h.
 */
#include <vulkan/vulkan.h>

#include "bs_abi_binding.h"
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_cmdbuf.h"
#include "bs_vk_fe_desc.h"
#include "bs_vk_fe_pipeline.h"
#include "bs_vk_fe_resources.h"
#include "bs_vk_os.h"
#include "bs_vk_pe_interop.h"
#include "bs_bellows_mem_ops.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>


/* ============================================================================
 * Shot 103: VK_KHR_acceleration_structure, VK_KHR_ray_query, VK_EXT_sample_locations
 *           & Internal PE Upscaler Interop Exports
 * ============================================================================ */
static void vk_rt_decode_bda(VkDeviceAddress addr, uint32_t *out_slot, uint32_t *out_off) {
    if (out_slot) *out_slot = 0u;
    if (out_off)  *out_off  = 0u;
    if (addr >= BS_BDA_VA_BASE) {
        uint64_t rel  = addr - BS_BDA_VA_BASE;
        uint64_t slot = rel >> BS_BDA_SLOT_SHIFT;
        if (slot > 0ull && slot < (uint64_t)BS_BDA_MAX_SLOTS) {
            if (out_slot) *out_slot = (uint32_t)slot;
            if (out_off)  *out_off  = (uint32_t)(rel & BS_BDA_OFF_MASK);
        }
    }
}

typedef struct vk_rt_vtx_fmt_map {
    VkFormat vk_fmt;
    uint32_t core_fmt;
    uint32_t default_stride;
} vk_rt_vtx_fmt_map_t;

static const vk_rt_vtx_fmt_map_t kVkRtVtxFmtTable[] = {
    { VK_FORMAT_R32G32B32_SFLOAT,       BS_CORE_RT_VTX_FMT_FLOAT3,      12u },
    { VK_FORMAT_R32G32B32A32_SFLOAT,    BS_CORE_RT_VTX_FMT_FLOAT3,      16u },
    { VK_FORMAT_R32G32_SFLOAT,          BS_CORE_RT_VTX_FMT_FLOAT2,       8u },
    { VK_FORMAT_R16G16B16_SFLOAT,       BS_CORE_RT_VTX_FMT_HALF3,        6u },
    { VK_FORMAT_R16G16B16A16_SFLOAT,    BS_CORE_RT_VTX_FMT_HALF3,        8u },
    { VK_FORMAT_R16G16_SFLOAT,          BS_CORE_RT_VTX_FMT_HALF2,        4u },
    { VK_FORMAT_R16G16_SNORM,           BS_CORE_RT_VTX_FMT_SHORT2_NORM,  4u },
    { VK_FORMAT_R16G16B16A16_SNORM,     BS_CORE_RT_VTX_FMT_SHORT4_NORM,  8u },
    { VK_FORMAT_R16G16_UNORM,           BS_CORE_RT_VTX_FMT_USHORT2_NORM, 4u },
    { VK_FORMAT_R16G16B16A16_UNORM,     BS_CORE_RT_VTX_FMT_USHORT4_NORM, 8u },
};

static void vk_rt_map_vtx_fmt(VkFormat fmt, uint32_t *out_core_fmt, uint32_t *out_stride) {
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(kVkRtVtxFmtTable) / sizeof(kVkRtVtxFmtTable[0])); i++) {
        if (kVkRtVtxFmtTable[i].vk_fmt == fmt) {
            *out_core_fmt = kVkRtVtxFmtTable[i].core_fmt;
            *out_stride   = kVkRtVtxFmtTable[i].default_stride;
            return;
        }
    }
    *out_core_fmt = BS_CORE_RT_VTX_FMT_FLOAT3;
    *out_stride   = 12u;
}

static void vk_rt_fill_blas_geom(const VkAccelerationStructureGeometryKHR *g,
                                 uint32_t pcnt, uint32_t poff, uint32_t fvtx, uint32_t xoff,
                                 bs_core_rt_tri_geom_t *dst) {
    if (!g || !dst) return;
    if (g->geometryType == VK_GEOMETRY_TYPE_AABBS_KHR) {
        const VkAccelerationStructureGeometryAabbsDataKHR *ad = &g->geometry.aabbs;
        uint32_t bbs = 0u, bbo = 0u;
        vk_rt_decode_bda(ad->data.deviceAddress, &bbs, &bbo);
        dst->vb_slot        = bbs;
        dst->vb_gen         = bbs ? 1u : 0u;
        dst->vb_offset      = bbo + poff;
        dst->vb_stride      = (uint32_t)(ad->stride >= 24u ? ad->stride : 24u);
        dst->triangle_count = pcnt;
        dst->opaque         = ((g->flags & VK_GEOMETRY_OPAQUE_BIT_KHR) ? BS_CORE_RT_GEOM_FLAG_OPAQUE : 0u) |
                              ((g->flags & VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR) ? BS_CORE_RT_GEOM_FLAG_NO_DUP_ANYHIT : 0u);
        dst->geom_type      = BS_CORE_RT_GEOM_AABBS;
        return;
    }
    if (g->geometryType != VK_GEOMETRY_TYPE_TRIANGLES_KHR) return;
    const VkAccelerationStructureGeometryTrianglesDataKHR *td = &g->geometry.triangles;
    uint32_t vbs = 0u, vbo = 0u, ibs = 0u, ibo = 0u, xfs = 0u, xfo = 0u;
    vk_rt_decode_bda(td->vertexData.deviceAddress, &vbs, &vbo);
    if (td->indexType != VK_INDEX_TYPE_NONE_KHR) {
        vk_rt_decode_bda(td->indexData.deviceAddress, &ibs, &ibo);
    }
    if (td->transformData.deviceAddress != 0ull) {
        vk_rt_decode_bda(td->transformData.deviceAddress, &xfs, &xfo);
    }
    uint32_t core_fmt = BS_CORE_RT_VTX_FMT_FLOAT3, def_stride = 12u;
    vk_rt_map_vtx_fmt(td->vertexFormat, &core_fmt, &def_stride);
    uint32_t stride = (uint32_t)(td->vertexStride ? td->vertexStride : def_stride);
    dst->vb_slot        = vbs;
    dst->vb_gen         = vbs ? 1u : 0u;
    dst->vb_offset      = vbo + fvtx * stride + ((ibs == 0u) ? poff : 0u);
    dst->vb_stride      = stride;
    dst->ib_slot        = ibs;
    dst->ib_gen         = ibs ? 1u : 0u;
    dst->ib_offset      = ibo + ((ibs != 0u) ? poff : 0u);
    dst->index_type     = (td->indexType == VK_INDEX_TYPE_UINT16) ? BS_CORE_INDEX_U16 : BS_CORE_INDEX_U32;
    dst->triangle_count = pcnt;
    dst->opaque         = ((g->flags & VK_GEOMETRY_OPAQUE_BIT_KHR) ? BS_CORE_RT_GEOM_FLAG_OPAQUE : 0u) |
                          ((g->flags & VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR) ? BS_CORE_RT_GEOM_FLAG_NO_DUP_ANYHIT : 0u);
    dst->geom_type      = BS_CORE_RT_GEOM_TRIANGLES;
    dst->vertex_format  = core_fmt;
    dst->xform_slot     = xfs;
    dst->xform_gen      = xfs ? 1u : 0u;
    dst->xform_offset   = xfs ? (xfo + xoff) : 0u;
    dst->max_vertex     = (ibs != 0u) ? (td->maxVertex + 1u) : (pcnt * 3u);
}

static void vk_rt_fill_blas_geoms_arr(const VkAccelerationStructureBuildGeometryInfoKHR *info,
                                      const uint32_t *prim_counts,
                                      const VkAccelerationStructureBuildRangeInfoKHR *ranges,
                                      bs_core_rt_tri_geom_t *dst_arr, uint32_t gc) {
    for (uint32_t i = 0u; i < gc; i++) {
        const VkAccelerationStructureGeometryKHR *g =
            info->pGeometries ? &info->pGeometries[i]
                              : (info->ppGeometries ? info->ppGeometries[i] : NULL);
        uint32_t pcnt = ranges ? ranges[i].primitiveCount : (prim_counts ? prim_counts[i] : 0u);
        uint32_t poff = ranges ? ranges[i].primitiveOffset : 0u;
        uint32_t fvtx = ranges ? ranges[i].firstVertex : 0u;
        uint32_t xoff = ranges ? ranges[i].transformOffset : 0u;
        vk_rt_fill_blas_geom(g, pcnt, poff, fvtx, xoff, &dst_arr[i]);
    }
}

static void vk_rt_fill_build_desc(const VkAccelerationStructureBuildGeometryInfoKHR *info,
                                  const uint32_t *prim_counts,
                                  const VkAccelerationStructureBuildRangeInfoKHR *ranges,
                                  bs_core_rt_build_desc_t *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!info) return;
    out->is_tlas = (info->type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) ? 1u : 0u;
    if (info->flags & VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR)      out->usage_flags |= BS_CORE_RT_USAGE_REFIT;
    if (info->flags & VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR) out->usage_flags |= BS_CORE_RT_USAGE_FAST_BUILD;
    if (info->flags & VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR) out->usage_flags |= BS_CORE_RT_USAGE_FAST_TRACE;
    if (!out->is_tlas && (info->flags & VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_DATA_ACCESS_BIT_KHR)) {
        out->reserved |= VK_RT_BUILD_FLAG_ALLOW_DATA_ACCESS;
    }

    uint32_t gc = info->geometryCount;
    if (out->is_tlas) {
        out->reserved |= VK_RT_BUILD_FLAG_VK_INSTANCES;
        if (gc > 0u) {
            const VkAccelerationStructureGeometryKHR *g =
                info->pGeometries ? &info->pGeometries[0]
                                  : (info->ppGeometries ? info->ppGeometries[0] : NULL);
            if (g && g->geometryType == VK_GEOMETRY_TYPE_INSTANCES_KHR) {
                if (g->geometry.instances.arrayOfPointers) out->reserved |= VK_RT_BUILD_FLAG_PTR_ARRAY;
                uint32_t islot = 0u, ioff = 0u;
                vk_rt_decode_bda(g->geometry.instances.data.deviceAddress, &islot, &ioff);
                out->inst_buf_slot   = islot;
                out->inst_buf_gen    = islot ? 1u : 0u;
                out->inst_buf_offset = ioff + (ranges ? ranges[0].primitiveOffset : 0u);
                out->inst_count      = ranges ? ranges[0].primitiveCount : (prim_counts ? prim_counts[0] : 0u);
            }
        }
        return;
    }

    if (gc > BS_CORE_RT_MAX_EXT_GEOMS) gc = BS_CORE_RT_MAX_EXT_GEOMS;
    out->geom_count = gc;
    if (gc <= BS_CORE_RT_MAX_GEOMS) {
        vk_rt_fill_blas_geoms_arr(info, prim_counts, ranges, out->geoms, gc);
    }
}

typedef struct vk_rt_as_addr_ent {
    uint64_t addr;
    uint32_t gen;
} vk_rt_as_addr_ent_t;

typedef struct vk_rt_inst_state {
    bs_vk_mutex_t        addr_lock;
    vk_rt_as_addr_ent_t *as_gpu_addr;
    volatile int32_t     deferred_op_seq;
} vk_rt_inst_state_t;

static void *vk_rt_inst_ctor(void) {
    vk_rt_inst_state_t *st = (vk_rt_inst_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return NULL;
    st->as_gpu_addr = (vk_rt_as_addr_ent_t *)bs_mem_host_calloc(NULL, BS_CORE_RT_MAX_ACCEL_STRUCTS, sizeof(*st->as_gpu_addr));
    if (!st->as_gpu_addr) {
        bs_mem_host_free(NULL, st);
        return NULL;
    }
    bs_vk_mutex_init(&st->addr_lock);
    st->deferred_op_seq = 1;
    return st;
}
static void vk_rt_inst_dtor(void *p) {
    vk_rt_inst_state_t *st = (vk_rt_inst_state_t *)p;
    if (!st) return;
    bs_vk_mutex_destroy(&st->addr_lock);
    bs_mem_host_free(NULL, st->as_gpu_addr);
    bs_mem_host_free(NULL, st);
}
static vk_rt_inst_state_t *vk_rt_inst(VkDevice d) {
    return (vk_rt_inst_state_t *)bs_vk_fe_dev_inst_substate(d, BS_VK_FE_INST_SUB_RT, vk_rt_inst_ctor, vk_rt_inst_dtor);
}

VKAPI_ATTR void VKAPI_CALL vkGetAccelerationStructureBuildSizesKHR(
    VkDevice device, VkAccelerationStructureBuildTypeKHR buildType,
    const VkAccelerationStructureBuildGeometryInfoKHR *pBuildInfo,
    const uint32_t *pMaxPrimitiveCounts,
    VkAccelerationStructureBuildSizesInfoKHR *pSizeInfo) {
    (void)buildType;
    if (!pSizeInfo) return;
    pSizeInfo->accelerationStructureSize = 0u;
    pSizeInfo->updateScratchSize         = 0u;
    pSizeInfo->buildScratchSize          = 0u;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !pBuildInfo) return;

    bs_core_rt_build_desc_t bd;
    vk_rt_fill_build_desc(pBuildInfo, pMaxPrimitiveCounts, NULL, &bd);

    uint32_t geoms_off = (uint32_t)((sizeof(bd) + 15u) & ~15u);
    uint32_t ext_bytes = (!bd.is_tlas && bd.geom_count > BS_CORE_RT_MAX_GEOMS)
                             ? (uint32_t)((uint64_t)bd.geom_count * sizeof(bs_core_rt_tri_geom_t)) : 0u;
    uint32_t out_off   = (geoms_off + ext_bytes + 15u) & ~15u;
    uint32_t alloc_sz  = out_off + (uint32_t)((sizeof(bs_core_rt_as_sizes_t) + 15u) & ~15u);
    bs_vk_bulk_ref_t ref;
    uint64_t pin = 0ull;
    uint8_t *uma = (uint8_t *)bs_vk_fe_alloc_staging_pinned_retry(device, alloc_sz, 16u, 0ull, &ref, &pin);
    if (!uma) return;
    (void)bs_mem_copy(NULL, uma, alloc_sz, &bd, sizeof(bd));
    if (ext_bytes > 0u) {
        (void)bs_mem_zero(NULL, uma + geoms_off, ext_bytes);
        vk_rt_fill_blas_geoms_arr(pBuildInfo, pMaxPrimitiveCounts, NULL,
                                  (bs_core_rt_tri_geom_t *)(uma + geoms_off), bd.geom_count);
    }

    if (bs_vk_fe_ask_cache_ok(device, VK_ASK_RT_SIZES, 0u, out_off, 0ull, &ref, NULL)) {
        bs_core_rt_as_sizes_t sz;
        (void)bs_mem_copy(NULL, &sz, sizeof(sz), uma + out_off, sizeof(sz));
        pSizeInfo->accelerationStructureSize = (sz.as_bytes + 255ull) & ~255ull;
        pSizeInfo->buildScratchSize          = (sz.build_scratch_bytes + 255ull) & ~255ull;
        pSizeInfo->updateScratchSize         = (sz.refit_scratch_bytes + 255ull) & ~255ull;
    }
    bs_vk_client_unpin_staging(cli, pin);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateAccelerationStructureKHR(
    VkDevice device, const VkAccelerationStructureCreateInfoKHR *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkAccelerationStructureKHR *pAccelerationStructure) {
    (void)pAllocator;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !pCreateInfo || !pAccelerationStructure) return VK_ERROR_INITIALIZATION_FAILED;
    vk_rt_inst_state_t *rst = vk_rt_inst(device);
    bs_vk_handle_t h = bs_vk_fe_alloc_handle(device, VK_ALLOC_ID_RT_AS, VK_ALLOC_ID_MODE_NORMAL, 0u);
    uint32_t slot = h.slot, gen = h.gen;
    if (slot == 0u || slot >= BS_CORE_RT_MAX_ACCEL_STRUCTS) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_AS,
                                  slot, 0u, (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (rst) {
        bs_vk_mutex_lock(&rst->addr_lock);
        rst->as_gpu_addr[slot].addr = 0ull;
        rst->as_gpu_addr[slot].gen  = gen;
        bs_vk_mutex_unlock(&rst->addr_lock);
    }

    vk_rt_ctrl_pkt_t pkt;
    (void)bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.op        = VK_RT_CTRL_CREATE_AS;
    pkt.slot      = slot;
    pkt.gen       = gen;
    pkt.count     = (pCreateInfo->type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) ? 1u : 0u;
    pkt.byte_size = pCreateInfo->size ? pCreateInfo->size : 4096ull;
    if (bs_vk_client_send_pkt(cli, VK_KIND_RT_CTRL, &pkt, (uint32_t)sizeof(pkt)) != BS_VK_CLI_OK) {
        pkt.op = VK_RT_CTRL_DESTROY_AS;
        (void)bs_vk_client_send_pkt(cli, VK_KIND_RT_CTRL, &pkt, (uint32_t)sizeof(pkt));
        return VK_ERROR_DEVICE_LOST;
    }

    *pAccelerationStructure = bs_vk_fe_as_pack(slot, gen);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyAccelerationStructureKHR(
    VkDevice device, VkAccelerationStructureKHR accelerationStructure,
    const VkAllocationCallbacks *pAllocator) {
    (void)pAllocator;
    uint32_t slot = 0u, gen = 0u;
    bs_vk_fe_as_unpack(accelerationStructure, &slot, &gen);
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || slot == 0u || slot >= BS_CORE_RT_MAX_ACCEL_STRUCTS) return;
    vk_rt_ctrl_pkt_t pkt;
    (void)bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.op   = VK_RT_CTRL_DESTROY_AS;
    pkt.slot = slot;
    pkt.gen  = gen;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_RT_CTRL, &pkt, (uint32_t)sizeof(pkt));
    vk_rt_inst_state_t *rst = vk_rt_inst(device);
    if (rst) {
        bs_vk_mutex_lock(&rst->addr_lock);
        if (rst->as_gpu_addr[slot].gen == gen) {
            rst->as_gpu_addr[slot].addr = 0ull;
            rst->as_gpu_addr[slot].gen  = 0u;
        }
        bs_vk_mutex_unlock(&rst->addr_lock);
    }
}

VKAPI_ATTR VkDeviceAddress VKAPI_CALL vkGetAccelerationStructureDeviceAddressKHR(
    VkDevice device, const VkAccelerationStructureDeviceAddressInfoKHR *pInfo) {
    if (!pInfo || pInfo->accelerationStructure == VK_NULL_HANDLE) return 0ull;
    uint32_t slot = 0u, gen = 0u;
    bs_vk_fe_as_unpack(pInfo->accelerationStructure, &slot, &gen);
    if (slot == 0u || slot >= BS_CORE_RT_MAX_ACCEL_STRUCTS) return 0ull;
    vk_rt_inst_state_t *rst = vk_rt_inst(device);
    if (rst) {
        bs_vk_mutex_lock(&rst->addr_lock);
        uint64_t cached = (rst->as_gpu_addr[slot].gen == gen) ? rst->as_gpu_addr[slot].addr : 0ull;
        bs_vk_mutex_unlock(&rst->addr_lock);
        if (cached != 0ull) return cached;
    }
    vk_ans_sync_pkt_t ans;
    if (bs_vk_fe_ask_query(device, VK_ASK_RT_AS_ADDR, slot, gen, 0ull, NULL, &ans, (uint32_t)sizeof(ans)) &&
        ans.committed_fn != 0ull) {
        if (rst) {
            bs_vk_mutex_lock(&rst->addr_lock);
            if (rst->as_gpu_addr[slot].gen == gen) rst->as_gpu_addr[slot].addr = ans.committed_fn;
            bs_vk_mutex_unlock(&rst->addr_lock);
        }
        return ans.committed_fn;
    }
    return VK_RT_AS_ADDR_BASE + (uint64_t)slot;
}

VKAPI_ATTR void VKAPI_CALL vkCmdBuildAccelerationStructuresKHR(
    VkCommandBuffer commandBuffer, uint32_t infoCount,
    const VkAccelerationStructureBuildGeometryInfoKHR *pInfos,
    const VkAccelerationStructureBuildRangeInfoKHR *const *ppBuildRangeInfos) {
    if (!commandBuffer || !pInfos || infoCount == 0u) return;
    for (uint32_t i = 0u; i < infoCount; i++) {
        vk_cmd_rt_op_t *c = (vk_cmd_rt_op_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_RT_OP, (uint32_t)sizeof(*c));
        if (!c) return;
        c->op     = (pInfos[i].mode == VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR)
                        ? VK_RT_OP_REFIT : VK_RT_OP_BUILD;
        bs_vk_fe_as_unpack(pInfos[i].srcAccelerationStructure, &c->src_as_slot, &c->src_as_gen);
        bs_vk_fe_as_unpack(pInfos[i].dstAccelerationStructure, &c->dst_as_slot, &c->dst_as_gen);
        uint32_t sslot = 0u, soff = 0u;
        vk_rt_decode_bda(pInfos[i].scratchData.deviceAddress, &sslot, &soff);
        c->scratch_buf_slot = sslot;
        c->scratch_buf_gen  = sslot ? 1u : 0u;
        c->scratch_offset   = soff;
        vk_rt_fill_build_desc(&pInfos[i], NULL, ppBuildRangeInfos ? ppBuildRangeInfos[i] : NULL, &c->build_desc);
        if (!c->build_desc.is_tlas && c->build_desc.geom_count > BS_CORE_RT_MAX_GEOMS) {
            uint32_t gbytes = (uint32_t)((uint64_t)c->build_desc.geom_count * sizeof(bs_core_rt_tri_geom_t));
            uint32_t alloc_sz = (gbytes + 15u) & ~15u;
            void *guma = bs_vk_fe_staging_alloc(bs_vk_fe_cmdbuf_dev(commandBuffer), alloc_sz, 16u, 4ull, 0u, &c->extra_geoms_ref);
            if (guma) {
                (void)bs_mem_zero(NULL, guma, alloc_sz);
                vk_rt_fill_blas_geoms_arr(&pInfos[i], NULL, ppBuildRangeInfos ? ppBuildRangeInfos[i] : NULL,
                                          (bs_core_rt_tri_geom_t *)guma, c->build_desc.geom_count);
            } else {
                bs_vk_fe_nibbler_emit_dev(bs_vk_fe_cmdbuf_dev(commandBuffer), VK_FE_NIB_VK_ERROR,
                                          VK_FE_OP_STAGING_ALLOC, alloc_sz, c->build_desc.geom_count,
                                          (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
                c->build_desc.geom_count = 0u;
            }
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyAccelerationStructureKHR(
    VkCommandBuffer commandBuffer, const VkCopyAccelerationStructureInfoKHR *pInfo) {
    if (!commandBuffer || !pInfo) return;
    vk_cmd_rt_op_t *c = (vk_cmd_rt_op_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_RT_OP, (uint32_t)sizeof(*c));
    if (!c) return;
    c->op          = (pInfo->mode == VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR)
                         ? VK_RT_OP_COMPACT : VK_RT_OP_COPY;
    bs_vk_fe_as_unpack(pInfo->src, &c->src_as_slot, &c->src_as_gen);
    bs_vk_fe_as_unpack(pInfo->dst, &c->dst_as_slot, &c->dst_as_gen);
}

VKAPI_ATTR void VKAPI_CALL vkCmdWriteAccelerationStructuresPropertiesKHR(
    VkCommandBuffer commandBuffer, uint32_t accelerationStructureCount,
    const VkAccelerationStructureKHR *pAccelerationStructures,
    VkQueryType queryType, VkQueryPool queryPool, uint32_t firstQuery) {
    uint32_t qp_id = bs_vk_fe_query_pool_id(queryPool);
    if (!commandBuffer || !pAccelerationStructures || qp_id == 0u) return;
    for (uint32_t i = 0u; i < accelerationStructureCount; i++) {
        uint32_t as_slot = 0u, as_gen = 0u;
        bs_vk_fe_as_unpack(pAccelerationStructures[i], &as_slot, &as_gen);
        if (as_slot == 0u) continue;
        vk_cmd_rt_op_t *c = (vk_cmd_rt_op_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_RT_OP, (uint32_t)sizeof(*c));
        if (!c) return;
        c->op             = VK_RT_OP_WRITE_COMPACTED_QUERY;
        c->src_as_slot    = as_slot;
        c->src_as_gen     = as_gen;
        c->dst_as_slot    = qp_id;
        c->dst_as_gen     = (uint32_t)queryType;
        c->scratch_offset = firstQuery + i;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBuildAccelerationStructuresIndirectKHR(
    VkCommandBuffer commandBuffer, uint32_t infoCount,
    const VkAccelerationStructureBuildGeometryInfoKHR *pInfos,
    const VkDeviceAddress *pIndirectDeviceAddresses,
    const uint32_t *pIndirectStrides,
    const uint32_t *const *ppMaxPrimitiveCounts) {
    (void)pInfos; (void)pIndirectDeviceAddresses; (void)pIndirectStrides; (void)ppMaxPrimitiveCounts;
    bs_vk_fe_nibbler_emit_dev(bs_vk_fe_cmdbuf_dev(commandBuffer), VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_CMD_BUILD_AS_INDIRECT, infoCount, 0u, infoCount);
}

VKAPI_ATTR VkResult VKAPI_CALL vkBuildAccelerationStructuresKHR(
    VkDevice device, VkDeferredOperationKHR deferredOperation, uint32_t infoCount,
    const VkAccelerationStructureBuildGeometryInfoKHR *pInfos,
    const VkAccelerationStructureBuildRangeInfoKHR *const *ppBuildRangeInfos) {
    (void)deferredOperation; (void)pInfos; (void)ppBuildRangeInfos;
    bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_BUILD_AS_HOST, infoCount, 0u, infoCount);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCopyAccelerationStructureKHR(
    VkDevice device, VkDeferredOperationKHR deferredOperation,
    const VkCopyAccelerationStructureInfoKHR *pInfo) {
    (void)deferredOperation;
    bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_COPY_AS_HOST, 0u, 0u, pInfo ? (uint32_t)pInfo->mode : 0u);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCopyAccelerationStructureToMemoryKHR(
    VkDevice device, VkDeferredOperationKHR deferredOperation,
    const VkCopyAccelerationStructureToMemoryInfoKHR *pInfo) {
    (void)deferredOperation;
    bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_COPY_AS_TO_MEM_HOST, 0u, 0u, pInfo ? (uint32_t)pInfo->mode : 0u);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCopyMemoryToAccelerationStructureKHR(
    VkDevice device, VkDeferredOperationKHR deferredOperation,
    const VkCopyMemoryToAccelerationStructureInfoKHR *pInfo) {
    (void)deferredOperation;
    bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_COPY_MEM_TO_AS_HOST, 0u, 0u, pInfo ? (uint32_t)pInfo->mode : 0u);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkWriteAccelerationStructuresPropertiesKHR(
    VkDevice device, uint32_t accelerationStructureCount,
    const VkAccelerationStructureKHR *pAccelerationStructures,
    VkQueryType queryType, size_t dataSize, void *pData, size_t stride) {
    (void)device; (void)pAccelerationStructures; (void)queryType;
    if (pData && dataSize > 0u) {
        (void)bs_mem_zero(NULL, pData, dataSize);
        for (uint32_t i = 0u; i < accelerationStructureCount; i++) {
            size_t off = (size_t)i * (stride ? stride : sizeof(uint64_t));
            if (off + sizeof(uint64_t) <= dataSize) {
                uint64_t sz = 4096ull;
                (void)bs_mem_copy(NULL, (uint8_t *)pData + off, dataSize - off, &sz, sizeof(sz));
            }
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyAccelerationStructureToMemoryKHR(
    VkCommandBuffer commandBuffer, const VkCopyAccelerationStructureToMemoryInfoKHR *pInfo) {
    if (!commandBuffer || !pInfo || pInfo->mode != VK_COPY_ACCELERATION_STRUCTURE_MODE_SERIALIZE_KHR) return;
    uint32_t as_slot = 0u, as_gen = 0u, dslot = 0u, doff = 0u;
    bs_vk_fe_as_unpack(pInfo->src, &as_slot, &as_gen);
    vk_rt_decode_bda(pInfo->dst.deviceAddress, &dslot, &doff);
    if (as_slot == 0u || dslot == 0u) return;
    vk_cmd_rt_op_t *c = (vk_cmd_rt_op_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_RT_OP, (uint32_t)sizeof(*c));
    if (!c) return;
    c->op               = VK_RT_OP_SERIALIZE;
    c->src_as_slot      = as_slot;
    c->src_as_gen       = as_gen;
    c->scratch_buf_slot = dslot;
    c->scratch_buf_gen  = 1u;
    c->scratch_offset   = (uint64_t)doff;
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyMemoryToAccelerationStructureKHR(
    VkCommandBuffer commandBuffer, const VkCopyMemoryToAccelerationStructureInfoKHR *pInfo) {
    if (!commandBuffer || !pInfo || pInfo->mode != VK_COPY_ACCELERATION_STRUCTURE_MODE_DESERIALIZE_KHR) return;
    uint32_t as_slot = 0u, as_gen = 0u, sslot = 0u, soff = 0u;
    bs_vk_fe_as_unpack(pInfo->dst, &as_slot, &as_gen);
    vk_rt_decode_bda(pInfo->src.deviceAddress, &sslot, &soff);
    if (as_slot == 0u || sslot == 0u) return;
    vk_cmd_rt_op_t *c = (vk_cmd_rt_op_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_RT_OP, (uint32_t)sizeof(*c));
    if (!c) return;
    c->op               = VK_RT_OP_DESERIALIZE;
    c->dst_as_slot      = as_slot;
    c->dst_as_gen       = as_gen;
    c->scratch_buf_slot = sslot;
    c->scratch_buf_gen  = 1u;
    c->scratch_offset   = (uint64_t)soff;
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceAccelerationStructureCompatibilityKHR(
    VkDevice device, const VkAccelerationStructureVersionInfoKHR *pVersionInfo,
    VkAccelerationStructureCompatibilityKHR *pCompatibility) {
    (void)device;
    if (!pCompatibility) return;
    *pCompatibility = VK_ACCELERATION_STRUCTURE_COMPATIBILITY_INCOMPATIBLE_KHR;
    if (!pVersionInfo || !pVersionInfo->pVersionData) return;
    static const uint8_t kDrvUuid[16] = VK_BS_DRIVER_UUID_INIT;
    static const uint8_t kSerUuid[16] = VK_BS_RT_SERIAL_UUID_INIT;
    if (bs_mem_cmp(pVersionInfo->pVersionData, kDrvUuid, 16u) == 0 &&
        bs_mem_cmp(pVersionInfo->pVersionData + 16u, kSerUuid, 16u) == 0) {
        *pCompatibility = VK_ACCELERATION_STRUCTURE_COMPATIBILITY_COMPATIBLE_KHR;
    }
}

/* ============================================================================
 * Wave 4B-5: VK_KHR_ray_tracing_pipeline (all 7 commands — 100% GPU SBT + VFT)
 * ============================================================================ */
static uint32_t vk_rt_map_shader_stage(VkShaderStageFlagBits stage) {
    static const struct { VkShaderStageFlagBits bit; uint32_t smelter_stage; } kMap[6] = {
        { VK_SHADER_STAGE_RAYGEN_BIT_KHR,       8u  },
        { VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR,  9u  },
        { VK_SHADER_STAGE_MISS_BIT_KHR,         10u },
        { VK_SHADER_STAGE_ANY_HIT_BIT_KHR,      11u },
        { VK_SHADER_STAGE_INTERSECTION_BIT_KHR, 12u },
        { VK_SHADER_STAGE_CALLABLE_BIT_KHR,     13u },
    };
    for (uint32_t i = 0u; i < 6u; i++) {
        if ((stage & kMap[i].bit) != 0u) return kMap[i].smelter_stage;
    }
    return 0u;
}

static uint32_t vk_rt_pack_pipe_flags(const VkRayTracingPipelineCreateInfoKHR *ci) {
    uint64_t f64 = (uint64_t)bs_vk_fe_resolve_pipe_flags2(ci->pNext, ci->flags);
    uint32_t out = 0u;
    if (f64 & VK_PIPELINE_CREATE_RAY_TRACING_SKIP_TRIANGLES_BIT_KHR) out |= VK_RT_PIPE_FLAG_SKIP_TRIS;
    if (f64 & VK_PIPELINE_CREATE_RAY_TRACING_SKIP_AABBS_BIT_KHR)     out |= VK_RT_PIPE_FLAG_SKIP_AABBS;
    if (f64 & VK_PIPELINE_CREATE_LIBRARY_BIT_KHR)                    out |= VK_RT_PIPE_FLAG_IS_LIBRARY;
    if (ci->pDynamicState && ci->pDynamicState->pDynamicStates) {
        for (uint32_t i = 0u; i < ci->pDynamicState->dynamicStateCount; i++) {
            if (ci->pDynamicState->pDynamicStates[i] == VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR) {
                out |= VK_RT_PIPE_FLAG_DYN_STACK;
                break;
            }
        }
    }
    return out;
}

static void vk_rt_fill_pipe_feedback(const VkRayTracingPipelineCreateInfoKHR *ci, uint64_t t0_ns) {
    const VkPipelineCreationFeedbackCreateInfo *fb =
        (const VkPipelineCreationFeedbackCreateInfo *)bs_vk_fe_find_pnext_const(
            ci->pNext, VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO);
    if (!fb) return;
    uint64_t t1_ns = bs_vk_os_time_ns();
    uint64_t ns    = (t1_ns > t0_ns) ? (t1_ns - t0_ns) : 1ull;
    if (fb->pPipelineCreationFeedback) {
        fb->pPipelineCreationFeedback->flags    = VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT;
        fb->pPipelineCreationFeedback->duration = ns;
    }
    for (uint32_t k = 0u; fb->pPipelineStageCreationFeedbacks && k < fb->pipelineStageCreationFeedbackCount; k++) {
        fb->pPipelineStageCreationFeedbacks[k].flags    = VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT;
        fb->pPipelineStageCreationFeedbacks[k].duration = ns;
    }
}

static int vk_rt_pack_pipe_payload(VkDevice device, const VkRayTracingPipelineCreateInfoKHR *ci,
                                   uint8_t *uma, uint32_t sc, uint32_t gc, uint32_t lc,
                                   VkShaderModule *tmp_mods) {
    vk_wire_rt_stage_t *ws = (vk_wire_rt_stage_t *)uma;
    vk_wire_rt_group_t *wg = (vk_wire_rt_group_t *)(ws + sc);
    uint32_t           *wl = (uint32_t *)(wg + gc);
    int ok = 1;
    for (uint32_t i = 0u; i < sc; i++) {
        uint32_t ds = vk_rt_map_shader_stage(ci->pStages[i].stage);
        VkShaderModule tmp = VK_NULL_HANDLE;
        bs_vk_fe_pipe_pack_stage_common(device, &ci->pStages[i], ci->pNext,
                                        &ws[i].mod_id, &tmp, &ws[i].spec_count, ws[i].specs,
                                        &ws[i].robust_flags, ws[i].entry);
        if (tmp_mods) tmp_mods[i] = tmp;
        ws[i].stage = ds;
        if (ds == 0u || ws[i].mod_id == 0u) ok = 0;
    }
    for (uint32_t i = 0u; i < gc; i++) {
        const VkRayTracingShaderGroupCreateInfoKHR *g = &ci->pGroups[i];
        wg[i].type = (g->type == VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR) ? VK_RT_GROUP_PROCEDURAL_HIT
                   : ((g->type == VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR) ? VK_RT_GROUP_TRIANGLES_HIT
                                                                                            : VK_RT_GROUP_GENERAL);
        wg[i].general_idx = g->generalShader;
        wg[i].chit_idx    = g->closestHitShader;
        wg[i].ahit_idx    = g->anyHitShader;
        wg[i].isect_idx   = g->intersectionShader;
    }
    for (uint32_t i = 0u; i < lc; i++) {
        uint32_t lid = 0u, is_c = 0u;
        if (!bs_vk_fe_pipe_resolve(ci->pLibraryInfo->pLibraries[i], &lid, &is_c) || is_c != 2u || lid == 0u) {
            ok = 0;
        }
        wl[i] = lid;
    }
    return ok;
}

static VkResult vk_rt_create_one_pipe(VkDevice device, bs_vk_client_t *cli,
                                      const VkRayTracingPipelineCreateInfoKHR *ci,
                                      VkPipeline *out_pipe) {
    *out_pipe = VK_NULL_HANDLE;
    uint64_t t0_ns = bs_vk_os_time_ns();
    uint32_t flags = vk_rt_pack_pipe_flags(ci);
    uint32_t sc = ci->stageCount, gc = ci->groupCount;
    uint32_t lc = ci->pLibraryInfo ? ci->pLibraryInfo->libraryCount : 0u;
    int is_lib = (flags & VK_RT_PIPE_FLAG_IS_LIBRARY) ? 1 : 0;
    if (sc > VK_RT_MAX_STAGES_PER_PIPE || gc > VK_RT_MAX_GROUPS_PER_PIPE ||
        lc > VK_RT_MAX_STAGES_PER_PIPE || (lc > 0u && !ci->pLibraryInfo->pLibraries) ||
        (sc > 0u && !ci->pStages) || (gc > 0u && !ci->pGroups) ||
        (!is_lib && lc == 0u && (sc == 0u || gc == 0u))) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    uint64_t pl_bytes64 = (uint64_t)sc * sizeof(vk_wire_rt_stage_t) +
                          (uint64_t)gc * sizeof(vk_wire_rt_group_t) +
                          (uint64_t)lc * sizeof(uint32_t);
    if (pl_bytes64 > (uint64_t)(UINT32_MAX - 16u)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t vrt_id = 0u;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult ar = bs_vk_fe_pipe_alloc_rt(device, &vrt_id, &pipe);
    if (ar != VK_SUCCESS) return ar;

    uint32_t pl_bytes = (uint32_t)pl_bytes64;
    uint32_t alloc_sz = pl_bytes ? ((pl_bytes + 15u) & ~15u) : 16u;
    bs_vk_bulk_ref_t ref;
    uint64_t pin = 0ull;
    uint8_t *uma = (uint8_t *)bs_vk_fe_alloc_staging_pinned_retry(device, alloc_sz, 16u, 0ull, &ref, &pin);
    if (!uma) {
        bs_vk_fe_pipe_free_rt_handle(device, pipe);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkShaderModule *tmp_mods = NULL;
    if (sc > 0u) {
        tmp_mods = (VkShaderModule *)bs_mem_host_calloc(NULL, sc, sizeof(VkShaderModule));
        if (!tmp_mods) {
            bs_vk_client_unpin_staging(cli, pin);
            bs_vk_fe_pipe_free_rt_handle(device, pipe);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    (void)bs_mem_zero(NULL, uma, alloc_sz);
    int stage_ok = vk_rt_pack_pipe_payload(device, ci, uma, sc, gc, lc, tmp_mods);
    int send_rc  = BS_VK_CLI_ERR_FAILED;
    if (stage_ok) {
        vk_create_rt_pipe_pkt_t pkt;
        (void)bs_mem_zero(NULL, &pkt, sizeof(pkt));
        pkt.vrt_id        = vrt_id;
        pkt.pl_id         = bs_vk_fe_pipe_layout_id(ci->layout);
        pkt.flags         = flags;
        pkt.max_recursion = ci->maxPipelineRayRecursionDepth;
        pkt.stage_count   = sc;
        pkt.group_count   = gc;
        pkt.payload_bytes = pl_bytes;
        pkt.lib_count     = lc;
        pkt.payload_ref   = ref;
        send_rc = bs_vk_client_send_pkt(cli, VK_KIND_CREATE_RT_PIPE, &pkt, (uint32_t)sizeof(pkt));
    }
    bs_vk_client_unpin_staging(cli, pin);
    if (tmp_mods) {
        for (uint32_t i = 0u; i < sc; i++) {
            if (tmp_mods[i] != VK_NULL_HANDLE) vkDestroyShaderModule(device, tmp_mods[i], NULL);
        }
        bs_mem_host_free(NULL, tmp_mods);
    }
    if (send_rc != BS_VK_CLI_OK) {
        bs_vk_fe_pipe_free_rt_handle(device, pipe);
        return stage_ok ? VK_ERROR_INITIALIZATION_FAILED : VK_ERROR_INVALID_SHADER_NV;
    }
    vk_rt_fill_pipe_feedback(ci, t0_ns);
    *out_pipe = pipe;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRayTracingPipelinesKHR(
    VkDevice device, VkDeferredOperationKHR deferredOperation, VkPipelineCache pipelineCache,
    uint32_t createInfoCount, const VkRayTracingPipelineCreateInfoKHR *pCreateInfos,
    const VkAllocationCallbacks *pAllocator, VkPipeline *pPipelines) {
    (void)deferredOperation; (void)pipelineCache; (void)pAllocator;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !pCreateInfos || !pPipelines || createInfoCount == 0u) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult ret = VK_SUCCESS;
    for (uint32_t i = 0u; i < createInfoCount; i++) pPipelines[i] = VK_NULL_HANDLE;
    for (uint32_t i = 0u; i < createInfoCount; i++) {
        VkResult r = vk_rt_create_one_pipe(device, cli, &pCreateInfos[i], &pPipelines[i]);
        if (r != VK_SUCCESS) {
            ret = r;
            VkPipelineCreateFlags2 pflags = bs_vk_fe_resolve_pipe_flags2(pCreateInfos[i].pNext, pCreateInfos[i].flags);
            if ((pflags & (uint64_t)VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT) != 0ull) break;
        }
    }
    return ret;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetRayTracingShaderGroupHandlesKHR(
    VkDevice device, VkPipeline pipeline, uint32_t firstGroup, uint32_t groupCount,
    size_t dataSize, void *pData) {
    uint32_t vrt_id = 0u, is_comp = 0u;
    if (!bs_vk_fe_dev_cli(device) || !bs_vk_fe_pipe_resolve(pipeline, &vrt_id, &is_comp) || is_comp != 2u) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (groupCount == 0u) return VK_SUCCESS;
    size_t need = (size_t)groupCount * VK_RT_SBT_HANDLE_SIZE;
    if (!pData || need > dataSize || need > (size_t)(16u * 1024u * 1024u)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    bs_vk_bulk_ref_t ref;
    void *uma = bs_vk_fe_staging_alloc(device, ((uint32_t)need + 15u) & ~15u, 16u, 1ull, 0u, &ref);
    if (!uma) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vk_ans_cache_pkt_t ans;
    if (!bs_vk_fe_ask_query(device, VK_ASK_RT_GROUP_HANDLES, vrt_id, firstGroup,
                            (uint64_t)groupCount, &ref, &ans, (uint32_t)sizeof(ans)) ||
        ans.status != 0u || ans.byte_size < (uint32_t)need) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    (void)bs_mem_copy(NULL, pData, dataSize, uma, need);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetRayTracingCaptureReplayShaderGroupHandlesKHR(
    VkDevice device, VkPipeline pipeline, uint32_t firstGroup, uint32_t groupCount,
    size_t dataSize, void *pData) {
    return vkGetRayTracingShaderGroupHandlesKHR(device, pipeline, firstGroup, groupCount, dataSize, pData);
}

static void vk_rt_copy_sbt_reg(vk_wire_sbt_region_t *dst, const VkStridedDeviceAddressRegionKHR *src) {
    if (!dst) return;
    if (src) {
        dst->device_addr = (uint64_t)src->deviceAddress;
        dst->stride      = (uint64_t)src->stride;
        dst->size        = (uint64_t)src->size;
    } else {
        (void)bs_mem_zero(NULL, dst, sizeof(*dst));
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdTraceRaysKHR(
    VkCommandBuffer commandBuffer,
    const VkStridedDeviceAddressRegionKHR *pRaygenShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR *pMissShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR *pHitShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR *pCallableShaderBindingTable,
    uint32_t width, uint32_t height, uint32_t depth) {
    if (!commandBuffer || width == 0u || height == 0u || depth == 0u) return;
    vk_cmd_trace_rays_t *c =
        (vk_cmd_trace_rays_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_TRACE_RAYS, (uint32_t)sizeof(*c));
    if (!c) return;
    c->width = width; c->height = height; c->depth = depth;
    vk_rt_copy_sbt_reg(&c->rgen, pRaygenShaderBindingTable);
    vk_rt_copy_sbt_reg(&c->miss, pMissShaderBindingTable);
    vk_rt_copy_sbt_reg(&c->hit,  pHitShaderBindingTable);
    vk_rt_copy_sbt_reg(&c->call, pCallableShaderBindingTable);
}

VKAPI_ATTR void VKAPI_CALL vkCmdTraceRaysIndirectKHR(
    VkCommandBuffer commandBuffer,
    const VkStridedDeviceAddressRegionKHR *pRaygenShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR *pMissShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR *pHitShaderBindingTable,
    const VkStridedDeviceAddressRegionKHR *pCallableShaderBindingTable,
    VkDeviceAddress indirectDeviceAddress) {
    if (!commandBuffer || indirectDeviceAddress == 0ull) return;
    vk_cmd_trace_rays_ind_t *c =
        (vk_cmd_trace_rays_ind_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_TRACE_RAYS_INDIRECT, (uint32_t)sizeof(*c));
    if (!c) return;
    vk_rt_copy_sbt_reg(&c->rgen, pRaygenShaderBindingTable);
    vk_rt_copy_sbt_reg(&c->miss, pMissShaderBindingTable);
    vk_rt_copy_sbt_reg(&c->hit,  pHitShaderBindingTable);
    vk_rt_copy_sbt_reg(&c->call, pCallableShaderBindingTable);
    c->indirect_addr = (uint64_t)indirectDeviceAddress;
}

VKAPI_ATTR void VKAPI_CALL vkCmdTraceRaysIndirect2KHR(
    VkCommandBuffer commandBuffer, VkDeviceAddress indirectDeviceAddress) {
    if (!commandBuffer || indirectDeviceAddress == 0ull) return;
    vk_cmd_trace_rays_ind_t *c =
        (vk_cmd_trace_rays_ind_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_TRACE_RAYS_INDIRECT, (uint32_t)sizeof(*c));
    if (!c) return;
    c->flags         = VK_TRACE_RAYS_IND_FLAG_INDIRECT2;
    c->indirect_addr = (uint64_t)indirectDeviceAddress;
}

VKAPI_ATTR VkDeviceSize VKAPI_CALL vkGetRayTracingShaderGroupStackSizeKHR(
    VkDevice device, VkPipeline pipeline, uint32_t group, VkShaderGroupShaderKHR groupShader) {
    vk_rt_sbt_handle_t h;
    (void)bs_mem_zero(NULL, &h, sizeof(h));
    if (vkGetRayTracingShaderGroupHandlesKHR(device, pipeline, group, 1u, sizeof(h), &h) != VK_SUCCESS ||
        h.magic != VK_RT_SBT_HANDLE_MAGIC) {
        return 0ull;
    }
    uint32_t idx = VK_RT_SBT_UNUSED;
    if (groupShader == VK_SHADER_GROUP_SHADER_GENERAL_KHR)           idx = h.general_vft_idx;
    else if (groupShader == VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR)  idx = h.chit_vft_idx;
    else if (groupShader == VK_SHADER_GROUP_SHADER_ANY_HIT_KHR)      idx = h.ahit_vft_idx;
    else if (groupShader == VK_SHADER_GROUP_SHADER_INTERSECTION_KHR) idx = h.isect_vft_idx;
    return (idx != VK_RT_SBT_UNUSED) ? 256ull : 0ull;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetRayTracingPipelineStackSizeKHR(
    VkCommandBuffer commandBuffer, uint32_t pipelineStackSize) {
    vk_cmd_set_dyn_state_t d;
    (void)bs_mem_zero(NULL, &d, sizeof(d));
    d.mask          = VK_DYN_RT_STACK_SIZE_BIT;
    d.rt_stack_size = pipelineStackSize;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

/* VK_KHR_deferred_host_operations (synchronous completion handles) */
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDeferredOperationKHR(
    VkDevice device, const VkAllocationCallbacks *pAllocator,
    VkDeferredOperationKHR *pDeferredOperation) {
    (void)pAllocator;
    if (!pDeferredOperation || !bs_vk_fe_dev_cli(device)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vk_rt_inst_state_t *rst = vk_rt_inst(device);
    int32_t id = rst ? bs_vk_os_atomic_inc_i32(&rst->deferred_op_seq) : 0;
    *pDeferredOperation = (VkDeferredOperationKHR)(uintptr_t)(uint32_t)id;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDeferredOperationKHR(
    VkDevice device, VkDeferredOperationKHR operation,
    const VkAllocationCallbacks *pAllocator) {
    (void)device; (void)operation; (void)pAllocator;
}

VKAPI_ATTR uint32_t VKAPI_CALL vkGetDeferredOperationMaxConcurrencyKHR(
    VkDevice device, VkDeferredOperationKHR operation) {
    (void)device; (void)operation;
    return 1u;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetDeferredOperationResultKHR(
    VkDevice device, VkDeferredOperationKHR operation) {
    (void)device; (void)operation;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkDeferredOperationJoinKHR(
    VkDevice device, VkDeferredOperationKHR operation) {
    (void)device; (void)operation;
    return VK_SUCCESS;
}

/* VK_EXT_sample_locations physical device multisample properties */
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMultisamplePropertiesEXT(
    VkPhysicalDevice physicalDevice, VkSampleCountFlagBits samples,
    VkMultisamplePropertiesEXT *pMultisampleProperties) {
    if (!pMultisampleProperties) return;
    uint32_t sc = bs_vk_fe_phys_sample_counts(physicalDevice) & ~(uint32_t)VK_SAMPLE_COUNT_1_BIT;
    uint32_t ok = (((uint32_t)samples & sc) != 0u) ? 1u : 0u;
    pMultisampleProperties->maxSampleLocationGridSize.width  = ok;
    pMultisampleProperties->maxSampleLocationGridSize.height = ok;
}

/* Opt-in VK_NVX_binary_import & VK_NVX_image_view_handle shims (MTLF_FAKE_NV=1) */
VKAPI_ATTR VkResult VKAPI_CALL vkCreateCuModuleNVX(
    VkDevice device, const VkCuModuleCreateInfoNVX *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkCuModuleNVX *pModule) {
    (void)device; (void)pCreateInfo; (void)pAllocator;
    if (pModule) *pModule = (VkCuModuleNVX)(uintptr_t)1u;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateCuFunctionNVX(
    VkDevice device, const VkCuFunctionCreateInfoNVX *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkCuFunctionNVX *pFunction) {
    (void)device; (void)pCreateInfo; (void)pAllocator;
    if (pFunction) *pFunction = (VkCuFunctionNVX)(uintptr_t)1u;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyCuModuleNVX(
    VkDevice device, VkCuModuleNVX module, const VkAllocationCallbacks *pAllocator) {
    (void)pAllocator;
    bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_DESTROY_CU_MODULE, (uint32_t)(uintptr_t)module, 0u, 0u);
}

VKAPI_ATTR void VKAPI_CALL vkDestroyCuFunctionNVX(
    VkDevice device, VkCuFunctionNVX function, const VkAllocationCallbacks *pAllocator) {
    (void)pAllocator;
    bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_DESTROY_CU_FUNC, (uint32_t)(uintptr_t)function, 0u, 0u);
}

VKAPI_ATTR void VKAPI_CALL vkCmdCuLaunchKernelNVX(
    VkCommandBuffer commandBuffer, const VkCuLaunchInfoNVX *pLaunchInfo) {
    bs_vk_fe_nibbler_emit_dev(bs_vk_fe_cmdbuf_dev(commandBuffer), VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_CMD_CU_LAUNCH, pLaunchInfo ? pLaunchInfo->gridDimX : 0u, 0u, 0u);
}

VKAPI_ATTR uint32_t VKAPI_CALL vkGetImageViewHandleNVX(
    VkDevice device, const VkImageViewHandleInfoNVX *pInfo) {
    (void)device;
    return pInfo ? (uint32_t)(uintptr_t)pInfo->imageView : 0u;
}

VKAPI_ATTR uint64_t VKAPI_CALL vkGetImageViewHandle64NVX(
    VkDevice device, const VkImageViewHandleInfoNVX *pInfo) {
    (void)device;
    return pInfo ? (uint64_t)(uintptr_t)pInfo->imageView : 0ull;
}

VKAPI_ATTR uint64_t VKAPI_CALL vkGetDeviceCombinedImageSamplerIndexNVX(
    VkDevice device, uint64_t imageViewIndex, uint64_t samplerIndex) {
    (void)device;
    return (imageViewIndex & 0xFFFFFFFFull) | ((samplerIndex & 0xFFFFFFFFull) << 32);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetImageViewAddressNVX(
    VkDevice device, VkImageView imageView, VkImageViewAddressPropertiesNVX *pProperties) {
    (void)device;
    if (pProperties) {
        pProperties->deviceAddress = 0x500000000000ull + (uint64_t)(uintptr_t)imageView;
        pProperties->size          = 4096ull;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetSampleLocationsEXT(
    VkCommandBuffer commandBuffer, const VkSampleLocationsInfoEXT *pSampleLocationsInfo) {
    if (!commandBuffer || !pSampleLocationsInfo) return;
    vk_cmd_set_pass_ext_t *c =
        (vk_cmd_set_pass_ext_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_SET_PASS_EXT, (uint32_t)sizeof(*c));
    if (!c) return;
    uint32_t cnt = pSampleLocationsInfo->sampleLocationsCount;
    if (cnt > 8u) cnt = 8u;
    c->reserved         = VK_PASS_EXT_FLAG_SAMPLE_LOCS_ONLY;
    c->sample_pos_count = cnt;
    for (uint32_t i = 0u; i < cnt && pSampleLocationsInfo->pSampleLocations; i++) {
        c->sample_positions[i].x = pSampleLocationsInfo->pSampleLocations[i].x;
        c->sample_positions[i].y = pSampleLocationsInfo->pSampleLocations[i].y;
    }
}

/* Internal PE interop helpers for Blacksmith vendor upscaler shims (XeSS, FSR, DLSS) */
int bs_vk_pe_resolve_image(uint64_t vk_image_or_view, uint32_t *out_slot, uint32_t *out_gen) {
    uint32_t vid = (uint32_t)vk_image_or_view;
    if (vid == 0u) {
        if (out_slot) *out_slot = 0u;
        if (out_gen)  *out_gen  = 0u;
        return -1;
    }
    if (out_slot) *out_slot = vid;
    if (out_gen)  *out_gen  = 1u;
    return 0;
}

int bs_vk_pe_record_fx_encode(void *vk_cmdbuf, const bs_core_fx_encode_t *params) {
    if (!vk_cmdbuf || !params) return -1;
    vk_cmd_fx_encode_t *c =
        (vk_cmd_fx_encode_t *)bs_vk_fe_cmd_alloc_pkt((VkCommandBuffer)vk_cmdbuf, VK_CMD_FX_ENCODE, (uint32_t)sizeof(*c));
    if (!c) return -1;
    (void)bs_mem_copy(NULL, &c->params, sizeof(c->params), params, sizeof(*params));
    return 0;
}

int bs_vk_pe_get_device_caps(void *vk_dev, uint32_t *out_feat_v14) {
    if (!out_feat_v14) return -1;
    VkDevice dev = (VkDevice)vk_dev;
    if (!bs_vk_fe_dev_cli(dev)) { *out_feat_v14 = 0u; return -1; }
    *out_feat_v14 = bs_vk_fe_dev_feat_v14(dev);
    return 0;
}

