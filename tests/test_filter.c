/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for occlusion, the air and the low-pass filter: the filter's coefficient for a gain at 5 kHz, the gain at
 * 5 kHz a source keeps, the filter's response from silence, closing and opening it in the middle of a sound, the
 * occlusion's own gain, the filter with head cues, and the same bytes however the mixing is split.
 *
 *   test_filter <output folder>
 *
 * Most checks run at 20 kHz, where 5 kHz is a quarter of the rate (w = pi/2, cos w = 0), so a gain of sqrt(0.2)
 * there gives a coefficient of exactly 0.5 (see a3_lowpass_coefficient): the filter y = (x + y1) / 2 is easy to
 * follow by hand. The test plays a tone at Nyquist (+0.5, -0.5, ...) or a constant 0.5, from the right (so the
 * right channel is the filtered sample and the left is 0). The output folder receives a buzz behind a wall that
 * closes and opens again (occlusion.wav).
 */
#include "test_util.h"

#define RATE 20000
#define FRAMES 64
#define SQRT_HALF 0.70710678f

static a3_context ctx;
static a3_source sources[2];
static a3_voice voices[2];
static int16_t out16[4096 * 2];
static int16_t nyquist[FRAMES], level[FRAMES];
static a3_buffer nyquist_buffer = { nyquist, FRAMES, 0, 1 }, level_buffer = { level, FRAMES, 0, 1 };

static void reset(void)
{
    for (int i = 0; i < 2; i++) a3_source_init(&sources[i]);
    a3_init(&ctx, RATE, sources, voices, 2);
    ctx.ramp_frames = 0;
    for (int i = 0; i < FRAMES; i++) {
        nyquist[i] = (int16_t)(i % 2 ? -16384 : 16384);
        level[i] = 16384;
    }
}

/* a source on the right, not fading with distance, looping */
static a3_source *play_right(a3_buffer *buffer)
{
    a3_source *s = &sources[0];
    s->buffer = buffer;
    s->position = a3_vec3_make(1, 0, 0);
    s->distance_model = A3_DISTANCE_NONE;
    s->looping = 1;
    s->play_count++;
    return s;
}

/* occlusion that keeps all the gain and sqrt(0.2) at 5 kHz: a coefficient of 0.5 at 20 kHz */
static void half_occlusion(a3_source *s)
{
    ctx.occlusion_gain = 1.0f;
    ctx.occlusion_hf = 0.2f;
    s->occlusion = 0.5f;
}

/* the right channel of frames [first, first + n) is expected[], the left 0 */
static void expect_right(int first, const int *expected, int n, int line)
{
    for (int i = 0; i < n; i++) {
        int f = first + i;
        if (out16[f * 2] != 0 || out16[f * 2 + 1] != expected[i]) {
            check(0, __FILE__, line, "frame %d: (%d, %d), expected (0, %d)", f, out16[f * 2], out16[f * 2 + 1],
                  expected[i]);
            return;
        }
    }
    check(1, __FILE__, line, "");
}
#define EXPECT_RIGHT(first, ...)                                                                                   \
    do {                                                                                                           \
        static const int expected_[] = { __VA_ARGS__ };                                                            \
        expect_right(first, expected_, (int)(sizeof expected_ / sizeof expected_[0]), __LINE__);                  \
    } while (0)

/* |H(w)| of y = a x + (1 - a) y1 */
static double response(float a, double w)
{
    double b = 1.0 - a;
    return a / sqrt(1.0 - 2.0 * b * cos(w) + b * b);
}

