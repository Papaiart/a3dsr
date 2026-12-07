/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for the spherical head model and the source radius: the interaural delay and the head shadow on their
 * own, an impulse delayed between two frames, silence before the start and a loop going round, the delay
 * sliding as a source crosses over, the shadow filter's gain at DC and at Nyquist from every side, the tail of
 * a one-shot, a restart, and the same bytes however the mixing is split.
 *
 *   test_head <output folder>
 *
 * The expected samples are worked out by hand from the formulas at the top of a3dsr.h; the output folder
 * receives a source circling the listener with every head cue (head_circle.wav), for headphones.
 */
#include "test_util.h"

#define RATE 48000
#define FRAMES 2048
#define PI 3.14159265358979f
#define SQRT_HALF 0.70710678f

static a3_context ctx;
static a3_source sources[2];
static a3_voice voices[2];
static int16_t out16[FRAMES * 2];
static float outf[FRAMES * 2];
static int16_t samples[FRAMES];
static a3_buffer buffer = { samples, FRAMES, RATE, 1 };

static void reset(void)
{
    for (int i = 0; i < 2; i++) a3_source_init(&sources[i]);
    a3_init(&ctx, RATE, sources, voices, 2);
    ctx.ramp_frames = 0;
}

static a3_source *play(uint8_t cues, float x, float y, float z, uint32_t frames, int looping)
{
    a3_source *s = &sources[0];
    buffer.frame_count = frames;
    s->buffer = &buffer;
    s->position = a3_vec3_make(x, y, z);
    s->distance_model = A3_DISTANCE_NONE;
    s->head_cues = cues;
    s->looping = (uint8_t)looping;
    s->play_count++;
    return s;
}

/* a head whose interaural delay at the side is exactly `frames` frames: radius * (pi/2 + 1) / c * rate */
static void head_for_side_delay(float frames)
{
    ctx.listener.head_radius = frames * ctx.speed_of_sound / ((PI / 2.0f + 1.0f) * (float)RATE);
}

static void expect_frame(int frame, int left, int right, int line)
{
    check(out16[frame * 2] == left && out16[frame * 2 + 1] == right, __FILE__, line,
          "frame %d: (%d, %d), expected (%d, %d)", frame, out16[frame * 2], out16[frame * 2 + 1], left, right);
}
#define EXPECT_FRAME(frame, l, r) expect_frame(frame, l, r, __LINE__)

/* frames [from, to) of one side (0 left, 1 right) of the last 16-bit output all equal value */
static void expect_run(int side, int from, int to, int value, int line)
{
    for (int f = from; f < to; f++)
        if (out16[f * 2 + side] != value) {
            check(0, __FILE__, line, "%s frame %d: %d, expected %d (frames %d to %d)", side ? "right" : "left", f,
                  out16[f * 2 + side], value, from, to - 1);
            return;
        }
    check(1, __FILE__, line, "");
}
#define EXPECT_RUN(side, from, to, value) expect_run(side, from, to, value, __LINE__)

static int within(int value, int expected) { return value >= expected - 1 && value <= expected + 1; }

