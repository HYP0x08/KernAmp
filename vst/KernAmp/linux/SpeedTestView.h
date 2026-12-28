// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// SpeedTestView: MENU > Speed Test, over the panel. Starts the test (SpeedTest.h) and shows its load as it runs and
// a plain verdict. UI thread only.
#pragma once

#include "OverlayView.h"

#include "panel/RackEngine.h"

#include <functional>
#include <string>

namespace kernamp {

class SpeedTestView : public OverlayView {
 public:
  SpeedTestView(const iplug::igraphics::IRECT& bounds, RackEngine& engine, std::function<void()> onClose);
  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void Hide(bool hide) override;   // hiding it ends the test

 private:
  iplug::igraphics::IRECT button(int i) const;
  std::string blocked() const;     // why it cannot start now, or empty

  RackEngine& m_engine;
  std::string m_error;             // why the last start failed
};

}  // namespace kernamp
