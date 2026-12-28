// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Panel art is drawn here from geometry tables in a 1400 x 392 design space. The printed panel labels
// ("NOISE GATE", "STOMPS", ...) name the physical controls; everything the LCD and LEDs show comes from
// PanelState, i.e. from the user's firmware resources and rig (see PanelModel / FirmwareUi).
#include "RackPanel.h"
#include "PanelArt.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

namespace {

// silkscreen print: a slightly warm white
const IColor kPrint(255, 236, 237, 238);

// ---- geometry, measured from a front-panel photograph of the rack unit -----------------------------
// (photo panel scaled to the 1400 x 392 design space; key boxes by connected-component detection, knob
// and LED centres read off a 10-unit grid). Label `ly` is the top of a 16-unit text box (= centre - 6).

// The LCD: 416 x 96 pixels (the device's resolution) in a 330-unit wide window. On the device each soft
// key sits right above its soft-button tab (centred at pixel 104 * i + 52), so the soft keys below are
// derived from this and cannot drift apart. 528 / 330 is a compromise between the photo's key centres
// (569.5 / 651.5 / 733 / 814.5) and its LCD label centres (~570 / 652 / 735 / 817): keys and tabs land
// at 569.25 / 651.75 / 734.25 / 816.75.
constexpr float kLcdX = 528, kLcdY = 202, kLcdW = 330;
constexpr float softKeyX(int i) { return kLcdX + (104.f * i + 52.f) * kLcdW / 416.f; }

// Every knob on the device is an endless rotary encoder (no end stops; the value lives in the unit and
// shows on the LCD / the GAIN LED ring). `detent`: steps one item per click (TYPE, BROWSE); the others
// change their parameter continuously.
const RackPanel::KnobDef kKnobs[(int)RackKnob::Count] = {
    {330, 140, 54, 11, false, false, "NOISE GATE", 11.5f, nullptr, 0, 0},
    {1050, 140, 54, 11, false, false, "MASTER VOLUME", 11.5f, nullptr, 0, 0},
    {482.5f, 166, 37, 0, false, true, nullptr, 0, "TYPE", 519, 136.5f},
    {898.5f, 166, 38, 0, false, true, nullptr, 0, "BROWSE", 853.5f, 136.5f},
    {332.5f, 327.5f, 52, 0, true, false, nullptr, 0, "GAIN", 337.5f, 260},
    {1051, 327.5f, 55, 11, false, false, nullptr, 0, "VOLUME", 1046.5f, 259},
    {1196.5f, 60, 38, 9, false, false, "FEEDBACK", 10.f, nullptr, 0, 0},
    {1288, 60, 38, 9, false, false, "MIX", 10.f, nullptr, 0, 0},
    {1196.5f, 136.5f, 38, 9, false, false, "TIME", 10.f, nullptr, 0, 0},
    {1288, 136.5f, 38, 9, false, false, "MIX", 10.f, nullptr, 0, 0},
    {523.5f, 355, 57, 0, true, false, nullptr, 0, nullptr, 0, 0},
    {633.5f, 355, 57, 0, true, false, nullptr, 0, nullptr, 0, 0},
    {747.5f, 355.5f, 57, 0, true, false, nullptr, 0, nullptr, 0, 0},
    {860, 355, 57, 0, true, false, nullptr, 0, nullptr, 0, 0},
};

// cx, top, w, h; `onKey`: the group keys carry their label on the key face
struct ButtonDef { float cx, y, w, h; const char* label; float ly; bool greenKey; bool onKey = false; };
const ButtonDef kButtons[(int)RackButton::Count] = {
    {324.5f, 64, 30, 20, "INPUT", 19, false},
    {417.5f, 65, 20, 19, "A", 19, false}, {464, 54, 21, 19, "B", 9, false},
    {511, 54, 21, 19, "C", 9, false}, {557.5f, 65, 20, 19, "D", 19, false},
    {487, 84, 44, 40, "STOMPS", 88, true, true},
    {642.5f, 64, 30, 20, "AMPLIFIER", 31.5f, false}, {692.4f, 53, 30, 21, "EQ", 19, false},
    {741.5f, 64, 30, 20, "CABINET", 31.5f, false}, {692, 84, 44, 40, "STACK", 87, true, true},
    {826.5f, 65, 20, 19, "X", 19, false}, {873, 53, 21, 21, "MOD", 8, false},
    {919.5f, 53, 30, 21, "DELAY", 8, false}, {966.3f, 64, 30, 20, "REVERB", 30, false},
    {894, 84, 44, 40, "EFFECTS", 88, true, true}, {1061, 64, 29, 20, "OUTPUT", 18, false},
    {softKeyX(0), 155, 20, 19, nullptr, 0, false}, {softKeyX(1), 155, 20, 19, nullptr, 0, false},
    {softKeyX(2), 155, 20, 19, nullptr, 0, false}, {softKeyX(3), 155, 20, 19, nullptr, 0, false},
    {292.2f, 209, 29, 19, "SYSTEM", 191.5f, false}, {337.6f, 209, 29, 19, "RIG", 191.5f, false},
    {382.9f, 209, 29, 19, "QUICK", 191.5f, false}, {470.3f, 209, 29, 19, "STORE", 191.5f, false},
    {426.7f, 258, 29, 19, "UNDO", 240, false}, {470, 258, 29, 19, "REDO", 240, false},
    {913.7f, 209, 29, 19, "EXIT", 190, false}, {1003.2f, 209, 28, 19, "ON/OFF", 190, false},
    {1045, 209, 28, 19, "LOCK", 190, false}, {1088.5f, 209, 28, 19, "COPY", 190, false},
    {1132.3f, 209, 28, 19, "PASTE", 190, false},
    {913.8f, 258, 29, 19, nullptr, 0, false}, {957.3f, 258, 28, 19, nullptr, 0, false},
    {1281, 233, 31, 18, "TAP", 213, false},
    {1168, 277, 22, 22, nullptr, 0, false}, {1167.5f, 346, 21, 21, nullptr, 0, false},
    {1131.1f, 311.5f, 21, 21, nullptr, 0, false}, {1204, 311.5f, 21, 21, nullptr, 0, false},
};

// Module LED positions (design space) for the modules that have one on this panel.
struct LedDef { Module m; float cx, cy; };
const LedDef kLeds[] = {
    {Module::Input, 324, 37.5f}, {Module::StompA, 419, 38.5f}, {Module::StompB, 465, 27.5f}, {Module::StompC, 511.5f, 27.5f},
    {Module::StompD, 559, 38.5f}, {Module::X, 826.5f, 37.5f}, {Module::Mod, 873.5f, 27.5f}, {Module::Delay, 911.5f, 27.5f},
    {Module::Reverb, 928.5f, 27.5f}, {Module::Output, 1061.5f, 38.5f},
};

// Mode selector: a scale arc around the knob with a mark per position (angle from 12 o'clock,
// clockwise), the label next to it.
struct ModeDef { const char* label; float lx, ly, angle; };
const ModeDef kModes[5] = {
    {"", 120, 52.5f, -30}, {"TUNER", 155, 46, 0}, {"BROWSER", 207.5f, 55, 30}, {"PERFORM", 233.5f, 82, 60},
    {"PROFILER", 243.5f, 117, 90}};
const float kModeCx = 155.6f, kModeCy = 116.3f, kModeArcR = 53, kModeR = 36;

constexpr float kPi = 3.14159265358979f;
const float kJackPhones[2] = {158, 324}, kJackInput[2] = {1280, 321.5f};

IColor rgbColor(uint32_t rgb) { return IColor(255, (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

// One hue for every green on the panel (owner's request 2026-11-19): the print, the DELAY / REVERB fields,
// the RIG cross, the emblem and the LED rings were measured off photos one by one and ended up between hue
// 132 (the ring LEDs, a yellower green) and 162, the DELAY / REVERB fields and the RIG cross almost grey.
// Each now keeps its lightness, on this hue.
constexpr float kGreenHue = 156.f;

}  // namespace

namespace art {

uint32_t green(float sat, float light) {   // HSL, hue kGreenHue
  const float c = (1.f - std::fabs(2.f * light - 1.f)) * sat, hp = kGreenHue / 60.f;
  const float x = c * (1.f - std::fabs(std::fmod(hp, 2.f) - 1.f)), m = light - c / 2;
  float r = 0, g = 0, b = 0;
  if (hp < 1) { r = c; g = x; } else if (hp < 2) { r = x; g = c; } else if (hp < 3) { g = c; b = x; }
  else if (hp < 4) { g = x; b = c; } else if (hp < 5) { r = x; b = c; } else { r = c; b = x; }
  auto u8 = [](float v) { return (uint32_t)std::lround(std::max(0.f, std::min(1.f, v)) * 255.f); };
  return u8(r + m) << 16 | u8(g + m) << 8 | u8(b + m);
}

// PWM-dimmed lights (owner's request 2026-11-19: "the lights and the LCD flicker a little, like PWM
// dimming, so it feels like hardware"). Each light group (ring / module LEDs, key backlights, LCD
// backlight) runs on its own PWM, which a camera / the eye sees as a slow beat plus a little jitter;
// `k` is the brightness factor, 1 - depth .. 1. KERNAMP_NO_FLICKER=1 turns it off.
bool flickerOn() {
  static const bool on = [] { const char* e = std::getenv("KERNAMP_NO_FLICKER"); return !(e && *e && *e != '0'); }();
  return on;
}
float pwm(int group, int idx) {
  if (!flickerOn()) return 1.f;
  static const auto t0 = std::chrono::steady_clock::now();
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  static const float beat[3] = {7.3f, 5.1f, 3.7f}, depth[3] = {0.16f, 0.12f, 0.08f};
  const float ph = 0.37f * (float)idx;
  const float w = 0.5f + 0.5f * (float)std::sin(2 * kPi * beat[group] * t + ph);
  uint32_t h = (uint32_t)(t * 30.0) * 2654435761u ^ (uint32_t)(group * 97 + idx) * 40503u;   // jitter, 30 per second
  h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
  const float j = (h & 1023) / 1023.f;
  return 1.f - depth[group] * (0.65f * w * w + 0.35f * j);
}

}  // namespace art

using namespace art;

RackPanel::RackPanel(const IRECT& bounds, RackHost* host) : IControl(bounds), mHost(host) {
  mKnobs = kKnobs;
  mLcdX = kLcdX; mLcdY = kLcdY; mLcdW = kLcdW;
  mDblAsSingleClick = true;   // PAGE / RIG keys are pressed quickly in succession
}

void RackPanel::Draw(IGraphics& g) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  UseContext(vg);
  DrawPanel(g);
  DrawLcd(g);
  for (int b = 0; b < (int)RackButton::Count; ++b) mLight[(size_t)b] = mHost->ButtonLight((RackButton)b);
  for (int b = 0; b < (int)RackButton::Count; ++b) DrawButton(g, b);
  for (int k = 0; k < (int)RackKnob::Count; ++k) DrawKnob(g, k);
}

void RackPanel::UseContext(void* vg) {
  if (vg != mVg) { mVg = vg; mLcdImg = -1; mGrainImg = -1; mLcdRev = 0xFFFFFFFF; }
}

void RackPanel::DrawArcText(IGraphics& g, const char* text, float cx, float cy, float r, float size) {
  // Lay the glyphs out along an arc over the knob, centred at 12 o'clock.
  const IText base(size * S(), kPrint, nullptr, EAlign::Center, EVAlign::Middle);
  const size_t n = strlen(text);
  std::vector<float> w(n);
  float total = 0;
  for (size_t i = 0; i < n; ++i) {
    char ch[2] = {text[i], 0};
    IRECT rb;
    w[i] = text[i] == ' ' ? size * S() * 0.45f : g.MeasureText(base, ch, rb) * 1.12f;   // a lone space measures 0
    total += w[i];
  }
  float a = -total / (2 * r * S());
  for (size_t i = 0; i < n; ++i) {
    const float mid = a + w[i] / (2 * r * S());
    char ch[2] = {text[i], 0};
    IText t = base;
    t.mAngle = mid * 180.f / kPi;
    for (float o : {-0.3f, 0.3f, 0.f}) {   // faux bold: offset along the tangent
      const float px = X(cx) + r * S() * std::sin(mid) + o * S() * std::cos(mid), py = Y(cy) - r * S() * std::cos(mid) + o * S() * std::sin(mid);
      g.DrawText(t, ch, IRECT(px - 8 * S(), py - 8 * S(), px + 8 * S(), py + 8 * S()));
    }
    a += w[i] / (r * S());
  }
}

namespace art {

NVGcolor rgba(uint32_t rgb, float a) {
  return nvgRGBAf(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a);
}

// soft drop shadow under a rounded rect (NanoVG box gradient)
void shadow(NVGcontext* vg, float x, float y, float w, float h, float r, float blur, float dy, float alpha) {
  NVGpaint p = nvgBoxGradient(vg, x, y + dy, w, h, r, blur, nvgRGBAf(0, 0, 0, alpha), nvgRGBAf(0, 0, 0, 0));
  nvgBeginPath(vg);
  nvgRect(vg, x - blur * 2, y - blur * 2 + dy, w + blur * 4, h + blur * 4);
  nvgFillPaint(vg, p);
  nvgFill(vg);
}

void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGpaint p) {
  nvgBeginPath(vg);
  nvgRoundedRect(vg, x, y, w, h, r);
  nvgFillPaint(vg, p);
  nvgFill(vg);
}

void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor c) {
  nvgBeginPath(vg);
  nvgRoundedRect(vg, x, y, w, h, r);
  nvgFillColor(vg, c);
  nvgFill(vg);
}

// an LED: a small domed lens. Off it is milky grey (the photo shows the unlit domes clearly against
// the green print), lit it takes the module colour with a white-hot core and a soft bloom.
void led(NVGcontext* vg, float cx, float cy, float r, bool on, uint32_t rgb, float k) {
  if (on) {   // k: PWM brightness (pwm())
    NVGpaint glow = nvgRadialGradient(vg, cx, cy, r * 0.6f, r * 3.2f, rgba(rgb, 0.5f * k * k), rgba(rgb, 0.f));
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r * 3.2f); nvgFillPaint(vg, glow); nvgFill(vg);
    const NVGcolor base = nvgLerpRGBA(nvgLerpRGBA(rgba(rgb), nvgRGBf(0, 0, 0), 0.45f), rgba(rgb), k);
    const NVGcolor hot = nvgLerpRGBA(base, nvgRGBf(1, 1, 1), 0.6f * k);
    NVGpaint lens = nvgRadialGradient(vg, cx - r * 0.15f, cy - r * 0.2f, 0, r * 1.05f, hot, base);
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r); nvgFillPaint(vg, lens); nvgFill(vg);
  } else {
    NVGpaint lens = nvgRadialGradient(vg, cx - r * 0.25f, cy - r * 0.3f, 0, r * 1.15f, nvgRGBf(0.66f, 0.68f, 0.67f), nvgRGBf(0.30f, 0.31f, 0.31f));
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r); nvgFillPaint(vg, lens); nvgFill(vg);
  }
  nvgBeginPath(vg); nvgCircle(vg, cx, cy, r);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.75f)); nvgStrokeWidth(vg, r * 0.2f); nvgStroke(vg);
  nvgBeginPath(vg); nvgEllipse(vg, cx - r * 0.28f, cy - r * 0.36f, r * 0.32f, r * 0.2f);
  nvgFillColor(vg, nvgRGBAf(1, 1, 1, on ? 0.6f : 0.45f)); nvgFill(vg);
}

