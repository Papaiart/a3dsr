/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for stereo buffers and relative sources: a stereo buffer coming back exactly, not panned and without head
 * cues wherever it is, fading with distance, played at another speed, looping and ending on either path, through
 * the low-pass filter (one per channel), loaded from a WAV file; and a relative source following the listener, with
 * its Doppler shift and head cues around the listener.
 *
 *   test_stereo <output folder>
 *
 * Most checks play a stereo ramp, left 100 n and right -100 n: reading it between two frames is exact, so the
 * output tells where each frame played. The output folder receives music that follows a walking listener while a
 * world sound stays put (stereo.wav).
 */
#include "test_util.h"

#define RATE 48000
#define FRAMES 320 /* 100 * 319 = 31900 still fits in 16 bits */

static a3_context ctx;
static a3_source sources[2];
static a3_voice voices[2];
static int16_t out16[4096 * 2];
static int16_t ramp[FRAMES * 2];
static a3_buffer buffer = { ramp, FRAMES, RATE, 2 };

static void reset(void)
{
    for (int i = 0; i < 2; i++) a3_source_init(&sources[i]);
    a3_init(&ctx, RATE, sources, voices, 2);
    ctx.ramp_frames = 0;
    for (int i = 0; i < FRAMES; i++) {
        ramp[i * 2] = (int16_t)(100 * i);
        ramp[i * 2 + 1] = (int16_t)(-100 * i);
    }
    buffer.samples = ramp;
    buffer.frame_count = FRAMES;
    buffer.sample_rate = RATE;
    buffer.channels = 2;
}

static a3_source *play(float x, float y, float z, int looping)
{
    a3_source *s = &sources[0];
    s->buffer = &buffer;
    s->position = a3_vec3_make(x, y, z);
    s->looping = (uint8_t)looping;
    s->play_count++;
    return s;
}

/* frames [0, n) are (value, -value), value = scale * position(i), position(i) = i * num / den (round at wrap
   frames when wrap > 0) */
static void expect_ramp(int n, int scale, int num, int den, int wrap, int line)
{
    for (int i = 0; i < n; i++) {
        int at = i * num; /* the position times den */
        if (wrap > 0) at %= wrap * den;
        int left = scale * at / den, right = -left;
        if (out16[i * 2] != left || out16[i * 2 + 1] != right) {
            check(0, __FILE__, line, "frame %d: (%d, %d), expected (%d, %d)", i, out16[i * 2], out16[i * 2 + 1], left,
                  right);
            return;
        }
    }
    check(1, __FILE__, line, "");
}
#define EXPECT_RAMP(n, scale, num, den, wrap) expect_ramp(n, scale, num, den, wrap, __LINE__)

static int silent(int first, int n)
{
    for (int i = first * 2; i < (first + n) * 2; i++)
        if (out16[i] != 0) return 0;
    return 1;
}

static void test_exact(void)
{
    /* A relative stereo source at the listener (distance 0, clamped to the reference: gain 1): each channel comes
       back exactly, and a one-shot finishes after its last frame. */
    reset();
    play(0, 0, 0, 0)->relative = 1;
    a3_mix_s16(&ctx, out16, FRAMES + 10);
    EXPECT_RAMP(FRAMES, 100, 1, 1, 0);
    CHECK(silent(FRAMES, 10) && a3_voice_finished(&ctx, 0), "a one-shot: silence after its last frame, finished");

    /* Not panned, and no head cues, wherever it is: far to the right, behind, with every head cue, not fading. */
    reset();
    a3_source *s = play(5, 0, 3, 0);
    s->distance_model = A3_DISTANCE_NONE;
    s->head_cues = A3_HEAD_ALL;
    s->radius = 1.0f;
    a3_mix_s16(&ctx, out16, FRAMES);
    EXPECT_RAMP(FRAMES, 100, 1, 1, 0);
    CHECK(voices[0].head_cues == 0, "a stereo voice drops the head cues");

    /* Fading with distance: 2 m with the inverse model, both channels at 0.5. */
    reset();
    play(0, 0, -2, 0);
    a3_mix_s16(&ctx, out16, FRAMES);
    EXPECT_RAMP(FRAMES, 50, 1, 1, 0);

    /* A change of gain ramps both channels, each with its own samples: at frame 100 the gain goes to 0.5 over 4
       frames, 0.875, 0.75, 0.625, 0.5: 10000 * 0.875 = 8750, 10100 * 0.75 = 7575, 10200 * 0.625 = 6375, 10300 *
       0.5 = 5150, 5200. */
    reset();
    ctx.ramp_frames = 4;
    s = play(0, 0, 0, 0);
    s->relative = 1;
    a3_mix_s16(&ctx, out16, 100);
    EXPECT_RAMP(100, 100, 1, 1, 0);
    s->gain = 0.5f;
    a3_mix_s16(&ctx, out16, 5);
    static const int16_t ramped[10] = { 8750, -8750, 7575, -7575, 6375, -6375, 5150, -5150, 5200, -5200 };
    CHECK(memcmp(out16, ramped, sizeof ramped) == 0, "the gain ramp on both channels: (%d, %d) (%d, %d) (%d, %d)",
          out16[0], out16[1], out16[2], out16[3], out16[4], out16[5]);

    /* Looping: frame 320 is the first again. */
    reset();
    play(0, 0, 0, 1);
    a3_mix_s16(&ctx, out16, FRAMES + 40);
    EXPECT_RAMP(FRAMES + 40, 100, 1, 1, FRAMES);
}

