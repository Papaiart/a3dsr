/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-PapaiArt-Commercial (see LICENSE, COMMERCIAL.md)
 */
/*
 * A3DSR Windows demo: a sound you move around your head with the mouse, played live through WASAPI (shared mode,
 * float, about 20 ms of buffer), or through waveOut (80 ms) if WASAPI cannot start or -waveout says so.
 *
 *   a3dsr_win32_demo [-waveout] [sound.wav]
 *   a3dsr_win32_demo [-waveout] -selftest <report.txt> [picture.bmp]
 *       plays 1.5 s quietly, without a window, reports what it played, and draws what the window would show
 *
 * The window is a map seen from above: you are in the middle, looking up the screen. Drag the sound with the
 * left mouse button, or let it orbit (an ellipse, so it comes and goes: the Doppler shift needs a speed towards
 * you or away). Keys:
 *   H       head cues: off (equal-power panning, for speakers), ITD, head shadow, both (for headphones)
 *   D       Doppler on / off (the source's speed is how fast it moved over the last frames of the window)
 *   O       orbit on / off
 *   Up / Down      orbit faster / slower
 *   R       the source's radius: a point, or 1 m (it surrounds you when it comes closer)
 *   W       a wall between you and the sound: none, half (occlusion 0.5), whole (occlusion 1)
 *   M       music on / off: a stereo loop played relative to you, so it stays with you as you turn
 *   V       reverb on / off: a large room (2 s), the sound sending 40% of itself to it
 *   L       a crowd of 16 chirps drifting around you: off, all heard, or a voice limit of 6 (the sound you move
 *           has priority 4 and the music is loud, so the 4 nearest chirps get the other places)
 *   Left / Right   turn your head
 *   Space   start / stop the sound
 *   Esc     quit
 *
 * The threads: the window's thread writes the controls into the back slot of a triple buffer (a3dsr_snapshot.h)
 * and publishes it with one atomic exchange; the audio thread takes the newest slot each time the device wants more
 * (WASAPI: whenever it has room, about every 10 ms; waveOut: each 10 ms buffer), sets the sources and mixes. The mixer itself never waits and never allocates, and the window never
 * touches its state.
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "a3dsr.h"
#include "a3dsr_snapshot.h"
#include "a3dsr_wav.h"

#define RATE 48000
#define BUFFER_FRAMES (RATE / 100) /* 10 ms */
#define BUFFER_COUNT 8             /* 80 ms queued: waveOut needs some room */
#define PIXELS_PER_METRE 40.0f
#define PI 3.14159265358979f
#define ORBIT_X 6.0f   /* the orbit's half-width, metres */
#define ORBIT_Z 2.5f   /* and half-depth */
#define CROWD 16       /* chirps in the crowd */
#define CROWD_LIMIT 6  /* voices heard with the crowd limited */

/* What the window asks the audio thread for. */
typedef struct {
    a3_vec3 source;
    a3_vec3 velocity; /* metres a second */
    float heading;    /* radians, 0 = looking down -Z, positive turns right */
    uint8_t cues;
    uint8_t playing;
    uint8_t doppler;
    uint8_t music;
    float radius;
    float occlusion;
    uint8_t reverb;
    uint8_t crowd; /* 0 off, 1 all heard, 2 a voice limit of CROWD_LIMIT */
} controls;

/* Three copies of the controls; the triple buffer says which one each thread may touch. */
static controls slots[3];
static a3_triple triple;

static void publish(const controls *c)
{
    slots[a3_triple_back(&triple)] = *c;
    a3_triple_publish(&triple);
}

static const controls *latest(void) { return &slots[a3_triple_front(&triple)]; }

/* the audio thread's own state */
static a3_context ctx;
static a3_source sources[2 + CROWD]; /* the sound you move, the music, and the crowd */
static a3_voice voices[2 + CROWD];
static a3_buffer sound, music, chirp;
static a3_reverb room;
static float room_memory[80000];
static int16_t buffers[BUFFER_COUNT][BUFFER_FRAMES * 2];
static WAVEHDR headers[BUFFER_COUNT];
static HWAVEOUT device;
static HANDLE buffer_done;
static volatile LONG quitting, peak_left, peak_right, frames_played;
static const char *output_name = "none";
static float latency_ms; /* the output's buffer */
static int force_waveout;
static volatile LONG crowd_heard; /* a bit for each chirp the mixer is playing (or fading out), for the window */
static uint32_t play_count;

