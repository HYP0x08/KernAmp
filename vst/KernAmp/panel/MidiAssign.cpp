// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "MidiAssign.h"

#include <filesystem>
#include <fstream>
#include <system_error>

namespace fs = std::filesystem;

namespace kernamp {

const char* const kMidiAssignmentsFile = "MIDI Assignments.txt";

bool LoadMidiAssignments(const std::string& folder, MidiAssignments& out) {
  out = MidiAssignments();
  if (folder.empty()) return false;
  std::ifstream f(fs::u8path(folder) / kMidiAssignmentsFile);
  if (!f) return false;
  out.present = true;
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    size_t i = 0;
    int prog = 0;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') prog = prog * 10 + (line[i++] - '0');
    if (i == 0 || prog < 1 || prog > 128 || i >= line.size() || (line[i] != '\t' && line[i] != ' ')) continue;
    while (i < line.size() && (line[i] == '\t' || line[i] == ' ')) ++i;
    std::string name = line.substr(i);
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
    // a file name in this folder only -- no paths (the file is user-editable)
    if (name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos) continue;
    out.rig[(size_t)prog - 1] = name;
  }
  return true;
}

bool SaveMidiAssignments(const std::string& folder, const MidiAssignments& a, std::string& err) {
  const fs::path p = fs::u8path(folder) / kMidiAssignmentsFile;
  std::ofstream f(p, std::ios::trunc);
  if (!f) { err = "cannot write " + p.u8string(); return false; }
  f << "# KernAmp MIDI program assignments: <program 1..128> <TAB> <rig file name in this folder>\n"
       "# (Program Change data byte 0 = program 1). Programs not listed do nothing.\n";
  for (size_t k = 0; k < a.rig.size(); ++k)
    if (!a.rig[k].empty()) f << (k + 1) << '\t' << a.rig[k] << '\n';
  if (!f) { err = "cannot write " + p.u8string(); return false; }
  return true;
}

std::string RigForProgram(const std::string& folder, const std::vector<std::string>& browse, int program) {
  if (program < 0 || program > 127) return std::string();
  MidiAssignments a;
  if (LoadMidiAssignments(folder, a)) {
    const std::string& n = a.rig[(size_t)program];
    if (n.empty()) return std::string();
    std::error_code ec;
    const fs::path p = fs::u8path(folder) / fs::u8path(n);
    return fs::is_regular_file(p, ec) ? p.u8string() : std::string();
  }
  return (size_t)program < browse.size() ? browse[(size_t)program] : std::string();
}

}  // namespace kernamp
