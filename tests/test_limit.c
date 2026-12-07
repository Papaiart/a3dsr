/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for the voice limit: which voices it chooses (by gain, by priority, the reverb send, ties to the lower index,
 * silent voices taking no place), the heap against a brute-force choice, the fades out and in frame by frame, a
 * fade turned back half way, a new sound starting at full gain, a virtual voice coming back where it would be (at
 * any speed, with a changing step, looping, a one-shot with head cues ending when it would), a finished sound's
 * place taken at the next block, switching the limit off, and the same bytes however the calls are split.
 *
 *   test_limit <output folder>
 *
 * Every source is put at (1, 0, 0) without a distance model, so the right ear gets its gain exactly and the left
 * nothing. A DC buffer of 8192 (0.25) makes the 16-bit output 8192 times the sum of the gains heard; a ramp buffer
 * (100 n) tells where a voice plays. The output folder receives twelve sources around the listener, four heard at
 * a time (limit.wav).
 */
#include "test_util.h"

#define RATE 48000
#define COUNT 64
#define RAMP_FRAMES 320 /* 100 * 319 = 31900 still fits in 16 bits */

static a3_context ctx, other;
static a3_source sources[COUNT], other_sources[COUNT];
static a3_voice voices[COUNT], other_voices[COUNT];
static int16_t dc[4096], ramp[RAMP_FRAMES], noise[2000];
static a3_buffer dc_buffer = { dc, 4096, RATE, 1 }, short_buffer = { dc, 100, RATE, 1 };
static a3_buffer tiny_buffer = { dc, 50, RATE, 1 };
static a3_buffer ramp_buffer = { ramp, RAMP_FRAMES, RATE, 1 }, noise_buffer = { noise, 2000, RATE, 1 };
static int16_t out16[8192 * 2];
static float outf[8192 * 2];
static uint32_t seed = 1;

