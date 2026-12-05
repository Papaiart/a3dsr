# A3DSR

**A small, portable 3D audio mixer in C99** by [PapaiArt](https://github.com/Papaiart), the sound-side sibling of
[R3DSR](https://github.com/Papaiart/r3dsr).

A3DSR mixes sound sources placed in 3D into a stereo buffer that you own and hand to your platform's audio output
however it wants it. The mixer allocates nothing, does no I/O, takes no locks and needs only the C standard
library, so it can run straight from an audio callback, on a PC, in a browser or on a microcontroller with an FPU.

Status: version 0.2, the second milestone of [the plan](docs/plan.md) (in Hungarian).

## Features

- Mono 16-bit sources mixed into interleaved stereo, as `float` (unclipped) or `int16` (rounded and clipped)
- Distance attenuation: OpenAL's clamped inverse, linear and exponential models, or none
- Equal-power stereo panning from the listener's position and orientation, exactly mirrored left to right
- For headphones, a spherical head model instead of panning, per source: the interaural time difference
  (Woodworth's formula, read from the source's own buffer between two frames, so no delay line) and Brown and
  Duda's head shadow filter on each ear, plus a little rear shadow so sounds behind are duller
- Sources with a size: inside its radius a source surrounds the listener, so one passing through the head does
  not jump from ear to ear
- Gain, delay and shadow changes slide over a short ramp (5 ms by default), so moving sources do not click
- Looping, one-shot and restartable sources, driven by a play counter the game owns
- Byte-identical output however the mixing is split into calls: mixing 1000 frames at once gives the same bytes
  as mixing them 7 at a time
- An optional WAV loader: PCM 8/16/24/32-bit and float, mono or stereo (optionally mixed down), extensible
  headers, endian- and alignment-safe, never reads outside its buffer; and a WAV header writer
- A Win32 demo with live output through waveOut: drag a sound around your head and switch the head cues

Coming next (see [docs/plan.md](docs/plan.md)): resampling with pitch and Doppler, occlusion low-pass, a reverb
bus, voice limits with priorities, and WASAPI output.

## Getting started

```bash
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
build/Release/a3dsr_flyby build/flyby.wav            # a buzz flying past, left to right
build/Release/a3dsr_flyby build/flyby2.wav sound.wav # the same with your own 48 kHz WAV
build/Release/a3dsr_flyby -head build/flyby_head.wav # with the head cues: for headphones
```

The Windows demo is a separate project that uses the engine from the outside:

```bash
cmake -S win32_demo -B win32_demo/build
cmake --build win32_demo/build --config Release
win32_demo/build/Release/a3dsr_win32_demo.exe [sound.wav]
```

```c
#include "a3dsr.h"

static a3_source sources[32];
static a3_voice voices[32];
a3_context ctx;

a3_init(&ctx, 48000, sources, voices, 32);
a3_source_init(&sources[0]);
sources[0].buffer = &explosion;                 /* a3_buffer: int16 mono samples, frame count, rate */
sources[0].position = a3_vec3_make(3, 0, -2);   /* +X right, +Y up, the listener looks down -Z */
sources[0].head_cues = A3_HEAD_ALL;             /* for headphones; 0 pans for speakers */
sources[0].play_count++;                        /* start (or start again) */

/* every audio callback, or every game frame before mixing */
ctx.listener.position = player_position;
a3_mix_s16(&ctx, out, frames);                  /* out: frames * 2 samples, left, right */
```

A **source** is what the game says (sound, position, gain, distance model, looping, play counter). A **voice** is
what the mixer remembers (how far it has played, its gain ramp). The game writes only sources and the listener,
the mixer writes only voices.

## Performance

64 looping sources moving every 10 ms (so every voice is ramping all the time), 48 kHz, 16-bit output, measured
with `a3dsr_bench` on one core of a desktop CPU (MSVC, Release):

| Voices | Per voice per second of audio | Voices in 1% of a core |
|---|---|---|
| panned | about 72 µs | about 140 |
| with every head cue | about 440 µs | about 23 |

The head cues are not tuned yet: while a voice ramps, each frame works out six parameters, reads two
interpolated delays and runs two filters.

## Files

| File | What |
|---|---|
| `a3dsr.h`, `a3dsr.c` | the mixer: no allocation, no I/O |
| `a3dsr_wav.h`, `a3dsr_wav.c` | the WAV loader (allocates through `A3DSR_REALLOC` / `A3DSR_FREE`) and header writer |
| `examples/flyby.c` | a source flying past, rendered to a WAV file |
| `examples/bench.c` | the benchmark above |
| `win32_demo/` | the Windows demo, live through waveOut (a separate CMake project) |
| `tests/` | the tests, with expected values worked out by hand; `ctest` writes WAV files to `build/test_output` |
| `docs/plan.md` | the design and the milestones (Hungarian) |

## License

BSD 2-Clause, see [LICENSE](LICENSE).
