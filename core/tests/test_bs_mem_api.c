/*
 * Blacksmith/core/tests/test_bs_mem_api.c
 * Pure-C23 TDD suite covering the split two-owner memory architecture:
 *   - Bellows host memory & counter contexts (bs_bellows_mem_ops.h), per-thread scratch bump
 *     pools (bs_bellows_mem_scratch.h), and raw Darwin IOSurface/Mach IPC (bs_bellows_iosurface.h);
 *   - Core Lane 2/4/6 Option A GPU memory, placed heaps, lifetime aliasing, staging
 *     lane telemetry, IOSurface texture wrap & opaque-alpha present, and raw-pthread
 *     zero-autorelease-leak verification (core_test_harness.h).
 * Compiled with -std=c23 -Wall -Wextra -Werror (ZERO Metal, ObjC, Vulkan, or D3D headers!).
 */
#include "bs_abi_temper.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_iosurface.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_mem_scratch.h"
#include "bs_bellows_os.h"
#include "core_test_harness.h"

#include <IOSurface/IOSurface.h>
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct test_scratch_worker {
    bs_scratch_pool_t *pool;
    uint32_t           tid;
    uint32_t           corruptions;
} test_scratch_worker_t;

static void *scratch_stress_worker(void *arg) {
    test_scratch_worker_t *w = (test_scratch_worker_t *)arg;
    const uint32_t sz = 400u * 1024u;
    const uint8_t pat = (uint8_t)(0xA0u + w->tid);
    for (uint32_t it = 0u; it < 16u; it++) {
        uint8_t *p = (uint8_t *)bs_scratch_pool_alloc(w->pool, sz, 16u);
        if (!p || (((uintptr_t)p & 15u) != 0u)) {
            w->corruptions++;
            continue;
        }
        bs_mem_fill(NULL, p, pat, sz);
        usleep(200u);
        for (uint32_t b = 0u; b < sz; b += 4096u) {
            if (p[b] != pat) {
                w->corruptions++;
                break;
            }
        }
    }
    return NULL;
}

typedef struct seq_scratch_arg {
    bs_scratch_pool_t *pool;
    int                ok;
} seq_scratch_arg_t;

static void *seq_scratch_worker(void *arg) {
    seq_scratch_arg_t *a = (seq_scratch_arg_t *)arg;
    uint8_t *p = (uint8_t *)bs_scratch_pool_alloc(a->pool, 1024u, 16u);
    if (!p || (((uintptr_t)p & 15u) != 0u)) {
        a->ok = 0;
        return NULL;
    }
    bs_mem_fill(NULL, p, 0x5Au, 1024u);
    a->ok = (p[0] == 0x5Au && p[1023] == 0x5Au) ? 1 : 0;
    return NULL;
}

#define UPL_CHUNK       65536u
#define UPL_FLOOD_COUNT 200u /* 200 x 64 KiB = 12.5 MiB > one 8 MiB lane slice */

static uint32_t upl_count_bad(const uint32_t *w, uint32_t n, uint32_t expected) {
    uint32_t bad = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        if (w[i] != expected) bad++;
    }
    return bad;
}

static void upl_commit(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, uint64_t frame_n) {
    tc->cv->enc_end(enc);
    tc->dv->commit_encoders(tc->disp, &enc, 1u, frame_n);
    (void)tc->yv->wait_idle(tc->sync, 10000u);
}

static int test_enc_upload_buffer(core_test_ctx_t *tc) {
    core_test_buf_t dst_b = { 0 };
    assert(core_test_buf_create(tc, 2u * UPL_CHUNK, NULL, 0u, &dst_b) == 1);
    uint32_t *dst = (uint32_t *)dst_b.cpu;
    assert(dst != NULL);
    bs_mem_zero(NULL, dst, 2u * UPL_CHUNK);

    uint32_t *src = (uint32_t *)bs_mem_host_alloc(NULL, UPL_CHUNK, 16u);
    assert(src != NULL);
    const uint32_t words = UPL_CHUNK / 4u;
    bs_core_cmd_enc_t *enc = tc->cv->enc_create(tc->cmd, 0u);
    assert(enc != NULL);

    /* C1: snapshot semantics — overwrite src right after recording, before commit. */
    for (uint32_t i = 0u; i < words; i++) src[i] = 0x5A5A0000u | (i & 0xFFFFu);
    tc->cv->enc_begin(enc);
    int rc1 = tc->cv->enc_upload_buffer(enc, dst_b.buf_id, 0u, src, UPL_CHUNK);
    bs_mem_fill(NULL, src, 0xEEu, UPL_CHUNK);
    upl_commit(tc, enc, 1ull);
    uint32_t bad1 = 0u;
    for (uint32_t i = 0u; i < words; i++) {
        if (dst[i] != (0x5A5A0000u | (i & 0xFFFFu))) bad1++;
    }
    if (rc1 != BS_CORE_OK || bad1 != 0u) {
        fprintf(stderr, "FAIL C1_UPLOAD_SNAPSHOT: rc=%d bad=%u/%u w0=0x%08x\n",
                rc1, bad1, words, dst[0]);
        return 1;
    }

    /* C2: volume beyond one lane slice in a single command buffer; first upload must survive. */
    for (uint32_t i = 0u; i < words; i++) src[i] = 0xA0A0A0A0u;
    tc->cv->enc_begin(enc);
    int rc2 = tc->cv->enc_upload_buffer(enc, dst_b.buf_id, 0u, src, UPL_CHUNK);
    for (uint32_t i = 0u; i < words; i++) src[i] = 0xB1B1B1B1u;
    for (uint32_t k = 0u; k < UPL_FLOOD_COUNT && rc2 == BS_CORE_OK; k++) {
        rc2 = tc->cv->enc_upload_buffer(enc, dst_b.buf_id, UPL_CHUNK, src, UPL_CHUNK);
    }
    upl_commit(tc, enc, 2ull);
    uint32_t bad_a = upl_count_bad(dst, words, 0xA0A0A0A0u);
    uint32_t bad_b = upl_count_bad(dst + words, words, 0xB1B1B1B1u);
    if (rc2 != BS_CORE_OK || bad_a != 0u || bad_b != 0u) {
        fprintf(stderr, "FAIL C2_UPLOAD_VOLUME: rc=%d first bad=%u flood bad=%u\n",
                rc2, bad_a, bad_b);
        return 1;
    }

    /* C3: invalid arguments are rejected without encoding. */
    bs_buf_id invalid_buf = { 0ull };
    int inv = 0;
    inv |= (tc->cv->enc_upload_buffer(NULL, dst_b.buf_id, 0u, src, 16u) != BS_CORE_ERR_INVALID);
    inv |= (tc->cv->enc_upload_buffer(enc, dst_b.buf_id, 0u, NULL, 16u) != BS_CORE_ERR_INVALID);
    inv |= (tc->cv->enc_upload_buffer(enc, dst_b.buf_id, 0u, src, 0u) != BS_CORE_ERR_INVALID);
    inv |= (tc->cv->enc_upload_buffer(enc, dst_b.buf_id, 2u * UPL_CHUNK - 8u, src, 16u) != BS_CORE_ERR_INVALID);
    inv |= (tc->cv->enc_upload_buffer(enc, invalid_buf, 0u, src, 16u) != BS_CORE_ERR_INVALID);
    if (inv) {
        fprintf(stderr, "FAIL C3_UPLOAD_INVALID_ARGS\n");
        return 1;
    }

    tc->cv->enc_destroy(enc);
    bs_mem_host_free(NULL, src);
    core_test_buf_destroy(tc, &dst_b, 2ull);
    printf("PASS C1-C3 enc_upload_buffer (snapshot, >1 lane slice volume, invalid args)\n");
    return 0;
}