static uint32_t next_random(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

static void reset_context(a3_context *c, a3_source *s, a3_voice *v, int count, uint32_t ramp_frames, int limit)
{
    for (int i = 0; i < COUNT; i++) a3_source_init(&s[i]);
    a3_init(c, RATE, s, v, count);
    c->ramp_frames = ramp_frames;
    c->max_voices = limit;
}

static void reset(int count, uint32_t ramp_frames, int limit)
{
    reset_context(&ctx, sources, voices, count, ramp_frames, limit);
}

static a3_source *place(a3_source *s, const a3_buffer *buffer, float gain, int looping)
{
    s->buffer = buffer;
    s->position = a3_vec3_make(1, 0, 0);
    s->distance_model = A3_DISTANCE_NONE;
    s->gain = gain;
    s->looping = (uint8_t)looping;
    s->play_count++;
    return s;
}

static a3_source *start(int i, const a3_buffer *buffer, float gain, int looping)
{
    return place(&sources[i], buffer, gain, looping);
}

/* frames [first, first + n) of out16's right channel are expected[0..n) */
static void expect_right(int first, int n, const int *expected, const char *what, int line)
{
    for (int i = 0; i < n; i++) {
        int got = out16[(first + i) * 2 + 1];
        check(got == expected[i], __FILE__, line, "%s: frame %d is %d, expected %d", what, first + i, got,
              expected[i]);
    }
}

/* frames [first, first + n) of out16's right channel are all value, the left all 0 */
static void expect_flat(int first, int n, int value, const char *what, int line)
{
    int bad = -1;
    for (int i = first; i < first + n && bad < 0; i++)
        if (out16[i * 2 + 1] != value || out16[i * 2] != 0) bad = i;
    check(bad < 0, __FILE__, line, "%s: frames %d to %d are %d (frame %d is %d, %d)", what, first, first + n - 1,
          value, bad, bad >= 0 ? out16[bad * 2] : 0, bad >= 0 ? out16[bad * 2 + 1] : 0);
}

static void test_choice(void)
{
    /* by gain: 0.4 and 0.3 are heard, 0.1 and 0.2 are not; all start now, so none fades */
    reset(4, 0, 2);
    start(0, &dc_buffer, 0.1f, 1);
    start(1, &dc_buffer, 0.4f, 1);
    start(2, &dc_buffer, 0.3f, 1);
    start(3, &dc_buffer, 0.2f, 1);
    a3_mix_float(&ctx, outf, 10);
    float heard = 0.0f;
    heard += 0.25f * 0.4f;
    heard += 0.25f * 0.3f;
    int exact = 1;
    for (int i = 0; i < 10; i++) exact &= outf[i * 2 + 1] == heard && outf[i * 2] == 0.0f;
    CHECK(exact, "limit 2: exactly the sources at 0.4 and 0.3 are heard (frame 0: %.9g)", outf[1]);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_VIRTUAL && a3_voice_state(&ctx, 1) == A3_VOICE_PLAYING &&
              a3_voice_state(&ctx, 2) == A3_VOICE_PLAYING && a3_voice_state(&ctx, 3) == A3_VOICE_VIRTUAL,
          "limit 2: states virtual, playing, playing, virtual (%d %d %d %d)", a3_voice_state(&ctx, 0),
          a3_voice_state(&ctx, 1), a3_voice_state(&ctx, 2), a3_voice_state(&ctx, 3));
    CHECK(voices[0].importance == 0.1f && voices[1].importance == 0.4f, "the importance is the gain (%g, %g)",
          voices[0].importance, voices[1].importance);

    /* priority: 0.1 at priority 10 is worth 1 and beats 0.4 */
    reset(4, 0, 2);
    start(0, &dc_buffer, 0.1f, 1)->priority = 10.0f;
    start(1, &dc_buffer, 0.4f, 1);
    start(2, &dc_buffer, 0.3f, 1);
    start(3, &dc_buffer, 0.2f, 1);
    a3_mix_float(&ctx, outf, 1);
    CHECK(voices[0].importance == 0.1f * 10.0f, "priority 10 times gain 0.1 (%.9g)", voices[0].importance);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_PLAYING && a3_voice_state(&ctx, 1) == A3_VOICE_PLAYING &&
              a3_voice_state(&ctx, 2) == A3_VOICE_VIRTUAL,
          "priority 10: the quiet source is heard over the one at 0.3");

    /* a priority of 0, below 0 or NaN counts as 1 */
    reset(4, 0, 0);
    start(0, &dc_buffer, 0.5f, 1)->priority = 0.0f;
    start(1, &dc_buffer, 0.5f, 1)->priority = -3.0f;
    start(2, &dc_buffer, 0.5f, 1)->priority = NAN;
    start(3, &dc_buffer, 0.5f, 1)->priority = 0.5f;
    a3_mix_float(&ctx, outf, 1);
    CHECK(voices[0].importance == 0.5f && voices[1].importance == 0.5f && voices[2].importance == 0.5f &&
              voices[3].importance == 0.25f,
          "priorities 0, -3, NaN count as 1, 0.5 halves (%g %g %g %g)", voices[0].importance, voices[1].importance,
          voices[2].importance, voices[3].importance);

    /* ties: the lower index wins */
    for (int limit = 1; limit <= 3; limit++) {
        reset(4, 0, limit);
        for (int i = 0; i < 4; i++) start(i, &dc_buffer, 0.5f, 1);
        a3_mix_float(&ctx, outf, 1);
        int ok = 1;
        for (int i = 0; i < 4; i++) ok &= a3_voice_state(&ctx, i) == (i < limit ? A3_VOICE_PLAYING : A3_VOICE_VIRTUAL);
        CHECK(ok, "equal sources, limit %d: the first %d are heard", limit, limit);
    }

    /* a silent voice takes no place, even first and with a place free */
    reset(3, 0, 2);
    start(0, &dc_buffer, 0.0f, 1);
    start(1, &dc_buffer, 0.5f, 1);
    a3_mix_float(&ctx, outf, 1);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_VIRTUAL && a3_voice_state(&ctx, 1) == A3_VOICE_PLAYING &&
              a3_voice_state(&ctx, 2) == A3_VOICE_STOPPED,
          "gain 0 is virtual even with a place free, the source without a play count is stopped");

    /* the reverb send counts: occluded, the direct gain is 0.5, the send 0.8, worth more than 0.7 */
    static float memory[40000];
    static a3_reverb room;
    reset(2, 0, 1);
    CHECK(a3_reverb_init(&room, RATE, 1.0f, memory, 40000), "a reverb for the send");
    ctx.reverb = &room;
    a3_source *sending = start(0, &dc_buffer, 1.0f, 1);
    sending->occlusion = 1.0f;
    sending->reverb_send = 0.8f;
    start(1, &dc_buffer, 0.7f, 1);
    a3_mix_float(&ctx, outf, 1);
    CHECK(voices[0].importance == 0.8f && voices[1].importance == 0.7f, "the send is worth 0.8 (%.9g, %.9g)",
          voices[0].importance, voices[1].importance);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_PLAYING && a3_voice_state(&ctx, 1) == A3_VOICE_VIRTUAL,
          "the occluded source that sends to the reverb is heard");
    ctx.reverb = NULL;
    a3_mix_float(&ctx, outf, 1);
    CHECK(voices[0].importance == 0.5f, "without the reverb it is worth its occluded gain (%.9g)",
          voices[0].importance);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_VIRTUAL && a3_voice_state(&ctx, 1) == A3_VOICE_PLAYING,
          "and the choice follows at the next call");
}

