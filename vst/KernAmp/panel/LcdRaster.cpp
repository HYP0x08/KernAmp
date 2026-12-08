// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "LcdRaster.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

// A private copy of stb_truetype (the one NanoVG ships), static so it cannot clash with NanoVG's.
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

// generated at configure time from resources/fonts (see CMakeLists.txt): PixelOperator8, PixelOperator,
// PixelOperator-Bold, m5x7 -- in LcdRaster::Font order
extern const unsigned char* const kLcdFonts[4];

namespace kernamp {

namespace {

constexpr int kGrid[4] = {8, 16, 16, 16};   // design pixel grid (em size) of each font
stbtt_fontinfo g_fonts[4];
bool g_fontInit = false, g_fontOk = false;

bool fontsReady() {
  if (!g_fontInit) {
    g_fontInit = true;
    g_fontOk = true;
    for (int i = 0; i < 4; ++i)
      g_fontOk = g_fontOk && stbtt_InitFont(&g_fonts[i], kLcdFonts[i], stbtt_GetFontOffsetForIndex(kLcdFonts[i], 0)) != 0;
  }
  return g_fontOk;
}

// UTF-8 -> code points (invalid bytes become '?')
std::vector<int> decode(const std::string& s) {
  std::vector<int> out;
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = (unsigned char)s[i];
    int cp = '?', n = 1;
    if (c < 0x80) cp = c;
    else if ((c >> 5) == 6 && i + 1 < s.size()) { cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); n = 2; }
    else if ((c >> 4) == 14 && i + 2 < s.size()) { cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F); n = 3; }
    else if ((c >> 3) == 30 && i + 3 < s.size()) { n = 4; }
    out.push_back(cp);
    i += (size_t)n;
  }
  return out;
}

int advance(const stbtt_fontinfo& f, float sc, int cp, int next, int space = -1) {
  if (cp == ' ' && space >= 0) return space;
  int adv, lsb;
  stbtt_GetCodepointHMetrics(&f, cp, &adv, &lsb);
  float a = adv * sc;
  if (next) a += stbtt_GetCodepointKernAdvance(&f, cp, next) * sc;
  return (int)(a + 0.5f);   // pixel fonts advance in whole pixels
}

// small tab icons (one LCD pixel per character): the rig filter (an eye) and the sort order (arrows)
const char* const kEye[] = {"..#####..", ".#.....#.", "#...#...#", ".#.....#.", "..#####..", nullptr};
const char* const kSort[] = {".#.....", "###....", ".#...#.", ".#...#.", ".#...#.", "....###", ".....#.", nullptr};

}  // namespace

LcdRaster::LcdRaster() : m_px((size_t)kW * kH, 0) { m_fontOk = fontsReady(); }

void LcdRaster::clear() { std::fill(m_px.begin(), m_px.end(), 0); }

void LcdRaster::fill(int x, int y, int w, int h, uint8_t level) {
  for (int yy = std::max(0, y); yy < std::min(kH, y + h); ++yy)
    for (int xx = std::max(0, x); xx < std::min(kW, x + w); ++xx) m_px[(size_t)yy * kW + xx] = level;
}

void LcdRaster::frame(int x, int y, int w, int h, uint8_t level) {
  fill(x, y, w, 1, level);
  fill(x, y + h - 1, w, 1, level);
  fill(x, y, 1, h, level);
  fill(x + w - 1, y, 1, h, level);
}

void LcdRaster::hline(int x, int y, int w, uint8_t level) { fill(x, y, w, 1, level); }

int LcdRaster::textWidth(const std::string& utf8, Font f, int scale, int space) const {
  if (!m_fontOk) return 0;
  const stbtt_fontinfo& F = g_fonts[f];
  const float sc = stbtt_ScaleForMappingEmToPixels(&F, (float)kGrid[f]);
  const auto cps = decode(utf8);
  int w = 0;
  for (size_t i = 0; i < cps.size(); ++i) w += advance(F, sc, cps[i], i + 1 < cps.size() ? cps[i + 1] : 0, space);
  return w * scale;
}