/* Where chirp i is after some seconds: drifting round you at its own pace, coming closer and going away. */
static a3_vec3 crowd_at(int i, float seconds)
{
    float angle = 6.2831853f * (float)i / CROWD + seconds * (0.05f + 0.01f * (float)(i % 5));
    float distance = 4.5f + 3.0f * sinf(seconds * 0.3f + (float)i * 1.7f);
    return a3_vec3_make(distance * sinf(angle), 0.0f, -distance * cosf(angle));
}

/* The sources from the newest controls, for the next frames. */
static void update_sources(void)
{
    const controls *c = latest();
    a3_source *s = &sources[0];
    s->position = c->source;
    s->velocity = c->velocity;
    ctx.doppler_factor = c->doppler ? 1.0f : 0.0f;
    s->head_cues = c->cues;
    s->radius = c->radius;
    s->occlusion = c->occlusion;
    if (c->playing && s->play_count == 0) s->play_count = ++play_count;
    if (!c->playing) s->play_count = 0;
    if (c->music && sources[1].play_count == 0) sources[1].play_count = ++play_count;
    if (!c->music) sources[1].play_count = 0;
    if (c->reverb && !ctx.reverb) a3_reverb_clear(&room); /* no old tail when it comes back */
    ctx.reverb = c->reverb ? &room : NULL;
    float seconds = (float)frames_played / (float)RATE;
    for (int k = 0; k < CROWD; k++) {
        a3_source *chirper = &sources[2 + k];
        chirper->position = crowd_at(k, seconds);
        if (c->crowd && chirper->play_count == 0) chirper->play_count = ++play_count;
        if (!c->crowd) chirper->play_count = 0;
    }
    ctx.max_voices = c->crowd == 2 ? CROWD_LIMIT : 0;
    ctx.listener.forward = a3_vec3_make(sinf(c->heading), 0.0f, -cosf(c->heading));
}

/* After mixing: what the window shows (the crowd's voices, the levels) and the frames played. */
static void report_mix(int left, int right, int frames)
{
    LONG heard = 0;
    for (int k = 0; k < CROWD; k++) {
        int state = a3_voice_state(&ctx, 2 + k);
        if (state == A3_VOICE_PLAYING || state == A3_VOICE_FADING) heard |= 1L << k;
    }
    InterlockedExchange(&crowd_heard, heard);
    InterlockedExchange(&peak_left, left);
    InterlockedExchange(&peak_right, right);
    InterlockedExchangeAdd(&frames_played, frames);
}

/* ---- waveOut: 16-bit buffers of 10 ms, eight queued ---- */

static void fill(int i)
{
    update_sources();
    a3_mix_s16(&ctx, buffers[i], BUFFER_FRAMES);
    int left = 0, right = 0;
    for (int f = 0; f < BUFFER_FRAMES; f++) {
        int l = abs(buffers[i][f * 2]), r = abs(buffers[i][f * 2 + 1]);
        if (l > left) left = l;
        if (r > right) right = r;
    }
    report_mix(left, right, BUFFER_FRAMES);
    waveOutWrite(device, &headers[i], sizeof headers[i]);
}