/* Checks the states against the choice worked out by brute force: a voice is heard if it is audible and fewer than
   limit audible voices are worth more. */
static int brute_force_agrees(int count, int limit)
{
    for (int i = 0; i < count; i++) {
        int audible = sources[i].play_count != 0 && voices[i].importance > 0.0f, better = 0;
        for (int j = 0; j < count; j++) {
            if (!(sources[j].play_count != 0 && voices[j].importance > 0.0f)) continue;
            if (voices[j].importance > voices[i].importance || (voices[j].importance == voices[i].importance && j < i))
                better++;
        }
        int heard = audible && (limit == 0 || better < limit);
        int expected = sources[i].play_count == 0 ? A3_VOICE_STOPPED : heard ? A3_VOICE_PLAYING : A3_VOICE_VIRTUAL;
        if (a3_voice_state(&ctx, i) != expected) return 0;
    }
    return 1;
}

static void test_heap(void)
{
    static const float gains[6] = { 0.0f, 0.1f, 0.2f, 0.3f, 0.5f, 0.75f };
    int agreed = 0, rounds = 0, importance_ok = 1;
    for (int trial = 0; trial < 100; trial++) {
        int count = 1 + (int)(next_random() % 50), limit = 1 + (int)(next_random() % 50);
        reset(count, 0, limit);
        for (int round = 0; round < 4; round++) { /* no frames mixed: every voice is still where it starts */
            for (int i = 0; i < count; i++) {
                a3_source *s = &sources[i];
                if (round == 0 || next_random() % 3 == 0) {
                    if (s->play_count == 0 || next_random() % 4) place(s, &dc_buffer, 0.0f, 1);
                    s->gain = gains[next_random() % 6];
                    s->priority = next_random() % 4 ? 1.0f : 2.0f;
                    if (next_random() % 10 == 0) s->play_count = 0;
                }
            }
            if (round == 3) ctx.max_voices = limit = 1 + (int)(next_random() % 50);
            a3_mix_float(&ctx, outf, 0);
            for (int i = 0; i < count; i++)
                if (sources[i].play_count && voices[i].importance != sources[i].priority * sources[i].gain)
                    importance_ok = 0;
            agreed += brute_force_agrees(count, limit);
            rounds++;
        }
    }
    CHECK(importance_ok, "every importance is priority times gain");
    CHECK(agreed == rounds, "the heap chooses as brute force does: %d of %d rounds", agreed, rounds);

    /* no limit, and a limit above A3_MAX_VOICE_LIMIT: every voice plays, silent ones too */
    for (int pass = 0; pass < 2; pass++) {
        reset(5, 0, pass ? A3_MAX_VOICE_LIMIT + 1 : 0);
        for (int i = 0; i < 5; i++) start(i, &dc_buffer, i == 2 ? 0.0f : 0.5f, 1);
        a3_mix_float(&ctx, outf, 1);
        int ok = 1;
        for (int i = 0; i < 5; i++) ok &= a3_voice_state(&ctx, i) == A3_VOICE_PLAYING;
        CHECK(ok, "limit %d: every voice plays", ctx.max_voices);
    }
    reset(A3_MAX_VOICE_LIMIT > COUNT ? COUNT : A3_MAX_VOICE_LIMIT, 0, A3_MAX_VOICE_LIMIT);
    for (int i = 0; i < ctx.source_count; i++) start(i, &dc_buffer, 0.5f, 1);
    start(0, &dc_buffer, 0.0f, 1);
    a3_mix_float(&ctx, outf, 1);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_VIRTUAL && a3_voice_state(&ctx, 1) == A3_VOICE_PLAYING,
          "limit A3_MAX_VOICE_LIMIT is a limit: the silent voice is virtual");
}

