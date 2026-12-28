// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// PanelArt: the drawing helpers RackPanel (the rack front) and TouchPanel (the phone layout) share. Defined in
// RackPanel.cpp.
#pragma once

#include "IControl.h"
#include "nanovg.h"

#include <cstdint>

namespace kernamp {
namespace art {

// every green on the panel: one hue, HSL saturation and lightness (0..1) -> 0xRRGGBB
uint32_t green(float sat, float light);
// brightness factor of a PWM-dimmed light: group 0 LEDs, 1 key backlights, 2 LCD
float pwm(int group, int idx);
bool flickerOn();
NVGcolor rgba(uint32_t rgb, float a = 1.f);
void shadow(NVGcontext* vg, float x, float y, float w, float h, float r, float blur, float dy, float alpha);
void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGpaint p);
void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor c);
void led(NVGcontext* vg, float cx, float cy, float r, bool on, uint32_t rgb, float k = 1.f);
void boldText(iplug::igraphics::IGraphics& g, const iplug::igraphics::IText& t, const char* s, const iplug::igraphics::IRECT& r, float off);

}  // namespace art
}  // namespace kernamp
