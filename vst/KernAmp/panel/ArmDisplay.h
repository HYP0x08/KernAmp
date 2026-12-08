// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// ArmDisplay: the panel's value formatters, re-implemented from the ARM main program's display
// classes (Access::LogicEngine::Display::*: Ten, Percent, Degree, Decibel, FxMix, TimeMs, Tempo, Scale,
// Distance, Valuetable). The formulas, branches and format strings follow the 14.2.1 ARM code; the
// lookup tables they interpolate in (dB curves, cut-off frequencies, reverb times ...) are NOT shipped:
// they are read at runtime from the user's own CPUV2/profiler.bin (BYOF), at the 14.2.1 locations (14.2.2: +0x2A8)
// below, after a few marker strings at fixed offsets confirm it is that build. Any other build ->
// tablesLoaded() is false and table-based formats fall back to an approximation.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kernamp {

struct ParamFormat;

class ArmDisplay {
 public:
  // `profilerBin`: the unpacked CPUV2/profiler.bin. Returns false (and keeps no tables) on any mismatch.
  bool loadTables(const std::string& profilerBin, std::string& err);
  bool tablesLoaded() const { return m_loaded; }
  const std::string& build() const { return m_build; }   // "14.2.1" / "14.2.2" once loaded

  // Formats `v` like the device does for display rule `f.display` (e.g. "Valuetable:1,29,Hz").
  // Returns false if the rule is unknown or needs tables that are not loaded (out is then untouched).
  bool format(const ParamFormat& f, int v, std::string& out) const;

  // Labels the ARM program shows for panel functions (soft-button tabs, dialogs). "" if not loaded.
  enum UiText { Delete, StoreSnapshot, StoreAs, StoreNewRig, Rename, Snapshots, SnapshotTaken, DeleteItemQ,
                Deleted, CopyRig, PasteRig, Cancel, Yes, No, Replace, Trash,
                Copy, Paste, CopyEffect, CopyAmp, CopyEq, CopyCabinet, PasteStompEffect, PasteInput, PasteAmp,
                PasteCabinet, Locking, kUiTextCount };
  std::string text(UiText t) const;

 private:
  struct VTable { int divisor = 1; int shift = 0; bool centreZero = false, plusSign = false; std::vector<int32_t> points; };
  bool m_loaded = false;
  std::string m_build;
  std::vector<VTable> m_vt;                       // Valuetable 1..43 -> m_vt[0..42]
  std::vector<int32_t> m_dbBipolar, m_dbUnipolar; // Decibel: 33(+1) points each, 1/100 dB
  std::vector<int32_t> m_fxDry[2], m_fxWet[2];    // FxMix: [set 0 / set 1], 5(+1) points, 1/10 %
  std::vector<int32_t> m_distance;                // Distance: 9(+1) points, 1/100 cm
};

}  // namespace kernamp
