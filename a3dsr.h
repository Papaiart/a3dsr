/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: BSD-2-Clause (see LICENSE)
 */
#ifndef A3DSR_H
#define A3DSR_H

/*
 * A3DSR mixes 3D sound sources into a stereo buffer that you own and hand to your platform's audio output however
 * it wants it. It allocates nothing, does no I/O, takes no locks and needs only the C standard library, so
 * a3_mix_float / a3_mix_s16 can run straight from an audio callback.
 *
 * - A source (a3_source) is what the game says: a sound, where it is, how loud, whether it loops, and when to
 *   start. The game writes sources and never touches the mixer's state.
 * - A voice (a3_voice) is what the mixer remembers about a source: how far it has played and the gain it is at.
 *   Only the mixer writes voices. Voice i belongs to source i.
 * - Coordinates are right-handed, as in R3DSR: +X right, +Y up, and a listener looks down -Z unless turned.
 *
 * The output depends only on the sounds and on the frames at which parameters change, never on how the mixing
 * is split into calls: mixing 1000 frames at once gives the same bytes as mixing them 7 at a time.
 */

#include <stdint.h>

#define A3_BLOCK_FRAMES 256 /* frames mixed at a time into the context's accumulator */

typedef struct { float x, y, z; } a3_vec3;

/* Mono 16-bit PCM. In this version its sample_rate must equal the context's: it is played one frame per output
   frame (resampling comes with Doppler). */
typedef struct {
    const int16_t *samples;
    uint32_t frame_count;
    uint32_t sample_rate;
} a3_buffer;

/*
 * How a source fades with distance d, as in OpenAL's clamped models: d is first clamped to
 * [reference_distance, max_distance], so a source is never louder than at its reference distance and stops
 * fading past max_distance.
 */
typedef enum {
    A3_DISTANCE_INVERSE,     /* ref / (ref + rolloff * (d - ref)): halves at twice ref with rolloff 1 (default) */
    A3_DISTANCE_LINEAR,      /* 1 - rolloff * (d - ref) / (max - ref), not below 0: silent at max with rolloff 1 */
    A3_DISTANCE_EXPONENTIAL, /* (d / ref) ^ -rolloff */
    A3_DISTANCE_NONE         /* 1 at every distance */
} a3_distance_model;

typedef struct {
    const a3_buffer *buffer; /* NULL: silent */
    a3_vec3 position;
    float gain;              /* 1 = as recorded */
    a3_distance_model distance_model;
    float reference_distance; /* full gain up to here; must be > 0 */
    float max_distance;       /* no more fading past here; must be >= reference_distance */
    float rolloff;
    uint8_t looping;          /* 1: start again from the first frame after the last */
    /* 0 = stopped. Any other value plays the buffer; changing it to another non-zero value (add one) starts it
       again from the first frame. */
    uint32_t play_count;
} a3_source;

/* The mixer's state for one source. Zero it once (a3_init does); after that only the mixer writes it. */
typedef struct {
    uint32_t play_count; /* the source's play_count this voice is playing; 0 = none */
    uint32_t cursor;     /* the next frame of the buffer */
    uint8_t finished;    /* a non-looping buffer has played to its end */
    uint8_t started;     /* a gain has been set: the next change ramps to its new value */
    /* the gain ramp: from start to target over ctx->ramp_frames frames, done frames of it so far */
    float start_left, start_right, target_left, target_right;
    uint32_t ramp_done;
} a3_voice;

typedef struct {
    a3_vec3 position;
    a3_vec3 forward, up; /* need not be unit length; right is forward x up */
    float gain;          /* the master gain, 1 = as it is */
} a3_listener;

typedef struct {
    uint32_t sample_rate;
    /* How many frames a change of gain takes to slide to its new value, so moving sources do not click
       (zipper noise). a3_init sets sample_rate / 200 (5 ms); 0 or 1 jumps at once. */
    uint32_t ramp_frames;
    a3_listener listener;
    a3_source *sources;
    a3_voice *voices;
    int source_count;
    float mix[A3_BLOCK_FRAMES * 2]; /* the accumulator, interleaved left, right */
} a3_context;

/* Sets up a context for output at sample_rate, mixing source_count sources with their voices (both arrays the
   caller's, source_count long). Zeroes the voices; the sources are left as they are. The listener starts at
   the origin, looking down -Z, gain 1. */
void a3_init(a3_context *ctx, uint32_t sample_rate, a3_source *sources, a3_voice *voices, int source_count);

/* A stopped source with gain 1, the inverse model with reference 1, max 1000 and rolloff 1, at the origin. */
void a3_source_init(a3_source *source);

/* Mixes frames frames of every source into out: frames * 2 samples, interleaved left, right. The float output
   is not clipped (1.0 = full scale); the 16-bit one is rounded and clipped. Parameters are read once per call,
   so update the sources between calls. */
void a3_mix_float(a3_context *ctx, float *out, int frames);
void a3_mix_s16(a3_context *ctx, int16_t *out, int frames);

/* 1 once source i, not looping, has played to its last frame (until it is started again). */
int a3_voice_finished(const a3_context *ctx, int i);

/* The gain of the source's distance model at a distance from the listener. */
float a3_distance_gain(const a3_source *source, float distance);

/* Equal-power panning: pan -1 is all left, 0 centre (both sqrt(1/2)), 1 all right; left^2 + right^2 = 1. */
void a3_pan_gains(float pan, float *left, float *right);

/* Where a point is, left to right, as heard by the listener: the cosine between the direction to it and the
   listener's right, from -1 to 1. 0 straight ahead, behind, above, or at the listener's own position. */
float a3_listener_pan(const a3_listener *listener, a3_vec3 point);

a3_vec3 a3_vec3_make(float x, float y, float z);

#endif
