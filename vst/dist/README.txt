KernAmp @VERSION@
=================

KernAmp runs a Kemper Profiler's own DSP firmware on your computer, as a VST3 plug-in (and, on macOS, also
as a standalone app). It emulates the Profiler's DSP56720 chip instruction by instruction, so the sound comes
from the firmware's own code, not from a model.

Source code, documentation and issues: https://github.com/HYP0x08/KernAmp
This build: commit @COMMIT@

KernAmp is an independent project. It is not affiliated with or endorsed by Kemper.


You need your own firmware
--------------------------

This package contains no Kemper firmware, DSP program, rigs or audio, and KernAmp downloads none. You need the
update file (kaos.bin) of Profiler OS 14.2.1 or 14.2.2, from an official Profiler OS update package. Other OS
versions are not expected to work.

The first time you open KernAmp, click "Import kaos.bin..." and choose that file. KernAmp unpacks it into its
settings folder, takes the DSP program and the panel resources from it and exports the factory rigs. After a
few seconds the status line reads "ready". You can also load your own .kipr / .krig rigs.

Settings and imported data are kept here, and every instance shares them:
  macOS:   ~/Library/Application Support/KernAmp/
  Windows: %APPDATA%\KernAmp\


Installing on macOS (macOS 10.15 or newer; Apple silicon and Intel)
-------------------------------------------------------------------

1. Copy KernAmp.vst3 to ~/Library/Audio/Plug-Ins/VST3/
   (or to /Library/Audio/Plug-Ins/VST3/ for all users).
2. Copy KernAmp.app to your Applications folder if you want the standalone app.
3. The builds are not signed with an Apple Developer ID and not notarized. macOS blocks files like these when
   they come from a download. To allow them, run this in Terminal (adjust the paths to where you put them):

     xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/KernAmp.vst3
     xattr -dr com.apple.quarantine /Applications/KernAmp.app

4. Restart your DAW, or let it rescan its plug-ins.

The standalone app picks its audio device under Preferences > Audio.


Installing on Windows (64-bit)
------------------------------

1. Copy the KernAmp.vst3 folder to C:\Program Files\Common Files\VST3\
2. Restart your DAW, or let it rescan its plug-ins.

The DLL is not code-signed.


Good to know
------------

- Each instance runs a full emulation of the DSP. One instance uses about 15% of one core of an Apple M4. The
  DSP Info page shows the live load.
- The firmware adds 4.4 ms of latency (2.9 ms with Live mode on). At sample rates other than 44.1 kHz the
  resampler adds about 2.3 ms. This latency is not reported to the host.
- KernAmp is a working prototype. It has not been compared systematically with a real Profiler. Classic
  Profiling and the Rig Manager link are experimental. Creating profiles with Profiling 2.0 is not supported,
  but rigs made with it play.


License
-------

KernAmp is free software under the GNU General Public License, version 3 or later (LICENSE.txt). The source
code of this build is the commit named above. KernAmp is a fork of Zamphenom by Andre Zaiats and uses the
dsp56300 emulator, iPlug2 and the Steinberg VST3 SDK. VST is a trademark of Steinberg Media Technologies GmbH.
