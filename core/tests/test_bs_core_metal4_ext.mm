/*
 * Blacksmith/core/tests/test_bs_core_metal4_ext.mm
 * Real Metal 4 GPU TDD suite covering Shots 80-89 over Option A Core Lane 1-6 contracts.
 * Runs under MTL_DEBUG_LAYER=1 on Apple Silicon.
 */
#import <QuartzCore/CAMetalLayer.h>
#include "core_test_harness.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_cpp.hpp"
#include "bs_bellows_mem_ops.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
const uint8_t *test_core_m4ext_air_bytes(void);
uint32_t       test_core_m4ext_air_len(void);
const uint8_t *test_core_m4ext_bin_air_bytes(void);
uint32_t       test_core_m4ext_bin_air_len(void);
const uint8_t *test_core_m4ext_stitch_air_bytes(void);
uint32_t       test_core_m4ext_stitch_air_len(void);
const uint8_t *test_m4_core_ext_log_air_bytes(void);
uint32_t       test_m4_core_ext_log_air_len(void);
}

#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        return 1; \
    } \
} while (0)

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* ============================================================================
 * Shot 80: Placement MTLHeap, O(1) Offset Sub-Allocator & Resource Aliasing
 * ============================================================================ */
static int test_shot80_offset_alloc_stress(core_test_ctx_t *tc) {
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_PLACEMENT_HEAP) != 0u,
          "BS_CORE_CAP_PLACEMENT_HEAP missing in caps.flags=0x%x", caps.flags);

    const uint64_t kHeapBytes = 64ull * 1024ull * 1024ull; /* 64 MiB */
    bs_core_heap_desc_t hd;
    (void)bs_mem_zero(NULL, &hd, sizeof(hd));
    hd.byte_size        = kHeapBytes;
    hd.heap_type        = BS_CORE_HEAP_TYPE_PLACEMENT;
    hd.storage_mode     = BS_CORE_HEAP_STORAGE_PRIVATE;
    hd.sparse_page_size = BS_CORE_SPARSE_PAGE_NONE;
    hd.max_allocs       = 4096u;
    bs_heap_id heap = tc->mv->create_heap(tc->res, &hd);
    CHECK(BS_HEAP_ID_IS_VALID(heap), "create_heap 64MiB failed");

    bs_core_heap_stats_t st;
    CHECK(tc->mv->heap_stats(tc->res, heap, &st) == BS_CORE_OK, "heap_stats initial failed");
    CHECK(st.total_bytes == kHeapBytes && st.used_bytes == 0ull &&
          st.largest_free_block == kHeapBytes && st.alloc_count == 0u,
          "unexpected initial stats total=%llu used=%llu largest=%llu cnt=%u",
          (unsigned long long)st.total_bytes, (unsigned long long)st.used_bytes,
          (unsigned long long)st.largest_free_block, st.alloc_count);

    static const uint64_t kAligns[4] = { 256ull, 4096ull, 16384ull, 65536ull };
    bs_mem::Vec<bs_core_heap_alloc_t> live;
    live.reserve(1024);

    uint32_t rng = 0x13579BDFu;
    uint32_t total_allocs = 0u;
    uint32_t total_frees  = 0u;
    for (uint32_t step = 0u; step < 10000u; step++) {
        bool do_alloc = live.empty() || (live.size() < 512u && (xorshift32(&rng) % 100u) < 58u);
        if (do_alloc) {
            uint64_t align = kAligns[xorshift32(&rng) & 3u];
            uint64_t sz    = 256ull + (uint64_t)(xorshift32(&rng) % (64u * 1024u));
            sz = (sz + 255ull) & ~255ull;
            bs_core_heap_alloc_t a;
            (void)bs_mem_zero(NULL, &a, sizeof(a));
            if (tc->mv->heap_alloc_range(tc->res, heap, sz, align, &a) == BS_CORE_OK) {
                CHECK((a.offset & (align - 1ull)) == 0ull,
                      "misaligned offset=%llu align=%llu",
                      (unsigned long long)a.offset, (unsigned long long)align);
                CHECK(a.size >= sz && a.offset + a.size <= kHeapBytes,
                      "out-of-bounds alloc off=%llu sz=%llu",
                      (unsigned long long)a.offset, (unsigned long long)a.size);
                if (step < 256u || (step & 63u) == 0u) {
                    for (const auto &o : live) {
                        bool overlap = (a.offset < o.offset + o.size) && (o.offset < a.offset + a.size);
                        CHECK(!overlap, "OVERLAP [%llu,%llu) vs [%llu,%llu)",
                              (unsigned long long)a.offset, (unsigned long long)(a.offset + a.size),
                              (unsigned long long)o.offset, (unsigned long long)(o.offset + o.size));
                    }
                }
                live.push_back(a);
                total_allocs++;
            }
        } else {
            size_t idx = xorshift32(&rng) % live.size();
            bs_core_heap_alloc_t a = live[idx];
            live[idx] = live.back();
            live.pop_back();
            CHECK(tc->mv->heap_free_range(tc->res, heap, &a) == BS_CORE_OK, "heap_free_range failed");
            total_frees++;
        }
    }

    for (const auto &a : live) {
        CHECK(tc->mv->heap_free_range(tc->res, heap, &a) == BS_CORE_OK, "final heap_free_range failed");
        total_frees++;
    }
    live.clear();

    CHECK(tc->mv->heap_stats(tc->res, heap, &st) == BS_CORE_OK, "heap_stats final failed");
    CHECK(st.used_bytes == 0ull && st.alloc_count == 0u && st.largest_free_block == kHeapBytes,
          "coalescing leak! used=%llu allocs=%u largest=%llu expected=%llu",
          (unsigned long long)st.used_bytes, st.alloc_count,
          (unsigned long long)st.largest_free_block, (unsigned long long)kHeapBytes);

    tc->mv->destroy_heap(tc->res, heap, 0ull);
    printf("  [PASS] T80_1_OFFSET_ALLOC_STRESS (10000 ops: %u allocs / %u frees, 100%% coalesced to 64 MiB)\n",
           total_allocs, total_frees);
    return 0;
}

static int test_shot80_placed_buffers_aliasing_gpu(core_test_ctx_t *tc) {
    bs_core_size_align_t bsa = {0, 0};
    CHECK(tc->mv->heap_buf_size_align(tc->res, 4096ull, BS_CORE_HEAP_STORAGE_SHARED, &bsa) == BS_CORE_OK,
          "heap_buf_size_align failed");
    CHECK(bsa.size >= 4096ull && bsa.align >= 16ull,
          "invalid buffer size_align (%llu, %llu)",
          (unsigned long long)bsa.size, (unsigned long long)bsa.align);

    bs_core_heap_desc_t hd;
    (void)bs_mem_zero(NULL, &hd, sizeof(hd));
    hd.byte_size    = 4ull * 1024ull * 1024ull;
    hd.heap_type    = BS_CORE_HEAP_TYPE_PLACEMENT;
    hd.storage_mode = BS_CORE_HEAP_STORAGE_SHARED;
    bs_heap_id heap = tc->mv->create_heap(tc->res, &hd);
    CHECK(BS_HEAP_ID_IS_VALID(heap), "create shared placement heap failed");

    bs_core_cmd_enc_t *enc0 = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc0);
    tc->cv->enc_end(enc0);
    core_test_end_primary(tc, 1ull);
    tc->yv->wait_idle(tc->sync, 5000u);
    bs_core_res_health_t h0, h1;
    tc->rv->get_health(tc->res, &h0);
    CHECK(h0.residency_commits >= 1ull, "expected heap residency commit >= 1, got %llu",
          (unsigned long long)h0.residency_commits);

    bs_buf_id placed[8];
    for (uint32_t i = 0u; i < 8u; i++) {
        placed[i] = tc->mv->create_buf_on_heap(tc->res, heap, (uint64_t)i * 65536ull, 4096ull, NULL, 0u);
        CHECK(BS_BUF_ID_IS_VALID(placed[i]), "create_buf_on_heap %u failed", i);
    }
    tc->cv->enc_begin(enc0);
    tc->cv->enc_end(enc0);
    core_test_end_primary(tc, 2ull);
    tc->yv->wait_idle(tc->sync, 5000u);
    tc->rv->get_health(tc->res, &h1);
    CHECK(h1.residency_commits == h0.residency_commits,
          "placed buffers triggered residency commit! before=%llu after=%llu",
          (unsigned long long)h0.residency_commits, (unsigned long long)h1.residency_commits);

    bs_buf_id alias_buf = tc->mv->create_buf_on_heap(tc->res, heap, 0ull, 4096ull, NULL, 0u);
    CHECK(BS_BUF_ID_IS_VALID(alias_buf), "create aliased buffer on heap failed");

    CHECK(tc->mv->make_buf_aliasable(tc->res, placed[0]) == BS_CORE_OK,
          "make_buf_aliasable on heap buffer failed");
    core_test_buf_t out_buf;
    CHECK(core_test_buf_create(tc, 4096u, NULL, 0u, &out_buf) == 1, "create standalone buffer failed");
    CHECK(tc->mv->make_buf_aliasable(tc->res, out_buf.buf_id) == BS_CORE_ERR_INVALID,
          "make_buf_aliasable on non-heap buffer must fail cleanly");

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "install compute lib failed");
    bs_core_compute_pso_desc_t c1, c2;
    (void)bs_mem_zero(NULL, &c1, sizeof(c1));
    snprintf(c1.cs_entry, sizeof(c1.cs_entry), "write_a");
    bs_cpso_id cp1 = tc->sv->submit_cpso(tc->sh, &c1, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cp1), "install write_a PSO failed");
    (void)bs_mem_zero(NULL, &c2, sizeof(c2));
    snprintf(c2.cs_entry, sizeof(c2.cs_entry), "read_b_add1");
    bs_cpso_id cp2 = tc->sv->submit_cpso(tc->sh, &c2, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cp2), "install read_b_add1 PSO failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    core_test_enc_bind_buf(tc, enc, 0u, placed[0], 0u);
    core_test_enc_dispatch(tc, enc, cp1, 4u, 1u, 1u, 64u, 1u, 1u);

    bs_core_stage_barrier_t sb = { BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_STAGE_DISPATCH_BIT };
    tc->cv->enc_stage_barrier(enc, &sb);

    core_test_enc_bind_buf(tc, enc, 0u, alias_buf, 0u);
    core_test_enc_bind_buf(tc, enc, 1u, out_buf.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, cp2, 4u, 1u, 1u, 64u, 1u, 1u);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 3ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    const uint32_t *out_ptr = (const uint32_t *)out_buf.cpu;
    CHECK(out_ptr != NULL && out_buf.bytes == 4096ull, "output buffer_contents failed");
    for (uint32_t i = 0u; i < 256u; i++) {
        uint32_t exp = 0xCAFE0001u + i;
        CHECK(out_ptr[i] == exp, "aliased buffer mismatch at [%u]: got 0x%08x expected 0x%08x",
              i, out_ptr[i], exp);
    }

    for (uint32_t i = 0u; i < 8u; i++) tc->mv->destroy_buf(tc->res, placed[i], 3ull);
    tc->mv->destroy_buf(tc->res, alias_buf, 3ull);
    core_test_buf_destroy(tc, &out_buf, 3ull);
    tc->mv->destroy_heap(tc->res, heap, 3ull);
    tc->yv->poll_done(tc->sync);

    printf("  [PASS] T80_2_PLACED_BUFFERS_AND_ALIASING_GPU (residency commits constant=%llu, 256/256 aliased words exact)\n",
           (unsigned long long)h1.residency_commits);
    return 0;
}

static int test_shot80_placed_textures_aliasing_gpu(core_test_ctx_t *tc) {
    bs_tex_id no_tex = { 0ull };
    bs_core_texture_desc_t td;
    (void)bs_mem_zero(NULL, &td, sizeof(td));
    td.width        = 64u;
    td.height       = 64u;
    td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    td.mip_levels   = 1u;
    td.sample_count = 1u;
    td.usage_flags  = 1u | 2u; /* ShaderRead | RenderTarget */

    bs_core_size_align_t tsa = {0, 0};
    CHECK(tc->mv->heap_tex_size_align(tc->res, &td, BS_CORE_HEAP_STORAGE_PRIVATE, &tsa) == BS_CORE_OK,
          "heap_tex_size_align failed");
    CHECK(tsa.size >= 64ull * 64ull * 4ull && tsa.align > 0ull,
          "invalid texture size_align (%llu, %llu)",
          (unsigned long long)tsa.size, (unsigned long long)tsa.align);

    bs_core_heap_desc_t hd;
    (void)bs_mem_zero(NULL, &hd, sizeof(hd));
    hd.byte_size    = 8ull * 1024ull * 1024ull;
    hd.heap_type    = BS_CORE_HEAP_TYPE_PLACEMENT;
    hd.storage_mode = BS_CORE_HEAP_STORAGE_PRIVATE;
    bs_heap_id heap = tc->mv->create_heap(tc->res, &hd);
    CHECK(BS_HEAP_ID_IS_VALID(heap), "create private placement heap failed");

    bs_core_heap_alloc_t allocA;
    CHECK(tc->mv->heap_alloc_range(tc->res, heap, tsa.size, tsa.align, &allocA) == BS_CORE_OK,
          "heap_alloc_range for texA failed");

    bs_tex_id texA = tc->mv->create_tex_on_heap(tc->res, heap, allocA.offset, &td);
    CHECK(BS_TEX_ID_IS_VALID(texA), "create texA on heap failed");

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.load_action   = BS_CORE_LOAD_CLEAR;
    pd.store_action  = BS_CORE_STORE_STORE;
    pd.clear_rgba[0] = 1.0f; pd.clear_rgba[1] = 0.0f; pd.clear_rgba[2] = 1.0f; pd.clear_rgba[3] = 1.0f;
    core_test_enc_begin_pass_tex(tc, enc, &pd, texA, no_tex);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 4ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    uint8_t px[64 * 64 * 4];
    (void)bs_mem_zero(NULL, px, sizeof(px));
    CHECK(tc->cv->readback_texture(tc->cmd, texA, 0u, 0u, 0u, 64u, 64u, 64u * 4u, px, sizeof(px)) == BS_CORE_OK,
          "readback texA failed");
    CHECK(px[0] == 255u && px[1] == 0u && px[2] == 255u && px[3] == 255u,
          "texA pixel mismatch (%u,%u,%u,%u)", px[0], px[1], px[2], px[3]);

    CHECK(tc->mv->make_tex_aliasable(tc->res, texA) == BS_CORE_OK, "make_tex_aliasable on texA failed");
    CHECK(tc->mv->heap_free_range(tc->res, heap, &allocA) == BS_CORE_OK, "free allocA failed");

    bs_core_heap_alloc_t allocB;
    CHECK(tc->mv->heap_alloc_range(tc->res, heap, tsa.size, tsa.align, &allocB) == BS_CORE_OK,
          "heap_alloc_range for texB failed");
    CHECK(allocB.offset == allocA.offset, "expected coalesced reuse of offset 0, got %llu",
          (unsigned long long)allocB.offset);

    bs_tex_id texB = tc->mv->create_tex_on_heap(tc->res, heap, allocB.offset, &td);
    CHECK(BS_TEX_ID_IS_VALID(texB), "create texB on heap failed");

    tc->cv->enc_begin(enc);
    pd.clear_rgba[0] = 0.0f; pd.clear_rgba[1] = 1.0f; pd.clear_rgba[2] = 1.0f; pd.clear_rgba[3] = 1.0f;
    core_test_enc_begin_pass_tex(tc, enc, &pd, texB, no_tex);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 5ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    (void)bs_mem_zero(NULL, px, sizeof(px));
    CHECK(tc->cv->readback_texture(tc->cmd, texB, 0u, 0u, 0u, 64u, 64u, 64u * 4u, px, sizeof(px)) == BS_CORE_OK,
          "readback texB failed");
    CHECK(px[0] == 0u && px[1] == 255u && px[2] == 255u && px[3] == 255u,
          "texB pixel mismatch (%u,%u,%u,%u)", px[0], px[1], px[2], px[3]);

    tc->mv->destroy_tex(tc->res, texA, 5ull);
    tc->mv->destroy_tex(tc->res, texB, 5ull);
    tc->mv->destroy_heap(tc->res, heap, 5ull);
    tc->yv->poll_done(tc->sync);

    printf("  [PASS] T80_3_PLACED_TEXTURES_ALIASING_GPU (texA magenta + aliased texB cyan at off=%llu exact)\n",
           (unsigned long long)allocB.offset);
    return 0;
}

/* ============================================================================
 * Shot 81: Placement Sparse Resources & Metal 4 MTLTextureViewPool
 * ============================================================================ */
