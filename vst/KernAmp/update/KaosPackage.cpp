// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "KaosPackage.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <set>
#include <utility>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

namespace kernamp {

namespace {

const uint8_t kFrameMark[5] = {0xBA, 0xDA, 0x55, 0x02, 0x00};
constexpr size_t kHeaderLen = 15;

// longest run in a[lo, hi) where a[i+1] >> 1 == a[i] & 0x7F (erased padding seen through the keystream)
std::pair<long, long> longestShiftRun(const std::vector<uint8_t>& a, size_t lo, size_t hi) {
  long best = 0, bstart = -1, cur = 0, st = 0;
  for (size_t i = lo; i + 1 < hi; ++i) {
    if ((a[i + 1] >> 1) == (a[i] & 0x7F)) {
      if (cur == 0) st = (long)i;
      ++cur;
      if (cur > best) { best = cur; bstart = st; }
    } else {
      cur = 0;
    }
  }
  return {bstart, best};
}

std::vector<uint8_t> seedBits(const std::vector<uint8_t>& d, size_t r) {
  std::vector<uint8_t> s(17);
  for (int k = 0; k < 8; ++k) s[(size_t)k] = (d[r] >> (7 - k)) & 1;
  for (int k = 0; k < 9; ++k) s[(size_t)(8 + k)] = d[r + 1 + (size_t)k] & 1;
  return s;
}

// the 17-bit LFSR state at the start of frame 0's body
bool recoverInit(const std::vector<uint8_t>& d, size_t body0, size_t frame0End, std::vector<uint8_t>& init) {
  const auto [r, rl] = longestShiftRun(d, body0, frame0End);
  if (r < 0 || rl < 34) return false;
  const size_t span = frame0End - body0;
  std::vector<uint8_t> B(span + 8);
  const size_t rj = (size_t)r - body0;
  const auto seed = seedBits(d, (size_t)r);
  for (size_t k = 0; k < 17; ++k) B[rj + k] = seed[k];
  for (long j = (long)rj - 1; j >= 0; --j) {
    const size_t u = (size_t)j;
    B[u] = B[u + 17] ^ B[u + 16] ^ B[u + 13] ^ B[u + 12] ^ B[u + 4] ^ B[u + 3] ^ B[u + 2];
  }
  init.assign(B.begin(), B.begin() + 17);
  return true;
}

std::vector<uint8_t> keystreamBits(const std::vector<uint8_t>& init, size_t length) {
  std::vector<uint8_t> C(std::max<size_t>(length, 17));
  for (size_t k = 0; k < 17; ++k) C[k] = init[k];
  for (size_t i = 17; i < C.size(); ++i) C[i] = C[i - 1] ^ C[i - 4] ^ C[i - 5] ^ C[i - 13] ^ C[i - 14] ^ C[i - 15] ^ C[i - 17];
  return C;
}

bool decodeUberkaos(const std::vector<uint8_t>& d, std::vector<uint8_t>& out, std::vector<std::pair<size_t, size_t>>& bounds) {
  std::vector<size_t> frames;
  for (size_t i = 0; i + 5 <= d.size();) {   // non-overlapping occurrences, like re.finditer
    if (memcmp(&d[i], kFrameMark, 5) == 0) { frames.push_back(i); i += 5; }
    else ++i;
  }
  if (frames.empty()) return false;
  for (size_t k = 0; k < frames.size(); ++k) bounds.emplace_back(frames[k], k + 1 < frames.size() ? frames[k + 1] : d.size());
  std::vector<uint8_t> init;
  if (!recoverInit(d, frames[0] + 5, bounds[0].second, init)) return false;
  size_t maxLen = 0;
  for (const auto& b : bounds) maxLen = std::max(maxLen, b.second - b.first);
  const auto C = keystreamBits(init, maxLen + 16);
  out = d;
  for (const auto& [F, G] : bounds) {
    const size_t body = F + 5;
    unsigned k = 0;
    for (int j = 0; j < 8; ++j) k = (k << 1) | C[(size_t)j];
    for (size_t x = body; x < G; ++x) {
      out[x] = (uint8_t)(d[x] ^ k ^ 0xFF);
      k = ((k << 1) & 0xFF) | C[x - body + 8];
    }
  }
  return true;
}

bool decodeAc1335(const std::vector<uint8_t>& d, std::vector<uint8_t>& out, std::vector<std::pair<size_t, size_t>>& bounds) {
  const size_t n = d.size();
  const auto [r, rl] = longestShiftRun(d, 0, n);
  if (r < 0 || rl < 34) return false;
  std::vector<uint8_t> B(n + 8);
  const auto seed = seedBits(d, (size_t)r);
  for (size_t k = 0; k < 17; ++k) B[(size_t)r + k] = seed[k];
  for (long j = r - 1; j >= 0; --j) {
    const size_t u = (size_t)j;
    B[u] = B[u + 17] ^ B[u + 16] ^ B[u + 13] ^ B[u + 12] ^ B[u + 4] ^ B[u + 3] ^ B[u + 2];
  }
  for (size_t i = (size_t)r + 17; i < n + 8; ++i) B[i] = B[i - 1] ^ B[i - 4] ^ B[i - 5] ^ B[i - 13] ^ B[i - 14] ^ B[i - 15] ^ B[i - 17];
  out.resize(n);
  unsigned k = 0;
  for (int j = 0; j < 8; ++j) k = (k << 1) | B[(size_t)j];
  for (size_t x = 0; x < n; ++x) {
    out[x] = (uint8_t)(d[x] ^ k ^ 0xFF);
    k = ((k << 1) & 0xFF) | B[x + 8];
  }
  bounds.emplace_back(0, n);
  return true;
}

bool nameChar(uint8_t c) { return c >= 0x20 && c <= 0x7E; }

// [15-byte header][tag bytes ... 0x00][name\0]; else a printable run in the first 64 bytes (prefer
// path-like ones, else the longest). Returns "" when there is none.
std::string pickName(const uint8_t* body, size_t n) {
  const size_t m = std::min<size_t>(64, n);
  {
    size_t tagsEnd = kHeaderLen;
    while (tagsEnd < m && body[tagsEnd] != 0) ++tagsEnd;
    if (tagsEnd < m) {
      size_t nameEnd = tagsEnd + 1;
      while (nameEnd < m && body[nameEnd] != 0) ++nameEnd;
      if (nameEnd < m) {
        const std::string raw((const char*)body + tagsEnd + 1, nameEnd - tagsEnd - 1);
        bool ok = raw.size() >= 4;
        for (char c : raw) ok = ok && nameChar((uint8_t)c);
        if (ok) return raw;
      }
    }
  }
  std::vector<std::string> runs;
  for (size_t i = 0; i < m;) {
    size_t j = i;
    while (j < m && nameChar(body[j])) ++j;
    if (j - i >= 4) runs.emplace_back((const char*)body + i, j - i);
    i = j > i ? j : i + 1;
  }
  if (runs.empty()) return {};
  for (const auto& s : runs)
    if (s.find('/') != std::string::npos || s.find('.') != std::string::npos) return s;
  return *std::max_element(runs.begin(), runs.end(), [](const std::string& a, const std::string& b) { return a.size() < b.size(); });
}

std::string hex8(size_t v) {
  char b[16];
  snprintf(b, sizeof b, "%08zx", v);
  return b;
}

}  // namespace

void MakeDirs(const std::string& path) {
  for (size_t i = 1; i <= path.size(); ++i) {
    if (i != path.size() && path[i] != '/') continue;
    const std::string p = path.substr(0, i);
#ifdef _WIN32
    _mkdir(p.c_str());
#else
    mkdir(p.c_str(), 0755);
#endif
  }
}

namespace {
}  // namespace

bool UnpackKaos(const std::vector<uint8_t>& d, std::vector<KaosComponent>& comps, std::string& err) {
  comps.clear();
  std::vector<uint8_t> out;
  std::vector<std::pair<size_t, size_t>> bounds;
  bool ok = false;
  if (d.size() >= 8 && memcmp(d.data(), "UBERKAOS", 8) == 0) ok = decodeUberkaos(d, out, bounds);
  else if (d.size() >= 4 && d[0] == 0xAC && d[1] == 0x13 && d[2] == 0x35 && d[3] == 0x0E) ok = decodeAc1335(d, out, bounds);
  else ok = decodeUberkaos(d, out, bounds);
  if (!ok) { err = "not a Profiler update file (kaos.bin), or its format is not recognised"; return false; }

  std::set<std::string> written, dirs;
  for (const auto& [F, G] : bounds) {
    if (G < F + 5) continue;
    const uint8_t* body = out.data() + F + 5;
    const size_t n = G - F - 5;
    std::string name = pickName(body, n);
    if (name.empty()) name = "unnamed_" + hex8(F) + ".bin";
    if (n < 11) continue;
    const size_t size = (size_t)body[8] << 16 | (size_t)body[9] << 8 | body[10];
    if (size == 0 || size > n) continue;
    // name.strip(), '\\' -> '/', no leading '/'
    while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
    while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.erase(name.begin());
    std::replace(name.begin(), name.end(), '\\', '/');
    while (!name.empty() && name.front() == '/') name.erase(name.begin());
    if (name.empty() || name.back() == '/' || dirs.count(name)) name = "unnamed_" + hex8(F) + ".bin";
    if (written.count(name)) {
      int k = 2;
      while (written.count(name + "." + std::to_string(k))) ++k;
      name += "." + std::to_string(k);
    }
    written.insert(name);
    for (size_t p = name.find('/'); p != std::string::npos; p = name.find('/', p + 1)) dirs.insert(name.substr(0, p));
    comps.push_back({name, std::vector<uint8_t>(body + n - size, body + n)});
  }
  if (comps.empty()) { err = "no components found in the update file"; return false; }
  return true;
}

bool WriteComponents(const std::vector<KaosComponent>& comps, const std::string& dir, std::string& err) {
  for (const auto& c : comps) {
    const std::string path = dir + "/" + c.name;
    const size_t sep = path.find_last_of('/');
    MakeDirs(path.substr(0, sep));
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) { err = "cannot write " + path; return false; }
    f.write((const char*)c.data.data(), (std::streamsize)c.data.size());
    if (!f) { err = "cannot write " + path; return false; }
  }
  return true;
}

}  // namespace kernamp
