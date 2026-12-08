// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "Performances.h"

#include "PerfBank.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX   // windows.h's min / max macros break std::min
#endif
#include <windows.h>
#else
#include <dirent.h>
#endif

namespace kernamp {

namespace {

size_t varlen(const uint8_t* b, size_t n, size_t i, uint32_t& v) {
  v = 0;
  while (i < n) {
    v = (v << 7) | (b[i] & 0x7F);
    if (!(b[i++] & 0x80)) break;
  }
  return i;
}

// The performance's string events (func 7, "<00 00 00 01> <id hi> <id lo> text"): 0 = name, 1..5 = slot
// names, 0x18 = author
void perfStrings(const uint8_t* b, size_t n, Performance& p) {
  size_t i = 0;
  while (i < n) {
    uint32_t delta, len;
    i = varlen(b, n, i, delta);
    if (i >= n || b[i] != 0xF0) { ++i; continue; }
    i = varlen(b, n, i + 1, len);
    if (len > n - i) break;
    const uint8_t* q = b + i;
    i += len;
    if (len < 13 || q[0] != 0x00 || q[1] != 0x20 || q[2] != 0x33 || q[5] != 7) continue;
    const int id = q[10] * 128 + q[11];
    std::string s;
    for (size_t k = 12; k < len && q[k] && q[k] != 0xF7; ++k) s += (char)q[k];
    if (id == 0) p.name = s;
    else if (id >= 1 && id <= 5) p.slots[(size_t)id - 1].name = s;
    else if (id == 0x18) p.author = s;
  }
}

std::vector<std::string> listKipf(const std::string& dir) {
  std::vector<std::string> out;
  auto isKipf = [](const std::string& n) {
    if (n.size() < 5) return false;
    std::string e = n.substr(n.size() - 5);
    for (auto& c : e) c = (char)tolower((unsigned char)c);
    return e == ".kipf";
  };
#ifdef _WIN32
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do if (isKipf(fd.cFileName)) out.push_back(dir + "\\" + fd.cFileName); while (FindNextFileA(h, &fd));
    FindClose(h);
  }
#else
  if (DIR* d = opendir(dir.c_str())) {
    while (dirent* e = readdir(d)) if (isKipf(e->d_name)) out.push_back(dir + "/" + e->d_name);
    closedir(d);
  }
#endif
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

std::vector<uint8_t> PerformanceLibrary::WrapRigTrack(const uint8_t* ev, size_t n) {
  std::vector<uint8_t> b = {'K', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xE0, 'K', 'T', 'r', 'k'};
  for (int s = 24; s >= 0; s -= 8) b.push_back((uint8_t)(n >> s));
  b.insert(b.end(), ev, ev + n);
  return b;
}

void PerformanceLibrary::load(const std::string& fwDir, const std::string& rigFolder) {
  // Rig Manager may have written into the overlay since the last load (2026-11-19): its stamp is part of
  // the key, so the panel sees a stored performance or a new order on its next call.
  const std::string stamp = PerfBank::OverlayStamp(rigFolder);
  if (fwDir == m_loadedFw && rigFolder == m_loadedFolder && stamp == m_loadedStamp) return;
  m_loadedFw = fwDir;
  m_loadedFolder = rigFolder;
  m_loadedStamp = stamp;
  m_perfs.clear();
  m_error.clear();

  // ---- the device's 125 performance positions (PerfBank: the update's F/factory.db plus what Rig Manager
  // stored into <rigFolder>/Performances), in the bank's order -- the numbering Rig Manager shows. Until
  // 2026-11-19 this read factory.db directly; with no overlay the result is the same list in the same order.
  PerfBank bank;
  if (bank.Load(fwDir, rigFolder)) {
    for (int id : bank.Order()) {
      const PerfBank::Perf& bp = bank.Get(id);
      Performance p;
      p.bankId = id;
      p.source = bp.overlay ? rigFolder + "/Performances" : "factory";
      perfStrings(bp.meta.data(), bp.meta.size(), p);
      for (size_t k = 0; k < 5; ++k)
        if (!bp.slots[k].empty()) p.slots[k].rig = WrapRigTrack(bp.slots[k].data(), bp.slots[k].size());
      m_perfs.push_back(std::move(p));
    }
  } else if (!fwDir.empty()) {
    m_error = "factory.db: performance tables not readable";
  }

  // ---- performance files (.kipf) in the rig folder ----
  if (!rigFolder.empty())
    for (const auto& path : listKipf(rigFolder)) {
      std::ifstream f(path, std::ios::binary);
      const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      if (b.size() < 14 || b[0] != 'K' || b[1] != 'T' || b[2] != 'h' || b[3] != 'd') continue;
      Performance p;
      p.source = path;
      size_t i = 8 + ((size_t)b[4] << 24 | (size_t)b[5] << 16 | (size_t)b[6] << 8 | b[7]);
      int track = 0;
      while (i + 8 <= b.size() && track < 6) {
        if (b[i] != 'K' || b[i + 1] != 'T' || b[i + 2] != 'r' || b[i + 3] != 'k') break;
        const size_t len = (size_t)b[i + 4] << 24 | (size_t)b[i + 5] << 16 | (size_t)b[i + 6] << 8 | b[i + 7];
        const size_t start = i + 8, n = std::min(len, b.size() - start);
        if (track == 0) perfStrings(b.data() + start, n, p);
        else if (n) p.slots[(size_t)track - 1].rig = WrapRigTrack(b.data() + start, n);
        i = start + len;
        ++track;
      }
      if (p.name.empty()) {
        const size_t sep = path.find_last_of("\\/");
        p.name = path.substr(sep + 1, path.size() - sep - 6);
      }
      m_perfs.push_back(std::move(p));
    }
}

}  // namespace kernamp
