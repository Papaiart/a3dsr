/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for mixing on several threads: the blocks a call is cut into, what a voice's lane holds (its sound and its
 * send, exactly), and a busy scene (mono and stereo, head cues, walls, Doppler, a reverb, a voice limit, sources
 * restarting) giving the same bytes as a3_mix_float and a3_mix_s16 however the voices are shared out: one range, two
 * to eight ranges of any size (empty ones and ones past the end too) mixed in any order, without lanes on one
 * thread, and on real threads.
 *
 *   test_threads <output folder>
 */
#include "test_util.h"
#include "../examples/threads.h"

#define RATE 48000
#define COUNT 40
#define FRAMES 4000

static a3_context ctx;
static a3_source sources[COUNT];
static a3_voice voices[COUNT];
static float lanes[COUNT * A3_LANE_FLOATS];
static a3_worker workers[8];
static int16_t dc[1000], noise[3000], noise2[3000 * 2];
static a3_buffer dc_buffer = { dc, 1000, RATE, 1 }, noise_buffer = { noise, 3000, RATE, 1 };
static a3_buffer short_buffer = { noise, 700, RATE, 1 }, stereo_buffer = { noise2, 3000, 44100, 2 };
static float memory[40000];
static a3_reverb room;
static uint32_t seed = 7;

