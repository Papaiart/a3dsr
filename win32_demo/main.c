/*
 * A3DSR audio engine
 * Copyright (c) 2026 PapaiArt. SPDX-License-Identifier: BSD-2-Clause (see LICENSE)
 */
/*
 * A3DSR Windows demo: a sound you move around your head with the mouse, played live through waveOut.
 *
 *   a3dsr_win32_demo [sound.wav]
 *   a3dsr_win32_demo -selftest <report.txt> [picture.bmp]
 *       plays 1.5 s quietly, without a window, reports what it played, and draws what the window would show
 *
 * The window is a map seen from above: you are in the middle, looking up the screen. Drag the sound with the
 * left mouse button, or let it orbit. Keys:
 *   H       head cues: off (equal-power panning, for speakers), ITD, head shadow, both (for headphones)
 *   O       orbit on / off
 *   R       the source's radius: a point, or 1 m (it surrounds you when it comes closer)
 *   Left / Right   turn your head
 *   Space   start / stop the sound
 *   Esc     quit
 *
 * The threads: the window's thread writes the controls into one slot of a triple buffer and swaps it in with one
 * atomic exchange; the audio thread takes the newest slot at the start of each 10 ms buffer, sets the sources
 * and mixes. The mixer itself never waits and never allocates, and the window never touches its state.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "a3dsr.h"
#include "a3dsr_wav.h"

#define RATE 48000
#define BUFFER_FRAMES (RATE / 100) /* 10 ms */
#define BUFFER_COUNT 8             /* 80 ms queued: waveOut needs some room */
#define PIXELS_PER_METRE 40.0f
#define PI 3.14159265358979f

/* What the window asks the audio thread for. */
typedef struct {
    a3_vec3 source;
    float heading;   /* radians, 0 = looking down -Z, positive turns right */
    uint8_t cues;
    uint8_t playing;
    float radius;
} controls;

/* The triple buffer: the window writes slots[back], then swaps it with the middle one (bit 4 says it is new);
   the audio thread swaps the middle with its front one when it is new. */
static controls slots[3];
static int back = 1, front = 0;
static volatile LONG middle = 2;

static void publish(const controls *c)
{
    slots[back] = *c;
    back = (int)(InterlockedExchange(&middle, back | 4) & 3);
}

static const controls *latest(void)
{
    if (middle & 4) front = (int)(InterlockedExchange(&middle, front) & 3);
    return &slots[front];
}

/* the audio thread's own state */
static a3_context ctx;
static a3_source sources[1];
static a3_voice voices[1];
static a3_buffer sound;
static int16_t buffers[BUFFER_COUNT][BUFFER_FRAMES * 2];
static WAVEHDR headers[BUFFER_COUNT];
static HWAVEOUT device;
static HANDLE buffer_done;
static volatile LONG quitting, peak_left, peak_right, buffers_played;
static uint32_t play_count;

static void fill(int i)
{
    const controls *c = latest();
    a3_source *s = &sources[0];
    s->position = c->source;
    s->head_cues = c->cues;
    s->radius = c->radius;
    if (c->playing && s->play_count == 0) s->play_count = ++play_count;
    if (!c->playing) s->play_count = 0;
    ctx.listener.forward = a3_vec3_make(sinf(c->heading), 0.0f, -cosf(c->heading));
    a3_mix_s16(&ctx, buffers[i], BUFFER_FRAMES);

    int left = 0, right = 0;
    for (int f = 0; f < BUFFER_FRAMES; f++) {
        int l = abs(buffers[i][f * 2]), r = abs(buffers[i][f * 2 + 1]);
        if (l > left) left = l;
        if (r > right) right = r;
    }
    InterlockedExchange(&peak_left, left);
    InterlockedExchange(&peak_right, right);
    InterlockedIncrement(&buffers_played);
    waveOutWrite(device, &headers[i], sizeof headers[i]);
}

static DWORD WINAPI audio_thread(LPVOID unused)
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

static const char *start_audio(HANDLE *thread)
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
    *thread = CreateThread(NULL, 0, audio_thread, NULL, 0, NULL);
    return NULL;
}

static void stop_audio(HANDLE thread)
{
    InterlockedExchange(&quitting, 1);
    SetEvent(buffer_done);
    WaitForSingleObject(thread, INFINITE);
    waveOutReset(device);
    for (int i = 0; i < BUFFER_COUNT; i++) waveOutUnprepareHeader(device, &headers[i], sizeof headers[i]);
    waveOutClose(device);
    CloseHandle(buffer_done);
}

