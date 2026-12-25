/*
 * Blacksmith/anvil/tests/test_bs_anvil_hardening.c
 * Kind 4A Anvil hardening regressions linked into test_bs_anvil_gpu:
 *   - Multi-writer + multi-reader seqlock stress (no livelock, zero torn reads)
 *   - Deferred color (>8) & depth (2nd) clear guards when enc == NULL + Nibbler fault
 *   - Stencil format bpp (253/255/260/261/262) & memoryless depth+stencil elision
 *   - P3b swap CLEARED flag transfer & incompatible cross-format bounce rejection
 *   - heap_pool_release_tex P3b slot cleanup & mismatched polish/polish_vt rejection
 */
#include "bs_anvil.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_nibbler.h"
#include "bs_core_command_contract.h"
#include "bs_core_memory_contract.h"

#include <string.h>

#define T22_SLOT_A 10u
#define T22_SLOT_B 20u
#define T22_GEN_A  100u
#define T22_GEN_B  200u
#define T22_TID_A  0x1111000000000001ull
#define T22_TID_B  0x2222000000000002ull

typedef struct t22_reader_ctx {
    bs_anvil_t  *anvil;
    volatile int stop;
    uint64_t     torn_reads;
    uint64_t     total_reads;
} t22_reader_ctx_t;

typedef struct t22_writer_ctx {
    bs_anvil_t        *anvil;
    bs_core_cmd_enc_t *enc;
    uint32_t           iters;
    uint32_t           worker_id;
    uint32_t           swaps_ok;
} t22_writer_ctx_t;

static void t22_reader_fn(void *arg) {
    t22_reader_ctx_t *c = (t22_reader_ctx_t *)arg;
    while (!__atomic_load_n(&c->stop, __ATOMIC_ACQUIRE)) {
        uint32_t ps = 0u, pg = 0u;
        bs_tex_id tid = { 0ull };
        bs_anvil_resolve_tex(c->anvil, T22_SLOT_A, T22_GEN_A, &ps, &pg, &tid);
        int ok_a = (ps == T22_SLOT_A && pg == T22_GEN_A && tid.raw == T22_TID_A);
        int ok_b = (ps == T22_SLOT_B && pg == T22_GEN_B && tid.raw == T22_TID_B);
        if (!ok_a && !ok_b) c->torn_reads++;
        c->total_reads++;
    }
}

static void t22_writer_fn(void *arg) {
    t22_writer_ctx_t *w = (t22_writer_ctx_t *)arg;
    for (uint32_t i = 0u; i < w->iters; i++) {
        uint32_t src = ((i + w->worker_id) & 1u) ? T22_SLOT_B : T22_SLOT_A;
        uint32_t dst = ((i + w->worker_id) & 1u) ? T22_SLOT_A : T22_SLOT_B;
        bs_anvil_mark_tex_cleared(w->anvil, src);
        if (bs_anvil_copy_tex(w->anvil, w->enc, src, 1u, 0u, dst, 1u, 0u, 64u, 64u, 0u, 0) == 1) {
            w->swaps_ok++;
        }
    }
}

static void t22_nib_cb(void *ctx, const bs_nibbler_event_t *ev) {
    uint32_t *hits = (uint32_t *)ctx;
    if (!hits || !ev || !ev->domain || !ev->reason) return;
    if (strcmp(ev->domain, "engine.rg") == 0 && strcmp(ev->reason, "rg_clear_queue_full") == 0) {
        (*hits)++;
    }
}

