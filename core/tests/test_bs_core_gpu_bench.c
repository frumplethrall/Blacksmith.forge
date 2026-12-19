/*
 * Blacksmith/core/tests/test_bs_core_gpu_bench.c
 * Pure-C23 real Metal 4 GPU correctness + throughput test via Option A Core contracts:
 *   - Proves Core Lane contracts compile and link in strict C23 (zero ObjC/Metal headers!).
 *   - Test 1: Corner clear (blue) + center triangle (green) exact pixel readback.
 *   - Test 2: Zero-stall stand-in PSO fallback (red) + destroyed-handle rejection + live swap (green).
 *   - Test 3: 1,000-frame / 648,000-draw TBDR pass-coalescing + deferred retirement benchmark.
 */
#include "core_test_harness.h"

extern const uint8_t *test_core_gpu_bench_air_bytes(void);
extern uint32_t       test_core_gpu_bench_air_len(void);
#include "bs_bellows_mem_ops.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void store_done(void *ctx, uint64_t frame_n) {
    uint64_t *cell = (uint64_t *)ctx;
    uint64_t cur = __atomic_load_n(cell, __ATOMIC_ACQUIRE);
    while (cur < frame_n &&
           !__atomic_compare_exchange_n(cell, &cur, frame_n, 1, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {}
}

typedef struct bench_meta_worker {
    const core_test_ctx_t *tc;
    const bs_buf_id       *bufs;
    const bs_tex_id       *texs;
    uint32_t               count;
    uint32_t               iters;
    uint64_t               checksum;
} bench_meta_worker_t;

static void *bench_meta_thread(void *arg) {
    bench_meta_worker_t *w = (bench_meta_worker_t *)arg;
    uint64_t acc = 0ull;
    bs_core_res_meta_t m;
    for (uint32_t i = 0u; i < w->iters; i++) {
        uint32_t idx = i & (w->count - 1u);
        if (w->tc->mv->get_buf_meta(w->tc->res, w->bufs[idx], &m)) acc += m.gpu_id;
        if (w->tc->mv->get_tex_meta(w->tc->res, w->texs[idx], &m)) acc += m.gpu_id;
    }
    w->checksum = acc;
    return NULL;
}

static int run_wave_o1a_microbench(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                   bs_tex_id rt_tex, bs_lib_id lib_id,
                                   bs_pso_id pso_a, bs_pso_id pso_b,
                                   bs_buf_id vb_id, const bs_core_pass_desc_t *bp,
                                   const bs_core_viewport_scissor_t *vp) {
    const uint16_t idx_data[3] = { 0u, 1u, 2u };
    core_test_buf_t ib, ubo, comp_out, ind_disp, argbuf;
    if (!core_test_buf_create(tc, sizeof(idx_data), idx_data, (uint32_t)sizeof(idx_data), &ib) ||
        !core_test_buf_create(tc, 256u, NULL, 0u, &ubo) ||
        !core_test_buf_create(tc, 64u, NULL, 0u, &comp_out) ||
        !core_test_buf_create(tc, 16384u, NULL, 0u, &argbuf)) {
        fprintf(stderr, "FAIL TEST4 buf create\n");
        return 0;
    }
    const uint32_t ind_args[3] = { 1u, 1u, 1u };
    if (!core_test_buf_create(tc, sizeof(ind_args), ind_args, (uint32_t)sizeof(ind_args), &ind_disp)) {
        fprintf(stderr, "FAIL TEST4 ind_disp create\n");
        return 0;
    }

    bs_core_texture_desc_t td;
    bs_mem_zero(NULL, &td, sizeof(td));
    td.width = 16u; td.height = 16u; td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u;
    bs_tex_id tex_a = tc->mv->create_tex(tc->res, &td);
    bs_tex_id tex_b = tc->mv->create_tex(tc->res, &td);

    bs_core_sampler_desc_t sd;
    bs_mem_zero(NULL, &sd, sizeof(sd));
    sd.min_mag_linear = 1u; sd.addr_clamp = 1u;
    bs_smp_id smp_a = tc->rv->create_smp(tc->res, &sd);
    sd.min_mag_linear = 0u;
    bs_smp_id smp_b = tc->rv->create_smp(tc->res, &sd);

    bs_core_compute_pso_desc_t cd;
    bs_mem_zero(NULL, &cd, sizeof(cd));
    strcpy(cd.cs_entry, "cs_noop");
    bs_cpso_id cpso = tc->sv->submit_cpso(tc->sh, &cd, lib_id, NULL, 0u);
    tc->sv->flush_compiles(tc->sh);
    if (!BS_TEX_ID_IS_VALID(tex_a) || !BS_TEX_ID_IS_VALID(tex_b) ||
        !BS_SMP_ID_IS_VALID(smp_a) || !BS_SMP_ID_IS_VALID(smp_b) ||
        !tc->sv->is_cpso_ready(tc->sh, cpso)) {
        fprintf(stderr, "FAIL TEST4 asset init\n");
        return 0;
    }

    /* 4A: Render hot bind + PSO switch + indexed draw (100 frames x 500 draws = 50,000 draws) */
    bs_core_draw_indexed_t di;
    bs_mem_zero(NULL, &di, sizeof(di));
    di.prim_type = BS_CORE_PRIM_TRIANGLE;
    di.index_count = 3u;
    di.index_type = BS_CORE_INDEX_U16;
    di.instance_count = 1u;
    uint64_t next_fn = 1010ull;
    double ta0 = mono_sec();
    for (uint32_t f = 0u; f < 100u; f++) {
        tc->cv->enc_begin(enc);
        core_test_enc_begin_pass_tex(tc, enc, bp, rt_tex, (bs_tex_id){ 0ull });
        tc->cv->enc_set_viewport_scissor(enc, vp);
        core_test_enc_bind_buf(tc, enc, 0u, vb_id, 0u);
        for (uint32_t d = 0u; d < 500u; d++) {
            uint32_t odd = d & 1u;
            core_test_enc_set_pso(tc, enc, odd ? pso_b : pso_a);
            core_test_enc_bind_buf(tc, enc, 1u, ubo.buf_id, (d & 7u) * 16u);
            core_test_enc_bind_tex(tc, enc, 0u, odd ? tex_b : tex_a);
            core_test_enc_bind_smp(tc, enc, 0u, odd ? smp_b : smp_a);
            tc->cv->enc_draw_indexed(enc, ib.buf_id, &di);
        }
        tc->cv->enc_end_pass(enc);
        tc->cv->enc_end(enc);
        core_test_end_primary(tc, next_fn++);
    }
    (void)tc->yv->wait_idle(tc->sync, 10000u);
    double dt_a = mono_sec() - ta0;

    /* 4B: Tier-2 write_argbuf burst (100,000 entries = 1,562 batches x 64 entries) */
    bs_core_cmd_argbuf_entry_t batch[64];
    bs_mem_zero(NULL, batch, sizeof(batch));
    for (uint32_t i = 0u; i < 64u; i++) {
        uint32_t k = i % 3u;
        batch[i].byte_offset = i * 8u;
        if (k == 0u) {
            batch[i].kind = BS_CORE_ARGBUF_BUFFER;
            batch[i].handle_raw = ubo.buf_id.raw;
            batch[i].extra_u64 = (uint64_t)(i & 7u) * 16ull;
        } else if (k == 1u) {
            batch[i].kind = BS_CORE_ARGBUF_TEXTURE;
            batch[i].handle_raw = (i & 1u) ? tex_b.raw : tex_a.raw;
        } else {
            batch[i].kind = BS_CORE_ARGBUF_SAMPLER;
            batch[i].handle_raw = (i & 1u) ? smp_b.raw : smp_a.raw;
        }
    }
    double tb0 = mono_sec();
    for (uint32_t b = 0u; b < 1562u; b++) {
        if (tc->cv->write_argbuf(tc->cmd, argbuf.buf_id, 0u, 0u, batch, 64u) != BS_CORE_OK) {
            fprintf(stderr, "FAIL TEST4B write_argbuf\n");
            return 0;
        }
    }
    double dt_b = mono_sec() - tb0;

    /* 4C: Compute dispatch + dispatch_indirect (100 frames x 256 dispatches = 25,600 dispatches) */
    bs_core_dispatch_indirect_t dind;
    bs_mem_zero(NULL, &dind, sizeof(dind));
    dind.tpg_x = 1u; dind.tpg_y = 1u; dind.tpg_z = 1u;
    double tc0 = mono_sec();
    for (uint32_t f = 0u; f < 100u; f++) {
        tc->cv->enc_begin(enc);
        for (uint32_t d = 0u; d < 128u; d++) {
            core_test_enc_bind_buf(tc, enc, 0u, comp_out.buf_id, (d & 3u) * 4u);
            core_test_enc_dispatch(tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
            tc->cv->enc_dispatch_indirect(enc, cpso, ind_disp.buf_id, 0u, &dind);
        }
        tc->cv->enc_end(enc);
        core_test_end_primary(tc, next_fn++);
    }
    (void)tc->yv->wait_idle(tc->sync, 10000u);
    double dt_c = mono_sec() - tc0;
    uint32_t comp_val = 0u;
    (void)core_test_buf_read(&comp_out, 0u, &comp_val, sizeof(comp_val));
    if (comp_val != 1u) {
        fprintf(stderr, "FAIL TEST4C comp_val=%u\n", comp_val);
        return 0;
    }

    /* 4D: 4-thread parallel get_buf_meta + get_tex_meta across 64 adjacent slots (2M lookups) */
    bs_buf_id pbufs[64];
    bs_tex_id ptexs[64];
    for (uint32_t i = 0u; i < 64u; i++) {
        pbufs[i] = tc->mv->create_buf(tc->res, 64u, NULL, 0u);
        ptexs[i] = tc->mv->create_tex(tc->res, &td);
        if (!BS_BUF_ID_IS_VALID(pbufs[i]) || !BS_TEX_ID_IS_VALID(ptexs[i])) {
            fprintf(stderr, "FAIL TEST4D pool alloc\n");
            return 0;
        }
    }
    pthread_t th[4];
    bench_meta_worker_t wk[4];
    double td0 = mono_sec();
    for (uint32_t t = 0u; t < 4u; t++) {
        wk[t] = (bench_meta_worker_t){ tc, pbufs, ptexs, 64u, 250000u, 0ull };
        pthread_create(&th[t], NULL, bench_meta_thread, &wk[t]);
    }
    uint64_t meta_sum = 0ull;
    for (uint32_t t = 0u; t < 4u; t++) {
        pthread_join(th[t], NULL);
        meta_sum ^= wk[t].checksum;
    }
    double dt_d = mono_sec() - td0;

    printf("BS_CORE_O1A_BENCH render_bind_ns=%.2f argbuf_ns=%.2f compute_ns=%.2f "
           "mt4_meta_ns=%.2f checksum=0x%llx\n",
           (dt_a * 1e9) / 50000.0,
           (dt_b * 1e9) / (1562.0 * 64.0),
           (dt_c * 1e9) / 25600.0,
           (dt_d * 1e9) / 2000000.0,
           (unsigned long long)meta_sum);

    for (uint32_t i = 0u; i < 64u; i++) {
        tc->mv->destroy_buf(tc->res, pbufs[i], next_fn);
        tc->mv->destroy_tex(tc->res, ptexs[i], next_fn);
    }
    tc->sv->destroy_cpso(tc->sh, cpso, next_fn);
    tc->rv->destroy_smp(tc->res, smp_a, next_fn);
    tc->rv->destroy_smp(tc->res, smp_b, next_fn);
    tc->mv->destroy_tex(tc->res, tex_a, next_fn);
    tc->mv->destroy_tex(tc->res, tex_b, next_fn);
    core_test_buf_destroy(tc, &ind_disp, next_fn);
    core_test_buf_destroy(tc, &argbuf, next_fn);
    core_test_buf_destroy(tc, &comp_out, next_fn);
    core_test_buf_destroy(tc, &ubo, next_fn);
    core_test_buf_destroy(tc, &ib, next_fn);
    return 1;
}

typedef struct bench_ev_worker {
    const core_test_ctx_t *tc;
    const bs_event_id     *evs;
    uint32_t               count;
    uint32_t               iters;
    uint64_t               checksum;
} bench_ev_worker_t;

static void *bench_ev_poll_thread(void *arg) {
    bench_ev_worker_t *w = (bench_ev_worker_t *)arg;
    uint64_t acc = 0ull;
    for (uint32_t i = 0u; i < w->iters; i++) {
        acc += w->tc->yv->event_value(w->tc->sync, w->evs[i & (w->count - 1u)]);
    }
    w->checksum = acc;
    return NULL;
}

static int run_wave_o1b_microbench(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                   bs_tex_id rt_tex, bs_pso_id pso_green, bs_buf_id vb_id,
                                   const bs_core_pass_desc_t *bp,
                                   const bs_core_viewport_scissor_t *vp) {
    (void)tc->yv->wait_idle(tc->sync, 10000u);
    uint64_t cur_fn = tc->yv->submitted_serial(tc->sync) + 10ull;

    /* 5A: 2,000-buffer residency add-commit + deferred destroy + reap + remove-commit churn */
    bs_buf_id *churn_bufs = (bs_buf_id *)bs_mem_host_alloc(NULL, 2000u * sizeof(bs_buf_id), 16u);
    if (!churn_bufs) return 0;
    double t5a0 = mono_sec();
    for (uint32_t i = 0u; i < 2000u; i++) {
        churn_bufs[i] = tc->mv->create_buf(tc->res, 256u, NULL, 0u);
        if (!BS_BUF_ID_IS_VALID(churn_bufs[i])) {
            fprintf(stderr, "FAIL TEST5A create_buf %u\n", i);
            bs_mem_host_free(NULL, churn_bufs);
            return 0;
        }
    }
    tc->dv->commit_encoders(tc->disp, NULL, 0u, cur_fn++);
    uint64_t retire_fn = cur_fn;
    for (uint32_t i = 0u; i < 2000u; i++) {
        tc->mv->destroy_buf(tc->res, churn_bufs[i], retire_fn);
    }
    tc->dv->commit_encoders(tc->disp, NULL, 0u, cur_fn++);
    (void)tc->yv->wait_idle(tc->sync, 10000u);
    tc->mv->reap_retired(tc->res, cur_fn);
    tc->dv->commit_encoders(tc->disp, NULL, 0u, cur_fn++);
    double dt_res_churn = mono_sec() - t5a0;
    bs_mem_host_free(NULL, churn_bufs);

    /* 5B: 4,096 retired-event reap (O(N^2) vs O(N)) + 4-thread parallel event_value polls */
    bs_event_id *reap_evs = (bs_event_id *)bs_mem_host_alloc(NULL, 4096u * sizeof(bs_event_id), 16u);
    if (!reap_evs) return 0;
    for (uint32_t i = 0u; i < 4096u; i++) {
        reap_evs[i] = tc->yv->create_event(tc->sync, BS_CORE_EVENT_SHARED, 1ull);
        if (!BS_EVENT_ID_IS_VALID(reap_evs[i])) {
            fprintf(stderr, "FAIL TEST5B create_event %u\n", i);
            bs_mem_host_free(NULL, reap_evs);
            return 0;
        }
    }
    uint64_t ev_retire_fn = cur_fn + 1ull;
    for (uint32_t i = 0u; i < 4096u; i++) {
        tc->yv->destroy_event(tc->sync, reap_evs[i], ev_retire_fn);
    }
    bs_core_sync_stats_t sst0;
    tc->yv->get_stats(tc->sync, &sst0);
    if (sst0.retired_events_pending < 4096u) {
        fprintf(stderr, "FAIL TEST5B expected 4096 pending retired events, got %u\n",
                sst0.retired_events_pending);
        bs_mem_host_free(NULL, reap_evs);
        return 0;
    }
    /* Commit a minimal pass at ev_retire_fn, then time wait_frame + full 4,096-event reap */
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    tc->cv->enc_begin(enc);
    core_test_enc_begin_pass_tex(tc, enc, bp, rt_tex, (bs_tex_id){ 0ull });
    tc->cv->enc_set_viewport_scissor(enc, vp);
    core_test_enc_set_pso(tc, enc, pso_green);
    core_test_enc_bind_buf(tc, enc, 0u, vb_id, 0u);
    tc->cv->enc_draw(enc, &dr);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    bs_core_cmd_enc_t *one_enc[1] = { enc };
    tc->dv->commit_encoders(tc->disp, one_enc, 1u, ev_retire_fn);
    cur_fn = ev_retire_fn + 1ull;
    double t5b_reap0 = mono_sec();
    (void)tc->yv->wait_frame(tc->sync, ev_retire_fn, 10000u);
    double dt_ev_reap = mono_sec() - t5b_reap0;
    bs_core_sync_stats_t sst1;
    tc->yv->get_stats(tc->sync, &sst1);
    if (sst1.retired_events_pending != 0u) {
        fprintf(stderr, "FAIL TEST5B pending retired events after reap=%u\n",
                sst1.retired_events_pending);
        bs_mem_host_free(NULL, reap_evs);
        return 0;
    }
    bs_mem_host_free(NULL, reap_evs);

    bs_event_id poll_evs[64];
    for (uint32_t i = 0u; i < 64u; i++) {
        poll_evs[i] = tc->yv->create_event(tc->sync, BS_CORE_EVENT_SHARED, (uint64_t)(i + 1u));
        if (!BS_EVENT_ID_IS_VALID(poll_evs[i])) return 0;
    }
    pthread_t eth[4];
    bench_ev_worker_t ewk[4];
    double t5b_poll0 = mono_sec();
    for (uint32_t t = 0u; t < 4u; t++) {
        ewk[t] = (bench_ev_worker_t){ tc, poll_evs, 64u, 250000u, 0ull };
        pthread_create(&eth[t], NULL, bench_ev_poll_thread, &ewk[t]);
    }
    uint64_t ev_sum = 0ull;
    for (uint32_t t = 0u; t < 4u; t++) {
        pthread_join(eth[t], NULL);
        ev_sum += ewk[t].checksum;
    }
    double dt_ev_poll = mono_sec() - t5b_poll0;
    for (uint32_t i = 0u; i < 64u; i++) tc->yv->destroy_event(tc->sync, poll_evs[i], 0ull);

    /* 5C: Staging inline-cache hits, 16 MiB overflow burst, and UMA no-copy upload */
    uint8_t *uma = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16384u);
    uint8_t *chunk = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    core_test_buf_t dst_ovf;
    if (!uma || !chunk || !core_test_buf_create(tc, 65536u, NULL, 0u, &dst_ovf)) return 0;
    bs_mem_fill(NULL, uma, 0x5Au, 65536u);
    bs_mem_fill(NULL, chunk, 0xA5u, 65536u);
    tc->rv->set_uma_pool(tc->res, uma, 65536u);

    uint32_t inl_pay[4] = { 0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u };
    tc->cv->enc_begin(enc);
    tc->cv->enc_set_inline_bytes(enc, 0u, inl_pay, (uint32_t)sizeof(inl_pay));
    double t5c_inl0 = mono_sec();
    for (uint32_t i = 0u; i < 50000u; i++) {
        tc->cv->enc_set_inline_bytes(enc, 0u, inl_pay, (uint32_t)sizeof(inl_pay));
    }
    double dt_inl = mono_sec() - t5c_inl0;
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, cur_fn++);

    bs_core_res_health_t h_ov0, h_ov1;
    tc->rv->get_health(tc->res, &h_ov0);
    double t5c_ovf0 = mono_sec();
    tc->cv->enc_begin(enc);
    for (uint32_t i = 0u; i < 256u; i++) {
        if (tc->cv->enc_upload_buffer(enc, dst_ovf.buf_id, 0u, chunk, 65536u) != BS_CORE_OK) {
            fprintf(stderr, "FAIL TEST5C ovf upload %u\n", i);
            return 0;
        }
    }
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, cur_fn++);
    /* Rotate through 3 ring slices so overflow slice resets and frees buffers */
    for (uint32_t r = 0u; r < 3u; r++) {
        tc->cv->enc_begin(enc);
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, cur_fn++);
    }
    double dt_ovf = mono_sec() - t5c_ovf0;
    tc->rv->get_health(tc->res, &h_ov1);
    uint64_t ovf_int_bufs = h_ov1.internal_bufs_created - h_ov0.internal_bufs_created;

    bs_core_blit_copy_t ub;
    bs_mem_zero(NULL, &ub, sizeof(ub));
    ub.copy_kind = 0u; ub.src_offset = 0u; ub.dst_offset = 0u; ub.byte_size = 64u;
    bs_core_cmd_blit_ids_t uids;
    bs_mem_zero(NULL, &uids, sizeof(uids));
    uids.src_is_uma = 1u; uids.dst_buf = dst_ovf.buf_id;
    tc->cv->enc_begin(enc);
    tc->cv->enc_blit_copy(enc, &uids, &ub); /* warm UMA nocopy wrap */
    double t5c_uma0 = mono_sec();
    for (uint32_t i = 0u; i < 10000u; i++) {
        ub.src_offset = (i & 255u) * 64u;
        tc->cv->enc_blit_copy(enc, &uids, &ub);
    }
    double dt_uma = mono_sec() - t5c_uma0;
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, cur_fn++);

    /* 5D: get_live_perf (10k) + empty poll_done/reap_retired (100k) */
    bs_core_live_perf_t lp;
    double t5d_lp0 = mono_sec();
    uint64_t lp_acc = 0ull;
    for (uint32_t i = 0u; i < 10000u; i++) {
        tc->dv->get_live_perf(tc->disp, &lp);
        lp_acc += (uint64_t)(uint8_t)lp.gpu_name[0] + lp.gpu_allocated_bytes;
    }
    double dt_lp = mono_sec() - t5d_lp0;

    uint64_t done_s = tc->yv->poll_done(tc->sync);
    tc->mv->reap_retired(tc->res, done_s);
    double t5d_er0 = mono_sec();
    uint64_t er_acc = 0ull;
    for (uint32_t i = 0u; i < 100000u; i++) {
        uint64_t d = tc->yv->poll_done(tc->sync);
        tc->mv->reap_retired(tc->res, d);
        er_acc += d;
    }
    double dt_er = mono_sec() - t5d_er0;

    printf("BS_CORE_O1B_BENCH res_churn_ms=%.3f ev_reap_ms=%.3f mt4_ev_poll_ns=%.2f "
           "inline_hit_ns=%.2f ovf_burst_ms=%.3f ovf_bufs=%llu uma_upload_ns=%.2f "
           "live_perf_ns=%.2f empty_reap_ns=%.2f chk=0x%llx\n",
           dt_res_churn * 1e3,
           dt_ev_reap * 1e3,
           (dt_ev_poll * 1e9) / 1000000.0,
           (dt_inl * 1e9) / 50000.0,
           dt_ovf * 1e3,
           (unsigned long long)ovf_int_bufs,
           (dt_uma * 1e9) / 10000.0,
           (dt_lp * 1e9) / 10000.0,
           (dt_er * 1e9) / 100000.0,
           (unsigned long long)(ev_sum ^ lp_acc ^ er_acc));

    tc->rv->set_uma_pool(tc->res, NULL, 0u);
    core_test_buf_destroy(tc, &dst_ovf, cur_fn);
    bs_mem_host_free(NULL, chunk);
    bs_mem_host_free(NULL, uma);
    return 1;
}

