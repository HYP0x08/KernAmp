// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The speed test (MENU > Speed Test): a real guitar recording goes through the loaded rig to the output in use, and every
// block is timed. The recording is the user's own file (GuitarPath(); the repository holds no audio). It answers "does it stutter on this device" without a guitar, and with a sound card plugged in
// it tests the real path including the card's own dropouts. AudioIo owns one and feeds it; SpeedTestView shows it.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace kernamp {

// guitar.wav next to config.json: a direct (unprocessed) guitar signal at its natural level.
std::string GuitarPath();
// That file at `rate`, ready to loop: PCM 16 / 24 / 32 bit or 32-bit float, the first channel, at most 60 s, without the
// silence at both ends. Empty with `err` set if it cannot be used.
std::vector<double> LoadGuitar(const std::string& path, double rate, std::string& err);

struct SpeedResult {
  bool active = false, done = false;
  bool cut = false;                    // stopped, or the output changed, before the end
  double seconds = 0, played = 0;
  double typical = 0, worst = 0;       // share of a block's time (1 = too slow)
  uint64_t blocks = 0, over = 0;       // blocks timed / took longer than they last
  uint64_t dropouts = 0;               // gaps in the sound
  uint64_t startDropouts = 0;          // those of the first kStart seconds, which the numbers above leave out
  std::vector<float> bars;             // the worst block of each 1/kBars of the test, 0 = not played yet
};

class SpeedTest {
 public:
  static constexpr int kBars = 120;
  // The first sound after the engine starts makes the JIT compile code it has not met yet: single blocks of 290-390 %
  // on the phone (2026-12-28), none in a second test of the same session. Counted apart, it says nothing about the rest.
  static constexpr double kStart = 3;

  // ---- UI thread ----
  std::string Start(double rate, double seconds);   // reads the recording; returns why not, or empty
  void Cancel() { m_cancel.store(true, std::memory_order_relaxed); }
  SpeedResult Get() const;

  // ---- whoever prepares the audio thread for it (AudioIo) ----
  bool Active() const { const int s = m_state.load(std::memory_order_acquire); return s == Armed || s == Running; }
  void Go() { int s = Armed; m_state.compare_exchange_strong(s, Running, std::memory_order_acq_rel); }
  void Abort();   // no audio thread may be running

  // ---- audio thread ----
  bool Playing() const { return m_state.load(std::memory_order_acquire) == Running; }
  bool Usable(double rate) const { return rate == m_rate && !m_cancel.load(std::memory_order_relaxed); }
  void Input(double* dst, int frames);            // the next frames of the recording
  void Block(double load, int frames);            // one timed block
  void Dropout() { (starting() ? m_startDropouts : m_dropouts).fetch_add(1, std::memory_order_relaxed); }
  void End(bool cut) { m_cut = cut; m_state.store(Done, std::memory_order_release); }
  bool Finished() const { return m_played.load(std::memory_order_relaxed) >= m_frames; }

 private:
  enum State { Idle, Armed, Running, Done };
  bool starting() const { return (double)m_played.load(std::memory_order_relaxed) < kStart * m_rate; }
  std::atomic<int> m_state{Idle};
  std::atomic<bool> m_cancel{false};
  // set by Start() while no test is active
  std::vector<double> m_loop;
  double m_rate = 0, m_seconds = 0;
  int64_t m_frames = 0;
  // written by the audio thread
  bool m_cut = false;
  size_t m_pos = 0;
  std::atomic<int64_t> m_played{0};
  std::array<std::atomic<uint32_t>, 400> m_hist{};   // blocks per 1 % of load, the last bin: that or more
  std::array<std::atomic<float>, kBars> m_bars{};
  std::atomic<float> m_worst{0.f};
  std::atomic<uint64_t> m_over{0}, m_dropouts{0}, m_startDropouts{0};
};

}  // namespace kernamp