static void test_fades(void)
{
    /* 1 heard, 0.5 virtual; then 0.5 becomes 2: 1 fades out over 4 frames while 2 fades in */
    reset(2, 4, 1);
    start(0, &dc_buffer, 1.0f, 1);
    start(1, &dc_buffer, 0.5f, 1);
    a3_mix_s16(&ctx, out16, 8);
    expect_flat(0, 8, 8192, "only the source at 1", __LINE__);
    sources[1].gain = 2.0f;
    a3_mix_s16(&ctx, out16, 2);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_FADING && a3_voice_state(&ctx, 1) == A3_VOICE_PLAYING,
          "half way: fading and playing (%d %d)", a3_voice_state(&ctx, 0), a3_voice_state(&ctx, 1));
    a3_mix_s16(&ctx, out16 + 4, 6);
    static const int crossing[8] = { 10240, 12288, 14336, 16384, 16384, 16384, 16384, 16384 };
    expect_right(0, 8, crossing, "1 fading to 0 while 2 fades in from 0", __LINE__);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_VIRTUAL, "once silent the faded voice is virtual (%d)",
          a3_voice_state(&ctx, 0));

    /* turned back half way, over 8 frames: after 4 frames 1 is at 0.5 and 2 at 1; then 2 becomes 0.25, so 1 comes
       back from 0.5 while 2 fades out from 1: 8192 (1.5 - k / 16) */
    reset(2, 8, 1);
    start(0, &dc_buffer, 1.0f, 1);
    start(1, &dc_buffer, 0.5f, 1);
    a3_mix_s16(&ctx, out16, 8);
    sources[1].gain = 2.0f;
    a3_mix_s16(&ctx, out16, 4);
    static const int half[4] = { 9216, 10240, 11264, 12288 }; /* 8192 (1 + k / 8) */
    expect_right(0, 4, half, "the first half of the crossing", __LINE__);
    sources[1].gain = 0.25f;
    a3_mix_s16(&ctx, out16, 10);
    static const int back[10] = { 11776, 11264, 10752, 10240, 9728, 9216, 8704, 8192, 8192, 8192 };
    expect_right(0, 10, back, "turned back: 1 from 0.5 up again, 2 from 1 down", __LINE__);
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_PLAYING && a3_voice_state(&ctx, 1) == A3_VOICE_VIRTUAL,
          "turned back: playing and virtual");

    /* a sound that starts now starts at full gain, even when it takes another's place */
    reset(2, 4, 1);
    start(0, &dc_buffer, 0.5f, 1);
    a3_mix_s16(&ctx, out16, 100);
    start(1, &dc_buffer, 1.0f, 1);
    a3_mix_s16(&ctx, out16, 6);
    static const int displaced[6] = { 11264, 10240, 9216, 8192, 8192, 8192 }; /* 8192 (1 + 0.5 (1 - k / 4)) */
    expect_right(0, 6, displaced, "a new sound at full gain while the one it displaces fades out", __LINE__);

    /* and into a free place, without disturbing the one playing */
    reset(2, 4, 2);
    start(0, &dc_buffer, 0.5f, 1);
    a3_mix_s16(&ctx, out16, 100);
    start(1, &dc_buffer, 1.0f, 1);
    a3_mix_s16(&ctx, out16, 3);
    expect_flat(0, 3, 12288, "a new sound in a free place at full gain", __LINE__);
}

