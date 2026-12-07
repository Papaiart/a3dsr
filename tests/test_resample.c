/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for the playback speed: buffers at other rates, pitch, the step's clamping and ramp, reading between frames
 * at the end of a one-shot and across a loop, Doppler from either side, the delayed ear at another speed, no drift
 * over a long sound, and the same bytes however the mixing is split.
 *
 *   test_resample <output folder>
 *
 * Most checks play a ramp, sample n = 100 n: reading it between two frames is exact, so the sample at a frame
 * tells where it played (100 * position). The output folder receives a siren passing at speed (doppler.wav).
 */
#include "test_util.h"

#define RATE 48000
#define FRAMES 320 /* 100 * 319 = 31900 still fits in 16 bits */
#define SQRT_HALF 0.70710678f

static a3_context ctx;
static a3_source sources[1];
static a3_voice voices[1];
static int16_t out16[4096 * 2];
static float outf[4096 * 2];
static int16_t ramp[FRAMES];
static a3_buffer buffer = { ramp, FRAMES, RATE, 1 };

static void reset(void)
{
    a3_source_init(&sources[0]);
    a3_init(&ctx, RATE, sources, voices, 1);
    ctx.ramp_frames = 0;
    for (int i = 0; i < FRAMES; i++) ramp[i] = (int16_t)(100 * i);
    buffer.samples = ramp;
    buffer.frame_count = FRAMES;
    buffer.sample_rate = RATE;
}

/* the ramp, all right (so the right channel is the sample itself), no distance fading */
static a3_source *play_right(float pitch, int looping)
{
    a3_source *s = &sources[0];
    s->buffer = &buffer;
    s->position = a3_vec3_make(1, 0, 0);
    s->distance_model = A3_DISTANCE_NONE;
    s->pitch = pitch;
    s->looping = (uint8_t)looping;
    s->play_count++;
    return s;
}

/* right channel of 16-bit frame i equals value */
static void expect_right(int i, int value, int line)
{
    check(out16[i * 2 + 1] == value && out16[i * 2] == 0, __FILE__, line, "frame %d: (%d, %d), expected (0, %d)", i,
          out16[i * 2], out16[i * 2 + 1], value);
}
#define EXPECT_RIGHT(i, v) expect_right(i, v, __LINE__)

/* frames [0, n) of the right channel are value(i) = scale * i */
static void expect_line(int n, int scale, int line)
{
    for (int i = 0; i < n; i++)
        if (out16[i * 2 + 1] != scale * i) {
            expect_right(i, scale * i, line);
            return;
        }
    check(1, __FILE__, line, "");
}
#define EXPECT_LINE(n, scale) expect_line(n, scale, __LINE__)

static void test_doppler(void)
{
    /* At rest: 1. Source at (0, 0, -10), the listener at the origin, so u (source to listener) = (0, 0, 1).
       Coming at 34.3 m/s: 343 / (343 - 34.3) = 10/9. Going: 343 / (343 + 34.3) = 10/11. The listener coming:
       (343 + 34.3) / 343 = 1.1. Crossing (perpendicular): 1. Doppler factor 2, coming: 343 / (343 - 68.6) = 1.25.
       Factor 0: 1. At the speed of sound: the fastest step. The listener going away faster than sound: 0. */
    reset();
    CHECK(sources[0].pitch == 1.0f && ctx.doppler_factor == 1.0f, "defaults: pitch 1, Doppler factor 1");
    a3_source *s = &sources[0];
    s->position = a3_vec3_make(0, 0, -10);
    CHECK(a3_doppler(&ctx, s) == 1.0f, "still: %.7f", a3_doppler(&ctx, s));
    s->velocity = a3_vec3_make(0, 0, 34.3f);
    CHECK(close_to(a3_doppler(&ctx, s), 1.1111111f, 1e-6f), "coming: %.7f", a3_doppler(&ctx, s));
    s->velocity = a3_vec3_make(0, 0, -34.3f);
    CHECK(close_to(a3_doppler(&ctx, s), 0.9090909f, 1e-6f), "going: %.7f", a3_doppler(&ctx, s));
    s->velocity = a3_vec3_make(0, 0, 0);
    ctx.listener.velocity = a3_vec3_make(0, 0, -34.3f);
    CHECK(close_to(a3_doppler(&ctx, s), 1.1f, 1e-6f), "the listener coming: %.7f", a3_doppler(&ctx, s));
    ctx.listener.velocity = a3_vec3_make(0, 0, 0);
    s->velocity = a3_vec3_make(50, 0, 0);
    CHECK(a3_doppler(&ctx, s) == 1.0f, "crossing: %.7f", a3_doppler(&ctx, s));
    s->velocity = a3_vec3_make(0, 0, 34.3f);
    ctx.doppler_factor = 2.0f;
    CHECK(close_to(a3_doppler(&ctx, s), 1.25f, 1e-6f), "factor 2: %.7f", a3_doppler(&ctx, s));
    ctx.doppler_factor = 0.0f;
    CHECK(a3_doppler(&ctx, s) == 1.0f, "factor 0: %.7f", a3_doppler(&ctx, s));
    ctx.doppler_factor = 1.0f;
    s->velocity = a3_vec3_make(0, 0, 400);
    CHECK(a3_doppler(&ctx, s) == (float)A3_MAX_STEP, "faster than sound: %.7f", a3_doppler(&ctx, s));
    s->velocity = a3_vec3_make(0, 0, 0);
    ctx.listener.velocity = a3_vec3_make(0, 0, 1000);
    CHECK(a3_doppler(&ctx, s) == 0.0f, "the listener outrunning it: %.7f", a3_doppler(&ctx, s));
    ctx.listener.velocity = a3_vec3_make(0, 0, 0);
    s->position = a3_vec3_make(0, 0, 0);
    s->velocity = a3_vec3_make(0, 0, 34.3f);
    CHECK(a3_doppler(&ctx, s) == 1.0f, "at the listener: none");
}