void LcdRaster::fitText(const std::string& utf8, int x, int baseline, int w, Align a, uint8_t level) {
  const int space = textWidth(utf8, Narrow, 1) <= w ? -1 : 2;
  text(utf8, x, baseline, w, Narrow, 1, a, level, space);
}

void LcdRaster::text(const std::string& utf8, int x, int baseline, int w, Font f, int scale, Align a, uint8_t level, int space) {
  if (!m_fontOk || utf8.empty()) return;
  const stbtt_fontinfo& F = g_fonts[f];
  const float sc = stbtt_ScaleForMappingEmToPixels(&F, (float)kGrid[f]);
  const int tw = textWidth(utf8, f, scale, space);
  int pen = a == Left ? x : a == Centre ? x + (w - tw) / 2 : x + w - tw;
  int period = 0;   // > 0: the text repeats every `period` pixels (a looping marquee)
  if (tw > w && w > 0) {
    // Too long for its place: scroll it as an endless loop (owner's request 2026-11-19; before, it moved to
    // its end, held and jumped back). The text runs left at a steady pace and its start follows its end after
    // a gap, so it never jumps; each time the start reaches the left edge it holds briefly so it can be read
    // from the beginning. Whole pixels, so the screen only changes when the text has actually moved. All long
    // texts on the screen run on the same clock.
    m_scrolling = true;
    const double kHold = 1.2, kSpeed = 25.0;   // seconds, pixels per second
    const int gap = std::max(12 * scale, textWidth("    ", f, scale, space));
    period = tw + gap;
    const double cycle = kHold + period / kSpeed;
    const double t = std::fmod(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), cycle);
    const int off = t < kHold ? 0 : std::min(period - 1, (int)((t - kHold) * kSpeed));
    pen = x - off;
  }
  const auto cps = decode(utf8);
  std::vector<unsigned char> g;
  // one copy of the text at `start`; a looping marquee draws two (the second follows after the gap)
  auto draw = [&](int start) {
    int p = start;
    for (size_t i = 0; i < cps.size(); ++i) {
      int x0, y0, x1, y1;
      stbtt_GetCodepointBitmapBox(&F, cps[i], sc, sc, &x0, &y0, &x1, &y1);
      const int gw = x1 - x0, gh = y1 - y0;
      if (gw > 0 && gh > 0 && p + x1 * scale >= x && p + x0 * scale < x + w) {   // skip glyphs outside the clip
        g.assign((size_t)gw * gh, 0);
        stbtt_MakeCodepointBitmap(&F, g.data(), gw, gh, gw, sc, sc, cps[i]);
        // at its design grid a pixel font covers whole pixels: on/off; `scale` repeats each pixel
        for (int yy = 0; yy < gh; ++yy)
          for (int xx = 0; xx < gw; ++xx) {
            if (g[(size_t)yy * gw + xx] < 128) continue;
            for (int sy = 0; sy < scale; ++sy)
              for (int sx = 0; sx < scale; ++sx) {
                const int X = p + (x0 + xx) * scale + sx, Y = baseline + (y0 + yy) * scale + sy;
                if (X < x || X >= x + w || X < 0 || X >= kW || Y < 0 || Y >= kH) continue;
                m_px[(size_t)Y * kW + X] = level;
              }
          }
      }
      p += advance(F, sc, cps[i], i + 1 < cps.size() ? cps[i + 1] : 0, space) * scale;
    }
  };
  draw(pen);
  if (period > 0) draw(pen + period);
}

void LcdRaster::render(const LcdState& L) {
  m_scrolling = false;
  const uint32_t rev = m_rev;
  const std::vector<uint8_t> before = m_px;
  renderPage(L);
  // the value of the knob being turned: a framed box over the middle rows (soft-button tabs stay visible)
  if (L.popup && !L.dialog && !L.noFirmware && (L.mode == 2 || L.mode == 3)) {
    const uint8_t ink = 3, faint = 1, off = 0;
    const int x = 3, y = 17, w = kW - 6, h = 62;   // where a dialog goes: covers the page between tabs and knob labels
    fill(0, y - 1, kW, h + 2, off);
    frame(x, y, w, h, ink);
    frame(x + 1, y + 1, w - 2, h - 2, faint);
    text(L.popupLabel, x + 4, y + 20, w - 8, Bold, 1, Centre, ink);
    text(L.popupValue, x + 4, y + 50, w - 8, Normal, 2, Centre, ink);
    if (m_rev == rev && before != m_px) ++m_rev;
  }
}