static int test_shot81_placement_sparse_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_SPARSE_RESOURCES) != 0u,
          "BS_CORE_CAP_SPARSE_RESOURCES missing in caps.flags=0x%x", caps.flags);

    bs_core_sparse_tile_info_t tinfo;
    (void)bs_mem_zero(NULL, &tinfo, sizeof(tinfo));
    CHECK(tc->rv->query_sparse_tile_size(tc->res, BS_CORE_FMT_RGBA8_UNORM, 1u,
                                         BS_CORE_SPARSE_PAGE_64K, &tinfo) == BS_CORE_OK,
          "query_sparse_tile_size failed");
    CHECK(tinfo.tile_w > 0u && tinfo.tile_h > 0u && tinfo.page_bytes == 65536u,
          "unexpected sparse tile info (%ux%ux%u page=%u)",
          tinfo.tile_w, tinfo.tile_h, tinfo.tile_d, tinfo.page_bytes);

    bs_core_heap_desc_t hd;
    (void)bs_mem_zero(NULL, &hd, sizeof(hd));
    hd.byte_size        = 2ull * 1024ull * 1024ull;
    hd.heap_type        = BS_CORE_HEAP_TYPE_PLACEMENT;
    hd.storage_mode     = BS_CORE_HEAP_STORAGE_PRIVATE;
    hd.sparse_page_size = BS_CORE_SPARSE_PAGE_64K;
    bs_heap_id heap = tc->mv->create_heap(tc->res, &hd);
    CHECK(BS_HEAP_ID_IS_VALID(heap), "create sparse-compatible placement heap failed");

    bs_core_sparse_texture_desc_t std;
    (void)bs_mem_zero(NULL, &std, sizeof(std));
    std.tex.width        = 1024u;
    std.tex.height       = 1024u;
    std.tex.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    std.tex.mip_levels   = 1u;
    std.tex.sample_count = 1u;
    std.tex.usage_flags  = 1u | 2u | 4u; /* ShaderRead | RenderTarget | ShaderWrite */
    std.sparse_page_size = BS_CORE_SPARSE_PAGE_64K;
    bs_tex_id sp_tex = tc->rv->create_sparse_tex(tc->res, &std);
    CHECK(BS_TEX_ID_IS_VALID(sp_tex), "create_sparse_tex failed");

    bs_core_sparse_tex_op_t top;
    (void)bs_mem_zero(NULL, &top, sizeof(top));
    top.mode             = BS_CORE_SPARSE_MAP;
    top.ox               = 1u; top.oy = 1u; top.oz = 0u;
    top.sx               = 1u; top.sy = 1u; top.sz = 1u;
    top.mip_level        = 0u;
    top.slice            = 0u;
    top.heap_tile_offset = 0u;
    CHECK(tc->rv->update_sparse_tex_mappings(tc->res, sp_tex, heap, &top, 1u) == BS_CORE_OK,
          "update_sparse_tex_mappings MAP failed");

    bs_core_sparse_buffer_desc_t sbd;
    (void)bs_mem_zero(NULL, &sbd, sizeof(sbd));
    sbd.byte_size        = 1024ull * 1024ull;
    sbd.sparse_page_size = BS_CORE_SPARSE_PAGE_64K;
    bs_buf_id sp_buf = tc->rv->create_sparse_buf(tc->res, &sbd);
    CHECK(BS_BUF_ID_IS_VALID(sp_buf), "create_sparse_buf failed");

    bs_core_sparse_buf_op_t bop;
    (void)bs_mem_zero(NULL, &bop, sizeof(bop));
    bop.mode             = BS_CORE_SPARSE_MAP;
    bop.tile_offset      = 2u;
    bop.tile_count       = 1u;
    bop.heap_tile_offset = 4u;
    CHECK(tc->rv->update_sparse_buf_mappings(tc->res, sp_buf, heap, &bop, 1u) == BS_CORE_OK,
          "update_sparse_buf_mappings MAP failed");

    core_test_buf_t out_buf;
    CHECK(core_test_buf_create(tc, 4096u, NULL, 0u, &out_buf) == 1, "create sparse out buf failed");

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "install sparse lib failed");
    bs_core_compute_pso_desc_t cw = {}, cr = {};
    snprintf(cw.cs_entry, sizeof(cw.cs_entry), "sparse_write");
    bs_cpso_id cp_w = tc->sv->submit_cpso(tc->sh, &cw, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cp_w), "install sparse_write failed");
    snprintf(cr.cs_entry, sizeof(cr.cs_entry), "sparse_read");
    bs_cpso_id cp_r = tc->sv->submit_cpso(tc->sh, &cr, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cp_r), "install sparse_read failed");
    tc->sv->flush_compiles(tc->sh);

    uint32_t params[2] = { tinfo.tile_w + 3u, tinfo.tile_h + 5u };
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_stage_barrier_t rs_bar = { BS_CORE_STAGE_RESOURCE_STATE_BIT, BS_CORE_STAGE_DISPATCH_BIT };
    tc->cv->enc_stage_barrier(enc, &rs_bar);

    core_test_enc_bind_tex(tc, enc, 0u, sp_tex);
    core_test_enc_bind_buf(tc, enc, 0u, sp_buf, 0u);
    tc->cv->enc_set_inline_bytes(enc, 1u, params, sizeof(params));
    core_test_enc_dispatch(tc, enc, cp_w, 4u, 1u, 1u, 64u, 1u, 1u);

    bs_core_stage_barrier_t dd_bar = { BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_STAGE_DISPATCH_BIT };
    tc->cv->enc_stage_barrier(enc, &dd_bar);

    core_test_enc_bind_buf(tc, enc, 2u, out_buf.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, cp_r, 4u, 1u, 1u, 64u, 1u, 1u);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 10ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    const uint32_t *out = (const uint32_t *)out_buf.cpu;
    CHECK(out != NULL, "sparse out contents null");
    CHECK(out[0] == 42u && out[1] == 137u && out[2] == 211u && out[3] == 255u,
          "sparse mapped pixel mismatch (%u,%u,%u,%u)", out[0], out[1], out[2], out[3]);
    CHECK(out[4] == 0u && out[5] == 0u && out[6] == 0u && out[7] == 0u,
          "sparse unmapped pixel expected 0, got (%u,%u,%u,%u)", out[4], out[5], out[6], out[7]);
    for (uint32_t i = 0u; i < 256u; i++) {
        CHECK(out[8u + i] == 0x5EA1ED00u + i,
              "sparse buffer mismatch at [%u]: got 0x%08x", i, out[8u + i]);
    }

    bs_heap_id no_heap = { 0ull };
    top.mode = BS_CORE_SPARSE_UNMAP;
    bop.mode = BS_CORE_SPARSE_UNMAP;
    CHECK(tc->rv->update_sparse_tex_mappings(tc->res, sp_tex, no_heap, &top, 1u) == BS_CORE_OK, "unmap tex failed");
    CHECK(tc->rv->update_sparse_buf_mappings(tc->res, sp_buf, no_heap, &bop, 1u) == BS_CORE_OK, "unmap buf failed");
    tc->mv->destroy_tex(tc->res, sp_tex, 10ull);
    tc->mv->destroy_buf(tc->res, sp_buf, 10ull);
    core_test_buf_destroy(tc, &out_buf, 10ull);
    tc->mv->destroy_heap(tc->res, heap, 10ull);
    tc->yv->poll_done(tc->sync);

    printf("  [PASS] T81_1_PLACEMENT_SPARSE_GPU (tile %ux%u mapped=(42,137,211,255) unmapped=0 + 256 sparse buf words exact)\n",
           tinfo.tile_w, tinfo.tile_h);
    return 0;
}

static int test_shot81_view_pool_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_VIEW_POOL) != 0u,
          "BS_CORE_CAP_VIEW_POOL missing in caps.flags=0x%x", caps.flags);

    bs_core_texture_desc_t td0 = {};
    td0.width = 16u; td0.height = 16u;
    td0.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td0.mip_levels = 1u; td0.sample_count = 1u;
    td0.usage_flags  = 1u | 16u; /* ShaderRead | PixelFormatView */
    bs_tex_id t0 = tc->mv->create_tex(tc->res, &td0);
    bs_tex_id t1 = tc->mv->create_tex(tc->res, &td0);
    CHECK(BS_TEX_ID_IS_VALID(t0) && BS_TEX_ID_IS_VALID(t1), "create T0/T1 failed");

    uint8_t red_px[16 * 16 * 4];
    uint8_t grn_px[16 * 16 * 4];
    for (uint32_t i = 0u; i < 16u * 16u; i++) {
        red_px[i * 4 + 0] = 250u; red_px[i * 4 + 1] = 16u;  red_px[i * 4 + 2] = 32u; red_px[i * 4 + 3] = 255u;
        grn_px[i * 4 + 0] = 16u;  grn_px[i * 4 + 1] = 240u; grn_px[i * 4 + 2] = 64u; grn_px[i * 4 + 3] = 255u;
    }
    bs_core_upload_tex_desc_t u0 = { 0u, 0u, 16u, 16u, 16u * 4u, 0u };
    CHECK(tc->cv->upload_texture(tc->cmd, NULL, t0, &u0, red_px, sizeof(red_px)) == BS_CORE_OK, "upload T0 failed");
    CHECK(tc->cv->upload_texture(tc->cmd, NULL, t1, &u0, grn_px, sizeof(grn_px)) == BS_CORE_OK, "upload T1 failed");

    uint8_t blu_buf[16 * 256];
    (void)bs_mem_zero(NULL, blu_buf, sizeof(blu_buf));
    for (uint32_t y = 0u; y < 16u; y++) {
        for (uint32_t x = 0u; x < 16u; x++) {
            uint8_t *p = blu_buf + y * 256u + x * 4u;
            p[0] = 32u; p[1] = 48u; p[2] = 245u; p[3] = 255u;
        }
    }
    bs_buf_id b0 = tc->mv->create_buf(tc->res, sizeof(blu_buf), blu_buf, sizeof(blu_buf));
    CHECK(BS_BUF_ID_IS_VALID(b0), "create B0 failed");

    bs_view_pool_id poolA = tc->rv->create_view_pool(tc->res, 8u);
    bs_view_pool_id poolB = tc->rv->create_view_pool(tc->res, 8u);
    CHECK(BS_VIEW_POOL_ID_IS_VALID(poolA) && BS_VIEW_POOL_ID_IS_VALID(poolB), "create poolA/poolB failed");

    uint64_t rid0 = 0ull, rid1 = 0ull, rid2 = 0ull;
    bs_core_view_pool_tex_desc_t vt0 = {};
    vt0.index = 0u;
    CHECK(tc->rv->view_pool_set_tex(tc->res, poolA, t0, &vt0, &rid0) == BS_CORE_OK && rid0 != 0ull,
          "poolA[0] set_tex failed");

    bs_core_view_pool_tex_desc_t vt1 = {};
    vt1.index        = 1u;
    vt1.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    vt1.tex_type     = 2u; /* MTLTextureType2D */
    vt1.base_mip     = 0u; vt1.mip_count = 1u;
    vt1.base_layer   = 0u; vt1.layer_count = 1u;
    CHECK(tc->rv->view_pool_set_tex(tc->res, poolA, t1, &vt1, &rid1) == BS_CORE_OK && rid1 != 0ull,
          "poolA[1] set_tex custom failed");

    bs_core_view_pool_buf_tex_desc_t vbt = {};
    vbt.index        = 2u;
    vbt.byte_offset  = 0u; vbt.bytes_per_row = 256u;
    vbt.width        = 16u; vbt.height = 16u;
    vbt.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    vbt.usage_flags  = 1u;
    CHECK(tc->rv->view_pool_set_buf_tex(tc->res, poolA, b0, &vbt, &rid2) == BS_CORE_OK && rid2 != 0ull,
          "poolA[2] set_buf_tex failed");

    CHECK(tc->rv->view_pool_copy(tc->res, poolB, 2u, poolA, 0u, 3u) == BS_CORE_OK, "view_pool_copy failed");
    uint64_t baseB = 0ull;
    CHECK(tc->rv->view_pool_base_id(tc->res, poolB, &baseB) == BS_CORE_OK && baseB != 0ull, "view_pool_base_id failed");

    bs_buf_id arg_buf = tc->mv->create_buf(tc->res, 256u, NULL, 0u);
    core_test_buf_t out_buf;
    CHECK(BS_BUF_ID_IS_VALID(arg_buf), "create argbuf failed");
    CHECK(core_test_buf_create(tc, 256u, NULL, 0u, &out_buf) == 1, "create outbuf failed");

    bs_core_cmd_argbuf_entry_t ents[3] = {
        { BS_CORE_ARGBUF_RAW_U64,  0u, 0ull, baseB + 2ull, 0u, 0u },
        { BS_CORE_ARGBUF_RAW_U64,  8u, 0ull, baseB + 3ull, 0u, 0u },
        { BS_CORE_ARGBUF_RAW_U64, 16u, 0ull, baseB + 4ull, 0u, 0u },
    };
    CHECK(tc->cv->write_argbuf(tc->cmd, arg_buf, 0u, 0u, ents, 3u) == BS_CORE_OK, "write_argbuf view_pool failed");

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "install vp lib failed");
    bs_core_compute_pso_desc_t cp = {};
    snprintf(cp.cs_entry, sizeof(cp.cs_entry), "read_pool_views");
    bs_cpso_id cpso = tc->sv->submit_cpso(tc->sh, &cp, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cpso), "install vp PSO failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    core_test_enc_bind_buf(tc, enc, 0u, arg_buf, 0u);
    core_test_enc_bind_buf(tc, enc, 1u, out_buf.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 11ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    const uint32_t *out = (const uint32_t *)out_buf.cpu;
    CHECK(out != NULL, "vp out null");
    CHECK(out[0] == 250u && out[1] == 16u && out[2] == 32u && out[3] == 255u,
          "view_pool[2] (T0) mismatch (%u,%u,%u,%u)", out[0], out[1], out[2], out[3]);
    CHECK(out[4] == 16u && out[5] == 240u && out[6] == 64u && out[7] == 255u,
          "view_pool[3] (T1) mismatch (%u,%u,%u,%u)", out[4], out[5], out[6], out[7]);
    CHECK(out[8] == 32u && out[9] == 48u && out[10] == 245u && out[11] == 255u,
          "view_pool[4] (B0 buf-tex) mismatch (%u,%u,%u,%u)", out[8], out[9], out[10], out[11]);

    tc->rv->destroy_view_pool(tc->res, poolA, 11ull);
    tc->rv->destroy_view_pool(tc->res, poolB, 11ull);
    tc->yv->poll_done(tc->sync);

    printf("  [PASS] T81_2_VIEW_POOL_GPU (poolA->poolB copy + baseID+idx readback: T0 red, T1 green, B0 buf-tex blue exact)\n");
    return 0;
}

/* ============================================================================
 * Shot 82: Hardware Specialization Constants & Metal 4 Shader Logging
 * ============================================================================ */
struct shot82_log_capture {
    uint32_t      hits;
    bs_waitword_t ww;
    char          last_msg[256];
};

static int shot82_log_ready(void *ctx) {
    const shot82_log_capture *cap = (const shot82_log_capture *)ctx;
    return __atomic_load_n(&cap->hits, __ATOMIC_ACQUIRE) >= 1u;
}

static void shot82_log_cb(void *ctx, uint32_t level, const char *sub, const char *cat, const char *msg) {
    (void)level; (void)sub; (void)cat;
    shot82_log_capture *cap = (shot82_log_capture *)ctx;
    if (msg && strstr(msg, "bs_shot82_val=42") != NULL) {
        snprintf(cap->last_msg, sizeof(cap->last_msg), "%s", msg);
        __atomic_fetch_add(&cap->hits, 1u, __ATOMIC_RELEASE);
        bs_waitword_wake_all(&cap->ww);
    }
}

