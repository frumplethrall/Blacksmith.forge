/*
 * Blacksmith/tongs/tests/test_bs_tongs_gpu.c
 * Real Metal 4 GPU + core_memory_contract + core_command_contract + forge_binding verification:
 *   T1: bs_tongs_write_batch chunks >64 entries cleanly into an Option A UMA bs_buf_id
 *   T2: bs_tongs_table_create (GUARD_FILL) allocates via core_memory_contract & guard-fills entries
 *   T3: bs_tongs_table_bind binds at byte offset 64 on real Metal 4 GPU compute dispatch
 *   T4: Tier-2 Argument Buffer Layout Planner (alignment, combined, inline, bindless, size table, overflow)
 *   T5: Static descriptor heap alloc, deferred free/reclaim, coalescing, double-free & Nibbler faults
 *   T6: Per-recording-stream [A4] disjoint ring slicing (4 parallel streams), independent wrap & pass cache
 *   T7: Per-stream batched writer (inline bytes, self-ref SSBO size table, real UMA flush)
 *   T8: bs_tongs_init_gpu allocates UMA heap bs_buf_id & guard-fills [0..static_reserve_bytes)
 *   T9: forge_binding direct zero-wrapper doorway (bs_forge_binding_resolve_v1 pointer equality)
 */
#include "bs_tongs.h"
#include "bs_forge_binding_contract.h"
#include "bs_core.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_nibbler.h"
#include "bs_core_command_contract.h"
#include "bs_core_display_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_shader_contract.h"
#include "bs_core_sync_contract.h"

#include <stdio.h>
#include <string.h>

typedef struct tongs_nib_obs {
    uint32_t saw_static_full;
    uint32_t saw_ring_wrap;
} tongs_nib_obs_t;

static void tongs_nib_obs_cb(void *ctx, const bs_nibbler_event_t *ev) {
    tongs_nib_obs_t *o = (tongs_nib_obs_t *)ctx;
    if (!o || !ev || !ev->domain || strcmp(ev->domain, "engine.desc") != 0 || !ev->reason || !ev->op) {
        return;
    }
    if (strcmp(ev->reason, "desc_static_full") == 0 &&
        strcmp(ev->op, "bs_tongs_alloc_static") == 0) {
        o->saw_static_full++;
    }
    if (strcmp(ev->reason, "desc_ring_wrap") == 0 &&
        strcmp(ev->op, "bs_tongs_stream_alloc") == 0) {
        o->saw_ring_wrap++;
    }
}

typedef struct tongs_t10_arg {
    bs_tongs_stream_t *s;
    uint32_t           tid;
    int                ok;
    uint64_t           chk;
} tongs_t10_arg_t;

static void tongs_t10_worker(void *arg) {
    tongs_t10_arg_t *a = (tongs_t10_arg_t *)arg;
    int ok = 1;
    uint64_t chk = 0ull;
    for (uint32_t it = 0u; it < 25000u; it++) {
        uint32_t k = it & 127u;
        bs_tongs_pass_key_t hitk = { 0x1000ull + k, k * 131ull, 1u, k & 3u, 1u, 1u, 1u, { 0u } };
        bs_tongs_pass_key_t missk = { 0x99999ull + k, 7ull, 1u, 0u, 1u, 1u, 1u, { 0u } };
        uint32_t out_off = 0u, alloc_off = 0u;
        int h = bs_tongs_stream_pass_cache_lookup(a->s, &hitk, &out_off);
        int m = bs_tongs_stream_pass_cache_lookup(a->s, &missk, &out_off);
        if (h != 1 || m != 0) ok = 0;
        if (bs_tongs_stream_alloc(a->s, 32u, &alloc_off, NULL, NULL) != BS_TONGS_OK) ok = 0;
        chk += out_off + alloc_off;
    }
    a->ok  = ok;
    a->chk = chk;
}

