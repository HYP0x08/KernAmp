// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// IrConvolver: a zero-latency uniform-partitioned FFT convolver for a cabinet impulse response (2026-12-11, owner request:
// "drag an IR ... and it loads"). It runs on the plug-in's main output, after the Kemper DSP, with the Kemper cabinet
// switched off -- a Kemper cabinet profile cannot be made from an IR (blob 0x31 is the profiler's own profile data, not
// a FIR), so the IR is a separate stage and the Kemper cabinet is the other choice.
//
// How it is zero-latency: with block size B = 128 the first B taps (partition 0) are done directly, sample by sample;
// every later partition k >= 1 only reaches back k*B >= B samples, so the output of block m needs the input of blocks
// <= m-1 only, which is complete when block m starts: its frequency-domain sum is computed once per block (one FFT in,
// one out, P-1 complex multiply-adds per bin). Any host block size works: samples are consumed one at a time.
// Pure std, no iPlug2 -- tests/ir_convolver_test.cpp checks it against direct convolution without firmware.
#pragma once

#include <complex>
#include <cstdint>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace kernamp {

// ---- WAV files --------------------------------------------------------------------------------------------------------
struct WavInfo {
  bool ok = false;
  int channels = 0, sampleRate = 0;
  uint64_t frames = 0;
  std::string error;
};
// Header only (RIFF/WAVE, PCM 8..32 bit and float 32/64, also WAVE_FORMAT_EXTENSIBLE); the file is not read further.
WavInfo ReadWavInfo(const std::string& path);
// The whole file as one vector of doubles (-1..1) per channel. At most `maxFrames` frames are read (0 = all).
bool ReadWav(const std::string& path, std::vector<std::vector<double>>& channels, WavInfo& info, uint64_t maxFrames = 0);

// ---- the impulse response ---------------------------------------------------------------------------------------------
struct IrData {
  std::vector<std::vector<double>> taps;   // 1 or 2 channels at `rate`
  double rate = 0;
  std::string name;
};
// Loads an IR file for `hostRate`: resampled (polyphase sinc, group delay removed) when the rates differ, cut to
// `maxSeconds` with a short fade-out, and scaled so that the filter's white-noise power gain is 1 (the IRs of different
// speakers then play at similar levels; the level of one IR against the Kemper cabinet is not matched). Channels beyond
// two are dropped. `error` says why it failed.
bool LoadIr(const std::string& path, double hostRate, IrData& out, std::string& error, double maxSeconds = 1.0);

// ---- the convolver ----------------------------------------------------------------------------------------------------
class IrConvolver {
 public:
  static constexpr int kBlock = 128;   // B: partition length, FFT size 2B
  // `ir` = one filter per channel (1 or 2); the same filter is used for both audio channels when only one is given.
  explicit IrConvolver(const std::vector<std::vector<double>>& ir);
  ~IrConvolver();
  void Reset();                                          // clears the signal history
  // One audio channel (0 or 1). In-place is fine (in == out). No allocation.
  void Process(int channel, const double* in, double* out, int n);
  int Partitions() const { return mPartitions; }

 private:
  struct Impl;
  std::unique_ptr<Impl> mImpl;
  int mPartitions = 0;
};


// Switching from one cabinet to another (an IR to another IR, an IR to the Kemper cabinet, or back) must not click: both
// filters run for a short fade and the output moves from one to the other. `buf` holds the dry (DSP) signal for one
// channel and is replaced by the result; `scratch` is a second buffer of at least n doubles. `oldC` / `newC` may be null
// (null = the dry signal, i.e. the Kemper cabinet). `fadePos` is the number of samples already faded, `fadeLen` the
// fade's length (<= 0: instant). With oldC == nullptr and a fade not in progress this is the plain filter.
// No allocation. (2026-12-11, found by the DCI playbooks' "every switch flipped mid-note: no step, no peak".)
inline void ProcessIrBlock(IrConvolver* oldC, IrConvolver* newC, bool fading, int channel, double* buf, double* scratch,
                           int n, int fadePos, int fadeLen)
{
  if (!fading || fadeLen <= 0)
  {
    if (newC) newC->Process(channel, buf, buf, n);
    return;
  }
  // scratch = the old path, buf = the new path
  for (int s = 0; s < n; ++s) scratch[s] = buf[s];
  if (oldC) oldC->Process(channel, scratch, scratch, n);
  if (newC) newC->Process(channel, buf, buf, n);
  for (int s = 0; s < n; ++s)
  {
    const double g = std::min(1.0, (double)(fadePos + s + 1) / (double)fadeLen);
    buf[s] = scratch[s] * (1.0 - g) + buf[s] * g;
  }
}

}  // namespace kernamp
