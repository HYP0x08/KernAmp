// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// multi_e2e: several engines in one process (one per plugin instance, 2026-11-19). Each engine must
// render exactly what it renders alone, while the others warm up, load their rigs and render on their own
// threads at the same time. Engine state that is still process-global (dsp56kEmu used to keep the "rig
// loaded, JIT may skip frame-sync spins" flag in one) shows up here as a difference.
// Needs your own data (BYOF/BYOR), like rack_e2e:
//
//   multi_e2e <segDir> <unpack-dir> <rigA.kipr> <rigB.kipr> <input.wav> [seconds] [B start delay ms]
//
// Run 1: A alone. Run 2: A and B on two threads, B starting a little later (default 300 ms) so its warm-up
// and rig load overlap A's. A's output must be bit-identical in both runs; B must be ready and not silent.
#include "KemperCore.h"
#include "panel/RackEngine.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

using namespace kernamp;

static std::vector<int32_t> loadWav24(const char* path) {   // mono 16/24-bit PCM (first channel)
  std::vector<int32_t> out;
  std::ifstream f(path, std::ios::binary);
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < 44) return out;
  size_t i = 12;
  int ch = 1, bits = 16;
  while (i + 8 <= b.size()) {
    const uint32_t n = b[i + 4] | (b[i + 5] << 8) | (b[i + 6] << 16) | ((uint32_t)b[i + 7] << 24);
    if (!memcmp(&b[i], "fmt ", 4)) { ch = b[i + 10]; bits = b[i + 22]; }
    if (!memcmp(&b[i], "data", 4)) {
      const size_t step = (size_t)ch * (bits / 8), end = std::min(b.size(), i + 8 + (size_t)n);
      for (size_t k = i + 8; k + step <= end; k += step) {
        int32_t v = bits == 24 ? (b[k] | (b[k + 1] << 8) | (b[k + 2] << 16)) : (int16_t)(b[k] | (b[k + 1] << 8)) * 256;
        if (bits == 24 && (v & 0x800000)) v -= 0x1000000;
        out.push_back(v);
      }
      break;
    }
    i += 8 + n + (n & 1);
  }
  return out;
}

struct Result {
  bool ready = false;
  std::vector<int32_t> l, r;
};

// One "plugin instance": configure, then render `frames` frames in plugin-sized blocks with the
// real-time path (BeginBlock(false): background warm-up thread, silence until ready). The frames
// rendered while warming are not engine output and are not kept, so the kept output starts at the same
// engine frame in every run.
static Result run(const RackSettings& s, const std::vector<int32_t>& input, size_t frames, int startDelayMs) {
  if (startDelayMs) std::this_thread::sleep_for(std::chrono::milliseconds(startDelayMs));
  Result res;
  RackEngine e;
  e.Configure(s);
  const size_t B = 256;
  std::vector<int32_t> in(B), l(B), r(B);
  size_t pos = 0;
  for (int guard = 0; res.l.size() < frames && guard < 2000000; ++guard) {
    KemperCore* core = e.BeginBlock(false);
    if (!core) {   // warming: like a host, keep calling at about the block rate
      e.EndBlock();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    for (size_t k = 0; k < B; ++k) { in[k] = input[pos]; if (++pos >= input.size()) pos = 0; }
    e.DrainWrites(*core);
    core->renderBlock(in.data(), l.data(), r.data(), B);
    e.EndBlock();
    res.l.insert(res.l.end(), l.begin(), l.end());
    res.r.insert(res.r.end(), r.begin(), r.end());
  }
  res.ready = e.GetStatus() == RackEngine::kReady;
  res.l.resize(std::min(res.l.size(), frames));
  res.r.resize(std::min(res.r.size(), frames));
  return res;
}

static double rmsDb(const std::vector<int32_t>& v) {
  double s = 0;
  for (int32_t x : v) s += (double)x * x;
  return 10.0 * std::log10(s / std::max<size_t>(1, v.size()) / (8388608.0 * 8388608.0) + 1e-30);
}

static size_t firstDiff(const Result& a, const Result& b) {
  const size_t n = std::min(a.l.size(), b.l.size());
  for (size_t k = 0; k < n; ++k) if (a.l[k] != b.l[k] || a.r[k] != b.r[k]) return k;
  return a.l.size() == b.l.size() ? (size_t)-1 : n;
}

int main(int argc, char** argv) {
  if (argc < 6) {
    fprintf(stderr, "usage: multi_e2e <segDir> <unpack-dir> <rigA.kipr> <rigB.kipr> <input.wav> [seconds] [B delay ms]\n");
    return 2;
  }
  const std::vector<int32_t> input = loadWav24(argv[5]);
  if (input.size() < 44100) { fprintf(stderr, "input must be at least 1 s\n"); return 2; }
  const size_t frames = 44100 * (size_t)(argc > 6 ? atoi(argv[6]) : 8);
  const int delayB = argc > 7 ? atoi(argv[7]) : 300;
  const RackSettings sA{argv[1], argv[2], argv[3]}, sB{argv[1], argv[2], argv[4]};

  int fails = 0;
  auto check = [&](bool ok, const char* what, const std::string& detail) {
    printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what, detail.empty() ? "" : ": ", detail.c_str());
    fails += !ok;
  };

  printf("== run 1: A alone\n");
  const Result alone = run(sA, input, frames, 0);
  check(alone.ready && alone.l.size() == frames, "A ready and rendered", std::to_string(alone.l.size()) + " frames, " +
        std::to_string(rmsDb(alone.l)) + " dBFS");

  printf("== run 2: A and B at the same time (B starts %d ms later)\n", delayB);
  Result a2, b2;
  std::thread tb([&] { b2 = run(sB, input, frames, delayB); });
  a2 = run(sA, input, frames, 0);
  tb.join();
  check(a2.ready && b2.ready, "both engines ready", "");
  check(b2.l.size() == frames && rmsDb(b2.l) > -60, "B renders sound", std::to_string(rmsDb(b2.l)) + " dBFS");
  const size_t d = firstDiff(alone, a2);
  check(d == (size_t)-1, "A bit-identical alone and next to B",
        d == (size_t)-1 ? std::to_string(frames) + " frames" : "first difference at frame " + std::to_string(d));

  printf("== run 3: B alone (B's output next to A must match it too)\n");
  const Result bAlone = run(sB, input, frames, 0);
  const size_t db = firstDiff(bAlone, b2);
  check(db == (size_t)-1, "B bit-identical alone and next to A",
        db == (size_t)-1 ? std::to_string(frames) + " frames" : "first difference at frame " + std::to_string(db));

  printf("%s (%d failed)\n", fails ? "FAILED" : "ALL PASSED", fails);
  return fails ? 1 : 0;
}
