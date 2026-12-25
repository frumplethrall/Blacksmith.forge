/*
 * Blacksmith/core/src/bs_core_resource_ml.m
 * Core Lane 2 (core_resource): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Owns Apple M5 Neural Accelerator MTLTensor resources behind Option A bs_tensor_id
 * handles with striped locks, table-driven MTLTensorDataType mapping, residency
 * registration, and core_sync-keyed deferred retire.
 */
#include "bs_core_resource_internal.h"
#include "bs_bellows_mem_ops.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>

#define CORE_ML_SLOT_STRIPES 64u

#define CORE_ML_PACK_ID(slot, gen) (((uint64_t)(gen) << 32) | (uint64_t)(slot))
#define CORE_ML_ID_SLOT(raw)       ((uint32_t)((raw) & 0xFFFFFFFFull))
#define CORE_ML_ID_GEN(raw)        ((uint32_t)((raw) >> 32))

static_assert(BS_CORE_TENSOR_DTYPE_FLOAT32 == 1u && BS_CORE_TENSOR_DTYPE_FLOAT16 == 2u &&
              BS_CORE_TENSOR_DTYPE_BFLOAT16 == 3u && BS_CORE_TENSOR_DTYPE_INT8 == 4u &&
              BS_CORE_TENSOR_DTYPE_UINT8 == 5u && BS_CORE_TENSOR_DTYPE_INT16 == 6u &&
              BS_CORE_TENSOR_DTYPE_UINT16 == 7u && BS_CORE_TENSOR_DTYPE_INT32 == 8u &&
              BS_CORE_TENSOR_DTYPE_UINT32 == 9u,
              "Base MTLTensorDataType ABI enum order drifted");

static const MTLTensorDataType kMlBaseDtypeTable[10] = {
    MTLTensorDataTypeNone,     /* 0 */
    MTLTensorDataTypeFloat32,  /* 1 */
    MTLTensorDataTypeFloat16,  /* 2 */
    MTLTensorDataTypeBFloat16, /* 3 */
    MTLTensorDataTypeInt8,     /* 4 */
    MTLTensorDataTypeUInt8,    /* 5 */
    MTLTensorDataTypeInt16,    /* 6 */
    MTLTensorDataTypeUInt16,   /* 7 */
    MTLTensorDataTypeInt32,    /* 8 */
    MTLTensorDataTypeUInt32,   /* 9 */
};

typedef struct core_tensor_slot {
    id<MTLTensor> obj;
    uint32_t      gen;
    uint32_t      rank;
    uint32_t      is_buffer_backed;
    int64_t       dims[BS_CORE_TENSOR_MAX_RANK];
} core_tensor_slot_t;

struct core_res_ml {
    bs_lock_t        slot_locks[CORE_ML_SLOT_STRIPES];
    core_slot_pool_t pool;
};

static uint32_t ml_next_gen(uint32_t g) {
    uint32_t n = g + 1u;
    return (n == 0u) ? 1u : n;
}

static MTLTensorDataType ml_map_dtype(uint32_t dt) {
    if (dt < 10u) return kMlBaseDtypeTable[dt];
    if (dt == BS_CORE_TENSOR_DTYPE_INT4 || dt == BS_CORE_TENSOR_DTYPE_UINT4) {
        if (@available(macOS 26.4, *)) {
            return (dt == BS_CORE_TENSOR_DTYPE_INT4)
                       ? MTLTensorDataTypeInt4 : MTLTensorDataTypeUInt4;
        }
        return MTLTensorDataTypeNone;
    }
    if (dt >= BS_CORE_TENSOR_DTYPE_FP8_E5M2 && dt <= BS_CORE_TENSOR_DTYPE_FP4_E2M1) {
        if (@available(macOS 27.0, *)) {
            if (dt == BS_CORE_TENSOR_DTYPE_FP8_E5M2) return MTLTensorDataTypeMetalFloat8E5M2;
            if (dt == BS_CORE_TENSOR_DTYPE_FP8_E4M3) return MTLTensorDataTypeMetalFloat8E4M3;
            return MTLTensorDataTypeMetalFloat4E2M1;
        }
        return MTLTensorDataTypeNone;
    }
    return MTLTensorDataTypeNone;
}