static void test_speed(void)
{
    /* Half speed (pitch 0.5): frame i plays at i / 2, read between frames: 50 i and -50 i. */
    reset();
    play(0, 0, 0, 0)->pitch = 0.5f;
    a3_mix_s16(&ctx, out16, 600);
    EXPECT_RAMP(600, 50, 1, 1, 0);

    /* A buffer at 24 kHz plays at half speed too. */
    reset();
    buffer.sample_rate = 24000;
    play(0, 0, 0, 0);
    a3_mix_s16(&ctx, out16, 600);
    EXPECT_RAMP(600, 50, 1, 1, 0);

    /* Twice as fast, looping: frame i at 2 i, round at 320: frame 160 is the first again. */
    reset();
    play(0, 0, 0, 1)->pitch = 2.0f;
    a3_mix_s16(&ctx, out16, 400);
    EXPECT_RAMP(400, 100, 2, 1, FRAMES);

    /* Twice as fast, one-shot: 160 frames, then silence and finished. */
    reset();
    play(0, 0, 0, 0)->pitch = 2.0f;
    a3_mix_s16(&ctx, out16, 200);
    EXPECT_RAMP(160, 100, 2, 1, 0);
    CHECK(silent(160, 40) && a3_voice_finished(&ctx, 0), "twice as fast: silence after 160 frames, finished");

    /* Changing speed mid-way: 1.5 for 100 frames (to 150), then back to 1 at a whole frame: 150, 151, ... */
    reset();
    a3_source *s = play(0, 0, 0, 0);
    s->pitch = 1.5f;
    a3_mix_s16(&ctx, out16, 100);
    EXPECT_RAMP(100, 100, 3, 2, 0);
    s->pitch = 1.0f;
    a3_mix_s16(&ctx, out16, 50);
    CHECK(out16[0] == 15000 && out16[1] == -15000 && out16[49 * 2] == 19900 && out16[49 * 2 + 1] == -19900,
          "back to 1: (%d, %d) ... (%d, %d), expected (15000, -15000) ... (19900, -19900)", out16[0], out16[1],
          out16[98], out16[99]);
}

static void test_lowpass(void)
{
    /* At 20 kHz, occlusion keeping sqrt(0.2) at 5 kHz: a = 0.5, y = (x + y1) / 2, one filter per channel, from
       silence. Left, a tone at Nyquist +-0.5: 8192, -4096, 6144, -5120. Right, a constant 0.5: 8192, 12288, 14336,
       15360. */
    static int16_t pair[8 * 2];
    for (int i = 0; i < 8; i++) {
        pair[i * 2] = (int16_t)(i % 2 ? -16384 : 16384);
        pair[i * 2 + 1] = 16384;
    }
    static a3_buffer pair_buffer = { pair, 8, 0, 2 };
    a3_source_init(&sources[0]);
    a3_init(&ctx, 20000, sources, voices, 1);
    ctx.ramp_frames = 0;
    ctx.occlusion_gain = 1.0f;
    ctx.occlusion_hf = 0.2f;
    a3_source *s = &sources[0];
    s->buffer = &pair_buffer;
    s->relative = 1;
    s->occlusion = 0.5f;
    s->looping = 1;
    s->play_count = 1;
    a3_mix_s16(&ctx, out16, 4);
    static const int16_t expected[8] = { 8192, 8192, -4096, 12288, 6144, 14336, -5120, 15360 };
    CHECK(memcmp(out16, expected, sizeof expected) == 0,
          "each channel through its own filter: (%d, %d) (%d, %d) (%d, %d) (%d, %d)", out16[0], out16[1], out16[2],
          out16[3], out16[4], out16[5], out16[6], out16[7]);
}

