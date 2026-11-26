/* Audio mixer rendered offline (no device): levels, buses, mixing,
 * spatialisation, voice limiting, one-shots, pitch and streaming, plus the
 * cooked-asset path and the platform's dummy device. */
#include "kly_test.h"
#include "fixtures/asset_fixtures.h"
#include "kly/assets.h"
#include "kly/audio.h"
#include "kly/fs.h"
#include "kly/platform.h"
#include "kly/thread.h"

#include <stdatomic.h>

#define RATE 48000

typedef KlyVec(int16_t) PcmVec;

static PcmVec sine(uint32_t frames, float freq, float amp, uint32_t rate) {
    PcmVec v = { 0 };
    kly_vec_resize(&v, frames);
    for (uint32_t i = 0; i < frames; ++i)
        v.data[i] = (int16_t)lrint(sin(2.0 * 3.14159265358979323846 * freq * i / rate) * amp * 32767.0);
    return v;
}

/* Renders `frames` stereo frames and returns per-channel RMS over the last
 * three quarters (skipping resampler warm-up). */
static void render_rms(KlyAudio *a, uint32_t frames, double rms[2]) {
    float *buf = (float *)kly_alloc(sizeof(float) * frames * 2);
    kly_audio_render(a, buf, frames);
    double s[2] = { 0, 0 };
    uint32_t start = frames / 4, n = frames - start;
    for (uint32_t i = start; i < frames; ++i)
        for (int c = 0; c < 2; ++c) s[c] += (double)buf[i * 2 + c] * buf[i * 2 + c];
    for (int c = 0; c < 2; ++c) rms[c] = sqrt(s[c] / n);
    kly_free(buf);
}

static KlyAudio *make_audio(uint32_t voices) {
    KlyAudio *a = kly_audio_create(&(KlyAudioDesc){ .sample_rate = RATE, .channels = 2, .max_voices = voices });
    if (!a) kly_test_fail(__FILE__, __LINE__, "audio engine failed to start");
    return a;
}

#define SQRT_HALF 0.70710678118654752

KLY_TEST(audio_silence_and_basic_level) {
    KlyAudio *a = make_audio(8);
    KLY_REQUIRE(a);
    double rms[2];
    render_rms(a, 4800, rms);
    KLY_EXPECT_NEAR(rms[0], 0.0, 0);
    KLY_EXPECT_NEAR(rms[1], 0.0, 0);

    /* Mono 440 Hz sine at 0.5 (source rate 44.1 kHz, resampled to 48k):
     * both stereo channels carry it at RMS 0.5 / sqrt(2). */
    PcmVec pcm = sine(44100, 440.0f, 0.5f, 44100);
    KlyAudioClip clip = kly_audio_clip_from_pcm(a, pcm.data, pcm.len, 1, 44100);
    KLY_REQUIRE(clip);
    KLY_EXPECT_NEAR(kly_audio_clip_seconds(a, clip), 1.0, 1e-9);
    KlyVoice v = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip });
    KLY_REQUIRE(v);
    render_rms(a, 9600, rms);
    KLY_EXPECT_NEAR(rms[0], 0.5 * SQRT_HALF, 0.01);
    KLY_EXPECT_NEAR(rms[1], 0.5 * SQRT_HALF, 0.01);
    KLY_EXPECT(kly_audio_voice_active(a, v));
    KLY_EXPECT_EQ_INT(kly_audio_active_voices(a), 1);

    kly_audio_voice_stop(a, v);
    KLY_EXPECT(!kly_audio_voice_active(a, v));
    render_rms(a, 4800, rms);
    KLY_EXPECT_NEAR(rms[0], 0.0, 1e-6);
    kly_audio_voice_stop(a, v); /* stale handle: ignored */
    kly_audio_destroy(a);
    kly_vec_free(&pcm);
}