static int test_shot82_spec_const_and_log_gpu(core_test_ctx_t *tc) {
    bs_tex_id no_tex = { 0ull };
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_SPEC_CONST) != 0u,
          "BS_CORE_CAP_SPEC_CONST missing in caps.flags=0x%x", caps.flags);
    CHECK((caps.flags & BS_CORE_CAP_SHADER_LOG) != 0u,
          "BS_CORE_CAP_SHADER_LOG missing in caps.flags=0x%x", caps.flags);

    shot82_log_capture log_cap = {};
    CHECK(tc->sv->set_shader_log_cb(tc->sh, shot82_log_cb, &log_cap, BS_CORE_LOG_DEBUG) == BS_CORE_OK,
          "set_shader_log_cb failed");

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_m4_core_ext_log_air_bytes(), test_m4_core_ext_log_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "install spec lib failed");

    bs_core_spec_const_t cA[2] = {};
    uint32_t mulA = 3u; uint8_t invA = 0u;
    cA[0].index = 0u; cA[0].type = BS_CORE_SPEC_UINT32; (void)bs_mem_copy(NULL, cA[0].value, sizeof(mulA), &mulA, sizeof(mulA));
    cA[1].index = 1u; cA[1].type = BS_CORE_SPEC_BOOL;   (void)bs_mem_copy(NULL, cA[1].value, sizeof(invA), &invA, sizeof(invA));

    bs_core_spec_const_t cB[2] = {};
    uint32_t mulB = 7u; uint8_t invB = 1u;
    cB[0].index = 0u; cB[0].type = BS_CORE_SPEC_UINT32; (void)bs_mem_copy(NULL, cB[0].value, sizeof(mulB), &mulB, sizeof(mulB));
    cB[1].index = 1u; cB[1].type = BS_CORE_SPEC_BOOL;   (void)bs_mem_copy(NULL, cB[1].value, sizeof(invB), &invB, sizeof(invB));

    bs_core_compute_pso_desc_t cpA_d = {};
    snprintf(cpA_d.cs_entry, sizeof(cpA_d.cs_entry), "spec_cs");
    bs_cpso_id cpA = tc->sv->submit_cpso(tc->sh, &cpA_d, lib, cA, 2u);
    bs_cpso_id cpB = tc->sv->submit_cpso(tc->sh, &cpA_d, lib, cB, 2u);
    CHECK(BS_CPSO_ID_IS_VALID(cpA) && BS_CPSO_ID_IS_VALID(cpB), "install cpA/cpB failed");

    bs_core_pso_desc_t rpA_d = {};
    rpA_d.color_format = BS_CORE_FMT_RGBA8_UNORM; rpA_d.sample_count = 1u;
    snprintf(rpA_d.vs_entry, sizeof(rpA_d.vs_entry), "spec_vs");
    snprintf(rpA_d.fs_entry, sizeof(rpA_d.fs_entry), "spec_fs");
    bs_pso_id rpA = tc->sv->submit_pso(tc->sh, &rpA_d, lib, lib, NULL, 0u, &cA[1], 1u);
    bs_pso_id rpB = tc->sv->submit_pso(tc->sh, &rpA_d, lib, lib, NULL, 0u, &cB[1], 1u);
    CHECK(BS_PSO_ID_IS_VALID(rpA) && BS_PSO_ID_IS_VALID(rpB), "install rpA/rpB failed");
    tc->sv->flush_compiles(tc->sh);

    core_test_buf_t bA, bB;
    CHECK(core_test_buf_create(tc, 256u, NULL, 0u, &bA) == 1 &&
          core_test_buf_create(tc, 256u, NULL, 0u, &bB) == 1, "create bA/bB failed");

    bs_core_texture_desc_t rtd = {};
    rtd.width = 16u; rtd.height = 16u;
    rtd.pixel_format = BS_CORE_FMT_RGBA8_UNORM; rtd.mip_levels = 1u; rtd.sample_count = 1u;
    rtd.usage_flags  = 1u | 2u;
    bs_tex_id rtA = tc->mv->create_tex(tc->res, &rtd);
    bs_tex_id rtB = tc->mv->create_tex(tc->res, &rtd);
    CHECK(BS_TEX_ID_IS_VALID(rtA) && BS_TEX_ID_IS_VALID(rtB), "create rtA/rtB failed");

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    core_test_enc_bind_buf(tc, enc, 0u, bA.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, cpA, 1u, 1u, 1u, 16u, 1u, 1u);

    core_test_enc_bind_buf(tc, enc, 0u, bB.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, cpB, 1u, 1u, 1u, 16u, 1u, 1u);

    bs_core_pass_desc_t pd = {};
    pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
    bs_core_viewport_scissor_t vs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    bs_core_draw_t drw = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };

    core_test_enc_begin_pass_tex(tc, enc, &pd, rtA, no_tex);
    tc->cv->enc_set_viewport_scissor(enc, &vs);
    core_test_enc_set_pso(tc, enc, rpA);
    tc->cv->enc_draw(enc, &drw);
    tc->cv->enc_end_pass(enc);

    core_test_enc_begin_pass_tex(tc, enc, &pd, rtB, no_tex);
    tc->cv->enc_set_viewport_scissor(enc, &vs);
    core_test_enc_set_pso(tc, enc, rpB);
    tc->cv->enc_draw(enc, &drw);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);

    core_test_end_primary(tc, 20ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    const uint32_t *pA = (const uint32_t *)bA.cpu;
    const uint32_t *pB = (const uint32_t *)bB.cpu;
    CHECK(pA && pB, "spec compute output null");
    for (uint32_t i = 0u; i < 16u; i++) {
        CHECK(pA[i] == (i + 1u) * 3u, "cpA[%u] got %u expected %u", i, pA[i], (i + 1u) * 3u);
        CHECK(pB[i] == 1000u - (i + 1u) * 7u, "cpB[%u] got %u expected %u", i, pB[i], 1000u - (i + 1u) * 7u);
    }

    uint8_t pxA[16 * 16 * 4], pxB[16 * 16 * 4];
    CHECK(tc->cv->readback_texture(tc->cmd, rtA, 0u, 0u, 0u, 16u, 16u, 64u, pxA, sizeof(pxA)) == BS_CORE_OK, "rb rtA failed");
    CHECK(tc->cv->readback_texture(tc->cmd, rtB, 0u, 0u, 0u, 16u, 16u, 64u, pxB, sizeof(pxB)) == BS_CORE_OK, "rb rtB failed");
    CHECK(pxA[0] == 0u && pxA[1] == 255u && pxA[2] == 0u && pxA[3] == 255u,
          "rpA expected green, got (%u,%u,%u,%u)", pxA[0], pxA[1], pxA[2], pxA[3]);
    CHECK(pxB[0] == 255u && pxB[1] == 0u && pxB[2] == 255u && pxB[3] == 255u,
          "rpB expected magenta, got (%u,%u,%u,%u)", pxB[0], pxB[1], pxB[2], pxB[3]);

    (void)bs_waitword_wait(&log_cap.ww, shot82_log_ready, &log_cap, 500u);
    CHECK(tc->sv->set_shader_log_cb(tc->sh, NULL, NULL, BS_CORE_LOG_INFO) == BS_CORE_OK, "clear log cb failed");
    uint32_t log_hits = __atomic_load_n(&log_cap.hits, __ATOMIC_ACQUIRE);
    CHECK(log_hits >= 1u,
          "expected GPU shader log callback hit for bs_shot82_val=42, got %u", log_hits);

    printf("  [PASS] T82_1_SPEC_CONST_AND_LOG_GPU (2 compute + 2 render specialized PSOs exact, GPU log='%s')\n",
           log_cap.last_msg);
    return 0;
}

/* ============================================================================
 * Shot 83: MTL4BinaryFunction, Dynamic Linking & MTL4StitchedFunctionDescriptor
 * ============================================================================ */
static int test_shot83_binary_linking_and_stitching_gpu(core_test_ctx_t *tc) {
    bs_tex_id no_tex = { 0ull };
    bs_cpso_id no_cpso = { 0ull };
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_BINARY_LINKING) != 0u,
          "BS_CORE_CAP_BINARY_LINKING missing in caps.flags=0x%x", caps.flags);

    bs_lib_id libA = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                        test_core_m4ext_bin_air_bytes(), test_core_m4ext_bin_air_len());
    bs_lib_id libB = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                        test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(libA) && BS_LIB_ID_IS_VALID(libB), "libA/libB failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_binary_func_desc_t bf1_d = {}, bf2_d = {};
    snprintf(bf1_d.entry, sizeof(bf1_d.entry), "make_gold");
    snprintf(bf1_d.bin_name, sizeof(bf1_d.bin_name), "bf_make_gold");
    bs_bin_func_id bf1 = tc->sv->compile_bin_func(tc->sh, libA, &bf1_d, NULL, 0u);
    CHECK(BS_BIN_FUNC_ID_IS_VALID(bf1), "compile bf1 failed");

    snprintf(bf2_d.entry, sizeof(bf2_d.entry), "make_teal");
    snprintf(bf2_d.bin_name, sizeof(bf2_d.bin_name), "bf_make_teal");
    bs_bin_func_id bf2 = tc->sv->compile_bin_func(tc->sh, libA, &bf2_d, NULL, 0u);
    CHECK(BS_BIN_FUNC_ID_IS_VALID(bf2), "compile bf2 failed");

    bs_bin_func_id fs_bins[2] = { bf1, bf2 };
    bs_core_linked_pso_desc_t lpd = {};
    lpd.pso.color_format = BS_CORE_FMT_RGBA8_UNORM; lpd.pso.sample_count = 1u;
    snprintf(lpd.pso.vs_entry, sizeof(lpd.pso.vs_entry), "link_vs");
    snprintf(lpd.pso.fs_entry, sizeof(lpd.pso.fs_entry), "link_fs");
    lpd.fs_bin_count           = 2u;
    lpd.max_call_stack_depth   = 2u;
    lpd.support_binary_linking = 2u; /* fragment */
    bs_pso_id pso_link = tc->sv->create_linked_pso(tc->sh, &lpd, libB, libB,
                                                   NULL, 0u, NULL, 0u, NULL, 0u, fs_bins, 2u);
    CHECK(BS_PSO_ID_IS_VALID(pso_link), "create_linked_pso failed");

    bs_bin_func_id vft_bins[20];
    for (uint32_t i = 0u; i < 20u; i++) vft_bins[i] = (i & 1u) ? bf2 : bf1;
    bs_core_vis_func_table_desc_t vfd = {};
    vfd.is_compute = 0u; vfd.stage_mask = BS_CORE_STAGE_FRAGMENT_BIT;
    vfd.func_count = 20u;
    bs_vft_id vft1 = tc->sv->create_vft(tc->sh, &vfd, pso_link, no_cpso, vft_bins, 20u);
    CHECK(BS_VFT_ID_IS_VALID(vft1), "create_vft(20 bins) failed");
    bs_lib_id libC = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                        test_core_m4ext_stitch_air_bytes(), test_core_m4ext_stitch_air_len());
    CHECK(BS_LIB_ID_IS_VALID(libC), "libC failed");
    tc->sv->flush_compiles(tc->sh);
    bs_core_pso_desc_t sp_base = {};
    sp_base.color_format = BS_CORE_FMT_RGBA8_UNORM; sp_base.sample_count = 1u;
    snprintf(sp_base.vs_entry, sizeof(sp_base.vs_entry), "st_vs");
    snprintf(sp_base.fs_entry, sizeof(sp_base.fs_entry), "st_fs");

    bs_core_stitched_func_desc_t st_desc = {};
    snprintf(st_desc.stitched_name, sizeof(st_desc.stitched_name), "stitched_shade");
    st_desc.fn_count = 2u;
    snprintf(st_desc.fn_names[0], sizeof(st_desc.fn_names[0]), "step_add");
    snprintf(st_desc.fn_names[1], sizeof(st_desc.fn_names[1]), "step_scale");
    st_desc.node_count = 2u;
    snprintf(st_desc.nodes[0].func_name, sizeof(st_desc.nodes[0].func_name), "step_add");
    st_desc.nodes[0].arg_count = 2u;
    st_desc.nodes[0].arg_sources[0] = -1;
    st_desc.nodes[0].arg_sources[1] = -2;
    snprintf(st_desc.nodes[1].func_name, sizeof(st_desc.nodes[1].func_name), "step_scale");
    st_desc.nodes[1].arg_count = 1u;
    st_desc.nodes[1].arg_sources[0] = 0;
    bs_pso_id pso_stitch = tc->sv->create_stitched_pso(tc->sh, &sp_base, &st_desc, libC, libC, libC);
    CHECK(BS_PSO_ID_IS_VALID(pso_stitch), "create_stitched_pso failed");

    bs_core_vis_func_table_desc_t vfd2 = {};
    vfd2.is_compute = 0u; vfd2.stage_mask = BS_CORE_STAGE_FRAGMENT_BIT;
    vfd2.func_count = 1u;
    snprintf(vfd2.func_names[0], sizeof(vfd2.func_names[0]), "stitched_shade");
    bs_vft_id vft2 = tc->sv->create_vft(tc->sh, &vfd2, pso_stitch, no_cpso, NULL, 0u);
    CHECK(BS_VFT_ID_IS_VALID(vft2), "create stitched VFT failed");

    bs_core_texture_desc_t rtd = {};
    rtd.width = 16u; rtd.height = 16u;
    rtd.pixel_format = BS_CORE_FMT_RGBA8_UNORM; rtd.mip_levels = 1u; rtd.sample_count = 1u;
    rtd.usage_flags = 1u | 2u;
    bs_tex_id rts[3];
    for (uint32_t i = 0u; i < 3u; i++) {
        rts[i] = tc->mv->create_tex(tc->res, &rtd);
        CHECK(BS_TEX_ID_IS_VALID(rts[i]), "create rt %u failed", i);
    }

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    bs_core_viewport_scissor_t vs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    bs_core_draw_t drw = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    tc->cv->enc_begin(enc);

    for (uint32_t idx = 0u; idx < 2u; idx++) {
        bs_core_pass_desc_t pd = {};
        pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
        core_test_enc_begin_pass_tex(tc, enc, &pd, rts[idx], no_tex);
        tc->cv->enc_set_viewport_scissor(enc, &vs);
        core_test_enc_set_pso(tc, enc, pso_link);
        core_test_enc_bind_vft(tc, enc, 0u, vft1);
        tc->cv->enc_set_inline_bytes(enc, 1u, &idx, sizeof(idx));
        tc->cv->enc_draw(enc, &drw);
        tc->cv->enc_end_pass(enc);
    }

    {
        bs_core_pass_desc_t pd = {};
        pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
        core_test_enc_begin_pass_tex(tc, enc, &pd, rts[2], no_tex);
        tc->cv->enc_set_viewport_scissor(enc, &vs);
        core_test_enc_set_pso(tc, enc, pso_stitch);
        core_test_enc_bind_vft(tc, enc, 0u, vft2);
        tc->cv->enc_draw(enc, &drw);
        tc->cv->enc_end_pass(enc);
    }

    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 30ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    uint8_t px0[16 * 16 * 4], px1[16 * 16 * 4], px2[16 * 16 * 4];
    CHECK(tc->cv->readback_texture(tc->cmd, rts[0], 0u, 0u, 0u, 16u, 16u, 64u, px0, sizeof(px0)) == BS_CORE_OK, "rb 0 failed");
    CHECK(tc->cv->readback_texture(tc->cmd, rts[1], 0u, 0u, 0u, 16u, 16u, 64u, px1, sizeof(px1)) == BS_CORE_OK, "rb 1 failed");
    CHECK(tc->cv->readback_texture(tc->cmd, rts[2], 0u, 0u, 0u, 16u, 16u, 64u, px2, sizeof(px2)) == BS_CORE_OK, "rb 2 failed");
    CHECK(px0[0] == 255u && abs((int)px0[1] - 204) <= 1 && abs((int)px0[2] - 51) <= 1,
          "binary fn 0 (gold) mismatch (%u,%u,%u,%u)", px0[0], px0[1], px0[2], px0[3]);
    CHECK(abs((int)px1[0] - 26) <= 1 && abs((int)px1[1] - 230) <= 1 && abs((int)px1[2] - 204) <= 1,
          "binary fn 1 (teal) mismatch (%u,%u,%u,%u)", px1[0], px1[1], px1[2], px1[3]);
    CHECK(abs((int)px2[0] - 204) <= 1 && abs((int)px2[1] - 128) <= 1 && abs((int)px2[2] - 102) <= 1,
          "stitched DAG mismatch (%u,%u,%u,%u)", px2[0], px2[1], px2[2], px2[3]);

    tc->sv->destroy_bin_func(tc->sh, bf1, 30ull);
    tc->sv->destroy_bin_func(tc->sh, bf2, 30ull);
    tc->sv->destroy_vft(tc->sh, vft1, 30ull);
    tc->sv->destroy_vft(tc->sh, vft2, 30ull);
    tc->yv->poll_done(tc->sync);

    printf("  [PASS] T83_1_BINARY_LINKING_AND_STITCHING_GPU (2 binary fns gold/teal + 2-node stitched DAG exact)\n");
    return 0;
}

/* ============================================================================
 * Shot 84: Hardware Occlusion Queries & Intra-Pass / Producer Render Barriers
 * ============================================================================ */
static int test_shot84_occlusion_and_barriers_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_OCCLUSION_QUERY) != 0u,
          "BS_CORE_CAP_OCCLUSION_QUERY missing in caps.flags=0x%x", caps.flags);

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "occ lib failed");

    bs_core_pso_desc_t pd = {};
    pd.color_format = BS_CORE_FMT_RGBA8_UNORM;
    pd.depth_format = BS_CORE_FMT_D32_FLOAT;
    pd.sample_count = 1u;
    snprintf(pd.vs_entry, sizeof(pd.vs_entry), "occ_vs");
    snprintf(pd.fs_entry, sizeof(pd.fs_entry), "occ_fs");
    bs_pso_id pso = tc->sv->submit_pso(tc->sh, &pd, lib, lib, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(pso), "occ pso failed");
    tc->sv->flush_compiles(tc->sh);

    bs_ds_id ds = core_test_create_ds(tc, 1u /* MTLCompareFunctionLess */, 1u);
    CHECK(BS_DS_ID_IS_VALID(ds), "create ds failed");

    bs_core_texture_desc_t col = {};
    col.width = 16u; col.height = 16u;
    col.pixel_format = BS_CORE_FMT_RGBA8_UNORM; col.mip_levels = 1u; col.sample_count = 1u;
    col.usage_flags  = 1u | 2u;
    bs_tex_id col_tex = tc->mv->create_tex(tc->res, &col);
    CHECK(BS_TEX_ID_IS_VALID(col_tex), "create occ color failed");

    bs_core_texture_desc_t dep = col;
    dep.pixel_format = BS_CORE_FMT_D32_FLOAT; dep.usage_flags = 2u;
    bs_tex_id dep_tex = tc->mv->create_tex(tc->res, &dep);
    CHECK(BS_TEX_ID_IS_VALID(dep_tex), "create occ depth failed");

    uint64_t init_vis[8] = { 999, 999, 999, 999, 0, 0, 0, 0 };
    core_test_buf_t vis_buf;
    CHECK(core_test_buf_create(tc, sizeof(init_vis), init_vis, sizeof(init_vis), &vis_buf) == 1, "create vis buf failed");

    bs_core_cmd_stats_t cs0, cs1;
    tc->cv->get_stats(tc->cmd, &cs0);

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);

    bs_core_pass_desc_t pass = {};
    pass.load_action        = BS_CORE_LOAD_CLEAR;
    pass.store_action       = BS_CORE_STORE_STORE;
    pass.depth_load_action  = BS_CORE_LOAD_CLEAR;
    pass.depth_store_action = BS_CORE_STORE_DONT_CARE;
    pass.clear_depth        = 1.0f;

    bs_core_pass_ext_t ext = {};
    ext.visibility_type = BS_CORE_VIS_TYPE_RESET;
    bs_core_cmd_pass_ids_t pids = {};
    pids.color_id        = col_tex;
    pids.color_requested = 1u;
    pids.depth_id        = dep_tex;
    pids.depth_requested = 1u;
    pids.vis_buf_id      = vis_buf.buf_id;
    tc->cv->enc_begin_pass(enc, &pass, &ext, &pids);

    bs_core_viewport_scissor_t vs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    tc->cv->enc_set_viewport_scissor(enc, &vs);
    core_test_enc_set_pso(tc, enc, pso);
    core_test_enc_set_ds(tc, enc, ds, 0u);
    bs_core_draw_t drw = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };

    float p1[4] = { 0.5f, 1.0f, 0.0f, 0.0f };
    tc->cv->enc_set_inline_bytes(enc, 0u, p1, sizeof(p1));
    tc->cv->enc_draw(enc, &drw);

    tc->cv->enc_intrapass_barrier(enc, BS_CORE_STAGE_VERTEX_BIT, BS_CORE_STAGE_FRAGMENT_BIT,
                                  BS_CORE_VIS_OPT_DEVICE);

    tc->cv->enc_set_visibility_mode(enc, BS_CORE_VIS_COUNTING, 0ull);
    float p2[4] = { 0.8f, 0.0f, 0.0f, 1.0f };
    tc->cv->enc_set_inline_bytes(enc, 0u, p2, sizeof(p2));
    tc->cv->enc_draw(enc, &drw);

    tc->cv->enc_set_visibility_mode(enc, BS_CORE_VIS_COUNTING, 8ull);
    float p3[4] = { 0.2f, 0.0f, 1.0f, 0.0f };
    tc->cv->enc_set_inline_bytes(enc, 0u, p3, sizeof(p3));
    tc->cv->enc_draw(enc, &drw);

    tc->cv->enc_set_visibility_mode(enc, BS_CORE_VIS_BOOLEAN, 16ull);
    float p4[4] = { 0.1f, 0.2f, 0.4f, 0.8f };
    tc->cv->enc_set_inline_bytes(enc, 0u, p4, sizeof(p4));
    tc->cv->enc_draw(enc, &drw);

    tc->cv->enc_set_visibility_mode(enc, BS_CORE_VIS_DISABLED, 0ull);
    tc->cv->enc_producer_barrier(enc, BS_CORE_STAGE_FRAGMENT_BIT, BS_CORE_STAGE_DISPATCH_BIT,
                                 BS_CORE_VIS_OPT_DEVICE);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 40ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    tc->cv->get_stats(tc->cmd, &cs1);
    CHECK(cs1.passes_opened == cs0.passes_opened + 1ull,
          "expected 1 TBDR pass opened, delta=%llu",
          (unsigned long long)(cs1.passes_opened - cs0.passes_opened));

    const uint64_t *vres = (const uint64_t *)vis_buf.cpu;
    CHECK(vres != NULL, "vis buf null");
    CHECK(vres[0] == 0ull,   "occluded query expected 0, got %llu", (unsigned long long)vres[0]);
    CHECK(vres[1] == 256ull, "visible counting query expected 256, got %llu", (unsigned long long)vres[1]);
    CHECK(vres[2] != 0ull,   "visible boolean query expected non-zero, got 0");

    printf("  [PASS] T84_1_OCCLUSION_AND_BARRIERS_GPU (1 TBDR pass: occluded=0, counting=256, boolean=%llu)\n",
           (unsigned long long)vres[2]);
    return 0;
}