static MTLTensorExtents *NS_RETURNS_RETAINED ml_new_strides_extents(
    uint32_t rank, const int64_t *dims, const int64_t *strides_or_null) {
    NSInteger svals[BS_CORE_TENSOR_MAX_RANK];
    int64_t running = 1;
    for (uint32_t i = 0u; i < rank; i++) {
        if (dims[i] <= 0) return nil;
        if (strides_or_null) {
            if (strides_or_null[i] <= 0) return nil;
            int64_t span = 0;
            if (__builtin_mul_overflow(dims[i] - 1, strides_or_null[i], &span)) return nil;
            svals[i] = (NSInteger)strides_or_null[i];
        } else {
            svals[i] = (NSInteger)running;
            int64_t next_run = 0;
            if (__builtin_mul_overflow(running, dims[i], &next_run)) return nil;
            running = next_run;
        }
    }
    return [[MTLTensorExtents alloc] initWithRank:rank values:svals];
}

static MTLTensorDescriptor *NS_RETURNS_RETAINED ml_new_tensor_desc(
    const bs_core_tensor_desc_t *desc, int for_buffer) {
    if (!desc || desc->rank == 0u || desc->rank > BS_CORE_TENSOR_MAX_RANK) return nil;
    MTLTensorDataType dt = ml_map_dtype(desc->data_type);
    if (dt == MTLTensorDataTypeNone) return nil;

    NSInteger vals[BS_CORE_TENSOR_MAX_RANK];
    for (uint32_t i = 0u; i < desc->rank; i++) {
        if (desc->dims[i] <= 0) return nil;
        vals[i] = (NSInteger)desc->dims[i];
    }
    MTLTensorExtents *ext = [[MTLTensorExtents alloc] initWithRank:desc->rank values:vals];
    if (!ext) return nil;

    MTLTensorDescriptor *td = [[MTLTensorDescriptor alloc] init];
    if (!td) {
        [ext release];
        return nil;
    }
    td.dimensions = ext;
    [ext release];
    td.dataType   = dt;

    MTLTensorUsage u = (MTLTensorUsage)0;
    if (desc->usage_flags == 0u) {
        u = MTLTensorUsageCompute | MTLTensorUsageRender;
    } else {
        if (desc->usage_flags & BS_CORE_TENSOR_USAGE_COMPUTE) u |= MTLTensorUsageCompute;
        if (desc->usage_flags & BS_CORE_TENSOR_USAGE_RENDER)  u |= MTLTensorUsageRender;
        if (desc->usage_flags & BS_CORE_TENSOR_USAGE_ML)      u |= MTLTensorUsageMachineLearning;
    }
    td.usage       = u;
    td.storageMode = (desc->storage_mode == BS_CORE_HEAP_STORAGE_PRIVATE)
                         ? MTLStorageModePrivate : MTLStorageModeShared;

    if (for_buffer) {
        const int64_t *str_src = (desc->strides[0] > 0) ? desc->strides : NULL;
        MTLTensorExtents *se = ml_new_strides_extents(desc->rank, desc->dims, str_src);
        if (!se) {
            [td release];
            return nil;
        }
        td.strides = se;
        [se release];
    }
    return td;
}

/* ============================================================================
 * Lifecycle, Caps & Core-Private Lookup
 * ============================================================================ */

void core_resource_ml_populate_caps(id<MTLDevice> device, uint32_t *io_cap_flags) {
    if (!device || !io_cap_flags) return;
    if (@available(macOS 26.0, *)) {
        if ([device respondsToSelector:@selector(newTensorWithDescriptor:error:)]) {
            *io_cap_flags |= BS_CORE_CAP_TENSOR;
        }
        *io_cap_flags |= BS_CORE_CAP_ML_ENCODER;
    }
}

