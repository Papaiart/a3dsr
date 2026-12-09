/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * A3DSR showcase: a small world in which every sound is mixed by A3DSR, drawn by R3DSR and simulated by P3DSR (both
 * downloaded by CMake). The listener is the camera. In the world:
 *   - a car lapping an oval on ray cast wheels: its engine follows the wheels' spin, its tyres scrub when they really slide,
 *     and both shift with Doppler as it goes by
 *   - a quadcopter drone (four propellers) flying a figure of eight at up to 24 m/s, over your head: Doppler at
 *     its clearest
 *   - a fountain 2.5 m wide (the source's radius): walk into it and it is all round you
 *   - a stone hall with a radio playing in it: from outside the walls muffle it (occlusion, from P3DSR ray casts),
 *     through the door it comes back, and inside the hall's reverb takes over (3 s)
 *   - every collision a sound: wood for boxes, metal for spheres, stone for capsules, the pitch from their size and
 *     the loudness from how hard they hit. A rain of 40 bodies shows the voice limit: the loudest are heard, the
 *     others play on silently (virtual), and the radar shows which is which
 *   - balls you shoot whistle as they fly
 * Head cues (interaural delay and head shadow) for headphones, or equal-power panning for speakers; air absorption.
 * No background music: the radio is heard only round the hall. Every sound is synthesized at start.
 * The panels sound: R3DSR's UI reports what happened in each frame (the mouse came onto a widget, a press, a change,
 * back, an action that did nothing) and the menu's own two voices play a tick, a click or a knock for it. A HUD at
 * the top counts the bodies and the voices, with a bar of the voices heard whose trail shows what the limit has just
 * silenced; notices say what a key switched; the keys are hinted at the bottom.
 *
 * It opens with a tour of about 80 s; any key or mouse button takes over, T plays it again.
 *
 *   a3dsr_showcase [-waveout]
 *   a3dsr_showcase --frames [--fps N] [--small]   the tour as frames\frame_<n>.bmp and tour.wav next to the exe:
 *                                                  the same tour, the same sound, for a video (ffmpeg, see README)
 *   a3dsr_showcase --capture                      a few frames of the tour (capture_<t>.bmp), tour.wav and a report
 *                                                  (capture.txt) next to the exe, without a window
 *
 * Controls: right mouse + WASD/QE fly (Shift faster), left mouse drag a body, Space shoot a whistling ball, R a rain
 * of 40 bodies, B swing the wrecking ball, arrows drive the car (C gives it back to the autopilot), F follow it,
 * 1 headphones / speakers, 2 Doppler, 3 occlusion, 4 reverb, 5 air absorption, 6 radio, L voice limit,
 * G sound markers, M menu sounds, T tour, X reset, P pause, F1 panels, Esc quit.
 *
 * Threads: as in the other demo, the window's thread fills the sources and the listener into the back slot of a
 * triple buffer (a3dsr_snapshot.h) and publishes it each frame; the audio thread (WASAPI, or waveOut) takes the
 * newest slot each time the device wants more, points the context at it and mixes. What the mixer made of each voice
 * (heard, fading, virtual) and the output level come back the same way, through a second triple buffer.
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define COBJMACROS
#include <windows.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#include "a3dsr.h"
#include "a3dsr_snapshot.h"
#include "a3dsr_wav.h"
#include "p3dsr.h"
#include "r3dsr.h"
#include "r3dsr_particles.h"
#include "r3dsr_ui.h"
#include "r3dsr_bmp.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265f
#define RATE 48000
#define FIXED_DT (1.0f / 60.0f)
#define MAX_BODIES 700
#define WHISTLES 4
#define IMPACTS 48
#define UI_VOICES 2 /* the menu's: a click may start before the last has ended */
#define MASTER_GAIN 2.0f /* the volume slider's 1 */

/* the sources: the radio, the fountain, the drone, the car's engine and tyres, the menu's two, the whistling
   balls, and a pool of impacts taken in turn */
enum {
    SRC_RADIO, SRC_FOUNTAIN, SRC_DRONE, SRC_ENGINE, SRC_TYRES, SRC_UI,
    SRC_WHISTLE = SRC_UI + UI_VOICES,
    SRC_IMPACT = SRC_WHISTLE + WHISTLES,
    SOURCE_COUNT = SRC_IMPACT + IMPACTS
};

static uint32_t noise_state = 7;
static int noise(void) { noise_state = noise_state * 1103515245u + 12345u; return (int)((noise_state >> 16) & 255); }
static float frand(float lo, float hi) { return lo + (hi - lo) * (float)noise() / 255.0f; }

static r3_vec3 rv(p3_vec3 v) { return r3_vec3_make(v.x, v.y, v.z); }
static a3_vec3 av(p3_vec3 v) { return a3_vec3_make(v.x, v.y, v.z); }

/* ------------------------------------------------------------------------------------------------------------ */
/* the sounds, synthesized                                                                                      */
/* ------------------------------------------------------------------------------------------------------------ */

static uint32_t synth_state = 12345;
static float white(void)
{
    synth_state = synth_state * 1664525u + 1013904223u;
    return (float)(synth_state >> 8 & 0xFFFF) / 32768.0f - 1.0f;
}
static float unit(void) { return 0.5f * (white() + 1.0f); }

static float work[RATE * 9]; /* float scratch for the longest sound */

/* scaled so that the loudest sample is at level (1 = full scale) */
static void finish(int16_t *out, const float *in, int n, float level)
{
    float peak = 1e-9f;
    for (int i = 0; i < n; i++) peak = fmaxf(peak, fabsf(in[i]));
    float k = level * 32767.0f / peak;
    for (int i = 0; i < n; i++) out[i] = (int16_t)lrintf(in[i] * k);
}

static a3_buffer make_buffer(const int16_t *samples, int frames, int channels)
{
    a3_buffer b;
    memset(&b, 0, sizeof b);
    b.samples = samples;
    b.frame_count = (uint32_t)frames;
    b.sample_rate = RATE;
    b.channels = channels;
    return b;
}

#define RADIO_FRAMES (RATE * 8)
#define FOUNTAIN_FRAMES (RATE * 3)
#define WOOD_FRAMES (RATE * 45 / 100)
#define METAL_FRAMES (RATE * 16 / 10)
#define STONE_FRAMES (RATE * 4 / 10)
#define CRASH_FRAMES (RATE * 9 / 10)
static int16_t radio_samples[RADIO_FRAMES], fountain_samples[FOUNTAIN_FRAMES], drone_samples[RATE],
    engine_samples[RATE], tyre_samples[RATE], whistle_samples[RATE / 2],
    wood_samples[WOOD_FRAMES], metal_samples[METAL_FRAMES], stone_samples[STONE_FRAMES], crash_samples[CRASH_FRAMES];
static a3_buffer buf_radio, buf_fountain, buf_drone, buf_engine, buf_tyres, buf_whistle;
enum { MAT_WOOD, MAT_METAL, MAT_STONE, MAT_CRASH, MATERIALS };
static a3_buffer buf_impact[MATERIALS];

/* the radio: a plucked arpeggio over A minor, F, C and G with a soft bass, 8 s, each note's tail wrapped round to the
   start so the loop has no seam */
static void make_radio(void)
{
    static const float chords[4][4] = { { 220.0f, 261.63f, 329.63f, 440.0f }, { 174.61f, 220.0f, 261.63f, 349.23f },
                                        { 261.63f, 329.63f, 392.0f, 523.25f }, { 196.0f, 246.94f, 293.66f, 392.0f } };
    static const int pattern[8] = { 0, 1, 2, 3, 2, 1, 3, 2 };
    const int n = RADIO_FRAMES;
    memset(work, 0, sizeof(float) * (size_t)n);
    for (int k = 0; k < 32; k++) {
        float f = chords[k / 8][pattern[k % 8]] * (k % 8 == 3 ? 2.0f : 1.0f);
        int start = k * (RATE / 4);
        for (int i = 0; i < RATE; i++) {
            float t = (float)i / (float)RATE, v = 0.0f;
            for (int h = 1; h <= 6; h++) v += sinf(2.0f * PI * f * (float)h * t) / (float)h * expf(-t * (3.0f + 2.5f * (float)h));
            work[(start + i) % n] += fminf(t / 0.003f, 1.0f) * v;
        }
    }
    for (int c = 0; c < 4; c++) {
        float f = chords[c][0] * 0.5f;
        for (int i = 0; i < 2 * RATE; i++) {
            float t = (float)i / (float)RATE;
            float v = (sinf(2.0f * PI * f * t) + 0.3f * sinf(4.0f * PI * f * t)) * expf(-t * 1.1f) * fminf(t / 0.01f, 1.0f);
            work[(c * 2 * RATE + i) % n] += 0.9f * v;
        }
    }
    finish(radio_samples, work, n, 0.6f);
    buf_radio = make_buffer(radio_samples, n, 1);
}

/* the fountain: band-passed noise and bubbles, 3 s, its end faded into its start */
static void make_fountain(void)
{
    const int n = FOUNTAIN_FRAMES, fade = RATE / 4;
    float lp = 0.0f, slow = 0.0f;
    for (int i = 0; i < n + fade; i++) {
        lp += 0.35f * (white() - lp);
        slow += 0.03f * (lp - slow);
        work[i] = 0.9f * (lp - slow);
    }
    for (int d = 0; d < 300; d++) {
        int start = (int)(unit() * (float)(n + fade - RATE / 20));
        float f0 = 500.0f + 1900.0f * unit(), amp = 0.12f + 0.3f * unit(), phase = 0.0f;
        for (int i = 0; i < RATE / 25; i++) {
            float t = (float)i / (float)RATE;
            phase += f0 * (1.0f + 8.0f * t) / (float)RATE;
            work[start + i] += amp * sinf(2.0f * PI * phase) * expf(-t / 0.01f) * fminf(t / 0.001f, 1.0f);
        }
    }
    for (int i = 0; i < fade; i++) {
        float a = (float)i / (float)fade;
        work[i] = work[i] * sqrtf(a) + work[n + i] * sqrtf(1.0f - a);
    }
    finish(fountain_samples, work, n, 0.5f);
    buf_fountain = make_buffer(fountain_samples, n, 1);
}

/* a whole number of cycles of everything in a second, so the loops have no seam */
static void make_loops(void)
{
    /* the drone: four propellers, as a quadcopter sounds. Each one's blades pass at its own rate (181 to 199 Hz,
       whole numbers so the second loops), a tone with soft harmonics and the rush of air those blades chop; the
       motors whine faintly eight times higher. The air's noise is faded round the loop's end into its start. */
    {
        static const float blade[4] = { 181.0f, 187.0f, 193.0f, 199.0f };
        const int fade = RATE / 8;
        float lp = 0.0f, slow = 0.0f;
        for (int i = 0; i < RATE + fade; i++) {
            float t = (float)i / (float)RATE, tone = 0.0f, chop = 0.0f;
            for (int r = 0; r < 4; r++) {
                float phase = 2.0f * PI * blade[r] * t;
                for (int h = 1; h <= 8; h++) tone += sinf((float)h * phase + 1.7f * (float)(r * 8 + h)) / powf((float)h, 1.4f);
                chop += 0.25f * (0.55f + 0.45f * cosf(phase + (float)r));
                tone += 0.04f * sinf(8.0f * phase + (float)r);
            }
            lp += 0.45f * (white() - lp); /* air: noise above about 300 Hz, below about 6 kHz */
            slow += 0.04f * (lp - slow);
            work[i] = 0.18f * tone + 1.1f * (lp - slow) * chop;
        }
        for (int i = 0; i < fade; i++) {
            float a = (float)i / (float)fade;
            work[i] = work[i] * a + work[RATE + i] * (1.0f - a);
        }
    }
    finish(drone_samples, work, RATE, 0.5f);
    buf_drone = make_buffer(drone_samples, RATE, 1);

    for (int i = 0; i < RATE; i++) { /* the engine: 32 Hz firing, lumpy at 16 Hz */
        float t = (float)i / (float)RATE, v = 0.0f;
        for (int h = 1; h <= 24; h++) v += sinf(2.0f * PI * 32.0f * (float)h * t + 0.7f * (float)(h * h)) / powf((float)h, 0.7f);
        work[i] = v * (0.7f + 0.3f * sinf(2.0f * PI * 16.0f * t)) + 0.15f * white();
    }
    finish(engine_samples, work, RATE, 0.55f);
    buf_engine = make_buffer(engine_samples, RATE, 1);

    /* the tyres: rubber scrubbing over tarmac. Noise through two band-passes (about 1.1 and 2.4 kHz, neither
       narrow enough to be a tone), its loudness wandering at random the way a skid grabs and lets go; no pitch
       moves, so nothing in it wails. The end is faded into the start. */
    {
        static const float centre[2] = { 1100.0f, 2400.0f }, q[2] = { 2.2f, 1.6f }, mix[2] = { 1.0f, 0.6f };
        float b0[2], a1[2], a2[2], x1[2] = { 0 }, x2[2] = { 0 }, y1[2] = { 0 }, y2[2] = { 0 };
        for (int k = 0; k < 2; k++) { /* band-pass, peak gain 1 */
            float w = 2.0f * PI * centre[k] / (float)RATE, alpha = sinf(w) / (2.0f * q[k]), a0 = 1.0f + alpha;
            b0[k] = alpha / a0;
            a1[k] = -2.0f * cosf(w) / a0;
            a2[k] = (1.0f - alpha) / a0;
        }
        const int fade = RATE / 4;
        float env = 0.0f, grip = 0.0f;
        for (int i = 0; i < RATE + fade; i++) {
            float x = white(), v = 0.0f;
            for (int k = 0; k < 2; k++) {
                float y = b0[k] * (x - x2[k]) - a1[k] * y1[k] - a2[k] * y2[k];
                x2[k] = x1[k]; x1[k] = x;
                y2[k] = y1[k]; y1[k] = y;
                v += mix[k] * y;
            }
            grip += 0.0015f * (white() - grip); /* slow random wander, a few Hz */
            env += 0.01f * (grip - env);
            work[i] = v * p3_clampf(0.75f + 18.0f * env, 0.25f, 1.5f) + 0.08f * white();
        }
        for (int i = 0; i < fade; i++) {
            float a = (float)i / (float)fade;
            work[i] = work[i] * sqrtf(a) + work[RATE + i] * sqrtf(1.0f - a);
        }
    }
    finish(tyre_samples, work, RATE, 0.5f);
    buf_tyres = make_buffer(tyre_samples, RATE, 1);

    float p1 = 0.0f;
    for (int i = 0; i < RATE / 2; i++) { /* the whistle: 1.7 kHz with an 8 Hz vibrato */
        float t = (float)i / (float)RATE;
        p1 += (1700.0f + 60.0f * sinf(2.0f * PI * 8.0f * t)) / (float)RATE;
        work[i] = sinf(2.0f * PI * p1) + 0.1f * white();
    }
    finish(whistle_samples, work, RATE / 2, 0.4f);
    buf_whistle = make_buffer(whistle_samples, RATE / 2, 1);
}

/* an impact: a few decaying modes (frequency, decay per second, amplitude) and a click of noise */
typedef struct { float f, decay, amp; } mode;
static void make_modal(int16_t *out, int n, const mode *modes, int count, float click, float click_time, float level)
{
    for (int i = 0; i < n; i++) {
        float t = (float)i / (float)RATE, v = 0.0f;
        for (int m = 0; m < count; m++) v += modes[m].amp * sinf(2.0f * PI * modes[m].f * t) * expf(-t * modes[m].decay);
        v += click * white() * expf(-t / click_time);
        work[i] = v * fminf(t / 0.0005f, 1.0f) * fminf((float)(n - i) / (RATE / 100), 1.0f);
    }
    finish(out, work, n, level);
}

static void make_impacts(void)
{
    static const mode wood[] = { { 190, 28, 1.0f }, { 415, 40, 0.6f }, { 735, 55, 0.35f }, { 1260, 80, 0.2f } };
    static const mode metal[] = { { 523, 2.4f, 1.0f }, { 1315, 3.2f, 0.75f }, { 2395, 4.6f, 0.5f }, { 3662, 6.5f, 0.35f },
                                  { 5104, 9, 0.22f } };
    static const mode stone[] = { { 92, 20, 1.0f }, { 205, 32, 0.5f }, { 460, 60, 0.25f } };
    static const mode crash[] = { { 62, 9, 1.0f }, { 340, 6, 0.5f }, { 790, 8, 0.4f }, { 1480, 12, 0.25f } };
    make_modal(wood_samples, WOOD_FRAMES, wood, 4, 0.6f, 0.0025f, 0.8f);
    make_modal(metal_samples, METAL_FRAMES, metal, 5, 0.4f, 0.0015f, 0.8f);
    make_modal(stone_samples, STONE_FRAMES, stone, 3, 1.0f, 0.012f, 0.8f);
    make_modal(crash_samples, CRASH_FRAMES, crash, 4, 1.5f, 0.06f, 0.8f);
    buf_impact[MAT_WOOD] = make_buffer(wood_samples, WOOD_FRAMES, 1);
    buf_impact[MAT_METAL] = make_buffer(metal_samples, METAL_FRAMES, 1);
    buf_impact[MAT_STONE] = make_buffer(stone_samples, STONE_FRAMES, 1);
    buf_impact[MAT_CRASH] = make_buffer(crash_samples, CRASH_FRAMES, 1);
}

/* the menu's sounds, short and dry: a tick when the mouse comes onto a widget, a click for a press or a change, a
   falling note for going back, a dull knock for what could not be done */
enum { UI_TICK, UI_CLICK, UI_BACK, UI_KNOCK, UI_SOUNDS };
#define UI_FRAMES (RATE / 8)
static int16_t ui_samples[UI_SOUNDS][UI_FRAMES];
static a3_buffer buf_ui[UI_SOUNDS];