/* ============================================================================
 * Shot 85: Apple Silicon TBDR Tile Shaders (MTL4TileRenderPipelineDescriptor)
 * ============================================================================ */
static int test_shot85_tbdr_tile_shader_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_TILE_SHADERS) != 0u,
          "BS_CORE_CAP_TILE_SHADERS missing in caps.flags=0x%x", caps.flags);

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "tile lib failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_tile_pso_desc_t tpd = {};
    snprintf(tpd.tile_entry, sizeof(tpd.tile_entry), "tile_transform");
    tpd.sample_count             = 1u;
    tpd.color_count              = 1u;
    tpd.threadgroup_matches_tile = 1u;
    tpd.color_formats[0]         = BS_CORE_FMT_RGBA8_UNORM;
    bs_tile_pso_id tile_pso = tc->sv->create_tile_pso(tc->sh, &tpd, lib);
    CHECK(BS_TILE_PSO_ID_IS_VALID(tile_pso), "create_tile_pso failed");

    bs_core_texture_desc_t rtd = {};
    rtd.width = 32u; rtd.height = 32u;
    rtd.pixel_format = BS_CORE_FMT_RGBA8_UNORM; rtd.mip_levels = 1u; rtd.sample_count = 1u;
    rtd.usage_flags  = 1u | 2u;
    bs_tex_id rt = tc->mv->create_tex(tc->res, &rtd);
    CHECK(BS_TEX_ID_IS_VALID(rt), "create tile rt failed");

    bs_core_cmd_stats_t cs0, cs1;
    tc->cv->get_stats(tc->cmd, &cs0);

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t pass = {};
    pass.load_action   = BS_CORE_LOAD_CLEAR;
    pass.store_action  = BS_CORE_STORE_STORE;
    pass.clear_rgba[0] = 0.2f; pass.clear_rgba[1] = 0.4f;
    pass.clear_rgba[2] = 0.25f; pass.clear_rgba[3] = 1.0f;
    bs_core_pass_ext_t ext = {};
    ext.tile_width  = 32u;
    ext.tile_height = 32u;
    bs_core_cmd_pass_ids_t pids = {};
    pids.color_id        = rt;
    pids.color_requested = 1u;
    tc->cv->enc_begin_pass(enc, &pass, &ext, &pids);

    uint32_t tw = 0u, th = 0u;
    CHECK(tc->cv->enc_get_tile_size(enc, &tw, &th) == BS_CORE_OK && tw > 0u && th > 0u,
          "enc_get_tile_size failed (%ux%u)", tw, th);

    float bias[4] = { 0.0f, 0.0f, 0.5f, 0.0f };
    tc->cv->enc_set_tile_pso(enc, tile_pso);
    tc->cv->enc_set_tile_threadgroup_mem(enc, 64u, 0u, 0u);
    tc->cv->enc_set_inline_bytes(enc, 0u, bias, sizeof(bias));
    tc->cv->enc_dispatch_tile(enc, tw, th);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);

    core_test_end_primary(tc, 50ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    tc->cv->get_stats(tc->cmd, &cs1);
    CHECK(cs1.passes_opened == cs0.passes_opened + 1ull,
          "expected 1 TBDR pass for tile shader, delta=%llu",
          (unsigned long long)(cs1.passes_opened - cs0.passes_opened));

    uint8_t px[32 * 32 * 4];
    CHECK(tc->cv->readback_texture(tc->cmd, rt, 0u, 0u, 0u, 32u, 32u, 32u * 4u, px, sizeof(px)) == BS_CORE_OK,
          "tile readback failed");
    CHECK(abs((int)px[0] - 204) <= 1 && abs((int)px[1] - 153) <= 1 &&
          abs((int)px[2] - 191) <= 1 && px[3] == 255u,
          "tile output mismatch (%u,%u,%u,%u) expected (204,153,191,255)",
          px[0], px[1], px[2], px[3]);

    tc->sv->destroy_tile_pso(tc->sh, tile_pso, 50ull);
    tc->yv->poll_done(tc->sync);

    printf("  [PASS] T85_1_TBDR_TILE_SHADER_GPU (1 TBDR pass, tile=%ux%u, on-chip imageblock=(%u,%u,%u,%u) exact)\n",
           tw, th, px[0], px[1], px[2], px[3]);
    return 0;
}

/* ============================================================================
 * Shot 86: Multiview / Vertex Amplification, VRS & Programmable Sample Pos
 * ============================================================================ */
static int test_shot86_multiview_vrs_and_samples_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_MULTIVIEW) != 0u && (caps.flags & BS_CORE_CAP_VRS) != 0u,
          "BS_CORE_CAP_MULTIVIEW/VRS missing in caps.flags=0x%x", caps.flags);

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "mv lib failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_pso_desc_t mv_pd = {};
    mv_pd.color_format = BS_CORE_FMT_RGBA8_UNORM; mv_pd.sample_count = 1u;
    snprintf(mv_pd.vs_entry, sizeof(mv_pd.vs_entry), "mv_vs");
    snprintf(mv_pd.fs_entry, sizeof(mv_pd.fs_entry), "mv_fs");
    bs_pso_id mv_pso = tc->sv->create_multiview_pso(tc->sh, &mv_pd, lib, lib, 2u);
    CHECK(BS_PSO_ID_IS_VALID(mv_pso), "create_multiview_pso failed");

    bs_core_pso_desc_t vrs_pd = mv_pd;
    snprintf(vrs_pd.vs_entry, sizeof(vrs_pd.vs_entry), "vrs_vs");
    bs_pso_id vrs_pso = tc->sv->submit_pso(tc->sh, &vrs_pd, lib, lib, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(vrs_pso), "install vrs pso failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_texture_desc_t arr_td = {};
    arr_td.width = 16u; arr_td.height = 16u;
    arr_td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; arr_td.mip_levels = 1u; arr_td.sample_count = 1u;
    arr_td.usage_flags  = (1u << 8) | (2u << 16) | 1u | 2u; /* 2DArray, 2 layers, Read|RT */
    bs_tex_id arr_tex = tc->mv->create_tex(tc->res, &arr_td);
    CHECK(BS_TEX_ID_IS_VALID(arr_tex), "create 2DArray failed");

    float h_rates[2] = { 1.0f, 0.5f };
    float v_rates[2] = { 1.0f, 0.5f };
    bs_core_rate_map_desc_t rmd = {};
    rmd.screen_w = 128u; rmd.screen_h = 128u;
    rmd.sample_w = 2u;   rmd.sample_h = 2u;
    rmd.layer_count = 1u;
    rmd.horiz_rates = h_rates;
    rmd.vert_rates  = v_rates;
    bs_rate_map_id rm = tc->rv->create_rate_map(tc->res, &rmd);
    CHECK(BS_RATE_MAP_ID_IS_VALID(rm), "create_rate_map failed");

    uint32_t phys_w = 0u, phys_h = 0u;
    bs_core_size_align_t param_sa = {0, 0};
    CHECK(tc->rv->rate_map_physical_size(tc->res, rm, 0u, &phys_w, &phys_h, &param_sa) == BS_CORE_OK,
          "rate_map_physical_size failed");
    CHECK(phys_w > 0u && phys_w <= 128u && phys_h > 0u && phys_h <= 128u && param_sa.size > 0ull,
          "invalid rate map physical=%ux%u param_sz=%llu",
          phys_w, phys_h, (unsigned long long)param_sa.size);

    bs_buf_id pbuf = tc->mv->create_buf(tc->res, (param_sa.size + 255ull) & ~255ull, NULL, 0u);
    CHECK(BS_BUF_ID_IS_VALID(pbuf), "create rate map param buf failed");
    CHECK(tc->rv->rate_map_copy_params(tc->res, rm, pbuf, 0ull) == BS_CORE_OK, "rate_map_copy_params failed");

    bs_core_texture_desc_t vrs_td = {};
    vrs_td.width = phys_w; vrs_td.height = phys_h;
    vrs_td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; vrs_td.mip_levels = 1u; vrs_td.sample_count = 1u;
    vrs_td.usage_flags  = 1u | 2u;
    bs_tex_id vrs_rt = tc->mv->create_tex(tc->res, &vrs_td);
    CHECK(BS_TEX_ID_IS_VALID(vrs_rt), "create vrs rt failed");

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);

    bs_core_pass_desc_t pass_mv = {};
    pass_mv.load_action = BS_CORE_LOAD_CLEAR; pass_mv.store_action = BS_CORE_STORE_STORE;
    bs_core_pass_ext_t ext_mv = {};
    ext_mv.render_target_array_length = 2u;
    bs_core_cmd_pass_ids_t pids_mv = {};
    pids_mv.color_id        = arr_tex;
    pids_mv.color_requested = 1u;
    tc->cv->enc_begin_pass(enc, &pass_mv, &ext_mv, &pids_mv);
    bs_core_viewport_scissor_t vs_mv = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    tc->cv->enc_set_viewport_scissor(enc, &vs_mv);
    core_test_enc_set_pso(tc, enc, mv_pso);
    bs_core_vtx_amp_view_mapping_t maps[2] = { { 0u, 0u }, { 0u, 1u } };
    tc->cv->enc_set_vertex_amplification(enc, 2u, maps);
    bs_core_draw_t drw = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    tc->cv->enc_draw(enc, &drw);
    tc->cv->enc_end_pass(enc);

    bs_core_pass_desc_t pass_vrs = {};
    pass_vrs.load_action = BS_CORE_LOAD_CLEAR; pass_vrs.store_action = BS_CORE_STORE_STORE;
    bs_core_pass_ext_t ext_vrs = {};
    bs_core_cmd_pass_ids_t pids_vrs = {};
    pids_vrs.color_id        = vrs_rt;
    pids_vrs.color_requested = 1u;
    pids_vrs.rate_map_id     = rm;
    tc->cv->enc_begin_pass(enc, &pass_vrs, &ext_vrs, &pids_vrs);
    bs_core_viewport_scissor_t vs_vrs = { 0, 0, 128, 128, 0, 1, 0, 0, 128, 128, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    tc->cv->enc_set_viewport_scissor(enc, &vs_vrs);
    core_test_enc_set_pso(tc, enc, vrs_pso);
    tc->cv->enc_draw(enc, &drw);
    tc->cv->enc_end_pass(enc);

    bs_core_pso_desc_t msaa_pd = vrs_pd;
    msaa_pd.sample_count = 4u;
    bs_pso_id msaa_pso = tc->sv->submit_pso(tc->sh, &msaa_pd, lib, lib, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(msaa_pso), "install 4x msaa pso failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_texture_desc_t msaa_td = {};
    msaa_td.width = 16u; msaa_td.height = 16u;
    msaa_td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; msaa_td.mip_levels = 1u; msaa_td.sample_count = 4u;
    msaa_td.usage_flags = 2u;
    bs_core_texture_desc_t msaa_res_td = msaa_td;
    msaa_res_td.sample_count = 1u; msaa_res_td.usage_flags = 1u | 2u;
    bs_tex_id msaa_rt  = tc->mv->create_tex(tc->res, &msaa_td);
    bs_tex_id msaa_res = tc->mv->create_tex(tc->res, &msaa_res_td);
    CHECK(BS_TEX_ID_IS_VALID(msaa_rt) && BS_TEX_ID_IS_VALID(msaa_res), "create 4x msaa rt/resolve failed");

    bs_core_pass_desc_t pass_sp = {};
    pass_sp.load_action = BS_CORE_LOAD_CLEAR; pass_sp.store_action = BS_CORE_STORE_RESOLVE;
    bs_core_pass_ext_t ext_sp = {};
    ext_sp.sample_pos_count = 4u;
    ext_sp.sample_positions[0] = { 0.25f, 0.25f };
    ext_sp.sample_positions[1] = { 0.75f, 0.25f };
    ext_sp.sample_positions[2] = { 0.25f, 0.75f };
    ext_sp.sample_positions[3] = { 0.75f, 0.75f };
    bs_core_cmd_pass_ids_t pids_sp = {};
    pids_sp.color_id          = msaa_rt;
    pids_sp.color_requested   = 1u;
    pids_sp.resolve_id        = msaa_res;
    pids_sp.resolve_requested = 1u;
    tc->cv->enc_begin_pass(enc, &pass_sp, &ext_sp, &pids_sp);
    tc->cv->enc_set_viewport_scissor(enc, &vs_mv);
    core_test_enc_set_pso(tc, enc, msaa_pso);
    tc->cv->enc_draw(enc, &drw);
    tc->cv->enc_end_pass(enc);

    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 60ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    bs_core_tex_view_desc_t v0 = {};
    v0.pixel_format = BS_CORE_FMT_RGBA8_UNORM; v0.tex_type = 1u; /* 2D */
    v0.base_mip = 0u; v0.mip_count = 1u; v0.base_layer = 0u; v0.layer_count = 1u;
    bs_core_tex_view_desc_t v1 = v0; v1.base_layer = 1u;
    bs_tex_id v0_tex = tc->rv->create_tex_view(tc->res, arr_tex, &v0);
    bs_tex_id v1_tex = tc->rv->create_tex_view(tc->res, arr_tex, &v1);
    CHECK(BS_TEX_ID_IS_VALID(v0_tex) && BS_TEX_ID_IS_VALID(v1_tex), "slice views failed");

    uint8_t s0_px[16 * 16 * 4], s1_px[16 * 16 * 4];
    CHECK(tc->cv->readback_texture(tc->cmd, v0_tex, 0u, 0u, 0u, 16u, 16u, 64u, s0_px, sizeof(s0_px)) == BS_CORE_OK, "rb s0 failed");
    CHECK(tc->cv->readback_texture(tc->cmd, v1_tex, 0u, 0u, 0u, 16u, 16u, 64u, s1_px, sizeof(s1_px)) == BS_CORE_OK, "rb s1 failed");
    CHECK(s0_px[0] == 255u && s0_px[1] == 0u && s0_px[2] == 0u && s0_px[3] == 255u,
          "multiview slice 0 expected red, got (%u,%u,%u,%u)", s0_px[0], s0_px[1], s0_px[2], s0_px[3]);
    CHECK(s1_px[0] == 0u && s1_px[1] == 0u && s1_px[2] == 255u && s1_px[3] == 255u,
          "multiview slice 1 expected blue, got (%u,%u,%u,%u)", s1_px[0], s1_px[1], s1_px[2], s1_px[3]);

    bs_mem::Vec<uint8_t> vrs_px(phys_w * phys_h * 4u, 0u);
    CHECK(tc->cv->readback_texture(tc->cmd, vrs_rt, 0u, 0u, 0u, phys_w, phys_h, phys_w * 4u,
                                   vrs_px.data(), (uint32_t)vrs_px.size()) == BS_CORE_OK,
          "vrs readback failed");
    CHECK(vrs_px[0] == 255u && vrs_px[1] == 255u && vrs_px[2] == 0u && vrs_px[3] == 255u,
          "vrs output expected yellow, got (%u,%u,%u,%u)", vrs_px[0], vrs_px[1], vrs_px[2], vrs_px[3]);

    tc->rv->destroy_rate_map(tc->res, rm, 60ull);
    tc->yv->poll_done(tc->sync);

    printf("  [PASS] T86_1_MULTIVIEW_VRS_AND_SAMPLES_GPU (amp=2 slice0=red slice1=blue + VRS 128x128->%ux%u yellow exact)\n",
           phys_w, phys_h);
    return 0;
}

/* ============================================================================
 * Shot 87: Cross-Queue GPU Events (MTLEvent/MTLSharedEvent) & Async Compute
 * ============================================================================ */
static int test_shot87_cross_queue_events_gpu(core_test_ctx_t *tc) {
    bs_tex_id no_tex = { 0ull };
    bs_core_caps_t caps;
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_ASYNC_COMPUTE_QUEUE) != 0u,
          "BS_CORE_CAP_ASYNC_COMPUTE_QUEUE missing in caps.flags=0x%x", caps.flags);

    bs_event_id ev = tc->yv->create_event(tc->sync, BS_CORE_EVENT_SHARED, 0ull);
    CHECK(BS_EVENT_ID_IS_VALID(ev), "create shared event failed");
    CHECK(tc->yv->event_value(tc->sync, ev) == 0ull, "initial event value != 0");

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "aq lib failed");
    bs_core_compute_pso_desc_t cpd = {};
    snprintf(cpd.cs_entry, sizeof(cpd.cs_entry), "fill_color");
    bs_cpso_id cpso = tc->sv->submit_cpso(tc->sh, &cpd, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cpso), "aq cpso failed");

    bs_core_pso_desc_t rpd = {};
    rpd.color_format = BS_CORE_FMT_RGBA8_UNORM; rpd.sample_count = 1u;
    snprintf(rpd.vs_entry, sizeof(rpd.vs_entry), "aq_vs");
    snprintf(rpd.fs_entry, sizeof(rpd.fs_entry), "aq_fs");
    bs_pso_id rpso = tc->sv->submit_pso(tc->sh, &rpd, lib, lib, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(rpso), "aq rpso failed");
    tc->sv->flush_compiles(tc->sh);

    float zeros[4] = { 0, 0, 0, 0 };
    bs_buf_id col_buf = tc->mv->create_buf(tc->res, sizeof(zeros), zeros, sizeof(zeros));
    CHECK(BS_BUF_ID_IS_VALID(col_buf), "create aq buf failed");

    bs_core_texture_desc_t td = {};
    td.width = 16u; td.height = 16u;
    td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td.mip_levels = 1u; td.sample_count = 1u;
    td.usage_flags = 1u | 2u;
    bs_tex_id rt = tc->mv->create_tex(tc->res, &td);
    CHECK(BS_TEX_ID_IS_VALID(rt), "create aq rt failed");

    bs_core_cmd_enc_t *enc_c = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(enc_c != NULL, "enc_create failed");
    tc->cv->enc_begin(enc_c);
    core_test_enc_bind_buf(tc, enc_c, 0u, col_buf, 0u);
    core_test_enc_dispatch(tc, enc_c, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_end(enc_c);
    CHECK(tc->dv->commit_on_queue(tc->disp, BS_CORE_QUEUE_COMPUTE, &enc_c, 1u, 70ull) == BS_CORE_OK,
          "commit_on_queue COMPUTE failed");
    CHECK(tc->dv->queue_signal_event(tc->disp, BS_CORE_QUEUE_COMPUTE, ev, 1ull) == BS_CORE_OK,
          "queue_signal_event COMPUTE failed");

    CHECK(tc->dv->queue_wait_event(tc->disp, BS_CORE_QUEUE_GRAPHICS, ev, 1ull) == BS_CORE_OK,
          "queue_wait_event GRAPHICS failed");
    bs_core_cmd_enc_t *enc_g = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc_g);
    bs_core_pass_desc_t pass = {};
    pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
    core_test_enc_begin_pass_tex(tc, enc_g, &pass, rt, no_tex);
    bs_core_viewport_scissor_t vs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    tc->cv->enc_set_viewport_scissor(enc_g, &vs);
    core_test_enc_set_pso(tc, enc_g, rpso);
    core_test_enc_bind_buf(tc, enc_g, 0u, col_buf, 0u);
    bs_core_draw_t drw = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    tc->cv->enc_draw(enc_g, &drw);
    tc->cv->enc_end_pass(enc_g);
    tc->cv->enc_end(enc_g);
    CHECK(tc->dv->commit_on_queue(tc->disp, BS_CORE_QUEUE_GRAPHICS, &enc_g, 1u, 71ull) == BS_CORE_OK,
          "commit_on_queue GRAPHICS failed");
    CHECK(tc->dv->queue_signal_event(tc->disp, BS_CORE_QUEUE_GRAPHICS, ev, 2ull) == BS_CORE_OK,
          "queue_signal_event GRAPHICS failed");

    CHECK(tc->yv->event_wait_cpu(tc->sync, ev, 2ull, 5000u) == BS_CORE_OK, "event_wait_cpu failed");
    CHECK(tc->yv->event_value(tc->sync, ev) >= 2ull, "event value expected >=2");
    CHECK(tc->yv->event_signal_cpu(tc->sync, ev, 5ull) == BS_CORE_OK, "event_signal_cpu failed");
    CHECK(tc->yv->event_value(tc->sync, ev) == 5ull, "event value expected 5");

    tc->yv->wait_idle(tc->sync, 5000u);
    uint8_t px[16 * 16 * 4];
    CHECK(tc->cv->readback_texture(tc->cmd, rt, 0u, 0u, 0u, 16u, 16u, 64u, px, sizeof(px)) == BS_CORE_OK, "aq rb failed");
    CHECK(abs((int)px[0] - 51) <= 1 && abs((int)px[1] - 204) <= 1 &&
          abs((int)px[2] - 153) <= 1 && px[3] == 255u,
          "cross-queue output mismatch (%u,%u,%u,%u) expected (51,204,153,255)",
          px[0], px[1], px[2], px[3]);

    tc->cv->enc_destroy(enc_c);
    tc->yv->destroy_event(tc->sync, ev, 71ull);
    tc->yv->poll_done(tc->sync);

    printf("  [PASS] T87_1_CROSS_QUEUE_EVENTS_GPU (Queue1 compute -> MTLEvent -> Queue0 render (%u,%u,%u,%u) exact)\n",
           px[0], px[1], px[2], px[3]);
    return 0;
}

