/*
 * Blacksmith/bellows/src/bs_bellows_audio.c
 * Bellows pure-C23 Darwin CoreAudio real-time PCM output owner.
 *
 * Uses AudioToolbox AudioUnit (kAudioUnitSubType_DefaultOutput) with a
 * wait-free single-producer / single-consumer (SPSC) power-of-two float32 ring
 * buffer so the CoreAudio IO render thread performs zero locks and zero heap
 * allocations.
 *
 * ZERO Metal, ZERO Objective-C, ZERO Core/Nibbler upward deps,
 * ZERO mutable globals (Gate A6a), ZERO raw libc memory primitives (Gate A21).
 */
#include "bs_bellows_audio.h"
#include "bs_bellows_mem_ops.h"

#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>

#define BS_AUDIO_MIN_RATE       8000u
#define BS_AUDIO_MAX_RATE       192000u
#define BS_AUDIO_DEFAULT_RATE   48000u
#define BS_AUDIO_MIN_CH         1u
#define BS_AUDIO_MAX_CH         8u
#define BS_AUDIO_DEFAULT_CH     2u
#define BS_AUDIO_MIN_RING       256u
#define BS_AUDIO_MAX_RING       (1u << 20) /* 1,048,576 frames */
#define BS_AUDIO_MAX_GAIN       4.0f
#define BS_AUDIO_VALID_FLAGS    (BS_AUDIO_FLAG_START_PAUSED | BS_AUDIO_FLAG_NULL_SINK)

struct bs_audio_stream {
    uint32_t  sample_rate;
    uint32_t  channels;
    uint32_t  fmt;
    uint32_t  ring_frames; /* Power of two */
    uint32_t  ring_mask;   /* ring_frames - 1 */
    uint32_t  hw_active;

    float    *ring;        /* Interleaved float32 storage [ring_frames * channels] */
    AudioUnit unit;        /* Valid iff hw_active != 0 */

    /* SPSC cursors & control atomics (producer writes write_pos/discard_until;
     * consumer writes read_pos when hw_active != 0). */
    uint64_t  write_pos;
    uint64_t  read_pos;
    uint64_t  discard_until;
    uint32_t  paused;
    uint32_t  volume_bits;

    /* Telemetry counters */
    uint64_t  frames_written;
    uint64_t  frames_played;
    uint64_t  underruns;
    uint64_t  overruns;
};

static uint32_t audio_f32_to_bits(float v) {
    union { float f; uint32_t u; } box;
    box.f = v;
    return box.u;
}

static float audio_bits_to_f32(uint32_t bits) {
    union { float f; uint32_t u; } box;
    box.u = bits;
    return box.f;
}

static uint32_t audio_next_pow2_clamped(uint32_t v) {
    if (v <= BS_AUDIO_MIN_RING) return BS_AUDIO_MIN_RING;
    if (v >= BS_AUDIO_MAX_RING) return BS_AUDIO_MAX_RING;
    uint32_t p = BS_AUDIO_MIN_RING;
    while (p < v && p < BS_AUDIO_MAX_RING) {
        p <<= 1u;
    }
    return p;
}

static float audio_clamp_gain(float volume) {
    if (isnan(volume) || isinf(volume) || volume <= 0.0f) return 0.0f;
    if (volume > BS_AUDIO_MAX_GAIN) return BS_AUDIO_MAX_GAIN;
    return volume;
}

static void audio_copy_scaled(float *dst, const float *src, uint32_t sample_count, float gain) {
    if (sample_count == 0u) return;
    if (gain == 0.0f) {
        (void)bs_mem_zero(nullptr, dst, (uint64_t)sample_count * sizeof(float));
        return;
    }
    if (gain == 1.0f) {
        (void)bs_mem_copy(nullptr, dst, (uint64_t)sample_count * sizeof(float),
                          src, (uint64_t)sample_count * sizeof(float));
        return;
    }
    for (uint32_t i = 0u; i < sample_count; i++) {
        dst[i] = src[i] * gain;
    }
}

