/*
 * Blacksmith/core/src/bs_core_resource_rt.m
 * Core Lane 2 (core_resource): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Owns Metal 4 Hardware Ray Tracing acceleration structures (BLAS/TLAS):
 *   - Option A bs_as_id pool with striped locks & core_sync-keyed deferred retire
 *   - MTL4AccelerationStructureDescriptor builder, size query, GPU ID lookup,
 *     and MTLIndirectAccelerationStructureInstanceDescriptor writer.
 */
#include "bs_core_resource_internal.h"
#include "bs_bellows_mem_ops.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>

#define CORE_RT_SLOT_STRIPES 64u
#define CORE_RT_STD_PRIM_LIM 16777215ull

struct core_rt_vtx_fmt_ent {
    MTLAttributeFormat mtl_fmt;
    uint32_t           default_stride;
};

static constexpr struct core_rt_vtx_fmt_ent kRtVtxFmtTable[BS_CORE_RT_VTX_FMT_COUNT] = {
    { MTLAttributeFormatFloat3,           12u }, /* BS_CORE_RT_VTX_FMT_FLOAT3 */
    { MTLAttributeFormatFloat2,            8u }, /* BS_CORE_RT_VTX_FMT_FLOAT2 */
    { MTLAttributeFormatHalf3,             6u }, /* BS_CORE_RT_VTX_FMT_HALF3 */
    { MTLAttributeFormatHalf2,             4u }, /* BS_CORE_RT_VTX_FMT_HALF2 */
    { MTLAttributeFormatShort2Normalized,  4u }, /* BS_CORE_RT_VTX_FMT_SHORT2_NORM */
    { MTLAttributeFormatShort4Normalized,  8u }, /* BS_CORE_RT_VTX_FMT_SHORT4_NORM */
    { MTLAttributeFormatUShort2Normalized, 4u }, /* BS_CORE_RT_VTX_FMT_USHORT2_NORM */
    { MTLAttributeFormatUShort4Normalized, 8u }, /* BS_CORE_RT_VTX_FMT_USHORT4_NORM */
};

static_assert(sizeof(MTLIndirectAccelerationStructureInstanceDescriptor) == BS_CORE_RT_MTL_INSTANCE_STRIDE,
              "BS_CORE_RT_MTL_INSTANCE_STRIDE must equal sizeof(MTLIndirectAccelerationStructureInstanceDescriptor)");
static_assert(offsetof(MTLIndirectAccelerationStructureInstanceDescriptor, transformationMatrix) == 0u &&
              offsetof(MTLIndirectAccelerationStructureInstanceDescriptor, options) == 48u &&
              offsetof(MTLIndirectAccelerationStructureInstanceDescriptor, mask) == 52u &&
              offsetof(MTLIndirectAccelerationStructureInstanceDescriptor, intersectionFunctionTableOffset) == 56u &&
              offsetof(MTLIndirectAccelerationStructureInstanceDescriptor, userID) == 60u &&
              offsetof(MTLIndirectAccelerationStructureInstanceDescriptor, accelerationStructureID) == 64u,
              "MTLIndirectAccelerationStructureInstanceDescriptor offsets drifted from cs_rt_inst_xform ABI");

struct core_as_slot {
    id<MTLAccelerationStructure> obj;
    uint32_t                     gen;
    uint64_t                     gpu_id;
};

struct core_res_rt {
    bs_lock_t        slot_locks[CORE_RT_SLOT_STRIPES];
    core_slot_pool_t pool;
};

core_res_rt_t *core_res_rt_create(void) {
    core_res_rt_t *rt = (core_res_rt_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*rt));
    if (!rt) return NULL;
    for (uint32_t i = 0u; i < CORE_RT_SLOT_STRIPES; i++) {
        rt->slot_locks[i] = (bs_lock_t)BS_LOCK_INIT;
    }
    core_slot_pool_init(&rt->pool, (uint32_t)sizeof(struct core_as_slot), 6u, BS_CORE_SLOT_ACCEL_STRUCT);
    return rt;
}