KLY_TEST(audio_buses_and_voice_volume) {
    KlyAudio *a = make_audio(8);
    KLY_REQUIRE(a);
    KlyAudioBus sfx = kly_audio_bus_create(a, "sfx", KLY_AUDIO_MASTER);
    KlyAudioBus steps = kly_audio_bus_create(a, "footsteps", sfx);
    KLY_REQUIRE(sfx != KLY_AUDIO_BUS_NONE && steps != KLY_AUDIO_BUS_NONE);
    KLY_EXPECT_EQ_INT(kly_audio_bus_find(a, "footsteps"), steps);
    KLY_EXPECT_EQ_INT(kly_audio_bus_find(a, "master"), KLY_AUDIO_MASTER);
    KLY_EXPECT_EQ_INT(kly_audio_bus_create(a, "sfx", KLY_AUDIO_MASTER), KLY_AUDIO_BUS_NONE); /* taken */

    PcmVec pcm = sine(RATE, 1000.0f, 0.8f, RATE);
    KlyAudioClip clip = kly_audio_clip_from_pcm(a, pcm.data, pcm.len, 1, RATE);
    kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip, .bus = steps, .volume = 0.5f, .loop = true });
    kly_audio_bus_set_volume(a, sfx, 0.5f);
    kly_audio_bus_set_volume(a, steps, 0.5f);
    KLY_EXPECT_NEAR(kly_audio_bus_volume(a, steps), 0.5, 0);
    double rms[2];
    render_rms(a, 9600, rms);
    KLY_EXPECT_NEAR(rms[0], 0.8 * 0.125 * SQRT_HALF, 0.003); /* 0.5 voice x 0.5 x 0.5 */
    kly_audio_bus_set_volume(a, KLY_AUDIO_MASTER, 0.0f);
    render_rms(a, 4800, rms);
    KLY_EXPECT(rms[0] < 1e-4);
    kly_audio_destroy(a);
    kly_vec_free(&pcm);
}

KLY_TEST(audio_mixing_sums_voices) {
    KlyAudio *a = make_audio(8);
    KLY_REQUIRE(a);
    PcmVec pcm = sine(RATE, 500.0f, 0.25f, RATE);
    KlyAudioClip clip = kly_audio_clip_from_pcm(a, pcm.data, pcm.len, 1, RATE);
    /* Two in-phase copies started together double the amplitude. */
    kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip });
    kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip });
    double rms[2];
    render_rms(a, 9600, rms);
    KLY_EXPECT_NEAR(rms[0], 0.5 * SQRT_HALF, 0.01);
    kly_audio_destroy(a);
    kly_vec_free(&pcm);
}

KLY_TEST(audio_spatial_pan_attenuation_and_zone_offsets) {
    KlyAudio *a = make_audio(8);
    KLY_REQUIRE(a);
    PcmVec pcm = sine(RATE, 300.0f, 0.5f, RATE);
    KlyAudioClip clip = kly_audio_clip_from_pcm(a, pcm.data, pcm.len, 1, RATE);
    /* Listener at (1000, 0, 0) in camera-relative coordinates facing -Z. An
     * emitter 3 m to its right: zone origin at (1000, 0, 0), local (3,0,0). */
    kly_audio_set_listener(a, &(KlyAudioListener){ kly_v3(1000, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0) });
    KlyVoice v = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip, .spatial = true, .loop = true,
                                                        .position = kly_v3(3, 0, 0), .zone_offset = kly_v3(1000, 0, 0) });
    KLY_REQUIRE(v);
    double near_rms[2];
    render_rms(a, 9600, near_rms);
    KLY_EXPECT(near_rms[1] > near_rms[0] * 1.5); /* right louder */

    /* The same spot expressed from another zone (origin 10 m to the left)
     * sounds the same. */
    kly_audio_voice_set_position(a, v, kly_v3(13, 0, 0), kly_v3(990, 0, 0));
    double same[2];
    render_rms(a, 9600, same);
    KLY_EXPECT_NEAR(same[0], near_rms[0], near_rms[0] * 0.05 + 1e-4);
    KLY_EXPECT_NEAR(same[1], near_rms[1], near_rms[1] * 0.05 + 1e-4);

    /* Further away is quieter; turning around swaps the sides. */
    kly_audio_voice_set_position(a, v, kly_v3(30, 0, 0), kly_v3(1000, 0, 0));
    double far_rms[2];
    render_rms(a, 9600, far_rms);
    KLY_EXPECT(far_rms[1] < near_rms[1] * 0.5);
    kly_audio_set_listener(a, &(KlyAudioListener){ kly_v3(1000, 0, 0), kly_v3(0, 0, 1), kly_v3(0, 1, 0) });
    double turned[2];
    render_rms(a, 9600, turned);
    KLY_EXPECT(turned[0] > turned[1] * 1.5);
    kly_audio_destroy(a);
    kly_vec_free(&pcm);
}

