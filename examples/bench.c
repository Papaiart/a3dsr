/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * How long mixing takes: 64 looping sources moving around the listener, 60 seconds of 48 kHz stereo mixed in
 * 10 ms calls (moving every call, so every voice ramps all the time), into 16-bit output: panned; panned with
 * Doppler (each voice's speed changing every call, so it reads between frames and its step ramps); panned behind
 * walls (each voice's occlusion changing every call, so its low-pass filter runs and ramps); with every head cue;
 * stereo buffers playing relative to the listener; panned, each voice sending to a reverb; with every head cue
 * but only the 16 nearest heard (the voice limit; the other 48 virtual, the choice changing as they move); and with
 * every head cue on 2, 4 and 8 threads (the same bytes as on one). Times are on a wall clock. The checksum covers
 * every sample, and the sources move without the C library's sin and cos, so it is the same on every platform.
 *
 *   a3dsr_bench
 */
#include "a3dsr.h"
#include "threads.h"
#include <stdio.h>

#define RATE 48000
#define SOURCES 64
#define SECONDS 60
#define STEP (RATE / 100)

static int16_t noise[RATE], noise2[RATE * 2];
static a3_source sources[SOURCES];
static a3_voice voices[SOURCES];
static int16_t out[STEP * 2];

static a3_buffer buffer = { noise, RATE, RATE, 1 }, stereo_buffer = { noise2, RATE, RATE, 2 };
static float reverb_memory[40000];

static a3_context ctx;
static float lanes[SOURCES * A3_LANE_FLOATS];
static a3_worker workers[POOL_MAX_WORKERS];
static pool threads;
static int thread_count;

/* One thread's share of a block: an equal run of the voices. */
static void block_job(void *arg, int worker)
{
    (void)arg;
    int share = SOURCES / thread_count, first = worker * share;
    a3_block_mix(&ctx, &workers[worker], first, worker == thread_count - 1 ? SOURCES - first : share);
}

static void run(const char *name, uint8_t cues, int doppler, int occluded, int stereo, int reverb, int limit,
                int thread_total)
{
    a3_init(&ctx, RATE, sources, voices, SOURCES);
    ctx.max_voices = limit;
    thread_count = thread_total;
    if (thread_count > 1) {
        ctx.lanes = lanes;
        if (!pool_start(&threads, thread_count, block_job, NULL)) return;
    }
    a3_reverb room;
    if (reverb && a3_reverb_init(&room, RATE, 1.0f, reverb_memory, 40000)) ctx.reverb = &room;
    for (int i = 0; i < SOURCES; i++) {
        a3_source_init(&sources[i]);
        sources[i].buffer = stereo ? &stereo_buffer : &buffer;
        sources[i].relative = (uint8_t)stereo;
        sources[i].reverb_send = reverb ? 0.3f : 0.0f;
        sources[i].looping = 1;
        sources[i].play_count = 1;
        sources[i].head_cues = cues;
    }

    /* Source i starts at the angle i (radians) and turns 0.01 a call: the cosine and sine are turned by multiplying
       with those of 1 and of 0.01, not taken from the C library, whose sinf and cosf differ between platforms. */
    float cosine[SOURCES], sine[SOURCES], c = 1.0f, s = 0.0f;
    for (int i = 0; i < SOURCES; i++) {
        cosine[i] = c;
        sine[i] = s;
        float turned = c * 0.540302306f - s * 0.841470985f;
        s = s * 0.540302306f + c * 0.841470985f;
        c = turned;
    }

    uint32_t checksum = 2166136261u; /* FNV-1a over every sample */
    double start = wall_seconds();
    for (int done = 0; done < RATE * SECONDS; done += STEP) {
        for (int i = 0; i < SOURCES; i++) {
            float radius = 2.0f + (float)(i % 8), cos_a = cosine[i], sin_a = sine[i];
            sources[i].position = a3_vec3_make(radius * cos_a, 0.0f, radius * sin_a);
            if (doppler) /* round the listener and in and out: a speed towards it that keeps changing */
                sources[i].velocity = a3_vec3_make(-radius * sin_a, 0.0f, radius * cos_a + 5.0f);
            if (occluded) sources[i].occlusion = 0.5f + 0.5f * (3.0f * sin_a - 4.0f * sin_a * sin_a * sin_a); /* sin 3a */
            cosine[i] = cos_a * 0.99995000f - sin_a * 0.00999983333f;
            sine[i] = sin_a * 0.99995000f + cos_a * 0.00999983333f;
        }
        if (thread_count > 1) {
            a3_mix_begin(&ctx, STEP);
            while (a3_block_begin(&ctx) > 0) {
                pool_run(&threads);
                a3_block_end_s16(&ctx, out);
            }
        } else {
            a3_mix_s16(&ctx, out, STEP);
        }
        for (int i = 0; i < STEP * 2; i++) {
            checksum = (checksum ^ (uint8_t)out[i]) * 16777619u;
            checksum = (checksum ^ (uint8_t)((uint16_t)out[i] >> 8)) * 16777619u;
        }
    }
    double seconds = wall_seconds() - start;
    if (thread_count > 1) pool_stop(&threads);
    double voice_seconds = (double)SOURCES * SECONDS;
    printf("%s: %d sources, %d s of audio: %.3f s to mix (%.1fx real time)\n", name, SOURCES, SECONDS, seconds,
           SECONDS / seconds);
    printf("  %.1f us per voice per second of audio: %.4f%% of a core per voice (checksum %08x)\n",
           seconds * 1e6 / voice_seconds, seconds * 100.0 / voice_seconds, checksum);
}

int main(void)
{
    uint32_t seed = 1;
    for (int i = 0; i < RATE; i++) {
        seed = seed * 1664525u + 1013904223u;
        noise[i] = (int16_t)((int32_t)(seed >> 16) - 32768) / 8;
        noise2[i * 2] = noise[i];
        noise2[i * 2 + 1] = (int16_t)(noise[i] ^ 0x5A5);
    }
    run("panned", 0, 0, 0, 0, 0, 0, 1);
    run("panned with Doppler", 0, 1, 0, 0, 0, 0, 1);
    run("panned, occluded", 0, 0, 1, 0, 0, 0, 1);
    run("head cues", A3_HEAD_ALL, 0, 0, 0, 0, 0, 1);
    run("stereo", 0, 0, 0, 1, 0, 0, 1);
    run("panned, with reverb", 0, 0, 0, 0, 1, 0, 1);
    run("head cues, 16 heard", A3_HEAD_ALL, 0, 0, 0, 0, 16, 1);
    run("head cues, 2 threads", A3_HEAD_ALL, 0, 0, 0, 0, 0, 2);
    run("head cues, 4 threads", A3_HEAD_ALL, 0, 0, 0, 0, 0, 4);
    run("head cues, 8 threads", A3_HEAD_ALL, 0, 0, 0, 0, 0, 8);
    return 0;
}
