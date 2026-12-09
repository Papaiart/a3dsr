# A3DSR Windows demos

Two programs: `a3dsr_win32_demo`, a sound you move round your head on a map, and `a3dsr_showcase`, a 3D world
in which every sound is mixed by A3DSR ([below](#the-showcase)).

## The map

A sound you move around your head with the mouse, played live through WASAPI (shared mode, 32-bit float, about
20 ms of buffer), or through waveOut (80 ms) if WASAPI cannot start or `-waveout` asks for it. It is a separate
project: it uses the engine only through its public headers and links `a3dsr::wav`, the way an application would.

```bash
cmake -S win32_demo -B win32_demo/build
cmake --build win32_demo/build --config Release
win32_demo/build/Release/a3dsr_win32_demo.exe [-waveout] [sound.wav]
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
atomic exchange. The audio thread takes the newest controls each time the device wants more, sets the sources and
mixes:
- **WASAPI:** the thread opens the default output for 48 kHz stereo float (Windows converts to the device's
  format) with a 20 ms buffer. Each time the device signals that it has room (about every 10 ms), the thread mixes
  straight into the device's buffer as many frames as there is room for.
- **waveOut:** eight 16-bit buffers of 10 ms are queued, and each one is refilled as it comes back.

The engine gives the same output however the frames are split, so the varying sizes do not matter. The text line
"output" says which one is playing and how much it buffers.

`a3dsr_win32_demo [-waveout] -selftest report.txt [picture.bmp]` plays 1.5 seconds quietly without a window (the sound
orbiting fast, with every head cue and Doppler, behind half a wall for the second half, with the music, the reverb and the crowd limited), writes which output it used, how much it played, the peaks and the range of
the Doppler pitch, how many chirps were heard, and draws what the window would show.

## The showcase

A small world drawn by [R3DSR](https://github.com/Papaiart/r3dsr), with panels by
[UI3DSR](https://github.com/Papaiart/ui3dsr), and simulated by
[P3DSR](https://github.com/Papaiart/p3dsr), in which every sound is mixed by A3DSR, live, with the camera as the
listener. There is no background music: the radio is heard only round the hall (it falls silent 28 m away, and
every sound's reverb fades with its distance). The radio plays a synthesized arpeggio; like every other sound it is
made when the program starts.

```bash
cmake -S win32_demo -B win32_demo/build          # the first time downloads R3DSR, UI3DSR and P3DSR from GitHub
cmake --build win32_demo/build --config Release
win32_demo/build/Release/a3dsr_showcase.exe [-waveout]
```

CMake downloads all three at the commits `CMakeLists.txt` names, checked against their SHA-256, so the first
configure needs the internet. To build from copies you already have, add
`-DFETCHCONTENT_SOURCE_DIR_R3DSR=path/to/r3dsr -DFETCHCONTENT_SOURCE_DIR_UI3DSR=path/to/ui3dsr
-DFETCHCONTENT_SOURCE_DIR_P3DSR=path/to/p3dsr`; to leave the showcase out, `-DA3DSR_BUILD_SHOWCASE=OFF`.

It opens with a tour of 82 s, with captions, which plays again and again until a key or the mouse takes over (T plays
it again). It shows:

| What | How it sounds |
|---|---|
| A car lapping an oval on ray cast wheels | The engine's pitch follows the rear wheels' spin through four gears, its loudness the throttle; the tyres scrub (band-passed noise, its loudness wandering, no tone) only when they really slide, braking into a bend; both shift with Doppler as it goes by |
| A drone on a figure of eight, 4 m up, at up to 24 m/s | Doppler at its clearest: about a semitone up as it comes, one down as it goes |
| A fountain | A source 2.5 m wide (`radius`): from afar a point, inside it all round you |
| A stone hall with a radio playing in it | Beside it, three P3DSR ray casts from you to the radio find the wall: `occlusion` 1, quieter and duller. At the door the line is clear and the highs come back. Inside, the reverb grows from open air (0.7 s) to the hall's (3.2 s) |
| A wrecking ball and a wall of boxes in the hall | Every collision a voice |
| A rain of 40 bodies | With a voice limit of 16 the loudest are heard and the rest play on silently (virtual): up to 37 at once |
| Balls you shoot | They whistle while they fly: Doppler again, going away |

**Impacts.** After each physics step, every contact whose two bodies were coming together at more than 1 m/s before
the step is an impact; the six hardest of a step sound, a body at most once in 80 ms. Boxes sound of wood, spheres
of metal, capsules of stone and the car of a crash, from a pool of 48 sources taken in turn. The pitch comes from
the body's size, the loudness from the speed of the impact and the body's mass.

**On screen.** A glow over each continuous sound and a ring where each impact was, warm while heard, grey while
virtual, bluer the more a wall is in the way. The radar (bottom right) shows every voice that plays round you, the
way you look up the screen; the row of squares at the bottom counts the voices heard and virtual; the bars are the
output level. At the top in the middle, a HUD counts the bodies and the voices, over a bar of the voices heard against
the limit, whose pale trail shows for a moment what the limit has just silenced; under it a notice for each setting a
key or the panels switch. The keys are hinted at the bottom (all of them if the window is wide enough).

**The menu sounds.** The panels are [UI3DSR](https://github.com/Papaiart/ui3dsr)'s, drawn over R3DSR's picture;
the UI reports what happened in each frame: the mouse came onto a widget, a button was pressed, a checkbox or the
slider changed, an action did nothing. Two sources of the
showcase's own, relative to the listener with no distance attenuation and no reverb, play a tick, a click, a
falling note (back) or a dull knock for the weightiest of them, ticks and clicks no closer than 50 ms. The widgets
fade as the mouse goes over them and notices slide in (the UI's animations, which the showcase turns on).

| Key | What |
|---|---|
| right mouse + WASD, Q/E | fly (Shift: faster); you are the listener |
| left mouse | drag a body; on the radio, switch it on or off |
| Space | shoot a whistling ball |
| R | a rain of 40 bodies |
| B | swing the wrecking ball |
| arrows | drive the car (C gives it back to the autopilot); F follows it |
| 1 | head cues (headphones) or equal-power panning (speakers) |
| 2, 3, 4, 5 | Doppler, occlusion, reverb, air absorption |
| 6 | the radio on or off (also its checkbox in the F1 panel, or a click on it): off, it plays on silently, so on again it comes in where the song has got to |
| L | voice limit: 16, 6 or none |
| G | the sound markers |
| M | the menu sounds |
| T, X, P | the tour, reset, pause |
| F1 | the panels, with all of the above and the volume |

**For a video.** `a3dsr_showcase --frames [--fps 30] [--small]` plays the tour without a window and saves it, frame
by frame, as `frames\frame_<n>.bmp` (1280 x 720, or 480 x 270 with `--small`) and its sound as `tour.wav`, next to
the exe: about 2.8 MB a frame at 1280 x 720, so some 7 GB at 30 fps (60 unless `--fps` says 24, 25, 30 or 50). The sound is mixed along with the frames (1600 frames of sound for each frame of picture at 30 fps), so the
two match exactly whatever the computer:

```bash
ffmpeg -framerate 30 -i frames/frame_%05d.bmp -i tour.wav -c:v libx264 -pix_fmt yuv420p -c:a aac a3dsr_tour.mp4
```

`a3dsr_showcase --capture` does the same at 30 fps but saves only ten frames (`capture_<t>.bmp`), `tour.wav`, and a
report (`capture.txt`): the voices heard and virtual, the radio's occlusion beside the hall and at the door, the
reverb inside, the drone's Doppler range, the car's speed and how much of the tour the tyres were heard.

Threads: as above, the window's thread fills the listener and every source into a triple buffer and publishes it
each frame; the audio thread takes the newest each time the device wants more. What the mixer made of each voice
(`a3_voice_state`) and the output's peaks come back to the window through a second triple buffer. The WASAPI buffer
is 30 ms here, so the device never waits for a frame of the window.
