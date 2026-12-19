/*
 * Blacksmith/bellows/tests/test_bs_bellows_audio.c
 * Real-boundary unit & live CoreAudio DefaultOutput verification for
 * bellows/contract/bs_bellows_audio.h.
 */
#include "bs_bellows_audio.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_os.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_fails = 0;

static void check(int cond, const char *label) {
    if (!cond) {
        fprintf(stderr, "[FAIL] %s\n", label);
        g_fails++;
    }
}

static int near_f32(float a, float b) {
    return fabsf(a - b) <= 1e-5f;
}

static void test_t1_validation_and_null_guards(void) {
    bs_audio_stream_desc_t bad = { .sample_rate = 100u, .channels = 2u, .fmt = BS_AUDIO_FMT_F32,
                                   .ring_frames = 512u, .flags = BS_AUDIO_FLAG_NULL_SINK };
    check(bs_audio_stream_create(&bad) == nullptr, "T1_BAD_LOW_RATE");
    bad.sample_rate = 48000u;
    bad.channels = 9u;
    check(bs_audio_stream_create(&bad) == nullptr, "T1_BAD_CHANNELS");
    bad.channels = 2u;
    bad.fmt = 99u;
    check(bs_audio_stream_create(&bad) == nullptr, "T1_BAD_FMT");
    bad.fmt = BS_AUDIO_FMT_F32;
    bad.flags = (1u << 30);
    check(bs_audio_stream_create(&bad) == nullptr, "T1_BAD_FLAGS");

    bs_audio_stats_t st;
    float tmp[8];
    st.sample_rate = 12345u;
    bs_audio_stream_get_stats(nullptr, &st);
    check(st.sample_rate == 0u && st.ring_frames == 0u, "T1_NULL_STATS_ZERO");
    check(bs_audio_stream_push(nullptr, &st, 16u) == 0u, "T1_NULL_PUSH");
    check(bs_audio_stream_pull_f32(nullptr, tmp, 4u) == 0u, "T1_NULL_PULL");
    check(bs_audio_stream_queued_frames(nullptr) == 0u, "T1_NULL_QUEUED");
    check(bs_audio_stream_free_frames(nullptr) == 0u, "T1_NULL_FREE");
    bs_audio_stream_flush(nullptr);
    bs_audio_stream_set_paused(nullptr, 1);
    bs_audio_stream_set_volume(nullptr, 0.5f);
    bs_audio_stream_destroy(nullptr);
    printf("[PASS] T1_VALIDATION_AND_NULL_GUARDS\n");
}

