/*
 * Blacksmith/anvil/src/bs_anvil_tex_policy.c
 * Spine Box: Anvil — Leaf Texture Usage, Lossless-Compression & History-Guided Memoryless Policy.
 *
 * Pure C23 leaf: ZERO calls into bs_anvil.c (strictly acyclic DAG for Gate A10f),
 * ZERO Metal/ObjC/guest-API headers, ZERO mutable globals, ZERO usage_flags >> shifts.
 */
#include "bs_anvil_internal.h"

static constexpr uint32_t kAnvilLosslessDenyMask =
    BS_ANVIL_TEX_USE_SHARED |
    BS_ANVIL_TEX_USE_MEMORYLESS |
    BS_ANVIL_TEX_USE_SHADER_WRITE |
    BS_ANVIL_TEX_USE_FORMAT_VIEW |
    BS_ANVIL_TEX_USE_NO_GPU_OPT;

static constexpr uint32_t kAnvilMemlessBreakMask =
    BS_ANVIL_TEX_USE_SHADER_READ |
    BS_ANVIL_TEX_USE_SHADER_WRITE |
    BS_ANVIL_TEX_USE_FORMAT_VIEW;

static constexpr uint32_t kAnvilLossyFormats[9] = {
    10u,  /* R8Unorm */
    30u,  /* RG8Unorm */
    70u,  /* RGBA8Unorm */
    71u,  /* RGBA8Unorm_sRGB */
    80u,  /* BGRA8Unorm */
    81u,  /* BGRA8Unorm_sRGB */
    25u,  /* R16Float */
    65u,  /* RG16Float */
    115u, /* RGBA16Float */
};

static int anvil_pol_fmt_supports_lossy(uint32_t mtl_fmt) {
    for (uint32_t i = 0u; i < 9u; i++) {
        if (kAnvilLossyFormats[i] == mtl_fmt) return 1;
    }
    return 0;
}

