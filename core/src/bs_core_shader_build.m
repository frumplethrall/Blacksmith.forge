/*
 * Blacksmith/core/src/bs_core_shader_build.m
 * Core Lane 3 (core_shader, Layer 3.0c): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Owns MTL4Compiler, MTL4Archive / MTL4PipelineDataSetSerializer shard cache,
 * Metal 4 Render/Mesh/Compute pipeline & function descriptor builders, AIR
 * library loading, archive key hashing, CPU topology detection, and MTLLogState.
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#import <dispatch/dispatch.h>
#include "bs_bellows_lock.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CORE_MAX_PSO_SHARDS       256
#define CORE_SHARD_WORDS          ((CORE_MAX_PSO_SHARDS + 63) / 64)
#define CORE_CACHE_EXT_LEN        9u
#define CORE_MIN_SHARD_BYTES      4096
#define CORE_SMALL_SHARD_BYTES    262144ull
#define CORE_PRUNE_TRIGGER_SHARDS 80u
#define CORE_PRUNE_TARGET_SHARDS  64u
#define CORE_PRUNE_TINY_BYTES     131072ull

@interface CoreShaderLogGate : NSObject {
@public
    bs_lock_t               lock;
    bs_waitword_t           drain_ww;
    uint32_t                inflight;
    int                     stopped;
    bs_core_shader_log_fn_t cb;
    void                   *ctx;
}
@end

@implementation CoreShaderLogGate
@end

static int sh_log_gate_drained_pred(void *p) {
    CoreShaderLogGate *g = (CoreShaderLogGate *)p;
    bs_lock_lock(&g->lock);
    int done = (g->inflight == 0u) ? 1 : 0;
    bs_lock_unlock(&g->lock);
    return done;
}

static void sh_log_gate_drain(CoreShaderLogGate *g) {
    if (!g) return;
    (void)bs_waitword_wait(&g->drain_ww, sh_log_gate_drained_pred, g, BS_FUTEX_INFINITE);
}

struct core_shader_build {
    id<MTL4Compiler>                  compiler;
    id<MTL4PipelineDataSetSerializer> pso_serializer;
    id<MTL4Archive>                   pso_archive;
    MTL4CompilerTaskOptions          *pso_lookup_opts;
    bs_lock_t                         shard_lock;
    uint32_t                          flush_seq;
    uint64_t                          claimed_shards[CORE_SHARD_WORDS];
    char                              cache_path[PATH_MAX];
    uint32_t                          shards_loaded;
    uint32_t                          shards_retired;

    bs_lock_t                    log_state_lock;
    id<MTLLogState>                   log_state;
    CoreShaderLogGate                *log_gate;
    int                               has_log_state;
};

static const MTLDataType kSpecTypeMap[10] = {
    MTLDataTypeNone,   /* 0 */
    MTLDataTypeBool,   /* 1: BS_CORE_SPEC_BOOL */
    MTLDataTypeChar,   /* 2: BS_CORE_SPEC_INT8 */
    MTLDataTypeUChar,  /* 3: BS_CORE_SPEC_UINT8 */
    MTLDataTypeShort,  /* 4: BS_CORE_SPEC_INT16 */
    MTLDataTypeUShort, /* 5: BS_CORE_SPEC_UINT16 */
    MTLDataTypeInt,    /* 6: BS_CORE_SPEC_INT32 */
    MTLDataTypeUInt,   /* 7: BS_CORE_SPEC_UINT32 */
    MTLDataTypeHalf,   /* 8: BS_CORE_SPEC_HALF */
    MTLDataTypeFloat,  /* 9: BS_CORE_SPEC_FLOAT */
};
static_assert(BS_CORE_SPEC_BOOL == 1u && BS_CORE_SPEC_FLOAT == 9u,
              "kSpecTypeMap index check");

static const MTLLogLevel kLogLevelMap[6] = {
    MTLLogLevelInfo,   /* 0 */
    MTLLogLevelDebug,  /* 1: BS_CORE_LOG_DEBUG */
    MTLLogLevelInfo,   /* 2: BS_CORE_LOG_INFO */
    MTLLogLevelNotice, /* 3: BS_CORE_LOG_NOTICE */
    MTLLogLevelError,  /* 4: BS_CORE_LOG_ERROR */
    MTLLogLevelFault,  /* 5: BS_CORE_LOG_FAULT */
};
static_assert(BS_CORE_LOG_DEBUG == 1u && BS_CORE_LOG_FAULT == 5u,
              "kLogLevelMap index check");

static int core_has_archive_magic(const unsigned char m[4]) {
    int is_mtlb = (m[0] == 'M' && m[1] == 'T' && m[2] == 'L' && m[3] == 'B');
    int is_fat  = (m[0] == 0xCBu && m[1] == 0xFEu && m[2] == 0xBAu && m[3] == 0xBEu);
    return (is_mtlb || is_fat) ? 1 : 0;
}

static NSString *core_cache_stem(NSString *path) {
    return [path hasSuffix:@".metallib"]
             ? [path substringToIndex:(path.length - CORE_CACHE_EXT_LEN)]
             : path;
}

static uint32_t core_sync_pso_cache_epoch(const char *cache_path, uint32_t want_epoch) {
    if (!cache_path || !cache_path[0] || want_epoch == 0u) return 0u;
    NSString *basePath = [NSString stringWithUTF8String:cache_path];
    if (!basePath || basePath.length == 0) return 0u;
    NSString *epochPath = [NSString stringWithFormat:@"%@.epoch", basePath];
    int matched = 0;
    char buf[32];
    size_t n = bs_os_read_prefix(epochPath.UTF8String, buf, sizeof(buf) - 1u);
    if (n > 0u) {
        buf[n] = '\0';
        char *end = NULL;
        unsigned long parsed = strtoul(buf, &end, 10);
        if (end && end != buf && parsed == (unsigned long)want_epoch) matched = 1;
    }
    if (matched) return 0u;
    NSString *stem = core_cache_stem(basePath);
    uint32_t retired = 0u;
    if (bs_os_unlink(basePath.UTF8String) == 0) retired++;
    for (int k = 1; k <= CORE_MAX_PSO_SHARDS; k++) {
        NSString *cand = [NSString stringWithFormat:@"%@.%d.metallib", stem, k];
        if (bs_os_unlink(cand.UTF8String) == 0) retired++;
    }
    char ebuf[32];
    int en = snprintf(ebuf, sizeof(ebuf), "%u\n", want_epoch);
    if (en > 0 && (size_t)en < sizeof(ebuf)) {
        (void)bs_os_write_file_atomic(epochPath.UTF8String, ebuf, (size_t)en);
    }
    return retired;
}

struct core_shard_cand {
    NSString *path;
    uint64_t  size;
    int64_t   mtime;
};