static int test_shot87_persistent_compute_queue_sync_gpu(core_test_ctx_t *tc) {
    uint32_t init_src[64];
    for (uint32_t i = 0u; i < 64u; i++) init_src[i] = 0xA5000000u | i;
    core_test_buf_t src_b, dst_b;
    CHECK(core_test_buf_create(tc, 256u, init_src, sizeof(init_src), &src_b) == 1, "cq src buf failed");
    CHECK(core_test_buf_create(tc, 256u, NULL, 0u, &dst_b) == 1, "cq dst buf failed");

    bs_core_cmd_enc_t *q1 = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(q1 != NULL, "q1 persistent encoder create failed");
    bs_core_blit_copy_t bc;
    (void)bs_mem_zero(NULL, &bc, sizeof(bc));
    bc.copy_kind = 0u; bc.byte_size = sizeof(init_src);
    bs_core_cmd_blit_ids_t bids;
    (void)bs_mem_zero(NULL, &bids, sizeof(bids));
    bids.src_buf = src_b.buf_id;
    bids.dst_buf = dst_b.buf_id;

    for (uint32_t i = 0u; i < 32u; i++) {
        tc->cv->enc_begin(q1);
        tc->cv->enc_blit_copy(q1, &bids, &bc);
        tc->cv->enc_end(q1);
        CHECK(tc->dv->commit_on_queue(tc->disp, BS_CORE_QUEUE_COMPUTE, &q1, 1u, 100ull + i) == BS_CORE_OK,
              "commit_on_queue COMPUTE failed");
    }
    tc->yv->wait_idle(tc->sync, 5000u);
    uint32_t out_dst[64];
    (void)bs_mem_zero(NULL, out_dst, sizeof(out_dst));
    CHECK(core_test_buf_read(&dst_b, 0u, out_dst, sizeof(out_dst)) == 1, "cq dst read failed");
    CHECK(bs_mem_cmp(out_dst, init_src, sizeof(init_src)) == 0, "Queue1 persistent encoder copy mismatch");

    CHECK(tc->rv->io_wait_idle(tc->res, 0u) == BS_CORE_OK, "io_wait_idle(0) idle failed");
    CHECK(tc->rv->io_wait_idle(tc->res, 100u) == BS_CORE_OK, "io_wait_idle(100) idle failed");

    tc->cv->enc_destroy(q1);
    core_test_buf_destroy(tc, &src_b, 132ull);
    core_test_buf_destroy(tc, &dst_b, 132ull);
    printf("  [PASS] T87_2_PERSISTENT_COMPUTE_QUEUE_SYNC_GPU (32x Queue1 ring commits + compute_event wait_idle exact)\n");
    return 0;
}

static int test_shot87_residency_view_resize_churn_gpu(core_test_ctx_t *tc) {
    bs_tex_id no_tex = { 0ull };
    bs_core_cmd_enc_t *enc = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(enc != NULL, "residency churn enc create failed");

    const uint32_t kParents = 16u;
    uint64_t fn = 200ull;

    for (uint32_t round = 0u; round < 12u; round++) {
        uint32_t dim = (round % 3u == 0u) ? 64u : ((round % 3u == 1u) ? 96u : 128u);
        bs_tex_id parents[kParents], views1[kParents], views2[kParents];
        for (uint32_t i = 0u; i < kParents; i++) {
            bs_core_texture_desc_t td;
            (void)bs_mem_zero(NULL, &td, sizeof(td));
            td.width = dim; td.height = dim;
            td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            td.mip_levels = 3u; td.sample_count = 1u;
            td.usage_flags = 1u | 2u | 16u; /* ShaderRead | RenderTarget | PixelFormatView */
            parents[i] = tc->mv->create_tex(tc->res, &td);
            CHECK(BS_TEX_ID_IS_VALID(parents[i]), "churn parent tex create failed");

            bs_core_tex_view_desc_t vd;
            (void)bs_mem_zero(NULL, &vd, sizeof(vd));
            vd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            vd.base_mip = 0u; vd.mip_count = 1u;
            views1[i] = tc->rv->create_tex_view(tc->res, parents[i], &vd);
            CHECK(BS_TEX_ID_IS_VALID(views1[i]), "churn view1 create failed");
            vd.base_mip = 1u; vd.mip_count = 1u;
            views2[i] = tc->rv->create_tex_view(tc->res, parents[i], &vd);
            CHECK(BS_TEX_ID_IS_VALID(views2[i]), "churn view2 create failed");
        }

        tc->cv->enc_begin(enc);
        bs_core_pass_desc_t pd;
        (void)bs_mem_zero(NULL, &pd, sizeof(pd));
        pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
        pd.clear_rgba[1] = 1.0f; pd.clear_rgba[3] = 1.0f;
        core_test_enc_begin_pass_tex(tc, enc, &pd, views1[0], no_tex);
        tc->cv->enc_end_pass(enc);
        tc->cv->enc_end(enc);
        tc->dv->commit_encoders(tc->disp, &enc, 1u, ++fn);
        CHECK(tc->yv->wait_frame(tc->sync, fn, 5000u) == BS_CORE_OK, "churn wait1 failed");

        for (uint32_t i = 0u; i < kParents; i++) {
            tc->mv->destroy_tex(tc->res, parents[i], fn);
        }
        tc->cv->enc_begin(enc);
        core_test_enc_begin_pass_tex(tc, enc, &pd, views1[0], no_tex);
        tc->cv->enc_end_pass(enc);
        tc->cv->enc_end(enc);
        tc->dv->commit_encoders(tc->disp, &enc, 1u, ++fn);
        CHECK(tc->yv->wait_frame(tc->sync, fn, 5000u) == BS_CORE_OK, "churn wait2 (views live after parent destroy) failed");

        for (uint32_t i = 0u; i < kParents; i++) {
            tc->mv->destroy_tex(tc->res, views1[i], fn);
            tc->mv->destroy_tex(tc->res, views2[i], fn);
            tc->mv->destroy_tex(tc->res, views1[i], fn); /* Redundant destroy must be a safe no-op */
        }
        tc->cv->enc_begin(enc);
        tc->cv->enc_end(enc);
        tc->dv->commit_encoders(tc->disp, &enc, 1u, ++fn);
        CHECK(tc->yv->wait_frame(tc->sync, fn, 5000u) == BS_CORE_OK, "churn wait3 (reap+remove) failed");
    }

    tc->cv->enc_destroy(enc);
    printf("  [PASS] T87_3_RESIDENCY_VIEW_RESIZE_CHURN_GPU (12x resize rounds x 48 parent+view slots, parent-before-view & double-destroy clean)\n");
    return 0;
}

/* ============================================================================
 * Shot 88: Metal 4 Hardware Ray Tracing (Empty TLAS / Empty BLAS Contract)
 * ============================================================================ */
static int test_shot88_empty_tlas_and_blas_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    if ((caps.flags & BS_CORE_CAP_RT) == 0u) {
        printf("  [SKIP] T88_3_RT_EMPTY_TLAS_AND_BLAS_GPU (no RT cap)\n");
        return 0;
    }
    bs_core_rt_build_ids_t td = {};
    td.is_tlas = 1u; td.inst_count = 0u;
    bs_core_rt_as_sizes_t tsz = {};
    CHECK(tc->rv->rt_get_sizes(tc->res, &td, &tsz) == BS_CORE_OK && tsz.as_bytes > 0ull, "empty TLAS sizes failed");
    bs_as_id tlas = tc->rv->create_as(tc->res, tsz.as_bytes);
    CHECK(BS_AS_ID_IS_VALID(tlas), "empty TLAS create failed");

    bs_core_rt_build_ids_t bd0 = {};
    bd0.is_tlas = 0u; bd0.geom_count = 0u;
    bs_core_rt_as_sizes_t bsz0 = {};
    CHECK(tc->rv->rt_get_sizes(tc->res, &bd0, &bsz0) == BS_CORE_OK && bsz0.as_bytes > 0ull, "0-geom BLAS sizes failed");
    bs_as_id blas0 = tc->rv->create_as(tc->res, bsz0.as_bytes);
    CHECK(BS_AS_ID_IS_VALID(blas0), "0-geom BLAS create failed");

    bs_core_rt_build_ids_t bd1 = {};
    bd1.is_tlas = 0u; bd1.geom_count = 1u;
    bd1.geoms[0].triangle_count = 0u;
    bs_core_rt_as_sizes_t bsz1 = {};
    CHECK(tc->rv->rt_get_sizes(tc->res, &bd1, &bsz1) == BS_CORE_OK && bsz1.as_bytes > 0ull, "0-tri BLAS sizes failed");
    bs_as_id blas1 = tc->rv->create_as(tc->res, bsz1.as_bytes);
    CHECK(BS_AS_ID_IS_VALID(blas1), "0-tri BLAS create failed");

    uint64_t scr = tsz.build_scratch_bytes;
    if (bsz0.build_scratch_bytes > scr) scr = bsz0.build_scratch_bytes;
    if (bsz1.build_scratch_bytes > scr) scr = bsz1.build_scratch_bytes;
    scr = (scr < 4096ull) ? 4096ull : ((scr + 255ull) & ~255ull);
    bs_buf_id scr_buf = tc->mv->create_buf(tc->res, scr, NULL, 0u);
    CHECK(BS_BUF_ID_IS_VALID(scr_buf), "empty RT scratch failed");

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "empty RT trace lib failed");
    bs_core_compute_pso_desc_t cd = {};
    snprintf(cd.cs_entry, sizeof(cd.cs_entry), "cs_trace_empty");
    cd.wg_x = 1u; cd.wg_y = 1u; cd.wg_z = 1u;
    bs_cpso_id cpso = tc->sv->submit_cpso(tc->sh, &cd, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cpso), "empty RT trace pso failed");
    tc->sv->flush_compiles(tc->sh);
    CHECK(tc->sv->is_cpso_ready(tc->sh, cpso) == 1, "empty RT trace pso not ready");

    uint32_t init_out = 0xDEADBEEFu;
    core_test_buf_t out_buf;
    CHECK(core_test_buf_create(tc, 64u, &init_out, sizeof(init_out), &out_buf) == 1, "empty RT out buf failed");

    bs_core_cmd_enc_t *enc = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(enc != NULL, "empty RT encoder create failed");
    tc->cv->enc_begin(enc);
    bs_core_rt_build_ids_t bad_td = td;
    bad_td.inst_count = 1u;
    CHECK(tc->cv->enc_rt_build_as(enc, tlas, &bad_td, scr_buf, 0ull) == BS_CORE_ERR_INVALID,
          "non-empty TLAS with null inst_buf must fail");

    CHECK(tc->cv->enc_rt_build_as(enc, blas0, &bd0, scr_buf, 0ull) == BS_CORE_OK, "0-geom BLAS build failed");
    CHECK(tc->cv->enc_rt_build_as(enc, blas1, &bd1, scr_buf, 0ull) == BS_CORE_OK, "0-tri BLAS build failed");
    CHECK(tc->cv->enc_rt_build_as(enc, tlas,  &td,  scr_buf, 0ull) == BS_CORE_OK, "empty TLAS build failed");
    bs_core_stage_barrier_t sb = { BS_CORE_STAGE_ACCEL_STRUCT_BIT, BS_CORE_STAGE_DISPATCH_BIT };
    tc->cv->enc_stage_barrier(enc, &sb);
    core_test_enc_bind_as(tc, enc, 0u, tlas);
    core_test_enc_bind_buf(tc, enc, 1u, out_buf.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_end(enc);
    tc->dv->commit_encoders(tc->disp, &enc, 1u, 300ull);
    CHECK(tc->yv->wait_frame(tc->sync, 300ull, 5000u) == BS_CORE_OK, "empty RT wait_frame failed");
    tc->cv->enc_destroy(enc);

    const uint32_t *res = (const uint32_t *)out_buf.cpu;
    CHECK(res != NULL && res[0] == 0x11111111u, "empty TLAS trace expected 0x11111111, got 0x%08x",
          res ? res[0] : 0u);
    tc->rv->destroy_as(tc->res, tlas,  300ull);
    tc->rv->destroy_as(tc->res, blas0, 300ull);
    tc->rv->destroy_as(tc->res, blas1, 300ull);
    tc->yv->poll_done(tc->sync);
    printf("  [PASS] T88_3_RT_EMPTY_TLAS_AND_BLAS_GPU (0-inst TLAS trace=0x%08x, 0-geom & 0-tri BLAS ok)\n", res[0]);
    return 0;
}

/* ============================================================================
 * Shot 89: Nibble128 Loud Contract Enforcement, Reflection & Parallel Receipts
 * ============================================================================ */
struct c89_contract_rec {
    uint64_t counts[BS_CORE_CONTRACT_COUNT];
    uint32_t last_wrong_detail;
    uint32_t last_wrong_slot;
    uint32_t last_unbound_detail;
};

static void c89_contract_cb(void *ctx, const bs_nibbler_event_t *ev) {
    c89_contract_rec *r = (c89_contract_rec *)ctx;
    if (!r || !ev || ev->code >= BS_CORE_CONTRACT_COUNT) return;
    __atomic_fetch_add(&r->counts[ev->code], ev->count, __ATOMIC_RELAXED);
    if (ev->code == BS_CORE_CONTRACT_WRONG_TEX_KIND) {
        __atomic_store_n(&r->last_wrong_detail, ev->detail_u, __ATOMIC_RELAXED);
        __atomic_store_n(&r->last_wrong_slot, ev->slot, __ATOMIC_RELAXED);
    } else if (ev->code == BS_CORE_CONTRACT_UNBOUND_SLOT) {
        __atomic_store_n(&r->last_unbound_detail, ev->detail_u, __ATOMIC_RELAXED);
    }
}