void anvil_atomic_dec_u32(uint32_t *p) {
    uint32_t cur = __atomic_load_n(p, __ATOMIC_RELAXED);
    while (cur > 0u) {
        if (__atomic_compare_exchange_n(p, &cur, cur - 1u, 1,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            return;
        }
    }
}

static int anvil_pol_fmt_is_depth(uint32_t mtl_fmt) {
    return (mtl_fmt == 250u || mtl_fmt == 252u || mtl_fmt == 253u || mtl_fmt == 255u ||
            (mtl_fmt >= 260u && mtl_fmt <= 262u)) ? 1 : 0;
}

static int anvil_pol_is_lossless(uint32_t active_u, int is_bc) {
    return (!is_bc && (active_u & kAnvilLosslessDenyMask) == 0u) ? 1 : 0;
}

static void anvil_pol_lossy_delta(bs_anvil_t *a, int was_lossy, int now_lossy) {
    if (now_lossy && !was_lossy) {
        __atomic_fetch_add(&a->up_lossy_live, 1u, __ATOMIC_RELAXED);
    } else if (!now_lossy && was_lossy) {
        anvil_atomic_dec_u32(&a->up_lossy_live);
    }
}

static void anvil_pol_lossless_delta(bs_anvil_t *a, int was_lossless, int now_lossless) {
    if (now_lossless && !was_lossless) {
        __atomic_fetch_add(&a->pol_lossless_live, 1u, __ATOMIC_RELAXED);
    } else if (!now_lossless && was_lossless) {
        anvil_atomic_dec_u32(&a->pol_lossless_live);
    }
}

static void anvil_pol_memless_dec(bs_anvil_t *a) {
    anvil_atomic_dec_u32(&a->tbdr_memoryless_tex);
}

void anvil_policy_track_cand(bs_anvil_t *a, uint32_t slot) {
    bs_lock_lock(&a->pol_track_lock);
    if (a->pol_cand_cnt < 256u) {
        uint32_t idx = a->pol_cand_cnt;
        a->pol_cand_slots[idx] = slot;
        __atomic_store_n(&a->pol_cand_cnt, idx + 1u, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&a->pol_cand_overflow, 1u, __ATOMIC_RELEASE);
    }
    bs_lock_unlock(&a->pol_track_lock);
}

static int anvil_pol_demote_memless_locked(bs_anvil_t *a, uint32_t slot, uint32_t next_usage,
                                           uint32_t *out_new_active_usage) {
    anvil_tex_policy_t *p = &a->policy[slot];
    uint32_t next = (next_usage & ~BS_ANVIL_TEX_USE_MEMORYLESS) | BS_ANVIL_TEX_USE_SHADER_READ;
    p->active_usage = (uint16_t)(next & BS_ANVIL_TEX_USE_MASK);
    __atomic_fetch_and(&a->slots[slot].flags, (uint8_t)~BS_ANVIL_TEX_MEMORYLESS, __ATOMIC_RELEASE);
    anvil_pol_memless_dec(a);
    __atomic_fetch_add(&a->pol_memless_demoted, 1u, __ATOMIC_RELAXED);
    p->policy_flags = (uint8_t)((p->policy_flags | BS_ANVIL_TEX_POL_EXT_READ_SEEN) &
                                ~(BS_ANVIL_TEX_POL_MEMLESS_CAND | BS_ANVIL_TEX_POL_PROMOTE_MEMLESS));
    p->clean_streak = 0u;
    if (anvil_pol_is_lossless(next, (int)p->is_compressed)) {
        p->policy_flags |= BS_ANVIL_TEX_POL_LOSSLESS;
        anvil_pol_lossless_delta(a, 0, 1);
    }
    int had_write = (p->frame_state & ANVIL_POL_MEMLESS_WRITTEN) != 0u;
    p->frame_state &= (uint8_t)~ANVIL_POL_MEMLESS_WRITTEN;
    if (out_new_active_usage) *out_new_active_usage = next;
    if (had_write) {
        __atomic_fetch_add(&a->pol_demote_losses, 1u, __ATOMIC_RELAXED);
        return BS_ANVIL_TEX_ACT_DEMOTE_LOSS;
    }
    return BS_ANVIL_TEX_ACT_RECREATE_INPLACE;
}

void anvil_policy_plan_with_bc(const bs_anvil_tex_usage_req_t *req, int is_bc,
                               bs_anvil_tex_usage_plan_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!req) return;
    uint32_t active   = req->declared_usage & BS_ANVIL_TEX_USE_MASK;
    uint32_t deferred = 0u;
    uint32_t pol      = 0u;
    if ((req->req_flags & BS_ANVIL_TEX_REQ_ALLOW_DEFER_WRITE) &&
        (active & BS_ANVIL_TEX_USE_SHADER_WRITE)) {
        active   &= ~BS_ANVIL_TEX_USE_SHADER_WRITE;
        deferred |=  BS_ANVIL_TEX_USE_SHADER_WRITE;
    }
    if ((req->req_flags & BS_ANVIL_TEX_REQ_ALLOW_DEFER_PFV) &&
        (active & BS_ANVIL_TEX_USE_FORMAT_VIEW)) {
        active   &= ~BS_ANVIL_TEX_USE_FORMAT_VIEW;
        deferred |=  BS_ANVIL_TEX_USE_FORMAT_VIEW;
    }
    int is_rt   = (req->req_flags & BS_ANVIL_TEX_REQ_IS_RT) != 0u;
    int ml_elig = (req->req_flags & BS_ANVIL_TEX_REQ_MEMLESS_ELIGIBLE) != 0u;
    int expl_tr = (req->req_flags & BS_ANVIL_TEX_REQ_EXPLICIT_TRANSIENT) != 0u;
    int no_ext  = (req->req_flags & BS_ANVIL_TEX_REQ_NO_EXT_READ) != 0u;
    int pin_sh  = (req->req_flags & BS_ANVIL_TEX_REQ_PIN_SHARED) != 0u;
    int dyn_up  = (req->req_flags & BS_ANVIL_TEX_REQ_DYNAMIC_UPLOAD) != 0u;
    if (expl_tr) pol |= BS_ANVIL_TEX_POL_EXPLICIT_TRANSIENT;
    if (pin_sh)  pol |= BS_ANVIL_TEX_POL_PIN_SHARED;
    if (is_rt && ml_elig && (expl_tr || no_ext)) {
        active = ((active & ~(BS_ANVIL_TEX_USE_SHADER_READ | BS_ANVIL_TEX_USE_LOSSY)) |
                  BS_ANVIL_TEX_USE_MEMORYLESS);
    } else if (is_rt && ml_elig &&
               (req->declared_usage & BS_ANVIL_TEX_USE_SHADER_WRITE) == 0u &&
               (active & BS_ANVIL_TEX_USE_SHARED) == 0u) {
        pol |= BS_ANVIL_TEX_POL_MEMLESS_CAND;
    }
    if (!is_rt && dyn_up && req->samples <= 1u &&
        (active & (BS_ANVIL_TEX_USE_SHADER_WRITE | BS_ANVIL_TEX_USE_MEMORYLESS)) == 0u &&
        !anvil_pol_fmt_is_depth(req->mtl_fmt)) {
        active = (active & ~BS_ANVIL_TEX_USE_LOSSY) | BS_ANVIL_TEX_USE_SHARED;
        if (!pin_sh) pol |= BS_ANVIL_TEX_POL_HOT_SHARED;
    }
    int lossless_ok = anvil_pol_is_lossless(active, is_bc);
    if (lossless_ok) pol |= BS_ANVIL_TEX_POL_LOSSLESS;
    int want_lossy = ((req->req_flags & BS_ANVIL_TEX_REQ_ALLOW_LOSSY) != 0u) ||
                     ((active & BS_ANVIL_TEX_USE_LOSSY) != 0u);
    if (want_lossy && lossless_ok && anvil_pol_fmt_supports_lossy(req->mtl_fmt)) {
        active |= BS_ANVIL_TEX_USE_LOSSY;
        pol    |= BS_ANVIL_TEX_POL_LOSSY;
    } else {
        active &= ~BS_ANVIL_TEX_USE_LOSSY;
    }
    out->active_usage   = active;
    out->deferred_usage = deferred;
    out->policy_flags   = pol;
}

