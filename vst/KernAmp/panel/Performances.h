// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Performances: the device's Performance mode library -- performances of five rig slots each.
// Sources (BYOF, read at run time):
//   - the device's 125 performance positions (PerfBank.h): the factory performances in the user's unpacked
//     update, <fwDir>/F/factory.db (tables perflist, perfs, perfslots, perftracks; a performance's name and
//     slot names are string events in perfs.perfdata, each slot's rig is a perftracks.track event stream),
//     overlaid by what Rig Manager stored into <rigFolder>/Performances (2026-11-19), in the bank's order,
//   - performance files (.kipf) in the rig folder: a KThd header and six KTrk tracks -- the
//     performance's own events, then the five slot rigs.
// Each slot rig is handed out as .kipr bytes (KThd + one KTrk), ready for ParseKipr.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace kernamp {

struct PerfSlot {
  std::string name;              // slot name as stored in the performance
  std::vector<uint8_t> rig;      // .kipr bytes; empty = empty slot
};

struct Performance {
  std::string name, author, source;   // source: "factory", the overlay folder, or the .kipf file path
  int bankId = 0;                     // PerfBank id 1..125 (Rig Manager's performance id); 0 = a .kipf file
  std::array<PerfSlot, 5> slots;
};

class PerformanceLibrary {
 public:
  // (Re)loads when the sources changed; cheap otherwise.
  void load(const std::string& fwDir, const std::string& rigFolder);
  size_t size() const { return m_perfs.size(); }
  const Performance& at(size_t i) const { return m_perfs[i]; }
  const std::string& error() const { return m_error; }

  // wraps a rig event stream (no file header) as a .kipr file
  static std::vector<uint8_t> WrapRigTrack(const uint8_t* events, size_t n);

 private:
  std::vector<Performance> m_perfs;
  std::string m_loadedFw, m_loadedFolder, m_loadedStamp, m_error;
};

}  // namespace kernamp
