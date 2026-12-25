/*
 * Blacksmith/core/tests/test_bs_core_event_sync.mm
 * Strict TDD runtime verification (Option A Core Lane contracts):
 *   Event-driven GPU frame waits (core_sync->wait_frame, wait_idle, request_stop,
 *   encoder frame pacing, readback no-convoy, present drain, compile flush, queue race).
 */
#import <Foundation/Foundation.h>
#import <QuartzCore/CAMetalLayer.h>
#include "core_test_harness.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"

#include <mach/mach.h>
#include <mach/thread_info.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000ull);
}

static uint64_t thread_cpu_us(void) {
    thread_basic_info_data_t info;
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(mach_thread_self(), THREAD_BASIC_INFO,
                    (thread_info_t)&info, &count) != KERN_SUCCESS) {
        return 0ull;
    }
    uint64_t u = (uint64_t)info.user_time.seconds * 1000000ull + (uint64_t)info.user_time.microseconds;
    uint64_t s = (uint64_t)info.system_time.seconds * 1000000ull + (uint64_t)info.system_time.microseconds;
    return u + s;
}

typedef struct rb_sig_pumper_arg {
    pthread_t target;
    int       stop;
} rb_sig_pumper_arg_t;

static void rb_sig_preempt_handler(int sig) {
    (void)sig;
    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0 < 250000ull) {}
}

static void *rb_sig_pumper_thread(void *p) {
    rb_sig_pumper_arg_t *a = (rb_sig_pumper_arg_t *)p;
    struct timespec ts = { 0, 1500000 };
    while (!__atomic_load_n(&a->stop, __ATOMIC_ACQUIRE)) {
        pthread_kill(a->target, SIGUSR1);
        nanosleep(&ts, NULL);
    }
    return NULL;
}

extern "C" {
const uint8_t *test_core_event_sync_air_bytes(void);
uint32_t       test_core_event_sync_air_len(void);
}

static bs_cpso_id install_burn_pso(core_test_ctx_t *tc) {
    bs_lib_id lid = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_event_sync_air_bytes(),
                                       test_core_event_sync_air_len());
    if (!BS_LIB_ID_IS_VALID(lid)) return (bs_cpso_id){ 0ull };
    bs_core_compute_pso_desc_t cd;
    bs_mem_zero(NULL, &cd, sizeof(cd));
    snprintf(cd.cs_entry, sizeof(cd.cs_entry), "cs_burn");
    bs_cpso_id cid = tc->sv->submit_cpso(tc->sh, &cd, lid, NULL, 0u);
    if (!BS_CPSO_ID_IS_VALID(cid)) return (bs_cpso_id){ 0ull };
    tc->sv->flush_compiles(tc->sh);
    if (tc->sv->is_lib_ready(tc->sh, lid) != 1 || tc->sv->is_cpso_ready(tc->sh, cid) != 1) {
        return (bs_cpso_id){ 0ull };
    }
    return cid;
}

static void encode_burn_frame(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                              bs_buf_id buf_id, bs_cpso_id cpso_id,
                              uint32_t iters, uint32_t tgs, uint64_t frame_n) {
    tc->cv->enc_begin(enc);
    core_test_enc_bind_buf(tc, enc, 0u, buf_id, 0u);
    tc->cv->enc_set_inline_bytes(enc, 1u, &iters, sizeof(iters));
    core_test_enc_dispatch(tc, enc, cpso_id, tgs, 1u, 1u, 64u, 1u, 1u);
    tc->cv->enc_end(enc);
    bs_core_cmd_enc_t *encs[1] = { enc };
    tc->dv->commit_encoders(tc->disp, encs, 1u, frame_n);
}

typedef struct stop_wait_arg {
    core_test_ctx_t *tc;
    uint64_t         target_n;
    uint32_t         timeout_ms;
    volatile int     started;
    int              rc;
    uint64_t         elapsed_us;
} stop_wait_arg_t;

static void *stop_wait_thread(void *p) {
    stop_wait_arg_t *a = (stop_wait_arg_t *)p;
    __atomic_store_n(&a->started, 1, __ATOMIC_RELEASE);
    uint64_t t0 = mono_us();
    a->rc = a->tc->yv->wait_frame(a->tc->sync, a->target_n, a->timeout_ms);
    a->elapsed_us = mono_us() - t0;
    return NULL;
}

static int pred_int_nonzero(void *ctx) {
    return __atomic_load_n((int *)ctx, __ATOMIC_ACQUIRE) != 0;
}

typedef struct rb_convoy_arg {
    core_test_ctx_t *tc;
    bs_tex_id        tex_id;
    bs_waitword_t    ready_ww;
    int              started;
    int              finished;
    int              rc;
    uint64_t         elapsed_us;
    uint8_t          px[16 * 16 * 4];
} rb_convoy_arg_t;

static void *rb_convoy_thread(void *p) {
    rb_convoy_arg_t *a = (rb_convoy_arg_t *)p;
    __atomic_store_n(&a->started, 1, __ATOMIC_RELEASE);
    bs_waitword_wake_all(&a->ready_ww);
    uint64_t t0 = mono_us();
    a->rc = a->tc->cv->readback_texture(a->tc->cmd, a->tex_id, 0u, 10u, 1u,
                                        16u, 16u, 64u, a->px, sizeof(a->px));
    a->elapsed_us = mono_us() - t0;
    __atomic_store_n(&a->finished, 1, __ATOMIC_RELEASE);
    return NULL;
}

typedef struct queue_race_arg {
    core_test_ctx_t   *tc;
    bs_core_cmd_enc_t *enc;
    uint32_t           queue_idx;
    uint64_t           frame_n;
    volatile uint32_t *ready_cnt;
    volatile int      *go_flag;
    int                rc;
} queue_race_arg_t;

