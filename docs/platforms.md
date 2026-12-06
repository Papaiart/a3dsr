# Connecting A3DSR to an audio output

The mixer only fills buffers: `a3_mix_float` (interleaved stereo `float`, 1.0 = full scale, not clipped) or
`a3_mix_s16` (interleaved stereo `int16_t`, rounded and clipped). It allocates nothing, takes no locks and never
waits, so it can be called straight from an audio callback. How many frames each call asks for does not matter:
the output is the same bytes however the mixing is split, and on whatever platform (see Portability in the
README).

## In another build system

Compile `a3dsr.c` (and `a3dsr_wav.c` for the loader) as C99 and link the C math library (`-lm` with GCC and
Clang). It needs no other flags: it turns off contracted multiply-adds itself, with a pragma. Do not build it with
`-ffast-math`, `-Ofast` or `/fp:fast`, which allow the compiler to reorder and fuse the arithmetic, and do not
turn on flush-to-zero (FTZ / DAZ) on the thread that mixes: the output would no longer be the same bytes as
elsewhere (it would still sound the same).

The game thread writes the sources and the listener, the audio thread mixes. Either guard them with your own
lock (outside the callback), or hand over a copy each time with the triple buffer in `a3dsr_snapshot.h`, as the
Windows demo does.

## SDL 2

```c
static void callback(void *user, Uint8 *stream, int bytes)
{
    a3_mix_float((a3_context *)user, (float *)stream, bytes / (int)(2 * sizeof(float)));
}

SDL_AudioSpec want = { 0 }, have;
want.freq = 48000;
want.format = AUDIO_F32SYS;
want.channels = 2;
want.samples = 512;                 /* about 10 ms */
want.callback = callback;
want.userdata = &ctx;
SDL_AudioDeviceID device = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
/* have.freq is the rate you got: give it to a3_init */
SDL_PauseAudioDevice(device, 0);
```

## miniaudio

```c
static void callback(ma_device *device, void *out, const void *in, ma_uint32 frames)
{
    (void)in;
    a3_mix_float((a3_context *)device->pUserData, (float *)out, (int)frames);
}

ma_device_config config = ma_device_config_init(ma_device_type_playback);
config.playback.format = ma_format_f32;
config.playback.channels = 2;
config.sampleRate = 48000;
config.dataCallback = callback;
config.pUserData = &ctx;
ma_device device;
ma_device_init(NULL, &config, &device);
ma_device_start(&device);
```

## WASAPI (Windows)

Shared mode, event-driven, 32-bit float: see `win32_demo/main.c` (`wasapi_thread`). Open the default output with
`AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM`, so Windows converts 48 kHz stereo float to
the device's own format. Then each time the event fires, take `GetBufferSize - GetCurrentPadding` frames from
`IAudioRenderClient_GetBuffer` and mix straight into them with `a3_mix_float`. A 20 ms buffer is refilled about
every 10 ms.

## waveOut (Windows)

Simpler than WASAPI (no COM), with more delay: queue a few 16-bit buffers (the demo queues eight of 10 ms) with
`CALLBACK_EVENT`, and refill each one that comes back with `WHDR_DONE` set, using `a3_mix_s16`. Run the demo with
`-waveout` to hear it.

## A microcontroller with I2S and DMA

Use a circular DMA buffer of two halves. When the DMA has played one half (the half-transfer and transfer-complete
interrupts), mix the next frames into that half. Do it in the interrupt, or in a high-priority task it wakes:

```c
#define HALF 256                          /* frames: 5.3 ms at 48 kHz */
static int16_t dma[HALF * 2 * 2];         /* two halves of interleaved stereo */

void i2s_half_done(void)     { a3_mix_s16(&ctx, dma, HALF); }
void i2s_complete_done(void) { a3_mix_s16(&ctx, dma + HALF * 2, HALF); }
```

The mixer needs an FPU for `float` (a Cortex-M4F or M7, say); the few `double` operations (the
playback step, the low-pass coefficient, and `pow` for occlusion, air and the exponential distance model, once per
voice per mix call) run in software on a single-precision FPU. CI builds it for a Cortex-M4F with
`arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16`. Leave the FPU's flush-to-zero
bit (FZ in FPSCR) off, as it is after reset. The context is about 20 KB (the block accumulator, the reverb bus, one worker's
12 KB of scratch, and the voice limit's 4 KB heap), plus 80 bytes per source and 184 per voice (on x64; a little less
with 32-bit pointers). A reverb needs `a3_reverb_memory(rate, room)` floats
more. For a 256-frame half, A3_BLOCK_FRAMES (256) makes each call exactly one block.

## On several threads

To share the voices among threads, set `ctx.lanes` to `source_count * A3_LANE_FLOATS` floats of your own. Give
each thread an `a3_worker`, and drive the blocks yourself (see `a3dsr.h`):

```c
a3_mix_begin(&ctx, frames);
while (a3_block_begin(&ctx) > 0) {
    /* at the same time, thread t: a3_block_mix(&ctx, &workers[t], first[t], count[t]); */
    /* then, once they are all done: */
    a3_block_end_float(&ctx, out);
}
```

The output is the same bytes as on one thread. `examples/threads.h` has a small pool that does this, for the
benchmark and the tests. A block (256 frames) is a fraction of a millisecond of work, so the threads must be awake
already: wake-ups from sleep cost about as much as they save. Threads help when there are many expensive voices
(head cues, Doppler, filters). A few plain voices are better mixed on one thread.