core_res_ml_t *core_res_ml_create(void) {
    core_res_ml_t *ml = (core_res_ml_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*ml));
    if (!ml) return NULL;
    for (uint32_t i = 0u; i < CORE_ML_SLOT_STRIPES; i++) {
        ml->slot_locks[i] = (bs_lock_t)BS_LOCK_INIT;
    }
    core_slot_pool_init(&ml->pool, (uint32_t)sizeof(core_tensor_slot_t), 6u, BS_CORE_SLOT_TENSOR);
    return ml;
}

void core_res_ml_destroy(bs_core_res_t *res, core_res_ml_t *ml) {
    if (!ml) return;
    @autoreleasepool {
        uint32_t hw = core_slot_pool_high_water(&ml->pool);
        for (uint32_t i = 1u; i < hw; i++) {
            core_tensor_slot_t *e = (core_tensor_slot_t *)core_slot_pool_at(&ml->pool, i);
            if (!e) continue;
            bs_lock_t *lk = &ml->slot_locks[i & (CORE_ML_SLOT_STRIPES - 1u)];
            bs_lock_lock(lk);
            id<MTLTensor> obj = e->obj;
            e->obj = nil;
            bs_lock_unlock(lk);
            if (obj) {
                core_resource_release_on_teardown(res, BS_CORE_SLOT_TENSOR, obj);
                [obj release];
            }
        }
    }
    core_slot_pool_destroy(&ml->pool);
    bs_mem_host_free(NULL, ml);
}

id<MTLTensor> NS_RETURNS_RETAINED core_resource_copy_tensor(const bs_core_res_t *res,
                                                            bs_tensor_id tid) {
    core_res_ml_t *ml = core_res_ml_sub(res);
    if (!ml || !BS_TENSOR_ID_IS_VALID(tid)) return nil;
    uint32_t slot = CORE_ML_ID_SLOT(tid.raw);
    uint32_t gen  = CORE_ML_ID_GEN(tid.raw);
    const core_tensor_slot_t *e = (gen != 0u)
                                      ? (const core_tensor_slot_t *)core_slot_pool_at(&ml->pool, slot)
                                      : NULL;
    if (!e) return nil;
    id<MTLTensor> obj = nil;
    bs_lock_t *lk = &ml->slot_locks[slot & (CORE_ML_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj) {
        obj = [e->obj retain];
    }
    bs_lock_unlock(lk);
    return obj;
}

/* ============================================================================
 * Pure-C23 Contract Entry Points (bs_core_resource_contract_v1_t)
 * ============================================================================ */

int core_res_ml_vt_tensor_sa(const bs_core_res_t *res, const bs_core_tensor_desc_t *desc,
                             bs_core_size_align_t *out_sa) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc || !out_sa) return BS_CORE_ERR_INVALID;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_TENSOR) == 0u) return BS_CORE_ERR_INVALID;
    @autoreleasepool {
        MTLTensorDescriptor *td = ml_new_tensor_desc(desc, 1);
        if (!td) return BS_CORE_ERR_INVALID;
        MTLSizeAndAlign sa = [dev tensorSizeAndAlignWithDescriptor:td];
        [td release];
        out_sa->size  = (uint64_t)sa.size;
        out_sa->align = (uint64_t)sa.align;
    }
    return BS_CORE_OK;
}