KLY_TEST(audio_voice_limit_steals_by_priority) {
    KlyAudio *a = make_audio(2);
    KLY_REQUIRE(a);
    PcmVec pcm = sine(RATE, 200.0f, 0.1f, RATE);
    KlyAudioClip clip = kly_audio_clip_from_pcm(a, pcm.data, pcm.len, 1, RATE);
    KlyVoice low = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip, .loop = true, .priority = 1 });
    KlyVoice high = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip, .loop = true, .priority = 5 });
    KLY_REQUIRE(low && high);
    /* Lower than everything playing: dropped. */
    KLY_EXPECT_EQ_U64(kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip, .priority = 0 }), 0);
    /* Equal to the lowest: steals it. */
    KlyVoice mid = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip, .loop = true, .priority = 1 });
    KLY_EXPECT(mid != 0);
    KLY_EXPECT(!kly_audio_voice_active(a, low));
    KLY_EXPECT(kly_audio_voice_active(a, high));
    /* Equal priorities: the oldest goes. */
    KlyVoice mid2 = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip, .priority = 1 });
    KLY_EXPECT(mid2 && !kly_audio_voice_active(a, mid) && kly_audio_voice_active(a, high));
    KLY_EXPECT_EQ_INT(kly_audio_active_voices(a), 2);

    /* Releasing a clip stops its voices. */
    kly_audio_clip_release(a, clip);
    KLY_EXPECT_EQ_INT(kly_audio_active_voices(a), 0);
    KLY_EXPECT_EQ_U64(kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip }), 0); /* stale clip */
    kly_audio_destroy(a);
    kly_vec_free(&pcm);
}

KLY_TEST(audio_one_shot_finishes_and_pitch) {
    KlyAudio *a = make_audio(4);
    KLY_REQUIRE(a);
    PcmVec pcm = sine(RATE / 10, 1000.0f, 0.5f, RATE); /* 100 ms */
    KlyAudioClip clip = kly_audio_clip_from_pcm(a, pcm.data, pcm.len, 1, RATE);
    KlyVoice v = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip });
    float *buf = (float *)kly_alloc(sizeof(float) * RATE / 4 * 2);
    kly_audio_render(a, buf, RATE / 4);
    kly_audio_update(a);
    KLY_EXPECT(!kly_audio_voice_active(a, v));
    KLY_EXPECT_EQ_INT(kly_audio_active_voices(a), 0);
    /* After the clip, output is silent. */
    double tail = 0;
    for (uint32_t i = RATE / 8; i < RATE / 4; ++i) tail += fabs(buf[i * 2]);
    KLY_EXPECT(tail < 1e-3);

    /* Pitch 2 plays an octave up: twice the zero crossings. */
    PcmVec longer = sine(RATE, 500.0f, 0.5f, RATE);
    KlyAudioClip c2 = kly_audio_clip_from_pcm(a, longer.data, longer.len, 1, RATE);
    int crossings[2] = { 0, 0 };
    for (int pass = 0; pass < 2; ++pass) {
        KlyVoice pv = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = c2, .pitch = pass ? 2.0f : 1.0f });
        kly_audio_render(a, buf, RATE / 4);
        for (uint32_t i = 1000; i < RATE / 4; ++i) crossings[pass] += (buf[(i - 1) * 2] < 0) != (buf[i * 2] < 0);
        kly_audio_voice_stop(a, pv);
    }
    KLY_EXPECT_NEAR((double)crossings[1] / crossings[0], 2.0, 0.05);
    kly_free(buf);
    kly_audio_destroy(a);
    kly_vec_free(&pcm);
    kly_vec_free(&longer);
}

/* ---- cooked assets ---- */

