/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for the mixer: one source's samples through distance and panning into float and 16-bit output, sums of
 * sources, rounding and clipping, the master gain, looping, the end of a sound, stopping and starting again,
 * the gain ramp, and the same bytes however the mixing is split into calls.
 *
 *   test_mix <output folder>
 *
 * The expected samples are worked out by hand from the rules in a3dsr.h; the output folder receives a source
 * circling the listener (mix_circle.wav) for listening.
 */
#include "test_util.h"

#define RATE 48000
#define SOURCES 4
#define MAX_FRAMES 4096

static a3_context ctx;
static a3_source sources[SOURCES];
static a3_voice voices[SOURCES];
static int16_t out16[MAX_FRAMES * 2];
static float outf[MAX_FRAMES * 2];

/* constant buffers */
static int16_t samples_a[MAX_FRAMES], samples_b[MAX_FRAMES];
static a3_buffer buffer_a = { samples_a, MAX_FRAMES, RATE, 1 }, buffer_b = { samples_b, MAX_FRAMES, RATE, 1 };

static void fill(int16_t *samples, int16_t value)
{
    for (int i = 0; i < MAX_FRAMES; i++) samples[i] = value;
}

/* a fresh context with every source stopped, at the inverse default; ramp off unless a test turns it on */
static void reset(void)
{
    for (int i = 0; i < SOURCES; i++) a3_source_init(&sources[i]);
    a3_init(&ctx, RATE, sources, voices, SOURCES);
    ctx.ramp_frames = 0;
}

/* source i playing buffer at (x, y, z) with no distance fading */
static a3_source *play(int i, const a3_buffer *buffer, float x, float y, float z)
{
    a3_source *s = &sources[i];
    s->buffer = buffer;
    s->position = a3_vec3_make(x, y, z);
    s->distance_model = A3_DISTANCE_NONE;
    s->play_count++;
    return s;
}

static void expect_frame(int frame, int left, int right, int line)
{
    check(out16[frame * 2] == left && out16[frame * 2 + 1] == right, __FILE__, line,
          "frame %d: (%d, %d), expected (%d, %d)", frame, out16[frame * 2], out16[frame * 2 + 1], left, right);
}
#define EXPECT_FRAME(frame, l, r) expect_frame(frame, l, r, __LINE__)

/* every frame of the last a3_mix_s16 call of `frames` frames is (left, right) */
static void expect_all(int frames, int left, int right, int line)
{
    for (int f = 0; f < frames; f++)
        if (out16[f * 2] != left || out16[f * 2 + 1] != right) {
            expect_frame(f, left, right, line);
            return;
        }
    check(1, __FILE__, line, "");
}
#define EXPECT_ALL(frames, l, r) expect_all(frames, l, r, __LINE__)

static void test_levels(void)
{
    /* Ahead, no fading: 16384 / 32768 = 0.5 times sqrt(1/2) on both sides = 0.35355339,
       * 32768 = 11585.24 -> 11585. */
    reset();
    fill(samples_a, 16384);
    play(0, &buffer_a, 0, 0, -3);
    a3_mix_float(&ctx, outf, 4);
    CHECK(close_to(outf[0], 0.35355339f, 1e-7f) && outf[0] == outf[1] && outf[6] == outf[0],
          "ahead, float: (%.8f, %.8f)", outf[0], outf[1]);
    reset();
    play(0, &buffer_a, 0, 0, -3);
    a3_mix_s16(&ctx, out16, 300); /* past one block of 256 */
    EXPECT_ALL(300, 11585, 11585);

    /* All right at distance 2, inverse with ref 1: gain 0.5, so 0.5 * 0.5 = 0.25 on the right = 8192, 0 left. */
    reset();
    a3_source *s = play(0, &buffer_a, 2, 0, 0);
    s->distance_model = A3_DISTANCE_INVERSE;
    a3_mix_float(&ctx, outf, 2);
    CHECK(outf[0] == 0.0f && outf[1] == 0.25f, "right at 2, float: (%.8f, %.8f)", outf[0], outf[1]);
    reset();
    s = play(0, &buffer_a, 2, 0, 0);
    s->distance_model = A3_DISTANCE_INVERSE;
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_ALL(2, 0, 8192);

    /* Ahead at distance 4, inverse: 0.5 * 0.25 * sqrt(1/2) * 32768 = 2896.31 -> 2896. */
    reset();
    s = play(0, &buffer_a, 0, 0, -4);
    s->distance_model = A3_DISTANCE_INVERSE;
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_ALL(2, 2896, 2896);

    /* The listener moved and turned: looking down +X from (5, 0, 0), right is +Z; a source at (5, 0, 3) is all
       right at distance 3, inverse: 16384 / 3 = 5461.33 -> 5461. */
    reset();
    ctx.listener.position = a3_vec3_make(5, 0, 0);
    ctx.listener.forward = a3_vec3_make(1, 0, 0);
    s = play(0, &buffer_a, 5, 0, 3);
    s->distance_model = A3_DISTANCE_INVERSE;
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_ALL(2, 0, 5461);

    /* The source's gain and the listener's: 1000 * 0.5 * 0.5 = 250, all left. */
    reset();
    fill(samples_a, 1000);
    s = play(0, &buffer_a, -1, 0, 0);
    s->gain = 0.5f;
    ctx.listener.gain = 0.5f;
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_ALL(2, 250, 0);
}