static void test_resume(void)
{
    /* the ramp buffer at 0.5 is virtual while the DC at 1 plays; after 10 frames the DC stops, and the ramp comes in
       where it is, at frame 10: 50 n */
    for (int ramp_frames = 0; ramp_frames <= 4; ramp_frames += 4) {
        reset(2, (uint32_t)ramp_frames, 1);
        start(0, &ramp_buffer, 0.5f, 0);
        start(1, &dc_buffer, 1.0f, 1);
        a3_mix_s16(&ctx, out16, 10);
        CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_VIRTUAL && voices[0].position == (uint64_t)10 << 32,
              "ramp %d: the virtual voice is at frame 10", ramp_frames);
        sources[1].play_count = 0;
        a3_mix_s16(&ctx, out16, 6);
        if (ramp_frames == 0) {
            static const int resumed[6] = { 500, 550, 600, 650, 700, 750 };
            expect_right(0, 6, resumed, "back at frame 10 at once (ramp 0)", __LINE__);
        } else {
            static const int faded[6] = { 125, 275, 450, 650, 700, 750 }; /* 50 n k / 4 */
            expect_right(0, 6, faded, "back at frame 10, fading in over 4 frames", __LINE__);
        }
    }

    /* at pitch 2: 10 virtual frames are 20 buffer frames */
    reset(2, 0, 1);
    start(0, &ramp_buffer, 0.5f, 0)->pitch = 2.0f;
    start(1, &dc_buffer, 1.0f, 1);
    a3_mix_s16(&ctx, out16, 10);
    sources[1].play_count = 0;
    a3_mix_s16(&ctx, out16, 4);
    static const int doubled[4] = { 1000, 1100, 1200, 1300 };
    expect_right(0, 4, doubled, "at pitch 2: back at buffer frame 20, two at a time", __LINE__);

    /* virtual or heard, a voice goes the same way: the same buffer in two contexts, virtual in one (a louder source
       holds the only place) and heard in the other, through a step that ramps (pitch and Doppler) and holds, loops
       and blocks: looping, a one-shot, and a one-shot with head cues */
    static const char *const kinds[3] = { "looping", "one-shot", "one-shot with head cues" };
    for (int pass = 0; pass < 3; pass++) {
        reset_context(&ctx, sources, voices, 2, 64, 1);
        reset_context(&other, other_sources, other_voices, 2, 64, 0);
        a3_source *pair[2] = { place(&sources[0], &noise_buffer, 0.5f, !pass),
                               place(&other_sources[0], &noise_buffer, 0.5f, !pass) };
        place(&sources[1], &dc_buffer, 1.0f, 1);
        for (int k = 0; k < 2; k++) {
            pair[k]->pitch = 1.37f;
            if (pass == 2) pair[k]->head_cues = A3_HEAD_ALL;
        }
        static const int chunks[8] = { 300, 77, 256, 1000, 513, 900, 3, 700 };
        int same = 1, finished_together = 1, virtual_all_along = 1;
        for (int c = 0; c < 8; c++) {
            for (int k = 0; k < 2; k++) {
                pair[k]->pitch = 0.6f + 0.35f * (float)(c % 6);
                pair[k]->velocity = a3_vec3_make(-40.0f * (float)(c % 6), 0, 0);
            }
            a3_mix_float(&ctx, outf, chunks[c]);
            a3_mix_float(&other, outf, chunks[c]);
            same &= voices[0].position == other_voices[0].position && voices[0].ramp_done == other_voices[0].ramp_done &&
                    voices[0].tail == other_voices[0].tail && voices[0].step_target == other_voices[0].step_target;
            finished_together &= voices[0].finished == other_voices[0].finished;
            virtual_all_along &= a3_voice_state(&ctx, 0) == (voices[0].finished ? A3_VOICE_STOPPED : A3_VOICE_VIRTUAL);
        }
        CHECK(same, "%s: virtual, the voice is where it would be heard, its ramp and step too", kinds[pass]);
        CHECK(virtual_all_along, "%s: and it stayed virtual", kinds[pass]);
        CHECK(finished_together && (!pass || voices[0].finished), "%s: it ends when it would", kinds[pass]);
    }
}

