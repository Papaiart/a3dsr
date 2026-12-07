/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for the reverb: the lengths of its lines and the memory they take, the early reflections of an impulse, the
 * late reverb's first echoes, its level for a constant input (damped or not), its decay time, the level ramp,
 * clearing it; and in the mixer, what each voice sends (gains, distance, occlusion, stereo, head cues), checked
 * against the reverb run on its own, and the same bytes however the mixing is split.
 *
 *   test_reverb <output folder>
 *
 * At 44.1 kHz and a room of 1 the lines have Freeverb's lengths exactly. The output folder receives noise bursts
 * in a room (reverb.wav).
 */
#include "test_util.h"

#define SQRT_HALF 0.70710678f

static float memory[200000];
static a3_reverb reverb, reference;
static float in[96000], out[96000 * 2], ref[96000 * 2];

static void clear_io(int frames)
{
    memset(in, 0, sizeof(float) * (size_t)frames);
    memset(out, 0, sizeof(float) * 2 * (size_t)frames);
}

static int zero_between(const float *buffer, int channel, int from, int to)
{
    for (int i = from; i < to; i++)
        if (buffer[i * 2 + channel] != 0.0f) return 0;
    return 1;
}

static void test_layout(void)
{
    /* At 44.1 kHz, room 1: the combs 1116 ... 1617 (11024 together), the right ear's 23 longer (11208); the
       allpasses 556, 441, 341, 225 (1563) and 579, 464, 364, 248 (1655); the taps at 4.3 ... 31.3 ms: 189.6 -> 190,
       392.5 -> 392, 604.2 -> 604, 842.3 -> 842, 1089.3 -> 1089, 1380.3 -> 1380, so the early line is 1381.
       26831 floats in all. */
    CHECK(a3_reverb_memory(44100, 1.0f) == 26831, "memory at 44.1 kHz, room 1: %u floats",
          (unsigned)a3_reverb_memory(44100, 1.0f));
    CHECK(a3_reverb_init(&reverb, 44100, 1.0f, memory, 26831), "fits in exactly that");
    static const uint32_t combs[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
    static const uint32_t allpasses[4] = { 556, 441, 341, 225 }, taps[6] = { 190, 392, 604, 842, 1089, 1380 };
    int ok = 1;
    for (int j = 0; j < 8; j++) ok &= reverb.comb_length[0][j] == combs[j] && reverb.comb_length[1][j] == combs[j] + 23;
    for (int j = 0; j < 4; j++)
        ok &= reverb.allpass_length[0][j] == allpasses[j] && reverb.allpass_length[1][j] == allpasses[j] + 23;
    for (int k = 0; k < 6; k++) ok &= reverb.tap_delay[k] == taps[k];
    CHECK(ok && reverb.early_length == 1381, "Freeverb's lengths, the right ear's 23 longer, the taps");
    CHECK(reverb.decay == 1.5f && reverb.damping == 0.2f && reverb.gain == 0.3f && reverb.early_gain == 0.5f,
          "defaults: decay 1.5 s, damping 0.2, gain 0.3, early 0.5");

    /* Half the rate and twice the room: the same lengths (and the same memory). */
    CHECK(a3_reverb_memory(22050, 2.0f) == 26831, "22.05 kHz, room 2: the same, %u",
          (unsigned)a3_reverb_memory(22050, 2.0f));
    CHECK(!a3_reverb_init(&reverb, 44100, 1.0f, memory, 26830), "one float short: refused");
    CHECK(!a3_reverb_init(&reverb, 44100, 0.0f, memory, 200000) && !a3_reverb_init(&reverb, 0, 1.0f, memory, 200000) &&
              !a3_reverb_init(&reverb, 44100, 1.0f, NULL, 200000) && a3_reverb_memory(48000, -1.0f) == 0,
          "no room, no rate, no memory: refused");
}

static void test_early(void)
{
    /* An impulse of 1 with the late reverb silent (gain 0) and early_gain 1: each tap's gains at its delay.
       Tap 0, pan -0.6: 0.5 cos(0.4 pi/4) = 0.4755283 and 0.5 cos(1.6 pi/4) = 0.1545085. Tap 1, pan 0.7: 0.42 cos(1.7
       pi/4) = 0.0980471 and 0.42 cos(0.3 pi/4) = 0.4083954. The others by a3_pan_gains. Nothing anywhere else. */
    a3_reverb_init(&reverb, 44100, 1.0f, memory, 200000);
    reverb.gain = 0.0f;
    reverb.early_gain = 1.0f;
    clear_io(3000);
    in[0] = 1.0f;
    a3_reverb_process(&reverb, in, out, 3000);
    CHECK(close_to(out[190 * 2], 0.4755283f, 1e-6f) && close_to(out[190 * 2 + 1], 0.1545085f, 1e-6f),
          "tap 0 at 190: (%.7f, %.7f)", out[380], out[381]);
    CHECK(close_to(out[392 * 2], 0.0980471f, 1e-6f) && close_to(out[392 * 2 + 1], 0.4083954f, 1e-6f),
          "tap 1 at 392: (%.7f, %.7f)", out[784], out[785]);
    static const float gains[6] = { 0.5f, 0.42f, 0.35f, 0.3f, 0.25f, 0.2f }, pans[6] = { -0.6f, 0.7f, -0.3f, 0.4f, -0.8f, 0.5f };
    static const int taps[6] = { 190, 392, 604, 842, 1089, 1380 };
    int ok = 1, last = 0;
    for (int k = 0; k < 6; k++) {
        float left, right;
        a3_pan_gains(pans[k], &left, &right);
        ok &= close_to(out[taps[k] * 2], gains[k] * left, 1e-6f) && close_to(out[taps[k] * 2 + 1], gains[k] * right, 1e-6f);
        ok &= zero_between(out, 0, last, taps[k]) && zero_between(out, 1, last, taps[k]);
        last = taps[k] + 1;
    }
    CHECK(ok && zero_between(out, 0, last, 3000) && zero_between(out, 1, last, 3000),
          "every tap at its delay and gains, silence between");
}

static void test_late_echoes(void)
{
    /* The late reverb alone (early_gain 0, gain 1): its input is the last tap (1380 frames late) times 1/8. A comb
       plays it a comb's length later, and the four allpasses each pass it through as -x (their own echoes come at
       least 225 frames later), so the first echoes are +1/8: the left ear at 1380 + 1116 = 2496 and 1380 + 1188 =
       2568, the right ear 23 frames later than each, at 2519 and 2591; silence before. */
    a3_reverb_init(&reverb, 44100, 1.0f, memory, 200000);
    reverb.gain = 1.0f;
    reverb.early_gain = 0.0f;
    clear_io(2600);
    in[0] = 1.0f;
    a3_reverb_process(&reverb, in, out, 2600);
    CHECK(zero_between(out, 0, 0, 2496) && out[2496 * 2] == 0.125f && zero_between(out, 0, 2497, 2568) &&
              out[2568 * 2] == 0.125f, "left: the first echoes at 2496 and 2568, 1/8 (%g, %g)", out[2496 * 2],
          out[2568 * 2]);
    CHECK(zero_between(out, 1, 0, 2519) && out[2519 * 2 + 1] == 0.125f && zero_between(out, 1, 2520, 2591) &&
              out[2591 * 2 + 1] == 0.125f, "right: 23 frames later, at 2519 and 2591 (%g, %g)", out[2519 * 2 + 1],
          out[2591 * 2 + 1]);

    /* The feedback: 10^(-3 * length / (decay * rate)); for the first comb at 1.5 s: 10^(-3 * 1116 / 66150) =
       0.889996 on the left, 10^(-3 * 1139 / 66150) = 0.887861 on the right (each line its own). */
    CHECK(close_to(reverb.comb_feedback[0][0], 0.889996f, 2e-5f) && close_to(reverb.comb_feedback[1][0], 0.887861f, 2e-5f),
          "comb feedback for 1.5 s: %.6f, %.6f", reverb.comb_feedback[0][0], reverb.comb_feedback[1][0]);
}

/* an ear's steady output for an input of 1: early_gain * the taps' gains + gain * (1/8) sum 1 / (1 - g), g each comb's
   feedback worked out here from its length */
static float steady(const a3_reverb *r, int ear)
{
    float early = 0.0f, late = 0.0f;
    for (int k = 0; k < A3_REVERB_TAPS; k++) early += ear ? r->tap_right[k] : r->tap_left[k];
    for (int j = 0; j < A3_REVERB_COMBS; j++) {
        float g = powf(10.0f, -3.0f * (float)r->comb_length[ear][j] / (r->decay * (float)r->sample_rate));
        late += 0.125f / (1.0f - g);
    }
    return r->early_gain * early + r->gain * late;
}
#define steady_left(r) steady(r, 0)

static void test_steady(void)
{
    /* For a constant input every line settles: a comb at v = x/8 + g v, so v = (x/8) / (1 - g) whatever the damping
       (its low-pass passes DC whole); an allpass at b = x + b/2, so b = 2x and it plays b - x = x. With decay 0.1 s
       everything has settled after a second. */
    for (int damped = 0; damped < 2; damped++) {
        a3_reverb_init(&reverb, 44100, 1.0f, memory, 200000);
        reverb.decay = 0.1f;
        reverb.damping = damped ? 0.7f : 0.0f;
        reverb.gain = 0.6f;
        reverb.early_gain = 0.4f;
        clear_io(44100);
        for (int i = 0; i < 44100; i++) in[i] = 1.0f;
        a3_reverb_process(&reverb, in, out, 44100);
        float expected = steady(&reverb, 0), got = out[44099 * 2];
        CHECK(fabsf(got - expected) <= 1e-4f * expected, "steady %s, left: %.6f, expected %.6f",
              damped ? "damped" : "undamped", got, expected);
        expected = steady(&reverb, 1);
        got = out[44099 * 2 + 1];
        CHECK(fabsf(got - expected) <= 1e-4f * expected, "steady %s, right: %.6f, expected %.6f",
              damped ? "damped" : "undamped", got, expected);
    }
}

static double rms(const float *buffer, int from, int to)
{
    double sum = 0.0;
    for (int i = from; i < to; i++) sum += (double)buffer[i * 2] * buffer[i * 2];
    return sqrt(sum / (to - from));
}

static void test_decay(void)
{
    /* Every comb falls by 60 dB in `decay` seconds, so the tail does too: at 8 kHz, an impulse, the level of
       [0.3, 0.5) s against [1.3, 1.5) s is -60 dB for a decay of 1 s and -30 dB for 2 s. */
    for (int d = 1; d <= 2; d++) {
        a3_reverb_init(&reverb, 8000, 1.0f, memory, 200000);
        reverb.decay = (float)d;
        reverb.damping = 0.0f;
        reverb.gain = 1.0f;
        reverb.early_gain = 0.0f;
        clear_io(12000);
        in[0] = 1.0f;
        a3_reverb_process(&reverb, in, out, 12000);
        double db = 20.0 * log10(rms(out, 10400, 12000) / rms(out, 2400, 4000));
        CHECK(fabs(db + 60.0 / d) < 2.0, "decay %d s: %.1f dB over a second, expected %.0f", d, db, -60.0 / d);
    }

    /* The damping takes the high frequencies sooner: less of the tail is left. */
    double plain = rms(out, 2400, 12000);
    a3_reverb_init(&reverb, 8000, 1.0f, memory, 200000);
    reverb.decay = 2.0f;
    reverb.damping = 0.7f;
    reverb.gain = 1.0f;
    reverb.early_gain = 0.0f;
    clear_io(12000);
    in[0] = 1.0f;
    a3_reverb_process(&reverb, in, out, 12000);
    CHECK(rms(out, 2400, 12000) < 0.7 * plain, "damping: less tail (%.5f against %.5f)", rms(out, 2400, 12000), plain);
}

static void test_ramp_and_clear(void)
{
    /* Settled on a constant (gain 1, no early reflections), the gain goes to 0 over 5 ms (220 frames at 44.1 kHz):
       frame k of the ramp plays the steady level times 1 - k / 220 (the last one about 0: 220 * (1 / 220) is a hair
       off 1 in float, as for the voices); after it, silence. */
    a3_reverb_init(&reverb, 44100, 1.0f, memory, 200000);
    reverb.decay = 0.1f;
    reverb.gain = 1.0f;
    reverb.early_gain = 0.0f;
    clear_io(44100);
    for (int i = 0; i < 44100; i++) in[i] = 1.0f;
    a3_reverb_process(&reverb, in, out, 44100);
    float level = steady_left(&reverb);
    reverb.gain = 0.0f;
    memset(out, 0, sizeof(float) * 2 * 300);
    a3_reverb_process(&reverb, in, out, 300);
    CHECK(close_to(out[0], level * (1.0f - 1.0f / 220.0f), 1e-4f) && close_to(out[109 * 2], level * 0.5f, 1e-4f) &&
              close_to(out[219 * 2], 0.0f, 1e-6f) && zero_between(out, 0, 220, 300),
          "the gain ramps to 0: %.5f, %.5f (half of %.5f), %g, then silence", out[0], out[109 * 2], level, out[219 * 2]);

    /* A ramp changed half-way starts from where it is: back to 1 after 110 frames (at 0.5), the next frame plays
       0.5 + 0.5 / 220 of the level. */
    reverb.gain = 1.0f;
    memset(out, 0, sizeof(float) * 2 * 300);
    a3_reverb_process(&reverb, in, out, 300); /* settled at 1 again */
    reverb.gain = 0.0f;
    memset(out, 0, sizeof(float) * 2 * 300);
    a3_reverb_process(&reverb, in, out, 110);
    reverb.gain = 1.0f;
    a3_reverb_process(&reverb, in, out + 110 * 2, 2);
    CHECK(close_to(out[109 * 2], level * 0.5f, 1e-4f) && close_to(out[110 * 2], level * (0.5f + 0.5f / 220.0f), 1e-4f),
          "a ramp turned round half-way: %.5f, then %.5f (expected %.5f)", out[109 * 2], out[110 * 2],
          level * (0.5f + 0.5f / 220.0f));

    /* Cleared, nothing more comes out of it, even with the gain back. */
    reverb.gain = 1.0f;
    reverb.early_gain = 1.0f;
    a3_reverb_clear(&reverb);
    clear_io(5000);
    a3_reverb_process(&reverb, in, out, 5000);
    CHECK(zero_between(out, 0, 0, 5000) && zero_between(out, 1, 0, 5000), "cleared: silence");
}

/* ---- in the mixer ---- */

static a3_context ctx;
static a3_source sources[2];
static a3_voice voices[2];
static int16_t sound[3000 * 2];
static a3_buffer sound_buffer = { sound, 3000, 48000, 1 };
static float mixed[6000 * 2];
static float listener_gain = 1.0f; /* the listener's gain in same_as_reference */

static void make_sound(int channels)
{
    uint32_t seed = 5;
    for (int i = 0; i < 3000 * channels; i++) {
        seed = seed * 1664525u + 1013904223u;
        sound[i] = (int16_t)((int32_t)(seed >> 16) - 32768) / 4;
    }
    sound_buffer.channels = channels;
}

/* sources[0] as the test set it up, mixed for 6000 frames with the reverb, against the same without the reverb plus
   the reverb run on its own on what the voice should send: the sound times `scale` (a stereo sound's channels
   averaged). */
static int same_as_reference(float scale)
{
    a3_source saved = sources[0];
    a3_init(&ctx, 48000, sources, voices, 1);
    ctx.listener.gain = listener_gain;
    ctx.reverb = &reverb;
    a3_reverb_init(&reverb, 48000, 1.0f, memory, 200000);
    sources[0] = saved;
    a3_mix_float(&ctx, mixed, 6000);

    a3_init(&ctx, 48000, sources, voices, 1);
    ctx.listener.gain = listener_gain;
    memset(ref, 0, sizeof(float) * 2 * 6000);
    a3_mix_float(&ctx, ref, 6000);
    memset(in, 0, sizeof(float) * 6000);
    for (int i = 0; i < 3000; i++) {
        if (sound_buffer.channels == 2) {
            float left = (float)sound[i * 2] * (1.0f / 32768.0f), right = (float)sound[i * 2 + 1] * (1.0f / 32768.0f);
            in[i] = 0.5f * (left + right) * scale;
        } else {
            in[i] = (float)sound[i] * (1.0f / 32768.0f) * scale;
        }
    }
    static float reference_memory[40000];
    a3_reverb_init(&reference, 48000, 1.0f, reference_memory, 40000);
    a3_reverb_process(&reference, in, ref, 6000);
    return memcmp(mixed, ref, sizeof(float) * 2 * 6000) == 0;
}

static void test_sends(void)
{
    /* A one-shot at 2 m (inverse model: the direct sound at 0.5), sending half to the reverb, the listener at 0.5:
       the voice sends 1 * 0.5 * 0.5 = 0.25 of its sound, not faded by distance. */
    make_sound(1);
    a3_source_init(&sources[0]);
    a3_init(&ctx, 48000, sources, voices, 1);
    a3_source *s = &sources[0];
    s->buffer = &sound_buffer;
    s->position = a3_vec3_make(0, 0, -2);
    s->reverb_send = 0.5f;
    s->play_count = 1;
    ctx.listener.gain = 0.5f;
    a3_mix_float(&ctx, mixed, 1);
    CHECK(voices[0].target[A3_PARAM_SEND] == 0.0f, "no reverb in the context: no send");
    ctx.reverb = &reverb;
    a3_reverb_init(&reverb, 48000, 1.0f, memory, 200000);
    s->play_count++;
    a3_mix_float(&ctx, mixed, 1);
    CHECK(voices[0].target[A3_PARAM_SEND] == 0.25f, "send 0.5, listener 0.5: 0.25, got %g", voices[0].target[A3_PARAM_SEND]);
    s->occlusion = 1.0f;
    a3_mix_float(&ctx, mixed, 1);
    CHECK(voices[0].target[A3_PARAM_SEND] == 0.25f, "occlusion leaves the send alone");
    s->occlusion = 0.0f;
    ctx.reverb_rolloff = 1.0f;
    a3_mix_float(&ctx, mixed, 1);
    CHECK(voices[0].target[A3_PARAM_SEND] == 0.125f, "reverb_rolloff 1: faded like the direct sound, 0.125, got %g",
          voices[0].target[A3_PARAM_SEND]);

    /* Against the reverb on its own: the mix is the direct sound plus the reverb of a quarter of the sound. */
    listener_gain = 0.5f;
    CHECK(same_as_reference(0.25f), "a mono voice: the direct sound plus the reverb of 0.25 of it");
    listener_gain = 1.0f;

    /* With the interaural delay, from the side: the send is the sound as it is read, not delayed. */
    s->reverb_send = 1.0f;
    s->position = a3_vec3_make(3, 0, 0);
    s->head_cues = A3_HEAD_ALL;
    CHECK(same_as_reference(1.0f), "with head cues: the send not delayed, not shadowed");

    /* Behind a wall: the send is not filtered. */
    s->head_cues = 0;
    s->occlusion = 1.0f;
    CHECK(same_as_reference(1.0f), "occluded: the send not filtered");

    /* A stereo sound sends its two channels averaged. */
    make_sound(2);
    s->occlusion = 0.0f;
    s->relative = 1;
    s->position = a3_vec3_make(0, 0, 0);
    s->reverb_send = 0.5f;
    CHECK(same_as_reference(0.5f), "a stereo voice: the channels averaged");
}

static void test_send_fade(void)
{
    /* A send that stops fades out over the ramp (240 frames): at frame k of it the voice sends 1 + (0 - 1) k / 240
       of its sound, as the mixer works it out, and nothing after. */
    make_sound(1);
    a3_source_init(&sources[0]);
    a3_source *s = &sources[0];
    s->buffer = &sound_buffer;
    s->position = a3_vec3_make(0, 0, -1);
    s->reverb_send = 1.0f;
    s->play_count = 1;
    a3_init(&ctx, 48000, sources, voices, 1);
    ctx.ramp_frames = 240;
    ctx.reverb = &reverb;
    a3_reverb_init(&reverb, 48000, 1.0f, memory, 200000);
    a3_mix_float(&ctx, mixed, 1000);
    s->reverb_send = 0.0f;
    a3_mix_float(&ctx, mixed + 1000 * 2, 2000);

    s->reverb_send = 0.0f;
    s->play_count = 2;
    a3_init(&ctx, 48000, sources, voices, 1);
    ctx.ramp_frames = 240;
    memset(ref, 0, sizeof(float) * 2 * 3000);
    a3_mix_float(&ctx, ref, 3000);
    memset(in, 0, sizeof(float) * 3000);
    float inv_ramp = 1.0f / 240.0f;
    for (int i = 0; i < 3000; i++) {
        float x = (float)sound[i] * (1.0f / 32768.0f), send = 1.0f;
        if (i >= 1000) send = i < 1240 ? 1.0f + (0.0f - 1.0f) * ((float)(i - 999) * inv_ramp) : 0.0f;
        in[i] = x * send;
    }
    static float reference_memory[40000];
    a3_reverb_init(&reference, 48000, 1.0f, reference_memory, 40000);
    a3_reverb_process(&reference, in, ref, 3000);
    CHECK(memcmp(mixed, ref, sizeof(float) * 2 * 3000) == 0, "a send that stops fades out over the ramp");
}

/* A source with every head cue circling, its send and the reverb's levels changing every 300 frames, and a stereo
   one sending now and then, in calls of the given sizes. */
static void render_pass(float *dst, int frames, const int *sizes, int size_count)
{
    make_sound(1);
    static int16_t pair[1000 * 2];
    for (int i = 0; i < 1000; i++) {
        pair[i * 2] = (int16_t)(7000.0f * sinf((float)i * 0.03f));
        pair[i * 2 + 1] = (int16_t)(7000.0f * sinf((float)i * 0.05f));
    }
    static a3_buffer pair_buffer = { pair, 1000, 48000, 2 };
    for (int i = 0; i < 2; i++) a3_source_init(&sources[i]);
    a3_init(&ctx, 48000, sources, voices, 2);
    a3_reverb_init(&reverb, 48000, 0.5f, memory, 200000);
    ctx.reverb = &reverb;
    ctx.ramp_frames = 240;
    a3_source *mono = &sources[0], *two = &sources[1];
    mono->buffer = &sound_buffer;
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
        mono->position = a3_vec3_make(3.0f * sinf(7.0f * t), 0.0f, 3.0f * cosf(7.0f * t));
        mono->reverb_send = 0.5f + 0.5f * sinf(11.0f * t);
        two->reverb_send = segment % 3 == 1 ? 0.0f : 0.4f;
        reverb.gain = segment % 2 ? 0.3f : 0.5f;
        reverb.early_gain = segment % 4 == 3 ? 0.0f : 0.5f;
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
    CHECK(memcmp(whole, pieces, sizeof whole) == 0, "the reverb: the same bytes however the calls are split");
}

static void write_reverb(const char *folder)
{
    /* 4 s: a burst of noise every second, at 3 m, moving round, in a large room */
    static int16_t burst[48000];
    uint32_t seed = 9;
    for (int i = 0; i < 48000; i++) {
        seed = seed * 1664525u + 1013904223u;
        float envelope = i < 4800 ? expf(-(float)i / 1200.0f) : 0.0f;
        burst[i] = (int16_t)(envelope * (float)((int32_t)(seed >> 16) - 32768) * 0.6f);
    }
    static a3_buffer burst_buffer = { burst, 48000, 48000, 1 };
    static int16_t wav[48000 * 4 * 2];
    a3_source_init(&sources[0]);
    a3_init(&ctx, 48000, sources, voices, 1);
    a3_reverb_init(&reverb, 48000, 1.5f, memory, 200000);
    reverb.decay = 2.5f;
    ctx.reverb = &reverb;
    sources[0].buffer = &burst_buffer;
    sources[0].looping = 1;
    sources[0].head_cues = A3_HEAD_ALL;
    sources[0].reverb_send = 0.6f;
    sources[0].play_count = 1;
    for (int done = 0; done < 48000 * 4; done += 480) {
        float angle = (float)done / 48000.0f * 1.57f;
        sources[0].position = a3_vec3_make(3.0f * sinf(angle), 0.0f, -3.0f * cosf(angle));
        a3_mix_s16(&ctx, wav + done * 2, 480);
    }
    CHECK(write_wav(folder, "reverb.wav", wav, 2, 48000, 48000 * 4), "writes reverb.wav");
}

int main(int argc, char **argv)
{
    test_layout();
    test_early();
    test_late_echoes();
    test_steady();
    test_decay();
    test_ramp_and_clear();
    test_sends();
    test_send_fade();
    test_splitting();
    write_reverb(argc > 1 ? argv[1] : ".");
    return finish("test_reverb");
}