static void test_rates_and_pitch(void)
{
    /* A 24 kHz buffer at 48 kHz: step 1/2, so frame i plays at i / 2: 50 i. */
    reset();
    buffer.sample_rate = 24000;
    play_right(1.0f, 0);
    a3_mix_s16(&ctx, out16, 100);
    EXPECT_LINE(100, 50);

    /* Pitch 2: 200 i; pitch 1.5: 150 i; pitch 0.5: 50 i; pitch 0 is taken as 1: 100 i. */
    static const float pitches[4] = { 2.0f, 1.5f, 0.5f, 0.0f };
    static const int scales[4] = { 200, 150, 50, 100 };
    for (int k = 0; k < 4; k++) {
        reset();
        play_right(pitches[k], 0);
        a3_mix_s16(&ctx, out16, 100);
        EXPECT_LINE(100, scales[k]);
    }

    /* A 96 kHz buffer at pitch 0.5: step 1 again, played the plain way. */
    reset();
    buffer.sample_rate = 96000;
    play_right(0.5f, 0);
    a3_mix_s16(&ctx, out16, 100);
    EXPECT_LINE(100, 100);
    CHECK(voices[0].step_target == (uint64_t)1 << 32, "96 kHz at half pitch steps by exactly 1");

    /* Clamped: pitch 10 plays at the fastest step, 4 (400 i); pitch 0.01 at the slowest, 1/16 (frame 16 at 1). */
    reset();
    play_right(10.0f, 0);
    a3_mix_s16(&ctx, out16, 50);
    EXPECT_LINE(50, 400);
    reset();
    play_right(0.01f, 0);
    a3_mix_s16(&ctx, out16, 33);
    EXPECT_RIGHT(16, 100);
    EXPECT_RIGHT(8, 50);
    EXPECT_RIGHT(32, 200);
}

