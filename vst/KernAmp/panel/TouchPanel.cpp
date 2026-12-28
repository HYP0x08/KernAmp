// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "TouchPanel.h"
#include "PanelArt.h"

#include <algorithm>
#include <cmath>
#include <string>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

using namespace art;

namespace {

// LCD window. The soft knobs sit under its four label columns (104 of 416 dots each).
constexpr float kLcdX = 260, kLcdY = 95, kLcdW = 880, kLcdH = kLcdW * 96.f / 416.f;
constexpr float col(int i) { return kLcdX + (104.f * (float)i + 52.f) * kLcdW / 416.f; }

const RackPanel::KnobDef kNone{-1000, -1000, 1, 0, false, false, nullptr, 0, nullptr, 0, 0};
const RackPanel::KnobDef kTouchKnobs[(int)RackKnob::Count] = {
    {126, 276, 54, 11, false, false, nullptr, 0, "NOISE GATE", 126, 222},
    {1274, 276, 54, 11, false, false, nullptr, 0, "MASTER", 1274, 222},
    kNone, kNone,   // TYPE, BROWSE: keys
    {126, 165, 74, 0, true, false, nullptr, 0, "GAIN", 126, 89, 1.2f},
    {1274, 165, 74, 11, false, false, nullptr, 0, "VOLUME", 1274, 89},
    kNone, kNone, kNone, kNone,   // delay / reverb: on their pages
    {col(0), 372, 76, 0, true, false, nullptr, 0, nullptr, 0, 0, 1.25f},
    {col(1), 372, 76, 0, true, false, nullptr, 0, nullptr, 0, 0, 1.25f},
    {col(2), 372, 76, 0, true, false, nullptr, 0, nullptr, 0, 0, 1.25f},
    {col(3), 372, 76, 0, true, false, nullptr, 0, nullptr, 0, 0, 1.25f},
};

bool isSoftKnob(int k) { return k >= (int)RackKnob::Soft1 && k <= (int)RackKnob::Soft4; }

enum View { Always, Main, MainBrowse, MainPerform, Menu };
enum Kind { Button, Step, App_, Mode_, MenuKey };   // Step: one step of a detent knob, id = knob, arg = direction

// keys of the menu, 8 x 3
constexpr float mx(int c) { return 8.f + 173.75f * (float)c; }
constexpr float my(int r) { return 316.f + 63.f * (float)r; }
constexpr float kMw = 167.75f, kMh = 57.f;
// the row of ten under the knobs
constexpr float tx(int c) { return 8.f + 139.f * (float)c; }
constexpr float kTy = 440.f, kTw = 133.f, kTh = 60.f;
// module keys: twelve, with a gap between the groups
constexpr float sx(int c) { return 8.f + 113.f * (float)c + (c > 0 ? 10.f : 0) + (c > 4 ? 10.f : 0) + (c > 7 ? 10.f : 0); }
constexpr float kSw = 107.f;

}  // namespace

struct TouchPanel::Key {
  float x, y, w, h;
  const char* label;     // "< " in front or " >" behind: an arrow, drawn (the font has none)
  int view, kind, id, arg = 0;
  int module = -1;       // LED and outline
  bool closes = false;   // menu: back to the knobs afterwards (what it opens is shown there)
};

