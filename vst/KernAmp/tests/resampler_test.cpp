// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// resampler_test: the host rate <-> 44.1 kHz conversion (HostRate.h) with an identity "DSP" in the middle, i.e. what
// the plug-in does to its signal at 48 kHz apart from the emulation itself. No firmware data needed. Checks, per host
// rate (48, 88.2, 96, 32 kHz):
//  - passband: tones from 100 Hz to 19 kHz come out within 0.05 dB, and whatever is not the tone (aliasing, imaging,
//    rounding, block-boundary glitches) is at least 85 dB down
//  - stopband: a tone above 22.05 kHz (which 44.1 kHz cannot carry) is gone, at least 85 dB down, not folded back
//  - the output does not depend on the host block size (fixed 512 vs random 1..2048 frames, bit for bit), and the FIFO
//    never runs dry
//  - an impulse comes out where LatencyHostFrames() says
// Exit code 0 = all passed.
#include "HostRate.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using kernamp::HostRateBridge;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDsp = 44100.0;
int g_failed = 0, g_passed = 0;

void check(bool ok, const char* what, double value) {
  printf("  [%s] %s (%.3f)\n", ok ? "PASS" : "FAIL", what, value);
  (ok ? g_passed : g_failed)++;
}

// identity DSP: L = R = main input, Send = second input
struct Identity {
  void operator()(const double* in0, const double* in1, int k, double* o0, double* o1, double* o2) const {
    for (int i = 0; i < k; ++i) { o0[i] = in0[i]; o1[i] = in0[i]; o2[i] = in1[i]; }
  }
};

// runs x through a fresh bridge in blocks (block sizes from `next`), returns output channel 0
template <typename Next>
std::vector<double> run(double rate, const std::vector<double>& x, Next next, uint64_t* underruns = nullptr, int* latency = nullptr) {
  HostRateBridge b;
  if (!b.Setup(rate, kDsp, 2048)) { printf("  Setup failed for %.0f\n", rate); ++g_failed; return {}; }
  if (latency) *latency = b.LatencyHostFrames();
  std::vector<double> y(x.size()), y1(x.size()), y2(x.size());
  size_t pos = 0;
  while (pos < x.size()) {
    const int n = (int)std::min<size_t>((size_t)next(), x.size() - pos);
    b.Process(&x[pos], &x[pos], n, &y[pos], &y1[pos], &y2[pos], Identity{});
    pos += (size_t)n;
  }
  if (underruns) *underruns = b.Underruns();
  return y;
}

// least-squares fit of a*sin + b*cos + d at frequency f over y[from..]: amplitude and the residual RMS
void fitTone(const std::vector<double>& y, size_t from, double f, double fs, double& amp, double& residualRms) {
  double ss = 0, cc = 0, sc = 0, sy = 0, cy = 0, s1 = 0, c1 = 0, n = 0, y1 = 0;
  for (size_t i = from; i < y.size(); ++i) {
    const double s = std::sin(2 * kPi * f * (double)i / fs), c = std::cos(2 * kPi * f * (double)i / fs);
    ss += s * s; cc += c * c; sc += s * c; sy += s * y[i]; cy += c * y[i]; s1 += s; c1 += c; y1 += y[i]; n += 1;
  }
  // 3x3 normal equations [ss sc s1; sc cc c1; s1 c1 n] [a b d] = [sy cy y1]
  const double A[3][3] = {{ss, sc, s1}, {sc, cc, c1}, {s1, c1, n}}, B[3] = {sy, cy, y1};
  auto det3 = [](const double m[3][3]) {
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
           m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  };
  const double D = det3(A);
  double sol[3];
  for (int k = 0; k < 3; ++k) {
    double m[3][3];
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) m[r][c] = c == k ? B[r] : A[r][c];
    sol[k] = det3(m) / D;
  }
  amp = std::sqrt(sol[0] * sol[0] + sol[1] * sol[1]);
  double e = 0;
  for (size_t i = from; i < y.size(); ++i) {
    const double fit = sol[0] * std::sin(2 * kPi * f * (double)i / fs) + sol[1] * std::cos(2 * kPi * f * (double)i / fs) + sol[2];
    e += (y[i] - fit) * (y[i] - fit);
  }
  residualRms = std::sqrt(e / n);
}

double rms(const std::vector<double>& y, size_t from) {
  double e = 0;
  for (size_t i = from; i < y.size(); ++i) e += y[i] * y[i];
  return std::sqrt(e / (double)(y.size() - from));
}

double db(double x) { return 20.0 * std::log10(std::max(x, 1e-300)); }

// The conversion the plug-in had before (KernAmp.cpp until 2026-11-20): block-local linear interpolation, the number
// of DSP frames per block from an accumulator, edge samples clamped to the block. Identity DSP. For comparison only.
std::vector<double> runOldLinear(double rate, const std::vector<double>& x, int block) {
  std::vector<double> y(x.size()), d;
  double accum = 0;
  for (size_t pos = 0; pos < x.size(); pos += (size_t)block) {
    const int n = (int)std::min<size_t>((size_t)block, x.size() - pos);
    accum += n * (kDsp / rate);
    int k = (int)std::floor(accum);
    accum -= k;
    if (k < 1) k = 1;
    d.assign((size_t)k, 0.0);
    for (int j = 0; j < k; ++j) {
      const double sp = (j + 0.5) * (double)n / (double)k - 0.5;
      int i0 = (int)std::floor(sp); const double fr = sp - i0; int i1 = i0 + 1;
      i0 = std::max(0, std::min(i0, n - 1)); i1 = std::max(0, std::min(i1, n - 1));
      d[(size_t)j] = x[pos + (size_t)i0] + (x[pos + (size_t)i1] - x[pos + (size_t)i0]) * fr;
    }
    for (int s = 0; s < n; ++s) {
      const double dp = (s + 0.5) * (double)k / (double)n - 0.5;
      int i0 = (int)std::floor(dp); const double fr = dp - i0; int i1 = i0 + 1;
      i0 = std::max(0, std::min(i0, k - 1)); i1 = std::max(0, std::min(i1, k - 1));
      y[pos + (size_t)s] = d[(size_t)i0] + (d[(size_t)i1] - d[(size_t)i0]) * fr;
    }
  }
  return y;
}

}  // namespace