// The panel print is a heavy geometric sans; only Roboto Regular is loaded, so bold is faked by
// drawing the text three times with a small horizontal offset.
void boldText(IGraphics& g, const IText& t, const char* s, const IRECT& r, float off) {
  g.DrawText(t, s, r.GetTranslated(-off, 0));
  g.DrawText(t, s, r.GetTranslated(off, 0));
  g.DrawText(t, s, r);
}

}  // namespace art

void RackPanel::DrawPanel(IGraphics& g) {
  NVGcontext* vg = (NVGcontext*)mVg;
  const float s = S();
  auto rx = [&](float v) { return X(v); };
  auto ry = [&](float v) { return Y(v); };
  auto L = [&](float v) { return v * s; };

  // powder-coat texture, made once: fine isotropic speckle (the faceplate is matte, not brushed)
  if (mGrainImg < 0) {
    const int W = 256, H = 256;
    std::vector<uint8_t> px((size_t)W * H * 4);
    uint32_t seed = 0x1234567u;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.f; };
    for (size_t i = 0; i < (size_t)W * H; ++i) {
      const float v = rnd();
      uint8_t* q = &px[i * 4];
      q[0] = q[1] = q[2] = v > 0.5f ? 255 : 0;
      q[3] = (uint8_t)(std::fabs(v - 0.5f) * 2 * 22.f);
    }
    mGrainImg = nvgCreateImageRGBA(vg, W, H, NVG_IMAGE_REPEATX | NVG_IMAGE_REPEATY | NVG_IMAGE_NEAREST, px.data());
  }
  auto texture = [&](float alpha) {
    nvgBeginPath(vg);
    nvgRoundedRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), L(5));
    nvgFillPaint(vg, nvgImagePattern(vg, rx(0), ry(0), L(128), L(128), 0, mGrainImg, alpha));
    nvgFill(vg);
  };
  // closed polygon in design units with rounded corners
  struct Pt { float x, y; };
  auto poly = [&](std::initializer_list<Pt> pts, float rad) {
    const std::vector<Pt> p(pts);
    const size_t n = p.size();
    nvgBeginPath(vg);
    nvgMoveTo(vg, rx((p[n - 1].x + p[0].x) / 2), ry((p[n - 1].y + p[0].y) / 2));
    for (size_t i = 0; i < n; ++i) {
      const Pt& c = p[i]; const Pt& nx = p[(i + 1) % n];
      nvgArcTo(vg, rx(c.x), ry(c.y), rx(nx.x), ry(nx.y), L(rad));
    }
    nvgClosePath(vg);
  };
  auto fillCol = [&](uint32_t rgb) { nvgFillColor(vg, rgba(rgb)); nvgFill(vg); };
  auto hgrad = [&](float x0, float x1, uint32_t a, uint32_t b) { nvgFillPaint(vg, nvgLinearGradient(vg, rx(x0), 0, rx(x1), 0, rgba(a), rgba(b))); nvgFill(vg); };
  const uint32_t kInk = 0x070808;   // the black print

  // ---- faceplate: matte dark-grey powder coat, lit from the upper left
  fillRR(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), L(5), nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, rgba(0x3A3B3D), rgba(0x2A2B2C)));
  nvgBeginPath(vg); nvgRoundedRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), L(5));
  nvgFillPaint(vg, nvgRadialGradient(vg, rx(120), ry(40), L(40), L(520), nvgRGBAf(1, 1, 1, 0.06f), nvgRGBAf(1, 1, 1, 0)));
  nvgFill(vg);
  texture(1.f);
  nvgBeginPath(vg);
  nvgRoundedRect(vg, mRECT.L + 0.5f, mRECT.T + 0.5f, mRECT.W() - 1, mRECT.H() - 1, L(5));
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, nvgRGBAf(1, 1, 1, 0.14f), nvgRGBAf(0, 0, 0, 0.6f)));
  nvgStrokeWidth(vg, 1.5f);
  nvgStroke(vg);

  // rack ears: plain oblong slots punched through the panel
  for (float ex : {11.f, 1362.f})
    for (float ey : {101.f, 271.f}) {
      fillRR(vg, rx(ex), ry(ey), L(28), L(19), L(9.5f), rgba(0x060607));
      fillRR(vg, rx(ex), ry(ey), L(28), L(19), L(9.5f), nvgBoxGradient(vg, rx(ex), ry(ey) + L(2.5f), L(28), L(19), L(9.5f), L(4), nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.9f)));
      nvgBeginPath(vg); nvgRoundedRect(vg, rx(ex) + 0.5f, ry(ey) + 0.5f, L(28) - 1, L(19) - 1, L(9.5f));
      nvgStrokePaint(vg, nvgLinearGradient(vg, 0, ry(ey), 0, ry(ey + 19), nvgRGBAf(0, 0, 0, 0.5f), nvgRGBAf(1, 1, 1, 0.16f)));
      nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    }

  // ---- the printed fields (flat silkscreen, measured off the photo) ----------------------------------
  // Green wedge behind the LCD: only its two slivers beside the bezel show.
  poly({{494, 194}, {891, 194}, {868, 232}, {520, 232}}, 2);   // top hidden by the bezel
  fillCol(green(0.35f, 0.20f));
  // The big black field: a trapezoid (sides leaning in towards the bottom) with a notch cut up into
  // its lower edge, where the TYPE knob, the soft keys and BROWSE sit on bare panel.
  poly({{266, 4}, {1120, 4}, {1101, 180}, {959, 180}, {927, 131}, {456, 131}, {424, 180}, {290, 180}}, 4);
  fillCol(kInk);
  // Green module print, upper band (labels, LEDs) and lower band (group key). Between them the black
  // field shows as a band that jogs up around the raised keys (B/C, EQ, MOD/DELAY); the lower band's
  // inner corners follow the notch at a constant 5-unit black margin. STOMPS and STACK are one green
  // shading darker to the right; EFFECTS is a lighter, greyer green.
  struct Jog { float a, b; };
  const Jog jogs[3] = {{446, 530}, {670, 716}, {855, 943}};
  auto upperBand = [&]() {
    poly({{373, 10}, {1012, 10}, {1001, 53},
          {jogs[2].b + 8, 53}, {jogs[2].b, 46}, {jogs[2].a, 46}, {jogs[2].a - 8, 53},
          {jogs[1].b + 8, 53}, {jogs[1].b, 46}, {jogs[1].a, 46}, {jogs[1].a - 8, 53},
          {jogs[0].b + 8, 53}, {jogs[0].b, 46}, {jogs[0].a, 46}, {jogs[0].a - 8, 53},
          {379, 53}}, 2.5f);
  };
  auto lowerBand = [&]() {
    poly({{387, 88}, {jogs[0].a - 8, 88}, {jogs[0].a, 81}, {jogs[0].b, 81}, {jogs[0].b + 8, 88},
          {jogs[1].a - 8, 88}, {jogs[1].a, 81}, {jogs[1].b, 81}, {jogs[1].b + 8, 88},
          {jogs[2].a - 8, 88}, {jogs[2].a, 81}, {jogs[2].b, 81}, {jogs[2].b + 8, 88},
          {1001, 88}, {991, 176}, {965, 176}, {932, 126}, {451, 126}, {419, 176}, {403, 176}}, 2.5f);
  };
  nvgSave(vg);
  nvgScissor(vg, rx(360), ry(0), L(792 - 360), L(200));
  upperBand(); hgrad(380, 790, green(0.34f, 0.23f), green(0.32f, 0.15f));
  lowerBand(); hgrad(380, 790, green(0.35f, 0.22f), green(0.32f, 0.15f));
  nvgResetScissor(vg);
  nvgScissor(vg, rx(792), ry(0), L(1020 - 792), L(200));
  upperBand(); hgrad(792, 1010, green(0.28f, 0.29f), green(0.28f, 0.27f));
  lowerBand(); hgrad(792, 1010, green(0.28f, 0.30f), green(0.28f, 0.28f));
  nvgRestore(vg);
  for (float sx : {592.f, 792.f}) { nvgBeginPath(vg); nvgRect(vg, rx(sx - 1.2f), ry(8), L(2.4f), L(122)); fillCol(kInk); }

  // black strips under the key rows, the TAP box, and the soft-knob field (joined to the UNDO/REDO and
  // PAGE strips) with its green inlay
  poly({{263, 187}, {495, 187}, {495, 231}, {263, 231}}, 3); fillCol(kInk);
  poly({{893, 188}, {1162, 188}, {1162, 232}, {893, 232}}, 3); fillCol(kInk);
  poly({{1253, 213}, {1309, 213}, {1309, 260}, {1253, 260}}, 3); fillCol(kInk);
  poly({{405, 236}, {981, 236}, {983, 282}, {979, 352}, {410, 352}, {401, 282}}, 3); fillCol(kInk);
  poly({{431, 289}, {952, 289}, {952, 343}, {440, 343}}, 2);
  nvgFillPaint(vg, nvgLinearGradient(vg, rx(431), 0, rx(952), 0, rgba(green(0.36f, 0.21f)), rgba(green(0.34f, 0.17f)))); nvgFill(vg);
  // USB well
  poly({{127, 215}, {190, 215}, {190, 260}, {127, 260}}, 3); fillCol(kInk);

  // DELAY / REVERB: per row a "dumbbell" -- a round area around each knob joined by a narrower band
  // that carries the row name; grey-green with a lighter rim, dark wells under the knobs
  for (float y : {60.f, 136.5f}) {
    auto shape = [&](float grow) {
      nvgBeginPath(vg);
      nvgCircle(vg, rx(1196.5f), ry(y), L(33 + grow));
      nvgCircle(vg, rx(1288), ry(y), L(33 + grow));
      nvgRect(vg, rx(1196.5f), ry(y - 12 - grow), L(91.5f), L(24 + 2 * grow));
    };
    shape(1.8f);
    nvgFillColor(vg, rgba(green(0.24f, 0.47f))); nvgFill(vg);
    shape(0);
    nvgFillPaint(vg, nvgLinearGradient(vg, 0, ry(y - 33), 0, ry(y + 33), rgba(green(0.28f, 0.30f)), rgba(green(0.28f, 0.24f))));
    nvgFill(vg);
    for (float kx : {1196.5f, 1288.f}) {
      nvgBeginPath(vg); nvgCircle(vg, rx(kx), ry(y), L(28));
      nvgFillPaint(vg, nvgRadialGradient(vg, rx(kx), ry(y), L(20), L(28), rgba(green(0.21f, 0.05f), 0.85f), rgba(green(0.21f, 0.05f), 0.f)));
      nvgFill(vg);
    }
  }
  {   // RIG navigation cross: dark green cross with a lighter green rim, black hub
    auto cross = [&](float g2) {
      poly({{1152 - g2, 272 - g2}, {1184 + g2, 272 - g2}, {1184 + g2, 305 - g2}, {1221 + g2, 305 - g2}, {1221 + g2, 338 + g2}, {1184 + g2, 338 + g2},
            {1184 + g2, 372 + g2}, {1152 - g2, 372 + g2}, {1152 - g2, 338 + g2}, {1115 - g2, 338 + g2}, {1115 - g2, 305 - g2}, {1152 - g2, 305 - g2}}, 5);
    };
    cross(1.8f); fillCol(green(0.24f, 0.42f));
    cross(0); nvgFillPaint(vg, nvgLinearGradient(vg, 0, ry(272), 0, ry(372), rgba(green(0.30f, 0.23f)), rgba(green(0.30f, 0.19f)))); nvgFill(vg);
    nvgBeginPath(vg); nvgCircle(vg, rx(1168), ry(321.5f), L(17.5f)); fillCol(green(0.24f, 0.42f));
    nvgBeginPath(vg); nvgCircle(vg, rx(1168), ry(321.5f), L(15.8f)); fillCol(0x060707);
  }

  // short index lines: under each soft key, and from below the LCD towards each soft knob
  nvgStrokeColor(vg, rgba(0xE6E7E8)); nvgStrokeWidth(vg, L(1.4f)); nvgLineCap(vg, NVG_BUTT);
  for (int i = 0; i < 4; ++i) {
    const float kx = softKeyX(i);
    nvgBeginPath(vg); nvgMoveTo(vg, rx(kx), ry(178)); nvgLineTo(vg, rx(kx), ry(186)); nvgStroke(vg);
    const KnobDef& k = kKnobs[(int)RackKnob::Soft1 + i];
    const float dx = k.cx - kx, dy = k.cy - 297.f, n = std::sqrt(dx * dx + dy * dy);
    nvgBeginPath(vg); nvgMoveTo(vg, rx(kx + dx / n * 1), ry(297 + dy / n * 1)); nvgLineTo(vg, rx(kx + dx / n * 9), ry(297 + dy / n * 9)); nvgStroke(vg);
  }

  // printed labels (silkscreen)
  auto label = [&](const char* t, float x, float y, float size) {
    boldText(g, IText(size * s, kPrint, nullptr, EAlign::Center, EVAlign::Middle), t, IRECT(X(x) - 60 * s, Y(y - 4), X(x) + 60 * s, Y(y + 16)), 0.4f * s);
  };
  for (int b = 0; b < (int)RackButton::Count; ++b)
    if (kButtons[b].label && !kButtons[b].onKey) label(kButtons[b].label, kButtons[b].cx, kButtons[b].ly, 12.f);
  for (int k = 0; k < (int)RackKnob::Count; ++k)
    if (kKnobs[k].label) label(kKnobs[k].label, kKnobs[k].lx, kKnobs[k].ly, 12.f);
  label("DELAY", 1242, 54, 11.f);
  label("REVERB", 1242, 130.5f, 11.f);
  label("<   PAGE   >", 935.5f, 239, 12);
  label("RIG", 1168, 315, 12.5f);
  label("HEADPHONE", 158, 282, 12);
  label("INPUT", 1280, 280, 12);
  // product name where the device has its model line: heavy, light grey
  boldText(g, IText(21 * s, IColor(255, 190, 192, 194), nullptr, EAlign::Center, EVAlign::Middle), "KERNAMP",
           IRECT(X(1180), Y(183), X(1380), Y(203)), 0.45f * s);

  // module LEDs (from PanelState)
  const PanelState& st = mHost->Panel();
  for (const auto& l : kLeds) {
    const LedState& ls = st.moduleLed[(size_t)l.m];
    led(vg, X(l.cx), Y(l.cy), L(4.8f), ls.on, ls.rgb, pwm(0, (int)(&l - kLeds)));
  }
  // mode selector: printed scale arc with a mark per position (TUNER: three dots), then the knob
  const int mode = mHost->Mode();
  {
    const float cx = X(kModeCx), cy = Y(kModeCy), ar = L(kModeArcR);
    nvgBeginPath(vg);
    nvgArc(vg, cx, cy, ar, (-62 - 90) * kPi / 180.f, (140 - 90) * kPi / 180.f, NVG_CW);
    nvgStrokeColor(vg, rgba(0xE4E6E8, 0.9f)); nvgStrokeWidth(vg, L(1.3f)); nvgStroke(vg);
    for (float a : {-12.f, 0.f, 12.f}) {   // the tuner position
      const float t = a * kPi / 180.f;
      nvgBeginPath(vg); nvgCircle(vg, cx + (ar + L(1)) * std::sin(t), cy - (ar + L(1)) * std::cos(t), L(3.2f));
      nvgFillColor(vg, rgba(mode == 1 ? 0xE8EAEC : 0x6E7378)); nvgFill(vg);
    }
    for (int i = 0; i < 5; ++i) {
      const ModeDef& m = kModes[i];
      const float t = m.angle * kPi / 180.f, mx = cx + ar * std::sin(t), my = cy - ar * std::cos(t);
      if (i != 1) {   // a small ring with a radial dash through it
        nvgBeginPath(vg);
        nvgMoveTo(vg, cx + (ar - L(6)) * std::sin(t), cy - (ar - L(6)) * std::cos(t));
        nvgLineTo(vg, cx + (ar + L(6)) * std::sin(t), cy - (ar + L(6)) * std::cos(t));
        nvgStrokeColor(vg, rgba(0xE4E6E8)); nvgStrokeWidth(vg, L(1.2f)); nvgStroke(vg);
        nvgBeginPath(vg); nvgCircle(vg, mx, my, L(3.2f));
        nvgFillColor(vg, rgba(i == mode ? 0xF2F3F4 : 0x2E2F31)); nvgFill(vg);
        nvgStrokeColor(vg, rgba(0xE4E6E8)); nvgStrokeWidth(vg, L(1.3f)); nvgStroke(vg);
      }
      if (i == 0) {   // power symbol
        nvgBeginPath(vg); nvgArc(vg, X(m.lx), Y(m.ly), L(5.5f), -kPi / 2 + 0.75f, -kPi / 2 - 0.75f + 2 * kPi, NVG_CW);
        nvgStrokeColor(vg, rgba(0xE4E6E8)); nvgStrokeWidth(vg, L(2.f)); nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
        nvgBeginPath(vg); nvgMoveTo(vg, X(m.lx), Y(m.ly - 7)); nvgLineTo(vg, X(m.lx), Y(m.ly - 1)); nvgStroke(vg);
      } else {
        boldText(g, IText(12.f * s, i == mode ? COLOR_WHITE : kPrint, nullptr, EAlign::Center, EVAlign::Middle), m.label,
                 IRECT(X(m.lx - 45), Y(m.ly - 7), X(m.lx + 45), Y(m.ly + 7)), 0.4f * s);
      }
    }
    // chicken-head knob: round base, long pointer with a white index line toward the selected mark
    const float r = L(kModeR) * 0.85f;   // the base shows only a little around the head
    shadow(vg, cx - r, cy - r, 2 * r, 2 * r, r, L(8), L(5), 0.9f);
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r);
    nvgFillPaint(vg, nvgRadialGradient(vg, cx - r * 0.3f, cy - r * 0.4f, 0, r * 1.3f, nvgRGBf(0.13f, 0.13f, 0.14f), nvgRGBf(0.02f, 0.02f, 0.025f)));
    nvgFill(vg);
    const float a = kModes[mode >= 0 && mode < 5 ? mode : 2].angle * kPi / 180.f;
    nvgSave(vg);
    nvgTranslate(vg, cx, cy);
    nvgRotate(vg, a);
    // the head tapers from a broad rounded back to a narrow pointer (as in the photo: tip ~44 units
    // out, back ~50, 40 wide at the back)
    auto head = [&]() {
      nvgBeginPath(vg);
      nvgMoveTo(vg, -L(7), -L(40));
      nvgArcTo(vg, 0, -L(47), L(7), -L(40), L(7.5f));
      nvgLineTo(vg, L(7), -L(40));
      nvgLineTo(vg, L(20), L(28));
      nvgArc(vg, 0, L(28), L(20), 0, kPi, NVG_CW);
      nvgLineTo(vg, -L(7), -L(40));
      nvgClosePath(vg);
    };
    nvgSave(vg); nvgTranslate(vg, L(1), L(4)); head(); nvgRestore(vg);
    nvgFillColor(vg, nvgRGBAf(0, 0, 0, 0.55f)); nvgFill(vg);
    head();
    nvgFillPaint(vg, nvgLinearGradient(vg, -L(20), 0, L(20), 0, nvgRGBf(0.20f, 0.20f, 0.21f), nvgRGBf(0.012f, 0.012f, 0.016f)));
    nvgFill(vg);
    nvgStrokeColor(vg, nvgRGBAf(1, 1, 1, 0.14f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    nvgBeginPath(vg); nvgMoveTo(vg, 0, -L(40)); nvgLineTo(vg, 0, -L(22));
    nvgStrokeColor(vg, rgba(0xF0F1F2)); nvgStrokeWidth(vg, L(2.4f)); nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
    nvgRestore(vg);
  }

  // emblem
  {
    const float cx = X(70), cy = Y(190), r = L(30);
    shadow(vg, cx - r, cy - r, 2 * r, 2 * r, r, L(4), L(2), 0.6f);
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r);
    nvgFillPaint(vg, nvgLinearGradient(vg, 0, cy - r, 0, cy + r, rgba(green(0.42f, 0.29f)), rgba(green(0.46f, 0.17f))));
    nvgFill(vg);
    nvgStrokeColor(vg, rgba(green(0.30f, 0.71f), 0.9f)); nvgStrokeWidth(vg, L(1.5f)); nvgStroke(vg);
    nvgBeginPath(vg);
    nvgMoveTo(vg, X(57), Y(178)); nvgLineTo(vg, X(83), Y(178)); nvgLineTo(vg, X(57), Y(202)); nvgLineTo(vg, X(83), Y(202));
    nvgStrokeColor(vg, rgba(green(0.32f, 0.93f))); nvgStrokeWidth(vg, L(2.8f)); nvgLineJoin(vg, NVG_ROUND); nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
  }
  // USB socket
  // (the well itself is drawn with the printed fields)
  boldText(g, IText(12 * s, kPrint, nullptr, EAlign::Center, EVAlign::Top), "USB", IRECT(X(127), Y(218), X(190), Y(234)), 0.4f * s);
  fillRR(vg, rx(139), ry(235), L(39), L(16), L(2), nvgLinearGradient(vg, 0, ry(235), 0, ry(251), rgba(0xE6E9EB), rgba(0x8A8F94)));
  fillRR(vg, rx(141.5f), ry(237.5f), L(34), L(11), L(1), rgba(0x15171A));
  fillRR(vg, rx(143), ry(239), L(31), L(4), L(0.5f), nvgLinearGradient(vg, 0, ry(239), 0, ry(243), rgba(0xDADDDF), rgba(0x9DA2A6)));
  // jacks: dark hex nut with bright chamfers, chrome sleeve, black hole
  for (const float* j : {(const float*)kJackPhones, (const float*)kJackInput}) {
    const float cx = X(j[0]), cy = Y(j[1]), r = L(19);
    shadow(vg, cx - r, cy - r, 2 * r, 2 * r, r, L(4), L(2), 0.7f);
    auto hex = [&](float rr) {
      nvgBeginPath(vg);
      for (int i = 0; i < 6; ++i) {
        const float a = kPi / 6 + i * kPi / 3;
        if (i == 0) nvgMoveTo(vg, cx + rr * std::cos(a), cy + rr * std::sin(a)); else nvgLineTo(vg, cx + rr * std::cos(a), cy + rr * std::sin(a));
      }
      nvgClosePath(vg);
    };
    hex(r);
    nvgFillPaint(vg, nvgLinearGradient(vg, cx - r, cy - r, cx + r, cy + r, nvgRGBf(0.62f, 0.63f, 0.65f), nvgRGBf(0.10f, 0.10f, 0.11f)));
    nvgFill(vg);
    hex(r * 0.86f);
    nvgFillPaint(vg, nvgLinearGradient(vg, cx, cy - r, cx, cy + r, nvgRGBf(0.22f, 0.23f, 0.24f), nvgRGBf(0.08f, 0.08f, 0.09f)));
    nvgFill(vg);
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r * 0.56f);
    nvgFillPaint(vg, nvgLinearGradient(vg, cx - r * 0.5f, cy - r * 0.5f, cx + r * 0.5f, cy + r * 0.5f, nvgRGBf(0.93f, 0.94f, 0.95f), nvgRGBf(0.38f, 0.39f, 0.41f)));
    nvgFill(vg);
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r * 0.34f);
    nvgFillPaint(vg, nvgRadialGradient(vg, cx, cy - r * 0.1f, 0, r * 0.34f, nvgRGBf(0, 0, 0), nvgRGBf(0.10f, 0.10f, 0.11f)));
    nvgFill(vg);
  }
}

