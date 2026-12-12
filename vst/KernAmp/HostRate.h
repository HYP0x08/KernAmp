// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Host sample rate <-> the emulated DSP's fixed 44.1 kHz (2026-11-20, owner's request "a proper 48 kHz resampler").
//
// The firmware runs at 44.1 kHz like the device, so a 48 kHz (or 88.2 / 96 kHz ...) host needs a conversion on the way
// in (guitar, PROFILER Return) and on the way out (L, R, PROFILER Send). Before, that was a linear interpolation per
// host block: no anti-alias filter, and every block resampled on its own (edge samples clamped, a varying number of DSP
// frames per block), which aliases and adds a small discontinuity at every block boundary.
//
// Resampler: streaming polyphase windowed-sinc for a rational ratio L/M (48000 -> 44100 is 147/160). Kaiser-windowed
// prototype, passband to 0.885 of the lower Nyquist (19.5 kHz at 44.1 kHz), stopband from the lower Nyquist on
// (22.05 kHz), 90 dB. Its state runs across blocks, so the output does not depend on how the input is split into
// blocks. Group delay ~54 input samples (48 kHz: 1.1 ms) per direction.
//
// HostRateBridge: input resampler -> render(k DSP frames) -> output resampler -> a FIFO that starts with a few zeros, so
// every host block gets exactly its nFrames although the number of DSP frames per block varies (k = 40 or 41 for 44 at
// 48 kHz ...). Total extra latency: both group delays plus the FIFO's head start, LatencyHostFrames().
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace kernamp {

class Resampler {
 public:
  // false if the rates are not integers with a small common ratio (L or M above kMaxPhases); then the caller has to
  // fall back to something else
  bool Setup(double inRate, double outRate, int channels);
  void Reset();
  bool Valid() const { return mTaps > 0; }

  // Feeds n frames (in[c][0..n-1], c < channels) and appends the outputs that became computable to out[c]. Returns how
  // many were appended (the same for every channel).
  int Process(const double* const* in, int n, std::vector<double>* out);

  double DelayInputSamples() const { return mDelayIn; }   // group delay of the filter, in input samples
  int L() const { return mL; }
  int M() const { return mM; }
  int Taps() const { return mTaps; }

  static constexpr int kMaxPhases = 4096;

 private:
  int mL = 0, mM = 0, mTaps = 0, mCh = 0;
  double mDelayIn = 0;
  std::vector<double> mCoef;                 // [phase][tap], taps reversed: a forward dot product over the history
  std::vector<std::vector<double>> mHist;    // per channel: the last mTaps-1 inputs, then the new ones
  std::vector<size_t> mZeroRun;              // per channel: how many of the newest history samples are 0.0
  int mPhase = 0;                            // (n * M) mod L of the next output
  size_t mNext = 0;                          // history index of the newest input the next output needs
};

class HostRateBridge {
 public:
  // false: the host rate needs no conversion (equal to dspRate) or no Resampler fits (see Resampler::Setup)
  bool Setup(double hostRate, double dspRate, int maxBlock);
  void Reset();
  bool Active() const { return mIn.Valid() && mOut.Valid(); }

  // Extra latency of the conversion, in host frames (both filters and the FIFO's head start)
  int LatencyHostFrames() const { return mLatency; }
  uint64_t Underruns() const { return mUnderruns; }   // should stay 0: blocks the FIFO could not fill

  /* One host block. in0 = main input, in1 = second input (PROFILER Return, may be null = silence), host rate.
     render(dspIn0, dspIn1, k, dspOut0, dspOut1, dspOut2) runs the DSP for k frames at the DSP rate (k may be 0);
     out0..out2 (L, R, Send) get nFrames at the host rate, each may be null. A template rather than std::function: this
     runs on the audio thread. */
  template <typename Render>
  void Process(const double* in0, const double* in1, int nFrames, double* out0, double* out1, double* out2, Render&& render) {
    if (in1 == nullptr) {
      if ((int)mZeros.size() < nFrames) mZeros.assign((size_t)nFrames, 0.0);
      in1 = mZeros.data();
    }
    const double* in[2] = {in0, in1};
    mDspIn[0].clear();
    mDspIn[1].clear();
    const int k = mIn.Process(in, nFrames, mDspIn);
    for (auto& v : mDspOut) v.resize((size_t)k);
    render(mDspIn[0].data(), mDspIn[1].data(), k, mDspOut[0].data(), mDspOut[1].data(), mDspOut[2].data());
    const double* dout[3] = {mDspOut[0].data(), mDspOut[1].data(), mDspOut[2].data()};
    mOut.Process(dout, k, mFifo);
    double* outs[3] = {out0, out1, out2};
    const size_t have = mFifo[0].size() - mFifoRead;
    const size_t take = have < (size_t)nFrames ? have : (size_t)nFrames;
    if (take < (size_t)nFrames) ++mUnderruns;
    for (int c = 0; c < 3; ++c) {
      if (!outs[c]) continue;
      for (size_t s = 0; s < take; ++s) outs[c][s] = mFifo[c][mFifoRead + s];
      for (size_t s = take; s < (size_t)nFrames; ++s) outs[c][s] = 0.0;
    }
    mFifoRead += take;
    if (mFifoRead > 4096) Compact();
  }

 private:
  void Compact();

  Resampler mIn, mOut;
  std::vector<double> mDspIn[2], mDspOut[3], mFifo[3], mZeros;
  size_t mFifoRead = 0;
  int mHeadStart = 0, mLatency = 0;
  uint64_t mUnderruns = 0;
};

}  // namespace kernamp