static int run_t11_tongs_hardening(const bs_tongs_deps_t *deps, bs_tongs_t *tongs) {
    int ok = 1;
    /* 1. Writer without writer_begin fails cleanly even past 64 pushes */
    bs_tongs_stream_t *su = bs_tongs_stream_create(tongs);
    bs_tongs_entry_t e = { BS_TONGS_KIND_RAW_U64, 0u, 0ull, 7ull, 0u, 0u };
    for (uint32_t i = 0u; i < 70u; i++) {
        if (bs_tongs_stream_writer_push(su, &e) != BS_TONGS_ERR_INVALID) ok = 0;
    }
    if (bs_tongs_stream_writer_flush(su) != BS_TONGS_ERR_INVALID) ok = 0;
    bs_tongs_stream_destroy(su);

    /* 2. Deferred double-free rejected and never produces overlapping live offsets */
    bs_tongs_cfg_t scfg = { 128u, 1024u, 256u, 2u };
    bs_tongs_t *st = bs_tongs_create(deps, &scfg);
    uint32_t oa = 0u, ob = 0u, oc = 0u, od = 0u;
    if (!st || bs_tongs_alloc_static(st, 256u, &oa) != BS_TONGS_OK ||
        bs_tongs_alloc_static(st, 256u, &ob) != BS_TONGS_OK ||
        bs_tongs_free_static(st, ob, 256u, 5ull) != BS_TONGS_OK ||
        bs_tongs_free_static(st, ob, 256u, 5ull) != BS_TONGS_ERR_INVALID ||
        bs_tongs_free_static(st, ob, 256u, 0ull) != BS_TONGS_ERR_INVALID ||
        bs_tongs_reclaim_static(st, 5ull) != 256u ||
        bs_tongs_alloc_static(st, 256u, &oc) != BS_TONGS_OK ||
        bs_tongs_alloc_static(st, 256u, &od) != BS_TONGS_OK || oc == od) {
        ok = 0;
    }

    /* 3. Out-of-order destroy frees stream back to original host_mem; zero-cap stream_begin fails cleanly */
    bs_tongs_stream_t *so = bs_tongs_stream_create(st);
    if (!so || bs_tongs_stream_begin(so, 0u, 0u, 32u) != 0u ||
        bs_tongs_stream_cap_bytes(so) != 0u) {
        ok = 0;
    }
    bs_tongs_destroy(st, 0ull);
    bs_tongs_stream_destroy(so);

    /* 4. Layout wraparound, invalid kind, oversized size-table, and Core error translation */
    bs_tongs_binding_decl_t wrap_d[2] = {
        { BS_TONGS_DECL_RESOURCE, 2u, 0u },
        { BS_TONGS_DECL_RESOURCE, UINT32_MAX, 0u },
    };
    bs_tongs_slot_out_t sl[2];
    bs_tongs_layout_plan_t pl;
    (void)bs_tongs_plan_layout(wrap_d, 2u, sl, &pl);
    if (pl.fits_argbuf != 0u) ok = 0;
    bs_tongs_binding_decl_t badk = { 99u, 1u, 0u };
    (void)bs_tongs_plan_layout(&badk, 1u, sl, &pl);
    if (pl.fits_argbuf != 0u) ok = 0;
    bs_tongs_binding_decl_t bigsz = {
        BS_TONGS_DECL_RESOURCE, BS_TONGS_MAX_SIZE_TBL_SLOTS + 1u, BS_TONGS_DECL_FLAG_NEEDS_SIZE_TABLE
    };
    (void)bs_tongs_plan_layout(&bigsz, 1u, sl, &pl);
    if (pl.fits_argbuf != 0u) ok = 0;
    if (bs_tongs_write_batch(tongs, (bs_buf_id){ 0xDEAD000100000001ull }, &e, 1u) != BS_TONGS_ERR_INVALID) {
        ok = 0;
    }

    /* 5. Pass-cache in-place update works when full (128 entries) */
    bs_tongs_stream_t *sc = bs_tongs_stream_create(tongs);
    (void)bs_tongs_stream_begin(sc, 0u, 0u, 1u);
    bs_tongs_stream_pass_cache_begin(sc);
    for (uint32_t k = 0u; k < 128u; k++) {
        bs_tongs_pass_key_t pk = { 0x5000ull + k, 0ull, 1u, 0u, 0u, 1u, 1u, { 0u } };
        bs_tongs_stream_pass_cache_insert(sc, &pk, 64u + k * 16u);
    }
    bs_tongs_pass_key_t updk = { 0x5000ull + 7u, 0ull, 1u, 0u, 0u, 1u, 1u, { 0u } };
    bs_tongs_stream_pass_cache_insert(sc, &updk, 9999u);
    uint32_t got_off = 0u;
    if (bs_tongs_stream_pass_cache_lookup(sc, &updk, &got_off) != 1 || got_off != 9999u) ok = 0;
    bs_tongs_stream_destroy(sc);

    if (!ok) {
        fprintf(stderr, "[FAIL] T11_TONGS_HARDENING\n");
        return 1;
    }
    printf("[PASS] T11_TONGS_HARDENING: writer bounds, deferred double-free, layout wrap, err translation & full-cache update exact\n");
    return 0;
}

