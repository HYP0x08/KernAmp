// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
#include "AudioSettingsView.h"

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

AudioSettingsView::AudioSettingsView(const IRECT& bounds, std::function<double()> dspMs, std::function<void()> onClose)
    : OverlayView(bounds, std::move(onClose)), m_dspMs(std::move(dspMs)) {}

std::vector<AudioSettingsView::Row> AudioSettingsView::rows() const {
  const AudioConfig c = LinuxAudio()->Config();
  std::vector<Row> v;
  Row out{"Output", {}, ""};
  out.choices.push_back({"AUTO", c.device == "auto", [](AudioConfig& k) { k.device = "auto"; }});
  out.choices.push_back({"PHONE", c.device == "pipewire", [](AudioConfig& k) { k.device = "pipewire"; }});
  bool listed = c.device == "auto" || c.device == "pipewire";
  for (const AudioCard& card : AudioIo::Cards()) {
    if (out.choices.size() == 4) break;
    listed |= c.device == card.hw;
    out.choices.push_back({card.name.substr(0, 20), c.device == card.hw, [hw = card.hw](AudioConfig& k) { k.device = hw; }});
  }
  if (!listed) out.choices.push_back({c.device.substr(0, 20), true, [](AudioConfig&) {}});   // not plugged in, or written by hand
  out.hint = out.choices.size() > 2 ? "" : "AUTO: a USB sound card as soon as one is plugged in, else the phone";
  v.push_back(std::move(out));

  auto numbers = [&](const char* label, int AudioConfig::*field, std::initializer_list<int> values, const char* hint, const char* unit = "") {
    Row r{label, {}, hint};
    bool found = false;
    for (int n : values) {
      found |= c.*field == n;
      r.choices.push_back({std::to_string(n) + unit, c.*field == n, [field, n](AudioConfig& k) { k.*field = n; }});
    }
    if (!found) r.choices.push_back({std::to_string(c.*field) + unit, true, [](AudioConfig&) {}});   // written by hand
    v.push_back(std::move(r));
  };
  numbers("Card: block size", &AudioConfig::period, {32, 64, 128, 256}, "Frames. Smaller = less delay, more load");
  numbers("Card: buffer", &AudioConfig::periods, {2, 3, 4, 6}, "Blocks. More = safer, more delay", " blocks");
  numbers("Card: sample rate", &AudioConfig::rate, {44100, 48000}, "44100 is the DSP's own: 2.3 ms less delay");
  numbers("Card: guitar input", &AudioConfig::input, {1, 2, 3, 4}, "");
  numbers("Phone: block size", &AudioConfig::speaker, {128, 256, 512}, "Frames. 256 held without a gap, 128 only just");
  return v;
}

IRECT AudioSettingsView::cell(int row, int i, int) const {
  const float w = row == 0 ? 222.f : 150.f, l = mRECT.L + 236 + (w + 10) * (float)i, t = mRECT.T + 76 + 76.f * (float)row;
  return IRECT(l, t, l + w, t + 64);
}

void AudioSettingsView::OnMouseDown(float x, float y, const IMouseMod&) {
  if (closed(x, y) || !LinuxAudio()) return;
  const std::vector<Row> v = rows();
  for (int r = 0; r < (int)v.size(); ++r)
    for (int i = 0; i < (int)v[(size_t)r].choices.size(); ++i) {
      const Choice& c = v[(size_t)r].choices[(size_t)i];
      if (c.on || !cell(r, i, 0).Contains(x, y)) continue;
      AudioConfig cfg = LinuxAudio()->Config();
      c.set(cfg);
      LinuxAudio()->Configure(cfg);
    }
  SetDirty(false);
}

void AudioSettingsView::Draw(IGraphics& g) {
  drawFrame(g, "Audio", "A tap applies at once and is saved");
  if (!LinuxAudio()) return;
  const std::vector<Row> v = rows();
  for (int r = 0; r < (int)v.size(); ++r) {
    const Row& row = v[(size_t)r];
    const IRECT first = cell(r, 0, 0), last = cell(r, (int)row.choices.size() - 1, 0);
    g.DrawText(Txt(21, kText), row.label, IRECT(mRECT.L + 24, first.T, first.L - 6, first.B));
    for (int i = 0; i < (int)row.choices.size(); ++i)
      drawKey(g, cell(r, i, 0), row.choices[(size_t)i].label, true, row.choices[(size_t)i].on, r == 0 && i > 1 ? 19.f : 22.f);
    g.DrawText(Txt(18, kDim), row.hint, IRECT(last.R + 20, first.T, mRECT.R - 16, first.B));
  }

  const AudioStatus s = LinuxAudio()->Status();
  const float y = mRECT.T + 540;
  std::string use, delay;
  if (s.usb) {
    const double dsp = m_dspMs();
    use = Fmt("In use: %s, direct (ALSA), %.1f kHz, %d x %d frames, dropouts: %llu", s.name.c_str(), s.rate / 1000.0, s.period, s.periods, (unsigned long long)s.xruns);
    delay = Fmt("Delay from input to output: buffer %.1f ms + DSP %.1f ms%s = %.1f ms, plus the card's converters", s.outMs, dsp,
                s.convMs > 0 ? " + rate conversion 2.3 ms" : "", s.outMs + dsp + s.convMs);
  } else {
    use = Fmt("In use: phone output through PipeWire, %.1f kHz, %d frames. No guitar input without a sound card", s.rate / 1000.0, s.period);
    if (s.outMs > 0)
      delay = Fmt("Delay: phone output %.1f ms (as PipeWire reports it) + DSP %.1f ms + rate conversion %.1f ms = %.1f ms", s.outMs, m_dspMs(), s.convMs,
                  s.outMs + m_dspMs() + s.convMs);
  }
  if (!s.error.empty()) delay = s.error;
  g.DrawText(Txt(20, kText), use.c_str(), IRECT(mRECT.L + 24, y, mRECT.R - 24, y + 32));
  g.DrawText(Txt(18, s.error.empty() ? kDim : kTight), delay.c_str(), IRECT(mRECT.L + 24, y + 36, mRECT.R - 24, y + 66));
}

}  // namespace kernamp