/* How a voice comes in: the state it starts from. */
static void test_entering(void)
{
    /* chosen before it has played a frame: it starts at full gain, as any new sound */
    reset(2, 4, 1);
    start(0, &dc_buffer, 1.0f, 1);
    start(1, &dc_buffer, 0.5f, 1);
    a3_mix_s16(&ctx, out16, 0);
    sources[1].gain = 2.0f;
    a3_mix_s16(&ctx, out16, 4);
    expect_flat(0, 4, 16384, "a virtual sound that has not played yet comes in at full gain, the other goes", __LINE__);

    /* behind a wall (low-pass on): it comes back as if its filter had been running, so DC passes at once: 8192
       times the occlusion's 0.5 from the first frame */
    reset(2, 0, 1);
    start(0, &dc_buffer, 0.5f, 1)->occlusion = 1.0f;
    start(1, &dc_buffer, 1.0f, 1);
    a3_mix_s16(&ctx, out16, 10);
    sources[1].play_count = 0;
    a3_mix_s16(&ctx, out16, 4);
    expect_flat(0, 4, 2048, "the low-pass filter primed on coming back", __LINE__);

    /* with the head shadow: its filters start afresh, so the first frame is the shelf's step response,
       (b_one + alpha b_alpha) x with alpha 2 for the right ear facing the sound, not the steady DC */
    reset(2, 0, 1);
    start(0, &dc_buffer, 1.0f, 1)->head_cues = A3_HEAD_SHADOW;
    start(1, &dc_buffer, 0.5f, 1);
    a3_mix_s16(&ctx, out16, 300); /* playing: its filters settle on the DC */
    CHECK(a3_voice_state(&ctx, 0) == A3_VOICE_PLAYING, "the source with the head shadow is heard first");
    sources[0].gain = 0.25f; /* now the other is worth more and takes the place; at ramp 0 it is gone at once */
    sources[1].gain = 0.5f;
    a3_mix_s16(&ctx, out16, 10);
    sources[1].play_count = 0;
    a3_mix_s16(&ctx, out16, 2);
    float g = (float)RATE * ctx.listener.head_radius / ctx.speed_of_sound;
    float first = (1.0f / (1.0f + g) + 2.0f * (g / (1.0f + g))) * 0.25f * 0.25f * 0.70710678f;
    int expected = (int)floorf(first * 32768.0f + 0.5f);
    CHECK(abs(out16[1] - expected) <= 1, "the head shadow starts afresh: first frame %d, expected %d", out16[1],
          expected);

    /* in the middle of a step ramp: it carries on from the step it has reached. Virtual at frame 10, its pitch goes
       to 2 over 8 frames; 4 frames on (steps 1.125 to 1.5) it is at 15.25 when it comes in, and its step goes on
       from 1.5: 4 more frames (1.5625 to 1.75) take it to 21.875 */
    reset(2, 8, 1);
    start(0, &ramp_buffer, 0.5f, 0);
    start(1, &dc_buffer, 1.0f, 1);
    a3_mix_s16(&ctx, out16, 10);
    sources[0].pitch = 2.0f;
    a3_mix_s16(&ctx, out16, 4);
    CHECK(voices[0].position == (uint64_t)(15.25 * 4294967296.0), "virtual through the step ramp: at 15.25 (%.6f)",
          (double)voices[0].position / 4294967296.0);
    sources[1].play_count = 0;
    a3_mix_s16(&ctx, out16, 4);
    CHECK(voices[0].position == (uint64_t)(21.875 * 4294967296.0),
          "back in, the step ramp goes on from 1.5: at 21.875 (%.6f)", (double)voices[0].position / 4294967296.0);
}