static void *queue_race_worker(void *p) {
    queue_race_arg_t *a = (queue_race_arg_t *)p;
    __atomic_fetch_add(a->ready_cnt, 1u, __ATOMIC_ACQ_REL);
    while (!__atomic_load_n(a->go_flag, __ATOMIC_ACQUIRE)) {}
    bs_core_cmd_enc_t *encs[1] = { a->enc };
    if (a->queue_idx == BS_CORE_QUEUE_GRAPHICS) {
        a->tc->dv->commit_encoders(a->tc->disp, encs, 1u, a->frame_n);
        a->rc = BS_CORE_OK;
    } else {
        a->rc = a->tc->dv->commit_on_queue(a->tc->disp, BS_CORE_QUEUE_COMPUTE, encs, 1u, a->frame_n);
    }
    return NULL;
}

static void noop_fault_cb(void *ctx, uint32_t code) {
    (void)code;
    if (ctx) __atomic_fetch_add((uint32_t *)ctx, 1u, __ATOMIC_RELAXED);
}

typedef struct done_cb_rec {
    uint32_t calls;
    uint64_t last_serial;
} done_cb_rec_t;

static void count_done_cb(void *ctx, uint64_t serial) {
    done_cb_rec_t *r = (done_cb_rec_t *)ctx;
    if (!r) return;
    __atomic_fetch_add(&r->calls, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&r->last_serial, serial, __ATOMIC_RELEASE);
}

typedef struct ev_stop_wait_arg {
    core_test_ctx_t *tc;
    bs_event_id      ev_id;
    volatile int     started;
    int              rc;
    uint64_t         elapsed_us;
} ev_stop_wait_arg_t;

static void *ev_stop_wait_thread(void *p) {
    ev_stop_wait_arg_t *a = (ev_stop_wait_arg_t *)p;
    __atomic_store_n(&a->started, 1, __ATOMIC_RELEASE);
    uint64_t t0 = mono_us();
    a->rc = a->tc->yv->event_wait_cpu(a->tc->sync, a->ev_id, 999ull, 5000u);
    a->elapsed_us = mono_us() - t0;
    return NULL;
}

typedef struct poll_race_arg {
    core_test_ctx_t *tc;
    volatile int    *go;
    volatile int    *ready;
} poll_race_arg_t;

static void *poll_race_thread(void *p) {
    poll_race_arg_t *a = (poll_race_arg_t *)p;
    __atomic_fetch_add(a->ready, 1, __ATOMIC_ACQ_REL);
    while (!__atomic_load_n(a->go, __ATOMIC_ACQUIRE)) {}
    (void)a->tc->yv->poll_done(a->tc->sync);
    return NULL;
}