static void test_ends(void)
{
    /* A one-shot of 10 frames at 24 kHz: 20 frames at 0, 0.5, ..., 9.5. The last reads half way between frame 9
       (900) and the silence after the end: 450. Finished right after it. */
    reset();
    buffer.sample_rate = 24000;
    buffer.frame_count = 10;
    play_right(1.0f, 0);
    a3_mix_s16(&ctx, out16, 19);
    EXPECT_RIGHT(18, 900);
    CHECK(!a3_voice_finished(&ctx, 0), "not finished before its last frame");
    a3_mix_s16(&ctx, out16, 3);
    EXPECT_RIGHT(0, 450);
    EXPECT_RIGHT(1, 0);
    CHECK(a3_voice_finished(&ctx, 0), "finished right after its last frame");

    /* A loop of three frames (0, 3000, 6000) at half speed: 0, 1500, 3000, 4500, 6000, then half way from the last
       frame back to the first: 3000, then 0, 1500, ... */
    reset();
    static int16_t three[3] = { 0, 3000, 6000 };
    buffer.samples = three;
    buffer.frame_count = 3;
    play_right(0.5f, 1);
    a3_mix_s16(&ctx, out16, 8);
    static const int expected[8] = { 0, 1500, 3000, 4500, 6000, 3000, 0, 1500 };
    for (int i = 0; i < 8; i++) EXPECT_RIGHT(i, expected[i]);
    a3_mix_s16(&ctx, out16, 4); /* and on round, across calls */
    static const int next[4] = { 3000, 4500, 6000, 3000 };
    for (int i = 0; i < 4; i++) EXPECT_RIGHT(i, next[i]);

    /* The same loop at pitch 2 for two frames (0, 6000), which leaves it at frame 4 of 3, then pitch 1, played the
       plain way: it carries on from frame 4 - 3 = 1: 3000, 6000, 0, 3000. */
    reset();
    buffer.samples = three;
    buffer.frame_count = 3;
    a3_source *s = play_right(2.0f, 1);
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_RIGHT(0, 0);
    EXPECT_RIGHT(1, 6000);
    s->pitch = 1.0f;
    a3_mix_s16(&ctx, out16, 4);
    static const int plain[4] = { 3000, 6000, 0, 3000 };
    for (int i = 0; i < 4; i++) EXPECT_RIGHT(i, plain[i]);
}

static void test_step_ramp(void)
{
    /* Ramp of 4 frames. 20 frames at pitch 1 (the plain way), then pitch 2: each frame plays at its position and
       then moves by its step, 1.25, 1.5, 1.75, 2: frames 20..25 play at 20, 21.25, 22.75, 24.5, 26.5, 28.5. */
    reset();
    ctx.ramp_frames = 4;
    a3_source *s = play_right(1.0f, 0);
    a3_mix_s16(&ctx, out16, 20);
    EXPECT_LINE(20, 100);
    s->pitch = 2.0f;
    a3_mix_s16(&ctx, out16, 6);
    static const int expected[6] = { 2000, 2125, 2275, 2450, 2650, 2850 };
    for (int i = 0; i < 6; i++) EXPECT_RIGHT(i, expected[i]);

    /* Back to pitch 1, interrupted half way: steps 1.75, 1.5, then towards 1.25 again from 1.5: 1.4375, 1.375,
       1.3125, 1.25. From 30.5 (where frame 26 plays): 30.5, 32.25, 33.75, then 35.1875, 36.5625, 37.875, 39.125. */
    s->pitch = 1.0f;
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_RIGHT(0, 3050);
    EXPECT_RIGHT(1, 3225);
    s->pitch = 1.25f;
    a3_mix_float(&ctx, outf, 5);
    static const float at[5] = { 33.75f, 35.1875f, 36.5625f, 37.875f, 39.125f };
    for (int i = 0; i < 5; i++)
        CHECK(close_to(outf[i * 2 + 1], 100.0f * at[i] / 32768.0f, 1e-6f), "interrupted, frame %d: %.8f, expected %.8f",
              i, outf[i * 2 + 1] * 32768.0f / 100.0f, at[i]);

    /* Back to exactly 1 (from 1.25: 1.1875, 1.125, 1.0625, 1), from 40.375: 40.375, 41.5625, 42.6875, 43.75; then
       44.75, 45.75 in the next call. The step is 1 again but the voice is between frames, so it keeps reading
       between them rather than snapping to frame 44. */
    s->pitch = 1.0f;
    a3_mix_float(&ctx, outf, 4);
    a3_mix_float(&ctx, outf + 8, 2);
    static const float back[6] = { 40.375f, 41.5625f, 42.6875f, 43.75f, 44.75f, 45.75f };
    for (int i = 0; i < 6; i++)
        CHECK(close_to(outf[i * 2 + 1], 100.0f * back[i] / 32768.0f, 1e-6f), "back to 1, frame %d: %.8f, expected %.8f",
              i, outf[i * 2 + 1] * 32768.0f / 100.0f, back[i]);
}