static void test_coefficient(void)
{
    /* At 20 kHz (cos w = 0) c = 1 / (1 - g^2): g^2 = 0.2 gives c = 1.25, b = 1.25 - 0.75 = 0.5, a = 0.5; g^2 = 0.5
       gives c = 2, b = 2 - sqrt 3, a = sqrt 3 - 1 = 0.7320508. At 10 kHz 5 kHz is Nyquist (cos w = -1): c = (1 + g^2)
       / (1 - g^2), and g = 1/3 gives c = 1.25 again, a = 0.5 (check: a / (1 + b) = 0.5 / 1.5 = 1/3). At 8 kHz 5 kHz
       is past Nyquist, so it is taken at Nyquist: the same. */
    float a = a3_lowpass_coefficient(20000, sqrtf(0.2f));
    CHECK(close_to(a, 0.5f, 1e-6f), "g^2 = 0.2 at a quarter of the rate: a = 0.5, got %.8f", a);
    a = a3_lowpass_coefficient(20000, SQRT_HALF);
    CHECK(close_to(a, 0.7320508f, 1e-6f), "g^2 = 0.5 at a quarter of the rate: a = sqrt 3 - 1, got %.8f", a);
    a = a3_lowpass_coefficient(10000, 1.0f / 3.0f);
    CHECK(close_to(a, 0.5f, 1e-6f), "g = 1/3 at Nyquist: a = 0.5, got %.8f", a);
    a = a3_lowpass_coefficient(8000, 1.0f / 3.0f);
    CHECK(close_to(a, 0.5f, 1e-6f), "past Nyquist it is taken at Nyquist: a = 0.5, got %.8f", a);
    CHECK(a3_lowpass_coefficient(48000, 1.0f) == 1.0f && a3_lowpass_coefficient(48000, 1.5f) == 1.0f,
          "a gain of 1 or more: open (1)");
    CHECK(a3_lowpass_coefficient(20000, 0.001f) == a3_lowpass_coefficient(20000, A3_MIN_HF_GAIN),
          "never below A3_MIN_HF_GAIN");

    /* At 48 kHz the gain at 5 kHz is what was asked, and lower gains close the filter further. */
    static const float gains[] = { 0.99f, 0.9f, 0.5f, 0.1f, 0.01f };
    double w = 2.0 * 3.14159265358979 * 5000.0 / 48000.0;
    float last = 1.0f;
    for (int i = 0; i < 5; i++) {
        a = a3_lowpass_coefficient(48000, gains[i]);
        double got = response(a, w);
        CHECK(fabs(got - gains[i]) <= 1e-5 * gains[i] + 1e-7, "48 kHz: asked %.2f at 5 kHz, got %.7f (a = %.6f)",
              gains[i], got, a);
        CHECK(a < last && a > 0.0f, "48 kHz: a falls with the gain (%.6f after %.6f)", a, last);
        last = a;
    }
}