#define KA_BTN(b) Button, (int)RackButton::b
#define KA_APP(a) App_, (int)TouchPanel::Action::a
#define KA_MOD(m) 0, (int)Module::m
const TouchPanel::Key TouchPanel::kKeys[] = {
    {sx(0), 8, kSw, 72, "MENU", Always, MenuKey, 0},
    {sx(1), 8, kSw, 72, "A", Always, KA_BTN(StompA), KA_MOD(StompA)},
    {sx(2), 8, kSw, 72, "B", Always, KA_BTN(StompB), KA_MOD(StompB)},
    {sx(3), 8, kSw, 72, "C", Always, KA_BTN(StompC), KA_MOD(StompC)},
    {sx(4), 8, kSw, 72, "D", Always, KA_BTN(StompD), KA_MOD(StompD)},
    {sx(5), 8, kSw, 72, "AMP", Always, KA_BTN(Amp), KA_MOD(Amp)},
    {sx(6), 8, kSw, 72, "EQ", Always, KA_BTN(Eq), KA_MOD(Eq)},
    {sx(7), 8, kSw, 72, "CAB", Always, KA_BTN(Cab), KA_MOD(Cab)},
    {sx(8), 8, kSw, 72, "X", Always, KA_BTN(X), KA_MOD(X)},
    {sx(9), 8, kSw, 72, "MOD", Always, KA_BTN(Mod), KA_MOD(Mod)},
    {sx(10), 8, kSw, 72, "DLY", Always, KA_BTN(Delay), KA_MOD(Delay)},
    {sx(11), 8, kSw, 72, "REV", Always, KA_BTN(Reverb), KA_MOD(Reverb)},

    // left and right of the soft knobs
    {8, 322, 236, 108, "< RIG", MainBrowse, KA_BTN(RigLeft)},
    {1156, 322, 236, 108, "RIG >", MainBrowse, KA_BTN(RigRight)},
    {8, 322, 236, 52, "< PERF", MainPerform, KA_BTN(RigDown)},
    {8, 378, 236, 52, "< SLOT", MainPerform, KA_BTN(RigLeft)},
    {1156, 322, 236, 52, "PERF >", MainPerform, KA_BTN(RigUp)},
    {1156, 378, 236, 52, "SLOT >", MainPerform, KA_BTN(RigRight)},

    {tx(0), kTy, kTw, kTh, "RIG LIST", Main, KA_APP(RigList)},
    {tx(1), kTy, kTw, kTh, "STORE", Main, KA_BTN(Store)},
    {tx(2), kTy, kTw, kTh, "UNDO", Main, KA_BTN(Undo)},
    {tx(3), kTy, kTw, kTh, "REDO", Main, KA_BTN(Redo)},
    {tx(4), kTy, kTw, kTh, "EXIT", Main, KA_BTN(Exit)},
    {tx(5), kTy, kTw, kTh, "ON/OFF", Main, KA_BTN(OnOff)},
    {tx(6), kTy, kTw, kTh, "< TYPE", Main, Step, (int)RackKnob::Type, -1},
    {tx(7), kTy, kTw, kTh, "TYPE >", Main, Step, (int)RackKnob::Type, +1},
    {tx(8), kTy, kTw, kTh, "< PAGE", Main, KA_BTN(PageLeft)},
    {tx(9), kTy, kTw, kTh, "PAGE >", Main, KA_BTN(PageRight)},

    {936, kPlayTop, 224, 84, "TAP", Always, KA_BTN(Tap)},
    {1168, kPlayTop, 224, 84, "TUNER", Always, KA_APP(Tuner)},

    {mx(0), my(0), kMw, kMh, "INPUT", Menu, KA_BTN(Input), KA_MOD(Input), true},
    {mx(1), my(0), kMw, kMh, "OUTPUT", Menu, KA_BTN(Output), KA_MOD(Output), true},
    {mx(2), my(0), kMw, kMh, "SYSTEM", Menu, KA_BTN(System), KA_MOD(System), true},
    {mx(3), my(0), kMw, kMh, "QUICK", Menu, KA_BTN(Quick), KA_MOD(Quick), true},
    {mx(4), my(0), kMw, kMh, "RIG PAGE", Menu, KA_BTN(Rig), KA_MOD(Rig), true},
    {mx(5), my(0), kMw, kMh, "BROWSER", Menu, Mode_, 2, 0, -1, true},
    {mx(6), my(0), kMw, kMh, "PERFORM", Menu, Mode_, 3, 0, -1, true},
    {mx(7), my(0), kMw, kMh, "PROFILER", Menu, Mode_, 4, 0, -1, true},
    {mx(0), my(1), kMw, kMh, "STOMPS", Menu, KA_BTN(Stomps)},
    {mx(1), my(1), kMw, kMh, "STACK", Menu, KA_BTN(Stack)},
    {mx(2), my(1), kMw, kMh, "EFFECTS", Menu, KA_BTN(Effects)},
    {mx(3), my(1), kMw, kMh, "COPY", Menu, KA_BTN(Copy)},
    {mx(4), my(1), kMw, kMh, "PASTE", Menu, KA_BTN(Paste)},
    {mx(5), my(1), kMw, kMh, "LOCK", Menu, KA_BTN(Lock)},
    {mx(6), my(1), kMw, kMh, "I-IIII ASSIGN", Menu, KA_APP(FxAssign), 0, -1, true},
    {mx(7), my(1), kMw, kMh, "LIVE MODE", Menu, KA_APP(Live)},
    {mx(0), my(2), kMw, kMh, "Import kaos.bin", Menu, KA_APP(Import), 0, -1, true},
    {mx(1), my(2), kMw, kMh, "Segments...", Menu, KA_APP(Segments), 0, -1, true},
    {mx(2), my(2), kMw, kMh, "Rig file...", Menu, KA_APP(RigFile), 0, -1, true},
    {mx(3), my(2), kMw, kMh, "DSP Info", Menu, KA_APP(DspInfo), 0, -1, true},
    {mx(4), my(2), kMw, kMh, "RM Link", Menu, KA_APP(RmLink)},
    {mx(5), my(2), kMw, kMh, "Speed Test", Menu, KA_APP(SpeedTest), 0, -1, true},
    {mx(6), my(2), kMw, kMh, "Audio...", Menu, KA_APP(Audio), 0, -1, true},
};
const int TouchPanel::kKeyCount = (int)(sizeof kKeys / sizeof kKeys[0]);

