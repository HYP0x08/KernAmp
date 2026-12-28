// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// OverlayView: what the Linux app's own pages over the panel share (SpeedTestView, AudioSettingsView): title bar, close
// button, text and key styles. UI thread only.
#pragma once

#include "IControl.h"
#include "IGraphics.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <string>

namespace kernamp {

class AudioIo;

class OverlayView : public iplug::igraphics::IControl {
 public:
  OverlayView(const iplug::igraphics::IRECT& bounds, std::function<void()> onClose) : IControl(bounds), m_onClose(std::move(onClose)) {}

  bool IsDirty() override {   // live values: ten times a second
    if (!IsHidden() && Now() - m_lastDraw > 0.1) SetDirty(false);
    return IControl::IsDirty();
  }

 protected:
  using IColor = iplug::igraphics::IColor;
  using IRECT = iplug::igraphics::IRECT;
  using IText = iplug::igraphics::IText;
  using EAlign = iplug::igraphics::EAlign;

  const IColor kBack{255, 18, 19, 21}, kHead{255, 30, 32, 36}, kLine{255, 60, 64, 71}, kText{255, 222, 226, 230}, kDim{255, 150, 156, 165},
      kGood{255, 62, 205, 140}, kTight{255, 255, 178, 40}, kBad{255, 240, 96, 80}, kKey{255, 52, 56, 62}, kOn{255, 44, 122, 90};
  static constexpr float kHeadH = 62;

  static double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
  static IText Txt(float size, const IColor& c, EAlign a = EAlign::Near) { return IText(size, c, "Roboto-Regular", a, iplug::igraphics::EVAlign::Middle); }
  static std::string Fmt(const char* f, ...) __attribute__((format(printf, 1, 2))) {
    char b[400];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
  }

  void drawFrame(iplug::igraphics::IGraphics& g, const char* title, const std::string& sub) {
    m_lastDraw = Now();
    g.FillRect(kBack, mRECT);
    g.FillRect(kHead, IRECT(mRECT.L, mRECT.T, mRECT.R, mRECT.T + kHeadH));
    g.DrawText(Txt(27, kText), title, IRECT(mRECT.L + 24, mRECT.T, mRECT.L + 200, mRECT.T + kHeadH));
    g.DrawText(Txt(18, kDim), sub.c_str(), IRECT(mRECT.L + 194, mRECT.T, mRECT.R - 94, mRECT.T + kHeadH));
    const IRECT c = closeRect();
    g.FillRoundRect(kKey, c, 5.f);
    g.DrawLine(kText, c.MW() - 10, c.MH() - 10, c.MW() + 10, c.MH() + 10, nullptr, 2.f);
    g.DrawLine(kText, c.MW() + 10, c.MH() - 10, c.MW() - 10, c.MH() + 10, nullptr, 2.f);
  }
  void drawKey(iplug::igraphics::IGraphics& g, const IRECT& r, const std::string& label, bool enabled, bool on = false, float size = 24) {
    g.FillRoundRect(on ? kOn : kKey, r, 7.f);
    g.DrawText(Txt(size, enabled ? kText : IColor(255, 110, 115, 122), EAlign::Center), label.c_str(), r);
  }
  bool closed(float x, float y) {   // the close button was hit
    if (!closeRect().Contains(x, y)) return false;
    Hide(true);
    if (m_onClose) m_onClose();
    return true;
  }

 private:
  IRECT closeRect() const { return IRECT(mRECT.R - 72, mRECT.T + 6, mRECT.R - 10, mRECT.T + 56); }
  std::function<void()> m_onClose;
  double m_lastDraw = 0;
};

}  // namespace kernamp

kernamp::AudioIo* LinuxAudio();   // main.cpp; null before the audio starts and after it ended
