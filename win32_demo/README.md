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
| D | the Doppler shift on / off |
| O | the sound orbits you (on an ellipse, 6 m by 2.5 m, so it comes and goes), or stays where you put it |
| Up, Down | orbit faster / slower |
| R | the sound's radius: a point, or 1 m (it surrounds you when it comes closer) |
| W | a wall between you and the sound: none, half (occlusion 0.5), whole (occlusion 1: half the gain, a tenth at 5 kHz) |
| M | music on / off: a stereo loop played relative to you, so it stays in your head as you turn |
| V | reverb on / off: a large room (decay 2 s) the sound sends 40% of itself to |
| L | a crowd of 16 chirps drifting around you: off, all heard, or a voice limit of 6 (the sound has priority 4, so it is always heard; the 4 nearest chirps get the places left; on the map a heard chirp is bright, a virtual one dim) |
| Left, Right | turn your head by 15 degrees |
| Space | start / stop the sound |
| Esc | quit |

The text shows the distance and pan, the sound's speed and the pitch the Doppler shift gives it, and with the head
cues the interaural delay and how much of the high frequencies each ear gets, and behind the wall what is left of
the gain and of the high frequencies; the bars at the bottom are the output level. The sound's velocity is how fast it moved over the last few frames of the window, so dragging it
quickly is heard too.

Threads: the window writes its controls into a triple buffer (`a3dsr_snapshot.h`) and publishes them with one
atomic exchange; the
audio thread, woken by waveOut when a 10 ms buffer is done, takes the newest controls, sets the source and mixes
the next buffer. Eight buffers are queued (80 ms), which waveOut needs.

`a3dsr_win32_demo -selftest report.txt [picture.bmp]` plays 1.5 seconds quietly without a window (the sound
orbiting fast, with every head cue and Doppler, behind half a wall for the second half, with the music, the reverb and the crowd limited), writes how many buffers it played, their peaks and the range of
the Doppler pitch, and draws what the window would show.
