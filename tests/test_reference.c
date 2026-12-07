/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * The reference test: hashes of what the mixer makes, which must be the same on every platform and compiler (MSVC,
 * GCC, Clang; x64, ARM). It hashes the helper functions over many inputs, and every byte of two busy scenes that use
 * everything at once: mono buffers at three rates and a stereo one, every distance model, panning and head cues,
 * source sizes, pitch and Doppler, walls and air, a reverb, a voice limit, sources starting, stopping and
 * restarting, a moving and turning listener, mixed in calls of uneven sizes, as float and as 16-bit. The scenes are
 * made without the C library's sin and cos (their last bit differs between platforms): the sounds are an LCG and
 * oscillators turned by multiplying, and the sources turn the same way.
 *
 * When a change to the mixer changes its output on purpose, the test prints the new hashes to put in `expected`.
 *
 *   test_reference <output folder>
 *
 * The output folder receives the first scene (reference.wav).
 */
#include "test_util.h"

#define COUNT 32
#define SECONDS 3

static a3_context ctx;
static a3_source sources[COUNT];
static a3_voice voices[COUNT];
static float memory[80000];
static a3_reverb room;
static int16_t noise[24000], tone[22050], low[11025], pair[44100 * 2];
static a3_buffer noise_buffer = { noise, 24000, 48000, 1 }, tone_buffer = { tone, 22050, 44100, 1 };
static a3_buffer low_buffer = { low, 11025, 22050, 1 }, pair_buffer = { pair, 44100, 44100, 2 };
static int16_t out16[48000 * SECONDS * 2];
static float outf[48000 * SECONDS * 2];

/* FNV-1a */
static uint32_t hash_bytes(uint32_t h, const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < size; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static uint32_t hash_float(uint32_t h, float x)
{
    uint32_t u;
    memcpy(&u, &x, 4);
    uint8_t b[4] = { (uint8_t)u, (uint8_t)(u >> 8), (uint8_t)(u >> 16), (uint8_t)(u >> 24) }; /* any byte order */
    return hash_bytes(h, b, 4);
}

/* little-endian, so the hash is the same in any byte order */
static uint32_t hash_s16(uint32_t h, const int16_t *data, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        uint8_t b[2] = { (uint8_t)data[i], (uint8_t)((uint16_t)data[i] >> 8) };
        h = hash_bytes(h, b, 2);
    }
    return h;
}
static uint32_t hash_u32(uint32_t h, const uint32_t *data, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        uint32_t u = data[i];
        uint8_t b[4] = { (uint8_t)u, (uint8_t)(u >> 8), (uint8_t)(u >> 16), (uint8_t)(u >> 24) };
        h = hash_bytes(h, b, 4);
    }
    return h;
}

/* A sine and cosine pair turned by (c, s) each call: an oscillator made of multiplications only. */
typedef struct { float c, s; } turn;
static void turn_by(turn *t, float c, float s)
{
    float c2 = t->c * c - t->s * s;
    t->s = t->s * c + t->c * s;
    t->c = c2;
}

static void make_sounds(void)
{
    uint32_t seed = 12345;
    for (int i = 0; i < 24000; i++) {
        seed = seed * 1664525u + 1013904223u;
        noise[i] = (int16_t)(((int32_t)(seed >> 16) - 32768) / 4);
    }
    turn a = { 1.0f, 0.0f }, b = { 1.0f, 0.0f };
    for (int i = 0; i < 22050; i++) { /* 441 Hz and a little of 1323 Hz at 44.1 kHz */
        tone[i] = (int16_t)(9000.0f * a.s + 3000.0f * b.s);
        turn_by(&a, 0.998993320f, 0.0448648204f);
        turn_by(&b, 0.990949f, 0.134239f);
    }
    for (int i = 0; i < 11025; i++) { /* a falling buzz at 22.05 kHz */
        low[i] = (int16_t)(((i * (60 - i / 400)) % 2000) * 8 - 8000);
    }
    turn l = { 1.0f, 0.0f }, r = { 1.0f, 0.0f };
    for (int i = 0; i < 44100; i++) { /* stereo: 220 Hz left, 330 Hz right */
        pair[i * 2] = (int16_t)(7000.0f * l.s);
        pair[i * 2 + 1] = (int16_t)(7000.0f * r.s);
        turn_by(&l, 0.999751188f, 0.0223054470f);
        turn_by(&r, 0.999440222f, 0.0334546570f);
    }
}

