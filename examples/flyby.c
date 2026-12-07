/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * A sound flying past the listener, rendered to a WAV file.
 *
 *   a3dsr_flyby [-head] [-speed <m/s>] [-wall] [-reverb] <output.wav> [sound.wav]
 *
 * The source passes from 30 m on the left to 30 m on the right, 2 m in front of the listener, at 7.5 m/s (8
 * seconds) or the speed given, with its velocity set, so its pitch drops as it goes by (Doppler): at 30 m/s, by
 * about a sixth. Like a game, it moves the source every 10 ms and mixes 10 ms of sound at a time, at 48 kHz. The
 * sound is a generated engine-like buzz, or any WAV file (loaded as mono, looped, resampled from its own rate).
 * With -head it is placed by the head cues (interaural delay and head shadow) instead of panning: listen with
 * headphones. With -wall it passes behind a 10 m wall in the middle (occlusion 1, fading in and out over 2 m at
 * either end), so it goes dull and quieter right where it would be loudest. With -reverb it flies through a large
 * hall (room 2, 2.5 s): far away it is mostly reverb, close by mostly itself.
 */
#include "a3dsr.h"
#include "a3dsr_wav.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#define RATE 48000
#define MAX_SECONDS 16
#define STEP (RATE / 100) /* 10 ms */
#define PASS 60.0f        /* metres, from -30 to 30 */

static int16_t buzz[RATE / 50]; /* 50 Hz: whole periods loop without a click */
static int16_t output[RATE * MAX_SECONDS * 2];

static void make_buzz(void)
{
    /* a 50 Hz pulse with some 150 and 400 Hz on top: harmonics make panning easy to hear */
    for (int i = 0; i < RATE / 50; i++) {
        float t = (float)i / (float)RATE;
        float v = 0.5f * sinf(6.2831853f * 50.0f * t) + 0.3f * sinf(6.2831853f * 150.0f * t) +
                  0.2f * sinf(6.2831853f * 400.0f * t);
        buzz[i] = (int16_t)(v * 20000.0f);
    }
}

static void *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    void *data = length > 0 ? malloc((size_t)length) : NULL;
    if (data && fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    *size = (size_t)length;
    return data;
}

static int write_file(const char *path, const int16_t *samples, uint32_t frames)
{
    FILE *file = fopen(path, "wb");
    if (!file) return 0;
    uint8_t header[44];
    a3_wav_header(header, 2, RATE, frames);
    int ok = fwrite(header, 1, 44, file) == 44;
    for (uint32_t i = 0; ok && i < frames * 2; i++) {
        uint8_t le[2] = { (uint8_t)((uint16_t)samples[i] & 0xFF), (uint8_t)((uint16_t)samples[i] >> 8) };
        ok = fwrite(le, 1, 2, file) == 2;
    }
    return fclose(file) == 0 && ok;
}

int main(int argc, char **argv)
{
    int head = 0, wall = 0, reverb = 0;
    float speed = 7.5f;
    while (argc > 1 && argv[1][0] == '-') {
        if (strcmp(argv[1], "-head") == 0) {
            head = 1;
        } else if (strcmp(argv[1], "-wall") == 0) {
            wall = 1;
        } else if (strcmp(argv[1], "-reverb") == 0) {
            reverb = 1;
        } else if (strcmp(argv[1], "-speed") == 0 && argc > 2) {
            speed = (float)atof(argv[2]);
            argc--;
            argv++;
        } else {
            break;
        }
        argc--;
        argv++;
    }
    if (argc < 2 || !(speed >= PASS / MAX_SECONDS)) {
        printf("usage: a3dsr_flyby [-head] [-speed <m/s, at least %.2f>] [-wall] [-reverb] <output.wav> [sound.wav]\n",
               PASS / MAX_SECONDS);
        return 1;
    }
    int frames = (int)(PASS / speed * RATE) / STEP * STEP;

    a3_buffer sound = { buzz, RATE / 50, RATE, 1 };
    a3_wav wav = { 0 };
    if (argc > 2) {
        size_t size = 0;
        void *data = read_file(argv[2], &size);
        if (!data || !a3_wav_load(&wav, data, size, A3_WAV_MONO)) {
            printf("%s: %s\n", argv[2], data ? wav.error : "cannot read");
            free(data);
            return 1;
        }
        free(data);
        sound = wav.buffer;
    } else {
        make_buzz();
    }

    static a3_source sources[1];
    static a3_voice voices[1];
    a3_context ctx;
    a3_init(&ctx, RATE, sources, voices, 1);
    a3_source *source = &sources[0];
    a3_source_init(source);
    source->buffer = &sound;
    source->looping = 1;
    source->reference_distance = 2.0f; /* full volume up to 2 m, half at 4 m, a fifteenth at 30 m */
    source->play_count = 1;
    if (head) source->head_cues = A3_HEAD_ALL;
    source->velocity = a3_vec3_make(speed, 0.0f, 0.0f);
    static float hall_memory[80000];
    a3_reverb hall;
    if (reverb && a3_reverb_init(&hall, RATE, 2.0f, hall_memory, 80000)) {
        hall.decay = 2.5f;
        ctx.reverb = &hall;
        source->reverb_send = 0.4f;
    }

    float pitch[8];
    for (int done = 0; done < frames; done += STEP) {
        float x = -PASS / 2.0f + speed * (float)done / (float)RATE;
        source->position = a3_vec3_make(x, 0.0f, -2.0f);
        if (wall) source->occlusion = fminf(fmaxf((7.0f - fabsf(x)) / 2.0f, 0.0f), 1.0f); /* the wall: -5 to 5 m */
        a3_mix_s16(&ctx, output + done * 2, STEP);
        pitch[done * 8 / frames] = (float)voices[0].step_target / 4294967296.0f * (float)RATE / (float)sound.sample_rate;
    }

    /* the loudness and pitch of each eighth of the pass, to see and hear it go by */
    for (int part = 0; part < 8; part++) {
        double left = 0, right = 0;
        int from = part * frames / 8, to = (part + 1) * frames / 8;
        for (int i = from; i < to; i++) {
            left += (double)output[i * 2] * output[i * 2];
            right += (double)output[i * 2 + 1] * output[i * 2 + 1];
        }
        printf("%4.1f s: left %6.0f, right %6.0f (RMS), pitch x%.3f\n", (double)from / RATE,
               sqrt(left / (to - from)), sqrt(right / (to - from)), pitch[part]);
    }

    int ok = write_file(argv[1], output, (uint32_t)frames);
    printf(ok ? "wrote %s\n" : "cannot write %s\n", argv[1]);
    a3_wav_free(&wav);
    return ok ? 0 : 1;
}
