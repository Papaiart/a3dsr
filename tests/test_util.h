/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
#ifndef A3DSR_TEST_UTIL_H
#define A3DSR_TEST_UTIL_H

/* Shared by the test programs: checks and WAV output. Header-only: each test is one program. */

#include "a3dsr.h"
#include "a3dsr_wav.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* for the helpers a test may not use (GCC and Clang warn about unused static functions) */
#if defined(__GNUC__)
#define TEST_UNUSED __attribute__((unused))
#else
#define TEST_UNUSED
#endif

static int checks, failures;

static void check(int ok, const char *file, int line, const char *format, ...)
{
    checks++;
    if (ok) return;
    failures++;
    va_list args;
    va_start(args, format);
    printf("FAIL %s:%d: ", file, line);
    vprintf(format, args);
    printf("\n");
    va_end(args);
}
#define CHECK(cond, ...) check((cond) != 0, __FILE__, __LINE__, __VA_ARGS__)

TEST_UNUSED static int close_to(float a, float b, float eps) { return fabsf(a - b) <= eps; }

static int finish(const char *name)
{
    printf("%s: %d checks, %d failed\n", name, checks, failures);
    return failures ? 1 : 0;
}

/* Writes interleaved 16-bit samples as a WAV file in folder; returns 1 on success. */
TEST_UNUSED static int write_wav(const char *folder, const char *name, const int16_t *samples, int channels,
                     uint32_t sample_rate, uint32_t frames)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *file = fopen(path, "wb");
    if (!file) return 0;
    uint8_t header[44];
    a3_wav_header(header, channels, sample_rate, frames);
    int ok = fwrite(header, 1, 44, file) == 44;
    for (uint32_t i = 0; ok && i < frames * (uint32_t)channels; i++) {
        uint8_t le[2] = { (uint8_t)((uint16_t)samples[i] & 0xFF), (uint8_t)((uint16_t)samples[i] >> 8) };
        ok = fwrite(le, 1, 2, file) == 2;
    }
    return fclose(file) == 0 && ok;
}

#endif