static void make_ui_sounds(void)
{
    static const float length[UI_SOUNDS] = { 0.025f, 0.06f, 0.11f, 0.09f }, level[UI_SOUNDS] = { 0.2f, 0.45f, 0.4f, 0.45f };
    for (int k = 0; k < UI_SOUNDS; k++) {
        int n = (int)(length[k] * RATE);
        float phase = 0.0f;
        for (int i = 0; i < n; i++) {
            float t = (float)i / RATE;
            float f = k == UI_TICK ? 2600.0f : k == UI_CLICK ? 1100.0f : k == UI_BACK ? 760.0f - 3000.0f * t : 170.0f;
            phase += 2.0f * PI * f / RATE;
            float v = sinf(phase) + (k == UI_CLICK ? 0.4f * sinf(2.0f * phase) : k == UI_KNOCK ? 0.5f * sinf(3.0f * phase) : 0.0f);
            work[i] = v * expf(-t / (0.3f * length[k])) * fminf(t / 0.001f, 1.0f) * fminf((float)(n - i) / (RATE / 500), 1.0f);
        }
        finish(ui_samples[k], work, n, level[k]);
        buf_ui[k] = make_buffer(ui_samples[k], n, 1);
    }
}

static const float radio_gain = 0.7f;

static void make_sounds(void)
{
    make_radio();
    make_fountain();
    make_loops();
    make_impacts();
    make_ui_sounds();
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the mixer and its thread                                                                                     */
/* ------------------------------------------------------------------------------------------------------------ */

/* what the game hands the audio thread: the listener, every source, and the context's settings */
typedef struct {
    a3_listener listener;
    a3_source sources[SOURCE_COUNT];
    float reverb_decay, reverb_damping, reverb_gain, reverb_early;
    int reverb_on, max_voices;
    float doppler_factor, air_hf;
} sound_frame;

/* what comes back: what the voice limit made of each voice, and the output's peaks */
typedef struct {
    uint8_t state[SOURCE_COUNT];
    float peak[2];
} sound_report;

static sound_frame sound; /* the game's copy, filled every frame */
static sound_frame frame_slots[3];
static a3_triple frame_triple;
static sound_report report_slots[3];
static a3_triple report_triple;
static sound_report heard; /* the newest report, for the game */

static a3_context mixer;
static a3_voice voices[SOURCE_COUNT];
static a3_reverb reverb;
static float *reverb_memory;
static int reverb_ok;
static volatile LONG quitting, frames_played;

static void publish_sound(void)
{
    frame_slots[a3_triple_back(&frame_triple)] = sound;
    a3_triple_publish(&frame_triple);
}

static void take_report(void) { heard = report_slots[a3_triple_front(&report_triple)]; }

static void mixer_init(void)
{
    a3_triple_init(&frame_triple);
    a3_triple_init(&report_triple);
    for (int i = 0; i < 3; i++) frame_slots[i] = sound;
    memset(report_slots, 0, sizeof report_slots);
    a3_init(&mixer, RATE, frame_slots[a3_triple_front(&frame_triple)].sources, voices, SOURCE_COUNT);
    mixer.occlusion_gain = 0.35f; /* a stone wall: -9 dB, and a twentieth of the highs at 5 kHz */
    mixer.occlusion_hf = 0.05f;
    mixer.reverb_rolloff = 1.0f; /* outdoors: a sound's reverb fades with it, so a far one is not heard everywhere */
    size_t floats = a3_reverb_memory(RATE, 2.0f); /* a large room */
    reverb_memory = (float *)malloc(floats * sizeof(float));
    reverb_ok = reverb_memory && a3_reverb_init(&reverb, RATE, 2.0f, reverb_memory, floats);
}

/* the newest sources, for the next frames */
static void mixer_take(void)
{
    sound_frame *f = &frame_slots[a3_triple_front(&frame_triple)];
    mixer.sources = f->sources;
    mixer.listener = f->listener;
    mixer.doppler_factor = f->doppler_factor;
    mixer.air_hf_per_metre = f->air_hf;
    mixer.max_voices = f->max_voices;
    if (reverb_ok) {
        reverb.decay = f->reverb_decay;
        reverb.damping = f->reverb_damping;
        reverb.gain = f->reverb_gain;
        reverb.early_gain = f->reverb_early;
        if (f->reverb_on && !mixer.reverb) a3_reverb_clear(&reverb); /* no old tail when it comes back */
        mixer.reverb = f->reverb_on ? &reverb : NULL;
    }
}

static void mixer_report(float left, float right, int frames)
{
    sound_report *r = &report_slots[a3_triple_back(&report_triple)];
    for (int i = 0; i < SOURCE_COUNT; i++) r->state[i] = (uint8_t)a3_voice_state(&mixer, i);
    r->peak[0] = left;
    r->peak[1] = right;
    a3_triple_publish(&report_triple);
    InterlockedExchangeAdd(&frames_played, frames);
}

static void mix_s16(int16_t *out, int frames)
{
    mixer_take();
    a3_mix_s16(&mixer, out, frames);
    int left = 0, right = 0;
    for (int f = 0; f < frames; f++) {
        int l = abs(out[f * 2]), r = abs(out[f * 2 + 1]);
        if (l > left) left = l;
        if (r > right) right = r;
    }
    mixer_report((float)left / 32768.0f, (float)right / 32768.0f, frames);
}

static void mix_float(float *out, int frames)
{
    mixer_take();
    a3_mix_float(&mixer, out, frames);
    float left = 0.0f, right = 0.0f;
    for (int f = 0; f < frames; f++) {
        left = fmaxf(left, fabsf(out[f * 2]));
        right = fmaxf(right, fabsf(out[f * 2 + 1]));
    }
    mixer_report(left, right, frames);
}

/* ---- waveOut: eight 16-bit buffers of 10 ms ---- */

#define WAVE_FRAMES (RATE / 100)
#define WAVE_BUFFERS 8
static int16_t wave_buffers[WAVE_BUFFERS][WAVE_FRAMES * 2];
static WAVEHDR wave_headers[WAVE_BUFFERS];
static HWAVEOUT wave_device;
static HANDLE wave_done;
static const char *output_name = "none";
static float latency_ms;
static int force_waveout, using_wasapi;

static DWORD WINAPI waveout_thread(LPVOID unused)
{
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (int i = 0; i < WAVE_BUFFERS; i++) {
        mix_s16(wave_buffers[i], WAVE_FRAMES);
        waveOutWrite(wave_device, &wave_headers[i], sizeof wave_headers[i]);
    }
    while (!quitting) {
        WaitForSingleObject(wave_done, 100);
        for (int i = 0; i < WAVE_BUFFERS && !quitting; i++)
            if (wave_headers[i].dwFlags & WHDR_DONE) {
                mix_s16(wave_buffers[i], WAVE_FRAMES);
                waveOutWrite(wave_device, &wave_headers[i], sizeof wave_headers[i]);
            }
    }
    return 0;
}

static const char *start_waveout(HANDLE *thread)
{
    WAVEFORMATEX format;
    memset(&format, 0, sizeof format);
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = 2;
    format.nSamplesPerSec = RATE;
    format.wBitsPerSample = 16;
    format.nBlockAlign = 4;
    format.nAvgBytesPerSec = RATE * 4;
    wave_done = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (waveOutOpen(&wave_device, WAVE_MAPPER, &format, (DWORD_PTR)wave_done, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
        return "Cannot open the audio output (waveOut, 48 kHz stereo 16-bit).";
    for (int i = 0; i < WAVE_BUFFERS; i++) {
        wave_headers[i].lpData = (LPSTR)wave_buffers[i];
        wave_headers[i].dwBufferLength = sizeof wave_buffers[i];
        waveOutPrepareHeader(wave_device, &wave_headers[i], sizeof wave_headers[i]);
    }
    output_name = "waveOut";
    latency_ms = 1000.0f * WAVE_BUFFERS * WAVE_FRAMES / RATE;
    *thread = CreateThread(NULL, 0, waveout_thread, NULL, 0, NULL);
    return NULL;
}

static void stop_waveout(HANDLE thread)
{
    InterlockedExchange(&quitting, 1);
    SetEvent(wave_done);
    WaitForSingleObject(thread, INFINITE);
    waveOutReset(wave_device);
    for (int i = 0; i < WAVE_BUFFERS; i++) waveOutUnprepareHeader(wave_device, &wave_headers[i], sizeof wave_headers[i]);
    waveOutClose(wave_device);
    CloseHandle(wave_done);
}

/* ---- WASAPI, shared mode, 32-bit float, event-driven: the audio thread does it all, COM included ---- */

static const GUID clsid_enumerator = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const GUID iid_enumerator = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const GUID iid_client = { 0x1CB9AD4C, 0xDBFA, 0x4C32, { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 } };
static const GUID iid_render = { 0xF294ACFC, 0x3146, 0x4483, { 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2 } };
#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

static HANDLE wasapi_ready, wasapi_event;
static const char *wasapi_error;

static int wasapi_fill(IAudioRenderClient *render, UINT32 frames)
{
    BYTE *data;
    if (frames == 0) return 1;
    if (FAILED(IAudioRenderClient_GetBuffer(render, frames, &data))) return 0;
    mix_float((float *)data, (int)frames);
    return SUCCEEDED(IAudioRenderClient_ReleaseBuffer(render, frames, 0));
}

static DWORD WINAPI wasapi_thread(LPVOID unused)
{
    (void)unused;
    IMMDeviceEnumerator *enumerator = NULL;
    IMMDevice *endpoint = NULL;
    IAudioClient *client = NULL;
    IAudioRenderClient *render = NULL;
    UINT32 buffer_frames = 0;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    WAVEFORMATEX format;
    memset(&format, 0, sizeof format);
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = 2;
    format.nSamplesPerSec = RATE;
    format.wBitsPerSample = 32;
    format.nBlockAlign = 8;
    format.nAvgBytesPerSec = RATE * 8;
    wasapi_error = "Cannot create the device enumerator (COM).";
    if (FAILED(com) ||
        FAILED(CoCreateInstance(&clsid_enumerator, NULL, CLSCTX_ALL, &iid_enumerator, (void **)&enumerator)))
        goto failed;
    wasapi_error = "There is no default audio output.";
    if (FAILED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &endpoint))) goto failed;
    wasapi_error = "Cannot open the audio output (WASAPI, shared, 48 kHz stereo float).";
    if (FAILED(IMMDevice_Activate(endpoint, &iid_client, CLSCTX_ALL, NULL, (void **)&client))) goto failed;
    if (FAILED(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED,
                                       AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                           AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                       300000 /* 30 ms, in 100 ns: room for a frame of the window */, 0, &format, NULL)) ||
        FAILED(IAudioClient_SetEventHandle(client, wasapi_event)) ||
        FAILED(IAudioClient_GetBufferSize(client, &buffer_frames)) ||
        FAILED(IAudioClient_GetService(client, &iid_render, (void **)&render)))
        goto failed;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    if (!wasapi_fill(render, buffer_frames) || FAILED(IAudioClient_Start(client))) goto failed;
    latency_ms = 1000.0f * (float)buffer_frames / RATE;
    wasapi_error = NULL;
    SetEvent(wasapi_ready);
    while (!quitting) {
        if (WaitForSingleObject(wasapi_event, 100) != WAIT_OBJECT_0) continue;
        UINT32 padding = 0;
        if (FAILED(IAudioClient_GetCurrentPadding(client, &padding))) break;
        if (!wasapi_fill(render, buffer_frames - padding)) break;
    }
    IAudioClient_Stop(client);
failed:
    if (render) IAudioRenderClient_Release(render);
    if (client) IAudioClient_Release(client);
    if (endpoint) IMMDevice_Release(endpoint);
    if (enumerator) IMMDeviceEnumerator_Release(enumerator);
    if (SUCCEEDED(com)) CoUninitialize();
    SetEvent(wasapi_ready); /* if it failed before it was ready */
    return 0;
}

static const char *start_wasapi(HANDLE *thread)
{
    wasapi_ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    wasapi_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    *thread = CreateThread(NULL, 0, wasapi_thread, NULL, 0, NULL);
    WaitForSingleObject(wasapi_ready, INFINITE);
    if (wasapi_error) {
        WaitForSingleObject(*thread, INFINITE);
        CloseHandle(*thread);
        CloseHandle(wasapi_ready);
        CloseHandle(wasapi_event);
        return wasapi_error;
    }
    output_name = "WASAPI";
    return NULL;
}

static void stop_wasapi(HANDLE thread)
{
    InterlockedExchange(&quitting, 1);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    CloseHandle(wasapi_ready);
    CloseHandle(wasapi_event);
}

static const char *start_audio(HANDLE *thread)
{
    if (!force_waveout && !start_wasapi(thread)) {
        using_wasapi = 1;
        return NULL;
    }
    return start_waveout(thread);
}

static void stop_audio(HANDLE thread)
{
    if (using_wasapi) stop_wasapi(thread);
    else stop_waveout(thread);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* textures                                                                                                     */
/* ------------------------------------------------------------------------------------------------------------ */

enum { C_RED, C_YELLOW, C_GREEN, C_BLUE, C_PURPLE, C_WHITE, C_GREY, C_TYRE, C_STONE, C_WATER, C_DARK, COLOR_COUNT,
       C_BRICK = 100, C_NONE = -1 };
static const int palette[COLOR_COUNT][3] = { { 230, 90, 70 }, { 240, 180, 60 }, { 90, 190, 110 }, { 80, 150, 230 },
                                             { 170, 110, 220 }, { 225, 225, 230 }, { 120, 120, 130 }, { 62, 62, 70 },
                                             { 180, 170, 155 }, { 70, 130, 200 }, { 45, 48, 58 } };

static uint16_t checker_texels[COLOR_COUNT][2][16 * 16];
static r3_texture checker[COLOR_COUNT][2]; /* as it is, and held (whitened) */
static uint16_t ground_texels[R3_MIP_TEXELS(6, 6)], track_texels[R3_MIP_TEXELS(6, 6)], brick_texels[R3_MIP_TEXELS(5, 5)];
static r3_texture ground_texture, track_texture, brick_texture;
static uint16_t ring_texels[32 * 32], disc_texels[16 * 16];
static uint8_t ring_alpha[32 * 32], disc_alpha[16 * 16];
static r3_texture ring_texture, disc_texture;

static void make_textures(void)
{
    for (int c = 0; c < COLOR_COUNT; c++)
        for (int v = 0; v < 2; v++) {
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++) {
                    float k = ((x / 8) + (y / 8)) & 1 ? 0.8f : 1.0f;
                    int r = (int)(palette[c][0] * k), g = (int)(palette[c][1] * k), b = (int)(palette[c][2] * k);
                    if (v) { r = (r + 255 * 2) / 3; g = (g + 255 * 2) / 3; b = (b + 200) / 2; }
                    checker_texels[c][v][y * 16 + x] = r3_rgb565(r, g, b);
                }
            r3_texture *t = &checker[c][v];
            memset(t, 0, sizeof *t);
            t->texels = checker_texels[c][v];
            t->width_bits = t->height_bits = 4;
        }
    /* grass, mottled */
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            int grain = noise() & 31, patch = (int)(12.0f * sinf((float)x * 0.3f) * cosf((float)y * 0.25f));
            ground_texels[y * 64 + x] = r3_rgb565(78 + grain + patch, 122 + grain + patch, 62 + grain / 2);
        }
    r3_texture_build_mips(&ground_texture, ground_texels, NULL, 6, 6, 0);
    ground_texture.bilinear = 1;
    /* asphalt across the track (u), with white edges and a dashed centre line along it (v) */
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            int grain = noise() & 15, g = 62 + grain;
            int edge = (x >= 3 && x <= 5) || (x >= 58 && x <= 60), centre = (x == 31 || x == 32) && (y & 32) == 0;
            track_texels[y * 64 + x] = edge ? r3_rgb565(225, 225, 220) : centre ? r3_rgb565(220, 200, 120) : r3_rgb565(g, g, g + 4);
        }
    r3_texture_build_mips(&track_texture, track_texels, NULL, 6, 6, 0);
    track_texture.bilinear = 1;
    /* stone blocks, 0.25 x 0.125 m, every other row shifted by half */
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            int row = y / 8, shifted = x + (row & 1) * 8, block = row * 4 + (shifted / 16 & 1);
            int mortar = y % 8 == 0 || shifted % 16 == 0, shade = (block * 37) % 23 + (noise() & 7);
            brick_texels[y * 32 + x] = mortar ? r3_rgb565(196, 188, 172) : r3_rgb565(150 + shade, 118 + shade, 96 + shade / 2);
        }
    r3_texture_build_mips(&brick_texture, brick_texels, NULL, 5, 5, 0);
    brick_texture.bilinear = 1;
    /* a ring for the impacts: white, its alpha a soft circle 13 texels out */
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            float dx = (float)x - 15.5f, dy = (float)y - 15.5f, d = (sqrtf(dx * dx + dy * dy) - 12.5f) / 2.2f;
            ring_texels[y * 32 + x] = 0xFFFF;
            ring_alpha[y * 32 + x] = (uint8_t)(255.0f * expf(-d * d));
        }
    memset(&ring_texture, 0, sizeof ring_texture);
    ring_texture.texels = ring_texels;
    ring_texture.alpha = ring_alpha;
    ring_texture.width_bits = ring_texture.height_bits = 5;
    r3_particle_disc(&disc_texture, disc_texels, disc_alpha, 4, 0.0f);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* render meshes for the shapes, made once per size                                                             */
/* ------------------------------------------------------------------------------------------------------------ */

typedef struct {
    p3_shape shape;
    r3_vertex *vertices;
    uint16_t *indices;
    int32_t *adjacency;
    r3_mesh mesh;
} shape_mesh;

#define MAX_SHAPE_MESHES 96
static shape_mesh shape_meshes[MAX_SHAPE_MESHES];
static int shape_mesh_count;

static int same_shape(const p3_shape *a, const p3_shape *b)
{
    return a->type == b->type && a->radius == b->radius && a->half_height == b->half_height &&
           a->half_extents.x == b->half_extents.x && a->half_extents.y == b->half_extents.y &&
           a->half_extents.z == b->half_extents.z;
}

/* a triangle of a convex mesh around the origin, turned to face outwards; slivers are dropped */
static int add_triangle(shape_mesh *s, int *count, int a, int b, int c)
{
    r3_vec3 pa = s->vertices[a].position, pb = s->vertices[b].position, pc = s->vertices[c].position;
    p3_vec3 e1 = p3_v3(pb.x - pa.x, pb.y - pa.y, pb.z - pa.z), e2 = p3_v3(pc.x - pa.x, pc.y - pa.y, pc.z - pa.z);
    p3_vec3 n = p3_cross(e1, e2);
    if (p3_len2(n) < 1e-12f) return 0;
    p3_vec3 centre = p3_v3((pa.x + pb.x + pc.x) / 3, (pa.y + pb.y + pc.y) / 3, (pa.z + pb.z + pc.z) / 3);
    uint16_t *o = &s->indices[*count * 3];
    o[0] = (uint16_t)a;
    if (p3_dot(n, centre) >= 0.0f) { o[1] = (uint16_t)b; o[2] = (uint16_t)c; }
    else { o[1] = (uint16_t)c; o[2] = (uint16_t)b; }
    (*count)++;
    return 1;
}

