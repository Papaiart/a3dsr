/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * Tests for the WAV loader and header writer: files put together byte by byte in every sample format it reads,
 * stereo kept and mixed down, chunks in any order with padding, a data chunk cut short, the files it refuses,
 * and a written header read back.
 *
 *   test_wav <output folder>
 *
 * The expected samples are worked out by hand from the conversion rules in a3dsr_wav.h; the output folder
 * receives a written file (wav_roundtrip.wav).
 */
#include "test_util.h"

static uint8_t file[4096];
static size_t file_size;

static void put(const void *bytes, size_t n) { memcpy(file + file_size, bytes, n); file_size += n; }
static void put16(uint32_t v) { uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; put(b, 2); }
static void put32(uint32_t v) { put16(v & 0xFFFF); put16(v >> 16); }
static void put_float(float f) { uint32_t u; memcpy(&u, &f, 4); put32(u); }

/* A RIFF header (its size patched by finish_file), then chunks. */
static void start_file(void)
{
    file_size = 0;
    put("RIFF", 4);
    put32(0);
    put("WAVE", 4);
}
static void finish_file(void)
{
    uint32_t riff = (uint32_t)file_size - 8;
    for (int i = 0; i < 4; i++) file[4 + i] = (uint8_t)(riff >> (8 * i));
}
static void put_fmt(int format, int channels, uint32_t rate, int bits)
{
    put("fmt ", 4);
    put32(16);
    put16((uint32_t)format);
    put16((uint32_t)channels);
    put32(rate);
    put32(rate * (uint32_t)(channels * bits / 8));
    put16((uint32_t)(channels * bits / 8));
    put16((uint32_t)bits);
}
static void put_data_header(uint32_t size) { put("data", 4); put32(size); }

static a3_wav wav;

static int load(int flags) { return a3_wav_load(&wav, file, file_size, flags); }

static void expect_samples(const int16_t *expected, int count, int line)
{
    if (!wav.samples || (int)wav.frame_count * wav.channels != count) {
        check(0, __FILE__, line, "%u frames of %d channels, expected %d samples", wav.frame_count, wav.channels,
              count);
        return;
    }
    for (int i = 0; i < count; i++)
        if (wav.samples[i] != expected[i]) {
            check(0, __FILE__, line, "sample %d: %d, expected %d", i, wav.samples[i], expected[i]);
            return;
        }
    check(1, __FILE__, line, "");
}
#define EXPECT_SAMPLES(...)                                                                                     \
    do {                                                                                                        \
        static const int16_t expected[] = { __VA_ARGS__ };                                                      \
        expect_samples(expected, (int)(sizeof expected / sizeof expected[0]), __LINE__);                        \
    } while (0)

static void expect_refused(const char *what, int line)
{
    int ok = load(0);
    check(!ok && wav.error && !wav.samples && wav.frame_count == 0, __FILE__, line, "%s: refused (%s)", what,
          wav.error ? wav.error : "accepted");
}
#define EXPECT_REFUSED(what) expect_refused(what, __LINE__)

static void test_formats(void)
{
    /* 16-bit mono, as it is. */
    start_file();
    put_fmt(1, 1, 22050, 16);
    put_data_header(10);
    put16(0); put16(1); put16(0xFFFF); put16(32767); put16(0x8000);
    finish_file();
    CHECK(load(0) && !wav.error, "16-bit mono loads: %s", wav.error ? wav.error : "");
    CHECK(wav.frame_count == 5 && wav.channels == 1 && wav.sample_rate == 22050, "16-bit mono: %u frames, %d ch",
          wav.frame_count, wav.channels);
    EXPECT_SAMPLES(0, 1, -1, 32767, -32768);
    CHECK(wav.buffer.samples == wav.samples && wav.buffer.frame_count == 5 && wav.buffer.sample_rate == 22050,
          "the mono a3_buffer is filled in");
    a3_wav_free(&wav);
    CHECK(!wav.samples && wav.frame_count == 0, "a3_wav_free clears it");

    /* 8-bit is unsigned, 128 silent: (b - 128) * 256. */
    start_file();
    put_fmt(1, 1, 8000, 8);
    put_data_header(4);
    put("\x80\x00\xFF\x81", 4);
    finish_file();
    CHECK(load(0), "8-bit loads");
    EXPECT_SAMPLES(0, -32768, 32512, 256);
    a3_wav_free(&wav);

    /* 24-bit keeps the top 16 bits: 0x123456 -> 0x1234 = 4660, -1 -> -1, 0x800000 -> -32768, 0x7FFFFF -> 32767. */
    start_file();
    put_fmt(1, 1, 48000, 24);
    put_data_header(12);
    put("\x56\x34\x12" "\xFF\xFF\xFF" "\x00\x00\x80" "\xFF\xFF\x7F", 12);
    finish_file();
    CHECK(load(0), "24-bit loads");
    EXPECT_SAMPLES(4660, -1, -32768, 32767);
    a3_wav_free(&wav);

    /* 32-bit integers: the top 16 bits again. */
    start_file();
    put_fmt(1, 1, 48000, 32);
    put_data_header(12);
    put32(0x7FFFFFFF); put32(0x00010000); put32(0xFFFF0000);
    finish_file();
    CHECK(load(0), "32-bit loads");
    EXPECT_SAMPLES(32767, 1, -1);
    a3_wav_free(&wav);

    /* Float: f * 32768, rounded half up, clipped; NaN is silence.
       0.5 -> 16384; -1 -> -32768; 1 -> 32768 clipped to 32767; 2 -> 32767; -3 -> -32768;
       0.25 / 32768 -> 0.25 -> 0; 1.5 / 32768 -> 1.5 -> 2; -1.5 / 32768 -> -1.5 -> -1. */
    start_file();
    put_fmt(3, 1, 44100, 32);
    put_data_header(9 * 4);
    put_float(0.5f); put_float(-1.0f); put_float(1.0f); put_float(2.0f); put_float(-3.0f);
    put_float(0.25f / 32768.0f); put_float(1.5f / 32768.0f); put_float(-1.5f / 32768.0f);
    put32(0x7FC00000); /* NaN */
    finish_file();
    CHECK(load(0), "float loads");
    EXPECT_SAMPLES(16384, -32768, 32767, 32767, -32768, 0, 2, -1, 0);
    a3_wav_free(&wav);
}

