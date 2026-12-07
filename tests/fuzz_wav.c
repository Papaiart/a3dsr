/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Fuzzing the WAV loader: whatever the bytes, a3_wav_load must not read outside them, must not crash or leak, and
 * on success must give a buffer that fits what it says (and that the mixer can play).
 *
 * Built with -fsanitize=fuzzer (CMake: -DA3DSR_FUZZ=ON, Clang), it is a libFuzzer target:
 *
 *   a3dsr_fuzz_wav [corpus folder] [-max_total_time=60]
 *
 * Otherwise it is a test of its own (ctest runs it, with the sanitizers if they are on): it mutates a few valid
 * WAV files of every format the loader reads, in a fixed sequence, and feeds each to the loader. Given a file to
 * dump to, it writes each input there before trying it, so after a crash the file holds the one that crashed; given
 * files instead of a number, it tries each of them.
 *
 *   test_fuzz_wav [mutations [dump file]]
 *   test_fuzz_wav file.wav...
 */
#include "a3dsr_wav.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int check_one(const uint8_t *data, size_t size)
{
    for (int flags = 0; flags <= A3_WAV_MONO; flags++) {
        a3_wav wav;
        memset(&wav, 0xAB, sizeof wav);
        if (a3_wav_load(&wav, data, size, flags)) {
            /* what it says must fit: touch every sample, and play a little of it (an empty data chunk is an empty
               sound: no frames, no samples) */
            if (wav.error || (wav.frame_count > 0) != (wav.samples != NULL) || (wav.channels != 1 && wav.channels != 2) ||
                (flags && wav.channels != 1) || wav.buffer.samples != wav.samples ||
                wav.buffer.frame_count != wav.frame_count || wav.buffer.channels != wav.channels ||
                wav.sample_rate == 0) {
                fprintf(stderr, "a3_wav_load succeeded with a buffer that does not fit: %u frames, %d channels\n",
                        (unsigned)wav.frame_count, wav.channels);
                abort();
            }
            uint32_t sum = 0;
            for (size_t i = 0; i < (size_t)wav.frame_count * (size_t)wav.channels; i++) sum += (uint16_t)wav.samples[i];
            a3_context ctx;
            a3_source source;
            a3_voice voice;
            static int16_t out[300 * 2];
            a3_source_init(&source);
            source.buffer = &wav.buffer;
            source.position = a3_vec3_make(1.0f, 0.0f, -1.0f);
            source.pitch = 1.3f;
            source.play_count = 1;
            a3_init(&ctx, 48000, &source, &voice, 1);
            a3_mix_s16(&ctx, out, 300);
            a3_wav_free(&wav);
            if (sum == 0xFFFFFFFFu) return 1; /* keeps the sum */
        } else if (!wav.error || wav.samples) {
            fprintf(stderr, "a3_wav_load failed without an error, or kept its samples\n");
            abort();
        }
    }
    return 0;
}

#ifdef A3DSR_LIBFUZZER

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    check_one(data, size);
    return 0;
}

#else

