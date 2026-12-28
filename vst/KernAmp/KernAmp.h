// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Andre Zaiats (Zamphenom)
// Copyright (C) 2026 KernAmp contributors (modifications)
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

#include "HostRate.h"
#include "IPlug_include_in_plug_hdr.h"
#include "ISender.h"
#include "IGraphicsPopupMenu.h"

#include "KemperCore.h"
#include "KernAmpConfig.h"
#include "panel/RackEngine.h"
#include "panel/RackPanel.h"
#if defined OS_LINUX
#include "panel/TouchPanel.h"
#include "panel/TouchRigList.h"
#include "AudioSettingsView.h"   // linux/
#include "SpeedTestView.h"
#include "SystemStatusView.h"
#endif
#include "panel/RigManagerView.h"
#include "IrConvolver.h"
#include "Dsp24.h"
#include "InputStage.h"
#include <memory>
#include <mutex>
#include "panel/DspInfoView.h"
#include "panel/EffectButtonsView.h"

#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <string>
#include <memory>
#include <thread>
#include <vector>

namespace kernamp { class RmLink; }   // Rig Manager over the network (net/RmLink.h)

const int kNumPresets = 1;

// v1a: the parameters we measured actually moving the processed amp path. Each is a real
// iPlug2 IParam (so the host gets automation lanes + MIDI mapping for free) and maps to a live
// NRPN sent via KemperCore::sendSysEx. NRPN ids are in kParamNRPN (KernAmp.cpp).
enum EParams
{
  kGain = 0,   // NRPN 1284
  kAmpVol,     // 1283
  kDefinition, // 1286
  kTube,       // 1291 (tube shape)
  kTreble,     // 1413 (tonestack treble)
  kDirectMix,  // 1295 (dry/amp blend)
  kRigVol,     // 513  (rig master volume)
  kCabinet,    // 1538 Stack/Cabinet/[EnableParam] (cabinet on/off; mirrors the panel's CABINET ON/OFF)
  // ---- above are the NRPN params (sent to the DSP); below is frontend-only ----
  kOutputGain, // output makeup gain (dB) applied AFTER the DSP; not an NRPN
  kTempoSync,  // the rig tempo (Patch/Tempo) follows the host's tempo (RackEngine host tempo)
  kLiveMode,   // Live mode: the DSP's output latency 4.4 -> 2.9 ms (RackEngine::SetLiveMode); not automatable
  kInputStage, // the Profiler's analog guitar input in front of the ADC (InputStage.h); off = the raw input before 0.2.1
  kNumParams
};
static constexpr int kNumNrpnParams = kOutputGain;  // the NRPN params are [0, kOutputGain)

enum EControlTags
{
  kCtrlStatus = 0,
  kCtrlSpectrum,  // hero spectrum analyzer (fed the amp output)
  kCtrlLoadRig,   // "Rig..." button
  kCtrlLoadUi,    // "Import kaos.bin..." button (unpacked update: panel pages, parameters, colours, factory rigs)
  kCtrlPanel,     // the rack front panel
  kCtrlRigMgr,    // rig manager list (over the panel)
  kCtrlRigMgrBtn, // "Rig Manager" button
  kCtrlDspInfo,   // DSP info page (over the panel)
  kCtrlLiveBtn,   // "Live" button (Live mode)
  kCtrlDspInfoBtn, // "DSP Info" button
  kCtrlSizeBtn,   // "Size" button: window scale menu
  kCtrlRmLinkBtn, // "RM Link" button: Rig Manager network device on / off (this instance)
  kCtrlFxButtons, // effect buttons I-IIII (the Remote's), with LEDs; right-click: assignment page
  kCtrlSegmentsBtn, // "Segments..." button: the folder with the user's DSP segment files
  kCtrlAudioStatus, // Linux app: the sound card in use (linux/main.cpp), below the status line
  kCtrlSpeedTest,  // Linux app: speed test (linux/SpeedTestView.h, over the panel)
  kCtrlAudioSettings // Linux app: sound card, block size... (linux/AudioSettingsView.h, over the panel)
};