static void test_hf_gain(void)
{
    /* The defaults: occlusion keeps 0.5 of the gain and 0.1 at 5 kHz; the air takes nothing. */
    reset();
    a3_source *s = &sources[0];
    s->position = a3_vec3_make(0, 0, -10);
    CHECK(ctx.occlusion_gain == 0.5f && ctx.occlusion_hf == 0.1f && ctx.air_hf_per_metre == 1.0f &&
              s->occlusion == 0.0f, "defaults: occlusion 0.5 and 0.1, no air, the source not occluded");
    CHECK(a3_source_hf_gain(&ctx, s) == 1.0f, "nothing in the way, no air: 1");

    /* occlusion 1: 0.1; 0.5: sqrt 0.1 = 0.3162278 (half in decibels); held to [0, 1] */
    s->occlusion = 1.0f;
    CHECK(close_to(a3_source_hf_gain(&ctx, s), 0.1f, 1e-7f), "occlusion 1: 0.1");
    s->occlusion = 0.5f;
    CHECK(close_to(a3_source_hf_gain(&ctx, s), 0.3162278f, 1e-6f), "occlusion 0.5: sqrt 0.1");
    s->occlusion = 2.0f;
    CHECK(close_to(a3_source_hf_gain(&ctx, s), 0.1f, 1e-7f), "occlusion 2 is held to 1");
    s->occlusion = -1.0f;
    CHECK(a3_source_hf_gain(&ctx, s) == 1.0f, "occlusion -1 is held to 0");

    /* the air: 0.5 a metre over 3 m: 0.125; over at most max_distance 2: 0.25; with occlusion 1 at 1 m: 0.05 */
    s->occlusion = 0.0f;
    ctx.air_hf_per_metre = 0.5f;
    s->position = a3_vec3_make(0, 3, 0);
    CHECK(close_to(a3_source_hf_gain(&ctx, s), 0.125f, 1e-7f), "air, 3 m: 0.125");
    s->max_distance = 2.0f;
    CHECK(close_to(a3_source_hf_gain(&ctx, s), 0.25f, 1e-7f), "air, up to max_distance 2: 0.25");
    s->max_distance = 1000.0f;
    s->position = a3_vec3_make(1, 0, 0);
    s->occlusion = 1.0f;
    CHECK(close_to(a3_source_hf_gain(&ctx, s), 0.05f, 1e-7f), "occlusion and 1 m of air: 0.1 * 0.5");

    /* a relative source: the distance from the listener, wherever it is */
    s->occlusion = 0.0f;
    s->relative = 1;
    s->position = a3_vec3_make(0, 0, -2);
    ctx.listener.position = a3_vec3_make(100, 0, 0);
    CHECK(close_to(a3_source_hf_gain(&ctx, s), 0.25f, 1e-7f), "relative, 2 m: 0.25");

    /* the floor */
    s->relative = 0;
    ctx.occlusion_hf = 0.0001f;
    s->occlusion = 1.0f;
    CHECK(a3_source_hf_gain(&ctx, s) == A3_MIN_HF_GAIN, "never below A3_MIN_HF_GAIN");
}

static void test_filter_from_silence(void)
{
    /* A sound that starts behind the wall starts the filter from silence: y = (x + y1) / 2 on +0.5, -0.5, ...
       0.25, -0.125, 0.1875, -0.15625, 0.171875, -0.1640625: 8192, -4096, 6144, -5120, 5632, -5376 (towards
       +-1/6 of full scale: 5461, the gain a / (2 - a) = 1/3 at Nyquist). */
    reset();
    a3_source *s = play_right(&nyquist_buffer);
    half_occlusion(s);
    a3_mix_s16(&ctx, out16, 40);
    EXPECT_RIGHT(0, 8192, -4096, 6144, -5120, 5632, -5376);
    CHECK(abs(out16[39 * 2 + 1] + 5461) <= 1, "Nyquist settles at a third: %d", out16[39 * 2 + 1]);

    /* A constant goes through whole (the gain at DC is 1): 0.25, 0.375, 0.4375, 0.46875 ... to 0.5. */
    reset();
    s = play_right(&level_buffer);
    half_occlusion(s);
    a3_mix_s16(&ctx, out16, 40);
    EXPECT_RIGHT(0, 8192, 12288, 14336, 15360, 15872);
    EXPECT_RIGHT(39, 16384);

    /* The air does the same: 2 m of air at 0.2^(1/4) a metre leaves sqrt 0.2 at 5 kHz. */
    reset();
    s = play_right(&nyquist_buffer);
    s->position = a3_vec3_make(2, 0, 0);
    ctx.air_hf_per_metre = powf(0.2f, 0.25f);
    a3_mix_s16(&ctx, out16, 6);
    EXPECT_RIGHT(0, 8192, -4096, 6144, -5120, 5632, -5376);

    /* So does a relative source 2 m to the right, with the listener elsewhere and turned */
    reset();
    s = play_right(&nyquist_buffer);
    s->position = a3_vec3_make(2, 0, 0);
    s->relative = 1;
    ctx.listener.position = a3_vec3_make(-50, 7, 3);
    ctx.listener.forward = a3_vec3_make(0, 0, 1);
    ctx.air_hf_per_metre = powf(0.2f, 0.25f);
    a3_mix_s16(&ctx, out16, 6);
    EXPECT_RIGHT(0, 8192, -4096, 6144, -5120, 5632, -5376);
}

