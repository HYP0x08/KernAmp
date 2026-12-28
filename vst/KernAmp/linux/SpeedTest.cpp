// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
#include "SpeedTest.h"

#include "HostRate.h"
#include "KernAmpConfig.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

namespace kernamp {

std::string GuitarPath() {
  const std::string p = GetConfigPath();
  return p.substr(0, p.find_last_of('/') + 1) + "guitar.wav";
}

std::vector<double> LoadGuitar(const std::string& path, double rate, std::string& err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { err = "No recording: " + path; return {}; }
  const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  auto u16 = [&](size_t i) { return (uint32_t)b[i] | (uint32_t)b[i + 1] << 8; };
  auto u32 = [&](size_t i) { return u16(i) | u16(i + 2) << 16; };
  uint32_t format = 0, channels = 0, fileRate = 0, bits = 0;
  size_t data = 0, bytes = 0;
  if (b.size() > 12 && !memcmp(&b[0], "RIFF", 4) && !memcmp(&b[8], "WAVE", 4))
    for (size_t i = 12; i + 8 <= b.size() && !data;) {
      const size_t n = u32(i + 4), body = i + 8;
      if (!memcmp(&b[i], "fmt ", 4) && n >= 16 && body + n <= b.size()) {
        format = u16(body);
        channels = u16(body + 2);
        fileRate = u32(body + 4);
        bits = u16(body + 14);
        if (format == 0xFFFE && n >= 26) format = u16(body + 24);   // "extensible": the real one
      } else if (!memcmp(&b[i], "data", 4)) {
        data = body;
        bytes = std::min(n, b.size() - body);
      }
      i = body + n + (n & 1);
    }
  const bool pcm = format == 1 && (bits == 16 || bits == 24 || bits == 32), flt = format == 3 && bits == 32;
  if (!data || !channels || !fileRate || (!pcm && !flt)) { err = path + " is not a WAV file with 16 / 24 / 32-bit samples"; return {}; }

  const size_t step = channels * (bits / 8), n = bytes / step;
  std::vector<double> x;
  for (size_t i = 0; i < n; ++i) {
    const size_t p = data + i * step;
    double v;
    if (flt) { const uint32_t u = u32(p); float q; memcpy(&q, &u, 4); v = std::isfinite(q) ? std::clamp((double)q, -1.0, 1.0) : 0.0; }
    else if (bits == 16) v = (int16_t)u16(p) / 32768.0;
    else v = (int32_t)(bits == 24 ? (u16(p) | (uint32_t)b[p + 2] << 16) << 8 : u32(p)) / 2147483648.0;
    if (x.empty() && std::fabs(v) < 0.003) continue;   // silence before the first note (-50 dBFS)
    x.push_back(v);
    if (x.size() >= (size_t)fileRate * 60) break;
  }
  while (!x.empty() && std::fabs(x.back()) < 0.003) x.pop_back();
  if (x.size() < fileRate) { err = path + ": less than a second of guitar in it"; return {}; }

  const size_t fade = fileRate / 100;   // the loop's seam: 10 ms each
  for (size_t i = 0; i < fade; ++i) {
    x[i] *= (double)i / (double)fade;
    x[x.size() - 1 - i] *= (double)i / (double)fade;
  }
  if (rate == (double)fileRate) return x;
  Resampler r;
  if (!r.Setup(fileRate, rate, 1)) { err = path + ": cannot convert its sample rate"; return {}; }
  std::vector<double> out;
  const double* in[1] = {x.data()};
  r.Process(in, (int)x.size(), &out);
  return out;
}

std::string SpeedTest::Start(double rate, double seconds) {
  if (Active()) return "";
  if (rate <= 0) return "No audio output";
  std::string err;
  std::vector<double> loop = LoadGuitar(GuitarPath(), rate, err);
  if (loop.empty()) return err;
  m_loop = std::move(loop);
  m_rate = rate;
  m_seconds = seconds;
  m_frames = (int64_t)(seconds * rate);
  m_cut = false;
  m_pos = 0;
  m_played = 0;
  m_worst = 0.f;
  m_over = 0;
  m_dropouts = 0;
  m_startDropouts = 0;
  for (auto& h : m_hist) h = 0;
  for (auto& b : m_bars) b = 0.f;
  m_cancel = false;
  m_state.store(Armed, std::memory_order_release);
  return "";
}

void SpeedTest::Abort() {
  if (Active()) End(true);
}

void SpeedTest::Input(double* dst, int frames) {
  for (int i = 0; i < frames; ++i) {
    dst[i] = m_loop[m_pos];
    if (++m_pos == m_loop.size()) m_pos = 0;
  }
}

void SpeedTest::Block(double load, int frames) {
  const int64_t at = m_played.load(std::memory_order_relaxed);
  auto& bar = m_bars[(size_t)std::min<int64_t>(kBars - 1, at * kBars / std::max<int64_t>(1, m_frames))];
  if (load > bar.load(std::memory_order_relaxed)) bar.store((float)load, std::memory_order_relaxed);
  if (!starting()) {
    if (load > m_worst.load(std::memory_order_relaxed)) m_worst.store((float)load, std::memory_order_relaxed);
    if (load > 1) m_over.fetch_add(1, std::memory_order_relaxed);
    m_hist[(size_t)std::clamp(load * 100, 0.0, (double)m_hist.size() - 1)].fetch_add(1, std::memory_order_relaxed);
  }
  m_played.store(at + frames, std::memory_order_relaxed);
}

SpeedResult SpeedTest::Get() const {
  SpeedResult r;
  const int s = m_state.load(std::memory_order_acquire);
  r.active = s == Armed || s == Running;
  r.done = s == Done;
  if (s == Idle) return r;
  r.cut = r.done && m_cut;
  r.seconds = m_seconds;
  r.played = std::min(m_seconds, (double)m_played.load(std::memory_order_relaxed) / m_rate);
  r.worst = m_worst.load(std::memory_order_relaxed);
  r.over = m_over.load(std::memory_order_relaxed);
  r.dropouts = m_dropouts.load(std::memory_order_relaxed);
  r.startDropouts = m_startDropouts.load(std::memory_order_relaxed);
  for (const auto& h : m_hist) r.blocks += h.load(std::memory_order_relaxed);
  uint64_t sum = 0;
  for (size_t i = 0; i < m_hist.size() && r.blocks; ++i)
    if ((sum += m_hist[i].load(std::memory_order_relaxed)) * 2 >= r.blocks) { r.typical = ((double)i + 0.5) / 100; break; }
  for (const auto& b : m_bars) r.bars.push_back(b.load(std::memory_order_relaxed));
  return r;
}

}  // namespace kernamp