#if defined OS_LINUX
std::string LinuxAudioStatus();   // linux/main.cpp
double LinuxAudioDelayMs();
#endif

using namespace iplug;
using namespace igraphics;

class KernAmp final : public Plugin, public kernamp::RackHost
{
public:
  KernAmp(const InstanceInfo& info);
  ~KernAmp();

  // ---- kernamp::RackHost (front panel, UI thread) ----
  const kernamp::PanelState& Panel() const override { return mRack.Model().State(); }
  double KnobValue(kernamp::RackKnob k) const override;
  void KnobMoved(kernamp::RackKnob k, double delta) override;
  void KnobReset(kernamp::RackKnob k) override;
  void ButtonPressed(kernamp::RackButton b) override;
  void ToggleRigManager();
  void ToggleDspInfo();
  void SetDspModel(const std::string& model);
  void SetTuner(bool on);
#if defined OS_LINUX
  void LayoutTouch(IGraphics* g);
  using RigListView = kernamp::TouchRigList;     // the control tagged kCtrlRigMgr
#else
  using RigListView = kernamp::RigManagerView;
#endif
  void ImportKaos(const std::string& kaosPath);   // the "Import kaos.bin..." step without the file dialog
  // Uses dir as the DSP segment folder if it holds segment files (saved, engine re-warmed); false = none there.
  bool SetSegmentFolder(const std::string& dir);
  float ButtonLight(kernamp::RackButton b) const override { return mRack.ButtonLight(b); }
  int Mode() const override { return mPanelMode; }
  void SetMode(int mode) override { mPanelMode = mode; mRack.SetMode(mode); FlushPanelWrites(); RedrawPanel(); }

  // Project state: the parameters plus this instance's rig, so every instance in a project comes back with
  // its own rig (config.json only holds the rig the last instance loaded). Reads the older params-only
  // state too.
  bool SerializeState(IByteChunk& chunk) const override;
  int UnserializeState(const IByteChunk& chunk, int startPos) override;
  // The host's copy of the parameters is made after the constructor seeded them from the rig: brought in
  // line with the rig here (see the .cpp).
  void OnHostIdentified() override;

#if IPLUG_DSP
  void ProcessBlock(sample** inputs, sample** outputs, int nFrames) override;
  // MIDI in (2026-11-19): a Program Change selects a rig (panel/MidiAssign.h). Audio thread: it only
  // stores the program number; OnIdle loads the rig through RackEngine::SelectRig on the UI thread.
  void ProcessMidiMsg(const IMidiMsg& msg) override;
  void OnActivate(bool active) override;
  void OnIdle() override;
  bool OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData) override;
  void OnUIOpen() override;
#endif

private:
  // BYOF/BYOR: prompts the user for the update file (kaos.bin) / a rig file, saves the
  // choice to KernAmpConfig, and re-configures the engine so the change takes effect. UI thread only.
  void OnLoadRigClicked();
  void OnLoadUiDataClicked();    // "Import kaos.bin...": unpack, DSP segments, factory rigs (update/); asks if no segments
  void OnChooseSegmentsClicked(); // "Segments...": the folder with the user's own DSP segment files
  void UpdateLiveButton();
  void ToggleLiveMode();
  void RequestRewarm();          // mRack.Configure(current config) + seed the mirrored host params
  // Window scale: "auto" = 1.3x shrunk to fit the screen, else the factor stored in the config (Size menu)
  float UiScale();
  void ShowSizeMenu(IControl* caller);
#if IPLUG_EDITOR
  void OnParentWindowResize(int width, int height) override;   // host size -> scale of the fixed layout
  bool ConstrainEditorResize(int& w, int& h) const override;   // keep 1400:440
