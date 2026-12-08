// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// MidiAssign: MIDI program change -> rig, per rig folder (2026-11-19).
//
// The Profiler keeps 128 "MIDI assignments" (program 1..128 -> a rig of its pool). Rig Manager 4.3.13
// only READS them over the network ([2] -> [0x42, 128 rig ids]); it has no command to change them, and
// keeps them for its backups only (the backup's `midi(id, rig_id)` table; research/rm_net/PROTOCOL.md 4.3).
// So the plugin keeps them in a small text file in the rig folder, editable by hand and written when a
// backup is restored:
//
//   <rig folder>/MIDI Assignments.txt
//     # comment lines start with '#'
//     <program 1..128> <TAB> <rig file name in this folder>
//     1	14 GB - MeBo Sing Rect 2.kipr
//
// A rig is named by its file name (the device's rig id is derived from it, RmFolderBackend), so a renamed
// file loses its assignment. Program numbers are 1-based as Kemper counts them: MIDI data byte 0 = 1.
//
// Default (no file in the folder): program change n (data byte 0..127) selects the (n+1)-th rig in the
// rig browser's current order -- a plugin without set-up assignments should still switch rigs from a
// host. Once the file exists, only the programs it lists do something (like the device).
//
// Plain std::filesystem / iostreams: used by the plugin on every platform, also with RM Link off.
#pragma once

#include <array>
#include <string>
#include <vector>

namespace kernamp {

struct MidiAssignments {
  std::array<std::string, 128> rig;   // rig file name for program 1..128 (index 0 = program 1); "" = none
  bool present = false;               // the file exists in the folder
};

extern const char* const kMidiAssignmentsFile;   // "MIDI Assignments.txt"

bool LoadMidiAssignments(const std::string& rigFolder, MidiAssignments& out);
bool SaveMidiAssignments(const std::string& rigFolder, const MidiAssignments& a, std::string& err);

// The rig file (full path) a Program Change with data byte `program` (0..127) selects, "" for none.
// `browse`: the rig browser's list (full paths, in its order), used when the folder has no file.
std::string RigForProgram(const std::string& rigFolder, const std::vector<std::string>& browse, int program);

}  // namespace kernamp