static void audio_zero_buffer_list(AudioBufferList *io_data) {
    if (!io_data) return;
    for (uint32_t i = 0u; i < io_data->mNumberBuffers; i++) {
        if (io_data->mBuffers[i].mData && io_data->mBuffers[i].mDataByteSize > 0u) {
            (void)bs_mem_zero(nullptr, io_data->mBuffers[i].mData,
                              (uint64_t)io_data->mBuffers[i].mDataByteSize);
        }
    }
}

/* Shared single-consumer render core: ZERO locks, ZERO heap allocations, ZERO syscalls. */
static void audio_render_into_f32(bs_audio_stream_t *s, float *out, uint32_t req) {
    uint64_t r = __atomic_load_n(&s->read_pos, __ATOMIC_RELAXED);
    uint64_t d = __atomic_load_n(&s->discard_until, __ATOMIC_ACQUIRE);
    if (d > r) {
        r = d;
        __atomic_store_n(&s->read_pos, r, __ATOMIC_RELEASE);
    }

    if (__atomic_load_n(&s->paused, __ATOMIC_ACQUIRE) != 0u) {
        (void)bs_mem_zero(nullptr, out, (uint64_t)req * s->channels * sizeof(float));
        return;
    }

    uint64_t w = __atomic_load_n(&s->write_pos, __ATOMIC_ACQUIRE);
    uint64_t avail = (w > r) ? (w - r) : 0ull;
    uint32_t take = (avail < (uint64_t)req) ? (uint32_t)avail : req;
    float gain = audio_bits_to_f32(__atomic_load_n(&s->volume_bits, __ATOMIC_RELAXED));

    if (take > 0u) {
        uint32_t idx   = (uint32_t)(r & (uint64_t)s->ring_mask);
        uint32_t first = s->ring_frames - idx;
        if (first > take) first = take;
        uint32_t second = take - first;

        audio_copy_scaled(out, s->ring + ((size_t)idx * s->channels),
                          first * s->channels, gain);
        if (second > 0u) {
            audio_copy_scaled(out + ((size_t)first * s->channels), s->ring,
                              second * s->channels, gain);
        }
        __atomic_store_n(&s->read_pos, r + (uint64_t)take, __ATOMIC_RELEASE);
        __atomic_fetch_add(&s->frames_played, (uint64_t)take, __ATOMIC_RELAXED);
    }

    if (take < req) {
        uint32_t tail_samples = (req - take) * s->channels;
        (void)bs_mem_zero(nullptr, out + ((size_t)take * s->channels),
                          (uint64_t)tail_samples * sizeof(float));
        __atomic_fetch_add(&s->underruns, 1ull, __ATOMIC_RELAXED);
    }
}

/* Real-time CoreAudio render callback: ZERO locks, ZERO heap allocations, ZERO syscalls. */
static OSStatus audio_render_cb(void *in_ref_con,
                                AudioUnitRenderActionFlags *io_action_flags,
                                const AudioTimeStamp *in_time_stamp,
                                UInt32 in_bus_number,
                                UInt32 in_number_frames,
                                AudioBufferList *io_data) {
    (void)io_action_flags;
    (void)in_time_stamp;
    (void)in_bus_number;
    bs_audio_stream_t *s = (bs_audio_stream_t *)in_ref_con;
    if (!s || !io_data || io_data->mNumberBuffers == 0u) return noErr;

    float *out = (float *)io_data->mBuffers[0].mData;
    uint32_t max_frames = (s->channels > 0u)
                              ? (io_data->mBuffers[0].mDataByteSize /
                                 (s->channels * (uint32_t)sizeof(float)))
                              : 0u;
    uint32_t req = (in_number_frames < max_frames) ? in_number_frames : max_frames;
    if (!out || req == 0u) {
        audio_zero_buffer_list(io_data);
        return noErr;
    }
    audio_render_into_f32(s, out, req);
    return noErr;
}