static double bench_o1c_rt_builds(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                  const bs_core_caps_t *caps, uint64_t *cur_fn) {
    if (!(caps->flags & BS_CORE_CAP_RT)) return 0.0;
    const float vtx[9] = { 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f };
    core_test_buf_t rtvb;
    if (!core_test_buf_create(tc, sizeof(vtx), vtx, (uint32_t)sizeof(vtx), &rtvb)) return -1.0;

    bs_core_rt_build_ids_t bd;
    bs_mem_zero(NULL, &bd, sizeof(bd));
    bd.geom_count              = 1u;
    bd.geoms[0].vb_id          = rtvb.buf_id;
    bd.geoms[0].vb_stride      = 12u;
    bd.geoms[0].triangle_count = 1u;
    bd.geoms[0].opaque         = BS_CORE_RT_GEOM_FLAG_OPAQUE;
    bd.geoms[0].geom_type      = BS_CORE_RT_GEOM_TRIANGLES;

    bs_core_rt_as_sizes_t sz;
    bs_mem_zero(NULL, &sz, sizeof(sz));
    if (tc->rv->rt_get_sizes(tc->res, &bd, &sz) != BS_CORE_OK || sz.as_bytes == 0ull) {
        core_test_buf_destroy(tc, &rtvb, 0ull);
        return -1.0;
    }
    bs_as_id blas = tc->rv->create_as(tc->res, sz.as_bytes);
    uint64_t scr_sz = (sz.build_scratch_bytes >= 256ull) ? sz.build_scratch_bytes : 256ull;
    core_test_buf_t scr;
    core_test_buf_t csz_buf;
    if (!BS_AS_ID_IS_VALID(blas) || !core_test_buf_create(tc, scr_sz, NULL, 0u, &scr) ||
        !core_test_buf_create(tc, 64u, NULL, 0u, &csz_buf)) {
        if (BS_AS_ID_IS_VALID(blas)) tc->rv->destroy_as(tc->res, blas, 0ull);
        core_test_buf_destroy(tc, &rtvb, 0ull);
        return -1.0;
    }

    double t0 = mono_sec();
    tc->cv->enc_begin(enc);
    for (uint32_t i = 0u; i < 200u; i++) {
        if (tc->cv->enc_rt_build_as(enc, blas, &bd, scr.buf_id, 0ull) != BS_CORE_OK ||
            tc->cv->enc_rt_write_compacted_size(enc, blas, csz_buf.buf_id, 0ull) != BS_CORE_OK) {
            fprintf(stderr, "FAIL TEST6D rt_build %u\n", i);
            return -1.0;
        }
    }
    tc->cv->enc_end(enc);
    double dt = mono_sec() - t0;
    core_test_commit_wait(tc, enc, (*cur_fn)++);

    tc->rv->destroy_as(tc->res, blas, *cur_fn);
    core_test_buf_destroy(tc, &csz_buf, *cur_fn);
    core_test_buf_destroy(tc, &scr, *cur_fn);
    core_test_buf_destroy(tc, &rtvb, *cur_fn);
    return dt;
}

