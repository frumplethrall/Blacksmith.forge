/*
 * Blacksmith/core/src/bs_core_resource_io.m
 * Core Lane 2 (core_resource): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Owns Direct Async Storage IO (MTLIOCommandQueue, MTLIOCommandBuffer, Option A
 * bs_io_file_id handle table). Calls down strictly to core_resource_slots and core_sync.
 */
#include "bs_core_resource_internal.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>

#define CORE_IO_SLOT_STRIPES 64u
#define CORE_IO_MAX_INFLIGHT 64u

struct core_io_file_slot {
    id<MTLIOFileHandle> obj;
    uint32_t            gen;
    uint64_t            file_size;
};

struct core_res_io {
    id<MTLIOCommandQueue>  io_queue;
    id<MTLIOCommandBuffer> pending_cb;
    id<MTLIOCommandBuffer> inflight_cbs[CORE_IO_MAX_INFLIGHT];
    uint64_t               inflight_seqs[CORE_IO_MAX_INFLIGHT];
    uint32_t               inflight_cnt;
    uint32_t               sticky_err_status;
    int32_t                sticky_err_code;
    id<MTLSharedEvent>     io_ev;
    uint64_t               io_seq;
    bs_lock_t              io_lock;
    bs_lock_t              slot_locks[CORE_IO_SLOT_STRIPES];
    core_slot_pool_t       files;
};

static void io_latch_cb_status_locked(core_res_io_t *io, id<MTLIOCommandBuffer> cb) {
    if (!io || !cb) return;
    MTLIOStatus st = cb.status;
    if ((st == MTLIOStatusError || st == MTLIOStatusCancelled) && io->sticky_err_status == 0u) {
        NSError *io_err       = cb.error;
        io->sticky_err_status = (uint32_t)st;
        io->sticky_err_code   = (int32_t)(io_err ? io_err.code : 0);
    }
}

static void io_prune_completed_locked(core_res_io_t *io, uint64_t max_seq,
                                      id<MTLIOCommandBuffer> *out_rel, uint32_t *out_cnt) {
    uint32_t w = 0u;
    for (uint32_t i = 0u; i < io->inflight_cnt; i++) {
        id<MTLIOCommandBuffer> cb = io->inflight_cbs[i];
        uint64_t seq              = io->inflight_seqs[i];
        if ((max_seq > 0ull && seq <= max_seq) || cb.status != MTLIOStatusPending) {
            io_latch_cb_status_locked(io, cb);
            out_rel[(*out_cnt)++] = cb;
        } else {
            io->inflight_cbs[w]  = cb;
            io->inflight_seqs[w] = seq;
            w++;
        }
    }
    io->inflight_cnt = w;
}

static void io_track_committed_locked(core_res_io_t *io, id<MTLIOCommandBuffer> cb, uint64_t seq,
                                      id<MTLIOCommandBuffer> *out_rel, uint32_t *out_cnt) {
    io_prune_completed_locked(io, 0ull, out_rel, out_cnt);
    if (io->inflight_cnt >= CORE_IO_MAX_INFLIGHT) {
        io_latch_cb_status_locked(io, io->inflight_cbs[0]);
        out_rel[(*out_cnt)++] = io->inflight_cbs[0];
        for (uint32_t i = 1u; i < io->inflight_cnt; i++) {
            io->inflight_cbs[i - 1u]  = io->inflight_cbs[i];
            io->inflight_seqs[i - 1u] = io->inflight_seqs[i];
        }
        io->inflight_cnt--;
    }
    io->inflight_cbs[io->inflight_cnt]  = cb; /* transfers +1 */
    io->inflight_seqs[io->inflight_cnt] = seq;
    io->inflight_cnt++;
}

