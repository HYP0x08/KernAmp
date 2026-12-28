// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
#include "SpeedTestView.h"

#include "AudioIo.h"

#include <unistd.h>

#include <algorithm>
#include <string>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

namespace {
constexpr float kTop = 1.25f;   // the graph's upper end
// Little margin: the usual block takes most of its time, one in a thousand takes too long, or one was so long that a card
// with the default three blocks of buffer (two are waiting when a block starts) was close to a gap. A single block a bit
// over 100 % is what that buffer is for.
bool Tight(const SpeedResult& r) { return r.typical > 0.7 || r.over * 1000 > r.blocks || r.worst > 1.5; }
}  // namespace

SpeedTestView::SpeedTestView(const IRECT& bounds, RackEngine& engine, std::function<void()> onClose)
    : OverlayView(bounds, std::move(onClose)), m_engine(engine) {}

IRECT SpeedTestView::button(int i) const {
  const float l = mRECT.L + 24 + 290.f * (float)i;
  return IRECT(l, mRECT.B - 86, l + 276, mRECT.B - 18);
}

std::string SpeedTestView::blocked() const {
  if (!LinuxAudio()) return "No audio output";
  if (access(GuitarPath().c_str(), R_OK) != 0) return "No guitar recording on this device yet";
  if (m_engine.GetStatus() != RackEngine::kReady) return "Waiting for the engine: load a rig first, or wait until it is ready";
  if (m_engine.Mode() != 2 && m_engine.Mode() != 3) return "Switch to BROWSER or PERFORM first";
  return "";
}

void SpeedTestView::Hide(bool hide) {
  if (hide && !IsHidden() && LinuxAudio()) LinuxAudio()->Test().Cancel();
  IControl::Hide(hide);
}

void SpeedTestView::OnMouseDown(float x, float y, const IMouseMod&) {
  AudioIo* audio = LinuxAudio();
  if (closed(x, y) || !audio) return;
  const bool active = audio->Test().Active();
  if (active && button(0).Contains(x, y)) audio->Test().Cancel();
  else if (!active && blocked().empty())
    for (int i = 0; i < 2; ++i)
      if (button(i).Contains(x, y)) m_error = audio->Test().Start(audio->Status().rate, i ? 600 : 30);
  SetDirty(false);
}

void SpeedTestView::Draw(IGraphics& g) {
  AudioIo* audio = LinuxAudio();
  const AudioStatus st = audio ? audio->Status() : AudioStatus();
  const SpeedResult r = audio ? audio->Test().Get() : SpeedResult();
  const std::string why = blocked();
  const float L = mRECT.L + 24, R = mRECT.R - 24, T = mRECT.T;

  std::string rig = m_engine.Settings().rigPath;
  rig = rig.substr(rig.find_last_of('/') + 1);
  if (rig.size() > 5 && rig.compare(rig.size() - 5, 5, ".kipr") == 0) rig.resize(rig.size() - 5);
  drawFrame(g, "Speed Test", Fmt("Rig: %.60s      Output: %.50s, %.1f kHz", rig.c_str(), st.usb ? st.name.c_str() : "phone (no sound card)", st.rate / 1000.0));

  // load over the test
  const IRECT gr(L + 62, T + 84, R, T + 340);
  g.FillRect(IColor(255, 26, 28, 31), gr);
  auto yOf = [&](double v) { return gr.B - gr.H() * (float)std::min(v, (double)kTop) / kTop; };
  for (int i = 0; i < (int)r.bars.size(); ++i) {
    const float v = r.bars[(size_t)i], w = gr.W() / (float)SpeedTest::kBars;
    const bool start = (double)i / SpeedTest::kBars * r.seconds < SpeedTest::kStart;
    if (v > 0) g.FillRect(start ? kDim : v > 1 ? kBad : v > 0.85 ? kTight : kGood, IRECT(gr.L + w * (float)i + 1, yOf(v), gr.L + w * (float)(i + 1) - 1, gr.B));
  }
  for (int p : {0, 50, 100}) {
    const float y = yOf(p / 100.0);
    g.DrawLine(p == 100 ? kBad : kLine, gr.L, y, gr.R, y, nullptr, p == 100 ? 2.f : 1.f);
    g.DrawText(Txt(16, p == 100 ? kBad : kDim, EAlign::Far), Fmt("%d%%", p).c_str(), IRECT(L, y - 10, gr.L - 8, y + 10));
  }

  // verdict
  std::string head, detail, note;
  IColor col = kText;
  if (r.active || r.done) {
    detail = Fmt("Typical load %.0f%%      slowest block %.0f%%      blocks over 100%%: %llu of %llu      dropouts: %llu", r.typical * 100, r.worst * 100,
                 (unsigned long long)r.over, (unsigned long long)r.blocks, (unsigned long long)r.dropouts);
    if (r.dropouts) head = Fmt("Stutters: %llu dropout%s", (unsigned long long)r.dropouts, r.dropouts == 1 ? "" : "s"), col = kBad;
    else if (Tight(r)) head = "No dropouts, but little margin", col = kTight;
    else head = "Runs smoothly", col = kGood;
    if (r.startDropouts) detail += Fmt("      at the start: %llu", (unsigned long long)r.startDropouts);
    if (r.active) head = r.played > 0 ? Fmt("Playing  %.0f / %.0f s", r.played, r.seconds) + (r.dropouts ? "   -   " + head : "") : "Starting...", col = r.dropouts ? kBad : kText;
    else if (r.blocks == 0) head = "Stopped", detail.clear(), col = kText;
    else if (r.cut) head += Fmt("   (stopped after %.0f s)", r.played);
    if (r.startDropouts) note = "Grey: the first sound after the app starts can hiccup while new code is compiled.";
    else note = st.usb ? "Tested with the sound card in use. Under 100% = the block was ready in time."
                  : "Timed in 64-frame blocks, as a sound card needs them. With a card plugged in, run it again: that tests the real path.";
  } else {
    head = why.empty() ? "Does it run without stuttering here?" : why;
    detail = "Plays a guitar recording through the current rig and times every block. Your own input is muted meanwhile.";
    note = "10 minutes shows whether the phone slows down when it gets hot.";
  }
  if (!r.active && access(GuitarPath().c_str(), R_OK) != 0) detail = "Copy a direct guitar recording (WAV) to " + GuitarPath();
  if (!r.active && !m_error.empty()) head = "Cannot start", detail = m_error, col = kBad;
  g.DrawText(Txt(36, col), head.c_str(), IRECT(L, T + 356, R, T + 406));
  g.DrawText(Txt(21, kText), detail.c_str(), IRECT(L, T + 414, R, T + 446));
  g.DrawText(Txt(18, kDim), note.c_str(), IRECT(L, T + 454, R, T + 482));

  auto key = [&](int i, const char* label, bool on) { drawKey(g, button(i), label, on); };
  if (r.active) key(0, "STOP", true);
  else {
    key(0, r.done ? "AGAIN, 30 s" : "START, 30 s", why.empty());
    key(1, "10 MINUTES", why.empty());
  }
}

}  // namespace kernamp
