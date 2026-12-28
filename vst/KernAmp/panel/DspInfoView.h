// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// DspInfoView: what the emulated DSP is running and how it is doing, over the rack panel.
//   Firmware   -- the Profiler generation the ARM side behaves like (click to switch), OS version and
//                 DSP build from X/Versions.xml, the ARM program build the panel data came from; the guitar input's
//                 level (click to switch, InputStage.h).
//   Program    -- the DSP segment files in use: name, words, MD5 (compare with md5sum / a manifest).
//   Engine     -- run state, the fixed engine settings, frames, instructions, MIPS, DSP load.
//   Registers  -- a live snapshot of the core's registers (taken on the audio thread between blocks).
// Refreshes a few times a second while open. UI thread only.
#pragma once

#include "RackEngine.h"

#include "IControl.h"

#include <functional>
#include <string>
#include <vector>

namespace kernamp {

class DspInfoView : public iplug::igraphics::IControl {
 public:
  // onModel: the user clicked the model (the plugin stores it and re-warms); onClose: view closed
  DspInfoView(const iplug::igraphics::IRECT& bounds, RackEngine& engine, std::function<void(const std::string&)> onModel,
              std::function<void()> onClose, float scale = 1.f);   // scale: larger text and buttons (the phone layout)

  // The guitar input: `profiler` true = as the device's analog input delivers it, false = the raw input of 0.2.0 and older
  void SetInputLevel(std::function<bool()> profiler, std::function<void(bool)> onInput) { m_input = std::move(profiler); m_onInput = std::move(onInput); }

  void Open();   // reads the segment files (MD5) and shows the view
  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  bool OnKeyDown(float x, float y, const iplug::IKeyPress& key) override;
  bool IsDirty() override;   // ~4 times a second while open (live values)

 private:
  struct Seg { std::string name; size_t words = 0; std::string md5; };
  iplug::igraphics::IRECT closeRect() const;
  iplug::igraphics::IRECT modelRect() const;
  iplug::igraphics::IRECT inputRect() const;   // the row below the model

  const float m_k;
  RackEngine& m_engine;
  std::function<void(const std::string&)> m_onModel;
  std::function<void()> m_onClose;
  std::function<bool()> m_input;
  std::function<void(bool)> m_onInput;
  std::vector<Seg> m_segs;
  std::string m_segDir;
  double m_lastDraw = 0;
};

}  // namespace kernamp