static int run_wave_o1c_microbench(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                   const bs_core_caps_t *caps, bs_tex_id rt_a,
                                   const bs_core_pass_desc_t *bp_clear) {
    uint64_t cur_fn = 2000ull;

    bs_core_texture_desc_t td;
    bs_mem_zero(NULL, &td, sizeof(td));
    td.width = 64u; td.height = 64u; td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u | 2u;
    bs_tex_id rt_b = tc->mv->create_tex(tc->res, &td);
    if (!BS_TEX_ID_IS_VALID(rt_b)) return 0;

    /* 6A: 2,000 non-coalesced single-color render pass open/close cycles (LOAD_LOAD) */
    bs_core_pass_desc_t bp_load = *bp_clear;
    bp_load.load_action = BS_CORE_LOAD_LOAD;
    double t6a0 = mono_sec();
    for (uint32_t b = 0u; b < 20u; b++) {
        tc->cv->enc_begin(enc);
        for (uint32_t i = 0u; i < 100u; i++) {
            bs_tex_id target = (i & 1u) ? rt_b : rt_a;
            core_test_enc_begin_pass_tex(tc, enc, &bp_load, target, (bs_tex_id){ 0ull });
            tc->cv->enc_end_pass(enc);
        }
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, cur_fn++);
    }
    double dt_pass = mono_sec() - t6a0;

    /* 6B: 2,000 same-format tex_to_tex blits (measures double lookup + hazard tracking) */
    bs_core_blit_copy_t t2t;
    bs_mem_zero(NULL, &t2t, sizeof(t2t));
    t2t.copy_kind = 3u; t2t.width = 64u; t2t.height = 64u;
    bs_core_cmd_blit_ids_t t2t_ab, t2t_ba;
    bs_mem_zero(NULL, &t2t_ab, sizeof(t2t_ab));
    bs_mem_zero(NULL, &t2t_ba, sizeof(t2t_ba));
    t2t_ab.src_tex = rt_a; t2t_ab.dst_tex = rt_b;
    t2t_ba.src_tex = rt_b; t2t_ba.dst_tex = rt_a;
    tc->cv->enc_begin(enc);
    double t6b0 = mono_sec();
    for (uint32_t i = 0u; i < 2000u; i++) {
        tc->cv->enc_blit_copy(enc, (i & 1u) ? &t2t_ba : &t2t_ab, &t2t);
    }
    double dt_t2t = mono_sec() - t6b0;
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, cur_fn++);

    /* 6C: 50 bursts x 64 disjoint 256B enc_upload_buffer (exercises cap=16 vs 64 + bloom) */
    core_test_buf_t bufs[64];
    for (uint32_t i = 0u; i < 64u; i++) {
        if (!core_test_buf_create(tc, 256u, NULL, 0u, &bufs[i])) return 0;
    }
    uint8_t up_pay[256];
    bs_mem_fill(NULL, up_pay, 0x3Cu, sizeof(up_pay));
    double t6c0 = mono_sec();
    for (uint32_t b = 0u; b < 50u; b++) {
        tc->cv->enc_begin(enc);
        for (uint32_t i = 0u; i < 64u; i++) {
            if (tc->cv->enc_upload_buffer(enc, bufs[i].buf_id, 0u, up_pay, 256u) != BS_CORE_OK) {
                fprintf(stderr, "FAIL TEST6C upload b=%u i=%u\n", b, i);
                return 0;
            }
        }
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, cur_fn++);
    }
    double dt_up = mono_sec() - t6c0;
    for (uint32_t i = 0u; i < 64u; i++) core_test_buf_destroy(tc, &bufs[i], cur_fn);

    /* 6D: 200 RT BLAS builds + compacted-size writes (lock-free scratch/dst buffer lookup) */
    double dt_rt = bench_o1c_rt_builds(tc, enc, caps, &cur_fn);
    if (dt_rt < 0.0) return 0;

    printf("BS_CORE_O1C_BENCH pass_open_ns=%.2f t2t_blit_ns=%.2f disjoint_up_ns=%.2f "
           "rt_build_ns=%.2f\n",
           (dt_pass * 1e9) / 2000.0,
           (dt_t2t * 1e9) / 2000.0,
           (dt_up * 1e9) / 3200.0,
           (dt_rt * 1e9) / 200.0);

    tc->mv->destroy_tex(tc->res, rt_b, cur_fn);
    return 1;
}