static int audio_start_coreaudio_unit(bs_audio_stream_t *s) {
    AudioComponentDescription acd;
    (void)bs_mem_zero(nullptr, &acd, sizeof(acd));
    acd.componentType         = kAudioUnitType_Output;
    acd.componentSubType      = kAudioUnitSubType_DefaultOutput;
    acd.componentManufacturer = kAudioUnitManufacturer_Apple;

    AudioComponent comp = AudioComponentFindNext(nullptr, &acd);
    if (!comp) return -1;

    AudioUnit unit = nullptr;
    if (AudioComponentInstanceNew(comp, &unit) != noErr || !unit) return -1;

    AudioStreamBasicDescription asbd;
    (void)bs_mem_zero(nullptr, &asbd, sizeof(asbd));
    asbd.mSampleRate       = (Float64)s->sample_rate;
    asbd.mFormatID         = kAudioFormatLinearPCM;
    asbd.mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    asbd.mBytesPerPacket   = s->channels * (uint32_t)sizeof(float);
    asbd.mFramesPerPacket  = 1u;
    asbd.mBytesPerFrame    = s->channels * (uint32_t)sizeof(float);
    asbd.mChannelsPerFrame = s->channels;
    asbd.mBitsPerChannel   = 32u;

    OSStatus st = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                       kAudioUnitScope_Input, 0u,
                                       &asbd, (UInt32)sizeof(asbd));
    if (st != noErr) {
        (void)AudioComponentInstanceDispose(unit);
        return -1;
    }

    AURenderCallbackStruct cb = { .inputProc = audio_render_cb, .inputProcRefCon = s };
    st = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback,
                              kAudioUnitScope_Input, 0u, &cb, (UInt32)sizeof(cb));
    if (st != noErr) {
        (void)AudioComponentInstanceDispose(unit);
        return -1;
    }

    if (AudioUnitInitialize(unit) != noErr) {
        (void)AudioComponentInstanceDispose(unit);
        return -1;
    }
    if (AudioOutputUnitStart(unit) != noErr) {
        (void)AudioUnitUninitialize(unit);
        (void)AudioComponentInstanceDispose(unit);
        return -1;
    }
    s->unit      = unit;
    s->hw_active = 1u;
    return 0;
}

static void audio_write_ring_chunk(bs_audio_stream_t *s, uint32_t dst_frame,
                                   const void *src_frames, uint32_t src_frame_off,
                                   uint32_t count) {
    if (count == 0u) return;
    float *dst = s->ring + ((size_t)dst_frame * s->channels);
    uint32_t sample_count = count * s->channels;
    if (s->fmt == BS_AUDIO_FMT_F32) {
        const float *src = ((const float *)src_frames) + ((size_t)src_frame_off * s->channels);
        (void)bs_mem_copy(nullptr, dst, (uint64_t)sample_count * sizeof(float),
                          src, (uint64_t)sample_count * sizeof(float));
        return;
    }
    const int16_t *src16 = ((const int16_t *)src_frames) + ((size_t)src_frame_off * s->channels);
    const float kInv32768 = 1.0f / 32768.0f;
    for (uint32_t i = 0u; i < sample_count; i++) {
        dst[i] = (float)src16[i] * kInv32768;
    }
}