static void test_wav(void)
{
    /* A stereo WAV file, loaded and played as it is. */
    static uint8_t file[44 + 3 * 4];
    static const int16_t frames[3 * 2] = { 1000, -1000, 2000, -32768, 32767, 3 };
    a3_wav_header(file, 2, RATE, 3);
    for (int i = 0; i < 6; i++) {
        file[44 + i * 2] = (uint8_t)((uint16_t)frames[i] & 0xFF);
        file[44 + i * 2 + 1] = (uint8_t)((uint16_t)frames[i] >> 8);
    }
    a3_wav wav;
    CHECK(a3_wav_load(&wav, file, sizeof file, 0) && wav.buffer.channels == 2, "a stereo WAV loads as a stereo buffer");
    reset();
    a3_source *s = play(0, 0, 0, 0);
    s->relative = 1;
    s->buffer = &wav.buffer;
    a3_mix_s16(&ctx, out16, 4);
    CHECK(memcmp(out16, frames, sizeof frames) == 0 && out16[6] == 0 && out16[7] == 0,
          "played back exactly: (%d, %d) (%d, %d) (%d, %d)", out16[0], out16[1], out16[2], out16[3], out16[4], out16[5]);
    a3_wav_free(&wav);
}

static void test_relative(void)
{
    /* The listener at (10, 0, 0) facing +X, gain 0.5; a mono relative source at (1, 0, 0) is to its right whatever
       it faces: all right, 16384 * 0.5 = 8192. The same source not relative is 9 m behind it, in the middle. */
    static int16_t level[16];
    for (int i = 0; i < 16; i++) level[i] = 16384;
    static a3_buffer level_buffer = { level, 16, RATE, 1 };
    reset();
    ctx.listener.position = a3_vec3_make(10, 0, 0);
    ctx.listener.forward = a3_vec3_make(1, 0, 0);
    ctx.listener.gain = 0.5f;
    a3_source *s = play(1, 0, 0, 1);
    s->buffer = &level_buffer;
    s->relative = 1;
    a3_mix_s16(&ctx, out16, 2);
    CHECK(out16[0] == 0 && out16[1] == 8192, "relative, to the right: (%d, %d), expected (0, 8192)", out16[0], out16[1]);
    s->relative = 0;
    a3_mix_s16(&ctx, out16, 2);
    CHECK(out16[0] == out16[1] && out16[0] > 0 && out16[0] < 2000, "not relative, behind: (%d, %d)", out16[0], out16[1]);

    /* Doppler: the listener's velocity does not count; the source's is around the listener. A relative source at
       (0, 0, -10) coming at 34.3 m/s: 343 / (343 - 34.3) = 10/9. */
    reset();
    ctx.listener.velocity = a3_vec3_make(0, 0, -100);
    s = play(0, 0, -10, 0);
    s->relative = 1;
    CHECK(a3_doppler(&ctx, s) == 1.0f, "relative and still: no Doppler, however the listener moves");
    a3_mix_s16(&ctx, out16, 1);
    CHECK(voices[0].step_target == (uint64_t)1 << 32, "and in the mix: a step of 1");
    s->velocity = a3_vec3_make(0, 0, 34.3f);
    CHECK(close_to(a3_doppler(&ctx, s), 10.0f / 9.0f, 1e-5f), "relative, coming: 10/9, got %f", a3_doppler(&ctx, s));

    /* Head cues around the listener: a relative mono source at (-1, 0, 0) is on the left: the right ear is the late
       one, whichever way the listener faces. */
    reset();
    ctx.listener.forward = a3_vec3_make(1, 0, 0);
    s = play(-1, 0, 0, 1);
    s->buffer = &level_buffer;
    s->relative = 1;
    s->head_cues = A3_HEAD_ITD;
    a3_mix_s16(&ctx, out16, 1);
    CHECK(voices[0].target[A3_PARAM_DELAY_RIGHT] > 30.0f && voices[0].target[A3_PARAM_DELAY_LEFT] == 0.0f,
          "relative on the left: the right ear late (%.2f, %.2f frames)", voices[0].target[A3_PARAM_DELAY_LEFT],
          voices[0].target[A3_PARAM_DELAY_RIGHT]);
}

/* A stereo source mixed with a mono one, in calls of the given sizes, switching between the plain path and the
   general one (pitch and occlusion come and go every 300 frames). */
