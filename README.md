# A3DSR

**A small, portable 3D audio mixer in C99** by [PapaiArt](https://github.com/Papaiart), the sound-side sibling of
[R3DSR](https://github.com/Papaiart/r3dsr).

A3DSR mixes sound sources placed in 3D into a stereo buffer that you own and hand to your platform's audio output
however it wants it. The mixer allocates nothing, does no I/O, takes no locks and needs only the C standard
library, so it can run straight from an audio callback, on a PC, in a browser or on a microcontroller with an FPU.

Status: version 0.6, the sixth milestone of [the plan](docs/plan.md) (in Hungarian).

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
- An optional WAV loader: PCM 8/16/24/32-bit and float, mono or stereo (optionally mixed down), extensible
  headers, endian- and alignment-safe, never reads outside its buffer, ready to play as a buffer; and a WAV header
  writer
- A lock-free triple buffer (`a3dsr_snapshot.h`, header-only) to hand the sources and the listener from the game
  thread to the audio thread with one atomic exchange
- A Win32 demo with live output through waveOut: drag a sound around your head, switch the head cues and the
  Doppler shift, put a wall in the way, play music that stays with you, switch on a large room, and hear a crowd
  through a voice limit

Coming next (see [docs/plan.md](docs/plan.md)): tuning, WASAPI output, and mixing on several threads.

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
distance model, looping, play counter). A **voice** is what the mixer remembers (where it is playing, its ramps). The game writes only sources
and the listener, the mixer writes only voices. To mix on another thread, keep three copies of the sources and the
listener and hand them over with `a3dsr_snapshot.h`:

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
with `a3dsr_bench` on one core of a desktop CPU (MSVC, Release):

| Voices | Per voice per second of audio | Voices in 1% of a core |
|---|---|---|
| panned, at the buffer's own rate | about 76 µs | about 130 |
| panned, with Doppler (reading between frames, the step ramping) | about 275 µs | about 36 |
| panned, behind walls that keep moving (the low-pass filter running and ramping) | about 280 µs | about 36 |
| with every head cue | about 450 µs | about 22 |
| stereo, relative, still (not ramping) | about 72 µs | about 140 |
| panned, each sending to the reverb (the reverb's share included) | about 300 µs | about 33 |
| with every head cue, the 16 nearest heard (the voice limit), per source | about 160 µs | about 62 |

The reverb itself runs once per block whatever the number of voices: about 1.2 ms per second of audio, 0.12% of a
core. A voice at its buffer's own rate, at a whole frame, without head cues, with nothing in the way and sending
nothing to the reverb, takes the plain path that copies samples; any other voice works out each frame's position,
gathers the frames it reads into a window, interpolates and filters. Neither path is tuned yet (milestone 7).

With a voice limit of 16 the 64 sources cost about a third of what they cost all heard: the 48 virtual voices, the
fades and the choice (made at every call, as the sources keep moving) add about 40% to what the 16 heard cost. A
virtual voice whose step is not ramping moves a whole block at once.

## Files

| File | What |
|---|---|
| `a3dsr.h`, `a3dsr.c` | the mixer: no allocation, no I/O |
| `a3dsr_snapshot.h` | the triple buffer for handing parameters to the audio thread (header-only, compiler atomics) |
| `a3dsr_wav.h`, `a3dsr_wav.c` | the WAV loader (allocates through `A3DSR_REALLOC` / `A3DSR_FREE`) and header writer |
| `examples/flyby.c` | a source flying past (at any speed, with the Doppler shift, behind a wall, in a hall), rendered to a WAV file |
| `examples/bench.c` | the benchmark above |
| `win32_demo/` | the Windows demo, live through waveOut (a separate CMake project) |
| `tests/` | the tests, with expected values worked out by hand; `ctest` writes WAV files to `build/test_output` |
| `docs/plan.md` | the design and the milestones (Hungarian) |

## License

BSD 2-Clause, see [LICENSE](LICENSE).