static id<MTLIOFileHandle> NS_RETURNS_RETAINED io_copy_file(const core_res_io_t *io,
                                                            bs_io_file_id file_id,
                                                            uint64_t *out_file_size) {
    if (out_file_size) *out_file_size = 0ull;
    uint32_t slot = (uint32_t)(file_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(file_id.raw >> 32);
    const struct core_io_file_slot *fe = (io && gen != 0u)
                                             ? (const struct core_io_file_slot *)core_slot_pool_at(&io->files, slot)
                                             : NULL;
    if (!fe) return nil;
    bs_lock_t *lk = (bs_lock_t *)&io->slot_locks[slot & (CORE_IO_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    id<MTLIOFileHandle> out = (fe->gen == gen && fe->obj) ? [fe->obj retain] : nil;
    if (out && out_file_size) *out_file_size = fe->file_size;
    bs_lock_unlock(lk);
    return out;
}

core_res_io_t *core_res_io_create(void) {
    core_res_io_t *io = (core_res_io_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*io));
    if (!io) return NULL;
    io->io_lock = (bs_lock_t)BS_LOCK_INIT;
    for (uint32_t i = 0u; i < CORE_IO_SLOT_STRIPES; i++) {
        io->slot_locks[i] = (bs_lock_t)BS_LOCK_INIT;
    }
    core_slot_pool_init(&io->files, (uint32_t)sizeof(struct core_io_file_slot), 6u, BS_CORE_SLOT_IO_FILE);
    return io;
}

void core_res_io_destroy(bs_core_res_t *res, core_res_io_t *io) {
    if (!io) return;
    bs_core_sync_t *sync = core_res_sync(res);
    @autoreleasepool {
        id<MTLIOCommandBuffer> drain_cbs[CORE_IO_MAX_INFLIGHT];
        uint32_t drain_cnt = 0u;
        bs_lock_lock(&io->io_lock);
        id<MTLIOCommandBuffer> pend = io->pending_cb;
        id<MTLSharedEvent> ev       = io->io_ev;
        uint64_t wait_seq           = io->io_seq;
        for (uint32_t i = 0u; i < io->inflight_cnt; i++) {
            drain_cbs[drain_cnt++] = io->inflight_cbs[i];
            io->inflight_cbs[i]    = nil;
        }
        io->inflight_cnt = 0u;
        io->pending_cb   = nil;
        io->io_ev        = nil;
        bs_lock_unlock(&io->io_lock);

        if (pend) [pend tryCancel];
        if (ev && wait_seq > 0ull) {
            (void)core_sync_wait_shared_event(ev,
                                              sync ? core_sync_event_listener(sync) : nil,
                                              wait_seq, 2000u, NULL);
        }
        [pend release];
        for (uint32_t i = 0u; i < drain_cnt; i++) [drain_cbs[i] release];
        [ev release];
        [io->io_queue release];
        io->io_queue = nil;

        uint32_t hw = core_slot_pool_high_water(&io->files);
        for (uint32_t i = 1u; i < hw; i++) {
            struct core_io_file_slot *fe =
                (struct core_io_file_slot *)core_slot_pool_at(&io->files, i);
            if (!fe) continue;
            bs_lock_t *lk = &io->slot_locks[i & (CORE_IO_SLOT_STRIPES - 1u)];
            bs_lock_lock(lk);
            id<MTLIOFileHandle> fh = fe->obj;
            fe->obj = nil;
            bs_lock_unlock(lk);
            if (fh) {
                core_resource_release_on_teardown(res, BS_CORE_SLOT_IO_FILE, fh);
                [fh release];
            }
        }
    }
    core_slot_pool_destroy(&io->files);
    bs_mem_host_free(NULL, io);
}

int core_resource_io_supported(const bs_core_res_t *res) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev) return 0;
    return [dev respondsToSelector:@selector(newIOCommandQueueWithDescriptor:error:)] ? 1 : 0;
}