static void test_sums_and_limits(void)
{
    /* One source all left, one all right: they land on their own sides. */
    reset();
    fill(samples_a, 8000);
    fill(samples_b, -4000);
    play(0, &buffer_a, -1, 0, 0);
    play(1, &buffer_b, 1, 0, 0);
    a3_mix_s16(&ctx, out16, 3);
    EXPECT_ALL(3, 8000, -4000);

    /* Two on the right add up: 8000 - 4000 = 4000. */
    reset();
    play(0, &buffer_a, 1, 0, 0);
    play(1, &buffer_b, 1, 0, 0);
    a3_mix_s16(&ctx, out16, 3);
    EXPECT_ALL(3, 0, 4000);

    /* 30000 + 30000 clips at 32767 in 16 bits; the float output keeps 60000 / 32768 = 1.8310547. */
    reset();
    fill(samples_a, 30000);
    fill(samples_b, -30000);
    play(0, &buffer_a, 1, 0, 0);
    play(1, &buffer_a, 1, 0, 0);
    play(2, &buffer_b, -1, 0, 0);
    play(3, &buffer_b, -1, 0, 0);
    a3_mix_s16(&ctx, out16, 3);
    EXPECT_ALL(3, -32768, 32767);
    reset();
    play(0, &buffer_a, 1, 0, 0);
    play(1, &buffer_a, 1, 0, 0);
    a3_mix_float(&ctx, outf, 1);
    CHECK(outf[1] == 1.8310547f, "the float output is not clipped: %.8f", outf[1]);

    /* Rounding to the nearest, halves up: 1 * 0.5 = 0.5 -> 1; -1 * 0.5 = -0.5 -> 0; 3 * 0.5 = 1.5 -> 2;
       -3 * 0.5 = -1.5 -> -1. */
    reset();
    fill(samples_a, 1);
    fill(samples_b, -1);
    play(0, &buffer_a, 1, 0, 0)->gain = 0.5f;
    play(1, &buffer_b, -1, 0, 0)->gain = 0.5f;
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 0, 1);
    reset();
    fill(samples_a, 3);
    fill(samples_b, -3);
    play(0, &buffer_a, 1, 0, 0)->gain = 0.5f;
    play(1, &buffer_b, -1, 0, 0)->gain = 0.5f;
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, -1, 2);

    /* Gain 1 brings every 16-bit sample back exactly, the extremes too. */
    reset();
    static int16_t ramp[MAX_FRAMES];
    for (int i = 0; i < MAX_FRAMES; i++) ramp[i] = (int16_t)(i * 16 - 32768);
    ramp[MAX_FRAMES - 1] = 32767;
    a3_buffer ramp_buffer = { ramp, MAX_FRAMES, RATE, 1 };
    play(0, &ramp_buffer, 1, 0, 0);
    a3_mix_s16(&ctx, out16, MAX_FRAMES);
    int exact = 1;
    for (int i = 0; i < MAX_FRAMES; i++) exact &= out16[i * 2 + 1] == ramp[i] && out16[i * 2] == 0;
    CHECK(exact, "every sample comes back at gain 1");
}