struct c89_par_arg {
    core_test_ctx_t   *tc;
    bs_tex_id          rt;
    bs_tex_id          t3d;
    bs_buf_id          buf1;
    bs_smp_id          smp1;
    bs_pso_id          pso;
    bs_cpso_id         cpso;
    bs_core_cmd_enc_t *enc;
    int                ok;
};

static void *c89_par_worker(void *arg) {
    c89_par_arg *a = (c89_par_arg *)arg;
    core_test_ctx_t *tc = a->tc;
    bs_tex_id no_tex = { 0ull };
    bs_core_cmd_enc_t *e = tc->cv->enc_create(tc->cmd, 0u);
    if (!e) return NULL;
    tc->cv->enc_begin(e);
    bs_core_pass_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
    core_test_enc_begin_pass_tex(tc, e, &pd, a->rt, no_tex);
    core_test_enc_set_pso(tc, e, a->pso);
    core_test_enc_bind_buf(tc, e, 0u, a->buf1, 0u);
    core_test_enc_bind_tex(tc, e, 2u, a->t3d);
    core_test_enc_bind_smp(tc, e, 0u, a->smp1);
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    for (uint32_t i = 0u; i < 25u; i++) tc->cv->enc_draw(e, &dr);
    tc->cv->enc_end_pass(e);
    core_test_enc_dispatch(tc, e, a->cpso, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_end(e);
    bs_core_enc_receipts_t rcpt;
    (void)bs_mem_zero(NULL, &rcpt, sizeof(rcpt));
    tc->cv->enc_get_receipts(e, &rcpt);
    a->enc = e;
    a->ok = (rcpt.passes_opened == 1ull && rcpt.draws == 25ull &&
             rcpt.dispatches == 1ull && rcpt.contract_violations == 0ull) ? 1 : 0;
    return NULL;
}

static int test_shot89_nibble128_contracts_and_receipts_gpu(void) {
    bs_tex_id no_tex = { 0ull };
    bs_buf_id no_buf = { 0ull };

    c89_contract_rec rec;
    (void)bs_mem_zero(NULL, &rec, sizeof(rec));
    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.contract_cb  = c89_contract_cb;
    ci.contract_ctx = &rec;
    core_test_ctx_t tc;
    CHECK(core_test_init(&tc, &ci) == 1, "contract test core_test_init failed");
    CHECK(tc.cv->enc_get_receipts != NULL, "Option A cmd contract missing enc_get_receipts");

    bs_lib_id lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                      test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "c89 lib failed");
    bs_core_pso_desc_t pd_pso;
    (void)bs_mem_zero(NULL, &pd_pso, sizeof(pd_pso));
    pd_pso.color_format = BS_CORE_FMT_RGBA8_UNORM; pd_pso.sample_count = 1u;
    strncpy(pd_pso.vs_entry, "vs_c89", sizeof(pd_pso.vs_entry) - 1u);
    strncpy(pd_pso.fs_entry, "fs_c89", sizeof(pd_pso.fs_entry) - 1u);
    bs_pso_id pso = tc.sv->submit_pso(tc.sh, &pd_pso, lib, lib, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(pso), "c89 pso failed");
    bs_core_compute_pso_desc_t cd = {};
    strncpy(cd.cs_entry, "cs_c89", sizeof(cd.cs_entry) - 1u);
    cd.wg_x = 1u; cd.wg_y = 1u; cd.wg_z = 1u;
    bs_cpso_id cpso = tc.sv->submit_cpso(tc.sh, &cd, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cpso), "c89 cpso failed");
    tc.sv->flush_compiles(tc.sh);
    CHECK(tc.sv->is_pso_ready(tc.sh, pso) == 1 && tc.sv->is_cpso_ready(tc.sh, cpso) == 1,
          "c89 pipelines not ready");

    uint32_t zero_buf[16];
    (void)bs_mem_zero(NULL, zero_buf, sizeof(zero_buf));
    core_test_buf_t buf1;
    CHECK(core_test_buf_create(&tc, sizeof(zero_buf), zero_buf, sizeof(zero_buf), &buf1) == 1, "c89 buf1");
    bs_core_texture_desc_t td_rt = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
    bs_core_texture_desc_t td_2d = { 0u, 0u, 4u, 4u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u };
    bs_core_texture_desc_t td_3d = { 0u, 0u, 4u, 4u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | (3u << 8) | (4u << 16) };
    bs_core_sampler_desc_t sd = { 0u, 0u, 0u, 1u, 0.0f, 0.0f, 0.0f };
    bs_tex_id tex_rt = tc.mv->create_tex(tc.res, &td_rt);
    bs_tex_id tex_2d = tc.mv->create_tex(tc.res, &td_2d);
    bs_tex_id tex_3d = tc.mv->create_tex(tc.res, &td_3d);
    bs_smp_id smp1   = tc.rv->create_smp(tc.res, &sd);
    CHECK(BS_TEX_ID_IS_VALID(tex_rt) && BS_TEX_ID_IS_VALID(tex_2d) &&
          BS_TEX_ID_IS_VALID(tex_3d) && BS_SMP_ID_IS_VALID(smp1), "c89 resources failed");

    /* A. Live Metal 4 reflection: UNBOUND_SLOT + WRONG_TEX_KIND (gfx + cs) + explicit guard */
    bs_core_pass_desc_t pass;
    (void)bs_mem_zero(NULL, &pass, sizeof(pass));
    pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };

    bs_core_cmd_enc_t *enc_bad = tc.cv->enc_create(tc.cmd, 0u);
    tc.cv->enc_begin(enc_bad);
    core_test_enc_begin_pass_tex(&tc, enc_bad, &pass, tex_rt, no_tex);
    core_test_enc_set_pso(&tc, enc_bad, pso);
    core_test_enc_bind_buf(&tc, enc_bad, 0u, buf1.buf_id, 0u);
    core_test_enc_bind_smp(&tc, enc_bad, 0u, smp1);
    tc.cv->enc_draw(enc_bad, &dr); /* texture(2) unbound -> UNBOUND_SLOT */
    core_test_enc_bind_tex(&tc, enc_bad, 2u, tex_2d);
    tc.cv->enc_draw(enc_bad, &dr); /* 2D bound into texture3d -> WRONG_TEX_KIND (gfx) */
    tc.cv->enc_end_pass(enc_bad);
    core_test_enc_dispatch(&tc, enc_bad, cpso, 1u, 1u, 1u, 1u, 1u, 1u); /* 2D into texture3d -> WRONG_TEX_KIND (cs) */
    tc.cv->enc_end(enc_bad);
    tc.cv->enc_destroy(enc_bad);
    bs_core_flush_contracts(tc.core);

    bs_core_stats_t st;
    bs_core_get_stats(tc.core, &st);
    const uint32_t kExpWrong = (2u << 16) | (3u << 8) | 8u; /* idx=2, got=2D(3), req=3D(8) */
    CHECK(rec.counts[BS_CORE_CONTRACT_UNBOUND_SLOT] >= 1ull &&
          rec.last_unbound_detail == ((1u << 8) | 2u) &&
          st.contract_unbound_slots >= 1ull,
          "expected UNBOUND_SLOT for tex(2): cnt=%llu det=0x%x stat=%llu",
          (unsigned long long)rec.counts[BS_CORE_CONTRACT_UNBOUND_SLOT],
          rec.last_unbound_detail, (unsigned long long)st.contract_unbound_slots);
    CHECK(rec.counts[BS_CORE_CONTRACT_WRONG_TEX_KIND] >= 2ull &&
          rec.last_wrong_detail == kExpWrong &&
          st.contract_manifest_mismatch >= 2ull,
          "expected >=2 WRONG_TEX_KIND (gfx+cs) det=0x%x: cnt=%llu got_det=0x%x stat=%llu",
          kExpWrong, (unsigned long long)rec.counts[BS_CORE_CONTRACT_WRONG_TEX_KIND],
          rec.last_wrong_detail, (unsigned long long)st.contract_manifest_mismatch);

    uint64_t prev_unb = st.contract_unbound_slots, prev_mm = st.contract_manifest_mismatch;
    bs_core_cmd_enc_t *enc_guard = tc.cv->enc_create(tc.cmd, 0u);
    tc.cv->enc_begin(enc_guard);
    core_test_enc_begin_pass_tex(&tc, enc_guard, &pass, tex_rt, no_tex);
    core_test_enc_set_pso(&tc, enc_guard, pso);
    core_test_enc_bind_buf(&tc, enc_guard, 0u, buf1.buf_id, 0u);
    core_test_enc_bind_smp(&tc, enc_guard, 0u, smp1);
    bs_core_cmd_arg_ids_t at_g0 = {};
    at_g0.arg_kind = BS_CORE_ARG_TEXTURE; at_g0.binding_index = 2u;
    tc.cv->enc_set_arg(enc_guard, &at_g0);
    tc.cv->enc_draw(enc_guard, &dr);
    tc.cv->enc_end_pass(enc_guard);
    tc.cv->enc_end(enc_guard);
    tc.cv->enc_destroy(enc_guard);
    bs_core_flush_contracts(tc.core);
    bs_core_get_stats(tc.core, &st);
    CHECK(st.contract_unbound_slots == prev_unb && st.contract_manifest_mismatch == prev_mm,
          "explicit handle==0 guard must not trip UNBOUND_SLOT or WRONG_TEX_KIND");

    /* B. Stale / OOB / ArgBuf / Drop snitching */
    bs_core_cmd_argbuf_entry_t ab_oob = { BS_CORE_ARGBUF_BUFFER, 60u, buf1.buf_id.raw, 0ull, 1u, 1u };
    bs_core_cmd_argbuf_entry_t ab_stl = { BS_CORE_ARGBUF_BUFFER,  0u, 0ull,            0ull, 999u, 99u };
    CHECK(tc.cv->write_argbuf(tc.cmd, buf1.buf_id, 1u, 1u, &ab_oob, 1u) == BS_CORE_ERR_INVALID &&
          tc.cv->write_argbuf(tc.cmd, buf1.buf_id, 1u, 1u, &ab_stl, 1u) == BS_CORE_ERR_INVALID,
          "write_argbuf bad entries must fail loudly");

    bs_core_cmd_enc_t *enc_err = tc.cv->enc_create(tc.cmd, 0u);
    tc.cv->enc_begin(enc_err);
    bs_core_cmd_arg_ids_t s_buf = { BS_CORE_ARG_BUFFER,   0u, 0u, 999u, 99u, 0u, 0ull };
    bs_core_cmd_arg_ids_t s_tex = { BS_CORE_ARG_TEXTURE,  0u, 0u, 999u, 99u, 0u, 0ull };
    bs_core_cmd_arg_ids_t s_smp = { BS_CORE_ARG_SAMPLER,  0u, 0u, 999u, 99u, 0u, 0ull };
    bs_core_cmd_arg_ids_t s_oob = { BS_CORE_ARG_BUFFER,  40u, 0u, 1u,    1u, 0u, buf1.buf_id.raw };
    tc.cv->enc_set_arg(enc_err, &s_buf);
    tc.cv->enc_set_arg(enc_err, &s_tex);
    tc.cv->enc_set_arg(enc_err, &s_smp);
    tc.cv->enc_set_arg(enc_err, &s_oob);
    tc.cv->enc_draw(enc_err, &dr); /* DROP_NO_PASS */
    core_test_enc_begin_pass_tex(&tc, enc_err, &pass, tex_rt, no_tex);
    tc.cv->enc_draw(enc_err, &dr); /* NO_PSO */
    core_test_enc_set_pso(&tc, enc_err, pso);
    bs_core_draw_indexed_t dri = { BS_CORE_PRIM_TRIANGLE, 3u, BS_CORE_INDEX_U32, 999u, 99u, 0u, 1u, 0, 0u, 0u };
    tc.cv->enc_draw_indexed(enc_err, no_buf, &dri); /* DROP_BAD_IB */
    bs_core_draw_indirect_t drind = { BS_CORE_PRIM_TRIANGLE, BS_CORE_INDEX_U32, 0u, 0u, 0u, 999u, 99u, 0u, 1u, 16u, 0u, 0u, { 0ull } };
    tc.cv->enc_draw_indirect(enc_err, no_buf, no_buf, &drind); /* DROP_BAD_IND */
    drind.draw_count = 0u;
    tc.cv->enc_draw_indirect(enc_err, no_buf, no_buf, &drind); /* DROP_ZERO_WORK */
    tc.cv->enc_end_pass(enc_err);
    tc.cv->enc_end(enc_err);
    tc.cv->enc_destroy(enc_err);
    bs_core_flush_contracts(tc.core);
    bs_core_get_stats(tc.core, &st);

    static const uint32_t kReqCodes[11] = {
        BS_CORE_CONTRACT_STALE_BUF, BS_CORE_CONTRACT_STALE_TEX, BS_CORE_CONTRACT_STALE_SMP,
        BS_CORE_CONTRACT_OOB_BINDING, BS_CORE_CONTRACT_ARGBUF_OOB, BS_CORE_CONTRACT_ARGBUF_STALE,
        BS_CORE_CONTRACT_DROP_NO_PASS, BS_CORE_CONTRACT_NO_PSO, BS_CORE_CONTRACT_DROP_BAD_IB,
        BS_CORE_CONTRACT_DROP_BAD_IND, BS_CORE_CONTRACT_DROP_ZERO_WORK
    };
    for (uint32_t i = 0u; i < 11u; i++) {
        CHECK(rec.counts[kReqCodes[i]] >= 1ull, "contract code %u never fired in callback", kReqCodes[i]);
    }
    CHECK(st.contract_stale_res >= 3ull && st.contract_oob_bind >= 1ull &&
          st.contract_argbuf_bad >= 2ull && st.contract_drops >= 5ull,
          "contract stat buckets mismatch: stale=%llu oob=%llu ab=%llu drop=%llu",
          (unsigned long long)st.contract_stale_res, (unsigned long long)st.contract_oob_bind,
          (unsigned long long)st.contract_argbuf_bad, (unsigned long long)st.contract_drops);

    /* C. Valid 3D GPU execution + 4-thread parallel encoder receipts & folding */
    bs_core_cmd_enc_t *enc_init = tc.cv->enc_create(tc.cmd, 0u);
    tc.cv->enc_begin(enc_init);
    bs_core_cmd_blit_ids_t bids_3d = {};
    bids_3d.src_buf = buf1.buf_id;
    bids_3d.dst_tex = tex_3d;
    for (uint32_t z = 0u; z < 4u; z++) {
        bs_core_blit_copy_t bc;
        (void)bs_mem_zero(NULL, &bc, sizeof(bc));
        bc.copy_kind     = 2u; /* BUF_TO_TEX */
        bc.width         = 4u; bc.height = 4u;
        bc.bytes_per_row = 16u;
        bc.reserved      = (z << 16);
        tc.cv->enc_blit_copy(enc_init, &bids_3d, &bc);
    }
    tc.cv->enc_end(enc_init);
    tc.dv->commit_encoders(tc.disp, &enc_init, 1u, 1ull);
    CHECK(tc.yv->wait_frame(tc.sync, 1ull, 5000u) == BS_CORE_OK, "c89 3D init wait_frame failed");
    tc.cv->enc_destroy(enc_init);
    bs_core_flush_contracts(tc.core);

    bs_core_stats_t st_pre;
    bs_core_get_stats(tc.core, &st_pre);
    pthread_t th[4];
    c89_par_arg pa[4];
    (void)bs_mem_zero(NULL, pa, sizeof(pa));
    for (uint32_t i = 0u; i < 4u; i++) {
        pa[i].tc   = &tc;
        pa[i].rt   = tex_rt;
        pa[i].t3d  = tex_3d;
        pa[i].buf1 = buf1.buf_id;
        pa[i].smp1 = smp1;
        pa[i].pso  = pso;
        pa[i].cpso = cpso;
        CHECK(pthread_create(&th[i], NULL, c89_par_worker, &pa[i]) == 0, "pthread_create failed");
    }
    bs_core_cmd_enc_t *encs[4] = {};
    for (uint32_t i = 0u; i < 4u; i++) {
        pthread_join(th[i], NULL);
        CHECK(pa[i].enc != NULL && pa[i].ok == 1, "parallel worker %u receipts mismatch", i);
        encs[i] = pa[i].enc;
    }
    tc.dv->commit_encoders(tc.disp, encs, 4u, 2ull);
    CHECK(tc.yv->wait_frame(tc.sync, 2ull, 5000u) == BS_CORE_OK, "c89 parallel wait_frame failed");
    for (uint32_t i = 0u; i < 4u; i++) tc.cv->enc_destroy(encs[i]);
    bs_core_flush_contracts(tc.core);

    bs_core_stats_t st_post;
    bs_core_get_stats(tc.core, &st_post);
    const uint32_t *outp = (const uint32_t *)buf1.cpu;
    CHECK(outp != NULL && outp[0] == 1u, "c89 GPU compute output expected 1, got %u", outp ? outp[0] : 0u);
    CHECK(st_post.contract_violations == st_pre.contract_violations,
          "clean 4-thread GPU run tripped %llu unexpected violations",
          (unsigned long long)(st_post.contract_violations - st_pre.contract_violations));
    CHECK(st_post.draws_encoded == st_pre.draws_encoded + 100ull,
          "draws_encoded expected +100, got +%llu",
          (unsigned long long)(st_post.draws_encoded - st_pre.draws_encoded));

    core_test_destroy(&tc);
    printf("  [PASS] T89_NIBBLE128_CONTRACTS_AND_RECEIPTS_GPU (13 codes verified, 4T=100 draws folded, 0 false positives)\n");
    return 0;
}