static void test_blocks(void)
{
    /* the one-shot (100 frames) at 1 holds the place; the loop at 0.5 is virtual; a tiny one-shot (50 frames) at 0.1
       is virtual and ends. The place the one-shot leaves at frame 100 is taken at frame 256, fading in. */
    for (int split = 0; split < 3; split++) {
        reset(3, 4, 1);
        start(0, &short_buffer, 1.0f, 0);
        start(1, &dc_buffer, 0.5f, 1);
        start(2, &tiny_buffer, 0.1f, 0);
        if (split == 0) {
            a3_mix_s16(&ctx, out16, 300);
        } else if (split == 1) {
            a3_mix_s16(&ctx, out16, 60);
            CHECK(a3_voice_finished(&ctx, 2) && a3_voice_state(&ctx, 2) == A3_VOICE_STOPPED,
                  "the virtual one-shot has ended by frame 60 (%d)", a3_voice_state(&ctx, 2));
            a3_mix_s16(&ctx, out16 + 60 * 2, 70);
            a3_mix_s16(&ctx, out16 + 130 * 2, 170);
        } else {
            for (int done = 0; done < 300; done += 7) a3_mix_s16(&ctx, out16 + done * 2, done + 7 <= 300 ? 7 : 300 - done);
        }
        expect_flat(0, 100, 8192, "the one-shot", __LINE__);
        expect_flat(100, 156, 0, "its place empty until the next block", __LINE__);
        static const int taken[4] = { 1024, 2048, 3072, 4096 };
        expect_right(256, 4, taken, "taken at frame 256 by the loop, fading in", __LINE__);
        expect_flat(260, 40, 4096, "the loop", __LINE__);
    }
    CHECK(ctx.frame == 300, "the context counts the frames it mixed (%u)", (unsigned)ctx.frame);

    /* switching the limit off brings the virtual voice in at the next call */
    reset(2, 4, 1);
    start(0, &dc_buffer, 1.0f, 1);
    start(1, &dc_buffer, 0.5f, 1);
    a3_mix_s16(&ctx, out16, 10);
    ctx.max_voices = 0;
    a3_mix_s16(&ctx, out16, 5);
    static const int unlimited[5] = { 9216, 10240, 11264, 12288, 12288 };
    expect_right(0, 5, unlimited, "no limit: the virtual voice fades in", __LINE__);
    ctx.max_voices = 1;
    a3_mix_s16(&ctx, out16, 5);
    static const int limited[5] = { 11264, 10240, 9216, 8192, 8192 };
    expect_right(0, 5, limited, "limit 1 again: it fades out", __LINE__);
    ctx.max_voices = 2;
    a3_mix_s16(&ctx, out16, 5);
    expect_right(0, 5, unlimited, "limit 2: it fades in", __LINE__);
}