static int t22_multiwriter_stress(bs_anvil_t *a, bs_core_cmd_enc_t *enc) {
    bs_anvil_register_tex(a, T22_SLOT_A, T22_GEN_A, (bs_tex_id){ T22_TID_A },
                          64u, 64u, 80u, 1u, 1u, BS_ANVIL_TEX_VALID);
    bs_anvil_register_tex(a, T22_SLOT_B, T22_GEN_B, (bs_tex_id){ T22_TID_B },
                          64u, 64u, 80u, 1u, 1u, BS_ANVIL_TEX_VALID);
    t22_reader_ctx_t r0 = { a, 0, 0ull, 0ull };
    t22_reader_ctx_t r1 = { a, 0, 0ull, 0ull };
    t22_writer_ctx_t w0 = { a, enc, 50000u, 0u, 0u };
    t22_writer_ctx_t w1 = { a, enc, 50000u, 1u, 0u };
    bs_os_thread_t *tr0 = bs_os_thread_spawn(t22_reader_fn, &r0);
    bs_os_thread_t *tr1 = bs_os_thread_spawn(t22_reader_fn, &r1);
    bs_os_thread_t *tw0 = bs_os_thread_spawn(t22_writer_fn, &w0);
    bs_os_thread_t *tw1 = bs_os_thread_spawn(t22_writer_fn, &w1);
    bs_os_thread_join(tw0);
    bs_os_thread_join(tw1);
    __atomic_store_n(&r0.stop, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&r1.stop, 1, __ATOMIC_RELEASE);
    bs_os_thread_join(tr0);
    bs_os_thread_join(tr1);
    return (r0.torn_reads == 0ull && r1.torn_reads == 0ull &&
            r0.total_reads > 0ull && r1.total_reads > 0ull &&
            (w0.swaps_ok + w1.swaps_ok) >= 10000u);
}