static int test_air_only_library_rejection(core_test_ctx_t *tc) {
    static const char kRawText[] = "kernel void k(){}";
    bs_lib_id bad_flag  = tc->sv->submit_lib(tc->sh, 0u, 32u, kRawText, (uint32_t)(sizeof(kRawText) - 1u));
    bs_lib_id bad_magic = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                             kRawText, (uint32_t)(sizeof(kRawText) - 1u));
    bs_lib_id bad_short = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u, "MTL", 3u);
    CHECK(!BS_LIB_ID_IS_VALID(bad_flag),  "submit_lib accepted is_air_flags=0u");
    CHECK(!BS_LIB_ID_IS_VALID(bad_magic), "submit_lib accepted non-MTLB payload");
    CHECK(!BS_LIB_ID_IS_VALID(bad_short), "submit_lib accepted truncated payload");

    bs_core_shader_build_stats_t bst = {};
    tc->sv->get_build_stats(tc->sh, &bst);
    CHECK(bst.lib_msl_compiled == 0u,
          "expected lib_msl_compiled==0, got %u", bst.lib_msl_compiled);
    CHECK(bst.lib_air_loaded >= 1u,
          "expected lib_air_loaded>=1, got %u", bst.lib_air_loaded);

    printf("  [PASS] T89_AIR_ONLY_REJECTION (rejected flag=0/non-MTLB/short, air_loaded=%u msl_compiled=%u)\n",
           bst.lib_air_loaded, bst.lib_msl_compiled);
    return 0;
}

/* ============================================================================
 * Shot 90: macOS 27.0 / Metal 4.1 Primitives (RGB* TexBufs & View minLOD)
 * ============================================================================ */
static int test_shot90_metal4_1_rgb_texbuf_and_min_lod_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_METAL4_1) != 0u,
          "BS_CORE_CAP_METAL4_1 missing in caps.flags=0x%x", caps.flags);
    int has_rgb_tb = (caps.flags & BS_CORE_CAP_RGB_TEXBUF) != 0u;
    int has_minlod = (caps.flags & BS_CORE_CAP_TEX_VIEW_MIN_LOD) != 0u;

    /* 1. Reject 3-channel RGB* formats on non-texbuf 2D textures & view-pool 2D buf views */
    bs_core_texture_desc_t bad_2d = {};
    bad_2d.width = 4u; bad_2d.height = 4u; bad_2d.pixel_format = 45u; /* MTLPixelFormatRGB8Unorm */
    bad_2d.mip_levels = 1u; bad_2d.sample_count = 1u; bad_2d.usage_flags = 1u;
    CHECK(!BS_TEX_ID_IS_VALID(tc->mv->create_tex(tc->res, &bad_2d)),
          "2D texture with MTLPixelFormatRGB8Unorm must be rejected");

    /* 2. Standard texbufs via minimumTextureBufferAlignmentForPixelFormat: + general bpr rounding */
    uint8_t  rgba8_d[64]  = { 0, 0, 0, 0,  12u, 34u, 56u, 255u };
    uint8_t  bgra8_d[64]  = { 0, 0, 0, 0,  90u, 60u, 30u, 255u }; /* B=90,G=60,R=30 */
    uint32_t r32u_d[16]   = { 0u, 0x12345678u };
    float    f32x4_d[16]  = { 0, 0, 0, 0,  0.25f, 0.50f, 0.75f, 1.0f };
    bs_buf_id bs0 = tc->mv->create_buf(tc->res, sizeof(rgba8_d), rgba8_d, sizeof(rgba8_d));
    bs_buf_id bs1 = tc->mv->create_buf(tc->res, sizeof(bgra8_d), bgra8_d, sizeof(bgra8_d));
    bs_buf_id bs2 = tc->mv->create_buf(tc->res, sizeof(r32u_d),  r32u_d,  sizeof(r32u_d));
    bs_buf_id bs3 = tc->mv->create_buf(tc->res, sizeof(f32x4_d), f32x4_d, sizeof(f32x4_d));
    bs_core_buf_tex_desc_t st0 = { 0u, 0u, 0u, 0u, 0u, 4u, 70u,  0u }; /* RGBA8Unorm */
    bs_core_buf_tex_desc_t st1 = { 0u, 0u, 0u, 0u, 0u, 4u, 80u,  0u }; /* BGRA8Unorm (read-only) */
    bs_core_buf_tex_desc_t st2 = { 0u, 0u, 0u, 0u, 0u, 4u, 53u,  0u }; /* R32Uint */
    bs_core_buf_tex_desc_t st3 = { 0u, 0u, 0u, 0u, 0u, 4u, 125u, 0u }; /* RGBA32Float */
    bs_tex_id stb0 = tc->rv->create_buf_tex(tc->res, bs0, &st0);
    bs_tex_id stb1 = tc->rv->create_buf_tex(tc->res, bs1, &st1);
    bs_tex_id stb2 = tc->rv->create_buf_tex(tc->res, bs2, &st2);
    bs_tex_id stb3 = tc->rv->create_buf_tex(tc->res, bs3, &st3);
    CHECK(BS_TEX_ID_IS_VALID(stb0) && BS_TEX_ID_IS_VALID(stb1) &&
          BS_TEX_ID_IS_VALID(stb2) && BS_TEX_ID_IS_VALID(stb3), "create std texbufs failed");

    /* 3. Native 3-channel RGB8/16/32* texbufs (Apple11+ active, Apple7-10 gracefully rejected) */
    uint8_t  rgb8_data[64]  = { 10u, 20u, 30u,  51u, 102u, 204u };
    uint16_t rgb16_data[32] = { 0x3C00u, 0x3C00u, 0x3C00u,  0x3400u, 0x3800u, 0x3A00u };
    uint32_t rgb32u_data[16] = { 1u, 2u, 3u,  111u, 222u, 333u };
    float    rgb32f_data[16] = { 0.0f, 0.0f, 0.0f,  0.15f, 0.45f, 0.85f };
    bs_buf_id b8   = tc->mv->create_buf(tc->res, sizeof(rgb8_data),   rgb8_data,   sizeof(rgb8_data));
    bs_buf_id b16  = tc->mv->create_buf(tc->res, sizeof(rgb16_data),  rgb16_data,  sizeof(rgb16_data));
    bs_buf_id b32u = tc->mv->create_buf(tc->res, sizeof(rgb32u_data), rgb32u_data, sizeof(rgb32u_data));
    bs_buf_id b32f = tc->mv->create_buf(tc->res, sizeof(rgb32f_data), rgb32f_data, sizeof(rgb32f_data));
    bs_core_buf_tex_desc_t bt8   = { 0u, 0u, 0u, 0u, 0u, 4u, 45u,  0u }; /* RGB8Unorm */
    bs_core_buf_tex_desc_t bt16  = { 0u, 0u, 0u, 0u, 0u, 4u, 99u,  0u }; /* RGB16Float */
    bs_core_buf_tex_desc_t bt32u = { 0u, 0u, 0u, 0u, 0u, 4u, 120u, 0u }; /* RGB32Uint */
    bs_core_buf_tex_desc_t bt32f = { 0u, 0u, 0u, 0u, 0u, 4u, 122u, 0u }; /* RGB32Float */
    bs_tex_id tb8   = tc->rv->create_buf_tex(tc->res, b8,   &bt8);
    bs_tex_id tb16  = tc->rv->create_buf_tex(tc->res, b16,  &bt16);
    bs_tex_id tb32u = tc->rv->create_buf_tex(tc->res, b32u, &bt32u);
    bs_tex_id tb32f = tc->rv->create_buf_tex(tc->res, b32f, &bt32f);
    if (has_rgb_tb) {
        CHECK(BS_TEX_ID_IS_VALID(tb8) && BS_TEX_ID_IS_VALID(tb16) &&
              BS_TEX_ID_IS_VALID(tb32u) && BS_TEX_ID_IS_VALID(tb32f), "Apple11 RGB texbufs failed");
    } else {
        CHECK(!BS_TEX_ID_IS_VALID(tb8) && !BS_TEX_ID_IS_VALID(tb16) &&
              !BS_TEX_ID_IS_VALID(tb32u) && !BS_TEX_ID_IS_VALID(tb32f),
              "Apple<=10 must gracefully reject RGB* texbufs without Metal validation crash");
    }

    /* 4. 4-mip 2D texture (mip0=Red, mip1=Green, mip2=Blue, mip3=Yellow) for minLOD views */
    bs_core_texture_desc_t mtd = {};
    mtd.width = 16u; mtd.height = 16u; mtd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    mtd.mip_levels = 4u; mtd.sample_count = 1u; mtd.usage_flags = 1u | 2u | 8u | 16u;
    bs_tex_id mip_tex = tc->mv->create_tex(tc->res, &mtd);
    CHECK(BS_TEX_ID_IS_VALID(mip_tex), "create 4-mip tex failed");
    const uint8_t mip_cols[4][4] = {
        { 255u, 0u, 0u, 255u }, { 0u, 255u, 0u, 255u },
        { 0u, 0u, 255u, 255u }, { 255u, 255u, 0u, 255u }
    };
    for (uint32_t m = 0u; m < 4u; m++) {
        uint32_t dim = 16u >> m;
        uint8_t px[16u * 16u * 4u];
        for (uint32_t i = 0u; i < dim * dim; i++) {
            px[i * 4u + 0u] = mip_cols[m][0]; px[i * 4u + 1u] = mip_cols[m][1];
            px[i * 4u + 2u] = mip_cols[m][2]; px[i * 4u + 3u] = mip_cols[m][3];
        }
        bs_core_upload_tex_desc_t up = { 0u, 0u, dim, dim, dim * 4u, m };
        CHECK(tc->rv->update_tex(tc->res, mip_tex, &up, px, dim * dim * 4u) == BS_CORE_OK, "upload mip failed");
    }

    bs_core_tex_view_desc_t tv_bad = {};
    tv_bad.pixel_format = BS_CORE_FMT_RGBA8_UNORM; tv_bad.tex_type = 1u; tv_bad.min_lod = -1.0f;
    CHECK(!BS_TEX_ID_IS_VALID(tc->rv->create_tex_view(tc->res, mip_tex, &tv_bad)), "neg min_lod must fail");
    tv_bad.min_lod = __builtin_nanf("");
    CHECK(!BS_TEX_ID_IS_VALID(tc->rv->create_tex_view(tc->res, mip_tex, &tv_bad)), "NaN min_lod must fail");

    bs_core_tex_view_desc_t tv0 = {};
    tv0.pixel_format = BS_CORE_FMT_RGBA8_UNORM; tv0.tex_type = 1u; tv0.mip_count = 4u; tv0.layer_count = 1u;
    bs_core_tex_view_desc_t tv2 = tv0; tv2.min_lod = 2.0f;
    bs_core_tex_view_desc_t tvf = tv0; tvf.min_lod = 1.5f;
    bs_tex_id v_base = tc->rv->create_tex_view(tc->res, mip_tex, &tv0);
    bs_tex_id v_clmp = tc->rv->create_tex_view(tc->res, mip_tex, &tv2);
    bs_tex_id v_frac = tc->rv->create_tex_view(tc->res, mip_tex, &tvf);
    CHECK(BS_TEX_ID_IS_VALID(v_base), "min_lod=0 view failed");

    bs_view_pool_id vp = tc->rv->create_view_pool(tc->res, 2u);
    CHECK(BS_VIEW_POOL_ID_IS_VALID(vp), "create view pool failed");
    bs_core_view_pool_buf_tex_desc_t bad_vbt = {};
    bad_vbt.index = 0u; bad_vbt.bytes_per_row = 64u; bad_vbt.width = 4u; bad_vbt.height = 1u;
    bad_vbt.pixel_format = 45u; bad_vbt.usage_flags = 1u;
    CHECK(tc->rv->view_pool_set_buf_tex(tc->res, vp, b8, &bad_vbt, NULL) == BS_CORE_ERR_INVALID,
          "view_pool_set_buf_tex RGB8Unorm must fail");
    bs_core_view_pool_tex_desc_t vp_bad = {};
    vp_bad.index = 0u; vp_bad.min_lod = -0.5f;
    CHECK(tc->rv->view_pool_set_tex(tc->res, vp, mip_tex, &vp_bad, NULL) == BS_CORE_ERR_INVALID,
          "view_pool_set_tex neg min_lod must fail");

    bs_core_view_pool_tex_desc_t vp_ok = {};
    vp_ok.index = 0u; vp_ok.min_lod = 2.0f;
    uint64_t vp_rid = 0ull;
    if (has_minlod) {
        CHECK(BS_TEX_ID_IS_VALID(v_clmp) && BS_TEX_ID_IS_VALID(v_frac), "Apple11 minLOD views failed");
        CHECK(tc->rv->view_pool_set_tex(tc->res, vp, mip_tex, &vp_ok, &vp_rid) == BS_CORE_OK && vp_rid != 0ull,
              "Apple11 view_pool min_lod=2.0f failed");
    } else {
        CHECK(!BS_TEX_ID_IS_VALID(v_clmp) && !BS_TEX_ID_IS_VALID(v_frac),
              "Apple<=10 must gracefully reject min_lod > 0 views");
        CHECK(tc->rv->view_pool_set_tex(tc->res, vp, mip_tex, &vp_ok, &vp_rid) == BS_CORE_ERR_INVALID,
              "Apple<=10 must gracefully reject view_pool min_lod > 0");
        vp_ok.min_lod = 0.0f;
        CHECK(tc->rv->view_pool_set_tex(tc->res, vp, mip_tex, &vp_ok, &vp_rid) == BS_CORE_OK && vp_rid != 0ull,
              "view_pool min_lod=0.0f failed");
        v_clmp = v_base;
        v_frac = v_base;
    }

    bs_buf_id vp_arg = tc->mv->create_buf(tc->res, 64u, &vp_rid, sizeof(vp_rid));
    core_test_buf_t out_std, out_rgb, out_lod;
    CHECK(core_test_buf_create(tc, 64u, NULL, 0u, &out_std) == 1 &&
          core_test_buf_create(tc, 64u, NULL, 0u, &out_rgb) == 1 &&
          core_test_buf_create(tc, 64u, NULL, 0u, &out_lod) == 1, "create T90 out bufs failed");
    bs_core_sampler_desc_t sd = { 0u, 0u, 1u | (2u << 1) | BS_CORE_SMP_EXACT_LOD_BIT, 1u, 0.0f, 0.0f, 10.0f };
    bs_smp_id smp = tc->rv->create_smp(tc->res, &sd);
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    bs_core_compute_pso_desc_t c0 = {}, c1 = {}, c2 = {};
    snprintf(c0.cs_entry, sizeof(c0.cs_entry), "read_std_texbufs");
    snprintf(c1.cs_entry, sizeof(c1.cs_entry), "read_rgb_texbufs");
    snprintf(c2.cs_entry, sizeof(c2.cs_entry), "sample_min_lod_views");
    bs_cpso_id pso_std = tc->sv->submit_cpso(tc->sh, &c0, lib, NULL, 0u);
    bs_cpso_id pso_rgb = tc->sv->submit_cpso(tc->sh, &c1, lib, NULL, 0u);
    bs_cpso_id pso_lod = tc->sv->submit_cpso(tc->sh, &c2, lib, NULL, 0u);
    tc->sv->flush_compiles(tc->sh);
    CHECK(tc->sv->is_cpso_ready(tc->sh, pso_std) == 1 && tc->sv->is_cpso_ready(tc->sh, pso_lod) == 1,
          "T90 CPSOs not ready");

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    core_test_enc_bind_tex(tc, enc, 0u, stb0);
    core_test_enc_bind_tex(tc, enc, 1u, stb1);
    core_test_enc_bind_tex(tc, enc, 2u, stb2);
    core_test_enc_bind_tex(tc, enc, 3u, stb3);
    core_test_enc_bind_buf(tc, enc, 0u, out_std.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, pso_std, 1u, 1u, 1u, 1u, 1u, 1u);
    if (has_rgb_tb) {
        core_test_enc_bind_tex(tc, enc, 0u, tb8);
        core_test_enc_bind_tex(tc, enc, 1u, tb16);
        core_test_enc_bind_tex(tc, enc, 2u, tb32u);
        core_test_enc_bind_tex(tc, enc, 3u, tb32f);
        core_test_enc_bind_buf(tc, enc, 0u, out_rgb.buf_id, 0u);
        core_test_enc_dispatch(tc, enc, pso_rgb, 1u, 1u, 1u, 1u, 1u, 1u);
    }
    core_test_enc_bind_tex(tc, enc, 0u, v_base);
    core_test_enc_bind_tex(tc, enc, 1u, v_clmp);
    core_test_enc_bind_tex(tc, enc, 2u, v_frac);
    core_test_enc_bind_buf(tc, enc, 0u, vp_arg, 0u);
    core_test_enc_bind_buf(tc, enc, 1u, out_lod.buf_id, 0u);
    core_test_enc_bind_smp(tc, enc, 0u, smp);
    core_test_enc_dispatch(tc, enc, pso_lod, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 400ull);
    CHECK(tc->yv->wait_frame(tc->sync, 400ull, 5000u) == BS_CORE_OK, "T90 wait_frame failed");

    uint32_t s[16] = {}, r[16] = {}, l[16] = {};
    CHECK(core_test_buf_read(&out_std, 0u, s, sizeof(s)) == 1 &&
          core_test_buf_read(&out_lod, 0u, l, sizeof(l)) == 1, "read T90 bufs failed");
    CHECK(s[0] == 12u && s[1] == 34u && s[2] == 56u && s[3] == 255u &&
          s[4] == 30u && s[5] == 60u && s[6] == 90u && s[7] == 255u &&
          s[8] == 0x12345678u && s[9] == 25u && s[10] == 50u && s[11] == 75u,
          "std texbuf mismatch");
    CHECK(l[0] == 255u && l[1] == 0u && l[2] == 0u && l[3] == 255u, "minLOD=0 expected red");
    if (has_rgb_tb) {
        CHECK(core_test_buf_read(&out_rgb, 0u, r, sizeof(r)) == 1, "read out_rgb failed");
        CHECK(r[0] == 51u && r[1] == 102u && r[2] == 204u && r[3] == 255u &&
              r[4] == 25u && r[5] == 50u && r[6] == 75u && r[7] == 100u &&
              r[8] == 111u && r[9] == 222u && r[10] == 333u && r[11] == 1u &&
              r[12] == 15u && r[13] == 45u && r[14] == 85u && r[15] == 100u, "RGB texbuf mismatch");
    }
    if (has_minlod) {
        CHECK(l[4] == 0u && l[5] == 0u && l[6] == 255u && l[7] == 255u &&
              l[8] == 0u && abs((int)l[9] - 128) <= 2 && abs((int)l[10] - 128) <= 2 &&
              l[12] == 0u && l[13] == 0u && l[14] == 255u && l[15] == 255u, "minLOD clamp mismatch");
    } else {
        CHECK(l[12] == 255u && l[13] == 0u && l[14] == 0u && l[15] == 255u, "pool minLOD=0 expected red");
    }

    tc->rv->destroy_view_pool(tc->res, vp, 400ull);
    tc->rv->destroy_smp(tc->res, smp, 400ull);
    tc->yv->poll_done(tc->sync);
    printf("  [PASS] T90_METAL4_1_RGB_TEXBUF_AND_MIN_LOD_GPU (Apple%u: metal4_1=1 rgb_tb=%d min_lod=%d std_tb=exact)\n",
           caps.gpu_family, has_rgb_tb, has_minlod);
    return 0;
}

