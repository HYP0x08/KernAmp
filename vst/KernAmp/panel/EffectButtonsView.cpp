// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "EffectButtonsView.h"

#include "IGraphics.h"

namespace kernamp {

using namespace iplug;
using namespace iplug::igraphics;

namespace {
const char* const kRoman[4] = {"I", "II", "III", "IIII"};
constexpr float kGap = 4.f;
}  // namespace

EffectButtonsView::EffectButtonsView(const IRECT& bounds, RackEngine& engine, std::function<void()> changed)
    : IControl(bounds), m_engine(engine), m_changed(std::move(changed)) {
  SetTooltip("Effect buttons I-IIII (CC 75-78). Right-click / Alt-click: assign (LCD: soft knobs pick targets, "
             "soft buttons Thru / Toggle, module keys add / remove a module, EXIT closes)");
}

IRECT EffectButtonsView::keyRect(int i) const {
  const float w = (mRECT.W() - 3 * kGap) / 4.f;
  const float l = mRECT.L + (float)i * (w + kGap);
  return IRECT(l, mRECT.T, l + w, mRECT.B);
}

int EffectButtonsView::keyAt(float x, float y) const {
  for (int i = 0; i < 4; ++i) if (keyRect(i).Contains(x, y)) return i;
  return -1;
}

void EffectButtonsView::Draw(IGraphics& g) {
  const int page = m_engine.EffectButtonPage();
  for (int i = 0; i < 4; ++i) {
    const IRECT r = keyRect(i);
    const bool editing = page == i;
    bool down = false;
    for (const auto& h : m_held) down |= h.second == i;
    g.FillRoundRect(down ? IColor(255, 70, 74, 84) : IColor(255, 34, 36, 40), r, 4.f);
    g.DrawRoundRect(editing ? IColor(255, 255, 165, 0) : IColor(255, 80, 84, 94), r, 4.f, nullptr, editing ? 2.f : 1.f);
    const RackEngine::FxLed led = m_engine.EffectButtonLed(i);
    m_drawn[(size_t)i] = led;
    const IColor c(255, (int)((led.rgb >> 16) & 0xFF), (int)((led.rgb >> 8) & 0xFF), (int)(led.rgb & 0xFF));
    const float rad = m_touch ? 9.f : 4.f, cx = r.L + 2.5f * rad, cy = r.MH();
    if (led.on) {
      g.FillCircle(IColor(70, c.R, c.G, c.B), cx, cy, rad + 3.f);   // glow
      g.FillCircle(c, cx, cy, rad);
    } else {
      g.FillCircle(IColor(255, 50, 52, 58), cx, cy, rad);
    }
    g.DrawText(IText(m_touch ? 34.f : 12.f, COLOR_WHITE, "Roboto-Regular", EAlign::Center, EVAlign::Middle), kRoman[i],
               IRECT(r.L + 16.f, r.T, r.R, r.B));
  }
  m_drawnPage = page;
}

bool EffectButtonsView::IsDirty() {
  if (IControl::IsDirty()) return true;
  if (m_engine.EffectButtonPage() != m_drawnPage) return true;
  for (int i = 0; i < 4; ++i) {
    const RackEngine::FxLed l = m_engine.EffectButtonLed(i);
    if (l.on != m_drawn[(size_t)i].on || l.rgb != m_drawn[(size_t)i].rgb) return true;
  }
  return false;
}

void EffectButtonsView::OnMouseDown(float x, float y, const IMouseMod& mod) {
  const int i = keyAt(x, y);
  if (i < 0) return;
  if (mod.R || mod.A || mod.C || (m_touch && m_engine.EffectButtonPage() >= 0)) {   // assignment page
    m_engine.OpenEffectButtonPage(i);
  } else {
    m_held[mod.touchID] = i;
    m_engine.EffectButton(i, true);
  }
  if (m_changed) m_changed();
  SetDirty(false);
}

void EffectButtonsView::OnMouseUp(float, float, const IMouseMod& mod) {
  const auto it = m_held.find(mod.touchID);
  if (it == m_held.end()) return;
  m_engine.EffectButton(it->second, false);
  m_held.erase(it);
  if (m_changed) m_changed();
  SetDirty(false);
}

}  // namespace kernamp