static int t22_clear_bounds_check(bs_anvil_t *a, bs_nibbler_t *nib, const uint32_t *clr_faults) {
    int ok = 1;
    bs_anvil_stream_t *st = bs_anvil_stream_create(a);
    if (!st) return 0;
    const float rgba[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
    for (uint32_t i = 0u; i < BS_ANVIL_MAX_PEND_CLR; i++) {
        bs_anvil_stream_defer_clear(st, NULL, 100u + i, 1u, (bs_tex_id){ 100u + i }, rgba);
    }
    bs_anvil_stream_defer_clear(st, NULL, 199u, 1u, (bs_tex_id){ 199u }, rgba);
    if (bs_anvil_stream_pending_color_count(st) != BS_ANVIL_MAX_PEND_CLR) ok = 0;
    bs_anvil_stream_defer_depth_clear(st, NULL, 200u, 1u, (bs_tex_id){ 200u }, 0.25f, 0x100u);
    bs_anvil_stream_defer_depth_clear(st, NULL, 201u, 1u, (bs_tex_id){ 201u }, 0.75f, 0x100u);
    uint32_t dslot = 0u, spack = 0u;
    float dval = 0.0f;
    bs_nibbler_flush(nib);
    if (!bs_anvil_stream_pending_depth_info(st, &dslot) || dslot != 200u ||
        !bs_anvil_stream_consume_depth_clear(st, 200u, &dval, &spack) ||
        dval != 0.25f || spack != 0x100u || !clr_faults || *clr_faults < 2u) ok = 0;
    bs_anvil_stream_destroy(st);
    return ok;
}

static int t22_stencil_p3b_heap_check(bs_anvil_t *a, bs_core_cmd_enc_t *enc) {
    int ok = 1;
    if (bs_anvil_fmt_bpp(253u) != 1u || bs_anvil_fmt_bpp(255u) != 4u ||
        bs_anvil_fmt_bpp(260u) != 8u || bs_anvil_fmt_bpp(261u) != 8u || bs_anvil_fmt_bpp(262u) != 4u) ok = 0;
    bs_core_pass_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.depth_tex_slot = 77u;
    pd.depth_load_action = BS_CORE_LOAD_LOAD | (BS_CORE_LOAD_LOAD << 4) | BS_CORE_DS_LOAD_STENCIL_VALID;
    pd.depth_store_action = BS_CORE_STORE_STORE | (BS_CORE_STORE_STORE << 4) | BS_CORE_DS_LOAD_STENCIL_VALID;
    bs_anvil_register_tex(a, 77u, 1u, (bs_tex_id){ 0x7700000001ull }, 64u, 64u, 260u, 1u, 1u, BS_ANVIL_TEX_MEMORYLESS);
    bs_anvil_optimize_pass_ops(a, &pd, 0u, 77u, NULL, 0, 0, 0, 0u);
    if ((pd.depth_load_action & 3u) != BS_CORE_LOAD_DONT_CARE ||
        ((pd.depth_load_action >> 4) & 3u) != BS_CORE_LOAD_DONT_CARE ||
        (pd.depth_store_action & 3u) != BS_CORE_STORE_DONT_CARE ||
        ((pd.depth_store_action >> 4) & 3u) != BS_CORE_STORE_DONT_CARE) ok = 0;

    bs_anvil_register_tex(a, 80u, 1u, (bs_tex_id){ 0x8000000001ull }, 32u, 32u, 80u, 1u, 1u, 0u);
    bs_anvil_register_tex(a, 81u, 1u, (bs_tex_id){ 0x8100000001ull }, 32u, 32u, 80u, 1u, 1u, 0u);
    bs_anvil_mark_tex_cleared(a, 80u);
    if (bs_anvil_copy_tex(a, enc, 80u, 1u, 0u, 81u, 1u, 0u, 32u, 32u, 0u, 0) != 1) ok = 0;
    bs_anvil_tex_info_t i80, i81;
    if (!bs_anvil_get_tex_info(a, 80u, &i80) || !bs_anvil_get_tex_info(a, 81u, &i81) ||
        (i80.flags & BS_ANVIL_TEX_CLEARED) != 0u || (i81.flags & BS_ANVIL_TEX_CLEARED) == 0u) ok = 0;

    bs_anvil_register_tex(a, 82u, 1u, (bs_tex_id){ 0x8200000001ull }, 16u, 16u, 70u, 1u, 1u, 0u);
    bs_anvil_register_tex(a, 83u, 1u, (bs_tex_id){ 0x8300000001ull }, 16u, 16u, 115u, 1u, 1u, 0u);
    if (bs_anvil_copy_tex(a, enc, 82u, 1u, 0u, 83u, 1u, 0u, 16u, 16u, 0u, 1) != 0) ok = 0;

    if (bs_anvil_heap_pool_init(a, 2ull * 1024ull * 1024ull, BS_CORE_HEAP_STORAGE_PRIVATE) != BS_ANVIL_OK) ok = 0;
    bs_core_texture_desc_t htd;
    (void)bs_mem_zero(NULL, &htd, sizeof(htd));
    htd.slot = 85u; htd.gen = 1u; htd.width = 32u; htd.height = 32u;
    htd.pixel_format = BS_CORE_FMT_RGBA8_UNORM; htd.mip_levels = 1u; htd.sample_count = 1u;
    htd.usage_flags = 1u | 2u;
    bs_tex_id htid = { 0ull };
    bs_core_heap_alloc_t ha;
    (void)bs_mem_zero(NULL, &ha, sizeof(ha));
    bs_anvil_tex_info_t i85;
    if (bs_anvil_heap_pool_alloc_tex(a, &htd, &htid, &ha) != BS_ANVIL_OK ||
        !bs_anvil_get_tex_info(a, 85u, &i85) ||
        bs_anvil_heap_pool_release_tex(a, htid, &ha) != BS_ANVIL_OK ||
        bs_anvil_get_tex_info(a, 85u, &i85) != 0) ok = 0;
    return ok;
}

int test_bs_anvil_run_t22_hardening(const bs_anvil_deps_t *deps, bs_core_cmd_enc_t *enc) {
    int ok = 1;
    uint32_t clr_faults = 0u;
    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(NULL, &nd, sizeof(nd));
    nd.initial_mode = BS_NIBBLER_CAPTURE;
    nd.disable_log  = 1;
    nd.cb           = t22_nib_cb;
    nd.cb_ctx       = &clr_faults;
    bs_nibbler_t *nib = bs_nibbler_create(&nd);
    if (!nib) return 0;
    bs_anvil_deps_t d = *deps;
    d.nibbler = nib;

    bs_anvil_deps_t bad = d;
    bad.polish_vt = NULL;
    if (bad.polish != NULL && bs_anvil_create(&bad, NULL) != NULL) ok = 0;

    bs_anvil_t *a = bs_anvil_create(&d, NULL);
    if (!a) { bs_nibbler_destroy(nib); return 0; }
    if (!t22_multiwriter_stress(a, enc)) ok = 0;
    if (!t22_clear_bounds_check(a, nib, &clr_faults)) ok = 0;
    if (!t22_stencil_p3b_heap_check(a, enc)) ok = 0;
    bs_anvil_destroy(a, 0ull);
    bs_nibbler_destroy(nib);
    return ok;
}