int main(void) {
    int fails = 0;

    const uint32_t uma_bytes = 64u * 1024u;
    void *uma_pool = bs_mem_host_alloc(NULL, uma_bytes, 16384u);
    if (!uma_pool) {
        fprintf(stderr, "[FAIL] uma_pool alloc failed\n");
        return 1;
    }
    bs_mem_zero(NULL, uma_pool, uma_bytes);

    bs_core_create_info_t ci;
    bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.uma_pool_base  = (const uint8_t *)uma_pool;
    ci.uma_pool_bytes = uma_bytes;
    core_test_ctx_t tc;
    if (!core_test_init(&tc, &ci)) {
        fprintf(stderr, "[FAIL] core_test_init failed\n");
        bs_mem_host_free(NULL, uma_pool);
        return 1;
    }

    core_test_buf_t burn_buf;
    if (!core_test_buf_create(&tc, 64u * 1024u * sizeof(uint32_t), NULL, 0u, &burn_buf)) {
        fprintf(stderr, "[FAIL] burn_buf create failed\n");
        core_test_destroy(&tc);
        bs_mem_host_free(NULL, uma_pool);
        return 1;
    }
    bs_cpso_id burn_cpso = install_burn_pso(&tc);
    if (!BS_CPSO_ID_IS_VALID(burn_cpso)) {
        fprintf(stderr, "[FAIL] install_burn_pso failed\n");
        core_test_destroy(&tc);
        bs_mem_host_free(NULL, uma_pool);
        return 1;
    }
    bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);

    /* T1: wait_frame blocks cleanly on in-flight GPU work and returns BS_CORE_OK */
    {
        encode_burn_frame(&tc, enc, burn_buf.buf_id, burn_cpso, 5000u, 64u, 1ull);
        int rc = tc.yv->wait_frame(tc.sync, 1ull, 3000u);
        uint64_t done_n = tc.yv->done_serial(tc.sync);
        uint32_t *out = (uint32_t *)burn_buf.cpu;
        if (rc != BS_CORE_OK || done_n < 1ull || !out || out[0] == 0u) {
            fprintf(stderr, "[FAIL] T1_WAIT_FRAME_GPU: rc=%d done=%llu out0=%u\n",
                    rc, (unsigned long long)done_n, out ? out[0] : 0u);
            fails++;
        } else {
            printf("[PASS] T1_WAIT_FRAME_GPU: rc=0 done=%llu out0=0x%08x\n",
                   (unsigned long long)done_n, out[0]);
        }
    }

    /* T2: Empty-commit frame advances completion and wait_frame returns immediately */
    {
        uint64_t t0 = mono_us();
        tc.dv->commit_encoders(tc.disp, NULL, 0u, 2ull);
        int rc = tc.yv->wait_frame(tc.sync, 2ull, 1000u);
        uint64_t dt = mono_us() - t0;
        if (rc != BS_CORE_OK || dt > 10000ull) {
            fprintf(stderr, "[FAIL] T2_WAIT_FRAME_EMPTY_COMMIT: rc=%d dt=%lluus\n",
                    rc, (unsigned long long)dt);
            fails++;
        } else {
            printf("[PASS] T2_WAIT_FRAME_EMPTY_COMMIT: rc=0 dt=%lluus\n", (unsigned long long)dt);
        }
    }

    /* T3: Already-completed frame returns immediately without blocking */
    {
        uint64_t t0 = mono_us();
        int rc = tc.yv->wait_frame(tc.sync, 1ull, 100u);
        uint64_t dt = mono_us() - t0;
        if (rc != BS_CORE_OK || dt > 1000ull) {
            fprintf(stderr, "[FAIL] T3_WAIT_FRAME_ALREADY_DONE: rc=%d dt=%lluus\n",
                    rc, (unsigned long long)dt);
            fails++;
        } else {
            printf("[PASS] T3_WAIT_FRAME_ALREADY_DONE: rc=0 dt=%lluus\n", (unsigned long long)dt);
        }
    }

    /* T4: Unsignaled future frame honors finite timeout cleanly */
    {
        uint64_t t0 = mono_us();
        int rc = tc.yv->wait_frame(tc.sync, 999999ull, 25u);
        uint64_t dt = mono_us() - t0;
        if (rc == BS_CORE_OK || dt < 15000ull || dt > 250000ull) {
            fprintf(stderr, "[FAIL] T4_WAIT_FRAME_TIMEOUT: rc=%d dt=%lluus\n",
                    rc, (unsigned long long)dt);
            fails++;
        } else {
            printf("[PASS] T4_WAIT_FRAME_TIMEOUT: rc=%d dt=%lluus\n", rc, (unsigned long long)dt);
        }
    }

    /* T5: GPU-bound frame pacing in core_cmd_enc_ensure_cmdbuf sleeps with low CPU & wakeups */
    {
        /* Queue 3 heavy frames (~50ms total) to fill all BS_CORE_MAX_IN_FLIGHT=3 allocator slots */
        encode_burn_frame(&tc, enc, burn_buf.buf_id, burn_cpso, 450000u, 512u, 3ull);
        encode_burn_frame(&tc, enc, burn_buf.buf_id, burn_cpso, 450000u, 512u, 4ull);
        encode_burn_frame(&tc, enc, burn_buf.buf_id, burn_cpso, 450000u, 512u, 5ull);
        /* Frame 6 forces encoder ring pacing to wait for frame 3 to finish on GPU */
        uint64_t wall0 = mono_us();
        uint64_t cpu0  = thread_cpu_us();
        encode_burn_frame(&tc, enc, burn_buf.buf_id, burn_cpso, 1000u, 16u, 6ull);
        uint64_t cpu_dt  = thread_cpu_us() - cpu0;
        uint64_t wall_dt = mono_us() - wall0;
        uint64_t done_n  = tc.yv->wait_idle(tc.sync, 5000u);
        if (done_n < 6ull || wall_dt < 10000ull || cpu_dt > 500ull) {
            fprintf(stderr, "[FAIL] T5_ENSURE_CMDBUF_LOW_CPU: done=%llu wall=%lluus cpu=%lluus\n",
                    (unsigned long long)done_n,
                    (unsigned long long)wall_dt,
                    (unsigned long long)cpu_dt);
            fails++;
        } else {
            printf("[PASS] T5_ENSURE_CMDBUF_LOW_CPU: done=%llu wall=%lluus cpu=%lluus\n",
                   (unsigned long long)done_n,
                   (unsigned long long)wall_dt,
                   (unsigned long long)cpu_dt);
        }
    }

    /* T7: readback_texture (CPU readback) behind heavy GPU work uses kernel event wait */
    bs_tex_id rb_tex = { 0ull };
    {
        bs_core_texture_desc_t td;
        bs_mem_zero(NULL, &td, sizeof(td));
        td.width        = 16u;
        td.height       = 16u;
        td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        td.mip_levels   = 1u;
        td.sample_count = 1u;
        td.usage_flags  = 3u; /* ShaderRead | RenderTarget */
        rb_tex = tc.mv->create_tex(tc.res, &td);
        if (!BS_TEX_ID_IS_VALID(rb_tex)) {
            fprintf(stderr, "[FAIL] T7_READBACK_CPU_LOW_CPU: create_tex failed\n");
            fails++;
        } else {
            /* Clear texture to solid green (0,255,0,255) + queue heavy GPU burn right before readback */
            tc.cv->enc_begin(enc);
            bs_core_pass_desc_t pd;
            bs_mem_zero(NULL, &pd, sizeof(pd));
            pd.load_action   = BS_CORE_LOAD_CLEAR;
            pd.store_action  = BS_CORE_STORE_STORE;
            pd.clear_rgba[1] = 1.0f;
            pd.clear_rgba[3] = 1.0f;
            core_test_enc_begin_pass_tex(&tc, enc, &pd, rb_tex, (bs_tex_id){ 0ull });
            tc.cv->enc_end_pass(enc);
            tc.cv->enc_end(enc);
            bs_core_cmd_enc_t *encs[1] = { enc };
            tc.dv->commit_encoders(tc.disp, encs, 1u, 7ull);

            /* Warm up one-time AGX Metal 4 copyFromTexture:toBuffer: driver init (matching T10/T11)
             * so T7 measures the steady-state kernel event wait CPU budget, not driver cold-start. */
            uint8_t px[16 * 16 * 4];
            bs_mem_zero(NULL, px, sizeof(px));
            (void)tc.cv->readback_texture(tc.cmd, rb_tex, 0u, 10u, 1u, 16u, 16u, 64u, px, sizeof(px));

            encode_burn_frame(&tc, enc, burn_buf.buf_id, burn_cpso, 450000u, 512u, 8ull);

            bs_mem_zero(NULL, px, sizeof(px));
            uint64_t wall0 = mono_us();
            uint64_t cpu0  = thread_cpu_us();
            int rc = tc.cv->readback_texture(tc.cmd, rb_tex, 0u, 10u, 1u, 16u, 16u, 64u, px, sizeof(px));
            uint64_t cpu_dt  = thread_cpu_us() - cpu0;
            uint64_t wall_dt = mono_us() - wall0;
            if (rc != BS_CORE_OK || px[0] != 0u || px[1] != 255u || px[2] != 0u || px[3] != 255u ||
                wall_dt < 5000ull || cpu_dt > 500ull) {
                fprintf(stderr, "[FAIL] T7_READBACK_CPU_LOW_CPU: rc=%d px=(%u,%u,%u,%u) wall=%lluus cpu=%lluus\n",
                        rc, px[0], px[1], px[2], px[3],
                        (unsigned long long)wall_dt, (unsigned long long)cpu_dt);
                fails++;
            } else {
                printf("[PASS] T7_READBACK_CPU_LOW_CPU: rc=0 px=(%u,%u,%u,%u) wall=%lluus cpu=%lluus\n",
                       px[0], px[1], px[2], px[3],
                       (unsigned long long)wall_dt, (unsigned long long)cpu_dt);
            }
        }
    }

    /* T8: UMA tex->UMA readback (copy_kind=4) behind heavy GPU work uses kernel event wait */
    {
        encode_burn_frame(&tc, enc, burn_buf.buf_id, burn_cpso, 450000u, 512u, 9ull);
        bs_core_cmd_blit_ids_t bids;
        bs_mem_zero(NULL, &bids, sizeof(bids));
        bids.src_tex    = rb_tex;
        bids.dst_is_uma = 1u;
        bs_core_blit_copy_t bc;
        bs_mem_zero(NULL, &bc, sizeof(bc));
        bc.copy_kind     = 4u; /* tex -> UMA readback */
        bc.dst_slot      = 0xFFFFFFFFu;
        bc.dst_offset    = 0u;
        bc.width         = 16u;
        bc.height        = 16u;
        bc.bytes_per_row = 64u;
        bc.byte_size     = 16u * 16u * 4u;
        bs_mem_zero(NULL, uma_pool, bc.byte_size);
        uint64_t wall0 = mono_us();
        uint64_t cpu0  = thread_cpu_us();
        tc.cv->enc_blit_copy(enc, &bids, &bc);
        uint64_t cpu_dt  = thread_cpu_us() - cpu0;
        uint64_t wall_dt = mono_us() - wall0;
        const uint8_t *px = (const uint8_t *)uma_pool;
        if (px[0] != 0u || px[1] != 255u || px[2] != 0u || px[3] != 255u ||
            wall_dt < 5000ull || cpu_dt > 500ull) {
            fprintf(stderr, "[FAIL] T8_READBACK_UMA_LOW_CPU: px=(%u,%u,%u,%u) wall=%lluus cpu=%lluus\n",
                    px[0], px[1], px[2], px[3],
                    (unsigned long long)wall_dt, (unsigned long long)cpu_dt);
            fails++;
        } else {
            printf("[PASS] T8_READBACK_UMA_LOW_CPU: px=(%u,%u,%u,%u) wall=%lluus cpu=%lluus\n",
                   px[0], px[1], px[2], px[3],
                   (unsigned long long)wall_dt, (unsigned long long)cpu_dt);
        }
        (void)tc.yv->wait_idle(tc.sync, 5000u);
    }

    /* T9: Shot 1.2b — CPU readback must release queue_lock before GPU wait (no cross-thread convoy) */
    {
        encode_burn_frame(&tc, enc, burn_buf.buf_id, burn_cpso, 450000u, 512u, 10ull);
        rb_convoy_arg_t arg;
        bs_mem_zero(NULL, &arg, sizeof(arg));
        arg.tc     = &tc;
        arg.tex_id = rb_tex;
        pthread_t th;
        pthread_create(&th, NULL, rb_convoy_thread, &arg);
        int wrc = bs_waitword_wait(&arg.ready_ww, pred_int_nonzero, &arg.started, 5000u);

        uint64_t c0 = mono_us();
        tc.dv->commit_encoders(tc.disp, NULL, 0u, 11ull);
        uint64_t commit_us = mono_us() - c0;
        int finished_during_commit = __atomic_load_n(&arg.finished, __ATOMIC_ACQUIRE);

        pthread_join(th, NULL);
        if (wrc != BS_FUTEX_OK || finished_during_commit != 0 || arg.rc != BS_CORE_OK ||
            arg.px[0] != 0u || arg.px[1] != 255u || arg.px[2] != 0u || arg.px[3] != 255u ||
            arg.elapsed_us < 10000ull || commit_us >= 5000ull) {
            fprintf(stderr,
                    "[FAIL] T9_READBACK_CPU_NO_QUEUE_CONVOY: wrc=%d fin=%d rb_rc=%d px=(%u,%u,%u,%u) rb_wall=%lluus commit_wait=%lluus\n",
                    wrc, finished_during_commit, arg.rc, arg.px[0], arg.px[1], arg.px[2], arg.px[3],
                    (unsigned long long)arg.elapsed_us, (unsigned long long)commit_us);
            fails++;
        } else {
            printf("[PASS] T9_READBACK_CPU_NO_QUEUE_CONVOY: px=(%u,%u,%u,%u) rb_wall=%lluus commit_wait=%lluus\n",
                   arg.px[0], arg.px[1], arg.px[2], arg.px[3],
                   (unsigned long long)arg.elapsed_us, (unsigned long long)commit_us);
        }
        (void)tc.yv->wait_idle(tc.sync, 5000u);
    }

    /* T10: Shot 1.3c — present_inflight drain uses bs_waitword_t (0 usleep wakeups, low CPU) */
    {
        @autoreleasepool {
            CAMetalLayer *layer = [CAMetalLayer layer];
            layer.drawableSize = CGSizeMake(64.0, 64.0);
            bs_core_create_info_t mci;
            bs_mem_zero(NULL, &mci, sizeof(mci));
            mci.metal_layer   = (__bridge void *)layer;
            mci.disable_vsync = 1u;
            core_test_ctx_t mtc;
            if (!core_test_init(&mtc, &mci)) {
                fprintf(stderr, "[FAIL] T10_PRESENT_INFLIGHT_DRAIN_EVENT: mtc create failed\n");
                fails++;
            } else {
                bs_core_cmd_enc_t *menc = mtc.cv->enc_primary(mtc.cmd);
                core_test_buf_t mbuf;
                bs_cpso_id mcpso = install_burn_pso(&mtc);
                int m_ok = core_test_buf_create(&mtc, 512u * 64u * 4u, NULL, 0u, &mbuf) &&
                           BS_CPSO_ID_IS_VALID(mcpso);

                bs_core_texture_desc_t td;
                bs_mem_zero(NULL, &td, sizeof(td));
                td.width = 64u; td.height = 64u;
                td.pixel_format = BS_CORE_FMT_BGRA8_UNORM; td.mip_levels = 1u;
                td.sample_count = 1u; td.usage_flags = 3u;
                bs_tex_id mtex0 = mtc.mv->create_tex(mtc.res, &td);
                td.width = 96u; td.height = 96u;
                bs_tex_id mtex1 = mtc.mv->create_tex(mtc.res, &td);
                m_ok = m_ok && BS_TEX_ID_IS_VALID(mtex0) && BS_TEX_ID_IS_VALID(mtex1);
                if (!m_ok) {
                    fprintf(stderr, "[FAIL] T10_PRESENT_INFLIGHT_DRAIN_EVENT: setup or burn PSO failed\n");
                    fails++;
                }

                /* Warm up flip magazine at 64x64 */
                mtc.cv->enc_begin(menc);
                mtc.dv->present_copy(mtc.disp, menc, mtex0, 1ull);
                mtc.cv->enc_end(menc);
                core_test_commit_wait(&mtc, menc, 1ull);

                /* 8 alternating resize drains behind a ~16 ms GPU burn: assert kernel-parked low CPU */
                uint64_t total_cpu_us = 0ull;
                uint64_t total_wall_us = 0ull;
                bs_tex_id cur_tex = mtex0;
                uint64_t fn = 2ull;
                const uint32_t kTrials = 8u;
                for (uint32_t tr = 0u; tr < kTrials; tr++) {
                    bs_tex_id next_tex = (cur_tex.raw == mtex0.raw) ? mtex1 : mtex0;
                    mtc.cv->enc_begin(menc);
                    core_test_enc_bind_buf(&mtc, menc, 0u, mbuf.buf_id, 0u);
                    uint32_t iters = 220000u;
                    mtc.cv->enc_set_inline_bytes(menc, 1u, &iters, sizeof(iters));
                    core_test_enc_dispatch(&mtc, menc, mcpso, 512u, 1u, 1u, 64u, 1u, 1u);
                    mtc.dv->present_copy(mtc.disp, menc, cur_tex, fn);
                    mtc.cv->enc_end(menc);
                    bs_core_cmd_enc_t *mencs[1] = { menc };
                    mtc.dv->commit_encoders(mtc.disp, mencs, 1u, fn);
                    fn++;

                    mtc.cv->enc_begin(menc);
                    uint64_t w0 = mono_us();
                    uint64_t c0 = thread_cpu_us();
                    mtc.dv->present_copy(mtc.disp, menc, next_tex, fn);
                    uint64_t c1 = thread_cpu_us();
                    uint64_t w1 = mono_us();
                    total_cpu_us += (c1 - c0);
                    total_wall_us += (w1 - w0);

                    mtc.cv->enc_end(menc);
                    core_test_commit_wait(&mtc, menc, fn);
                    fn++;
                    cur_tex = next_tex;
                }
                uint64_t avg_cpu = total_cpu_us / kTrials;
                uint64_t avg_wall = total_wall_us / kTrials;
                if (avg_wall < 5000ull || avg_cpu > 200ull) {
                    fprintf(stderr,
                            "[FAIL] T10_PRESENT_INFLIGHT_DRAIN_EVENT: avg_wall=%lluus avg_cpu=%lluus\n",
                            (unsigned long long)avg_wall,
                            (unsigned long long)avg_cpu);
                    fails++;
                } else {
                    printf("[PASS] T10_PRESENT_INFLIGHT_DRAIN_EVENT: avg_wall=%lluus avg_cpu=%lluus\n",
                           (unsigned long long)avg_wall,
                           (unsigned long long)avg_cpu);
                }
                core_test_destroy(&mtc);
            }
        }
    }

    /* T11: flush_compiles must wake via event (< 1000us avg) rather than usleep(5000) */
    {
        (void)tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                test_core_event_sync_air_bytes(), test_core_event_sync_air_len());
        tc.sv->flush_compiles(tc.sh);

        const uint32_t kTrials = 10u;
        uint64_t total_us = 0ull;
        for (uint32_t i = 0u; i < kTrials; i++) {
            (void)tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                    test_core_event_sync_air_bytes(), test_core_event_sync_air_len());
            uint64_t t0 = mono_us();
            tc.sv->flush_compiles(tc.sh);
            total_us += (mono_us() - t0);
        }
        uint64_t avg_us = total_us / kTrials;
        if (avg_us >= 1000ull) {
            fprintf(stderr, "[FAIL] T11_FLUSH_COMPILES_EVENT_WAKE: avg_flush=%lluus (expected < 1000us; usleep(5000) active!)\n",
                    (unsigned long long)avg_us);
            fails++;
        } else {
            printf("[PASS] T11_FLUSH_COMPILES_EVENT_WAKE: avg_flush=%lluus\n",
                   (unsigned long long)avg_us);
        }
    }

    /* T12: Unflushed compute PSO + render PSO waits wake via bs_waitword_t and produce exact GPU pixels */
    {
        core_test_buf_t stamp_buf;
        (void)core_test_buf_create(&tc, 256u, NULL, 0u, &stamp_buf);
        uint32_t *out_p = (uint32_t *)stamp_buf.cpu;
        if (out_p) bs_mem_zero(NULL, out_p, 256u);

        bs_lib_id cs_lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                             test_core_event_sync_air_bytes(),
                                             test_core_event_sync_air_len());
        bs_core_compute_pso_desc_t cd;
        bs_mem_zero(NULL, &cd, sizeof(cd));
        snprintf(cd.cs_entry, sizeof(cd.cs_entry), "cs_stamp");
        bs_cpso_id stamp_cpso = tc.sv->submit_cpso(tc.sh, &cd, cs_lib, NULL, 0u);

        /* Immediately dispatch WITHOUT flush_compiles -> exercises core_shader_wait_cpso */
        tc.cv->enc_begin(enc);
        core_test_enc_bind_buf(&tc, enc, 0u, stamp_buf.buf_id, 0u);
        core_test_enc_dispatch(&tc, enc, stamp_cpso, 1u, 1u, 1u, 8u, 1u, 1u);
        tc.cv->enc_end(enc);
        uint64_t f_cs = 50ull;
        bs_core_cmd_enc_t *encs[1] = { enc };
        tc.dv->commit_encoders(tc.disp, encs, 1u, f_cs);
        int cs_wrc = tc.yv->wait_frame(tc.sync, f_cs, 5000u);
        uint32_t got_cs = out_p ? out_p[0] : 0u;

        /* Render PSO wait path: fresh 16x16 RGBA8 texture + unflushed render PSO draw */
        bs_core_texture_desc_t td;
        bs_mem_zero(NULL, &td, sizeof(td));
        td.width = 16u; td.height = 16u;
        td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td.mip_levels = 1u;
        td.sample_count = 1u; td.usage_flags = 3u;
        bs_tex_id mag_tex = tc.mv->create_tex(tc.res, &td);

        bs_lib_id gfx_lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                              test_core_event_sync_air_bytes(),
                                              test_core_event_sync_air_len());
        bs_core_pso_desc_t pd;
        bs_mem_zero(NULL, &pd, sizeof(pd));
        pd.color_format = BS_CORE_FMT_RGBA8_UNORM;
        snprintf(pd.vs_entry, sizeof(pd.vs_entry), "vs_tri");
        snprintf(pd.fs_entry, sizeof(pd.fs_entry), "fs_mag");
        bs_pso_id mag_pso = tc.sv->submit_pso(tc.sh, &pd, gfx_lib, gfx_lib, NULL, 0u, NULL, 0u);

        /* Immediately draw WITHOUT flush_compiles -> exercises core_shader_wait_pso */
        tc.cv->enc_begin(enc);
        bs_core_pass_desc_t rpd;
        bs_mem_zero(NULL, &rpd, sizeof(rpd));
        rpd.load_action = BS_CORE_LOAD_CLEAR; rpd.store_action = BS_CORE_STORE_STORE;
        core_test_enc_begin_pass_tex(&tc, enc, &rpd, mag_tex, (bs_tex_id){ 0ull });
        core_test_enc_set_pso(&tc, enc, mag_pso);
        bs_core_draw_t dr;
        bs_mem_zero(NULL, &dr, sizeof(dr));
        dr.prim_type = 3u; dr.vertex_count = 3u; dr.instance_count = 1u;
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        uint64_t f_gfx = 51ull;
        tc.dv->commit_encoders(tc.disp, encs, 1u, f_gfx);
        int gfx_wrc = tc.yv->wait_frame(tc.sync, f_gfx, 5000u);

        uint8_t px[16u * 16u * 4u];
        bs_mem_zero(NULL, px, sizeof(px));
        int rb_rc = tc.cv->readback_texture(tc.cmd, mag_tex, 0u, 71u, 1u,
                                            16u, 16u, 16u * 4u, px, (uint32_t)sizeof(px));
        uint32_t mid = (8u * 16u + 8u) * 4u;
        if (cs_wrc != BS_CORE_OK || got_cs != 0xC0DEC0DEu ||
            gfx_wrc != BS_CORE_OK || rb_rc != BS_CORE_OK ||
            px[mid] != 255u || px[mid + 1u] != 0u || px[mid + 2u] != 255u || px[mid + 3u] != 255u) {
            fprintf(stderr, "[FAIL] T12_WAIT_PSO_AND_CPSO_EVENT: cs=(%d,0x%08x) gfx=(%d,%d) px=(%u,%u,%u,%u)\n",
                    cs_wrc, got_cs, gfx_wrc, rb_rc, px[mid], px[mid + 1u], px[mid + 2u], px[mid + 3u]);
            fails++;
        } else {
            printf("[PASS] T12_WAIT_PSO_AND_CPSO_EVENT: cs=0x%08x gfx_px=(%u,%u,%u,%u)\n",
                   got_cs, px[mid], px[mid + 1u], px[mid + 2u], px[mid + 3u]);
        }
    }

    /* T6: request_stop wakes a thread blocked in wait_frame promptly (< 50ms) */
    {
        stop_wait_arg_t arg;
        bs_mem_zero(NULL, &arg, sizeof(arg));
        arg.tc         = &tc;
        arg.target_n   = 999999ull;
        arg.timeout_ms = 5000u;
        pthread_t th;
        pthread_create(&th, NULL, stop_wait_thread, &arg);
        while (!__atomic_load_n(&arg.started, __ATOMIC_ACQUIRE)) {}
        struct timespec rq = { 0, 15000000L }; /* 15 ms so waiter is parked in waitword */
        nanosleep(&rq, NULL);
        uint64_t t_stop = mono_us();
        tc.yv->request_stop(tc.sync);
        pthread_join(th, NULL);
        uint64_t wake_dt = mono_us() - t_stop;
        if (arg.rc == BS_CORE_OK || wake_dt > 50000ull) {
            fprintf(stderr, "[FAIL] T6_WAIT_FRAME_STOP_WAKEUP: rc=%d wake=%lluus total=%lluus\n",
                    arg.rc, (unsigned long long)wake_dt, (unsigned long long)arg.elapsed_us);
            fails++;
        } else {
            printf("[PASS] T6_WAIT_FRAME_STOP_WAKEUP: rc=%d wake=%lluus total=%lluus\n",
                   arg.rc, (unsigned long long)wake_dt, (unsigned long long)arg.elapsed_us);
        }
    }

    /* T13: Concurrent commit_encoders + commit_on_queue(COMPUTE) lazy init race stress */
    {
        int t13_fails = 0;
        const uint32_t kIters = 24u;
        for (uint32_t it = 0u; it < kIters; it++) {
            uint32_t fault_cnt = 0u;
            bs_core_create_info_t rci;
            bs_mem_zero(NULL, &rci, sizeof(rci));
            rci.fault_cb  = noop_fault_cb;
            rci.fault_ctx = &fault_cnt;
            core_test_ctx_t rtc;
            if (!core_test_init(&rtc, &rci)) { t13_fails++; break; }

            /* Create 3 dst buffers + 1 src seed buffer for blit work */
            uint32_t seed[4] = { 0x11110000u + it, 0x22220000u + it, 0x33330000u + it, 0x44440000u + it };
            core_test_buf_t rseed, rdst[3];
            (void)core_test_buf_create(&rtc, 64u, seed, sizeof(seed), &rseed);
            for (uint32_t i = 0u; i < 3u; i++) {
                (void)core_test_buf_create(&rtc, 64u, NULL, 0u, &rdst[i]);
            }

            bs_core_cmd_enc_t *rencs[3];
            for (uint32_t i = 0u; i < 3u; i++) {
                rencs[i] = rtc.cv->enc_create(rtc.cmd, 0u);
                if (!rencs[i]) { t13_fails++; break; }
                rtc.cv->enc_begin(rencs[i]);
                bs_core_cmd_blit_ids_t bids;
                bs_mem_zero(NULL, &bids, sizeof(bids));
                bids.src_buf = rseed.buf_id;
                bids.dst_buf = rdst[i].buf_id;
                bs_core_blit_copy_t bc;
                bs_mem_zero(NULL, &bc, sizeof(bc));
                bc.copy_kind = 0u; bc.byte_size = 16u;
                rtc.cv->enc_blit_copy(rencs[i], &bids, &bc);
                rtc.cv->enc_end(rencs[i]);
            }

            volatile uint32_t ready_cnt = 0u;
            volatile int go_flag = 0;
            queue_race_arg_t qa[3];
            pthread_t qth[3];
            const uint32_t qidx[3] = { BS_CORE_QUEUE_GRAPHICS, BS_CORE_QUEUE_COMPUTE, BS_CORE_QUEUE_COMPUTE };
            for (uint32_t i = 0u; i < 3u; i++) {
                bs_mem_zero(NULL, &qa[i], sizeof(qa[i]));
                qa[i].tc        = &rtc;
                qa[i].enc       = rencs[i];
                qa[i].queue_idx = qidx[i];
                qa[i].frame_n   = (uint64_t)(i + 1u);
                qa[i].ready_cnt = &ready_cnt;
                qa[i].go_flag   = &go_flag;
                pthread_create(&qth[i], NULL, queue_race_worker, &qa[i]);
            }
            while (__atomic_load_n(&ready_cnt, __ATOMIC_ACQUIRE) < 3u) {}
            __atomic_store_n(&go_flag, 1, __ATOMIC_RELEASE);
            for (uint32_t i = 0u; i < 3u; i++) {
                pthread_join(qth[i], NULL);
                if (qa[i].rc != BS_CORE_OK) t13_fails++;
            }
            (void)rtc.yv->wait_idle(rtc.sync, 5000u);

            for (uint32_t i = 0u; i < 3u; i++) {
                uint32_t *p = (uint32_t *)rdst[i].cpu;
                if (!p || p[0] != seed[0] || p[3] != seed[3]) t13_fails++;
                rtc.cv->enc_destroy(rencs[i]);
            }
            core_test_destroy(&rtc);
            if (fault_cnt != 0u) t13_fails++;
        }
        if (t13_fails != 0) {
            fprintf(stderr, "[FAIL] T13_CONCURRENT_QUEUE_LAZY_INIT: fails=%d\n", t13_fails);
            fails++;
        } else {
            printf("[PASS] T13_CONCURRENT_QUEUE_LAZY_INIT: %u/%u fresh-core GFX+COMPUTE+COMPUTE races clean\n",
                   kIters, kIters);
        }
    }

    /* T14: Core Sync event table supports >256 simultaneous live MTLSharedEvents (cap=4095) */
    {
        core_test_ctx_t etc;
        int ok14 = core_test_init(&etc, NULL);
        const uint32_t kN = 320u;
        bs_event_id evs[320];
        bs_mem_zero(NULL, evs, sizeof(evs));
        uint32_t created = 0u;
        if (ok14) {
            for (uint32_t i = 0u; i < kN; i++) {
                evs[i] = etc.yv->create_event(etc.sync, BS_CORE_EVENT_SHARED, (uint64_t)(i + 1u));
                if (!BS_EVENT_ID_IS_VALID(evs[i])) { ok14 = 0; break; }
                created++;
            }
            bs_core_sync_stats_t s0;
            bs_mem_zero(NULL, &s0, sizeof(s0));
            etc.yv->get_stats(etc.sync, &s0);
            uint64_t v_last = ok14 ? etc.yv->event_value(etc.sync, evs[kN - 1u]) : 0ull;
            int sig_rc = ok14 ? etc.yv->event_signal_cpu(etc.sync, evs[kN - 1u], 777ull) : BS_CORE_ERR_INVALID;
            uint64_t v_after = ok14 ? etc.yv->event_value(etc.sync, evs[kN - 1u]) : 0ull;
            for (uint32_t i = 0u; i < created; i++) {
                etc.yv->destroy_event(etc.sync, evs[i], 0ull);
            }
            bs_core_sync_stats_t s1;
            bs_mem_zero(NULL, &s1, sizeof(s1));
            etc.yv->get_stats(etc.sync, &s1);
            ok14 = ok14 && (created == kN) && (s0.live_events == kN) &&
                   (v_last == (uint64_t)kN) && (sig_rc == BS_CORE_OK) &&
                   (v_after == 777ull) && (s1.live_events == 0u);
            core_test_destroy(&etc);
        }
        if (!ok14) {
            fprintf(stderr, "[FAIL] T14_CORE_SYNC_EVENT_CAP_4096: created=%u/%u\n", created, kN);
            fails++;
        } else {
            printf("[PASS] T14_CORE_SYNC_EVENT_CAP_4096: %u/%u simultaneous MTLSharedEvents created, signaled & destroyed cleanly\n",
                   created, kN);
        }
    }

    /* T15: Synchronous readback_texture under signal preemption between commit & signalEvent */
    {
        struct sigaction sa, old_sa;
        bs_mem_zero(NULL, &sa, sizeof(sa));
        sa.sa_handler = rb_sig_preempt_handler;
        sa.sa_flags   = SA_RESTART;
        sigaction(SIGUSR1, &sa, &old_sa);

        rb_sig_pumper_arg_t pa = { pthread_self(), 0 };
        pthread_t pumper;
        pthread_create(&pumper, NULL, rb_sig_pumper_thread, &pa);

        uint8_t px[128];
        int t15_fails = 0;
        const int kRbIters = 2000;
        for (int i = 0; i < kRbIters; i++) {
            bs_mem_zero(NULL, px, 16u);
            int rc = tc.cv->readback_texture(tc.cmd, rb_tex, 0u, 10u, 1u, 1u, 1u, 128u, px, 128u);
            if (rc != BS_CORE_OK || px[0] != 0u || px[1] != 255u || px[2] != 0u || px[3] != 255u) {
                t15_fails++;
            }
        }

        __atomic_store_n(&pa.stop, 1, __ATOMIC_RELEASE);
        pthread_join(pumper, NULL);
        sigaction(SIGUSR1, &old_sa, NULL);

        if (t15_fails != 0) {
            fprintf(stderr, "[FAIL] T15_READBACK_SIGNAL_PREEMPT_RACE: fails=%d/%d\n", t15_fails, kRbIters);
            fails++;
        } else {
            printf("[PASS] T15_READBACK_SIGNAL_PREEMPT_RACE: %d/%d preempted readbacks clean\n",
                   kRbIters, kRbIters);
        }
    }

    /* T16: Kind 3A — idle wait_compute rejects, idle destroy_event(0) reclaims,
     * event_wait_cpu wakes on stop, and concurrent poll_done fires done_cb once */
    {
        done_cb_rec_t drec;
        bs_mem_zero(NULL, &drec, sizeof(drec));
        bs_core_create_info_t kci;
        bs_mem_zero(NULL, &kci, sizeof(kci));
        kci.done_cb  = count_done_cb;
        kci.done_ctx = &drec;
        core_test_ctx_t ktc;
        int ok16 = core_test_init(&ktc, &kci);
        int idle_comp_rc = BS_CORE_OK;
        uint32_t idle_ret_pend = 99u;
        int ev_wait_rc = BS_CORE_OK;
        uint64_t ev_wake_us = 0ull;
        uint32_t cb_calls = 0u;
        if (ok16) {
            idle_comp_rc = ktc.yv->wait_compute(ktc.sync, 5ull, 20u);
            bs_event_id ev0 = ktc.yv->create_event(ktc.sync, BS_CORE_EVENT_SHARED, 0ull);
            ktc.yv->destroy_event(ktc.sync, ev0, 0ull);
            (void)ktc.yv->poll_done(ktc.sync);
            bs_core_sync_stats_t sst;
            ktc.yv->get_stats(ktc.sync, &sst);
            idle_ret_pend = sst.retired_events_pending;

            /* Commit a real work frame on a fresh core, wait on GPU, race 2 poll_done threads */
            bs_core_cmd_enc_t *kenc = ktc.cv->enc_primary(ktc.cmd);
            uint32_t seed[4] = { 1u, 2u, 3u, 4u };
            core_test_buf_t b0, b1;
            (void)core_test_buf_create(&ktc, 64u, seed, sizeof(seed), &b0);
            (void)core_test_buf_create(&ktc, 64u, NULL, 0u, &b1);
            ktc.cv->enc_begin(kenc);
            bs_core_cmd_blit_ids_t bi;
            bs_mem_zero(NULL, &bi, sizeof(bi));
            bi.src_buf = b0.buf_id; bi.dst_buf = b1.buf_id;
            bs_core_blit_copy_t bc;
            bs_mem_zero(NULL, &bc, sizeof(bc));
            bc.copy_kind = 0u; bc.byte_size = 16u;
            ktc.cv->enc_blit_copy(kenc, &bi, &bc);
            ktc.cv->enc_end(kenc);
            bs_core_cmd_enc_t *kencs[1] = { kenc };
            ktc.dv->commit_encoders(ktc.disp, kencs, 1u, 1ull);
            (void)ktc.yv->wait_frame(ktc.sync, 1ull, 3000u);
            /* Race two extra poll_done calls after completion: done_cb must never double-fire */
            volatile int pr_ready = 0, pr_go = 0;
            poll_race_arg_t pra = { &ktc, &pr_go, &pr_ready };
            pthread_t pth[2];
            pthread_create(&pth[0], NULL, poll_race_thread, &pra);
            pthread_create(&pth[1], NULL, poll_race_thread, &pra);
            while (__atomic_load_n(&pr_ready, __ATOMIC_ACQUIRE) < 2) {}
            __atomic_store_n(&pr_go, 1, __ATOMIC_RELEASE);
            pthread_join(pth[0], NULL);
            pthread_join(pth[1], NULL);
            cb_calls = __atomic_load_n(&drec.calls, __ATOMIC_ACQUIRE);

            /* event_wait_cpu must wake promptly when bs_core_request_stop fires */
            bs_event_id ev_wait = ktc.yv->create_event(ktc.sync, BS_CORE_EVENT_SHARED, 0ull);
            ev_stop_wait_arg_t ewa;
            bs_mem_zero(NULL, &ewa, sizeof(ewa));
            ewa.tc = &ktc;
            ewa.ev_id = ev_wait;
            pthread_t eth;
            pthread_create(&eth, NULL, ev_stop_wait_thread, &ewa);
            while (!__atomic_load_n(&ewa.started, __ATOMIC_ACQUIRE)) {}
            struct timespec rq = { 0, 15000000L };
            nanosleep(&rq, NULL);
            uint64_t t_st = mono_us();
            bs_core_request_stop(ktc.core);
            pthread_join(eth, NULL);
            ev_wake_us = mono_us() - t_st;
            ev_wait_rc = ewa.rc;
            ktc.yv->destroy_event(ktc.sync, ev_wait, 0ull);
            core_test_destroy(&ktc);
        }
        ok16 = ok16 && (idle_comp_rc == BS_CORE_ERR_INVALID) && (idle_ret_pend == 0u) &&
               (cb_calls == 1u) && (ev_wait_rc != BS_CORE_OK) && (ev_wake_us < 200000ull);
        if (!ok16) {
            fprintf(stderr, "[FAIL] T16_KIND3A_SYNC_HARDENING: comp_rc=%d ret=%u cb=%u ev_rc=%d wake=%lluus\n",
                    idle_comp_rc, idle_ret_pend, cb_calls, ev_wait_rc, (unsigned long long)ev_wake_us);
            fails++;
        } else {
            printf("[PASS] T16_KIND3A_SYNC_HARDENING: idle_comp=%d idle_ret=0 cb_calls=%u ev_stop_wake=%lluus\n",
                   idle_comp_rc, cb_calls, (unsigned long long)ev_wake_us);
        }
    }

    core_test_destroy(&tc);
    bs_mem_host_free(NULL, uma_pool);
    printf("BS_CORE_EVENT_SYNC_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
