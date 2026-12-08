// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// KaosPackage: decode and split a Profiler update file (kaos.bin) into its components -- the C++ port
// of tools/kaos_decode.py + tools/kaos_unpack.py (keep them in step: same names, same bytes).
//
// The payload is an additive stream cipher (17-bit LFSR keystream, XOR 0xFF), not compression. UBERKAOS
// files (OS >= 8) are frames starting with BA DA 55 02 00, each re-seeding the LFSR; AC1335 files (older)
// are one stream. The seed is recovered from a long padding run. Components: CPUVx/profiler.bin,
// X/*.xml, F/factory.db, ... Components with the same name are kept as <name>.2, <name>.3 ...
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kernamp {

struct KaosComponent {
  std::string name;              // relative path, '/' separated
  std::vector<uint8_t> data;
};

// Decodes `file` (the bytes of a kaos.bin) and returns its components; false + err on failure.
bool UnpackKaos(const std::vector<uint8_t>& file, std::vector<KaosComponent>& out, std::string& err);

// Creates `path` and its parents ('/' separated).
void MakeDirs(const std::string& path);

// Writes the components below `dir` (creating folders). false + err on failure.
bool WriteComponents(const std::vector<KaosComponent>& comps, const std::string& dir, std::string& err);

}  // namespace kernamp