/* A loop of one second: eight short bursts of noise (easy to place: they have every frequency) over a low buzz. */
static int16_t synth[RATE];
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

/* the window's state */
static controls ui = { { 3.0f, 0.0f, -2.0f }, 0.0f, 0, 1, 0.0f };
static int orbit = 1, dragging;
static float orbit_angle;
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
    HBRUSH source_brush = CreateSolidBrush(ui.playing ? RGB(255, 170, 60) : RGB(110, 90, 60));
    SelectObject(dc, source_brush);
    circle(dc, sx, sy, 7);

    /* what the mixer works out for it (the formulas are pure, so the window has its own context for them) */
    a3_context formulas;
    a3_init(&formulas, RATE, NULL, NULL, 0);
    formulas.listener.forward = a3_vec3_make(sinf(ui.heading), 0.0f, -cosf(ui.heading));
    float distance = sqrtf(ui.source.x * ui.source.x + ui.source.z * ui.source.z);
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
    TEXT_LINE("A3DSR - drag the sound with the mouse. H head cues, O orbit, R radius, arrows turn, Space start/stop");
    TEXT_LINE("head cues: %s", cue_names[ui.cues & 3]);
    TEXT_LINE("distance %.2f m, pan %+.2f, orbit %s, radius %.0f m", distance, pan, orbit ? "on" : "off", ui.radius);
    if (ui.cues & A3_HEAD_ITD)
        TEXT_LINE("interaural delay %.3f ms (%.1f frames)", a3_itd_frames(&formulas, pan) * 1000.0f / RATE,
                  a3_itd_frames(&formulas, pan));
    if (ui.cues & A3_HEAD_SHADOW)
        TEXT_LINE("high frequencies: left x%.2f, right x%.2f (before the rear shadow)", a3_shadow_gain(-pan),
                  a3_shadow_gain(pan));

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
    DeleteObject(source_brush);
    DeleteObject(bitmap);
    DeleteDC(dc);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_TIMER:
        if (orbit && !dragging) {
            orbit_angle += 0.016f * 0.8f; /* 0.8 radians a second */
            ui.source = a3_vec3_make(3.0f * sinf(orbit_angle), 0.0f, -3.0f * cosf(orbit_angle));
        }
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
        orbit_angle = atan2f(ui.source.x, -ui.source.z); /* the orbit carries on from here */
        return 0;
    case WM_KEYDOWN:
        switch (wparam) {
        case 'H': ui.cues = (uint8_t)((ui.cues + 1) & 3); break;
        case 'O': orbit = !orbit; break;
        case 'R': ui.radius = ui.radius > 0.0f ? 0.0f : 1.0f; break;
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
    a3_init(&ctx, RATE, sources, voices, 1);
    a3_source_init(&sources[0]);
    sources[0].buffer = &sound;
    sources[0].looping = 1;
    sources[0].reference_distance = 1.5f;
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

/* No window: 1.5 s of the sound going round, with every head cue, then a report of what was played. */
static int self_test(const char *report_path, const char *picture_path)
{
    make_sound();
    ui.cues = A3_HEAD_ALL;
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
    int max_left = 0, max_right = 0;
    for (int step = 0; step < 150; step++) {
        orbit_angle += 0.04f;
        ui.source = a3_vec3_make(3.0f * sinf(orbit_angle), 0.0f, -3.0f * cosf(orbit_angle));
        publish(&ui);
        Sleep(10);
        if (peak_left > max_left) max_left = (int)peak_left;
        if (peak_right > max_right) max_right = (int)peak_right;
    }
    stop_audio(thread);
    int ok = buffers_played >= 100 && max_left > 100 && max_right > 100;
    fprintf(report, "%s buffers played %ld (10 ms each), peak left %d, right %d\n", ok ? "OK" : "FAIL",
            (long)buffers_played, max_left, max_right);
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
    if (__argc >= 3 && strcmp(__argv[1], "-selftest") == 0) return self_test(__argv[2], __argc >= 4 ? __argv[3] : NULL);

    a3_wav wav;
    memset(&wav, 0, sizeof wav);
    if (__argc >= 2) {
        if (!load_sound(__argv[1], &wav)) {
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