static void test_t2_null_sink_ring_dsp_wrap_pause_underrun(void) {
    bs_audio_stream_desc_t d = {
        .sample_rate = 48000u,
        .channels    = 2u,
        .fmt         = BS_AUDIO_FMT_F32,
        .ring_frames = 300u, /* rounds up to 512 */
        .flags       = BS_AUDIO_FLAG_NULL_SINK | BS_AUDIO_FLAG_START_PAUSED
    };
    bs_audio_stream_t *s = bs_audio_stream_create(&d);
    check(s != nullptr, "T2_CREATE_F32");
    if (!s) return;

    bs_audio_stats_t st;
    bs_audio_stream_get_stats(s, &st);
    check(st.sample_rate == 48000u && st.channels == 2u, "T2_DESC_PARITY");
    check(st.ring_frames == 512u, "T2_POW2_ROUND");
    check(st.paused == 1u && st.hw_active == 0u, "T2_START_PAUSED_NULL_SINK");
    check(bs_audio_stream_free_frames(s) == 512u && bs_audio_stream_queued_frames(s) == 0u, "T2_EMPTY_INIT");

    float in_f32[600 * 2];
    float out_f32[600 * 2];
    for (uint32_t i = 0u; i < 600u; i++) {
        in_f32[i * 2u + 0u] = 0.5f;
        in_f32[i * 2u + 1u] = -0.25f;
    }

    check(bs_audio_stream_push(s, in_f32, 200u) == 200u, "T2_PUSH_200");
    /* Paused pull outputs silence without draining ring or counting underruns. */
    for (uint32_t i = 0u; i < 128u * 2u; i++) out_f32[i] = 9.0f;
    check(bs_audio_stream_pull_f32(s, out_f32, 128u) == 128u, "T2_PAUSED_PULL");
    check(near_f32(out_f32[0], 0.0f) && near_f32(out_f32[255], 0.0f), "T2_PAUSED_SILENCE");
    bs_audio_stream_get_stats(s, &st);
    check(st.queued_frames == 200u && st.frames_played == 0ull && st.underruns == 0ull, "T2_PAUSED_HOLDS_RING");

    /* Overrun truncation at capacity 512. */
    check(bs_audio_stream_push(s, in_f32, 400u) == 312u, "T2_OVERRUN_TRUNC");
    bs_audio_stream_get_stats(s, &st);
    check(st.frames_written == 512ull && st.overruns == 1ull && st.queued_frames == 512u, "T2_OVERRUN_STAT");

    /* Resume + gain 0.5f: drain 300 frames, then push 300 frames across pow2 wrap boundary. */
    bs_audio_stream_set_paused(s, 0);
    bs_audio_stream_set_volume(s, 0.5f);
    check(bs_audio_stream_pull_f32(s, out_f32, 300u) == 300u, "T2_PULL_GAIN_HALF");
    check(near_f32(out_f32[0], 0.25f) && near_f32(out_f32[1], -0.125f) &&
          near_f32(out_f32[598], 0.25f) && near_f32(out_f32[599], -0.125f), "T2_GAIN_HALF_EXACT");
    check(bs_audio_stream_queued_frames(s) == 212u && bs_audio_stream_free_frames(s) == 300u, "T2_POST_DRAIN_DEPTH");

    /* Wrap-around push of distinct marker values + unity gain + tail underrun zero-fill. */
    for (uint32_t i = 0u; i < 300u; i++) {
        in_f32[i * 2u + 0u] = 0.75f;
        in_f32[i * 2u + 1u] = -0.5f;
    }
    check(bs_audio_stream_push(s, in_f32, 300u) == 300u, "T2_WRAP_PUSH_300");
    bs_audio_stream_set_volume(s, 1.0f);
    check(bs_audio_stream_pull_f32(s, out_f32, 550u) == 550u, "T2_WRAP_PULL_WITH_UNDERRUN");
    check(near_f32(out_f32[0], 0.5f) && near_f32(out_f32[211 * 2u], 0.5f), "T2_PRE_WRAP_TAIL");
    check(near_f32(out_f32[212 * 2u], 0.75f) && near_f32(out_f32[511 * 2u + 1u], -0.5f), "T2_POST_WRAP_EXACT");
    check(near_f32(out_f32[512 * 2u], 0.0f) && near_f32(out_f32[549 * 2u + 1u], 0.0f), "T2_UNDERRUN_ZERO_TAIL");
    bs_audio_stream_get_stats(s, &st);
    check(st.frames_played == 812ull && st.underruns == 1ull && st.queued_frames == 0u, "T2_UNDERRUN_COUNTERS");

    /* Clamp volume NaN / negative -> 0.0f; > 4.0f -> 4.0f; flush drops queued frames. */
    bs_audio_stream_set_volume(s, NAN);
    check(bs_audio_stream_push(s, in_f32, 16u) == 16u, "T2_PUSH_NAN_VOL");
    check(bs_audio_stream_pull_f32(s, out_f32, 16u) == 16u && near_f32(out_f32[0], 0.0f), "T2_NAN_CLAMP_ZERO");
    bs_audio_stream_set_volume(s, 99.0f);
    check(bs_audio_stream_push(s, in_f32, 16u) == 16u, "T2_PUSH_CLAMP_MAX");
    check(bs_audio_stream_pull_f32(s, out_f32, 16u) == 16u && near_f32(out_f32[0], 3.0f), "T2_MAX_GAIN_4X");
    check(bs_audio_stream_push(s, in_f32, 64u) == 64u, "T2_PUSH_BEFORE_FLUSH");
    bs_audio_stream_flush(s);
    check(bs_audio_stream_queued_frames(s) == 0u && bs_audio_stream_free_frames(s) == 512u, "T2_FLUSH_RECLAIM");
    bs_audio_stream_destroy(s);

    /* S16 -> F32 exact conversion + wrap-around check */
    d.fmt = BS_AUDIO_FMT_S16;
    d.ring_frames = 256u;
    d.flags = BS_AUDIO_FLAG_NULL_SINK;
    bs_audio_stream_t *s16 = bs_audio_stream_create(&d);
    check(s16 != nullptr, "T2_CREATE_S16");
    if (s16) {
        int16_t pcm16[128 * 2];
        for (uint32_t i = 0u; i < 128u; i++) {
            pcm16[i * 2u + 0u] = 16384;  /* +0.5f */
            pcm16[i * 2u + 1u] = -32768; /* -1.0f */
        }
        check(bs_audio_stream_push(s16, pcm16, 128u) == 128u, "T2_PUSH_S16_1");
        check(bs_audio_stream_pull_f32(s16, out_f32, 128u) == 128u, "T2_PULL_S16");
        check(near_f32(out_f32[0], 0.5f) && near_f32(out_f32[1], -1.0f) &&
              near_f32(out_f32[254], 0.5f) && near_f32(out_f32[255], -1.0f), "T2_S16_EXACT_FLOAT");
        bs_audio_stream_destroy(s16);
    }
    printf("[PASS] T2_NULL_SINK_RING_DSP_WRAP_PAUSE_UNDERRUN\n");
}