void RackPanel::DrawButton(IGraphics& g, int b) {
  NVGcontext* vg = (NVGcontext*)mVg;
  const ButtonDef& d = kButtons[b];
  const float s = S();
  const bool pressed = mPressedButton == b;
  const float lit = std::min(1.f, std::max(0.f, mLight[(size_t)b])) * (mLight[(size_t)b] > 0 ? pwm(1, b) : 1.f);
  const float x0 = X(d.cx - d.w / 2), y0 = Y(d.y), w = d.w * s, h = d.h * s;
  const float dy = pressed ? 0.8f * s : 0;   // the rubber key travels a little into its socket
  auto mix = [](uint32_t a, uint32_t c, float t) { return nvgLerpRGBA(rgba(a), rgba(c), t); };
  auto darken = [&](NVGcolor c) { return pressed ? nvgLerpRGBA(c, nvgRGBf(0, 0, 0), 0.14f) : c; };

  if (d.onKey) {
    // Group key (STOMPS / STACK / EFFECTS): a large translucent cap, slightly narrower at the bottom,
    // with the name printed across its top and a backlit window below it. No socket: it sits straight
    // on the green print, edged by a thin light rim.
    const float x = x0, y = y0 + dy, r = 3.2f * s, inset = 1.6f * s;
    auto capPath = [&](float grow) {
      nvgBeginPath(vg);
      nvgMoveTo(vg, x + r - grow, y - grow);
      nvgLineTo(vg, x + w - r + grow, y - grow);
      nvgArcTo(vg, x + w + grow, y - grow, x + w - inset + grow, y + h + grow, r);
      nvgArcTo(vg, x + w - inset + grow, y + h + grow, x + inset - grow, y + h + grow, r);
      nvgArcTo(vg, x + inset - grow, y + h + grow, x - grow, y - grow, r);
      nvgArcTo(vg, x - grow, y - grow, x + w + grow, y - grow, r);
      nvgClosePath(vg);
    };
    if (!pressed) shadow(vg, x, y, w, h, r, 3 * s, 2 * s, 0.7f);
    if (lit > 0) {   // light leaking around the cap onto the print
      nvgBeginPath(vg); nvgRect(vg, x - 8 * s, y - 8 * s, w + 16 * s, h + 16 * s);
      nvgFillPaint(vg, nvgBoxGradient(vg, x, y, w, h, r, 7 * s, nvgRGBAf(1, 1, 0.95f, 0.18f * lit), nvgRGBAf(1, 1, 0.95f, 0)));
      nvgFill(vg);
    }
    capPath(0.9f * s);
    nvgFillColor(vg, nvgRGBAf(0, 0, 0, 0.75f)); nvgFill(vg);
    capPath(0);
    nvgFillPaint(vg, nvgLinearGradient(vg, 0, y, 0, y + h, darken(mix(0xA9ADAB, 0xF6F7F3, lit)), darken(mix(0x7E8280, 0xD9DDD9, lit))));
    nvgFill(vg);
    nvgStrokePaint(vg, nvgLinearGradient(vg, 0, y, 0, y + h, nvgRGBAf(1, 1, 1, 0.75f), nvgRGBAf(1, 1, 1, 0.25f)));
    nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    // the window: an inset pane that carries the backlight
    const float wx = x + 4.5f * s, wy = y + 15.5f * s, ww = w - 9 * s, wh = h - 19.5f * s;
    fillRR(vg, wx, wy, ww, wh, 2 * s, nvgLinearGradient(vg, 0, wy, 0, wy + wh, darken(mix(0x5E6260, 0xFFFFFF, lit)), darken(mix(0x7A7E7C, 0xF2F4F0, lit))));
    fillRR(vg, wx, wy, ww, wh, 2 * s, nvgBoxGradient(vg, wx + 2 * s, wy + 2 * s, ww - 4 * s, wh - 4 * s, 2 * s, 4 * s, nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.18f + 0.1f * (1 - lit))));
    nvgBeginPath(vg); nvgRoundedRect(vg, wx + 0.5f, wy + 0.5f, ww - 1, wh - 1, 2 * s);
    nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.22f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    // the name stays where it is when the key is pressed: only the key moves (y0, not y = y0 + dy)
    if (d.label)
      boldText(g, IText(11.f * s, IColor(255, 30, 32, 33), nullptr, EAlign::Center, EVAlign::Middle), d.label,
               IRECT(x, y0 + 2 * s, x + w, y0 + 14 * s), 0.35f * s);
    return;
  }

  // Socket: every key sits in a black well a few units larger than the key, its rim catching a little
  // light. The key is a square of translucent rubber with a flat face and softly rounded sides.
  const float m = 3.6f * s, rs = 4.2f * s;
  fillRR(vg, x0 - m, y0 - m, w + 2 * m, h + 2 * m, rs, rgba(0x040404));
  nvgBeginPath(vg); nvgRoundedRect(vg, x0 - m + 0.5f, y0 - m + 0.5f, w + 2 * m - 1, h + 2 * m - 1, rs);
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, y0 - m, 0, y0 + h + m, nvgRGBAf(1, 1, 1, 0.10f), nvgRGBAf(1, 1, 1, 0.20f)));
  nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  // backlight spilling into the gap between key and socket
  if (lit > 0) {
    nvgBeginPath(vg); nvgRoundedRect(vg, x0 - m + 1, y0 - m + 1, w + 2 * m - 2, h + 2 * m - 2, rs);
    nvgFillPaint(vg, nvgBoxGradient(vg, x0, y0, w, h, 2.5f * s, 4 * s, nvgRGBAf(1, 1, 0.96f, 0.30f * lit), nvgRGBAf(1, 1, 0.96f, 0)));
    nvgFill(vg);
  }
  const float x = x0, y = y0 + dy, r = 2.6f * s;
  // face: milky grey rubber when dark, near-white when the light behind it is on
  fillRR(vg, x, y, w, h, r, nvgLinearGradient(vg, 0, y, 0, y + h, darken(mix(0x8C908E, 0xFFFFFF, lit)), darken(mix(0x6B6F6D, 0xF6F7F4, lit))));
  // the rubber's rounded sides: darker towards the edge, most at the bottom
  fillRR(vg, x, y, w, h, r, nvgBoxGradient(vg, x + 1.8f * s, y + 1.4f * s, w - 3.6f * s, h - 3.8f * s, 2 * s, 3 * s,
                                           nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0.05f, 0.06f, 0.06f, 0.22f + 0.2f * (1 - lit))));
  // a glossy line along the top edge
  fillRR(vg, x + 1.5f * s, y + 0.7f * s, w - 3 * s, 1.6f * s, 0.8f * s, nvgRGBAf(1, 1, 1, 0.30f + 0.3f * lit));
  nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1, h - 1, r);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.6f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
}

