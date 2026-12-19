/*
 * Blacksmith/core/src/bs_core_sync_profiler.h
 * Layer 0 pure leaf: opaque Metal 4 MTL4CounterHeap per-pass & per-dispatch GPU timestamp profiler.
 * ZERO dependency on bs_core_t or bs_core_encoder_t; struct body lives strictly in bs_core_profiler.mm.
 */
#ifndef BS_CORE_SYNC_PROFILER_H
#define BS_CORE_SYNC_PROFILER_H

#import <Metal/Metal.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_TS_PSO_ICB_PLAIN 0xFFFFFFFEu
#define BS_CORE_TS_PSO_ICB_DID   0xFFFFFFFDu
#define BS_CORE_TS_PSO_RT_BLAS   0xFFFFFFFCu
#define BS_CORE_TS_PSO_RT_TLAS   0xFFFFFFFBu
#define BS_CORE_TS_PSO_RT_REFIT  0xFFFFFFFAu
#define BS_CORE_TS_PSO_RT_COPY   0xFFFFFFF9u
#define BS_CORE_TS_PSO_BLIT      0xFFFFFFF8u

enum bs_core_prof_kind {
    BS_CORE_PROF_KIND_REND  = 0u,
    BS_CORE_PROF_KIND_BLIT  = 1u,
    BS_CORE_PROF_KIND_COMP  = 2u,
    BS_CORE_PROF_KIND_RT    = 3u,
    BS_CORE_PROF_KIND_ML    = 4u,
    BS_CORE_PROF_KIND_FX    = 5u,
    BS_CORE_PROF_KIND_COUNT = 6u
};

typedef struct bs_core_profiler bs_core_profiler_t;

bs_core_profiler_t *bs_core_profiler_create(id<MTLDevice> device,
                                            const char *cap_dir,
                                            int want_pass_timing,
                                            uint64_t target_frame,
                                            int is_primary,
                                            int precise_disps);
void     bs_core_profiler_destroy(bs_core_profiler_t *p, uint64_t done_n,
                                  const char *icb_str, uint64_t cpu_fb_total);

int      bs_core_profiler_is_recording(const bs_core_profiler_t *p);
int      bs_core_profiler_needs_dump(const bs_core_profiler_t *p);
int      bs_core_profiler_is_window_active(const bs_core_profiler_t *p);
uint32_t bs_core_profiler_done_slot(const bs_core_profiler_t *p);
uint64_t bs_core_profiler_done_frame(const bs_core_profiler_t *p);

int      bs_core_profiler_begin_window(bs_core_profiler_t *p, const char *out_path, int precise_disps);
void     bs_core_profiler_end_window(bs_core_profiler_t *p, uint64_t done_n,
                                     const char *icb_str, uint64_t cpu_fb_total);

void     bs_core_profiler_maybe_begin_frame(bs_core_profiler_t *p, uint64_t next_frame_n);
void     bs_core_profiler_mark_committed(bs_core_profiler_t *p, uint64_t frame_n, uint32_t cur_slot);
void     bs_core_profiler_signal_async(bs_core_profiler_t *p, id<MTL4CommandQueue> queue);
void     bs_core_profiler_dump_if_ready(bs_core_profiler_t *p, uint64_t done_n, int force,
                                        const char *icb_str, uint64_t cpu_fb_total);

void     bs_core_profiler_begin_pass(bs_core_profiler_t *p, id<MTL4CommandBuffer> cb,
                                     uint32_t kind, uint32_t c0, uint32_t c1, uint32_t c2,
                                     uint32_t d, uint32_t w, uint32_t h, uint32_t ls);
void     bs_core_profiler_tag_pass_barrier(bs_core_profiler_t *p, uint32_t bar_kind);
void     bs_core_profiler_end_pass(bs_core_profiler_t *p, id<MTL4CommandBuffer> cb, uint32_t draws);

int32_t  bs_core_profiler_begin_disp(bs_core_profiler_t *p, id<MTL4ComputeCommandEncoder> enc,
                                     uint32_t pso_slot, uint16_t is_ind);
void     bs_core_profiler_end_disp(bs_core_profiler_t *p, id<MTL4ComputeCommandEncoder> enc, int32_t di);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_SYNC_PROFILER_H */
