// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "FirmwareImport.h"

#include "DspSegments.h"
#include "KaosPackage.h"
#include "panel/Kipr.h"
#include "panel/MiniSqlite.h"
#include "panel/Performances.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

namespace kernamp {

namespace {

std::string safeFileName(std::string s) {
  for (auto& c : s)
    if (strchr("/\\:*?\"<>|", c) || (unsigned char)c < 0x20) c = '_';
  while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
  return s.empty() ? std::string("Rig") : s;
}

}  // namespace

bool ImportUpdate(const std::string& kaosPath, const std::string& baseDir, ImportResult& r, std::string& err) {
  std::ifstream f(kaosPath, std::ios::binary);
  if (!f) { err = "cannot read " + kaosPath; return false; }
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::vector<KaosComponent> comps;
  if (!UnpackKaos(bytes, comps, err)) return false;

  // version: the ARM image header line "Release: <major.minor.patch>.<build>"
  for (const auto& c : comps)
    if (c.name == "CPUV2/profiler.bin" && c.data.size() > 0x240) {
      const char* h = (const char*)c.data.data() + 0x214;
      std::string line(h, strnlen(h, 0x40));
      const size_t p = line.find_first_of("0123456789");
      if (p != std::string::npos) {
        line = line.substr(p);
        const size_t d3 = line.find('.', line.find('.', line.find('.') + 1) + 1);   // keep major.minor.patch
        r.version = line.substr(0, d3);
      }
    }
  if (r.version.empty()) { err = "this update has no Profiler MK1/MK2 (CPUV2) program"; return false; }
  r.engineVersion = r.version == "14.2.1" || r.version == "14.2.2";
  r.fwDir = baseDir + "/Firmware/" + r.version;
  if (!WriteComponents(comps, r.fwDir, err)) return false;

  // DSP program: CPUV2/profiler.bin -> <fwDir>/Segments. If that fails, a Segments folder the user filled is used.
  {
    const std::string dir = r.fwDir + "/Segments";
    MakeDirs(dir);
    r.segError = "this update has no Profiler MK1/MK2 (CPUV2) program";
    for (const auto& c : comps)
      if (c.name == "CPUV2/profiler.bin") {
        int n = 0;
        r.segError.clear();
        if (!ExtractDspSegments(c.data, dir, n, r.segError) && r.segError.empty())
          r.segError = "no DSP program found in CPUV2/profiler.bin";
      }
    r.segments = CountSegmentFiles(dir);
    if (r.segments > 0) r.segDir = dir;
  }

  // factory rigs: F/factory.db, table rigs (id, fdate, sdate, data = the rig's event stream)
  MiniSqlite db;
  std::string e2;
  r.rigDir = r.fwDir + "/Rigs";
  if (db.open(r.fwDir + "/F/factory.db", e2)) {
    std::vector<KaosComponent> rigs;
    std::set<std::string> names;
    db.scan("rigs", [&](int64_t, const std::vector<SqlValue>& c) {
      if (c.size() < 4 || c[3].type != SqlValue::Blob || c[3].b.empty()) return;
      KaosComponent k;
      k.data = PerformanceLibrary::WrapRigTrack(c[3].b.data(), c[3].b.size());
      KiprRig rig;
      std::string pe;
      if (!ParseKipr(k.data, rig, pe)) return;
      const auto it = rig.strings.find(1);   // string id 1: the rig name (ProfMIDI <string id="1" param="Name">)
      std::string name = safeFileName(it != rig.strings.end() ? it->second : "Rig");
      std::string unique = name;
      for (int n = 2; names.count(unique); ++n) unique = name + " " + std::to_string(n);
      names.insert(unique);
      k.name = unique + ".kipr";
      rigs.push_back(std::move(k));
    });
    if (!rigs.empty()) {
      if (!WriteComponents(rigs, r.rigDir, err)) return false;
      r.rigs = (int)rigs.size();
      std::vector<std::string> sorted;
      for (const auto& k : rigs) sorted.push_back(k.name);
      std::sort(sorted.begin(), sorted.end());
      r.firstRig = r.rigDir + "/" + sorted.front();
    }
  }
  return true;
}

int CountSegmentFiles(const std::string& dir) {
  namespace fs = std::filesystem;
  if (dir.empty()) return 0;
  std::error_code ec;
  int n = 0;
  for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    if (name.size() > 7 && name.compare(0, 3, "seg") == 0 && name.compare(name.size() - 4, 4, ".p24") == 0 &&
        it->is_regular_file(ec))
      ++n;
  }
  return n;
}

}  // namespace kernamp