static void test_formulas(void)
{
    reset();
    CHECK(ctx.speed_of_sound == 343.0f && ctx.listener.head_radius == 0.0875f, "the default head and air");
    CHECK(sources[0].radius == 0.0f && sources[0].head_cues == 0, "a source is a panned point by default");

    /* alpha = 1.05 + 0.95 cos(1.2 theta): theta 0 -> 2; 60 deg -> 1.05 + 0.95 cos 72 = 1.3435661;
       90 deg -> 1.05 + 0.95 cos 108 = 0.7564339; 150 deg -> 1.05 + 0.95 cos 180 = 0.1;
       180 deg -> 1.05 + 0.95 cos 216 = 0.2814339 */
    CHECK(close_to(a3_shadow_gain(1.0f), 2.0f, 1e-6f), "shadow facing the ear: %.7f", a3_shadow_gain(1.0f));
    CHECK(close_to(a3_shadow_gain(0.5f), 1.3435661f, 1e-6f), "shadow at 60: %.7f", a3_shadow_gain(0.5f));
    CHECK(close_to(a3_shadow_gain(0.0f), 0.7564339f, 1e-6f), "shadow ahead: %.7f", a3_shadow_gain(0.0f));
    CHECK(close_to(a3_shadow_gain(-0.8660254f), 0.1f, 1e-5f), "shadow at 150: %.7f", a3_shadow_gain(-0.8660254f));
    CHECK(close_to(a3_shadow_gain(-1.0f), 0.2814339f, 1e-6f), "shadow at 180: %.7f", a3_shadow_gain(-1.0f));

    /* Woodworth: 0.0875 / 343 * (pi/2 + 1) * 48000 = 31.479139 frames at the side */
    CHECK(close_to(a3_itd_frames(&ctx, 1.0f), 31.479139f, 1e-4f), "default delay at the side: %.6f",
          a3_itd_frames(&ctx, 1.0f));
    /* a head of radius c / rate: theta + sin theta frames; at pan 0.5, theta = 30 deg: pi/6 + 0.5 = 1.0235988 */
    ctx.listener.head_radius = ctx.speed_of_sound / (float)RATE;
    CHECK(close_to(a3_itd_frames(&ctx, 1.0f), 2.5707963f, 1e-5f), "unit head at the side: %.7f",
          a3_itd_frames(&ctx, 1.0f));
    CHECK(close_to(a3_itd_frames(&ctx, 0.5f), 1.0235988f, 1e-5f), "unit head at 30: %.7f",
          a3_itd_frames(&ctx, 0.5f));
    CHECK(a3_itd_frames(&ctx, -0.5f) == a3_itd_frames(&ctx, 0.5f), "the delay is the same on both sides");
    CHECK(a3_itd_frames(&ctx, 0.0f) == 0.0f, "no delay ahead");
    ctx.listener.head_radius = 1.0f;
    CHECK(a3_itd_frames(&ctx, 1.0f) == (float)A3_MAX_DELAY_FRAMES, "a huge head is held at the longest delay");
}

static void test_radius(void)
{
    /* Panned, radius 2, at distance 1 on the right: pan 1 * 1 / 2 = 0.5, so (cos 67.5, sin 67.5) * 16384 =
       (6269.89, 15136.84) -> (6270, 15137). Outside the radius: all right. At the listener: the centre. */
    reset();
    for (int i = 0; i < FRAMES; i++) samples[i] = 16384;
    a3_source *s = play(0, 1, 0, 0, FRAMES, 1);
    s->radius = 2.0f;
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 6270, 15137);
    s->position = a3_vec3_make(3, 0, 0);
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 0, 16384);
    s->position = a3_vec3_make(0, 0, 0);
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 11585, 11585);
}