/* sphere and capsule: rings from pole to pole; a capsule repeats the equator, at +half_height and -half_height */
static void build_round(shape_mesh *s)
{
    const int slices = 16, stacks = 10;
    int capsule = s->shape.type == P3_SHAPE_CAPSULE;
    float r = s->shape.radius, hh = capsule ? s->shape.half_height : 0.0f;
    int rings = stacks + 1 + capsule;
    s->vertices = (r3_vertex *)calloc((size_t)(rings * (slices + 1)), sizeof *s->vertices);
    s->indices = (uint16_t *)malloc(sizeof(uint16_t) * 6 * (size_t)((rings - 1) * slices));
    for (int k = 0; k < rings; k++) {
        int stack = capsule && k > stacks / 2 ? k - 1 : k;
        float theta = PI * (float)stack / (float)stacks;
        float offset = capsule ? (k <= stacks / 2 ? hh : -hh) : 0.0f;
        for (int j = 0; j <= slices; j++) {
            float phi = 2.0f * PI * (float)j / (float)slices;
            r3_vertex *v = &s->vertices[k * (slices + 1) + j];
            r3_vec3 n = r3_vec3_make(sinf(theta) * cosf(phi), cosf(theta), sinf(theta) * sinf(phi));
            v->normal = n;
            v->position = r3_vec3_make(n.x * r, n.y * r + offset, n.z * r);
            v->u = (float)j / (float)slices * 4.0f;
            v->v = (float)k / (float)(rings - 1) * 2.0f;
        }
    }
    int count = 0;
    for (int k = 0; k < rings - 1; k++)
        for (int j = 0; j < slices; j++) {
            int a = k * (slices + 1) + j, b = a + 1, c = a + slices + 1, d = c + 1;
            add_triangle(s, &count, a, b, d);
            add_triangle(s, &count, a, d, c);
        }
    s->mesh.vertex_count = rings * (slices + 1);
    s->mesh.triangle_count = count;
}