static uint32_t next_random(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

static void test_blocks(void)
{
    a3_init(&ctx, RATE, sources, voices, 0);
    static float out[1000 * 2];
    a3_mix_float(&ctx, out, 100);
    a3_mix_begin(&ctx, 600);
    int sizes[5], count = 0;
    while (count < 5 && (sizes[count] = a3_block_begin(&ctx)) > 0) {
        a3_block_end_float(&ctx, out);
        count++;
    }
    CHECK(count == 3 && sizes[0] == 156 && sizes[1] == 256 && sizes[2] == 188,
          "600 frames from frame 100 are blocks of 156, 256 and 188 (%d blocks: %d %d %d)", count, sizes[0], sizes[1],
          sizes[2]);
    CHECK(a3_block_begin(&ctx) == 0 && ctx.frame == 700, "then none, at frame 700 (%u)", (unsigned)ctx.frame);
    a3_mix_begin(&ctx, 0);
    CHECK(a3_block_begin(&ctx) == 0, "a call of 0 frames has no block");
}

static a3_source *place(int i, const a3_buffer *buffer, float gain)
{
    a3_source *s = &sources[i];
    a3_source_init(s);
    s->buffer = buffer;
    s->position = a3_vec3_make(1, 0, 0);
    s->distance_model = A3_DISTANCE_NONE;
    s->gain = gain;
    s->looping = 1;
    s->play_count = 1;
    return s;
}

static void test_lanes(void)
{
    /* the DC (0.25) at 0.5 mixed straight into the block, at 0.25 into its lane, which holds exactly its sound */
    a3_init(&ctx, RATE, sources, voices, 2);
    ctx.lanes = lanes;
    place(0, &dc_buffer, 0.5f);
    place(1, &dc_buffer, 0.25f);
    static float out[4 * 2];
    a3_mix_begin(&ctx, 4);
    CHECK(a3_block_begin(&ctx) == 4, "one block of 4");
    a3_block_mix(&ctx, &workers[1], 1, 1);
    a3_block_mix(&ctx, &workers[0], 0, 1);
    const float *lane = lanes + A3_LANE_FLOATS;
    CHECK(lane[0] == 0.0f && lane[1] == 0.25f * 0.25f && lane[7] == 0.25f * 0.25f && voices[1].lane == 1 &&
              voices[0].lane == 0,
          "the second voice's lane holds its sound (%g %g), the first has none", lane[0], lane[1]);
    CHECK(ctx.mix[1] == 0.25f * 0.5f && ctx.mix[0] == 0.0f, "the first voice is in the block (%g)", ctx.mix[1]);
    a3_block_end_float(&ctx, out);
    CHECK(out[1] == 0.25f * 0.5f + 0.25f * 0.25f && out[7] == out[1] && voices[1].lane == 0,
          "the end adds the lane (%g) and empties it", out[1]);

    /* a sending voice's lane holds its send too: dry 0.25 times 0.25 * 0.4 */
    a3_init(&ctx, RATE, sources, voices, 2);
    ctx.lanes = lanes;
    CHECK(a3_reverb_init(&room, RATE, 1.0f, memory, 40000), "a reverb");
    ctx.reverb = &room;
    place(0, &dc_buffer, 0.5f);
    place(1, &dc_buffer, 0.25f)->reverb_send = 0.4f;
    a3_mix_begin(&ctx, 4);
    a3_block_begin(&ctx);
    a3_block_mix(&ctx, &workers[0], 0, 1);
    a3_block_mix(&ctx, &workers[1], 1, 1);
    float sent = 0.25f * (0.25f * 0.4f);
    CHECK(voices[1].lane == 3 && lane[A3_BLOCK_FRAMES * 2] == sent && lane[A3_BLOCK_FRAMES * 2 + 3] == sent,
          "the lane's send (%g, expected %g)", lane[A3_BLOCK_FRAMES * 2], sent);
    a3_block_end_float(&ctx, out);
    ctx.reverb = NULL;
}

/* The busy scene, changed at fixed frames. */
static void change(int c)
{
    if (c == 0) {
        a3_init(&ctx, RATE, sources, voices, COUNT);
        a3_reverb_init(&room, RATE, 1.0f, memory, 40000);
        ctx.reverb = &room;
        ctx.max_voices = 24;
    }
    for (int i = 0; i < COUNT; i++) {
        a3_source *s = &sources[i];
        if (c == 0 || (i + c) % 5 == 0) {
            a3_source_init(s);
            s->buffer = i % 7 == 3 ? &stereo_buffer : i % 4 == 2 ? &short_buffer : &noise_buffer;
            s->looping = (uint8_t)(i % 4 != 2);
            s->head_cues = (uint8_t)(i % 3 == 1 ? A3_HEAD_ALL : 0);
            s->reverb_send = i % 6 == 0 ? 0.5f : 0.0f;
            s->gain = 0.15f + 0.02f * (float)(i % 9);
            s->play_count = (uint32_t)(c + 1);
        }
        float angle = 0.37f * (float)i + 0.9f * (float)c;
        s->position = a3_vec3_make(4.0f * cosf(angle), 0.5f, (1.0f + (float)((i + c) % 6)) * sinf(angle));
        s->velocity = a3_vec3_make(i % 5 == 0 ? 20.0f * sinf(angle) : 0.0f, 0, 0);
        s->occlusion = i % 8 == 5 ? 0.25f * (float)(c % 5) : 0.0f;
        s->pitch = i % 10 == 9 ? 1.5f : 1.0f;
        if (c == 3 && i % 11 == 0) s->play_count = 0;
    }
}

typedef struct {
    int ranges, reverse, threads, s16;
    const int *first, *count;
} sharing;

static const sharing *job_sharing;

static void block_job(void *arg, int worker)
{
    (void)arg;
    a3_block_mix(&ctx, &workers[worker], job_sharing->first[worker], job_sharing->count[worker]);
}

/* Renders the scene into out (float) or out16 (s16), in calls of the given sizes, each call mixed as `how` says
   (NULL: a3_mix_float / a3_mix_s16). */
static void render(float *out, int16_t *out16, const sharing *how, int use_lanes)
{
    static const int changes[6] = { 0, 700, 1500, 2300, 3100, 1 << 30 };
    static const int pieces[5] = { 333, 1, 256, 97, 640 };
    static pool threads;
    if (how && how->threads) {
        job_sharing = how;
        pool_start(&threads, how->ranges, block_job, NULL);
    }
    int done = 0, piece = 0;
    for (int c = 0; c < 5; c++) {
        change(c);
        if (c == 0) ctx.lanes = use_lanes ? lanes : NULL;
        while (done < changes[c + 1] && done < FRAMES) {
            int n = pieces[piece++ % 5], end = changes[c + 1] < FRAMES ? changes[c + 1] : FRAMES;
            if (n > end - done) n = end - done;
            if (!how) {
                if (out16)
                    a3_mix_s16(&ctx, out16 + done * 2, n);
                else
                    a3_mix_float(&ctx, out + done * 2, n);
            } else {
                a3_mix_begin(&ctx, n);
                while (a3_block_begin(&ctx) > 0) {
                    if (how->threads) {
                        pool_run(&threads);
                    } else {
                        for (int r = 0; r < how->ranges; r++) {
                            int w = how->reverse ? how->ranges - 1 - r : r;
                            a3_block_mix(&ctx, &workers[w], how->first[w], how->count[w]);
                        }
                    }
                    if (out16)
                        a3_block_end_s16(&ctx, out16 + done * 2);
                    else
                        a3_block_end_float(&ctx, out + done * 2);
                }
            }
            done += n;
        }
    }
    if (how && how->threads) pool_stop(&threads);
}

static void test_scene(void)
{
    static float one[FRAMES * 2], shared[FRAMES * 2];
    static int16_t one16[FRAMES * 2], shared16[FRAMES * 2];
    render(one, NULL, NULL, 0);
    render(NULL, one16, NULL, 0);
    int virtuals = 0, playing = 0;
    for (int i = 0; i < COUNT; i++) {
        virtuals += a3_voice_state(&ctx, i) == A3_VOICE_VIRTUAL;
        playing += a3_voice_state(&ctx, i) == A3_VOICE_PLAYING;
    }
    CHECK(virtuals > 0 && playing > 0, "the scene ends with voices playing (%d) and virtual (%d)", playing, virtuals);

    static const int all_first[1] = { 0 }, all_count[1] = { COUNT };
    sharing whole = { 1, 0, 0, 0, all_first, all_count };
    render(shared, NULL, &whole, 1);
    CHECK(memcmp(one, shared, sizeof one) == 0, "one range of every voice: the same bytes as a3_mix_float");

    static const int first2[2] = { 0, 20 }, count2[2] = { 20, 20 };
    static const int first3[3] = { 0, 1, 39 }, count3[3] = { 1, 38, 100 };
    static const int first5[5] = { 0, 9, 9, 17, 30 }, count5[5] = { 9, 0, 8, 13, 10 };
    static const int first8[8] = { 0, 5, 10, 15, 20, 25, 30, 35 }, count8[8] = { 5, 5, 5, 5, 5, 5, 5, 5 };
    const sharing shares[8] = {
        { 2, 0, 0, 0, first2, count2 }, { 2, 1, 0, 0, first2, count2 }, { 3, 1, 0, 0, first3, count3 },
        { 5, 1, 0, 0, first5, count5 }, { 8, 1, 0, 0, first8, count8 }, { 8, 0, 0, 0, first8, count8 },
        { 3, 0, 0, 0, first3, count3 }, { 5, 0, 0, 0, first5, count5 }
    };
    for (int k = 0; k < 8; k++) {
        render(shared, NULL, &shares[k], 1);
        CHECK(memcmp(one, shared, sizeof one) == 0, "%d ranges%s: the same bytes as a3_mix_float", shares[k].ranges,
              shares[k].reverse ? ", mixed last first" : "");
    }
    render(NULL, shared16, &shares[4], 1);
    CHECK(memcmp(one16, shared16, sizeof one16) == 0, "8 ranges, 16-bit: the same bytes as a3_mix_s16");
    render(shared, NULL, &shares[7], 0);
    int differ = -1;
    for (int i = 0; i < FRAMES * 2 && differ < 0; i++)
        if (one[i] != shared[i]) differ = i;
    CHECK(differ < 0, "5 ranges in order without lanes, on one thread: the same bytes (sample %d: %g, %g)", differ,
          differ >= 0 ? one[differ] : 0.0f, differ >= 0 ? shared[differ] : 0.0f);

    for (int k = 0; k < 3; k++) {
        sharing threaded = shares[k == 0 ? 0 : k == 1 ? 3 : 4];
        threaded.threads = 1;
        render(shared, NULL, &threaded, 1);
        CHECK(memcmp(one, shared, sizeof one) == 0, "%d real threads: the same bytes as a3_mix_float",
              threaded.ranges);
    }
    sharing threaded16 = shares[4];
    threaded16.threads = 1;
    render(NULL, shared16, &threaded16, 1);
    CHECK(memcmp(one16, shared16, sizeof one16) == 0, "8 real threads, 16-bit: the same bytes as a3_mix_s16");
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    for (int i = 0; i < 1000; i++) dc[i] = 8192;
    for (int i = 0; i < 3000; i++) {
        noise[i] = (int16_t)((int)(next_random() % 16001) - 8000);
        noise2[i * 2] = noise[i];
        noise2[i * 2 + 1] = (int16_t)((int)(next_random() % 16001) - 8000);
    }
    test_blocks();
    test_lanes();
    test_scene();
    return finish("test_threads");
}
