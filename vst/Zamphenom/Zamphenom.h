// Zamphenom -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Andre Zaiats
//
// This program is free software: you can redistribute it and/or modify it under
// the terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later
// version.
//
// This program is distributed in the hope that it will be useful, but WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
// FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along with
// this program. If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include "IPlug_include_in_plug_hdr.h"
#include "ISender.h"
#include "IGraphicsPopupMenu.h"

#include "KemperCore.h"
#include "ZamphenomConfig.h"

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

const int kNumPresets = 1;

// v1a: the parameters we measured actually moving the processed amp path. Each is a real
// iPlug2 IParam (so the host gets automation lanes + MIDI mapping for free) and maps to a live
// NRPN sent via KemperCore::sendSysEx. NRPN ids are in kParamNRPN (Zamphenom.cpp).
enum EParams
{
  kGain = 0,   // NRPN 1284
  kAmpVol,     // 1283
  kDefinition, // 1286
  kTube,       // 1291 (tube shape)
  kTreble,     // 1413 (tonestack treble)
  kDirectMix,  // 1295 (dry/amp blend)
  kRigVol,     // 513  (rig master volume)
  kCabinet,    // 1536 (cabinet on/off)
  // ---- above are the NRPN params (sent to the DSP); below is frontend-only ----
  kOutputGain, // output makeup gain (dB) applied AFTER the DSP; not an NRPN
  kNumParams
};
static constexpr int kNumNrpnParams = kOutputGain;  // the NRPN params are [0, kOutputGain)

enum EControlTags
{
  kCtrlStatus = 0,
  kCtrlDbgId,     // debug panel: named-NRPN menu button (shows the selected param)
  kCtrlDbgVal,    // debug panel: value number box
  kCtrlDbgInfo,   // debug panel: selected param's range/default readout
  kCtrlSpectrum,  // hero spectrum analyzer (fed the amp output)
  kCtrlLoadFw,    // "Load Firmware..." button
  kCtrlLoadRig    // "Load Rig..." button
};

using namespace iplug;
using namespace igraphics;

class Zamphenom final : public Plugin
{
public:
  Zamphenom(const InstanceInfo& info);
  ~Zamphenom();

#if IPLUG_DSP
  void ProcessBlock(sample** inputs, sample** outputs, int nFrames) override;
  void OnActivate(bool active) override;
  void OnIdle() override;
  bool OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData) override;
  void OnUIOpen() override;
#endif

private:
  // Engine warm-up: boot the DSP from the user-configured segment directory, load the
  // user-configured rig stream, and settle -- off the audio thread (realtime) or
  // synchronously (offline). See ProcessBlock.
  void WarmCore();
  void ReleaseEngine();

  // BYOF/BYOR: prompts the user for a segment directory / rig stream file, saves the choice to
  // ZamphenomConfig, and (re)triggers WarmCore so the change takes effect. UI thread only.
  void OnLoadFirmwareClicked();
  void OnLoadRigClicked();
  void RequestRewarm();          // tears down and re-warms with the current config
  void UpdateStatusText();       // reflects mStatus/config state in the status label

  zamphenom::Config mConfig;
  bool mConfigLoadedOnce = false;

  std::unique_ptr<KemperCore> mCore;
  std::thread mWarmThread;
  std::atomic<bool> mReady{false};       // core warmed, safe for the audio thread
  bool mClaimAttempted = false;          // first-ProcessBlock claim happened
  bool mIsEngineOwner = false;           // this instance owns the (single) engine

  // UI status: 0 = not configured, 1 = warming, 2 = ready, 3 = engine-in-use (lost the
  // single-instance claim), 4 = boot/load failed (bad segDir or rig stream)
  std::atomic<int> mStatus{0};

  // Resampler / scratch state (host SR <-> fixed 44.1 kHz). v0 uses a simple block-local
  // linear resampler when the host is not at 44.1 kHz (UI notice surfaced; quality is a v1 task).
  double mHostSampleRate = 44100.0;
  double mDspFramesAccum = 0.0;          // fractional 44.1k frames carried across blocks

  std::vector<int32_t> mDspIn;           // mono 24-bit input @ 44.1k
  std::vector<int32_t> mDspOutL, mDspOutR; // stereo 24-bit output @ 44.1k

  double mBootMillis = 0.0;              // measured cold-start (diagnostic)

  // Parameter -> live NRPN. Sent from the audio thread only (no cross-thread race). We send a
  // param's value only when it CHANGES (coalesced, once per block), and never before the first
  // block after warm-up (so the loaded profile's values are not overwritten until the user acts).
  int mLastSent[kNumParams];             // last 14-bit value pushed per param (-1 = unsent)
  bool mParamsPrimed = false;            // captured current values without sending yet
  void SyncChangedParams();              // encode + sendSysEx changed params (audio thread)

  // Debug panel: send an arbitrary NRPN (id,value) for RE. The UI (main thread) produces into a
  // lock-free SPSC ring; the audio thread drains it and calls sendSysEx (no cross-thread race).
  struct DebugCmd { uint16_t id; uint16_t value; };
  static constexpr uint32_t kDbgRingSize = 64; // power of two
  DebugCmd mDbgRing[kDbgRingSize];
  std::atomic<uint32_t> mDbgHead{0};     // producer (UI)
  std::atomic<uint32_t> mDbgTail{0};     // consumer (audio)
  void PushDebugCmd(uint16_t id, uint16_t value);   // UI thread
  void DrainDebugCommands();                        // audio thread
  IPopupMenu mDbgMenu;                              // named-NRPN picker (built in the layout)
  int mDbgSelId = 1284;                             // currently selected NRPN (Stack/Amp/Gain)
  void BuildDebugMenu();                            // build the grouped named-NRPN menu (UI)

  // Hero spectrum analyzer: the amp output is pushed from the audio thread; the FFT runs on the
  // main thread (OnIdle). Cheap -- it never touches the DSP.
  ISpectrumSender<2> mSender;
  void SyncSpectrumUI();
  // Feed the analyzer: channel 0 = dry input, channel 1 = amp output (overlaid for comparison).
  void FeedAnalyzer(sample** inputs, sample** outputs, int nIn, int nFrames);
};
