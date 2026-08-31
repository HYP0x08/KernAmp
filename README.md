<p align="center">
  <img src="images/logo.jpg" alt="Zamphenom" width="200">
</p>

# Zamphenom

A real-time DSP emulator that runs **Kemper Profiler** firmware on your computer as a VST plugin.
Zamphenom emulates the Motorola DSP56720 processor at the instruction level, executing the
Profiler's own firmware to reproduce its sound — not a model or approximation, but the actual
algorithms running on an emulated chip.

> **This is a BYOF (Bring Your Own Firmware) project.** Zamphenom does not include, distribute,
> or download any Kemper firmware, rig files, or copyrighted material. You must supply your own
> firmware dump extracted from a Kemper Profiler that you legally own, and your own rig/preset
> files (`.kipr` / `.krig`).

## Demo

[![Zamphenom demo video](https://img.youtube.com/vi/U6ODvI2y8Zg/0.jpg)](https://www.youtube.com/watch?v=U6ODvI2y8Zg)

## Why This Exists

I own a Kemper Profiler MK1 that I've had for a few years. With relatively little use, it
started failing — first the front panel buttons stopped responding, then something in the DAC
stage broke and it stopped sending audio to my monitors entirely. Rather than lose the profiles
and tones I'd built over the years, I thought: *what if I could emulate the DSP and keep using
my rigs on my computer?*

One month of reverse engineering later, this project exists. It started as a way to preserve my
own hardware investment, and grew into what might be the first open-source Kemper Profiler
emulator.

## Current Status

Zamphenom is an early-stage, actively developed project. What works today:

- **Amp / Stack engine** — the core amplifier modeling chain runs and produces real, listenable
  guitar tone in real time. Hardware A/B tested against a real Kemper Profiler via S/PDIF reamp:
  stack-only output matches.
- **Delay stomp** — functional and producing correct delay/echo effect.
- **Real-time VST** — runs as a VST3 plugin inside any compatible DAW. Built and tested on
  Windows so far; Linux/macOS VST builds are untested (the underlying engine itself — see
  `examples/render.cpp` — is built and tested on Linux).
- **JIT compilation** — the DSP interpreter can optionally JIT-compile hot code paths via asmjit
  for significantly faster execution.

### Not yet working

- Most stomp/effect types (Reverb, Modulation, EQ, Compressor, etc.) — the firmware loads and
  runs them, but many produce audible artifacts or have not been validated yet.
- Cabinet simulation — partially functional, under investigation.
- Some audio fidelity differences vs. real hardware remain (subtle, not show-stopping for the
  amp path).
- The VST is an early prototype: only one plugin instance can drive the engine at a time
  (a process-global-state limitation, not per-instance), and non-44.1kHz DAW sessions fall back
  to a simple linear resampler.
- **Known performance issue on Windows:** `examples/render.cpp` (the reference example) meets
  realtime comfortably on Linux, but on at least some Windows machines the identical engine code
  runs several times slower for reasons still under investigation (ruled out so far: build
  configuration, compiler optimization flags, CPU throttling, and several Windows-specific
  security-mitigation hypotheses) — the VST may be effectively unusable for live playing on
  Windows until this is root-caused. Build and run `examples/render.cpp` on your own machine
  first (see "Try It" below) to check your own realtime ratio before relying on the VST for
  real-time use.

This is a solo reverse-engineering project. Contributions, testing, and bug reports are welcome
— see [CONTRIBUTING.md](CONTRIBUTING.md) for how to help and what's still an open gap.

## Requirements

### Bring Your Own Firmware (BYOF)

You need a firmware dump from a Kemper Profiler you own. Zamphenom currently targets **firmware
14.2.1** only — specifically the official "KEMPER PROFILER OS 14.2.1.67566" update package. The
`kaos.bin` inside that package (a MK1 Head/Rack + MK2/Stage combined update image) should match:

```
kaos.bin   size: 27273556 bytes   md5: cf0bb1fb0a0d188e8560ea305b4ebd37
```

If your `kaos.bin` doesn't match, the tools below (which use fixed, version-specific offsets)
will not work correctly against it.

The engine loads the DSP56720 program as a set of P/X/Y memory segment files (`.p24` format).
Getting there from the update file, verified step by step:

```bash
# 1. Decode the LFSR obfuscation and split into named components
python3 tools/kaos_unpack.py kaos.bin ./unpacked
# -> ./unpacked/CPUV2/profiler.bin is the MK1 Head/Rack ARM firmware image (MK2/Stage
#    firmware is CPUV3/profiler.bin — Zamphenom's DSP-segment tooling targets MK1 CPUV2 only)

# 2. Pull the two DSP core boot-stage loaders out of that image (no code execution)
python3 tools/extract_dsp_bootstrap.py ./unpacked/CPUV2/profiler.bin ./bootstrap
# -> ./bootstrap/core0_bootstrap_790w.p24, ./bootstrap/core1_bootstrap_1030w.p24
```

**That is as far as static extraction from an update file goes.** The two bootstrap loaders above
are an early boot stage only — they are not part of, and don't get you closer to, the actual DSP
engine program. The 18 segment files listed in `dsp_segments/1421/MANIFEST.md5` are what the
engine actually loads to run, and they're assembled by the ARM firmware at runtime rather than
stored as a plain block in the update file — Zamphenom does not include a way to generate them.
If you obtain a set of 14.2.1 DSP segments through your own means, verify you have the exact,
complete set with:

```bash
md5sum -c dsp_segments/1421/MANIFEST.md5
```

before pointing the engine at them.

### Bring Your Own Rigs (BYOR)

Rig/preset files (`.kipr` or `.krig`) from your own Kemper Profiler. These are the amp profiles
and effect configurations the emulator loads and runs.

The engine doesn't load a `.kipr` file directly — it consumes the same raw ARM→DSP message
stream a real unit sends its DSP when a rig is loaded at boot. `tools/kipr2stream.py` (included,
along with its `kipr.py`/`kwire.py` helpers — pure standard-library Python, no extra
dependencies) builds that stream from a `.kipr` file, using the `ProfMIDI.xml` you already have
from the extraction step above:

```bash
python3 tools/kipr2stream.py --profmidi ./unpacked/X/ProfMIDI.xml <your_rig.kipr> <output.stream>
```

You don't need an external rig to try this — the factory default rig ("Crunch") ships inside the
same 14.2.1 update file you already unpacked, at `./unpacked/F/init.kipr`:

```
init.kipr   size: 5640 bytes   md5: d4db6ae3362b18ce75a84f8e4f6f6afe
```

```bash
python3 tools/kipr2stream.py --profmidi ./unpacked/X/ProfMIDI.xml ./unpacked/F/init.kipr ./crunch.stream
```

This reproduces, byte-for-byte, the exact 130-message/12326-byte stream a real 14.2.1 unit sends
its DSP when booting with the factory "Crunch" rig loaded — verified against a real captured
boot. (`.kipr`/`.stream` files themselves are gitignored and not part of this repository — you
generate your own from firmware you extracted yourself.)

## Building

Zamphenom depends on:

- **[dsp56300](https://github.com/dsp56300/dsp56300)** — the open-source DSP56300 emulator engine
  (GPLv3), originally created by The Usual Suspects for synth emulation (Access Virus, Waldorf,
  Nord Lead, etc.). Zamphenom uses a fork with DSP56720-specific peripheral fixes.
- **[iPlug2](https://github.com/iPlug2/iPlug2)** — cross-platform audio plugin framework
  (WDL/BSD license) for the VST wrapper.
- **[asmjit](https://github.com/asmjit/asmjit)** — JIT assembler for x86-64 (bundled with
  dsp56300).
- A C++17 compiler (GCC 9+, Clang 10+, or MSVC 2019+).
- CMake 3.16+.

```bash
# Clone with submodules
git clone --recursive https://github.com/andrezaiats/zamphenom.git
cd zamphenom

# Build the DSP engine
cd engine/dsp56300
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON
make -j$(nproc) dsp56kEmu

# Build the core library
cd ../../core
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc)

# Build the VST plugin (Windows only, tested; see the note below)
cd ../../vst
./bootstrap.sh        # clones iPlug2 + the Steinberg VST3 SDK at pinned versions (git, ~1 min)
cd Zamphenom
mkdir -p build && cd build
cmake .. -G "Visual Studio 18 2026" -A x64 -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DCMAKE_SUPPRESS_REGENERATION=ON
cmake --build . --config Release --target Zamphenom-vst3 --parallel 32
```

> **Note:** Do **not** use `-ffast-math` — it breaks the fixed-point bit-exactness the DSP
> firmware depends on.

> **Windows parallel-build note:** `engine/dsp56300/`'s three sub-libraries (`asmjit`, `vtuneSdk`,
> `dsp56kBase`) each carry their own "CMakeLists.txt changed, regenerate" build rule. Under
> `--parallel N>1` (`N` — pick roughly your core count), MSBuild can run two or more of those
> regen rules at once, and they race on the same shared `FetchContent`/external-project state,
> failing intermittently with `MSB4018`/`MSB8066` linker errors that look unrelated to anything
> you changed. `-DCMAKE_SUPPRESS_REGENERATION=ON` (in the configure command above) removes the
> auto-regen rule entirely and fixes this for good — the only cost is that editing a
> `CMakeLists.txt` afterward requires re-running the `cmake ..` configure line by hand instead of
> the build picking it up automatically. If you ever configure without this flag, drop to
> `--parallel 1` for that build only, or you'll likely hit the race.

> **First-build timing:** expect the initial configure + full build to take several minutes
> (cloning-adjacent dependency fetches, then compiling `dsp56kEmu`/`asmjit`/iPlug2/VST3 SDK from
> source). Subsequent incremental builds after touching only `Zamphenom.cpp`/`ZamphenomConfig.cpp`
> are much faster since the engine and SDK objects are already built.

> **Platform note:** the VST has only been built and tested on Windows so far (see "Current
> Status"). `vst/Zamphenom/CMakeLists.txt` builds the DSP engine from source the same way
> `engine/dsp56300`/`core` do above, so a Linux/macOS VST3 build may well work — it just hasn't
> been tried. If you get it building on another platform, a PR updating this section is welcome.

### First run: point it at your own firmware and rig

The VST has no embedded firmware or rig data (same BYOF/BYOR rule as everywhere else in this
project) — on first load it shows "not configured". Click **Load Firmware...** and pick the
directory containing your `.p24` DSP segments (see "Bring Your Own Firmware" above), then
**Load Rig...** and pick a `.stream` file (see "Bring Your Own Rigs" above — the "Crunch"
factory rig works here too). Both choices are saved to a small config file
(`%APPDATA%\Zamphenom\config.json` on Windows) so you only do this once; changing either
re-loads the engine.

`vst/Zamphenom/tests/smoke.cpp` (built as `zamphenom_smoke`) is a headless equivalent for
sanity-checking the same engine linkage without opening a DAW:
`zamphenom_smoke <segDir> <rig.stream> <input.wav> <output.wav>`.

## Try It — A Minimal Example

`examples/render.cpp` is a small, self-contained reference tool: it boots the emulator, loads a
rig, renders a mono guitar WAV through it, and writes one WAV file per ESAI output slot. It is
NOT the internal development harness this engine was built and validated with (that tool has an
extensive diagnostic surface with no place in a public example) — it exists to show the
`KemperCore` API used the way a real frontend (e.g. the VST) would use it, and to give you
something that runs and produces audible output before you write your own integration.

```bash
cd examples
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j$(nproc) zamphenom_render

# Needs: your own DSP segments (see "Bring Your Own Firmware" above), a rig stream (see
# "Bring Your Own Rigs" above — the "Crunch" factory rig example works here), and a mono or
# stereo 16-bit WAV.
mkdir -p /tmp/out
./zamphenom_render -jit <segDir> <rig.stream> <input.wav> /tmp/out
# -> /tmp/out/slot00.wav .. slot07.wav (-int runs the plain interpreter instead — slower, but
#    this project's own correctness reference)
```

On the streams this project has characterized so far, slots 2/3/6/7 tend to carry the processed
(amp + effects) signal and slot 0 the dry input — listen to all of them rather than assuming.

Before playing your input, the tool renders a fixed silent warm-up period internally so the
engine has genuinely settled (not just finished receiving the rig's SysEx bytes) before the real
signal starts — this matters for correctness, but that lead-in is trimmed from the WAV files
themselves, so playback starts right at your input, not several seconds of dead air in. Each
slot WAV is independently peak-normalized (slot levels vary enormously — e.g. a dry passthrough
next to a quiet processed one — a flat truncation would leave most of them silent), computed
only over the region actually written, not the trimmed warm-up.

### Reading the timing output

`-jit` mode prints three lines to stderr summarizing how the render went, e.g.:

```
BOOT_PHASE  frames=10942 wall=0.806s audio=0.248s ratio=0.3080x (JIT-eligible from frame 2)
AMP_PHASE   frames=401675 wall=5.871s audio=9.108s ratio=1.55x
TOTAL       frames=412617 wall=6.676s audio=9.356s ratio=1.4014x
```

`BOOT_PHASE` covers everything up to the moment the rig finishes loading; `AMP_PHASE` covers
everything after. Each `ratio` is audio-seconds-produced divided by wall-clock-seconds-taken — a
ratio above 1.0× means that phase runs faster than realtime on your machine, i.e. it wouldn't
cause a real-time audio callback to underrun. `TOTAL` is the whole render, boot included. The
numbers above were measured on an **Intel Xeon E5-2690 v4 (2.6 GHz base clock)**, `-jit` mode,
rendering the factory "Crunch" rig (the `crunch.stream` from "Bring Your Own Rigs" above) through
the included guitar WAV. Actual numbers vary by CPU, by rig (heavier stomp chains take longer to
load and process), and by input length — run it on your own machine and rig to see your own ratios
before judging real-time viability.

`-int` (plain interpreter, no JIT at all) is dramatically slower — well below real-time for the
whole render — and exists purely as this project's own correctness reference, not something to
use for actual playback or performance judgment.

## How It Works

The Kemper Profiler's audio engine runs on a Motorola/Freescale DSP56720, a member of the
DSP56300 family — a 24-bit fixed-point digital signal processor. Zamphenom:

1. Loads the Profiler's actual DSP firmware segments (P/X/Y memory images) into an emulated
   DSP56720.
2. Boots the DSP using the same initialization sequence the real hardware performs.
3. Injects your rig/preset data through the emulated Serial Host Interface (SHI), exactly as the
   ARM host processor would on real hardware.
4. Feeds guitar audio into the emulated ESAI (Enhanced Serial Audio Interface) input.
5. Captures the processed output from the ESAI output — the same signal path that drives the
   real Profiler's audio output.

All signal processing is performed by the original firmware code running on the emulated CPU.
The emulator provides the hardware environment; the firmware provides the sound.

## Legal

### Disclaimer

Zamphenom is **not affiliated with, endorsed by, or sponsored by Kemper Amps GmbH**.
"Kemper" and "Profiler" are registered trademarks of Kemper Amps GmbH, used here solely for
descriptive purposes to indicate compatibility — in the same way that a printer driver may
reference the printer manufacturer's name.

### License

Zamphenom is licensed under the **GNU General Public License v3.0** (GPLv3), consistent with its
dependency on the [dsp56300](https://github.com/dsp56300/dsp56300) emulator engine. See
[LICENSE](LICENSE) for the full text.

### Intellectual Property

- **No Kemper firmware, rigs, presets, or proprietary code are included in this repository.**
  The user is solely responsible for obtaining and using firmware from hardware they legally own.
  This applies to the VST too: it has no embedded/default firmware or rig baked into the binary —
  see "First run" below for how it gets yours instead.
- The DSP56720 instruction set architecture is documented in publicly available Freescale/NXP
  technical manuals (not redistributed here — search these document numbers on nxp.com):
  `DSP56300FM` (DSP56300 Family Manual, Rev. 5), `DSP56720RM` (Symphony DSP56720/DSP56721
  Reference Manual, Rev. 1.1), `DSP56720EC` (Symphony DSP56720/DSP56721 data sheet / electrical
  characteristics, Rev. 5), `DSP56720FS` (Symphony DSP56720/DSP56721 product overview).
- The reverse engineering that produced this emulator was performed through functional
  observation of input/output behavior (MIDI parameter mapping, audio signal analysis, SHI
  protocol tracing) — not by copying or decompiling Kemper's source code.
- `tools/kaos_decode.py` and `tools/kaos_unpack.py` reverse a stream-cipher obfuscation layer
  Kemper applies to its own firmware update files, for interoperability purposes (the same class
  of format reverse engineering long-established container/save-file/ROM tools rely on).
  `tools/extract_dsp_bootstrap.py` reads two small, fixed boot-stage loader blocks directly out
  of your own firmware image. `tools/kipr2stream.py` (with `kipr.py`/`kwire.py`) reimplements the
  firmware's own rig-loading message protocol, reverse engineered by observing ARM→DSP traffic —
  not by copying Kemper's code. None of these tools embed any Kemper firmware, code, rig data, or
  proprietary constants — they operate on a copy you supply and provide.

### Is this piracy?

Kemper still actively sells the Profiler, which makes this a fair question. Zamphenom needs your
own DSP firmware segments and your own rig files to do anything at all — without them it's just
code that boots into an unconfigured state. The repo does not include, and deliberately does not
document how to derive, the actual 18 DSP program segments a real Profiler runs at boot; that gap
is open and unsolved by design, not by accident (see [CONTRIBUTING.md](CONTRIBUTING.md)'s "Known
gap" and "On piracy concerns" sections for the full reasoning, including a dedicated legal-risk
review of that specific question).

This project exists because my own Profiler's hardware is failing and I wanted to keep using the
rigs and tones I've built over years — see "Why This Exists" above — not to give anyone a free
substitute for buying one. If you think a change ever crosses that line, open an issue rather than
assume the maintainer hasn't thought about it.

## Credits & Acknowledgments

- **Andre Zaiats** — reverse engineering, Kemper-specific DSP integration, VST development.
- **[dsp56300 / The Usual Suspects](https://github.com/dsp56300/dsp56300)** — the DSP56300
  emulator engine that makes this project possible. Years of work on accurate DSP56300 emulation
  for vintage synth recreation (Access Virus, Nord Lead, Waldorf, and others).
- **[Motorola / Freescale / NXP](https://www.nxp.com/)** — for publicly documenting the
  DSP56300 family architecture.

## Community

- [Discord](https://discord.gg/T4gN9Yrxw) — chat, ask questions, share builds and test results.

## Support This Project

If you find Zamphenom useful or want to support its development:

- [Buy Me a Coffee](https://buymeacoffee.com/andrezaiats)
- [Patreon](https://patreon.com/AndreZaiats)

Star the repo, share it with fellow Kemper owners, and report bugs — every bit helps.
