# A3DSR Windows demo

A sound you move around your head with the mouse, played live through waveOut. It is a separate project: it uses
the engine only through its public headers and links `a3dsr::wav`, the way an application would.

```bash
cmake -S win32_demo -B win32_demo/build
cmake --build win32_demo/build --config Release
win32_demo/build/Release/a3dsr_win32_demo.exe [sound.wav]
```

The window is a map seen from above: you are in the middle, looking up the screen; the rings are 1, 2, 4 and 8 m.
The sound is a loop of short noise bursts over a low buzz (or your own 48 kHz WAV, mixed down to mono).

| Key | What |
|---|---|
| mouse, left button | drag the sound |
| H | head cues: off (equal-power panning, for speakers), ITD, head shadow, both (for headphones) |
| O | the sound orbits you, or stays where you put it |
| R | the sound's radius: a point, or 1 m (it surrounds you when it comes closer) |
| Left, Right | turn your head by 15 degrees |
| Space | start / stop the sound |
| Esc | quit |

The text shows the distance and pan, and with the head cues the interaural delay and how much of the high
frequencies each ear gets; the bars at the bottom are the output level.

Threads: the window writes its controls into a triple buffer and swaps them in with one atomic exchange; the
audio thread, woken by waveOut when a 10 ms buffer is done, takes the newest controls, sets the source and mixes
the next buffer. Eight buffers are queued (80 ms), which waveOut needs.

`a3dsr_win32_demo -selftest report.txt [picture.bmp]` plays 1.5 seconds quietly without a window, writes how
many buffers it played and their peaks, and draws what the window would show.
