/*
 * Blacksmith/core/src/bs_core_command_icb.m
 * Core Lane 4 (core_command), Layer 4.0b: plain Objective-C (-std=c23 -fno-objc-arc)
 * GPU-encoded Metal 4 Indirect Command Buffer (ICB) & DrawID compaction pool.
 *
 * Strictly depends downward on core_shader, core_resource, and core_sync (zero bs_core_t,
 * zero bs_core_encoder_t, zero C++, zero ARC, zero raw libc heap, zero runtime MSL).
 * All 12 ICB compaction kernels are AOT-compiled at build time from
 * core/shaders/bs_core_command_icb{,_did}.metal into Apple AIR (.metallib) blobs.
 */
#include "bs_core_command_lane.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stdio.h>

#define CORE_ICB_MAX_IN_FLIGHT      3u
#define CORE_ICB_INIT_CMDS          65536u
#define CORE_ICB_MAX_CMDS           524288u
#define CORE_ICB_DID_MAX_CMDS       262144u
#define CORE_ICB_MAX_ENTRIES        512u
#define CORE_ICB_COMPACT_TG         256u
#define CORE_ICB_FUSED_MAX_DRAWS    2048u
#define CORE_ICB_MAX_BLOCKS         4096u
#define CORE_DRAW_ID_MAX            65536u
#define CORE_DRAW_ID_STRIDE         16u

typedef struct core_icb_entry {
    uint32_t prim_type;
    uint32_t index_type;
    uint64_t ib_raw;
    uint32_t ib_byte_offset;
    uint64_t ind_raw;
    uint32_t ind_byte_offset;
    uint32_t draw_count;
    uint32_t stride;
    uint32_t icb_entry_idx;
    uint32_t did_entry_idx;
    uint32_t did_buf_mask;
    uint64_t did_buf_addr[31];
    uint8_t  did_slot;
    uint8_t  plain_valid;
    uint8_t  did_valid;
    uint8_t  used;
} core_icb_entry_t;