bs_io_file_id core_res_io_vt_open_file(bs_core_res_t *res, const char *path) {
    bs_io_file_id invalid = { 0ull };
    core_res_io_t *io = core_res_io_sub(res);
    id<MTLDevice> dev = core_res_device(res);
    if (!io || !dev || !path || path[0] == '\0') return invalid;

    uint32_t slot = core_slot_pool_alloc(&io->files);
    struct core_io_file_slot *fe = (slot != 0u)
                                       ? (struct core_io_file_slot *)core_slot_pool_at(&io->files, slot)
                                       : NULL;
    if (!fe) return invalid;

    id<MTLIOFileHandle> fh = nil;
    uint64_t file_size = 0ull;
    bs_os_stat_t st;
    if (bs_os_stat(path, &st) == 0 && !st.is_dir) file_size = st.byte_size;
    @autoreleasepool {
        NSString *ns_path = [NSString stringWithUTF8String:path];
        if (ns_path) {
            NSURL *url = [NSURL fileURLWithPath:ns_path];
            NSError *err = nil;
            fh = [dev newIOFileHandleWithURL:url error:&err];
            if (!fh) {
                bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                                 "io_open_file_fail", __func__, 0u, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
    }
    if (!fh) {
        core_slot_pool_free(&io->files, slot);
        return invalid;
    }

    (void)core_resource_prepare_obj(res, BS_CORE_SLOT_IO_FILE, fh);
    bs_lock_t *lk = &io->slot_locks[slot & (CORE_IO_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    uint32_t gen = fe->gen + 1u;
    if (gen == 0u) gen = 1u;
    fe->obj       = fh; /* adopts +1 */
    fe->gen       = gen;
    fe->file_size = file_size;
    bs_lock_unlock(lk);

    core_resource_commit_install(res, BS_CORE_SLOT_IO_FILE, slot, gen, fh, nil, 0u);
    bs_io_file_id out = { ((uint64_t)gen << 32) | (uint64_t)slot };
    return out;
}

void core_res_io_vt_destroy_file(bs_core_res_t *res, bs_io_file_id file_id, uint64_t retire_serial) {
    core_res_io_t *io = core_res_io_sub(res);
    uint32_t slot = (uint32_t)(file_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(file_id.raw >> 32);
    struct core_io_file_slot *fe = (io && gen != 0u)
                                       ? (struct core_io_file_slot *)core_slot_pool_at(&io->files, slot)
                                       : NULL;
    if (!fe) return;

    id<MTLIOFileHandle> old = nil;
    bs_lock_t *lk = &io->slot_locks[slot & (CORE_IO_SLOT_STRIPES - 1u)];
    bs_lock_lock(lk);
    if (fe->gen == gen && fe->obj) {
        old     = fe->obj;
        fe->obj = nil;
        fe->gen = (gen + 1u == 0u) ? 1u : (gen + 1u);
    }
    bs_lock_unlock(lk);
    if (old) {
        core_resource_retire_destroyed(res, BS_CORE_SLOT_IO_FILE, slot, gen, old, retire_serial);
        [old release];
        core_slot_pool_free(&io->files, slot);
    }
}

static id<MTLIOCommandBuffer> NS_RETURNS_NOT_RETAINED io_ensure_pending_cb_locked(
    const bs_core_res_t *res, core_res_io_t *io) {
    id<MTLDevice> dev = core_res_device(res);
    if (!io->io_queue && dev) {
        MTLIOCommandQueueDescriptor *qd = [[MTLIOCommandQueueDescriptor alloc] init];
        if (qd) {
            qd.type                  = MTLIOCommandQueueTypeSerial;
            qd.priority              = MTLIOPriorityHigh;
            qd.maxCommandBufferCount = CORE_IO_MAX_INFLIGHT;
            NSError *err = nil;
            io->io_queue = [dev newIOCommandQueueWithDescriptor:qd error:&err];
            [qd release];
            if (!io->io_queue) {
                bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                                 "io_queue_create_fail", __func__, 0u, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
    }
    if (!io->pending_cb && io->io_queue) {
        id<MTLIOCommandBuffer> cb = [io->io_queue commandBuffer];
        if (cb) {
            io->pending_cb = [cb retain];
        } else {
            bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                             "io_cmdbuf_alloc_fail", __func__, 0u, 0u,
                             BS_NIB_FMT_U32, "queue_ok", 1u);
        }
    }
    return io->pending_cb;
}

int core_resource_io_load_buffer(bs_core_res_t *res, bs_io_file_id file_id, uint64_t file_offset,
                                 id<MTLBuffer> dst_buf, uint64_t dst_offset, uint64_t byte_size) {
    core_res_io_t *io = core_res_io_sub(res);
    if (!io || !dst_buf || byte_size == 0ull) return BS_CORE_ERR_INVALID;
    uint64_t file_size = 0ull;
    id<MTLIOFileHandle> fh = io_copy_file(io, file_id, &file_size);
    if (!fh) return BS_CORE_ERR_INVALID;
    uint64_t dst_end = 0ull, file_end = 0ull;
    if (__builtin_add_overflow(dst_offset, byte_size, &dst_end) || dst_end > (uint64_t)dst_buf.length ||
        __builtin_add_overflow(file_offset, byte_size, &file_end) || file_end > file_size) {
        [fh release];
        return BS_CORE_ERR_INVALID;
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        bs_lock_lock(&io->io_lock);
        id<MTLIOCommandBuffer> cb = io_ensure_pending_cb_locked(res, io);
        if (!cb) {
            rc = BS_CORE_ERR_DEVICE;
        } else {
            [cb loadBuffer:dst_buf
                    offset:(NSUInteger)dst_offset
                      size:(NSUInteger)byte_size
              sourceHandle:fh
        sourceHandleOffset:(NSUInteger)file_offset];
        }
        bs_lock_unlock(&io->io_lock);
    }
    [fh release];
    return rc;
}

int core_resource_io_load_texture(bs_core_res_t *res, bs_io_file_id file_id,
                                  const bs_core_io_load_tex_t *desc, id<MTLTexture> dst_tex) {
    core_res_io_t *io = core_res_io_sub(res);
    if (!io || !desc || !dst_tex || desc->w == 0u || desc->h == 0u || desc->d == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    uint64_t file_size = 0ull;
    id<MTLIOFileHandle> fh = io_copy_file(io, file_id, &file_size);
    if (!fh) return BS_CORE_ERR_INVALID;
    if (desc->file_offset >= file_size) {
        [fh release];
        return BS_CORE_ERR_INVALID;
    }
    uint32_t max_slices = (dst_tex.textureType == MTLTextureType3D)
                              ? 1u : core_resource_tex_slice_count(dst_tex, 0u);
    if (desc->mip_level >= dst_tex.mipmapLevelCount || desc->slice >= max_slices) {
        [fh release];
        return BS_CORE_ERR_INVALID;
    }
    uint32_t mw = (uint32_t)dst_tex.width  >> desc->mip_level; if (mw == 0u) mw = 1u;
    uint32_t mh = (uint32_t)dst_tex.height >> desc->mip_level; if (mh == 0u) mh = 1u;
    uint32_t md = (uint32_t)dst_tex.depth  >> desc->mip_level; if (md == 0u) md = 1u;
    uint64_t ex = 0ull, ey = 0ull, ez = 0ull;
    if (__builtin_add_overflow((uint64_t)desc->ox, (uint64_t)desc->w, &ex) || ex > mw ||
        __builtin_add_overflow((uint64_t)desc->oy, (uint64_t)desc->h, &ey) || ey > mh ||
        __builtin_add_overflow((uint64_t)desc->oz, (uint64_t)desc->d, &ez) || ez > md) {
        [fh release];
        return BS_CORE_ERR_INVALID;
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        bs_lock_lock(&io->io_lock);
        id<MTLIOCommandBuffer> cb = io_ensure_pending_cb_locked(res, io);
        if (!cb) {
            rc = BS_CORE_ERR_DEVICE;
        } else {
            [cb loadTexture:dst_tex
                      slice:(NSUInteger)desc->slice
                      level:(NSUInteger)desc->mip_level
                       size:MTLSizeMake(desc->w, desc->h, desc->d)
          sourceBytesPerRow:(NSUInteger)desc->bytes_per_row
        sourceBytesPerImage:(NSUInteger)desc->bytes_per_image
          destinationOrigin:MTLOriginMake(desc->ox, desc->oy, desc->oz)
               sourceHandle:fh
         sourceHandleOffset:(NSUInteger)desc->file_offset];
        }
        bs_lock_unlock(&io->io_lock);
    }
    [fh release];
    return rc;
}

int core_res_io_vt_commit_and_signal(bs_core_res_t *res, bs_event_id event_id, uint64_t signal_value) {
    core_res_io_t *io    = core_res_io_sub(res);
    id<MTLDevice> dev    = core_res_device(res);
    bs_core_sync_t *sync = core_res_sync(res);
    if (!io || !dev) return BS_CORE_ERR_INVALID;

    id<MTLEvent> raw_ev          = nil;
    id<MTLSharedEvent> shared_ev = nil;
    if (BS_EVENT_ID_IS_VALID(event_id)) {
        int is_shared = 0;
        raw_ev = sync ? core_sync_copy_event(sync, event_id, &is_shared) : nil;
        if (!raw_ev || !is_shared) {
            [raw_ev release];
            return BS_CORE_ERR_INVALID;
        }
        shared_ev = (id<MTLSharedEvent>)raw_ev;
    }

    int rc = BS_CORE_OK;
    id<MTLIOCommandBuffer> rel_cbs[CORE_IO_MAX_INFLIGHT];
    uint32_t rel_cnt = 0u;
    @autoreleasepool {
        bs_lock_lock(&io->io_lock);
        id<MTLIOCommandBuffer> cb = io_ensure_pending_cb_locked(res, io);
        if (!cb) {
            rc = BS_CORE_ERR_DEVICE;
        } else {
            if (!io->io_ev) io->io_ev = [dev newSharedEvent];
            if (shared_ev || io->io_ev) [cb addBarrier];
            if (shared_ev) [cb signalEvent:shared_ev value:signal_value];
            if (io->io_ev) {
                io->io_seq++;
                [cb signalEvent:io->io_ev value:io->io_seq];
            }
            id<MTLIOCommandBuffer> commit_cb = io->pending_cb;
            io->pending_cb = nil;
            io_track_committed_locked(io, commit_cb, io->io_seq, rel_cbs, &rel_cnt);
            [cb commit];
        }
        bs_lock_unlock(&io->io_lock);
        for (uint32_t i = 0u; i < rel_cnt; i++) [rel_cbs[i] release];
    }
    [raw_ev release];
    return rc;
}

int core_res_io_vt_wait_idle(bs_core_res_t *res, uint32_t timeout_ms) {
    core_res_io_t *io    = core_res_io_sub(res);
    id<MTLDevice> dev    = core_res_device(res);
    bs_core_sync_t *sync = core_res_sync(res);
    if (!io || !dev) return BS_CORE_ERR_INVALID;

    id<MTLIOCommandBuffer> pre_rel[CORE_IO_MAX_INFLIGHT];
    id<MTLIOCommandBuffer> post_rel[CORE_IO_MAX_INFLIGHT];
    uint32_t pre_cnt = 0u, post_cnt = 0u;
    id<MTLSharedEvent> ev = nil;
    uint64_t wait_seq = 0ull;
    int has_inflight = 0;
    uint32_t early_err_st = 0u;
    int32_t early_err_code = 0;
    int rc = BS_CORE_OK;
    @autoreleasepool {
        bs_lock_lock(&io->io_lock);
        if (io->pending_cb) {
            id<MTLIOCommandBuffer> pend = io->pending_cb;
            if (!io->io_ev) io->io_ev = [dev newSharedEvent];
            if (io->io_ev) {
                [pend addBarrier];
                io->io_seq++;
                [pend signalEvent:io->io_ev value:io->io_seq];
            }
            io->pending_cb = nil;
            io_track_committed_locked(io, pend, io->io_seq, pre_rel, &pre_cnt);
            [pend commit];
        } else {
            io_prune_completed_locked(io, 0ull, pre_rel, &pre_cnt);
        }
        has_inflight = (io->inflight_cnt > 0u) ? 1 : 0;
        ev           = io->io_ev ? [io->io_ev retain] : nil;
        wait_seq     = io->io_seq;
        if (!has_inflight && io->sticky_err_status != 0u) {
            early_err_st          = io->sticky_err_status;
            early_err_code        = io->sticky_err_code;
            io->sticky_err_status = 0u;
            io->sticky_err_code   = 0;
        }
        bs_lock_unlock(&io->io_lock);
        for (uint32_t i = 0u; i < pre_cnt; i++) [pre_rel[i] release];

        if (!has_inflight) {
            [ev release];
            if (early_err_st != 0u) {
                bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                                 "io_wait_status_err", __func__, early_err_st, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)early_err_code);
                return BS_CORE_ERR_DEVICE;
            }
            return BS_CORE_OK;
        }
        if (!ev || wait_seq == 0ull) {
            [ev release];
            return BS_CORE_ERR_DEVICE;
        }
        rc = core_sync_wait_shared_event(ev,
                                         sync ? core_sync_event_listener(sync) : nil,
                                         wait_seq, timeout_ms, NULL);
        if (rc == BS_CORE_OK) {
            uint32_t err_st = 0u;
            int32_t err_code = 0;
            bs_lock_lock(&io->io_lock);
            io_prune_completed_locked(io, wait_seq, post_rel, &post_cnt);
            err_st                = io->sticky_err_status;
            err_code              = io->sticky_err_code;
            io->sticky_err_status = 0u;
            io->sticky_err_code   = 0;
            bs_lock_unlock(&io->io_lock);
            for (uint32_t i = 0u; i < post_cnt; i++) [post_rel[i] release];
            if (err_st != 0u) {
                bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                                 "io_wait_status_err", __func__, err_st, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)err_code);
                rc = BS_CORE_ERR_DEVICE;
            }
        }
        [ev release];
    }
    return rc;
}

int core_res_io_vt_load_buffer(bs_core_res_t *res, bs_io_file_id file_id, uint64_t file_offset,
                               bs_buf_id dst_buf, uint64_t dst_offset, uint64_t byte_size) {
    if (!res || !BS_IO_FILE_ID_IS_VALID(file_id) || !BS_BUF_ID_IS_VALID(dst_buf) || byte_size == 0ull) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLBuffer> buf = core_resource_copy_buf(res, dst_buf);
    if (!buf) return BS_CORE_ERR_INVALID;
    int rc = core_resource_io_load_buffer(res, file_id, file_offset, buf, dst_offset, byte_size);
    if (rc == BS_CORE_OK) core_resource_buf_mark_written(res, dst_buf);
    [buf release];
    return rc;
}

int core_res_io_vt_load_texture(bs_core_res_t *res, bs_io_file_id file_id, bs_tex_id dst_tex,
                                const bs_core_io_load_tex_t *desc) {
    if (!res || !BS_IO_FILE_ID_IS_VALID(file_id) || !BS_TEX_ID_IS_VALID(dst_tex) || !desc) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLTexture> tex = core_resource_copy_tex(res, dst_tex);
    if (!tex) return BS_CORE_ERR_INVALID;
    int rc = core_resource_io_load_texture(res, file_id, desc, tex);
    if (rc == BS_CORE_OK) core_resource_tex_mark_written(res, dst_tex);
    [tex release];
    return rc;
}