TouchPanel::TouchPanel(const IRECT& bounds, RackHost* host, App app) : RackPanel(bounds, host), m_app(std::move(app)) {
  mKnobs = kTouchKnobs;
  mLcdX = kLcdX; mLcdY = kLcdY; mLcdW = kLcdW;
  SetWantsMultiTouch(true);
}

bool TouchPanel::shown(const Key& k) const {
  switch (k.view) {
    case Main: return !m_menu;
    case MainBrowse: return !m_menu && mHost->Mode() != 3;
    case MainPerform: return !m_menu && mHost->Mode() == 3;
    case Menu: return m_menu;
    default: return true;
  }
}

float TouchPanel::light(const Key& k) const {
  if (k.kind == Button) return mHost->ButtonLight((RackButton)k.id);
  if (k.kind == Step) {   // TYPE: only the effect slots have types
    const int m = m_app.openModule();
    const bool slot = (m >= (int)Module::StompA && m <= (int)Module::StompD) || (m >= (int)Module::X && m <= (int)Module::Reverb);
    return slot ? 1.f : 0.f;
  }
  if (k.kind == App_ && k.id == (int)Action::FxAssign) return mHost->Mode() == 2 ? 1.f : 0.f;   // the page exists for a rig, not a slot
  return 1.f;
}

bool TouchPanel::isOn(const Key& k) const {
  const PanelState& st = mHost->Panel();
  if (k.kind == MenuKey) return m_menu;
  if (k.kind == App_) return m_app.on((Action)k.id);
  if (k.kind == Mode_) return mHost->Mode() == k.id;
  if (k.kind == Button && st.rigLoaded) {
    if (k.id == (int)RackButton::Stomps) return !st.sectionMuted[0];
    if (k.id == (int)RackButton::Stack) return !st.sectionMuted[1];
    if (k.id == (int)RackButton::Effects) return !st.sectionMuted[2];
  }
  return k.kind == Button && k.id == (int)RackButton::Lock && st.lcd.locked;
}