static void test_itd(void)
{
    /* ITD only, all right, a head made for a delay of 2.5 frames at the side. An impulse of 16384 at frame 10:
       both ears at gain sqrt(1/2), no panning. The right ear has it at frame 10: 11585. The left ear reads 2.5
       frames back, half of frame n - 2 and half of n - 3: 0.5 * 11585.24 = 5792.6 -> 5793 at frames 12 and 13. */
    reset();
    head_for_side_delay(2.5f);
    memset(samples, 0, sizeof samples);
    samples[10] = 16384;
    play(A3_HEAD_ITD, 1, 0, 0, 40, 0);
    a3_mix_s16(&ctx, out16, 120);
    EXPECT_RUN(1, 0, 10, 0);
    EXPECT_FRAME(10, 0, 11585);
    EXPECT_RUN(1, 11, 120, 0);
    EXPECT_RUN(0, 0, 12, 0);
    EXPECT_FRAME(12, 5793, 0);
    EXPECT_FRAME(13, 5793, 0);
    EXPECT_RUN(0, 14, 120, 0);

    /* Mirrored on the left. */
    reset();
    head_for_side_delay(2.5f);
    play(A3_HEAD_ITD, -1, 0, 0, 40, 0);
    a3_mix_s16(&ctx, out16, 20);
    EXPECT_FRAME(10, 11585, 0);
    EXPECT_FRAME(12, 0, 5793);
    EXPECT_FRAME(13, 0, 5793);

    /* The tail: the impulse at the last frame (39) of a one-shot reaches the left ear at frames 41 and 42, after
       the end; the voice finishes A3_HEAD_TAIL_FRAMES after its last frame. */
    reset();
    head_for_side_delay(2.5f);
    memset(samples, 0, sizeof samples);
    samples[39] = 16384;
    play(A3_HEAD_ITD, 1, 0, 0, 40, 0);
    a3_mix_s16(&ctx, out16, 41);
    EXPECT_FRAME(39, 0, 11585);
    CHECK(!a3_voice_finished(&ctx, 0), "not finished at its last frame: the delayed ear still plays");
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_FRAME(0, 5793, 0); /* frame 41 */
    EXPECT_FRAME(1, 5793, 0); /* frame 42 */
    a3_mix_s16(&ctx, out16, 40 + A3_HEAD_TAIL_FRAMES - 44);
    CHECK(!a3_voice_finished(&ctx, 0), "not finished a frame before the tail's end");
    a3_mix_s16(&ctx, out16, 1);
    CHECK(a3_voice_finished(&ctx, 0), "finished at the tail's end");

    /* Before the start the delayed ear hears silence; once a loop has gone round, its end. A loop of 100 frames
       of 16384: the left ear is 0, 0, then half (5793) at frame 2 (half of frame 0, half of frame -1), then
       11585 from frame 3 on, also across the loop (frame 100 reads 97.5) and across blocks. */
    reset();
    head_for_side_delay(2.5f);
    for (int i = 0; i < FRAMES; i++) samples[i] = 16384;
    play(A3_HEAD_ITD, 1, 0, 0, 100, 1);
    a3_mix_s16(&ctx, out16, 600);
    EXPECT_RUN(0, 0, 2, 0);
    EXPECT_FRAME(2, 5793, 11585);
    EXPECT_RUN(0, 3, 600, 11585);
    EXPECT_RUN(1, 0, 600, 11585);
    a3_mix_s16(&ctx, out16, 300); /* the next call carries on round the loop */
    EXPECT_RUN(0, 0, 300, 11585);
}

static void test_itd_ramp(void)
{
    /* A ramp signal, 100 * n: reading it d frames back between two frames gives exactly 100 * (n - d), so the
       sliding delay can be read off the samples. Ramp of 4 frames, ITD only, delay 2.5 at the side.
       On the right for 20 frames: left = 100 (n - 2.5), right = 100 n, both times sqrt(1/2) / 32768.
       Then moved to the left: the left delay slides 2.5 -> 0 (1.875, 1.25, 0.625, 0), the right 0 -> 2.5. */
    reset();
    ctx.ramp_frames = 4;
    head_for_side_delay(2.5f);
    for (int i = 0; i < FRAMES; i++) samples[i] = (int16_t)(100 * i < 32767 ? 100 * i : 32767);
    a3_source *s = play(A3_HEAD_ITD, 1, 0, 0, 300, 0);
    a3_mix_float(&ctx, outf, 20);
    const float unit = SQRT_HALF / 32768.0f;
    CHECK(close_to(outf[10 * 2], 750.0f * unit, 1e-6f) && close_to(outf[10 * 2 + 1], 1000.0f * unit, 1e-6f),
          "on the right: (%.8f, %.8f)", outf[20], outf[21]);
    s->position = a3_vec3_make(-1, 0, 0);
    a3_mix_float(&ctx, outf, 6);
    static const float delay_left[6] = { 1.875f, 1.25f, 0.625f, 0.0f, 0.0f, 0.0f };
    static const float delay_right[6] = { 0.625f, 1.25f, 1.875f, 2.5f, 2.5f, 2.5f };
    for (int k = 0; k < 6; k++) {
        float n = 20.0f + (float)k;
        float left = 100.0f * (n - delay_left[k]) * unit, right = 100.0f * (n - delay_right[k]) * unit;
        CHECK(close_to(outf[k * 2], left, 1e-6f) && close_to(outf[k * 2 + 1], right, 1e-6f),
              "crossing over, frame %d: (%.8f, %.8f), expected (%.8f, %.8f)", 20 + k, outf[k * 2], outf[k * 2 + 1],
              left, right);
    }

    /* Interrupted: back to the right for 2 frames (left delay 0 -> 0.625, 1.25), then to the left again: a new
       ramp from 1.25 down to 0: 0.9375, 0.625, 0.3125, 0. */
    s->position = a3_vec3_make(1, 0, 0);
    a3_mix_float(&ctx, outf, 2);
    CHECK(close_to(outf[2], 100.0f * (27.0f - 1.25f) * unit, 1e-6f), "half way back: %.8f", outf[2]);
    s->position = a3_vec3_make(-1, 0, 0);
    a3_mix_float(&ctx, outf, 4);
    static const float back[4] = { 0.9375f, 0.625f, 0.3125f, 0.0f };
    for (int k = 0; k < 4; k++) {
        float left = 100.0f * (28.0f + (float)k - back[k]) * unit;
        CHECK(close_to(outf[k * 2], left, 1e-6f), "the delay ramps on from where it was, frame %d: %.8f, expected %.8f",
              28 + k, outf[k * 2], left);
    }
}

