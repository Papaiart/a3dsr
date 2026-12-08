/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
#include "a3dsr_wav.h"
#include <math.h>
#include <string.h>

#ifndef A3DSR_REALLOC
#include <stdlib.h>
#define A3DSR_REALLOC(pointer, size) realloc(pointer, size)
#define A3DSR_FREE(pointer) free(pointer)
#endif

enum { FORMAT_PCM = 1, FORMAT_FLOAT = 3, FORMAT_EXTENSIBLE = 0xFFFE };

static uint32_t read16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t read32(const uint8_t *p) { return read16(p) | read16(p + 2) << 16; }
static int16_t s16(uint32_t low, uint32_t high) /* two little-endian bytes as a signed 16-bit value */
{
    int32_t v = (int32_t)(low | high << 8);
    return (int16_t)(v >= 32768 ? v - 65536 : v);
}

static void write16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void write32(uint8_t *p, uint32_t v) { write16(p, v & 0xFFFF); write16(p + 2, v >> 16); }

static int fail(a3_wav *wav, const char *error)
{
    memset(wav, 0, sizeof *wav);
    wav->error = error;
    return 0;
}

/* One sample at p, of the given format and size, as int16. */
static int16_t read_sample(const uint8_t *p, int format, int bits)
{
    if (format == FORMAT_FLOAT) {
        uint32_t u = read32(p);
        float f;
        memcpy(&f, &u, sizeof f);
        if (!(f == f)) return 0; /* NaN */
        float v = floorf(f * 32768.0f + 0.5f);
        return (int16_t)(v >= 32767.0f ? 32767 : v <= -32768.0f ? -32768 : (int)v);
    }
    switch (bits) {
    case 8: return (int16_t)(((int)p[0] - 128) * 256); /* unsigned, 128 = silence */
    case 16: return s16(p[0], p[1]);
    case 24: return s16(p[1], p[2]); /* the top 16 bits */
    default: return s16(p[2], p[3]);
    }
}

int a3_wav_load(a3_wav *wav, const void *data, size_t size, int flags)
{
    const uint8_t *bytes = (const uint8_t *)data;
    if (!bytes || size < 12 || memcmp(bytes, "RIFF", 4) != 0 || memcmp(bytes + 8, "WAVE", 4) != 0)
        return fail(wav, "not a RIFF WAVE file");

    const uint8_t *fmt = NULL, *samples = NULL;
    size_t fmt_size = 0, data_size = 0;
    size_t at = 12;
    while (size - at >= 8) {
        const uint8_t *chunk = bytes + at;
        size_t chunk_size = read32(chunk + 4), room = size - at - 8;
        if (memcmp(chunk, "fmt ", 4) == 0 && !fmt) {
            if (chunk_size > room) return fail(wav, "the fmt chunk runs past the end of the file");
            fmt = chunk + 8;
            fmt_size = chunk_size;
        } else if (memcmp(chunk, "data", 4) == 0 && !samples) {
            samples = chunk + 8;
            data_size = chunk_size < room ? chunk_size : room; /* cut at the end of the file */
        }
        if (chunk_size >= room) break;
        at += 8 + chunk_size + (chunk_size & 1); /* chunks are padded to an even size */
        if (at > size) break;
    }
    if (!fmt) return fail(wav, "no fmt chunk");
    if (!samples) return fail(wav, "no data chunk");
    if (fmt_size < 16) return fail(wav, "the fmt chunk is too short");

    int format = (int)read16(fmt), channels = (int)read16(fmt + 2), bits = (int)read16(fmt + 14);
    uint32_t sample_rate = read32(fmt + 4), block_align = read16(fmt + 12);
    if (format == FORMAT_EXTENSIBLE) {
        if (fmt_size < 40) return fail(wav, "the extensible fmt chunk is too short");
        format = (int)read16(fmt + 24); /* the first two bytes of the sub-format GUID */
    }
    if (format != FORMAT_PCM && format != FORMAT_FLOAT) return fail(wav, "not PCM or float samples");
    if (channels != 1 && channels != 2) return fail(wav, "not mono or stereo");
    if (format == FORMAT_PCM ? bits != 8 && bits != 16 && bits != 24 && bits != 32 : bits != 32)
        return fail(wav, "unsupported bits per sample");
    if (block_align != (uint32_t)(channels * bits / 8)) return fail(wav, "the block align does not match");
    if (sample_rate == 0) return fail(wav, "the sample rate is 0");

    int out_channels = (flags & A3_WAV_MONO) ? 1 : channels;
    if (data_size / block_align > ((size_t)1 << 31)) return fail(wav, "more than 2^31 frames");
    uint32_t frames = (uint32_t)(data_size / block_align);
    int16_t *out = NULL;
    if (frames > 0) {
        out = (int16_t *)A3DSR_REALLOC(NULL, (size_t)frames * (size_t)out_channels * sizeof(int16_t));
        if (!out) return fail(wav, "out of memory");
    }
    int bytes_per_sample = bits / 8;
    for (uint32_t f = 0; f < frames; f++) {
        const uint8_t *p = samples + (size_t)f * block_align;
        int16_t first = read_sample(p, format, bits);
        if (channels == 1) {
            out[f] = first;
        } else {
            int16_t second = read_sample(p + bytes_per_sample, format, bits);
            if (out_channels == 2) {
                out[f * 2] = first;
                out[f * 2 + 1] = second;
            } else {
                out[f] = (int16_t)(((int32_t)first + second + 65536) / 2 - 32768); /* the mean, rounded down */
            }
        }
    }

    memset(wav, 0, sizeof *wav);
    wav->samples = out;
    wav->frame_count = frames;
    wav->sample_rate = sample_rate;
    wav->channels = out_channels;
    wav->buffer.samples = out;
    wav->buffer.frame_count = frames;
    wav->buffer.sample_rate = sample_rate;
    wav->buffer.channels = out_channels;
    return 1;
}

void a3_wav_free(a3_wav *wav)
{
    if (wav->samples) A3DSR_FREE(wav->samples);
    memset(wav, 0, sizeof *wav);
}

void a3_wav_header(uint8_t header[44], int channels, uint32_t sample_rate, uint32_t frame_count)
{
    uint32_t block_align = (uint32_t)channels * 2;
    /* a WAV file describes at most 4 GiB: past that the sizes stop at the last whole frame that fits */
    uint64_t bytes = (uint64_t)frame_count * block_align, most = (0xFFFFFFFFu - 36u) / block_align * block_align;
    uint32_t data_size = (uint32_t)(bytes < most ? bytes : most);
    memcpy(header, "RIFF", 4);
    write32(header + 4, 36 + data_size);
    memcpy(header + 8, "WAVEfmt ", 8);
    write32(header + 16, 16);
    write16(header + 20, FORMAT_PCM);
    write16(header + 22, (uint32_t)channels);
    write32(header + 24, sample_rate);
    write32(header + 28, sample_rate * block_align);
    write16(header + 32, block_align);
    write16(header + 34, 16);
    memcpy(header + 36, "data", 4);
    write32(header + 40, data_size);
}