static void test_occlusion_gain(void)
{
    /* occlusion 0.5 with occlusion_gain 0.25: half the gain (0.25^0.5); the filter open (occlusion_hf 1) */
    reset();
    a3_source *s = play_right(&nyquist_buffer);
    ctx.occlusion_gain = 0.25f;
    ctx.occlusion_hf = 1.0f;
    s->occlusion = 0.5f;
    a3_mix_s16(&ctx, out16, 4);
    EXPECT_RIGHT(0, 8192, -8192, 8192, -8192);
    CHECK(voices[0].target[A3_PARAM_LOWPASS] == 1.0f, "occlusion_hf 1: the filter stays open");

    /* the defaults at occlusion 1: half the gain, and the high frequencies down: a constant settles at 8192 */
    reset();
    s = play_right(&level_buffer);
    s->occlusion = 1.0f;
    a3_mix_s16(&ctx, out16, 100); /* a = 0.132: (1 - a)^100 is below half a step */
    EXPECT_RIGHT(99, 8192);
    CHECK(out16[1] < 8192, "and the filter starts from silence: %d", out16[1]);
}

static void test_closing_and_opening(void)
{
    /* Open, the tone plays as it is: 16384, -16384, ... Then the wall closes over a 4-frame ramp: a = 0.875, 0.75,
       0.625, 0.5, 0.5 ... The filter has not been running, so it starts from the frame it hears first, as if it had
       been open: y1 = x on frame 0 of the ramp.
         +0.5: 0.875 * 0.5 + 0.125 * 0.5 = 0.5                      16384
         -0.5: -0.375 + 0.25 * 0.5 = -0.25                         -8192
         +0.5: 0.3125 + 0.375 * -0.25 = 0.21875                     7168
         -0.5: -0.25 + 0.5 * 0.21875 = -0.140625                   -4608
         +0.5: 0.25 - 0.0703125 = 0.1796875                         5888
         -0.5: -0.25 + 0.08984375 = -0.16015625                    -5248
         +0.5: 0.25 - 0.080078125 = 0.169921875                     5568
         -0.5: -0.25 + 0.0849609375 = -0.1650390625                -5408 */
    reset();
    ctx.ramp_frames = 4;
    a3_source *s = play_right(&nyquist_buffer);
    a3_mix_s16(&ctx, out16, 6);
    EXPECT_RIGHT(0, 16384, -16384, 16384, -16384, 16384, -16384);
    half_occlusion(s);
    a3_mix_s16(&ctx, out16 + 6 * 2, 8);
    EXPECT_RIGHT(6, 16384, -8192, 7168, -4608, 5888, -5248, 5568, -5408);

    /* Opening, a = 0.625, 0.75, 0.875, 1: the filter carries on from where it is: +0.5: 0.3125 + 0.375 *
       -0.1650390625 = 0.2506103515625, 8212. Once it is open the tone is back exactly as it was, even in the block
       in which it opened (a x + (1 - a) y1 is x when a is 1), as floats too. */
    static float outf[12 * 2];
    s->occlusion = 0.0f;
    a3_mix_float(&ctx, outf, 12);
    for (int i = 0; i < 12 * 2; i++) out16[14 * 2 + i] = (int16_t)floorf(outf[i] * 32768.0f + 0.5f);
    EXPECT_RIGHT(14, 8212);
    EXPECT_RIGHT(18, 16384, -16384, 16384, -16384, 16384, -16384, 16384, -16384);
    int exact = 1;
    for (int i = 4; i < 12; i++) exact &= outf[i * 2] == 0.0f && outf[i * 2 + 1] == (i % 2 ? -0.5f : 0.5f);
    CHECK(exact, "open again: each frame exactly as it was");

    /* Closing again starts it afresh from the next frame. */
    half_occlusion(s);
    a3_mix_s16(&ctx, out16 + 26 * 2, 4);
    EXPECT_RIGHT(26, 16384, -8192, 7168, -4608);

    /* Without a ramp the filter closes at once, still from the frame it hears first: 0.5, then -0.25 + 0.25 = 0,
       0.25, -0.125. */
    reset();
    s = play_right(&nyquist_buffer);
    a3_mix_s16(&ctx, out16, 2);
    half_occlusion(s);
    a3_mix_s16(&ctx, out16 + 2 * 2, 4);
    EXPECT_RIGHT(2, 16384, 0, 8192, -4096);
}

