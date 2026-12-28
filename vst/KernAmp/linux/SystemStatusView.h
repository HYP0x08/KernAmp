// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The right end of the phone app's bottom line: a bar per CPU core, the use of all cores together, the battery. The cores
// keep the kernel's order with a gap where the size changes; on the phone that is 3 small, 4 middle and the fast one, which
// is the audio thread's (AudioIo, MakeThreadRealtime), at the right. UI thread only.
//
// LineText: the texts left of it. They grow (sound card, Rig Manager, import result), so they end in "..." at the edge of
// their field instead of running into each other.
#pragma once

#include "IControl.h"
#include "IGraphics.h"
#include "SystemStatus.h"

#include <algorithm>
#include <cstdlib>
#include <string>

namespace kernamp {

class SystemStatusView : public iplug::igraphics::IControl {
 public:
  static constexpr float kWidth = 246.f;   // eight cores in three groups and "100%" twice

  // KERNAMP_STATUS_ROOT=<folder>: made-up proc/ and sys/ below it, for screenshots of states the phone is not in
  explicit SystemStatusView(const iplug::igraphics::IRECT& bounds)
      : IControl(bounds), m_monitor(getenv("KERNAMP_STATUS_ROOT") ? getenv("KERNAMP_STATUS_ROOT") : "") { mIgnoreMouse = true; }

  bool IsDirty() override {
    if (m_monitor.Version() != m_drawn) SetDirty(false);
    return IControl::IsDirty();
  }

  void Draw(iplug::igraphics::IGraphics& g) override {
    using namespace iplug::igraphics;
    m_drawn = m_monitor.Version();
    const SystemStatus s = m_monitor.Get();
    const IColor text(255, 222, 226, 230), dim(255, 150, 156, 165), track(255, 48, 52, 58), good(255, 62, 205, 140), tight(255, 255, 178, 40),
        bad(255, 240, 96, 80);
    const float cy = mRECT.MH();
    float x = mRECT.R;
    auto label = [&](const std::string& t, const IColor& c, float w) {   // right-aligned at x, then moves x by w
      g.DrawText(IText(20.f, c, "Roboto-Regular", EAlign::Far, EVAlign::Middle), t.c_str(), IRECT(x - w, mRECT.T, x, mRECT.B));
      x -= w;
    };

    if (s.battery >= 0) {
      const IColor c = s.charging ? good : s.battery <= 15 ? bad : s.battery <= 30 ? tight : text;
      const IRECT body(x - 37, cy - 8.5f, x - 4, cy + 8.5f), in = body.GetPadded(-3.f);
      g.DrawRoundRect(s.battery <= 15 && !s.charging ? bad : dim, body, 3.5f, nullptr, 1.6f);
      g.FillRoundRect(s.battery <= 15 && !s.charging ? bad : dim, IRECT(x - 3, cy - 3.5f, x, cy + 3.5f), 1.f);
      g.FillRoundRect(c, IRECT(in.L, in.T, in.L + std::max(1.5f, in.W() * (float)s.battery / 100.f), in.B), 1.5f);
      if (s.charging) {   // a bolt, dark rim first so that it shows on the filled and on the empty part
        const float bx = body.MW();
        for (const float r : {1.8f, 0.f}) {
          const IColor b = r > 0 ? IColor(255, 16, 17, 18) : IColor(255, 255, 255, 255);
          g.FillTriangle(b, bx + 2.5f + r * 0.5f, cy - 8.f - r, bx - 5.f - r * 1.6f, cy + 1.6f + r * 0.6f, bx + 1.f + r, cy + 1.6f + r * 0.6f);
          g.FillTriangle(b, bx - 2.5f - r * 0.5f, cy + 8.f + r, bx + 5.f + r * 1.6f, cy - 1.6f - r * 0.6f, bx - 1.f - r, cy - 1.6f - r * 0.6f);
        }
      }
      x -= 43;
      label(std::to_string(s.battery) + "%", c, 54);
    }
    if (s.cpu < 0) return;
    label("CPU " + std::to_string(s.cpu) + "%", text, 76);
    x -= 8;
    const int n = std::min(8, (int)s.cores.size());   // more would not fit
    for (int i = n - 1; i >= 0; --i) {
      const int v = s.cores[(size_t)i];
      const IRECT b(x - 5, cy - 9, x, cy + 9);
      g.FillRect(track, b);
      if (v > 0) g.FillRect(v > 95 ? bad : v > 80 ? tight : good, IRECT(b.L, b.B - b.H() * (float)v / 100.f, b.R, b.B));
      x -= 7;
      if (i > 0 && (size_t)i < s.size.size() && s.size[(size_t)i] != s.size[(size_t)i - 1]) x -= 4;
    }
  }

 private:
  SystemMonitor m_monitor;
  uint32_t m_drawn = 0;
};

class LineText : public iplug::igraphics::ITextControl {
 public:
  using ITextControl::ITextControl;
  void Draw(iplug::igraphics::IGraphics& g) override {
    std::string t = GetStr();
    auto fits = [&](const std::string& s) { iplug::igraphics::IRECT r; g.MeasureText(mText, s.c_str(), r); return r.W() <= mRECT.W(); };
    if (!t.empty() && !fits(t)) {
      size_t lo = 0, hi = t.size();   // the longest beginning that fits with the dots
      while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        if (fits(t.substr(0, mid) + "...")) lo = mid; else hi = mid - 1;
      }
      while (lo > 0 && ((unsigned char)t[lo] & 0xC0) == 0x80) --lo;   // not inside a UTF-8 character
      t = t.substr(0, lo) + "...";
    }
    g.DrawText(mText, t.c_str(), mRECT, &mBlend);
  }
};

}  // namespace kernamp