static void put_stereo(void)
{
    start_file();
    put_fmt(1, 2, 48000, 16);
    put_data_header(5 * 4);
    put16(100); put16(200);
    put16(0xFFFF); put16(0xFFFE);   /* -1, -2 */
    put16(32767); put16(32767);
    put16(0x8000); put16(0x8000);   /* -32768 twice */
    put16(1); put16(0xFFFE);        /* 1, -2 */
    finish_file();
}

static void test_stereo(void)
{
    put_stereo();
    CHECK(load(0), "stereo loads");
    CHECK(wav.channels == 2 && wav.frame_count == 5, "stereo stays stereo: %d ch, %u frames", wav.channels,
          wav.frame_count);
    EXPECT_SAMPLES(100, 200, -1, -2, 32767, 32767, -32768, -32768, 1, -2);
    CHECK(wav.buffer.samples == wav.samples && wav.buffer.frame_count == 5 && wav.buffer.channels == 2,
          "a stereo a3_buffer: %u frames, %d ch", wav.buffer.frame_count, wav.buffer.channels);
    a3_wav_free(&wav);

    /* Mixed down: the mean, rounded down: 150; -3 / 2 = -1.5 -> -2; 32767; -32768; -1 / 2 = -0.5 -> -1. */
    put_stereo();
    CHECK(load(A3_WAV_MONO), "stereo loads as mono");
    CHECK(wav.channels == 1 && wav.frame_count == 5 && wav.buffer.samples == wav.samples && wav.buffer.channels == 1,
          "mixed down to mono");
    EXPECT_SAMPLES(150, -2, 32767, -32768, -1);
    a3_wav_free(&wav);

    /* WAVE_FORMAT_EXTENSIBLE with float stereo: the sub-format GUID starts with 3. */
    start_file();
    put("fmt ", 4);
    put32(40);
    put16(0xFFFE); put16(2); put32(48000); put32(48000 * 8); put16(8); put16(32);
    put16(22); put16(32); put32(3); /* cbSize, valid bits, channel mask */
    put("\x03\x00\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 16);
    put_data_header(16);
    put_float(0.25f); put_float(-0.25f); put_float(0.0f); put_float(1.0f);
    finish_file();
    CHECK(load(0), "extensible float loads: %s", wav.error ? wav.error : "");
    EXPECT_SAMPLES(8192, -8192, 0, 32767);
    a3_wav_free(&wav);
}

static void test_layout(void)
{
    /* Chunks before fmt, one with an odd size and its pad byte, and data before fmt. */
    start_file();
    put("LIST", 4);
    put32(3);
    put("abc\0", 4); /* 3 bytes and a pad */
    put_data_header(4);
    put16(7); put16(0xFFF9); /* 7, -7 */
    put_fmt(1, 1, 16000, 16);
    finish_file();
    CHECK(load(0), "chunks in any order load: %s", wav.error ? wav.error : "");
    CHECK(wav.frame_count == 2 && wav.sample_rate == 16000, "data before fmt: %u frames", wav.frame_count);
    EXPECT_SAMPLES(7, -7);
    a3_wav_free(&wav);

    /* A data chunk that claims 1000 bytes with 5 in the file: cut to the 2 whole frames there. */
    start_file();
    put_fmt(1, 1, 16000, 16);
    put_data_header(1000);
    put16(11); put16(22); put("\x01", 1);
    finish_file();
    CHECK(load(0), "a data chunk past the end loads");
    CHECK(wav.frame_count == 2, "cut to the end of the file: %u frames", wav.frame_count);
    EXPECT_SAMPLES(11, 22);
    a3_wav_free(&wav);

    /* Empty data: loads, with nothing to play. */
    start_file();
    put_fmt(1, 1, 16000, 16);
    put_data_header(0);
    finish_file();
    CHECK(load(0) && wav.frame_count == 0 && !wav.samples, "empty data loads with no frames");
    a3_wav_free(&wav);
}

static void test_refused(void)
{
    start_file();
    finish_file();
    file[0] = 'X';
    EXPECT_REFUSED("not RIFF");
    file_size = 8;
    memcpy(file, "RIFF", 4);
    EXPECT_REFUSED("shorter than a RIFF header");

    start_file();
    put_data_header(2);
    put16(1);
    finish_file();
    EXPECT_REFUSED("no fmt chunk");

    start_file();
    put_fmt(1, 1, 8000, 16);
    finish_file();
    EXPECT_REFUSED("no data chunk");

    start_file();
    put_fmt(1, 3, 8000, 16);
    put_data_header(6);
    put16(1); put16(2); put16(3);
    finish_file();
    EXPECT_REFUSED("three channels");

    start_file();
    put_fmt(1, 1, 8000, 12);
    put_data_header(2);
    put16(1);
    finish_file();
    EXPECT_REFUSED("12-bit samples");

    start_file();
    put_fmt(2, 1, 8000, 16); /* ADPCM */
    put_data_header(2);
    put16(1);
    finish_file();
    EXPECT_REFUSED("ADPCM");

    start_file();
    put_fmt(3, 1, 8000, 16); /* 16-bit float */
    put_data_header(2);
    put16(1);
    finish_file();
    EXPECT_REFUSED("16-bit float");

    start_file();
    put_fmt(1, 1, 8000, 16);
    file[12 + 8 + 12] = 4; /* block align 4 for 16-bit mono */
    put_data_header(4);
    put32(1);
    finish_file();
    EXPECT_REFUSED("a wrong block align");

    start_file();
    put_fmt(1, 1, 0, 16);
    put_data_header(2);
    put16(1);
    finish_file();
    EXPECT_REFUSED("sample rate 0");

    start_file();
    put("fmt ", 4);
    put32(16);
    put16(1); put16(1); put32(8000); /* the chunk ends here, 8 of 16 bytes */
    finish_file();
    EXPECT_REFUSED("a fmt chunk cut short");

    start_file();
    put("fmt ", 4);
    put32(14);
    put16(1); put16(1); put32(8000); put32(16000); put16(2);
    put_data_header(2);
    put16(1);
    finish_file();
    EXPECT_REFUSED("a 14-byte fmt chunk");
}

static void test_header(const char *folder)
{
    uint8_t header[44];
    a3_wav_header(header, 2, 44100, 3);
    static const uint8_t expected[44] = {
        'R', 'I', 'F', 'F', 48, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,
        1, 0, 2, 0, 0x44, 0xAC, 0, 0, 0x10, 0xB1, 2, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 12, 0, 0, 0
    }; /* 44100 = 0xAC44; 44100 * 4 = 176400 = 0x2B110; 3 frames * 4 bytes = 12; 36 + 12 = 48 */
    CHECK(memcmp(header, expected, 44) == 0, "the header bytes");

    /* More than a WAV file can describe: the sizes stop at the last whole frame under 4 GiB, without wrapping. */
    uint8_t big[44];
    a3_wav_header(big, 2, 48000, 0xFFFFFFFFu);
    uint32_t big_data = (uint32_t)big[40] | (uint32_t)big[41] << 8 | (uint32_t)big[42] << 16 | (uint32_t)big[43] << 24;
    uint32_t big_riff = (uint32_t)big[4] | (uint32_t)big[5] << 8 | (uint32_t)big[6] << 16 | (uint32_t)big[7] << 24;
    CHECK(big_data == (0xFFFFFFFFu - 36u) / 4u * 4u && big_riff == big_data + 36u,
          "over 4 GiB: data %u, RIFF %u", big_data, big_riff);

    /* Written and read back. */
    static const int16_t samples[6] = { 0, -1, 32767, -32768, 1234, -4321 };
    file_size = 0;
    put(header, 44);
    for (int i = 0; i < 6; i++) put16((uint16_t)samples[i]);
    CHECK(load(0) && wav.channels == 2 && wav.frame_count == 3 && wav.sample_rate == 44100, "read back");
    expect_samples(samples, 6, __LINE__);
    a3_wav_free(&wav);
    CHECK(write_wav(folder, "wav_roundtrip.wav", samples, 2, 44100, 3), "writes wav_roundtrip.wav");
}

int main(int argc, char **argv)
{
    test_formats();
    test_stereo();
    test_layout();
    test_refused();
    test_header(argc > 1 ? argv[1] : ".");
    return finish("test_wav");
}