static int test_gpu_reap_and_shared_import(core_test_ctx_t *tc) {
    int fails = 0;

    /* 1. GPU residency reaping on wait_idle + reap_retired without ring wrap */
    {
        const uint32_t kTexCount = 32u;
        const uint64_t kFrameN   = 100ull;
        (void)tc->yv->wait_idle(tc->sync, 5000u);
        tc->mv->reap_retired(tc->res, kFrameN);

        bs_core_res_health_t h0 = { 0 }, h1 = { 0 };
        tc->rv->get_health(tc->res, &h0);
        uint64_t u_before = 0ull, u_peak = 0ull, u_after = 0ull;
        tc->mv->get_budget_usage(tc->res, NULL, &u_before);

        bs_tex_id tids[32] = { { 0ull } };
        for (uint32_t i = 0u; i < kTexCount; i++) {
            bs_core_texture_desc_t td;
            bs_mem_zero(NULL, &td, sizeof(td));
            td.width = 1024u; td.height = 1024u;
            td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            td.mip_levels = 1u; td.sample_count = 1u;
            td.usage_flags = 1u | 2u;
            tids[i] = tc->mv->create_tex(tc->res, &td);
            assert(BS_TEX_ID_IS_VALID(tids[i]));
        }
        bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
        tc->cv->enc_begin(enc);
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, kFrameN);
        tc->mv->get_budget_usage(tc->res, NULL, &u_peak);

        for (uint32_t i = 0u; i < kTexCount; i++) {
            tc->mv->destroy_tex(tc->res, tids[i], kFrameN);
        }
        (void)tc->yv->wait_idle(tc->sync, 5000u);
        tc->mv->reap_retired(tc->res, kFrameN);
        tc->rv->get_health(tc->res, &h1);
        tc->mv->get_budget_usage(tc->res, NULL, &u_after);

        uint64_t retired_delta = (h1.objects_retired >= h0.objects_retired)
                                     ? (h1.objects_retired - h0.objects_retired) : 0ull;
        if (retired_delta < (uint64_t)kTexCount || u_after + 64ull * 1024ull * 1024ull > u_peak) {
            fprintf(stderr,
                    "FAIL REAP: retired_delta=%llu (want >=%u) gpu_alloc before=%.1fMiB peak=%.1fMiB after=%.1fMiB\n",
                    (unsigned long long)retired_delta, kTexCount,
                    (double)u_before / (1024.0 * 1024.0),
                    (double)u_peak / (1024.0 * 1024.0),
                    (double)u_after / (1024.0 * 1024.0));
            fails++;
        } else {
            printf("PASS GPU residency reaping (retired_delta=%llu peak=%.1fMiB -> after=%.1fMiB)\n",
                   (unsigned long long)retired_delta,
                   (double)u_peak / (1024.0 * 1024.0),
                   (double)u_after / (1024.0 * 1024.0));
        }
    }

    /* 2. import_shared_buf fail-closed (nonexistent, read-only, 4 TiB OOM) + valid RW mmap */
    {
        bs_buf_id bad_p = tc->rv->import_shared_buf(tc->res, "/nonexistent_bs_core_path/nope.bin",
                                                    16384ull, 0u);
        if (BS_BUF_ID_IS_VALID(bad_p)) {
            fprintf(stderr, "FAIL IMPORT_BAD_PATH: import_shared_buf succeeded on nonexistent path!\n");
            tc->mv->destroy_buf(tc->res, bad_p, 0ull);
            fails++;
        }

        bs_buf_id oom_b = tc->rv->import_shared_buf(tc->res, "/nonexistent_bs_core_path/oom.bin",
                                                    (1ull << 42), 0u);
        if (BS_BUF_ID_IS_VALID(oom_b)) {
            fprintf(stderr, "FAIL IMPORT_OOM: 4 TiB import unexpectedly succeeded!\n");
            tc->mv->destroy_buf(tc->res, oom_b, 0ull);
            fails++;
        }

        char ro_path[128];
        snprintf(ro_path, sizeof(ro_path), "/tmp/bs_mem_t2_ro_%d.bin", (int)getpid());
        int rfd = open(ro_path, O_CREAT | O_RDWR | O_TRUNC, 0600);
        assert(rfd >= 0);
        assert(ftruncate(rfd, 16384) == 0);
        close(rfd);
        assert(chmod(ro_path, 0400) == 0);

        bs_buf_id ro_b = tc->rv->import_shared_buf(tc->res, ro_path, 16384ull, 0u);
        chmod(ro_path, 0600);
        unlink(ro_path);
        if (BS_BUF_ID_IS_VALID(ro_b)) {
            fprintf(stderr, "FAIL IMPORT_RO: import_shared_buf succeeded on read-only file!\n");
            tc->mv->destroy_buf(tc->res, ro_b, 0ull);
            fails++;
        }

        char rw_path[128];
        snprintf(rw_path, sizeof(rw_path), "/tmp/bs_mem_t2_rw_%d.bin", (int)getpid());
        int wfd = open(rw_path, O_CREAT | O_RDWR | O_TRUNC, 0600);
        assert(wfd >= 0);
        uint32_t seed = 0x13579BDFu;
        assert(write(wfd, &seed, sizeof(seed)) == (ssize_t)sizeof(seed));
        assert(ftruncate(wfd, 16384) == 0);
        close(wfd);

        bs_buf_id rw_b = tc->rv->import_shared_buf(tc->res, rw_path, 16384ull, 1u);
        unlink(rw_path);
        bs_core_res_meta_t rm = { 0 };
        if (!BS_BUF_ID_IS_VALID(rw_b) || tc->mv->get_buf_meta(tc->res, rw_b, &rm) != 1 ||
            !rm.cpu_ptr || rm.byte_len < 16384ull || *(const uint32_t *)rm.cpu_ptr != seed) {
            fprintf(stderr, "FAIL IMPORT_RW: valid=%d ptr=%p len=%llu seed=0x%08x\n",
                    BS_BUF_ID_IS_VALID(rw_b), rm.cpu_ptr, (unsigned long long)rm.byte_len,
                    rm.cpu_ptr ? *(const uint32_t *)rm.cpu_ptr : 0u);
            fails++;
        } else {
            printf("PASS import_shared_buf (fail-closed nonexistent/RO/OOM + valid RW mmap exact)\n");
        }
        if (BS_BUF_ID_IS_VALID(rw_b)) tc->mv->destroy_buf(tc->res, rw_b, 0ull);
    }

    /* 3. create_buf_nocopy fail-closed (NULL, unaligned, 0, 4 TiB OOM) + zero-copy identity */
    {
        void *ext_mem = bs_mem_host_alloc(NULL, 32768u, 16384u);
        assert(ext_mem != NULL);
        (void)bs_mem_zero(NULL, ext_mem, 32768u);

        bs_buf_id bad_null = tc->rv->create_buf_nocopy(tc->res, NULL, 16384ull);
        bs_buf_id bad_algn = tc->rv->create_buf_nocopy(tc->res, (uint8_t *)ext_mem + 64u, 16384ull);
        bs_buf_id bad_zero = tc->rv->create_buf_nocopy(tc->res, ext_mem, 0ull);
        bs_buf_id bad_oom  = tc->rv->create_buf_nocopy(tc->res, ext_mem, (1ull << 42));
        if (BS_BUF_ID_IS_VALID(bad_null) || BS_BUF_ID_IS_VALID(bad_algn) ||
            BS_BUF_ID_IS_VALID(bad_zero) || BS_BUF_ID_IS_VALID(bad_oom)) {
            fprintf(stderr, "FAIL NOCOPY_NEG: invalid args unexpectedly succeeded\n");
            fails++;
        }

        *(uint32_t *)ext_mem = 0xCAFEBABEu;
        bs_buf_id nc_b = tc->rv->create_buf_nocopy(tc->res, ext_mem, 16384ull);
        bs_core_res_meta_t nm = { 0 };
        uint32_t upd = 0xDEADC0DEu;
        if (!BS_BUF_ID_IS_VALID(nc_b) || tc->mv->get_buf_meta(tc->res, nc_b, &nm) != 1 ||
            nm.cpu_ptr != ext_mem || nm.byte_len < 16384ull ||
            *(const uint32_t *)nm.cpu_ptr != 0xCAFEBABEu ||
            tc->mv->update_buf(tc->res, nc_b, 4u, &upd, sizeof(upd)) != BS_CORE_OK ||
            ((const uint32_t *)ext_mem)[1] != upd) {
            fprintf(stderr, "FAIL NOCOPY_ZERO_COPY: valid=%d ptr=%p exp=%p w0=0x%x w1=0x%x\n",
                    BS_BUF_ID_IS_VALID(nc_b), nm.cpu_ptr, ext_mem,
                    ((const uint32_t *)ext_mem)[0], ((const uint32_t *)ext_mem)[1]);
            fails++;
        } else {
            printf("PASS create_buf_nocopy (fail-closed NULL/unaligned/0/OOM + zero-copy identity)\n");
        }
        if (BS_BUF_ID_IS_VALID(nc_b)) tc->mv->destroy_buf(tc->res, nc_b, 0ull);
        (void)tc->yv->wait_idle(tc->sync, 5000u);
        tc->mv->reap_retired(tc->res, 200ull);
        bs_mem_host_free(NULL, ext_mem);
    }

    (void)tc->yv->wait_idle(tc->sync, 5000u);
    tc->mv->reap_retired(tc->res, 200ull);
    return fails;
}

