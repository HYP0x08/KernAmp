// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// EffectButtonsView (2026-11-21): the four effect buttons I-IIII of the PROFILER Remote / Stage, which the rack front
// panel does not have, as keys in the plug-in's bottom bar. A click is a press and a release (held = held, for targets
// in Thru mode such as a freeze); right-click, or a click with Alt / Ctrl / Cmd, opens the button's assignment page on
// the LCD (RackEngine::OpenEffectButtonPage), the plug-in's counterpart of "hold the effect button and press the module
// keys". Each key has an LED like the Remote's (RackEngine::EffectButtonLed: target 1's state in its module's colour).
//
// Threading: UI thread only.
#pragma once

#include "RackEngine.h"

#include "IControl.h"

#include <array>
#include <functional>
#include <map>

namespace kernamp {

class EffectButtonsView : public iplug::igraphics::IControl {
 public:
  // `changed` runs after a press / release or opening the page (the plug-in flushes the panel's writes, redraws)
  EffectButtonsView(const iplug::igraphics::IRECT& bounds, RackEngine& engine, std::function<void()> changed);

  // Phone layout: several fingers at once, large caps, and (no right-click there) while an assignment page is open a tap
  // on another key opens that key's page.
  void SetTouch() { m_touch = true; SetWantsMultiTouch(true); }

  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  bool IsDirty() override;   // also when an LED or the open page changed

 private:
  int keyAt(float x, float y) const;
  iplug::igraphics::IRECT keyRect(int i) const;

  RackEngine& m_engine;
  std::function<void()> m_changed;
  std::map<iplug::igraphics::ITouchID, int> m_held;   // keys held down: by the mouse (id 0), by fingers
  std::array<RackEngine::FxLed, 4> m_drawn{};
  int m_drawnPage = -2;
  bool m_touch = false;
};

}  // namespace kernamp