KLY_TEST(audio_cooked_sine_and_streamed_music) {
    char proj[512], dir[600], p[700];
    snprintf(proj, sizeof proj, "%s/audio_proj", kly_test_tmpdir());
    kly_fs_remove_tree(proj);
    snprintf(dir, sizeof dir, "%s/assets", proj);
    kly_fs_mkdirs(dir);
    snprintf(p, sizeof p, "%s/tone.wav", dir);
    KLY_REQUIRE(fx_write_sine_wav(p, RATE, 1, RATE, 440.0f, 0.5f));
    snprintf(p, sizeof p, "%s/music.wav", dir);
    KLY_REQUIRE(fx_write_sine_wav(p, 22050, 2, 22050 * 2, 220.0f, 0.4f));

    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = proj });
    KLY_REQUIRE(db);
    KLY_EXPECT(kly_assets_set_setting(db, kly_assets_find(db, "music.wav"), "stream", kly_kdl_bool(true)));
    kly_assets_cook(db);
    kly_assets_wait(db);
    KlyMappedFile tone_f, music_f;
    KLY_REQUIRE(kly_assets_map(db, kly_assets_find(db, "tone.wav"), &tone_f));
    KLY_REQUIRE(kly_assets_map(db, kly_assets_find(db, "music.wav"), &music_f));

    KlyAudio *a = make_audio(8);
    KLY_REQUIRE(a);
    KlyAudioClip tone = kly_audio_clip_from_cooked(a, tone_f.data, tone_f.size);
    KlyAudioClip music = kly_audio_clip_from_cooked(a, music_f.data, music_f.size);
    KLY_REQUIRE(tone && music);
    KLY_EXPECT_NEAR(kly_audio_clip_seconds(a, tone), 1.0, 1e-9);
    KLY_EXPECT_NEAR(kly_audio_clip_seconds(a, music), 2.0, 1e-9);

    KlyVoice tv = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = tone });
    double rms[2];
    render_rms(a, 9600, rms);
    KLY_EXPECT_NEAR(rms[0], 0.5 * SQRT_HALF, 0.005);
    kly_audio_voice_stop(a, tv);

    /* Streamed (decoded by the mixer), looping past its 2 s end. */
    KlyVoice mv = kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = music, .loop = true });
    KLY_REQUIRE(mv);
    for (int i = 0; i < 3; ++i) render_rms(a, RATE, rms);
    KLY_EXPECT_NEAR(rms[0], 0.4 * SQRT_HALF, 0.01);
    KLY_EXPECT_NEAR(rms[1], 0.4 * SQRT_HALF, 0.01);
    KLY_EXPECT(kly_audio_voice_active(a, mv));

    KLY_EXPECT_EQ_INT(kly_audio_clip_from_cooked(a, "garbage", 7), 0);
    KLY_EXPECT_EQ_INT(kly_audio_clip_from_encoded(a, "garbage", 7), 0);
    kly_audio_destroy(a);
    kly_cooked_unmap(&tone_f);
    kly_cooked_unmap(&music_f);
    kly_assets_close(db);
}

KLY_TEST(audio_through_platform_dummy_device) {
    KlyPlatform *p = kly_platform_create(&(KlyPlatformDesc){ .headless = true });
    KLY_REQUIRE(p);
    KlyAudio *a = make_audio(4);
    KLY_REQUIRE(a);
    KlyAudioDevice *dev = kly_platform_audio_open(p, kly_audio_sample_rate(a), kly_audio_channels(a),
                                                  kly_audio_device_callback, a);
    KLY_REQUIRE(dev);
    PcmVec pcm = sine(RATE, 440.0f, 0.5f, RATE);
    KlyAudioClip clip = kly_audio_clip_from_pcm(a, pcm.data, pcm.len, 1, RATE);
    /* Main thread issues commands while the device thread mixes. */
    for (int i = 0; i < 20; ++i) {
        kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = clip, .volume = 0.1f });
        kly_audio_update(a);
        kly_thread_sleep_ms(2);
    }
    kly_platform_audio_close(dev);
    kly_audio_destroy(a);
    kly_platform_destroy(p);
    kly_vec_free(&pcm);
}

/* A voice started mid-clip plays exactly what a clip starting at that
 * frame plays from its beginning (the mixer's start-up included). */