static int audio_validate_desc(const bs_audio_stream_desc_t *desc,
                               uint32_t *out_rate, uint32_t *out_ch,
                               uint32_t *out_fmt, uint32_t *out_ring,
                               uint32_t *out_flags) {
    uint32_t rate  = (desc && desc->sample_rate != 0u) ? desc->sample_rate : BS_AUDIO_DEFAULT_RATE;
    uint32_t ch    = (desc && desc->channels != 0u)    ? desc->channels    : BS_AUDIO_DEFAULT_CH;
    uint32_t fmt   = desc ? desc->fmt : BS_AUDIO_FMT_F32;
    uint32_t flags = desc ? desc->flags : 0u;
    if (rate < BS_AUDIO_MIN_RATE || rate > BS_AUDIO_MAX_RATE) return -1;
    if (ch < BS_AUDIO_MIN_CH || ch > BS_AUDIO_MAX_CH) return -1;
    if (fmt != BS_AUDIO_FMT_F32 && fmt != BS_AUDIO_FMT_S16) return -1;
    if ((flags & ~BS_AUDIO_VALID_FLAGS) != 0u) return -1;

    uint32_t req_ring = (desc && desc->ring_frames != 0u)
                            ? desc->ring_frames
                            : (rate / 25u); /* ~40 ms default buffer */
    *out_rate  = rate;
    *out_ch    = ch;
    *out_fmt   = fmt;
    *out_ring  = audio_next_pow2_clamped(req_ring);
    *out_flags = flags;
    return 0;
}

bs_audio_stream_t *bs_audio_stream_create(const bs_audio_stream_desc_t *desc) {
    uint32_t rate = 0u, ch = 0u, fmt = 0u, ring_frames = 0u, flags = 0u;
    if (audio_validate_desc(desc, &rate, &ch, &fmt, &ring_frames, &flags) != 0) {
        return nullptr;
    }

    bs_audio_stream_t *s = (bs_audio_stream_t *)bs_mem_host_calloc(nullptr, 1u, sizeof(*s));
    if (!s) return nullptr;

    uint64_t total_samples = (uint64_t)ring_frames * (uint64_t)ch;
    s->ring = (float *)bs_mem_host_calloc(nullptr, total_samples, sizeof(float));
    if (!s->ring) {
        bs_mem_host_free(nullptr, s);
        return nullptr;
    }

    s->sample_rate = rate;
    s->channels    = ch;
    s->fmt         = fmt;
    s->ring_frames = ring_frames;
    s->ring_mask   = ring_frames - 1u;
    __atomic_store_n(&s->paused, (flags & BS_AUDIO_FLAG_START_PAUSED) ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&s->volume_bits, audio_f32_to_bits(1.0f), __ATOMIC_RELAXED);

    if ((flags & BS_AUDIO_FLAG_NULL_SINK) == 0u) {
        if (audio_start_coreaudio_unit(s) != 0) {
            bs_mem_host_free(nullptr, s->ring);
            bs_mem_host_free(nullptr, s);
            return nullptr;
        }
    }
    return s;
}

void bs_audio_stream_destroy(bs_audio_stream_t *s) {
    if (!s) return;
    if (s->hw_active && s->unit) {
        (void)AudioOutputUnitStop(s->unit);
        (void)AudioUnitUninitialize(s->unit);
        (void)AudioComponentInstanceDispose(s->unit);
        s->unit      = nullptr;
        s->hw_active = 0u;
    }
    bs_mem_host_free(nullptr, s->ring);
    s->ring = nullptr;
    bs_mem_host_free(nullptr, s);
}

uint32_t bs_audio_stream_push(bs_audio_stream_t *s, const void *frames, uint32_t frame_count) {
    if (!s || !frames || frame_count == 0u) return 0u;
    uint64_t w = __atomic_load_n(&s->write_pos, __ATOMIC_RELAXED);
    uint64_t r = __atomic_load_n(&s->read_pos, __ATOMIC_ACQUIRE);
    uint64_t used = (w >= r) ? (w - r) : (uint64_t)s->ring_frames;
    uint32_t space = (used < (uint64_t)s->ring_frames)
                         ? (uint32_t)((uint64_t)s->ring_frames - used)
                         : 0u;
    uint32_t accept = (frame_count <= space) ? frame_count : space;
    if (accept < frame_count) {
        __atomic_fetch_add(&s->overruns, 1ull, __ATOMIC_RELAXED);
    }
    if (accept == 0u) return 0u;

    uint32_t idx   = (uint32_t)(w & (uint64_t)s->ring_mask);
    uint32_t first = s->ring_frames - idx;
    if (first > accept) first = accept;
    uint32_t second = accept - first;

    audio_write_ring_chunk(s, idx, frames, 0u, first);
    if (second > 0u) {
        audio_write_ring_chunk(s, 0u, frames, first, second);
    }

    __atomic_store_n(&s->write_pos, w + (uint64_t)accept, __ATOMIC_RELEASE);
    __atomic_fetch_add(&s->frames_written, (uint64_t)accept, __ATOMIC_RELAXED);
    return accept;
}