void RackPanel::DrawKnob(IGraphics& g, int k) {
  NVGcontext* vg = (NVGcontext*)mVg;
  const KnobDef& d = mKnobs[k];
  const float s = S(), cx = X(d.cx), cy = Y(d.cy), r = d.d / 2 * s;   // r: the cap
  const double v = mHost->KnobValue((RackKnob)k);   // for the GAIN LED ring
  // Seen from the front a knob is a big grey cap with a wavy (fluted) outline catching a bright rim of
  // light, sitting on a black flared skirt; the panel's scale lines radiate out from under it.
  const float rs = r * (d.detent ? 1.12f : 1.3f);   // skirt
  shadow(vg, cx - rs, cy - rs, 2 * rs, 2 * rs, rs, 6 * s, 3 * s, 0.75f);
  nvgBeginPath(vg); nvgCircle(vg, cx, cy, rs);
  nvgFillPaint(vg, nvgRadialGradient(vg, cx, cy - r * 0.2f, r * 0.9f, rs, nvgRGBf(0.02f, 0.02f, 0.02f), nvgRGBf(0.07f, 0.07f, 0.075f)));
  nvgFill(vg);
  // printed scale
  for (int i = 0; i < d.ticks; ++i) {
    const float a = (float)((-135 + 270.0 * i / (d.ticks - 1)) * kPi / 180.0);
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx + (r + 2.5f * s) * std::sin(a), cy - (r + 2.5f * s) * std::cos(a));
    nvgLineTo(vg, cx + (rs + 2.5f * s) * std::sin(a), cy - (rs + 2.5f * s) * std::cos(a));
    nvgStrokeColor(vg, rgba(0xE2E4E6, 0.92f)); nvgStrokeWidth(vg, 1.25f * s); nvgLineCap(vg, NVG_BUTT); nvgStroke(vg);
  }
  if (d.ring)
    for (int i = 0; i < 11; ++i) {
      const float a = (float)((-135 + 27.0 * i) * kPi / 180.0);
      led(vg, cx + (r + 12 * d.ringK * s) * std::sin(a), cy - (r + 12 * d.ringK * s) * std::cos(a), 3.4f * d.ringK * s, v > 0.001 && i <= (int)std::lround(v * 10),
          green(0.78f, 0.55f), pwm(0, 20 + k * 11 + i));
    }
  if (d.arc) DrawArcText(g, d.arc, d.cx, d.cy, d.d / 2 + (d.ticks ? 17.f : 9.f), d.arcSize);
  // the cap: ten shallow flutes. Knobs with a value (GAIN, VOLUME, NOISE GATE, the delay / reverb knobs, the soft
  // knobs...) sit at their parameter's position (-135..+135 degrees) with a mark, so they follow the rig, the
  // page and host automation (the device's encoders have no mark; owner's choice 2026-11-19: a knob that shows
  // its value). Stepping knobs (TYPE, BROWSE) keep turning freely with the hand.
  const bool valued = !d.detent;
  const float posDeg = (float)(-135.0 + 270.0 * std::max(0.0, std::min(1.0, v)));
  const float spin = (float)((valued ? posDeg : mKnobAngle[(size_t)k]) * kPi / 180.0);
  auto flutes = [&](float rad) {
    nvgBeginPath(vg);
    const int N = 120;
    for (int i = 0; i <= N; ++i) {
      const float t = 2 * kPi * i / N, rr = rad * (1.f - 0.045f * std::pow(0.5f * (1.f - std::cos(10 * (t - spin))), 3.f));   // round lobes, narrow valleys
      if (i == 0) nvgMoveTo(vg, cx + rr * std::sin(t), cy - rr * std::cos(t)); else nvgLineTo(vg, cx + rr * std::sin(t), cy - rr * std::cos(t));
    }
    nvgClosePath(vg);
  };
  shadow(vg, cx - r, cy - r, 2 * r, 2 * r, r, 3 * s, 2 * s, 0.8f);
  flutes(r + 0.8f * s);
  nvgFillColor(vg, nvgRGBAf(0, 0, 0, 0.8f)); nvgFill(vg);
  flutes(r);
  nvgFillPaint(vg, nvgLinearGradient(vg, cx - r * 0.7f, cy - r * 0.8f, cx + r * 0.6f, cy + r * 0.9f, nvgRGBf(0.80f, 0.81f, 0.82f), nvgRGBf(0.46f, 0.47f, 0.49f)));
  nvgFill(vg);
  // a shallow dish: the face darkens slightly towards the middle, the bevel brightens the edge
  flutes(r);
  nvgFillPaint(vg, nvgRadialGradient(vg, cx, cy, r * 0.3f, r * 0.95f, nvgRGBAf(0, 0, 0, 0.14f), nvgRGBAf(1, 1, 1, 0.08f)));
  nvgFill(vg);
  flutes(r - 0.9f * s);
  nvgStrokePaint(vg, nvgLinearGradient(vg, cx, cy - r, cx, cy + r, nvgRGBAf(1, 1, 1, 0.95f), nvgRGBAf(1, 1, 1, 0.75f)));
  nvgStrokeWidth(vg, 1.8f * s); nvgStroke(vg);
  if (valued) {   // the position mark: a dark groove from near the centre to the rim
    const float a = posDeg * kPi / 180.f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx + r * 0.30f * std::sin(a), cy - r * 0.30f * std::cos(a));
    nvgLineTo(vg, cx + r * 0.86f * std::sin(a), cy - r * 0.86f * std::cos(a));
    nvgStrokeColor(vg, nvgRGBAf(0.08f, 0.08f, 0.09f, 0.9f)); nvgStrokeWidth(vg, std::max(1.5f, 0.09f * r)); nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
  }
}