static void test_playback(void)
{
    static int16_t three[3] = { 1000, 2000, 3000 };
    a3_buffer short_buffer = { three, 3, RATE, 1 };

    /* Looping: 1000, 2000, 3000, 1000, ... and never finished. */
    reset();
    a3_source *s = play(0, &short_buffer, 1, 0, 0);
    s->looping = 1;
    a3_mix_s16(&ctx, out16, 7);
    for (int f = 0; f < 7; f++) EXPECT_FRAME(f, 0, three[f % 3]);
    a3_mix_s16(&ctx, out16, 2); /* it carries on where it was */
    EXPECT_FRAME(0, 0, 2000);
    EXPECT_FRAME(1, 0, 3000);
    CHECK(!a3_voice_finished(&ctx, 0), "a looping source does not finish");

    /* Not looping: the three samples, then silence, and finished. */
    reset();
    s = play(0, &short_buffer, 1, 0, 0);
    a3_mix_s16(&ctx, out16, 2);
    CHECK(!a3_voice_finished(&ctx, 0), "not finished after 2 of 3 frames");
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 0, 3000);
    CHECK(a3_voice_finished(&ctx, 0), "finished right after its last frame");
    a3_mix_s16(&ctx, out16, 4);
    EXPECT_ALL(4, 0, 0);

    /* Started again by adding one to play_count: from the first frame. */
    s->play_count++;
    CHECK(!a3_voice_finished(&ctx, 0), "not finished once started again");
    a3_mix_s16(&ctx, out16, 5);
    EXPECT_FRAME(0, 0, 1000);
    EXPECT_FRAME(2, 0, 3000);
    EXPECT_FRAME(3, 0, 0);

    /* Stopped in the middle (play_count 0): silent. Playing again, even with the same count as before, starts
       from the first frame. */
    reset();
    s = play(0, &short_buffer, 1, 0, 0);
    s->looping = 1;
    a3_mix_s16(&ctx, out16, 2);
    uint32_t count = s->play_count;
    s->play_count = 0;
    a3_mix_s16(&ctx, out16, 3);
    EXPECT_ALL(3, 0, 0);
    s->play_count = count;
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 0, 1000);

    /* Restarted while playing: from the first frame. */
    a3_mix_s16(&ctx, out16, 1);
    s->play_count++;
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 0, 1000);

    /* No buffer, or an empty one: silent. */
    reset();
    play(0, NULL, 1, 0, 0);
    a3_buffer empty = { three, 0, RATE, 1 };
    play(1, &empty, 1, 0, 0);
    a3_mix_s16(&ctx, out16, 4);
    EXPECT_ALL(4, 0, 0);
    CHECK(!a3_voice_finished(&ctx, 0) && !a3_voice_finished(&ctx, 1), "silent sources are not finished");
}

static void test_ramp(void)
{
    /* Ramp of 4 frames. A sound that starts, starts at its gain: 16384 at once, no fade in. */
    reset();
    ctx.ramp_frames = 4;
    fill(samples_a, 16384);
    a3_source *s = play(0, &buffer_a, 1, 0, 0);
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_ALL(2, 0, 16384);

    /* Gain 1 -> 0: the frames after the change are at 3/4, 2/4, 1/4, 0 of the way: 12288, 8192, 4096, 0. */
    s->gain = 0.0f;
    a3_mix_s16(&ctx, out16, 6);
    EXPECT_FRAME(0, 0, 12288);
    EXPECT_FRAME(1, 0, 8192);
    EXPECT_FRAME(2, 0, 4096);
    EXPECT_FRAME(3, 0, 0);
    EXPECT_FRAME(5, 0, 0);

    /* Interrupted: back to 1, then to 0 for two frames (12288, 8192: at 0.5), then 1 again: a new ramp from 0.5
       to 1, so 0.625, 0.75, 0.875, 1 = 10240, 12288, 14336, 16384. */
    s->gain = 1.0f;
    a3_mix_s16(&ctx, out16, 8);
    EXPECT_FRAME(4, 0, 16384);
    s->gain = 0.0f;
    a3_mix_s16(&ctx, out16, 2);
    EXPECT_FRAME(0, 0, 12288);
    EXPECT_FRAME(1, 0, 8192);
    s->gain = 1.0f;
    a3_mix_s16(&ctx, out16, 5);
    EXPECT_FRAME(0, 0, 10240);
    EXPECT_FRAME(1, 0, 12288);
    EXPECT_FRAME(2, 0, 14336);
    EXPECT_FRAME(3, 0, 16384);
    EXPECT_FRAME(4, 0, 16384);

    /* A move from all right to all left ramps each side: right 1 -> 0, left 0 -> 1. */
    s->position = a3_vec3_make(-1, 0, 0);
    a3_mix_s16(&ctx, out16, 4);
    EXPECT_FRAME(0, 4096, 12288);
    EXPECT_FRAME(1, 8192, 8192);
    EXPECT_FRAME(3, 16384, 0);

    /* The same gain again (nothing moved): no new ramp. Restarting jumps to the gain at once. */
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 16384, 0);
    s->position = a3_vec3_make(1, 0, 0);
    s->play_count++;
    a3_mix_s16(&ctx, out16, 1);
    EXPECT_FRAME(0, 0, 16384);

    /* A ramp longer than a call carries on into the next one: 8 frames from 1 to 0, 3 frames then 5. */
    ctx.ramp_frames = 8;
    s->gain = 0.0f;
    a3_mix_s16(&ctx, out16, 3);
    EXPECT_FRAME(0, 0, 14336); /* 7/8 */
    EXPECT_FRAME(2, 0, 10240); /* 5/8 */
    a3_mix_s16(&ctx, out16, 5);
    EXPECT_FRAME(0, 0, 8192);  /* 4/8 */
    EXPECT_FRAME(4, 0, 0);     /* 8/8 */
}