KLY_TEST(audio_start_offset_is_sample_accurate) {
    enum { FRAMES = 4800, START = 480 };
    int16_t *pcm = (int16_t *)kly_alloc(sizeof(int16_t) * FRAMES * 2);
    for (uint32_t i = 0; i < FRAMES; ++i) pcm[i * 2] = pcm[i * 2 + 1] = (int16_t)((i * 7) % 30000 - 15000);
    float *ref = (float *)kly_alloc(sizeof(float) * 1000 * 2), *got = (float *)kly_alloc(sizeof(float) * 1000 * 2);
    KlyAudio *a = make_audio(4), *b = make_audio(4);
    KLY_REQUIRE(a && b);
    /* a: the tail of the clip as its own clip; b: the whole clip from START */
    KlyAudioClip ca = kly_audio_clip_from_pcm(a, pcm + START * 2, FRAMES - START, 2, RATE);
    KlyAudioClip cb = kly_audio_clip_from_pcm(b, pcm, FRAMES, 2, RATE);
    KLY_REQUIRE(kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = ca }));
    KLY_REQUIRE(kly_audio_play(b, &(KlyAudioPlayDesc){ .clip = cb, .start_seconds = (double)START / RATE }));
    kly_audio_render(a, ref, 1000);
    kly_audio_render(b, got, 1000);
    double worst = 0;
    for (uint32_t k = 0; k < 1000 * 2; ++k) worst = fmax(worst, fabs((double)got[k] - ref[k]));
    KLY_EXPECT_NEAR(worst, 0.0, 1e-6);
    /* no start-up delay: output frame k is clip frame START + k, from the first */
    KLY_EXPECT_NEAR(got[0], pcm[START * 2] / 32768.0, 1e-6);
    KLY_EXPECT_NEAR(got[200], pcm[(START + 100) * 2] / 32768.0, 1e-6);
    /* past the end: a one-shot doesn't start, a loop wraps */
    KLY_EXPECT(kly_audio_play(b, &(KlyAudioPlayDesc){ .clip = cb, .start_seconds = 1.0 }) == 0);
    KLY_EXPECT(kly_audio_play(b, &(KlyAudioPlayDesc){ .clip = cb, .start_seconds = 1.0, .loop = true }) != 0);
    kly_audio_destroy(a);
    kly_audio_destroy(b);
    kly_free(ref);
    kly_free(got);
    kly_free(pcm);
}

/* Voices start on the output frame they are mixed into: output frame 0 is
 * the clip's first frame (miniaudio's resampler would otherwise put a zero
 * frame first), for clips at the engine's rate, at another rate and with a
 * pitch. */
KLY_TEST(audio_voices_start_without_a_frame_of_delay) {
    enum { FRAMES = 256 };
    int16_t *pcm = (int16_t *)kly_alloc(sizeof(int16_t) * FRAMES * 2);
    for (uint32_t i = 0; i < FRAMES; ++i) pcm[i * 2] = pcm[i * 2 + 1] = (int16_t)(16000 - (int32_t)i * 40);
    float out[64 * 2];
    /* same rate: output frame k is clip frame k */
    KlyAudio *a = make_audio(4);
    KLY_REQUIRE(a);
    KlyAudioClip c = kly_audio_clip_from_pcm(a, pcm, FRAMES, 2, RATE);
    KLY_REQUIRE(kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = c }));
    kly_audio_render(a, out, 64);
    for (uint32_t k = 0; k < 64; ++k) KLY_EXPECT_NEAR(out[k * 2], pcm[k * 2] / 32768.0, 1e-6);
    kly_audio_destroy(a);
    /* half the rate, and pitch 2 at the same rate: the first output frame is
     * the clip's first frame (through the resampler's filter), not silence */
    for (int variant = 0; variant < 2; ++variant) {
        a = make_audio(4);
        KLY_REQUIRE(a);
        c = kly_audio_clip_from_pcm(a, pcm, FRAMES, 2, variant ? RATE : RATE / 2);
        KLY_REQUIRE(kly_audio_play(a, &(KlyAudioPlayDesc){ .clip = c, .pitch = variant ? 2.0f : 1.0f }));
        kly_audio_render(a, out, 64);
        KLY_EXPECT(fabs(out[0]) > 0.05);
        if (variant) /* pitch 2 at one rate skips every other frame, exactly */
            for (uint32_t k = 0; k < 32; ++k) KLY_EXPECT_NEAR(out[k * 2], pcm[k * 4] / 32768.0, 1e-6);
        kly_audio_destroy(a);
    }
    kly_free(pcm);
}
