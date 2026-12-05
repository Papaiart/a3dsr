/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: BSD-2-Clause (see LICENSE)
 */
#include "a3dsr.h"
#include <math.h>
#include <string.h>

#define QUARTER_PI 0.785398163397448f
#define S16_SCALE 32768.0f /* an int16 sample s is s / 32768: one at gain 1 comes back exactly */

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
    ctx->listener.forward = a3_vec3_make(0, 0, -1);
    ctx->listener.up = a3_vec3_make(0, 1, 0);
    ctx->listener.gain = 1.0f;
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

/* Where the voice's gain ramp is now (the gain of the last frame it mixed). */
static void current_gains(const a3_context *ctx, const a3_voice *voice, float *left, float *right)
{
    if (voice->ramp_done >= ctx->ramp_frames) {
        *left = voice->target_left;
        *right = voice->target_right;
        return;
    }
    float t = (float)voice->ramp_done * (1.0f / (float)ctx->ramp_frames); /* as mix_ramped works it out */
    *left = voice->start_left + (voice->target_left - voice->start_left) * t;
    *right = voice->start_right + (voice->target_right - voice->start_right) * t;
}

/* Once per mix call: (re)start, stop, and aim the gain at where the source is now. */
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

    const a3_listener *listener = &ctx->listener;
    a3_vec3 to = sub(source->position, listener->position);
    float gain = source->gain * listener->gain * a3_distance_gain(source, sqrtf(dot(to, to)));
    float pan_left, pan_right;
    a3_pan_gains(a3_listener_pan(listener, source->position), &pan_left, &pan_right);
    float left = gain * pan_left, right = gain * pan_right;

    if (!voice->started) { /* a sound that starts now starts at its gain: no ramp up from silence */
        voice->started = 1;
        voice->start_left = voice->target_left = left;
        voice->start_right = voice->target_right = right;
        voice->ramp_done = ctx->ramp_frames;
    } else if (left != voice->target_left || right != voice->target_right) {
        current_gains(ctx, voice, &voice->start_left, &voice->start_right);
        voice->target_left = left;
        voice->target_right = right;
        voice->ramp_done = 0;
    }
}

/* frames frames of the buffer from the voice's cursor, sliding the gain along its ramp. */
static void mix_ramped(const a3_context *ctx, a3_voice *voice, const int16_t *samples, float *mix, int frames)
{
    float inv_ramp = 1.0f / (float)ctx->ramp_frames;
    float delta_left = voice->target_left - voice->start_left, delta_right = voice->target_right - voice->start_right;
    for (int i = 0; i < frames; i++) {
        float t = (float)(voice->ramp_done + 1 + (uint32_t)i) * inv_ramp;
        float s = (float)samples[i] * (1.0f / S16_SCALE);
        mix[i * 2] += s * (voice->start_left + delta_left * t);
        mix[i * 2 + 1] += s * (voice->start_right + delta_right * t);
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

/* Mixes frames (up to A3_BLOCK_FRAMES) of one voice into the accumulator, advancing, looping or finishing it. */
static void mix_voice(const a3_context *ctx, const a3_source *source, a3_voice *voice, float *mix, int frames)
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
        if (run > ramped && (voice->target_left != 0.0f || voice->target_right != 0.0f))
            mix_constant(samples + ramped, voice->target_left, voice->target_right, out + ramped * 2, run - ramped);

        voice->cursor += (uint32_t)run;
        done += run;
    }
    if (voice->cursor >= buffer->frame_count && !source->looping) voice->finished = 1;
}

/* Mixes one block of every playing voice into ctx->mix, in source order. */
static void mix_block(a3_context *ctx, int frames)
{
    memset(ctx->mix, 0, sizeof(float) * 2 * (size_t)frames);
    for (int i = 0; i < ctx->source_count; i++) {
        a3_voice *voice = &ctx->voices[i];
        if (voice->play_count != 0 && !voice->finished) mix_voice(ctx, &ctx->sources[i], voice, ctx->mix, frames);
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