/* the last 16-bit output's level at a late frame, once the filters have settled (|sample|) */
static int settled(int side) { return abs(out16[1500 * 2 + side]); }

static void test_shadow(void)
{
    /* DC passes the head shadow unchanged: a constant 16384 all right is sqrt(1/2) * 16384 = 11585 in both ears,
       with no panning. */
    a3_source *s;
    reset();
    for (int i = 0; i < FRAMES; i++) samples[i] = 16384;
    play(A3_HEAD_SHADOW, 1, 0, 0, FRAMES, 0);
    a3_mix_s16(&ctx, out16, 1600);
    CHECK(within(out16[1500 * 2], 11585) && within(out16[1500 * 2 + 1], 11585), "DC through the shadow: (%d, %d)",
          out16[1500 * 2], out16[1500 * 2 + 1]);

    /* Nyquist (8192, -8192, ...) is scaled by alpha: all right, the right ear faces it (alpha 2):
       8192 * 2 * sqrt(1/2) = 11585.2; the left ear is at 180 degrees (alpha 0.2814339): 1630.2. */
    for (int i = 0; i < FRAMES; i++) samples[i] = (int16_t)(i & 1 ? -8192 : 8192);
    reset();
    play(A3_HEAD_SHADOW, 1, 0, 0, FRAMES, 0);
    a3_mix_s16(&ctx, out16, 1600);
    CHECK(within(settled(1), 11585) && within(settled(0), 1630), "Nyquist from the right: left %d, right %d",
          settled(0), settled(1));
    CHECK((out16[1500 * 2 + 1] > 0) == (samples[1500] > 0), "the filter keeps the sign at Nyquist");

    /* Ahead: both ears at 90 degrees, alpha 0.7564339: 8192 * 0.7564339 * sqrt(1/2) = 4381.7. */
    reset();
    play(A3_HEAD_SHADOW, 0, 0, -2, FRAMES, 0);
    a3_mix_s16(&ctx, out16, 1600);
    CHECK(within(settled(0), 4382) && within(settled(1), 4382), "Nyquist ahead: %d, %d", settled(0), settled(1));

    /* Behind: the same angles, and half the high frequencies again (A3_REAR_SHADOW): 2190.9. */
    reset();
    play(A3_HEAD_SHADOW, 0, 0, 2, FRAMES, 0);
    a3_mix_s16(&ctx, out16, 1600);
    CHECK(within(settled(0), 2191) && within(settled(1), 2191), "Nyquist behind: %d, %d", settled(0), settled(1));

    /* Turning the shadow back on starts the filters from silence, as a new sound would: the first frame of a
       constant 16384 all right is b0 x for the right ear, b0 = (1 + 2 g) / (1 + g) with g = 48000 * 0.0875 / 343
       = 12.244898: 1.9244992 * 11585.24 = 22295.8 -> 22296 (the shelf's first response to a step). Kept from
       before, the settled filters would give 11585. */
    reset();
    for (int i = 0; i < FRAMES; i++) samples[i] = 16384;
    s = play(A3_HEAD_SHADOW, 1, 0, 0, FRAMES, 0);
    a3_mix_s16(&ctx, out16, 1000);
    s->head_cues = A3_HEAD_ITD;
    a3_mix_s16(&ctx, out16, 10);
    s->head_cues = A3_HEAD_SHADOW;
    a3_mix_s16(&ctx, out16, 1);
    CHECK(out16[1] == 22296, "the shadow turned on again starts from silence: right %d", out16[1]);

    /* A restart starts the filters from silence: the first frames come out as they did the first time. */
    reset();
    s = play(A3_HEAD_ALL, 1, 0, -1, FRAMES, 0);
    a3_mix_s16(&ctx, out16, 8);
    int16_t first[16];
    memcpy(first, out16, sizeof first);
    a3_mix_s16(&ctx, out16, 100);
    s->play_count++;
    a3_mix_s16(&ctx, out16, 8);
    CHECK(memcmp(first, out16, sizeof first) == 0, "a restart sounds like the first start");
}

