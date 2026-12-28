// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// TouchPanel (owner's request 2026-12-28): the panel for a phone in landscape. The rack front scaled to a phone has keys
// 2.4 mm wide; here every key is at least 5.5 mm high (most 7 mm and more) and the LCD is 2.7 times as large.
// Same RackHost, same LCD, lights and knobs as RackPanel; only the arrangement and the key caps differ:
//
//   MENU | A B C D | AMP EQ CAB | X MOD DLY REV      module keys (open the module's page, as on the device)
//   GAIN, GATE  |        LCD         | VOLUME, MASTER    the four tabs at the LCD's top edge are the soft keys
//   RIG <       | four soft knobs under their labels | RIG >      (performance mode: performance / slot keys)
//   RIG LIST STORE UNDO REDO EXIT ON/OFF TYPE< TYPE> PAGE< PAGE>
//   I II III IIII | TAP TUNER                         (I-IIII: EffectButtonsView, placed by the plug-in)
//
// MENU swaps the two rows below the LCD for the keys used less often. The delay / reverb knobs of the rack are left out:
// the DLY and REV pages have them. Several fingers work at once (a knob and a key, two knobs).
//
// Threading: UI thread only.
#pragma once

#include "RackPanel.h"

#include <functional>
#include <map>

namespace kernamp {

class TouchPanel : public RackPanel {
 public:
  static constexpr float kTouchH = 630.f;   // the whole phone UI; the plug-in puts its own controls into the free parts
  static constexpr float kPlayTop = 508.f, kPlayBottom = 592.f, kFxRight = 928.f;   // row of I-IIII: x 8 .. kFxRight
  // what the panel asks of the plug-in beyond RackHost
  enum class Action { Tuner, RigList, Live, Import, Segments, RigFile, DspInfo, RmLink, FxAssign, SpeedTest, Audio };
  struct App {
    std::function<void(Action)> run;
    std::function<bool(Action)> on;     // the key shows "on" (tuner, Live, RM Link)
    std::function<int()> openModule;    // Module, or Module::Count: that key is outlined
  };

  TouchPanel(const iplug::igraphics::IRECT& bounds, RackHost* host, App app);

  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDrag(float x, float y, float dX, float dY, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod, float d) override;
  bool IsDirty() override;

 private:
  struct Key;
  static const Key kKeys[];
  static const int kKeyCount;
  bool shown(const Key& k) const;
  int keyAt(float x, float y) const;     // index into kKeys, -1 none (design coordinates)
  int knobAt(float x, float y) const;
  int tabAt(float x, float y) const;     // LCD tab 0..3
  float light(const Key& k) const;       // RackHost::ButtonLight, 1 for the plug-in's own keys
  bool isOn(const Key& k) const;
  void press(const Key& k);
  void drawKey(iplug::igraphics::IGraphics& g, int i);

  App m_app;
  bool m_menu = false;
  int m_drawnOpen = -1;
  uint32_t m_drawnOn = 0;                // bit per Action, as last drawn
  struct Touch { int knob = -1, key = -1, tab = -1; float accum = 0; };
  std::map<iplug::igraphics::ITouchID, Touch> m_touches;
};

}  // namespace kernamp
