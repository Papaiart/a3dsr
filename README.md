# A3DSR

[![CI](https://github.com/Papaiart/a3dsr/actions/workflows/ci.yml/badge.svg)](https://github.com/Papaiart/a3dsr/actions/workflows/ci.yml)

**A small, portable 3D audio mixer in C99** by [PapaiArt](https://github.com/Papaiart), the sound-side sibling of
[R3DSR](https://github.com/Papaiart/r3dsr).

A3DSR mixes sound sources placed in 3D into a stereo buffer that you own and hand to your platform's audio output
however it wants it. The mixer allocates nothing, does no I/O, takes no locks and needs only the C standard
library, so it can run straight from an audio callback, on a PC, in a browser or on a microcontroller with an FPU.

Status: version 0.8, the eighth milestone of [the plan](docs/plan.md) (in Hungarian).

The [programmer's manual](docs/manual/a3dsr_manual.pdf) (PDF, 45 pages) explains every feature, with examples that
are compiled and run, and plots made from what the mixer itself wrote.

## Features

- Mono and stereo 16-bit sources mixed into interleaved stereo, as `float` (unclipped) or `int16` (rounded and
  clipped)
- Distance attenuation: OpenAL's clamped inverse, linear and exponential models, or none
- Equal-power stereo panning from the listener's position and orientation, exactly mirrored left to right
- For headphones, a spherical head model instead of panning, per source: the interaural time difference
  (Woodworth's formula, read from the source's own buffer between two frames, so no delay line) and Brown and
  Duda's head shadow filter on each ear, plus a little rear shadow so sounds behind are duller
- Sources with a size: inside its radius a source surrounds the listener, so one passing through the head does
  not jump from ear to ear
- Buffers at any sample rate, a pitch per source, and the Doppler shift from the listener's and the sources'
  velocities (OpenAL's formula): a 32.32 fixed-point playback position and step, so a long sound never drifts, read
  between frames by linear interpolation
- Occlusion and air absorption: a source behind a wall loses gain and, through a one-pole low-pass filter, its
  high frequencies (set by the gain left at 5 kHz, as in OpenAL's EFX); the air between takes some more with
  distance. The filter only runs when something is in the way
- Stereo buffers for music, ambience and UI sounds: each channel to its own side, faded by distance and occlusion
  but not panned; and relative sources, placed around the listener so they follow it
- Reverb: each source sends some of itself into one bus that goes through early reflections (six panned taps) and
  a Freeverb-style late reverb (8 comb and 4 allpass filters per ear) whose decay time is set in seconds; the
  reverb's memory is yours too, and a voice that sends nothing costs nothing more
- A voice limit: only the most important voices are heard (priority times how loud each would be, its reverb
  send included), the others fade out and go on virtually, moving through their buffers exactly as if they were
  heard, so they come back where they would be; the choice is made again as sources move, start and stop, and
  every 256 frames, so the output still does not depend on how the mixing is split
- Gain, delay, shadow, filter, send and playback speed changes slide over a short ramp (5 ms by default), so moving
  sources do not click and their pitch does not jump
- Looping, one-shot and restartable sources, driven by a play counter the game owns
- Byte-identical output however the mixing is split into calls: mixing 1000 frames at once gives the same bytes
  as mixing them 7 at a time
- Byte-identical output on every platform: the mixer has its own cos, asin, acos and pow, so MSVC, GCC and Clang,
  on x64, x86 and ARM, give the same bytes; CI checks it on Windows, Linux and macOS (see
  [Portability](#portability))
- Mixing on several threads with the same bytes as on one: the engine starts no threads, but your threads can
  each mix a share of the voices of a block, with a small scratch (`a3_worker`) of their own
- An optional WAV loader: PCM 8/16/24/32-bit and float, mono or stereo (optionally mixed down), extensible
  headers, endian- and alignment-safe, never reads outside its buffer, ready to play as a buffer; and a WAV header
  writer
- A lock-free triple buffer (`a3dsr_snapshot.h`, header-only) to hand the sources and the listener from the game
  thread to the audio thread with one atomic exchange
- A Win32 demo with live output through WASAPI (about 20 ms of buffer) or waveOut: drag a sound around your head,
  switch the head cues and the Doppler shift, put a wall in the way, play music that stays with you, switch on a
  large room, and hear a crowd through a voice limit
- A 3D showcase, drawn by [R3DSR](https://github.com/Papaiart/r3dsr) and simulated by
  [P3DSR](https://github.com/Papaiart/p3dsr): a car whose engine follows its wheels, a drone at 24 m/s, a fountain
  that surrounds you, a hall whose walls muffle the radio inside and whose reverb takes over when you walk in, and a
  sound for every collision, with a radar of the voices heard and virtual. It opens with an 80 s tour and can render
  that tour to frames and a WAV file for a video
- How to connect it to SDL, miniaudio, WASAPI, waveOut or a microcontroller's I2S DMA:
  [docs/platforms.md](docs/platforms.md)

All eight milestones of [the plan](docs/plan.md) are done.

## Getting started

```bash
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
build/Release/a3dsr_flyby build/flyby.wav            # a buzz flying past, left to right
build/Release/a3dsr_flyby build/flyby2.wav sound.wav # the same with your own 48 kHz WAV
build/Release/a3dsr_flyby -head build/flyby_head.wav # with the head cues: for headphones
build/Release/a3dsr_flyby -speed 30 build/fast.wav   # at 30 m/s: the Doppler shift is easy to hear
build/Release/a3dsr_flyby -wall build/wall.wav       # behind a wall in the middle: duller and quieter
build/Release/a3dsr_flyby -reverb build/hall.wav     # through a large hall: far away it is mostly reverb
```

The Windows demos are a separate project that uses the engine from the outside (the first configure downloads R3DSR,
UI3DSR and P3DSR for the showcase, see [win32_demo/README.md](win32_demo/README.md)):

```bash
cmake -S win32_demo -B win32_demo/build
cmake --build win32_demo/build --config Release
win32_demo/build/Release/a3dsr_win32_demo.exe [-waveout] [sound.wav]
win32_demo/build/Release/a3dsr_showcase.exe [-waveout]
```

For other outputs (SDL, miniaudio, a microcontroller) see [docs/platforms.md](docs/platforms.md).

Two more build options, for GCC and Clang: `-DA3DSR_SANITIZE=ON` builds everything with AddressSanitizer and
UndefinedBehaviorSanitizer, and `-DA3DSR_FUZZ=ON` (Clang) builds `a3dsr_fuzz_wav`, a libFuzzer target for the WAV
loader.

```c
#include "a3dsr.h"

static a3_source sources[32];
static a3_voice voices[32];
a3_context ctx;

a3_init(&ctx, 48000, sources, voices, 32);
a3_source_init(&sources[0]);
sources[0].buffer = &explosion;                 /* a3_buffer: int16 samples, frame count, rate */
sources[0].position = a3_vec3_make(3, 0, -2);   /* +X right, +Y up, the listener looks down -Z */
sources[0].head_cues = A3_HEAD_ALL;             /* for headphones; 0 pans for speakers */
sources[0].velocity = a3_vec3_make(-20, 0, 0);  /* metres a second, for the Doppler shift; pitch: 1 */
sources[0].occlusion = 0.5f;                    /* half behind something: quieter and duller */
sources[0].play_count++;                        /* start (or start again) */

a3_source_init(&sources[1]);
sources[1].buffer = &music;                     /* channels = 2: each to its own side, not panned */
sources[1].relative = 1;                        /* at (0, 0, 0) around the listener: in the head */
sources[1].looping = 1;
sources[1].play_count++;

static float room_memory[40000];                /* a3_reverb_memory(48000, 1) floats, about 29 000 */
static a3_reverb room;
a3_reverb_init(&room, 48000, 1.0f, room_memory, 40000);
room.decay = 2.0f;                              /* seconds to fall by 60 dB */
ctx.reverb = &room;
sources[0].reverb_send = 0.3f;                  /* 30% of it into the room */

ctx.max_voices = 16;                            /* the 16 most important heard, the rest virtual */
sources[0].priority = 4.0f;                     /* worth four times its gain */

/* every audio callback, or every game frame before mixing */
ctx.listener.position = player_position;
a3_mix_s16(&ctx, out, frames);                  /* out: frames * 2 samples, left, right */
```

A **source** is what the game says (sound, position, velocity, gain, pitch, occlusion, reverb send, priority,
distance model, looping, play counter). A **voice** is what the mixer remembers (where it is playing, its ramps).
The game writes only sources and the listener, the mixer writes only voices. To mix on another thread, keep three
copies of the sources and the listener and hand them over with `a3dsr_snapshot.h`:

```c
#include "a3dsr_snapshot.h"
static a3_triple triple;                        /* a3_triple_init(&triple), and fill all three slots */

/* game thread */
fill(&slots[a3_triple_back(&triple)]);
a3_triple_publish(&triple);

/* audio thread, each callback */
int i = a3_triple_front(&triple);
ctx.sources = slots[i].sources;
ctx.listener = slots[i].listener;
a3_mix_s16(&ctx, out, frames);
```

## Performance

64 looping sources moving every 10 ms (so every voice is ramping all the time), 48 kHz, 16-bit output, measured
with `a3dsr_bench` on a desktop CPU (MSVC, Release, wall clock):

| Voices | Per voice per second of audio | Voices in 1% of a core | Before tuning (0.6) |
|---|---|---|---|
| panned, at the buffer's own rate | about 78 µs | about 130 | about 76 µs |
| panned, with Doppler (reading between frames, the step ramping) | about 172 µs | about 58 | about 275 µs |
| panned, behind walls that keep moving (the low-pass filter running and ramping) | about 155 µs | about 65 | about 280 µs |
| with every head cue | about 330 µs | about 30 | about 450 µs |
| stereo, relative, still (not ramping) | about 75 µs | about 130 | about 72 µs |
| panned, each sending to the reverb (the reverb's share included) | about 140 µs | about 70 | about 300 µs |
| with every head cue, the 16 nearest heard (the voice limit), per source | about 110 µs | about 90 | about 160 µs |

The reverb itself runs once per block whatever the number of voices: about 1.2 ms per second of audio, 0.12% of a
core. A voice at its buffer's own rate, at a whole frame, without head cues, with nothing in the way and sending
nothing to the reverb, takes the plain path that copies samples. Any other voice takes the general path: it works
out each frame's position, gathers the frames it reads into a window, interpolates and filters. The general path
computes only the parameters its variant needs, each frame by frame only while it ramps; at a step of exactly 1
from a whole frame it reads the window without interpolating. Every one of these shortcuts gives the same bytes as
the long way round (the benchmark's checksums did not change with them). There is no SIMD: the core stays portable
C99.

With a voice limit of 16 the 64 sources cost about a third of what they cost all heard: the 48 virtual voices, the
fades and the choice (made at every call, as the sources keep moving) add to what the 16 heard cost. A virtual
voice whose step is not ramping moves a whole block at once.

**On several threads** (the 64 sources with every head cue, wall clock, the same bytes as on one thread):

| Threads | Per voice per second of audio | Faster than one thread |
|---|---|---|
| 1 | about 330 µs | |
| 2 | about 230 µs | 1.4× |
| 4 | about 170 µs | 1.9× |
| 8 | about 150 µs | 2.2× |

A block (at most 256 frames) is only about 80 µs of work on one thread here, so the threads meet at every block, the
lanes are added on one thread at its end, and they travel between cores: that is what keeps 8 threads from being 8
times faster. The threads must also be awake: waking them from sleep at every block costs about as much as they
save, so the pool in `examples/threads.h` spins a little before it sleeps. Threads pay off with many expensive
voices (head cues, Doppler, filters); a few plain voices are better mixed on one thread.

## Portability

The mixer gives the same bytes on every platform, not only on the one it was tested on. The C libraries' `cosf`,
`asinf`, `acosf` and `powf` differ in their last bit from one library to the next (MSVC's and glibc's on 1 to 6%
of their inputs), so the mixer has its own, made of `+`, `-`, `*`, `/` and `sqrt`, which IEEE 754 rounds the same
everywhere. They run once per voice per mix call, not per sample, and are within 1 to 2.4 ulp (pow within half an ulp).
Three things must hold for it:

- `float` and `double` are IEEE single and double, evaluated at their own precision: x64, x86 with SSE2, ARM,
  RISC-V. Not the x87 (32-bit x86 built without SSE2). On 32-bit x86, MSVC would do arithmetic on a returned
  `float` in the x87 at double precision, so there the mixer's own functions are `__vectorcall`.
- Multiply-adds are not contracted into FMAs (which round once where the source rounds twice). `a3dsr.c` turns
  contraction off itself with a pragma, and the CMake build passes `-ffp-contract=off` too. Never build it with
  `-ffast-math` or `/fp:fast`.
- The mixing thread does not flush denormals to zero (FTZ / DAZ in the SSE control register, or the FZ bit of an
  ARM FPU).

`test_reference` hashes the helper functions over many inputs and every byte of two busy scenes that use every
feature; the scenes are made without the C library's sin and cos. CI
([.github/workflows/ci.yml](.github/workflows/ci.yml)) runs it and the other tests on Windows (MSVC: x64, x86,
ARM64), Linux (GCC and Clang: x64, x86, ARM64, and 32-bit ARM under QEMU) and macOS (Apple Clang, ARM64), and checks
that the mixer builds for a Cortex-M4 with `arm-none-eabi-gcc`. It also runs every test under AddressSanitizer and
UndefinedBehaviorSanitizer (GCC and Clang), three million mutated WAV files through the loader, and a minute of
libFuzzer.

## Files

| File | What |
|---|---|
| `a3dsr.h`, `a3dsr.c` | the mixer: no allocation, no I/O |
| `a3dsr_snapshot.h` | the triple buffer for handing parameters to the audio thread (header-only, compiler atomics) |
| `a3dsr_wav.h`, `a3dsr_wav.c` | the WAV loader (allocates through `A3DSR_REALLOC` / `A3DSR_FREE`) and header writer |
| `examples/flyby.c` | a source flying past (at any speed, with the Doppler shift, behind a wall, in a hall), rendered to a WAV file |
| `examples/bench.c` | the benchmark above |
| `examples/threads.h` | a small thread pool (Win32 or POSIX threads) that mixes the voices on several threads, for the benchmark and the tests |
| `win32_demo/` | the Windows demos, live through WASAPI or waveOut: `main.c` the map, `showcase.c` the 3D showcase (a separate CMake project) |
| `tests/` | the tests, with expected values worked out by hand; `ctest` writes WAV files to `build/test_output` |
| `tests/test_reference.c` | hashes of the mixer's output, the same on every platform |
| `tests/fuzz_wav.c` | the WAV loader fed mutated files (a test), or a libFuzzer target |
| `.github/workflows/ci.yml` | the builds and tests on Windows, Linux and macOS, the sanitizers, fuzzing, a Cortex-M4 build |
| `docs/platforms.md` | connecting the mixer to SDL, miniaudio, WASAPI, waveOut or a microcontroller, and mixing on several threads |
| `docs/plan.md` | the design and the milestones (Hungarian) |

## License

A3DSR is free for noncommercial use under the [PolyForm Noncommercial License 1.0.0](LICENSE): personal projects,
study, research, hobby and amateur work, and use by charities, schools, public research and government
institutions. Any commercial use, such as a game or app that is sold or earns money, the firmware of a device that
is sold, or paid work for a client, needs a commercial license: see [COMMERCIAL.md](COMMERCIAL.md).

With every copy you pass on, keep the copyright notice in the sources, and include the license (or its URL) and
this line:

```
Required Notice: Copyright (c) 2026 PapaiArt (https://github.com/Papaiart)
```

Earlier versions were released under the BSD 2-Clause License: everything up to and including commit `c884402`
(version 0.8 included). Copies received under that license keep it; everything after that commit is under the
terms above.
