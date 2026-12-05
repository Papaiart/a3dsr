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
 *
 * Head cues (a3_source.head_cues), for headphones: instead of panning, both ears get the sound at the same gain
 * and the spherical head model places it:
 * - A3_HEAD_ITD: the ear away from the sound hears it later, by Woodworth's formula
 *   (head_radius / speed_of_sound) * (theta + sin theta), theta the angle off straight ahead (asin |pan|): about
 *   0.66 ms (31.5 frames at 48 kHz) for a sound at the side. The delay is read from the source's own buffer
 *   between two frames (linear interpolation), so it needs no delay line, and it slides with the gain ramp.
 * - A3_HEAD_SHADOW: each ear hears the sound through Brown and Duda's head shadow filter, a shelf that keeps the
 *   low frequencies and scales the high ones by alpha = 1.05 + 0.95 cos(1.2 theta), theta the angle between the
 *   sound and the ear: 2 (+6 dB) facing it, 0.756 from straight ahead, 0.1 (-20 dB) at 150 degrees. A sound
 *   behind also loses up to half its high frequencies in both ears (A3_REAR_SHADOW), the pinna's part.
 * Without head cues (0, the default) a source is panned with equal power, for speakers.
 */

#include <stdint.h>

#define A3_BLOCK_FRAMES 256 /* frames mixed at a time into the context's accumulator */
#define A3_MAX_DELAY_FRAMES 64 /* the longest interaural delay: 31.5 frames at 48 kHz with the default head */
/* A non-looping source with head cues finishes this many frames after its last one, so the delayed ear and the
   filters play out. */
#define A3_HEAD_TAIL_FRAMES (A3_MAX_DELAY_FRAMES + 2)
#define A3_REAR_SHADOW 0.5f /* the high frequencies a sound right behind loses, on top of the head shadow */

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

/* head_cues: what the spherical head model adds (see the top of this file); 0 = equal-power panning */
enum { A3_HEAD_ITD = 1, A3_HEAD_SHADOW = 2, A3_HEAD_ALL = 3 };

typedef struct {
    const a3_buffer *buffer; /* NULL: silent */
    a3_vec3 position;
    float gain;              /* 1 = as recorded */
    a3_distance_model distance_model;
    float reference_distance; /* full gain up to here; must be > 0 */
    float max_distance;       /* no more fading past here; must be >= reference_distance */
    float rolloff;
    /* The size of the source: within this distance it surrounds the listener, its direction fading to the
       centre as distance / radius (pan, head cues and all), so a sound passing through the head does not jump
       from one ear to the other. 0 (the default) is a point. */
    float radius;
    uint8_t head_cues;        /* A3_HEAD_ITD | A3_HEAD_SHADOW, for headphones; 0 = equal-power panning */
    uint8_t looping;          /* 1: start again from the first frame after the last */
    /* 0 = stopped. Any other value plays the buffer; changing it to another non-zero value (add one) starts it
       again from the first frame. */
    uint32_t play_count;
} a3_source;

/* What a voice ramps when it changes: the gain of each ear, the delay of each ear (frames) and the head shadow
   of each ear (alpha, the gain of the high frequencies). */
enum {
    A3_PARAM_GAIN_LEFT, A3_PARAM_GAIN_RIGHT, A3_PARAM_DELAY_LEFT, A3_PARAM_DELAY_RIGHT,
    A3_PARAM_SHADOW_LEFT, A3_PARAM_SHADOW_RIGHT, A3_PARAM_COUNT
};

