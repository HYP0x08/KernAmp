// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// ListMarks: the star and the small triangles of the rig lists (RigManagerView, TouchRigList), drawn as shapes. They
// were characters (U+2605, U+25B2, U+25BC, U+25B8) until 2026-12-28, but the UI font, Roboto, has none of them, so
// nothing appeared: a rig could be made a favourite without any sign of it.
#pragma once

#include "IGraphics.h"

#include <cmath>

namespace kernamp {
namespace marks {

inline void star(iplug::igraphics::IGraphics& g, const iplug::igraphics::IColor& c, float cx, float cy, float r) {
  for (int i = 0; i < 10; ++i) {
    const float a = -1.5707963f + 0.6283185f * (float)i, q = i % 2 ? r * 0.42f : r;
    if (i == 0) g.PathMoveTo(cx + q * std::cos(a), cy + q * std::sin(a));
    else g.PathLineTo(cx + q * std::cos(a), cy + q * std::sin(a));
  }
  g.PathClose();
  g.PathFill(c);
}

inline void up(iplug::igraphics::IGraphics& g, const iplug::igraphics::IColor& c, float cx, float cy, float r) {
  g.FillTriangle(c, cx - r, cy + r * 0.7f, cx + r, cy + r * 0.7f, cx, cy - r * 0.8f);
}
inline void down(iplug::igraphics::IGraphics& g, const iplug::igraphics::IColor& c, float cx, float cy, float r) {
  g.FillTriangle(c, cx - r, cy - r * 0.7f, cx + r, cy - r * 0.7f, cx, cy + r * 0.8f);
}
inline void right(iplug::igraphics::IGraphics& g, const iplug::igraphics::IColor& c, float cx, float cy, float r) {
  g.FillTriangle(c, cx - r * 0.7f, cy - r, cx - r * 0.7f, cy + r, cx + r * 0.8f, cy);
}

// the sort arrow behind a column's label (text: how the label is drawn, at the left edge of r)
inline void sortArrow(iplug::igraphics::IGraphics& g, const iplug::igraphics::IText& text, const char* label,
                      const iplug::igraphics::IRECT& r, bool ascending) {
  iplug::igraphics::IRECT m;
  g.MeasureText(text, label, m);
  const float q = text.mSize * 0.3f, x = r.L + m.W() + 3.f * q;
  if (x + q > r.R) return;
  if (ascending) up(g, text.mFGColor, x, r.MH(), q);
  else down(g, text.mFGColor, x, r.MH(), q);
}

}  // namespace marks
}  // namespace kernamp