/* A source with every head cue passing through the listener (radius 1), moving every 400 frames, mixed in
   calls of the sizes in `sizes` between moves; looping, or a one-shot of 1000 frames. */
static void render_pass(float *dst, int frames, const int *sizes, int size_count, int looping)
{
    uint32_t seed = 99;
    for (int i = 0; i < FRAMES; i++) {
        seed = seed * 1664525u + 1013904223u;
        samples[i] = (int16_t)(seed >> 16);
    }
    reset();
    ctx.ramp_frames = 240;
    a3_source *s = play(A3_HEAD_ALL, -5, 0, 0, looping ? FRAMES : 1000, looping);
    s->distance_model = A3_DISTANCE_INVERSE;
    s->radius = 1.0f;
    int done = 0, next = 0;
    while (done < frames) {
        s->position = a3_vec3_make(-5.0f + 10.0f * (float)done / (float)frames, 0.0f, 0.1f);
        int end = done + 400 < frames ? done + 400 : frames;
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
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "head cues: the same bytes however the calls are split");
    /* A one-shot of 1000 frames: its tail stops at the same frame however the calls fall. */
    render_pass(whole, 4000, one, 1, 0);
    render_pass(pieces, 4000, odd, 7, 0);
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "a one-shot's tail: the same bytes however the calls are split");
}

/* Two seconds of a click train circling the listener at 2 m with every head cue, for headphones. */
static void write_circle(const char *folder)
{
    static int16_t wav[RATE * 2 * 2], click[RATE / 8]; /* a click, then silence: 8 clicks a second */
    static a3_buffer click_buffer = { click, RATE / 8, RATE, 1 };
    for (int i = 0; i < 64; i++) click[i] = (int16_t)((i & 1 ? -1 : 1) * 20000 * (64 - i) / 64);
    reset();
    ctx.ramp_frames = RATE / 200;
    a3_source *s = play(A3_HEAD_ALL, -2, 0, 0, FRAMES, 1);
    s->buffer = &click_buffer;
    s->reference_distance = 2.0f;
    for (int done = 0; done < RATE * 2; done += RATE / 100) {
        float angle = 2.0f * PI * (float)done / (float)(RATE * 2);
        s->position = a3_vec3_make(-2.0f * cosf(angle), 0.0f, -2.0f * sinf(angle));
        a3_mix_s16(&ctx, wav + done * 2, RATE / 100);
    }
    CHECK(write_wav(folder, "head_circle.wav", wav, 2, RATE, RATE * 2), "writes head_circle.wav");
}

int main(int argc, char **argv)
{
    test_formulas();
    test_radius();
    test_itd();
    test_itd_ramp();
    test_shadow();
    test_splitting();
    write_circle(argc > 1 ? argv[1] : ".");
    return finish("test_head");
}