static int test_bs_mem_iosurface_api(core_test_ctx_t *tc) {
    const uint32_t kW = 64u, kH = 64u;
    bs_mem_iosurface_t *s1 = bs_mem_iosurface_create(NULL, kW, kH, BS_IOSURF_FMT_BGRA8);
    if (!s1 || !bs_mem_iosurface_ref(s1)) {
        fprintf(stderr, "FAIL IOSURF_CREATE\n");
        return 1;
    }
    uint32_t w = 0u, h = 0u, pitch = 0u;
    bs_mem_iosurface_get_info(s1, &w, &h, &pitch);
    if (w != kW || h != kH || pitch < kW * 4u) {
        fprintf(stderr, "FAIL IOSURF_INFO: w=%u h=%u pitch=%u\n", w, h, pitch);
        bs_mem_iosurface_destroy(s1);
        return 1;
    }

    uint32_t lock_pitch = 0u;
    uint8_t *base = (uint8_t *)bs_mem_iosurface_lock(s1, 0u, &lock_pitch);
    if (!base || lock_pitch != pitch) {
        fprintf(stderr, "FAIL IOSURF_LOCK\n");
        bs_mem_iosurface_destroy(s1);
        return 1;
    }
    const uint32_t kPix = 0xFF332211u; /* B=0x11, G=0x22, R=0x33, A=0xFF */
    for (uint32_t y = 0u; y < kH; y++) {
        uint32_t *row = (uint32_t *)(base + (size_t)y * (size_t)lock_pitch);
        for (uint32_t x = 0u; x < kW; x++) row[x] = kPix;
    }
    bs_mem_iosurface_unlock(s1, 0u);

    uint32_t mport = bs_mem_iosurface_create_mach_port(s1);
    bs_mem_iosurface_t *s2 = bs_mem_iosurface_from_mach_port(NULL, mport);
    bs_mem_iosurface_release_mach_port(mport);
    if (!s2) {
        fprintf(stderr, "FAIL IOSURF_MACH_PORT (port=%u)\n", mport);
        bs_mem_iosurface_destroy(s1);
        return 1;
    }

    uint32_t p2 = 0u;
    const uint8_t *r2 = (const uint8_t *)bs_mem_iosurface_lock(s2, 1u, &p2);
    uint32_t got_cpu = r2 ? *(const uint32_t *)r2 : 0u;
    bs_mem_iosurface_unlock(s2, 1u);
    if (got_cpu != kPix) {
        fprintf(stderr, "FAIL IOSURF_CPU_READBACK: got=0x%08x want=0x%08x\n", got_cpu, kPix);
        bs_mem_iosurface_destroy(s2);
        bs_mem_iosurface_destroy(s1);
        return 1;
    }

    bs_core_texture_desc_t td;
    bs_mem_zero(NULL, &td, sizeof(td));
    td.width        = kW;
    td.height       = kH;
    td.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
    td.mip_levels   = 1u;
    td.sample_count = 1u;
    td.usage_flags  = 1u | 2u | 4u;
    bs_tex_id tid = tc->rv->create_tex_from_iosurface(tc->res, &td, bs_mem_iosurface_ref(s2));
    uint32_t *rb = (uint32_t *)bs_mem_host_calloc(NULL, (size_t)kW * (size_t)kH, sizeof(uint32_t));
    int rb_rc = (BS_TEX_ID_IS_VALID(tid) && rb)
                    ? tc->cv->readback_texture(tc->cmd, tid, 0u, 0u, 0u, kW, kH, kW * 4u,
                                               rb, kW * kH * 4u)
                    : BS_CORE_ERR_INVALID;
    int bad = (!BS_TEX_ID_IS_VALID(tid) || rb_rc != BS_CORE_OK || !rb ||
               rb[0] != kPix || rb[kW * kH - 1u] != kPix);
    if (bad) {
        fprintf(stderr, "FAIL IOSURF_GPU_TEX: valid=%d rb_rc=%d p0=0x%08x plast=0x%08x\n",
                BS_TEX_ID_IS_VALID(tid), rb_rc, rb ? rb[0] : 0u, rb ? rb[kW * kH - 1u] : 0u);
    }
    bs_mem_host_free(NULL, rb);
    if (BS_TEX_ID_IS_VALID(tid)) {
        tc->mv->destroy_tex(tc->res, tid, 0ull);
        (void)tc->yv->wait_idle(tc->sync, 5000u);
        tc->mv->reap_retired(tc->res, 1000ull);
    }
    bs_mem_iosurface_destroy(s2);
    bs_mem_iosurface_destroy(s1);
    if (bad) return 1;

    /* Bellows live page size + Temper-clamped IOSurface pitch alignment & dim/buffer bounds */
    uint32_t pg = bs_os_page_size();
    bs_os_hw_info_t hw;
    bs_mem_zero(NULL, &hw, sizeof(hw));
    if (pg < 4096u || (pg & (pg - 1u)) != 0u || bs_os_query_hw_info(&hw) != 0 ||
        hw.page_size_bytes != pg) {
        fprintf(stderr, "FAIL BELLOWS_PAGE_SIZE: pg=%u hw_pg=%u\n", pg, hw.page_size_bytes);
        return 1;
    }
    bs_temper_profile_t tp;
    bs_mem_zero(NULL, &tp, sizeof(tp));
    tp.size             = (uint32_t)sizeof(tp);
    tp.abi_version      = BS_TEMPER_ABI_VERSION;
    tp.cache_line_bytes = 128u;
    tp.max_tex_dim_2d   = 128u;
    tp.max_buffer_bytes = 128ull * 1024ull;
    bs_mem_iosurface_t *st_ok = bs_mem_iosurface_create_for_temper(NULL, &tp, 128u, 128u, BS_IOSURF_FMT_BGRA8);
    uint32_t tw = 0u, th = 0u, tpitch = 0u;
    if (st_ok) bs_mem_iosurface_get_info(st_ok, &tw, &th, &tpitch);
    bs_mem_iosurface_t *st_dim_w = bs_mem_iosurface_create_for_temper(NULL, &tp, 129u, 64u, BS_IOSURF_FMT_BGRA8);
    bs_mem_iosurface_t *st_dim_h = bs_mem_iosurface_create_for_temper(NULL, &tp, 64u, 129u, BS_IOSURF_FMT_BGRA8);
    tp.max_tex_dim_2d   = 512u;
    tp.max_buffer_bytes = 65536ull; /* 256x256x4 = 262144 > 65536 */
    bs_mem_iosurface_t *st_buf = bs_mem_iosurface_create_for_temper(NULL, &tp, 256u, 256u, BS_IOSURF_FMT_BGRA8);
    int temper_bad = (!st_ok || tw != 128u || th != 128u || (tpitch % 128u) != 0u ||
                      st_dim_w != NULL || st_dim_h != NULL || st_buf != NULL);
    if (st_ok)    bs_mem_iosurface_destroy(st_ok);
    if (st_dim_w) bs_mem_iosurface_destroy(st_dim_w);
    if (st_dim_h) bs_mem_iosurface_destroy(st_dim_h);
    if (st_buf)   bs_mem_iosurface_destroy(st_buf);
    if (temper_bad) {
        fprintf(stderr, "FAIL IOSURF_TEMPER_CLAMP: ok=%d w=%u h=%u pitch=%u rej=(%d,%d,%d)\n",
                st_ok != NULL, tw, th, tpitch, st_dim_w == NULL, st_dim_h == NULL, st_buf == NULL);
        return 1;
    }
    printf("PASS Bellows bs_os_page_size(%u) + bs_mem_iosurface_create_for_temper (pitch=%u, dim/buf clamps)\n",
           pg, tpitch);
    return 0;
}

typedef struct opaque_pres_probe {
    bs_waitword_t ww;
    uint32_t      got_w;
    uint32_t      got_h;
    uint32_t      got_edr;
    int           got_frame;
    int           inspect_rc;
    float         rgba[4];
} opaque_pres_probe_t;

static int opaque_pres_done_pred(void *p) {
    const opaque_pres_probe_t *pr = (const opaque_pres_probe_t *)p;
    return __atomic_load_n(&pr->got_frame, __ATOMIC_ACQUIRE);
}

static void opaque_pres_on_surface(void *user_ctx, void *iosurface_ref,
                                   uint32_t w, uint32_t h, uint32_t is_edr) {
    opaque_pres_probe_t *pr = (opaque_pres_probe_t *)user_ctx;
    if (!pr || !iosurface_ref) return;
    pr->got_w   = w;
    pr->got_h   = h;
    pr->got_edr = is_edr;
    IOSurfaceRef surf = (IOSurfaceRef)iosurface_ref;
    if (IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL) == kIOReturnSuccess) {
        const uint8_t *base = (const uint8_t *)IOSurfaceGetBaseAddress(surf);
        size_t bpr = IOSurfaceGetBytesPerRow(surf);
        const uint8_t *row = base + (size_t)(h / 2u) * bpr;
        if (is_edr) {
            const _Float16 *px = (const _Float16 *)(row + (size_t)(w / 2u) * 8u);
            pr->rgba[0] = (float)px[0];
            pr->rgba[1] = (float)px[1];
            pr->rgba[2] = (float)px[2];
            pr->rgba[3] = (float)px[3];
        } else {
            const uint8_t *px = row + (size_t)(w / 2u) * 4u; /* BGRA byte order */
            pr->rgba[0] = (float)px[2] / 255.0f;
            pr->rgba[1] = (float)px[1] / 255.0f;
            pr->rgba[2] = (float)px[0] / 255.0f;
            pr->rgba[3] = (float)px[3] / 255.0f;
        }
        IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);
        pr->inspect_rc = BS_CORE_OK;
    } else {
        pr->inspect_rc = BS_CORE_ERR_DEVICE;
    }
    __atomic_store_n(&pr->got_frame, 1, __ATOMIC_RELEASE);
    bs_waitword_wake_all(&pr->ww);
}