static uint32_t seed = 1;
static uint32_t next_random(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

/* A valid WAV file: format 1 (PCM) or 3 (float), or extensible with either, then a junk chunk, then the data. */
static size_t make_wav(uint8_t *p, int format, int extensible, int channels, int bits, int frames)
{
    int block = channels * bits / 8, fmt_size = extensible ? 40 : 16;
    size_t at = 0;
    memcpy(p, "RIFF", 4);
    memcpy(p + 8, "WAVEfmt ", 8);
    put32(p + 16, (uint32_t)fmt_size);
    put16(p + 20, extensible ? 0xFFFEu : (uint32_t)format);
    put16(p + 22, (uint32_t)channels);
    put32(p + 24, 44100);
    put32(p + 28, 44100u * (uint32_t)block);
    put16(p + 32, (uint32_t)block);
    put16(p + 34, (uint32_t)bits);
    at = 36;
    if (extensible) {
        put16(p + at, 22);
        put16(p + at + 2, (uint32_t)bits);
        put32(p + at + 4, channels == 2 ? 3u : 4u);
        static const uint8_t guid_tail[14] = { 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
                                               0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 };
        put16(p + at + 8, (uint32_t)format);
        memcpy(p + at + 10, guid_tail, 14);
        at += 24;
    }
    memcpy(p + at, "junk", 4);
    put32(p + at + 4, 3);
    memset(p + at + 8, 0, 4); /* 3 bytes and the pad byte */
    at += 12;
    memcpy(p + at, "data", 4);
    put32(p + at + 4, (uint32_t)(frames * block));
    at += 8;
    for (int i = 0; i < frames * block; i++) p[at++] = (uint8_t)(i * 37 + 11);
    put32(p + 4, (uint32_t)(at - 8));
    return at;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !(argv[1][0] >= '0' && argv[1][0] <= '9')) { /* files: try each, as libFuzzer would */
        static uint8_t file[1 << 20];
        for (int i = 1; i < argc; i++) {
            FILE *f = fopen(argv[i], "rb");
            if (!f) continue;
            size_t size = fread(file, 1, sizeof file, f);
            fclose(f);
            uint8_t *exact = (uint8_t *)malloc(size ? size : 1);
            memcpy(exact, file, size);
            check_one(exact, size);
            free(exact);
            printf("%s: done\n", argv[i]);
        }
        return 0;
    }
    long mutations = argc > 1 ? atol(argv[1]) : 200000;
    const char *dump = argc > 2 ? argv[2] : NULL;
    static const int formats[][4] = { /* format, extensible, channels, bits */
        { 1, 0, 1, 8 }, { 1, 0, 2, 16 }, { 1, 0, 1, 24 }, { 1, 0, 2, 32 }, { 3, 0, 2, 32 },
        { 1, 1, 2, 24 }, { 3, 1, 1, 32 }, { 1, 0, 2, 8 },
    };
    enum { SEEDS = sizeof formats / sizeof formats[0] };
    static uint8_t seeds[SEEDS][400], buffer[600];
    size_t sizes[SEEDS];
    int checks = 0, failures = 0;
    for (int k = 0; k < SEEDS; k++) {
        sizes[k] = make_wav(seeds[k], formats[k][0], formats[k][1], formats[k][2], formats[k][3], 20);
        a3_wav wav;
        int ok = a3_wav_load(&wav, seeds[k], sizes[k], 0);
        checks++;
        if (!ok || wav.frame_count != 20 || wav.channels != formats[k][2]) {
            failures++;
            printf("FAIL seed %d (format %d, %d channels, %d bits) does not load: %s\n", k, formats[k][0],
                   formats[k][2], formats[k][3], ok ? "wrong size" : wav.error);
        }
        if (ok) a3_wav_free(&wav);
    }
    /* Mutations: flip bits, set bytes to edge values, write random 32-bit sizes at chunk-ish places, cut the end,
       duplicate a stretch. Each mutated file is copied to a buffer of exactly its size, so a read past its end is a
       read past the allocation (which the sanitizers catch). */
    for (long m = 0; m < mutations; m++) {
        int k = (int)(next_random() % SEEDS);
        size_t size = sizes[k];
        memcpy(buffer, seeds[k], size);
        int edits = 1 + (int)(next_random() % 4);
        for (int e = 0; e < edits && size > 0; e++) { /* a cut may leave nothing */
            size_t at = next_random() % size;
            switch (next_random() % 6) {
            case 0: buffer[at] ^= (uint8_t)(1u << (next_random() % 8)); break;
            case 1: buffer[at] = (uint8_t)(next_random() % 3 == 0 ? 0 : next_random() % 2 ? 0xFF : 0x80); break;
            case 2:
                if (at + 4 <= size) {
                    static const uint32_t edges[6] = { 0, 1, 0x7FFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFF8u, 3 };
                    put32(buffer + at, next_random() % 2 ? edges[next_random() % 6] : next_random() * 31u);
                }
                break;
            case 3: size = at; break;
            case 4:
                if (size + 16 <= sizeof buffer && at + 16 <= size) {
                    memmove(buffer + at + 16, buffer + at, size - at);
                    size += 16;
                }
                break;
            default: buffer[at] = (uint8_t)next_random(); break;
            }
        }
        uint8_t *exact = (uint8_t *)malloc(size ? size : 1);
        memcpy(exact, buffer, size);
        if (dump) { /* each input before it is tried, to find the one that fails */
            FILE *f = fopen(dump, "wb");
            if (f) {
                fwrite(exact, 1, size, f);
                fclose(f);
            }
        }
        check_one(exact, size);
        free(exact);
    }
    printf("test_fuzz_wav: %d seeds, %ld mutations, %d failed\n", checks, mutations, failures);
    return failures ? 1 : 0;
}

#endif