void RackPanel::DrawLcd(IGraphics& g) {
  NVGcontext* vg = (NVGcontext*)mVg;
  const float s = S();
  // bezel: a light silver frame around a thin dark recess, as on the device
  const float lh0 = mLcdW * 96.f / 416.f;   // LCD height in design units
  const float bx = X(mLcdX - 9), by = Y(mLcdY - 9), bw = (mLcdW + 18) * s, bh = (lh0 + 18) * s;
  shadow(vg, bx, by, bw, bh, 5 * s, 4 * s, 2 * s, 0.6f);
  fillRR(vg, bx, by, bw, bh, 5 * s, nvgLinearGradient(vg, 0, by, 0, by + bh, rgba(0xF2F6F8), rgba(0xA4ABAF)));
  nvgBeginPath(vg); nvgRoundedRect(vg, bx + 0.5f, by + 0.5f, bw - 1, bh - 1, 5 * s);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.45f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  const float ix = X(mLcdX - 3), iy = Y(mLcdY - 3), iw = (mLcdW + 6) * s, ih = (lh0 + 6) * s;
  fillRR(vg, ix, iy, iw, ih, 2.5f * s, nvgLinearGradient(vg, 0, iy, 0, iy + ih, rgba(0x3A3E41), rgba(0x6E7478)));

  // the LCD: 416 x 96 framebuffer -> dot texture (3x3 dot + 1 texel gap per pixel), unlit dots faintly
  // visible as on a real panel
  const PanelState& st = mHost->Panel();
  mLcd.render(st.lcd);
  constexpr int T = 4, TW = LcdRaster::kW * T, TH = LcdRaster::kH * T;
  if (mLcdImg < 0 || mLcd.revision() != mLcdRev) {
    // bright, slightly cool white backlight; the gaps between dots only a shade lighter than an
    // unlit dot, so the pixel grid shows up close but not from a distance
    static const uint8_t bg[3] = {0xD6, 0xE0, 0xE2}, lv[4][3] = {{0xC9, 0xD4, 0xD6}, {0xA4, 0xAC, 0xAF}, {0x86, 0x8D, 0x91}, {0x2A, 0x2F, 0x33}};
    // a gap takes most of its neighbouring dot's colour (liquid crystal between the electrodes
    // switches partly too), so dark areas stay dark and strokes keep their weight
    uint8_t dotPx[4][4], gapPx[4][4];   // RGBA per level
    for (int l = 0; l < 4; ++l) {
      for (int i = 0; i < 3; ++i) { dotPx[l][i] = lv[l][i]; gapPx[l][i] = (uint8_t)((lv[l][i] * 3 + bg[i]) / 4); }
      dotPx[l][3] = gapPx[l][3] = 255;
    }
    // Built a texel row at a time and copied: the page changes on most frames while a long name scrolls.
    // 2026-11-20: 0.10 ms instead of 0.41 ms per texture for the per-texel loop that was here, and checked to
    // give the same bytes: per LCD pixel T-1 dot texels and a gap texel, every T-th texel row all gap.
    mLcdTex.resize((size_t)TW * TH * 4);
    const uint8_t* px = mLcd.pixels();
    const size_t rowBytes = (size_t)TW * 4;
    for (int yp = 0; yp < LcdRaster::kH; ++yp) {
      uint8_t* dotRow = &mLcdTex[(size_t)yp * T * rowBytes];
      uint8_t* gapRow = dotRow + (size_t)(T - 1) * rowBytes;
      const uint8_t* src = px + (size_t)yp * LcdRaster::kW;
      for (int xp = 0; xp < LcdRaster::kW; ++xp) {
        const int l = src[xp];
        uint8_t* d = dotRow + (size_t)xp * T * 4;
        uint8_t* gr = gapRow + (size_t)xp * T * 4;
        for (int t = 0; t < T - 1; ++t) { std::memcpy(d + t * 4, dotPx[l], 4); std::memcpy(gr + t * 4, gapPx[l], 4); }
        std::memcpy(d + (T - 1) * 4, gapPx[l], 4);
        std::memcpy(gr + (T - 1) * 4, gapPx[l], 4);
      }
      for (int t = 1; t < T - 1; ++t) std::memcpy(dotRow + (size_t)t * rowBytes, dotRow, rowBytes);
    }
    // Re-create rather than nvgUpdateImage: the texture is mipmapped (it is drawn smaller than its
    // texels) and an update leaves the lower mip levels stale -- the previous page then ghosts through.
    if (mLcdImg >= 0) nvgDeleteImage(vg, mLcdImg);
    mLcdImg = nvgCreateImageRGBA(vg, TW, TH, NVG_IMAGE_GENERATE_MIPMAPS, mLcdTex.data());
    mLcdRev = mLcd.revision();
  }
  const float lx = X(mLcdX), ly = Y(mLcdY), lw = mLcdW * s, lh = lh0 * s;
  nvgBeginPath(vg); nvgRect(vg, lx, ly, lw, lh);
  nvgFillPaint(vg, nvgImagePattern(vg, lx, ly, lw, lh, 0, mLcdImg, 1.f));
  nvgFill(vg);
  // PWM backlight (pwm()): the whole screen dims a little in step with it
  {
    const float k = pwm(2, 0);
    if (k < 1.f) {
      nvgBeginPath(vg); nvgRect(vg, lx, ly, lw, lh);
      nvgFillColor(vg, nvgRGBAf(0, 0, 0, (1.f - k) * 0.9f)); nvgFill(vg);
    }
  }
  // uneven backlight (darker towards the edges), inner shadow of the bezel, and the glass reflection
  nvgBeginPath(vg); nvgRect(vg, lx, ly, lw, lh);
  nvgFillPaint(vg, nvgBoxGradient(vg, lx + 10 * s, ly + 6 * s, lw - 20 * s, lh - 12 * s, 8 * s, 40 * s, nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.08f)));
  nvgFill(vg);
  nvgBeginPath(vg); nvgRect(vg, lx, ly, lw, lh);
  nvgFillPaint(vg, nvgBoxGradient(vg, lx, ly + 1.5f * s, lw, lh, 1, 4 * s, nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.35f)));
  nvgFill(vg);
  nvgBeginPath(vg); nvgRect(vg, lx, ly, lw, lh * 0.45f);
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, ly, 0, ly + lh * 0.45f, nvgRGBAf(1, 1, 1, 0.18f), nvgRGBAf(1, 1, 1, 0)));
  nvgFill(vg);
}