static int test_iosurface_present_opaque_alpha(void) {
    static const struct {
        const char *name;
        uint32_t    src_fmt;
        uint32_t    expect_edr;
        float       clear_rgba[4];
        float       expect_rgb[3];
    } kCases[3] = {
        { "BGRA8Unorm",      BS_CORE_FMT_BGRA8_UNORM,      0u,
          { 0.80f, 0.25f, 0.10f, 0.0f }, { 0.80f, 0.25f, 0.10f } },
        { "BGRA8Unorm_sRGB", BS_CORE_FMT_BGRA8_UNORM_SRGB, 0u,
          { 0.50f, 0.214f, 0.0f, 0.0f }, { 0.735f, 0.500f, 0.0f } },
        { "RGBA16Float_EDR", 115u,                         1u,
          { 2.50f, 0.50f, 0.0f, 0.0f },  { 2.50f, 0.50f, 0.0f } },
    };

    for (uint32_t i = 0u; i < 3u; i++) {
        opaque_pres_probe_t pr;
        bs_mem_zero(NULL, &pr, sizeof(pr));
        pr.inspect_rc = BS_CORE_ERR_INVALID;

        bs_core_create_info_t ci;
        bs_mem_zero(NULL, &ci, sizeof(ci));
        ci.present_surface_cb  = opaque_pres_on_surface;
        ci.present_surface_ctx = &pr;
        core_test_ctx_t ptc;
        bs_mem_zero(NULL, &ptc, sizeof(ptc));
        assert(core_test_init(&ptc, &ci) == 1);

        bs_core_texture_desc_t td;
        bs_mem_zero(NULL, &td, sizeof(td));
        td.width = 64u; td.height = 64u;
        td.pixel_format = kCases[i].src_fmt;
        td.mip_levels = 1u; td.sample_count = 1u;
        td.usage_flags = 0x3u;
        bs_tex_id tex = ptc.mv->create_tex(ptc.res, &td);
        assert(BS_TEX_ID_IS_VALID(tex));

        bs_tex_id no_tex = { 0ull };
        bs_core_cmd_enc_t *enc = ptc.cv->enc_primary(ptc.cmd);
        bs_core_pass_desc_t pass;
        bs_mem_zero(NULL, &pass, sizeof(pass));
        pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
        for (uint32_t c = 0u; c < 4u; c++) pass.clear_rgba[c] = kCases[i].clear_rgba[c];

        ptc.cv->enc_begin(enc);
        core_test_enc_begin_pass_tex(&ptc, enc, &pass, tex, no_tex);
        ptc.cv->enc_end_pass(enc);
        ptc.dv->present_copy(ptc.disp, enc, tex, 1ull);
        ptc.cv->enc_end(enc);
        ptc.dv->commit_encoders(ptc.disp, &enc, 1u, 1ull);
        (void)bs_waitword_wait(&pr.ww, opaque_pres_done_pred, &pr, 5000u);
        core_test_destroy(&ptc);

        int ok = (pr.got_frame == 1 && pr.inspect_rc == BS_CORE_OK &&
                  pr.got_w == 64u && pr.got_h == 64u && pr.got_edr == kCases[i].expect_edr &&
                  pr.rgba[3] > 0.99f);
        for (uint32_t c = 0u; c < 3u; c++) {
            float d = pr.rgba[c] - kCases[i].expect_rgb[c];
            if (d < 0.0f) d = -d;
            if (d > 0.02f) ok = 0;
        }
        if (!ok) {
            fprintf(stderr, "FAIL OPAQUE_PRES(%s): got=%d rc=%d edr=%u rgba=(%.3f,%.3f,%.3f,%.3f)\n",
                    kCases[i].name, pr.got_frame, pr.inspect_rc, pr.got_edr,
                    pr.rgba[0], pr.rgba[1], pr.rgba[2], pr.rgba[3]);
            return 1;
        }
    }
    printf("PASS IOSurface present opaque-alpha enforcement (BGRA8, BGRA8_sRGB, RGBA16F_EDR: A=0 -> A=1)\n");
    return 0;
}

typedef struct raw_pthread_leak_ctx {
    core_test_ctx_t *tc;
    uint64_t         gpu_start;
    uint64_t         gpu_end_in_thread;
    int              fail;
} raw_pthread_leak_ctx_t;

static void *raw_pthread_leak_worker(void *arg) {
    raw_pthread_leak_ctx_t *ctx = (raw_pthread_leak_ctx_t *)arg;
    core_test_ctx_t *tc = ctx->tc;
    const uint64_t kSlabBytes = 8ull * 1024ull * 1024ull;
    const uint32_t kIters     = 40u; /* 320 MB cumulative churn on a raw pthread with NO @autoreleasepool */

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    if (!enc) {
        ctx->fail = 8;
        return NULL;
    }
    tc->mv->get_budget_usage(tc->res, NULL, &ctx->gpu_start);
    uint64_t frame_n = tc->yv->done_serial(tc->sync) + 100ull;

    for (uint32_t i = 0u; i < kIters; i++) {
        core_test_buf_t sb = { 0 };
        if (core_test_buf_create(tc, kSlabBytes, NULL, 0u, &sb) != 1 || !sb.cpu || sb.bytes < kSlabBytes) {
            ctx->fail = 1;
            return NULL;
        }
        uint8_t *p = (uint8_t *)sb.cpu;
        p[0] = (uint8_t)(i & 0xFFu);
        p[kSlabBytes - 1u] = (uint8_t)(i ^ 0xA5u);

        uint32_t patch = 0x5A000000u | i;
        if (tc->mv->update_buf(tc->res, sb.buf_id, 64u, &patch, sizeof(patch)) != BS_CORE_OK) {
            ctx->fail = 5;
            return NULL;
        }

        core_test_buf_t ab = { 0 };
        if (core_test_buf_create(tc, 64u, &patch, sizeof(patch), &ab) != 1) {
            ctx->fail = 6;
            return NULL;
        }
        bs_core_cmd_argbuf_entry_t ent;
        bs_mem_zero(NULL, &ent, sizeof(ent));
        ent.kind        = BS_CORE_ARGBUF_BUFFER;
        ent.byte_offset = 0u;
        ent.handle_raw  = sb.buf_id.raw;
        if (tc->cv->write_argbuf(tc->cmd, ab.buf_id, 0u, 0u, &ent, 1u) != BS_CORE_OK) {
            ctx->fail = 7;
            return NULL;
        }
        core_test_buf_destroy(tc, &ab, frame_n);
        core_test_buf_destroy(tc, &sb, frame_n);

        for (uint32_t f = 0u; f < 2u; f++) {
            frame_n++;
            tc->cv->enc_begin(enc);
            tc->cv->enc_end(enc);
            tc->dv->commit_encoders(tc->disp, &enc, 1u, frame_n);
            (void)tc->yv->wait_frame(tc->sync, frame_n, 5000u);
            tc->mv->reap_retired(tc->res, frame_n);
        }
    }

    (void)tc->yv->wait_idle(tc->sync, 5000u);
    tc->mv->reap_retired(tc->res, frame_n + 10ull);
    /* Sample GPU allocated bytes BEFORE this raw pthread exits (must NOT rely on thread-exit pool drain). */
    tc->mv->get_budget_usage(tc->res, NULL, &ctx->gpu_end_in_thread);
    return NULL;
}

static int test_raw_pthread_no_autorelease_leak(core_test_ctx_t *tc) {
    raw_pthread_leak_ctx_t ctx;
    bs_mem_zero(NULL, &ctx, sizeof(ctx));
    ctx.tc = tc;
    pthread_t th;
    assert(pthread_create(&th, NULL, raw_pthread_leak_worker, &ctx) == 0);
    pthread_join(th, NULL);

    uint64_t growth = (ctx.gpu_end_in_thread > ctx.gpu_start)
                          ? (ctx.gpu_end_in_thread - ctx.gpu_start) : 0ull;
    const uint64_t kMaxGrowth = 32ull * 1024ull * 1024ull;
    if (ctx.fail != 0 || growth > kMaxGrowth) {
        fprintf(stderr,
                "FAIL RAW_PTHREAD_AUTORELEASE_LEAK: fail=%d start=%.1fMB end=%.1fMB growth=%.1fMB (limit 32.0MB)\n",
                ctx.fail, (double)ctx.gpu_start / (1024.0 * 1024.0),
                (double)ctx.gpu_end_in_thread / (1024.0 * 1024.0),
                (double)growth / (1024.0 * 1024.0));
        return 1;
    }
    printf("PASS raw-pthread 320MB buf+update+argbuf churn (0 autorelease leak: start=%.1fMB end=%.1fMB delta=+%.1fMB)\n",
           (double)ctx.gpu_start / (1024.0 * 1024.0),
           (double)ctx.gpu_end_in_thread / (1024.0 * 1024.0),
           (double)growth / (1024.0 * 1024.0));
    return 0;
}