int anvil_policy_on_register(bs_anvil_t *a, uint32_t slot, int is_bc, uint8_t slot_flags,
                             const bs_anvil_tex_usage_plan_t *plan) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return 0;
    anvil_tex_policy_t *p = &a->policy[slot];
    int was_lossless  = (p->policy_flags & BS_ANVIL_TEX_POL_LOSSLESS) != 0u;
    int was_lossy     = (p->policy_flags & BS_ANVIL_TEX_POL_LOSSY) != 0u;
    int was_promo_rdy = (p->policy_flags & BS_ANVIL_TEX_POL_PROMOTE_MEMLESS) != 0u;
    int was_valid     = (__atomic_load_n(&a->slots[slot].flags, __ATOMIC_ACQUIRE) & BS_ANVIL_TEX_VALID) != 0u;
    uint8_t prev_ext  = was_valid ? (p->policy_flags & BS_ANVIL_TEX_POL_EXT_READ_SEEN) : 0u;
    int need_track    = 0;
    (void)bs_mem_zero(a->host_mem, p, sizeof(*p));
    p->is_compressed = is_bc ? 1u : 0u;
    if (plan) {
        p->active_usage   = (uint16_t)(plan->active_usage & BS_ANVIL_TEX_USE_MASK);
        p->deferred_usage = (uint8_t)(plan->deferred_usage & 0xFFu);
        uint8_t pf        = (uint8_t)(plan->policy_flags & 0xFFu);
        if ((slot_flags & BS_ANVIL_TEX_MEMORYLESS) != 0u) {
            p->active_usage = (uint16_t)((p->active_usage & ~(BS_ANVIL_TEX_USE_SHADER_READ | BS_ANVIL_TEX_USE_LOSSY)) |
                                         BS_ANVIL_TEX_USE_MEMORYLESS);
            pf &= (uint8_t)~(BS_ANVIL_TEX_POL_LOSSLESS | BS_ANVIL_TEX_POL_LOSSY |
                             BS_ANVIL_TEX_POL_MEMLESS_CAND | BS_ANVIL_TEX_POL_PROMOTE_MEMLESS |
                             BS_ANVIL_TEX_POL_HOT_SHARED);
            if (was_promo_rdy) {
                __atomic_fetch_add(&a->pol_memless_promoted, 1u, __ATOMIC_RELAXED);
            }
        } else {
            p->active_usage &= (uint16_t)~BS_ANVIL_TEX_USE_MEMORYLESS;
            if (prev_ext) {
                pf = (uint8_t)((pf | BS_ANVIL_TEX_POL_EXT_READ_SEEN) &
                               ~(BS_ANVIL_TEX_POL_MEMLESS_CAND | BS_ANVIL_TEX_POL_PROMOTE_MEMLESS));
            }
            if (anvil_pol_is_lossless(p->active_usage, is_bc)) {
                pf |= BS_ANVIL_TEX_POL_LOSSLESS;
                if ((p->active_usage & BS_ANVIL_TEX_USE_LOSSY) != 0u) pf |= BS_ANVIL_TEX_POL_LOSSY;
                else pf &= (uint8_t)~BS_ANVIL_TEX_POL_LOSSY;
            } else {
                p->active_usage &= (uint16_t)~BS_ANVIL_TEX_USE_LOSSY;
                pf &= (uint8_t)~(BS_ANVIL_TEX_POL_LOSSLESS | BS_ANVIL_TEX_POL_LOSSY);
            }
        }
        __atomic_store_n(&p->policy_flags, pf, __ATOMIC_RELEASE);
        if ((pf & BS_ANVIL_TEX_POL_HOT_SHARED) != 0u && (pf & BS_ANVIL_TEX_POL_PIN_SHARED) == 0u) {
            need_track = 1;
        }
    }
    anvil_pol_lossless_delta(a, was_lossless, (p->policy_flags & BS_ANVIL_TEX_POL_LOSSLESS) != 0u);
    anvil_pol_lossy_delta(a, was_lossy, (p->policy_flags & BS_ANVIL_TEX_POL_LOSSY) != 0u);
    return need_track;
}