void TouchPanel::drawKey(IGraphics& g, int i) {
  NVGcontext* vg = (NVGcontext*)mVg;
  const Key& k = kKeys[i];
  const float s = S(), x = X(k.x), y = Y(k.y), w = k.w * s, h = k.h * s, r = 7 * s;
  bool down = false;
  for (const auto& t : m_touches) down |= t.second.key == i;
  const bool tap = k.kind == Button && k.id == (int)RackButton::Tap;
  const float lit = tap ? 1.f : std::min(1.f, std::max(0.f, light(k)));
  const bool on = isOn(k) || (tap && light(k) > 0);
  const bool open = k.module >= 0 && m_drawnOpen == k.module;

  if (!down) shadow(vg, x, y, w, h, r, 5 * s, 2.5f * s, 0.55f);
  const uint32_t top = down ? 0x4A4F54 : on ? green(0.42f, 0.33f) : 0x33373B, bottom = down ? 0x3C4044 : on ? green(0.45f, 0.24f) : 0x24272A;
  fillRR(vg, x, y, w, h, r, nvgLinearGradient(vg, 0, y, 0, y + h, rgba(top), rgba(bottom)));
  fillRR(vg, x + 3 * s, y + 1.2f * s, w - 6 * s, 1.4f * s, 0.7f * s, nvgRGBAf(1, 1, 1, down ? 0.06f : 0.16f));   // light on the top edge
  nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1, h - 1, r);
  nvgStrokeColor(vg, open ? rgba(green(0.78f, 0.55f)) : nvgRGBAf(0, 0, 0, 0.8f)); nvgStrokeWidth(vg, open ? 2.6f * s : 1.2f); nvgStroke(vg);

  const bool top72 = k.y < 80 && k.module >= 0;   // module keys: the LED above the name (the stack has none, as on the device)
  const bool hasLed = top72 && k.module != (int)Module::Amp && k.module != (int)Module::Eq && k.module != (int)Module::Cab;
  if (hasLed) {
    const LedState& l = mHost->Panel().moduleLed[(size_t)k.module];
    led(vg, x + w / 2, y + 19 * s, 6.5f * s, l.on, l.rgb, pwm(0, i));
  }
  const float a = 0.32f + 0.68f * lit;   // a key without a function in the current state is dim, as its backlight on the device
  bool wordy = false;   // setup keys carry sentence-case labels ("DSP Info")
  for (const char* c = k.label; *c; ++c) wordy |= *c >= 'a' && *c <= 'z';
  const float size = k.h > 100 ? 28.f : k.h > 70 ? 26.f : wordy ? 18.5f : k.view == Menu ? 19.f : 20.f;
  const IText t(size * s, IColor((int)std::lround(255 * a), 238, 240, 240), "Roboto-Regular", EAlign::Center, EVAlign::Middle);
  std::string label = k.label;
  const int arrow = label.compare(0, 2, "< ") == 0 ? -1 : label.size() > 2 && label.compare(label.size() - 2, 2, " >") == 0 ? 1 : 0;
  if (arrow) label = arrow < 0 ? label.substr(2) : label.substr(0, label.size() - 2);
  const float aw = 0.5f * size * s, shift = arrow ? -0.75f * aw * (float)arrow : 0.f;   // arrow and name centred together
  const IRECT tr(x + shift, y + (hasLed ? 24 * s : 0), x + w + shift, y + h);
  boldText(g, t, label.c_str(), tr, wordy ? 0.f : 0.35f * s);
  if (arrow) {
    IRECT m;
    g.MeasureText(t, label.c_str(), m);
    const float edge = tr.MW() + (float)arrow * (m.W() / 2 + 0.5f * aw), cy = tr.MH();
    nvgBeginPath(vg);
    nvgMoveTo(vg, edge + (float)arrow * aw, cy);
    nvgLineTo(vg, edge, cy - 0.62f * aw);
    nvgLineTo(vg, edge, cy + 0.62f * aw);
    nvgClosePath(vg);
    nvgFillColor(vg, nvgRGBAf(0.93f, 0.94f, 0.94f, a)); nvgFill(vg);
  }
}