static void test_with_head_cues(void)
{
    /* Straight ahead with the interaural delay: no delay, both ears at sqrt(1/2), each through its own filter:
       0.25, -0.125, 0.1875, -0.15625 times sqrt(1/2): 5792.6, -2896.3, 4344.5, -3620.4 -> 5793, -2896, 4344, -3620. */
    reset();
    a3_source *s = play_right(&nyquist_buffer);
    s->position = a3_vec3_make(0, 0, -1);
    s->head_cues = A3_HEAD_ITD;
    half_occlusion(s);
    a3_mix_s16(&ctx, out16, 4);
    static const int expected[] = { 5793, -2896, 4344, -3620 };
    int ok = 1;
    for (int i = 0; i < 4; i++) ok &= out16[i * 2] == expected[i] && out16[i * 2 + 1] == expected[i];
    CHECK(ok, "head cues and the filter: (%d, %d) (%d, %d) (%d, %d) (%d, %d)", out16[0], out16[1], out16[2],
          out16[3], out16[4], out16[5], out16[6], out16[7]);

    /* Turning the head cues off in the middle: the one filter carries on from the left ear's state. */
    s->head_cues = 0;
    s->position = a3_vec3_make(1, 0, 0);
    a3_mix_s16(&ctx, out16, 1); /* +0.5: 0.25 - 0.078125 = 0.171875 */
    CHECK(out16[0] == 0 && out16[1] == 5632, "head cues off, the filter on: (%d, %d), expected (0, 5632)",
          out16[0], out16[1]);

    /* From the side with the interaural delay (a head whose delay at the side is exactly 2 frames) the ears hear
       different things, each through its own filter. A constant 0.5 from silence: the right ear (no delay) 0.25,
       0.375, 0.4375, 0.46875; the left, 2 frames late, 0, 0, 0.25, 0.375; times sqrt(1/2): 5793, 8689, 10137,
       10861 and 0, 0, 5793, 8689. */
    reset();
    s = play_right(&level_buffer);
    s->head_cues = A3_HEAD_ITD;
    half_occlusion(s);
    ctx.listener.head_radius = 2.0f * ctx.speed_of_sound / ((3.14159265f / 2.0f + 1.0f) * (float)RATE);
    a3_mix_s16(&ctx, out16, 4);
    static const int16_t side[8] = { 0, 5793, 0, 8689, 5793, 10137, 8689, 10861 };
    CHECK(memcmp(out16, side, sizeof side) == 0, "from the side, a filter per ear: (%d, %d) (%d, %d) (%d, %d) (%d, %d)",
          out16[0], out16[1], out16[2], out16[3], out16[4], out16[5], out16[6], out16[7]);

    /* Switching the head shadow on while the filter runs: the shadow filter starts from silence, the low-pass
       carries on. Straight ahead, once a constant 0.5 has settled through the low-pass (y1 = 0.5), the shadow's first
       output is (b_one + alpha b_alpha) x with g = 20000 * 0.0875 / 343 = 5.102041, b_one = 1 / (1 + g) = 0.163934,
       b_alpha = g / (1 + g) = 0.836066 and alpha = 1.05 + 0.95 cos(1.2 * 90 degrees) = 0.756434: 0.796364 * 0.5 =
       0.398182; through the low-pass (0.398182 + 0.5) / 2 = 0.449091; times sqrt(1/2): 10405.7. Starting the
       low-pass from silence too would give 0.199091, 4613. */
    reset();
    s = play_right(&level_buffer);
    s->position = a3_vec3_make(0, 0, -1);
    half_occlusion(s);
    a3_mix_s16(&ctx, out16, 40);
    s->head_cues = A3_HEAD_SHADOW;
    a3_mix_s16(&ctx, out16, 1);
    CHECK(abs(out16[0] - 10406) <= 1 && out16[1] == out16[0],
          "the shadow switching on, the low-pass carrying on: (%d, %d), expected about 10406", out16[0], out16[1]);
}

