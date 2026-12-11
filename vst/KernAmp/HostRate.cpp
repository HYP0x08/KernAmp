// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "HostRate.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace kernamp {

namespace {

constexpr double kPi = 3.14159265358979323846;

// modified Bessel function of the first kind, order 0 (power series; converges fast for the betas used here)
double besselI0(double x) {
  double sum = 1.0, term = 1.0;
  const double q = x * x / 4.0;
  for (int k = 1; k < 64; ++k) {
    term *= q / ((double)k * (double)k);
    sum += term;
    if (term < sum * 1e-17) break;
  }
  return sum;
}

}  // namespace

bool Resampler::Setup(double inRate, double outRate, int channels) {
  mTaps = 0;
  const long in = std::lround(inRate), out = std::lround(outRate);
  if (in <= 0 || out <= 0 || std::fabs(inRate - (double)in) > 1e-6 || std::fabs(outRate - (double)out) > 1e-6) return false;
  const long g = std::gcd(in, out);
  const long L = out / g, M = in / g;
  if (L > kMaxPhases || M > kMaxPhases) return false;

  // Kaiser design for the prototype at L * inRate: passband edge 0.885 of the lower Nyquist, stopband edge at it, 90 dB
  constexpr double kAtten = 90.0;
  const double lowNyq = 0.5 * (double)std::min(in, out);
  const double fStop = lowNyq, fPass = 0.885 * lowNyq;
  const double fc = 0.5 * (fPass + fStop), df = fStop - fPass;
  const double beta = 0.1102 * (kAtten - 8.7);
  const int taps = (int)std::ceil((kAtten - 7.95) * (double)in / (2.285 * 2.0 * kPi * df));   // per phase, input rate
  const size_t n = (size_t)L * (size_t)taps;
  const double c = 0.5 * (double)(n - 1);
  const double w = fc / ((double)L * (double)in);   // cutoff, cycles per prototype sample
  const double i0b = besselI0(beta);
  std::vector<double> h(n);
  double sum = 0;
  for (size_t j = 0; j < n; ++j) {
    const double x = (double)j - c;
    const double sinc = x == 0 ? 2.0 * w : std::sin(2.0 * kPi * w * x) / (kPi * x);
    const double r = x / c;
    const double win = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
    h[j] = sinc * win;
    sum += h[j];
  }
  const double norm = (double)L / sum;   // DC gain 1 at the output rate

  mL = (int)L;
  mM = (int)M;
  mTaps = taps;
  mCh = channels;
  mDelayIn = c / (double)L;
  // phase p, tap k (input x[i - k]) is h[p + k * L]; stored reversed so that tap k sits at index taps-1-k
  mCoef.assign((size_t)mL * (size_t)mTaps, 0.0);
  for (int p = 0; p < mL; ++p)
    for (int k = 0; k < mTaps; ++k) {
      const size_t j = (size_t)p + (size_t)k * (size_t)mL;
      mCoef[(size_t)p * (size_t)mTaps + (size_t)(mTaps - 1 - k)] = h[j] * norm;
    }
  mHist.assign((size_t)mCh, {});
  Reset();
  return true;
}

void Resampler::Reset() {
  for (auto& v : mHist) v.assign((size_t)std::max(0, mTaps - 1), 0.0);
  mZeroRun.assign(mHist.size(), mHist.empty() ? 0 : mHist[0].size());   // the history starts as zeros
  mPhase = 0;
  mNext = (size_t)std::max(0, mTaps - 1);   // the first output is aligned with the first input
}

int Resampler::Process(const double* const* in, int n, std::vector<double>* out) {
  if (!Valid()) return 0;
  for (int c = 0; c < mCh; ++c) {
    mHist[(size_t)c].insert(mHist[(size_t)c].end(), in[c], in[c] + n);
    // trailing zeros of the history (2026-12-11): a channel that is silent (the Return and the Send outside PROFILER mode)
    // gives exactly 0 for every output whose window lies in them, without the dot product
    int t = 0;
    while (t < n && in[c][n - 1 - t] == 0.0) ++t;
    mZeroRun[(size_t)c] = t == n ? mZeroRun[(size_t)c] + (size_t)n : (size_t)t;
  }
  const size_t size = mHist.empty() ? 0 : mHist[0].size();
  int produced = 0;
  while (mNext < size) {
    const double* coef = &mCoef[(size_t)mPhase * (size_t)mTaps];
    const size_t first = mNext + 1 - (size_t)mTaps;
    for (int c = 0; c < mCh; ++c) {
      if (mZeroRun[(size_t)c] >= size - first) { out[c].push_back(0.0); continue; }
      const double* x = &mHist[(size_t)c][first];
      // four partial sums (2026-12-11): one sum was a chain of dependent multiply-adds the CPU could not overlap, about
      // 4x slower; the rounding differs from the single sum at the 1e-16 level (resampler_test's bounds are unchanged)
      double a0 = 0, a1 = 0, a2 = 0, a3 = 0;
      int k = 0;
      for (; k + 4 <= mTaps; k += 4) {
        a0 += x[k] * coef[k];
        a1 += x[k + 1] * coef[k + 1];
        a2 += x[k + 2] * coef[k + 2];
        a3 += x[k + 3] * coef[k + 3];
      }
      for (; k < mTaps; ++k) a0 += x[k] * coef[k];
      out[c].push_back((a0 + a1) + (a2 + a3));
    }
    ++produced;
    mPhase += mM;
    mNext += (size_t)(mPhase / mL);
    mPhase %= mL;
  }
  // keep the inputs that later outputs still need: from mNext - (taps-1) on, and mNext >= size here
  const size_t keepFrom = mNext + 1 - (size_t)mTaps;
  if (keepFrom > 0) {
    for (auto& v : mHist) v.erase(v.begin(), v.begin() + (std::ptrdiff_t)std::min(keepFrom, v.size()));
    mNext -= keepFrom;
  }
  return produced;
}

bool HostRateBridge::Setup(double hostRate, double dspRate, int maxBlock) {
  mIn = Resampler();
  mOut = Resampler();
  if (std::fabs(hostRate - dspRate) < 1.0) return false;
  if (!mIn.Setup(hostRate, dspRate, 2) || !mOut.Setup(dspRate, hostRate, 3)) {
    mIn = Resampler();
    mOut = Resampler();
    return false;
  }
  // Head start of the FIFO: after any host block the output resampler has produced at least
  // (frames in so far) - 3; 4 zeros cover that with one to spare (Underruns() counts it if not)
  mHeadStart = 4;
  const double delayHost = mIn.DelayInputSamples() + mOut.DelayInputSamples() * hostRate / dspRate;
  mLatency = (int)std::lround(delayHost) + mHeadStart;
  const size_t cap = (size_t)std::max(1, maxBlock) * 4 + 64;
  for (auto& v : mDspIn) v.reserve(cap);
  for (auto& v : mDspOut) v.reserve(cap);
  for (auto& v : mFifo) v.reserve(cap + 4096 + 64);
  mZeros.assign((size_t)std::max(1, maxBlock), 0.0);
  Reset();
  return true;
}

void HostRateBridge::Reset() {
  mIn.Reset();
  mOut.Reset();
  for (auto& v : mFifo) v.assign((size_t)mHeadStart, 0.0);
  mFifoRead = 0;
  mUnderruns = 0;
}

void HostRateBridge::Compact() {
  for (auto& v : mFifo) v.erase(v.begin(), v.begin() + (std::ptrdiff_t)mFifoRead);
  mFifoRead = 0;
}

}  // namespace kernamp