extern const uint8_t *test_bs_tongs_read_tbl_air_bytes(void);
extern uint32_t       test_bs_tongs_read_tbl_air_len(void);

int main(void) {
    int fails = 0;

    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    bs_core_t *core = bs_core_create(&ci);
    if (!core) {
        fprintf(stderr, "[FAIL] bs_core_create failed\n");
        return 1;
    }
    bs_core_res_t     *res  = bs_core_get_res_lane(core);
    bs_core_shader_t  *sh   = bs_core_get_shader_lane(core);
    bs_core_cmd_t     *cmd  = bs_core_get_cmd_lane(core);
    bs_core_display_t *disp = bs_core_get_display_lane(core);
    bs_core_sync_t    *sync = bs_core_get_sync_lane(core);
    const bs_core_memory_contract_v1_t  *mvt = bs_core_memory_get_contract_v1();
    const bs_core_shader_contract_v1_t  *svt = bs_core_shader_get_contract_v1();
    const bs_core_cmd_contract_v1_t     *cvt = bs_core_cmd_get_contract_v1();
    const bs_core_display_contract_v1_t *dvt = bs_core_display_get_contract_v1();
    const bs_core_sync_contract_v1_t    *yvt = bs_core_sync_get_contract_v1();

    tongs_nib_obs_t obs = { 0u, 0u };
    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(NULL, &nd, sizeof(nd));
    nd.initial_mode = BS_NIBBLER_CAPTURE;
    nd.disable_log  = 1u;
    nd.cb           = tongs_nib_obs_cb;
    nd.cb_ctx       = &obs;
    bs_nibbler_t *nib = bs_nibbler_create(&nd);

    bs_mem_t *hm = bs_mem_host_ctx_create();
    bs_tongs_deps_t deps = { res, mvt, cmd, cvt, nib, hm };
    bs_tongs_cfg_t  cfg  = { 128u, 1024u, 2048u, 3u };
    bs_tongs_t *tongs = bs_tongs_create(&deps, &cfg);
    if (!tongs) {
        fprintf(stderr, "[FAIL] bs_tongs_create failed\n");
        bs_nibbler_destroy(nib);
        bs_core_destroy(core);
        return 1;
    }

    /* T1: Batched write of 100 entries (>64 -> chunked into Option A UMA bs_buf_id) */
    {
        bs_buf_id b1 = mvt->create_buf(res, 1024ull, NULL, 0u);
        bs_tongs_entry_t ents[100];
        (void)bs_mem_zero(NULL, ents, sizeof(ents));
        for (uint32_t i = 0u; i < 100u; i++) {
            ents[i].byte_offset = i * 8u;
            ents[i].kind        = BS_TONGS_KIND_RAW_U64;
            ents[i].extra_u64   = (uint64_t)(i + 1u);
        }
        int rc1 = bs_tongs_write_batch(tongs, b1, ents, 100u);
        bs_core_res_meta_t meta;
        int ok1 = (BS_BUF_ID_IS_VALID(b1) && rc1 == BS_TONGS_OK &&
                   mvt->get_buf_meta(res, b1, &meta) &&
                   meta.cpu_ptr != NULL && meta.byte_len >= 800ull);
        const uint64_t *q = (const uint64_t *)meta.cpu_ptr;
        for (uint32_t i = 0u; ok1 && i < 100u; i++) {
            if (q[i] != (uint64_t)(i + 1u)) ok1 = 0;
        }
        mvt->destroy_buf(res, b1, 0ull);
        if (!ok1) {
            fprintf(stderr, "[FAIL] T1_TONGS_WRITE_BATCH_GPU: rc=%d\n", rc1);
            fails++;
        } else {
            printf("[PASS] T1_TONGS_WRITE_BATCH_GPU: 100 entries chunked (>64) in Option A UMA buf\n");
        }
    }

    /* T2 + T3: Create 70-entry guard-filled ptr table + bind at offset 64 B on real GPU dispatch */
    {
        bs_buf_id tbl = { 0ull };
        int rc2 = bs_tongs_table_create(tongs, 70u, BS_TONGS_TABLE_FLAG_GUARD_FILL, &tbl);
        bs_core_res_meta_t tmeta;
        uint64_t guard = mvt->guard_buf_addr(res);
        int ok2 = (rc2 == BS_TONGS_OK && BS_BUF_ID_IS_VALID(tbl) &&
                   mvt->get_buf_meta(res, tbl, &tmeta) &&
                   tmeta.cpu_ptr != NULL && tmeta.byte_len >= 560ull);
        if (ok2) {
            const uint64_t *p = (const uint64_t *)tmeta.cpu_ptr;
            if (p[0] != guard || p[69] != guard || guard == 0ull) ok2 = 0;
        }
        if (!ok2) {
            fprintf(stderr, "[FAIL] T2_TONGS_TABLE_CREATE: rc=%d guard=%llx\n",
                    rc2, (unsigned long long)guard);
            fails++;
        } else {
            printf("[PASS] T2_TONGS_TABLE_CREATE: 70 entries (560 B) guard-filled via core_memory_contract\n");
        }

        uint64_t sentinel = 0xDEADBEEF12345678ull;
        bs_tongs_entry_t we = { BS_TONGS_KIND_RAW_U64, 64u, 0ull, sentinel, 0u, 0u };
        (void)bs_tongs_write_batch(tongs, tbl, &we, 1u);

        bs_lib_id lib = svt->submit_lib(sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                        test_bs_tongs_read_tbl_air_bytes(),
                                        test_bs_tongs_read_tbl_air_len());
        bs_core_compute_pso_desc_t cd;
        (void)bs_mem_zero(NULL, &cd, sizeof(cd));
        (void)bs_mem_copy(NULL, cd.cs_entry, sizeof(cd.cs_entry), "cs_read_tbl", 12u);
        bs_cpso_id cpso = svt->submit_cpso(sh, &cd, lib, NULL, 0u);
        svt->flush_compiles(sh);
        (void)svt->drain_compiled(sh);

        bs_buf_id out_buf = mvt->create_buf(res, 16ull, NULL, 0u);
        bs_core_cmd_enc_t *ce = cvt->enc_create(cmd, 0u);
        cvt->enc_begin(ce);
        int rc3 = bs_tongs_table_bind(tongs, ce, 27u, tbl, 64u);
        int rc3b = bs_tongs_table_bind(tongs, ce, 0u, out_buf, 0u);
        bs_core_dispatch_t dp = { 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u };
        cvt->enc_dispatch(ce, cpso, 0u, &dp);
        cvt->enc_end(ce);
        bs_core_cmd_enc_t *encs[1] = { ce };
        (void)dvt->commit_on_queue(disp, 0u, encs, 1u, 1ull);
        (void)yvt->wait_idle(sync, 5000u);
        cvt->enc_destroy(ce);
        svt->destroy_cpso(sh, cpso, 0ull);
        svt->destroy_lib(sh, lib, 0ull);

        bs_core_res_meta_t ometa;
        uint64_t got = 0ull;
        if (mvt->get_buf_meta(res, out_buf, &ometa) && ometa.cpu_ptr) {
            (void)bs_mem_copy(NULL, &got, sizeof(got), ometa.cpu_ptr, sizeof(got));
        }
        bs_tongs_table_destroy(tongs, tbl, 0ull);
        mvt->destroy_buf(res, out_buf, 0ull);
        if (rc3 != BS_TONGS_OK || rc3b != BS_TONGS_OK || got != sentinel) {
            fprintf(stderr, "[FAIL] T3_TONGS_TABLE_BIND_GPU: rc=(%d,%d) got=0x%016llx\n",
                    rc3, rc3b, (unsigned long long)got);
            fails++;
        } else {
            printf("[PASS] T3_TONGS_TABLE_BIND_GPU: Metal 4 GPU read 0x%016llx at offset 64 exact!\n",
                   (unsigned long long)got);
        }
    }

    /* T4: Layout planner (alignment, combined sampler, inline block, bindless, size table, overflow) */
    {
        bs_tongs_binding_decl_t decls[5] = {
            { BS_TONGS_DECL_RESOURCE,         1u, BS_TONGS_DECL_FLAG_NEEDS_SIZE_TABLE },
            { BS_TONGS_DECL_INLINE_BLOCK,     24u, 0u },
            { BS_TONGS_DECL_COMBINED_SAMPLER, 3u, 0u },
            { BS_TONGS_DECL_BINDLESS_TABLE,   1u, BS_TONGS_DECL_FLAG_BINDLESS_SAMPLER },
            { BS_TONGS_DECL_DYNAMIC_BUFFER,   1u, 0u }
        };
        bs_tongs_slot_out_t slots[5];
        bs_tongs_layout_plan_t plan;
        int rc4 = bs_tongs_plan_layout(decls, 5u, slots, &plan);
        int ok4 = (rc4 == BS_TONGS_OK && plan.fits_argbuf == 1u &&
                   slots[0].arg_id == 0u && slots[1].arg_id == 2u && slots[1].arg_span == 4u &&
                   slots[2].arg_id == 6u && slots[2].arg_smp_id == 9u && slots[2].arg_span == 6u &&
                   slots[3].arg_id == 12u && slots[3].arg_smp_id == 13u &&
                   slots[4].arg_id == 14u && plan.total_slots == 15u &&
                   plan.dyn_count == 1u && plan.scalar_dyn_count == 1u &&
                   plan.size_table_id == 15u && plan.size_table_off == 128u &&
                   plan.total_bytes == 192u);
        bs_tongs_binding_decl_t ovf = { BS_TONGS_DECL_INLINE_BLOCK, 512u, 0u };
        bs_tongs_slot_out_t so;
        bs_tongs_layout_plan_t po;
        (void)bs_tongs_plan_layout(&ovf, 1u, &so, &po);
        if (po.fits_argbuf != 0u) ok4 = 0;
        if (!ok4) {
            fprintf(stderr, "[FAIL] T4_TONGS_PLAN_LAYOUT: slots=%u bytes=%u sz_id=%u\n",
                    plan.total_slots, plan.total_bytes, plan.size_table_id);
            fails++;
        } else {
            printf("[PASS] T4_TONGS_PLAN_LAYOUT: 15 slots -> 192 B (inline align, size table, overflow)\n");
        }
    }

    /* T5: Static heap alloc, deferred free/reclaim, coalescing, double-free & Nibbler full fault */
    {
        uint32_t o0 = 0u, o1 = 0u, o2 = 0u, o3 = 0u;
        int ok5 = (bs_tongs_alloc_static(tongs, 256u, &o0) == BS_TONGS_OK && o0 == 128u &&
                   bs_tongs_alloc_static(tongs, 512u, &o1) == BS_TONGS_OK && o1 == 384u &&
                   bs_tongs_alloc_static(tongs, 256u, &o2) == BS_TONGS_ERR_FULL);
        ok5 = ok5 && (bs_tongs_free_static(tongs, o0, 256u, 10ull) == BS_TONGS_OK &&
                      bs_tongs_reclaim_static(tongs, 9ull) == 0u &&
                      bs_tongs_reclaim_static(tongs, 10ull) == 256u &&
                      bs_tongs_alloc_static(tongs, 128u, &o3) == BS_TONGS_OK && o3 == 128u &&
                      bs_tongs_free_static(tongs, o1, 512u, 0ull) == BS_TONGS_OK &&
                      bs_tongs_free_static(tongs, o1, 512u, 0ull) == BS_TONGS_ERR_INVALID);
        bs_nibbler_flush(nib);
        if (!ok5 || obs.saw_static_full == 0u) {
            fprintf(stderr, "[FAIL] T5_TONGS_STATIC_HEAP: ok=%d static_full_faults=%u\n",
                    ok5, obs.saw_static_full);
            fails++;
        } else {
            printf("[PASS] T5_TONGS_STATIC_HEAP: static alloc/retire/coalesce + Nibbler fault exact\n");
        }
    }

    /* T6: Per-recording-stream [A4] disjoint ring slicing (4 parallel streams), wrap & pass cache */
    {
        bs_tongs_stream_t *st[4];
        uint32_t base[4] = { 0u, 0u, 0u, 0u };
        uint32_t cap[4]  = { 0u, 0u, 0u, 0u };
        int ok6 = 1;
        for (uint32_t i = 0u; i < 4u; i++) {
            st[i] = bs_tongs_stream_create(tongs);
            if (!st[i]) { ok6 = 0; continue; }
            uint32_t ep = bs_tongs_stream_begin(st[i], 1u, i, 4u);
            cap[i]      = bs_tongs_stream_cap_bytes(st[i]);
            uint32_t off = 0u, ri = 0u, oep = 0u;
            if (ep == 0u || cap[i] != 512u ||
                bs_tongs_stream_alloc(st[i], 256u, &off, &ri, &oep) != BS_TONGS_OK ||
                ri != 1u || oep != ep) {
                ok6 = 0;
            }
            base[i] = off;
        }
        /* Verify strict non-overlap across all 4 streams inside frame 1's [3072..5120) ring */
        for (uint32_t i = 0u; ok6 && i < 4u; i++) {
            uint32_t expected_base = 1024u + 1u * 2048u + i * 512u;
            if (base[i] != expected_base) ok6 = 0;
        }
        /* Wrap stream 0 only: stream 1's pass cache must stay valid while stream 0 invalidates */
        bs_tongs_pass_key_t k0 = { 0xA0ull, 0ull, 1u, 0u, 0u, 1u, 1u, { 0 } };
        bs_tongs_pass_key_t k1 = { 0xB1ull, 0ull, 1u, 0u, 0u, 1u, 1u, { 0 } };
        bs_tongs_stream_pass_cache_begin(st[0]);
        bs_tongs_stream_pass_cache_begin(st[1]);
        bs_tongs_stream_pass_cache_insert(st[0], &k0, base[0]);
        bs_tongs_stream_pass_cache_insert(st[1], &k1, base[1]);
        uint32_t w0 = 0u, w1 = 0u, hit0 = 0u, hit1 = 0u;
        ok6 = ok6 && (bs_tongs_stream_alloc(st[0], 300u, &w0, NULL, NULL) == BS_TONGS_OK &&
                      w0 == base[0]); /* Wrapped inside stream 0's disjoint 512B slice */
        ok6 = ok6 && (bs_tongs_stream_pass_cache_lookup(st[0], &k0, &hit0) == 0);
        ok6 = ok6 && (bs_tongs_stream_pass_cache_lookup(st[1], &k1, &hit1) == 1 && hit1 == base[1]);
        ok6 = ok6 && (bs_tongs_stream_alloc(st[1], 128u, &w1, NULL, NULL) == BS_TONGS_OK &&
                      w1 == base[1] + 256u);
        for (uint32_t i = 0u; i < 4u; i++) bs_tongs_stream_destroy(st[i]);
        bs_nibbler_flush(nib);
        bs_tongs_stats_t tst;
        bs_tongs_get_stats(tongs, &tst);
        if (!ok6 || obs.saw_ring_wrap == 0u || tst.ring_wraps != 1ull || tst.pass_cache_hits != 1ull) {
            fprintf(stderr, "[FAIL] T6_TONGS_PER_STREAM_A4: ok=%d wraps=%llu hits=%llu nib=%u\n",
                    ok6, (unsigned long long)tst.ring_wraps,
                    (unsigned long long)tst.pass_cache_hits, obs.saw_ring_wrap);
            fails++;
        } else {
            printf("[PASS] T6_TONGS_PER_STREAM_A4: 4 disjoint 512B streams + isolated wrap/pass-cache\n");
        }
    }

    /* T7 + T8: bs_tongs_init_gpu + per-stream writer (inline bytes + self-ref size table) */
    {
        int rc8 = bs_tongs_init_gpu(tongs);
        bs_buf_id hbuf = bs_tongs_heap_buf(tongs);
        uint64_t hgpu  = bs_tongs_heap_gpu_addr(tongs);
        bs_core_res_meta_t hmeta;
        uint64_t guard = mvt->guard_buf_addr(res);
        int ok8 = (rc8 == BS_TONGS_OK && BS_BUF_ID_IS_VALID(hbuf) && hgpu != 0ull &&
                   mvt->get_buf_meta(res, hbuf, &hmeta) &&
                   hmeta.cpu_ptr != NULL && hmeta.byte_len == (1024ull + 3ull * 2048ull));
        if (ok8) {
            const uint64_t *hp = (const uint64_t *)hmeta.cpu_ptr;
            if (hp[0] != guard || hp[15] != guard) ok8 = 0;
        }
        if (!ok8) {
            fprintf(stderr, "[FAIL] T8_TONGS_INIT_GPU: rc=%d gpu=%llx\n", rc8, (unsigned long long)hgpu);
            fails++;
        } else {
            printf("[PASS] T8_TONGS_INIT_GPU: heap bs_buf_id (7168 B) guard-filled [0..128) exact\n");
        }

        bs_tongs_stream_t *sw = bs_tongs_stream_create(tongs);
        (void)bs_tongs_stream_begin(sw, 0u, 0u, 1u);
        uint32_t soff = 0u;
        (void)bs_tongs_stream_alloc(sw, 256u, &soff, NULL, NULL);
        const uint8_t ibytes[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        const uint32_t sizes[4]  = { 100u, 200u, 300u, 400u };
        int rc7 = bs_tongs_stream_writer_begin(sw, hbuf, soff);
        if (rc7 == BS_TONGS_OK) rc7 = bs_tongs_stream_writer_push_inline_bytes(sw, 0u, 2u, ibytes, 12u);
        if (rc7 == BS_TONGS_OK) rc7 = bs_tongs_stream_writer_push_size_table(sw, 4u, 48u, sizes, 4u);
        if (rc7 == BS_TONGS_OK) rc7 = bs_tongs_stream_writer_flush(sw);
        const uint8_t *dst = (const uint8_t *)hmeta.cpu_ptr + soff;
        uint64_t sz_ptr = 0ull;
        uint32_t sz_rd[4] = { 0u, 0u, 0u, 0u };
        (void)bs_mem_copy(NULL, &sz_ptr, sizeof(sz_ptr), dst + 32u, sizeof(sz_ptr));
        (void)bs_mem_copy(NULL, sz_rd, sizeof(sz_rd), dst + 48u, sizeof(sz_rd));
        int ok7 = (rc7 == BS_TONGS_OK && bs_mem_cmp(dst, ibytes, 12u) == 0 &&
                   sz_ptr == hgpu + soff + 48ull &&
                   sz_rd[0] == 100u && sz_rd[1] == 200u && sz_rd[2] == 300u && sz_rd[3] == 400u);
        bs_tongs_stream_destroy(sw);
        if (!ok7) {
            fprintf(stderr, "[FAIL] T7_TONGS_STREAM_WRITER: rc=%d sz_ptr=%llx exp=%llx\n",
                    rc7, (unsigned long long)sz_ptr, (unsigned long long)(hgpu + soff + 48ull));
            fails++;
        } else {
            printf("[PASS] T7_TONGS_STREAM_WRITER: inline bytes + self-ref size table verified in UMA\n");
        }
    }

    /* T9: forge_binding direct zero-wrapper doorway */
    {
        bs_forge_binding_contract_v1_t fb;
        int ok9 = (bs_forge_binding_resolve_v1(NULL) != 0 &&
                   bs_forge_binding_resolve_v1(&fb) == 0 &&
                   fb.abi_version == BS_FORGE_BINDING_CONTRACT_ABI_V1 &&
                   fb.size == (uint32_t)sizeof(fb) &&
                   fb.plan_layout == bs_tongs_plan_layout &&
                   fb.init_gpu == bs_tongs_init_gpu &&
                   fb.table_create == bs_tongs_table_create &&
                   fb.write_batch == bs_tongs_write_batch &&
                   fb.table_bind == bs_tongs_table_bind &&
                   fb.stream_create == bs_tongs_stream_create &&
                   fb.stream_begin == bs_tongs_stream_begin &&
                   fb.stream_alloc == bs_tongs_stream_alloc &&
                   fb.stream_writer_flush == bs_tongs_stream_writer_flush);
        if (!ok9) {
            fprintf(stderr, "[FAIL] T9_FORGE_BINDING_DOORWAY\n");
            fails++;
        } else {
            printf("[PASS] T9_FORGE_BINDING_DOORWAY: direct Tongs pointers verified (0 wrappers)\n");
        }
    }

    /* T10 / O1-D Bench: 4T parallel stream pass-cache (128 full) + alloc + guard fill + batch */
    {
        bs_tongs_cfg_t bcfg = { 4096u, 32768u, 4u * 1024u * 1024u, 2u };
        bs_tongs_t *bt = bs_tongs_create(&deps, &bcfg);
        int ok10 = (bt != NULL && bs_tongs_init_gpu(bt) == BS_TONGS_OK);
        if (ok10) {
            bs_tongs_stream_t *bst[4] = { NULL, NULL, NULL, NULL };
            for (uint32_t i = 0u; i < 4u; i++) {
                bst[i] = bs_tongs_stream_create(bt);
                if (!bst[i]) ok10 = 0;
                else (void)bs_tongs_stream_begin(bst[i], 0u, i, 4u);
            }
            tongs_t10_arg_t args[4];
            bs_os_thread_t *th[4] = { NULL, NULL, NULL, NULL };
            uint64_t t0 = bs_os_uptime_ns();
            for (uint32_t i = 0u; i < 4u; i++) {
                args[i] = (tongs_t10_arg_t){ bst[i], i, 0, 0ull };
                bs_tongs_stream_pass_cache_begin(bst[i]);
                for (uint32_t k = 0u; k < 128u; k++) {
                    bs_tongs_pass_key_t pk = { 0x1000ull + k, k * 131ull, 1u, k & 3u, 1u, 1u, 1u, { 0u } };
                    bs_tongs_stream_pass_cache_insert(bst[i], &pk, 64u + k * 16u);
                }
            }
            /* Spawn 4 real worker threads hitting 128-entry pass cache + ring alloc concurrently */
            for (uint32_t i = 0u; i < 4u; i++) {
                th[i] = bs_os_thread_spawn(tongs_t10_worker, &args[i]);
                if (!th[i]) ok10 = 0;
            }
            /* Poll stats concurrently while worker threads record */
            for (uint32_t p = 0u; p < 64u; p++) {
                bs_tongs_stats_t poll_st;
                bs_tongs_get_stats(bt, &poll_st);
            }
            for (uint32_t i = 0u; i < 4u; i++) {
                if (th[i]) bs_os_thread_join(th[i]);
                if (!args[i].ok) ok10 = 0;
            }
            uint64_t dt_stream = bs_os_uptime_ns() - t0;

            bs_tongs_stats_t mid_st;
            bs_tongs_get_stats(bt, &mid_st);
            if (mid_st.pass_cache_hits != 100000ull || mid_st.pass_cache_misses != 100000ull ||
                mid_st.ring_allocs != 100000ull) {
                ok10 = 0;
            }
            for (uint32_t i = 0u; i < 4u; i++) bs_tongs_stream_destroy(bst[i]);
            bs_tongs_stats_t post_st;
            bs_tongs_get_stats(bt, &post_st);
            if (post_st.pass_cache_hits != 100000ull || post_st.ring_allocs != 100000ull) ok10 = 0;

            uint64_t tg0 = bs_os_uptime_ns();
            for (uint32_t i = 0u; i < 200u; i++) {
                if (bs_tongs_guard_fill_slice(bt, bs_tongs_heap_buf(bt), 0u, 16384u) != BS_TONGS_OK) ok10 = 0;
            }
            uint64_t dt_gfill = bs_os_uptime_ns() - tg0;

            bs_tongs_entry_t wb[16];
            (void)bs_mem_zero(NULL, wb, sizeof(wb));
            for (uint32_t i = 0u; i < 16u; i++) {
                wb[i].kind = BS_TONGS_KIND_RAW_U64; wb[i].byte_offset = i * 8u; wb[i].extra_u64 = 0xAAull + i;
            }
            uint64_t tw0 = bs_os_uptime_ns();
            for (uint32_t i = 0u; i < 20000u; i++) {
                if (bs_tongs_write_batch(bt, bs_tongs_heap_buf(bt), wb, 16u) != BS_TONGS_OK) ok10 = 0;
            }
            uint64_t dt_wb = bs_os_uptime_ns() - tw0;

            printf("BS_TONGS_O1D_BENCH cache_alloc_ns=%.2f guard_fill_us=%.2f write_batch_ns=%.2f chk=0x%llx\n",
                   (double)dt_stream / 100000.0,
                   (double)dt_gfill / (200.0 * 1000.0),
                   (double)dt_wb / 20000.0,
                   (unsigned long long)(args[0].chk ^ args[1].chk ^ args[2].chk ^ args[3].chk));
        }
        bs_tongs_destroy(bt, 0ull);
        if (!ok10) {
            fprintf(stderr, "[FAIL] T10_TONGS_O1D_CACHE_STATS_AND_BENCH\n");
            fails++;
        } else {
            printf("[PASS] T10_TONGS_O1D_CACHE_STATS_AND_BENCH: 128-key pass cache + mid/post stats exact\n");
        }
    }

    fails += run_t11_tongs_hardening(&deps, tongs);

    bs_tongs_destroy(tongs, 0ull);
    bs_mem_host_stats_t hst;
    bs_mem_host_get_stats(hm, &hst);
    if (hst.host_bytes_live != 0ull) {
        fprintf(stderr, "[FAIL] TONGS_HOST_MEM_LEAK: live_bytes=%llu\n",
                (unsigned long long)hst.host_bytes_live);
        fails++;
    }
    bs_mem_host_ctx_destroy(hm);
    bs_nibbler_destroy(nib);
    bs_core_destroy(core);

    printf("BS_TONGS_GPU_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
