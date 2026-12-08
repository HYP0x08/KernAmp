// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// profile_e2e: PROFILER mode (Classic Profiling) end to end through RackEngine, the way the plugin runs it:
// the Send (TX slot 0) goes through a "reference amp" made here and comes back as the Return (RX slot 2) one
// block later. Two reference amps -- a plain wire and a one-pole 5 kHz low-pass -- are profiled; each result is
// stored as a new rig (STORE -> Store New Rig, blobs written into the .kipr), loaded again, and measured with
// sines. The difference between the two profiles must be the low-pass (5 kHz -3 dB, 10 kHz -7 dB), the amps
// themselves being equal elsewhere. Needs your own data (BYOF/BYOR):
//
//   profile_e2e <segDir> <unpack-dir> <rig.kipr>
//
// The rig is only the container (its stomps / effects stay); it is copied into a temporary folder first, the
// original is not touched.
#include "KemperCore.h"
#include "panel/RackEngine.h"

#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace kernamp;

static int g_fails = 0;
static void check(bool ok, const std::string& what, const std::string& detail = "") {
  printf("  [%s] %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : "  -- ", detail.c_str());
  fflush(stdout);
  g_fails += !ok;
}
static std::string fmt(const char* f, double v) { char b[64]; snprintf(b, sizeof b, f, v); return b; }

// One reference amp: gain, optional one-pole low-pass. Process a block (24-bit in/out).
struct FakeAmp {
  double lpfA = 1.0, lp = 0.0;
  explicit FakeAmp(double lpfHz) { if (lpfHz > 0) lpfA = 1.0 - std::exp(-2.0 * M_PI * lpfHz / 44100.0); }
  int32_t operator()(int32_t x) {
    lp += lpfA * (x / 8388608.0 - lp);
    return (int32_t)std::lround(std::max(-1.0, std::min(1.0, lp)) * 8388607.0);
  }
};

// Render `frames` with the Send looped back as the Return (one block later), calling the UI side (Idle) every
// block like the plugin's idle timer would. Input (guitar) silent. Stops early when `until` says so.
template <class Until>
static size_t runLoop(RackEngine& e, FakeAmp& amp, size_t frames, Until until) {
  const size_t B = 256;
  std::vector<int32_t> in(B, 0), l(B), r(B), ret(B, 0), send(B, 0);
  size_t done = 0;
  for (; done < frames; done += B) {
    KemperCore* core = e.BeginBlock(true);
    if (!core) { e.EndBlock(); return done; }
    e.DrainWrites(*core);
    const bool io = e.ProfilingIo();
    core->setProfilingIo(io ? ret.data() : nullptr, io ? send.data() : nullptr);
    core->renderBlock(in.data(), l.data(), r.data(), B);
    e.AfterRender(*core);
    e.EndBlock();
    for (size_t k = 0; k < B; ++k) ret[k] = io ? amp(send[k]) : 0;   // next block's Return
    e.Idle();
    if (until()) return done + B;
  }
  return done;
}

// Output level at `hz` (dBFS, Goertzel over the last 0.5 s of a 1 s sine at -30 dBFS).
static double toneDb(RackEngine& e, double hz) {
  const size_t B = 256, N = 44100;
  std::vector<int32_t> in(B), l(B), r(B);
  double s1 = 0, s2 = 0;
  const double w = 2.0 * M_PI * hz / 44100.0, c = 2.0 * std::cos(w);
  size_t n = 0;
  for (size_t f = 0; f < N; f += B) {
    for (size_t k = 0; k < B; ++k) in[k] = (int32_t)std::lround(std::sin(w * (double)(f + k)) * 0.0316 * 8388607.0);
    KemperCore* core = e.BeginBlock(true);
    if (!core) { e.EndBlock(); return -999; }
    e.DrainWrites(*core);
    core->setProfilingIo(nullptr, nullptr);
    core->renderBlock(in.data(), l.data(), r.data(), B);
    e.EndBlock();
    if (f < N / 2) continue;
    for (size_t k = 0; k < B; ++k) { const double s0 = l[k] / 8388608.0 + c * s1 - s2; s2 = s1; s1 = s0; ++n; }
  }
  const double p = s1 * s1 + s2 * s2 - c * s1 * s2;
  return 10.0 * std::log10(p / ((double)n * n / 4.0) + 1e-30);
}

static std::string profileOnce(const RackSettings& s, double lpfHz, const char* name) {
  printf("== profiling the reference amp '%s'\n", name);
  RackEngine e;
  e.Configure(s);
  FakeAmp amp(lpfHz);
  check(runLoop(e, amp, 44100, [] { return false; }) > 0, std::string(name) + ": engine ready");
  e.SetMode(4);
  check(e.ProfilingPhase() == RackEngine::ProfPhase::Armed && e.Model().State().lcd.profiling, std::string(name) + ": PROFILER page armed",
        e.Model().State().lcd.profTitle);
  runLoop(e, amp, 22050, [] { return false; });
  e.HandleButton(RackButton::Soft3);   // Start
  check(e.ProfilingPhase() == RackEngine::ProfPhase::Measuring, std::string(name) + ": Start measures");
  const auto t0 = std::chrono::steady_clock::now();
  const size_t f = runLoop(e, amp, 44100 * 90, [&] {
    const auto p = e.ProfilingPhase();
    return p == RackEngine::ProfPhase::Done || p == RackEngine::ProfPhase::Failed;
  });
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const auto& L = e.Model().State().lcd;
  check(e.ProfilingPhase() == RackEngine::ProfPhase::Done, std::string(name) + ": profile created",
        "status " + std::to_string(e.ProfilingStatus()) + " after " + fmt("%.1f", f / 44100.0) + " s audio (" + fmt("%.1f", wall) +
            " s), LCD: " + L.profTitle + " / " + L.profText.substr(0, 60));
  const auto& blobs = e.NewProfileBlobs();
  int n524 = 0;
  for (int bank : {0x11, 0x21, 0x31, 0x41}) n524 += blobs.count(bank) && blobs.at(bank).size() == 524 && blobs.at(bank)[0] == 3;
  check(n524 == 4, std::string(name) + ": four 524-byte v3 blobs (0x11 0x21 0x31 0x41)", std::to_string(n524) + " of 4");
  check(!e.Model().Edits().empty(), std::string(name) + ": the profile's amp parameters are rig edits", std::to_string(e.Model().Edits().size()));
  // STORE -> Store New Rig
  std::string path;
  check(e.StoreRig(true, &path) && !path.empty(), std::string(name) + ": stored as a new rig", path);
  e.SetMode(2);
  return path;
}

int main(int argc, char** argv) {
  if (argc < 4) { fprintf(stderr, "usage: profile_e2e <segDir> <unpack-dir> <rig.kipr>\n"); return 2; }
  char tmpl[] = "/tmp/kernamp_profile_XXXXXX";
  const char* tmp = mkdtemp(tmpl);
  if (!tmp) { fprintf(stderr, "no temp folder\n"); return 2; }
  const std::string rig = std::string(tmp) + "/Base.kipr";
  {
    std::ifstream i(argv[3], std::ios::binary);
    std::ofstream o(rig, std::ios::binary);
    o << i.rdbuf();
  }
  const RackSettings base{argv[1], argv[2], rig};
  const std::string flat = profileOnce(base, 0.0, "wire");
  const std::string lpf = profileOnce(base, 5000.0, "5 kHz low-pass");

  printf("== the stored profiles, played back\n");
  const double freqs[] = {500, 1000, 2500, 5000, 10000};
  double dA[5], dB[5];
  for (int which = 0; which < 2; ++which) {
    RackEngine e;
    e.Configure(RackSettings{argv[1], argv[2], which ? lpf : flat});
    check(e.HaveRig(), std::string("stored rig loads: ") + (which ? lpf : flat), e.Error());
    for (int k = 0; k < 5; ++k) (which ? dB : dA)[k] = toneDb(e, freqs[k]);
  }
  std::string tab;
  double diff[5];
  for (int k = 0; k < 5; ++k) {
    diff[k] = (dB[k] - dB[1]) - (dA[k] - dA[1]);   // relative to 1 kHz, low-pass profile minus wire profile
    tab += fmt("%.0f Hz: ", freqs[k]) + fmt("%+.1f", dA[k]) + " / " + fmt("%+.1f", dB[k]) + " (" + fmt("%+.1f", diff[k]) + ")  ";
  }
  printf("  wire / low-pass dBFS (difference vs 1 kHz): %s\n", tab.c_str());
  check(dA[1] > -80 && dB[1] > -80, "both stored profiles make sound", fmt("%.1f", dA[1]) + " / " + fmt("%.1f", dB[1]) + " dBFS at 1 kHz");
  check(std::fabs(diff[0]) < 1.5 && std::fabs(diff[2]) < 2.0, "the profiles agree below the cutoff (500 Hz, 2.5 kHz)",
        fmt("%+.1f", diff[0]) + " / " + fmt("%+.1f", diff[2]) + " dB");
  check(diff[3] < -1.5 && diff[3] > -5.0, "5 kHz: the low-pass shows (theory -3.0 dB)", fmt("%+.1f", diff[3]) + " dB");
  check(diff[4] < -4.5 && diff[4] > -10.0, "10 kHz: the low-pass shows (theory -7.0 dB)", fmt("%+.1f", diff[4]) + " dB");

  printf("== %s (%d failed); files in %s\n", g_fails ? "FAILED" : "ALL PASSED", g_fails, tmp);
  return g_fails ? 1 : 0;
}
