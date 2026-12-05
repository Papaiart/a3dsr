/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: BSD-2-Clause (see LICENSE)
 */
/*
 * A sound flying past the listener, rendered to a WAV file.
 *
 *   a3dsr_flyby [-head] <output.wav> [sound.wav]
 *
 * The source passes from 30 m on the left to 30 m on the right, 2 m in front of the listener, in 8 seconds, at
 * 48 kHz. Like a game, it moves the source every 10 ms and mixes 10 ms of sound at a time. The sound is a
 * generated engine-like buzz, or any WAV file (loaded as mono, looped; at 48 kHz, since this version does not
 * resample yet). With -head it is placed by the head cues (interaural delay and head shadow) instead of panning:
 * listen with headphones.
 */
#include "a3dsr.h"
#include "a3dsr_wav.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#define RATE 48000
#define SECONDS 8
#define STEP (RATE / 100) /* 10 ms */

static int16_t buzz[RATE / 50]; /* 50 Hz: whole periods loop without a click */
static int16_t output[RATE * SECONDS * 2];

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
    int head = argc > 1 && strcmp(argv[1], "-head") == 0;
    if (head) {
        argc--;
        argv++;
    }
    if (argc < 2) {
        printf("usage: a3dsr_flyby [-head] <output.wav> [sound.wav]\n");
        return 1;
    }

    a3_buffer sound = { buzz, RATE / 50, RATE };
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
        if (wav.sample_rate != RATE)
            printf("note: %s is %u Hz, played at %d Hz (no resampling yet)\n", argv[2], wav.sample_rate, RATE);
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

    for (int done = 0; done < RATE * SECONDS; done += STEP) {
        float t = (float)done / (float)(RATE * SECONDS);
        source->position = a3_vec3_make(-30.0f + 60.0f * t, 0.0f, -2.0f);
        a3_mix_s16(&ctx, output + done * 2, STEP);
    }

    /* the loudness of each second, left and right, to see it pass */
    for (int second = 0; second < SECONDS; second++) {
        double left = 0, right = 0;
        for (int i = second * RATE; i < (second + 1) * RATE; i++) {
            left += (double)output[i * 2] * output[i * 2];
            right += (double)output[i * 2 + 1] * output[i * 2 + 1];
        }
        printf("second %d: left %6.0f, right %6.0f (RMS)\n", second, sqrt(left / RATE), sqrt(right / RATE));
    }

    int ok = write_file(argv[1], output, RATE * SECONDS);
    printf(ok ? "wrote %s\n" : "cannot write %s\n", argv[1]);
    a3_wav_free(&wav);
    return ok ? 0 : 1;
}