uint32_t bs_audio_stream_pull_f32(bs_audio_stream_t *s, float *out_frames, uint32_t frame_count) {
    if (!s || !out_frames || frame_count == 0u || s->hw_active != 0u) return 0u;
    audio_render_into_f32(s, out_frames, frame_count);
    return frame_count;
}

void bs_audio_stream_flush(bs_audio_stream_t *s) {
    if (!s) return;
    uint64_t w = __atomic_load_n(&s->write_pos, __ATOMIC_RELAXED);
    __atomic_store_n(&s->discard_until, w, __ATOMIC_RELEASE);
    if (!s->hw_active) {
        __atomic_store_n(&s->read_pos, w, __ATOMIC_RELEASE);
    }
}

void bs_audio_stream_set_paused(bs_audio_stream_t *s, int paused) {
    if (!s) return;
    __atomic_store_n(&s->paused, paused ? 1u : 0u, __ATOMIC_RELEASE);
}

void bs_audio_stream_set_volume(bs_audio_stream_t *s, float volume) {
    if (!s) return;
    __atomic_store_n(&s->volume_bits, audio_f32_to_bits(audio_clamp_gain(volume)), __ATOMIC_RELEASE);
}

uint32_t bs_audio_stream_queued_frames(const bs_audio_stream_t *s) {
    if (!s) return 0u;
    uint64_t w = __atomic_load_n(&s->write_pos, __ATOMIC_ACQUIRE);
    uint64_t r = __atomic_load_n(&s->read_pos, __ATOMIC_ACQUIRE);
    uint64_t d = __atomic_load_n(&s->discard_until, __ATOMIC_ACQUIRE);
    uint64_t eff_r = (d > r) ? d : r;
    if (w <= eff_r) return 0u;
    uint64_t q = w - eff_r;
    return (q > (uint64_t)s->ring_frames) ? s->ring_frames : (uint32_t)q;
}

uint32_t bs_audio_stream_free_frames(const bs_audio_stream_t *s) {
    if (!s) return 0u;
    uint64_t w = __atomic_load_n(&s->write_pos, __ATOMIC_ACQUIRE);
    uint64_t r = __atomic_load_n(&s->read_pos, __ATOMIC_ACQUIRE);
    uint64_t used = (w >= r) ? (w - r) : (uint64_t)s->ring_frames;
    if (used >= (uint64_t)s->ring_frames) return 0u;
    return (uint32_t)((uint64_t)s->ring_frames - used);
}

void bs_audio_stream_get_stats(const bs_audio_stream_t *s, bs_audio_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(nullptr, out, sizeof(*out));
    if (!s) return;
    out->frames_written = __atomic_load_n(&s->frames_written, __ATOMIC_RELAXED);
    out->frames_played  = __atomic_load_n(&s->frames_played, __ATOMIC_RELAXED);
    out->underruns      = __atomic_load_n(&s->underruns, __ATOMIC_RELAXED);
    out->overruns       = __atomic_load_n(&s->overruns, __ATOMIC_RELAXED);
    out->sample_rate    = s->sample_rate;
    out->channels       = s->channels;
    out->ring_frames    = s->ring_frames;
    out->queued_frames  = bs_audio_stream_queued_frames(s);
    out->paused         = __atomic_load_n(&s->paused, __ATOMIC_ACQUIRE);
    out->hw_active      = s->hw_active;
}