/* The helper functions over many inputs. */
static uint32_t hash_functions(void)
{
    uint32_t h = 2166136261u;
    a3_context c;
    a3_init(&c, 48000, NULL, NULL, 0);
    for (int i = 0; i <= 2000; i++) {
        float x = -1.0f + (float)i / 1000.0f, l, r;
        a3_pan_gains(x, &l, &r);
        h = hash_float(hash_float(h, l), r);
        h = hash_float(h, a3_shadow_gain(x));
        h = hash_float(h, a3_itd_frames(&c, x));
    }
    a3_source s;
    a3_source_init(&s);
    s.reference_distance = 1.5f;
    s.max_distance = 80.0f;
    for (int model = A3_DISTANCE_INVERSE; model <= A3_DISTANCE_NONE; model++)
        for (int i = 0; i <= 1000; i++) {
            s.distance_model = (a3_distance_model)model;
            s.rolloff = 0.5f + (float)(i % 5) * 0.4f;
            h = hash_float(h, a3_distance_gain(&s, (float)i * 0.1f));
        }
    static const uint32_t rates[5] = { 8000, 22050, 44100, 48000, 96000 };
    for (int k = 0; k < 5; k++)
        for (int i = 0; i <= 1000; i++) h = hash_float(h, a3_lowpass_coefficient(rates[k], (float)i * 0.001f));
    for (int i = 0; i <= 1000; i++) {
        c.occlusion_hf = 0.1f + (float)(i % 10) * 0.05f;
        c.air_hf_per_metre = 0.994f;
        a3_source_init(&s);
        s.position = a3_vec3_make((float)i * 0.05f, 0.0f, -1.0f);
        s.max_distance = 40.0f;
        s.occlusion = (float)(i % 11) * 0.1f;
        h = hash_float(h, a3_source_hf_gain(&c, &s));
    }
    for (int k = 0; k < 5; k++) {
        a3_reverb r;
        if (a3_reverb_init(&r, rates[k], 0.5f + (float)k * 0.4f, memory, 80000)) {
            h = hash_u32(h, &r.comb_length[0][0], sizeof r.comb_length / sizeof(uint32_t));
            h = hash_u32(h, &r.allpass_length[0][0], sizeof r.allpass_length / sizeof(uint32_t));
        }
        h = hash_float(h, (float)a3_reverb_memory(rates[k], 1.0f));
    }
    return h;
}