struct core_cmd_icb {
    id<MTLDevice>                  device;
    bs_core_sync_t                *sync;
    bs_core_res_t                 *res;
    bs_nibbler_t                  *nibbler;
    int                            inited;
    int                            failed;
    int                            disabled;
    uint32_t                       cap;
    uint32_t                       pending_grow_cap;
    id<MTLIndirectCommandBuffer>   icb[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  icb_arg[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  icb_cur_buf[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  icb_ranges[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  icb_disp[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  icb_meta[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  icb_scan_disp[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  icb_blk_cnt[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  icb_blk_off[CORE_ICB_MAX_IN_FLIGHT];
    id<MTL4ArgumentTable>          icb_at[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLComputePipelineState>    cpso_reset;
    id<MTLComputePipelineState>    cpso_setup;
    id<MTLComputePipelineState>    cpso_count;
    id<MTLComputePipelineState>    cpso_prefix;
    id<MTLComputePipelineState>    cpso_idx;
    id<MTLComputePipelineState>    cpso_dir;
    id<MTLComputePipelineState>    cpso_fused_idx;
    id<MTLComputePipelineState>    cpso_fused_dir;
    uint8_t                        gpu_reset[CORE_ICB_MAX_IN_FLIGHT];
    uint8_t                        large_scratch_dirty[CORE_ICB_MAX_IN_FLIGHT];
    uint8_t                        pass_used;
    core_icb_entry_t               entries[CORE_ICB_MAX_IN_FLIGHT][CORE_ICB_MAX_ENTRIES];
    uint32_t                       entry_cnt[CORE_ICB_MAX_IN_FLIGHT];

    int                            did_inited;
    int                            did_failed;
    id<MTLIndirectCommandBuffer>   did_icb[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  did_arg[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  did_cur_buf[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  did_ranges[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLBuffer>                  did_disp[CORE_ICB_MAX_IN_FLIGHT];
    id<MTL4ArgumentTable>          did_at[CORE_ICB_MAX_IN_FLIGHT];
    id<MTLComputePipelineState>    did_cpso_idx;
    id<MTLComputePipelineState>    did_cpso_dir;
    id<MTLComputePipelineState>    did_cpso_fused_idx;
    id<MTLComputePipelineState>    did_cpso_fused_dir;
    uint8_t                        did_gpu_reset[CORE_ICB_MAX_IN_FLIGHT];

    const void                    *draw_id_res;
    id<MTLBuffer>                  draw_id_buf;
    uint64_t                       draw_id_addr;

    bs_core_icb_stats_t            stats;
};

/* Build-time AOT Apple AIR (.metallib) blobs (core/shaders/bs_core_command_icb{,_did}.metal) */
const uint8_t *core_command_icb_air_bytes(void);
uint32_t       core_command_icb_air_len(void);
const uint8_t *core_command_icb_did_air_bytes(void);
uint32_t       core_command_icb_did_air_len(void);

/* ============================================================================
 * Buffer / Pipeline Allocation & MRC Release Helpers
 * ============================================================================ */

static void icb_free_buf(bs_core_res_t *res, id<MTLBuffer> *slot, int remove_residency) {
    if (*slot) {
        core_resource_mem_free_mtl_buf(res, *slot, remove_residency);
        [*slot release];
        *slot = nil;
    }
}

static uint64_t icb_ensure_draw_id_buf(core_cmd_icb_t *st) {
    if (!st || !st->res) return 0ull;
    if (!st->draw_id_buf) {
        st->draw_id_buf = core_resource_mem_alloc_mtl_buf(
            st->res, (uint64_t)CORE_DRAW_ID_MAX * CORE_DRAW_ID_STRIDE,
            MTLResourceStorageModeShared, 1);
        if (!st->draw_id_buf) return 0ull;
        uint32_t *dst = (uint32_t *)core_resource_buf_contents(st->draw_id_buf);
        for (uint32_t i = 0u; i < CORE_DRAW_ID_MAX; i++) {
            dst[i * 4u + 0u] = i;
            dst[i * 4u + 1u] = 0u;
            dst[i * 4u + 2u] = 0u;
            dst[i * 4u + 3u] = 0u;
        }
        st->draw_id_addr = st->draw_id_buf.gpuAddress;
        st->draw_id_res  = core_resource_residency_token(st->res);
    } else {
        const void *cur_res = core_resource_residency_token(st->res);
        if (cur_res && st->draw_id_res != cur_res) {
            core_resource_add_residency(st->res, st->draw_id_buf);
            st->draw_id_res = cur_res;
        }
    }
    return st->draw_id_addr;
}

static uint32_t icb_pick_cap(uint32_t need_cmds) {
    uint32_t cap = CORE_ICB_INIT_CMDS;
    while (cap < need_cmds && cap < CORE_ICB_MAX_CMDS) cap <<= 1;
    return (cap > CORE_ICB_MAX_CMDS) ? CORE_ICB_MAX_CMDS : cap;
}

static id<MTLComputePipelineState> NS_RETURNS_RETAINED icb_build_kernel_pso(
    id<MTLDevice> dev, id<MTLLibrary> lib, NSString *name, NSError **out_err) {
    id<MTLFunction> fn = lib ? [lib newFunctionWithName:name] : nil;
    if (!fn) return nil;
    id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:fn error:out_err];
    [fn release];
    return pso;
}

static int icb_grow(core_cmd_icb_t *st, uint32_t s, uint32_t need_cmds) {
    if (need_cmds <= st->cap) return 1;
    if (st->cap >= CORE_ICB_MAX_CMDS) return 0;
    uint32_t new_cap = icb_pick_cap(need_cmds);
    if (s < CORE_ICB_MAX_IN_FLIGHT && st->entry_cnt[s] > 0u) {
        if (new_cap > st->pending_grow_cap) st->pending_grow_cap = new_cap;
        return 0;
    }
    @autoreleasepool {
        MTLIndirectCommandBufferDescriptor *icbd = [[MTLIndirectCommandBufferDescriptor alloc] init];
        icbd.commandTypes               = (MTLIndirectCommandTypeDraw | MTLIndirectCommandTypeDrawIndexed);
        icbd.inheritPipelineState       = YES;
        icbd.inheritBuffers             = YES;
        icbd.maxVertexBufferBindCount      = 0;
        icbd.maxFragmentBufferBindCount    = 0;
        icbd.supportColorAttachmentMapping = YES;

        id<MTLIndirectCommandBuffer> new_icb[CORE_ICB_MAX_IN_FLIGHT] = { nil, nil, nil };
        id<MTLBuffer>                new_arg[CORE_ICB_MAX_IN_FLIGHT] = { nil, nil, nil };
        for (uint32_t i = 0u; i < CORE_ICB_MAX_IN_FLIGHT; i++) {
            new_icb[i] = [st->device newIndirectCommandBufferWithDescriptor:icbd
                                                            maxCommandCount:new_cap
                                                                    options:MTLResourceStorageModePrivate];
            new_arg[i] = core_resource_mem_alloc_mtl_buf(st->res, 16ull, MTLResourceStorageModeShared, 0);
            if (!new_icb[i] || !new_arg[i]) {
                for (uint32_t j = 0u; j <= i; j++) {
                    [new_icb[j] release];
                    icb_free_buf(st->res, &new_arg[j], 0);
                }
                [icbd release];
                return 0;
            }
            ((uint64_t *)core_resource_buf_contents(new_arg[i]))[0] = new_icb[i].gpuResourceID._impl;
        }
        [icbd release];

        uint64_t retire_f = st->sync ? (bs_core_sync_get_contract_v1()->submitted_serial(st->sync) + 1ull) : 1ull;
        for (uint32_t i = 0u; i < CORE_ICB_MAX_IN_FLIGHT; i++) {
            if (st->icb[i]) {
                core_resource_note_live_obj(st->res);
                core_resource_retire_obj(st->res, st->icb[i], BS_CORE_SLOT_BUFFER, 0u, 0u, retire_f);
                [st->icb[i] release];
            }
            if (st->icb_arg[i]) {
                core_resource_mem_free_mtl_buf(st->res, st->icb_arg[i], 0);
                core_resource_note_live_obj(st->res);
                core_resource_retire_obj(st->res, st->icb_arg[i], BS_CORE_SLOT_BUFFER, 0u, 0u, retire_f);
                [st->icb_arg[i] release];
            }
            st->icb[i]     = new_icb[i];
            st->icb_arg[i] = new_arg[i];
            core_resource_add_residency(st->res, st->icb[i]);
            core_resource_add_residency(st->res, st->icb_arg[i]);
        }
        st->cap              = new_cap;
        st->pending_grow_cap = 0u;
    }
    return 1;
}

static int icb_compile_plain_pipelines(core_cmd_icb_t *st) {
    NSError *err = nil;
    id<MTLLibrary> lib = core_shader_new_air_lib(
        st->device, core_command_icb_air_bytes(), core_command_icb_air_len(), &err);
    st->cpso_reset     = icb_build_kernel_pso(st->device, lib, @"cs_icb_reset_cursor", &err);
    st->cpso_setup     = icb_build_kernel_pso(st->device, lib, @"cs_icb_setup", &err);
    st->cpso_count     = icb_build_kernel_pso(st->device, lib, @"cs_icb_count_blocks", &err);
    st->cpso_prefix    = icb_build_kernel_pso(st->device, lib, @"cs_icb_prefix_alloc", &err);
    st->cpso_idx       = icb_build_kernel_pso(st->device, lib, @"cs_encode_icb_idx", &err);
    st->cpso_dir       = icb_build_kernel_pso(st->device, lib, @"cs_encode_icb_dir", &err);
    st->cpso_fused_idx = icb_build_kernel_pso(st->device, lib, @"cs_icb_fused_idx", &err);
    st->cpso_fused_dir = icb_build_kernel_pso(st->device, lib, @"cs_icb_fused_dir", &err);
    [lib release];
    if (!st->cpso_reset || !st->cpso_setup || !st->cpso_count || !st->cpso_prefix ||
        !st->cpso_idx || !st->cpso_dir || !st->cpso_fused_idx || !st->cpso_fused_dir) {
        bs_nibbler_fault(st->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "icb_kernel_compile_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
        st->failed = 1;
        return 0;
    }
    return 1;
}

static int icb_alloc_plain_slots(core_cmd_icb_t *st, uint32_t init_cap) {
    MTLIndirectCommandBufferDescriptor *icbd = [[MTLIndirectCommandBufferDescriptor alloc] init];
    icbd.commandTypes               = (MTLIndirectCommandTypeDraw | MTLIndirectCommandTypeDrawIndexed);
    icbd.inheritPipelineState       = YES;
    icbd.inheritBuffers             = YES;
    icbd.maxVertexBufferBindCount      = 0;
    icbd.maxFragmentBufferBindCount    = 0;
    icbd.supportColorAttachmentMapping = YES;

    MTL4ArgumentTableDescriptor *atd = [[MTL4ArgumentTableDescriptor alloc] init];
    atd.maxBufferBindCount       = 8;
    atd.maxTextureBindCount      = 0;
    atd.maxSamplerStateBindCount = 0;
    atd.initializeBindings       = YES;

    NSError *err = nil;
    int ok = 1;
    for (uint32_t i = 0u; i < CORE_ICB_MAX_IN_FLIGHT; i++) {
        st->icb[i] = [st->device newIndirectCommandBufferWithDescriptor:icbd
                                                        maxCommandCount:init_cap
                                                                options:MTLResourceStorageModePrivate];
        st->icb_arg[i]       = core_resource_mem_alloc_mtl_buf(st->res, 16ull, MTLResourceStorageModeShared, 1);
        st->icb_cur_buf[i]   = core_resource_mem_alloc_mtl_buf(st->res, 16ull, MTLResourceStorageModeShared, 1);
        st->icb_ranges[i]    = core_resource_mem_alloc_mtl_buf(st->res, (uint64_t)CORE_ICB_MAX_ENTRIES * 8ull,
                                                               MTLResourceStorageModeShared, 1);
        st->icb_disp[i]      = core_resource_mem_alloc_mtl_buf(st->res, (uint64_t)CORE_ICB_MAX_ENTRIES * 16ull,
                                                               MTLResourceStorageModeShared, 1);
        st->icb_meta[i]      = core_resource_mem_alloc_mtl_buf(st->res, (uint64_t)CORE_ICB_MAX_ENTRIES * 16ull,
                                                               MTLResourceStorageModePrivate, 1);
        st->icb_scan_disp[i] = core_resource_mem_alloc_mtl_buf(st->res, (uint64_t)CORE_ICB_MAX_ENTRIES * 16ull,
                                                               MTLResourceStorageModePrivate, 1);
        st->icb_blk_cnt[i]   = core_resource_mem_alloc_mtl_buf(st->res, (uint64_t)CORE_ICB_MAX_BLOCKS * 4ull,
                                                               MTLResourceStorageModePrivate, 1);
        st->icb_blk_off[i]   = core_resource_mem_alloc_mtl_buf(st->res, (uint64_t)CORE_ICB_MAX_BLOCKS * 4ull,
                                                               MTLResourceStorageModePrivate, 1);
        st->icb_at[i]        = [st->device newArgumentTableWithDescriptor:atd error:&err];
        if (!st->icb[i] || !st->icb_arg[i] || !st->icb_cur_buf[i] || !st->icb_ranges[i] ||
            !st->icb_disp[i] || !st->icb_meta[i] || !st->icb_scan_disp[i] ||
            !st->icb_blk_cnt[i] || !st->icb_blk_off[i] || !st->icb_at[i]) {
            st->failed = 1;
            ok = 0;
            break;
        }
        ((uint64_t *)core_resource_buf_contents(st->icb_arg[i]))[0] = st->icb[i].gpuResourceID._impl;
        (void)bs_mem_zero(NULL, core_resource_buf_contents(st->icb_cur_buf[i]), 16u);
        (void)bs_mem_zero(NULL, core_resource_buf_contents(st->icb_ranges[i]),  CORE_ICB_MAX_ENTRIES * 8u);
        (void)bs_mem_zero(NULL, core_resource_buf_contents(st->icb_disp[i]),    CORE_ICB_MAX_ENTRIES * 16u);
        core_resource_add_residency(st->res, st->icb[i]);
        st->gpu_reset[i] = 1u;
        st->entry_cnt[i] = 0u;
    }
    [atd release];
    [icbd release];
    return ok;
}

static int icb_ensure(core_cmd_icb_t *st, uint32_t s, uint32_t need_cmds) {
    if (!st || !st->device || !st->res || st->disabled || st->failed) return 0;
    if (st->inited) return icb_grow(st, s, need_cmds);
    int ok = 0;
    @autoreleasepool {
        uint32_t init_cap = icb_pick_cap(need_cmds);
        if (icb_compile_plain_pipelines(st) && icb_alloc_plain_slots(st, init_cap)) {
            st->cap    = init_cap;
            st->inited = 1;
            ok = 1;
        }
    }
    return ok;
}

static int icb_compile_did_pipelines(core_cmd_icb_t *st) {
    NSError *err = nil;
    id<MTLLibrary> lib = core_shader_new_air_lib(
        st->device, core_command_icb_did_air_bytes(), core_command_icb_did_air_len(), &err);
    st->did_cpso_idx       = icb_build_kernel_pso(st->device, lib, @"cs_encode_icb_did_idx", &err);
    st->did_cpso_dir       = icb_build_kernel_pso(st->device, lib, @"cs_encode_icb_did_dir", &err);
    st->did_cpso_fused_idx = icb_build_kernel_pso(st->device, lib, @"cs_icb_did_fused_idx", &err);
    st->did_cpso_fused_dir = icb_build_kernel_pso(st->device, lib, @"cs_icb_did_fused_dir", &err);
    [lib release];
    if (!st->did_cpso_idx || !st->did_cpso_dir || !st->did_cpso_fused_idx || !st->did_cpso_fused_dir) {
        bs_nibbler_fault(st->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "icb_did_kernel_compile_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
        st->did_failed = 1;
        return 0;
    }
    return 1;
}

static int icb_alloc_did_slots(core_cmd_icb_t *st) {
    MTLIndirectCommandBufferDescriptor *icbd = [[MTLIndirectCommandBufferDescriptor alloc] init];
    icbd.commandTypes               = (MTLIndirectCommandTypeDraw | MTLIndirectCommandTypeDrawIndexed);
    icbd.inheritPipelineState       = YES;
    icbd.inheritBuffers             = NO;
    icbd.maxVertexBufferBindCount      = 31;
    icbd.maxFragmentBufferBindCount    = 31;
    icbd.supportColorAttachmentMapping = YES;

    MTL4ArgumentTableDescriptor *atd = [[MTL4ArgumentTableDescriptor alloc] init];
    atd.maxBufferBindCount       = 10;
    atd.maxTextureBindCount      = 0;
    atd.maxSamplerStateBindCount = 0;
    atd.initializeBindings       = YES;

    NSError *err = nil;
    int ok = 1;
    for (uint32_t i = 0u; i < CORE_ICB_MAX_IN_FLIGHT; i++) {
        st->did_icb[i] = [st->device newIndirectCommandBufferWithDescriptor:icbd
                                                            maxCommandCount:CORE_ICB_DID_MAX_CMDS
                                                                    options:MTLResourceStorageModePrivate];
        st->did_arg[i]     = core_resource_mem_alloc_mtl_buf(st->res, 16ull, MTLResourceStorageModeShared, 1);
        st->did_cur_buf[i] = core_resource_mem_alloc_mtl_buf(st->res, 16ull, MTLResourceStorageModeShared, 1);
        st->did_ranges[i]  = core_resource_mem_alloc_mtl_buf(st->res, (uint64_t)CORE_ICB_MAX_ENTRIES * 8ull,
                                                             MTLResourceStorageModeShared, 1);
        st->did_disp[i]    = core_resource_mem_alloc_mtl_buf(st->res, (uint64_t)CORE_ICB_MAX_ENTRIES * 16ull,
                                                             MTLResourceStorageModeShared, 1);
        st->did_at[i]      = [st->device newArgumentTableWithDescriptor:atd error:&err];
        if (!st->did_icb[i] || !st->did_arg[i] || !st->did_cur_buf[i] ||
            !st->did_ranges[i] || !st->did_disp[i] || !st->did_at[i]) {
            st->did_failed = 1;
            ok = 0;
            break;
        }
        ((uint64_t *)core_resource_buf_contents(st->did_arg[i]))[0] = st->did_icb[i].gpuResourceID._impl;
        (void)bs_mem_zero(NULL, core_resource_buf_contents(st->did_cur_buf[i]), 16u);
        (void)bs_mem_zero(NULL, core_resource_buf_contents(st->did_ranges[i]),  CORE_ICB_MAX_ENTRIES * 8u);
        (void)bs_mem_zero(NULL, core_resource_buf_contents(st->did_disp[i]),    CORE_ICB_MAX_ENTRIES * 16u);
        core_resource_add_residency(st->res, st->did_icb[i]);
        st->did_gpu_reset[i] = 1u;
    }
    [atd release];
    [icbd release];
    return ok;
}

static int icb_did_ensure(core_cmd_icb_t *st) {
    if (!st || !st->device || !st->res || st->disabled || st->did_failed) return 0;
    if (st->did_inited) return 1;
    int ok = 0;
    @autoreleasepool {
        if (icb_compile_did_pipelines(st) && icb_alloc_did_slots(st)) {
            (void)icb_ensure_draw_id_buf(st);
            st->did_inited = 1;
            ok = 1;
        }
    }
    return ok;
}

/* ============================================================================
 * Lifecycle & Slot / Pass Hooks
 * ============================================================================ */

core_cmd_icb_t *core_cmd_icb_create(id<MTLDevice> device, bs_core_sync_t *sync,
                                    bs_core_res_t *res, bs_nibbler_t *nibbler, int disabled) {
    if (!device || !res) return NULL;
    core_cmd_icb_t *st = (core_cmd_icb_t *)bs_mem_host_calloc(NULL, 1u, sizeof(struct core_cmd_icb));
    if (!st) return NULL;
    st->device   = [device retain];
    st->sync     = sync;
    st->res      = res;
    st->nibbler  = nibbler;
    st->disabled = disabled ? 1 : 0;
    return st;
}

void core_cmd_icb_destroy(core_cmd_icb_t *st) {
    if (!st) return;
    @autoreleasepool {
        for (uint32_t i = 0u; i < CORE_ICB_MAX_IN_FLIGHT; i++) {
            if (st->icb[i]) {
                core_resource_remove_residency(st->res, st->icb[i]);
                [st->icb[i] release];
                st->icb[i] = nil;
            }
            icb_free_buf(st->res, &st->icb_arg[i], 1);
            icb_free_buf(st->res, &st->icb_cur_buf[i], 1);
            icb_free_buf(st->res, &st->icb_ranges[i], 1);
            icb_free_buf(st->res, &st->icb_disp[i], 1);
            icb_free_buf(st->res, &st->icb_meta[i], 1);
            icb_free_buf(st->res, &st->icb_scan_disp[i], 1);
            icb_free_buf(st->res, &st->icb_blk_cnt[i], 1);
            icb_free_buf(st->res, &st->icb_blk_off[i], 1);
            [st->icb_at[i] release];
            st->icb_at[i]    = nil;
            st->gpu_reset[i] = 1u;
            st->entry_cnt[i] = 0u;
        }
        [st->cpso_reset release];     st->cpso_reset     = nil;
        [st->cpso_setup release];     st->cpso_setup     = nil;
        [st->cpso_count release];     st->cpso_count     = nil;
        [st->cpso_prefix release];    st->cpso_prefix    = nil;
        [st->cpso_idx release];       st->cpso_idx       = nil;
        [st->cpso_dir release];       st->cpso_dir       = nil;
        [st->cpso_fused_idx release]; st->cpso_fused_idx = nil;
        [st->cpso_fused_dir release]; st->cpso_fused_dir = nil;

        for (uint32_t i = 0u; i < CORE_ICB_MAX_IN_FLIGHT; i++) {
            if (st->did_icb[i]) {
                core_resource_remove_residency(st->res, st->did_icb[i]);
                [st->did_icb[i] release];
                st->did_icb[i] = nil;
            }
            icb_free_buf(st->res, &st->did_arg[i], 1);
            icb_free_buf(st->res, &st->did_cur_buf[i], 1);
            icb_free_buf(st->res, &st->did_ranges[i], 1);
            icb_free_buf(st->res, &st->did_disp[i], 1);
            [st->did_at[i] release];
            st->did_at[i]        = nil;
            st->did_gpu_reset[i] = 1u;
        }
        [st->did_cpso_idx release];       st->did_cpso_idx       = nil;
        [st->did_cpso_dir release];       st->did_cpso_dir       = nil;
        [st->did_cpso_fused_idx release]; st->did_cpso_fused_idx = nil;
        [st->did_cpso_fused_dir release]; st->did_cpso_fused_dir = nil;

        icb_free_buf(st->res, &st->draw_id_buf, 1);
        st->draw_id_res  = NULL;
        st->draw_id_addr = 0ull;
        [st->device release];
        st->device = nil;
    }
    bs_mem_host_free(NULL, st);
}

uint64_t core_cmd_icb_draw_id_addr(core_cmd_icb_t *st, uint32_t draw_id) {
    uint64_t base = icb_ensure_draw_id_buf(st);
    if (!base) return 0ull;
    return base + (uint64_t)(draw_id & (CORE_DRAW_ID_MAX - 1u)) * CORE_DRAW_ID_STRIDE;
}

void core_cmd_icb_on_begin_slot(core_cmd_icb_t *st, uint32_t slot) {
    if (!st || slot >= CORE_ICB_MAX_IN_FLIGHT) return;
    if (__builtin_expect(!st->draw_id_buf ||
                         (st->res && st->draw_id_res != core_resource_residency_token(st->res)), 0)) {
        (void)icb_ensure_draw_id_buf(st);
    }
    if (st->inited) {
        st->gpu_reset[slot]           = 1u;
        st->large_scratch_dirty[slot] = 0u;
        st->entry_cnt[slot]           = 0u;
        st->pass_used                 = 0u;
        if (st->pending_grow_cap > st->cap) {
            (void)icb_grow(st, slot, st->pending_grow_cap);
        }
    }
    if (st->did_inited) st->did_gpu_reset[slot] = 1u;
}

int core_cmd_icb_on_end_render_pass(core_cmd_icb_t *st, uint32_t slot, int profiler_recording) {
    if (!st || slot >= CORE_ICB_MAX_IN_FLIGHT) return 0;
    int was_used = st->pass_used ? 1 : 0;
    st->pass_used = 0u;
    if (st->entry_cnt[slot] > 0u) {
        if (__builtin_expect(profiler_recording && st->entry_cnt[slot] < CORE_ICB_MAX_ENTRIES - 8u, 0)) {
            for (uint32_t k = 0u; k < st->entry_cnt[slot]; k++) {
                st->entries[slot][k].used = 1u;
            }
        } else {
            st->entry_cnt[slot] = 0u;
        }
        st->gpu_reset[slot]           = 1u;
        st->large_scratch_dirty[slot] = 0u;
        if (st->did_inited) st->did_gpu_reset[slot] = 1u;
    }
    return was_used;
}

/* ============================================================================
 * GPU Compaction Pre-Pass Encoding
 * ============================================================================ */

static void icb_init_entry(core_icb_entry_t *ent, bs_buf_id ind_id, bs_buf_id ib_id,
                           const bs_core_draw_indirect_t *p,
                           uint32_t prim, uint32_t stride, uint32_t ei) {
    ent->prim_type       = prim;
    ent->index_type      = p->index_type;
    ent->ib_raw          = ib_id.raw;
    ent->ib_byte_offset  = p->ib_byte_offset;
    ent->ind_raw         = ind_id.raw;
    ent->ind_byte_offset = p->ind_byte_offset;
    ent->draw_count      = p->draw_count;
    ent->stride          = stride;
    ent->icb_entry_idx   = ei;
    ent->did_entry_idx   = ei;
    ent->did_buf_mask    = 0u;
    ent->did_slot        = BS_CORE_SLOT_UNSET;
    ent->plain_valid     = 0u;
    ent->did_valid       = 0u;
    ent->used            = 0u;
}

static uint32_t icb_fill_did_bind_block(uint64_t *bptrs, uint32_t did_slot,
                                        uint32_t at_buf_valid, const uint64_t *at_buf_addr,
                                        uint32_t max_buf_binds, core_icb_entry_t *ent) {
    uint32_t lim      = (max_buf_binds < 31u) ? max_buf_binds : 31u;
    uint32_t lim_mask = (lim >= 31u) ? 0x7FFFFFFFu : ((1u << lim) - 1u);
    uint32_t bmask    = at_buf_valid & lim_mask & ~(1u << did_slot);
    (void)bs_mem_zero(NULL, bptrs, 256u);
    for (uint32_t bi = 0u; bi < lim; bi++) {
        if (bmask & (1u << bi)) {
            bptrs[bi] = at_buf_addr[bi];
            ent->did_buf_addr[bi] = at_buf_addr[bi];
        }
    }
    ((uint32_t *)bptrs)[62] = bmask;
    ((uint32_t *)bptrs)[63] = did_slot;
    ent->did_slot           = (uint8_t)did_slot;
    return bmask;
}

static void icb_encode_plain(core_cmd_icb_t *st, uint32_t s,
                             id<MTL4ComputeCommandEncoder> comp_enc,
                             const bs_core_draw_indirect_t *p,
                             id<MTLBuffer> ind, id<MTLBuffer> ib,
                             uint32_t ei, uint8_t *icb_pc_cpu, uint64_t icb_pc_gpu,
                             core_icb_entry_t *ent) {
    uint32_t pref_flags = st->gpu_reset[s] ? 2u : 0u;
    st->gpu_reset[s] = 0u;
    uint32_t *ppc = (uint32_t *)(icb_pc_cpu + 32u);
    ppc[0] = st->cap;
    ppc[1] = ei;
    ppc[2] = pref_flags;
    ppc[3] = 0u;

    [st->icb_at[s] setAddress:st->icb_cur_buf[s].gpuAddress atIndex:0];
    [st->icb_at[s] setAddress:st->icb_meta[s].gpuAddress atIndex:1];
    [st->icb_at[s] setAddress:st->icb_blk_cnt[s].gpuAddress atIndex:2];
    [st->icb_at[s] setAddress:st->icb_blk_off[s].gpuAddress atIndex:3];
    [st->icb_at[s] setAddress:st->icb_ranges[s].gpuAddress atIndex:4];
    [st->icb_at[s] setAddress:st->icb_disp[s].gpuAddress atIndex:5];
    [st->icb_at[s] setAddress:(icb_pc_gpu + 32ull) atIndex:6];
    [comp_enc setComputePipelineState:st->cpso_prefix];
    [comp_enc setArgumentTable:st->icb_at[s]];
    [comp_enc dispatchThreadgroups:MTLSizeMake(1u, 1u, 1u)
             threadsPerThreadgroup:MTLSizeMake(CORE_ICB_COMPACT_TG, 1u, 1u)];
    [comp_enc barrierAfterEncoderStages:MTLStageDispatch
                    beforeEncoderStages:MTLStageDispatch
                      visibilityOptions:MTL4VisibilityOptionDevice];
    st->stats.internal_barriers++;

    [st->icb_at[s] setAddress:st->icb_arg[s].gpuAddress atIndex:0];
    [st->icb_at[s] setAddress:(ind.gpuAddress + p->ind_byte_offset) atIndex:1];
    [st->icb_at[s] setAddress:(ib ? (ib.gpuAddress + p->ib_byte_offset) : ind.gpuAddress) atIndex:2];
    [st->icb_at[s] setAddress:(icb_pc_gpu + 48ull) atIndex:3];
    [st->icb_at[s] setAddress:st->icb_ranges[s].gpuAddress atIndex:4];
    [st->icb_at[s] setAddress:st->icb_meta[s].gpuAddress atIndex:5];
    [st->icb_at[s] setAddress:st->icb_blk_cnt[s].gpuAddress atIndex:6];
    [st->icb_at[s] setAddress:st->icb_blk_off[s].gpuAddress atIndex:7];
    [comp_enc setComputePipelineState:(ib ? st->cpso_idx : st->cpso_dir)];
    [comp_enc setArgumentTable:st->icb_at[s]];
    [comp_enc dispatchThreadgroupsWithIndirectBuffer:(st->icb_disp[s].gpuAddress + (uint64_t)ei * 16ull)
                               threadsPerThreadgroup:MTLSizeMake(CORE_ICB_COMPACT_TG, 1u, 1u)];
    ent->plain_valid = 1u;
}

static void icb_encode_did(core_cmd_icb_t *st, uint32_t s,
                           core_res_staging_lane_t *mem_lane,
                           id<MTL4ComputeCommandEncoder> comp_enc,
                           const bs_core_draw_indirect_t *p,
                           id<MTLBuffer> ind, id<MTLBuffer> ib,
                           uint32_t ei, uint64_t icb_pc_gpu, int want_plain,
                           uint32_t did_slot, uint32_t at_buf_valid,
                           const uint64_t *at_buf_addr, uint32_t max_buf_binds,
                           core_icb_entry_t *ent) {
    uint32_t lim = (max_buf_binds < 31u) ? max_buf_binds : 31u;
    if (did_slot >= lim || !at_buf_addr || !icb_did_ensure(st) ||
        icb_ensure_draw_id_buf(st) == 0ull) return;
    core_res_staging_slice_t did_sl = { 0 };
    if (!core_resource_mem_lane_alloc(mem_lane, s, 272u, 16u, &did_sl)) return;
    if (want_plain) {
        [comp_enc barrierAfterEncoderStages:MTLStageDispatch
                        beforeEncoderStages:MTLStageDispatch
                          visibilityOptions:MTL4VisibilityOptionDevice];
        st->stats.internal_barriers++;
    }
    uint32_t bmask = icb_fill_did_bind_block((uint64_t *)did_sl.cpu_ptr, did_slot,
                                             at_buf_valid, at_buf_addr, max_buf_binds, ent);
    uint32_t dpref_flags = st->did_gpu_reset[s] ? 2u : 0u;
    st->did_gpu_reset[s] = 0u;
    uint32_t *dppc = (uint32_t *)(did_sl.cpu_ptr + 256u);
    dppc[0] = CORE_ICB_DID_MAX_CMDS;
    dppc[1] = ei;
    dppc[2] = dpref_flags;
    dppc[3] = 0u;

    [st->icb_at[s] setAddress:st->did_cur_buf[s].gpuAddress atIndex:0];
    [st->icb_at[s] setAddress:st->icb_meta[s].gpuAddress atIndex:1];
    [st->icb_at[s] setAddress:st->icb_blk_cnt[s].gpuAddress atIndex:2];
    [st->icb_at[s] setAddress:st->icb_blk_off[s].gpuAddress atIndex:3];
    [st->icb_at[s] setAddress:st->did_ranges[s].gpuAddress atIndex:4];
    [st->icb_at[s] setAddress:st->did_disp[s].gpuAddress atIndex:5];
    [st->icb_at[s] setAddress:(did_sl.gpu_addr + 256ull) atIndex:6];
    [comp_enc setComputePipelineState:st->cpso_prefix];
    [comp_enc setArgumentTable:st->icb_at[s]];
    [comp_enc dispatchThreadgroups:MTLSizeMake(1u, 1u, 1u)
             threadsPerThreadgroup:MTLSizeMake(CORE_ICB_COMPACT_TG, 1u, 1u)];
    [comp_enc barrierAfterEncoderStages:MTLStageDispatch
                    beforeEncoderStages:MTLStageDispatch
                      visibilityOptions:MTL4VisibilityOptionDevice];
    st->stats.internal_barriers++;

    [st->did_at[s] setAddress:st->did_arg[s].gpuAddress atIndex:0];
    [st->did_at[s] setAddress:(ind.gpuAddress + p->ind_byte_offset) atIndex:1];
    [st->did_at[s] setAddress:(ib ? (ib.gpuAddress + p->ib_byte_offset) : ind.gpuAddress) atIndex:2];
    [st->did_at[s] setAddress:(icb_pc_gpu + 48ull) atIndex:3];
    [st->did_at[s] setAddress:st->draw_id_addr atIndex:4];
    [st->did_at[s] setAddress:did_sl.gpu_addr atIndex:5];
    [st->did_at[s] setAddress:st->did_ranges[s].gpuAddress atIndex:6];
    [st->did_at[s] setAddress:st->icb_meta[s].gpuAddress atIndex:7];
    [st->did_at[s] setAddress:st->icb_blk_cnt[s].gpuAddress atIndex:8];
    [st->did_at[s] setAddress:st->icb_blk_off[s].gpuAddress atIndex:9];
    [comp_enc setComputePipelineState:(ib ? st->did_cpso_idx : st->did_cpso_dir)];
    [comp_enc setArgumentTable:st->did_at[s]];
    [comp_enc dispatchThreadgroupsWithIndirectBuffer:(st->did_disp[s].gpuAddress + (uint64_t)ei * 16ull)
                               threadsPerThreadgroup:MTLSizeMake(CORE_ICB_COMPACT_TG, 1u, 1u)];
    ent->did_buf_mask = bmask;
    ent->did_valid    = 1u;
}

static void icb_maybe_reset_cursors(core_cmd_icb_t *st, uint32_t s,
                                    core_res_staging_lane_t *mem_lane,
                                    id<MTL4ComputeCommandEncoder> comp_enc,
                                    int want_plain, int want_did) {
    uint32_t mask = 0u;
    if (want_plain && st->gpu_reset[s]) mask |= 1u;
    if (want_did && st->did_inited && st->did_gpu_reset[s]) mask |= 2u;
    if (mask == 0u) return;
    core_res_staging_slice_t rsl = { 0 };
    if (!core_resource_mem_lane_alloc(mem_lane, s, 16u, 16u, &rsl)) return;
    ((uint32_t *)rsl.cpu_ptr)[0] = mask;
    uint64_t c0_addr = st->icb_cur_buf[s].gpuAddress;
    uint64_t c1_addr = (st->did_inited && st->did_cur_buf[s]) ? st->did_cur_buf[s].gpuAddress : c0_addr;
    [st->icb_at[s] setAddress:c0_addr atIndex:0];
    [st->icb_at[s] setAddress:c1_addr atIndex:1];
    [st->icb_at[s] setAddress:rsl.gpu_addr atIndex:2];
    [comp_enc setComputePipelineState:st->cpso_reset];
    [comp_enc setArgumentTable:st->icb_at[s]];
    [comp_enc dispatchThreadgroups:MTLSizeMake(1u, 1u, 1u)
             threadsPerThreadgroup:MTLSizeMake(1u, 1u, 1u)];
    [comp_enc barrierAfterEncoderStages:MTLStageDispatch
                    beforeEncoderStages:MTLStageDispatch
                      visibilityOptions:MTL4VisibilityOptionDevice];
    st->stats.internal_barriers++;
    if (mask & 1u) st->gpu_reset[s]     = 0u;
    if (mask & 2u) st->did_gpu_reset[s] = 0u;
}

static void icb_encode_fused_plain(core_cmd_icb_t *st, uint32_t s,
                                   core_res_staging_lane_t *mem_lane,
                                   id<MTL4ComputeCommandEncoder> comp_enc,
                                   const bs_core_draw_indirect_t *p,
                                   id<MTLBuffer> ind, id<MTLBuffer> ib,
                                   uint64_t cnt_addr, uint32_t valid_cnt,
                                   uint32_t stride, uint32_t ei, uint32_t flags,
                                   core_icb_entry_t *ent) {
    core_res_staging_slice_t pc_sl = { 0 };
    if (!core_resource_mem_lane_alloc(mem_lane, s, 32u, 16u, &pc_sl)) return;
    uint32_t *fpc = (uint32_t *)pc_sl.cpu_ptr;
    fpc[0] = p->draw_count;
    fpc[1] = valid_cnt;
    fpc[2] = stride >> 2;
    fpc[3] = ei;
    fpc[4] = flags;
    fpc[5] = st->cap;
    fpc[6] = 0u;
    fpc[7] = 0u;

    [st->icb_at[s] setAddress:st->icb_arg[s].gpuAddress atIndex:0];
    [st->icb_at[s] setAddress:(ind.gpuAddress + p->ind_byte_offset) atIndex:1];
    [st->icb_at[s] setAddress:(ib ? (ib.gpuAddress + p->ib_byte_offset) : ind.gpuAddress) atIndex:2];
    [st->icb_at[s] setAddress:cnt_addr atIndex:3];
    [st->icb_at[s] setAddress:st->icb_cur_buf[s].gpuAddress atIndex:4];
    [st->icb_at[s] setAddress:st->icb_ranges[s].gpuAddress atIndex:5];
    [st->icb_at[s] setAddress:pc_sl.gpu_addr atIndex:6];
    [comp_enc setComputePipelineState:(ib ? st->cpso_fused_idx : st->cpso_fused_dir)];
    [comp_enc setArgumentTable:st->icb_at[s]];
    [comp_enc dispatchThreadgroups:MTLSizeMake(1u, 1u, 1u)
             threadsPerThreadgroup:MTLSizeMake(CORE_ICB_COMPACT_TG, 1u, 1u)];
    ent->plain_valid = 1u;
}

static void icb_encode_fused_did(core_cmd_icb_t *st, uint32_t s,
                                 core_res_staging_lane_t *mem_lane,
                                 id<MTL4ComputeCommandEncoder> comp_enc,
                                 const bs_core_draw_indirect_t *p,
                                 id<MTLBuffer> ind, id<MTLBuffer> ib,
                                 uint64_t cnt_addr, uint32_t valid_cnt,
                                 uint32_t stride, uint32_t ei, uint32_t flags,
                                 uint32_t did_slot, uint32_t at_buf_valid,
                                 const uint64_t *at_buf_addr, uint32_t max_buf_binds,
                                 core_icb_entry_t *ent) {
    uint32_t lim = (max_buf_binds < 31u) ? max_buf_binds : 31u;
    if (did_slot >= lim || !at_buf_addr || !st->did_inited ||
        icb_ensure_draw_id_buf(st) == 0ull) return;
    core_res_staging_slice_t did_sl = { 0 };
    if (!core_resource_mem_lane_alloc(mem_lane, s, 288u, 16u, &did_sl)) return;
    uint32_t bmask = icb_fill_did_bind_block((uint64_t *)did_sl.cpu_ptr, did_slot,
                                             at_buf_valid, at_buf_addr, max_buf_binds, ent);
    uint32_t *fpc = (uint32_t *)(did_sl.cpu_ptr + 256u);
    fpc[0] = p->draw_count;
    fpc[1] = valid_cnt;
    fpc[2] = stride >> 2;
    fpc[3] = ei;
    fpc[4] = flags;
    fpc[5] = CORE_ICB_DID_MAX_CMDS;
    fpc[6] = 0u;
    fpc[7] = 0u;

    [st->did_at[s] setAddress:st->did_arg[s].gpuAddress atIndex:0];
    [st->did_at[s] setAddress:(ind.gpuAddress + p->ind_byte_offset) atIndex:1];
    [st->did_at[s] setAddress:(ib ? (ib.gpuAddress + p->ib_byte_offset) : ind.gpuAddress) atIndex:2];
    [st->did_at[s] setAddress:cnt_addr atIndex:3];
    [st->did_at[s] setAddress:st->did_cur_buf[s].gpuAddress atIndex:4];
    [st->did_at[s] setAddress:st->did_ranges[s].gpuAddress atIndex:5];
    [st->did_at[s] setAddress:(did_sl.gpu_addr + 256ull) atIndex:6];
    [st->did_at[s] setAddress:st->draw_id_addr atIndex:7];
    [st->did_at[s] setAddress:did_sl.gpu_addr atIndex:8];
    [comp_enc setComputePipelineState:(ib ? st->did_cpso_fused_idx : st->did_cpso_fused_dir)];
    [comp_enc setArgumentTable:st->did_at[s]];
    [comp_enc dispatchThreadgroups:MTLSizeMake(1u, 1u, 1u)
             threadsPerThreadgroup:MTLSizeMake(CORE_ICB_COMPACT_TG, 1u, 1u)];
    ent->did_buf_mask = bmask;
    ent->did_valid    = 1u;
}

static int icb_encode_large_prepass(core_cmd_icb_t *st, uint32_t s,
                                    core_res_staging_lane_t *mem_lane,
                                    id<MTL4ComputeCommandEncoder> comp_enc,
                                    bs_buf_id ind_id, bs_buf_id ib_id,
                                    const bs_core_draw_indirect_t *p,
                                    id<MTLBuffer> ind, id<MTLBuffer> ib,
                                    uint64_t cnt_addr, int has_cnt,
                                    uint32_t valid_cnt, uint32_t prim,
                                    uint32_t stride, uint32_t ei,
                                    int want_plain, uint32_t did_slot,
                                    uint32_t at_buf_valid, const uint64_t *at_buf_addr,
                                    uint32_t max_buf_binds) {
    if (st->large_scratch_dirty[s]) {
        [comp_enc barrierAfterEncoderStages:MTLStageDispatch
                        beforeEncoderStages:MTLStageDispatch
                          visibilityOptions:MTL4VisibilityOptionDevice];
        st->stats.internal_barriers++;
    }
    st->large_scratch_dirty[s] = 1u;

    core_res_staging_slice_t icb_pc_sl = { 0 };
    if (!core_resource_mem_lane_alloc(mem_lane, s, 64u, 16u, &icb_pc_sl)) return 0;
    uint8_t *icb_pc_cpu = icb_pc_sl.cpu_ptr;
    uint64_t icb_pc_gpu = icb_pc_sl.gpu_addr;

    uint32_t *spc = (uint32_t *)(icb_pc_cpu + 0u);
    spc[0] = p->draw_count;
    spc[1] = valid_cnt;
    spc[2] = ei;
    spc[3] = has_cnt ? 1u : 0u;
    spc[4] = CORE_ICB_MAX_BLOCKS;
    spc[5] = 0u;
    spc[6] = 0u;
    spc[7] = 0u;

    uint32_t enc_flags = prim | ((ib != nil && p->index_type == BS_CORE_INDEX_U32) ? 8u : 0u);
    uint32_t *epc = (uint32_t *)(icb_pc_cpu + 48u);
    epc[0] = stride >> 2;
    epc[1] = ei;
    epc[2] = enc_flags;
    epc[3] = 0u;

    [st->icb_at[s] setAddress:st->icb_meta[s].gpuAddress atIndex:0];
    [st->icb_at[s] setAddress:cnt_addr atIndex:1];
    [st->icb_at[s] setAddress:st->icb_scan_disp[s].gpuAddress atIndex:2];
    [st->icb_at[s] setAddress:(icb_pc_gpu + 0ull) atIndex:3];
    [comp_enc setComputePipelineState:st->cpso_setup];
    [comp_enc setArgumentTable:st->icb_at[s]];
    [comp_enc dispatchThreadgroups:MTLSizeMake(1u, 1u, 1u)
             threadsPerThreadgroup:MTLSizeMake(1u, 1u, 1u)];
    [comp_enc barrierAfterEncoderStages:MTLStageDispatch
                    beforeEncoderStages:MTLStageDispatch
                      visibilityOptions:MTL4VisibilityOptionDevice];
    st->stats.internal_barriers++;

    [st->icb_at[s] setAddress:(ind.gpuAddress + p->ind_byte_offset) atIndex:0];
    [st->icb_at[s] setAddress:st->icb_meta[s].gpuAddress atIndex:1];
    [st->icb_at[s] setAddress:st->icb_blk_cnt[s].gpuAddress atIndex:2];
    [st->icb_at[s] setAddress:(icb_pc_gpu + 48ull) atIndex:3];
    [comp_enc setComputePipelineState:st->cpso_count];
    [comp_enc setArgumentTable:st->icb_at[s]];
    [comp_enc dispatchThreadgroupsWithIndirectBuffer:(st->icb_scan_disp[s].gpuAddress + (uint64_t)ei * 16ull)
                               threadsPerThreadgroup:MTLSizeMake(CORE_ICB_COMPACT_TG, 1u, 1u)];
    [comp_enc barrierAfterEncoderStages:MTLStageDispatch
                    beforeEncoderStages:MTLStageDispatch
                      visibilityOptions:MTL4VisibilityOptionDevice];
    st->stats.internal_barriers++;

    core_icb_entry_t *ent = &st->entries[s][st->entry_cnt[s]++];
    icb_init_entry(ent, ind_id, ib_id, p, prim, stride, ei);
    if (want_plain) {
        icb_encode_plain(st, s, comp_enc, p, ind, ib, ei, icb_pc_cpu, icb_pc_gpu, ent);
    }
    if (did_slot < max_buf_binds && did_slot < 31u) {
        icb_encode_did(st, s, mem_lane, comp_enc, p, ind, ib, ei, icb_pc_gpu, want_plain,
                       did_slot, at_buf_valid, at_buf_addr, max_buf_binds, ent);
    }
    return 1;
}

int core_cmd_icb_encode_prepass(core_cmd_icb_t *st, uint32_t s,
                                core_res_staging_lane_t *mem_lane,
                                id<MTL4ComputeCommandEncoder> comp_enc,
                                bs_buf_id ind_id, bs_buf_id ib_id,
                                const bs_core_draw_indirect_t *p,
                                id<MTLBuffer> ind, id<MTLBuffer> ib,
                                uint64_t cnt_addr, int has_cnt,
                                int want_plain, uint32_t did_slot,
                                uint32_t at_buf_valid, const uint64_t *at_buf_addr,
                                uint32_t max_buf_binds) {
    if (!st || !p || !ind || !comp_enc || s >= CORE_ICB_MAX_IN_FLIGHT) return 0;
    uint32_t lim = (max_buf_binds < 31u) ? max_buf_binds : 31u;
    int want_did = (did_slot < lim && at_buf_addr != NULL) ? 1 : 0;
    uint32_t min_draws  = has_cnt ? 1u : 16u;
    uint32_t min_stride = (ib != nil) ? 20u : 16u;
    uint32_t stride     = p->stride ? p->stride : min_stride;
    if (p->draw_count < min_draws || stride < min_stride || (stride & 3u) != 0u) return 0;
    if (!icb_ensure(st, s, p->draw_count)) return 0;
    if (st->entry_cnt[s] >= CORE_ICB_MAX_ENTRIES) {
        st->stats.miss_cap++;
        return 0;
    }
    if (want_did) (void)icb_did_ensure(st);

    if (p->ind_byte_offset >= ind.length) return 0;
    NSUInteger ind_avail = ind.length - p->ind_byte_offset;
    uint32_t valid_cnt = 0u;
    if (ind_avail >= min_stride) {
        uint64_t max_fit = 1ull + ((uint64_t)(ind_avail - min_stride) / (uint64_t)stride);
        valid_cnt = (max_fit < (uint64_t)p->draw_count) ? (uint32_t)max_fit : p->draw_count;
    }

    uint32_t ei   = st->entry_cnt[s];
    uint32_t prim = p->prim_type & 7u;
    if (!has_cnt && cnt_addr == 0ull) cnt_addr = st->icb_cur_buf[s].gpuAddress;

    icb_maybe_reset_cursors(st, s, mem_lane, comp_enc, want_plain, want_did);

    if (p->draw_count <= CORE_ICB_FUSED_MAX_DRAWS) {
        uint32_t fused_flags = prim |
                               ((ib != nil && p->index_type == BS_CORE_INDEX_U32) ? 8u : 0u) |
                               (has_cnt ? 16u : 0u);
        core_icb_entry_t *ent = &st->entries[s][st->entry_cnt[s]++];
        icb_init_entry(ent, ind_id, ib_id, p, prim, stride, ei);
        if (want_plain) {
            icb_encode_fused_plain(st, s, mem_lane, comp_enc, p, ind, ib,
                                   cnt_addr, valid_cnt, stride, ei, fused_flags, ent);
        }
        if (want_did) {
            icb_encode_fused_did(st, s, mem_lane, comp_enc, p, ind, ib,
                                 cnt_addr, valid_cnt, stride, ei, fused_flags,
                                 did_slot, at_buf_valid, at_buf_addr, max_buf_binds, ent);
        }
        st->stats.fused_batches++;
        return 1;
    }
    return icb_encode_large_prepass(st, s, mem_lane, comp_enc, ind_id, ib_id, p, ind, ib, cnt_addr,
                                    has_cnt, valid_cnt, prim, stride, ei, want_plain, did_slot,
                                    at_buf_valid, at_buf_addr, max_buf_binds);
}

/* ============================================================================
 * Render-Pass ICB Execution & Stats
 * ============================================================================ */

static int icb_entry_matches(const core_icb_entry_t *ent, bs_buf_id ind_id, bs_buf_id ib_id,
                             const bs_core_draw_indirect_t *p,
                             uint32_t prim, uint32_t stride) {
    return (ent->prim_type == prim &&
            ent->index_type == p->index_type &&
            ent->ib_raw == ib_id.raw &&
            ent->ib_byte_offset == p->ib_byte_offset &&
            ent->ind_raw == ind_id.raw &&
            ent->ind_byte_offset == p->ind_byte_offset &&
            ent->draw_count == p->draw_count &&
            ent->stride == stride) ? 1 : 0;
}

static int icb_try_exec_did(core_cmd_icb_t *st, uint32_t s,
                            id<MTL4RenderCommandEncoder> render_enc,
                            bs_buf_id ind_id, bs_buf_id ib_id,
                            const bs_core_draw_indirect_t *p,
                            uint32_t prim, uint32_t stride, uint32_t pso_did_slot,
                            uint32_t at_buf_valid, const uint64_t *at_buf_addr,
                            uint32_t max_buf_binds,
                            int *out_arg_table_dirty) {
    uint32_t lim        = (max_buf_binds < 31u) ? max_buf_binds : 31u;
    uint32_t lim_mask   = (lim >= 31u) ? 0x7FFFFFFFu : ((1u << lim) - 1u);
    uint64_t guard_addr = core_resource_guard_buf_addr(st->res);
    uint32_t cur_mask   = at_buf_valid & lim_mask & ~(1u << pso_did_slot);
    int saw_geom_ent = 0, saw_mask_ok = 0;
    for (uint32_t ei = 0u; ei < st->entry_cnt[s]; ei++) {
        core_icb_entry_t *ent = &st->entries[s][ei];
        if (!ent->did_valid || ent->used || ent->did_slot != pso_did_slot ||
            !icb_entry_matches(ent, ind_id, ib_id, p, prim, stride)) continue;
        saw_geom_ent = 1;
        uint32_t diff_cur = cur_mask & ~ent->did_buf_mask;
        uint32_t diff_ent = ent->did_buf_mask & ~cur_mask;
        int mask_ok = 1;
        while (diff_cur != 0u) {
            uint32_t bi = (uint32_t)__builtin_ctz(diff_cur);
            diff_cur &= (diff_cur - 1u);
            if (at_buf_addr[bi] != guard_addr) { mask_ok = 0; break; }
        }
        while (mask_ok && diff_ent != 0u) {
            uint32_t bi = (uint32_t)__builtin_ctz(diff_ent);
            diff_ent &= (diff_ent - 1u);
            if (ent->did_buf_addr[bi] != guard_addr) { mask_ok = 0; break; }
        }
        if (!mask_ok) continue;
        saw_mask_ok = 1;
        int bufs_match = 1;
        uint32_t m = cur_mask & ent->did_buf_mask;
        while (m != 0u) {
            uint32_t bi = (uint32_t)__builtin_ctz(m);
            m &= (m - 1u);
            if (ent->did_buf_addr[bi] != at_buf_addr[bi]) {
                bufs_match = 0;
                break;
            }
        }
        if (bufs_match) {
            ent->used = 1u;
            [render_enc executeCommandsInBuffer:st->did_icb[s]
                                 indirectBuffer:(st->did_ranges[s].gpuAddress + (uint64_t)ent->did_entry_idx * 8ull)];
            if (out_arg_table_dirty) *out_arg_table_dirty = 1;
            st->pass_used = 1u;
            st->stats.did_exec_batches++;
            st->stats.did_exec_draws += p->draw_count;
            return 1;
        }
    }
    if (!saw_geom_ent) st->stats.did_miss_noent++;
    else if (!saw_mask_ok) st->stats.did_miss_mask++;
    else st->stats.did_miss_addr++;
    return 0;
}

int core_cmd_icb_try_execute(core_cmd_icb_t *st, uint32_t s,
                             id<MTL4RenderCommandEncoder> render_enc,
                             bs_buf_id ind_id, bs_buf_id ib_id,
                             const bs_core_draw_indirect_t *p,
                             uint32_t pso_did_slot, int pso_supports_icb, int pso_uses_disc_ts,
                             uint32_t at_buf_valid, const uint64_t *at_buf_addr,
                             uint32_t max_buf_binds,
                             core_cmd_icb_bind_args_fn bind_args_cb, void *bind_args_ctx,
                             int *out_arg_table_dirty) {
    if (out_arg_table_dirty) *out_arg_table_dirty = 0;
    uint32_t min_draws = (p && (p->prim_type & BS_CORE_DRAW_IND_HAS_COUNT_BIT) != 0u) ? 1u : 16u;
    if (!st || !p || p->draw_count < min_draws || s >= CORE_ICB_MAX_IN_FLIGHT) return 0;
    if (!pso_supports_icb) { st->stats.miss_no_icb++; return 0; }
    uint32_t lim = (max_buf_binds < 31u) ? max_buf_binds : 31u;
    if (pso_did_slot != BS_CORE_SLOT_UNSET && pso_did_slot >= lim) {
        st->stats.did_miss_noent++;
        return 0;
    }
    int uses_draw_id = (pso_did_slot < lim) ? 1 : 0;
    if (!st->inited) {
        if (uses_draw_id) st->stats.did_miss_noent++;
        else st->stats.plain_miss_noent++;
        return 0;
    }

    uint32_t prim   = p->prim_type & 7u;
    uint32_t stride = p->stride ? p->stride : (BS_BUF_ID_IS_VALID(ib_id) ? 20u : 16u);
    if (!uses_draw_id) {
        for (uint32_t ei = 0u; ei < st->entry_cnt[s]; ei++) {
            core_icb_entry_t *ent = &st->entries[s][ei];
            if (ent->plain_valid && !ent->used && icb_entry_matches(ent, ind_id, ib_id, p, prim, stride)) {
                ent->used = 1u;
                if (bind_args_cb) bind_args_cb(bind_args_ctx);
                [render_enc executeCommandsInBuffer:st->icb[s]
                                     indirectBuffer:(st->icb_ranges[s].gpuAddress + (uint64_t)ent->icb_entry_idx * 8ull)];
                st->pass_used = 1u;
                st->stats.exec_batches++;
                st->stats.exec_draws += p->draw_count;
                return 1;
            }
        }
        st->stats.plain_miss_noent++;
        return 0;
    }

    if (!st->did_inited || !at_buf_addr) { st->stats.did_miss_noent++; return 0; }
    if (pso_uses_disc_ts) { st->stats.did_miss_ts++; return 0; }
    return icb_try_exec_did(st, s, render_enc, ind_id, ib_id, p, prim, stride, pso_did_slot,
                            at_buf_valid, at_buf_addr, max_buf_binds, out_arg_table_dirty);
}

void core_cmd_icb_note_cpu_fallback(core_cmd_icb_t *st, uint32_t draw_count) {
    if (!st || draw_count < 16u) return;
    st->stats.cpu_batches++;
    st->stats.cpu_draws += draw_count;
}

static void icb_clamp_adv(size_t *p_off, size_t lim, int w) {
    if (w <= 0 || *p_off >= lim) return;
    size_t rem = lim - *p_off;
    *p_off += ((size_t)w < rem) ? (size_t)w : (rem - 1u);
}

void core_cmd_icb_format_stats(const core_cmd_icb_t *st, uint32_t done_slot, char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    buf[0] = '\0';
    if (!st) return;
    size_t pos = 0u;
    size_t miss_reserve = (st->stats.cpu_batches > 0ull) ? 96u : 0u;
    if (st->inited && done_slot < CORE_ICB_MAX_IN_FLIGHT && st->entry_cnt[done_slot] > 0u &&
        cap > miss_reserve + 24u) {
        const uint32_t *prng = (const uint32_t *)core_resource_buf_contents(st->icb_ranges[done_slot]);
        const uint32_t *drng = st->did_inited
                                   ? (const uint32_t *)core_resource_buf_contents(st->did_ranges[done_slot]) : NULL;
        size_t list_lim = cap - miss_reserve;
        icb_clamp_adv(&pos, list_lim, snprintf(buf + pos, list_lim - pos, " icb=["));
        uint32_t nent = st->entry_cnt[done_slot];
        uint32_t shown = 0u;
        for (uint32_t k = 0u; k < nent && pos + 24u < list_lim; k++) {
            const core_icb_entry_t *ent = &st->entries[done_slot][k];
            uint32_t live = 0u;
            if (ent->plain_valid && prng) live = prng[ent->icb_entry_idx * 2u + 1u];
            else if (ent->did_valid && drng) live = drng[ent->did_entry_idx * 2u + 1u];
            icb_clamp_adv(&pos, list_lim, snprintf(buf + pos, list_lim - pos, "%s%u/%u",
                                                   (k > 0u) ? "," : "", live, ent->draw_count));
            shown++;
        }
        if (shown < nent && pos + 12u < list_lim) {
            icb_clamp_adv(&pos, list_lim, snprintf(buf + pos, list_lim - pos, ",+%u", nent - shown));
        }
        if (pos + 2u < list_lim) { buf[pos++] = ']'; buf[pos] = '\0'; }
    }
    if (st->stats.fused_batches > 0ull && pos + 20u < cap) {
        icb_clamp_adv(&pos, cap, snprintf(buf + pos, cap - pos, " fused=%llu",
                                          (unsigned long long)st->stats.fused_batches));
    }
    if (st->stats.cpu_batches > 0ull && pos + 24u < cap) {
        (void)snprintf(buf + pos, cap - pos,
                       " icb_miss=noicb:%llu/cap:%llu/ts:%llu/mask:%llu/addr:%llu/noent:%llu",
                       (unsigned long long)st->stats.miss_no_icb,
                       (unsigned long long)st->stats.miss_cap,
                       (unsigned long long)st->stats.did_miss_ts,
                       (unsigned long long)st->stats.did_miss_mask,
                       (unsigned long long)st->stats.did_miss_addr,
                       (unsigned long long)(st->stats.did_miss_noent + st->stats.plain_miss_noent));
    }
}

void core_cmd_icb_get_stats(const core_cmd_icb_t *st, bs_core_icb_stats_t *out) {
    if (!out) return;
    if (!st) { (void)bs_mem_zero(NULL, out, sizeof(*out)); return; }
    (void)bs_mem_copy(NULL, out, sizeof(*out), &st->stats, sizeof(st->stats));
}
