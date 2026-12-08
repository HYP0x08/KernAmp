// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "DspSegments.h"

#include <cstdio>
#include <fstream>

namespace kernamp {

// The ARM image stores the DSP load as u32 words with 24-bit payloads: a boot-ROM style stage-2 loader
// <count><load address 0x100><count words>, then records <space><address><count><words> until a
// space-4 record (jump to the engine entry). Space 0/1/2 = P/X/Y, 3 = packed Y (one word -> two Y words).
bool ExtractDspSegments(const std::vector<uint8_t>& fw, const std::string& outDir, int& count, std::string& err) {
  const size_t nw = fw.size() / 4;
  auto w = [&](size_t i) -> uint32_t {
    return (uint32_t)fw[4 * i] | (uint32_t)fw[4 * i + 1] << 8 | (uint32_t)fw[4 * i + 2] << 16 | (uint32_t)fw[4 * i + 3] << 24;
  };
  struct Seg { char space; uint32_t addr; std::vector<uint32_t> data; };
  static const char kSpace[4] = {'P', 'X', 'Y', 'Y'};
  for (size_t i = 0; i + 2 < nw; ++i) {
    const uint32_t n = w(i), addr = w(i + 1);
    if (addr != 0x100 || n < 16 || n > 4096 || i + 2 + n > nw) continue;
    bool ok = true;
    for (size_t k = 0; k < n && ok; ++k) ok = !(w(i + 2 + k) >> 24);
    if (!ok) continue;
    std::vector<Seg> segs{{'P', 0x100, {}}};
    for (size_t k = 0; k < n; ++k) segs[0].data.push_back(w(i + 2 + k));
    size_t j = i + 2 + n;
    bool ended = false;
    uint32_t entry = 0;
    while (j + 3 <= nw) {
      const uint32_t space = w(j), a = w(j + 1), c = w(j + 2);
      if (space == 4) { ended = true; entry = a; break; }
      if (space > 3 || a > 0xFFFFFF || j + 3 + c > nw) break;
      Seg s{kSpace[space], a, {}};
      bool bad = false;
      for (size_t k = 0; k < c && !bad; ++k) {
        const uint32_t x = w(j + 3 + k);
        if (x >> 24) bad = true;
        else if (space == 3) { s.data.push_back(x & 0xFFF000); s.data.push_back((x << 12) & 0xFFF000); }
        else s.data.push_back(x);
      }
      if (bad) break;
      segs.push_back(std::move(s));
      j += 3 + c;
    }
    if (!ended || entry != 0x802 || segs.size() < 5) continue;
    for (size_t k = 0; k < segs.size(); ++k) {
      char name[64];
      snprintf(name, sizeof name, "seg%02zu_%c_%06x_%zuw.p24", k, segs[k].space, segs[k].addr, segs[k].data.size());
      std::ofstream f(outDir + "/" + name, std::ios::binary | std::ios::trunc);
      for (uint32_t v : segs[k].data) {
        const char b[3] = {(char)(v >> 16), (char)(v >> 8), (char)v};
        f.write(b, 3);
      }
      if (!f) { err = std::string("cannot write ") + name; return false; }
    }
    count = (int)segs.size();
    return true;
  }
  err = "no DSP program found in this profiler.bin";
  return false;
}

}  // namespace kernamp