void LcdRaster::renderPage(const LcdState& L) {
  std::vector<uint8_t> before = m_px;
  clear();
  const uint8_t ink = 3, grey = 2, faint = 1, off = 0;
  if (L.noFirmware || (!L.message.empty() && L.home)) {
    text(L.noFirmware ? std::string("Load your unpacked firmware to see the panel") : L.message, 4, 54, kW - 8, Normal, 1, Centre, ink);
    if (L.noFirmware) { if (before != m_px) ++m_rev; return; }
  }
  if (L.mode == 0) { if (before != m_px) ++m_rev; return; }   // off: screen dark
  if (L.mode == 1) {   // tuner: note name, cents scale with a needle, frequency
    if (L.tunerValid) {
      const bool inTune = std::fabs(L.tunerCents) < 3.f;
      if (inTune) fill(150, 4, 116, 46, ink);
      const uint8_t c = inTune ? off : ink;
      text(L.tunerNote, 150, 44, 104, Bold, 3, Centre, c);
      text(std::to_string(L.tunerOctave), 248, 44, 16, Normal, 1, Left, c);
      char hz[32];
      std::snprintf(hz, sizeof hz, "%.1f Hz", L.tunerHz);
      text(hz, 300, 20, 112, Small, 1, Right, grey);
      char ct[16];
      std::snprintf(ct, sizeof ct, "%+.0f", L.tunerCents);
      text(ct, 4, 20, 100, Small, 1, Left, grey);
    } else {
      text("- - -", 150, 44, 116, Bold, 2, Centre, faint);
    }
    // scale: -50 .. +50 cents across x 28..388, a tick every 10 cents
    const int x0 = 28, x1 = 388, yb = 78;
    hline(x0, yb, x1 - x0 + 1, ink);
    for (int k = 0; k <= 10; ++k) {
      const int x = x0 + (x1 - x0) * k / 10;
      fill(x, yb - (k == 5 ? 10 : 4), 1, k == 5 ? 10 : 4, ink);
    }
    if (L.tunerValid) {
      const float c = std::max(-50.f, std::min(50.f, L.tunerCents));
      const int x = x0 + (int)std::lround((c + 50.f) / 100.f * (x1 - x0));
      fill(x - 2, yb - 16, 5, 22, ink);
    }
    text("-50", x0 - 12, 93, 30, Small, 1, Left, grey);
    text("+50", x1 - 18, 93, 30, Small, 1, Right, grey);
    if (before != m_px) ++m_rev;
    return;
  }
  if ((L.mode == 4 && !L.profiling) || (L.mode == 3 && !L.perfValid)) {
    text(L.message, 4, 54, kW - 8, Normal, 1, Centre, ink);
    if (before != m_px) ++m_rev;
    return;
  }
  if (L.mode == 3 && L.home && !L.dialog) {   // performance: name, five slots, the active one inverted
    fitText("PERFORMANCE", 4, 10, 120, Left, grey);
    fitText(std::to_string(L.perfNumber) + " / " + std::to_string(L.perfCount), kW - 124, 10, 120, Right, grey);
    frame(3, 14, kW - 6, 32, faint);
    fill(3, 44, kW - 6, 2, ink);
    text(L.perfName, 5, 39, kW - 10, Normal, 2, Centre, ink);
    const int w = (kW - 6 - 4 * 3) / 5;
    for (int i = 0; i < 5; ++i) {
      const int x = 3 + i * (w + 3), y = 50, h = 45;
      const bool on = L.perfActive == i, empty = L.perfSlotEmpty[(size_t)i];
      if (on) fill(x, y, w, h, ink);
      else frame(x, y, w, h, empty ? faint : grey);
      const uint8_t c = on ? off : empty ? faint : ink;
      fitText(std::to_string(i + 1), x + 3, y + 9, 12, Left, c);
      // the slot name on up to two lines, split at a space near the middle
      const std::string& n = empty ? std::string("-") : L.perfSlot[(size_t)i];
      std::string a = n, b;
      if (textWidth(n, Narrow, 1) > w - 4) {
        size_t cut = std::string::npos;
        for (size_t k = 0; k < n.size(); ++k)
          if (n[k] == ' ' && (cut == std::string::npos || std::abs((int)k - (int)n.size() / 2) < std::abs((int)cut - (int)n.size() / 2))) cut = k;
        if (cut != std::string::npos) { a = n.substr(0, cut); b = n.substr(cut + 1); }
      }
      fitText(a, x + 2, b.empty() ? y + 31 : y + 25, w - 4, Centre, c);
      if (!b.empty()) fitText(b, x + 2, y + 38, w - 4, Centre, c);
    }
    if (before != m_px) ++m_rev;
    return;
  }
  // Layout and grey levels follow the device's screen: a light screen, dark ink, framed boxes.
  // row 0: four soft-button tabs, one per soft button (104 px pitch) -- a thin frame closed by a dark
  // bracket at the bottom; an active tab is filled
  for (int i = 0; i < 4; ++i) {
    if (L.softButton[(size_t)i].empty()) continue;
    const int x = 104 * i + 4, w = 96;
    const bool on = L.softButtonOn[(size_t)i];
    if (on) {
      fill(x, 1, w, 13, ink);
    } else {
      frame(x, 1, w, 13, faint);
      hline(x, 13, w, ink);
      fill(x, 8, 1, 6, ink);
      fill(x + w - 1, 8, 1, 6, ink);
    }
    const uint8_t fg = on ? off : ink;
    int tx = x + 2;
    if (const char* const* icon = L.softIcon[(size_t)i] == 1 ? kEye : L.softIcon[(size_t)i] == 2 ? kSort : nullptr) {
      for (int r = 0; icon[r]; ++r)
        for (int c = 0; icon[r][c]; ++c)
          if (icon[r][c] == '#') fill(x + 3 + c, 4 + r, 1, 1, fg);
      tx = x + 13;
    }
    fitText(L.softButton[(size_t)i], tx, 11, x + w - 1 - tx, Centre, fg);
  }
  if (L.dialog) {
    // a question or notice: framed box with the title, the text under it
    frame(3, 17, kW - 6, 62, ink);
    frame(4, 18, kW - 8, 60, faint);
    text(L.dialogTitle, 8, 44, kW - 16, Normal, 2, Centre, ink);
    text(L.dialogText, 8, 66, kW - 16, Bold, 1, Centre, ink);
  } else if (L.profiling) {
    // PROFILER: state in a framed box (side note at its right end), then the explanation / result text,
    // word-wrapped onto the rest of the screen
    frame(3, 17, kW - 6, 30, faint);
    fill(3, 45, kW - 6, 2, ink);
    const int infoW = L.profInfo.empty() ? 0 : std::min(160, textWidth(L.profInfo, Bold, 1) + 8);
    text(L.profTitle, 8, 40, kW - 16 - infoW, Normal, 2, Left, ink);
    if (infoW) text(L.profInfo, kW - 8 - infoW, 36, infoW, Bold, 1, Right, grey);
    std::vector<std::string> lines;
    {
      std::string para;
      auto flush = [&](const std::string& p) {   // greedy word wrap of one paragraph
        std::string line, word;
        auto put = [&]() {
          if (word.empty()) return;
          const std::string t = line.empty() ? word : line + " " + word;
          if (!line.empty() && textWidth(t, Bold, 1) > kW - 12) { lines.push_back(line); line = word; }
          else line = t;
          word.clear();
        };
        for (char c : p) { if (c == ' ') put(); else word += c; }
        put();
        if (!line.empty()) lines.push_back(line);
      };
      for (char c : L.profText) { if (c == '\r' || c == '\n') { flush(para); para.clear(); } else para += c; }
      flush(para);
    }
    for (size_t k = 0; k < lines.size() && k < 4; ++k) text(lines[k], 6, 60 + 11 * (int)k, kW - 12, Bold, 1, Centre, ink);
  } else if (L.home) {
    // row 1: the signal chain A B C D | amp | X MOD DLY REV, boxes joined by short dashes
    const int wSlot = 30, gap = 7, wAmp = kW - 8 * wSlot - 10 * gap, y = 17, h = 13;
    int x = 0;
    for (int i = 0; i <= 9; ++i) {
      hline(x + 2, y + h / 2, 3, grey);   // dash before each box and after the last
      x += gap;
      if (i == 9) break;
      const int w = i == 4 ? wAmp : wSlot;
      const std::string& tag = L.chainTag[(size_t)i];
      if (i == 4) {   // the amplifier: an outlined box with the amp's name
        frame(x, y, w, h, grey);
        fitText(tag, x + 2, y + 10, w - 4, Centre, L.chainOn[(size_t)i] ? ink : grey);
      } else if (L.chainOn[(size_t)i]) {
        fill(x, y, w, h, ink);
        fitText(tag, x + 1, y + 10, w - 2, Centre, off);
      } else if (L.chainEmpty[(size_t)i]) {
        fill(x, y, w, h, grey);
        frame(x + 1, y + 1, w - 2, h - 2, faint);
        fitText(tag, x + 1, y + 10, w - 2, Centre, ink);
      } else {        // an effect that is switched off
        frame(x, y, w, h, grey);
        fitText(tag, x + 1, y + 10, w - 2, Centre, grey);
      }
      if (L.chainLocked[(size_t)i]) {   // locked: a small notch in the box's top-right corner
        const uint8_t c = L.chainOn[(size_t)i] && i != 4 ? off : ink;
        for (int k = 0; k < 4; ++k) fill(x + w - 4 + k, y + k, 4 - k, 1, c);
      }
      x += w;
    }
    // rig name, centred in a framed box with a heavy rule underneath; author / date box beside it
    frame(3, 33, 295, 31, faint);
    fill(3, 62, 295, 2, ink);
    text(L.title, 5, 56, 291, Normal, 2, Centre, ink);
    if (L.edited) fill(289, 36, 5, 5, ink);   // changed since loaded / stored
    if (!L.info1.empty() || !L.info2.empty()) {
      fill(302, 33, kW - 304, 31, ink);
      text(L.info1, 305, 46, kW - 309, Bold, 1, Left, off);
      const Font f2 = textWidth(L.info2, Normal, 1) <= kW - 309 ? Normal : Small;
      text(L.info2, 305, 59, kW - 309, f2, 1, Left, off);
    }
    hline(0, 68, kW, faint);
    for (int i = 0; i < 4; ++i) text(L.knobLabel[(size_t)i], 104 * i, 87, 104, Bold, 1, Centre, ink);
  } else {
    // edit page: the module / effect name centred in the framed box, page n/m at its right end,
    // then the four soft-knob parameters (label over value)
    frame(3, 17, kW - 6, 30, faint);
    fill(3, 45, kW - 6, 2, ink);
    text(L.title, 40, 40, kW - 80, Normal, 2, Centre, ink);
    text(L.subtitle, kW - 44, 40, 38, Small, 1, Right, grey);
    if (L.locked) {   // padlock: shackle + body, left of the title box's end
      const int lx = kW - 52, ly = 22;
      frame(lx + 1, ly, 5, 5, ink);
      fill(lx, ly + 4, 7, 6, ink);
      fill(lx + 3, ly + 6, 1, 2, off);
    }
    for (int i = 0; i < 4; ++i) {
      text(L.knobLabel[(size_t)i], 104 * i + 1, 63, 102, Bold, 1, Centre, ink);
      // a value too wide for its cell at double size (e.g. "A=  <440.0>") is drawn at single size
      const std::string& kv = L.knobValue[(size_t)i];
      if (textWidth(kv, Small, 2) <= 102) text(kv, 104 * i + 1, 91, 102, Small, 2, Centre, ink);
      else text(kv, 104 * i + 1, 89, 102, Bold, 1, Centre, ink);
    }
  }
  if (before != m_px) ++m_rev;
}

}  // namespace kernamp
