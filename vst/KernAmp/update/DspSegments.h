// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// DspSegments: the DSP program a Profiler MK1/MK2 loads at boot, taken from the user's own ARM image
// (CPUV2/profiler.bin) and written as the segment files the engine boots from
// (seg<NN>_<P|X|Y>_<addr>_<N>w.p24, 3 bytes per word, big-endian). Nothing of the program is stored here:
// it is read from the update file the user imports (owner's decision 2026-12-07, AGENTS.md hard boundary 2).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kernamp {

// Writes the segment files into outDir (must exist). `count` = files written.
bool ExtractDspSegments(const std::vector<uint8_t>& profilerBin, const std::string& outDir, int& count, std::string& err);

}  // namespace kernamp