static void test_exact_positions(void)
{
    /* Ramp of 3 frames from step 1 to 2, which a third does not divide: 2^32 / 3 = 1431655765 rem 1, so the steps
       are 2^32 + 1431655765, 2^32 + 2863311530, 2^33 (rounded down, the last one exact). From frame 20, after those
       three and one more step of 2: 20 + 1 + 1 + 2 + 2 frames + (1431655765 + 2863311530 = 2^32 - 1) units:
       27 * 2^32 - 1. */
    reset();
    ctx.ramp_frames = 3;
    a3_source *s = play_right(1.0f, 0);
    a3_mix_s16(&ctx, out16, 20);
    s->pitch = 2.0f;
    a3_mix_s16(&ctx, out16, 4);
    uint64_t expected = ((uint64_t)27 << 32) - 1;
    CHECK(voices[0].position == expected, "a ramp a third does not divide: position %llu, expected %llu",
          (unsigned long long)voices[0].position, (unsigned long long)expected);

    /* A ramp longer than A3_MAX_RAMP_FRAMES is held to it (so |delta| * k, at most 2^34 * 2^20, fits in 64 bits). */
    reset();
    ctx.ramp_frames = 0xFFFFFFFFu;
    play_right(1.0f, 0);
    a3_mix_s16(&ctx, out16, 1);
    CHECK(ctx.ramp_frames == A3_MAX_RAMP_FRAMES, "ramp frames held to %u: %u", A3_MAX_RAMP_FRAMES, ctx.ramp_frames);
}

static void test_doppler_mix(void)
{
    /* Coming at 34.3 m/s from 10 m ahead, no fading: step 10/9, centre: frame 45 plays at 50, so 5000 * sqrt(1/2). */
    reset();
    a3_source *s = &sources[0];
    s->buffer = &buffer;
    s->position = a3_vec3_make(0, 0, -10);
    s->velocity = a3_vec3_make(0, 0, 34.3f);
    s->distance_model = A3_DISTANCE_NONE;
    s->play_count = 1;
    a3_mix_float(&ctx, outf, 46);
    float expected = 5000.0f * SQRT_HALF / 32768.0f;
    CHECK(close_to(outf[45 * 2], expected, 1e-6f) && outf[45 * 2] == outf[45 * 2 + 1],
          "Doppler: frame 45 at %.6f, expected 50", outf[45 * 2] * 32768.0f / 100.0f / SQRT_HALF);
}

static void test_itd_at_speed(void)
{
    /* ITD only, all right, pitch 2, a head made for 2.5 frames at the side: the left ear reads 2.5 output frames
       back, 5 buffer frames: frame i is 100 (2i - 5) on the left, 100 (2i) on the right, both times sqrt(1/2).
       Frame 2 reads 4 - 5 = -1: silence before the start. */
    reset();
    ctx.listener.head_radius = 2.5f * ctx.speed_of_sound / ((3.14159265f / 2.0f + 1.0f) * (float)RATE);
    a3_source *s = play_right(2.0f, 0);
    s->head_cues = A3_HEAD_ITD;
    a3_mix_float(&ctx, outf, 20);
    const float unit = SQRT_HALF / 32768.0f;
    CHECK(close_to(outf[10 * 2], 1500.0f * unit, 1e-6f) && close_to(outf[10 * 2 + 1], 2000.0f * unit, 1e-6f),
          "the delayed ear at pitch 2: (%.3f, %.3f), expected (15, 20)", outf[20] / unit / 100.0f,
          outf[21] / unit / 100.0f);
    CHECK(outf[2 * 2] == 0.0f, "silence before the start: %.8f", outf[4]);
}

static void test_itd_while_ramping(void)
{
    /* The same head at pitch 1 for 20 frames, then pitch 2 over a ramp of 4 frames: the frames play at 20, 21.25,
       22.75, 24.5, 26.5 with steps 1.25, 1.5, 1.75, 2, 2, and the left ear reads 2.5 times each frame's own step
       back: 16.875, 17.5, 18.375, 19.5, 21.5. */
    reset();
    ctx.listener.head_radius = 2.5f * ctx.speed_of_sound / ((3.14159265f / 2.0f + 1.0f) * (float)RATE);
    ctx.ramp_frames = 4;
    a3_source *s = play_right(1.0f, 0);
    s->head_cues = A3_HEAD_ITD;
    a3_mix_float(&ctx, outf, 20);
    s->pitch = 2.0f;
    a3_mix_float(&ctx, outf, 5);
    static const float left[5] = { 1687.5f, 1750.0f, 1837.5f, 1950.0f, 2150.0f };
    static const float right[5] = { 2000.0f, 2125.0f, 2275.0f, 2450.0f, 2650.0f };
    const float unit = SQRT_HALF / 32768.0f;
    for (int i = 0; i < 5; i++)
        CHECK(close_to(outf[i * 2], left[i] * unit, 1e-6f) && close_to(outf[i * 2 + 1], right[i] * unit, 1e-6f),
              "the delayed ear while the step ramps, frame %d: (%.3f, %.3f), expected (%.3f, %.3f)", i,
              outf[i * 2] / unit, outf[i * 2 + 1] / unit, left[i], right[i]);
}