void TouchPanel::Draw(IGraphics& g) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  UseContext(vg);
  const float s = S();
  m_drawnOpen = m_app.openModule();
  m_drawnOn = 0;
  for (int i = 0; i < kKeyCount; ++i)
    if (kKeys[i].kind == App_ && m_app.on((Action)kKeys[i].id)) m_drawnOn |= 1u << kKeys[i].id;
  for (int b = 0; b < (int)RackButton::Count; ++b) mLight[(size_t)b] = mHost->ButtonLight((RackButton)b);

  // ground: the rack's dark powder coat without its grain, and the green field around the LCD
  nvgBeginPath(vg); nvgRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H());
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, rgba(0x1D1F21), rgba(0x101112)));
  nvgFill(vg);
  fillRR(vg, X(8), Y(86), 1384 * s, 224 * s, 10 * s, nvgLinearGradient(vg, 0, Y(86), 0, Y(310), rgba(green(0.38f, 0.21f)), rgba(green(0.40f, 0.13f))));

  DrawLcd(g);
  const LcdState& L = mHost->Panel().lcd;
  for (const auto& t : m_touches)   // a finger on a tab
    if (t.second.tab >= 0) {
      const float cw = 104 * kLcdW / 416.f;
      fillRR(vg, X(kLcdX + cw * (float)t.second.tab + 4), Y(kLcdY), (cw - 8) * s, 30 * s, 3 * s, rgba(green(0.7f, 0.35f), 0.45f));
    }

  for (int k = 0; k < (int)RackKnob::Count; ++k) {
    if (kTouchKnobs[k].cx < 0 || (m_menu && isSoftKnob(k))) continue;
    DrawKnob(g, k);
    if (isSoftKnob(k) && !L.home && L.knobLabel[(size_t)(k - (int)RackKnob::Soft1)].empty()) {   // nothing on this one: dim
      nvgBeginPath(vg); nvgCircle(vg, X(kTouchKnobs[k].cx), Y(kTouchKnobs[k].cy), 60 * s);
      nvgFillColor(vg, rgba(0x161819, 0.72f)); nvgFill(vg);
    }
    if (const char* label = kTouchKnobs[k].label)
      boldText(g, IText(16.f * s, IColor(255, 236, 237, 238), "Roboto-Regular", EAlign::Center, EVAlign::Middle), label,
               IRECT(X(kTouchKnobs[k].lx - 110), Y(kTouchKnobs[k].ly), X(kTouchKnobs[k].lx + 110), Y(kTouchKnobs[k].ly + 16)), 0.3f * s);
  }
  for (int i = 0; i < kKeyCount; ++i) if (shown(kKeys[i])) drawKey(g, i);
}

bool TouchPanel::IsDirty() {
  if (m_app.openModule() != m_drawnOpen) SetDirty(false);
  for (int i = 0; i < kKeyCount; ++i)
    if (kKeys[i].kind == App_ && m_app.on((Action)kKeys[i].id) != ((m_drawnOn >> kKeys[i].id & 1u) != 0)) { SetDirty(false); break; }
  return RackPanel::IsDirty();
}

// ---- input. Positions in design units; hit areas reach to the middle of the gaps between keys ----

int TouchPanel::keyAt(float x, float y) const {
  for (int i = 0; i < kKeyCount; ++i) {
    const Key& k = kKeys[i];
    if (shown(k) && x >= k.x - 3 && x <= k.x + k.w + 3 && y >= k.y - 3 && y <= k.y + k.h + 3) return i;
  }
  return -1;
}