static DWORD WINAPI waveout_thread(LPVOID unused)
{
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    for (int i = 0; i < BUFFER_COUNT; i++) fill(i);
    while (!quitting) {
        WaitForSingleObject(buffer_done, 100);
        for (int i = 0; i < BUFFER_COUNT && !quitting; i++)
            if (headers[i].dwFlags & WHDR_DONE) fill(i);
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
    buffer_done = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (waveOutOpen(&device, WAVE_MAPPER, &format, (DWORD_PTR)buffer_done, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
        return "Cannot open the audio output (waveOut, 48 kHz stereo 16-bit).";
    for (int i = 0; i < BUFFER_COUNT; i++) {
        headers[i].lpData = (LPSTR)buffers[i];
        headers[i].dwBufferLength = sizeof buffers[i];
        waveOutPrepareHeader(device, &headers[i], sizeof headers[i]);
    }
    output_name = "waveOut";
    latency_ms = 1000.0f * BUFFER_COUNT * BUFFER_FRAMES / RATE;
    *thread = CreateThread(NULL, 0, waveout_thread, NULL, 0, NULL);
    return NULL;
}

static void stop_waveout(HANDLE thread)
{
    InterlockedExchange(&quitting, 1);
    SetEvent(buffer_done);
    WaitForSingleObject(thread, INFINITE);
    waveOutReset(device);
    for (int i = 0; i < BUFFER_COUNT; i++) waveOutUnprepareHeader(device, &headers[i], sizeof headers[i]);
    waveOutClose(device);
    CloseHandle(buffer_done);
}

/*
 * ---- WASAPI, shared mode: 32-bit float, event-driven ----
 *
 * The audio thread does it all, COM included: it opens the default output for 48 kHz stereo float (Windows converts
 * to the device's own format), asks for a 20 ms buffer, and each time the device has room (it signals an event every
 * period, about 10 ms) mixes straight into the device's buffer as many frames as there is room for. The engine gives
 * the same output however the frames are split, so the varying sizes do not matter.
 */

/* The interfaces' ids, spelled out (the SDK only declares some of them for C). */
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

/* Mixes frames straight into the device's buffer. */
static int wasapi_fill(IAudioRenderClient *render, UINT32 frames)
{
    BYTE *data;
    if (frames == 0) return 1;
    if (FAILED(IAudioRenderClient_GetBuffer(render, frames, &data))) return 0;
    float *out = (float *)data;
    update_sources();
    a3_mix_float(&ctx, out, (int)frames);
    float left = 0.0f, right = 0.0f;
    for (UINT32 f = 0; f < frames; f++) {
        left = fmaxf(left, fabsf(out[f * 2]));
        right = fmaxf(right, fabsf(out[f * 2 + 1]));
    }
    report_mix((int)fminf(left * 32768.0f, 32767.0f), (int)fminf(right * 32768.0f, 32767.0f), (int)frames);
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
                                       200000 /* 20 ms, in 100 ns */, 0, &format, NULL)) ||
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

/* WASAPI unless -waveout, or if WASAPI cannot start. */
static int using_wasapi;
static const char *start_audio(HANDLE *thread)
{
    if (!force_waveout) {
        const char *error = start_wasapi(thread);
        if (!error) {
            using_wasapi = 1;
            return NULL;
        }
    }
    return start_waveout(thread);
}

static void stop_audio(HANDLE thread)
{
    if (using_wasapi)
        stop_wasapi(thread);
    else
        stop_waveout(thread);
}

/* A loop of one second: eight short bursts of noise (easy to place: they have every frequency) over a low buzz. */
static int16_t synth[RATE];
/* Two seconds of stereo "music": two chords, A minor and F major, as soft sawtooth pads, the lower notes on the
   left and the upper ones on the right. */
static int16_t pad[RATE * 2 * 2];
static void make_sound(void)
{
    uint32_t seed = 7;
    for (int i = 0; i < RATE; i++) {
        seed = seed * 1664525u + 1013904223u;
        float noise = (float)(int32_t)(seed >> 8 & 0xFFFF) / 32768.0f - 1.0f;
        float burst = expf(-(float)(i % (RATE / 8)) / (RATE * 0.012f));
        float buzz = 2.0f * (float)(i % (RATE / 110)) / (float)(RATE / 110) - 1.0f;
        synth[i] = (int16_t)(20000.0f * (0.7f * burst * noise + 0.12f * buzz));
    }
    sound.samples = synth;
    sound.frame_count = RATE;
    sound.sample_rate = RATE;
}

static void make_music(void)
{
    static const float chords[2][4] = { { 110.0f, 220.0f, 261.63f, 329.63f }, { 87.31f, 174.61f, 220.0f, 261.63f } };
    for (int i = 0; i < RATE * 2; i++) {
        const float *notes = chords[i / RATE];
        float t = (float)(i % RATE) / (float)RATE, envelope = fminf(t * 8.0f, 1.0f) * fminf((1.0f - t) * 8.0f, 1.0f);
        float side[2] = { 0.0f, 0.0f };
        for (int n = 0; n < 4; n++) {
            float phase = fmodf((float)i * notes[n] / (float)RATE, 1.0f);
            side[n / 2] += 2.0f * phase - 1.0f;
        }
        pad[i * 2] = (int16_t)(2500.0f * envelope * side[0]);
        pad[i * 2 + 1] = (int16_t)(2500.0f * envelope * side[1]);
    }
    music.samples = pad;
    music.frame_count = RATE * 2;
    music.sample_rate = RATE;
    music.channels = 2;
}

/* A chirp for the crowd: 40 ms rising from 2 to 3 kHz, fading in and out, then 210 ms of silence; looping. */
static void make_chirp(void)
{
    static int16_t samples[RATE / 4];
    float phase = 0.0f;
    for (int i = 0; i < RATE / 4; i++) {
        float t = (float)i / (float)RATE;
        if (t >= 0.04f) {
            samples[i] = 0;
            continue;
        }
        phase += (2000.0f + 25000.0f * t) / (float)RATE;
        float envelope = sinf(PI * t / 0.04f);
        samples[i] = (int16_t)(6000.0f * envelope * sinf(2.0f * PI * phase));
    }
    chirp.samples = samples;
    chirp.frame_count = RATE / 4;
    chirp.sample_rate = RATE;
    chirp.channels = 1;
}

/* the window's state */
static controls ui = { { 0.0f, 0.0f, -ORBIT_Z }, { 0.0f, 0.0f, 0.0f }, 0.0f, 0, 1, 1, 0, 0.0f, 0.0f };
static int orbit = 1, dragging;
static float orbit_angle, orbit_speed = 1.5f; /* radians a second: 9 m/s at the front and back */
static a3_vec3 last_source;
static double last_time;

static double now_seconds(void)
{
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return (double)count.QuadPart / (double)frequency.QuadPart;
}

static a3_vec3 orbit_at(float angle) { return a3_vec3_make(ORBIT_X * sinf(angle), 0.0f, -ORBIT_Z * cosf(angle)); }

/* The source's velocity from how far it moved since the last call, smoothed over a few calls (the mouse moves in
   jumps); a jump of more than 50 m/s (picking it up somewhere else) counts as standing still. */
static void track_velocity(void)
{
    double time = now_seconds();
    float dt = (float)(time - last_time);
    if (dt > 0.0f && last_time > 0.0) {
        a3_vec3 v = a3_vec3_make((ui.source.x - last_source.x) / dt, 0.0f, (ui.source.z - last_source.z) / dt);
        if (v.x * v.x + v.z * v.z > 50.0f * 50.0f) v = a3_vec3_make(0.0f, 0.0f, 0.0f);
        ui.velocity.x += 0.3f * (v.x - ui.velocity.x);
        ui.velocity.z += 0.3f * (v.z - ui.velocity.z);
    }
    last_source = ui.source;
    last_time = time;
}
static HWND window;
static int width = 800, height = 640;

static const char *cue_names[4] = { "off - equal-power panning (speakers)", "ITD (headphones)",
                                    "head shadow (headphones)", "ITD + head shadow (headphones)" };

/* screen <-> world: the listener in the middle; up the screen is the way they look */
static void to_screen(a3_vec3 p, int *x, int *y)
{
    float c = cosf(ui.heading), s = sinf(ui.heading);
    float right = p.x * c + p.z * s, ahead = p.x * s - p.z * c;
    *x = width / 2 + (int)(right * PIXELS_PER_METRE);
    *y = height / 2 - (int)(ahead * PIXELS_PER_METRE);
}
static a3_vec3 to_world(int x, int y)
{
    float right = (float)(x - width / 2) / PIXELS_PER_METRE, ahead = (float)(height / 2 - y) / PIXELS_PER_METRE;
    float c = cosf(ui.heading), s = sinf(ui.heading);
    return a3_vec3_make(right * c + ahead * s, 0.0f, right * s - ahead * c);
}

static void circle(HDC dc, int x, int y, int r) { Ellipse(dc, x - r, y - r, x + r + 1, y + r + 1); }

static void paint(HDC target)
{
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
    HGDIOBJ old_bitmap = SelectObject(dc, bitmap);
    RECT all = { 0, 0, width, height };
    HBRUSH background = CreateSolidBrush(RGB(24, 26, 32));
    FillRect(dc, &all, background);
    DeleteObject(background);
    SetBkMode(dc, TRANSPARENT);

    /* rings at 1, 2, 4 and 8 m */
    HPEN ring = CreatePen(PS_SOLID, 1, RGB(55, 60, 72));
    HGDIOBJ old_pen = SelectObject(dc, ring);
    HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    for (int m = 1; m <= 8; m *= 2) circle(dc, width / 2, height / 2, (int)((float)m * PIXELS_PER_METRE));

    /* the listener: a head with a nose, up the screen */
    HPEN head_pen = CreatePen(PS_SOLID, 2, RGB(220, 220, 230));
    SelectObject(dc, head_pen);
    circle(dc, width / 2, height / 2, 10);
    MoveToEx(dc, width / 2, height / 2 - 10, NULL);
    LineTo(dc, width / 2, height / 2 - 18);

    /* the source, its radius, and the line to it */
    int sx, sy;
    to_screen(ui.source, &sx, &sy);
    HPEN source_pen = CreatePen(PS_SOLID, 1, RGB(255, 170, 60));
    SelectObject(dc, source_pen);
    if (ui.radius > 0.0f) circle(dc, sx, sy, (int)(ui.radius * PIXELS_PER_METRE));
    MoveToEx(dc, width / 2, height / 2, NULL);
    LineTo(dc, sx, sy);
    HPEN wall_pen = CreatePen(PS_SOLID, 2 + (int)(ui.occlusion * 6.0f), RGB(150, 150, 165));
    if (ui.occlusion > 0.0f) { /* a wall across the middle of the line, 2 m long */
        float mx = (float)(width / 2 + sx) * 0.5f, my = (float)(height / 2 + sy) * 0.5f;
        float dx = (float)(sx - width / 2), dy = (float)(sy - height / 2), length = sqrtf(dx * dx + dy * dy);
        if (length > 1.0f) {
            float half = PIXELS_PER_METRE / length;
            SelectObject(dc, wall_pen);
            MoveToEx(dc, (int)(mx - dy * half), (int)(my + dx * half), NULL);
            LineTo(dc, (int)(mx + dy * half), (int)(my - dx * half));
            SelectObject(dc, source_pen);
        }
    }
    /* the crowd: bright while heard, dim while virtual */
    HBRUSH heard_brush = CreateSolidBrush(RGB(120, 220, 140)), virtual_brush = CreateSolidBrush(RGB(50, 80, 60));
    HPEN crowd_pen = CreatePen(PS_SOLID, 1, RGB(70, 110, 80));
    int heard_count = 0;
    if (ui.crowd) {
        float seconds = (float)frames_played / (float)RATE;
        SelectObject(dc, crowd_pen);
        for (int k = 0; k < CROWD; k++) {
            int cx, cy, heard = (crowd_heard >> k) & 1;
            heard_count += heard;
            to_screen(crowd_at(k, seconds), &cx, &cy);
            SelectObject(dc, heard ? heard_brush : virtual_brush);
            circle(dc, cx, cy, 4);
        }
        SelectObject(dc, source_pen);
    }
    HBRUSH source_brush = CreateSolidBrush(ui.playing ? RGB(255, 170, 60) : RGB(110, 90, 60));
    SelectObject(dc, source_brush);
    circle(dc, sx, sy, 7);

    /* what the mixer works out for it (the formulas are pure, so the window has its own context for them) */
    a3_context formulas;
    a3_init(&formulas, RATE, NULL, NULL, 0);
    formulas.listener.forward = a3_vec3_make(sinf(ui.heading), 0.0f, -cosf(ui.heading));
    float distance = sqrtf(ui.source.x * ui.source.x + ui.source.z * ui.source.z);
    a3_source moving;
    a3_source_init(&moving);
    moving.position = ui.source;
    moving.velocity = ui.velocity;
    formulas.doppler_factor = ui.doppler ? 1.0f : 0.0f;
    float pitch = a3_doppler(&formulas, &moving);
    float pan = a3_listener_pan(&formulas.listener, ui.source);
    if (distance < ui.radius) pan *= distance / ui.radius;
    char text[256];
    SetTextColor(dc, RGB(210, 210, 220));
    int line = 8;
#define TEXT_LINE(...)                                                                                             \
    do {                                                                                                           \
        int n = snprintf(text, sizeof text, __VA_ARGS__);                                                          \
        TextOutA(dc, 10, line, text, n);                                                                           \
        line += 18;                                                                                                \
    } while (0)
    TEXT_LINE("A3DSR - drag the sound with the mouse. H head cues, D Doppler, O orbit, Up/Down orbit speed,");
    TEXT_LINE("R radius, W wall, M music, V reverb, L crowd, Left/Right turn, Space start/stop");
    TEXT_LINE("head cues: %s", cue_names[ui.cues & 3]);
    TEXT_LINE("distance %.2f m, pan %+.2f, orbit %s (%.1f rad/s), radius %.0f m", distance, pan, orbit ? "on" : "off",
              orbit_speed, ui.radius);
    TEXT_LINE("Doppler %s: speed %.1f m/s, pitch x%.3f", ui.doppler ? "on" : "off",
              sqrtf(ui.velocity.x * ui.velocity.x + ui.velocity.z * ui.velocity.z), pitch);
    if (ui.cues & A3_HEAD_ITD)
        TEXT_LINE("interaural delay %.3f ms (%.1f frames)", a3_itd_frames(&formulas, pan) * 1000.0f / RATE,
                  a3_itd_frames(&formulas, pan));
    if (ui.cues & A3_HEAD_SHADOW)
        TEXT_LINE("high frequencies: left x%.2f, right x%.2f (before the rear shadow)", a3_shadow_gain(-pan),
                  a3_shadow_gain(pan));
    moving.occlusion = ui.occlusion;
    if (ui.occlusion > 0.0f)
        TEXT_LINE("wall: occlusion %.1f, gain x%.2f, at 5 kHz x%.2f", ui.occlusion,
                  powf(formulas.occlusion_gain, ui.occlusion), a3_source_hf_gain(&formulas, &moving));
    TEXT_LINE("music (stereo, relative to you): %s", ui.music ? "on" : "off");
    TEXT_LINE("reverb (a large room, 2 s, the sound sending 40%%): %s", ui.reverb ? "on" : "off");
    if (ui.crowd)
        TEXT_LINE("crowd: %d chirps, %d heard (%s)", CROWD, heard_count,
                  ui.crowd == 2 ? "voice limit 6: the others are virtual" : "no voice limit");
    else
        TEXT_LINE("crowd: off");
    TEXT_LINE("output: %s, %.0f ms of buffer", output_name, latency_ms);

    /* the output level of the last buffer */
    int levels[2] = { (int)peak_left, (int)peak_right };
    for (int side = 0; side < 2; side++) {
        RECT bar = { 10, height - 40 + side * 16, 10 + levels[side] * 300 / 32768, height - 28 + side * 16 };
        HBRUSH meter = CreateSolidBrush(RGB(90, 200, 120));
        FillRect(dc, &bar, meter);
        DeleteObject(meter);
        TextOutA(dc, 320, height - 42 + side * 16, side ? "R" : "L", 1);
    }

    BitBlt(target, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    SelectObject(dc, old_bitmap);
    DeleteObject(ring);
    DeleteObject(head_pen);
    DeleteObject(source_pen);
    DeleteObject(wall_pen);
    DeleteObject(source_brush);
    DeleteObject(heard_brush);
    DeleteObject(virtual_brush);
    DeleteObject(crowd_pen);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_TIMER:
        if (orbit && !dragging) {
            double time = now_seconds();
            if (last_time > 0.0) orbit_angle += (float)(time - last_time) * orbit_speed;
            ui.source = orbit_at(orbit_angle);
        }
        track_velocity();
        publish(&ui);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        dragging = 1;
        SetCapture(hwnd);
        /* fall through */
    case WM_MOUSEMOVE:
        if (dragging) ui.source = to_world((short)LOWORD(lparam), (short)HIWORD(lparam));
        return 0;
    case WM_LBUTTONUP:
        dragging = 0;
        ReleaseCapture();
        orbit_angle = atan2f(ui.source.x / ORBIT_X, -ui.source.z / ORBIT_Z); /* the orbit carries on from here */
        return 0;
    case WM_KEYDOWN:
        switch (wparam) {
        case 'H': ui.cues = (uint8_t)((ui.cues + 1) & 3); break;
        case 'D': ui.doppler = !ui.doppler; break;
        case 'O': orbit = !orbit; break;
        case VK_UP: orbit_speed = fminf(orbit_speed * 1.25f, 8.0f); break;
        case VK_DOWN: orbit_speed = fmaxf(orbit_speed / 1.25f, 0.2f); break;
        case 'R': ui.radius = ui.radius > 0.0f ? 0.0f : 1.0f; break;
        case 'W': ui.occlusion = ui.occlusion >= 1.0f ? 0.0f : ui.occlusion + 0.5f; break;
        case 'M': ui.music = !ui.music; break;
        case 'V': ui.reverb = !ui.reverb; break;
        case 'L': ui.crowd = (uint8_t)((ui.crowd + 1) % 3); break;
        case VK_SPACE: ui.playing = !ui.playing; break;
        case VK_LEFT: ui.heading -= PI / 12.0f; break;
        case VK_RIGHT: ui.heading += PI / 12.0f; break;
        case VK_ESCAPE: DestroyWindow(hwnd); break;
        }
        return 0;
    case WM_SIZE:
        width = LOWORD(lparam);
        height = HIWORD(lparam);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint(dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, message, wparam, lparam);
}

static int load_sound(const char *path, a3_wav *wav)
{
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    void *data = size > 0 ? malloc((size_t)size) : NULL;
    int ok = data && fread(data, 1, (size_t)size, file) == (size_t)size;
    fclose(file);
    ok = ok && a3_wav_load(wav, data, (size_t)size, A3_WAV_MONO);
    free(data);
    if (ok) sound = wav->buffer;
    return ok;
}

static void setup_mixer(void)
{
    make_music();
    a3_init(&ctx, RATE, sources, voices, 2 + CROWD);
    a3_source_init(&sources[0]);
    sources[0].buffer = &sound;
    sources[0].looping = 1;
    sources[0].reference_distance = 1.5f;
    a3_source_init(&sources[1]); /* at (0, 0, 0) around the listener: in the middle of the head, at full gain */
    sources[1].buffer = &music;
    sources[1].looping = 1;
    sources[1].relative = 1;
    if (a3_reverb_init(&room, RATE, 1.5f, room_memory, 80000)) room.decay = 2.0f;
    sources[0].reverb_send = 0.4f; /* heard only while the context has the reverb */
    sources[0].priority = 4.0f;    /* with the crowd limited, always among the voices heard */
    make_chirp();
    for (int k = 0; k < CROWD; k++) {
        a3_source *chirper = &sources[2 + k];
        a3_source_init(chirper);
        chirper->buffer = &chirp;
        chirper->looping = 1;
        chirper->pitch = 0.7f + 0.05f * (float)k; /* each its own note and pace */
        chirper->gain = 0.5f;
    }
    a3_triple_init(&triple);
    for (int i = 0; i < 3; i++) slots[i] = ui;
}

/* Draws the window's picture into a 24-bit BMP file. */
static int save_picture(const char *path)
{
    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO info;
    memset(&info, 0, sizeof info);
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = height; /* bottom-up, as BMP files store it */
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 24;
    void *pixels = NULL;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
    HGDIOBJ old = SelectObject(dc, bitmap);
    paint(dc);
    GdiFlush();
    DWORD row = (DWORD)((width * 3 + 3) & ~3), size = row * (DWORD)height;
    BITMAPFILEHEADER file_header;
    memset(&file_header, 0, sizeof file_header);
    file_header.bfType = 0x4D42; /* "BM" */
    file_header.bfOffBits = sizeof file_header + sizeof info.bmiHeader;
    file_header.bfSize = file_header.bfOffBits + size;
    FILE *file = fopen(path, "wb");
    int ok = file && fwrite(&file_header, sizeof file_header, 1, file) == 1 &&
             fwrite(&info.bmiHeader, sizeof info.bmiHeader, 1, file) == 1 && fwrite(pixels, size, 1, file) == 1;
    if (file) ok = fclose(file) == 0 && ok;
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    ReleaseDC(NULL, screen);
    return ok;
}

/* No window: 1.5 s of the sound going round fast, with every head cue and Doppler, behind half a wall for the second
   half, with the music, the reverb and the crowd limited, then a report of what was played and the pitch the Doppler shift gave it at its fastest
   towards and away. */
static int self_test(const char *report_path, const char *picture_path)
{
    make_sound();
    ui.cues = A3_HEAD_ALL;
    ui.music = 1;
    ui.reverb = 1;
    ui.crowd = 2;
    setup_mixer();
    ctx.listener.gain = 0.1f; /* quietly: it really plays */
    FILE *report = fopen(report_path, "w");
    if (!report) return 1;
    HANDLE thread = NULL;
    const char *error = start_audio(&thread);
    if (error) {
        fprintf(report, "FAIL %s\n", error);
        fclose(report);
        return 1;
    }
    int max_left = 0, max_right = 0, most_heard = 0, fewest_heard = CROWD;
    float lowest = 1.0f, highest = 1.0f;
    a3_context formulas;
    a3_init(&formulas, RATE, NULL, NULL, 0);
    a3_source moving;
    a3_source_init(&moving);
    for (int step = 0; step < 150; step++) {
        orbit_angle += 0.04f; /* 4 radians a second: up to 24 m/s */
        ui.source = orbit_at(orbit_angle);
        ui.velocity = a3_vec3_make(4.0f * ORBIT_X * cosf(orbit_angle), 0.0f, 4.0f * ORBIT_Z * sinf(orbit_angle));
        ui.occlusion = step < 75 ? 0.0f : 0.5f;
        publish(&ui);
        moving.position = ui.source;
        moving.velocity = ui.velocity;
        float pitch = a3_doppler(&formulas, &moving);
        lowest = fminf(lowest, pitch);
        highest = fmaxf(highest, pitch);
        Sleep(10);
        if (peak_left > max_left) max_left = (int)peak_left;
        if (peak_right > max_right) max_right = (int)peak_right;
        if (step >= 20) { /* past the start */
            int heard = 0;
            for (int k = 0; k < CROWD; k++) heard += (crowd_heard >> k) & 1;
            if (heard > most_heard) most_heard = heard;
            if (heard < fewest_heard) fewest_heard = heard;
        }
    }
    stop_audio(thread);
    /* of the 6 places the sound and the music take 2; a chirp fading out is heard beside the 4 that took over */
    int crowd_ok = fewest_heard >= 1 && most_heard <= CROWD_LIMIT;
    int ok = frames_played >= RATE && max_left > 100 && max_right > 100 && lowest < 0.98f && highest > 1.02f &&
             crowd_ok;
    fprintf(report, "%s %s (%.0f ms of buffer): %.2f s played, peak left %d, right %d, Doppler pitch x%.3f to x%.3f\n",
            ok ? "OK" : "FAIL", output_name, latency_ms, (double)frames_played / RATE, max_left, max_right, lowest,
            highest);
    fprintf(report, "%s crowd of %d with a voice limit of %d: %d to %d chirps heard\n", crowd_ok ? "OK" : "FAIL",
            CROWD, CROWD_LIMIT, fewest_heard, most_heard);
    if (picture_path) {
        ui.radius = 1.0f;
        int drawn = save_picture(picture_path);
        fprintf(report, "%s picture %s\n", drawn ? "OK" : "FAIL", picture_path);
        ok = ok && drawn;
    }
    fclose(report);
    return ok ? 0 : 1;
}

int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR command_line, int show)
{
    (void)previous;
    (void)command_line;
    int arg = 1;
    if (arg < __argc && strcmp(__argv[arg], "-waveout") == 0) {
        force_waveout = 1;
        arg++;
    }
    if (arg + 1 < __argc && strcmp(__argv[arg], "-selftest") == 0)
        return self_test(__argv[arg + 1], arg + 2 < __argc ? __argv[arg + 2] : NULL);

    a3_wav wav;
    memset(&wav, 0, sizeof wav);
    if (arg < __argc) {
        if (!load_sound(__argv[arg], &wav)) {
            MessageBoxA(NULL, wav.error ? wav.error : "Cannot read the file.", "A3DSR demo", MB_ICONERROR);
            return 1;
        }
    } else {
        make_sound();
    }
    setup_mixer();

    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursor(NULL, IDC_CROSS);
    wc.lpszClassName = "A3DSRDemo";
    RegisterClassA(&wc);
    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT r = { 0, 0, width, height };
    AdjustWindowRect(&r, style, FALSE);
    window = CreateWindowA("A3DSRDemo", "A3DSR - Windows demo", style, CW_USEDEFAULT, CW_USEDEFAULT,
                           r.right - r.left, r.bottom - r.top, NULL, NULL, instance, NULL);

    HANDLE thread = NULL;
    const char *error = start_audio(&thread);
    if (error) {
        MessageBoxA(window, error, "A3DSR demo", MB_ICONERROR);
        return 1;
    }
    ShowWindow(window, show);
    SetTimer(window, 1, 16, NULL);

    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    stop_audio(thread);
    a3_wav_free(&wav);
    return 0;
}
