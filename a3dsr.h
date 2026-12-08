/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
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
 * is split into calls: mixing 1000 frames at once gives the same bytes as mixing them 7 at a time. Nor on the
 * platform: the mixer has its own cos, asin, acos and pow (the C libraries' differ in their last bit), so it gives
 * the same bytes with MSVC, GCC and Clang, on x64, x86 and ARM, as long as float and double are IEEE single and
 * double evaluated at their own precision (not the x87), multiply-adds are not contracted into FMAs (a3dsr.c turns
 * that off itself; never build it with -ffast-math or /fp:fast), and the mixing thread does not flush denormals to
 * zero (FTZ / DAZ).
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
 *
 * Playback speed: a voice moves through its buffer by a step per output frame, (buffer rate / output rate) *
 * pitch * Doppler, held in 32.32 fixed point (exact, so a long sound never drifts) and clamped to
 * [A3_MIN_STEP, A3_MAX_STEP]. Each frame plays at its position, read linearly between two buffer frames, then
 * moves on by its step; a change of step slides with the ramp. A voice with a step of exactly 1, at a whole
 * frame and without head cues, is mixed the plain way, without reading between frames. With head cues the
 * delayed ear reads delay * step buffer frames back.
 *
 * Doppler, as in OpenAL: with u the unit direction from the source to the listener, the step is scaled by
 * (c - f * listener.velocity . u) / (c - f * source.velocity . u), c = speed_of_sound, f = doppler_factor. The
 * speeds along u are held at most c / f. Sources and listeners that do not move (velocity 0) get none.
 *
 * Muffling: a source can be heard through a one-pole low-pass filter, y = a x + (1 - a) y1, set by the gain it
 * leaves at A3_HF_REFERENCE (5 kHz), as in OpenAL's EFX: the product of the source's occlusion (occlusion_hf ^
 * occlusion) and the air between (air_hf_per_metre ^ distance). The filter's gain at DC is always 1; occlusion also
 * scales the whole sound by occlusion_gain ^ occlusion. A source that keeps all its high frequencies (the default)
 * does not run the filter. The coefficient slides with the ramp; when the filter switches on in the middle of a
 * sound, it starts from the frame it hears first, so it does not click.
 *
 * Stereo buffers (a3_buffer.channels 2) play their left channel on the left and their right on the right, faded
 * by distance, occlusion and air but not panned and without head cues: for music, ambience and UI sounds. A
 * relative source (a3_source.relative) is placed around the listener rather than in the world, so it follows
 * the listener; at (0, 0, 0) it plays in the middle of the head at full gain.
 *
 * Reverb: give the context an a3_reverb (ctx->reverb) and each source a reverb_send. Every voice sends its sound,
 * mono, into one bus, times source gain * listener gain * reverb_send (and its distance model with rolloff *
 * ctx->reverb_rolloff, by default none: in a room the reverb stays as loud wherever the source is, so far sounds
 * are mostly reverb). The send is taken before the head cues and the low-pass filter: occlusion blocks the direct
 * path, not the room. The bus goes through the reverb once per block and its stereo output is added to the mix:
 * - early reflections: A3_REVERB_TAPS taps of a delay line, from 4.3 to 31.3 ms (times the room size), each
 *   quieter than the last and panned to one side or the other;
 * - late reverb, from the last tap on: Jezar's Freeverb, 8 parallel comb filters with a low-pass in their
 *   feedback (the damping) and then 4 allpass filters, for each ear, the right ear's lines 23 frames longer
 *   (at 44.1 kHz) so the two are not the same. Each comb's feedback is 10^(-3 length / (decay * rate)), so the
 *   tail falls by 60 dB in `decay` seconds at low frequencies; the damping makes the high ones die sooner.
 * The reverb's memory is the caller's (a3_reverb_memory says how much), like everything else.
 *
 * Voice limit: with ctx->max_voices set, only that many voices are heard, the most important ones. A voice's
 * importance is its source's priority times how loud it would be: the larger of its gain before panning (source
 * gain * listener gain * distance model * occlusion) and its reverb send. Ties go to the lower source index; a
 * voice of importance 0 (silent) never takes a place. The choice is made again whenever an importance changes, a
 * source starts or stops, or the limit changes (at the start of a mix call), and at every A3_BLOCK_FRAMES-th frame
 * counted from a3_init (so a place a sound that ended leaves is taken again within a block). A voice that loses
 * its place fades out over the ramp; one that gets a place fades in, unless it has not played a frame yet. A voice
 * without a place is virtual: it is not mixed, but it moves through its buffer exactly as if it were (loops, pitch,
 * Doppler and all), so it comes back where it would be, and a one-shot ends when it would have. A voice fading out
 * is mixed until it is silent and does not count against the limit.
 *
 * Threads: the engine has none, but the voices of a block can be mixed on several of yours at once, with the same
 * bytes as on one (a3_mix_begin, a3_block_begin, a3_block_mix, a3_block_end_float / _s16 below). Each thread mixes a
 * range of voices with a worker (a3_worker, its scratch) of its own; the range that starts at voice 0 mixes straight
 * into the block, the others each voice into its own lane (ctx->lanes, the caller's), and the lanes are added in
 * voice order at the end of the block, so every sum is made in the same order as on one thread.
 */

#include <stddef.h>
#include <stdint.h>

#define A3_BLOCK_FRAMES 256 /* frames mixed at a time into the context's accumulator */
/* The longest interaural delay: 31.5 frames at 48 kHz with the default head, so a source at the side gets less
   than Woodworth's formula only above about 97 kHz (or with a head over about 18 cm in radius at 48 kHz). */
#define A3_MAX_DELAY_FRAMES 64
/* A non-looping source with head cues finishes this many frames after its last one, so the delayed ear and the
   filters play out. */
#define A3_HEAD_TAIL_FRAMES (A3_MAX_DELAY_FRAMES + 2)
#define A3_REAR_SHADOW 0.5f /* the high frequencies a sound right behind loses, on top of the head shadow */
#define A3_MIN_STEP (1.0 / 16.0) /* the slowest a voice plays through its buffer: four octaves down */
#define A3_MAX_STEP 4.0          /* the fastest: two octaves up */
#define A3_MAX_RAMP_FRAMES (1u << 20) /* the longest ramp: 21 s at 48 kHz; longer ones are held to it */
#define A3_HF_REFERENCE 5000.0f /* hertz: where the low-pass filter's gain is given, as in OpenAL's EFX */
#define A3_MIN_HF_GAIN 0.01f    /* the most the low-pass filter takes off at A3_HF_REFERENCE: -40 dB */
#define A3_REVERB_COMBS 8       /* the late reverb's parallel comb filters, for each ear */
#define A3_REVERB_ALLPASSES 4   /* and its allpass filters in series after them */
#define A3_REVERB_TAPS 6        /* the early reflections */
#define A3_MAX_VOICE_LIMIT 1024 /* the highest voice limit; a3_context.max_voices above it means none */
/* a worker's window: a block at the fastest step, the longest delay at the fastest step, and a frame either side */
#define A3_WINDOW_FRAMES ((A3_BLOCK_FRAMES + A3_MAX_DELAY_FRAMES) * 4 + 4)
/* A voice's lane, for mixing on several threads: its block, interleaved left, right, then its reverb send. */
#define A3_LANE_FLOATS (A3_BLOCK_FRAMES * 3)

typedef struct { float x, y, z; } a3_vec3;

/* 16-bit PCM at any sample rate: it is resampled to the context's (0 is taken as the context's). At most 2^31
   frames. */
typedef struct {
    const int16_t *samples;  /* frame_count * channels, interleaved left, right */
    uint32_t frame_count;
    uint32_t sample_rate;
    int channels;            /* 2: stereo; anything else (0 in a zeroed buffer): mono */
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
    /* Playback speed: 2 plays an octave up and twice as fast. 0 or below is taken as 1, so a zeroed source plays
       as recorded. a3_source_init sets 1. */
    float pitch;
    a3_vec3 velocity;         /* metres per second, for Doppler; 0 = still */
    /* How much is in the way, from 0 (nothing, the default) to 1 (as much as the context's occlusion_gain and
       occlusion_hf say); in between it scales both in decibels. The game works it out, say from a ray. */
    float occlusion;
    /* How much of the sound goes to the context's reverb: 0 (the default) none, 1 all of it. */
    float reverb_send;
    /* How much the voice limit favours this source: its importance is priority times its gain. 0, below 0 or NaN
       is taken as 1, so a zeroed source counts as any other; a3_source_init sets 1. */
    float priority;
    uint8_t head_cues;        /* A3_HEAD_ITD | A3_HEAD_SHADOW, for headphones; 0 = equal-power panning */
    uint8_t looping;          /* 1: start again from the first frame after the last */
    /* 1: position and velocity are around the listener, not in the world: x to its right, y up, -z ahead; the
       listener's own position, orientation and velocity do not count (its gain and head do). */
    uint8_t relative;
    /* 0 = stopped. Any other value plays the buffer; changing it to another non-zero value (add one) starts it
       again from the first frame. Both happen at once, without a ramp: a sound stopped in the middle, or a buffer
       that does not begin at 0, clicks. To stop quietly, set gain to 0, mix at least ramp_frames, then stop. */
    uint32_t play_count;
} a3_source;

/* What a voice ramps when it changes: the gain of each ear, the delay of each ear (frames), the head shadow
   of each ear (alpha, the gain of the high frequencies), the low-pass filter's coefficient (1 = open) and the gain
   of the reverb send. */
enum {
    A3_PARAM_GAIN_LEFT, A3_PARAM_GAIN_RIGHT, A3_PARAM_DELAY_LEFT, A3_PARAM_DELAY_RIGHT,
    A3_PARAM_SHADOW_LEFT, A3_PARAM_SHADOW_RIGHT, A3_PARAM_LOWPASS, A3_PARAM_SEND, A3_PARAM_COUNT
};

/* What the voice limit has made of a voice (a3_voice_state). */
enum {
    A3_VOICE_STOPPED, /* not playing: stopped, finished, or without a buffer */
    A3_VOICE_PLAYING, /* heard */
    A3_VOICE_FADING,  /* lost its place: still heard, fading out over the ramp */
    A3_VOICE_VIRTUAL  /* not heard, but moving through its buffer as if it were */
};

/* The mixer's state for one source. Zero it once (a3_init does); after that only the mixer writes it. */
typedef struct {
    uint32_t play_count; /* the source's play_count this voice is playing; 0 = none */
    /* where the next frame plays in the buffer, 32.32 fixed point (past its end in a head-cue tail) */
    uint64_t position;
    uint64_t step_start, step_target; /* the step per output frame, 32.32, ramping like the parameters */
    uint32_t tail;       /* head cues, not looping: frames played past the end of the buffer */
    uint8_t finished;    /* a non-looping buffer has played to its end */
    uint8_t started;     /* the parameters have been set: the next change ramps to its new values */
    uint8_t wrapped;     /* a looping buffer has gone round: the delayed ear reads its end, not silence */
    uint8_t head_cues;   /* the source's head_cues at the last mix call (0 for a stereo buffer) */
    uint8_t prime;       /* the low-pass filters start from the next frame they hear, not from their state */
    uint8_t state;       /* 0 playing, or A3_VOICE_FADING or A3_VOICE_VIRTUAL (zeroed: playing) */
    uint8_t chosen;      /* scratch for the voice limit's choice */
    /* the voice limit: the importance worked out at the last mix call, and the one the last choice was made on */
    float importance, chosen_importance;
    float asked[A3_PARAM_COUNT]; /* what the source asked for at the last mix call (target is 0 when fading) */
    uint8_t lane;        /* in this block: 1 mixed into its lane, 3 and sent to the reverb from it */
    /* the ramp: from start to target over ctx->ramp_frames frames, done frames of it so far */
    float start[A3_PARAM_COUNT], target[A3_PARAM_COUNT];
    uint32_t ramp_done;
    /* the head shadow filters' last input and output, left, then right; the low-pass filters' last output, left
       and right */
    float filter[6];
} a3_voice;

/*
 * A room's reverb (see the top of this file). Set it up with a3_reverb_init; the first four fields are the game's to
 * change between mix calls (gain and early_gain slide over a 5 ms ramp, decay and damping apply at once); the rest is
 * the reverb's own.
 */
typedef struct {
    float decay;      /* seconds for the late reverb to fall by 60 dB; a3_reverb_init sets 1.5 */
    float damping;    /* the low-pass in the combs' feedback, 0 (none) to 0.95; a3_reverb_init sets 0.2 */
    float gain;       /* the late reverb's level; a3_reverb_init sets 0.3 */
    float early_gain; /* the early reflections' level; a3_reverb_init sets 0.5 */

    uint32_t sample_rate, ramp_frames;
    /* the lines' lengths in frames: combs and allpasses for the left ear, then the right; the taps' delays */
    uint32_t comb_length[2][A3_REVERB_COMBS], allpass_length[2][A3_REVERB_ALLPASSES];
    uint32_t tap_delay[A3_REVERB_TAPS], early_length;
    float tap_left[A3_REVERB_TAPS], tap_right[A3_REVERB_TAPS]; /* each tap's gain in each ear */
    float comb_feedback[2][A3_REVERB_COMBS]; /* from decay, worked out at each a3_reverb_process */
    float *comb[2][A3_REVERB_COMBS], *allpass[2][A3_REVERB_ALLPASSES], *early; /* the lines, in the caller's memory */
    uint32_t comb_at[2][A3_REVERB_COMBS], allpass_at[2][A3_REVERB_ALLPASSES], early_at;
    float comb_store[2][A3_REVERB_COMBS]; /* the damping filters' last outputs */
    float gain_start, gain_target, early_start, early_target; /* the level ramp, like a voice's */
    uint32_t ramp_done;
    uint8_t started;
} a3_reverb;

typedef struct {
    a3_vec3 position;
    a3_vec3 forward, up; /* need not be unit length; right is forward x up */
    float gain;          /* the master gain, 1 = as it is */
    float head_radius;   /* metres, for the head cues; a3_init sets 0.0875 */
    a3_vec3 velocity;    /* metres per second, for Doppler; 0 = still */
} a3_listener;

/* Scratch for mixing the voices that read between frames: the buffer's samples around the block (a stereo buffer's
   right channel in the second half), and where each frame plays (and the frame after the last). One for each thread
   that mixes; the context has its own for a3_mix_float and a3_mix_s16. */
typedef struct {
    float window[A3_WINDOW_FRAMES * 2];
    uint64_t positions[A3_BLOCK_FRAMES + 1];
} a3_worker;

typedef struct {
    uint32_t sample_rate;
    /* How many frames a change of gain takes to slide to its new value, so moving sources do not click
       (zipper noise). a3_init sets sample_rate / 200 (5 ms); 0 or 1 jumps at once; at most
       A3_MAX_RAMP_FRAMES. */
    uint32_t ramp_frames;
    float speed_of_sound; /* metres per second; a3_init sets 343 */
    float doppler_factor; /* 1 = as physics has it, 0 = no Doppler; a3_init sets 1 */
    /* What a fully occluded source (occlusion 1) keeps: of its gain (a3_init sets 0.5, -6 dB), and on top of
       that, of its high frequencies at A3_HF_REFERENCE (a3_init sets 0.1, -20 dB). */
    float occlusion_gain, occlusion_hf;
    /* What a metre of air leaves of the high frequencies at A3_HF_REFERENCE, over the distance to a source (up to
       its max_distance): 1 = none (a3_init), 0.994 is OpenAL's (about 0.05 dB a metre). */
    float air_hf_per_metre;
    a3_reverb *reverb; /* NULL (a3_init): no reverb, and the sends cost nothing */
    /* How the reverb sends fade with distance: the source's own model with its rolloff times this. 0 (a3_init):
       not at all, as in a room. */
    float reverb_rolloff;
    /* The most voices heard at once, the most important (see the top of this file); 0 (a3_init) or more than
       A3_MAX_VOICE_LIMIT: every voice. */
    int max_voices;
    a3_listener listener;
    a3_source *sources;
    a3_voice *voices;
    int source_count;
    /* For mixing on several threads: source_count lanes of A3_LANE_FLOATS floats, the caller's (NULL: one thread). */
    float *lanes;
    float mix[A3_BLOCK_FRAMES * 2]; /* the accumulator, interleaved left, right */
    float send[A3_BLOCK_FRAMES];    /* the reverb bus, mono */
    a3_worker worker;               /* the scratch of a3_mix_float and a3_mix_s16 */
    int call_frames, call_done, block; /* the mix call in progress: its length, frames done, the block's frames */
    uint64_t frame;              /* frames mixed since a3_init: the voice limit chooses at every block's worth */
    int last_limit;              /* the limit the last choice was made with (0: none) */
    uint8_t reselect;            /* something has changed: choose again at the next mix call */
    int32_t heap[A3_MAX_VOICE_LIMIT]; /* scratch for the voice limit: the best voices so far */
} a3_context;

/* Sets up a context for output at sample_rate, mixing source_count sources with their voices (both arrays the
   caller's, source_count long). Zeroes the voices; the sources are left as they are. The listener starts at
   the origin, looking down -Z, gain 1, with a head of radius 0.0875 m, still; sound travels at 343 m/s, with
   a Doppler factor of 1; occlusion keeps 0.5 of the gain and 0.1 of the high frequencies; the air takes none;
   no reverb; no voice limit. */
void a3_init(a3_context *ctx, uint32_t sample_rate, a3_source *sources, a3_voice *voices, int source_count);

/* A stopped source with gain 1, pitch 1, priority 1, the inverse model with reference 1, max 1000 and rolloff 1, still
   at the origin of the world: a point, panned with equal power, not occluded. */
void a3_source_init(a3_source *source);

/* Mixes frames frames of every source into out: frames * 2 samples, interleaved left, right. The float output
   is not clipped (1.0 = full scale); the 16-bit one is rounded and clipped. Parameters are read once per call,
   so update the sources between calls. */
void a3_mix_float(a3_context *ctx, float *out, int frames);
void a3_mix_s16(a3_context *ctx, int16_t *out, int frames);

/*
 * The same, on several threads (see the top of this file), with the same bytes as a3_mix_float / a3_mix_s16:
 *
 *   a3_mix_begin(&ctx, frames);
 *   while (a3_block_begin(&ctx) > 0) {
 *       on each thread t, at the same time: a3_block_mix(&ctx, &workers[t], first[t], count[t]);
 *       when they are all done: a3_block_end_s16(&ctx, out);
 *   }
 *
 * a3_block_begin starts the next block and returns its frames (0 once the call is done). a3_block_mix mixes the
 * voices first to first + count - 1 with a worker of its own; the ranges must not overlap, and between them cover
 * every voice. The range that starts at 0 mixes straight into the block; the others into their voices' lanes
 * (ctx->lanes), which a3_block_end_* adds in voice order, so the sums come out as on one thread. It then runs the
 * reverb and writes the block to its place in out (the whole call's frames * 2 samples).
 */
void a3_mix_begin(a3_context *ctx, int frames);
int a3_block_begin(a3_context *ctx);
void a3_block_mix(a3_context *ctx, a3_worker *worker, int first, int count);
void a3_block_end_float(a3_context *ctx, float *out);
void a3_block_end_s16(a3_context *ctx, int16_t *out);

/* 1 once source i, not looping, has played to its last frame (until it is started again); with head cues,
   A3_HEAD_TAIL_FRAMES later. */
int a3_voice_finished(const a3_context *ctx, int i);

/* What the voice limit has made of voice i at the last mix call: A3_VOICE_STOPPED, A3_VOICE_PLAYING,
   A3_VOICE_FADING or A3_VOICE_VIRTUAL (a voice that has faded out is virtual). */
int a3_voice_state(const a3_context *ctx, int i);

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

/* How much faster the source sounds to the listener because of their motion (1 = no change), before the
   clamping of the step. */
float a3_doppler(const a3_context *ctx, const a3_source *source);

/* What the source keeps of its high frequencies at A3_HF_REFERENCE, from its occlusion and the air between it and
   the listener: 1 = all (the filter off), never below A3_MIN_HF_GAIN. */
float a3_source_hf_gain(const a3_context *ctx, const a3_source *source);

/* The coefficient a of the one-pole low-pass filter y = a x + (1 - a) y1 whose gain at A3_HF_REFERENCE (or at
   Nyquist, if that is lower) is hf_gain, at a sample rate: 1 for an hf_gain of 1 or more. */
float a3_lowpass_coefficient(uint32_t sample_rate, float hf_gain);

/* How many floats of memory a reverb needs at a sample rate for a room size: 1 is Freeverb's room (combs of 25 to
   37 ms, reflections up to 31.3 ms); 2 is twice as large. About 29 000 floats (117 KB) at 48 kHz for a room of 1.
   0 for a sample rate of 0 or a room not in (0, 64]. */
size_t a3_reverb_memory(uint32_t sample_rate, float room);

/* Sets up a reverb in the caller's memory (floats long, zeroed here) with the default settings. Returns 1, or 0 if
   the memory is too small, the rate is 0 or the room is not in (0, 64]. */
int a3_reverb_init(a3_reverb *reverb, uint32_t sample_rate, float room, float *memory, size_t floats);

/* Silences the reverb: empties its lines, so nothing more is heard of what went in before. */
void a3_reverb_clear(a3_reverb *reverb);

/* Runs frames of mono input through the reverb and adds its stereo output to out (frames * 2, interleaved). The
   mixer calls it once per block with the bus; call it yourself to use the reverb on its own. */
void a3_reverb_process(a3_reverb *reverb, const float *in, float *out, int frames);

a3_vec3 a3_vec3_make(float x, float y, float z);

#endif