int TouchPanel::knobAt(float x, float y) const {
  for (int k = 0; k < (int)RackKnob::Count; ++k) {
    const KnobDef& d = kTouchKnobs[k];
    if (d.cx < 0 || (m_menu && isSoftKnob(k))) continue;
    if (std::hypot(x - d.cx, y - d.cy) <= d.d / 2 + 20) return k;
  }
  return -1;
}

// The LCD's soft-key tabs. They are drawn 2.5 mm high; the finger gets the upper half of the screen.
int TouchPanel::tabAt(float x, float y) const {
  if (x < kLcdX - 9 || x > kLcdX + kLcdW + 9 || y < kLcdY - 12 || y > kLcdY + kLcdH / 2) return -1;
  return std::max(0, std::min(3, (int)((x - kLcdX) * 4 / kLcdW)));
}

void TouchPanel::press(const Key& k) {
  switch (k.kind) {
    case MenuKey: m_menu = !m_menu; return;
    case Button: mHost->ButtonPressed((RackButton)k.id); break;
    case Step: mHost->KnobMoved((RackKnob)k.id, k.arg); break;
    case Mode_: mHost->SetMode(k.id); break;
    case App_: m_app.run((Action)k.id); break;
  }
  if (k.closes || (k.module >= 0 && k.view == Always)) m_menu = false;   // the page it opened needs the soft knobs
}

void TouchPanel::OnMouseDown(float px, float py, const IMouseMod& mod) {
  const float x = (px - mRECT.L) / S(), y = (py - mRECT.T) / S();
  Touch t;
  t.knob = knobAt(x, y);
  if (t.knob < 0) t.tab = tabAt(x, y);
  if (t.knob < 0 && t.tab < 0) t.key = keyAt(x, y);
  if (t.knob >= 0) {
    // two taps on a knob within 400 ms, the first one not turned: back to the rig's value (as RackPanel)
    const auto now = std::chrono::steady_clock::now();
    if (t.knob == mLastKnobDown && !mKnobDragged && now - mLastKnobDownAt < std::chrono::milliseconds(400)) {
      mHost->KnobReset((RackKnob)t.knob);
      mLastKnobDown = -1;
      t.knob = -1;
    } else {
      mLastKnobDown = t.knob;
      mLastKnobDownAt = now;
      mKnobDragged = false;
    }
  } else {
    mLastKnobDown = -1;
  }
  m_touches[mod.touchID] = t;
  if (t.tab >= 0) mHost->ButtonPressed((RackButton)((int)RackButton::Soft1 + t.tab));
  if (t.key >= 0) press(kKeys[t.key]);
  SetDirty(false);
}

void TouchPanel::OnMouseDrag(float, float, float dX, float dY, const IMouseMod& mod) {
  const auto it = m_touches.find(mod.touchID);
  if (it == m_touches.end() || it->second.knob < 0) return;
  // up or right = more; the whole range is 285 units, about 3 cm on the phone. A finger never rests quite still:
  // the first 5 units only decide that this is a turn, not a tap.
  Touch& t = it->second;
  const float d = (dX - dY) / S();
  if (std::fabs(t.accum) < 5.f) {
    t.accum += d;
    if (std::fabs(t.accum) < 5.f) return;
    t.accum = 100.f;   // turning from now on
    mKnobDragged = true;
  }
  mHost->KnobMoved((RackKnob)t.knob, d * (mod.S ? 0.0005 : 0.0035));
  SetDirty(false);
}

void TouchPanel::OnMouseUp(float, float, const IMouseMod& mod) {
  m_touches.erase(mod.touchID);
  SetDirty(false);
}

void TouchPanel::OnMouseWheel(float px, float py, const IMouseMod& mod, float d) {
  const int k = knobAt((px - mRECT.L) / S(), (py - mRECT.T) / S());
  if (k >= 0) mHost->KnobMoved((RackKnob)k, d * (mod.S ? 0.002 : 0.02));
}

}  // namespace kernamp
