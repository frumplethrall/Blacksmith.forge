/*
 * Blacksmith/forge/contract/bs_forge_audio_contract.h
 * Forge Doorway: forge_audio -> bellows CoreAudio direct A -> B.
 *
 * Pure-C23 const function-pointer table resolving once at boot/create time
 * straight into Bellows CoreAudio PCM output (bs_bellows_audio.h) — ZERO
 * forwarding wrappers, ZERO per-call lookup, ZERO AudioToolbox header leak.
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, or Core headers.
 */
#ifndef BS_FORGE_AUDIO_CONTRACT_H
#define BS_FORGE_AUDIO_CONTRACT_H

#include "bs_bellows_audio.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_AUDIO_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_AUDIO_V1      "forge.audio.v1"

typedef struct bs_forge_audio_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Direct A -> B into bellows/src/bs_bellows_audio.c (resolved once at boot, zero wrappers) */
    bs_audio_stream_t *(*create_stream)(const bs_audio_stream_desc_t *desc);
    void               (*destroy_stream)(bs_audio_stream_t *stream);
    uint32_t           (*push_frames)(bs_audio_stream_t *stream, const void *frames,
                                      uint32_t frame_count);
    uint32_t           (*pull_f32)(bs_audio_stream_t *stream, float *out_frames,
                                   uint32_t frame_count);
    void               (*flush)(bs_audio_stream_t *stream);
    void               (*set_paused)(bs_audio_stream_t *stream, int paused);
    void               (*set_volume)(bs_audio_stream_t *stream, float volume);
    uint32_t           (*queued_frames)(const bs_audio_stream_t *stream);
    uint32_t           (*free_frames)(const bs_audio_stream_t *stream);
    void               (*get_stats)(const bs_audio_stream_t *stream, bs_audio_stats_t *out);
} bs_forge_audio_contract_v1_t;

/* Boot-published direct const doorway ("forge.audio.v1"). */
typedef struct bs_forge_audio_service_v1 {
    uint32_t                            size;
    uint32_t                            abi_version; /* BS_FORGE_AUDIO_CONTRACT_ABI_V1 */
    const bs_forge_audio_contract_v1_t *vt;
} bs_forge_audio_service_v1_t;

/* Populates `out` at boot/create time with direct Bellows audio pointers (zero wrappers). Returns 0 on OK. */
int bs_forge_audio_resolve_v1(bs_forge_audio_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_AUDIO_CONTRACT_H */