/* Plays a busy scene, changing it at fixed frames and mixing between them in pieces of the given sizes. */
static void render_scene(float *out, int frames, const int *pieces, int piece_count)
{
    static float memory[40000];
    static a3_reverb room;
    static const int changes[6] = { 0, 500, 1100, 1700, 2600, 1 << 30 };
    reset(10, 64, 3);
    a3_reverb_init(&room, RATE, 1.0f, memory, 40000);
    ctx.reverb = &room;
    int done = 0, piece = 0;
    for (int c = 0; c < 5; c++) {
        for (int i = 0; i < 10; i++) {
            a3_source *s = &sources[i];
            if (c == 0 || (i + c) % 4 == 0) { /* (re)start */
                place(s, (i % 3) ? &noise_buffer : &short_buffer, 0.2f + 0.08f * (float)i, i % 2);
                s->distance_model = A3_DISTANCE_INVERSE;
                s->head_cues = (uint8_t)(i % 4 == 1 ? A3_HEAD_ALL : 0);
                s->reverb_send = i % 5 == 0 ? 0.6f : 0.0f;
            }
            float angle = 0.7f * (float)i + 1.3f * (float)c;
            s->position = a3_vec3_make(3.0f * cosf(angle), 0, (1.0f + 0.5f * (float)((i + c) % 5)) * sinf(angle));
            s->pitch = 0.8f + 0.1f * (float)((i * 3 + c) % 5);
            s->priority = i == 7 ? 4.0f : 1.0f;
            if (c == 3 && i == 4) s->play_count = 0;
        }
        while (done < changes[c + 1] && done < frames) {
            int n = pieces[piece++ % piece_count], end = changes[c + 1] < frames ? changes[c + 1] : frames;
            if (n > end - done) n = end - done;
            a3_mix_float(&ctx, out + done * 2, n);
            done += n;
        }
    }
}

static void test_splitting(void)
{
    static float whole[3000 * 2], pieces[3000 * 2];
    static const int one[1] = { 100000 };
    static const int odd[7] = { 1, 5, 64, 3, 255, 2, 77 };
    static const int blocks[2] = { 256, 1000 };
    render_scene(whole, 3000, one, 1);
    render_scene(pieces, 3000, odd, 7);
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "with a limit: the same bytes however the calls are split");
    render_scene(pieces, 3000, blocks, 2);
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "with a limit: the same bytes in calls of 256 and 1000");
    int virtuals = 0;
    for (int i = 0; i < 10; i++) virtuals += a3_voice_state(&ctx, i) == A3_VOICE_VIRTUAL;
    CHECK(virtuals > 0, "the scene has virtual voices at the end (%d)", virtuals);
}

static void write_limit(const char *folder)
{
    /* 6 s: twelve buzzes of different pitches around the listener, coming closer one after another; four are heard
       at a time, the nearest */
    static int16_t buzz[RATE / 100], wav[RATE * 6 * 2];
    static a3_buffer buzz_buffer = { buzz, RATE / 100, RATE, 1 };
    for (int i = 0; i < RATE / 100; i++) buzz[i] = (int16_t)((i * 200 / (RATE / 100) - 100) * 60);
    reset(12, RATE / 200, 4);
    for (int i = 0; i < 12; i++) {
        a3_source *s = start(i, &buzz_buffer, 1.0f, 1);
        s->distance_model = A3_DISTANCE_INVERSE;
        s->pitch = 0.5f + 0.125f * (float)i;
    }
    for (int done = 0; done < RATE * 6; done += RATE / 100) {
        float t = (float)done / (float)RATE;
        for (int i = 0; i < 12; i++) {
            float angle = 6.2831853f * (float)i / 12.0f, near = fabsf(fmodf(t * 2.0f - (float)i, 12.0f) - 6.0f);
            sources[i].position = a3_vec3_make((1.0f + near) * sinf(angle), 0, -(1.0f + near) * cosf(angle));
        }
        a3_mix_s16(&ctx, wav + done * 2, RATE / 100);
    }
    CHECK(write_wav(folder, "limit.wav", wav, 2, RATE, RATE * 6), "writes limit.wav");
}

int main(int argc, char **argv)
{
    for (int i = 0; i < 4096; i++) dc[i] = 8192;
    for (int i = 0; i < RAMP_FRAMES; i++) ramp[i] = (int16_t)(100 * i);
    for (int i = 0; i < 2000; i++) noise[i] = (int16_t)((int)(next_random() % 20001) - 10000);
    test_choice();
    test_heap();
    test_fades();
    test_resume();
    test_entering();
    test_blocks();
    test_splitting();
    write_limit(argc > 1 ? argv[1] : ".");
    return finish("test_limit");
}