/* A mono source with every head cue circling behind a wall that keeps moving, and a stereo one whose occlusion
   comes and goes, in calls of the given sizes; the parameters change every 300 frames. */
static void render_pass(float *dst, int frames, const int *sizes, int size_count)
{
    static int16_t buzz[3000], pair[2000 * 2];
    for (int i = 0; i < 3000; i++) buzz[i] = (int16_t)((i * 37 % 200 - 100) * 90);
    for (int i = 0; i < 2000; i++) {
        pair[i * 2] = (int16_t)(9000.0f * sinf((float)i * 0.05f));
        pair[i * 2 + 1] = (int16_t)((i * 53 % 300 - 150) * 60);
    }
    static a3_buffer buzz_buffer = { buzz, 3000, 44100, 1 }, pair_buffer = { pair, 2000, 48000, 2 };
    for (int i = 0; i < 2; i++) a3_source_init(&sources[i]);
    a3_init(&ctx, 48000, sources, voices, 2);
    ctx.ramp_frames = 240;
    ctx.air_hf_per_metre = 0.9f;
    a3_source *mono = &sources[0], *two = &sources[1];
    mono->buffer = &buzz_buffer;
    mono->looping = 1;
    mono->head_cues = A3_HEAD_ALL;
    mono->play_count = 1;
    two->buffer = &pair_buffer;
    two->looping = 1;
    two->relative = 1;
    two->play_count = 1;
    int done = 0, next = 0, segment = 0;
    while (done < frames) {
        float t = (float)done / 48000.0f;
        mono->position = a3_vec3_make(3.0f * sinf(9.0f * t), 0.0f, 3.0f * cosf(9.0f * t));
        mono->occlusion = 0.5f + 0.5f * sinf(13.0f * t);
        two->occlusion = segment % 3 == 1 ? 0.0f : segment % 3 == 2 ? 0.7f : 0.3f; /* open in every third */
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
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "occlusion and air: the same bytes however the calls are split");
}

static void write_occlusion(const char *folder)
{
    static int16_t buzz[RATE / 100];
    for (int i = 0; i < RATE / 100; i++) buzz[i] = (int16_t)((i * 4 % 200 - 100) * 100); /* a 100 Hz sawtooth */
    static a3_buffer buzz_buffer = { buzz, RATE / 100, RATE, 1 };
    static int16_t wav[48000 * 4 * 2];
    a3_source_init(&sources[0]);
    a3_init(&ctx, 48000, sources, voices, 1);
    a3_source *s = &sources[0];
    s->buffer = &buzz_buffer;
    s->looping = 1;
    s->position = a3_vec3_make(1, 0, -2);
    s->play_count = 1;
    for (int done = 0; done < 48000 * 4; done += 480) { /* a wall closing over the first two seconds, then opening */
        float t = (float)done / 48000.0f;
        s->occlusion = t < 2.0f ? t / 2.0f : 2.0f - t / 2.0f;
        a3_mix_s16(&ctx, wav + done * 2, 480);
    }
    CHECK(write_wav(folder, "occlusion.wav", wav, 2, 48000, 48000 * 4), "writes occlusion.wav");
}

int main(int argc, char **argv)
{
    test_coefficient();
    test_hf_gain();
    test_filter_from_silence();
    test_occlusion_gain();
    test_closing_and_opening();
    test_with_head_cues();
    test_splitting();
    write_occlusion(argc > 1 ? argv[1] : ".");
    return finish("test_filter");
}