static int test_bellows_host_and_scratch(void) {
    /* 1. Tracked host memory context, alignment, realloc, bounds-checked byte ops, and saturation */
    bs_mem_t *hmem = bs_mem_host_ctx_create();
    assert(hmem != NULL);
    bs_mem_host_stats_t hs0, hs1, hs2;
    bs_mem_host_get_stats(hmem, &hs0);
    assert(hs0.host_allocs_total == 0ull && hs0.host_bytes_live == 0ull);

    uint8_t *p1 = (uint8_t *)bs_mem_host_alloc(hmem, 4096u, 64u);
    assert(p1 != NULL && (((uintptr_t)p1 & 63u) == 0u));
    uint32_t *p2 = (uint32_t *)bs_mem_host_calloc(hmem, 256u, sizeof(uint32_t));
    assert(p2 != NULL && p2[0] == 0u && p2[255] == 0u);

    for (uint32_t i = 0u; i < 256u; i++) p2[i] = 0x5A000000u | i;
    assert(bs_mem_copy(hmem, p1, 4096u, p2, 256u * sizeof(uint32_t)) == BS_CORE_OK);
    assert(bs_mem_copy(hmem, p1, 64u, p2, 128u) != BS_CORE_OK); /* overflow rejected */
    assert(bs_mem_copy(hmem, NULL, 64u, p2, 16u) != BS_CORE_OK);
    assert(((uint32_t *)p1)[0] == 0x5A000000u && ((uint32_t *)p1)[255] == 0x5A0000FFu);
    assert(bs_mem_zero(hmem, p1, 4096u) == BS_CORE_OK);
    assert(((uint32_t *)p1)[0] == 0u && ((uint32_t *)p1)[255] == 0u);
    assert(bs_mem_fill(hmem, p1, 0xABu, 64u) == BS_CORE_OK);
    assert(p1[0] == 0xABu && p1[63] == 0xABu && p1[64] == 0u);
    assert(bs_mem_cmp(p1, p1 + 16u, 16u) == 0);
    assert(bs_mem_cmp(p1, p1 + 64u, 16u) != 0);
    const uint8_t needle[2] = { 0xABu, 0x00u };
    assert(bs_mem_find(p1, 128u, needle, sizeof(needle)) == p1 + 63u);

    void *np = bs_mem_host_calloc(NULL, 16u, sizeof(uint32_t));
    assert(np != NULL && ((uint32_t *)np)[0] == 0u && ((uint32_t *)np)[15] == 0u);
    bs_mem_host_free(NULL, np);

    bs_mem_host_get_stats(hmem, &hs1);
    assert(hs1.host_allocs_total == 2ull);
    assert(hs1.host_bytes_live >= 4096ull + 1024ull);
    assert(hs1.host_bytes_peak >= hs1.host_bytes_live);
    assert(hs1.copy_bytes_total >= 1024ull);

    bs_mem_host_free(hmem, p1);
    bs_mem_host_free(hmem, p2);
    bs_mem_host_get_stats(hmem, &hs2);
    assert(hs2.host_bytes_live == 0ull);
    assert(hs2.host_bytes_peak == hs1.host_bytes_peak);

    /* realloc: NULL->alloc, grow preserving contents, shrink, free via 0 */
    uint32_t *rp = (uint32_t *)bs_mem_host_realloc(hmem, NULL, 128u * sizeof(uint32_t), 32u);
    assert(rp != NULL && (((uintptr_t)rp & 31u) == 0u));
    for (uint32_t i = 0u; i < 128u; i++) rp[i] = 0x33000000u | i;
    rp = (uint32_t *)bs_mem_host_realloc(hmem, rp, 512u * sizeof(uint32_t), 32u);
    assert(rp != NULL && (((uintptr_t)rp & 31u) == 0u));
    for (uint32_t i = 0u; i < 128u; i++) assert(rp[i] == (0x33000000u | i));
    rp = (uint32_t *)bs_mem_host_realloc(hmem, rp, 32u * sizeof(uint32_t), 16u);
    assert(rp != NULL && rp[0] == 0x33000000u && rp[31] == 0x3300001Fu);
    assert(bs_mem_host_realloc(hmem, rp, 0ull, 16u) == NULL);
    bs_mem_host_get_stats(hmem, &hs2);
    assert(hs2.host_bytes_live == 0ull);

    /* Mismatched free must saturate host_bytes_live at 0 (no unsigned underflow) */
    void *p_untracked = bs_mem_host_alloc(NULL, 4096u, 16u);
    assert(p_untracked != NULL);
    bs_mem_host_free(hmem, p_untracked);
    bs_mem_host_get_stats(hmem, &hs2);
    assert(hs2.host_bytes_live == 0ull);

    /* Page-aligned VM alloc/free (16 KiB pages for zero-copy Metal UMA) */
    uint64_t vm_sz = 0ull;
    assert(bs_mem_host_vm_alloc(hmem, 0ull, &vm_sz) == NULL && vm_sz == 0ull);
    uint8_t *vm = (uint8_t *)bs_mem_host_vm_alloc(hmem, 4096u, &vm_sz);
    assert(vm != NULL && vm_sz == 16384ull && (((uintptr_t)vm & 16383u) == 0u));
    vm[0] = 0x5Au; vm[16383] = 0xA5u;
    bs_mem_host_get_stats(hmem, &hs1);
    assert(hs1.host_bytes_live == 16384ull);
    bs_mem_host_vm_free(hmem, vm, vm_sz);
    bs_mem_host_get_stats(hmem, &hs2);
    assert(hs2.host_bytes_live == 0ull);
    bs_mem_host_ctx_destroy(hmem);

    /* 2. Bellows bs_scratch_pool_t alignment, 8-thread stress, >512 KiB NULL fallback, >32 sequential threads */
    bs_scratch_pool_t *pool = bs_scratch_pool_create();
    assert(pool != NULL);
    void *sc0 = bs_scratch_pool_alloc(pool, 37u, 16u);
    void *sc1 = bs_scratch_pool_alloc(pool, 64u, 64u);
    assert(sc0 != NULL && sc1 != NULL && sc1 != sc0);
    assert(((uintptr_t)sc0 & 15u) == 0u && ((uintptr_t)sc1 & 63u) == 0u);
    assert(bs_scratch_pool_alloc(pool, 600u * 1024u, 8u) == NULL);

    pthread_t th[8];
    test_scratch_worker_t args[8];
    for (uint32_t t = 0u; t < 8u; t++) {
        args[t].pool = pool; args[t].tid = t; args[t].corruptions = 0u;
        assert(pthread_create(&th[t], NULL, scratch_stress_worker, &args[t]) == 0);
    }
    uint32_t total_corrupt = 0u;
    for (uint32_t t = 0u; t < 8u; t++) {
        pthread_join(th[t], NULL);
        total_corrupt += args[t].corruptions;
    }
    assert(total_corrupt == 0u);

    uint32_t null_cnt = 0u;
    for (uint32_t i = 0u; i < 40u; i++) {
        seq_scratch_arg_t sa = { pool, 0 };
        pthread_t sth;
        assert(pthread_create(&sth, NULL, seq_scratch_worker, &sa) == 0);
        pthread_join(sth, NULL);
        if (!sa.ok) null_cnt++;
    }
    assert(null_cnt == 0u);
    bs_scratch_pool_destroy(pool);

    printf("PASS Bellows host memory counters + realloc + byte ops + multi/seq-thread scratch pool\n");
    return 0;
}