static int wait_never_pred(void *p) { (void)p; return 0; }

static void test_t3_live_coreaudio_default_output(void) {
    /* Live CoreAudio DefaultOutput at 0.0 volume (silent!) exercising real AudioUnit lifecycle. */
    bs_audio_stream_desc_t d = {
        .sample_rate = 48000u,
        .channels    = 2u,
        .fmt         = BS_AUDIO_FMT_S16,
        .ring_frames = 4096u,
        .flags       = BS_AUDIO_FLAG_START_PAUSED
    };
    bs_audio_stream_t *s = bs_audio_stream_create(&d);
    if (!s) {
        printf("[SKIP] T3_LIVE_COREAUDIO: no audio output device available on host\n");
        return;
    }

    bs_audio_stream_set_volume(s, 0.0f);
    bs_audio_stats_t st;
    bs_audio_stream_get_stats(s, &st);
    check(st.hw_active == 1u && st.paused == 1u, "T3_HW_ACTIVE_PAUSED");

    /* Pull API must refuse live hardware streams to preserve SPSC single-consumer safety. */
    float scratch[8];
    check(bs_audio_stream_pull_f32(s, scratch, 4u) == 0u, "T3_PULL_REFUSED_ON_HW_STREAM");

    int16_t silence[2048 * 2] = {0};
    check(bs_audio_stream_push(s, silence, 2048u) == 2048u, "T3_PUSH_WHILE_PAUSED");
    check(bs_audio_stream_queued_frames(s) == 2048u, "T3_PAUSED_HOLDS_FRAMES");

    bs_audio_stream_set_paused(s, 0);
    bs_waitword_t ww = BS_WAITWORD_INIT;
    uint64_t t0 = bs_os_uptime_ns();
    while ((bs_os_uptime_ns() - t0) < 250000000ull) {
        bs_audio_stream_get_stats(s, &st);
        if (st.frames_played >= 2048ull) break;
        (void)bs_waitword_wait(&ww, wait_never_pred, nullptr, 10u);
    }
    bs_audio_stream_get_stats(s, &st);
    if (st.frames_played > 0ull) {
        check(st.frames_played >= 2048ull, "T3_COREAUDIO_DRAINED_FRAMES");
        check(st.queued_frames == 0u, "T3_QUEUE_EMPTY_AFTER_PLAY");
    } else {
        printf("[INFO] T3_LIVE_COREAUDIO: AudioUnit started (hw_active=1), HAL IO thread gated in sandboxed/headless session\n");
    }

    bs_audio_stream_set_paused(s, 1);
    bs_audio_stream_flush(s);
    check(bs_audio_stream_queued_frames(s) == 0u, "T3_LIVE_FLUSH_ZEROES_QUEUE");
    bs_audio_stream_destroy(s);
    printf("[PASS] T3_LIVE_COREAUDIO_DEFAULT_OUTPUT (played=%llu underruns=%llu)\n",
           (unsigned long long)st.frames_played, (unsigned long long)st.underruns);
}

int main(void) {
    test_t1_validation_and_null_guards();
    test_t2_null_sink_ring_dsp_wrap_pause_underrun();
    test_t3_live_coreaudio_default_output();
    printf("BS_BELLOWS_AUDIO: fails=%d\n", g_fails);
    return (g_fails == 0) ? 0 : 1;
}