static void test_no_drift(void)
{
    /* 44.1 kHz at 48 kHz for a second: 48000 steps of 0.91875 land on frame 44100, off by at most half a unit of
       2^-32 per step. */
    static int16_t silence[50000];
    a3_buffer quiet = { silence, 50000, 44100, 1 };
    reset();
    sources[0].buffer = &quiet;
    sources[0].play_count = 1;
    for (int i = 0; i < 48000; i += 1000) a3_mix_s16(&ctx, out16, 1000);
    int64_t off = (int64_t)voices[0].position - ((int64_t)44100 << 32);
    CHECK(off >= -24000 && off <= 24000, "a second of 44.1 kHz ends at frame 44100: off by %lld / 2^32",
          (long long)off);
}

/* A siren passing at 40 m/s with every head cue, the pitch drifting, moving every 300 frames, mixed in calls of
   the sizes in `sizes`; looping, or a one-shot of 3000 buffer frames. */
static void render_pass(float *dst, int frames, const int *sizes, int size_count, int looping)
{
    static int16_t siren[4000];
    for (int i = 0; i < 4000; i++)
        siren[i] = (int16_t)(12000.0f * sinf((float)i * 0.07f + 0.00002f * (float)i * (float)i));
    static a3_buffer siren_buffer = { siren, 4000, 44100, 1 };
    siren_buffer.frame_count = looping ? 4000 : 3000;
    reset();
    ctx.ramp_frames = 240;
    a3_source *s = &sources[0];
    s->buffer = &siren_buffer;
    s->looping = (uint8_t)looping;
    s->head_cues = A3_HEAD_ALL;
    s->radius = 1.0f;
    s->velocity = a3_vec3_make(40, 0, 0);
    s->play_count = 1;
    int done = 0, next = 0;
    while (done < frames) {
        float t = (float)done / (float)RATE;
        s->position = a3_vec3_make(-2.0f + 40.0f * t, 0.0f, -1.0f);
        s->pitch = 1.0f + 0.5f * t;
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
    static float whole[4000 * 2], pieces[4000 * 2];
    static const int one[1] = { 100000 };
    static const int odd[7] = { 1, 5, 64, 3, 255, 2, 77 };
    render_pass(whole, 4000, one, 1, 1);
    render_pass(pieces, 4000, odd, 7, 1);
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "resampled with Doppler: the same bytes however the calls are split");
    render_pass(whole, 4000, one, 1, 0);
    render_pass(pieces, 4000, odd, 7, 0);
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "a resampled one-shot: the same bytes however the calls are split");
    float peak = 0.0f;
    for (int i = 0; i < 4000 * 2; i++) peak = fabsf(whole[i]) > peak ? fabsf(whole[i]) : peak;
    CHECK(peak > 0.05f, "the siren is heard: peak %.3f", peak);
}

/* Three seconds of a siren passing 3 m in front at 30 m/s, panned: its pitch drops as it goes by. */
static void write_doppler(const char *folder)
{
    static int16_t tone[RATE / 100];
    for (int i = 0; i < RATE / 100; i++) /* 400 Hz with a little 800 */
        tone[i] = (int16_t)(9000.0f * sinf(2.0f * 3.14159265f * 4.0f * (float)i / (float)(RATE / 100)) +
                            3000.0f * sinf(2.0f * 3.14159265f * 8.0f * (float)i / (float)(RATE / 100)));
    static a3_buffer tone_buffer = { tone, RATE / 100, RATE, 1 };
    static int16_t wav[RATE * 3 * 2];
    reset();
    ctx.ramp_frames = RATE / 200;
    a3_source *s = &sources[0];
    s->buffer = &tone_buffer;
    s->looping = 1;
    s->reference_distance = 3.0f;
    s->velocity = a3_vec3_make(30, 0, 0);
    s->play_count = 1;
    for (int done = 0; done < RATE * 3; done += RATE / 100) {
        s->position = a3_vec3_make(-45.0f + 30.0f * (float)done / (float)RATE, 0.0f, -3.0f);
        a3_mix_s16(&ctx, wav + done * 2, RATE / 100);
    }
    CHECK(voices[0].step_target < (uint64_t)1 << 32, "going away at the end: a step below 1");
    CHECK(write_wav(folder, "doppler.wav", wav, 2, RATE, RATE * 3), "writes doppler.wav");
}