int main(void) {
    if (test_bellows_host_and_scratch() != 0) return 1;

    void *uma_raw = bs_mem_host_alloc(NULL, 65536u, 16384u);
    assert(uma_raw != NULL);
    uint8_t *uma = (uint8_t *)uma_raw;
    for (uint32_t i = 0u; i < 65536u; i++) uma[i] = (uint8_t)(i & 0xFFu);

    bs_core_create_info_t ci;
    bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.uma_pool_base  = uma;
    ci.uma_pool_bytes = 65536u;
    core_test_ctx_t tc;
    bs_mem_zero(NULL, &tc, sizeof(tc));
    assert(core_test_init(&tc, &ci) == 1);

    /* 1. Core Lane 2 UMA pool pointer resolution & bounds checks */
    assert(tc.rv->uma_ptr(tc.res, 4096u, 1024u) == uma + 4096u);
    assert(tc.rv->uma_ptr(tc.res, 65000u, 1024u) == NULL);
    assert(tc.rv->uma_ptr(tc.res, 0u, 0u) == NULL);

    /* 2. Option A placed heap, range alloc/free, lifetime aliasing planner, placement, live_resources decrement */
    {
        bs_core_heap_desc_t hd;
        bs_mem_zero(NULL, &hd, sizeof(hd));
        hd.byte_size    = 4ull * 1024ull * 1024ull;
        hd.heap_type    = BS_CORE_HEAP_TYPE_PLACEMENT;
        hd.storage_mode = BS_CORE_HEAP_STORAGE_PRIVATE;
        bs_heap_id hid = tc.mv->create_heap(tc.res, &hd);
        assert(BS_HEAP_ID_IS_VALID(hid));

        bs_core_heap_alloc_t ha0 = { 0 }, ha1 = { 0 };
        assert(tc.mv->heap_alloc_range(tc.res, hid, 65536ull, 4096ull, &ha0) == BS_CORE_OK);
        assert(tc.mv->heap_alloc_range(tc.res, hid, 65536ull, 4096ull, &ha1) == BS_CORE_OK);
        assert(ha0.offset != ha1.offset);
        assert(tc.mv->heap_free_range(tc.res, hid, &ha0) == BS_CORE_OK);
        assert(tc.mv->heap_free_range(tc.res, hid, &ha1) == BS_CORE_OK);

        bs_core_texture_desc_t td;
        bs_mem_zero(NULL, &td, sizeof(td));
        td.width = 64u; td.height = 64u;
        td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        td.mip_levels = 1u; td.sample_count = 1u;
        td.usage_flags = 1u | 4u;
        bs_core_size_align_t sa = { 0 };
        assert(tc.mv->heap_tex_size_align(tc.res, &td, BS_CORE_HEAP_STORAGE_PRIVATE, &sa) == BS_CORE_OK);
        assert(sa.size > 0ull);

        /* Non-overlapping lifetimes must alias at offset 0 with alias_barrier_mask bit 1 set */
        bs_polish_pfx_heap_req_t reqs[2] = {
            { sa.size, sa.align, 0u, 1u },
            { sa.size, sa.align, 2u, 3u }
        };
        bs_polish_pfx_heap_plan_t plan;
        bs_mem_zero(NULL, &plan, sizeof(plan));
        assert(tc.mv->heap_plan_lifetimes(reqs, 2u, &plan) == BS_CORE_OK);
        assert(plan.offsets[0] == 0ull && plan.offsets[1] == 0ull);
        assert((plan.alias_barrier_mask & (1u << 1)) != 0u);

        bs_tex_id pt0 = tc.mv->create_tex_on_heap(tc.res, hid, plan.offsets[0], &td);
        assert(BS_TEX_ID_IS_VALID(pt0));
        assert(tc.mv->make_tex_aliasable(tc.res, pt0) == BS_CORE_OK);
        bs_tex_id pt1 = tc.mv->create_tex_on_heap(tc.res, hid, plan.offsets[1], &td);
        assert(BS_TEX_ID_IS_VALID(pt1));

        bs_core_heap_stats_t hst;
        bs_mem_zero(NULL, &hst, sizeof(hst));
        assert(tc.mv->heap_stats(tc.res, hid, &hst) == BS_CORE_OK && hst.live_resources == 2u);

        tc.mv->destroy_tex(tc.res, pt0, 0ull);
        tc.mv->reap_retired(tc.res, 0ull);
        bs_mem_zero(NULL, &hst, sizeof(hst));
        assert(tc.mv->heap_stats(tc.res, hid, &hst) == BS_CORE_OK && hst.live_resources == 1u);

        tc.mv->destroy_tex(tc.res, pt1, 0ull);
        tc.mv->reap_retired(tc.res, 0ull);
        assert(tc.mv->heap_stats(tc.res, hid, &hst) == BS_CORE_OK && hst.live_resources == 0u);
        tc.mv->destroy_heap(tc.res, hid, 0ull);
        printf("PASS Core Lane 2 placed heap, lifetime aliasing & live_resources decrement\n");
    }

    /* 3. Option A GPU buffer create, direct CPU map, bounds-checked update, and readback */
    {
        uint32_t seed[4] = { 0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u };
        core_test_buf_t b = { 0 };
        assert(core_test_buf_create(&tc, 4096u, seed, (uint32_t)sizeof(seed), &b) == 1);
        uint32_t *bptr = (uint32_t *)b.cpu;
        assert(bptr != NULL && b.bytes >= 4096ull);
        assert(bptr[0] == 0x11223344u && bptr[3] == 0xDDEEFF00u);

        uint32_t patch = 0xCAFEBABEu;
        assert(tc.mv->update_buf(tc.res, b.buf_id, 4u, &patch, 4u) == BS_CORE_OK);
        assert(bptr[1] == 0xCAFEBABEu);
        assert(tc.mv->update_buf(tc.res, b.buf_id, 4094u, &patch, 4u) != BS_CORE_OK); /* OOB rejected */
        uint32_t rdata = 0u;
        assert(core_test_buf_read(&b, 4u, &rdata, 4u) == 1 && rdata == 0xCAFEBABEu);
        core_test_buf_destroy(&tc, &b, 0ull);
    }

    /* 4. Encoder-ordered buffer upload through Core Lane 2 staging ring */
    if (test_enc_upload_buffer(&tc) != 0) return 1;

    /* 5. Unified Core Lane 2 staging telemetry (inline dedup, UMA nocopy/stage/rb, ICB internal bufs,
     *    deferred overflow survival across unrelated commits, and encoder creation attribution) */
    {
        tc.rv->set_uma_pool(tc.res, uma, 65536u);
        bs_core_res_health_t h0 = { 0 }, h1 = { 0 }, h2 = { 0 };
        tc.rv->get_health(tc.res, &h0);
        assert(h0.lane_ring_overflows >= 1ull); /* exercised by C2 flood above */

        bs_core_texture_desc_t ptd;
        bs_mem_zero(NULL, &ptd, sizeof(ptd));
        ptd.width = 16u; ptd.height = 16u;
        ptd.pixel_format = BS_CORE_FMT_RGBA8_UNORM; ptd.mip_levels = 1u;
        ptd.sample_count = 1u; ptd.usage_flags = 1u; /* Private */
        bs_tex_id ptex = tc.mv->create_tex(tc.res, &ptd);
        assert(BS_TEX_ID_IS_VALID(ptex));

        uint32_t ind_words[16 * 4];
        for (uint32_t k = 0u; k < 16u; k++) {
            ind_words[k * 4u + 0u] = 3u; ind_words[k * 4u + 1u] = 1u;
            ind_words[k * 4u + 2u] = 0u; ind_words[k * 4u + 3u] = 0u;
        }
        core_test_buf_t ind_b = { 0 };
        assert(core_test_buf_create(&tc, sizeof(ind_words), ind_words, (uint32_t)sizeof(ind_words), &ind_b) == 1);

        uint32_t ubo_data[8] = { 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
        bs_buf_id no_buf = { 0ull };
        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        tc.cv->enc_begin(enc);
        tc.cv->enc_set_inline_bytes(enc, 0u, ubo_data, (uint32_t)sizeof(ubo_data));
        tc.cv->enc_set_inline_bytes(enc, 0u, ubo_data, (uint32_t)sizeof(ubo_data));

        bs_core_upload_tex_desc_t utd = { 0u, 0u, 16u, 16u, 16u * 4u, 0u };
        assert(tc.cv->upload_texture(tc.cmd, enc, ptex, &utd, uma + 4096u, 16u * 16u * 4u) == BS_CORE_OK);
        assert(tc.cv->upload_texture(tc.cmd, enc, ptex, &utd, uma + 4100u, 16u * 16u * 4u) == BS_CORE_OK);

        bs_core_blit_copy_t uma_rb;
        bs_mem_zero(NULL, &uma_rb, sizeof(uma_rb));
        uma_rb.copy_kind = 0u; uma_rb.dst_offset = 16384u; uma_rb.byte_size = 64u;
        bs_core_cmd_blit_ids_t uma_ids;
        bs_mem_zero(NULL, &uma_ids, sizeof(uma_ids));
        uma_ids.src_buf    = ind_b.buf_id;
        uma_ids.dst_is_uma = 1u;
        tc.cv->enc_blit_copy(enc, &uma_ids, &uma_rb);

        bs_core_draw_indirect_t di;
        bs_mem_zero(NULL, &di, sizeof(di));
        di.prim_type = BS_CORE_PRIM_TRIANGLE | BS_CORE_DRAW_IND_PREPASS_BIT | BS_CORE_DRAW_IND_NO_DRAW_ID_BIT;
        di.draw_count = 16u; di.stride = 16u;
        tc.cv->enc_draw_indirect(enc, ind_b.buf_id, no_buf, &di);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 10ull);

        tc.rv->get_health(tc.res, &h1);
        assert(h1.lane_inline_cache_hits > h0.lane_inline_cache_hits);
        assert(h1.lane_uma_nocopy_blits  > h0.lane_uma_nocopy_blits);
        assert(h1.lane_uma_stage_blits   > h0.lane_uma_stage_blits);
        assert(h1.lane_uma_nocopy_rbs    > h0.lane_uma_nocopy_rbs);
        assert(h1.internal_bufs_created >= h0.internal_bufs_created + 24ull);
        assert(bs_mem_cmp(uma + 16384u, ind_words, 64u) == 0);

        /* Deferred lane overflow survival across unrelated commits */
        core_test_buf_t ov_b = { 0 };
        assert(core_test_buf_create(&tc, 2u * UPL_CHUNK, NULL, 0u, &ov_b) == 1);
        uint32_t *ov_dst = (uint32_t *)ov_b.cpu;
        bs_mem_zero(NULL, ov_dst, 2u * UPL_CHUNK);
        uint32_t *ov_a = (uint32_t *)bs_mem_host_alloc(NULL, UPL_CHUNK, 16u);
        uint32_t *ov_b_src = (uint32_t *)bs_mem_host_alloc(NULL, UPL_CHUNK, 16u);
        assert(ov_a && ov_b_src);
        for (uint32_t i = 0u; i < UPL_CHUNK / 4u; i++) {
            ov_a[i]     = 0xCAFE0000u | (i & 0xFFFFu);
            ov_b_src[i] = 0xBEEF0000u | (i & 0xFFFFu);
        }
        bs_core_cmd_enc_t *enc_a = tc.cv->enc_create(tc.cmd, 0u);
        bs_core_cmd_enc_t *enc_o = tc.cv->enc_create(tc.cmd, 0u);
        assert(enc_a && enc_o);
        tc.cv->enc_begin(enc_a);
        for (uint32_t k = 0u; k < UPL_FLOOD_COUNT; k++) {
            assert(tc.cv->enc_upload_buffer(enc_a, ov_b.buf_id, 0u, ov_a, UPL_CHUNK) == BS_CORE_OK);
        }
        assert(tc.cv->enc_upload_buffer(enc_a, ov_b.buf_id, UPL_CHUNK, ov_b_src, UPL_CHUNK) == BS_CORE_OK);
        tc.cv->enc_end(enc_a);
        for (uint64_t r = 0ull; r < 2ull; r++) {
            tc.cv->enc_begin(enc_o);
            tc.cv->enc_end(enc_o);
            core_test_commit_wait(&tc, enc_o, 11ull + r);
            (void)tc.yv->poll_done(tc.sync);
        }
        core_test_commit_wait(&tc, enc_a, 13ull);
        assert(bs_mem_cmp(ov_dst, ov_a, UPL_CHUNK) == 0);
        assert(bs_mem_cmp(ov_dst + UPL_CHUNK / 4u, ov_b_src, UPL_CHUNK) == 0);
        tc.rv->get_health(tc.res, &h2);
        assert(h2.lane_ring_overflows > h1.lane_ring_overflows);
        bs_mem_host_free(NULL, ov_a);
        bs_mem_host_free(NULL, ov_b_src);
        tc.cv->enc_destroy(enc_a);
        tc.cv->enc_destroy(enc_o);
        core_test_buf_destroy(&tc, &ov_b, 13ull);
        core_test_buf_destroy(&tc, &ind_b, 13ull);
        tc.mv->destroy_tex(tc.res, ptex, 13ull);

        /* Fresh encoder lane ring buffer is accounted in core_resource->get_health */
        bs_core_res_health_t em0 = { 0 }, em1 = { 0 };
        tc.rv->get_health(tc.res, &em0);
        bs_core_cmd_enc_t *e_chk = tc.cv->enc_create(tc.cmd, 0u);
        assert(e_chk != NULL);
        tc.rv->get_health(tc.res, &em1);
        assert(em1.internal_bufs_created > em0.internal_bufs_created);
        assert(em1.internal_buf_bytes    > em0.internal_buf_bytes);
        tc.cv->enc_destroy(e_chk);
        printf("PASS Core Lane 2 staging telemetry (inline dedup, UMA nocopy/stage/rb, overflow survival, enc stats)\n");
    }

    /* 6. Lane-staged cross-format texture bounce (enc_copy_tex_bounce) */
    {
        const uint32_t kDim = 32u, kBpp = 8u, kBytes = kDim * kDim * kBpp;
        bs_core_texture_desc_t td;
        bs_mem_zero(NULL, &td, sizeof(td));
        td.width = kDim; td.height = kDim;
        td.pixel_format = 112u; /* RGBA16Snorm */
        td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 3u;
        bs_tex_id src_t = tc.mv->create_tex(tc.res, &td);
        td.pixel_format = 104u; /* RG32Sint */
        bs_tex_id dst_t = tc.mv->create_tex(tc.res, &td);
        assert(BS_TEX_ID_IS_VALID(src_t) && BS_TEX_ID_IS_VALID(dst_t));

        uint32_t *pat = (uint32_t *)bs_mem_host_alloc(NULL, kBytes, 16u);
        uint32_t *got = (uint32_t *)bs_mem_host_calloc(NULL, 1u, kBytes);
        assert(pat && got);
        for (uint32_t i = 0u; i < kBytes / 4u; i++) pat[i] = 0x13570000u ^ (i * 0x0101u);
        core_test_buf_t src_b = { 0 };
        assert(core_test_buf_create(&tc, kBytes, pat, kBytes, &src_b) == 1);

        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        tc.cv->enc_begin(enc);
        bs_core_blit_copy_t up;
        bs_mem_zero(NULL, &up, sizeof(up));
        up.copy_kind = 2u; up.width = kDim; up.height = kDim; up.bytes_per_row = kDim * kBpp;
        bs_core_cmd_blit_ids_t up_ids;
        bs_mem_zero(NULL, &up_ids, sizeof(up_ids));
        up_ids.src_buf = src_b.buf_id; up_ids.dst_tex = src_t;
        tc.cv->enc_blit_copy(enc, &up_ids, &up);

        bs_core_tex_bounce_t tb;
        bs_mem_zero(NULL, &tb, sizeof(tb));
        tb.src_w = kDim; tb.src_h = kDim;
        tb.dst_w = kDim; tb.dst_h = kDim;
        tb.bytes_per_row = kDim * kBpp; tb.byte_size = kBytes;
        assert(tc.cv->enc_copy_tex_bounce(enc, src_t, dst_t, &tb) == BS_CORE_OK);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 14ull);

        assert(tc.cv->readback_texture(tc.cmd, dst_t, 0u, 0u, 0u, kDim, kDim, kDim * kBpp, got, kBytes) == BS_CORE_OK);
        assert(bs_mem_cmp(got, pat, kBytes) == 0);
        bs_core_tex_bounce_t bad = tb; bad.byte_size = 0u;
        assert(tc.cv->enc_copy_tex_bounce(NULL, src_t, dst_t, &tb) == BS_CORE_ERR_INVALID);
        assert(tc.cv->enc_copy_tex_bounce(enc, src_t, dst_t, NULL) == BS_CORE_ERR_INVALID);
        assert(tc.cv->enc_copy_tex_bounce(enc, src_t, dst_t, &bad) == BS_CORE_ERR_INVALID);
        bs_mem_host_free(NULL, pat);
        bs_mem_host_free(NULL, got);
        core_test_buf_destroy(&tc, &src_b, 14ull);
        tc.mv->destroy_tex(tc.res, src_t, 14ull);
        tc.mv->destroy_tex(tc.res, dst_t, 14ull);
        printf("PASS enc_copy_tex_bounce cross-format bit-exact + invalid args\n");
    }

    /* 7. Residency-set view invariance + sampler/DS deferred retirement */
    {
        bs_core_heap_desc_t hd;
        bs_mem_zero(NULL, &hd, sizeof(hd));
        hd.byte_size = 4u * 1024u * 1024u;
        hd.storage_mode = BS_CORE_HEAP_STORAGE_SHARED;
        hd.heap_type = BS_CORE_HEAP_TYPE_PLACEMENT;
        bs_heap_id hid = tc.mv->create_heap(tc.res, &hd);
        assert(BS_HEAP_ID_IS_VALID(hid));

        bs_core_texture_desc_t td;
        bs_mem_zero(NULL, &td, sizeof(td));
        td.width = 64u; td.height = 64u;
        td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td.mip_levels = 1u; td.sample_count = 1u;
        td.usage_flags = 1u | 2u | 16u;
        bs_core_size_align_t tsa = { 0 };
        assert(tc.mv->heap_tex_size_align(tc.res, &td, BS_CORE_HEAP_STORAGE_SHARED, &tsa) == BS_CORE_OK);
        bs_core_heap_alloc_t ta = { 0 };
        assert(tc.mv->heap_alloc_range(tc.res, hid, tsa.size, tsa.align, &ta) == BS_CORE_OK);
        bs_tex_id htex = tc.mv->create_tex_on_heap(tc.res, hid, ta.offset, &td);
        assert(BS_TEX_ID_IS_VALID(htex));

        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        /* Two commits: first reaps earlier frees, second flushes residency_dirty */
        tc.cv->enc_begin(enc); tc.cv->enc_end(enc); core_test_commit_wait(&tc, enc, 15ull);
        tc.cv->enc_begin(enc); tc.cv->enc_end(enc); core_test_commit_wait(&tc, enc, 16ull);

        bs_core_res_health_t h0 = { 0 }, h1 = { 0 };
        tc.rv->get_health(tc.res, &h0);
        bs_core_tex_view_desc_t vd;
        bs_mem_zero(NULL, &vd, sizeof(vd));
        vd.pixel_format = BS_CORE_FMT_RGBA8_UNORM; vd.tex_type = 1u;
        bs_tex_id vtex = tc.rv->create_tex_view(tc.res, htex, &vd);
        assert(BS_TEX_ID_IS_VALID(vtex));
        tc.mv->destroy_tex(tc.res, vtex, 0ull);
        tc.cv->enc_begin(enc); tc.cv->enc_end(enc); core_test_commit_wait(&tc, enc, 17ull);
        tc.cv->enc_begin(enc); tc.cv->enc_end(enc); core_test_commit_wait(&tc, enc, 18ull);
        tc.rv->get_health(tc.res, &h1);
        assert(h1.residency_commits == h0.residency_commits);
        bs_core_heap_stats_t hs_mid = { 0 };
        assert(tc.mv->heap_stats(tc.res, hid, &hs_mid) == BS_CORE_OK && hs_mid.live_resources == 1u);

        tc.mv->destroy_tex(tc.res, htex, 0ull);
        tc.mv->reap_retired(tc.res, 18ull);
        bs_core_heap_stats_t hs1 = { 0 };
        assert(tc.mv->heap_stats(tc.res, hid, &hs1) == BS_CORE_OK && hs1.live_resources == 0u);
        tc.mv->destroy_heap(tc.res, hid, 0ull);

        /* Destroying live sampler & DS retires both objects */
        tc.rv->get_health(tc.res, &h0);
        bs_core_sampler_desc_t sd = { 0u, 0u, 1u, 1u, 0.0f, 0.0f, 0.0f };
        bs_smp_id smp = tc.rv->create_smp(tc.res, &sd);
        assert(BS_SMP_ID_IS_VALID(smp));
        bs_ds_id ds = core_test_create_ds(&tc, 1u, 1u);
        assert(BS_DS_ID_IS_VALID(ds));
        tc.rv->destroy_smp(tc.res, smp, 0ull);
        tc.sv->destroy_ds(tc.sh, ds, 0ull);
        tc.cv->enc_begin(enc); tc.cv->enc_end(enc); core_test_commit_wait(&tc, enc, 20ull);
        tc.mv->reap_retired(tc.res, 20ull);
        tc.rv->get_health(tc.res, &h1);
        assert(h1.objects_retired >= h0.objects_retired + 2ull);
        printf("PASS view residency invariance & sampler/DS deferred retirement\n");
    }

    /* 11. Kind 2 core_resource safety: interval non-POT align, ML tensor double-free/private IO,
     *     IO multi-batch error propagation & UMA pool swap while staging */
    {
        bs_core_heap_interval_t bad_iv = { .byte_size = 4096ull, .align = 3000ull,
                                           .first_pass = 0u, .last_pass = 0u };
        uint64_t bad_off = 0ull, bad_tot = 0ull;
        assert(tc.mv->heap_plan_intervals(&bad_iv, 1u, &bad_off, NULL, &bad_tot, NULL) == BS_CORE_ERR_INVALID);

        bs_core_caps_t caps;
        bs_core_get_caps(tc.core, &caps);
        if (caps.flags & BS_CORE_CAP_TENSOR) {
            bs_core_tensor_desc_t td;
            bs_mem_zero(NULL, &td, sizeof(td));
            td.data_type = BS_CORE_TENSOR_DTYPE_FLOAT32;
            td.rank = 1u; td.dims[0] = 4;
            td.usage_flags = BS_CORE_TENSOR_USAGE_COMPUTE;
            bs_tensor_id t1 = tc.rv->create_tensor(tc.res, &td, (bs_buf_id){ 0ull });
            assert(BS_TENSOR_ID_IS_VALID(t1));
            uint32_t s1 = (uint32_t)(t1.raw & 0xFFFFFFFFull);
            uint32_t g1 = (uint32_t)(t1.raw >> 32);
            tc.rv->destroy_tensor(tc.res, t1, 0ull);
            bs_tensor_id dead_bumped = { ((uint64_t)(g1 + 1u) << 32) | (uint64_t)s1 };
            tc.rv->destroy_tensor(tc.res, dead_bumped, 0ull);
            bs_tensor_id t2 = tc.rv->create_tensor(tc.res, &td, (bs_buf_id){ 0ull });
            bs_tensor_id t3 = tc.rv->create_tensor(tc.res, &td, (bs_buf_id){ 0ull });
            assert(BS_TENSOR_ID_IS_VALID(t2) && BS_TENSOR_ID_IS_VALID(t3));
            assert((uint32_t)(t2.raw & 0xFFFFFFFFull) != (uint32_t)(t3.raw & 0xFFFFFFFFull));
            tc.rv->destroy_tensor(tc.res, t2, 0ull);
            tc.rv->destroy_tensor(tc.res, t3, 0ull);

            td.storage_mode = BS_CORE_HEAP_STORAGE_PRIVATE;
            bs_tensor_id tp = tc.rv->create_tensor(tc.res, &td, (bs_buf_id){ 0ull });
            assert(BS_TENSOR_ID_IS_VALID(tp));
            float vals[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
            assert(tc.rv->tensor_write(tc.res, tp, vals, NULL) == BS_CORE_ERR_INVALID);
            assert(tc.rv->tensor_read(tc.res, tp, vals, NULL) == BS_CORE_ERR_INVALID);
            tc.rv->destroy_tensor(tc.res, tp, 0ull);
        }

        char io_path[256];
        snprintf(io_path, sizeof(io_path), "/tmp/bs_test_io_ord_%d.bin", (int)getpid());
        const uint32_t kBigBytes = 2u * 1024u * 1024u;
        uint8_t *io_src = (uint8_t *)bs_mem_host_alloc(NULL, kBigBytes, 16u);
        assert(io_src != NULL);
        for (uint32_t i = 0u; i < kBigBytes; i++) io_src[i] = (uint8_t)((i * 37u + 11u) & 0xFFu);
        FILE *f = fopen(io_path, "wb");
        assert(f != NULL);
        assert(fwrite(io_src, 1u, kBigBytes, f) == kBigBytes);
        fclose(f);
        bs_io_file_id fid = tc.rv->io_open_file(tc.res, io_path);
        assert(BS_IO_FILE_ID_IS_VALID(fid));
        core_test_buf_t ib1, ib2;
        assert(core_test_buf_create(&tc, kBigBytes, NULL, 0u, &ib1));
        assert(core_test_buf_create(&tc, 64u, NULL, 0u, &ib2));
        /* OOB file offset rejected cleanly before Metal encode (no debug-layer abort) */
        assert(tc.rv->io_load_buffer(tc.res, fid, (uint64_t)kBigBytes, ib2.buf_id, 0ull, 64ull) == BS_CORE_ERR_INVALID);
        /* Multi-batch serial ordering: 2 MiB batch 1 + 64B batch 2 both bit-exact after wait_idle */
        assert(tc.rv->io_load_buffer(tc.res, fid, 0ull, ib1.buf_id, 0ull, (uint64_t)kBigBytes) == BS_CORE_OK);
        assert(tc.rv->io_commit_and_signal(tc.res, (bs_event_id){ 0ull }, 0ull) == BS_CORE_OK);
        assert(tc.rv->io_load_buffer(tc.res, fid, 0ull, ib2.buf_id, 0ull, 64ull) == BS_CORE_OK);
        assert(tc.rv->io_commit_and_signal(tc.res, (bs_event_id){ 0ull }, 0ull) == BS_CORE_OK);
        assert(tc.rv->io_wait_idle(tc.res, 5000u) == BS_CORE_OK);
        assert(bs_mem_cmp(ib1.cpu, io_src, kBigBytes) == 0);
        assert(bs_mem_cmp(ib2.cpu, io_src, 64u) == 0);
        core_test_buf_destroy(&tc, &ib2, 0ull);
        core_test_buf_destroy(&tc, &ib1, 0ull);
        tc.rv->io_destroy_file(tc.res, fid, 0ull);
        bs_mem_host_free(NULL, io_src);
        unlink(io_path);
        printf("PASS Kind 2 core_resource safety (heap view, align, ML tensor, IO serial/bounds)\n");
    }

    if (test_gpu_reap_and_shared_import(&tc) != 0) return 1;
    if (test_bs_mem_iosurface_api(&tc) != 0) return 1;
    if (test_raw_pthread_no_autorelease_leak(&tc) != 0) return 1;
    if (test_iosurface_present_opaque_alpha() != 0) return 1;

    core_test_destroy(&tc);
    bs_mem_host_free(NULL, uma_raw);
    printf("test_bs_mem_api (pure C23 Bellows + Option A Core): ALL SECTIONS PASSED\n");
    return 0;
}