bool RackPanel::IsDirty() {
  if (mLcd.scrolling()) SetDirty(false);
  if (flickerOn()) {   // the PWM lights (pwm()) move: about 30 frames per second
    const auto now = std::chrono::steady_clock::now();
    if (now - mLastFlicker >= std::chrono::milliseconds(33)) { mLastFlicker = now; SetDirty(false); }
  }   // long LCD text is moving (LcdRaster only re-uploads when it moved)
  for (int b = 0; b < (int)RackButton::Count; ++b)
    if (mHost->ButtonLight((RackButton)b) != mLight[(size_t)b]) { SetDirty(false); break; }
  return IControl::IsDirty();
}

int RackPanel::KnobAt(float x, float y) const {
  for (int k = 0; k < (int)RackKnob::Count; ++k) {
    const float dx = x - X(kKnobs[k].cx), dy = y - Y(kKnobs[k].cy), r = (kKnobs[k].d / 2 + 6) * S();
    if (dx * dx + dy * dy <= r * r) return k;
  }
  return -1;
}

int RackPanel::ButtonAt(float x, float y) const {
  for (int b = 0; b < (int)RackButton::Count; ++b) {
    const ButtonDef& d = kButtons[b];
    if (x >= X(d.cx - d.w / 2 - 3) && x <= X(d.cx + d.w / 2 + 3) && y >= Y(d.y - 3) && y <= Y(d.y + d.h + 3)) return b;
  }
  return -1;
}