/* The general path's shortcuts must give what reading frame by frame gives. */
static void test_shortcuts(void)
{
    /* The step ramping down to exactly 1 from a whole frame: the frames on the way are still read between frames.
       At pitch 2 for 10 frames it is at 20; then pitch 1 over 8 frames, with a send on (so it takes the general
       path): steps 2 - k / 8, so frames at 20, 21.875, 23.625, 25.25, 26.75, 28.125, 29.375, 30.5, 31.5, 32.5, ...
       The reverb's first reflection is far later, so the output is the voice alone: 100 p / 32768. */
    static float memory[200000];
    static a3_reverb room;
    static const double at[12] = { 20, 21.875, 23.625, 25.25, 26.75, 28.125, 29.375, 30.5, 31.5, 32.5, 33.5, 34.5 };
    reset();
    ctx.ramp_frames = 8;
    play_right(2.0f, 0);
    a3_mix_float(&ctx, outf, 10);
    CHECK(a3_reverb_memory(RATE, 1.0f) <= 200000 && a3_reverb_init(&room, RATE, 1.0f, memory, 200000), "a reverb");
    ctx.reverb = &room;
    sources[0].reverb_send = 0.5f;
    sources[0].pitch = 1.0f;
    a3_mix_float(&ctx, outf, 12);
    int bad = -1;
    for (int i = 0; i < 12 && bad < 0; i++)
        if (outf[i * 2 + 1] != (float)(100.0 * at[i] / 32768.0)) bad = i;
    CHECK(bad < 0, "the step ramping down to 1 is read between frames until it is 1 (frame %d: %.4f, expected %.4f)",
          bad, bad >= 0 ? outf[bad * 2 + 1] * 32768.0f / 100.0f : 0.0f, bad >= 0 ? at[bad] : 0.0);
    ctx.reverb = NULL;

    /* A gain ramp's last frame is start + (target - start) * 1, which in float is not always the target: 0.15 to 0.7
       ends at 0.6999999. On the general path (pitch 1.5) a DC of 0.25 shows it, and the ramp is done after 8 frames
       however many more are mixed. */
    static int16_t dc[FRAMES];
    static a3_buffer dc_buffer = { dc, FRAMES, RATE, 1 };
    for (int i = 0; i < FRAMES; i++) dc[i] = 8192;
    reset();
    ctx.ramp_frames = 8;
    a3_source *s = play_right(1.5f, 1);
    s->buffer = &dc_buffer;
    s->gain = 0.15f;
    a3_mix_float(&ctx, outf, 4);
    s->gain = 0.7f;
    a3_mix_float(&ctx, outf, 20);
    volatile float start = 0.15f, target = 0.7f, t = 8.0f * (1.0f / 8.0f);
    float last = start + (target - start) * t;
    CHECK(last != target, "0.15 + (0.7 - 0.15) is not 0.7 in float (%.9g)", last);
    CHECK(outf[7 * 2 + 1] == 0.25f * last && outf[8 * 2 + 1] == 0.25f * target,
          "the ramp's last frame (%.9g, expected %.9g), then the target (%.9g)", outf[7 * 2 + 1], 0.25f * last,
          outf[8 * 2 + 1]);
    CHECK(voices[0].ramp_done == 8, "the ramp is done at 8 frames, not more (%u)", voices[0].ramp_done);
}

int main(int argc, char **argv)
{
    test_doppler();
    test_rates_and_pitch();
    test_ends();
    test_step_ramp();
    test_exact_positions();
    test_doppler_mix();
    test_itd_at_speed();
    test_itd_while_ramping();
    test_no_drift();
    test_shortcuts();
    test_splitting();
    write_doppler(argc > 1 ? argv[1] : ".");
    return finish("test_resample");
}