/* One busy scene at the given rate, changed every 10 ms, mixed in calls of uneven sizes. */
static void render(uint32_t rate, int s16)
{
    a3_init(&ctx, rate, sources, voices, COUNT);
    a3_reverb_init(&room, rate, 1.2f, memory, 80000);
    room.decay = 1.7f;
    room.damping = 0.3f;
    ctx.reverb = &room;
    ctx.reverb_rolloff = 0.5f;
    ctx.air_hf_per_metre = 0.994f;
    ctx.max_voices = 20;
    ctx.listener.velocity = a3_vec3_make(1.5f, 0.0f, -0.5f);

    turn spin[COUNT], facing = { 1.0f, 0.0f };
    turn one = { 1.0f, 0.0f };
    for (int i = 0; i < COUNT; i++) { /* source i starts at the angle 0.7 i */
        spin[i] = one;
        turn_by(&one, 0.764842187f, 0.644217687f);
    }
    static const int pieces[4] = { 480, 77, 403, 1000 };
    int total = (int)rate * SECONDS, done = 0, call = 0, change = 0;
    while (done < total) {
        if (done >= change * (int)rate / 100) { /* every 10 ms */
            for (int i = 0; i < COUNT; i++) {
                a3_source *s = &sources[i];
                if (change == 0 || (change + i) % 37 == 0) {
                    a3_source_init(s);
                    s->buffer = i % 8 == 7   ? &pair_buffer
                                : i % 4 == 1 ? &tone_buffer
                                : i % 4 == 2 ? &low_buffer
                                             : &noise_buffer;
                    s->relative = (uint8_t)(i % 8 == 7);
                    s->looping = (uint8_t)(i % 5 != 3);
                    s->distance_model = (a3_distance_model)(i % 4);
                    s->rolloff = 0.6f + 0.1f * (float)(i % 7);
                    s->reference_distance = 1.0f + 0.25f * (float)(i % 3);
                    s->max_distance = 30.0f;
                    s->head_cues = (uint8_t)(i % 3 == 0 ? A3_HEAD_ALL : i % 6 == 1 ? A3_HEAD_ITD : 0);
                    s->radius = i % 9 == 4 ? 1.5f : 0.0f;
                    s->gain = 0.2f + 0.03f * (float)(i % 6);
                    s->pitch = i % 6 == 5 ? 1.25f : i % 7 == 6 ? 0.75f : 1.0f;
                    s->reverb_send = i % 3 == 2 ? 0.4f : 0.1f;
                    s->priority = 1.0f + (float)(i % 4);
                    s->play_count = (uint32_t)(change + 1);
                }
                float radius = 1.0f + (float)(i % 10) * 1.3f;
                s->position = a3_vec3_make(radius * spin[i].c, 0.3f * (float)(i % 3) - 0.3f, radius * spin[i].s);
                s->velocity = i % 2 ? a3_vec3_make(-12.0f * spin[i].s, 0.0f, 12.0f * spin[i].c) : a3_vec3_make(0, 0, 0);
                s->occlusion = i % 5 == 1 ? 0.5f + 0.5f * spin[i].s : 0.0f;
                if (change == 150 && i % 6 == 2) s->play_count = 0; /* stopped half way */
                turn_by(&spin[i], i % 2 ? 0.999800007f : 0.999950000f, i % 2 ? 0.0199986667f : 0.00999983333f);
            }
            ctx.listener.position = a3_vec3_make(0.002f * (float)change, 0.0f, -0.001f * (float)change);
            ctx.listener.forward = a3_vec3_make(facing.s, 0.0f, -facing.c);
            turn_by(&facing, 0.999992000f, 0.00399998933f);
            change++;
        }
        int n = pieces[call++ % 4], left = (int)rate / 100 * change - done;
        if (n > left) n = left;
        if (n > total - done) n = total - done;
        if (s16)
            a3_mix_s16(&ctx, out16 + (size_t)done * 2, n);
        else
            a3_mix_float(&ctx, outf + (size_t)done * 2, n);
        done += n;
    }
}

int main(int argc, char **argv)
{
    const char *folder = argc > 1 ? argv[1] : ".";
    make_sounds();
    static const struct {
        const char *what;
        uint32_t expected;
    } expected[5] = {
        { "the helper functions", 0x712f280du },
        { "the sounds the scenes play", 0xc8cec6e1u },
        { "the scene at 48 kHz, float", 0x12afdf14u },
        { "the scene at 48 kHz, 16-bit", 0x2c8bbf0eu },
        { "the scene at 44.1 kHz, 16-bit", 0xe72c5d1au },
    };
    uint32_t got[5];
    got[0] = hash_functions();
    got[1] = hash_s16(hash_s16(hash_s16(hash_s16(2166136261u, noise, 24000), tone, 22050), low, 11025), pair, 88200);
    render(48000, 0);
    got[2] = 2166136261u;
    for (int i = 0; i < 48000 * SECONDS * 2; i++) got[2] = hash_float(got[2], outf[i]);
    render(48000, 1);
    got[3] = hash_s16(2166136261u, out16, (size_t)48000 * SECONDS * 2);
    write_wav(folder, "reference.wav", out16, 2, 48000, 48000 * SECONDS);
    render(44100, 1);
    got[4] = hash_s16(2166136261u, out16, (size_t)44100 * SECONDS * 2);

    int changed = 0;
    for (int k = 0; k < 5; k++) {
        CHECK(got[k] == expected[k].expected, "%s: hash %08x, expected %08x", expected[k].what, got[k],
              expected[k].expected);
        changed |= got[k] != expected[k].expected;
    }
    if (changed) {
        printf("If the change was meant, the new hashes are:\n");
        for (int k = 0; k < 5; k++) printf("        { \"%s\", 0x%08xu },\n", expected[k].what, got[k]);
    }
    return finish("test_reference");
}
