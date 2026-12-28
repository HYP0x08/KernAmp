// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RackPanel: the rack front panel as one self-drawing iPlug2 control (vector only, no bitmaps).
// It draws whatever PanelState says (LCD text, module LEDs, the GAIN ring) and turns clicks/drags into
// RackHost calls; it holds no panel logic of its own. Coordinates are in a 1400 x 392 design space
// scaled to the control's bounds.
#pragma once

#include "IControl.h"
#include "LcdRaster.h"
#include "RackControls.h"

#include <array>
#include <chrono>
#include <vector>

namespace kernamp {

class RackPanel : public iplug::igraphics::IControl {
 public:
  static constexpr float kW = 1400.f, kH = 392.f;
  RackPanel(const iplug::igraphics::IRECT& bounds, RackHost* host);

  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDrag(float x, float y, float dX, float dY, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod, float d) override;
  bool IsDirty() override;   // also when a key backlight changed (TAP flashes on the beat)

  // a knob: centre, cap diameter (design units), printed scale marks, LED ring, steps instead of a value, labels
  struct KnobDef {
    float cx, cy, d; int ticks; bool ring, detent; const char* arc; float arcSize; const char* label; float lx, ly;
    float ringK = 1.f;   // size of the LED ring (distance and LEDs), for caps larger than the rack's
  };

 protected:   // TouchPanel (the phone layout) places the same knobs and LCD elsewhere
  float S() const { return mRECT.W() / kW; }
  float X(float x) const { return mRECT.L + x * S(); }
  float Y(float y) const { return mRECT.T + y * S(); }
  int KnobAt(float x, float y) const;
  int ButtonAt(float x, float y) const;
  int ModeAt(float x, float y) const;

  void UseContext(void* vg);   // first thing in Draw: drops textures of another drawing context
  void DrawPanel(iplug::igraphics::IGraphics& g);
  void DrawLcd(iplug::igraphics::IGraphics& g);
  void DrawKnob(iplug::igraphics::IGraphics& g, int k);
  void DrawButton(iplug::igraphics::IGraphics& g, int b);
  void DrawArcText(iplug::igraphics::IGraphics& g, const char* text, float cx, float cy, float r, float size);

  // NanoVG resources (created lazily per drawing context): the LCD dot texture and the powder-coat texture
  void* mVg = nullptr;
  int mLcdImg = -1, mGrainImg = -1;
  uint32_t mLcdRev = 0xFFFFFFFF;
  LcdRaster mLcd;
  std::vector<uint8_t> mLcdTex;

  const KnobDef* mKnobs;           // RackKnob::Count of them
  float mLcdX, mLcdY, mLcdW;       // the LCD window (its height follows: 416 x 96 dots)
  RackHost* mHost;
  std::array<float, (size_t)RackButton::Count> mLight{};   // backlights as last drawn
  int mDragKnob = -1;
  int mPressedButton = -1;
  float mDragAccum = 0;   // detent knobs (TYPE, BROWSE): pixels toward the next step
  std::array<float, (size_t)RackKnob::Count> mKnobAngle{};   // cap rotation in degrees (encoders: free)
  std::chrono::steady_clock::time_point mLastFlicker{};      // the last redraw for the PWM flicker
  // double-click on a knob resets it (RackHost::KnobReset): the last press on a knob, and whether it was dragged since
  int mLastKnobDown = -1;
  bool mKnobDragged = false;
  std::chrono::steady_clock::time_point mLastKnobDownAt{};
};

}  // namespace kernamp
