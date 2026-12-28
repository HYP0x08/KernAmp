# KernAmp

**Run a Kemper Profiler's own DSP firmware on your computer or Linux phone, as a VST3 plug-in or a standalone app.**

KernAmp emulates the Motorola DSP56720 that does the audio processing inside a Kemper Profiler. It is a 24-bit
fixed-point chip from the DSP56300 family, and KernAmp emulates it instruction by instruction. On that chip it
runs the Profiler's original DSP program. Nothing is modelled: the amp, cabinet and effects you hear are computed
by the firmware's own code. Around the emulated DSP, KernAmp takes over the jobs of the Profiler's ARM processor:
loading rigs, the front panel and MIDI. That makes your rigs playable in a DAW.

> **Bring your own firmware.** This repository contains no Kemper firmware, DSP program, rigs or audio, and the
> plug-in downloads none. To run it you need the update file of a Profiler OS (see [What you need](#what-you-need)).
> KernAmp is not affiliated with or endorsed by Kemper.

KernAmp is a fork of [Zamphenom](https://github.com/andrezaiats/zamphenom) by Andre Zaiats. Zamphenom first
connected the Profiler's DSP program to the [dsp56300](https://github.com/dsp56300/dsp56300) emulator. KernAmp
adds the following on top:
- An engine resync with upstream dsp56300, which fixed the very low and harsh output of earlier builds.
- An arm64 / macOS port.
- A full Rack-style front panel built from your own firmware's resources.
- A standalone app for Linux phones, with a touch layout.
- Most of the Profiler's MIDI implementation, seamless rig changes, Classic Profiling, multi-instance support
  and resampling.

## Features

- **The original DSP program on an emulated DSP56720.** The interpreter is the correctness reference. A JIT
  (x86-64 and arm64, built on asmjit) makes it fast enough for real-time use. The DSP's
  fixed-point arithmetic is emulated with integer code, so its results are exact.
- **Front panel.** A vector redraw of the Profiler Rack. The LCD pages, parameter names, value formats, effect
  types and LED colours come from your own update file, so the screens read like the device. It covers rig
  browsing (with the device's filter and sort lists), the module and soft knobs, TYPE, COPY / PASTE, LOCK,
  UNDO / REDO, STORE (writes `.kipr`), STOMPS / STACK / EFFECTS bypass, the tuner, a Rig Manager-style rig list
  and SYSTEM / QUICK pages.
- **Rigs and performances.**
  - Loads `.kipr` / `.krig` files directly.
  - Importing an update file exports its factory rigs.
  - PERFORM mode plays performances from the update's factory bank and from your `.kipf` files.
  - Rig changes go into the running engine without a restart, and the firmware crossfades by itself. Delay and
    reverb spillover has not been checked separately.
- **MIDI.**
  - Program Change, with an optional `MIDI Assignments.txt`.
  - The Profiler's documented control changes and NRPNs:
    - module on / off, delay / reverb with or without tails, rotary speed, delay infinity and freeze
    - tuner, tap tempo, and the DSP's beat scanner when TAP is held
    - performance and slot navigation
  - Pedals: wah, pitch and volume, with the SYSTEM pedal links; morph with rise / fall times.
  - The looper and the effect buttons I–IIII.
- **In a DAW.**
  - Host tempo sync.
  - Per-instance project state.
  - Several instances, each with its own emulated DSP.
  - Any host sample rate. The DSP runs at 44.1 kHz like the hardware; other rates go through a polyphase
    resampler.
  - Live mode, which cuts the DSP's own latency from 4.4 ms to 2.9 ms.
  - A scalable window.
- **On a Linux phone (new in 0.2.0, experimental).** A full-screen standalone app for phones that run a regular
  64-bit ARM Linux. It is not an Android app. See [Linux phones](#linux-phones).
- **Classic Profiling (experimental).** The firmware's own profiling runs through Send (right output) and Return
  (right input) in PROFILER mode. It has only been tested with simulated amps in a loop, never a real one.
- **Also experimental:**
  - A Rig Manager network-device link, off by default. Rig Manager on a tablet connects to it over Wi-Fi: rig list,
    rig changes and the editor work. The stock desktop app ignores network devices, so it does not work with that.
  - The rig library in the **Rig Manager** view: folders, favourites, renaming and moving rig files, using only the
    amp or the cabinet of another rig, and a cabinet from an impulse response (WAV; it can be much louder than the rig's own cabinet, so turn the volume
    down first).
  - `kernamp_usbip`, a software Profiler USB device over USB/IP. Only enumeration works so far.

## Status

KernAmp is a working prototype. It is played on macOS, and the Windows build has been run in FL Studio.

- **Firmware:** tested with Profiler OS **14.2.1** and **14.2.2** (MK1 and MK2 rig streams). Some engine
  constants are specific to these versions, so other versions are not expected to work.
- **Sound:** the output levels, input stage and cabinet path were fixed after detailed engine work. A user's A/B
  against a Profiler Player found the input about 12 dB too low; that is corrected (see *Input level*), but the
  corrected version has not been compared with a real Profiler yet. Comparisons with the same rig, the same DI
  track and the same output on both sides are the most useful contribution right now.
- **Input level:** a DI recorded over the Profiler's USB or S/PDIF, with Clean Sens at 0 dB, drives the amp in KernAmp
  as it does on the device. If the rig had another Clean Sens value while you recorded, change the DI by the
  opposite amount. Projects saved with 0.2.0 or older keep the old, lower and duller input; *DSP Info > Guitar input*
  switches it.
- **Tested without a host or pedals:** several features have only been checked by the headless end-to-end
  tests: saving and reopening projects, real expression pedals and MIDI controllers, and the effect-button modes.
- **Not supported: making a profile with Profiling 2.0** (the MK2 "native" profiling process). Rigs that were
  made with Profiling 2.0 load and play normally, and Classic Profiling works. Profiling 2.0 is not computed in
  the Profiler. Rig Manager does it on the computer: it plays the test signals through the Profiler's USB audio,
  records the return, calculates the profile and sends the result to the device. In this mode the Profiler's DSP
  only passes the audio through, so without Rig Manager on the other end it stays silent. KernAmp cannot stand in
  for Rig Manager's part.
- **CPU:** each instance is a full DSP emulation. On an Apple M4, one instance uses about 11% of a core, which is
  about 9× real time. The DSP Info page shows the live load.
- **Latency:** the firmware adds 193 samples (4.4 ms) between input and main output, or 2.9 ms in Live mode.
  At 48 kHz the resampler adds about 2.35 ms more. None of this is reported to the host yet.
- **Platforms:**
  - macOS (universal: arm64 + x86-64): VST3 and standalone app.
  - Windows x64: VST3.
  - Linux arm64, made for phones: standalone app. There is no Linux VST3.
  - Prebuilt packages for all three are on the [Releases](https://github.com/HYP0x08/KernAmp/releases)
    page. You can also build it yourself (see [Building](#building)).

## What you need

1. **A Profiler update file.** This is the `kaos.bin` from an official Profiler OS update package. KernAmp's
   import decodes and unpacks it. From it the plug-in takes the DSP program (written as 18 segment files), the
   panel pages, the parameter tables, the factory rigs and the performances.

   | OS | size (bytes) | md5 |
   |---|---|---|
   | 14.2.1.67566 | 27273556 | `cf0bb1fb0a0d188e8560ea305b4ebd37` |
   | 14.2.2.68644 | 27275516 | `337305b3e696b0ec5736510006c63f8d` |

2. **Rigs.** The factory rigs come out of the update file when you import it. Your own `.kipr` / `.krig` files
   load as well.

The DSP segment files (`segNN_<P|X|Y>_<address>_<N>w.p24`, 3 bytes per word, big-endian) hold the program and
data a Profiler loads into its DSP at boot. The import writes them to `Firmware/<version>/Segments/`. For 14.2.1,
[`dsp_segments/1421/MANIFEST.md5`](dsp_segments/1421/MANIFEST.md5) lists the exact set, and you can check them
with `md5sum -c` (on macOS, compare against `md5 -r`).

## Getting started

1. Install the plug-in or app. Either download the package for your platform from
   [Releases](https://github.com/HYP0x08/KernAmp/releases) and follow the `README.txt` inside, or build it (see
   [Building](#building)). On macOS the build installs `KernAmp.vst3` into `~/Library/Audio/Plug-Ins/VST3/` and
   `KernAmp.app` into `~/Applications/`.
2. Open KernAmp in your DAW, or start the standalone app. The status line reads *not configured*. (On a phone, the
   functions named below are under **MENU**.)
3. Click **Import kaos.bin...** and choose your update file. KernAmp unpacks it next to its configuration file,
   writes the DSP segment files and exports the factory rigs:
   - macOS: `~/Library/Application Support/KernAmp/`
   - Windows: `%APPDATA%\KernAmp\`
   - Linux: `~/.config/kernamp/`

   If the segment files cannot be taken from the update (an OS version KernAmp does not know), the import asks
   for a folder that holds them. **Segments...** changes the segment folder at any time.
4. The engine boots, which takes a few seconds, and the status line reads *ready*. Plug the guitar into input 1
   and play. Choose rigs with the panel's rig browser, **Rig...** or **Rig Manager**.

Your settings and imported data are kept in that configuration folder and shared by all instances. A
`Zamphenom` configuration from an older build is read when KernAmp has none of its own.

## Linux phones

Since 0.2.0 KernAmp runs on phones with a regular 64-bit ARM Linux, such as Arch Linux ARM. It is a Linux program, not
an Android app: it does not install on Android.

- **Touch layout.** A large LCD, keys the size of a finger, several fingers at once, a rig list that scrolls by
  dragging. The rig library's file management and impulse responses are on the desktop only.
- **Sound.** A class-compliant USB sound card is opened directly through ALSA (64-frame blocks, 8.8 ms from input to
  output by calculation, 7.3 ms in Live mode, plus the card's converters). Without a card it plays through the phone's
  own output, without an input.
- **Audio settings, a speed test and the current delay** are in the app. The speed test plays your own guitar
  recording through the current rig and tells whether the phone keeps up.
- **Rig Manager on a tablet** can connect to it over Wi-Fi.

What it needs: Wayland or X11 with OpenGL ES 3, SDL3 (3.2 or newer), PipeWire, ALSA, systemd, glibc 2.38 or newer, and a
fast core. A Snapdragon 8 Gen 2 has room to spare on its big cores; its small cores are too slow.

**How far it is tested:** on one phone, a Motorola Edge 40 Pro with Arch Linux ARM, playing through its speaker, with
Rig Manager on a tablet. The sound card path has only run on a virtual card. A real USB sound card with a guitar, MIDI
pedals and other phones have not been tried. Reports are welcome.

Installing: unpack `KernAmp-<version>-Linux-arm64.tar.gz` and run `./install.sh` (no root needed).
[`vst/KernAmp/linux/README.md`](vst/KernAmp/linux/README.md) has the details: audio settings, speed test, building.

## Building

You need CMake 3.15 or newer, a C++17 compiler (Apple clang, GCC 9+, Clang 10+ or MSVC 2019+), git and
Python 3.
Never build with `-ffast-math` or similar flags, because the emulation depends on bit-exact fixed-point
arithmetic.

### Engine, examples and unit tests

```bash
# core library + C ABI (libkempercore_c, for Python ctypes and other FFI)
cmake -S core -B build/core -DCMAKE_BUILD_TYPE=Release
cmake --build build/core -j

# engine unit tests: no firmware needed, exit code 0 = all passed
cmake --build build/core --target dsp56kTestRunner -j
./build/core/dsp56300/source/dsp56kTestRunner/dsp56kTestRunner

# minimal end-to-end example
cmake -S examples -B build/examples -DCMAKE_BUILD_TYPE=Release
cmake --build build/examples --target kernamp_render -j
```

### The plug-in

`vst/bootstrap.sh` fetches iPlug2 and the Steinberg VST3 SDK at pinned versions into `vst/iPlug2/`, which is
not part of this repository. It also applies the two small iPlug2 patches in `vst/patches/`.

```bash
./vst/bootstrap.sh
```

**macOS:**

```bash
# single architecture, quick
cmake -S vst/KernAmp -B build/vst -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/vst --target KernAmp-vst3 KernAmp-app

# universal binary (arm64 + x86-64) for macOS 10.15 and newer, as in the releases
cmake -S vst/KernAmp -B build/vst-universal -G Xcode -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=10.15
cmake --build build/vst-universal --config Release --target KernAmp-vst3 KernAmp-app
```

Without `CMAKE_OSX_DEPLOYMENT_TARGET`, CMake builds for the macOS version you build on, and the result does not
load on older systems.

The builds are unsigned. If macOS quarantines a copy you moved from another machine, run
`xattr -dr com.apple.quarantine KernAmp.vst3`.

**Windows (Visual Studio):**

```bash
cmake -S vst/KernAmp -B vst/KernAmp/build -G "Visual Studio 18 2026" -A x64 \
  -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DCMAKE_SUPPRESS_REGENERATION=ON
cmake --build vst/KernAmp/build --config Release --target KernAmp-vst3
```

`-DCMAKE_SUPPRESS_REGENERATION=ON` matters for parallel builds. Without it, MSBuild's regeneration rules can
race and fail with `MSB4018` / `MSB8066`. The native Visual Studio build has not been re-checked since the front
panel was added. The Windows builds in use so far are cross-compiled (below).

**Windows, cross-compiled from macOS or Linux:** use clang-cl, lld-link and a Microsoft CRT / SDK laid out by
[`xwin`](https://github.com/Jake-Shadle/xwin). The toolchain file has the instructions:
[`vst/cmake/WindowsCrossClangCl.cmake`](vst/cmake/WindowsCrossClangCl.cmake).

**Linux (arm64 app):**

```bash
cmake -S vst/KernAmp/linux -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux
cmake --install build/linux --component kernamp --prefix ~/.local
```

It needs the development files of SDL3, PipeWire, ALSA, libsystemd and OpenGL ES. `vst/dist/linux/package.sh` makes the
release package.

### Tests

| test | needs firmware data | what it checks |
|---|---|---|
| `dsp56kTestRunner` | no | assembler, interpreter, JIT and JIT optimizer against each other |
| `resampler_test` | no | host sample-rate conversion: pass band, aliasing, block-size independence, latency |
| `rm_net_test` | no | Rig Manager network protocol, against recorded traffic |
| `rig_files_test`, `rig_library_test`, `kipr_compose_test` | no | rig files: rename, move, favourites, folders, amp / cabinet from another rig |
| `ir_convolver_test` | no | the impulse-response cabinet against direct convolution |
| `rack_e2e` | yes | panel, rig loading, MIDI, STORE / UNDO and rig changes through the real engine |
| `multi_e2e` | yes | two engines in one process give the same output as each one alone |
| `profile_e2e` | yes | Classic Profiling through a simulated amp loop |
| `dsp_bench` | yes | real-time performance of one engine |

The plug-in's own tests are built with it. Tests marked "yes" take the `Segments` and firmware folders an import
writes, plus a rig, as arguments, and each one prints its usage. Any change to the signal path needs more than a passing
build: compare the output against the interpreter (`-int`), and against a real Profiler where possible.

### Continuous integration and releases

[`.github/workflows/build.yml`](.github/workflows/build.yml) runs on every push to `master` and on pull
requests. It builds the macOS universal and Windows x64 plug-ins and the Linux arm64 app, and runs tests that need no
firmware: `dsp56kTestRunner` on both JIT backends, `resampler_test`, `rm_net_test`, and on Linux also the rig-file and
impulse-response tests. It then makes one package per platform. Before building, it fails if the generated project files contain any fast-math flag
([`.github/scripts/check-no-fast-math.sh`](.github/scripts/check-no-fast-math.sh)). When you push a tag `vX.Y.Z`, it also publishes the packages as a GitHub release:

```bash
python3 tools/set_version.py 0.2.0   # writes the version into config.h, both CMakeLists.txt, the Info.plists and main.rc
# commit those files, then:
git tag v0.2.0
git push origin master v0.2.0
```

A tag with a suffix, such as `v0.2.0-beta.1`, is published as a pre-release. If the tag does not match the
version in the files, the build stops.

## Command-line tools

**`kaos_probe --import <kaos.bin> <dir>`** (built with the plug-in) does what the plug-in's import does, without
the plug-in. It writes `<dir>/Firmware/<version>/` with the unpacked firmware, `Segments/` and `Rigs/`.

**`kernamp_render`** boots the engine, loads a rig stream, renders a WAV and writes one WAV per TDM output
slot. Slots 2 and 3 are the main stereo output; slot 0 is the dry DirectOutput.

```bash
kernamp_render [-jit|-int] <segDir> <rig.stream> <input.wav> <outDir>
```

It prints the boot and amp phase speed as a real-time ratio. `-int` runs the plain interpreter, which is slow
and serves as the correctness reference.

**Python tools** in `tools/` use the standard library only:

| tool | does |
|---|---|
| `kaos_unpack.py <kaos.bin> <outDir>` | decodes an update file and splits it into its components (`CPUV2/profiler.bin`, `X/*.xml`, `F/factory.db`, ...) |
| `kipr2stream.py --profmidi <X/ProfMIDI.xml> <rig.kipr> <out.stream>` | turns a rig file into the ARM-to-DSP message stream a Profiler sends when it loads that rig |
| `extract_dsp_bootstrap.py <profiler.bin> <outDir>` | extracts the two small boot-stage loaders (not the DSP program) |

`panel/Kipr.cpp` is the plug-in's C++ version of `kipr2stream.py`. The two must produce byte-identical output.

## How it works

1. The 18 segment files are written into the emulated DSP's P, X and Y memory. The DSP is reset, clocked as on
   the board, and started at the program's entry point.
2. The rig is turned into the message stream the ARM processor would send. KernAmp feeds that stream into the
   DSP's serial host interface (SHI) at the hardware's pace; sending it faster than the real device knocks the
   firmware out of step.
3. Guitar audio goes into the ESAI receive slots the way the Profiler's two input ADCs deliver it: slot 1
   carries the same signal 24 dB lower. The firmware crossfades between the two by input level. In front of them,
   KernAmp adds the treble boost of the device's analog input, which the firmware takes away again.
4. The firmware's output comes out of the ESAI transmit slots. The main stereo output is slots 2 and 3.
5. Knob and MIDI changes become the parameter messages (NRPN in SysEx) that the ARM side would send. Values the
   DSP reports back (tempo, looper state, profiling results) come out of the SHI transmit ring.

The [dsp56300](https://github.com/dsp56300/dsp56300) emulator (vendored and modified in `engine/dsp56300/`)
provides the CPU, the DSP56720 peripherals and the JIT. `core/KemperCore` wraps it as an engine with
`boot`, `loadRig` and `renderBlock` calls. The plug-in in `vst/KernAmp/` adds the panel, the rig and
performance handling and the host integration.

## Repository layout

| path | contents |
|---|---|
| `core/` | `KemperCore`, the engine wrapper (boot, rig injection, block rendering, JIT scheduling), and a C ABI (`KemperCoreC`) |
| `engine/dsp56300/` | the modified dsp56300 emulator: `dsp56kEmu`, asmjit, the test runner |
| `vst/KernAmp/` | the iPlug2 plug-in: `panel/` (front panel, firmware UI data, rig files, performances), `update/` (update-file import), `net/` (Rig Manager link), `linux/` (Linux app), `usb/` (USB/IP device), `tests/` |
| `vst/bootstrap.sh`, `vst/patches/`, `vst/cmake/` | dependency fetch, iPlug2 patches, Windows cross toolchain |
| `examples/render.cpp` | `kernamp_render` |
| `tools/` | Python tools for update files and rigs |
| `dsp_segments/1421/MANIFEST.md5` | checksums of the 14.2.1 segment files (no files) |
| `AGENTS.md` | detailed engineering notes: conventions, pitfalls, how each feature was verified |

## Contributing

Bug reports, test results and pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md). Never attach
firmware, segment files, rigs or audio from the device to issues or pull requests.

## License and legal

KernAmp is licensed under the [GNU General Public License v3.0](LICENSE), like the dsp56300 engine it is built
on. It is a modified version of Zamphenom. Files carry their original copyright lines plus KernAmp's. The
history starts from Zamphenom commit `e942abb`, and the KernAmp changes are the difference from it.

KernAmp is not affiliated with, endorsed by or sponsored by Kemper. "Kemper", "Profiler" and related names are
trademarks of their owner and are used here only to describe compatibility. This repository contains no Kemper
firmware, DSP program, rigs or other Kemper data, and the software works only with data you supply. You are
responsible for using only firmware and rigs you are entitled to use.

## Credits

- **Andre Zaiats**: [Zamphenom](https://github.com/andrezaiats/zamphenom), the original Profiler integration
  on the dsp56300 engine, and the update-file and rig tools.
- **[dsp56300](https://github.com/dsp56300/dsp56300)** (The Usual Suspects): the DSP56300 emulator and JIT.
- **[asmjit](https://github.com/asmjit/asmjit)**: the JIT assembler.
- **[iPlug2](https://github.com/iPlug2/iPlug2)** and the **Steinberg VST3 SDK**: the plug-in framework.
- Fonts: Roboto (Apache 2.0), Pixel Operator and m5x7 (CC0).
- Motorola / Freescale / NXP, for the public DSP56300 family and DSP56720 documentation.
