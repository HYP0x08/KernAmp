// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RackControls: the rack panel's physical controls and the interface the drawing control talks to.
// No iPlug2 dependency, so the plugin, RackEngine and the headless tests share it.
#pragma once

#include "PanelModel.h"

namespace kernamp {

enum class RackKnob : int {
  NoiseGate, MasterVolume, Type, Browse, Gain, Volume, DelayFeedback, DelayMix, ReverbTime, ReverbMix,
  Soft1, Soft2, Soft3, Soft4, Count
};

enum class RackButton : int {
  Input, StompA, StompB, StompC, StompD, Stomps, Amp, Eq, Cab, Stack, X, Mod, Delay, Reverb, Effects, Output,
  Soft1, Soft2, Soft3, Soft4, System, Rig, Quick, Store, Undo, Redo, Exit, OnOff, Lock, Copy, Paste,
  PageLeft, PageRight, Tap, RigUp, RigDown, RigLeft, RigRight, Count
};

// What the panel needs from the plugin. UI thread only.
class RackHost {
 public:
  virtual ~RackHost() = default;
  virtual const PanelState& Panel() const = 0;
  virtual double KnobValue(RackKnob k) const = 0;          // 0..1 (endless knobs: ignored)
  virtual void KnobMoved(RackKnob k, double delta) = 0;    // delta in full-scale units
  virtual void KnobReset(RackKnob k) = 0;                   // double-click: back to the rig's value (RackEngine::ResetKnob)
  virtual void ButtonPressed(RackButton b) = 0;
  // Key backlight, 0 (dark) .. 1 (lit). On the device a key is lit when its function is available in
  // the current state; TAP flashes on the beat.
  virtual float ButtonLight(RackButton b) const = 0;
  virtual int Mode() const = 0;                            // 0 off,1 tuner,2 browser,3 perform,4 profiler
  virtual void SetMode(int mode) = 0;
};

}  // namespace kernamp