int RackPanel::ModeAt(float x, float y) const {
  for (int i = 0; i < 5; ++i)
    if (std::fabs(x - X(kModes[i].lx)) <= 40 * S() && std::fabs(y - Y(kModes[i].ly)) <= 8 * S()) return i;
  const float dx = x - X(kModeCx), dy = y - Y(kModeCy), r = kModeR * S();
  if (dx * dx + dy * dy <= r * r) return (mHost->Mode() + 1) % 5;
  return -1;
}

void RackPanel::OnMouseDown(float x, float y, const IMouseMod& mod) {
  mDragKnob = KnobAt(x, y);
  if (mDragKnob >= 0) {
    // two presses on the same knob within 400 ms, the first one not turned: a double-click resets the parameter.
    // mDblAsSingleClick sends both as presses (the keys need that), so it is counted here.
    const auto now = std::chrono::steady_clock::now();
    if (mDragKnob == mLastKnobDown && !mKnobDragged && now - mLastKnobDownAt < std::chrono::milliseconds(400)) {
      mHost->KnobReset((RackKnob)mDragKnob);
      mLastKnobDown = -1;
      mDragKnob = -1;   // no drag from this press
      SetDirty(false);
      return;
    }
    mLastKnobDown = mDragKnob;
    mLastKnobDownAt = now;
    mKnobDragged = false;
    mDragAccum = 0;
    return;
  }
  mLastKnobDown = -1;
  const int b = ButtonAt(x, y);
  if (b >= 0) {
    mPressedButton = b;
    mHost->ButtonPressed((RackButton)b);
    SetDirty(false);
    return;
  }
  const int m = ModeAt(x, y);
  if (m >= 0) { mHost->SetMode(m); SetDirty(false); }
}