#endif
  IPopupMenu mSizeMenu;
  void UpdateStatusText();
  double DspDelayMs() { return GetParam(kLiveMode)->Bool() ? 2.9 : 4.4; }   // input to output, inside the firmware
  void SetInputStage(bool on);                 // the kInputStage parameter, from the DSP Info page
  void ToggleRmLink();
  void UpdateRmLinkButton();
  void RedrawPanel();

  // ---- front panel <-> engine (UI thread); the engine side lives in kernamp::RackEngine ----
  void SeedParamsFromModel(bool fromUi);   // mirrored host params start at the loaded rig's values
  bool MirrorWrite(int nrpn, int value);   // a model write to an NRPN a host parameter mirrors
  void FlushPanelWrites();
  void SyncPanelFromParams();              // host automation of the mirrored params -> panel model
  kernamp::RackEngine mRack;
  // Rig Manager network device (created on the first idle tick; serves once the engine is warm). Declared
  // after mRack, so it is destroyed first.
  std::unique_ptr<kernamp::RmLink> mRmLink;
  int mPanelMode = 2;                      // browser
  std::string mImportNote;                 // result of the last kaos.bin import (status line)

  kernamp::Config mConfig;
  bool mConfigLoadedOnce = false;

  // Host SR <-> the fixed 44.1 kHz. A host at another rate goes through mHostRate (HostRate.h: polyphase windowed sinc,
  // streaming across blocks, ~2.3 ms); only a rate with no small integer ratio to 44.1 kHz falls back to the old
  // block-local linear interpolation.
  double mHostSampleRate = 44100.0;
  kernamp::HostRateBridge mHostRate;
  bool mHostRateOn = false;                // mHostRate is set up for the current host rate
  std::vector<double> mHrIn0, mHrIn1, mHrOut0, mHrOut1, mHrOut2;   // host-rate scratch for it
  std::chrono::steady_clock::time_point mNoAudioSince{};   // UI: kWarming without an audio block since then
  double mDspFramesAccum = 0.0;          // fractional 44.1k frames carried across blocks

  std::vector<int32_t> mDspIn;           // mono input @ 44.1k, 24-bit full scale (up to 24 dB more, see InputStage.h)
  kernamp::InputStage mInputStage;       // audio thread
  bool mInputStageOn = false;            // audio thread: kInputStage as of the last block
  int32_t GuitarWord(double x) { return mInputStageOn ? mInputStage.Process(x) : kernamp::ToDsp24(x); }
  std::vector<int32_t> mDspOutL, mDspOutR; // stereo 24-bit output @ 44.1k
  // PROFILER mode: the Return (input R -> RX slot 2) and the Send (TX slot 0 -> output R), 24-bit @ 44.1k
  std::vector<int32_t> mDspRet, mDspSend;
  std::vector<sample> mLoopBuf;          // KERNAMP_PROFLOOP: last block's Send, at the host rate

  // Parameter -> live NRPN. Sent from the audio thread only (no cross-thread race). We send a
  // param's value only when it CHANGES (coalesced, once per block), and never before the first
  // block after warm-up (so the loaded profile's values are not overwritten until the user acts).
  int mLastSent[kNumParams];             // last 14-bit value pushed per param (-1 = unsent)
  bool mParamsPrimed = false;            // mLastSent holds what the engine has, for the current engine
  uint32_t mPrimedGen = ~0u;             // engine generation the priming pass belongs to (re-prime after a rewarm)
  // What the loaded rig itself has for each mirrored param (14-bit, -1 = not in the rig), recorded when
  // the params are seeded from the rig (UI thread) and read when an engine is primed (audio thread).
  std::atomic<int> mRigValue[kNumNrpnParams];
  void SyncChangedParams(KemperCore& core);   // encode + sendSysEx changed params (audio thread)


  // ---- test driver (only when KERNAMP_UITEST / KERNAMP_TESTINPUT are set) ----
  // KERNAMP_UITEST=<script>: OnIdle replays the script's mouse events into the panel control's own
  // handlers and dumps panel state + output levels next to the script (see tests/uitest/README.md).
  // KERNAMP_TESTINPUT=<wav>: the audio input is that (mono 16/24-bit) file, looped.
  void RunUiTestStep();
  void DumpUiTestState(const std::string& name);
  std::vector<std::string> mUiTest;
  size_t mUiTestPos = 0;
  std::chrono::steady_clock::time_point mUiTestNext;
  std::string mUiTestDir;
  std::vector<float> mTestInput;
  size_t mTestInputPos = 0;
  std::vector<sample> mTestBuf;                     // audio thread, sized in OnActivate
  sample* mTestIn[2] = {nullptr, nullptr};
  void AccumulateOutput(sample** outputs, int nOut, int nFrames);
  // Impulse-response cabinet (2026-12-11, IrConvolver.h): a convolution on the main output, with the Kemper cabinet off.
  // UI thread: SetIr builds the filter and posts it; audio thread: ApplyIr adopts it and convolves. The old filter goes
  // back through mIrRetired and is freed on the UI thread (OnIdle / SetIr), never on the audio thread.
  struct IrSlot { std::unique_ptr<kernamp::IrConvolver> conv; std::string path; };
  std::string SetIr(const std::string& path, bool remember = true);              // "" = back to the Kemper cabinet; returns an error text ("" = fine)
  std::string ActiveIr() const { std::lock_guard<std::mutex> g(mIrMutex); return mIrPath; }
  void ApplyIr(sample** outputs, int nOut, int nFrames);
  void CollectIr();
  void EnforceIrCabinet();                                 // UI thread, OnIdle: a rig loaded while an IR is active keeps its cabinet off
  std::atomic<IrSlot*> mIrPending{nullptr}, mIrRetired{nullptr};
  IrSlot* mIrOld = nullptr;                                // audio thread: the filter being faded out
  bool mIrFading = false;
  int mIrFadePos = 0;
  IrSlot* mIrActive = nullptr;                             // audio thread (freed in the destructor, after the engine is released)
  mutable std::mutex mIrMutex;
  std::string mIrPath;                                     // the IR in use ("" none), guarded by mIrMutex
  double mIrRate = 0;                                      // the host rate the filter was made for
  bool mIrRestored = false;                                // a project state or the config default has been looked at
  std::string mIrRestorePath = "\x01";                      // UI thread: an IR to load from a project state ("\x01" = none pending)
  int mIrPrevCabinet = 1;                                  // the Kemper cabinet's state before the IR switched it off
  std::string mIrEnforcedRig;
  std::vector<double> mIrBuf2;                             // audio thread: the old path during a fade
  std::vector<double> mIrBuf;                              // audio thread: one channel as doubles
  std::atomic<double> mOutSumSq{0.0};               // audio thread: output energy since the last dump
  std::atomic<long> mOutFrames{0};
  std::atomic<long> mNrpnSent{0};                   // NRPNs the ring delivered (all time)
  std::atomic<int> mLastNrpn{-1}, mLastNrpnValue{-1};
  std::atomic<int> mPendingProgram{-1};             // audio -> UI: the last Program Change (0..127), -1 none
  // audio -> UI: Control Changes in order (cc << 8 | value), SPSC; dropped when full (a floorboard sends a few per press)
  static constexpr uint32_t kCcRing = 512;
  std::array<uint16_t, kCcRing> mCcRing{};
  std::atomic<uint32_t> mCcHead{0}, mCcTail{0};
  // UI thread: NRPN address / value MSB being assembled (CC 99/98, 6), -1 = none; mode before CC 31 opened the tuner
  int mNrpnMsb = -1, mNrpnLsb = -1, mNrpnValMsb = 0, mModeBeforeTuner = -1;
  void HandleMidiCC(int cc, int value);   // UI thread

  // Hero spectrum analyzer: the amp output is pushed from the audio thread; the FFT runs on the
  // main thread (OnIdle). Cheap -- it never touches the DSP.
  ISpectrumSender<2> mSender;
  // The spectrum analyzer control is not part of the panel any more: while it is not attached the sender is not fed
  // (it copied every audio block into a queue and ran an FFT on each UI idle for nothing; 2026-12-11).
  std::atomic<bool> mSpectrumActive{false};
  void SyncSpectrumUI();
  // Feed the analyzer: channel 0 = dry input, channel 1 = amp output (overlaid for comparison).
  void FeedAnalyzer(sample** inputs, sample** outputs, int nIn, int nFrames);
};