/* ============================================================================
 * T91: Flexible Color Attachment Mapping & Zero-Lookup bs_pso_id TBDR Bits
 * ============================================================================ */
static int test_shot91_flex_color_map_and_pso_tbdr_bits_gpu(core_test_ctx_t *tc) {
    printf("[T91] Flexible Color Attachment Mapping & Zero-Lookup bs_pso_id TBDR Bits...\n");
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "T91 submit_lib failed");

    bs_core_pso_desc_t d_op = {};
    snprintf(d_op.vs_entry, sizeof(d_op.vs_entry), "aq_vs");
    snprintf(d_op.fs_entry, sizeof(d_op.fs_entry), "fs_cam_id");
    d_op.color_format = BS_CORE_FMT_RGBA8_UNORM; d_op.sample_count = 1u;
    d_op.pso_flags    = BS_CORE_PSO_FLAG_FS_DEPTH_OUT;
    bs_core_pso_desc_t d_dc = d_op; d_dc.pso_flags = BS_CORE_PSO_FLAG_FS_DISCARD;
    bs_core_pso_desc_t d_bl = d_op; d_bl.pso_flags = BS_CORE_PSO_FLAG_FS_DISCARD; d_bl.blend_enable = 1u;
    bs_core_pso_desc_t d_eb = d_op; d_eb.pso_flags = 0u; d_eb.extra_color_count = 1u;
    d_eb.extra_color_formats[0] = 115u; d_eb.extra_blend_enable[0] = 1u;
    bs_core_pso_desc_t d_nr = d_op;
    snprintf(d_nr.vs_entry, sizeof(d_nr.vs_entry), "vs_norast");
    d_nr.fs_entry[0] = '\0'; d_nr.pso_flags = BS_CORE_PSO_FLAG_RASTER_DISCARD;

    bs_core_pso_desc_t d_fx = {};
    snprintf(d_fx.vs_entry, sizeof(d_fx.vs_entry), "aq_vs");
    snprintf(d_fx.fs_entry, sizeof(d_fx.fs_entry), "fs_cam_mrt");
    d_fx.color_format = 115u; d_fx.extra_color_count = 1u;
    d_fx.extra_color_formats[0] = BS_CORE_FMT_RGBA8_UNORM; d_fx.sample_count = 1u;
    d_fx.pso_flags = BS_CORE_PSO_FLAG_FLEX_COLOR_MAP;

    bs_core_pso_desc_t d_id = d_op;
    d_id.pso_flags = 0u; d_id.extra_color_count = 1u;
    d_id.extra_color_formats[0] = 115u; d_id.extra_write_mask[0] = 0x10u;

    bs_core_mesh_pso_desc_t d_ms = {};
    snprintf(d_ms.mesh_entry, sizeof(d_ms.mesh_entry), "mesh_cam");
    snprintf(d_ms.fs_entry,   sizeof(d_ms.fs_entry),   "fs_cam_mrt");
    d_ms.color_format = 115u; d_ms.extra_color_count = 1u;
    d_ms.extra_color_formats[0] = BS_CORE_FMT_RGBA8_UNORM; d_ms.sample_count = 1u;
    d_ms.pso_flags = BS_CORE_PSO_FLAG_FLEX_COLOR_MAP;

    bs_pso_id p_op = tc->sv->submit_pso(tc->sh, &d_op, lib, lib, NULL, 0u, NULL, 0u);
    bs_pso_id p_dc = tc->sv->submit_pso(tc->sh, &d_dc, lib, lib, NULL, 0u, NULL, 0u);
    bs_pso_id p_bl = tc->sv->submit_pso(tc->sh, &d_bl, lib, lib, NULL, 0u, NULL, 0u);
    bs_pso_id p_eb = tc->sv->submit_pso(tc->sh, &d_eb, lib, lib, NULL, 0u, NULL, 0u);
    bs_pso_id p_nr = tc->sv->submit_pso(tc->sh, &d_nr, lib, lib, NULL, 0u, NULL, 0u);
    bs_pso_id p_fx = tc->sv->submit_pso(tc->sh, &d_fx, lib, lib, NULL, 0u, NULL, 0u);
    bs_pso_id p_id = tc->sv->submit_pso(tc->sh, &d_id, lib, lib, NULL, 0u, NULL, 0u);
    bs_pso_id p_ms = tc->sv->submit_mesh_pso(tc->sh, &d_ms, (bs_lib_id){0}, lib, lib, NULL, 0u, NULL, 0u, NULL, 0u);

    /* Verify zero-lookup TBDR lane/meta BEFORE flush_compiles */
    CHECK(BS_PSO_ID_TBDR_LANE(p_op) == BS_PSO_TBDR_LANE_OPAQUE &&
          BS_PSO_ID_TBDR_META(p_op) == (BS_PSO_TBDR_LANE_OPAQUE | BS_PSO_TBDR_FLAG_DEPTH_WR), "p_op meta");
    CHECK(BS_PSO_ID_TBDR_LANE(p_dc) == BS_PSO_TBDR_LANE_DISCARD &&
          BS_PSO_ID_TBDR_META(p_dc) == (BS_PSO_TBDR_LANE_DISCARD | BS_PSO_TBDR_FLAG_DISCARD), "p_dc meta");
    CHECK(BS_PSO_ID_TBDR_LANE(p_bl) == BS_PSO_TBDR_LANE_BLENDED &&
          BS_PSO_ID_TBDR_META(p_bl) == (BS_PSO_TBDR_LANE_BLENDED | BS_PSO_TBDR_FLAG_BLENDED | BS_PSO_TBDR_FLAG_DISCARD), "p_bl meta");
    CHECK(BS_PSO_ID_TBDR_LANE(p_eb) == BS_PSO_TBDR_LANE_BLENDED &&
          BS_PSO_ID_TBDR_META(p_eb) == (BS_PSO_TBDR_LANE_BLENDED | BS_PSO_TBDR_FLAG_BLENDED), "p_eb meta");
    CHECK(BS_PSO_ID_TBDR_LANE(p_nr) == BS_PSO_TBDR_LANE_SPECIAL &&
          BS_PSO_ID_TBDR_META(p_nr) == (BS_PSO_TBDR_LANE_SPECIAL | BS_PSO_TBDR_FLAG_RAST_OFF), "p_nr meta");
    CHECK(BS_PSO_ID_TBDR_LANE(p_fx) == BS_PSO_TBDR_LANE_OPAQUE &&
          BS_PSO_ID_TBDR_META(p_fx) == (BS_PSO_TBDR_LANE_OPAQUE | BS_PSO_TBDR_FLAG_FLEX_MAP), "p_fx meta");
    CHECK(BS_PSO_ID_TBDR_META(p_id) == BS_PSO_TBDR_LANE_OPAQUE, "p_id meta");
    CHECK(BS_PSO_ID_TBDR_LANE(p_ms) == BS_PSO_TBDR_LANE_OPAQUE &&
          BS_PSO_ID_TBDR_META(p_ms) == (BS_PSO_TBDR_LANE_OPAQUE | BS_PSO_TBDR_FLAG_FLEX_MAP | BS_PSO_TBDR_FLAG_MESH), "p_ms meta");

    tc->sv->flush_compiles(tc->sh);
    int r_op = tc->sv->is_pso_ready(tc->sh, p_op), r_dc = tc->sv->is_pso_ready(tc->sh, p_dc);
    int r_bl = tc->sv->is_pso_ready(tc->sh, p_bl), r_eb = tc->sv->is_pso_ready(tc->sh, p_eb);
    int r_nr = tc->sv->is_pso_ready(tc->sh, p_nr), r_fx = tc->sv->is_pso_ready(tc->sh, p_fx);
    int r_id = tc->sv->is_pso_ready(tc->sh, p_id), r_ms = tc->sv->is_pso_ready(tc->sh, p_ms);
    if (!(r_op && r_dc && r_bl && r_eb && r_nr && r_fx && r_id && r_ms)) {
        fprintf(stderr, "  [T91] ready: op=%d dc=%d bl=%d eb=%d nr=%d fx=%d id=%d ms=%d\n",
                r_op, r_dc, r_bl, r_eb, r_nr, r_fx, r_id, r_ms);
    }
    CHECK(r_op && r_dc && r_bl && r_eb && r_nr && r_fx && r_id && r_ms,
          "T91 PSOs not ready after flush");

    bs_core_texture_desc_t td0 = {};
    td0.width = 16u; td0.height = 16u; td0.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    td0.mip_levels = 1u; td0.sample_count = 1u; td0.usage_flags = 1u | 2u;
    bs_core_texture_desc_t td1 = td0; td1.pixel_format = 115u;
    bs_tex_id tex0 = tc->mv->create_tex(tc->res, &td0); /* phys 0 = RGBA8 */
    bs_tex_id tex1 = tc->mv->create_tex(tc->res, &td1); /* phys 1 = RGBA16F */
    CHECK(BS_TEX_ID_IS_VALID(tex0) && BS_TEX_ID_IS_VALID(tex1), "T91 create RTs failed");

    bs_core_pass_desc_t pd = {};
    pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
    pd.extra_color_count = 1u;
    pd.extra_colors[0].load_action = BS_CORE_LOAD_CLEAR; pd.extra_colors[0].store_action = BS_CORE_STORE_STORE;
    bs_core_pass_ext_t ext = {};
    ext.support_color_attachment_map = 1u;
    bs_core_cmd_pass_ids_t pids = {};
    pids.color_id = tex0; pids.extra_ids[0] = tex1;
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    const uint8_t bad_map[2]  = { 1u, 8u };
    const uint8_t swap_map[2] = { 1u, 0u };

    /* Pass 1: under BS_NIBBLER_CAPTURE reject OOB map, then draw FLEX_COLOR_MAP PSO under {1, 0} */
    bs_core_set_nibbler_mode(tc->core, BS_NIBBLER_CAPTURE);
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    bs_core_enc_receipts_t r0 = {}, r1 = {}, r2 = {};
    tc->cv->enc_get_receipts(enc, &r0);
    tc->cv->enc_begin(enc);
    tc->cv->enc_begin_pass(enc, &pd, &ext, &pids);
    tc->cv->enc_set_color_attachment_map(enc, 2u, bad_map);
    tc->cv->enc_get_receipts(enc, &r1);
    CHECK(r1.contract_violations > r0.contract_violations &&
          (r1.applied_state_mask & BS_CORE_REC_STATE_COLOR_MAP) == 0u, "OOB color map must fault");
    tc->cv->enc_set_color_attachment_map(enc, 2u, swap_map);
    tc->cv->enc_get_receipts(enc, &r1);
    CHECK((r1.applied_state_mask & BS_CORE_REC_STATE_COLOR_MAP) != 0u, "COLOR_MAP receipt missing");
    core_test_enc_set_pso(tc, enc, p_fx);
    tc->cv->enc_draw(enc, &dr);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    tc->cv->enc_get_receipts(enc, &r2);
    CHECK(r2.contract_violations == r1.contract_violations, "swapped FLEX_COLOR_MAP must have 0 pass_pso_mismatch");
    core_test_end_primary(tc, 401ull);
    CHECK(tc->yv->wait_frame(tc->sync, 401ull, 5000u) == BS_CORE_OK, "T91 pass1 wait failed");

    uint8_t  px0[16u * 16u * 4u] = {};
    uint16_t px1[16u * 16u * 4u] = {};
    CHECK(tc->cv->readback_texture(tc->cmd, tex0, 0u, 0u, 0u, 16u, 16u, 16u * 4u, px0, sizeof(px0)) == BS_CORE_OK &&
          tc->cv->readback_texture(tc->cmd, tex1, 0u, 0u, 0u, 16u, 16u, 16u * 8u, px1, sizeof(px1)) == BS_CORE_OK,
          "T91 pass1 readback failed");
    size_t mid = (8u * 16u + 8u) * 4u;
    CHECK(px0[mid + 0u] == 0u && px0[mid + 1u] == 255u && px0[mid + 2u] == 0u && px0[mid + 3u] == 255u,
          "T91 phys0 (RGBA8) must receive logical1 Green");
    CHECK(px1[mid + 0u] == 0x3C00u && px1[mid + 1u] == 0u && px1[mid + 2u] == 0u && px1[mid + 3u] == 0x3C00u,
          "T91 phys1 (RGBA16F) must receive logical0 Red");

    /* Pass 2: mixed FLEX + Identity in same pass (Identity ignores active swap map) + nil reset */
    pd.load_action = BS_CORE_LOAD_LOAD;
    pd.extra_colors[0].load_action = BS_CORE_LOAD_LOAD;
    tc->cv->enc_begin(enc);
    tc->cv->enc_begin_pass(enc, &pd, &ext, &pids);
    tc->cv->enc_set_color_attachment_map(enc, 2u, swap_map);
    core_test_enc_set_pso(tc, enc, p_id);
    tc->cv->enc_draw(enc, &dr);
    tc->cv->enc_set_color_attachment_map(enc, 0u, NULL);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 402ull);
    CHECK(tc->yv->wait_frame(tc->sync, 402ull, 5000u) == BS_CORE_OK, "T91 pass2 wait failed");
    CHECK(tc->cv->readback_texture(tc->cmd, tex0, 0u, 0u, 0u, 16u, 16u, 16u * 4u, px0, sizeof(px0)) == BS_CORE_OK &&
          tc->cv->readback_texture(tc->cmd, tex1, 0u, 0u, 0u, 16u, 16u, 16u * 8u, px1, sizeof(px1)) == BS_CORE_OK,
          "T91 pass2 readback failed");
    CHECK(px0[mid + 0u] == 0u && px0[mid + 1u] == 0u && px0[mid + 2u] == 255u && px0[mid + 3u] == 255u &&
          px1[mid + 0u] == 0x3C00u && px1[mid + 1u] == 0u && px1[mid + 2u] == 0u && px1[mid + 3u] == 0x3C00u,
          "T91 Identity PSO must ignore swap map and preserve phys1 Red");

    bs_core_set_nibbler_mode(tc->core, BS_NIBBLER_OFF);
    tc->sv->destroy_pso(tc->sh, p_op, 402ull); tc->sv->destroy_pso(tc->sh, p_dc, 402ull);
    tc->sv->destroy_pso(tc->sh, p_bl, 402ull); tc->sv->destroy_pso(tc->sh, p_eb, 402ull);
    tc->sv->destroy_pso(tc->sh, p_nr, 402ull); tc->sv->destroy_pso(tc->sh, p_fx, 402ull);
    tc->sv->destroy_pso(tc->sh, p_id, 402ull); tc->sv->destroy_pso(tc->sh, p_ms, 402ull);
    tc->mv->destroy_tex(tc->res, tex0, 402ull); tc->mv->destroy_tex(tc->res, tex1, 402ull);
    tc->sv->destroy_lib(tc->sh, lib, 402ull);
    tc->yv->poll_done(tc->sync);
    printf("  [PASS] T91_FLEX_COLOR_ATTACHMENT_MAP_AND_PSO_TBDR_BITS_GPU (8 TBDR bits + swapped MRT + mixed Identity)\n");
    return 0;
}

int main(void) {
    core_test_ctx_t tc;
    CHECK(core_test_init(&tc, NULL) == 1, "core_test_init failed");

    int rc = 0;
    rc |= test_shot80_offset_alloc_stress(&tc);
    if (rc == 0) rc |= test_shot80_placed_buffers_aliasing_gpu(&tc);
    if (rc == 0) rc |= test_shot80_placed_textures_aliasing_gpu(&tc);
    if (rc == 0) rc |= test_shot81_placement_sparse_gpu(&tc);
    if (rc == 0) rc |= test_shot81_view_pool_gpu(&tc);
    if (rc == 0) rc |= test_shot82_spec_const_and_log_gpu(&tc);
    if (rc == 0) rc |= test_shot83_binary_linking_and_stitching_gpu(&tc);
    if (rc == 0) rc |= test_shot84_occlusion_and_barriers_gpu(&tc);
    if (rc == 0) rc |= test_shot85_tbdr_tile_shader_gpu(&tc);
    if (rc == 0) rc |= test_shot86_multiview_vrs_and_samples_gpu(&tc);
    if (rc == 0) rc |= test_shot87_cross_queue_events_gpu(&tc);
    if (rc == 0) rc |= test_shot87_persistent_compute_queue_sync_gpu(&tc);
    if (rc == 0) rc |= test_shot87_residency_view_resize_churn_gpu(&tc);
    if (rc == 0) rc |= test_shot88_empty_tlas_and_blas_gpu(&tc);
    if (rc == 0) rc |= test_shot89_nibble128_contracts_and_receipts_gpu();
    if (rc == 0) rc |= test_air_only_library_rejection(&tc);
    if (rc == 0) rc |= test_shot90_metal4_1_rgb_texbuf_and_min_lod_gpu(&tc);
    if (rc == 0) rc |= test_shot91_flex_color_map_and_pso_tbdr_bits_gpu(&tc);
    core_test_destroy(&tc);

    if (rc == 0) {
        printf("=== test_bs_core_metal4_ext: ALL TESTS PASSED ===\n");
    }
    return rc;
}
