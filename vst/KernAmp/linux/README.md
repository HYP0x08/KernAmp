# KernAmp on Linux

The standalone app for Linux, first made for a phone running mainline Linux (Motorola Edge 40 Pro, Snapdragon 8 Gen 2,
Arch Linux ARM, Wayland) with a USB sound card on its USB-C port. The panel, the engine and the plug-in class are the
same sources as on macOS / Windows; this folder replaces the parts iPlug2 has no Linux version of.

| file | content |
|---|---|
| `IPlugAPP.*` | the standalone API class (replaces iPlug2's, which needs SWELL / RtAudio) |
| `IGraphicsLinux.*` | SDL3 window, OpenGL ES 3 / NanoVG, multi-touch, on-screen keyboard; turns the panel in a portrait window |
| `AudioIo.*` | USB sound card through ALSA (full duplex, hot-plug), else PipeWire playback; real-time scheduling, stay-awake |
| `AudioSettingsView.*` | MENU > Audio...: device, block size, buffer, sample rate, guitar input |
| `SpeedTest.*`, `SpeedTestView.*` | MENU > Speed Test: does it run without stuttering here |
| `SystemStatus.*`, `SystemStatusView.h` | battery and CPU use at the right end of the bottom line |
| `MidiIn.*` | every raw MIDI port, hot-plug (no ALSA sequencer needed) |
| `main.cpp` | command line and main loop |
| `kernamp-tmpfiles.conf` | optional system rule: write access to the minimum CPU clock (see Audio) |

This is a Linux program, not an Android app.

## Install

Releases have `KernAmp-<version>-Linux-arm64.tar.gz` (since 0.2.0): unpack it and run `./install.sh`. It is built on
Debian 13 and needs glibc 2.38+, SDL3 3.2+, PipeWire, ALSA, systemd and OpenGL ES 3; the script names what is missing.

## Build

Needs a C++17 compiler, CMake, Ninja, SDL3 (3.2+), PipeWire, ALSA, libsystemd and GLES headers.
`vst/dist/linux/package.sh` builds the release package.

```bash
./vst/bootstrap.sh                     # iPlug2 with vst/patches
cmake -S vst/KernAmp/linux -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux
cmake --install build/linux --component kernamp --prefix ~/.local     # app, launcher entry, icon
~/.local/bin/kernamp --import /path/to/kaos.bin                       # your own Profiler update file
```

## Layout

`panel/TouchPanel` instead of the desktop's rack front: big LCD, finger-sized keys, several fingers at once.

- The four tabs at the LCD's top edge are the soft keys (tap the upper half of the screen); the knobs below belong to
  the labels at its bottom edge. Drag a knob up / down or left / right; two quick taps restore the rig's value.
- A key without a function in the current state is dim, like the backlight on the device.
- `MENU` shows input / output / system pages, section bypass, copy / paste / lock, the modes, Live mode, the kaos.bin
  import and the other setup functions in place of the knobs. `I-IIII ASSIGN` opens the assignment page of effect button
  I (Browser mode only); tap II, III or IIII for theirs, a module key to assign that module, `EXIT` to close.
- Bottom right: CPU use and battery, as the app covers the system's status bar. One bar per core (the share of the last
  second it was busy, at whatever clock it ran); on the phone the one at the far right is the fast core that runs the
  engine. `CPU` is all cores together, other programs included. `DSP` at the left is something else: how much of real time
  the engine takes. Battery: green with a bolt = charging or full, amber up to 30 %, red up to 15 %; no battery, no icon.
- `RIG LIST`: drag to scroll, grab the right edge to go far, tap to load.

## Speed test

`MENU` > `Speed Test` plays a guitar recording through the current rig for 30 s (or 10 minutes, to see what heat does) and
times every block. The recording is yours: copy a direct guitar signal (WAV, 16 / 24 / 32 bit, at most 60 s are used) to
`~/.config/kernamp/guitar.wav`; the repository holds no audio.

- With a sound card plugged in it tests the real path, the card's own dropouts included. Without one it plays through the
  phone and times 64-frame blocks, which is what a card needs.
- Green: ready in time. Amber or red: the block took over 85 % or over 100 % of the time it lasts. One block a little over
  100 % is not heard, the output buffer covers it; "dropouts" are gaps in the sound.
- `kernamp --speed-test [seconds]` does the same without a window and prints the result.
- Grey, the first 3 s, is counted apart: the first sound after the app starts can hiccup while the engine compiles code.

## Audio

Optional, once, as root: `cp vst/KernAmp/linux/kernamp-tmpfiles.conf /etc/tmpfiles.d/kernamp.conf && systemd-tmpfiles
--create kernamp.conf` lets the app keep the audio core from clocking down while it plays (worst block of
64 frames 59 % instead of over 100 % of its time on a Snapdragon 8 Gen 2).

Plug a class-compliant USB sound card in and it is used at once: guitar on input 1, output on 1/2. Without one the
output goes to the phone's speaker and there is **no input** (a high-gain rig on the built-in microphone howls).

Delay from input to output = block size x blocks (64 x 3 = 4.4 ms) + the DSP's own 4.4 ms, 2.9 ms in Live mode
(`MENU` > `LIVE MODE`), + the card's converters. 32 x 4 (2.9 ms) also held in a short test on a virtual card; fewer blocks
did not, there the app added some by itself.
The line at the bottom of the main page shows the current sum (`Delay`, after the OS version), for the phone's own output
too; there the output part is the figure PipeWire reports (15.3 ms at 256 frames).

There is no ASIO on Linux; opening the card directly through ALSA, as this app does by default, is its counterpart: no
mixer in between, the card belongs to the app, blocks of 64 frames.

`MENU` > `Audio...` changes everything below while running and shows the delay that results. It is kept in
`~/.config/kernamp/audio.conf`:

```
device = auto      # auto | hw:<card>[,<dev>] | pipewire
rate = 44100       # preferred rate; 44100 avoids resampling (+2.3 ms)
period = 64        # frames per block
periods = 3        # output buffer in periods; 2 = lowest latency. 4 dropouts within 10 s add one (up to 8)
input = 1          # interface input with the guitar
return = 2         # PROFILER mode: interface input with the Return
speaker = 256      # frames per block through PipeWire (the phone's own output); 128 is marginal, 64 has gaps
```
