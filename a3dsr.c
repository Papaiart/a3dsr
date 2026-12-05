/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: BSD-2-Clause (see LICENSE)
 */
#include "a3dsr.h"
#include <math.h>
#include <string.h>

#define QUARTER_PI 0.785398163397448f
#define S16_SCALE 32768.0f /* an int16 sample s is s / 32768: one at gain 1 comes back exactly */
#define SQRT_HALF 0.707106781186548f
#define HISTORY A3_HEAD_TAIL_FRAMES /* frames before the cursor in ctx->window: the longest delay, and one more */

a3_vec3 a3_vec3_make(float x, float y, float z)
{
    a3_vec3 v;
    v.x = x;
    v.y = y;
    v.z = z;
    return v;
}

static a3_vec3 sub(a3_vec3 a, a3_vec3 b) { return a3_vec3_make(a.x - b.x, a.y - b.y, a.z - b.z); }
static float dot(a3_vec3 a, a3_vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static a3_vec3 cross(a3_vec3 a, a3_vec3 b)
{
    return a3_vec3_make(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

void a3_init(a3_context *ctx, uint32_t sample_rate, a3_source *sources, a3_voice *voices, int source_count)
{
    memset(ctx, 0, sizeof *ctx);
    ctx->sample_rate = sample_rate;
    ctx->ramp_frames = sample_rate / 200;
    ctx->speed_of_sound = 343.0f;
    ctx->listener.forward = a3_vec3_make(0, 0, -1);
    ctx->listener.up = a3_vec3_make(0, 1, 0);
    ctx->listener.gain = 1.0f;
    ctx->listener.head_radius = 0.0875f;
    ctx->sources = sources;
    ctx->voices = voices;
    ctx->source_count = source_count;
    if (voices && source_count > 0) memset(voices, 0, sizeof *voices * (size_t)source_count);
}

void a3_source_init(a3_source *source)
{
    memset(source, 0, sizeof *source);
    source->gain = 1.0f;
    source->distance_model = A3_DISTANCE_INVERSE;
    source->reference_distance = 1.0f;
    source->max_distance = 1000.0f;
    source->rolloff = 1.0f;
}

float a3_distance_gain(const a3_source *source, float distance)
{
    float ref = source->reference_distance, max = source->max_distance;
    if (source->distance_model == A3_DISTANCE_NONE || !(ref > 0.0f)) return 1.0f;
    float d = distance;
    if (d > max) d = max;
    if (d < ref) d = ref;
    switch (source->distance_model) {
    case A3_DISTANCE_LINEAR: {
        if (!(max > ref)) return 1.0f;
        float gain = 1.0f - source->rolloff * (d - ref) / (max - ref);
        return gain > 0.0f ? gain : 0.0f;
    }
    case A3_DISTANCE_EXPONENTIAL:
        return powf(d / ref, -source->rolloff);
    default: /* A3_DISTANCE_INVERSE */
        return ref / (ref + source->rolloff * (d - ref));
    }
}

/* left = cos((pan + 1) pi/4), right = sin of the same = cos((1 - pan) pi/4): written that way, a source mirrored
   to the other side gets exactly the mirrored gains. */
void a3_pan_gains(float pan, float *left, float *right)
{
    if (pan < -1.0f) pan = -1.0f;
    if (pan > 1.0f) pan = 1.0f;
    float l = cosf((1.0f + pan) * QUARTER_PI), r = cosf((1.0f - pan) * QUARTER_PI);
    *left = l > 0.0f ? l : 0.0f; /* cos of pi/2 in float is a hair below 0 */
    *right = r > 0.0f ? r : 0.0f;
}

float a3_listener_pan(const a3_listener *listener, a3_vec3 point)
{
    a3_vec3 to = sub(point, listener->position), right = cross(listener->forward, listener->up);
    float lengths = sqrtf(dot(to, to) * dot(right, right));
    if (!(lengths > 0.0f)) return 0.0f;
    float pan = dot(to, right) / lengths;
    return pan < -1.0f ? -1.0f : pan > 1.0f ? 1.0f : pan;
}

int a3_voice_finished(const a3_context *ctx, int i)
{
    const a3_voice *voice = &ctx->voices[i];
    return voice->play_count != 0 && voice->play_count == ctx->sources[i].play_count && voice->finished;
}

float a3_itd_frames(const a3_context *ctx, float pan)
{
    float side = fabsf(pan) < 1.0f ? fabsf(pan) : 1.0f; /* sin theta */
    float frames = ctx->listener.head_radius / ctx->speed_of_sound * (asinf(side) + side) * (float)ctx->sample_rate;
    return frames < (float)A3_MAX_DELAY_FRAMES ? frames : (float)A3_MAX_DELAY_FRAMES;
}

float a3_shadow_gain(float ear_cosine)
{
    if (ear_cosine < -1.0f) ear_cosine = -1.0f;
    if (ear_cosine > 1.0f) ear_cosine = 1.0f;
    return 1.05f + 0.95f * cosf(1.2f * acosf(ear_cosine)); /* alpha_min 0.1 at theta_min 150 degrees */
}

/* Where the voice's ramp is now (the values of the last frame it mixed). */
static void current_params(const a3_context *ctx, const a3_voice *voice, float *params)
{
    if (voice->ramp_done >= ctx->ramp_frames) {
        memcpy(params, voice->target, sizeof voice->target);
        return;
    }
    float t = (float)voice->ramp_done * (1.0f / (float)ctx->ramp_frames); /* as the mixing works it out */
    for (int k = 0; k < A3_PARAM_COUNT; k++) params[k] = voice->start[k] + (voice->target[k] - voice->start[k]) * t;
}

/* What the source asks for now: the gains, delays and head shadows of both ears. */
static void source_params(const a3_context *ctx, const a3_source *source, float *params)
{
    const a3_listener *listener = &ctx->listener;
    a3_vec3 to = sub(source->position, listener->position);
    float distance = sqrtf(dot(to, to));
    float gain = source->gain * listener->gain * a3_distance_gain(source, distance);
    float pan = a3_listener_pan(listener, source->position), behind = 0.0f;
    if (source->head_cues & A3_HEAD_SHADOW) {
        float lengths = sqrtf(dot(to, to) * dot(listener->forward, listener->forward));
        float ahead = lengths > 0.0f ? dot(to, listener->forward) / lengths : 0.0f;
        behind = ahead < 0.0f ? (ahead < -1.0f ? 1.0f : -ahead) : 0.0f;
    }
    if (distance < source->radius) { /* inside the source: its direction fades to the centre */
        pan *= distance / source->radius;
        behind *= distance / source->radius;
    }
    params[A3_PARAM_DELAY_LEFT] = params[A3_PARAM_DELAY_RIGHT] = 0.0f;
    params[A3_PARAM_SHADOW_LEFT] = params[A3_PARAM_SHADOW_RIGHT] = 1.0f;
    if (!source->head_cues) {
        float left, right;
        a3_pan_gains(pan, &left, &right);
        params[A3_PARAM_GAIN_LEFT] = gain * left;
        params[A3_PARAM_GAIN_RIGHT] = gain * right;
        return;
    }
    params[A3_PARAM_GAIN_LEFT] = params[A3_PARAM_GAIN_RIGHT] = gain * SQRT_HALF; /* as loud as panned ahead */
    if (source->head_cues & A3_HEAD_ITD) {
        float delay = a3_itd_frames(ctx, pan);
        if (pan > 0.0f) params[A3_PARAM_DELAY_LEFT] = delay; /* on the right: the left ear hears it later */
        if (pan < 0.0f) params[A3_PARAM_DELAY_RIGHT] = delay;
    }
    if (source->head_cues & A3_HEAD_SHADOW) {
        float rear = 1.0f - A3_REAR_SHADOW * behind;
        params[A3_PARAM_SHADOW_LEFT] = a3_shadow_gain(-pan) * rear; /* the left ear's axis is -right */
        params[A3_PARAM_SHADOW_RIGHT] = a3_shadow_gain(pan) * rear;
    }
}

/* Once per mix call: (re)start, stop, and aim the ramp at what the source asks for now. */
static void prepare_voice(a3_context *ctx, int i)
{
    const a3_source *source = &ctx->sources[i];
    a3_voice *voice = &ctx->voices[i];
    if (source->play_count == 0 || !source->buffer || source->buffer->frame_count == 0) {
        memset(voice, 0, sizeof *voice);
        return;
    }
    if (voice->play_count != source->play_count) {
        memset(voice, 0, sizeof *voice);
        voice->play_count = source->play_count;
    }
    if (voice->finished) return;
    if ((source->head_cues & A3_HEAD_SHADOW) && !(voice->head_cues & A3_HEAD_SHADOW))
        memset(voice->filter, 0, sizeof voice->filter); /* the filters start from silence */
    voice->head_cues = source->head_cues;

    float params[A3_PARAM_COUNT];
    source_params(ctx, source, params);
    if (!voice->started) { /* a sound that starts now starts where it is: no ramp up from silence */
        voice->started = 1;
        memcpy(voice->start, params, sizeof params);
        memcpy(voice->target, params, sizeof params);
        voice->ramp_done = ctx->ramp_frames;
    } else if (memcmp(params, voice->target, sizeof params) != 0) {
        current_params(ctx, voice, voice->start);
        memcpy(voice->target, params, sizeof params);
        voice->ramp_done = 0;
    }
}

/* frames frames of the buffer from the voice's cursor, sliding the gains along their ramp. */
static void mix_ramped(const a3_context *ctx, a3_voice *voice, const int16_t *samples, float *mix, int frames)
{
    float inv_ramp = 1.0f / (float)ctx->ramp_frames;
    float start_left = voice->start[A3_PARAM_GAIN_LEFT], start_right = voice->start[A3_PARAM_GAIN_RIGHT];
    float delta_left = voice->target[A3_PARAM_GAIN_LEFT] - start_left;
    float delta_right = voice->target[A3_PARAM_GAIN_RIGHT] - start_right;
    for (int i = 0; i < frames; i++) {
        float t = (float)(voice->ramp_done + 1 + (uint32_t)i) * inv_ramp;
        float s = (float)samples[i] * (1.0f / S16_SCALE);
        mix[i * 2] += s * (start_left + delta_left * t);
        mix[i * 2 + 1] += s * (start_right + delta_right * t);
    }
    voice->ramp_done += (uint32_t)frames;
}

static void mix_constant(const int16_t *samples, float left, float right, float *mix, int frames)
{
    for (int i = 0; i < frames; i++) {
        float s = (float)samples[i] * (1.0f / S16_SCALE);
        mix[i * 2] += s * left;
        mix[i * 2 + 1] += s * right;
    }
}

/* Mixes frames (up to A3_BLOCK_FRAMES) of one panned voice into the accumulator, advancing, looping or finishing
   it. */
static void mix_panned(const a3_context *ctx, const a3_source *source, a3_voice *voice, float *mix, int frames)
{
    const a3_buffer *buffer = source->buffer;
    int done = 0;
    while (done < frames) {
        if (voice->cursor >= buffer->frame_count) { /* the end, or a shorter buffer swapped in */
            if (!source->looping) {
                voice->finished = 1;
                return;
            }
            voice->cursor = 0;
            voice->wrapped = 1;
        }
        uint32_t left_in_buffer = buffer->frame_count - voice->cursor;
        int run = frames - done;
        if ((uint32_t)run > left_in_buffer) run = (int)left_in_buffer;
        const int16_t *samples = buffer->samples + voice->cursor;
        float *out = mix + done * 2;

        int ramped = 0;
        if (voice->ramp_done < ctx->ramp_frames) {
            uint32_t ramp_left = ctx->ramp_frames - voice->ramp_done;
            ramped = (uint32_t)run < ramp_left ? run : (int)ramp_left;
            mix_ramped(ctx, voice, samples, out, ramped);
        }
        float left = voice->target[A3_PARAM_GAIN_LEFT], right = voice->target[A3_PARAM_GAIN_RIGHT];
        if (run > ramped && (left != 0.0f || right != 0.0f))
            mix_constant(samples + ramped, left, right, out + ramped * 2, run - ramped);

        voice->cursor += (uint32_t)run;
        done += run;
    }
    if (voice->cursor >= buffer->frame_count && !source->looping) voice->finished = 1;
}

/* Fills ctx->window with the voice's samples from HISTORY frames before its cursor to frames after it: silence
   before the first frame (unless a loop has gone round) and after the last (unless it loops). */
static void fill_window(a3_context *ctx, const a3_source *source, const a3_voice *voice, int frames)
{
    const a3_buffer *buffer = source->buffer;
    int64_t count = buffer->frame_count, at = (int64_t)voice->cursor - HISTORY;
    if (at < 0 && source->looping && voice->wrapped) at = (at % count + count) % count;
    for (int i = 0; i < HISTORY + frames; i++) {
        ctx->window[i] = at >= 0 && at < count ? (float)buffer->samples[at] * (1.0f / S16_SCALE) : 0.0f;
        if (++at == count && source->looping) at = 0;
    }
}

/* The window's sample delay frames before frame i, between two frames. */
static float delayed(const float *window, int i, float delay)
{
    if (delay < 0.0f) delay = 0.0f;
    if (delay > (float)A3_MAX_DELAY_FRAMES) delay = (float)A3_MAX_DELAY_FRAMES;
    int whole = (int)delay;
    float part = delay - (float)whole;
    const float *at = window + HISTORY + i - whole;
    return at[0] * (1.0f - part) + at[-1] * part;
}

/*
 * The head-cue voices, one variant per set of cues: ITD reads each ear at its own delay, SHADOW runs each ear
 * through its head shadow filter. The filter is Brown and Duda's (1 + alpha s / 2w) / (1 + s / 2w), w = c / a,
 * through the bilinear transform: y = b0 x + b1 x1 - a1 y1 with g = rate a / c, b0 = (1 + alpha g) / (1 + g),
 * b1 = (1 - alpha g) / (1 + g), a1 = (1 - g) / (1 + g). Its gain is 1 at DC and alpha at Nyquist; b0 and b1 are
 * linear in alpha, so alpha ramps like the gains.
 */
#define HEAD_VARIANT(name, ITD, SHADOW)                                                                              \
    static void name(const a3_context *ctx, a3_voice *voice, float *mix, int frames)                               \
    {                                                                                                              \
        float inv_ramp = ctx->ramp_frames ? 1.0f / (float)ctx->ramp_frames : 0.0f;                                 \
        float g = (float)ctx->sample_rate * ctx->listener.head_radius / ctx->speed_of_sound;                       \
        float b_one = 1.0f / (1.0f + g), b_alpha = g / (1.0f + g), a1 = (1.0f - g) / (1.0f + g);                   \
        float in_left = voice->filter[0], out_left = voice->filter[1];                                             \
        float in_right = voice->filter[2], out_right = voice->filter[3];                                           \
        const float *window = ctx->window;                                                                         \
        (void)b_one; (void)b_alpha; (void)a1; (void)window;                                                        \
        for (int i = 0; i < frames; i++) {                                                                         \
            const float *p = voice->target;                                                                        \
            float ramped[A3_PARAM_COUNT];                                                                          \
            if (voice->ramp_done < ctx->ramp_frames) {                                                             \
                float t = (float)(++voice->ramp_done) * inv_ramp;                                                  \
                for (int k = 0; k < A3_PARAM_COUNT; k++)                                                           \
                    ramped[k] = voice->start[k] + (voice->target[k] - voice->start[k]) * t;                        \
                p = ramped;                                                                                        \
            }                                                                                                      \
            float left, right;                                                                                     \
            if (ITD) {                                                                                             \
                left = delayed(window, i, p[A3_PARAM_DELAY_LEFT]);                                                 \
                right = delayed(window, i, p[A3_PARAM_DELAY_RIGHT]);                                               \
            } else {                                                                                               \
                left = right = window[HISTORY + i];                                                                \
            }                                                                                                      \
            if (SHADOW) {                                                                                          \
                float shadow_l = p[A3_PARAM_SHADOW_LEFT] * b_alpha, shadow_r = p[A3_PARAM_SHADOW_RIGHT] * b_alpha; \
                float y_left = (b_one + shadow_l) * left + (b_one - shadow_l) * in_left - a1 * out_left;           \
                float y_right = (b_one + shadow_r) * right + (b_one - shadow_r) * in_right - a1 * out_right;       \
                in_left = left;                                                                                    \
                in_right = right;                                                                                  \
                left = out_left = y_left;                                                                          \
                right = out_right = y_right;                                                                       \
            }                                                                                                      \
            mix[i * 2] += left * p[A3_PARAM_GAIN_LEFT];                                                            \
            mix[i * 2 + 1] += right * p[A3_PARAM_GAIN_RIGHT];                                                      \
        }                                                                                                          \
        voice->filter[0] = in_left;                                                                                \
        voice->filter[1] = out_left;                                                                               \
        voice->filter[2] = in_right;                                                                               \
        voice->filter[3] = out_right;                                                                              \
    }
HEAD_VARIANT(mix_head_itd, 1, 0)
HEAD_VARIANT(mix_head_shadow, 0, 1)
HEAD_VARIANT(mix_head_all, 1, 1)
#undef HEAD_VARIANT

/* Mixes frames (up to A3_BLOCK_FRAMES) of one head-cue voice. A non-looping one plays A3_HEAD_TAIL_FRAMES past its
   last frame, exactly, so where it stops does not depend on how the mixing is split. */
static void mix_head(a3_context *ctx, const a3_source *source, a3_voice *voice, float *mix, int frames)
{
    uint32_t count = source->buffer->frame_count;
    if (!source->looping) {
        uint32_t end = count + A3_HEAD_TAIL_FRAMES;
        if (voice->cursor >= end) {
            voice->finished = 1;
            return;
        }
        if ((uint32_t)frames > end - voice->cursor) frames = (int)(end - voice->cursor);
    } else if (voice->cursor >= count) { /* a shorter buffer swapped in */
        voice->cursor %= count;
        voice->wrapped = 1;
    }
    fill_window(ctx, source, voice, frames);
    switch (voice->head_cues & A3_HEAD_ALL) {
    case A3_HEAD_ITD: mix_head_itd(ctx, voice, mix, frames); break;
    case A3_HEAD_SHADOW: mix_head_shadow(ctx, voice, mix, frames); break;
    default: mix_head_all(ctx, voice, mix, frames); break;
    }
    voice->cursor += (uint32_t)frames;
    if (source->looping && voice->cursor >= count) {
        voice->cursor %= count;
        voice->wrapped = 1;
    }
    if (!source->looping && voice->cursor >= count + A3_HEAD_TAIL_FRAMES) voice->finished = 1;
}

/* Mixes one block of every playing voice into ctx->mix, in source order. */
static void mix_block(a3_context *ctx, int frames)
{
    memset(ctx->mix, 0, sizeof(float) * 2 * (size_t)frames);
    for (int i = 0; i < ctx->source_count; i++) {
        a3_voice *voice = &ctx->voices[i];
        if (voice->play_count == 0 || voice->finished) continue;
        if (voice->head_cues & A3_HEAD_ALL)
            mix_head(ctx, &ctx->sources[i], voice, ctx->mix, frames);
        else
            mix_panned(ctx, &ctx->sources[i], voice, ctx->mix, frames);
    }
}

static void prepare(a3_context *ctx)
{
    for (int i = 0; i < ctx->source_count; i++) prepare_voice(ctx, i);
}

void a3_mix_float(a3_context *ctx, float *out, int frames)
{
    prepare(ctx);
    for (int start = 0; start < frames; start += A3_BLOCK_FRAMES) {
        int n = frames - start < A3_BLOCK_FRAMES ? frames - start : A3_BLOCK_FRAMES;
        mix_block(ctx, n);
        memcpy(out + start * 2, ctx->mix, sizeof(float) * 2 * (size_t)n);
    }
}

void a3_mix_s16(a3_context *ctx, int16_t *out, int frames)
{
    prepare(ctx);
    for (int start = 0; start < frames; start += A3_BLOCK_FRAMES) {
        int n = frames - start < A3_BLOCK_FRAMES ? frames - start : A3_BLOCK_FRAMES;
        mix_block(ctx, n);
        int16_t *dst = out + start * 2;
        for (int i = 0; i < n * 2; i++) {
            float v = floorf(ctx->mix[i] * S16_SCALE + 0.5f);
            dst[i] = (int16_t)(v >= 32767.0f ? 32767 : v <= -32768.0f ? -32768 : (int)v);
        }
    }
}