int main() {
  {
    HostRateBridge b;
    check(!b.Setup(44100, kDsp, 512), "44.1 kHz host: no conversion", 0);
  }

  for (const double rate : {48000.0, 88200.0, 96000.0, 32000.0}) {
    printf("== host %.0f Hz\n", rate);
    const size_t len = (size_t)(rate * 0.5);
    const size_t skip = (size_t)(rate * 0.05);   // well past the filters' start-up
    std::mt19937 rng(1234);
    std::uniform_int_distribution<int> anyBlock(1, 2048);

    // passband
    double worstGain = 0, worstResidual = -1000;
    for (const double f : {100.0, 1000.0, 5000.0, 10000.0, 15000.0, 19000.0}) {
      if (f >= 0.5 * std::min(rate, kDsp) * 0.885) continue;
      std::vector<double> x(len);
      for (size_t i = 0; i < len; ++i) x[i] = 0.5 * std::sin(2 * kPi * f * (double)i / rate);
      const auto y = run(rate, x, [&] { return anyBlock(rng); });
      double amp, res;
      fitTone(y, skip, f, rate, amp, res);
      const double gainDb = db(amp / 0.5), resDb = db(res / (0.5 / std::sqrt(2.0)));
      printf("  %6.0f Hz: gain %+.4f dB, everything else %.1f dB\n", f, gainDb, resDb);
      worstGain = std::max(worstGain, std::fabs(gainDb));
      worstResidual = std::max(worstResidual, resDb);
    }
    check(worstGain < 0.05, "passband gain within 0.05 dB (worst, dB)", worstGain);
    check(worstResidual < -85.0, "passband: aliasing / imaging / glitches at least 85 dB down (worst, dB)", worstResidual);

    // stopband: a tone the 44.1 kHz DSP cannot carry
    if (rate > kDsp + 1) {
      const double f = rate == 48000.0 ? 23000.0 : 30000.0;
      std::vector<double> x(len);
      for (size_t i = 0; i < len; ++i) x[i] = 0.5 * std::sin(2 * kPi * f * (double)i / rate);
      const auto y = run(rate, x, [&] { return anyBlock(rng); });
      const double r = db(rms(y, skip) / (0.5 / std::sqrt(2.0)));
      printf("  %6.0f Hz in: %.1f dB out\n", f, r);
      check(r < -85.0, "a tone above 22.05 kHz is removed, not folded back (dB)", r);
    }

    // block-size independence and no FIFO underruns
    {
      std::vector<double> x(len);
      std::mt19937 nrng(99);
      std::normal_distribution<double> g(0.0, 0.2);
      for (auto& v : x) v = g(nrng);
      uint64_t u1 = 0, u2 = 0, u3 = 0;
      const auto a = run(rate, x, [] { return 512; }, &u1);
      const auto b = run(rate, x, [&] { return anyBlock(rng); }, &u2);
      const auto c = run(rate, x, [] { return 1; }, &u3);
      check(a == b && a == c, "output identical for 512-frame, random-size and 1-frame blocks", 0);
      check(u1 == 0 && u2 == 0 && u3 == 0, "the FIFO never ran dry (underruns)", (double)(u1 + u2 + u3));
    }

    // latency
    {
      std::vector<double> x(len, 0.0);
      x[1000] = 1.0;
      int latency = 0;
      const auto y = run(rate, x, [] { return 256; }, nullptr, &latency);
      size_t peak = 0;
      for (size_t i = 0; i < y.size(); ++i) if (std::fabs(y[i]) > std::fabs(y[peak])) peak = i;
      const double ms = 1000.0 * latency / rate;
      printf("  latency %d frames (%.2f ms), impulse peak at +%d\n", latency, ms, (int)peak - 1000);
      check(std::abs((int)peak - 1000 - latency) <= 1, "impulse comes out where LatencyHostFrames() says (frames off)",
            (double)((int)peak - 1000 - latency));
    }
  }

  // for comparison: the old linear conversion at 48 kHz, 512-frame blocks (not a check)
  printf("== for comparison, the conversion before 2026-11-20 at 48 kHz (512-frame blocks):\n");
  for (const double f : {1000.0, 5000.0, 10000.0, 19000.0, 23000.0}) {
    const size_t len = 24000, skip = 2400;
    std::vector<double> x(len);
    for (size_t i = 0; i < len; ++i) x[i] = 0.5 * std::sin(2 * kPi * f * (double)i / 48000.0);
    const auto y = runOldLinear(48000.0, x, 512);
    double amp, res;
    fitTone(y, skip, f, 48000.0, amp, res);
    if (f > 22050) printf("  %6.0f Hz in: %.1f dB out\n", f, db(rms(y, skip) / (0.5 / std::sqrt(2.0))));
    else printf("  %6.0f Hz: gain %+.2f dB, everything else %.1f dB\n", f, db(amp / 0.5), db(res / (0.5 / std::sqrt(2.0))));
  }

  printf("== %d passed, %d failed\n", g_passed, g_failed);
  return g_failed ? 1 : 0;
}