bs_tensor_id core_res_ml_vt_create_tensor(bs_core_res_t *res, const bs_core_tensor_desc_t *desc,
                                          bs_buf_id backing_buf) {
    bs_tensor_id invalid = { 0ull };
    core_res_ml_t *ml = core_res_ml_sub(res);
    id<MTLDevice> dev = core_res_device(res);
    if (!ml || !dev || !desc) return invalid;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_TENSOR) == 0u ||
        (caps.hw_scope.max_tensor_rank > 0u && desc->rank > caps.hw_scope.max_tensor_rank)) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_tensor_fenced", __func__, desc->rank, 0u,
                         BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
        return invalid;
    }

    int want_buf = (BS_BUF_ID_IS_VALID(backing_buf) || desc->buf_slot != 0u) ? 1 : 0;
    id<MTLBuffer> buf = nil;
    if (want_buf) {
        buf = BS_BUF_ID_IS_VALID(backing_buf) ? core_resource_copy_buf(res, backing_buf) : nil;
        if (!buf) return invalid;
    }

    id<MTLTensor> tensor = nil;
    @autoreleasepool {
        MTLTensorDescriptor *td = ml_new_tensor_desc(desc, want_buf);
        if (!td) {
            [buf release];
            return invalid;
        }
        NSError *err = nil;
        if (want_buf) {
            MTLSizeAndAlign sa = [dev tensorSizeAndAlignWithDescriptor:td];
            uint64_t end_off = 0ull;
            if (__builtin_add_overflow(desc->buf_offset, (uint64_t)sa.size, &end_off) ||
                end_off > (uint64_t)buf.length) {
                [td release];
                [buf release];
                return invalid;
            }
            tensor = [buf newTensorWithDescriptor:td offset:(NSUInteger)desc->buf_offset error:&err];
        } else {
            tensor = [dev newTensorWithDescriptor:td error:&err];
        }
        [td release];
        if (!tensor) {
            bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                             "ml_tensor_alloc_fail", __func__, desc->buf_slot, 0u,
                             BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
        }
    }
    [buf release];
    if (!tensor) return invalid;

    int added_res = core_resource_prepare_obj(res, BS_CORE_SLOT_TENSOR, tensor);
    uint32_t slot = core_slot_pool_alloc(&ml->pool);
    core_tensor_slot_t *e = (slot != 0u)
                                ? (core_tensor_slot_t *)core_slot_pool_at(&ml->pool, slot) : NULL;
    if (!e) {
        core_resource_abort_prepare(res, BS_CORE_SLOT_TENSOR, tensor, added_res);
        [tensor release];
        return invalid;
    }

    bs_lock_t *lk = &ml->slot_locks[slot & (CORE_ML_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    uint32_t gen = ml_next_gen(e->gen);
    e->obj              = tensor; /* transfers +1 */
    e->gen              = gen;
    e->rank             = desc->rank;
    e->is_buffer_backed = want_buf ? 1u : 0u;
    for (uint32_t i = 0u; i < desc->rank; i++) e->dims[i] = desc->dims[i];
    bs_lock_unlock(lk);

    core_resource_commit_install(res, BS_CORE_SLOT_TENSOR, slot, gen, tensor, nil, 0u);
    return (bs_tensor_id){ CORE_ML_PACK_ID(slot, gen) };
}

void core_res_ml_vt_destroy_tensor(bs_core_res_t *res, bs_tensor_id tid, uint64_t retire_serial) {
    core_res_ml_t *ml = core_res_ml_sub(res);
    if (!ml || !BS_TENSOR_ID_IS_VALID(tid)) return;
    uint32_t slot = CORE_ML_ID_SLOT(tid.raw);
    uint32_t gen  = CORE_ML_ID_GEN(tid.raw);
    core_tensor_slot_t *e = (gen != 0u)
                                ? (core_tensor_slot_t *)core_slot_pool_at(&ml->pool, slot) : NULL;
    if (!e) return;

    id<MTLTensor> obj = nil;
    bs_lock_t *lk = &ml->slot_locks[slot & (CORE_ML_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj) {
        obj                 = e->obj;
        e->obj              = nil;
        e->gen              = ml_next_gen(gen);
        e->rank             = 0u;
        e->is_buffer_backed = 0u;
    }
    bs_lock_unlock(lk);
    if (obj) {
        core_resource_retire_destroyed(res, BS_CORE_SLOT_TENSOR, slot, gen, obj, retire_serial);
        [obj release];
        core_slot_pool_free(&ml->pool, slot);
    }
}

static id<MTLTensor> NS_RETURNS_RETAINED ml_lookup_with_dims(
    const bs_core_res_t *res, bs_tensor_id tid, uint32_t *out_rank,
    int64_t out_dims[BS_CORE_TENSOR_MAX_RANK]) {
    core_res_ml_t *ml = core_res_ml_sub(res);
    *out_rank = 0u;
    if (!ml || !BS_TENSOR_ID_IS_VALID(tid)) return nil;
    uint32_t slot = CORE_ML_ID_SLOT(tid.raw);
    uint32_t gen  = CORE_ML_ID_GEN(tid.raw);
    const core_tensor_slot_t *e = (gen != 0u)
                                      ? (const core_tensor_slot_t *)core_slot_pool_at(&ml->pool, slot)
                                      : NULL;
    if (!e) return nil;

    id<MTLTensor> tensor = nil;
    uint32_t rank = 0u;
    bs_lock_t *lk = &ml->slot_locks[slot & (CORE_ML_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj && e->rank > 0u) {
        tensor = [e->obj retain];
        rank   = e->rank;
        (void)bs_mem_copy(NULL, out_dims, sizeof(int64_t) * BS_CORE_TENSOR_MAX_RANK,
                          e->dims, sizeof(int64_t) * BS_CORE_TENSOR_MAX_RANK);
    }
    bs_lock_unlock(lk);
    *out_rank = rank;
    return tensor;
}

static int ml_tensor_io(const bs_core_res_t *res, bs_tensor_id tid,
                        void *buf, const void *src_or_null, const int64_t *strides_or_null) {
    uint32_t rank = 0u;
    int64_t dims[BS_CORE_TENSOR_MAX_RANK];
    id<MTLTensor> tensor = ml_lookup_with_dims(res, tid, &rank, dims);
    if (!tensor || rank == 0u || rank > BS_CORE_TENSOR_MAX_RANK ||
        tensor.storageMode == MTLStorageModePrivate) {
        [tensor release];
        return BS_CORE_ERR_INVALID;
    }
    NSInteger z[BS_CORE_TENSOR_MAX_RANK];
    NSInteger d[BS_CORE_TENSOR_MAX_RANK];
    for (uint32_t i = 0u; i < rank; i++) {
        if (dims[i] <= 0) {
            [tensor release];
            return BS_CORE_ERR_INVALID;
        }
        z[i] = 0;
        d[i] = (NSInteger)dims[i];
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        MTLTensorExtents *org = [[MTLTensorExtents alloc] initWithRank:rank values:z];
        MTLTensorExtents *dim = [[MTLTensorExtents alloc] initWithRank:rank values:d];
        MTLTensorExtents *str = ml_new_strides_extents(rank, dims, strides_or_null);
        if (!org || !dim || !str) {
            rc = BS_CORE_ERR_INVALID;
        } else if (src_or_null) {
            [tensor replaceSliceOrigin:org sliceDimensions:dim withBytes:src_or_null strides:str];
        } else {
            [tensor getBytes:buf strides:str fromSliceOrigin:org sliceDimensions:dim];
        }
        [org release];
        [dim release];
        [str release];
    }
    [tensor release];
    return rc;
}

int core_res_ml_vt_tensor_write(bs_core_res_t *res, bs_tensor_id tid, const void *src,
                                const int64_t *strides_or_null) {
    if (!src) return BS_CORE_ERR_INVALID;
    return ml_tensor_io(res, tid, NULL, src, strides_or_null);
}

int core_res_ml_vt_tensor_read(const bs_core_res_t *res, bs_tensor_id tid, void *dst,
                               const int64_t *strides_or_null) {
    if (!dst) return BS_CORE_ERR_INVALID;
    return ml_tensor_io(res, tid, dst, NULL, strides_or_null);
}
