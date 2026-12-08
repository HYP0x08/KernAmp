// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// FirmwareImport: one step from the user's own update file (kaos.bin) to a ready firmware folder --
// unpack it to <baseDir>/Firmware/<version>/ (what tools/kaos_unpack.py writes), write the DSP segment
// files the engine boots from to <that folder>/Segments/ (DspSegments.h) and export the factory rigs from
// its F/factory.db as .kipr files to <that folder>/Rigs/, so the plug-in has its DSP program, panel data,
// value tables, performances and a rig library without further steps. If the segments cannot be taken from
// the update, a Segments folder the user filled is used; otherwise the plug-in asks for one
// (KernAmp::OnLoadUiDataClicked / "Segments..." button).
#pragma once

#include <string>

namespace kernamp {

struct ImportResult {
  std::string version;     // e.g. "14.2.2" (from the ARM image's header)
  std::string fwDir;       // the unpacked firmware folder
  std::string rigDir;      // exported factory rigs
  std::string segDir;      // <fwDir>/Segments with the DSP segment files, "" if there are none
  int segments = 0;        // segment files there
  std::string segError;    // why the segments could not be taken from the update ("" if they were)
  std::string firstRig;    // a rig to start with ("" if none exported)
  int rigs = 0;
  bool engineVersion = false;   // a version the engine's constants are known for (14.2.1 / 14.2.2)
};

bool ImportUpdate(const std::string& kaosPath, const std::string& baseDir, ImportResult& r, std::string& err);

// Number of DSP segment files (seg*.p24, the names the engine loads) directly in dir; 0 if none or dir is missing.
int CountSegmentFiles(const std::string& dir);

}  // namespace kernamp