/* a box: 2 texture repeats a metre */
static void build_box(shape_mesh *s)
{
    static const float normals[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    static const float tangents[6][3] = { { 0, 0, -1 }, { 0, 0, 1 }, { 1, 0, 0 }, { 1, 0, 0 }, { 1, 0, 0 }, { -1, 0, 0 } };
    static const float corners[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
    p3_vec3 h = s->shape.half_extents;
    s->vertices = (r3_vertex *)calloc(24, sizeof *s->vertices);
    s->indices = (uint16_t *)malloc(sizeof(uint16_t) * 36);
    int count = 0;
    for (int f = 0; f < 6; f++) {
        p3_vec3 n = p3_v3(normals[f][0], normals[f][1], normals[f][2]), t = p3_v3(tangents[f][0], tangents[f][1], tangents[f][2]);
        p3_vec3 b = p3_cross(n, t);
        for (int k = 0; k < 4; k++) {
            r3_vertex *v = &s->vertices[f * 4 + k];
            float cu = corners[k][0], cv = corners[k][1];
            p3_vec3 p = p3_mul(p3_add(n, p3_add(p3_scale(t, cu), p3_scale(b, cv))), h);
            v->position = rv(p);
            v->normal = r3_vec3_make(n.x, n.y, n.z);
            float su = fabsf(p3_dot(t, h)), sv = fabsf(p3_dot(b, h));
            v->u = (cu + 1.0f) * su;
            v->v = (1.0f - cv) * sv;
        }
        add_triangle(s, &count, f * 4, f * 4 + 1, f * 4 + 2);
        add_triangle(s, &count, f * 4, f * 4 + 2, f * 4 + 3);
    }
    s->mesh.vertex_count = 24;
    s->mesh.triangle_count = count;
}

static const r3_mesh *mesh_for(const p3_shape *shape)
{
    for (int i = 0; i < shape_mesh_count; i++)
        if (same_shape(&shape_meshes[i].shape, shape)) return &shape_meshes[i].mesh;
    if (shape_mesh_count == MAX_SHAPE_MESHES) return NULL;
    shape_mesh *s = &shape_meshes[shape_mesh_count++];
    memset(s, 0, sizeof *s);
    s->shape = *shape;
    if (shape->type == P3_SHAPE_BOX) build_box(s);
    else build_round(s);
    s->mesh.vertices = s->vertices;
    s->mesh.indices = s->indices;
    s->adjacency = (int32_t *)malloc(sizeof(int32_t) * 3 * (size_t)s->mesh.triangle_count);
    r3_mesh_build_adjacency(&s->mesh, s->adjacency);
    r3_mesh_build_bounds(&s->mesh);
    return &s->mesh;
}

/* a wheel: a closed cylinder along X around the origin */
static shape_mesh tyre;

static void build_tyre(float radius, float width)
{
    const int sides = 18, ring = sides + 1;
    shape_mesh *s = &tyre;
    float hw = 0.5f * width;
    s->vertices = (r3_vertex *)calloc((size_t)(4 * ring + 2), sizeof *s->vertices);
    s->indices = (uint16_t *)malloc(sizeof(uint16_t) * 3 * (size_t)(4 * sides));
    for (int k = 0; k < 4; k++)
        for (int j = 0; j < ring; j++) {
            float a = 2.0f * PI * (float)(j % sides) / (float)sides, c = cosf(a), sn = sinf(a);
            r3_vertex *v = &s->vertices[k * ring + j];
            v->position = r3_vec3_make(k & 1 ? hw : -hw, radius * c, radius * sn);
            v->normal = k < 2 ? r3_vec3_make(0.0f, c, sn) : r3_vec3_make(k & 1 ? 1.0f : -1.0f, 0.0f, 0.0f);
            v->u = k < 2 ? (float)j / (float)sides * 4.0f : 1.0f + c;
            v->v = k < 2 ? (float)k : 1.0f + sn;
        }
    for (int k = 0; k < 2; k++) {
        r3_vertex *v = &s->vertices[4 * ring + k];
        v->position = r3_vec3_make(k ? hw : -hw, 0.0f, 0.0f);
        v->normal = r3_vec3_make(k ? 1.0f : -1.0f, 0.0f, 0.0f);
        v->u = v->v = 1.0f;
    }
    int count = 0;
    for (int j = 0; j < sides; j++) {
        add_triangle(s, &count, j, j + 1, ring + j + 1);
        add_triangle(s, &count, j, ring + j + 1, ring + j);
        add_triangle(s, &count, 4 * ring, 2 * ring + j, 2 * ring + j + 1);
        add_triangle(s, &count, 4 * ring + 1, 3 * ring + j, 3 * ring + j + 1);
    }
    s->mesh.vertices = s->vertices;
    s->mesh.indices = s->indices;
    s->mesh.vertex_count = 4 * ring + 2;
    s->mesh.triangle_count = count;
    s->mesh.texture = &checker[C_TYRE][0];
    s->adjacency = (int32_t *)malloc(sizeof(int32_t) * 3 * (size_t)count);
    r3_mesh_build_adjacency(&s->mesh, s->adjacency);
    r3_mesh_build_bounds(&s->mesh);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the ground and the track                                                                                     */
/* ------------------------------------------------------------------------------------------------------------ */

/* An oval: straights along X at z = +-TRACK_R, half-circles of TRACK_R round (+-TRACK_HALF, 0). The car goes along
   +X on the near straight (z > 0). */
#define TRACK_HALF 20.0f
#define TRACK_R 12.0f
#define TRACK_WIDTH 6.0f
#define TRACK_LENGTH (4.0f * TRACK_HALF + 2.0f * PI * TRACK_R)

static void track_at(float s, p3_vec3 *p, p3_vec3 *dir, float *curvature)
{
    const float straight = 2.0f * TRACK_HALF, arc = PI * TRACK_R;
    s = fmodf(s, TRACK_LENGTH);
    if (s < 0.0f) s += TRACK_LENGTH;
    *curvature = 0.0f;
    if (s < straight) {
        *p = p3_v3(-TRACK_HALF + s, 0.0f, TRACK_R);
        *dir = p3_v3(1.0f, 0.0f, 0.0f);
    } else if ((s -= straight) < arc) {
        float a = 0.5f * PI - s / TRACK_R;
        *p = p3_v3(TRACK_HALF + TRACK_R * cosf(a), 0.0f, TRACK_R * sinf(a));
        *dir = p3_v3(sinf(a), 0.0f, -cosf(a));
        *curvature = 1.0f / TRACK_R;
    } else if ((s -= arc) < straight) {
        *p = p3_v3(TRACK_HALF - s, 0.0f, -TRACK_R);
        *dir = p3_v3(-1.0f, 0.0f, 0.0f);
    } else {
        s -= straight;
        float a = -0.5f * PI - s / TRACK_R;
        *p = p3_v3(-TRACK_HALF + TRACK_R * cosf(a), 0.0f, TRACK_R * sinf(a));
        *dir = p3_v3(sinf(a), 0.0f, -cosf(a));
        *curvature = 1.0f / TRACK_R;
    }
}

#define GROUND_HALF 60.0f /* the physics ground */
#define GRASS_REACH 150.0f /* how far past the track the grass goes, into the fog */
#define TRACK_ROWS 161
/* The grass and the track share the track's edges, so nothing is drawn twice at one place (no depth fighting
   between them, however far): a fan inside the oval, the ribbon of the track, and a ring of strips outside it. */
static r3_vertex grass_vertices[1 + TRACK_ROWS * 3], track_vertices[TRACK_ROWS * 2];
static uint16_t grass_indices[(TRACK_ROWS - 1) * 9], track_indices[(TRACK_ROWS - 1) * 6];
static r3_mesh grass_render, track_render;

static r3_vertex flat_vertex(p3_vec3 p, float u, float v)
{
    r3_vertex x;
    memset(&x, 0, sizeof x);
    x.position = rv(p);
    x.normal = r3_vec3_make(0.0f, 1.0f, 0.0f);
    x.u = u;
    x.v = v;
    return x;
}

static void make_ground(void)
{
    /* per row: the track's outer edge, its inner edge, and the far edge of the grass outside */
    p3_vec3 outer[TRACK_ROWS], inner[TRACK_ROWS], far_edge[TRACK_ROWS];
    float along[TRACK_ROWS];
    for (int row = 0; row < TRACK_ROWS; row++) {
        float s = TRACK_LENGTH * (float)(row % (TRACK_ROWS - 1)) / (float)(TRACK_ROWS - 1), k;
        p3_vec3 p, d;
        track_at(s, &p, &d, &k);
        p3_vec3 in = p3_v3(d.z, 0.0f, -d.x); /* towards the middle of the oval */
        inner[row] = p3_madd(p, in, 0.5f * TRACK_WIDTH);
        outer[row] = p3_madd(p, in, -0.5f * TRACK_WIDTH);
        far_edge[row] = p3_madd(p, in, -0.5f * TRACK_WIDTH - GRASS_REACH);
        along[row] = TRACK_LENGTH * (float)row / (float)(TRACK_ROWS - 1);
    }
    int k = 0;
    for (int row = 0; row < TRACK_ROWS; row++) {
        track_vertices[row * 2] = flat_vertex(outer[row], 0.0f, along[row] / 6.0f);
        track_vertices[row * 2 + 1] = flat_vertex(inner[row], 1.0f, along[row] / 6.0f);
    }
    for (int row = 0; row < TRACK_ROWS - 1; row++) {
        uint16_t a0 = (uint16_t)(row * 2), b0 = (uint16_t)(a0 + 1), a1 = (uint16_t)(a0 + 2), b1 = (uint16_t)(a0 + 3);
        track_indices[k++] = a0; track_indices[k++] = a1; track_indices[k++] = b0;
        track_indices[k++] = b0; track_indices[k++] = a1; track_indices[k++] = b1;
    }
    track_render.vertices = track_vertices;
    track_render.indices = track_indices;
    track_render.vertex_count = TRACK_ROWS * 2;
    track_render.triangle_count = (TRACK_ROWS - 1) * 2;
    track_render.texture = &track_texture;
    r3_mesh_build_bounds(&track_render);

    /* the grass: vertex 0 the middle, then per row the inner edge, the outer edge and the far edge */
    grass_vertices[0] = flat_vertex(p3_v3_zero(), 0.0f, 0.0f);
    for (int row = 0; row < TRACK_ROWS; row++) {
        const p3_vec3 *e[3] = { &inner[row], &outer[row], &far_edge[row] };
        for (int j = 0; j < 3; j++) grass_vertices[1 + row * 3 + j] = flat_vertex(*e[j], e[j]->x * 0.25f, e[j]->z * 0.25f);
    }
    k = 0;
    for (int row = 0; row < TRACK_ROWS - 1; row++) {
        uint16_t i0 = (uint16_t)(1 + row * 3), i1 = (uint16_t)(i0 + 3); /* inner edge, this row and the next */
        grass_indices[k++] = 0; grass_indices[k++] = i0; grass_indices[k++] = i1;
        uint16_t a0 = (uint16_t)(i0 + 2), b0 = (uint16_t)(i0 + 1), a1 = (uint16_t)(i1 + 2), b1 = (uint16_t)(i1 + 1);
        grass_indices[k++] = a0; grass_indices[k++] = a1; grass_indices[k++] = b0; /* far edge to outer edge */
        grass_indices[k++] = b0; grass_indices[k++] = a1; grass_indices[k++] = b1;
    }
    grass_render.vertices = grass_vertices;
    grass_render.indices = grass_indices;
    grass_render.vertex_count = 1 + TRACK_ROWS * 3;
    grass_render.triangle_count = (TRACK_ROWS - 1) * 3;
    grass_render.texture = &ground_texture;
    r3_mesh_build_bounds(&grass_render);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the world                                                                                                    */
/* ------------------------------------------------------------------------------------------------------------ */

/* the hall: stone walls 6 m high round 18 x 14 m, a door 3.2 m wide in the front, a roof */
#define HALL_X 9.0f
#define HALL_FRONT -20.0f
#define HALL_BACK -34.0f
#define HALL_HEIGHT 6.0f
#define HALL_WALL 0.25f
#define DOOR_HALF 1.6f
#define DOOR_HEIGHT 3.6f
#define CAR_BASE 2.6f
#define CAR_TRACK 1.9f
#define CAR_RADIUS 0.38f

static p3_world *world;
static p3_body *ground, *held, *wrecker, *radio_body;
static p3_vehicle *car;
static int body_color[MAX_BODIES];
static float body_sound_time[MAX_BODIES]; /* when it last made a sound */
static p3_vec3 pre_linear[MAX_BODIES], pre_angular[MAX_BODIES]; /* the velocities before the step */
static p3_body *whistle_body[WHISTLES];
static int next_whistle, next_impact, spawn_counter;
static uint32_t play_counter;
static float car_steering, car_throttle, world_time;
static int key_held[256];
static p3_vec3 held_anchor;
static float held_distance;
static const p3_vec3 radio_spot = { -5.0f, 1.25f, -30.6f }; /* the radio's speaker, in front of it */
static const p3_vec3 fountain_spot = { 0.0f, 1.2f, 0.0f };

static struct {
    int show_panel, paused, shadows, headphones, doppler, occlusion, reverb, air, radio, markers, autopilot,
        follow, vsync, limit, menu_sounds;
    float volume;
} settings = { 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0, 1, 1.0f };
static const int voice_limits[3] = { 16, 6, 0 };

static struct { float s; } pilot;

static float occlusion_now[SOURCE_COUNT]; /* smoothed, 0 clear .. 1 behind a wall */
static float impact_time[SOURCE_COUNT];   /* when each impact source last started */

/* the rings drawn where impacts were */
typedef struct {
    p3_vec3 position;
    float time, strength;
    int source;
    uint32_t play_count;
} ring;
#define RINGS 64
static ring rings[RINGS];
static int next_ring;

static p3_body *spawn(p3_body_type type, p3_shape shape, p3_vec3 p, p3_quat q, int color)
{
    p3_body_def bd = p3_body_def_default();
    bd.type = type;
    bd.shape = shape;
    bd.position = p;
    bd.orientation = q;
    bd.rolling_resistance = 0.05f;
    p3_body *b = p3_world_create_body(world, &bd);
    if (b) {
        body_color[b->index] = color;
        body_sound_time[b->index] = -1.0f;
        mesh_for(&shape);
    }
    return b;
}

static p3_shape random_shape(int kind)
{
    static const float radii[3] = { 0.25f, 0.35f, 0.5f };
    static const float boxes[4][3] = { { 0.4f, 0.4f, 0.4f }, { 0.5f, 0.25f, 0.35f }, { 0.3f, 0.3f, 0.6f }, { 0.6f, 0.15f, 0.6f } };
    static const float capsules[3][2] = { { 0.2f, 0.4f }, { 0.3f, 0.3f }, { 0.15f, 0.6f } };
    int pick = noise() % 4;
    if (kind == 0) return p3_sphere(radii[pick % 3]);
    if (kind == 1) return p3_box(p3_v3(boxes[pick][0], boxes[pick][1], boxes[pick][2]));
    return p3_capsule(capsules[pick % 3][0], capsules[pick % 3][1]);
}

static p3_quat random_orientation(void)
{
    return p3_q_axis_angle(p3_v3(frand(-1, 1), frand(-1, 1), frand(-1, 1)), frand(0.0f, 2.0f * PI));
}

static void drop(int kind, p3_vec3 at) { spawn(P3_DYNAMIC, random_shape(kind), at, random_orientation(), spawn_counter++ % 5); }

static void rain(void)
{
    for (int i = 0; i < 40; i++) drop(i % 3, p3_v3(frand(-13, 13), 8.0f + frand(0, 10), frand(-6, 6)));
}

static void pyramid(p3_vec3 base, int rows, int color_a, int color_b)
{
    const float h = 0.4f, gap = 0.02f;
    for (int row = 0; row < rows; row++)
        for (int i = 0; i < rows - row; i++) {
            float x = base.x + ((float)i - (float)(rows - row - 1) * 0.5f) * (2.0f * h + gap);
            spawn(P3_DYNAMIC, p3_box(p3_v3(h, h, h)), p3_v3(x, base.y + h + (float)row * (2.0f * h + gap), base.z),
                  p3_q_identity(), (row + i) % 2 ? color_a : color_b);
        }
}

/* a heavy ball on a chain of capsules, hung from the world */
static p3_body *wrecking_ball(p3_vec3 top, int links)
{
    const float r = 0.08f, half = 0.17f, step = 2.0f * (half + r);
    p3_body *previous = NULL;
    for (int i = 0; i <= links; i++) {
        p3_vec3 anchor = p3_v3(top.x, top.y - step * (float)i, top.z);
        p3_body *b;
        if (i < links) {
            b = spawn(P3_DYNAMIC, p3_capsule(r, half), p3_v3(anchor.x, anchor.y - 0.5f * step, anchor.z), p3_q_identity(), C_GREY);
        } else {
            p3_body_def bd = p3_body_def_default();
            bd.shape = p3_sphere(0.55f);
            bd.position = p3_v3(anchor.x, anchor.y - 0.55f, anchor.z);
            bd.density = 4000.0f;
            b = p3_world_create_body(world, &bd);
            if (b) {
                body_color[b->index] = C_DARK;
                body_sound_time[b->index] = -1.0f;
                mesh_for(&bd.shape);
            }
        }
        if (!b) return NULL;
        p3_joint_def jd = p3_joint_def_default();
        jd.type = P3_JOINT_BALL;
        jd.a = previous;
        jd.b = b;
        jd.anchor = anchor;
        jd.enable_motor = 1; /* links that rub: the swing dies down */
        jd.max_motor_force = 2.0f;
        p3_world_create_joint(world, &jd);
        previous = b;
    }
    return previous;
}

/* a 1 t car: a chassis on four ray cast wheels, a light cabin welded on top */
static p3_vehicle *spawn_car(p3_vec3 at, p3_vec3 forward)
{
    p3_quat q = p3_q_axis_angle(p3_v3(0, 1, 0), atan2f(forward.x, forward.z));
    p3_body_def bd = p3_body_def_default();
    bd.shape = p3_box(p3_v3(0.75f, 0.3f, 1.9f));
    bd.position = at;
    bd.orientation = q;
    bd.density = 1000.0f / (1.5f * 0.6f * 3.8f);
    p3_body *chassis = p3_world_create_body(world, &bd);
    if (!chassis) return NULL;
    body_color[chassis->index] = C_RED;
    body_sound_time[chassis->index] = -1.0f;
    mesh_for(&bd.shape);
    bd.shape = p3_box(p3_v3(0.62f, 0.25f, 0.9f));
    bd.position = p3_add(at, p3_rotate(q, p3_v3(0.0f, 0.55f, -0.3f)));
    bd.density = 40.0f;
    p3_body *cabin = p3_world_create_body(world, &bd);
    if (cabin) {
        body_color[cabin->index] = C_WHITE;
        body_sound_time[cabin->index] = -1.0f;
        mesh_for(&bd.shape);
        p3_joint_def jd = p3_joint_def_default();
        jd.type = P3_JOINT_FIXED;
        jd.a = chassis;
        jd.b = cabin;
        jd.anchor = bd.position;
        p3_world_create_joint(world, &jd);
    }
    p3_vehicle_def vd = p3_vehicle_def_default();
    vd.chassis = chassis;
    vd.wheel_count = 4; /* 0 front left, 1 front right, 2 rear left, 3 rear right */
    for (int i = 0; i < 4; i++) {
        p3_wheel_def *w = &vd.wheels[i];
        w->position = p3_v3((i & 1 ? -0.5f : 0.5f) * CAR_TRACK, -0.2f, (i < 2 ? 0.5f : -0.5f) * CAR_BASE);
        w->radius = CAR_RADIUS;
        w->rest_length = 0.32f;
        w->stiffness = 32000.0f;
        w->damping = 3000.0f;
    }
    return p3_world_create_vehicle(world, &vd);
}

/* throttle 1 forward, -1 brake and then reverse; turn 1 left, -1 right, the steering following it at a steady rate
   and turning less at speed (Ackermann); four-wheel drive, 40 % front */
static void drive_car(float throttle, float turn, int handbrake, float dt)
{
    if (!car) return;
    float speed = p3_vehicle_speed(car);
    float step = 3.0f * dt;
    car_steering += p3_clampf(turn - car_steering, -step, step);
    float lock = 0.6f / (1.0f + 0.08f * fabsf(speed)), angle = car_steering * lock;
    float inner = 0.0f, outer = 0.0f;
    if (fabsf(angle) > 1e-4f) {
        float radius = CAR_BASE / tanf(fabsf(angle));
        inner = atanf(CAR_BASE / (radius - 0.5f * CAR_TRACK));
        outer = atanf(CAR_BASE / (radius + 0.5f * CAR_TRACK));
    }
    float sign = angle < 0.0f ? -1.0f : 1.0f;
    car->wheels[0].steering = sign * (angle > 0.0f ? inner : outer);
    car->wheels[1].steering = sign * (angle > 0.0f ? outer : inner);
    float drive = 0.0f, brake = 0.0f;
    if (throttle > 0.0f) {
        if (speed < -0.5f) brake = 3000.0f; else drive = throttle;
    } else if (throttle < 0.0f) {
        if (speed > 0.5f) brake = 2500.0f * -throttle; else drive = 0.6f * throttle;
    }
    car_throttle = fabsf(drive);
    float torque = 2600.0f * drive * p3_maxf(1.0f - fabsf(speed) / 30.0f, 0.0f);
    for (int i = 0; i < 4; i++) {
        car->wheels[i].drive_torque = torque * (i < 2 ? 0.2f : 0.3f);
        car->wheels[i].brake_torque = brake * (i < 2 ? 0.6f : 0.4f);
    }
    if (handbrake) car->wheels[2].brake_torque = car->wheels[3].brake_torque = 4000.0f;
}

/* round the oval: steer at a point ahead on it, 22 m/s on the straights, 9.5 in the bends (braking into them, the tyres
   scrub), braking at 5 m/s^2 before them */
static void autopilot(float dt)
{
    if (!car) return;
    p3_vec3 pos = car->chassis->position, p, d;
    float k, best = pilot.s, best_d = 1e30f;
    for (float o = -2.0f; o <= 8.0f; o += 0.25f) {
        track_at(pilot.s + o, &p, &d, &k);
        float dx = p.x - pos.x, dz = p.z - pos.z;
        if (dx * dx + dz * dz < best_d) { best_d = dx * dx + dz * dz; best = pilot.s + o; }
    }
    if (best_d > 64.0f) /* lost (pushed off, driven away): look along the whole track */
        for (float s = 0.0f; s < TRACK_LENGTH; s += 1.0f) {
            track_at(s, &p, &d, &k);
            float dx = p.x - pos.x, dz = p.z - pos.z;
            if (dx * dx + dz * dz < best_d) { best_d = dx * dx + dz * dz; best = s; }
        }
    pilot.s = fmodf(best + TRACK_LENGTH, TRACK_LENGTH);
    float speed = p3_vehicle_speed(car);
    track_at(pilot.s + 5.0f + 0.35f * fabsf(speed), &p, &d, &k);
    p3_vec3 f = p3_rotate(car->chassis->orientation, car->forward);
    p3_vec3 to = p3_normalize(p3_v3(p.x - pos.x, 0.0f, p.z - pos.z));
    float angle = atan2f(f.z * to.x - f.x * to.z, f.x * to.x + f.z * to.z);
    float allowed = 22.0f;
    for (float o = 0.0f; o <= 48.0f; o += 3.0f) {
        track_at(pilot.s + o, &p, &d, &k);
        float v = k > 0.0f ? 9.5f : 22.0f;
        allowed = p3_minf(allowed, sqrtf(v * v + 2.0f * 5.0f * o));
    }
    float throttle = speed < allowed - 0.5f ? 1.0f : speed > allowed + 1.0f ? -0.6f : 0.25f;
    drive_car(throttle, p3_clampf(angle * 2.2f, -1.0f, 1.0f), 0, dt);
}

/* the drone: a figure of eight 48 m by 16 m, 4.2 m up, once in 7.5 s; over the fountain at 24 m/s every 3.75 s */
#define DRONE_PERIOD 7.5f
static void drone_at(float t, p3_vec3 *p, p3_vec3 *v)
{
    float w = 2.0f * PI / DRONE_PERIOD, a = w * t;
    *p = p3_v3(24.0f * sinf(a), 4.2f + 0.8f * sinf(3.0f * a), 8.0f * sinf(2.0f * a));
    *v = p3_v3(24.0f * w * cosf(a), 2.4f * w * cosf(3.0f * a), 16.0f * w * cosf(2.0f * a));
}

static void build_hall(void)
{
    const float h = 0.5f * HALL_HEIGHT, depth = 0.5f * (HALL_FRONT - HALL_BACK), mid = 0.5f * (HALL_FRONT + HALL_BACK);
    const float side = 0.5f * (HALL_X - DOOR_HALF);
    spawn(P3_STATIC, p3_box(p3_v3(HALL_X + HALL_WALL, h, HALL_WALL)), p3_v3(0.0f, h, HALL_BACK), p3_q_identity(), C_BRICK);
    for (int s = -1; s <= 1; s += 2) {
        spawn(P3_STATIC, p3_box(p3_v3(HALL_WALL, h, depth + HALL_WALL)), p3_v3((float)s * HALL_X, h, mid), p3_q_identity(), C_BRICK);
        spawn(P3_STATIC, p3_box(p3_v3(side, h, HALL_WALL)), p3_v3((float)s * (DOOR_HALF + side), h, HALL_FRONT), p3_q_identity(),
              C_BRICK);
    }
    spawn(P3_STATIC, p3_box(p3_v3(DOOR_HALF, 0.5f * (HALL_HEIGHT - DOOR_HEIGHT), HALL_WALL)),
          p3_v3(0.0f, 0.5f * (HALL_HEIGHT + DOOR_HEIGHT), HALL_FRONT), p3_q_identity(), C_BRICK);
    spawn(P3_STATIC, p3_box(p3_v3(HALL_X + HALL_WALL, 0.2f, depth + HALL_WALL)), p3_v3(0.0f, HALL_HEIGHT + 0.2f, mid),
          p3_q_identity(), C_BRICK);
    /* the radio on a pedestal near the back */
    spawn(P3_STATIC, p3_box(p3_v3(0.4f, 0.5f, 0.4f)), p3_v3(radio_spot.x, 0.5f, radio_spot.z - 0.4f), p3_q_identity(), C_STONE);
    radio_body = spawn(P3_STATIC, p3_box(p3_v3(0.35f, 0.22f, 0.15f)), p3_v3(radio_spot.x, 1.22f, radio_spot.z - 0.4f),
                       p3_q_identity(), C_RED);
    /* a wall of boxes and a wrecking ball hung from the roof beside it */
    pyramid(p3_v3(3.6f, 0.0f, -28.0f), 5, C_YELLOW, C_WHITE);
    wrecker = wrecking_ball(p3_v3(0.0f, HALL_HEIGHT - 0.1f, -28.0f), 6);
}

static void reset_world(void)
{
    held = NULL;
    car = NULL;
    wrecker = NULL;
    car_steering = car_throttle = 0.0f;
    p3_world_clear(world);
    noise_state = 7;
    spawn_counter = 0;
    world_time = 0.0f;
    memset(whistle_body, 0, sizeof whistle_body);
    memset(rings, 0, sizeof rings);
    for (int i = 0; i < SOURCE_COUNT; i++)
        if (i >= SRC_WHISTLE) sound.sources[i].play_count = 0;

    p3_body_def bd = p3_body_def_default();
    bd.type = P3_STATIC;
    bd.shape = p3_box(p3_v3(GROUND_HALF, 0.5f, GROUND_HALF));
    bd.position = p3_v3(0.0f, -0.5f, 0.0f);
    bd.friction = 1.0f;
    ground = p3_world_create_body(world, &bd);
    if (ground) body_color[ground->index] = C_NONE;

    build_hall();
    /* the fountain's basin and its plinth */
    for (int s = -1; s <= 1; s += 2) {
        spawn(P3_STATIC, p3_box(p3_v3(1.9f, 0.25f, 0.2f)), p3_v3(0.0f, 0.25f, 1.7f * (float)s), p3_q_identity(), C_STONE);
        spawn(P3_STATIC, p3_box(p3_v3(0.2f, 0.25f, 1.5f)), p3_v3(1.7f * (float)s, 0.25f, 0.0f), p3_q_identity(), C_STONE);
    }
    spawn(P3_STATIC, p3_box(p3_v3(0.3f, 0.45f, 0.3f)), p3_v3(0.0f, 0.45f, 0.0f), p3_q_identity(), C_STONE);
    /* outside: a pyramid, a tower of planks, capsules lying about, spheres */
    pyramid(p3_v3(-10.0f, 0.0f, 3.5f), 4, C_RED, C_YELLOW);
    for (int i = 0; i < 8; i++)
        spawn(P3_DYNAMIC, p3_box(p3_v3(0.6f, 0.15f, 0.6f)), p3_v3(-9.0f, 0.15f + 0.31f * (float)i, -3.0f),
              p3_q_axis_angle(p3_v3(0, 1, 0), (float)i * 0.3f), 2 + (i & 1));
    for (int i = 0; i < 6; i++)
        spawn(P3_DYNAMIC, p3_capsule(0.2f, 0.6f), p3_v3(12.0f + (float)(i % 3) * 0.5f, 0.3f + (float)(i / 3) * 0.45f, -5.0f),
              p3_q_axis_angle(p3_v3(1, 0, 0), PI * 0.5f), C_PURPLE);
    for (int i = 0; i < 4; i++) spawn(P3_DYNAMIC, p3_sphere(0.35f), p3_v3(4.0f + 1.2f * (float)i, 0.35f, -4.0f), p3_q_identity(), i);

    p3_vec3 p, d;
    float k;
    pilot.s = 8.0f;
    track_at(pilot.s, &p, &d, &k);
    car = spawn_car(p3_v3(p.x, 0.9f, p.z), d);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* impacts: what the contacts of each step sound like                                                           */
/* ------------------------------------------------------------------------------------------------------------ */

static float occlusion_to(p3_vec3 to, const p3_body *ignore);

static void start_impact(p3_vec3 at, int material, float pitch, float gain)
{
    int i = SRC_IMPACT + next_impact;
    next_impact = (next_impact + 1) % IMPACTS;
    a3_source *s = &sound.sources[i];
    s->buffer = &buf_impact[material];
    s->position = av(p3_add(at, p3_v3(0.0f, 0.05f, 0.0f)));
    s->pitch = pitch;
    s->gain = gain;
    s->play_count = ++play_counter;
    impact_time[i] = world_time;
    occlusion_now[i] = settings.occlusion ? occlusion_to(at, NULL) : 0.0f; /* at once: it is short */
    ring *r = &rings[next_ring];
    next_ring = (next_ring + 1) % RINGS;
    r->position = at;
    r->time = world_time;
    r->strength = p3_clampf(gain, 0.15f, 1.0f);
    r->source = i;
    r->play_count = s->play_count;
}

static float shape_size(const p3_shape *s)
{
    if (s->type == P3_SHAPE_SPHERE) return s->radius;
    if (s->type == P3_SHAPE_CAPSULE) return s->radius + s->half_height;
    return p3_len(s->half_extents);
}

static int is_car(const p3_body *b)
{
    return car && (b == car->chassis || (b->type == P3_DYNAMIC && body_color[b->index] == C_WHITE && b->mass < 100.0f));
}

/* After a step: every manifold whose bodies were coming together before it, at more than 1 m/s, is an impact. The
   six hardest of a step sound, a body at most once in 80 ms. */
static void detect_impacts(void)
{
    typedef struct { p3_vec3 at; float speed; p3_body *body, *other; } hit;
    hit hits[6];
    int count = 0, n;
    const p3_manifold *ms = p3_world_manifolds(world, &n);
    for (int i = 0; i < n; i++) {
        const p3_manifold *m = &ms[i];
        if (m->count == 0) continue;
        int best = -1;
        for (int k = 0; k < m->count; k++)
            if (m->points[k].depth > -0.02f && (best < 0 || m->points[k].normal_impulse > m->points[best].normal_impulse)) best = k;
        if (best < 0) continue;
        p3_vec3 at = m->points[best].point;
        p3_vec3 va = p3_v3_zero(), vb = p3_v3_zero();
        if (m->a->type != P3_STATIC)
            va = p3_add(pre_linear[m->a->index], p3_cross(pre_angular[m->a->index], p3_sub(at, m->a->position)));
        if (m->b->type != P3_STATIC)
            vb = p3_add(pre_linear[m->b->index], p3_cross(pre_angular[m->b->index], p3_sub(at, m->b->position)));
        float speed = -p3_dot(p3_sub(vb, va), m->normal);
        if (speed < 1.0f) continue;
        /* the body that rings: the lighter dynamic one */
        p3_body *body = m->a, *other = m->b;
        if (body->type != P3_DYNAMIC || (other->type == P3_DYNAMIC && other->mass < body->mass)) { body = m->b; other = m->a; }
        if (body->type != P3_DYNAMIC) continue;
        if (world_time - body_sound_time[body->index] < 0.08f) continue;
        if (other->type == P3_DYNAMIC && world_time - body_sound_time[other->index] < 0.08f) continue;
        hit h = { at, speed, body, other };
        if (count < 6) hits[count++] = h;
        else {
            int weakest = 0;
            for (int k = 1; k < 6; k++)
                if (hits[k].speed < hits[weakest].speed) weakest = k;
            if (speed > hits[weakest].speed) hits[weakest] = h;
        }
    }
    for (int i = 0; i < count; i++) {
        hit *h = &hits[i];
        if (world_time - body_sound_time[h->body->index] < 0.08f) continue; /* two hits of one body in this step */
        body_sound_time[h->body->index] = world_time;
        if (h->other->type == P3_DYNAMIC) body_sound_time[h->other->index] = world_time;
        const p3_shape *s = &h->body->shape;
        float size = shape_size(s);
        int material = s->type == P3_SHAPE_SPHERE ? MAT_METAL : s->type == P3_SHAPE_BOX ? MAT_WOOD : MAT_STONE;
        float pitch = material == MAT_METAL ? 0.3f / size : material == MAT_WOOD ? 0.45f / size : 0.5f / size;
        if (is_car(h->body) || is_car(h->other)) { material = MAT_CRASH; pitch = 1.0f; }
        pitch = p3_clampf(pitch, 0.4f, 2.4f) * frand(0.94f, 1.06f);
        float loud = powf(p3_clampf((h->speed - 0.6f) / 6.0f, 0.0f, 1.0f), 1.3f);
        float weight = p3_clampf(powf(h->body->mass / 30.0f, 0.3f), 0.4f, 1.6f);
        start_impact(h->at, material, pitch, p3_clampf(loud * weight, 0.03f, 1.5f));
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the step                                                                                                     */
/* ------------------------------------------------------------------------------------------------------------ */

static r3_emitter water, trail;
static r3_particle water_particles[600], trail_particles[160];
static r3_sprite water_sprites[600], trail_sprites[160];

static void make_emitters(void)
{
    r3_emitter_desc d;
    memset(&d, 0, sizeof d);
    d.rate = 420.0f;
    d.position = r3_vec3_make(0.0f, 0.9f, 0.0f);
    d.position_spread = r3_vec3_make(0.05f, 0.0f, 0.05f);
    d.direction = r3_vec3_make(0.0f, 1.0f, 0.0f);
    d.spread = 0.16f;
    d.speed_min = 5.0f;
    d.speed_max = 6.2f;
    d.life_min = 1.1f;
    d.life_max = 1.35f;
    d.gravity = r3_vec3_make(0.0f, -9.81f, 0.0f);
    d.size_start = 0.07f;
    d.size_end = 0.2f;
    d.color_start = r3_vec3_make(0.78f, 0.9f, 1.0f);
    d.color_end = r3_vec3_make(0.9f, 0.96f, 1.0f);
    d.alpha_start = 0.6f;
    d.alpha_end = 0.0f;
    d.texture = &disc_texture;
    d.blend = R3_BLEND_ALPHA;
    r3_emitter_init(&water, &d, water_particles, water_sprites, 600, 11);
    memset(&d, 0, sizeof d);
    d.rate = 140.0f;
    d.direction = r3_vec3_make(0.0f, -1.0f, 0.0f);
    d.spread = 3.2f;
    d.speed_min = 0.1f;
    d.speed_max = 0.4f;
    d.life_min = 0.35f;
    d.life_max = 0.6f;
    d.size_start = 0.35f;
    d.size_end = 0.05f;
    d.color_start = r3_vec3_make(1.0f, 0.55f, 0.2f);
    d.color_end = r3_vec3_make(0.6f, 0.15f, 0.1f);
    d.alpha_start = 0.9f;
    d.alpha_end = 0.0f;
    d.texture = &disc_texture;
    d.blend = R3_BLEND_ADD;
    r3_emitter_init(&trail, &d, trail_particles, trail_sprites, 160, 5);
}

static void drag(float dt);

static void physics_step(int drive_by_keys)
{
    int capacity = p3_world_body_capacity(world);
    for (int i = 0; i < capacity; i++) {
        p3_body *b = p3_world_body(world, i);
        if (!b) continue;
        pre_linear[i] = b->linear_velocity;
        pre_angular[i] = b->angular_velocity;
    }
    if (drive_by_keys && !settings.autopilot)
        drive_car((float)(key_held[VK_UP] - key_held[VK_DOWN]), (float)(key_held[VK_LEFT] - key_held[VK_RIGHT]), 0, FIXED_DT);
    else if (settings.autopilot)
        autopilot(FIXED_DT);
    else
        drive_car(0.0f, 0.0f, 0, FIXED_DT);
    drag(FIXED_DT);
    p3_world_step(world, FIXED_DT);
    world_time += FIXED_DT;
    detect_impacts();

    p3_vec3 p, v;
    drone_at(world_time, &p, &v);
    trail.desc.position = rv(p3_add(p, p3_v3(0.0f, -0.1f, 0.0f)));
    r3_emitter_update(&water, FIXED_DT);
    r3_emitter_update(&trail, FIXED_DT);

    /* whatever fell off the world goes */
    for (int i = 0; i < capacity; i++) {
        p3_body *b = p3_world_body(world, i);
        if (!b || b->type != P3_DYNAMIC || b->position.y > -20.0f) continue;
        if (b == held) held = NULL;
        if (car && b == car->chassis) car = NULL;
        for (int k = 0; k < WHISTLES; k++)
            if (whistle_body[k] == b) whistle_body[k] = NULL;
        p3_world_destroy_body(world, b);
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* camera, buffers                                                                                              */
/* ------------------------------------------------------------------------------------------------------------ */

static const int resolutions[][2] = { { 480, 270 }, { 640, 360 }, { 800, 450 }, { 960, 540 }, { 1280, 720 } };
#define RESOLUTION_COUNT 5
static int resolution = 3;
static int width, height;
static uint16_t *color_buffer, *depth_buffer;
static uint8_t *stencil_buffer;
static r3_clip_vertex *scratch;
static const int scratch_capacity = 16384;
static r3_context ctx;
static r3_ui ui;
static float fov = 65.0f * PI / 180.0f;
static struct { p3_vec3 eye; float yaw, pitch; } camera;
static p3_vec3 listener_velocity, last_eye;

static void set_resolution(int index)
{
    resolution = index < 0 ? 0 : index >= RESOLUTION_COUNT ? RESOLUTION_COUNT - 1 : index;
    width = resolutions[resolution][0];
    height = resolutions[resolution][1];
    free(color_buffer);
    free(depth_buffer);
    free(stencil_buffer);
    color_buffer = (uint16_t *)malloc((size_t)width * height * sizeof *color_buffer);
    depth_buffer = (uint16_t *)malloc((size_t)width * height * sizeof *depth_buffer);
    stencil_buffer = (uint8_t *)malloc((size_t)width * height);
    r3_init(&ctx, width, height, color_buffer, depth_buffer, stencil_buffer, scratch, scratch_capacity);
    int scale = height / 300;
    r3_ui_init(&ui, &ctx, scale < 1 ? 1 : scale);
    ui.safe_percent = 1;        /* the HUD near the edges: this is a window, not a TV */
    ui.style.animations = 1;    /* widgets fade as the mouse goes over them, notices slide in */
}

static p3_vec3 camera_forward(void)
{
    float cp = cosf(camera.pitch);
    return p3_v3(sinf(camera.yaw) * cp, sinf(camera.pitch), -cosf(camera.yaw) * cp);
}

static void camera_look_at(p3_vec3 eye, p3_vec3 target)
{
    p3_vec3 d = p3_normalize(p3_sub(target, eye));
    camera.eye = eye;
    camera.yaw = atan2f(d.x, -d.z);
    camera.pitch = asinf(p3_clampf(d.y, -1.0f, 1.0f));
}

static void follow_car(float dt)
{
    if (!car || !settings.follow) return;
    const p3_body *c = car->chassis;
    p3_vec3 fwd = p3_rotate(c->orientation, car->forward);
    fwd = p3_normalize(p3_v3(fwd.x, 0.0f, fwd.z));
    p3_vec3 want = p3_add(c->position, p3_v3(-7.5f * fwd.x, 3.0f, -7.5f * fwd.z));
    p3_vec3 eye = p3_lerp(camera.eye, want, 1.0f - expf(-4.0f * dt));
    camera_look_at(eye, p3_add(c->position, p3_v3(2.0f * fwd.x, 0.6f, 2.0f * fwd.z)));
}

static p3_vec3 pixel_ray(int x, int y)
{
    p3_vec3 f = camera_forward();
    p3_vec3 right = p3_normalize(p3_cross(f, p3_v3(0, 1, 0)));
    p3_vec3 up = p3_cross(right, f);
    float t = tanf(fov * 0.5f), aspect = (float)width / (float)height;
    float nx = (2.0f * ((float)x + 0.5f) / (float)width - 1.0f) * t * aspect;
    float ny = (1.0f - 2.0f * ((float)y + 0.5f) / (float)height) * t;
    return p3_normalize(p3_add(f, p3_add(p3_scale(right, nx), p3_scale(up, ny))));
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the sound of the frame: the listener, every source, the room                                                 */
/* ------------------------------------------------------------------------------------------------------------ */

static float hall_presence;              /* 0 outside .. 1 inside the hall, smoothed */

static int inside_hall(p3_vec3 p)
{
    return fabsf(p.x) < HALL_X - HALL_WALL && p.z < HALL_FRONT - HALL_WALL && p.z > HALL_BACK + HALL_WALL &&
           p.y < HALL_HEIGHT;
}

/* How much of the way from the listener to a point is blocked by the static world (the hall, the basin): three rays,
   to the point and half a metre either side of it. */
static float occlusion_to(p3_vec3 to, const p3_body *ignore)
{
    p3_vec3 from = camera.eye, d = p3_sub(to, from);
    if (p3_len2(d) < 0.01f) return 0.0f;
    p3_vec3 side = d.x * d.x + d.z * d.z > 1e-4f ? p3_scale(p3_normalize(p3_v3(-d.z, 0.0f, d.x)), 0.5f) : p3_v3(0.5f, 0.0f, 0.0f);
    int blocked = 0;
    for (int k = -1; k <= 1; k++) {
        p3_vec3 target = p3_madd(to, side, (float)k);
        p3_raycast_hit hit;
        if (p3_world_raycast(world, from, p3_sub(target, from), 1.0f, ignore, &hit) && hit.distance < 0.97f &&
            hit.body != ground && hit.body->type == P3_STATIC)
            blocked++;
    }
    return (float)blocked / 3.0f;
}

static void sound_defaults(void)
{
    memset(&sound, 0, sizeof sound);
    for (int i = 0; i < SOURCE_COUNT; i++) {
        a3_source *s = &sound.sources[i];
        a3_source_init(s);
        s->reference_distance = 1.5f;
        s->max_distance = 120.0f;
        s->reverb_send = 0.35f;
    }
    a3_source *s = &sound.sources[SRC_RADIO];
    s->buffer = &buf_radio;
    s->looping = 1;
    s->gain = radio_gain;
    s->distance_model = A3_DISTANCE_LINEAR; /* the hall's: silent 28 m away, not music over the whole place */
    s->reference_distance = 2.5f;
    s->max_distance = 28.0f;
    s->reverb_send = 0.5f;
    s->priority = 6.0f;
    s = &sound.sources[SRC_FOUNTAIN];
    s->buffer = &buf_fountain;
    s->looping = 1;
    s->gain = 0.7f;
    s->radius = 2.5f;
    s->reference_distance = 2.5f;
    s->reverb_send = 0.2f;
    s->priority = 5.0f;
    s = &sound.sources[SRC_DRONE];
    s->buffer = &buf_drone;
    s->looping = 1;
    s->gain = 0.7f;
    s->reference_distance = 3.0f;
    s->reverb_send = 0.25f;
    s->priority = 6.0f;
    s = &sound.sources[SRC_ENGINE];
    s->buffer = &buf_engine;
    s->looping = 1;
    s->reference_distance = 4.0f;
    s->reverb_send = 0.25f;
    s->priority = 7.0f;
    s = &sound.sources[SRC_TYRES];
    s->buffer = &buf_tyres;
    s->looping = 1;
    s->gain = 0.0f;
    s->reference_distance = 3.0f;
    s->reverb_send = 0.2f;
    s->priority = 3.0f;
    for (int k = 0; k < WHISTLES; k++) {
        s = &sound.sources[SRC_WHISTLE + k];
        s->buffer = &buf_whistle;
        s->looping = 1;
        s->reference_distance = 2.0f;
        s->priority = 2.0f;
        s->reverb_send = 0.2f;
    }
    for (int k = 0; k < UI_VOICES; k++) { /* the menu's: in the head, dry, never dropped by the limit */
        s = &sound.sources[SRC_UI + k];
        s->relative = 1;
        s->position = a3_vec3_make(0.0f, 0.0f, -1.0f);
        s->distance_model = A3_DISTANCE_NONE;
        s->reverb_send = 0.0f;
        s->priority = 20.0f;
        s->gain = 0.6f;
    }
    sound.listener.forward = a3_vec3_make(0.0f, 0.0f, -1.0f);
    sound.listener.up = a3_vec3_make(0.0f, 1.0f, 0.0f);
    sound.listener.head_radius = 0.0875f;
    sound.listener.gain = MASTER_GAIN * settings.volume;
}

static void play(int i, int on)
{
    a3_source *s = &sound.sources[i];
    if (on && s->play_count == 0) s->play_count = ++play_counter;
    if (!on) s->play_count = 0;
}

/* The radio goes on and off the way a radio does: off, it plays on silently (gain 0, which the voice limit counts
   as nothing), so on again it comes in where the song has got to; it fades in and out over a quarter of a second.
   Key 6, the panel's checkbox or a click on the radio itself switch it; a notice says which it is now. */
static float radio_level = 1.0f;

/* dt: since the last call (for smoothing; the listener's velocity is how far the camera moved) */
static void update_sound(float dt)
{
    if (dt > 0.0f) {
        p3_vec3 v = p3_scale(p3_sub(camera.eye, last_eye), 1.0f / dt);
        if (p3_len2(v) > 60.0f * 60.0f) v = p3_v3_zero(); /* a cut, not a move */
        listener_velocity = p3_lerp(listener_velocity, v, 0.3f);
    }
    last_eye = camera.eye;
    a3_listener *l = &sound.listener;
    l->position = av(camera.eye);
    l->forward = av(camera_forward());
    l->up = a3_vec3_make(0.0f, 1.0f, 0.0f);
    l->velocity = av(listener_velocity);
    l->gain = MASTER_GAIN * settings.volume;

    p3_vec3 p, v;
    radio_level = dt > 0.0f ? p3_clampf(radio_level + (settings.radio ? dt : -dt) / 0.25f, 0.0f, 1.0f) : (float)settings.radio;
    play(SRC_RADIO, 1); /* off is silent, not stopped */
    sound.sources[SRC_RADIO].gain = radio_gain * radio_level;
    sound.sources[SRC_RADIO].position = av(radio_spot);
    play(SRC_FOUNTAIN, 1);
    sound.sources[SRC_FOUNTAIN].position = av(fountain_spot);
    drone_at(world_time, &p, &v);
    play(SRC_DRONE, 1);
    sound.sources[SRC_DRONE].position = av(p);
    sound.sources[SRC_DRONE].velocity = av(v);

    /* the car: the engine's pitch from the rear wheels' spin through four made-up gears, its loudness from the
       throttle; the tyres from how fast they slide */
    play(SRC_ENGINE, car != NULL);
    play(SRC_TYRES, car != NULL);
    if (car) {
        a3_source *engine = &sound.sources[SRC_ENGINE], *tyres = &sound.sources[SRC_TYRES];
        float wheel = 0.5f * (fabsf(car->wheels[2].spin) + fabsf(car->wheels[3].spin)) * CAR_RADIUS;
        int gear = wheel < 7.0f ? 0 : wheel < 13.0f ? 1 : wheel < 19.0f ? 2 : 3;
        static const float gear_low[4] = { 0.0f, 7.0f, 13.0f, 19.0f }, gear_high[4] = { 7.0f, 13.0f, 19.0f, 30.0f };
        float rev = p3_clampf((wheel - gear_low[gear]) / (gear_high[gear] - gear_low[gear]), 0.0f, 1.0f);
        engine->pitch = 0.7f + 0.15f * (float)gear + 1.1f * rev;
        engine->gain = 0.45f + 0.5f * car_throttle;
        engine->position = av(car->chassis->position);
        engine->velocity = av(car->chassis->linear_velocity);
        float slip = 0.0f;
        for (int i = 0; i < 4; i++)
            if (car->wheels[i].contact)
                slip = p3_maxf(slip, fabsf(car->wheels[i].lateral_slip) + 0.5f * fabsf(car->wheels[i].longitudinal_slip));
        float target = p3_clampf((slip - 3.5f) / 4.0f, 0.0f, 0.6f);
        tyres->gain += (target - tyres->gain) * p3_minf(1.0f, dt * 12.0f);
        tyres->pitch = 0.9f + 0.1f * p3_clampf(slip / 5.0f, 0.0f, 1.0f);
        tyres->position = engine->position;
        tyres->velocity = engine->velocity;
    }
    for (int k = 0; k < WHISTLES; k++) {
        a3_source *s = &sound.sources[SRC_WHISTLE + k];
        p3_body *b = whistle_body[k];
        if (!b) { s->play_count = 0; continue; }
        float speed = p3_len(b->linear_velocity);
        s->position = av(b->position);
        s->velocity = av(b->linear_velocity);
        s->gain = 0.8f * p3_clampf((speed - 5.0f) / 20.0f, 0.0f, 1.0f);
        if (s->gain == 0.0f && world_time - body_sound_time[b->index] > 2.0f) whistle_body[k] = NULL; /* at rest */
    }

    /* every source that plays, against the walls, and how each is heard */
    for (int i = 0; i < SOURCE_COUNT; i++) {
        a3_source *s = &sound.sources[i];
        s->head_cues = (uint8_t)(settings.headphones ? A3_HEAD_ALL : 0);
        if (s->play_count == 0 || s->relative) { occlusion_now[i] = 0.0f; s->occlusion = 0.0f; continue; }
        if (i >= SRC_IMPACT && heard.state[i] == A3_VOICE_STOPPED && world_time - impact_time[i] > 0.25f) continue; /* over */
        float target = settings.occlusion ? occlusion_to(p3_v3(s->position.x, s->position.y, s->position.z),
                                                         i == SRC_RADIO ? radio_body : NULL) : 0.0f;
        occlusion_now[i] += (target - occlusion_now[i]) * p3_minf(1.0f, dt * 6.0f);
        s->occlusion = occlusion_now[i];
    }

    /* the room: outside a little open air, inside the hall a big one, faded between at the door */
    float inside = inside_hall(camera.eye) ? 1.0f : 0.0f;
    hall_presence += (inside - hall_presence) * p3_minf(1.0f, dt * 2.5f);
    float h = hall_presence;
    sound.reverb_on = settings.reverb;
    sound.reverb_decay = 0.7f + 2.5f * h;
    sound.reverb_damping = 0.55f - 0.3f * h;
    sound.reverb_gain = 0.1f + 0.26f * h;
    sound.reverb_early = 0.25f + 0.45f * h;
    sound.max_voices = voice_limits[settings.limit];
    sound.doppler_factor = settings.doppler ? 1.0f : 0.0f;
    sound.air_hf = settings.air ? 0.985f : 1.0f;
    publish_sound();
}

/* ------------------------------------------------------------------------------------------------------------ */
/* drawing                                                                                                      */
/* ------------------------------------------------------------------------------------------------------------ */

static r3_mat4 pose_matrix(p3_vec3 p, p3_quat q)
{
    p3_mat3 r = p3_q_to_mat3(q);
    r3_mat4 m = r3_mat4_identity();
    m.m[0] = r.c0.x; m.m[1] = r.c0.y; m.m[2] = r.c0.z;
    m.m[4] = r.c1.x; m.m[5] = r.c1.y; m.m[6] = r.c1.z;
    m.m[8] = r.c2.x; m.m[9] = r.c2.y; m.m[10] = r.c2.z;
    m.m[12] = p.x; m.m[13] = p.y; m.m[14] = p.z;
    return m;
}

/* the drone's parts: a body, two crossed arms, four rotors */
#define DRONE_PARTS 7
static int drone_parts(r3_mat4 *matrices, const r3_mesh **meshes)
{
    p3_vec3 p, v;
    drone_at(world_time, &p, &v);
    float heading = atan2f(v.x, v.z); /* nose down a little, into its flight */
    p3_quat q = p3_q_mul(p3_q_axis_angle(p3_v3(0, 1, 0), heading), p3_q_axis_angle(p3_v3(1, 0, 0), 0.25f));
    p3_shape body = p3_box(p3_v3(0.28f, 0.09f, 0.28f)), arm = p3_box(p3_v3(0.75f, 0.03f, 0.05f)), rotor = p3_sphere(0.16f);
    int n = 0;
    meshes[n] = mesh_for(&body);
    matrices[n++] = pose_matrix(p, q);
    for (int k = 0; k < 2; k++) {
        p3_quat qa = p3_q_mul(q, p3_q_axis_angle(p3_v3(0, 1, 0), PI * (0.25f + 0.5f * (float)k)));
        meshes[n] = mesh_for(&arm);
        matrices[n++] = pose_matrix(p, qa);
    }
    for (int k = 0; k < 4; k++) {
        float a = PI * (0.25f + 0.5f * (float)k);
        meshes[n] = mesh_for(&rotor);
        matrices[n++] = pose_matrix(p3_add(p, p3_rotate(q, p3_v3(0.75f * cosf(a), 0.06f, 0.75f * sinf(a)))), q);
    }
    return n;
}

static const r3_texture *texture_for(int color, int held_now)
{
    if (color == C_BRICK) return &brick_texture;
    return &checker[color][held_now];
}

static int is_heard(int state) { return state == A3_VOICE_PLAYING || state == A3_VOICE_FADING; }

/* the colour a sound is shown in: warm while heard, grey while virtual, bluer the more a wall is in the way */
static void sound_color(int i, uint8_t *r, uint8_t *g, uint8_t *b)
{
    float occ = occlusion_now[i];
    if (is_heard(heard.state[i])) {
        *r = (uint8_t)(255.0f - 165.0f * occ);
        *g = (uint8_t)(180.0f - 30.0f * occ);
        *b = (uint8_t)(70.0f + 185.0f * occ);
    } else {
        *r = 70; *g = 78; *b = 95;
    }
}

static r3_sprite sprites[256];
static int triangles_drawn;

static void render(void)
{
    p3_vec3 f = camera_forward();
    r3_mat4 view = r3_mat4_look_at(rv(camera.eye), rv(p3_add(camera.eye, f)), r3_vec3_make(0, 1, 0));
    r3_set_camera(&ctx, &view, fov, 0.1f);
    uint16_t sky = r3_rgb565(150, 185, 225);
    ctx.ambient = r3_vec3_make(0.34f, 0.36f, 0.42f);
    ctx.light_count = 1;
    r3_light *sun = &ctx.lights[0];
    memset(sun, 0, sizeof *sun);
    sun->type = R3_LIGHT_DIRECTIONAL;
    sun->direction = r3_vec3_normalize(r3_vec3_make(0.5f, -1.0f, -0.55f)); /* from the front of the hall */
    sun->color = r3_vec3_make(0.95f, 0.9f, 0.8f);
    ctx.shadow_brightness = 150;
    r3_set_fog(&ctx, sky, 60.0f, 115.0f);
    r3_clear(&ctx, sky);

    r3_mat4 identity = r3_mat4_identity();
    r3_draw_mesh(&ctx, &grass_render, &identity);
    r3_draw_mesh(&ctx, &track_render, &identity);
    triangles_drawn = grass_render.triangle_count + track_render.triangle_count;
    int capacity = p3_world_body_capacity(world);
    for (int i = 0; i < capacity; i++) {
        p3_body *b = p3_world_body(world, i);
        if (!b || body_color[i] == C_NONE) continue;
        const r3_mesh *source = mesh_for(&b->shape);
        if (!source) continue;
        r3_mesh m = *source;
        m.texture = texture_for(body_color[i], b == held);
        r3_mat4 matrix = pose_matrix(b->position, b->orientation);
        r3_draw_mesh(&ctx, &m, &matrix);
        triangles_drawn += m.triangle_count;
    }
    for (int i = 0; car && i < car->wheel_count; i++) {
        p3_vec3 p;
        p3_quat q;
        p3_vehicle_wheel_transform(car, i, &p, &q);
        r3_mat4 matrix = pose_matrix(p, q);
        r3_draw_mesh(&ctx, &tyre.mesh, &matrix);
    }
    r3_mat4 drone_m[DRONE_PARTS];
    const r3_mesh *drone_mesh[DRONE_PARTS];
    int parts = drone_parts(drone_m, drone_mesh);
    for (int i = 0; i < parts; i++) {
        if (!drone_mesh[i]) continue;
        r3_mesh m = *drone_mesh[i];
        m.texture = &checker[i == 0 ? C_DARK : i < 3 ? C_GREY : C_RED][0];
        r3_draw_mesh(&ctx, &m, &drone_m[i]);
    }
    /* the water in the basin */
    p3_shape water_shape = p3_box(p3_v3(1.5f, 0.02f, 1.5f));
    const r3_mesh *water_mesh = mesh_for(&water_shape);
    if (water_mesh) {
        r3_mesh m = *water_mesh;
        m.texture = &checker[C_WATER][0];
        r3_mat4 matrix = r3_mat4_translation(0.0f, 0.32f, 0.0f);
        r3_draw_mesh(&ctx, &m, &matrix);
    }

    if (settings.shadows) {
        for (int i = 0; i < capacity; i++) {
            p3_body *b = p3_world_body(world, i);
            if (!b || body_color[i] == C_NONE || body_color[i] == C_BRICK) continue;
            const r3_mesh *m = mesh_for(&b->shape);
            if (!m) continue;
            r3_mat4 matrix = pose_matrix(b->position, b->orientation);
            r3_draw_shadow_volume(&ctx, m, &matrix, sun, 15.0f);
        }
        for (int i = 0; car && i < car->wheel_count; i++) {
            p3_vec3 p;
            p3_quat q;
            p3_vehicle_wheel_transform(car, i, &p, &q);
            r3_mat4 matrix = pose_matrix(p, q);
            r3_draw_shadow_volume(&ctx, &tyre.mesh, &matrix, sun, 15.0f);
        }
        for (int i = 0; i < parts; i++)
            if (drone_mesh[i]) r3_draw_shadow_volume(&ctx, drone_mesh[i], &drone_m[i], sun, 15.0f);
        r3_apply_shadows(&ctx);
    }

    r3_emitter_draw(&ctx, &water);
    r3_emitter_draw(&ctx, &trail);

    /* the sounds: a glow on each continuous source, a ring where each impact was */
    int n = 0;
    if (settings.markers) {
        static const int marked[4] = { SRC_RADIO, SRC_FOUNTAIN, SRC_DRONE, SRC_ENGINE };
        for (int k = 0; k < 4; k++) {
            int i = marked[k];
            const a3_source *s = &sound.sources[i];
            if (s->play_count == 0 || s->gain <= 0.0f) continue;
            r3_sprite *sp = &sprites[n++];
            sp->position = r3_vec3_make(s->position.x, s->position.y + (i == SRC_ENGINE ? 1.4f : i == SRC_FOUNTAIN ? 1.4f : 0.45f),
                                        s->position.z);
            sp->size = (i == SRC_FOUNTAIN ? 1.2f : 0.7f) * (1.0f + 0.15f * sinf(world_time * 7.0f + (float)k));
            sound_color(i, &sp->r, &sp->g, &sp->b);
            sp->a = (uint8_t)(is_heard(heard.state[i]) ? 230 : 120);
        }
        r3_draw_sprites(&ctx, sprites, n, &disc_texture, R3_BLEND_ADD, 0);
        n = 0;
        for (int k = 0; k < RINGS && n < 256; k++) {
            const ring *r = &rings[k];
            float age = world_time - r->time;
            if (r->play_count == 0 || age < 0.0f || age > 0.7f) continue;
            r3_sprite *sp = &sprites[n++];
            sp->position = rv(p3_add(r->position, p3_v3(0.0f, 0.1f, 0.0f)));
            sp->size = 0.3f + age * (3.0f + 4.0f * r->strength);
            int live = sound.sources[r->source].play_count == r->play_count;
            if (live) sound_color(r->source, &sp->r, &sp->g, &sp->b);
            else { sp->r = 70; sp->g = 78; sp->b = 95; }
            sp->a = (uint8_t)(255.0f * (1.0f - age / 0.7f) * (0.4f + 0.6f * r->strength));
        }
        r3_draw_sprites(&ctx, sprites, n, &ring_texture, R3_BLEND_ADD, 0);
    }
    if (held) {
        r3_sprite s;
        s.position = rv(p3_body_to_world(held, held_anchor));
        s.size = 0.12f;
        s.r = s.g = s.b = s.a = 255;
        r3_draw_sprites(&ctx, &s, 1, NULL, R3_BLEND_OPAQUE, 0);
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the heads-up display: the radar, the level, the voices                                                       */
/* ------------------------------------------------------------------------------------------------------------ */

static void voice_counts(int *playing, int *virtual_count, int *active)
{
    *playing = *virtual_count = *active = 0;
    for (int i = 0; i < SOURCE_COUNT; i++) {
        int st = heard.state[i];
        if (st == A3_VOICE_STOPPED) continue;
        if (sound.sources[i].gain <= 0.0f) continue;
        (*active)++;
        if (is_heard(st)) (*playing)++;
        else (*virtual_count)++;
    }
}

/* Seen from above, the way you look up: every voice that plays, warm while heard, grey while virtual, blue behind
   a wall. 32 m to the edge. */
static void draw_radar(int x, int y, int size)
{
    int s = ui.scale, c = size / 2, cx = x + c, cy = y + c;
    const float range = 32.0f;
    r3_fill_rect(&ctx, x, y, size, size, r3_rgb565(16, 20, 30), 190);
    for (int ringi = 1; ringi <= 2; ringi++) {
        float r = (float)c * (float)ringi / 2.0f - 1.0f;
        for (int k = 0; k < 32; k++) {
            float a0 = 2.0f * PI * (float)k / 32.0f, a1 = 2.0f * PI * (float)(k + 1) / 32.0f;
            r3_draw_line_2d(&ctx, cx + (int)(r * cosf(a0)), cy + (int)(r * sinf(a0)), cx + (int)(r * cosf(a1)),
                            cy + (int)(r * sinf(a1)), r3_rgb565(60, 70, 90), 255);
        }
    }
    r3_draw_line_2d(&ctx, cx, cy, cx - c / 3, cy - c / 2, r3_rgb565(60, 70, 90), 255); /* the field of view */
    r3_draw_line_2d(&ctx, cx, cy, cx + c / 3, cy - c / 2, r3_rgb565(60, 70, 90), 255);
    p3_vec3 f = camera_forward();
    p3_vec3 ahead = p3_normalize(p3_v3(f.x, 0.0f, f.z)), right = p3_v3(-ahead.z, 0.0f, ahead.x);
    for (int i = 0; i < SOURCE_COUNT; i++) {
        const a3_source *src = &sound.sources[i];
        int st = heard.state[i];
        if (st == A3_VOICE_STOPPED || src->relative || src->gain <= 0.0f) continue;
        p3_vec3 d = p3_sub(p3_v3(src->position.x, src->position.y, src->position.z), camera.eye);
        float px = p3_dot(d, right) / range * (float)c, py = -p3_dot(d, ahead) / range * (float)c;
        float len = sqrtf(px * px + py * py), edge = (float)c - 3.0f * (float)s;
        if (len > edge) { px *= edge / len; py *= edge / len; }
        uint8_t r, g, b;
        sound_color(i, &r, &g, &b);
        int dot = (i < SRC_IMPACT ? 3 : 2) * s;
        r3_fill_rect(&ctx, cx + (int)px - dot / 2, cy + (int)py - dot / 2, dot, dot, r3_rgb565(r, g, b), 255);
    }
    r3_fill_rect(&ctx, cx - s, cy - s, 2 * s + 1, 2 * s + 1, r3_rgb565(255, 255, 255), 255); /* you */
}

static void draw_meters(int x, int y, int w)
{
    int s = ui.scale;
    for (int side = 0; side < 2; side++) {
        float db = 20.0f * log10f(fmaxf(heard.peak[side], 1e-5f));
        float fill = p3_clampf((db + 48.0f) / 48.0f, 0.0f, 1.0f);
        int yy = y + side * 5 * s;
        r3_fill_rect(&ctx, x, yy, w, 3 * s, r3_rgb565(30, 34, 44), 200);
        uint16_t col = db > -3.0f ? r3_rgb565(240, 90, 70) : db > -12.0f ? r3_rgb565(240, 200, 80) : r3_rgb565(100, 210, 130);
        r3_fill_rect(&ctx, x, yy, (int)(fill * (float)w), 3 * s, col, 255);
    }
}

/* the voices heard and the voices that play on silently, as a row of little squares */
static void draw_voice_strip(int x, int y)
{
    int s = ui.scale, playing, virtual_count, active;
    voice_counts(&playing, &virtual_count, &active);
    int k = 0;
    for (int i = 0; i < playing && k < 64; i++, k++) r3_fill_rect(&ctx, x + k * 4 * s, y, 3 * s, 3 * s, r3_rgb565(255, 180, 70), 255);
    for (int i = 0; i < virtual_count && k < 64; i++, k++) r3_fill_rect(&ctx, x + k * 4 * s, y, 3 * s, 3 * s, r3_rgb565(70, 78, 95), 255);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the tour                                                                                                     */
/* ------------------------------------------------------------------------------------------------------------ */

#define TOUR_LENGTH 82.0f
typedef struct { float begin, end; const char *title, *subtitle; } tour_caption;
static const tour_caption tour_captions[] = {
    { 1.4f, 7.4f, "A3DSR", "3D sound mixed in software - put on headphones" },
    { 9.5f, 16.6f, "Doppler", "The engine follows the wheels; its pitch drops as the car goes by" },
    { 18.0f, 24.6f, "Doppler, 24 m/s", "A drone on a figure of eight, right over your head" },
    { 26.0f, 33.6f, "Source radius", "The fountain is 2.5 m wide: inside it, it is all round you" },
    { 35.0f, 39.4f, "Occlusion", "P3DSR ray casts find the walls: the radio is muffled" },
    { 39.8f, 43.6f, "Through the door", "A clear line to the radio: its highs come back" },
    { 45.6f, 49.4f, "Reverb", "Inside the hall: early reflections and a 3 s tail" },
    { 49.8f, 54.6f, "Impacts", "Every collision is a voice: material, size and speed" },
    { 56.0f, 65.2f, "Voice limit", "40 bodies, 16 voices: the loudest heard, the rest virtual" },
    { 66.4f, 74.4f, "Head cues", "Interaural delay and head shadow for headphones (1: speakers)" },
    { 75.8f, 80.6f, "A3DSR", "github.com/Papaiart/a3dsr  -  drawn by R3DSR, simulated by P3DSR" },
};
#define TOUR_CAPTIONS (int)(sizeof tour_captions / sizeof tour_captions[0])
static const float tour_cuts[] = { 0.0f, 8.5f, 17.2f, 25.4f, 34.4f, 44.0f, 55.0f, 65.8f, 75.2f };
#define TOUR_SHOTS (int)(sizeof tour_cuts / sizeof tour_cuts[0])

static struct {
    int active, step, shot, limit;
    p3_vec3 look, anchor;
} tour;

static int tour_at(float seconds) { return tour.step == (int)(seconds / FIXED_DT + 0.5f); }

static float ease(float u)
{
    u = p3_clampf(u, 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}
static float between(float t, float a, float b) { return ease((t - a) / (b - a)); }

static void tour_step(void)
{
    if (tour_at(47.6f) && wrecker) p3_body_set_velocity(wrecker, p3_v3(-6.0f, 0.0f, 0.0f), p3_v3_zero()); /* back, then in */
    if (tour_at(55.6f)) rain();
    physics_step(0);
    tour.step++;
}

static void tour_start(void)
{
    reset_world();
    sound_defaults();
    settings.autopilot = 1;
    settings.follow = 0;
    settings.limit = 0;
    tour.active = 1;
    tour.step = 0;
    tour.shot = -1;
}

static void tour_stop(void) { tour.active = 0; }

static p3_vec3 orbit(p3_vec3 centre, float radius, float rise, float angle)
{
    return p3_add(centre, p3_v3(radius * sinf(angle), rise, radius * cosf(angle)));
}

static void tour_camera(float t, float dt)
{
    int shot = 0;
    while (shot + 1 < TOUR_SHOTS && t >= tour_cuts[shot + 1]) shot++;
    float u = t - tour_cuts[shot];
    int cut = shot != tour.shot;
    tour.shot = shot;
    p3_vec3 eye, look;
    int track = 0;
    switch (shot) {
    case 0: /* the whole place from high up, coming down */
        eye = orbit(p3_v3(0.0f, 0.0f, -6.0f), 46.0f - 12.0f * between(u, 0, 8.5f), 24.0f - 12.0f * between(u, 0, 8.5f),
                    0.6f - 0.5f * u / 8.5f);
        look = p3_v3(0.0f, 1.0f, -8.0f);
        break;
    case 1: /* by the track, 40 m ahead of the car: it comes, goes by, and goes */
        if (cut) {
            p3_vec3 p, d;
            float k;
            track_at(pilot.s + 40.0f, &p, &d, &k);
            p3_vec3 side = p3_v3(d.z, 0.0f, -d.x);
            if (p3_dot(side, p) < 0.0f) side = p3_neg(side); /* the outside of the oval */
            tour.anchor = p3_add(p3_madd(p, side, 5.0f), p3_v3(0.0f, 1.6f, 0.0f));
            tour.look = car ? car->chassis->position : p;
        }
        eye = tour.anchor;
        look = car ? p3_add(car->chassis->position, p3_v3(0.0f, 0.4f, 0.0f)) : p3_v3(0, 0, 0);
        track = 1;
        break;
    case 2: { /* under the drone's path, where it crosses the middle */
        p3_vec3 p, v;
        drone_at(world_time, &p, &v);
        eye = p3_v3(3.0f, 1.8f, 4.5f);
        look = p3_lerp(p3_v3(0.0f, 3.0f, 0.0f), p, 0.8f);
        track = 1;
        break;
    }
    case 3: /* walking through the fountain */
        eye = p3_lerp(p3_v3(0.4f, 1.7f, 10.0f), p3_v3(0.2f, 1.6f, 0.3f), between(u, 0.0f, 4.5f));
        eye = p3_lerp(eye, p3_v3(-0.2f, 1.7f, -7.0f), between(u, 5.2f, 9.0f));
        look = p3_add(eye, p3_v3(0.15f * sinf(u * 0.8f), -0.15f, -4.0f));
        break;
    case 4: /* beside the hall, then round to its door */
        eye = p3_lerp(p3_v3(-14.0f, 2.0f, -27.0f), p3_v3(-11.5f, 2.0f, -16.5f), between(u, 0.0f, 4.2f));
        eye = p3_lerp(eye, p3_v3(2.5f, 1.8f, -13.0f), between(u, 4.2f, 8.0f));
        look = p3_lerp(p3_v3(-8.0f, 2.0f, -30.0f), p3_v3(0.0f, 1.8f, -26.0f), between(u, 3.0f, 8.0f));
        break;
    case 5: /* in through the door; the wrecking ball */
        eye = p3_lerp(p3_v3(1.0f, 1.8f, -15.0f), p3_v3(-0.6f, 1.8f, -22.5f), between(u, 0.0f, 3.2f));
        look = p3_lerp(p3_v3(0.0f, 2.2f, -30.0f), p3_v3(2.0f, 2.0f, -28.0f), between(u, 3.0f, 5.5f));
        break;
    case 6: /* the rain, from above the track */
        eye = p3_lerp(p3_v3(2.0f, 9.0f, 21.0f), p3_v3(1.0f, 5.0f, 14.0f), between(u, 0.0f, 10.0f));
        look = p3_lerp(p3_v3(0.0f, 5.0f, 0.0f), p3_v3(0.0f, 0.5f, 0.0f), between(u, 0.5f, 4.0f));
        break;
    case 7: /* standing still, turning round once */
        eye = p3_v3(6.0f, 1.7f, 6.5f);
        look = p3_add(eye, p3_v3(sinf(-0.6f + 2.0f * PI * between(u, 0.5f, 9.4f)), -0.05f,
                                 -cosf(-0.6f + 2.0f * PI * between(u, 0.5f, 9.4f))));
        break;
    default: /* rising over it all */
        eye = p3_lerp(p3_v3(10.0f, 3.0f, 22.0f), p3_v3(0.0f, 26.0f, 36.0f), between(u, 0.0f, 7.0f));
        look = p3_v3(0.0f, 0.0f, -6.0f);
        break;
    }
    if (track && !cut) look = p3_lerp(tour.look, look, 1.0f - expf(-6.0f * dt));
    tour.look = look;
    camera_look_at(eye, look);
}

/* a notice for every setting that changed, by key or in the panels (call it before r3_ui_begin) */
static void notify_changes(void)
{
    static int last[9], known;
    const int now[9] = { settings.headphones, settings.doppler, settings.occlusion, settings.reverb, settings.air,
                         settings.radio, settings.limit, settings.paused, settings.menu_sounds };
    static const char *const names[9] = { "", "Doppler", "Occlusion", "Reverb", "Air absorption", "Radio", "", "Paused",
                                          "Menu sounds" };
    for (int i = 0; i < 9 && known; i++) {
        if (now[i] == last[i]) continue;
        if (i == 0) r3_ui_notify(&ui, now[i] ? "Headphones: head cues" : "Speakers: panning");
        else if (i == 6 && voice_limits[now[i]]) r3_ui_notify(&ui, "Voice limit: %d", voice_limits[now[i]]);
        else if (i == 6) r3_ui_notify(&ui, "No voice limit");
        else r3_ui_notify(&ui, "%s: %s", names[i], now[i] ? "on" : "off");
    }
    memcpy(last, now, sizeof last);
    known = 1;
}

/* the menu's sound for what the UI did this frame: one, the weightiest, on the next of its voices; ticks and
   clicks no closer than 50 ms, so that a slider dragged does not buzz */
static float menu_quiet;

static void menu_sounds(float dt)
{
    menu_quiet = p3_maxf(menu_quiet - dt, 0.0f);
    if (!settings.menu_sounds) return;
    int which = -1;
    if (r3_ui_event_count(&ui, R3_UI_EVENT_BACK)) which = UI_BACK;
    else if (r3_ui_event_count(&ui, R3_UI_EVENT_BLOCKED)) which = UI_KNOCK;
    else if (r3_ui_event_count(&ui, R3_UI_EVENT_PRESS) || r3_ui_event_count(&ui, R3_UI_EVENT_CHANGE)) which = UI_CLICK;
    else if (r3_ui_event_count(&ui, R3_UI_EVENT_HOVER) || r3_ui_event_count(&ui, R3_UI_EVENT_FOCUS)) which = UI_TICK;
    if (which < 0 || ((which == UI_TICK || which == UI_CLICK) && menu_quiet > 0.0f)) return;
    static int next;
    a3_source *src = &sound.sources[SRC_UI + next];
    next = (next + 1) % UI_VOICES;
    src->buffer = &buf_ui[which];
    src->play_count = ++play_counter; /* from the start, even if it was playing */
    menu_quiet = 0.05f;
}

/* black bars, the caption typed in and out, the voices and the radar, and fades at the ends */
static void tour_overlay(float t, float dt)
{
    int bar = height / 10, s = ui.scale;
    r3_fill_rect(&ctx, 0, 0, width, bar, 0, 255);
    r3_fill_rect(&ctx, 0, height - bar, width, bar, 0, 255);
    int radar = 90 * s;
    draw_radar(width - radar - 8 * s, height - bar - radar - 8 * s, radar);
    draw_meters(8 * s, height - bar + 6 * s, 120 * s);
    draw_voice_strip(8 * s, height - bar + 18 * s);

    r3_ui_input none;
    memset(&none, 0, sizeof none);
    none.pointer_x = none.pointer_y = -1;
    none.dt = dt;
    int scale = ui.scale;
    notify_changes();
    r3_ui_begin(&ui, &none);
    int playing, virtual_count, active;
    voice_counts(&playing, &virtual_count, &active);
    r3_ui_text(&ui, 136 * s, height - bar + 5 * s, r3_rgb565(200, 205, 215), "%d heard, %d virtual  %s%s", playing,
               virtual_count, settings.headphones ? "headphones" : "speakers", hall_presence > 0.5f ? "  in the hall" : "");
    for (int i = 0; i < TOUR_CAPTIONS; i++) {
        const tour_caption *c = &tour_captions[i];
        if (t < c->begin || t >= c->end) continue;
        float typed = 30.0f * p3_minf(t - c->begin, c->end - t);
        int big = height / 110 > 1 ? height / 110 : 1, fine = height / 240 > 1 ? height / 240 : 1;
        ui.scale = fine;
        int line_h = r3_ui_line_height(&ui);
        ui.scale = big;
        int x = width / 16, title_h = r3_ui_line_height(&ui);
        int y = height - bar - height / 20 - title_h - line_h - 3 * fine;
        int n = (int)p3_minf(typed, (float)strlen(c->title));
        r3_ui_text(&ui, x, y, r3_rgb565(255, 255, 255), "%.*s", n, c->title);
        n = (int)p3_minf(p3_maxf(typed - 4.0f, 0.0f), (float)strlen(c->subtitle));
        ui.scale = fine;
        r3_ui_text(&ui, x + fine, y + title_h + 3 * fine, r3_rgb565(215, 222, 235), "%.*s", n, c->subtitle);
    }
    ui.scale = scale;
    r3_ui_notices(&ui, R3_UI_TOP_CENTER, 0, bar + 4 * s, 130 * s); /* under the black bar */
    r3_ui_end(&ui);
    float black = p3_maxf(1.0f - between(t, 0.0f, 1.4f), between(t, TOUR_LENGTH - 1.8f, TOUR_LENGTH - 0.2f));
    if (black > 0.0f) r3_fill_rect(&ctx, 0, 0, width, height, 0, (uint8_t)(255.0f * black));
}

/* ------------------------------------------------------------------------------------------------------------ */
/* Win32                                                                                                        */
/* ------------------------------------------------------------------------------------------------------------ */

static HWND window;
static int running = 1;
static r3_ui_input ui_input;
static int mouse_x = -1, mouse_y = -1, mouse_down, looking, click_pending;
static POINT look_last;
static float look_dx, look_dy, wheel;
static int pending_resolution = -1;
static int panel_bottom[2];

static RECT view_rect(void)
{
    RECT client, r;
    GetClientRect(window, &client);
    int cw = client.right, ch = client.bottom;
    if ((long long)cw * height > (long long)ch * width) {
        int w = (int)((long long)ch * width / height);
        r.left = (cw - w) / 2; r.right = r.left + w; r.top = 0; r.bottom = ch;
    } else {
        int h = (int)((long long)cw * height / width);
        r.left = 0; r.right = cw; r.top = (ch - h) / 2; r.bottom = r.top + h;
    }
    return r;
}

static void to_buffer(int x, int y)
{
    RECT r = view_rect();
    if (r.right <= r.left || r.bottom <= r.top) { mouse_x = mouse_y = -1; return; }
    mouse_x = (int)((long long)(x - r.left) * width / (r.right - r.left));
    mouse_y = (int)((long long)(y - r.top) * height / (r.bottom - r.top));
}

static void present(HDC dc)
{
    struct { BITMAPINFOHEADER header; DWORD masks[3]; } info;
    memset(&info, 0, sizeof info);
    info.header.biSize = sizeof info.header;
    info.header.biWidth = width;
    info.header.biHeight = -height;
    info.header.biPlanes = 1;
    info.header.biBitCount = 16;
    info.header.biCompression = BI_BITFIELDS;
    info.masks[0] = 0xF800; info.masks[1] = 0x07E0; info.masks[2] = 0x001F;
    RECT client, r = view_rect(), bar;
    GetClientRect(window, &client);
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    if (r.left > 0) {
        SetRect(&bar, 0, 0, r.left, client.bottom); FillRect(dc, &bar, black);
        SetRect(&bar, r.right, 0, client.right, client.bottom); FillRect(dc, &bar, black);
    }
    if (r.top > 0) {
        SetRect(&bar, 0, 0, client.right, r.top); FillRect(dc, &bar, black);
        SetRect(&bar, 0, r.bottom, client.right, client.bottom); FillRect(dc, &bar, black);
    }
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, 0, 0, width, height, color_buffer,
                  (BITMAPINFO *)&info, DIB_RGB_COLORS, SRCCOPY);
}

/* a heavy ball from the camera, whistling while it flies fast */
static void shoot(void)
{
    p3_vec3 f = camera_forward();
    p3_body_def bd = p3_body_def_default();
    bd.shape = p3_sphere(0.2f);
    bd.position = p3_madd(camera.eye, f, 0.8f);
    bd.linear_velocity = p3_scale(f, 32.0f);
    bd.density = 6000.0f;
    bd.restitution = 0.35f;
    bd.rolling_resistance = 0.05f;
    p3_body *b = p3_world_create_body(world, &bd);
    if (!b) return;
    body_color[b->index] = C_WHITE;
    body_sound_time[b->index] = world_time;
    mesh_for(&bd.shape);
    int k = next_whistle;
    next_whistle = (next_whistle + 1) % WHISTLES;
    whistle_body[k] = b;
    sound.sources[SRC_WHISTLE + k].play_count = ++play_counter;
}

static void swing_ball(void)
{
    if (wrecker) p3_body_set_velocity(wrecker, p3_v3(-6.0f, 0.0f, 0.0f), p3_v3_zero());
}

static void cycle_limit(void) { settings.limit = (settings.limit + 1) % 3; }

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
{
    switch (message) {
    case WM_CLOSE: running = 0; return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (color_buffer) present(dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        int repeat = (lp >> 30) & 1;
        if (wp < 256) key_held[wp] = 1;
        if (repeat) break;
        if (wp == VK_RETURN) ui_input.pressed |= R3_UI_NAV_CONFIRM; /* the arrows drive the car */
        if (tour.active && wp != VK_ESCAPE && wp != 'P' && wp != 'T' && !(wp >= '1' && wp <= '6') && wp != 'L' && wp != 'G' &&
            wp != 'M')
            tour_stop(); /* yours now */
        switch (wp) {
        case VK_ESCAPE: running = 0; break;
        case VK_F1: settings.show_panel = !settings.show_panel; break;
        case VK_SPACE: shoot(); break;
        case 'R': rain(); break;
        case 'B': swing_ball(); break;
        case 'C': settings.autopilot = 1; break;
        case 'F': settings.follow = !settings.follow; break;
        case '1': settings.headphones = !settings.headphones; break;
        case '2': settings.doppler = !settings.doppler; break;
        case '3': settings.occlusion = !settings.occlusion; break;
        case '4': settings.reverb = !settings.reverb; break;
        case '5': settings.air = !settings.air; break;
        case '6': settings.radio = !settings.radio; break;
        case 'L': cycle_limit(); break;
        case 'G': settings.markers = !settings.markers; break;
        case 'M': settings.menu_sounds = !settings.menu_sounds; break;
        case 'T': tour_start(); break;
        case 'X': reset_world(); break;
        case 'P': settings.paused = !settings.paused; break;
        case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT: settings.autopilot = 0; break;
        }
        if (message == WM_SYSKEYDOWN && wp != VK_F4) return 0;
        break;
    }
    case WM_KEYUP: case WM_SYSKEYUP:
        if (wp < 256) key_held[wp] = 0;
        break;
    case WM_KILLFOCUS:
        memset(key_held, 0, sizeof key_held);
        mouse_down = 0;
        held = NULL;
        if (looking) { looking = 0; ReleaseCapture(); ShowCursor(TRUE); }
        break;
    case WM_MOUSEMOVE:
        to_buffer((short)LOWORD(lp), (short)HIWORD(lp));
        if (looking) {
            POINT p;
            GetCursorPos(&p);
            look_dx += (float)(p.x - look_last.x);
            look_dy += (float)(p.y - look_last.y);
            SetCursorPos(look_last.x, look_last.y);
        }
        return 0;
    case WM_LBUTTONDOWN:
        tour_stop();
        SetCapture(hwnd);
        mouse_down = 1;
        click_pending = 1;
        to_buffer((short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_LBUTTONUP:
        if (!looking) ReleaseCapture();
        mouse_down = 0;
        held = NULL;
        return 0;
    case WM_RBUTTONDOWN:
        tour_stop();
        looking = 1;
        SetCapture(hwnd);
        GetCursorPos(&look_last);
        ShowCursor(FALSE);
        return 0;
    case WM_RBUTTONUP:
        if (looking) { looking = 0; ReleaseCapture(); ShowCursor(TRUE); }
        return 0;
    case WM_MOUSEWHEEL: wheel += (float)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA; return 0;
    }
    return DefWindowProcA(hwnd, message, wp, lp);
}

static double now_seconds(void)
{
    static LARGE_INTEGER frequency;
    LARGE_INTEGER counter;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart / (double)frequency.QuadPart;
}

static void fly(float dt)
{
    if (looking) {
        camera.yaw += look_dx * 0.0025f;
        camera.pitch = p3_clampf(camera.pitch - look_dy * 0.0025f, -1.5f, 1.5f);
    }
    look_dx = look_dy = 0.0f;
    float speed = (key_held[VK_SHIFT] ? 14.0f : 5.0f) * dt;
    p3_vec3 f = camera_forward(), right = p3_v3(cosf(camera.yaw), 0.0f, sinf(camera.yaw));
    float move_f = (float)(key_held['W'] - key_held['S']), move_r = (float)(key_held['D'] - key_held['A']);
    float move_u = (float)(key_held['E'] - key_held['Q']);
    if (held) held_distance = p3_clampf(held_distance + wheel * 0.8f, 1.5f, 40.0f);
    else move_f += wheel * 4.0f;
    wheel = 0.0f;
    camera.eye = p3_add(camera.eye, p3_scale(p3_add(p3_scale(f, move_f), p3_add(p3_scale(right, move_r), p3_v3(0, move_u, 0))), speed));
    camera.eye.y = p3_maxf(camera.eye.y, 0.3f);
}

static void handle_click(void)
{
    if (!click_pending) return;
    click_pending = 0;
    int panel_w = 160 * ui.scale, margin = 4 * ui.scale;
    if (settings.show_panel && ((mouse_x < margin + panel_w && mouse_y < panel_bottom[0]) ||
                                (mouse_x > width - margin - panel_w && mouse_y < panel_bottom[1])))
        return; /* the panels' */
    p3_raycast_hit hit;
    if (!p3_world_raycast(world, camera.eye, pixel_ray(mouse_x, mouse_y), 200.0f, NULL, &hit)) return;
    if (hit.body == radio_body) settings.radio = !settings.radio; /* a click on the radio switches it */
    else if (hit.body->type == P3_DYNAMIC) {
        held = hit.body;
        held_anchor = p3_body_to_local(held, hit.point);
        held_distance = hit.distance;
        p3_body_wake(held);
    }
}

/* the handle follows the mouse: an impulse towards the target, with damping, limited so heavy bodies lag */
static void drag(float dt)
{
    if (!held || !mouse_down) { held = NULL; return; }
    p3_vec3 target = p3_madd(camera.eye, pixel_ray(mouse_x, mouse_y), held_distance);
    p3_vec3 p = p3_body_to_world(held, held_anchor);
    p3_vec3 v = p3_body_point_velocity(held, p);
    p3_vec3 impulse = p3_scale(p3_sub(p3_scale(p3_sub(target, p), 12.0f), v), held->mass * 0.25f);
    impulse = p3_add(impulse, p3_scale(p3_v3(0, 9.81f, 0), held->mass * dt));
    float limit = held->mass * 60.0f * dt, l = p3_len(impulse);
    if (l > limit) impulse = p3_scale(impulse, limit / l);
    p3_body_apply_impulse(held, impulse, p);
    held->angular_velocity = p3_scale(held->angular_velocity, 0.95f);
}

/* the HUD's icons, 8 x 8: a body and a loudspeaker */
static uint16_t icon_texels[16 * 8];
static uint8_t icon_alpha[16 * 8];
static r3_texture icon_texture;
static const r3_ui_picture body_icon = { &icon_texture, 0, 0, 8, 8 }, voice_icon = { &icon_texture, 8, 0, 8, 8 };

static void make_icons(void)
{
    static const char *const art[8] = { "..####.....#....", ".#o####...##..#.", "#oo#########.#.#", "#o##########.#.#",
                                        "############.#.#", "############.#.#", ".######...##..#.", "..####.....#...." };
    for (int v = 0; v < 8; v++)
        for (int u = 0; u < 16; u++) {
            char c = art[v][u]; /* # the colour, o a highlight, . nothing */
            icon_texels[v * 16 + u] = c == 'o' ? r3_rgb565(230, 240, 255) : u < 8 ? r3_rgb565(110, 170, 255) : r3_rgb565(255, 190, 90);
            icon_alpha[v * 16 + u] = c == '.' ? 0 : 255;
        }
    icon_texture.texels = icon_texels;
    icon_texture.alpha = icon_alpha;
    icon_texture.width_bits = 4;
    icon_texture.height_bits = 3;
}

static void draw_ui(double render_ms, double fps, float dt)
{
    r3_ui_input in = ui_input;
    in.pointer_x = looking ? -1 : mouse_x;
    in.pointer_y = looking ? -1 : mouse_y;
    in.pointer_down = mouse_down && !held;
    in.held = key_held[VK_RETURN] ? R3_UI_NAV_CONFIRM : 0;
    in.dt = dt;
    memset(&ui_input, 0, sizeof ui_input);
    if (!icon_texture.texels) make_icons();
    notify_changes();
    r3_ui_begin(&ui, &in);
    int s = ui.scale, line = r3_ui_line_height(&ui), margin = 4 * s, panel_width = 160 * s;
    int playing, virtual_count, active;
    voice_counts(&playing, &virtual_count, &active);
    if (settings.show_panel) {
        char label[64];
        r3_ui_panel_begin(&ui, "A3DSR showcase", margin, margin, panel_width, 0);
        r3_ui_label(&ui, "%.0f fps, draw %.1f ms", fps, render_ms);
        r3_ui_label(&ui, "%s, %.0f ms buffer", output_name, latency_ms);
        r3_ui_label(&ui, "voices: %d heard, %d virtual", playing, virtual_count);
        r3_ui_label(&ui, "listener: %s", hall_presence > 0.5f ? "in the hall" : "outside");
        r3_ui_label(&ui, "reverb %.1f s", 0.7f + 2.5f * hall_presence);
        if (car) r3_ui_label(&ui, "car %.0f km/h, engine x%.2f", fabsf(p3_vehicle_speed(car)) * 3.6f, sound.sources[SRC_ENGINE].pitch);
        r3_ui_checkbox(&ui, "Headphones (1)", &settings.headphones);
        r3_ui_checkbox(&ui, "Doppler (2)", &settings.doppler);
        r3_ui_checkbox(&ui, "Occlusion (3)", &settings.occlusion);
        r3_ui_checkbox(&ui, "Reverb (4)", &settings.reverb);
        r3_ui_checkbox(&ui, "Air absorption (5)", &settings.air);
        r3_ui_checkbox(&ui, "Radio (6)", &settings.radio);
        r3_ui_checkbox(&ui, "Sound markers (G)", &settings.markers);
        r3_ui_checkbox(&ui, "Menu sounds (M)", &settings.menu_sounds);
        snprintf(label, sizeof label, voice_limits[settings.limit] ? "Voice limit %d (L)" : "No voice limit (L)",
                 voice_limits[settings.limit]);
        if (r3_ui_button(&ui, label)) cycle_limit();
        r3_ui_slider(&ui, "Volume", &settings.volume, 0.0f, 1.5f);
        panel_bottom[0] = ui.cursor_y + 4 * s;
        r3_ui_panel_end(&ui);

        r3_ui_panel_begin(&ui, "World", width - margin - panel_width, margin, panel_width, 0);
        if (r3_ui_button(&ui, "Shoot a ball (Space)")) shoot();
        if (r3_ui_button(&ui, "Rain of 40 (R)")) rain();
        if (r3_ui_button(&ui, "Swing the ball (B)")) swing_ball();
        r3_ui_checkbox(&ui, "Car autopilot (C)", &settings.autopilot);
        r3_ui_checkbox(&ui, "Follow the car (F)", &settings.follow);
        r3_ui_checkbox(&ui, "Shadows", &settings.shadows);
        r3_ui_checkbox(&ui, "VSync", &settings.vsync);
        r3_ui_checkbox(&ui, "Paused (P)", &settings.paused);
        if (r3_ui_button(&ui, "Resolution +")) pending_resolution = resolution + 1;
        if (r3_ui_button(&ui, "Resolution -")) pending_resolution = resolution - 1;
        if (r3_ui_button(&ui, "Tour (T)")) tour_start();
        if (r3_ui_button(&ui, "Reset (X)")) reset_world();
        if (r3_ui_button(&ui, "Quit")) running = 0;
        panel_bottom[1] = ui.cursor_y + 4 * s;
        r3_ui_panel_end(&ui);
    }
    int radar = 90 * s;
    draw_radar(width - radar - margin, height - radar - line - 8 * s, radar);
    draw_meters(margin, height - line - 18 * s, 120 * s);
    draw_voice_strip(margin + 126 * s, height - line - 18 * s);

    /* the HUD at the top in the middle: the bodies, the voices, and a bar of those heard against the limit, whose
       trail shows what the limit has just silenced; the notices under it */
    int bodies = 0, capacity = p3_world_body_capacity(world), hud_w = 150 * s, hx, hy;
    for (int i = 0; i < capacity; i++) {
        p3_body *b = p3_world_body(world, i);
        bodies += b && b->type == P3_DYNAMIC;
    }
    r3_ui_anchor(&ui, R3_UI_TOP_CENTER, hud_w, line + 8 * s, 0, 0, &hx, &hy);
    r3_ui_counter(&ui, &body_icon, hx, hy, R3_UI_LEFT, "%d", bodies);
    r3_ui_counter(&ui, &voice_icon, hx + hud_w, hy, R3_UI_RIGHT, "%d heard, %d virtual", playing, virtual_count);
    int most = voice_limits[settings.limit] ? voice_limits[settings.limit] : 24;
    r3_ui_bar(&ui, "voices", hx, hy + line + 3 * s, hud_w, 4 * s, (float)playing / (float)most, r3_rgb565(255, 180, 70));
    r3_ui_notices(&ui, R3_UI_TOP_CENTER, 0, line + 14 * s, 130 * s);

    /* the keys at the bottom: all of them if they fit, else the first six */
    static const r3_ui_hint hints[11] = {
        { NULL, "RMB+WASD", "fly" }, { NULL, "LMB", "drag" }, { NULL, "Space", "shoot" }, { NULL, "R", "rain" },
        { NULL, "T", "tour" }, { NULL, "F1", "panels" }, { NULL, "B", "swing" }, { NULL, "Arrows", "drive" },
        { NULL, "1-6", "sound" }, { NULL, "L", "limit" }, { NULL, "M", "menu sounds" } };
    int shown = 0, room = width - 2 * margin, used = 0;
    for (int i = 0; i < 11; i++) {
        used += r3_ui_text_width(&ui, hints[i].key) + r3_ui_text_width(&ui, hints[i].text) + (i ? 18 : 6) * s;
        if (used <= room && (i + 1 == 6 || i + 1 == 11)) shown = i + 1;
    }
    r3_ui_hints(&ui, hints, shown, R3_UI_BOTTOM_CENTER, 0, 0);
    r3_ui_end(&ui);
    menu_sounds(dt);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* without a window: the tour as frames and a WAV file                                                          */
/* ------------------------------------------------------------------------------------------------------------ */

static void exe_folder(char *folder)
{
    GetModuleFileNameA(NULL, folder, MAX_PATH);
    char *slash = strrchr(folder, '\\');
    if (slash) *slash = '\0';
}

static int write_wav(const char *path, const int16_t *samples, uint32_t frames)
{
    uint8_t header[44];
    a3_wav_header(header, 2, RATE, frames);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(header, 44, 1, f) == 1 && fwrite(samples, sizeof(int16_t) * 2, frames, f) == frames;
    return fclose(f) == 0 && ok;
}

/* Plays the tour in fixed steps, fps frames a second, the sound mixed along with it (RATE / fps frames per frame), and
   saves every frame (all) or a few (capture), the sound as tour.wav, and with capture a report. */
static int offline(int fps, int all, int small_frames)
{
    char folder[MAX_PATH], path[MAX_PATH + 64];
    exe_folder(folder);
    if (all) {
        snprintf(path, sizeof path, "%s\\frames", folder);
        CreateDirectoryA(path, NULL);
    }
    set_resolution(small_frames ? 0 : all ? RESOLUTION_COUNT - 1 : 3);
    tour_start();
    mixer_init();
    int frames = (int)(TOUR_LENGTH * (float)fps), per_frame = RATE / fps;
    int16_t *audio = (int16_t *)malloc(sizeof(int16_t) * 2 * (size_t)frames * (size_t)per_frame);
    if (!audio) return 1;
    static const float shots[] = { 5.0f, 12.0f, 20.0f, 29.0f, 37.0f, 42.5f, 47.0f, 51.0f, 58.5f, 70.0f };
    int shot = 0, most_heard = 0, most_virtual = 0, rain_virtual = 0, impacts = 0, peak_shot = 0;
    float peak = 0.0f, radio_occluded = 0.0f, radio_clear = 1.0f, hall_reverb = 0.0f, max_speed = 0.0f;
    float tyre_loudest = 0.0f;
    int tyre_heard = 0;
    float drone_pitch_low = 1.0f, drone_pitch_high = 1.0f;
    uint32_t last_counter = play_counter;
    snprintf(path, sizeof path, "%s\\capture.txt", folder);
    FILE *log = all ? NULL : fopen(path, "w");
    for (int i = 0; i < frames; i++) {
        float t = (float)i / (float)fps;
        while ((float)tour.step * FIXED_DT < t - 0.5f * FIXED_DT) tour_step();
        tour_camera(t, 1.0f / (float)fps);
        update_sound(1.0f / (float)fps);
        mix_s16(audio + (size_t)i * per_frame * 2, per_frame);
        take_report();
        render();
        tour_overlay(t, 1.0f / (float)fps);
        /* what the report says */
        int playing, virtual_count, active;
        voice_counts(&playing, &virtual_count, &active);
        most_heard = playing > most_heard ? playing : most_heard;
        most_virtual = virtual_count > most_virtual ? virtual_count : most_virtual;
        if (t > 56.0f && t < 62.0f && virtual_count > rain_virtual) rain_virtual = virtual_count;
        float p = fmaxf(heard.peak[0], heard.peak[1]);
        if (p > peak) { peak = p; peak_shot = tour.shot; }
        if (t > 35.5f && t < 38.5f) radio_occluded = fmaxf(radio_occluded, occlusion_now[SRC_RADIO]);
        if (t > 42.5f && t < 43.5f) radio_clear = fminf(radio_clear, occlusion_now[SRC_RADIO]);
        if (t > 47.0f && t < 54.0f) hall_reverb = fmaxf(hall_reverb, sound.reverb_decay);
        if (car) max_speed = fmaxf(max_speed, p3_vehicle_speed(car));
        tyre_loudest = fmaxf(tyre_loudest, sound.sources[SRC_TYRES].gain);
        tyre_heard += sound.sources[SRC_TYRES].gain > 0.05f;
        if (t > 17.5f && t < 25.0f) {
            a3_context formulas;
            a3_init(&formulas, RATE, NULL, NULL, 0);
            formulas.listener = sound.listener;
            float d = a3_doppler(&formulas, &sound.sources[SRC_DRONE]);
            drone_pitch_low = fminf(drone_pitch_low, d);
            drone_pitch_high = fmaxf(drone_pitch_high, d);
        }
        impacts += (int)(play_counter - last_counter);
        last_counter = play_counter;
        if (all) {
            snprintf(path, sizeof path, "%s\\frames\\frame_%05d.bmp", folder, i);
            save_bmp_565(path, color_buffer, width, height);
        } else if (shot < (int)(sizeof shots / sizeof shots[0]) && t >= shots[shot]) {
            snprintf(path, sizeof path, "%s\\capture_%02d.bmp", folder, (int)shots[shot]);
            save_bmp_565(path, color_buffer, width, height);
            if (log) fprintf(log, "t=%5.1f s shot %d: %d heard, %d virtual, car %.1f m/s, listener %s\n", t, tour.shot, playing,
                             virtual_count, car ? p3_vehicle_speed(car) : 0.0f, hall_presence > 0.5f ? "in the hall" : "outside");
            shot++;
        }
    }
    snprintf(path, sizeof path, "%s\\tour.wav", folder);
    int wav_ok = write_wav(path, audio, (uint32_t)(frames * per_frame));
    if (log) {
        fprintf(log, "sound: %d starts (impacts and the rest), peak %.2f (shot %d), %d heard at most, %d virtual at most\n",
                impacts, peak, peak_shot, most_heard, most_virtual);
        fprintf(log, "rain: %d virtual at most with the limit at %d\n", rain_virtual, voice_limits[0]);
        fprintf(log, "radio: occlusion %.2f beside the hall, %.2f at the door; reverb up to %.1f s inside\n", radio_occluded,
                radio_clear, hall_reverb);
        fprintf(log, "drone: Doppler x%.3f to x%.3f; car up to %.1f m/s\n", drone_pitch_low, drone_pitch_high, max_speed);
        fprintf(log, "tyres: heard %.0f%% of the tour, gain up to %.2f\n", 100.0 * tyre_heard / frames, tyre_loudest);
        fprintf(log, "tour.wav: %s, %.1f s\n", wav_ok ? "written" : "FAILED", (double)(frames * per_frame) / RATE);
        fclose(log);
    }
    free(audio);
    return wav_ok ? 0 : 1;
}

/* ------------------------------------------------------------------------------------------------------------ */

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command_line, int show)
{
    (void)previous;
    SetProcessDPIAware();
    force_waveout = strstr(command_line, "-waveout") != NULL;

    make_sounds();
    make_textures();
    make_ground();
    make_emitters();
    p3_world_def wd = p3_world_def_default();
    wd.max_bodies = MAX_BODIES;
    world = p3_world_create(&wd);
    if (!world) {
        MessageBoxA(NULL, "Out of memory", "A3DSR showcase", MB_ICONERROR);
        return 1;
    }
    build_tyre(CAR_RADIUS, 0.26f);
    scratch = (r3_clip_vertex *)malloc(sizeof *scratch * (size_t)scratch_capacity);
    sound_defaults();
    reset_world();
    set_resolution(resolution);
    camera_look_at(p3_v3(0.0f, 4.0f, 22.0f), p3_v3(0.0f, 1.0f, 0.0f));
    last_eye = camera.eye;

    if (strstr(command_line, "--frames")) {
        const char *f = strstr(command_line, "--fps");
        int fps = f ? atoi(f + 5) : 60;
        if (fps != 24 && fps != 25 && fps != 30 && fps != 50 && fps != 60) fps = 60; /* RATE / fps whole */
        return offline(fps, 1, strstr(command_line, "--small") != NULL);
    }
    if (strstr(command_line, "--capture")) return offline(30, 0, 0);

    mixer_init();
    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.lpszClassName = "A3DSRShowcase";
    RegisterClassA(&wc);
    RECT r = { 0, 0, 1280, 720 };
    DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRect(&r, style, FALSE);
    window = CreateWindowA("A3DSRShowcase", "A3DSR showcase", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                           r.bottom - r.top, NULL, NULL, instance, NULL);
    HANDLE thread = NULL;
    const char *error = start_audio(&thread);
    if (error) {
        MessageBoxA(window, error, "A3DSR showcase", MB_ICONERROR);
        return 1;
    }
    ShowWindow(window, show);
    tour_start(); /* it plays until a key or the mouse takes over */

    double last = now_seconds(), fps_clock = last, render_ms = 0.0, fps = 0.0, accumulator = 0.0;
    int fps_frames = 0;
    while (running) {
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) running = 0;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (!running) break;
        double now = now_seconds();
        float dt = (float)(now - last);
        if (dt > 0.1f) dt = 0.1f;
        last = now;
        if (IsIconic(window)) {
            Sleep(30);
            update_sound(dt);
            continue;
        }

        if (!settings.paused) {
            accumulator += dt;
            int steps = 0;
            while (accumulator >= FIXED_DT && steps < 4) {
                if (tour.active) tour_step();
                else physics_step(1);
                accumulator -= FIXED_DT;
                steps++;
            }
            if (steps == 4) accumulator = 0.0;
        }
        if (tour.active) {
            float t = (float)tour.step * FIXED_DT + (float)accumulator;
            tour_camera(t, dt);
            if (t >= TOUR_LENGTH) tour_start(); /* and again */
        } else {
            fly(dt);
            follow_car(dt);
            handle_click();
        }
        take_report();
        update_sound(dt);

        double begin = now_seconds();
        render();
        render_ms = render_ms * 0.9 + (now_seconds() - begin) * 1000.0 * 0.1;
        if (tour.active) tour_overlay((float)tour.step * FIXED_DT + (float)accumulator, dt);
        else draw_ui(render_ms, fps, dt);

        HDC dc = GetDC(window);
        present(dc);
        ReleaseDC(window, dc);
        if (settings.vsync) DwmFlush();
        if (pending_resolution >= 0) {
            set_resolution(pending_resolution);
            pending_resolution = -1;
        }
        fps_frames++;
        if (now - fps_clock >= 0.5) {
            fps = fps_frames / (now - fps_clock);
            fps_frames = 0;
            fps_clock = now;
        }
    }
    stop_audio(thread);
    DestroyWindow(window);
    p3_world_destroy(world);
    return 0;
}
