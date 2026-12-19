/*
 * Blacksmith/bellows/contract/bs_bellows_audio.h
 * Sealed Pure-C23 Darwin CoreAudio Real-Time PCM Output Owner API (Bellows).
 *
 * Sole owner of AudioToolbox / AudioUnit real-time audio output on macOS,
 * backed by a lock-free single-producer / single-consumer (SPSC) PCM ring
 * buffer with zero locks or heap allocations on the CoreAudio render thread.
 *
 * Pure C23 public contract: ZERO Metal, ZERO Objective-C, ZERO AudioToolbox
 * or CoreAudio headers, ZERO static inline, ZERO mutable globals.
 */
#ifndef BS_BELLOWS_AUDIO_H
#define BS_BELLOWS_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Compiler-enforced opaque handle (struct body lives strictly in bellows/src/bs_bellows_audio.c). */
typedef struct bs_audio_stream bs_audio_stream_t;

typedef enum bs_audio_fmt {
    BS_AUDIO_FMT_F32 = 0u, /* Interleaved 32-bit IEEE-754 float PCM [-1.0, 1.0] */
    BS_AUDIO_FMT_S16 = 1u  /* Interleaved 16-bit signed integer PCM [-32768, 32767] */
} bs_audio_fmt_t;

#define BS_AUDIO_FLAG_START_PAUSED (1u << 0) /* Create stream paused (zeroes output until resumed) */
#define BS_AUDIO_FLAG_NULL_SINK    (1u << 1) /* No-hardware sink for deterministic headless tests */

typedef struct bs_audio_stream_desc {
    uint32_t sample_rate; /* Hz in [8000, 192000]; 0 -> default 48000 Hz */
    uint32_t channels;    /* Channel count in [1, 8]; 0 -> default 2 (stereo) */
    uint32_t fmt;         /* bs_audio_fmt_t (BS_AUDIO_FMT_F32 or BS_AUDIO_FMT_S16) */
    uint32_t ring_frames; /* Ring capacity in frames; 0 -> ~40 ms; rounded to pow2 in [256, 1048576] */
    uint32_t flags;       /* Bitmask of BS_AUDIO_FLAG_* */
} bs_audio_stream_desc_t;

typedef struct bs_audio_stats {
    uint64_t frames_written; /* Cumulative frames accepted into the SPSC ring */
    uint64_t frames_played;  /* Cumulative frames consumed by the output callback */
    uint64_t underruns;      /* Render callbacks that ran dry (tail zero-filled) */
    uint64_t overruns;       /* Push calls truncated because the ring was full */
    uint32_t sample_rate;    /* Active stream sample rate (Hz) */
    uint32_t channels;       /* Active channel count */
    uint32_t ring_frames;    /* Power-of-two ring capacity in frames */
    uint32_t queued_frames;  /* Approximate frames currently queued for playback */
    uint32_t paused;         /* 1 if paused, 0 if active */
    uint32_t hw_active;      /* 1 if backed by live CoreAudio DefaultOutput, 0 for NULL sink */
} bs_audio_stats_t;

/* Creates and starts a real-time CoreAudio output stream (or NULL sink). NULL on invalid/HW error. */
bs_audio_stream_t *bs_audio_stream_create(const bs_audio_stream_desc_t *desc);

/* Stops the CoreAudio unit, waits for callback quiesce, and frees all resources. Safe on NULL. */
void bs_audio_stream_destroy(bs_audio_stream_t *stream);

/* Non-blocking push of interleaved PCM frames (in stream's configured fmt).
 * Returns the exact number of frames accepted (may be < frame_count on ring overrun). */
uint32_t bs_audio_stream_push(bs_audio_stream_t *stream, const void *frames, uint32_t frame_count);

/* Pulls rendered interleaved F32 frames from a BS_AUDIO_FLAG_NULL_SINK stream through
 * the same lock-free ring, gain, pause, flush, and underrun path used by CoreAudio.
 * Returns frame_count on a valid NULL-sink stream, or 0 on invalid args / live HW streams. */
uint32_t bs_audio_stream_pull_f32(bs_audio_stream_t *stream, float *out_frames, uint32_t frame_count);

/* Lock-free drop of all currently queued frames without stopping the audio hardware. */
void bs_audio_stream_flush(bs_audio_stream_t *stream);

/* Pauses (non-zero) or resumes (0) playback; paused callbacks output silence without draining ring. */
void bs_audio_stream_set_paused(bs_audio_stream_t *stream, int paused);

/* Sets linear playback gain clamped to [0.0f, 4.0f] (NaN/negative -> 0.0f). Default is 1.0f. */
void bs_audio_stream_set_volume(bs_audio_stream_t *stream, float volume);

/* Returns current queued frames (for A/V sync pacing) and writable free frames in the ring. */
uint32_t bs_audio_stream_queued_frames(const bs_audio_stream_t *stream);
uint32_t bs_audio_stream_free_frames(const bs_audio_stream_t *stream);

/* Copies a consistent telemetry snapshot into *out. Safe on NULL stream (zeroes *out). */
void bs_audio_stream_get_stats(const bs_audio_stream_t *stream, bs_audio_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_AUDIO_H */
