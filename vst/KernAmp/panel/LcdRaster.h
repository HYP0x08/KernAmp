// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// LcdRaster: the panel LCD as a real framebuffer -- 416 x 96 pixels, 4 grey levels, like the device's
// display -- rendered from LcdState. Text is rasterised at the LCD's own pixel sizes and thresholded,
// so glyphs are made of whole pixels the way they are on the hardware. The drawing control turns the
// framebuffer into visible dots. A framebuffer from an emulated ARM could later be shown the same way.
#pragma once

#include "PanelModel.h"

#include <cstdint>
#include <string>
#include <vector>

namespace kernamp {

class LcdRaster {
 public:
  static constexpr int kW = 416, kH = 96;
  enum Align { Left, Centre, Right };
  // Pixel fonts, drawn at their design grids so every glyph pixel is one LCD pixel
  // 8 px grid / 16 px grid / 16 px grid bold / narrow 5x7 glyphs (16 px grid)
  enum Font { Small = 0, Normal = 1, Bold = 2, Narrow = 3 };

  LcdRaster();
  void render(const LcdState& lcd);                 // whole screen from the panel state
  const uint8_t* pixels() const { return m_px.data(); }   // kW * kH, levels 0 (off) .. 3 (full)
  uint32_t revision() const { return m_rev; }       // changes whenever the pixels change
  // true if the last render had text too long for its place: it scrolls (marquee, as on the device), so the
  // screen must be redrawn regularly while this holds
  bool scrolling() const { return m_scrolling; }

  // primitives (also used by render)
  void clear();
  void fill(int x, int y, int w, int h, uint8_t level);
  void frame(int x, int y, int w, int h, uint8_t level);
  void hline(int x, int y, int w, uint8_t level);
  // `scale`: whole multiples of the font's grid (1 = 8 / 16 px); text is clipped to [x, x+w). Text wider than
  // `w` scrolls in an endless loop: left-aligned, it holds, then runs left with its start following its end
  // after a gap, and holds again when the start is back at the left edge.
  // `space`: advance of a space in pixels, -1 = the font's own
  void text(const std::string& utf8, int x, int baseline, int w, Font f, int scale, Align a, uint8_t level, int space = -1);
  int textWidth(const std::string& utf8, Font f, int scale, int space = -1) const;
  // narrow text that tightens its spaces when it would not fit `w` (the tabs and chain boxes are small)
  void fitText(const std::string& utf8, int x, int baseline, int w, Align a, uint8_t level);

 private:
  void renderPage(const LcdState& lcd);             // everything but the knob value popup
  std::vector<uint8_t> m_px;
  uint32_t m_rev = 0;
  bool m_fontOk = false;
  bool m_scrolling = false;
};

}  // namespace kernamp