int main(void) {
    uint64_t done_cell = 0ull;
    bs_core_create_info_t ci;
    bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.done_cb  = store_done;
    ci.done_ctx = &done_cell;

    core_test_ctx_t tc;
    if (!core_test_init(&tc, &ci)) { fprintf(stderr, "FAIL: core_test_init\n"); return 1; }

    bs_core_caps_t caps;
    tc.rv->get_caps(tc.res, &caps);
    printf("BS_CORE_BOOT abi=v%u gpu_family=Apple%u max_in_flight=%u flags=0x%x\n",
           caps.abi_version, caps.gpu_family, caps.max_in_flight, caps.flags);

    /* Create 64x64 RGBA8 RT */
    bs_core_texture_desc_t rt;
    bs_mem_zero(NULL, &rt, sizeof(rt));
    rt.width        = 64u;
    rt.height       = 64u;
    rt.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    rt.mip_levels   = 1u;
    rt.sample_count = 1u;
    rt.usage_flags  = 1u | 2u;
    bs_tex_id rt_tex = tc.mv->create_tex(tc.res, &rt);
    if (!BS_TEX_ID_IS_VALID(rt_tex)) { fprintf(stderr, "FAIL: create_tex\n"); return 1; }

    /* Center triangle vertices in direct shared buffer */
    const float tri[6] = { 0.0f, 0.5f,  -0.5f, -0.5f,  0.5f, -0.5f };
    core_test_buf_t vb;
    if (!core_test_buf_create(&tc, sizeof(tri), tri, (uint32_t)sizeof(tri), &vb)) {
        fprintf(stderr, "FAIL: create_buf\n");
        return 1;
    }

    bs_lib_id lib_id = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                         test_core_gpu_bench_air_bytes(),
                                         test_core_gpu_bench_air_len());

    /* Green PSO, red stand-in PSO, and temporary PSO destroyed to test stale handle rejection */
    bs_core_pso_desc_t p1;
    bs_mem_zero(NULL, &p1, sizeof(p1));
    p1.color_format = BS_CORE_FMT_RGBA8_UNORM; p1.color_write_mask = 0xFu; p1.sample_count = 1u;
    strcpy(p1.vs_entry, "vs_main"); strcpy(p1.fs_entry, "fs_green");
    bs_pso_id pso_green = tc.sv->submit_pso(tc.sh, &p1, lib_id, lib_id, NULL, 0u, NULL, 0u);

    bs_core_pso_desc_t p2 = p1;
    strcpy(p2.fs_entry, "fs_red");
    bs_pso_id pso_red   = tc.sv->submit_pso(tc.sh, &p2, lib_id, lib_id, NULL, 0u, NULL, 0u);
    bs_pso_id pso_stale = tc.sv->submit_pso(tc.sh, &p1, lib_id, lib_id, NULL, 0u, NULL, 0u);
    tc.sv->flush_compiles(tc.sh);
    tc.sv->destroy_pso(tc.sh, pso_stale, 0ull);
    if (tc.sv->is_pso_ready(tc.sh, pso_stale) != 0) {
        fprintf(stderr, "FAIL: destroyed PSO handle still reported ready\n");
        return 1;
    }

    bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
    bs_core_viewport_scissor_t vp;
    bs_mem_zero(NULL, &vp, sizeof(vp));
    vp.vp_w = 64.0f; vp.vp_h = 64.0f; vp.vp_zfar = 1.0f;
    vp.sc_w = 64u; vp.sc_h = 64u;
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };

    /* Test 1: Blue clear + green center triangle */
    bs_core_pass_desc_t bp;
    bs_mem_zero(NULL, &bp, sizeof(bp));
    bp.load_action = BS_CORE_LOAD_CLEAR; bp.store_action = BS_CORE_STORE_STORE;
    bp.clear_rgba[2] = 1.0f; bp.clear_rgba[3] = 1.0f;

    tc.cv->enc_begin(enc);
    core_test_enc_begin_pass_tex(&tc, enc, &bp, rt_tex, (bs_tex_id){ 0ull });
    tc.cv->enc_set_viewport_scissor(enc, &vp);
    core_test_enc_set_pso(&tc, enc, pso_green);
    core_test_enc_bind_buf(&tc, enc, 0u, vb.buf_id, 0u);
    tc.cv->enc_draw(enc, &dr);
    tc.cv->enc_end_pass(enc);
    tc.cv->enc_end(enc);
    core_test_commit_wait(&tc, enc, 1ull);

    uint8_t img[64u * 64u * 4u];
    tc.cv->readback_texture(tc.cmd, rt_tex, 0u, 10u, 1u, 64u, 64u, 64u * 4u, img, (uint32_t)sizeof(img));
    const uint8_t *corner = img;
    const uint8_t *center = img + (32u * 64u + 32u) * 4u;
    printf("TEST1_PIXELS corner=(%u,%u,%u,%u) center=(%u,%u,%u,%u)\n",
           corner[0], corner[1], corner[2], corner[3], center[0], center[1], center[2], center[3]);
    if (corner[2] != 255 || center[1] != 255) { fprintf(stderr, "FAIL TEST1\n"); return 2; }

    /* Test 2: Destroyed/stale PSO handle falls back to red stand-in */
    tc.cv->enc_begin(enc);
    core_test_enc_begin_pass_tex(&tc, enc, &bp, rt_tex, (bs_tex_id){ 0ull });
    tc.cv->enc_set_viewport_scissor(enc, &vp);
    core_test_enc_set_pso_standin(&tc, enc, pso_stale, pso_red);
    core_test_enc_bind_buf(&tc, enc, 0u, vb.buf_id, 0u);
    tc.cv->enc_draw(enc, &dr);
    tc.cv->enc_end_pass(enc);
    tc.cv->enc_end(enc);
    core_test_commit_wait(&tc, enc, 2ull);

    tc.cv->readback_texture(tc.cmd, rt_tex, 0u, 10u, 1u, 64u, 64u, 64u * 4u, img, (uint32_t)sizeof(img));
    printf("TEST2_STANDIN center=(%u,%u,%u,%u)\n", center[0], center[1], center[2], center[3]);
    if (center[0] != 255 || center[1] != 0) { fprintf(stderr, "FAIL TEST2 STANDIN\n"); return 3; }

    /* Swap to live green PSO with stand-in still supplied -> green wins */
    bs_pso_id pso_green2 = tc.sv->submit_pso(tc.sh, &p1, lib_id, lib_id, NULL, 0u, NULL, 0u);
    tc.sv->flush_compiles(tc.sh);

    tc.cv->enc_begin(enc);
    core_test_enc_begin_pass_tex(&tc, enc, &bp, rt_tex, (bs_tex_id){ 0ull });
    tc.cv->enc_set_viewport_scissor(enc, &vp);
    core_test_enc_set_pso_standin(&tc, enc, pso_green2, pso_red);
    core_test_enc_bind_buf(&tc, enc, 0u, vb.buf_id, 0u);
    tc.cv->enc_draw(enc, &dr);
    tc.cv->enc_end_pass(enc);
    tc.cv->enc_end(enc);
    core_test_commit_wait(&tc, enc, 3ull);

    tc.cv->readback_texture(tc.cmd, rt_tex, 0u, 10u, 1u, 64u, 64u, 64u * 4u, img, (uint32_t)sizeof(img));
    printf("TEST2_SWAPPED center=(%u,%u,%u,%u)\n", center[0], center[1], center[2], center[3]);
    if (center[1] != 255 || center[0] != 0) { fprintf(stderr, "FAIL TEST2 SWAPPED\n"); return 4; }

    /* Test 3: 1,000-frame / 648,000-draw throughput + TBDR pass-coalescing + retirement */
    bs_core_pass_desc_t bp_load = bp;
    bp_load.load_action = BS_CORE_LOAD_LOAD;
    double t0 = mono_sec();
    for (uint32_t f = 0u; f < 1000u; f++) {
        uint64_t fn = 4ull + f;
        tc.cv->enc_begin(enc);
        core_test_enc_begin_pass_tex(&tc, enc, &bp, rt_tex, (bs_tex_id){ 0ull });
        tc.cv->enc_set_viewport_scissor(enc, &vp);
        core_test_enc_set_pso(&tc, enc, pso_green);
        core_test_enc_bind_buf(&tc, enc, 0u, vb.buf_id, 0u);
        for (uint32_t d = 0u; d < 324u; d++) tc.cv->enc_draw(enc, &dr);
        /* Second begin_pass with same target + LOAD -> TBDR coalesced! */
        core_test_enc_begin_pass_tex(&tc, enc, &bp_load, rt_tex, (bs_tex_id){ 0ull });
        for (uint32_t d = 0u; d < 324u; d++) tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_end_primary(&tc, fn);
    }
    (void)tc.yv->wait_idle(tc.sync, 10000u);
    double dt = mono_sec() - t0;

    bs_core_cmd_stats_t st;
    tc.cv->get_stats(tc.cmd, &st);

    printf("BS_CORE_BENCH_PASS frames=1000 draws=%llu us_per_frame=%.2f ns_per_draw=%.2f fps=%.0f "
           "passes_opened=%llu coalesced=%llu standins=%llu done_cb=%llu\n",
           (unsigned long long)st.draws_encoded,
           (dt * 1e6) / 1000.0,
           (dt * 1e9) / (double)st.draws_encoded,
           1000.0 / dt,
           (unsigned long long)st.passes_opened,
           (unsigned long long)st.passes_coalesced,
           (unsigned long long)st.standin_fallbacks,
           (unsigned long long)__atomic_load_n(&done_cell, __ATOMIC_ACQUIRE));

    if (st.draws_encoded != 648003ull || st.passes_coalesced != 1000ull ||
        st.standin_fallbacks < 1ull || __atomic_load_n(&done_cell, __ATOMIC_ACQUIRE) < 1003ull) {
        fprintf(stderr, "FAIL TEST3 stats mismatch\n");
        return 5;
    }

    if (!run_wave_o1a_microbench(&tc, enc, rt_tex, lib_id, pso_green, pso_red, vb.buf_id, &bp, &vp)) {
        return 6;
    }
    if (!run_wave_o1b_microbench(&tc, enc, rt_tex, pso_green, vb.buf_id, &bp, &vp)) {
        return 7;
    }
    if (!run_wave_o1c_microbench(&tc, enc, &caps, rt_tex, &bp)) {
        return 8;
    }

    (void)tc.yv->wait_idle(tc.sync, 10000u);
    core_test_buf_destroy(&tc, &vb, 0ull);
    tc.mv->destroy_tex(tc.res, rt_tex, 0ull);
    core_test_destroy(&tc);
    return 0;
}