static void render_pass(float *dst, int frames, const int *sizes, int size_count)
{
    static int16_t pair[1500 * 2], tone[700];
    for (int i = 0; i < 1500; i++) {
        pair[i * 2] = (int16_t)(8000.0f * sinf((float)i * 0.031f));
        pair[i * 2 + 1] = (int16_t)(8000.0f * sinf((float)i * 0.047f));
    }
    for (int i = 0; i < 700; i++) tone[i] = (int16_t)((i * 29 % 160 - 80) * 100);
    static a3_buffer pair_buffer = { pair, 1500, RATE, 2 }, tone_buffer = { tone, 700, RATE, 1 };
    for (int i = 0; i < 2; i++) a3_source_init(&sources[i]);
    a3_init(&ctx, RATE, sources, voices, 2);
    ctx.ramp_frames = 240;
    a3_source *two = &sources[0], *mono = &sources[1];
    two->buffer = &pair_buffer;
    two->looping = 1;
    two->play_count = 1;
    mono->buffer = &tone_buffer;
    mono->looping = 1;
    mono->relative = 1;
    mono->play_count = 1;
    int done = 0, next = 0, segment = 0;
    while (done < frames) {
        float t = (float)done / (float)RATE;
        two->position = a3_vec3_make(4.0f * sinf(3.0f * t), 0.0f, -2.0f);
        two->pitch = segment % 4 == 1 ? 1.25f : 1.0f;
        two->occlusion = segment % 4 == 2 ? 0.6f : 0.0f;
        mono->position = a3_vec3_make(1.0f, 0.0f, -1.0f + t);
        segment++;
        int end = done + 300 < frames ? done + 300 : frames;
        while (done < end) {
            int n = sizes[next++ % size_count];
            if (n > end - done) n = end - done;
            a3_mix_float(&ctx, dst + done * 2, n);
            done += n;
        }
    }
}

static void test_splitting(void)
{
    static float whole[6000 * 2], pieces[6000 * 2];
    static const int one[1] = { 100000 };
    static const int odd[7] = { 1, 5, 64, 3, 255, 2, 77 };
    render_pass(whole, 6000, one, 1);
    render_pass(pieces, 6000, odd, 7);
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "stereo and relative: the same bytes however the calls are split");
}

static void write_stereo(const char *folder)
{
    /* 4 s: "music" (two tones a fifth apart, one per channel) plays relative while the listener walks past a buzz
       standing 2 m to the side of its path. */
    static int16_t music[RATE / 50 * 2], buzz[RATE / 100];
    for (int i = 0; i < RATE / 50; i++) {
        music[i * 2] = (int16_t)(5000.0f * sinf(2.0f * 3.14159265f * 4.0f * (float)i / (float)(RATE / 50)));
        music[i * 2 + 1] = (int16_t)(5000.0f * sinf(2.0f * 3.14159265f * 6.0f * (float)i / (float)(RATE / 50)));
    }
    for (int i = 0; i < RATE / 100; i++) buzz[i] = (int16_t)((i * 200 / (RATE / 100) - 100) * 120);
    static a3_buffer music_buffer = { music, RATE / 50, RATE, 2 }, buzz_buffer = { buzz, RATE / 100, RATE, 1 };
    static int16_t wav[RATE * 4 * 2];
    for (int i = 0; i < 2; i++) a3_source_init(&sources[i]);
    a3_init(&ctx, RATE, sources, voices, 2);
    sources[0].buffer = &music_buffer;
    sources[0].looping = 1;
    sources[0].relative = 1;
    sources[0].play_count = 1;
    sources[1].buffer = &buzz_buffer;
    sources[1].looping = 1;
    sources[1].position = a3_vec3_make(2, 0, 0);
    sources[1].head_cues = A3_HEAD_ALL;
    sources[1].play_count = 1;
    for (int done = 0; done < RATE * 4; done += RATE / 100) {
        ctx.listener.position = a3_vec3_make(0, 0, 6.0f - 3.0f * (float)done / (float)RATE);
        a3_mix_s16(&ctx, wav + done * 2, RATE / 100);
    }
    CHECK(write_wav(folder, "stereo.wav", wav, 2, RATE, RATE * 4), "writes stereo.wav");
}

int main(int argc, char **argv)
{
    test_exact();
    test_speed();
    test_lowpass();
    test_wav();
    test_relative();
    test_splitting();
    write_stereo(argc > 1 ? argv[1] : ".");
    return finish("test_stereo");
}