static uint32_t core_load_pso_archives(id<MTLDevice> dev, const char *cache_path,
                                       core_shader_build_t *b, bs_nibbler_t *nibbler) {
    if (!cache_path || !cache_path[0]) return 0u;
    NSString *basePath = [NSString stringWithUTF8String:cache_path];
    if (!basePath || basePath.length == 0) return 0u;
    struct core_shard_cand cands[CORE_MAX_PSO_SHARDS + 1];
    uint32_t cand_cnt = 0u;
    NSString *stem = core_cache_stem(basePath);
    for (int k = 0; k <= CORE_MAX_PSO_SHARDS; k++) {
        NSString *cand = (k == 0) ? basePath : [NSString stringWithFormat:@"%@.%d.metallib", stem, k];
        bs_os_stat_t cst;
        if (bs_os_stat(cand.UTF8String, &cst) != 0 || cst.byte_size < 4ull) continue;
        unsigned char magic[4] = { 0, 0, 0, 0 };
        size_t mrd = bs_os_read_prefix(cand.UTF8String, magic, 4u);
        if (mrd == 4u && core_has_archive_magic(magic)) {
            cands[cand_cnt].path  = cand;
            cands[cand_cnt].size  = cst.byte_size;
            cands[cand_cnt].mtime = cst.mtime_sec;
            cand_cnt++;
        }
    }
    for (uint32_t i = 1u; i < cand_cnt; i++) {
        struct core_shard_cand key = cands[i];
        uint32_t j = i;
        while (j > 0u) {
            const struct core_shard_cand *p = &cands[j - 1u];
            int better = (key.size != p->size) ? (key.size > p->size) : (key.mtime > p->mtime);
            if (!better) break;
            cands[j] = cands[j - 1u];
            j--;
        }
        cands[j] = key;
    }
    NSMutableArray<id<MTL4Archive>> *archives = [NSMutableArray array];
    for (uint32_t i = 0u; i < cand_cnt; i++) {
        NSError *aerr = nil;
        id<MTL4Archive> arch = [dev newArchiveWithURL:[NSURL fileURLWithPath:cands[i].path] error:&aerr];
        if (arch) {
            [archives addObject:arch];
            [arch release];
        } else {
            bs_nibbler_fault(nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                             "pso_archive_load_fail", __func__, i, 0u,
                             BS_NIB_FMT_I32, "err_code", (uint32_t)(aerr ? aerr.code : 0));
        }
    }
    if (archives.count > 0) {
        b->pso_archive     = [archives[0] retain];
        b->pso_lookup_opts = [[MTL4CompilerTaskOptions alloc] init];
        b->pso_lookup_opts.lookupArchives = archives;
    }
    return (uint32_t)archives.count;
}

/* ============================================================================
 * Lifecycle (core_shader_build_create / destroy)
 * ============================================================================ */