void core_res_rt_destroy(bs_core_res_t *res, core_res_rt_t *rt) {
    if (!rt) return;
    uint32_t hw = core_slot_pool_high_water(&rt->pool);
    if (hw > 1u) {
        @autoreleasepool {
            for (uint32_t i = 1u; i < hw; i++) {
                struct core_as_slot *e = (struct core_as_slot *)core_slot_pool_at(&rt->pool, i);
                if (!e) continue;
                bs_lock_t *lk = &rt->slot_locks[i & (CORE_RT_SLOT_STRIPES - 1u)];
                bs_lock_lock(lk);
                id<MTLAccelerationStructure> obj = e->obj;
                e->obj    = nil;
                e->gpu_id = 0ull;
                bs_lock_unlock(lk);
                if (obj) {
                    core_resource_release_on_teardown(res, BS_CORE_SLOT_ACCEL_STRUCT, obj);
                    [obj release];
                }
            }
        }
    }
    core_slot_pool_destroy(&rt->pool);
    bs_mem_host_free(NULL, rt);
}

bs_as_id core_res_rt_vt_create_as(bs_core_res_t *res, uint64_t byte_size) {
    bs_as_id invalid = { 0ull };
    core_res_rt_t *rt = core_res_rt_sub(res);
    id<MTLDevice> dev = core_res_device(res);
    if (!rt || !dev || byte_size == 0ull) return invalid;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_RT) == 0u) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_rt_fenced", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
        return invalid;
    }
    if (caps.hw_scope.max_buffer_bytes > 0ull && byte_size > caps.hw_scope.max_buffer_bytes) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_as_limit", __func__,
                         (uint32_t)(byte_size > UINT32_MAX ? UINT32_MAX : byte_size), 0u,
                         BS_NIB_FMT_U32, "max_buf",
                         (uint32_t)(caps.hw_scope.max_buffer_bytes > UINT32_MAX
                                        ? UINT32_MAX : caps.hw_scope.max_buffer_bytes));
        return invalid;
    }

    uint32_t slot = core_slot_pool_alloc(&rt->pool);
    struct core_as_slot *e = (slot != 0u)
                                 ? (struct core_as_slot *)core_slot_pool_at(&rt->pool, slot) : NULL;
    if (!e) return invalid;

    id<MTLAccelerationStructure> as = nil;
    @autoreleasepool {
        as = [dev newAccelerationStructureWithSize:(NSUInteger)byte_size];
    }
    if (!as) {
        core_slot_pool_free(&rt->pool, slot);
        return invalid;
    }

    (void)core_resource_prepare_obj(res, BS_CORE_SLOT_ACCEL_STRUCT, as);
    uint64_t gpu_id = as.gpuResourceID._impl;
    bs_lock_t *lk = &rt->slot_locks[slot & (CORE_RT_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    uint32_t gen = e->gen + 1u;
    if (gen == 0u) gen = 1u;
    e->obj    = as; /* adopts +1 */
    e->gen    = gen;
    e->gpu_id = gpu_id;
    bs_lock_unlock(lk);

    core_resource_commit_install(res, BS_CORE_SLOT_ACCEL_STRUCT, slot, gen, as, nil, 0u);
    bs_as_id out = { ((uint64_t)gen << 32) | (uint64_t)slot };
    return out;
}

void core_res_rt_vt_destroy_as(bs_core_res_t *res, bs_as_id as_id, uint64_t retire_serial) {
    core_res_rt_t *rt = core_res_rt_sub(res);
    uint32_t slot = (uint32_t)(as_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(as_id.raw >> 32);
    struct core_as_slot *e = (rt && gen != 0u)
                                 ? (struct core_as_slot *)core_slot_pool_at(&rt->pool, slot) : NULL;
    if (!e) return;

    id<MTLAccelerationStructure> old = nil;
    bs_lock_t *lk = &rt->slot_locks[slot & (CORE_RT_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj) {
        old       = e->obj;
        e->obj    = nil;
        e->gen    = (gen + 1u == 0u) ? 1u : (gen + 1u);
        e->gpu_id = 0ull;
    }
    bs_lock_unlock(lk);
    if (old) {
        core_resource_retire_destroyed(res, BS_CORE_SLOT_ACCEL_STRUCT, slot, gen, old, retire_serial);
        [old release];
        core_slot_pool_free(&rt->pool, slot);
    }
}

id<MTLAccelerationStructure> NS_RETURNS_RETAINED core_resource_copy_as(const bs_core_res_t *res,
                                                                       bs_as_id as_id) {
    core_res_rt_t *rt = core_res_rt_sub(res);
    uint32_t slot = (uint32_t)(as_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(as_id.raw >> 32);
    const struct core_as_slot *e = (rt && gen != 0u)
                                       ? (const struct core_as_slot *)core_slot_pool_at(&rt->pool, slot)
                                       : NULL;
    if (!e) return nil;
    bs_lock_t *lk = &rt->slot_locks[slot & (CORE_RT_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    id<MTLAccelerationStructure> out = (e->gen == gen && e->obj) ? [e->obj retain] : nil;
    bs_lock_unlock(lk);
    return out;
}

uint64_t core_res_rt_vt_as_gpu_id(const bs_core_res_t *res, bs_as_id as_id) {
    core_res_rt_t *rt = core_res_rt_sub(res);
    uint32_t slot = (uint32_t)(as_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(as_id.raw >> 32);
    const struct core_as_slot *e = (rt && gen != 0u)
                                       ? (const struct core_as_slot *)core_slot_pool_at(&rt->pool, slot)
                                       : NULL;
    if (!e) return 0ull;
    bs_lock_t *lk = &rt->slot_locks[slot & (CORE_RT_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    uint64_t gid = (e->gen == gen && e->obj) ? e->gpu_id : 0ull;
    bs_lock_unlock(lk);
    return gid;
}

static MTLAccelerationStructureUsage rt_map_usage(uint32_t u, uint64_t total_prims) {
    MTLAccelerationStructureUsage mu = MTLAccelerationStructureUsageNone;
    if (u & BS_CORE_RT_USAGE_REFIT)      mu |= MTLAccelerationStructureUsageRefit;
    if (u & BS_CORE_RT_USAGE_FAST_BUILD) mu |= MTLAccelerationStructureUsagePreferFastBuild;
    if (total_prims > CORE_RT_STD_PRIM_LIM) mu |= MTLAccelerationStructureUsageExtendedLimits;
    return mu;
}

struct rt_buf_src {
    const bs_core_res_t          *res;
    core_resource_buf_lookup_cb_t legacy_cb;
    void                         *legacy_ctx;
};

struct rt_geom_view {
    bs_buf_id vb_id, ib_id, xform_id, prim_data_id;
    uint32_t  vb_slot, vb_gen, vb_offset, vb_stride;
    uint32_t  ib_slot, ib_gen, ib_offset, index_type;
    uint32_t  xform_slot, xform_gen, xform_offset;
    uint32_t  prim_data_offset, prim_data_stride, prim_data_elem_size;
    uint32_t  triangle_count, opaque, geom_type, vertex_format;
};

static int rt_has_buf(const struct rt_buf_src *s, bs_buf_id bid, uint32_t slot) {
    return s->legacy_cb ? (slot != 0u) : BS_BUF_ID_IS_VALID(bid);
}

static id<MTLBuffer> NS_RETURNS_RETAINED rt_fetch_buf(const struct rt_buf_src *s,
                                                      bs_buf_id bid, uint32_t slot, uint32_t gen) {
    if (s->legacy_cb) return slot ? s->legacy_cb(s->legacy_ctx, slot, gen) : nil;
    return BS_BUF_ID_IS_VALID(bid) ? core_resource_copy_buf(s->res, bid) : nil;
}

static MTL4AccelerationStructureDescriptor * NS_RETURNS_RETAINED rt_new_tlas_desc_common(
    const struct rt_buf_src *src, uint32_t usage_flags, uint32_t inst_count,
    bs_buf_id inst_buf_id, uint32_t inst_slot, uint32_t inst_gen,
    uint64_t inst_off, int for_sizes_only) {
    MTL4InstanceAccelerationStructureDescriptor *td =
        [[MTL4InstanceAccelerationStructureDescriptor alloc] init];
    if (!td) return nil;
    td.usage                    = rt_map_usage(usage_flags, inst_count);
    td.instanceCount            = inst_count;
    td.instanceDescriptorType   = MTLAccelerationStructureInstanceDescriptorTypeIndirect;
    td.instanceDescriptorStride = sizeof(MTLIndirectAccelerationStructureInstanceDescriptor);
    if (rt_has_buf(src, inst_buf_id, inst_slot)) {
        id<MTLBuffer> ib = rt_fetch_buf(src, inst_buf_id, inst_slot, inst_gen);
        if (!ib) {
            if (!for_sizes_only) {
                bs_nibbler_fault(core_res_nibbler(src->res), "core.resource", BS_NIB_LEVEL_ERROR,
                                 "rt_tlas_missing_inst_buf", __func__, inst_slot, inst_gen,
                                 BS_NIB_FMT_U32, "inst_count", inst_count);
                [td release];
                return nil;
            }
            return td;
        }
        uint64_t len = (uint64_t)ib.length;
        uint64_t inst_bytes = 0ull, end_off = 0ull;
        int bad_off = (inst_off > len);
        int bad_rng = (!for_sizes_only &&
                       (__builtin_mul_overflow((uint64_t)inst_count,
                                               (uint64_t)sizeof(MTLIndirectAccelerationStructureInstanceDescriptor),
                                               &inst_bytes) ||
                        __builtin_add_overflow(inst_off, inst_bytes, &end_off) || end_off > len));
        if (bad_off || bad_rng) {
            bs_nibbler_fault(core_res_nibbler(src->res), "core.resource", BS_NIB_LEVEL_ERROR,
                             "rt_tlas_inst_range_oob", __func__, inst_count, (uint32_t)inst_off,
                             BS_NIB_FMT_U32, "buf_len", (uint32_t)len);
            [ib release];
            [td release];
            return nil;
        }
        td.instanceDescriptorBuffer = MTL4BufferRangeMake(ib.gpuAddress + inst_off, len - inst_off);
        [ib release];
    } else if (!for_sizes_only) {
        uint64_t gaddr = core_resource_guard_buf_addr(src->res);
        uint64_t glen  = core_resource_guard_buf_len(src->res);
        if (inst_count > 0u || gaddr == 0ull || glen == 0ull) {
            [td release];
            return nil;
        }
        td.instanceDescriptorBuffer = MTL4BufferRangeMake(gaddr, glen);
    }
    return td;
}

static int rt_bind_tri_buf(const struct rt_buf_src *src, bs_buf_id bid, uint32_t slot, uint32_t gen,
                           uint64_t off, uint64_t min_tail, int required, int for_sizes_only,
                           MTL4BufferRange *out_range, int *out_bound);

static int rt_apply_prim_data(const struct rt_buf_src *src, const struct rt_geom_view *g,
                              int for_sizes_only, MTL4AccelerationStructureGeometryDescriptor *gd) {
    if (g->prim_data_elem_size == 0u) return 1;
    uint32_t esz = g->prim_data_elem_size;
    uint32_t str = g->prim_data_stride ? g->prim_data_stride : esz;
    if ((esz & 3u) != 0u || (str & 3u) != 0u || str < esz) return 0;
    gd.primitiveDataElementSize = esz;
    gd.primitiveDataStride      = str;
    if (!for_sizes_only && g->triangle_count > 0u) {
        uint64_t span = 0ull, need = 0ull;
        if (__builtin_mul_overflow((uint64_t)(g->triangle_count - 1u), (uint64_t)str, &span) ||
            __builtin_add_overflow(span, (uint64_t)esz, &need)) {
            return 0;
        }
        MTL4BufferRange r;
        int bound = 0;
        if (!rt_bind_tri_buf(src, g->prim_data_id, 0u, 0u, g->prim_data_offset, need, 1, 0, &r, &bound) ||
            !bound) {
            return 0;
        }
        gd.primitiveDataBuffer = r;
    }
    return 1;
}

static MTL4AccelerationStructureGeometryDescriptor * NS_RETURNS_RETAINED rt_new_aabb_geom(
    const struct rt_geom_view *g, int for_sizes_only, const struct rt_buf_src *src) {
    MTL4AccelerationStructureBoundingBoxGeometryDescriptor *bg =
        [[MTL4AccelerationStructureBoundingBoxGeometryDescriptor alloc] init];
    if (!bg) return nil;
    bg.boundingBoxStride = (g->vb_stride >= 24u) ? g->vb_stride : 24u;
    bg.boundingBoxCount  = g->triangle_count;
    bg.opaque            = (g->opaque & BS_CORE_RT_GEOM_FLAG_OPAQUE) ? YES : NO;
    bg.allowDuplicateIntersectionFunctionInvocation =
        (g->opaque & BS_CORE_RT_GEOM_FLAG_NO_DUP_ANYHIT) ? NO : YES;
    if (rt_has_buf(src, g->vb_id, g->vb_slot)) {
        id<MTLBuffer> bb = rt_fetch_buf(src, g->vb_id, g->vb_slot, g->vb_gen);
        if (!bb) {
            if (!for_sizes_only) { [bg release]; return nil; }
            if (!rt_apply_prim_data(src, g, for_sizes_only, bg)) { [bg release]; return nil; }
            return bg;
        }
        if (g->vb_offset < bb.length) {
            bg.boundingBoxBuffer = MTL4BufferRangeMake(bb.gpuAddress + g->vb_offset,
                                                       (uint64_t)bb.length - g->vb_offset);
        } else if (!for_sizes_only && g->triangle_count > 0u) {
            [bb release];
            [bg release];
            return nil;
        }
        [bb release];
    } else if (!for_sizes_only && g->triangle_count > 0u) {
        [bg release];
        return nil;
    }
    if (!rt_apply_prim_data(src, g, for_sizes_only, bg)) { [bg release]; return nil; }
    return bg;
}

static int rt_bind_tri_buf(const struct rt_buf_src *src, bs_buf_id bid, uint32_t slot, uint32_t gen,
                           uint64_t off, uint64_t min_tail, int required, int for_sizes_only,
                           MTL4BufferRange *out_range, int *out_bound) {
    *out_bound = 0;
    if (!rt_has_buf(src, bid, slot)) return (!required || for_sizes_only) ? 1 : 0;
    id<MTLBuffer> b = rt_fetch_buf(src, bid, slot, gen);
    if (!b) return for_sizes_only ? 1 : 0;
    uint64_t len = (uint64_t)b.length;
    int ok = (min_tail == 0ull) ? (off < len) : (off + min_tail <= len && off + min_tail >= off);
    if (ok) {
        *out_range = MTL4BufferRangeMake(b.gpuAddress + off, len - off);
        *out_bound = 1;
    }
    [b release];
    return (ok || for_sizes_only || !required) ? 1 : 0;
}

static MTL4AccelerationStructureGeometryDescriptor * NS_RETURNS_RETAINED rt_new_tri_geom(
    const struct rt_geom_view *g, int for_sizes_only, const struct rt_buf_src *src) {
    if (g->vertex_format >= BS_CORE_RT_VTX_FMT_COUNT) {
        bs_nibbler_fault(core_res_nibbler(src->res), "core.resource", BS_NIB_LEVEL_ERROR,
                         "rt_invalid_vtx_fmt", __func__, g->vertex_format, BS_CORE_RT_VTX_FMT_COUNT,
                         BS_NIB_FMT_U32, "vtx_fmt", g->vertex_format);
        return nil;
    }
    const struct core_rt_vtx_fmt_ent *vfe = &kRtVtxFmtTable[g->vertex_format];
    MTL4AccelerationStructureTriangleGeometryDescriptor *tg =
        [[MTL4AccelerationStructureTriangleGeometryDescriptor alloc] init];
    if (!tg) return nil;
    tg.vertexFormat  = vfe->mtl_fmt;
    tg.vertexStride  = (g->vb_stride > 0u) ? g->vb_stride : vfe->default_stride;
    tg.triangleCount = g->triangle_count;
    tg.opaque        = (g->opaque & BS_CORE_RT_GEOM_FLAG_OPAQUE) ? YES : NO;
    tg.allowDuplicateIntersectionFunctionInvocation =
        (g->opaque & BS_CORE_RT_GEOM_FLAG_NO_DUP_ANYHIT) ? NO : YES;

    int req = (g->triangle_count > 0u) ? 1 : 0;
    MTL4BufferRange r;
    int bound = 0;
    if (!rt_bind_tri_buf(src, g->vb_id, g->vb_slot, g->vb_gen, g->vb_offset, 0ull, req, for_sizes_only, &r, &bound)) {
        [tg release]; return nil;
    }
    if (bound) tg.vertexBuffer = r;
    int has_ib = rt_has_buf(src, g->ib_id, g->ib_slot);
    if (!rt_bind_tri_buf(src, g->ib_id, g->ib_slot, g->ib_gen, g->ib_offset, 0ull, (has_ib && req), for_sizes_only, &r, &bound)) {
        [tg release]; return nil;
    }
    if (bound) {
        tg.indexBuffer = r;
        tg.indexType   = (g->index_type == BS_CORE_INDEX_U16) ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
    }
    int has_xf = rt_has_buf(src, g->xform_id, g->xform_slot);
    if (!rt_bind_tri_buf(src, g->xform_id, g->xform_slot, g->xform_gen, g->xform_offset, 48ull, (has_xf && req), for_sizes_only, &r, &bound)) {
        [tg release]; return nil;
    }
    if (bound) {
        tg.transformationMatrixBuffer = r;
        tg.transformationMatrixLayout = MTLMatrixLayoutRowMajor;
    }
    if (!rt_apply_prim_data(src, g, for_sizes_only, tg)) { [tg release]; return nil; }
    return tg;
}

static struct rt_geom_view rt_geom_from_ids(const bs_core_rt_geom_ids_t *g) {
    struct rt_geom_view v;
    (void)bs_mem_zero(NULL, &v, sizeof(v));
    v.vb_id               = g->vb_id;               v.vb_offset           = g->vb_offset;
    v.vb_stride           = g->vb_stride;           v.ib_id               = g->ib_id;
    v.ib_offset           = g->ib_offset;           v.index_type          = g->index_type;
    v.xform_id            = g->xform_id;            v.xform_offset        = g->xform_offset;
    v.prim_data_id        = g->prim_data_id;        v.prim_data_offset    = g->prim_data_offset;
    v.prim_data_stride    = g->prim_data_stride;    v.prim_data_elem_size = g->prim_data_elem_size;
    v.triangle_count      = g->triangle_count;      v.opaque              = g->opaque;
    v.geom_type           = g->geom_type;           v.vertex_format       = g->vertex_format;
    return v;
}

static struct rt_geom_view rt_geom_from_legacy(const bs_core_rt_tri_geom_t *g) {
    struct rt_geom_view v;
    (void)bs_mem_zero(NULL, &v, sizeof(v));
    v.vb_slot        = g->vb_slot;        v.vb_gen        = g->vb_gen;
    v.vb_offset      = g->vb_offset;      v.vb_stride     = g->vb_stride;
    v.ib_slot        = g->ib_slot;        v.ib_gen        = g->ib_gen;
    v.ib_offset      = g->ib_offset;      v.index_type    = g->index_type;
    v.xform_slot     = g->xform_slot;     v.xform_gen     = g->xform_gen;
    v.xform_offset   = g->xform_offset;   v.triangle_count = g->triangle_count;
    v.opaque         = g->opaque;         v.geom_type     = g->geom_type;
    v.vertex_format  = g->vertex_format;
    return v;
}

static MTL4AccelerationStructureDescriptor * NS_RETURNS_RETAINED rt_build_prim_desc(
    const struct rt_buf_src *src, uint32_t usage_flags, uint32_t geom_count,
    const bs_core_rt_geom_ids_t *id_geoms, const bs_core_rt_tri_geom_t *leg_geoms,
    int for_sizes_only) {
    uint64_t total_prims = 0ull;
    for (uint32_t i = 0u; i < geom_count; i++) {
        total_prims += id_geoms ? id_geoms[i].triangle_count : leg_geoms[i].triangle_count;
    }
    MTL4PrimitiveAccelerationStructureDescriptor *pd =
        [[MTL4PrimitiveAccelerationStructureDescriptor alloc] init];
    NSMutableArray *garr =
        [[NSMutableArray alloc] initWithCapacity:(geom_count > 0u ? geom_count : 1u)];
    if (!pd || !garr) { [pd release]; [garr release]; return nil; }
    pd.usage = rt_map_usage(usage_flags, total_prims);

    for (uint32_t i = 0u; i < geom_count; i++) {
        struct rt_geom_view gv = id_geoms ? rt_geom_from_ids(&id_geoms[i])
                                          : rt_geom_from_legacy(&leg_geoms[i]);
        if (!for_sizes_only && gv.triangle_count == 0u && !rt_has_buf(src, gv.vb_id, gv.vb_slot)) {
            continue;
        }
        MTL4AccelerationStructureGeometryDescriptor *gd = (gv.geom_type == BS_CORE_RT_GEOM_AABBS)
            ? rt_new_aabb_geom(&gv, for_sizes_only, src)
            : rt_new_tri_geom(&gv, for_sizes_only, src);
        if (!gd) {
            bs_nibbler_fault(core_res_nibbler(src->res), "core.resource", BS_NIB_LEVEL_ERROR,
                             "rt_geom_desc_fail", __func__, i, gv.geom_type,
                             BS_NIB_FMT_U32, "geom_type", gv.geom_type);
            [garr release];
            [pd release];
            return nil;
        }
        [garr addObject:gd];
        [gd release];
    }
    if (garr.count == 0u) {
        MTL4AccelerationStructureTriangleGeometryDescriptor *eg =
            [[MTL4AccelerationStructureTriangleGeometryDescriptor alloc] init];
        if (!eg) { [garr release]; [pd release]; return nil; }
        eg.vertexFormat  = MTLAttributeFormatFloat3;
        eg.vertexStride  = 12u;
        eg.triangleCount = 0u;
        [garr addObject:eg];
        [eg release];
    }
    pd.geometryDescriptors = garr;
    [garr release];
    return pd;
}

MTL4AccelerationStructureDescriptor * NS_RETURNS_RETAINED core_resource_rt_new_mtl4_desc_ids(
    const bs_core_res_t *res, const bs_core_rt_build_ids_t *desc, int for_sizes_only) {
    if (!res || !desc) return nil;
    struct rt_buf_src src = { res, NULL, NULL };
    if (desc->is_tlas) {
        return rt_new_tlas_desc_common(&src, desc->usage_flags, desc->inst_count,
                                       desc->inst_buf_id, 0u, 0u,
                                       desc->inst_buf_offset, for_sizes_only);
    }
    uint32_t max_g = desc->geoms_ptr ? BS_CORE_RT_MAX_EXT_GEOMS : BS_CORE_RT_MAX_GEOMS;
    if (desc->geom_count > max_g) return nil;
    const bs_core_rt_geom_ids_t *garr = desc->geoms_ptr ? desc->geoms_ptr : desc->geoms;
    return rt_build_prim_desc(&src, desc->usage_flags, desc->geom_count, garr, NULL, for_sizes_only);
}

MTL4AccelerationStructureDescriptor * NS_RETURNS_RETAINED core_resource_rt_new_mtl4_desc(
    const bs_core_res_t *res, const bs_core_rt_build_desc_t *desc, int for_sizes_only,
    core_resource_buf_lookup_cb_t buf_cb, void *cb_ctx) {
    if (!res || !desc) return nil;
    struct rt_buf_src src = { res, buf_cb, cb_ctx };
    if (desc->is_tlas) {
        return rt_new_tlas_desc_common(&src, desc->usage_flags, desc->inst_count,
                                       (bs_buf_id){ 0ull }, desc->inst_buf_slot, desc->inst_buf_gen,
                                       desc->inst_buf_offset, for_sizes_only);
    }
    uint32_t max_g = desc->geoms_ptr ? BS_CORE_RT_MAX_EXT_GEOMS : BS_CORE_RT_MAX_GEOMS;
    if (desc->geom_count > max_g) return nil;
    const bs_core_rt_tri_geom_t *garr = desc->geoms_ptr ? desc->geoms_ptr : desc->geoms;
    return rt_build_prim_desc(&src, desc->usage_flags, desc->geom_count, NULL, garr, for_sizes_only);
}

int core_res_rt_vt_get_sizes(const bs_core_res_t *res, const bs_core_rt_build_ids_t *desc,
                             bs_core_rt_as_sizes_t *out_sizes) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc || !out_sizes) return BS_CORE_ERR_INVALID;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_RT) == 0u) return BS_CORE_ERR_INVALID;
    @autoreleasepool {
        MTL4AccelerationStructureDescriptor *ad =
            core_resource_rt_new_mtl4_desc_ids(res, desc, 1);
        if (!ad) return BS_CORE_ERR_INVALID;
        MTLAccelerationStructureSizes sz = [dev accelerationStructureSizesWithDescriptor:ad];
        [ad release];
        out_sizes->as_bytes            = (uint64_t)sz.accelerationStructureSize;
        out_sizes->build_scratch_bytes = (uint64_t)sz.buildScratchBufferSize;
        out_sizes->refit_scratch_bytes = (uint64_t)sz.refitScratchBufferSize;
    }
    return BS_CORE_OK;
}

int core_resource_rt_get_sizes(const bs_core_res_t *res, const bs_core_rt_build_desc_t *desc,
                               core_resource_buf_lookup_cb_t buf_cb, void *cb_ctx,
                               bs_core_rt_as_sizes_t *out_sizes) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc || !out_sizes) return BS_CORE_ERR_INVALID;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_RT) == 0u) return BS_CORE_ERR_INVALID;
    @autoreleasepool {
        MTL4AccelerationStructureDescriptor *ad =
            core_resource_rt_new_mtl4_desc(res, desc, 1, buf_cb, cb_ctx);
        if (!ad) return BS_CORE_ERR_INVALID;
        MTLAccelerationStructureSizes sz = [dev accelerationStructureSizesWithDescriptor:ad];
        [ad release];
        out_sizes->as_bytes            = (uint64_t)sz.accelerationStructureSize;
        out_sizes->build_scratch_bytes = (uint64_t)sz.buildScratchBufferSize;
        out_sizes->refit_scratch_bytes = (uint64_t)sz.refitScratchBufferSize;
    }
    return BS_CORE_OK;
}

static void rt_write_inst_row(MTLIndirectAccelerationStructureInstanceDescriptor *out,
                              const float transform_4x3[12], uint32_t options, uint32_t mask,
                              uint32_t isect_off, uint32_t user_id, uint64_t gid) {
    MTLIndirectAccelerationStructureInstanceDescriptor d;
    (void)bs_mem_zero(NULL, &d, sizeof(d));
    for (uint32_t col = 0u; col < 4u; col++) {
        d.transformationMatrix.columns[col].x = transform_4x3[col * 3u + 0u];
        d.transformationMatrix.columns[col].y = transform_4x3[col * 3u + 1u];
        d.transformationMatrix.columns[col].z = transform_4x3[col * 3u + 2u];
    }
    d.options                         = (MTLAccelerationStructureInstanceOptions)options;
    d.mask                            = mask;
    d.intersectionFunctionTableOffset = isect_off;
    d.userID                          = user_id;
    d.accelerationStructureID._impl   = gid;
    *out = d;
}

int core_res_rt_vt_write_instances(const bs_core_res_t *res, bs_buf_id dst_buf,
                                   uint64_t byte_offset,
                                   const bs_core_rt_instance_ids_t *instances, uint32_t count) {
    if (!res || !BS_BUF_ID_IS_VALID(dst_buf) || !instances || count == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    void *dst_cpu = NULL;
    uint64_t dst_len = 0ull;
    id<MTLBuffer> buf = core_resource_copy_buf_mapped(res, dst_buf, &dst_cpu, &dst_len);
    if (!buf || !dst_cpu) {
        [buf release];
        return BS_CORE_ERR_INVALID;
    }
    uint64_t inst_bytes = 0ull, need = 0ull;
    if (__builtin_mul_overflow((uint64_t)count,
                               (uint64_t)sizeof(MTLIndirectAccelerationStructureInstanceDescriptor),
                               &inst_bytes) ||
        __builtin_add_overflow(byte_offset, inst_bytes, &need) ||
        need > dst_len) {
        [buf release];
        return BS_CORE_ERR_INVALID;
    }
    MTLIndirectAccelerationStructureInstanceDescriptor *out =
        (MTLIndirectAccelerationStructureInstanceDescriptor *)((uint8_t *)dst_cpu + byte_offset);
    int rc = BS_CORE_OK;
    for (uint32_t i = 0u; i < count; i++) {
        const bs_core_rt_instance_ids_t *in = &instances[i];
        if (!BS_AS_ID_IS_VALID(in->blas_id)) {
            (void)bs_mem_zero(NULL, &out[i], sizeof(out[i]));
            continue;
        }
        uint64_t gid = core_res_rt_vt_as_gpu_id(res, in->blas_id);
        if (gid == 0ull) { rc = BS_CORE_ERR_INVALID; break; }
        rt_write_inst_row(&out[i], in->transform_4x3, in->options, in->mask,
                          in->isect_table_offset, in->user_id, gid);
    }
    [buf release];
    return rc;
}

int core_resource_rt_write_instances(const bs_core_res_t *res, void *dst_cpu, uint64_t dst_len,
                                     uint64_t byte_offset, const bs_core_rt_instance_t *instances,
                                     uint32_t count, core_resource_as_resolve_cb_t as_cb,
                                     void *cb_ctx) {
    if (!res || !dst_cpu || !instances || count == 0u || !as_cb) return BS_CORE_ERR_INVALID;
    uint64_t inst_bytes = 0ull, need = 0ull;
    if (__builtin_mul_overflow((uint64_t)count,
                               (uint64_t)sizeof(MTLIndirectAccelerationStructureInstanceDescriptor),
                               &inst_bytes) ||
        __builtin_add_overflow(byte_offset, inst_bytes, &need) ||
        need > dst_len) {
        return BS_CORE_ERR_INVALID;
    }
    MTLIndirectAccelerationStructureInstanceDescriptor *out =
        (MTLIndirectAccelerationStructureInstanceDescriptor *)((uint8_t *)dst_cpu + byte_offset);
    for (uint32_t i = 0u; i < count; i++) {
        const bs_core_rt_instance_t *in = &instances[i];
        if (in->blas_slot == 0u) {
            (void)bs_mem_zero(NULL, &out[i], sizeof(out[i]));
            continue;
        }
        bs_as_id blas_id = as_cb(cb_ctx, in->blas_slot, in->blas_gen);
        uint64_t gid     = core_res_rt_vt_as_gpu_id(res, blas_id);
        if (gid == 0ull) return BS_CORE_ERR_INVALID;
        rt_write_inst_row(&out[i], in->transform_4x3, in->options, in->mask,
                          in->isect_table_offset, in->user_id, gid);
    }
    return BS_CORE_OK;
}
