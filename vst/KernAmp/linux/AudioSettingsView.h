// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// AudioSettingsView: MENU > Audio..., over the panel: output device, block size, buffer, sample rate, guitar input. A
// tap applies at once (the sound stops for a moment, the rig stays loaded) and is saved to audio.conf. UI thread only.
#pragma once

#include "OverlayView.h"

#include "AudioIo.h"

#include <vector>

namespace kernamp {

class AudioSettingsView : public OverlayView {
 public:
  // dspMs: the engine's own delay right now (Live mode changes it)
  AudioSettingsView(const iplug::igraphics::IRECT& bounds, std::function<double()> dspMs, std::function<void()> onClose);
  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;

 private:
  struct Choice { std::string label; bool on; std::function<void(AudioConfig&)> set; };
  struct Row { const char* label; std::vector<Choice> choices; const char* hint; };
  std::vector<Row> rows() const;
  iplug::igraphics::IRECT cell(int row, int i, int count) const;

  std::function<double()> m_dspMs;
};

}  // namespace kernamp