/* A source that moves every `step` frames, mixed in calls of the sizes in `sizes` (repeated) between moves.
   Writes `frames` frames of float output into dst. */
static void render_moving(float *dst, int frames, int step, const int *sizes, int size_count)
{
    static int16_t noise[1000];
    uint32_t seed = 12345;
    for (int i = 0; i < 1000; i++) {
        seed = seed * 1664525u + 1013904223u;
        noise[i] = (int16_t)(seed >> 16);
    }
    static a3_buffer noise_buffer = { noise, 1000, RATE, 1 };
    reset();
    ctx.ramp_frames = 240;
    a3_source *s = &sources[0];
    s->buffer = &noise_buffer;
    s->looping = 1;
    s->play_count = 1;
    int done = 0, next_size = 0;
    while (done < frames) {
        float t = (float)done / (float)frames;
        s->position = a3_vec3_make(-10.0f + 20.0f * t, 0.0f, -2.0f);
        int segment_end = done + step < frames ? done + step : frames;
        while (done < segment_end) {
            int n = sizes[next_size++ % size_count];
            if (n > segment_end - done) n = segment_end - done;
            a3_mix_float(&ctx, dst + done * 2, n);
            done += n;
        }
    }
}

static void test_splitting(void)
{
    /* Moving every 500 frames, with ramps of 240 frames running across the calls: one call per move, or calls
       of odd sizes, give the same bytes. */
    static float whole[3000 * 2], pieces[3000 * 2];
    static const int one[1] = { 100000 };
    static const int odd[6] = { 1, 7, 13, 256, 300, 3 };
    render_moving(whole, 3000, 500, one, 1);
    render_moving(pieces, 3000, 500, odd, 6);
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "the same bytes however the calls are split");
    float peak = 0.0f;
    for (int i = 0; i < 3000 * 2; i++) peak = fabsf(whole[i]) > peak ? fabsf(whole[i]) : peak;
    CHECK(peak > 0.05f, "the moving source is heard: peak %.4f", peak);
}

/* Two seconds of a tone circling the listener at 3 m, once round, for listening (left, ahead, right, behind). */
static void write_circle(const char *folder)
{
    static int16_t tone[RATE / 100]; /* 100 Hz: whole periods loop without a click */
    for (int i = 0; i < RATE / 100; i++) {
        float phase = (float)i / (float)(RATE / 100);
        tone[i] = (int16_t)(8000.0f * (2.0f * phase - 1.0f)); /* a sawtooth, easy to place */
    }
    static a3_buffer tone_buffer = { tone, RATE / 100, RATE, 1 };
    static int16_t wav[RATE * 2 * 2];
    reset();
    ctx.ramp_frames = RATE / 200;
    a3_source *s = &sources[0];
    s->buffer = &tone_buffer;
    s->looping = 1;
    s->play_count = 1;
    double left_energy = 0, right_energy = 0;
    for (int done = 0; done < RATE * 2; done += RATE / 100) {
        float angle = 6.2831853f * (float)done / (float)(RATE * 2);
        s->position = a3_vec3_make(-3.0f * cosf(angle), 0.0f, -3.0f * sinf(angle)); /* starts on the left */
        a3_mix_s16(&ctx, wav + done * 2, RATE / 100);
        if (done < RATE / 4) /* the first eighth of the circle: left of the listener */
            for (int i = 0; i < RATE / 100; i++) {
                left_energy += (double)wav[(done + i) * 2] * wav[(done + i) * 2];
                right_energy += (double)wav[(done + i) * 2 + 1] * wav[(done + i) * 2 + 1];
            }
    }
    CHECK(left_energy > 4.0 * right_energy, "the circle starts on the left: %.3g vs %.3g", left_energy, right_energy);
    CHECK(write_wav(folder, "mix_circle.wav", wav, 2, RATE, RATE * 2), "writes mix_circle.wav");
}

int main(int argc, char **argv)
{
    test_levels();
    test_sums_and_limits();
    test_playback();
    test_ramp();
    test_splitting();
    write_circle(argc > 1 ? argv[1] : ".");
    return finish("test_mix");
}