/* The mixer's state for one source. Zero it once (a3_init does); after that only the mixer writes it. */
typedef struct {
    uint32_t play_count; /* the source's play_count this voice is playing; 0 = none */
    uint32_t cursor;     /* the next frame of the buffer (past its end in a head-cue tail) */
    uint8_t finished;    /* a non-looping buffer has played to its end */
    uint8_t started;     /* the parameters have been set: the next change ramps to its new values */
    uint8_t wrapped;     /* a looping buffer has gone round: the delayed ear reads its end, not silence */
    uint8_t head_cues;   /* the source's head_cues at the last mix call */
    /* the ramp: from start to target over ctx->ramp_frames frames, done frames of it so far */
    float start[A3_PARAM_COUNT], target[A3_PARAM_COUNT];
    uint32_t ramp_done;
    float filter[4];     /* the head shadow filters: last input and output, left, then right */
} a3_voice;

typedef struct {
    a3_vec3 position;
    a3_vec3 forward, up; /* need not be unit length; right is forward x up */
    float gain;          /* the master gain, 1 = as it is */
    float head_radius;   /* metres, for the head cues; a3_init sets 0.0875 */
} a3_listener;

typedef struct {
    uint32_t sample_rate;
    /* How many frames a change of gain takes to slide to its new value, so moving sources do not click
       (zipper noise). a3_init sets sample_rate / 200 (5 ms); 0 or 1 jumps at once. */
    uint32_t ramp_frames;
    float speed_of_sound; /* metres per second; a3_init sets 343 */
    a3_listener listener;
    a3_source *sources;
    a3_voice *voices;
    int source_count;
    float mix[A3_BLOCK_FRAMES * 2]; /* the accumulator, interleaved left, right */
    float window[A3_HEAD_TAIL_FRAMES + A3_BLOCK_FRAMES]; /* a head-cue voice's samples, with the frames before */
} a3_context;

/* Sets up a context for output at sample_rate, mixing source_count sources with their voices (both arrays the
   caller's, source_count long). Zeroes the voices; the sources are left as they are. The listener starts at
   the origin, looking down -Z, gain 1, with a head of radius 0.0875 m; sound travels at 343 m/s. */
void a3_init(a3_context *ctx, uint32_t sample_rate, a3_source *sources, a3_voice *voices, int source_count);

/* A stopped source with gain 1, the inverse model with reference 1, max 1000 and rolloff 1, at the origin: a
   point, panned with equal power. */
void a3_source_init(a3_source *source);

/* Mixes frames frames of every source into out: frames * 2 samples, interleaved left, right. The float output
   is not clipped (1.0 = full scale); the 16-bit one is rounded and clipped. Parameters are read once per call,
   so update the sources between calls. */
void a3_mix_float(a3_context *ctx, float *out, int frames);
void a3_mix_s16(a3_context *ctx, int16_t *out, int frames);

/* 1 once source i, not looping, has played to its last frame (until it is started again); with head cues,
   A3_HEAD_TAIL_FRAMES later. */
int a3_voice_finished(const a3_context *ctx, int i);

/* The gain of the source's distance model at a distance from the listener. */
float a3_distance_gain(const a3_source *source, float distance);

/* Equal-power panning: pan -1 is all left, 0 centre (both sqrt(1/2)), 1 all right; left^2 + right^2 = 1. */
void a3_pan_gains(float pan, float *left, float *right);

/* Where a point is, left to right, as heard by the listener: the cosine between the direction to it and the
   listener's right, from -1 to 1. 0 straight ahead, behind, above, or at the listener's own position. */
float a3_listener_pan(const a3_listener *listener, a3_vec3 point);

/* The interaural delay, in frames, of a sound at this pan (as from a3_listener_pan), by Woodworth's formula
   for the listener's head; at most A3_MAX_DELAY_FRAMES. */
float a3_itd_frames(const a3_context *ctx, float pan);

/* Brown and Duda's head shadow: the gain of the high frequencies at an ear, for a sound whose direction makes
   an angle with the ear's axis (pointing out of that ear) of cosine ear_cosine: 1.05 + 0.95 cos(1.2 theta). */
float a3_shadow_gain(float ear_cosine);

a3_vec3 a3_vec3_make(float x, float y, float z);

#endif