void RackPanel::OnMouseDrag(float x, float y, float dX, float dY, const IMouseMod& mod) {
  if (mDragKnob < 0) return;
  mKnobDragged = true;
  const KnobDef& d = kKnobs[mDragKnob];
  mKnobAngle[(size_t)mDragKnob] = std::fmod(mKnobAngle[(size_t)mDragKnob] - dY / S() * (mod.S ? 0.3f : 3.f) + 3600.f, 360.f);
  if (d.detent) {
    mDragAccum += -dY / S();
    while (mDragAccum >= 24) { mHost->KnobMoved((RackKnob)mDragKnob, +1); mDragAccum -= 24; }
    while (mDragAccum <= -24) { mHost->KnobMoved((RackKnob)mDragKnob, -1); mDragAccum += 24; }
  } else {
    const double scale = mod.S ? 0.0005 : 0.005;   // shift: fine adjustment
    mHost->KnobMoved((RackKnob)mDragKnob, -dY / S() * scale);
  }
  SetDirty(false);
}

void RackPanel::OnMouseUp(float x, float y, const IMouseMod& mod) {
  mDragKnob = -1;
  mPressedButton = -1;
  SetDirty(false);
}

void RackPanel::OnMouseWheel(float x, float y, const IMouseMod& mod, float d) {
  const int k = KnobAt(x, y);
  if (k < 0) return;
  mKnobAngle[(size_t)k] = std::fmod(mKnobAngle[(size_t)k] + (d > 0 ? 15.f : -15.f) + 3600.f, 360.f);
  if (kKnobs[k].detent) mHost->KnobMoved((RackKnob)k, d > 0 ? 1 : -1);
  else mHost->KnobMoved((RackKnob)k, d * (mod.S ? 0.002 : 0.02));
  SetDirty(false);
}

}  // namespace kernamp