core_shader_build_t *core_shader_build_create(id<MTLDevice> device,
                                              bs_nibbler_t *nibbler,
                                              const core_shader_cfg_t *cfg) {
    if (!device) return NULL;
    core_shader_build_t *b = (core_shader_build_t *)bs_mem_host_calloc(
        NULL, 1u, sizeof(struct core_shader_build));
    if (!b) return NULL;
    b->shard_lock     = (bs_lock_t)BS_LOCK_INIT;
    b->log_state_lock = (bs_lock_t)BS_LOCK_INIT;
    b->log_gate       = [[CoreShaderLogGate alloc] init];
    if (!b->log_gate) {
        bs_mem_host_free(NULL, b);
        return NULL;
    }
    b->log_gate->lock     = (bs_lock_t)BS_LOCK_INIT;
    b->log_gate->drain_ww = (bs_waitword_t)BS_WAITWORD_INIT;
    b->log_gate->inflight = 0u;
    b->log_gate->stopped  = 0;

    if (cfg && cfg->pso_cache_path && cfg->pso_cache_path[0]) {
        size_t len = strlen(cfg->pso_cache_path);
        if (len < sizeof(b->cache_path)) {
            (void)bs_mem_copy(NULL, b->cache_path, sizeof(b->cache_path),
                              cfg->pso_cache_path, len + 1u);
        }
    }

    @autoreleasepool {
        MTL4CompilerDescriptor *cd = [[MTL4CompilerDescriptor alloc] init];
        cd.label = @"bs.core.compiler";
        NSError *err = nil;
        if (b->cache_path[0]) {
            uint32_t epoch = cfg ? cfg->pso_cache_epoch : 0u;
            uint32_t retired = core_sync_pso_cache_epoch(b->cache_path, epoch);
            __atomic_store_n(&b->shards_retired, retired, __ATOMIC_RELEASE);
            if (retired > 0u && nibbler) {
                bs_nibbler_fault(nibbler, "core.cache", BS_NIB_LEVEL_INFO,
                                 "pso_cache_epoch_retire", __func__,
                                 retired, epoch, BS_NIB_FMT_U32, "retired_shards", retired);
            }
            uint32_t loaded = core_load_pso_archives(device, b->cache_path, b, nibbler);
            __atomic_store_n(&b->shards_loaded, loaded, __ATOMIC_RELEASE);
            if (nibbler) {
                bs_nibbler_fault(nibbler, "core.cache", BS_NIB_LEVEL_INFO,
                                 "pso_cache_open", __func__,
                                 loaded, epoch, BS_NIB_FMT_U32, "shards", loaded);
            }
            MTL4PipelineDataSetSerializerDescriptor *sd =
                [[MTL4PipelineDataSetSerializerDescriptor alloc] init];
            sd.configuration = MTL4PipelineDataSetSerializerConfigurationCaptureBinaries;
            b->pso_serializer = [device newPipelineDataSetSerializerWithDescriptor:sd];
            [sd release];
            if (b->pso_serializer) cd.pipelineDataSetSerializer = b->pso_serializer;
        }
        b->compiler = [device newCompilerWithDescriptor:cd error:&err];
        [cd release];
        if (!b->compiler) {
            bs_nibbler_fault(nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                             "compiler_create_fail", __func__, 0u, 0u,
                             BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            core_shader_build_destroy(b);
            return NULL;
        }
    }
    return b;
}

void core_shader_build_destroy(core_shader_build_t *b) {
    if (!b) return;
    @autoreleasepool {
        if (b->log_gate) {
            bs_lock_lock(&b->log_gate->lock);
            b->log_gate->stopped = 1;
            b->log_gate->cb      = NULL;
            b->log_gate->ctx     = NULL;
            bs_lock_unlock(&b->log_gate->lock);
            sh_log_gate_drain(b->log_gate);
        }
        bs_lock_lock(&b->log_state_lock);
        id<MTLLogState> old_ls = b->log_state;
        b->log_state = nil;
        __atomic_store_n(&b->has_log_state, 0, __ATOMIC_RELEASE);
        bs_lock_unlock(&b->log_state_lock);
        [old_ls release];

        [b->log_gate release];
        b->log_gate = nil;
        [b->compiler release];
        b->compiler = nil;
        [b->pso_lookup_opts release];
        b->pso_lookup_opts = nil;
        [b->pso_archive release];
        b->pso_archive = nil;
        [b->pso_serializer release];
        b->pso_serializer = nil;
    }
    bs_mem_host_free(NULL, b);
}

/* ============================================================================
 * Accessors, Archive Lookups, ICB Build & Serializer Flush / Prune
 * ============================================================================ */

id<MTL4Compiler> NS_RETURNS_NOT_RETAINED core_shader_compiler(const bs_core_shader_t *sh) {
    return (sh && sh->build) ? sh->build->compiler : nil;
}

MTL4CompilerTaskOptions *NS_RETURNS_NOT_RETAINED core_shader_lookup_opts(const bs_core_shader_t *sh) {
    return (sh && sh->build) ? sh->build->pso_lookup_opts : nil;
}

id<MTLLogState> NS_RETURNS_RETAINED core_shader_copy_log_state(const bs_core_shader_t *sh) {
    if (!sh || !sh->build) return nil;
    core_shader_build_t *b = sh->build;
    bs_lock_lock(&b->log_state_lock);
    id<MTLLogState> ls = b->log_state ? [b->log_state retain] : nil;
    bs_lock_unlock(&b->log_state_lock);
    return ls;
}

int core_shader_has_log_state(const bs_core_shader_t *sh) {
    return (sh && sh->build && __atomic_load_n(&sh->build->has_log_state, __ATOMIC_ACQUIRE)) ? 1 : 0;
}

const char *core_shader_cache_path(const bs_core_shader_t *sh) {
    return (sh && sh->build && sh->build->cache_path[0]) ? sh->build->cache_path : NULL;
}

int core_shader_has_archive(const bs_core_shader_t *sh) {
    return (sh && sh->build && sh->build->pso_archive != nil) ? 1 : 0;
}

void core_shader_build_fill_stats(const core_shader_build_t *b, bs_core_shader_build_stats_t *out) {
    if (!out) return;
    out->archive_shards_loaded  = b ? __atomic_load_n(&b->shards_loaded, __ATOMIC_ACQUIRE) : 0u;
    out->archive_shards_retired = b ? __atomic_load_n(&b->shards_retired, __ATOMIC_ACQUIRE) : 0u;
}

static NSArray<id<MTL4Archive>> *core_loaded_archives(const bs_core_shader_t *sh) {
    return (sh && sh->build && sh->build->pso_lookup_opts)
        ? sh->build->pso_lookup_opts.lookupArchives : nil;
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_lookup_render(
    const bs_core_shader_t *sh, MTL4PipelineDescriptor *desc) {
    NSArray<id<MTL4Archive>> *arcs = core_loaded_archives(sh);
    if (!arcs || !desc) return nil;
    for (id<MTL4Archive> arch in arcs) {
        NSError *aerr = nil;
        id<MTLRenderPipelineState> pso = [arch newRenderPipelineStateWithDescriptor:desc error:&aerr];
        if (pso) return pso;
        if (desc.options) {
            MTL4PipelineOptions *saved = [desc.options retain];
            desc.options = nil;
            pso = [arch newRenderPipelineStateWithDescriptor:desc error:&aerr];
            desc.options = saved;
            [saved release];
            if (pso) return pso;
        }
    }
    return nil;
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_lookup_render_icb(
    const bs_core_shader_t *sh, MTL4RenderPipelineDescriptor *rpd) {
    if (!rpd || !core_shader_has_archive(sh)) return nil;
    id<MTLRenderPipelineState> pso = core_shader_lookup_render(sh, rpd);
    if (pso) return pso;
    if (rpd.supportIndirectCommandBuffers == MTL4IndirectCommandBufferSupportStateEnabled) {
        rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateDisabled;
        pso = core_shader_lookup_render(sh, rpd);
        if (pso) return pso;
        rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateEnabled;
    }
    return nil;
}

int core_shader_err_is_xpc_crash(NSError *err) {
    if (!err) return 0;
    if (err.code == (NSInteger)MTLLibraryErrorInternal) return 1;
    NSString *desc = err.localizedDescription;
    return (desc && [desc containsString:@"XPC_ERROR_CONNECTION_INTERRUPTED"]) ? 1 : 0;
}

static id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_pso_build_render_impl(
    id<MTL4Compiler> compiler, MTL4RenderPipelineDescriptor *rpd,
    MTL4CompilerTaskOptions *opts, int try_icb, NSError **out_err,
    bs_core_pso_icb_timing_t *timing) {
    if (!compiler || !rpd) return nil;
    if (!try_icb) {
        rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateDisabled;
    }
    double t0 = timing ? core_sync_mono_ms() : -1.0;
    NSError *err = nil;
    id<MTLRenderPipelineState> pso = [compiler newRenderPipelineStateWithDescriptor:rpd
                                                                compilerTaskOptions:opts
                                                                              error:&err];
    double t1 = timing ? core_sync_mono_ms() : -1.0;
    double t_retry = -1.0;
    if (!pso && !core_shader_err_is_xpc_crash(err) &&
        rpd.supportIndirectCommandBuffers == MTL4IndirectCommandBufferSupportStateEnabled) {
        if (timing && timing->log_first_err && err) {
            bs_nibbler_fault(timing->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                             "pso_icb_first_attempt_err", __func__, timing->log_slot, 0u,
                             BS_NIB_FMT_I32, "err_code", (uint32_t)err.code);
        }
        rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateDisabled;
        err = nil;
        pso = [compiler newRenderPipelineStateWithDescriptor:rpd
                                         compilerTaskOptions:opts
                                                       error:&err];
        if (timing) t_retry = core_sync_mono_ms();
    }
    if (timing) {
        timing->t_start_ms = t0;
        timing->first_ms   = (t0 >= 0.0) ? (t1 - t0) : 0.0;
        timing->retry_ms   = (t_retry >= 0.0) ? (t_retry - t1) : 0.0;
    }
    if (out_err) *out_err = err;
    return pso;
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_build_render_icb(
    const bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    MTL4RenderPipelineDescriptor *rpd, NSError **out_err,
    bs_core_pso_icb_timing_t *timing) {
    return core_pso_build_render_impl(compiler, rpd, core_shader_lookup_opts(sh), 1, out_err, timing);
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_build_render_icb_cold(
    id<MTL4Compiler> compiler, MTL4RenderPipelineDescriptor *rpd,
    int try_icb, NSError **out_err, bs_core_pso_icb_timing_t *timing) {
    return core_pso_build_render_impl(compiler, rpd, nil, try_icb, out_err, timing);
}

id<MTLComputePipelineState> NS_RETURNS_RETAINED core_shader_lookup_compute(
    const bs_core_shader_t *sh, MTL4ComputePipelineDescriptor *cpd) {
    NSArray<id<MTL4Archive>> *arcs = core_loaded_archives(sh);
    if (!arcs || !cpd) return nil;
    for (id<MTL4Archive> arch in arcs) {
        NSError *aerr = nil;
        id<MTLComputePipelineState> pso = [arch newComputePipelineStateWithDescriptor:cpd error:&aerr];
        if (pso) return pso;
        if (cpd.options) {
            MTL4PipelineOptions *saved = [cpd.options retain];
            cpd.options = nil;
            pso = [arch newComputePipelineStateWithDescriptor:cpd error:&aerr];
            cpd.options = saved;
            [saved release];
            if (pso) return pso;
        }
    }
    return nil;
}

void core_shader_release_archive(bs_core_shader_t *sh) {
    if (!sh || !sh->build) return;
    @autoreleasepool {
        [sh->build->pso_lookup_opts release];
        sh->build->pso_lookup_opts = nil;
        [sh->build->pso_archive release];
        sh->build->pso_archive = nil;
    }
}

static int core_shard_is_claimed(const uint64_t bits[CORE_SHARD_WORDS], int k) {
    if (k < 1 || k > CORE_MAX_PSO_SHARDS) return 1;
    uint32_t idx = (uint32_t)(k - 1);
    return ((bits[idx >> 6] & (1ull << (idx & 63u))) != 0ull) ? 1 : 0;
}

static void core_shard_mark_claimed(uint64_t bits[CORE_SHARD_WORDS], int k) {
    if (k < 1 || k > CORE_MAX_PSO_SHARDS) return;
    uint32_t idx = (uint32_t)(k - 1);
    bits[idx >> 6] |= (1ull << (idx & 63u));
}

static int core_pick_shard_slot(NSString *stem, uint64_t new_size,
                                uint64_t claimed[CORE_SHARD_WORDS]) {
    int empty_k = -1, replace_k = -1, oldest_k = -1;
    uint64_t smallest_sz = UINT64_MAX, oldest_sz = UINT64_MAX;
    int64_t oldest_mtime = INT64_MAX;

    for (int k = 1; k <= CORE_MAX_PSO_SHARDS; k++) {
        if (core_shard_is_claimed(claimed, k)) continue;
        NSString *cand = [NSString stringWithFormat:@"%@.%d.metallib", stem, k];
        bs_os_stat_t cst;
        if (bs_os_stat(cand.UTF8String, &cst) != 0) { empty_k = k; break; }
        uint64_t csz = cst.byte_size;
        if ((csz < CORE_SMALL_SHARD_BYTES || csz < new_size) && csz < smallest_sz) {
            smallest_sz = csz;
            replace_k = k;
        }
        if (cst.mtime_sec < oldest_mtime || (cst.mtime_sec == oldest_mtime && csz < oldest_sz)) {
            oldest_mtime = cst.mtime_sec;
            oldest_sz    = csz;
            oldest_k     = k;
        }
    }
    int best_k = (empty_k >= 1) ? empty_k : ((replace_k >= 1) ? replace_k : oldest_k);
    if (best_k >= 1) core_shard_mark_claimed(claimed, best_k);
    return best_k;
}

int core_shader_flush_serializer(bs_core_shader_t *sh, id<MTL4PipelineDataSetSerializer> ser) {
    const char *cache_path = core_shader_cache_path(sh);
    if (!cache_path || !sh->build || !ser) return 0;
    @autoreleasepool {
        NSString *dstPath = [NSString stringWithUTF8String:cache_path];
        if (!dstPath || dstPath.length == 0) return 0;
        NSString *stem    = core_cache_stem(dstPath);
        uint32_t seq      = __atomic_fetch_add(&sh->build->flush_seq, 1u, __ATOMIC_RELAXED);
        NSString *tmpPath = [NSString stringWithFormat:@"%@.tmp.%u.%u", dstPath, bs_os_pid(), seq];
        NSURL *tmpUrl     = [NSURL fileURLWithPath:tmpPath];
        NSError *serr     = nil;
        if (![ser serializeAsArchiveAndFlushToURL:tmpUrl error:&serr]) {
            (void)bs_os_unlink(tmpPath.UTF8String);
            if (serr) {
                NSString *desc = [serr localizedDescription];
                if (!desc || ![desc containsString:@"Nothing to serialize"]) {
                    bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                     "pso_serializer_flush_fail", __func__, 0u, 0u,
                                     BS_NIB_FMT_I32, "err_code", (uint32_t)serr.code);
                }
            }
            return 0;
        }
        bs_os_stat_t tst;
        if (bs_os_stat(tmpPath.UTF8String, &tst) != 0 || tst.byte_size < (uint64_t)CORE_MIN_SHARD_BYTES) {
            (void)bs_os_unlink(tmpPath.UTF8String);
            return 0;
        }
        NSString *targetPath = nil;
        int renamed = 0;
        bs_lock_lock(&sh->build->shard_lock);
        bs_os_stat_t bst;
        if (bs_os_stat(dstPath.UTF8String, &bst) != 0) {
            targetPath = dstPath;
        } else {
            int best_k = core_pick_shard_slot(stem, tst.byte_size, sh->build->claimed_shards);
            if (best_k >= 1) targetPath = [NSString stringWithFormat:@"%@.%d.metallib", stem, best_k];
        }
        if (targetPath && bs_os_rename(tmpPath.UTF8String, targetPath.UTF8String) == 0) renamed = 1;
        bs_lock_unlock(&sh->build->shard_lock);
        if (renamed) return 1;
        (void)bs_os_unlink(tmpPath.UTF8String);
    }
    return 0;
}

int core_shader_flush_main_serializer(bs_core_shader_t *sh) {
    if (!sh || !sh->build || !sh->build->pso_serializer) return 0;
    return core_shader_flush_serializer(sh, sh->build->pso_serializer);
}

struct core_shard_info {
    uint64_t  sz;
    NSString *path;
};

void core_shader_prune_shards(bs_core_shader_t *sh) {
    const char *cache_path = core_shader_cache_path(sh);
    if (!cache_path) return;
    @autoreleasepool {
        NSString *dstPath = [NSString stringWithUTF8String:cache_path];
        if (!dstPath || dstPath.length == 0) return;
        NSString *stem = core_cache_stem(dstPath);
        struct core_shard_info tiny[CORE_MAX_PSO_SHARDS];
        uint32_t live_cnt = 0u, tiny_cnt = 0u;
        for (int k = 1; k <= CORE_MAX_PSO_SHARDS; k++) {
            NSString *cand = [NSString stringWithFormat:@"%@.%d.metallib", stem, k];
            bs_os_stat_t cst;
            if (bs_os_stat(cand.UTF8String, &cst) == 0) {
                live_cnt++;
                if (cst.byte_size < CORE_PRUNE_TINY_BYTES) {
                    tiny[tiny_cnt].sz   = cst.byte_size;
                    tiny[tiny_cnt].path = cand;
                    tiny_cnt++;
                }
            }
        }
        if (live_cnt >= CORE_PRUNE_TRIGGER_SHARDS) {
            for (uint32_t a = 0u; a < tiny_cnt; a++) {
                for (uint32_t b = a + 1u; b < tiny_cnt; b++) {
                    if (tiny[b].sz < tiny[a].sz) {
                        struct core_shard_info tmp = tiny[a];
                        tiny[a] = tiny[b];
                        tiny[b] = tmp;
                    }
                }
            }
            for (uint32_t ti = 0u; ti < tiny_cnt && live_cnt > CORE_PRUNE_TARGET_SHARDS; ti++) {
                if (bs_os_unlink(tiny[ti].path.UTF8String) == 0) live_cnt--;
            }
        }
    }
}

/* ============================================================================
 * Metal 4 Function & Pipeline Descriptor Builders + Precompiled AIR Loader
 * ============================================================================ */

MTL4FunctionDescriptor *NS_RETURNS_RETAINED core_shader_make_func_desc(
    bs_nibbler_t *nibbler, id<MTLLibrary> lib, const char *entry,
    const bs_core_spec_const_t *specs, uint32_t spec_cnt) {
    if (!lib || !entry || entry[0] == '\0') return nil;
    NSString *ename = [[NSString alloc] initWithUTF8String:entry];
    if (!ename || ![lib.functionNames containsObject:ename]) {
        bs_nibbler_fault(nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                         "func_not_found", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "lib_funcs", (uint32_t)lib.functionNames.count);
        [ename release];
        return nil;
    }
    MTL4LibraryFunctionDescriptor *lfd = [[MTL4LibraryFunctionDescriptor alloc] init];
    lfd.library = lib;
    lfd.name    = ename;
    [ename release];
    if (!specs || spec_cnt == 0u) return lfd;

    MTLFunctionConstantValues *fcv = [[MTLFunctionConstantValues alloc] init];
    for (uint32_t i = 0u; i < spec_cnt; i++) {
        const bs_core_spec_const_t *sc = &specs[i];
        MTLDataType dt = (sc->type < 10u) ? kSpecTypeMap[sc->type] : MTLDataTypeNone;
        if (dt == MTLDataTypeNone) {
            bs_nibbler_fault(nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                             "invalid_spec_const_type", __func__, sc->index, i,
                             BS_NIB_FMT_U32, "spec_type", sc->type);
            [fcv release];
            [lfd release];
            return nil;
        }
        if (sc->type == BS_CORE_SPEC_BOOL) {
            bool bv = (sc->value[0] != 0u);
            [fcv setConstantValue:&bv type:MTLDataTypeBool atIndex:sc->index];
        } else {
            [fcv setConstantValue:sc->value type:dt atIndex:sc->index];
        }
    }
    MTL4SpecializedFunctionDescriptor *sfd = [[MTL4SpecializedFunctionDescriptor alloc] init];
    sfd.functionDescriptor = lfd;
    sfd.constantValues     = fcv;
    [fcv release];
    [lfd release];
    return sfd;
}

static int core_blend_factor_is_dual_src(uint32_t f) {
    return (f >= (uint32_t)MTLBlendFactorSource1Color &&
            f <= (uint32_t)MTLBlendFactorOneMinusSource1Alpha) ? 1 : 0;
}

static MTLBlendFactor core_legalize_blend_factor(uint32_t f, int allow_dual_src,
                                                 uint32_t *out_oob, uint32_t *out_dual) {
    static const MTLBlendFactor kDualFallback[4] = {
        MTLBlendFactorSourceColor, MTLBlendFactorOneMinusSourceColor,
        MTLBlendFactorSourceAlpha, MTLBlendFactorOneMinusSourceAlpha,
    };
    if (f > (uint32_t)MTLBlendFactorOneMinusSource1Alpha) {
        if (out_oob) *out_oob = 1u;
        return MTLBlendFactorOne;
    }
    if (!allow_dual_src && core_blend_factor_is_dual_src(f)) {
        if (out_dual) *out_dual = 1u;
        return kDualFallback[f - (uint32_t)MTLBlendFactorSource1Color];
    }
    return (MTLBlendFactor)f;
}

static int core_has_extra_color_atts(uint32_t extra_count, const uint32_t *extra_fmts) {
    uint32_t ec = (extra_count <= BS_CORE_MAX_COLOR_ATTS - 1u)
                      ? extra_count : (BS_CORE_MAX_COLOR_ATTS - 1u);
    for (uint32_t i = 0u; i < ec; i++) {
        if (extra_fmts[i] != 0u && extra_fmts[i] != 0xFFFFFFFFu) return 1;
    }
    return 0;
}

static void core_configure_color_att(MTL4RenderPipelineColorAttachmentDescriptor *att,
                                     bs_nibbler_t *nibbler, uint32_t att_idx, int allow_dual_src,
                                     uint32_t fmt, int has_fs, int unspecialized_blend,
                                     uint32_t write_mask, uint32_t blend_enable,
                                     uint32_t blend_factors) {
    att.pixelFormat = (MTLPixelFormat)fmt;
    if (fmt == 0u) return;
    if (!has_fs) {
        att.writeMask     = MTLColorWriteMaskNone;
        att.blendingState = MTL4BlendStateDisabled;
        return;
    }
    if (write_mask != 0u) att.writeMask = (MTLColorWriteMask)(write_mask & 0xFu);
    if (unspecialized_blend) {
        att.blendingState = MTL4BlendStateUnspecialized;
        return;
    }
    if (blend_enable & 1u) {
        MTLBlendOperation bop  = (MTLBlendOperation)((blend_enable >> 1) & 7u);
        MTLBlendOperation abop = (blend_enable & 0x80u)
                                   ? (MTLBlendOperation)((blend_enable >> 4) & 7u) : bop;
        att.blendingState       = MTL4BlendStateEnabled;
        att.rgbBlendOperation   = bop;
        att.alphaBlendOperation = abop;
        if (blend_factors != 0u) {
            uint32_t oob = 0u, dual = 0u;
            att.sourceRGBBlendFactor        = core_legalize_blend_factor(blend_factors & 31u, allow_dual_src, &oob, &dual);
            att.destinationRGBBlendFactor   = core_legalize_blend_factor((blend_factors >> 5) & 31u, allow_dual_src, &oob, &dual);
            att.sourceAlphaBlendFactor      = core_legalize_blend_factor((blend_factors >> 10) & 31u, allow_dual_src, &oob, &dual);
            att.destinationAlphaBlendFactor = core_legalize_blend_factor((blend_factors >> 15) & 31u, allow_dual_src, &oob, &dual);
            if (oob) {
                bs_nibbler_fault(nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                                 "illegal_blend_factor", __func__, att_idx, 0u,
                                 BS_NIB_FMT_HEX, "bf", blend_factors);
            }
            if (dual) {
                bs_nibbler_fault(nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                                 "dual_src_mrt_legalized", __func__, att_idx, 0u,
                                 BS_NIB_FMT_HEX, "bf", blend_factors);
            }
        } else {
            att.sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
            att.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;
            att.sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
            att.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        }
    } else {
        att.blendingState = MTL4BlendStateDisabled;
    }
}

static void core_configure_extra_color_atts(MTL4RenderPipelineColorAttachmentDescriptorArray *atts,
                                            bs_nibbler_t *nibbler,
                                            uint32_t extra_count, const uint32_t *extra_fmts,
                                            const uint32_t *extra_wmask,
                                            const uint32_t *extra_blend_en,
                                            const uint32_t *extra_blend_fac,
                                            int has_fs, int unspecialized_blend) {
    if (extra_count == 0u) return;
    uint32_t ec = (extra_count <= BS_CORE_MAX_COLOR_ATTS - 1u)
                      ? extra_count : (BS_CORE_MAX_COLOR_ATTS - 1u);
    for (uint32_t i = 0u; i < ec; i++) {
        uint32_t ef = extra_fmts[i];
        if (ef == 0u || ef == 0xFFFFFFFFu) continue;
        core_configure_color_att(atts[i + 1u], nibbler, i + 1u, 0, ef, has_fs, unspecialized_blend,
                                 extra_wmask[i], extra_blend_en[i], extra_blend_fac[i]);
    }
}

static MTLVertexDescriptor *NS_RETURNS_RETAINED core_build_vtx_desc(
    const bs_core_shader_t *sh, const bs_core_vtx_desc_t *src) {
    bs_core_hw_scope_t hs;
    core_shader_copy_hw_scope(sh, &hs);
    uint32_t max_attrs = hs.max_vtx_attrs ? hs.max_vtx_attrs : BS_CORE_MAX_VTX_ATTRS;
    uint32_t max_binds = hs.max_vtx_buf_layouts ? hs.max_vtx_buf_layouts : BS_CORE_MAX_VTX_BINDS;
    if (max_attrs > BS_CORE_MAX_VTX_ATTRS) max_attrs = BS_CORE_MAX_VTX_ATTRS;
    if (max_binds > BS_CORE_MAX_VTX_BINDS) max_binds = BS_CORE_MAX_VTX_BINDS;
    MTLVertexDescriptor *vd = [[MTLVertexDescriptor alloc] init];
    uint32_t na = (src->attr_count <= max_attrs) ? src->attr_count : max_attrs;
    for (uint32_t i = 0u; i < na; i++) {
        uint32_t loc = src->attrs[i].location;
        uint32_t bi  = src->attrs[i].buffer_index;
        if (loc < max_attrs && bi < max_binds) {
            vd.attributes[loc].format      = (MTLVertexFormat)src->attrs[i].mtl_format;
            vd.attributes[loc].offset      = src->attrs[i].offset;
            vd.attributes[loc].bufferIndex = bi;
        }
    }
    uint32_t nb = (src->bind_count <= max_binds) ? src->bind_count : max_binds;
    for (uint32_t i = 0u; i < nb; i++) {
        uint32_t bidx = src->binds[i].buffer_index;
        if (bidx >= max_binds) continue;
        uint32_t sf = src->binds[i].step_function;
        vd.layouts[bidx].stride = src->binds[i].stride;
        if (sf == 2u) {
            vd.layouts[bidx].stepFunction = MTLVertexStepFunctionPerInstance;
            vd.layouts[bidx].stepRate     = src->binds[i].step_rate ? src->binds[i].step_rate : 1u;
        } else if (sf == 3u) {
            vd.layouts[bidx].stepFunction = MTLVertexStepFunctionConstant;
            vd.layouts[bidx].stepRate     = 0u;
        } else {
            vd.layouts[bidx].stepFunction = MTLVertexStepFunctionPerVertex;
            vd.layouts[bidx].stepRate     = src->binds[i].step_rate ? src->binds[i].step_rate : 1u;
        }
    }
    return vd;
}

MTL4RenderPipelineDescriptor *NS_RETURNS_RETAINED core_shader_build_rpd(
    const bs_core_shader_t *sh, const bs_core_pso_desc_t *pkt,
    id<MTLLibrary> vlib, id<MTLLibrary> flib,
    int has_fs, int unspecialized_blend,
    const bs_core_spec_const_t *vs_specs, uint32_t vs_cnt,
    const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt) {
    MTL4RenderPipelineDescriptor *rpd = [[MTL4RenderPipelineDescriptor alloc] init];
    core_shader_attach_reflection(sh ? sh->nibbler : NULL, rpd);
    rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateEnabled;
    MTL4FunctionDescriptor *vfd = core_shader_make_func_desc(sh ? sh->nibbler : NULL, vlib, pkt->vs_entry, vs_specs, vs_cnt);
    if (!vfd) {
        [rpd release];
        return nil;
    }
    rpd.vertexFunctionDescriptor = vfd;
    [vfd release];

    int no_rast = ((pkt->pso_flags & BS_CORE_PSO_FLAG_RASTER_DISCARD) != 0u) ? 1 : 0;
    rpd.rasterSampleCount = (pkt->sample_count > 0u) ? pkt->sample_count : 1u;
    if (pkt->pso_flags & BS_CORE_PSO_FLAG_ALPHA_TO_COVERAGE) rpd.alphaToCoverageState = MTL4AlphaToCoverageStateEnabled;
    if (pkt->pso_flags & BS_CORE_PSO_FLAG_ALPHA_TO_ONE)      rpd.alphaToOneState      = MTL4AlphaToOneStateEnabled;
    if (pkt->pso_flags & BS_CORE_PSO_FLAG_TOPO_POINT)         rpd.inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint;
    else if (pkt->pso_flags & BS_CORE_PSO_FLAG_TOPO_LINE)     rpd.inputPrimitiveTopology = MTLPrimitiveTopologyClassLine;
    else if (pkt->pso_flags & BS_CORE_PSO_FLAG_TOPO_TRIANGLE) rpd.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;

    if (pkt->vtx_desc.attr_count > 0u) {
        MTLVertexDescriptor *vd = core_build_vtx_desc(sh, &pkt->vtx_desc);
        rpd.vertexDescriptor = vd;
        [vd release];
    }

    if (no_rast) {
        rpd.rasterizationEnabled = NO;
    } else {
        if (has_fs) {
            MTL4FunctionDescriptor *ffd = core_shader_make_func_desc(sh ? sh->nibbler : NULL, flib, pkt->fs_entry, fs_specs, fs_cnt);
            if (!ffd) {
                [rpd release];
                return nil;
            }
            rpd.fragmentFunctionDescriptor = ffd;
            [ffd release];
        }
        if ((pkt->pso_flags & BS_CORE_PSO_FLAG_FLEX_COLOR_MAP) != 0u) {
            rpd.colorAttachmentMappingState =
                MTL4LogicalToPhysicalColorAttachmentMappingStateInherited;
        }
        uint32_t c0_fmt = (pkt->color_format != 0xFFFFFFFFu) ? pkt->color_format : 0u;
        bs_nibbler_t *nib = sh ? sh->nibbler : NULL;
        int has_extra = core_has_extra_color_atts(pkt->extra_color_count, pkt->extra_color_formats);
        core_configure_color_att(rpd.colorAttachments[0], nib, 0u, !has_extra, c0_fmt, has_fs,
                                 unspecialized_blend, pkt->color_write_mask, pkt->blend_enable, pkt->blend_factors);
        core_configure_extra_color_atts(rpd.colorAttachments, nib, pkt->extra_color_count,
                                        pkt->extra_color_formats, pkt->extra_write_mask,
                                        pkt->extra_blend_enable, pkt->extra_blend_factors,
                                        has_fs, unspecialized_blend);
    }
    return rpd;
}

MTL4MeshRenderPipelineDescriptor *NS_RETURNS_RETAINED core_shader_build_mesh_desc(
    const bs_core_shader_t *sh, const bs_core_mesh_pso_desc_t *pkt,
    id<MTLLibrary> olib, id<MTLLibrary> mlib, id<MTLLibrary> flib,
    int has_obj, int has_fs,
    const bs_core_spec_const_t *obj_specs, uint32_t obj_cnt,
    const bs_core_spec_const_t *mesh_specs, uint32_t mesh_cnt,
    const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt) {
    MTL4MeshRenderPipelineDescriptor *mpd = [[MTL4MeshRenderPipelineDescriptor alloc] init];
    core_shader_attach_reflection(sh ? sh->nibbler : NULL, mpd);
    if (has_obj) {
        MTL4FunctionDescriptor *ofd = core_shader_make_func_desc(sh ? sh->nibbler : NULL, olib, pkt->obj_entry, obj_specs, obj_cnt);
        if (!ofd) {
            [mpd release];
            return nil;
        }
        mpd.objectFunctionDescriptor = ofd;
        [ofd release];
        if (pkt->payload_bytes > 0u) mpd.payloadMemoryLength = pkt->payload_bytes;
        if (pkt->max_obj_threads > 0u) mpd.maxTotalThreadsPerObjectThreadgroup = pkt->max_obj_threads;
        if (pkt->max_mesh_grid_tgs > 0u) mpd.maxTotalThreadgroupsPerMeshGrid = pkt->max_mesh_grid_tgs;
    }
    MTL4FunctionDescriptor *mfd = core_shader_make_func_desc(sh ? sh->nibbler : NULL, mlib, pkt->mesh_entry, mesh_specs, mesh_cnt);
    if (!mfd) {
        [mpd release];
        return nil;
    }
    mpd.meshFunctionDescriptor = mfd;
    [mfd release];
    if (pkt->max_mesh_threads > 0u) mpd.maxTotalThreadsPerMeshThreadgroup = pkt->max_mesh_threads;
    int no_rast = (pkt->raster_discard != 0u ||
                   (pkt->pso_flags & BS_CORE_PSO_FLAG_RASTER_DISCARD) != 0u || !has_fs) ? 1 : 0;
    mpd.rasterSampleCount = (pkt->sample_count > 0u) ? pkt->sample_count : 1u;
    if (pkt->pso_flags & BS_CORE_PSO_FLAG_ALPHA_TO_COVERAGE) mpd.alphaToCoverageState = MTL4AlphaToCoverageStateEnabled;
    if (pkt->pso_flags & BS_CORE_PSO_FLAG_ALPHA_TO_ONE)      mpd.alphaToOneState      = MTL4AlphaToOneStateEnabled;
    if (no_rast) {
        mpd.rasterizationEnabled = NO;
    } else {
        MTL4FunctionDescriptor *ffd = core_shader_make_func_desc(sh ? sh->nibbler : NULL, flib, pkt->fs_entry, fs_specs, fs_cnt);
        if (!ffd) {
            [mpd release];
            return nil;
        }
        mpd.fragmentFunctionDescriptor = ffd;
        [ffd release];
        if ((pkt->pso_flags & BS_CORE_PSO_FLAG_FLEX_COLOR_MAP) != 0u) {
            mpd.colorAttachmentMappingState =
                MTL4LogicalToPhysicalColorAttachmentMappingStateInherited;
        }
        uint32_t mc0_fmt = (pkt->color_format != 0xFFFFFFFFu) ? pkt->color_format : 0u;
        bs_nibbler_t *mnib = sh ? sh->nibbler : NULL;
        int m_extra = core_has_extra_color_atts(pkt->extra_color_count, pkt->extra_color_formats);
        core_configure_color_att(mpd.colorAttachments[0], mnib, 0u, !m_extra, mc0_fmt, 1, 0,
                                 pkt->color_write_mask, pkt->blend_enable, pkt->blend_factors);
        core_configure_extra_color_atts(mpd.colorAttachments, mnib, pkt->extra_color_count,
                                        pkt->extra_color_formats, pkt->extra_write_mask,
                                        pkt->extra_blend_enable, pkt->extra_blend_factors,
                                        1, 0);
    }
    return mpd;
}

MTL4ComputePipelineDescriptor *NS_RETURNS_RETAINED core_shader_build_comp_desc(
    const bs_core_shader_t *sh, const bs_core_compute_pso_desc_t *pkt,
    id<MTLLibrary> clib,
    const bs_core_spec_const_t *cs_specs, uint32_t cs_cnt) {
    MTL4ComputePipelineDescriptor *cpd = [[MTL4ComputePipelineDescriptor alloc] init];
    core_shader_attach_reflection(sh ? sh->nibbler : NULL, cpd);
    MTL4FunctionDescriptor *cfd = core_shader_make_func_desc(sh ? sh->nibbler : NULL, clib, pkt->cs_entry, cs_specs, cs_cnt);
    if (!cfd) {
        [cpd release];
        return nil;
    }
    cpd.computeFunctionDescriptor = cfd;
    [cfd release];
    if (pkt->wg_x > 0u && pkt->wg_y > 0u && pkt->wg_z > 0u) {
        uint64_t tg_total = (uint64_t)pkt->wg_x * (uint64_t)pkt->wg_y * (uint64_t)pkt->wg_z;
        if (tg_total > 0ull && tg_total <= 1024ull) {
            cpd.maxTotalThreadsPerThreadgroup = (NSUInteger)tg_total;
            cpd.requiredThreadsPerThreadgroup = MTLSizeMake(pkt->wg_x, pkt->wg_y, pkt->wg_z);
            if ((tg_total & 31ull) == 0ull) {
                cpd.threadGroupSizeIsMultipleOfThreadExecutionWidth = YES;
            }
        }
    }
    return cpd;
}

id<MTLLibrary> NS_RETURNS_RETAINED core_shader_new_air_lib(
    id<MTLDevice> dev, const uint8_t *air_bytes, uint32_t air_len, NSError **out_err) {
    if (!dev || !air_bytes || air_len < 4u ||
        air_bytes[0] != 'M' || air_bytes[1] != 'T' || air_bytes[2] != 'L' || air_bytes[3] != 'B') {
        return nil;
    }
    NSData *imm = [[NSData alloc] initWithBytes:air_bytes length:(NSUInteger)air_len];
    if (!imm || imm.length == 0u) {
        [imm release];
        return nil;
    }
    dispatch_data_t data = dispatch_data_create(imm.bytes, imm.length,
                                                dispatch_get_global_queue(0, 0), ^{
        (void)imm;
    });
    [imm release];
    if (!data) return nil;
    id<MTLLibrary> lib = [dev newLibraryWithData:data error:out_err];
    dispatch_release(data);
    return lib;
}

id<MTLLibrary> NS_RETURNS_RETAINED core_shader_compile_lib_bytes(
    const bs_core_shader_t *sh, NSData *code_copy, NSError **out_err) {
    if (!sh || !sh->device || !code_copy || code_copy.length < 4u) return nil;
    const uint8_t *b = (const uint8_t *)code_copy.bytes;
    if (!b || b[0] != 'M' || b[1] != 'T' || b[2] != 'L' || b[3] != 'B') return nil;
    NSData *imm = [code_copy copy];
    if (!imm || imm.length == 0u) {
        [imm release];
        return nil;
    }
    dispatch_data_t data = dispatch_data_create(imm.bytes, imm.length,
                                                dispatch_get_global_queue(0, 0), ^{
        (void)imm;
    });
    [imm release];
    if (!data) return nil;
    id<MTLLibrary> lib = [sh->device newLibraryWithData:data error:out_err];
    dispatch_release(data);
    return lib;
}

/* ============================================================================
 * MTLLogState Shader Logging Callback, Archive Keys & CPU Topology
 * ============================================================================ */

int core_shader_build_vt_set_log_cb(bs_core_shader_t *sh, bs_core_shader_log_fn_t cb,
                                    void *user_ctx, uint32_t min_level) {
    if (!sh || !sh->device || !sh->build || !sh->build->log_gate) return BS_CORE_ERR_INVALID;
    core_shader_build_t *b = sh->build;
    if (!cb) {
        bs_lock_lock(&b->log_gate->lock);
        b->log_gate->cb  = NULL;
        b->log_gate->ctx = NULL;
        bs_lock_unlock(&b->log_gate->lock);
        sh_log_gate_drain(b->log_gate);
        bs_lock_lock(&b->log_state_lock);
        id<MTLLogState> old_ls = b->log_state;
        b->log_state = nil;
        __atomic_store_n(&b->has_log_state, 0, __ATOMIC_RELEASE);
        bs_lock_unlock(&b->log_state_lock);
        [old_ls release];
        return BS_CORE_OK;
    }
    id<MTLLogState> ls = nil;
    @autoreleasepool {
        if (@available(macOS 15.0, *)) {
            MTLLogStateDescriptor *lsd = [[MTLLogStateDescriptor alloc] init];
            lsd.level      = (min_level < 6u) ? kLogLevelMap[min_level] : MTLLogLevelInfo;
            lsd.bufferSize = 64 * 1024;
            NSError *err   = nil;
            ls = [sh->device newLogStateWithDescriptor:lsd error:&err];
            [lsd release];
            if (!ls) {
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "log_state_create_fail", __func__, min_level, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            } else {
                CoreShaderLogGate *gate = b->log_gate;
                [ls addLogHandler:^(NSString * _Nullable sub, NSString * _Nullable cat,
                                    MTLLogLevel lvl, NSString *message) {
                    @autoreleasepool {
                        bs_core_shader_log_fn_t fn = NULL;
                        void *ctx = NULL;
                        bs_lock_lock(&gate->lock);
                        if (!gate->stopped && gate->cb) {
                            fn  = gate->cb;
                            ctx = gate->ctx;
                            gate->inflight++;
                        }
                        bs_lock_unlock(&gate->lock);
                        if (fn) {
                            fn(ctx, (uint32_t)lvl,
                               sub ? [sub UTF8String] : "",
                               cat ? [cat UTF8String] : "",
                               message ? [message UTF8String] : "");
                            int wake_drain = 0;
                            bs_lock_lock(&gate->lock);
                            if (gate->inflight > 0u && --gate->inflight == 0u) wake_drain = 1;
                            bs_lock_unlock(&gate->lock);
                            if (wake_drain) bs_waitword_wake_all(&gate->drain_ww);
                        }
                    }
                }];
            }
        }
    }
    if (!ls) return BS_CORE_ERR_DEVICE;
    bs_lock_lock(&b->log_gate->lock);
    b->log_gate->cb  = cb;
    b->log_gate->ctx = user_ctx;
    bs_lock_unlock(&b->log_gate->lock);
    bs_lock_lock(&b->log_state_lock);
    id<MTLLogState> old_ls = b->log_state;
    b->log_state = ls;
    __atomic_store_n(&b->has_log_state, 1, __ATOMIC_RELEASE);
    bs_lock_unlock(&b->log_state_lock);
    [old_ls release];
    return BS_CORE_OK;
}

static uint64_t core_hash_specs(uint64_t h, const bs_core_spec_const_t *specs, uint32_t cnt) {
    h = bs_hash_fnv64_u64(h, (uint64_t)cnt);
    if (specs && cnt > 0u) {
        h = bs_hash_fnv64_bytes(h, specs, (size_t)cnt * sizeof(bs_core_spec_const_t));
    }
    return h;
}

static uint64_t core_hash_color_state(uint64_t h,
                                      uint32_t color_format, uint32_t depth_format,
                                      uint32_t color_write_mask, uint32_t blend_enable,
                                      uint32_t blend_factors, uint32_t sample_count,
                                      uint32_t flags, uint32_t extra_count,
                                      const uint32_t *extra_fmts, const uint32_t *extra_blend_en,
                                      const uint32_t *extra_blend_fac, const uint32_t *extra_wmask) {
    h = bs_hash_fnv64_u64(h, ((uint64_t)color_format << 32) | depth_format);
    h = bs_hash_fnv64_u64(h, ((uint64_t)color_write_mask << 32) | blend_enable);
    h = bs_hash_fnv64_u64(h, ((uint64_t)blend_factors << 32) |
                              ((uint64_t)sample_count << 16) | (extra_count & 0xFFFFu));
    h = bs_hash_fnv64_u64(h, (uint64_t)flags);
    uint32_t ec = (extra_count <= BS_CORE_MAX_COLOR_ATTS - 1u)
                      ? extra_count : (BS_CORE_MAX_COLOR_ATTS - 1u);
    for (uint32_t i = 0u; i < ec; i++) {
        h = bs_hash_fnv64_u64(h, ((uint64_t)extra_fmts[i] << 32) | extra_blend_fac[i]);
        h = bs_hash_fnv64_u64(h, ((uint64_t)extra_blend_en[i] << 32) | extra_wmask[i]);
    }
    return h;
}

uint64_t core_shader_archive_key_gfx(const bs_core_pso_desc_t *pkt,
                                     id<MTLLibrary> vlib, id<MTLLibrary> flib,
                                     const bs_core_spec_const_t *vs_specs, uint32_t vs_cnt,
                                     const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt) {
    uint64_t h = BS_HASH_FNV64_SEED;
    h = bs_hash_fnv64_u64(h, 0x4750534Full);
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)vlib);
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)flib);
    h = core_hash_color_state(h, pkt->color_format, pkt->depth_format, pkt->color_write_mask,
                              pkt->blend_enable, pkt->blend_factors, pkt->sample_count,
                              pkt->pso_flags, pkt->extra_color_count,
                              pkt->extra_color_formats, pkt->extra_blend_enable,
                              pkt->extra_blend_factors, pkt->extra_write_mask);
    uint32_t na = (pkt->vtx_desc.attr_count <= BS_CORE_MAX_VTX_ATTRS)
                      ? pkt->vtx_desc.attr_count : BS_CORE_MAX_VTX_ATTRS;
    uint32_t nb = (pkt->vtx_desc.bind_count <= BS_CORE_MAX_VTX_BINDS)
                      ? pkt->vtx_desc.bind_count : BS_CORE_MAX_VTX_BINDS;
    h = bs_hash_fnv64_u64(h, ((uint64_t)na << 32) | nb);
    for (uint32_t i = 0u; i < na; i++) {
        const bs_core_vtx_attr_t *a = &pkt->vtx_desc.attrs[i];
        h = bs_hash_fnv64_u64(h, ((uint64_t)a->location << 48) |
                                 ((uint64_t)a->buffer_index << 32) | (uint64_t)a->mtl_format);
        h = bs_hash_fnv64_u64(h, (uint64_t)a->offset);
    }
    for (uint32_t i = 0u; i < nb; i++) {
        const bs_core_vtx_bind_t *b = &pkt->vtx_desc.binds[i];
        h = bs_hash_fnv64_u64(h, ((uint64_t)b->stride << 32) | (uint64_t)b->step_function);
        h = bs_hash_fnv64_u64(h, ((uint64_t)b->buffer_index << 32) | (uint64_t)b->step_rate);
    }
    h = bs_hash_fnv64_cstr(h, pkt->vs_entry, sizeof(pkt->vs_entry));
    h = bs_hash_fnv64_cstr(h, pkt->fs_entry, sizeof(pkt->fs_entry));
    h = core_hash_specs(h, vs_specs, vs_cnt);
    h = core_hash_specs(h, fs_specs, fs_cnt);
    return h ? h : 1ull;
}

