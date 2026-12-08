/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
#ifndef A3DSR_WAV_H
#define A3DSR_WAV_H

/*
 * The WAV loader and header writer for A3DSR.
 *
 * - It parses a memory buffer: no file I/O, so data can come from fread(), a pak file or flash.
 * - It reads byte by byte: endian- and alignment-safe, and it never reads outside the buffer.
 * - It reads PCM 8, 16, 24 and 32 bit, IEEE float 32 and WAVE_FORMAT_EXTENSIBLE with either, mono or stereo,
 *   and converts every sample to int16 (float is scaled by 32768, rounded and clipped; 24 and 32 bit keep
 *   their top 16 bits). With A3_WAV_MONO, stereo is mixed down to mono: (left + right) / 2, rounded down.
 * - A data chunk that claims more bytes than the file holds is cut at the end of the file (many writers get its
 *   size wrong); a partial frame at the end is dropped.
 * - It allocates the samples through A3DSR_REALLOC / A3DSR_FREE (realloc / free by default; define both when
 *   compiling a3dsr_wav.c to use your own heap). The a3dsr.c core itself stays allocation-free.
 */

#include "a3dsr.h"
#include <stddef.h>
#include <stdint.h>

enum { A3_WAV_MONO = 1 }; /* flags for a3_wav_load */

typedef struct {
    int16_t *samples;     /* frame_count * channels, interleaved */
    uint32_t frame_count;
    uint32_t sample_rate;
    int channels;         /* 1 or 2 (always 1 with A3_WAV_MONO) */
    a3_buffer buffer;     /* the samples as an a3_buffer, ready to play */
    const char *error;    /* why loading failed; NULL on success */
} a3_wav;

/* Returns 1 and fills wav, or 0 with wav->error set and nothing allocated. A file of more than 2^31 frames (the
   most an a3_buffer holds) is refused. */
int a3_wav_load(a3_wav *wav, const void *data, size_t size, int flags);
void a3_wav_free(a3_wav *wav);

/* Writes the 44-byte header of a 16-bit PCM WAV file with frame_count frames into header; the samples follow it,
   little-endian. A WAV file can describe at most 4 GiB of samples: for more, the sizes written stop at the last
   whole frame that fits, so readers see the file up to there. */
void a3_wav_header(uint8_t header[44], int channels, uint32_t sample_rate, uint32_t frame_count);

#endif