void anvil_policy_on_destroy(bs_anvil_t *a, uint32_t slot) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return;
    int was_lossless = (a->policy[slot].policy_flags & BS_ANVIL_TEX_POL_LOSSLESS) != 0u;
    int was_lossy    = (a->policy[slot].policy_flags & BS_ANVIL_TEX_POL_LOSSY) != 0u;
    anvil_pol_lossless_delta(a, was_lossless, 0);
    anvil_pol_lossy_delta(a, was_lossy, 0);
    (void)bs_mem_zero(a->host_mem, &a->policy[slot], sizeof(a->policy[slot]));
}

static int anvil_policy_advance_slot_locked(bs_anvil_t *a, uint32_t slot) {
    if (slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return 0;
    anvil_tex_policy_t *p = &a->policy[slot];
    int keep_tracking = 0;
    if ((__atomic_load_n(&a->slots[slot].flags, __ATOMIC_ACQUIRE) & BS_ANVIL_TEX_VALID) != 0u) {
        if ((p->policy_flags & BS_ANVIL_TEX_POL_MEMLESS_CAND) != 0u) {
            int clean_pass = (p->frame_state & ANVIL_POL_FRAME_USED_PASS) != 0u &&
                             (p->frame_state & ANVIL_POL_FRAME_LOAD_OR_STORE) == 0u &&
                             (p->policy_flags & BS_ANVIL_TEX_POL_EXT_READ_SEEN) == 0u;
            if (clean_pass) {
                if (p->clean_streak < 255u) p->clean_streak++;
                if (p->clean_streak >= BS_ANVIL_MEMLESS_PROMO_FRAMES) {
                    __atomic_store_n(&p->policy_flags,
                                     (uint8_t)(p->policy_flags | BS_ANVIL_TEX_POL_PROMOTE_MEMLESS),
                                     __ATOMIC_RELEASE);
                }
            } else {
                p->clean_streak = 0u;
                __atomic_store_n(&p->policy_flags,
                                 (uint8_t)(p->policy_flags & ~BS_ANVIL_TEX_POL_PROMOTE_MEMLESS),
                                 __ATOMIC_RELEASE);
            }
        }
        int uploaded = (p->frame_state & ANVIL_POL_FRAME_UPLOADED) != 0u;
        if (!uploaded) {
            p->upload_streak = 0u;
            if ((p->active_usage & BS_ANVIL_TEX_USE_SHARED) != 0u &&
                (p->policy_flags & BS_ANVIL_TEX_POL_HOT_SHARED) != 0u &&
                (p->policy_flags & BS_ANVIL_TEX_POL_PIN_SHARED) == 0u) {
                if (p->quiet_streak < 255u) p->quiet_streak++;
                if (p->quiet_streak < BS_ANVIL_COLD_UPLOAD_FRAMES) keep_tracking = 1;
            }
        } else {
            p->quiet_streak = 0u;
            if (p->upload_streak > 0u ||
                ((p->active_usage & BS_ANVIL_TEX_USE_SHARED) != 0u &&
                 (p->policy_flags & BS_ANVIL_TEX_POL_HOT_SHARED) != 0u &&
                 (p->policy_flags & BS_ANVIL_TEX_POL_PIN_SHARED) == 0u)) {
                keep_tracking = 1;
            }
        }
    }
    p->frame_state &= (uint8_t)~(ANVIL_POL_FRAME_USED_PASS | ANVIL_POL_FRAME_LOAD_OR_STORE |
                                 ANVIL_POL_FRAME_UPLOADED);
    return keep_tracking;
}

static void anvil_pol_merge_retrack(bs_anvil_t *a, const uint32_t *kept, uint32_t kept_cnt, uint8_t kept_ovf) {
    if (kept_cnt == 0u && kept_ovf == 0u) return;
    bs_lock_lock(&a->pol_track_lock);
    if (kept_ovf) {
        __atomic_store_n(&a->pol_cand_overflow, 1u, __ATOMIC_RELEASE);
    } else {
        for (uint32_t i = 0u; i < kept_cnt; i++) {
            if (a->pol_cand_cnt < 256u) {
                uint32_t idx = a->pol_cand_cnt;
                a->pol_cand_slots[idx] = kept[i];
                __atomic_store_n(&a->pol_cand_cnt, idx + 1u, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&a->pol_cand_overflow, 1u, __ATOMIC_RELEASE);
                break;
            }
        }
    }
    bs_lock_unlock(&a->pol_track_lock);
}

void anvil_policy_on_end_frame(bs_anvil_t *a) {
    if (!a) return;
    if (__atomic_load_n(&a->pol_cand_cnt, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&a->pol_cand_overflow, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    uint32_t snap[256];
    uint32_t snap_cnt = 0u;
    uint8_t  snap_ovf = 0u;
    bs_lock_lock(&a->pol_track_lock);
    snap_ovf = a->pol_cand_overflow;
    if (!snap_ovf) {
        snap_cnt = a->pol_cand_cnt;
        if (snap_cnt > 256u) snap_cnt = 256u;
        if (snap_cnt > 0u) {
            (void)bs_mem_copy(a->host_mem, snap, sizeof(snap),
                              a->pol_cand_slots, (uint64_t)snap_cnt * sizeof(uint32_t));
        }
    }
    __atomic_store_n(&a->pol_cand_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&a->pol_cand_overflow, 0u, __ATOMIC_RELEASE);
    bs_lock_unlock(&a->pol_track_lock);

    uint32_t kept[256];
    uint32_t kept_cnt = 0u;
    uint8_t  kept_ovf = 0u;
    bs_lock_lock(&a->slot_lock);
    if (snap_ovf) {
        uint32_t max_s = __atomic_load_n(&a->max_reg_slot, __ATOMIC_ACQUIRE);
        uint32_t lim   = (max_s < BS_ANVIL_MAX_SLOTS) ? (max_s + 1u) : BS_ANVIL_MAX_SLOTS;
        for (uint32_t s = 1u; s < lim; s++) {
            if (anvil_policy_advance_slot_locked(a, s)) {
                if (kept_cnt < 256u) kept[kept_cnt++] = s;
                else kept_ovf = 1u;
            }
        }
    } else {
        for (uint32_t i = 0u; i < snap_cnt; i++) {
            uint32_t s = snap[i];
            int dup = 0;
            for (uint32_t j = 0u; j < i; j++) {
                if (snap[j] == s) { dup = 1; break; }
            }
            if (!dup && anvil_policy_advance_slot_locked(a, s)) kept[kept_cnt++] = s;
        }
    }
    bs_lock_unlock(&a->slot_lock);
    anvil_pol_merge_retrack(a, kept, kept_cnt, kept_ovf);
}

int bs_anvil_tex_require_usage(bs_anvil_t *a, uint32_t slot, uint32_t need_bits,
                               uint32_t *out_new_active_usage) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) {
        if (out_new_active_usage) *out_new_active_usage = 0u;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    bs_lock_lock(&a->slot_lock);
    uint8_t sflags = __atomic_load_n(&a->slots[slot].flags, __ATOMIC_ACQUIRE);
    if (!(sflags & BS_ANVIL_TEX_VALID)) {
        bs_lock_unlock(&a->slot_lock);
        if (out_new_active_usage) *out_new_active_usage = 0u;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    anvil_tex_policy_t *p = &a->policy[slot];
    uint32_t bits        = need_bits & 0xFFu;
    uint32_t cur         = p->active_usage;
    int      was_memless = (sflags & BS_ANVIL_TEX_MEMORYLESS) != 0u;
    uint32_t missing     = bits & ~cur;
    int      breaks_ml   = was_memless && ((bits & kAnvilMemlessBreakMask) != 0u);
    if (missing == 0u && !breaks_ml) {
        bs_lock_unlock(&a->slot_lock);
        if (out_new_active_usage) *out_new_active_usage = cur;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    uint32_t next = cur | missing;
    p->deferred_usage &= (uint8_t)~missing;
    __atomic_fetch_add(&a->pol_usage_promotions, 1u, __ATOMIC_RELAXED);
    if (breaks_ml) {
        int drc = anvil_pol_demote_memless_locked(a, slot, next, out_new_active_usage);
        bs_lock_unlock(&a->slot_lock);
        return drc;
    }
    int was_lossless = (p->policy_flags & BS_ANVIL_TEX_POL_LOSSLESS) != 0u;
    int was_lossy    = (p->policy_flags & BS_ANVIL_TEX_POL_LOSSY) != 0u;
    int now_lossless = anvil_pol_is_lossless(next, (int)p->is_compressed);
    if (!now_lossless) {
        next &= ~BS_ANVIL_TEX_USE_LOSSY;
        if (was_lossy) {
            p->policy_flags &= (uint8_t)~BS_ANVIL_TEX_POL_LOSSY;
            anvil_pol_lossy_delta(a, 1, 0);
        }
    }
    p->active_usage = (uint16_t)(next & BS_ANVIL_TEX_USE_MASK);
    if ((next & BS_ANVIL_TEX_USE_SHADER_WRITE) != 0u) {
        p->policy_flags &= (uint8_t)~(BS_ANVIL_TEX_POL_MEMLESS_CAND | BS_ANVIL_TEX_POL_PROMOTE_MEMLESS);
        p->clean_streak  = 0u;
    }
    if (was_lossless && !now_lossless) {
        p->policy_flags &= (uint8_t)~BS_ANVIL_TEX_POL_LOSSLESS;
        anvil_pol_lossless_delta(a, 1, 0);
        __atomic_fetch_add(&a->pol_compression_broken, 1u, __ATOMIC_RELAXED);
    }
    bs_lock_unlock(&a->slot_lock);
    if (out_new_active_usage) *out_new_active_usage = next;
    return BS_ANVIL_TEX_ACT_PROMOTE_COPY;
}

int bs_anvil_tex_note_upload(bs_anvil_t *a, uint32_t slot, uint32_t *out_new_active_usage) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) {
        if (out_new_active_usage) *out_new_active_usage = 0u;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    bs_lock_lock(&a->slot_lock);
    if (!(__atomic_load_n(&a->slots[slot].flags, __ATOMIC_ACQUIRE) & BS_ANVIL_TEX_VALID)) {
        bs_lock_unlock(&a->slot_lock);
        if (out_new_active_usage) *out_new_active_usage = 0u;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    anvil_tex_policy_t *p = &a->policy[slot];
    int first_this_frame  = (p->frame_state & ANVIL_POL_FRAME_UPLOADED) == 0u;
    p->frame_state       |= ANVIL_POL_FRAME_UPLOADED;
    p->quiet_streak       = 0u;
    uint32_t cur          = p->active_usage;
    int      act          = BS_ANVIL_TEX_ACT_NONE;
    uint32_t out_u        = cur;
    int      eligible     = ((cur & (BS_ANVIL_TEX_USE_SHARED | BS_ANVIL_TEX_USE_MEMORYLESS |
                                     BS_ANVIL_TEX_USE_SHADER_WRITE)) == 0u &&
                             (p->policy_flags & (BS_ANVIL_TEX_POL_MEMLESS_CAND | BS_ANVIL_TEX_POL_PIN_SHARED)) == 0u &&
                             a->slots[slot].samples <= 1u &&
                             !anvil_pol_fmt_is_depth(a->slots[slot].fmt));
    if (eligible) {
        if (first_this_frame && p->upload_streak < 255u) p->upload_streak++;
        if (p->upload_streak >= BS_ANVIL_HOT_UPLOAD_FRAMES) {
            int was_lossless = (p->policy_flags & BS_ANVIL_TEX_POL_LOSSLESS) != 0u;
            int was_lossy    = (p->policy_flags & BS_ANVIL_TEX_POL_LOSSY) != 0u;
            out_u            = (cur & ~BS_ANVIL_TEX_USE_LOSSY) | BS_ANVIL_TEX_USE_SHARED;
            p->active_usage  = (uint16_t)(out_u & BS_ANVIL_TEX_USE_MASK);
            p->policy_flags  = (uint8_t)((p->policy_flags | BS_ANVIL_TEX_POL_HOT_SHARED) &
                                         ~(BS_ANVIL_TEX_POL_LOSSLESS | BS_ANVIL_TEX_POL_LOSSY));
            anvil_pol_lossless_delta(a, was_lossless, 0);
            anvil_pol_lossy_delta(a, was_lossy, 0);
            __atomic_fetch_add(&a->up_promoted_shared, 1ull, __ATOMIC_RELAXED);
            act = BS_ANVIL_TEX_ACT_MIGRATE_SHARED;
        }
    }
    bs_lock_unlock(&a->slot_lock);
    if (first_this_frame) anvil_policy_track_cand(a, slot);
    if (out_new_active_usage) *out_new_active_usage = out_u;
    return act;
}

int bs_anvil_tex_check_cold_demote(bs_anvil_t *a, uint32_t slot, uint32_t *out_new_active_usage) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) {
        if (out_new_active_usage) *out_new_active_usage = 0u;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    bs_lock_lock(&a->slot_lock);
    if (!(__atomic_load_n(&a->slots[slot].flags, __ATOMIC_ACQUIRE) & BS_ANVIL_TEX_VALID)) {
        bs_lock_unlock(&a->slot_lock);
        if (out_new_active_usage) *out_new_active_usage = 0u;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    anvil_tex_policy_t *p = &a->policy[slot];
    uint32_t cur = p->active_usage;
    if ((cur & BS_ANVIL_TEX_USE_SHARED) == 0u ||
        (p->policy_flags & BS_ANVIL_TEX_POL_HOT_SHARED) == 0u ||
        (p->policy_flags & BS_ANVIL_TEX_POL_PIN_SHARED) != 0u ||
        p->quiet_streak < BS_ANVIL_COLD_UPLOAD_FRAMES) {
        bs_lock_unlock(&a->slot_lock);
        if (out_new_active_usage) *out_new_active_usage = cur;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    uint32_t next   = cur & ~BS_ANVIL_TEX_USE_SHARED;
    p->active_usage = (uint16_t)(next & BS_ANVIL_TEX_USE_MASK);
    p->policy_flags &= (uint8_t)~BS_ANVIL_TEX_POL_HOT_SHARED;
    p->quiet_streak  = 0u;
    p->upload_streak = 0u;
    if (anvil_pol_is_lossless(next, (int)p->is_compressed)) {
        p->policy_flags |= BS_ANVIL_TEX_POL_LOSSLESS;
        anvil_pol_lossless_delta(a, 0, 1);
    }
    __atomic_fetch_add(&a->up_demoted_private, 1ull, __ATOMIC_RELAXED);
    bs_lock_unlock(&a->slot_lock);
    if (out_new_active_usage) *out_new_active_usage = next;
    return BS_ANVIL_TEX_ACT_MIGRATE_PRIVATE;
}

void bs_anvil_tex_note_pass_use(bs_anvil_t *a, uint32_t slot, int transient_only) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return;
    int need_track = 0;
    bs_lock_lock(&a->slot_lock);
    uint8_t sflags = __atomic_load_n(&a->slots[slot].flags, __ATOMIC_ACQUIRE);
    if ((sflags & BS_ANVIL_TEX_VALID) != 0u) {
        anvil_tex_policy_t *p = &a->policy[slot];
        if ((sflags & BS_ANVIL_TEX_MEMORYLESS) != 0u) {
            p->frame_state |= ANVIL_POL_MEMLESS_WRITTEN;
        } else if ((p->policy_flags & BS_ANVIL_TEX_POL_MEMLESS_CAND) != 0u) {
            if (transient_only) {
                if ((p->frame_state & ANVIL_POL_FRAME_USED_PASS) == 0u) need_track = 1;
                p->frame_state    |= ANVIL_POL_FRAME_USED_PASS;
                p->last_pass_frame = __atomic_load_n(&a->frame_seq, __ATOMIC_RELAXED);
            } else {
                p->frame_state  |= ANVIL_POL_FRAME_LOAD_OR_STORE;
                p->clean_streak  = 0u;
                __atomic_store_n(&p->policy_flags,
                                 (uint8_t)(p->policy_flags & ~BS_ANVIL_TEX_POL_PROMOTE_MEMLESS),
                                 __ATOMIC_RELEASE);
            }
        }
    }
    bs_lock_unlock(&a->slot_lock);
    if (need_track) anvil_policy_track_cand(a, slot);
}

int bs_anvil_tex_note_external_read(bs_anvil_t *a, uint32_t slot,
                                    uint32_t *out_new_active_usage) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) {
        if (out_new_active_usage) *out_new_active_usage = 0u;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    bs_lock_lock(&a->slot_lock);
    uint8_t sflags = __atomic_load_n(&a->slots[slot].flags, __ATOMIC_ACQUIRE);
    if (!(sflags & BS_ANVIL_TEX_VALID)) {
        bs_lock_unlock(&a->slot_lock);
        if (out_new_active_usage) *out_new_active_usage = 0u;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    anvil_tex_policy_t *p = &a->policy[slot];
    uint8_t npf = (uint8_t)((p->policy_flags | BS_ANVIL_TEX_POL_EXT_READ_SEEN) &
                            ~(BS_ANVIL_TEX_POL_MEMLESS_CAND | BS_ANVIL_TEX_POL_PROMOTE_MEMLESS));
    __atomic_store_n(&p->policy_flags, npf, __ATOMIC_RELEASE);
    p->clean_streak = 0u;
    p->frame_state |= ANVIL_POL_FRAME_LOAD_OR_STORE;
    if ((sflags & BS_ANVIL_TEX_MEMORYLESS) == 0u) {
        uint32_t cur = p->active_usage;
        bs_lock_unlock(&a->slot_lock);
        if (out_new_active_usage) *out_new_active_usage = cur;
        return BS_ANVIL_TEX_ACT_NONE;
    }
    int rc = anvil_pol_demote_memless_locked(a, slot, p->active_usage, out_new_active_usage);
    bs_lock_unlock(&a->slot_lock);
    return rc;
}

int bs_anvil_tex_should_promote_memless(const bs_anvil_t *a, uint32_t slot) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return 0;
    uint8_t sflags = __atomic_load_n(&a->slots[slot].flags, __ATOMIC_ACQUIRE);
    if (!(sflags & BS_ANVIL_TEX_VALID) || (sflags & BS_ANVIL_TEX_MEMORYLESS)) return 0;
    return (__atomic_load_n(&a->policy[slot].policy_flags, __ATOMIC_ACQUIRE) &
            BS_ANVIL_TEX_POL_PROMOTE_MEMLESS) ? 1 : 0;
}

void bs_anvil_get_tex_policy_stats(const bs_anvil_t *a, bs_anvil_tex_policy_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(a ? a->host_mem : NULL, out, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    if (!a) return;
    out->lossless_live      = __atomic_load_n(&a->pol_lossless_live, __ATOMIC_RELAXED);
    out->memless_promoted   = __atomic_load_n(&a->pol_memless_promoted, __ATOMIC_RELAXED);
    out->memless_demoted    = __atomic_load_n(&a->pol_memless_demoted, __ATOMIC_RELAXED);
    out->usage_promotions   = __atomic_load_n(&a->pol_usage_promotions, __ATOMIC_RELAXED);
    out->compression_broken = __atomic_load_n(&a->pol_compression_broken, __ATOMIC_RELAXED);
    out->demote_losses      = __atomic_load_n(&a->pol_demote_losses, __ATOMIC_RELAXED);
}