uint64_t core_shader_archive_key_mesh(const bs_core_mesh_pso_desc_t *pkt,
                                      id<MTLLibrary> olib, id<MTLLibrary> mlib, id<MTLLibrary> flib,
                                      const bs_core_spec_const_t *obj_specs, uint32_t obj_cnt,
                                      const bs_core_spec_const_t *mesh_specs, uint32_t mesh_cnt,
                                      const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt) {
    uint64_t h = BS_HASH_FNV64_SEED;
    h = bs_hash_fnv64_u64(h, 0x4D50534Full);
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)olib);
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)mlib);
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)flib);
    h = core_hash_color_state(h, pkt->color_format, pkt->depth_format, pkt->color_write_mask,
                              pkt->blend_enable, pkt->blend_factors, pkt->sample_count,
                              pkt->pso_flags | (pkt->raster_discard ? BS_CORE_PSO_FLAG_RASTER_DISCARD : 0u),
                              pkt->extra_color_count,
                              pkt->extra_color_formats, pkt->extra_blend_enable,
                              pkt->extra_blend_factors, pkt->extra_write_mask);
    h = bs_hash_fnv64_u64(h, ((uint64_t)pkt->payload_bytes << 32) | pkt->max_obj_threads);
    h = bs_hash_fnv64_u64(h, ((uint64_t)pkt->max_mesh_threads << 32) | pkt->max_mesh_grid_tgs);
    h = bs_hash_fnv64_cstr(h, pkt->obj_entry, sizeof(pkt->obj_entry));
    h = bs_hash_fnv64_cstr(h, pkt->mesh_entry, sizeof(pkt->mesh_entry));
    h = bs_hash_fnv64_cstr(h, pkt->fs_entry, sizeof(pkt->fs_entry));
    h = core_hash_specs(h, obj_specs, obj_cnt);
    h = core_hash_specs(h, mesh_specs, mesh_cnt);
    h = core_hash_specs(h, fs_specs, fs_cnt);
    return h ? h : 1ull;
}

uint64_t core_shader_archive_key_comp(const bs_core_compute_pso_desc_t *pkt,
                                      id<MTLLibrary> clib,
                                      const bs_core_spec_const_t *cs_specs, uint32_t cs_cnt) {
    uint64_t h = BS_HASH_FNV64_SEED;
    h = bs_hash_fnv64_u64(h, 0x4350534Full);
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)clib);
    h = bs_hash_fnv64_u64(h, ((uint64_t)pkt->wg_x << 32) | pkt->wg_y);
    h = bs_hash_fnv64_u64(h, (uint64_t)pkt->wg_z);
    h = bs_hash_fnv64_cstr(h, pkt->cs_entry, sizeof(pkt->cs_entry));
    h = core_hash_specs(h, cs_specs, cs_cnt);
    return h ? h : 1ull;
}

void core_shader_detect_cpu_topology(uint32_t *out_non_eff, uint32_t *out_super) {
    bs_os_cpu_topology(out_non_eff, out_super);
}
