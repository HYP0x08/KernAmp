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

#include "KernAmp.h"
#include "update/FirmwareImport.h"
#include "panel/MidiAssign.h"
#ifdef KERNAMP_RIGMANAGER_NET
#include "net/RmLink.h"   // Rig Manager over the network (not on Windows yet: BSD sockets)
#else
namespace kernamp { class RmLink {}; }
#endif

#include <fstream>

// generated from resources/fonts (CMakeLists.txt): the UI font, for when the resource lookup fails
extern const unsigned char* const kUiFontData;
extern const int kUiFontSize;
#include "IPlug_include_in_plug_src.h"
#include "IControls.h"
#include "IVNumberBoxControl.h"
#include "IVSpectrumAnalyzerControl.h"


#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

// ---- constants -------------------------------------------------------------

static constexpr double kDspSampleRate = 44100.0;   // fixed internal DSP rate
static constexpr double k24BitScale = 8388608.0;    // 2^23
// Frontend Output gain (kOutputGain) after the DSP: a leveling stage, NOT part of the emulation.
// It used to default to +26 dB, set when the engine's main output sat near -40 dBFS. Since the engine
// fixes of 2026-11-18 the main output is at its real level (RMS about -20..-30 dBFS, peaks about
// -7..-14 dBFS with a -12 dB DI), and the UI test driver measured the old default driving the plugin
// output to an RMS of +4.5 dBFS -- clipping. 0 dB now; the range allows +-24 dB of trim.
static constexpr double kDefaultOutputDb = 0.0;

// ---- parameter -> NRPN map --------------------------------------------------
// Indexed by EParams. These 8 NRPNs are the ones measured to move the processed amp path.
// Values are 14-bit (0..16383); kCabinet is a 0/1 toggle.
static const int kParamNRPN[kNumNrpnParams] = {
  1284, // kGain
  1283, // kAmpVol
  1286, // kDefinition
  1291, // kTube
  1414, // kTreble -- was 1413, which is Stack/Tonestack/Middle: measured 2026-11-18 (6505 #2,
        //   Guitar DI): 1413 moves 200 Hz-2.5 kHz by ~2.4 dB, 1414 moves 2.5-16 kHz by up to 11 dB
  1295, // kDirectMix
  513,  // kRigVol
  1538, // kCabinet: Stack/Cabinet/[EnableParam] (CabEnabled). 1536 is the cabinet Type, 1537 "Enabled" -- neither
        // changes the sound; 1538 does (2026-11-19: cab off = +18..+35 dB above 5 kHz on Crunch). Until then this
        // parameter sent 1536 and did nothing.
};

// Encode a single NRPN parameter change as on-wire SysEx (matches kwire.py enc_single,
// func 0x0B "WriteSingle", slot 0). 8 bytes.
static inline void EncSingle(uint8_t out[8], int id, int value)
{
  out[0] = 0xF4;
  out[1] = 0x0B;
  out[2] = 0x00;
  out[3] = (uint8_t)((id >> 7) & 0x7F);
  out[4] = (uint8_t)(id & 0x7F);
  out[5] = (uint8_t)((value >> 7) & 0x7F);
  out[6] = (uint8_t)(value & 0x7F);
  out[7] = 0xF7;
}

// ---- helpers ---------------------------------------------------------------

// Test driver input (KERNAMP_TESTINPUT): a mono 16/24-bit PCM WAV as floats; empty on any problem.
static std::vector<float> LoadMonoWav(const char* path)
{
  std::vector<float> out;
  std::ifstream f(path, std::ios::binary);
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < 44 || memcmp(b.data(), "RIFF", 4) != 0) return out;
  size_t i = 12;
  int ch = 1, bits = 16;
  while (i + 8 <= b.size())
  {
    const uint32_t n = b[i + 4] | (b[i + 5] << 8) | (b[i + 6] << 16) | ((uint32_t)b[i + 7] << 24);
    if (!memcmp(&b[i], "fmt ", 4) && i + 24 <= b.size()) { ch = b[i + 10]; bits = b[i + 22]; }
    if (!memcmp(&b[i], "data", 4))
    {
      const size_t step = (size_t)ch * (bits / 8), end = std::min(b.size(), i + 8 + (size_t)n);
      for (size_t k = i + 8; k + step <= end; k += step)
      {
        if (bits == 24) { int32_t v = (b[k] | (b[k + 1] << 8) | (b[k + 2] << 16)); if (v & 0x800000) v -= 0x1000000; out.push_back(v / 8388608.f); }
        else if (bits == 16) out.push_back((int16_t)(b[k] | (b[k + 1] << 8)) / 32768.f);
      }
      break;
    }
    i += 8 + n + (n & 1);
  }
  return out;
}


static inline int32_t ToDsp24(double x) { return kernamp::ToDsp24(x, k24BitScale); }   // Dsp24.h: NaN = 0

static inline sample FromDsp24(int32_t v, double gain)
{
  return (sample)((double)v / k24BitScale * gain);
}


// ---- construction ----------------------------------------------------------

KernAmp::KernAmp(const InstanceInfo& info)
: Plugin(info, MakeConfig(kNumParams, kNumPresets))
{
  // NOTE: nothing heavy here -- no DSP, no threads, never throws (scanner safety).
  kernamp::LoadConfig(mConfig);   // best-effort; leaves mConfig empty if no file yet
  // starred rigs live in config.json (the rig files' own "Favourite" text is an owner name, see RackEngine::rigInfo)
  mRack.SetFavourites(mConfig.favouriteRigs,
    [this](const std::string& favs) { mConfig.favouriteRigs = favs; kernamp::SaveConfig(mConfig); });
  mConfigLoadedOnce = true;
  mIrBuf.resize(8192);
  mIrBuf2.resize(8192);   // the IR stage's scratch: sized here so the audio thread rarely has to grow it (ApplyIr)

  // Parameters (host automation + MIDI map come for free). Continuous ones display as 0..100 %
  // and map to the NRPN 14-bit range; Cabinet is a bypass toggle. Defaults are neutral -- they are
  // NOT pushed to the engine until the user moves the control (see SyncChangedParams).
  GetParam(kGain)->InitDouble("Gain", 50., 0., 100., 0.1, "%");
  GetParam(kAmpVol)->InitDouble("Amp Volume", 50., 0., 100., 0.1, "%");
  GetParam(kDefinition)->InitDouble("Definition", 50., 0., 100., 0.1, "%");
  GetParam(kTube)->InitDouble("Tube Shape", 50., 0., 100., 0.1, "%");
  GetParam(kTreble)->InitDouble("Treble", 50., 0., 100., 0.1, "%");
  GetParam(kDirectMix)->InitDouble("Direct Mix", 50., 0., 100., 0.1, "%");
  GetParam(kRigVol)->InitDouble("Rig Volume", 100., 0., 100., 0.1, "%");
  GetParam(kCabinet)->InitBool("Cabinet", false);
  GetParam(kOutputGain)->InitGain("Output", kDefaultOutputDb, -24., 24., 0.1);  // frontend trim
  // On: the rig tempo follows the host's tempo (what tempo synced delays / modulation use), and TAP only
  // moves the beat. Off: the rig's own tempo and TAP, as before. Not a rig parameter.
  GetParam(kTempoSync)->InitBool("Tempo Sync", true);
  // Live mode (2026-11-19): saved with the project, not automatable (switching it re-warms the engine)
  GetParam(kLiveMode)->InitBool("Live Mode", false, "", IParam::kFlagCannotAutomate);
  // The Profiler's analog guitar input (2026-12-28, InputStage.h): a DI drives the amp as it does on the device. Off = the
  // input as it was before (12 dB lower in the bass, 20 dB in the treble), which projects saved before this keep.
  GetParam(kInputStage)->InitBool("Kemper Input Level", true, "", IParam::kFlagCannotAutomate);

  for (int p = 0; p < kNumNrpnParams; ++p) { mLastSent[p] = -1; mRigValue[p].store(-1); }

  // Panel data + rig (cheap file parsing, never throws by design; no threads, no engine -- the engine
  // is claimed and warmed by the first audio block).
  {
    kernamp::RackSettings rs;
    rs.segDir = mConfig.segDir;
    rs.fwDir = mConfig.fwDir;
  rs.model = mConfig.model;
    rs.model = mConfig.model;
    rs.rigPath = mConfig.rigStream;
    mRack.SetPedalLinks(mConfig.pedalLinks);   // SYSTEM > pedal links, a device setting (config.json)
    mRack.Configure(rs);
    SeedParamsFromModel(false);
  }
  mRack.onSent = [this](int n, int v) {   // audio thread; feeds the test driver's dumps
    mNrpnSent.fetch_add(1, std::memory_order_relaxed);
    mLastNrpn.store(n, std::memory_order_relaxed);
    mLastNrpnValue.store(v, std::memory_order_relaxed);
  };
  if (const char* t = getenv("KERNAMP_UITEST"))
  {
    std::ifstream f(t);
    for (std::string line; std::getline(f, line);) if (!line.empty() && line[0] != '#') mUiTest.push_back(line);
    const std::string sp = t;
    mUiTestDir = sp.substr(0, sp.find_last_of('/') + 1);
    mUiTestNext = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  }
  if (const char* w = getenv("KERNAMP_TESTINPUT"))
    mTestInput = LoadMonoWav(w);

#if IPLUG_EDITOR
  mMakeGraphicsFunc = [&]() {
    return MakeGraphics(*this, PLUG_WIDTH, PLUG_HEIGHT, PLUG_FPS, UiScale());
  };

  mLayoutFunc = [&](IGraphics* pGraphics) {
#if !defined OS_LINUX   // the phone app fills its window: a finger at the corner must not resize it
    pGraphics->AttachCornerResizer(EUIResizerMode::Scale, false);
#endif
    pGraphics->SetScaleConstraints(0.4f, 2.0f);
    pGraphics->AttachPanelBackground(IColor(255, 12, 12, 13));
    // the panel's UI font: from the plug-in's resources, else the copy compiled into the binary
    if (!pGraphics->LoadFont("Roboto-Regular", ROBOTO_FN))
      pGraphics->LoadFont("Roboto-Regular", const_cast<unsigned char*>(kUiFontData), kUiFontSize);
    const IRECT b = pGraphics->GetBounds();

#if defined OS_LINUX
    LayoutTouch(pGraphics);
    return;
#endif

    // The rack front panel: LEDs and LCD follow the panel model, which reads the user's own
    // firmware resources (fwDir) and rig -- see panel/PanelModel.h.
    pGraphics->AttachControl(new kernamp::RackPanel(b.GetFromTop(kernamp::RackPanel::kH), this), kCtrlPanel);

    // Bottom bar: BYOF/BYOR paths, status, and the NRPN debug sender.
    const IRECT bar = b.GetFromBottom(b.H() - kernamp::RackPanel::kH).GetPadded(-6.f);
    const IVStyle kStyle = DEFAULT_STYLE
      .WithColor(kBG, IColor(255, 34, 36, 40))
      .WithColor(kFG, IColor(255, 60, 64, 72))
      .WithColor(kPR, IColor(255, 255, 165, 0))
      .WithColor(kFR, IColor(255, 80, 84, 94))
      .WithColor(kHL, IColor(60, 255, 255, 255))
      .WithLabelText(IText(12.f, COLOR_WHITE))
      .WithValueText(IText(12.f, COLOR_WHITE))
      .WithDrawShadows(false)
      .WithShowLabel(false);
    auto cell = [&](float l, float w) { return IRECT(bar.L + l, bar.T, bar.L + l + w, bar.B); };
    // Every button returns to its idle look after the click: IVButtonControl shows "pressed" from mouse-down
    // until its click animation ends, and an action of our own starts no animation -- so (until
    // 2026-11-19) the buttons stayed orange. The splash animation ends the press.
    auto click = [](std::function<void()> f) { return [f](IControl* c) { SplashClickActionFunc(c); f(); }; };
    pGraphics->AttachControl(new IVButtonControl(cell(0, 130), click([this] { OnLoadUiDataClicked(); }),
      "Import kaos.bin...", kStyle.WithShowLabel(true), true), kCtrlLoadUi);
    // the DSP segment folder: set by the import; this picks another one (e.g. when the import could not take them)
    pGraphics->AttachControl(new IVButtonControl(cell(136, 100), click([this] { OnChooseSegmentsClicked(); }),
      "Segments...", kStyle.WithShowLabel(true), true), kCtrlSegmentsBtn);
    float x = 242.f;
    pGraphics->AttachControl(new IVButtonControl(cell(x, 90), click([this] { OnLoadRigClicked(); }),
      "Rig...", kStyle.WithShowLabel(true), true), kCtrlLoadRig);
    x += 96.f;
    pGraphics->AttachControl(new IVButtonControl(cell(x, 110), click([this] { ToggleRigManager(); }),
      "Rig Manager", kStyle.WithShowLabel(true), true), kCtrlRigMgrBtn);
    x += 116.f;
    pGraphics->AttachControl(new IVButtonControl(cell(x, 90), click([this] { ToggleDspInfo(); }),
      "DSP Info", kStyle.WithShowLabel(true), true), kCtrlDspInfoBtn);
    x += 96.f;
    // status: engine state, firmware version, DSP load (the NRPN debug sender was removed 2026-11-19)
    pGraphics->AttachControl(new IVButtonControl(cell(x, 80), [this](IControl* c) { SplashClickActionFunc(c); ShowSizeMenu(c); },
      "Size...", kStyle.WithShowLabel(true), true), kCtrlSizeBtn);
    x += 88.f;
    // Live mode (2026-11-19): the "Live Mode" parameter
    pGraphics->AttachControl(new IVButtonControl(cell(x, 90), click([this] { ToggleLiveMode(); }),
      "Live: Off", kStyle.WithShowLabel(true), true), kCtrlLiveBtn);
    x += 96.f;
    float statusL = x;
#ifdef KERNAMP_RIGMANAGER_NET
    // Rig Manager network device: off until turned on here (per instance, not saved; 2026-11-19)
    pGraphics->AttachControl(new IVButtonControl(cell(x, 120), click([this] { ToggleRmLink(); }),
      "RM Link: Off", kStyle.WithShowLabel(true), true), kCtrlRmLinkBtn);
    statusL = x + 128.f;
#endif
    // effect buttons I-IIII (2026-11-21): the Remote / Stage keys the rack panel lacks (panel/EffectButtonsView.h)
    pGraphics->AttachControl(new kernamp::EffectButtonsView(cell(statusL, 184), mRack, [this] { FlushPanelWrites(); RedrawPanel(); }),
                             kCtrlFxButtons);
    statusL += 192.f;
    pGraphics->AttachControl(new ITextControl(cell(statusL, bar.W() - statusL), "not configured",
      IText(13.f, IColor(255, 200, 204, 210), nullptr, EAlign::Near)), kCtrlStatus);

    // Rig manager: the rig folder as a list over the rack panel (Rig Manager button toggles it)
    auto* rigMgr = new kernamp::RigManagerView(b.GetFromTop(kernamp::RackPanel::kH), mRack, [this]() { RedrawPanel(); },
      [this]() { return mConfig.rigLocations; },
      [this](const std::string& locs) { mConfig.rigLocations = locs; kernamp::SaveConfig(mConfig); });
    {
      kernamp::LibraryHost host;
      host.getIrLocations = [this]() { return mConfig.irLocations; };
      host.setIrLocations = [this](const std::string& v) { mConfig.irLocations = v; kernamp::SaveConfig(mConfig); };
      host.activeIr = [this]() { return ActiveIr(); };
      host.loadIr = [this](const std::string& path) { return SetIr(path); };
      host.getColumns = [this]() { return mConfig.libraryColumns; };
      host.setColumns = [this](const std::string& v) { mConfig.libraryColumns = v; kernamp::SaveConfig(mConfig); };
      rigMgr->SetHost(std::move(host));
    }
    pGraphics->AttachControl(rigMgr, kCtrlRigMgr);
    rigMgr->Hide(true);
    // DSP info: firmware / program / engine / registers, over the panel (DSP Info button)
    auto* dspInfo = new kernamp::DspInfoView(b.GetFromTop(kernamp::RackPanel::kH), mRack,
      [this](const std::string& model) { SetDspModel(model); },
      [this]() { RedrawPanel(); });
    dspInfo->SetInputLevel([this] { return GetParam(kInputStage)->Bool(); }, [this](bool on) { SetInputStage(on); });
    pGraphics->AttachControl(dspInfo, kCtrlDspInfo);
    dspInfo->Hide(true);

    UpdateStatusText();
    UpdateRmLinkButton();
    UpdateLiveButton();
  };
#endif
}

#if defined OS_LINUX
// The phone app's layout (panel/TouchPanel.h): the panel is the whole window (PLUG_HEIGHT 630); the effect keys, the
// two status lines, battery and CPU (linux/SystemStatusView.h) and the views over it are the plug-in's own controls, as on the desktop.
void KernAmp::LayoutTouch(IGraphics* g)
{
  using kernamp::TouchPanel;
  using A = TouchPanel::Action;
  g->EnableMultiTouch(true);
  const IRECT b = g->GetBounds();
  TouchPanel::App app;
  app.openModule = [this] { return (int) mRack.Model().OpenModule(); };
  app.on = [this](A a) {
    switch (a)
    {
      case A::Tuner: return mPanelMode == 1;
      case A::Live: return GetParam(kLiveMode)->Bool();
#ifdef KERNAMP_RIGMANAGER_NET
      case A::RmLink: return mRmLink && mRmLink->Enabled();
#endif
      default: return false;
    }
  };
  app.run = [this](A a) {
    switch (a)
    {
      case A::Tuner: SetTuner(mPanelMode != 1); break;
      case A::RigList: ToggleRigManager(); break;
      case A::Live: ToggleLiveMode(); break;
      case A::Import: OnLoadUiDataClicked(); break;
      case A::Segments: OnChooseSegmentsClicked(); break;
      case A::RigFile: OnLoadRigClicked(); break;
      case A::DspInfo: ToggleDspInfo(); break;
      case A::RmLink: ToggleRmLink(); break;
      case A::SpeedTest: if (IControl* v = GetUI()->GetControlWithTag(kCtrlSpeedTest)) v->Hide(false); break;
      case A::Audio: if (IControl* v = GetUI()->GetControlWithTag(kCtrlAudioSettings)) v->Hide(false); break;
      case A::FxAssign: mRack.OpenEffectButtonPage(0); break;   // then a tap on II / III / IIII opens that key's page
    }
  };
  g->AttachControl(new TouchPanel(b, this, std::move(app)), kCtrlPanel);
  auto* fx = new kernamp::EffectButtonsView(IRECT(8.f, TouchPanel::kPlayTop, TouchPanel::kFxRight, TouchPanel::kPlayBottom), mRack,
                                            [this] { FlushPanelWrites(); RedrawPanel(); });
  fx->SetTouch();
  g->AttachControl(fx, kCtrlFxButtons);
  const IText text(16.f, IColor(255, 190, 194, 200), nullptr, EAlign::Near);
  const float top = TouchPanel::kPlayBottom + 7.f, bottom = TouchPanel::kTouchH - 5.f;
  // Battery and CPU keep clear of the screen's round corner; the texts share the rest. Measured in this font: 582 units for
  // the engine line with LIVE and "RM: waiting for Rig Manager", 452 for a card with a long name and a MIDI port.
  const float sysR = 1374.f, sysL = sysR - kernamp::SystemStatusView::kWidth, mid = 650.f;
  g->AttachControl(new kernamp::LineText(IRECT(14.f, top, mid - 10.f, bottom), "", text), kCtrlStatus);
  g->AttachControl(new kernamp::LineText(IRECT(mid + 10.f, top, sysL - 14.f, bottom), "", text.WithAlign(EAlign::Far)), kCtrlAudioStatus);
  g->AttachControl(new kernamp::SystemStatusView(IRECT(sysL, top, sysR, bottom)));

  auto* rigMgr = new kernamp::TouchRigList(b, mRack, [this] { RedrawPanel(); });
  g->AttachControl(rigMgr, kCtrlRigMgr);
  rigMgr->Hide(true);
  auto* dspInfo = new kernamp::DspInfoView(b, mRack, [this](const std::string& model) { SetDspModel(model); }, [this] { RedrawPanel(); }, 1.4f);
  dspInfo->SetInputLevel([this] { return GetParam(kInputStage)->Bool(); }, [this](bool on) { SetInputStage(on); });
  g->AttachControl(dspInfo, kCtrlDspInfo);
  dspInfo->Hide(true);
  auto* speed = new kernamp::SpeedTestView(b, mRack, [this] { RedrawPanel(); });
  g->AttachControl(speed, kCtrlSpeedTest);
  speed->Hide(true);
  auto* audio = new kernamp::AudioSettingsView(b, [this] { return DspDelayMs(); }, [this] { RedrawPanel(); });
  g->AttachControl(audio, kCtrlAudioSettings);
  audio->Hide(true);
  UpdateStatusText();
}
#endif

// MK1 / MK2 (DSP Info): stored, engine re-warmed
void KernAmp::SetInputStage(bool on)
{
  GetParam(kInputStage)->Set(on ? 1.0 : 0.0);
  SendParameterValueFromUI(kInputStage, on ? 1.0 : 0.0);   // the host saves it with the project
}

void KernAmp::SetDspModel(const std::string& model)
{
  mConfig.model = model;
  kernamp::SaveConfig(mConfig);
  RequestRewarm();
}

// "RM Link": this instance becomes the Rig Manager network device (net/RmLink.h). Off by default
// (owner, 2026-11-19): several instances must not all announce themselves, and Rig Manager writes an
// autobackup of the device every time one connects. Turning it on here turns it off in the instance
// that had it (one device per process).
void KernAmp::ToggleRmLink()
{
#ifdef KERNAMP_RIGMANAGER_NET
  if (!mRmLink) mRmLink = std::make_unique<kernamp::RmLink>(this);
  mRmLink->SetEnabled(!mRmLink->Enabled());
  UpdateRmLinkButton();
  UpdateStatusText();
#endif
}

void KernAmp::UpdateRmLinkButton()
{
#ifdef KERNAMP_RIGMANAGER_NET
  IGraphics* g = GetUI();
  auto* b = g ? dynamic_cast<IVButtonControl*>(g->GetControlWithTag(kCtrlRmLinkBtn)) : nullptr;
  if (!b) return;
  const bool on = mRmLink && mRmLink->Enabled();
  const char* want = on ? "RM Link: On" : "RM Link: Off";
  if (strcmp(b->GetLabelStr(), want) != 0)
  {
    b->SetLabelStr(want);
    b->SetColor(kFG, on ? IColor(255, 40, 110, 66) : IColor(255, 60, 64, 72));   // kFG = the face (kBG is hidden)
    b->SetDirty(false);
  }
#endif
}

void KernAmp::ToggleDspInfo()
{
  IGraphics* g = GetUI();
  if (!g) return;
  auto* v = dynamic_cast<kernamp::DspInfoView*>(g->GetControlWithTag(kCtrlDspInfo));
  if (!v) return;
  if (auto* rm = g->GetControlWithTag(kCtrlRigMgr)) rm->Hide(true);
  if (v->IsHidden()) v->Open();
  else v->Hide(true);
  RedrawPanel();
}

void KernAmp::ToggleRigManager()
{
  IGraphics* g = GetUI();
  if (!g) return;
  auto* v = dynamic_cast<RigListView*>(g->GetControlWithTag(kCtrlRigMgr));
  if (!v) return;
  if (auto* di = g->GetControlWithTag(kCtrlDspInfo)) di->Hide(true);
  if (v->IsHidden()) v->Open();
  else v->Hide(true);
  RedrawPanel();
}

KernAmp::~KernAmp()
{
  mRack.Release();
  delete mIrPending.exchange(nullptr);
  delete mIrRetired.exchange(nullptr);
  delete mIrActive;
  mIrActive = nullptr;
  delete mIrOld;
  mIrOld = nullptr;
}

// ---- impulse-response cabinet -----------------------------------------------------------------------------------------
// 2026-12-11 (owner: "drag an IR ... and it loads"): the filter runs on the main output after the DSP, the Kemper cabinet is
// switched off while it is used (a Kemper cabinet profile cannot be made from an IR, see IrConvolver.h). Choosing a rig's
// cabinet (library view: Use as Cabinet), or "Kemper Cabinet", takes the IR out again and gives the cabinet its previous state.
void KernAmp::CollectIr()
{
  delete mIrRetired.exchange(nullptr);
}

std::string KernAmp::SetIr(const std::string& path, bool remember)
{
  CollectIr();
  const std::string before = ActiveIr();
  std::unique_ptr<IrSlot> slot(new IrSlot);
  if (!path.empty())
  {
    kernamp::IrData ir;
    std::string err;
    // the DSP's output is at the host's rate once resampled (HostRate); the filter is made for that rate
    if (!kernamp::LoadIr(path, mHostSampleRate > 0 ? mHostSampleRate : GetSampleRate(), ir, err)) return err.empty() ? "cannot read it" : err;
    slot->conv.reset(new kernamp::IrConvolver(ir.taps));
    slot->path = path;
  }
  if (before.empty() && !path.empty())   // the Kemper cabinet goes off, and comes back to this value on clearing
  {
    mIrPrevCabinet = GetParam(kCabinet)->Value() > 0.5 ? 1 : 0;
    MirrorWrite(kParamNRPN[kCabinet], 0);
  }
  else if (!before.empty() && path.empty())
    MirrorWrite(kParamNRPN[kCabinet], mIrPrevCabinet);
  {
    std::lock_guard<std::mutex> g(mIrMutex);
    mIrPath = path;
  }
  mIrEnforcedRig = mRack.Settings().rigPath;
  delete mIrPending.exchange(slot.release());   // a filter the audio thread never took is simply replaced
  mIrRate = mHostSampleRate;
  if (remember) { mConfig.irSelected = path; kernamp::SaveConfig(mConfig); }
  SyncPanelFromParams();
  RedrawPanel();
  return std::string();
}

void KernAmp::EnforceIrCabinet()
{
  CollectIr();
  if (!mIrRestored)   // a new instance: the IR the library view last chose (config.json is the default, as for rigs)
  {
    mIrRestored = true;
    mIrRestorePath = mConfig.irSelected;
  }
  if (mIrRestorePath != "\x01")
  {
    const std::string want = mIrRestorePath;
    mIrRestorePath = "\x01";   // handled (whatever the outcome: an IR file that is gone must not be retried every tick)
    if (want.empty() && !ActiveIr().empty()) SetIr("", false);   // the project says: Kemper cabinet
    else if (!want.empty() && ActiveIr().empty() && std::ifstream(want, std::ios::binary).good())
    {
      if (SetIr(want, false).empty()) mIrPrevCabinet = 1;
    }
  }
  // the host rate changed since the filter was made: build it again (the same file, the cabinet switch untouched)
  if (!ActiveIr().empty() && mHostSampleRate > 0 && std::fabs(mHostSampleRate - mIrRate) > 0.5) SetIr(ActiveIr(), false);
  if (ActiveIr().empty() || mRack.GetStatus() != kernamp::RackEngine::kReady || !mRack.PendingRig().empty()) return;
  const std::string& rig = mRack.Settings().rigPath;
  if (rig == mIrEnforcedRig) return;   // the same rig: whatever the user did with the CABINET switch since stays
  mIrEnforcedRig = rig;
  if (GetParam(kCabinet)->Value() > 0.5) MirrorWrite(kParamNRPN[kCabinet], 0);
}

void KernAmp::ApplyIr(sample** outputs, int nOut, int nFrames)
{
  // A fade from the old cabinet (an IR, or the Kemper cabinet = null) to the new one takes ~20 ms; a filter that arrives
  // while one is fading waits in mIrPending until it is done.
  const int fadeLen = std::max(1, (int)((mHostSampleRate > 0 ? mHostSampleRate : 44100.0) * 0.020));
  if (!mIrFading && !mIrOld && !mIrRetired.load(std::memory_order_acquire) && mIrPending.load(std::memory_order_acquire))
    if (IrSlot* p = mIrPending.exchange(nullptr))
    {
      mIrOld = mIrActive;
      mIrActive = p;
      mIrFading = true;
      mIrFadePos = 0;
    }
  if (!mIrActive && !mIrOld) return;
  if (nOut < 1) return;
  if ((int)mIrBuf.size() < nFrames) mIrBuf.resize((size_t)std::max(nFrames, 8192));
  if ((int)mIrBuf2.size() < nFrames) mIrBuf2.resize((size_t)std::max(nFrames, 8192));
  kernamp::IrConvolver* nc = mIrActive ? mIrActive->conv.get() : nullptr;
  kernamp::IrConvolver* oc = mIrFading && mIrOld ? mIrOld->conv.get() : nullptr;
  if (!nc && !oc) { if (mIrFading) { mIrFading = false; } }
  else
  {
    const int chans = nOut > 1 ? 2 : 1;
    for (int c = 0; c < chans; ++c)
    {
      for (int s = 0; s < nFrames; ++s) mIrBuf[(size_t)s] = (double)outputs[c][s];
      kernamp::ProcessIrBlock(oc, nc, mIrFading, c, mIrBuf.data(), mIrBuf2.data(), nFrames, mIrFadePos, fadeLen);
      for (int s = 0; s < nFrames; ++s) outputs[c][s] = (sample)mIrBuf[(size_t)s];
    }
    for (int c = 2; c < nOut; ++c)   // more than two outputs: the right channel's signal, as the DSP path writes it
      for (int s = 0; s < nFrames; ++s) outputs[c][s] = outputs[1][s];
  }
  if (mIrFading)
  {
    mIrFadePos += nFrames;
    if (mIrFadePos >= fadeLen) mIrFading = false;
  }
  // the old filter goes back to the UI thread once the fade is over (and only when that hand-over slot is free)
  if (!mIrFading && mIrOld && !mIrRetired.load(std::memory_order_acquire))
  {
    mIrRetired.store(mIrOld, std::memory_order_release);
    mIrOld = nullptr;
  }
}

// The VST3 wrapper builds its own parameter objects (what the host reads with getParamNormalized, shows,
// automates and may send back to the processor) in initialize(), AFTER the constructor -- from each
// parameter's DEFAULT, not its value. The constructor seeds the mirrored params from the rig without telling
// a host (there is none yet), so until 2026-11-19 the first rig of a freshly inserted instance had the host
// believing Gain 50 %, Amp Volume 50 %, Rig Volume 100 %... while the plugin held the rig's values (6505 #2:
// Gain 70 %, Amp Volume 42 %, Rig Volume 50 %). Every later rig load seeds with SendParameterValueFromUI,
// and a project reopen ends in SetState -> UpdateParams, both of which update the host's copy: only the
// first rig was affected. Anything the host sends back from its copy is a real change that SyncChangedParams
// plays (measured with the rack_e2e harness by sending the defaults to the DSP: Rig Volume 100 % instead of the rig's 0 dB is
// +11.6 dB on 6505 #2 with a -12 dB DI, all the defaults together +8.3 dB). Suspected cause of "the level
// does not match the rig on the first load" (2026-11-19), not reproduced in a host: the stale copy follows
// from the code, whether and when a host sends it back is up to the host. initialize() calls this right
// after building those objects (VST3 single component: IPlugVST3::initialize, after
// IPlugVST3ControllerBase::Initialize -- nothing calls it earlier): copy the seeded values in.
void KernAmp::OnHostIdentified()
{
#if defined(VST3_API)
  UpdateParams(this, GetBypassed() ? 1 : 0);
#endif
}

// ---- engine (kernamp::RackEngine) ------------------------------------------

void KernAmp::ToggleLiveMode()
{
  const double v = GetParam(kLiveMode)->Bool() ? 0.0 : 1.0;
  GetParam(kLiveMode)->Set(v);
  SendParameterValueFromUI(kLiveMode, v);   // the host saves it with the project
  UpdateLiveButton();
}

void KernAmp::UpdateLiveButton()
{
  IGraphics* g = GetUI();
  if (!g) return;
  if (auto* c = dynamic_cast<IVButtonControl*>(g->GetControlWithTag(kCtrlLiveBtn)))
  {
    const bool on = GetParam(kLiveMode)->Bool();
    const char* want = on ? "Live: On" : "Live: Off";
    if (strcmp(c->GetLabelStr(), want) != 0)
    {
      c->SetLabelStr(want);
      c->SetColor(kFG, on ? IColor(255, 40, 110, 66) : IColor(255, 60, 64, 72));   // kFG = the face (kBG is hidden)
      c->SetDirty(false);   // redraw with the new colour now
    }
  }
}

void KernAmp::RequestRewarm()
{
  kernamp::RackSettings rs;
  rs.segDir = mConfig.segDir;
  rs.fwDir = mConfig.fwDir;
  rs.model = mConfig.model;
  rs.rigPath = mConfig.rigStream;
  mRack.Configure(rs);       // tears the old engine down; the next audio block warms a new one
  SeedParamsFromModel(true);
  RedrawPanel();
}

// ---- window size ----------------------------------------------------------------
// The whole UI scales (vector panel, LCD texture, controls). "auto": 1.3x where the screen has room -- at 1x
// the LCD's 416 dots are under one point each and the dot matrix is hard to see -- shrunk to fit smaller
// screens. A fixed factor from the Size menu is kept in the config (all instances, next start too).
float KernAmp::UiScale()
{
  if (mConfig.uiScale != "auto")
  {
    const float f = (float)std::atof(mConfig.uiScale.c_str());
    if (f >= 0.4f && f <= 3.0f) return f;
  }
  const float kPreferred = 1.3f;
  return kPreferred * GetScaleForScreen((int)(PLUG_WIDTH * kPreferred), (int)(PLUG_HEIGHT * kPreferred));
}

void KernAmp::ShowSizeMenu(IControl* caller)
{
  static const struct { const char* label; const char* value; } kSizes[] = {
    {"Auto (fit the screen)", "auto"}, {"50 %", "0.5"}, {"60 %", "0.6"}, {"70 %", "0.7"}, {"80 %", "0.8"}, {"90 %", "0.9"},
    {"100 %", "1"}, {"115 %", "1.15"}, {"130 %", "1.3"}, {"150 %", "1.5"}, {"175 %", "1.75"}, {"200 %", "2"}};
  mSizeMenu.Clear();
  // The tag carries the index. Note IPopupMenu::AddItem(str, index, flags) takes an insert *position*, not a
  // tag (the tag stays -1): until 2026-11-19 the menu was built that way and every choice was dropped below.
  for (int i = 0; i < (int)(sizeof kSizes / sizeof kSizes[0]); ++i)
    mSizeMenu.AddItem(new IPopupMenu::Item(kSizes[i].label,
                                           mConfig.uiScale == kSizes[i].value ? IPopupMenu::Item::kChecked : IPopupMenu::Item::kNoFlags, i));
  mSizeMenu.SetFunction([this](IPopupMenu* menu) {
    const IPopupMenu::Item* it = menu->GetChosenItem();
    IGraphics* g = GetUI();
    if (!it || !g) return;
    const int i = it->GetTag();
    if (i < 0 || i >= (int)(sizeof kSizes / sizeof kSizes[0])) return;
    mConfig.uiScale = kSizes[i].value;
    kernamp::SaveConfig(mConfig);
    g->Resize(PLUG_WIDTH, PLUG_HEIGHT, UiScale());
  });
  float x, y;
  caller->GetUI()->GetMouseDownPoint(x, y);
  caller->GetUI()->CreatePopupMenu(*caller, mSizeMenu, x, y);
}

#if IPLUG_EDITOR
// The host resized the window (a drag in the DAW, or its answer to the Size menu): the layout is fixed at
// PLUG_WIDTH x PLUG_HEIGHT design units, so a window size is a scale. iPlug2's default would make the window
// size the new design size at scale 1, which stretches the bottom bar and leaves the panel alone.
void KernAmp::OnParentWindowResize(int width, int height)
{
  IGraphics* g = GetUI();
  if (!g || width <= 0 || height <= 0) return;
  const float pws = g->GetPlatformWindowScale();
  const float s = std::min(width / (pws * PLUG_WIDTH), height / (pws * PLUG_HEIGHT));
  g->Resize(PLUG_WIDTH, PLUG_HEIGHT, std::clamp(s, 0.4f, 2.0f), false);
}

bool KernAmp::ConstrainEditorResize(int& w, int& h) const
{
  // the width decides; the height follows the layout's aspect (also for the design size IGraphics passes)
  const int w0 = w, h0 = h;
  const double s = std::clamp((double)w / PLUG_WIDTH, 0.4, 2.0);
  w = (int)std::lround(PLUG_WIDTH * s);
  h = (int)std::lround(PLUG_HEIGHT * s);
  return w == w0 && h == h0;
}
#endif

// ---- project state ---------------------------------------------------------------
// Until 2026-11-19 the state was iPlug2's default (the parameters only, 9 doubles), and the rig came from
// config.json -- one file for every instance, so with several instances all of them came back with the rig
// the last one had loaded, and every panel edit not stored into the rig file was lost with the project.
// Now: magic, version, this instance's rig path, its panel edits (nrpn -> value, what STORE would write),
// then the parameters. A state without the magic is the old layout (its first 4 bytes are the low half of
// the first parameter's double, which matching the magic by chance is a 1 in 2^32 event). The VST3 wrapper
// writes its bypass flag after whatever SerializeState wrote and reads it at the position
// UnserializeState returns.
namespace {
constexpr int32_t kStateMagic = 0x5A504832;   // "ZPH2"
constexpr int32_t kStateVersion = 6;          // 1: rig path; 2: + panel edits; 3: the Cabinet parameter means
                                              // something (1538); before, its saved value is not a choice;
                                              // 4: + the Live Mode parameter (kNumParams params; before: 10)
                                              // 5: + the impulse-response cabinet (its path, after the params)
                                              // 6: + the Kemper Input Level parameter (before: 11, and it was off)
constexpr int kPreInputStageParams = 11;      // kGain .. kLiveMode, the layout before kInputStage
constexpr int kPreLiveStateParams = 10;       // kGain .. kTempoSync, the layout before kLiveMode
constexpr int kLegacyStateParams = 9;         // kGain .. kOutputGain, the layout before kTempoSync
}

bool KernAmp::SerializeState(IByteChunk& chunk) const
{
  const std::string& cur = mRack.Settings().rigPath;
  // a performance slot ("perf:...") or a Rig Manager preview ("preview:...") is not a file; the config field
  // keeps the last rig file (the edits belong to the slot / preview rig, so they are not kept either)
  const bool perf = !kernamp::RackEngine::IsFilePath(cur);
  const std::string rig = perf ? mConfig.rigStream : cur;
  chunk.Put(&kStateMagic);
  chunk.Put(&kStateVersion);
  chunk.PutStr(rig.c_str());
  const int32_t nEdits = perf ? 0 : (int32_t)mRack.Model().Edits().size();
  chunk.Put(&nEdits);
  if (!perf)
    for (const auto& e : mRack.Model().Edits())
    {
      const int32_t n = e.first, v = e.second;
      chunk.Put(&n);
      chunk.Put(&v);
    }
  if (!SerializeParams(chunk)) return false;
  const std::string ir = ActiveIr();
  chunk.PutStr(ir.c_str());   // version 5: the impulse-response cabinet ("" = the Kemper cabinet)
  return true;
}

int KernAmp::UnserializeState(const IByteChunk& chunk, int startPos)
{
  int32_t magic = 0, version = 0;
  int pos = chunk.Get(&magic, startPos);
  if (pos < 0 || magic != kStateMagic)
  {
    // the old layout: the parameters there were, nothing else (the rig stays what config.json said)
    pos = startPos;
    ENTER_PARAMS_MUTEX
    for (int p = 0; p < kLegacyStateParams && pos >= 0; ++p)
    {
      double v = 0.0;
      pos = chunk.Get(&v, pos);
      if (pos >= 0) GetParam(p)->Set(v);
    }
    GetParam(kInputStage)->Set(0.0);   // mixed with the raw input, see kInputStage below
    OnParamReset(kPresetRecall);
    LEAVE_PARAMS_MUTEX
    // Builds before 2026-11-18 did not seed the mirrored params from the rig, so their projects saved the
    // constructor defaults there (Gain 50 %, ..., Rig Volume 100 %, Cabinet off), not values anyone chose.
    // Since priming plays every param that differs from the rig (SyncChangedParams, 2026-11-19), such a project
    // came back off on its first rig (Rig Volume 100 %: +11.6 dB on 6505 #2, -12 dB DI) and right again after
    // any rig change, which re-seeds from the new rig. Exactly that signature -- every mirrored param at its
    // default -- is replaced by the loaded rig's values; anything else is kept and played, as a deliberate
    // setting (the 2026-11-19 priming fix). The Output trim is not a rig parameter and is kept either way.
    bool unseeded = true;
    for (int p = 0; p < kNumNrpnParams; ++p) unseeded &= GetParam(p)->Value() == GetParam(p)->GetDefault();
    if (unseeded) SeedParamsFromModel(false);
    // the Cabinet parameter did nothing in these builds (it sent 1536): the rig's own cabinet switch
    GetParam(kCabinet)->Set(mRack.Model().Value(kParamNRPN[kCabinet], 1) ? 1.0 : 0.0);
    return pos;
  }
  pos = chunk.Get(&version, pos);
  WDL_String rig;
  if (pos >= 0) pos = chunk.GetStr(rig, pos);
  std::map<int, int> edits;
  if (pos >= 0 && version >= 2)
  {
    int32_t count = 0;
    pos = chunk.Get(&count, pos);
    for (int32_t i = 0; i < count && pos >= 0; ++i)
    {
      int32_t n = 0, v = 0;
      pos = chunk.Get(&n, pos);
      if (pos >= 0) pos = chunk.Get(&v, pos);
      if (pos >= 0) edits[n] = v;
    }
  }
  if (pos < 0) return pos;

  // The rig first, then its edits, then the parameters: the mirrored ones (Gain, Treble...) end up with the
  // saved values, as when the constructor loaded the rig and the host restored the parameters. A rig file
  // that is gone keeps the current rig and drops the edits (they were made to the other rig). No
  // SaveConfig: config.json stays the default for new instances. Seed without notifying the host (this is
  // the host restoring, not the user editing). The engine is rebuilt only when it must be: another rig, or
  // the current one carrying edits other than the saved ones. Before the first audio block (opening a
  // project) there is no engine yet and Configure is just file parsing.
  const std::string path = rig.Get();
  const bool exists = !path.empty() && std::ifstream(path, std::ios::binary).good();
  if (exists)
  {
    // compared by value: an edit turned back to the rig's own value is no longer in the model's edit list
    const auto& model = mRack.Model();
    bool foreign = false;   // the current rig carries a change the saved state does not have
    for (const auto& kv : model.Edits())
    {
      const auto it = edits.find(kv.first);
      if (it == edits.end() ? true : it->second != kv.second) { foreign = true; break; }
    }
    if (path != mRack.Settings().rigPath || foreign)
    {
      mConfig.rigStream = path;
      kernamp::RackSettings rs = mRack.Settings();
      rs.segDir = mConfig.segDir;
      rs.fwDir = mConfig.fwDir;
      rs.model = mConfig.model;
      rs.rigPath = path;
      mRack.Configure(rs);
      SeedParamsFromModel(false);
    }
    bool missing = false;
    for (const auto& kv : edits) missing |= mRack.Model().Value(kv.first, -1) != kv.second;
    if (missing)
    {
      // written like a panel change (an edit: STORE writes it, the rig shows as changed), not undoable;
      // reaches the DSP through the ring once the engine has loaded the rig. NRPNs a host parameter
      // mirrors are left to that parameter (restored below), without telling the host.
      mRack.Model().ApplyValues(std::vector<std::pair<int, int>>(edits.begin(), edits.end()), false);
      mRack.Flush([](int nrpn, int) {
        for (int p = 0; p < kNumNrpnParams; ++p)
          if (kParamNRPN[p] == nrpn) return true;
        return false;
      });
    }
    RedrawPanel();
  }
  // The parameters this version saved -- not iPlug2's UnserializeParams, which reads as many as there are now:
  // a state from before kLiveMode has 10, and the VST3 wrapper's bypass flag follows right after them.
  {
    const int count = version >= 6 ? (int)kNumParams : version >= 4 ? kPreInputStageParams : kPreLiveStateParams;
    ENTER_PARAMS_MUTEX
    for (int p = 0; p < count && pos >= 0; ++p)
    {
      double v = 0.0;
      pos = chunk.Get(&v, pos);
      if (pos >= 0) GetParam(p)->Set(v);
    }
    // A project from before the analog input stage (version < 6) was mixed with the raw input: it keeps it, so that it
    // sounds as it was saved. The DSP Info page ("Guitar input") turns it on.
    if (version < 6) GetParam(kInputStage)->Set(0.0);
    OnParamReset(kPresetRecall);
    LEAVE_PARAMS_MUTEX
  }
  // version 5: the impulse-response cabinet the project used. It replaces the config default for this instance
  // (mIrRestored); the file is loaded in OnIdle, on the UI thread, once the host rate is known. The Cabinet parameter was
  // saved as off while it was in use, so "back to the Kemper cabinet" must restore ON, not that saved value.
  mIrRestored = true;
  mIrRestorePath.clear();
  if (version >= 5 && pos >= 0)
  {
    WDL_String ir;
    const int p2 = chunk.GetStr(ir, pos);
    if (p2 >= 0) { pos = p2; mIrRestorePath = ir.Get(); }
  }
  // Before state version 3 the Cabinet parameter sent the cabinet Type (1536), which changes nothing, so the
  // value saved for it was never a choice -- mostly the constructor's "off". Restored as is it would now switch
  // every old project's cabinet off; it takes the rig's own value instead.
  if (version < 3)
  {
    const int v = mRack.Model().Value(kParamNRPN[kCabinet], 1);
    GetParam(kCabinet)->Set(v ? 1.0 : 0.0);
  }
  // The saved rig is gone (2026-11-19): its mirrored values (Gain, Rig Volume...) were set for that rig, not
  // for the one that stays loaded, and priming would play them on it -- that rig's own values instead.
  if (!exists) SeedParamsFromModel(false);
  return pos;
}

void KernAmp::OnLoadRigClicked()
{
  IGraphics* g = GetUI();
  if (!g) return;
  WDL_String fileName, path;
  g->PromptForFile(fileName, path, EFileAction::Open, "kipr krig stream");
  if (fileName.GetLength() == 0) return;   // cancelled
  mConfig.rigStream = fileName.Get();
  kernamp::SaveConfig(mConfig);
  RequestRewarm();
}

void KernAmp::OnLoadUiDataClicked()
{
  // One step from the user's own update file (kaos.bin): unpacked next to the config, DSP segments and factory rigs
  // extracted, the folders set; the engine re-warms. If the update gave no segments and none are set yet, ask for
  // a folder right away.
  IGraphics* g = GetUI();
  if (!g) return;
  WDL_String fileName, path;
  g->PromptForFile(fileName, path, EFileAction::Open, "bin");
  if (fileName.GetLength() == 0) return;   // cancelled
  ImportKaos(fileName.Get());
  if (!mConfig.fwDir.empty() && kernamp::CountSegmentFiles(mConfig.segDir) == 0) OnChooseSegmentsClicked();
}

void KernAmp::OnChooseSegmentsClicked()
{
  IGraphics* g = GetUI();
  if (!g) return;
  WDL_String dir(mConfig.segDir.c_str());
  g->PromptForDirectory(dir);
  if (dir.GetLength() == 0) return;   // cancelled
  if (!SetSegmentFolder(dir.Get()))
  {
    mImportNote = std::string("No DSP segment files (seg*.p24) in ") + dir.Get();
    UpdateStatusText();
  }
}

bool KernAmp::SetSegmentFolder(const std::string& folder)
{
  std::string dir = folder;
  while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();   // dialogs end it with a separator
  const int n = kernamp::CountSegmentFiles(dir);
  if (n == 0) return false;
  mConfig.segDir = dir;
  kernamp::SaveConfig(mConfig);
  mImportNote = std::to_string(n) + " DSP segment files in " + dir;
  RequestRewarm();
  UpdateStatusText();
  return true;
}

void KernAmp::ImportKaos(const std::string& kaosPath)
{
  std::string base = kernamp::GetConfigPath();
  base = base.substr(0, base.find_last_of("\\/"));
  kernamp::ImportResult r;
  std::string err;
  if (!kernamp::ImportUpdate(kaosPath, base, r, err))
  {
    mImportNote = "Import failed: " + err;
    UpdateStatusText();
    return;
  }
  mConfig.fwDir = r.fwDir;
  if (!r.segDir.empty()) mConfig.segDir = r.segDir;
  std::ifstream rigFile(mConfig.rigStream, std::ios::binary);
  if ((mConfig.rigStream.empty() || !rigFile) && !r.firstRig.empty()) mConfig.rigStream = r.firstRig;
  kernamp::SaveConfig(mConfig);
  mImportNote = "Firmware " + r.version + " imported: " + std::to_string(r.segments) + " DSP segments, " + std::to_string(r.rigs) + " factory rigs" +
                (r.engineVersion ? "" : " -- the engine is only verified with 14.2.1 / 14.2.2") +
                (kernamp::CountSegmentFiles(mConfig.segDir) > 0 ? ""
                 : ". No DSP segments (" + r.segError + "): choose a segment folder (Segments...)");
  RequestRewarm();
  UpdateStatusText();
}

void KernAmp::RedrawPanel()
{
  if (IGraphics* g = GetUI())
    if (IControl* c = g->GetControlWithTag(kCtrlPanel)) c->SetDirty(false);
}

// ---- front panel <-> engine ---------------------------------------------------

// Start the mirrored host params at the rig's values, so the first (priming) pass of
// SyncChangedParams captures exactly what the engine was loaded with and sends nothing.
void KernAmp::SeedParamsFromModel(bool fromUi)
{
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    const int v = mRack.Model().Value(kParamNRPN[p], -1);
    mRigValue[p].store(v < 0 ? -1 : p == kCabinet ? (v ? 1 : 0) : v, std::memory_order_relaxed);
    if (v < 0) continue;
    const double norm = p == kCabinet ? (v ? 1.0 : 0.0) : v / 16383.0;
    GetParam(p)->SetNormalized(norm);
    if (fromUi) SendParameterValueFromUI(p, norm);
  }
}

// NRPNs a host parameter mirrors go through that parameter, so host automation stays the single
// source of truth (SyncChangedParams sends them); everything else goes through RackEngine's ring.
bool KernAmp::MirrorWrite(int nrpn, int value)
{
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    if (kParamNRPN[p] != nrpn) continue;
    const double norm = p == kCabinet ? (value ? 1.0 : 0.0) : value / 16383.0;
    GetParam(p)->SetNormalized(norm);
    SendParameterValueFromUI(p, norm);
    return true;
  }
  return false;
}

void KernAmp::FlushPanelWrites()
{
  mRack.Flush([this](int n, int v) { return MirrorWrite(n, v); });
  RedrawPanel();
}

void KernAmp::SyncPanelFromParams()
{
  bool changed = false;
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    const int v = p == kCabinet ? (GetParam(p)->Value() > 0.5 ? 1 : 0) : (int)std::lround(GetParam(p)->GetNormalized() * 16383.0);
    if (mRack.Model().Value(kParamNRPN[p], -1) != v) { mRack.Model().SyncValue(kParamNRPN[p], v); changed = true; }
  }
  if (changed) RedrawPanel();
}

double KernAmp::KnobValue(kernamp::RackKnob k) const
{
  double v = 0.0;
  if (mRack.KnobValue(k, v)) return v;
  if (k == kernamp::RackKnob::Gain) return GetParam(kGain)->GetNormalized();
  if (k == kernamp::RackKnob::Volume) return GetParam(kRigVol)->GetNormalized();
  return 0.0;
}

void KernAmp::KnobMoved(kernamp::RackKnob k, double delta)
{
  if (!mRack.HandleKnob(k, delta))
  {
    // host-owned knobs: GAIN (mirrors Stack/Amp/Gain) and VOLUME (mirrors Patch/Volume, the rig volume, as on
    // the device; until 2026-11-19 it was the plugin's output trim, which is not part of the rig and so never
    // followed it -- that one is the host parameter "Output" now)
    const int p = k == kernamp::RackKnob::Gain ? kGain : k == kernamp::RackKnob::Volume ? kRigVol : -1;
    if (p >= 0)
    {
      const double v = std::clamp(GetParam(p)->GetNormalized() + delta, 0.0, 1.0);
      GetParam(p)->SetNormalized(v);
      SendParameterValueFromUI(p, v);
      SyncPanelFromParams();
      if (p == kGain) mRack.ShowKnobValue("Gain", mRack.FormatValue("Stack/Amp/Gain", (int)std::lround(v * 16383.0)));
      else mRack.ShowKnobValue("Rig Volume", mRack.FormatValue("Patch/Volume", (int)std::lround(v * 16383.0)));
    }
  }
  FlushPanelWrites();
}

// Double-click on a knob: back to the loaded rig's value (RackEngine::ResetKnob). GAIN and VOLUME are host parameters
// mirroring Stack/Amp/Gain and Patch/Volume: the rig's value of those, set like a turn of the knob (the host sees it).
void KernAmp::KnobReset(kernamp::RackKnob k)
{
  if (!mRack.ResetKnob(k))
  {
    const int p = k == kernamp::RackKnob::Gain ? kGain : k == kernamp::RackKnob::Volume ? kRigVol : -1;
    const int v = p >= 0 ? mRack.Model().LoadedValue(kParamNRPN[p], -1) : -1;
    if (v >= 0)
    {
      const double norm = v / 16383.0;
      GetParam(p)->SetNormalized(norm);
      SendParameterValueFromUI(p, norm);
      SyncPanelFromParams();
      if (p == kGain) mRack.ShowKnobValue("Gain", mRack.FormatValue("Stack/Amp/Gain", v));
      else mRack.ShowKnobValue("Rig Volume", mRack.FormatValue("Patch/Volume", v));
    }
  }
  FlushPanelWrites();
}

void KernAmp::ButtonPressed(kernamp::RackButton b)
{
  mRack.HandleButton(b);
  FlushPanelWrites();
}

void KernAmp::UpdateStatusText()
{
  IGraphics* g = GetUI();
  if (!g) return;
  IControl* c = g->GetControlWithTag(kCtrlStatus);
  if (!c) return;

  const char* msg = "not configured";
  switch (mRack.GetStatus())
  {
    case kernamp::RackEngine::kNotConfigured:
      msg = mConfig.fwDir.empty() ? "not configured -- Import kaos.bin... (your Profiler update file)"
          : mConfig.segDir.empty() ? "not configured -- Segments... (the folder with your DSP segment files)"
                                   : "not configured -- Rig... (choose a rig)";
      break;
    case kernamp::RackEngine::kWarming:
    {
      // The engine is built by the first audio block. No block for a while = no audio at all (2026-11-20, a MacBook:
      // the standalone app's stream had not opened on a mono input, and "loading engine..." stayed forever)
      using clk = std::chrono::steady_clock;
      if (mRack.AudioStarted()) mNoAudioSince = clk::time_point{};
      else if (mNoAudioSince == clk::time_point{}) mNoAudioSince = clk::now();
      const bool noAudio = !mRack.AudioStarted() && clk::now() - mNoAudioSince > std::chrono::seconds(3);
#if defined(APP_API)
      msg = noAudio ? "waiting for audio -- the audio device did not start: check Preferences > Audio" : "loading engine...";
#else
      msg = noAudio ? "waiting for audio from the host" : "loading engine...";
#endif
      break;
    }
    case kernamp::RackEngine::kReady:
#if defined OS_LINUX
      msg = "ready";   // the conversion is part of the delay shown below
#else
      msg = (mHostSampleRate == kDspSampleRate) ? "ready" : mHostRateOn ? "ready (resampled to 44.1 kHz, +2.3 ms)" : "ready (best at 44.1 kHz)";
#endif
      break;
    case kernamp::RackEngine::kFailed: msg = "failed to load -- check the firmware/rig paths"; break;
    default: break;
  }
  std::string full = msg;
  // what is loaded: firmware version (the user's update, X/Versions.xml) and the Profiler generation
  const auto& ver = mRack.Firmware().versions();
  const auto vn = ver.find("Version.Number");
  if (vn != ver.end()) full += "   |   OS " + vn->second + " " + mRack.Settings().model;
#if defined OS_LINUX
  // The app drives the audio device itself, so it knows the whole delay (a plug-in does not): from the guitar input to the
  // output with a sound card, without the card's converters. MENU > Audio... has the parts.
  if (const double ms = LinuxAudioDelayMs(); ms > 0)
  {
    char delay[48];
    snprintf(delay, sizeof delay, "   |   Delay %.1f ms", ms + DspDelayMs());
    full += delay;
  }
#endif
  if (mRack.GetStatus() == kernamp::RackEngine::kReady)
  {
    // basic performance: share of real time the emulated DSP takes, its instruction rate
    const kernamp::DspInfo d = mRack.GetDspInfo();
    if (d.running)
    {
      char perf[64];
      snprintf(perf, sizeof perf, "   |   DSP %.0f%%  %.0f MIPS", d.load * 100.0, d.mips);
      full += perf;
      if (d.lookahead)   // Live mode: the DSP's own latency, and whether every early sample was final
#if defined OS_LINUX
        full += d.lookaheadMismatches ? "   |   LIVE (check DSP Info: mismatches)" : "   |   LIVE";
#else
        full += d.lookaheadMismatches ? "   |   LIVE (check DSP Info: mismatches)" : "   |   LIVE: DSP latency 2.9 ms";
#endif
    }
  }
  const std::string& pending = mRack.PendingRig();
  if (!pending.empty()) full += "   |   next rig: " + pending.substr(pending.find_last_of("\\/") + 1);
  if (!mRack.Error().empty()) full += "   |   " + mRack.Error();
  if (!mImportNote.empty()) full += "   |   " + mImportNote;
  if (mRack.HostTempoActive())
  {
    char t[48];
    snprintf(t, sizeof t, "   |   tempo: host %.1f bpm", mRack.TempoBpm());
    full += t;
  }
#ifdef KERNAMP_RIGMANAGER_NET
  if (mRmLink)
  {
    using S = kernamp::RmLink::State;
    switch (mRmLink->GetState())
    {
      case S::Starting: full += "   |   RM: starting (needs a loaded engine)"; break;
      case S::Waiting: full += "   |   RM: waiting for Rig Manager"; break;
      case S::Connected: full += "   |   RM: connected"; break;
      case S::Error: full += "   |   RM: " + mRmLink->LastError(); break;
      default: break;
    }
  }
#endif
  c->As<ITextControl>()->SetStr(full.c_str());
#if defined OS_LINUX
  if (IControl* a = g->GetControlWithTag(kCtrlAudioStatus)) a->As<ITextControl>()->SetStr(LinuxAudioStatus().c_str());
#endif
}

// Audio thread, engine ready. Prime once per engine (capture current values without sending, so the
// loaded profile is not overwritten), then push only CHANGED values as single-NRPN SysEx.
void KernAmp::SyncChangedParams(KemperCore& core)
{
  const uint32_t gen = mRack.EngineGeneration();
  if (mPrimedGen != gen) { mParamsPrimed = false; mPrimedGen = gen; }
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    const int val14 = (p == kCabinet)
      ? (GetParam(p)->Value() > 0.5 ? 1 : 0)
      : (int)std::lround(GetParam(p)->GetNormalized() * 16383.0);

    // A fresh engine has what its rig stream gave it: the rig's own values. A param that differs from those
    // (restored with the project, automated, moved while the engine warmed) is sent now. Before
    // 2026-11-19 priming took the params' current values as "sent", so a project reopened with GAIN at 70 %
    // on a rig stored at 50 % showed 70 % and played 50 %. A param the rig does not have keeps the old
    // rule: not sent until it moves (its default is not a value the rig asked for).
    if (!mParamsPrimed)
    {
      const int rigV = mRigValue[p].load(std::memory_order_relaxed);
      mLastSent[p] = rigV >= 0 ? rigV : val14;
    }
    if (val14 != mLastSent[p])
    {
      uint8_t msg[8];
      EncSingle(msg, kParamNRPN[p], val14);
      core.sendSysEx(msg, 8);
      mLastSent[p] = val14;
    }
  }
  mParamsPrimed = true;
}

#if IPLUG_DSP

void KernAmp::OnActivate(bool active)
{
  if (active)
  {
    mHostSampleRate = GetSampleRate();
    const double ratio = kDspSampleRate / mHostSampleRate;
    const size_t cap = (size_t)(GetBlockSize() * std::max(1.0, ratio)) + 8;
    mDspIn.assign(cap, 0);
    mDspOutL.assign(cap, 0);
    mDspOutR.assign(cap, 0);
    mDspRet.assign(cap, 0);
    mDspSend.assign(cap, 0);
    mTestBuf.assign((size_t)GetBlockSize() + 8, 0);
    mDspFramesAccum = 0.0;
    // another host rate: the streaming resampler (starts empty: its FIFO holds the head start, see HostRate.h)
    mHostRateOn = mHostRate.Setup(mHostSampleRate, kDspSampleRate, GetBlockSize());
    for (auto* v : {&mHrIn0, &mHrIn1, &mHrOut0, &mHrOut1, &mHrOut2}) v->assign((size_t)GetBlockSize() + 8, 0.0);
  }
  else
  {
    mRack.Release();                  // the next activation claims and warms again
  }
}

void KernAmp::OnIdle()
{
  if (mSpectrumActive.load(std::memory_order_relaxed)) mSender.TransmitData(*this);   // push analyzer data + run the FFT (main thread)
#if IPLUG_EDITOR
  EnforceIrCabinet();
  UpdateStatusText();
  SyncPanelFromParams();
  // host tempo -> the panel model (and back over a tempo edited by hand); the DSP already has it
  if (mRack.FollowHostTempo()) FlushPanelWrites();
#ifdef KERNAMP_RIGMANAGER_NET
  // Rig Manager: its parameter writes go into the model (flushed here), its rig loads are applied by
  // mRack.Idle() below; the plugin's own changes are reported back (net/RmLink.h)
  if (mRmLink && mRmLink->Idle(mRack, [this](int cc, int value) { HandleMidiCC(cc, value); })) FlushPanelWrites();
  UpdateRmLinkButton();   // turned on in another instance: this one went off
#endif
  UpdateLiveButton();     // the host may have restored the parameter
  // MIDI Program Change (stored by ProcessMidiMsg): the rig its MIDI assignment names, or by default the
  // n-th rig in browse order (panel/MidiAssign.h). Loaded like a rig chosen in the browser -- SelectRig,
  // applied by mRack.Idle() just below. Not in PERFORM mode: there the device's program changes pick
  // performance slots, which this plugin does not do yet.
  // MIDI Control Changes (stored by ProcessMidiMsg), in order
  for (uint32_t t = mCcTail.load(std::memory_order_relaxed); t != mCcHead.load(std::memory_order_acquire); ++t)
  {
    const uint16_t m = mCcRing[t % kCcRing];
    mCcTail.store(t + 1, std::memory_order_release);
    HandleMidiCC(m >> 8, m & 0x7f);
  }
  const int program = mPendingProgram.exchange(-1);
  if (program >= 0 && mRack.Mode() != 3)
  {
    const std::string rig = kernamp::RigForProgram(mRack.BrowseFolder(), mRack.BrowseList(), program);
    if (!rig.empty() && rig != mRack.Settings().rigPath) mRack.SelectRig(rig, false);
  }
  // pushes writes the ring had no room for; applies a debounced rig step (BROWSE / RIG keys)
  if (mRack.Idle())
  {
    // a performance slot ("perf:...") is not a file: the config keeps the last rig file
    if (kernamp::RackEngine::IsFilePath(mRack.Settings().rigPath)) mConfig.rigStream = mRack.Settings().rigPath;
    kernamp::SaveConfig(mConfig);
    SeedParamsFromModel(true);
    RedrawPanel();
  }
  if (mRack.TakePedalLinksChanged())   // a pedal link toggled on the SYSTEM page: kept like the device keeps it
  {
    mConfig.pedalLinks = mRack.PedalLinks();
    kernamp::SaveConfig(mConfig);
    RedrawPanel();   // the partner of the toggled link may have gone off
  }
  if (mRack.TakeRedraw()) RedrawPanel();   // e.g. a notice on the LCD timed out
  if (mRack.TakeProfileChanged()) { SeedParamsFromModel(true); RedrawPanel(); }   // a new profile's amp values
  if (!mUiTest.empty()) RunUiTestStep();
#endif
}

void KernAmp::ProcessMidiMsg(const IMidiMsg& msg)
{
  // audio thread: nothing but the hand-off (the last program wins if several arrive between idle ticks)
  if (msg.StatusMsg() == IMidiMsg::kProgramChange) mPendingProgram.store(msg.Program(), std::memory_order_relaxed);
  else if (msg.StatusMsg() == IMidiMsg::kControlChange)
  {
    const uint32_t h = mCcHead.load(std::memory_order_relaxed);
    if (h - mCcTail.load(std::memory_order_acquire) < kCcRing)
    {
      mCcRing[h % kCcRing] = (uint16_t)(((msg.mData1 & 0x7f) << 8) | (msg.mData2 & 0x7f));
      mCcHead.store(h + 1, std::memory_order_release);
    }
  }
}

// A Control Change from a floorboard / the host (UI thread, in order). The device's CC map (RackEngine::HandleMidiCC),
// its NRPN (CC 99/98 address, then 6 + 38, or 119 with a 7-bit value), and the two that are the plug-in's: 31 opens /
// closes the tuner (the mode knob), 72 is GAIN (a host parameter, so the host sees it move). All MIDI channels (the
// device's default, OMNI).
void KernAmp::HandleMidiCC(int cc, int v)
{
  switch (cc)
  {
    case 99: mNrpnMsb = v; return;
    case 98: mNrpnLsb = v; return;
    case 6: mNrpnValMsb = v; return;
    case 38: case 119:
      if (mNrpnMsb >= 0 && mNrpnLsb >= 0)
        mRack.HandleMidiNrpn(mNrpnMsb * 128 + mNrpnLsb, cc == 38 ? mNrpnValMsb * 128 + v : kernamp::RackEngine::Midi7To14(v));
      break;
    case 31:   // 1 opens the tuner, 0 closes it (back to the mode it came from)
      SetTuner(v != 0);
      return;
    case 72:
    {
      const double norm = kernamp::RackEngine::Midi7To14(v) / 16383.0;
      GetParam(kGain)->SetNormalized(norm);
      SendParameterValueFromUI(kGain, norm);
      SyncPanelFromParams();
      mRack.ShowKnobValue("Gain", mRack.FormatValue("Stack/Amp/Gain", (int)std::lround(norm * 16383.0)));
      break;
    }
    default:
      if (!mRack.HandleMidiCC(cc, v)) return;
      break;
  }
  FlushPanelWrites();
  RedrawPanel();
}

// The tuner opens over the current mode and closes back to it.
void KernAmp::SetTuner(bool on)
{
  if (on && mPanelMode != 1) { mModeBeforeTuner = mPanelMode; SetMode(1); }
  else if (!on && mPanelMode == 1) SetMode(mModeBeforeTuner > 0 ? mModeBeforeTuner : 2);
}

void KernAmp::ProcessBlock(sample** inputs, sample** outputs, int nFrames)
{
  const int nOut = NOutChansConnected();
  const int nIn = NInChansConnected();

  // KERNAMP_TESTINPUT: a looped file replaces the input (test driver only; buffer from OnActivate)
  if (!mTestInput.empty() && (int)mTestBuf.size() >= nFrames)
  {
    for (int s = 0; s < nFrames; ++s)
    {
      mTestBuf[(size_t)s] = (sample)mTestInput[mTestInputPos];
      if (++mTestInputPos >= mTestInput.size()) mTestInputPos = 0;
    }
    mTestIn[0] = mTestBuf.data();
    mTestIn[1] = nIn > 1 ? inputs[1] : nullptr;   // the Return stays the host's
    inputs = mTestIn;
  }

  // RackEngine: claims + warms the engine on the first block after a (re)configure; while it warms, or
  // when another instance owns the engine, there is no core and we output silence. EndBlock must run
  // on every path (the guard), since teardown waits for in-flight blocks.
  struct BlockGuard { kernamp::RackEngine& r; ~BlockGuard() { r.EndBlock(); } } blockGuard{mRack};
  mRack.FeedInput(nIn > 0 ? inputs[0] : nullptr, nFrames, mHostSampleRate);   // tuner (only while tuning)
  // mode knob at OFF: the device is off -- silence (runs before EndBlock: declared after blockGuard)
  struct OffGuard { kernamp::RackEngine& r; sample** o; int nc, nf; ~OffGuard() {
    if (r.Mode() == 0) for (int c = 0; c < nc; ++c) for (int s = 0; s < nf; ++s) o[c][s] = (sample)0; } }
    offGuard{mRack, outputs, nOut, nFrames};
  // Host tempo for the rig tempo and the TAP light. The standalone app has no host: its "tempo" is a fixed
  // default, so it keeps the rig's tempo.
#if defined(APP_API)
  mRack.SetFollowHostTempo(false);
#else
  mRack.SetFollowHostTempo(GetParam(kTempoSync)->Bool());
  mRack.SetHostTime(GetTempo(), GetPPQPos(), GetTransportIsRunning());
#endif
  mRack.SetLiveMode(GetParam(kLiveMode)->Bool());   // the setting the next engine warms with
  KemperCore* core = mRack.BeginBlock(GetRenderingOffline());
  if (!core)
  {
    for (int c = 0; c < nOut; ++c)
      for (int s = 0; s < nFrames; ++s)
        outputs[c][s] = (sample)0;
    FeedAnalyzer(inputs, outputs, nIn, nFrames);
    return;
  }

  // Live mode: the main output 64 frames early, switched at once (RackEngine::SetLiveMode)
  core->setOutputLookahead(GetParam(kLiveMode)->Bool() ? kernamp::RackEngine::kLiveLookahead : 0);

  // Push any changed knob/automation values + queued panel NRPNs into the engine (live).
  SyncChangedParams(*core);
  mRack.DrainWrites(*core);
  mRack.SendHostTempo(*core);   // after the panel's writes: the host tempo wins over a stale one in the ring

  const double outGain = DBToAmp(GetParam(kOutputGain)->Value());
  // the guitar as the ADC gets it (GuitarWord below; the profiling Return is not a guitar input and stays as it is)
  if (const bool stage = GetParam(kInputStage)->Bool(); stage != mInputStageOn) { mInputStage.Reset(); mInputStageOn = stage; }
  // PROFILER mode: input R is the Return from the reference amp, output R the Send to it (stereo I/O kept:
  // an extra bus would change the plug-in's layout in existing projects)
  const bool profIo = mRack.ProfilingIo();
  // KERNAMP_PROFLOOP (test driver): the Send of the previous block comes back as the Return -- a perfect
  // cable from output R to input R, through the host-rate path (resampling included)
  static const bool kProfLoop = getenv("KERNAMP_PROFLOOP") != nullptr;
  if ((int)mLoopBuf.size() < nFrames) mLoopBuf.assign((size_t)nFrames, (sample)0);
  const sample* retIn = !profIo ? nullptr : kProfLoop ? mLoopBuf.data() : (nIn > 1 ? inputs[1] : nullptr);
  const bool native = std::fabs(mHostSampleRate - kDspSampleRate) < 1.0;

  if (native)
  {
    // 1:1 fast path (the tested configuration).
    for (int s = 0; s < nFrames; ++s)
      mDspIn[s] = GuitarWord(nIn > 0 ? inputs[0][s] : (sample)0);
    if (profIo)
      for (int s = 0; s < nFrames; ++s)
        mDspRet[s] = ToDsp24(retIn ? retIn[s] : (sample)0);

    core->setProfilingIo(profIo ? mDspRet.data() : nullptr, profIo ? mDspSend.data() : nullptr);
    core->renderBlock(mDspIn.data(), mDspOutL.data(), mDspOutR.data(), (size_t)nFrames);
    mRack.AfterRender(*core);
    if (profIo) mRack.MeterProfilingIo(mDspSend.data(), mDspRet.data(), (size_t)nFrames);

    for (int s = 0; s < nFrames; ++s)
    {
      const sample l = FromDsp24(mDspOutL[s], outGain);
      const sample r = FromDsp24(mDspOutR[s], outGain);
      if (nOut > 0) outputs[0][s] = l;
      for (int c = 1; c < nOut; ++c) outputs[c][s] = r;
      // PROFILER: output R is the Send to the reference amp, at the DSP's own level (no output trim)
      if (profIo)
      {
        const sample snd = FromDsp24(mDspSend[s], 1.0);
        mLoopBuf[(size_t)s] = snd;
        if (nOut > 1) outputs[1][s] = snd;
      }
    }
    if (!profIo) ApplyIr(outputs, nOut, nFrames);   // PROFILER mode: output R is the Send, no cabinet to replace
    AccumulateOutput(outputs, nOut, nFrames);
    FeedAnalyzer(inputs, outputs, nIn, nFrames);
    return;
  }

  // Another host rate: the streaming polyphase resampler, in (guitar, Return) and out (L, R, Send) -- HostRate.h
  if (mHostRateOn)
  {
    if ((int)mHrIn0.size() < nFrames)   // a host block above GetBlockSize(): allowed by nothing, but cheap to survive
      for (auto* v : {&mHrIn0, &mHrIn1, &mHrOut0, &mHrOut1, &mHrOut2}) v->assign((size_t)nFrames, 0.0);
    for (int s = 0; s < nFrames; ++s)
    {
      mHrIn0[(size_t)s] = nIn > 0 ? (double)inputs[0][s] : 0.0;
      mHrIn1[(size_t)s] = (profIo && retIn) ? (double)retIn[s] : 0.0;
    }
    auto render = [&](const double* i0, const double* i1, int k, double* o0, double* o1, double* o2)
    {
      if ((size_t)k > mDspIn.size()) { mDspIn.resize((size_t)k); mDspOutL.resize((size_t)k); mDspOutR.resize((size_t)k); mDspRet.resize((size_t)k); mDspSend.resize((size_t)k); }
      for (int j = 0; j < k; ++j)
      {
        mDspIn[(size_t)j] = GuitarWord(i0[j]);
        if (profIo) mDspRet[(size_t)j] = ToDsp24(i1[j]);
      }
      core->setProfilingIo(profIo ? mDspRet.data() : nullptr, profIo ? mDspSend.data() : nullptr);
      if (k > 0) core->renderBlock(mDspIn.data(), mDspOutL.data(), mDspOutR.data(), (size_t)k);   // k can be 0 for a tiny host block
      mRack.AfterRender(*core);
      if (profIo && k > 0) mRack.MeterProfilingIo(mDspSend.data(), mDspRet.data(), (size_t)k);
      for (int j = 0; j < k; ++j)
      {
        o0[j] = (double)mDspOutL[(size_t)j];
        o1[j] = (double)mDspOutR[(size_t)j];
        o2[j] = profIo ? (double)mDspSend[(size_t)j] : 0.0;
      }
    };
    mHostRate.Process(mHrIn0.data(), mHrIn1.data(), nFrames, mHrOut0.data(), mHrOut1.data(), mHrOut2.data(), render);
    for (int s = 0; s < nFrames; ++s)
    {
      const sample l = (sample)(mHrOut0[(size_t)s] / k24BitScale * outGain);
      const sample r = (sample)(mHrOut1[(size_t)s] / k24BitScale * outGain);
      if (nOut > 0) outputs[0][s] = l;
      for (int c = 1; c < nOut; ++c) outputs[c][s] = r;
      if (profIo)
      {
        const sample snd = (sample)(mHrOut2[(size_t)s] / k24BitScale);   // the Send at the DSP's own level, as at 44.1 kHz
        mLoopBuf[(size_t)s] = snd;
        if (nOut > 1) outputs[1][s] = snd;
      }
    }
    if (!profIo) ApplyIr(outputs, nOut, nFrames);
    AccumulateOutput(outputs, nOut, nFrames);
    if (mSpectrumActive.load(std::memory_order_relaxed)) mSender.ProcessBlock(outputs, nFrames, kCtrlSpectrum, nOut);
    return;
  }

  // A host rate with no small integer ratio to 44.1 kHz: block-local linear resample (the old v0 path; aliases and
  // glitches at block boundaries, see HostRate.h -- kept only so such a host still gets sound).
  mDspFramesAccum += nFrames * (kDspSampleRate / mHostSampleRate);
  int k = (int)std::floor(mDspFramesAccum);
  mDspFramesAccum -= k;
  if (k < 1) k = 1;
  if ((size_t)k > mDspIn.size()) { mDspIn.resize(k); mDspOutL.resize(k); mDspOutR.resize(k); mDspRet.resize(k); mDspSend.resize(k); }

  // host input (nFrames) -> dsp input (k)
  for (int j = 0; j < k; ++j)
  {
    double sp = (j + 0.5) * (double)nFrames / (double)k - 0.5;
    int i0 = (int)std::floor(sp);
    double frac = sp - i0;
    int i1 = i0 + 1;
    i0 = std::clamp(i0, 0, nFrames - 1);
    i1 = std::clamp(i1, 0, nFrames - 1);
    const sample a = nIn > 0 ? inputs[0][i0] : (sample)0;
    const sample b = nIn > 0 ? inputs[0][i1] : (sample)0;
    mDspIn[j] = GuitarWord(a + (b - a) * frac);
    if (profIo)
    {
      const sample ra = retIn ? retIn[i0] : (sample)0;
      const sample rb = retIn ? retIn[i1] : (sample)0;
      mDspRet[j] = ToDsp24(ra + (rb - ra) * frac);
    }
  }

  core->setProfilingIo(profIo ? mDspRet.data() : nullptr, profIo ? mDspSend.data() : nullptr);
  core->renderBlock(mDspIn.data(), mDspOutL.data(), mDspOutR.data(), (size_t)k);
  mRack.AfterRender(*core);
  if (profIo) mRack.MeterProfilingIo(mDspSend.data(), mDspRet.data(), (size_t)k);

  // dsp output (k) -> host output (nFrames)
  for (int s = 0; s < nFrames; ++s)
  {
    double dp = (s + 0.5) * (double)k / (double)nFrames - 0.5;
    int i0 = (int)std::floor(dp);
    double frac = dp - i0;
    int i1 = i0 + 1;
    i0 = std::clamp(i0, 0, k - 1);
    i1 = std::clamp(i1, 0, k - 1);
    const sample l = FromDsp24((int32_t)(mDspOutL[i0] + (mDspOutL[i1] - mDspOutL[i0]) * frac), outGain);
    const sample r = FromDsp24((int32_t)(mDspOutR[i0] + (mDspOutR[i1] - mDspOutR[i0]) * frac), outGain);
    if (nOut > 0) outputs[0][s] = l;
    for (int c = 1; c < nOut; ++c) outputs[c][s] = r;
    if (profIo)
    {
      const sample snd = FromDsp24((int32_t)(mDspSend[i0] + (mDspSend[i1] - mDspSend[i0]) * frac), 1.0);
      mLoopBuf[(size_t)s] = snd;
      if (nOut > 1) outputs[1][s] = snd;
    }
  }
  if (!profIo) ApplyIr(outputs, nOut, nFrames);
  AccumulateOutput(outputs, nOut, nFrames);
  if (mSpectrumActive.load(std::memory_order_relaxed)) mSender.ProcessBlock(outputs, nFrames, kCtrlSpectrum, nOut);
}

// Feed the analyzer with dry input (ch0) overlaid against amp output (ch1) for comparison.
void KernAmp::FeedAnalyzer(sample** inputs, sample** outputs, int nIn, int nFrames)
{
  sample* viz[2] = { (nIn > 0 && inputs && inputs[0]) ? inputs[0] : outputs[0], outputs[0] };
  if (mSpectrumActive.load(std::memory_order_relaxed)) mSender.ProcessBlock(viz, nFrames, kCtrlSpectrum, 2);
}

// Spectrum analyzer plumbing (mirrors the iPlug2 IPlugVisualizer example).
void KernAmp::SyncSpectrumUI()
{
  auto sr = GetSampleRate();
  auto fftSize = mSender.GetFFTSize();
  auto overlap = mSender.GetOverlap();
  auto windowType = static_cast<int>(mSender.GetWindowType());
  SendControlMsgFromDelegate(kCtrlSpectrum, IVSpectrumAnalyzerControl<>::kMsgTagSampleRate, sizeof(double), &sr);
  SendControlMsgFromDelegate(kCtrlSpectrum, IVSpectrumAnalyzerControl<>::kMsgTagFFTSize, sizeof(int), &fftSize);
  SendControlMsgFromDelegate(kCtrlSpectrum, IVSpectrumAnalyzerControl<>::kMsgTagOverlap, sizeof(int), &overlap);
  SendControlMsgFromDelegate(kCtrlSpectrum, IVSpectrumAnalyzerControl<>::kMsgTagWindowType, sizeof(int), &windowType);
}

bool KernAmp::OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData)
{
  if (msgTag == IVSpectrumAnalyzerControl<>::kMsgTagFFTSize)
  {
    mSender.SetFFTSize(*reinterpret_cast<const int*>(pData));
    return true;
  }
  if (msgTag == IVSpectrumAnalyzerControl<>::kMsgTagOverlap)
  {
    mSender.SetFFTSizeAndOverlap(mSender.GetFFTSize(), *reinterpret_cast<const int*>(pData));
    return true;
  }
  if (msgTag == IVSpectrumAnalyzerControl<>::kMsgTagWindowType)
  {
    mSender.SetWindowType(static_cast<ISpectrumSender<2>::EWindowType>(*reinterpret_cast<const int*>(pData)));
    return true;
  }
  return false;
}

void KernAmp::OnUIOpen()
{
  SyncSpectrumUI();
}

// ---- test driver ---------------------------------------------------------------

void KernAmp::AccumulateOutput(sample** outputs, int nOut, int nFrames)
{
  if (mUiTest.empty() || nOut < 1) return;   // only the test driver reads these
  double e = 0.0;
  for (int s = 0; s < nFrames; ++s) e += (double)outputs[0][s] * outputs[0][s];
  mOutSumSq.store(mOutSumSq.load(std::memory_order_relaxed) + e, std::memory_order_relaxed);   // single writer
  mOutFrames.store(mOutFrames.load(std::memory_order_relaxed) + nFrames, std::memory_order_relaxed);
}

void KernAmp::DumpUiTestState(const std::string& name)
{
  static double lastE = 0.0;
  static long lastN = 0;
  const double e = mOutSumSq.load(), de = e - lastE;
  const long n = mOutFrames.load(), dn = n - lastN;
  lastE = e;
  lastN = n;
  std::ofstream o(mUiTestDir + name + ".txt");
  const kernamp::PanelState& st = mRack.Model().State();
  const kernamp::LcdState& L = st.lcd;
  o << "status " << mRack.GetStatus() << "\nerror " << mRack.Error() << "\nrig " << mRack.Settings().rigPath << "\n";
  {
    const kernamp::DspInfo di = mRack.GetDspInfo();
    o << "live " << di.lookahead << " mismatches " << di.lookaheadMismatches << " load " << di.load << "\n";
  }
  o << "lcd.home " << L.home << "\nlcd.message " << L.message << "\nlcd.title " << L.title << "\nlcd.subtitle " << L.subtitle
    << "\nlcd.info " << L.info1 << " | " << L.info2 << "\n";
  o << "lcd.popup " << (L.popup ? L.popupLabel + " = " + L.popupValue : std::string()) << "\n";
  o << "inputlevel " << GetParam(kInputStage)->Bool() << "\n";   // Kemper Input Level (InputStage.h)
  o << "rate " << mHostSampleRate << (mHostRateOn ? " resampled" : "") << "\n";
  o << "looper " << mRack.LooperState() << "\n";   // the DSP's looper state (RackEngine::LooperState)
  for (int i = 0; i < 4; ++i) {
    const auto led = mRack.EffectButtonLed(i);
    char c[16];
    snprintf(c, sizeof c, "%06X", (unsigned)led.rgb);
    o << "fx.led" << i << " " << led.on << " " << c << "\n";
  }
  o << "fx.page " << mRack.EffectButtonPage() << "\n";
  for (int i = 0; i < 4; ++i) o << "lcd.soft" << i << " " << L.softButton[(size_t)i] << (L.softButtonOn[(size_t)i] ? " [on]" : "") << "\n";
  for (int i = 0; i < 9; ++i) o << "lcd.chain" << i << " " << L.chainTag[(size_t)i] << (L.chainOn[(size_t)i] ? " [on]" : "") << "\n";
  for (int i = 0; i < 4; ++i) o << "lcd.knob" << i << " " << L.knobLabel[(size_t)i] << " = " << L.knobValue[(size_t)i] << "\n";
  static const char* mods[] = {"input", "a", "b", "c", "d", "amp", "eq", "cab", "x", "mod", "delay", "reverb", "output", "rig", "system", "quick"};
  for (int m = 0; m < (int)kernamp::Module::Count; ++m)
    if (st.moduleLed[(size_t)m].on) { char c[16]; snprintf(c, sizeof c, "%06X", st.moduleLed[(size_t)m].rgb); o << "led " << mods[m] << " " << c << "\n"; }
  for (int k = 0; k < (int)kernamp::RackKnob::Count; ++k) o << "knob" << k << " " << KnobValue((kernamp::RackKnob)k) << "\n";
  o << "mode " << mPanelMode << "\n";
  o << "gain.model " << mRack.Model().Value(kParamNRPN[kGain], -1) << "\ngain.param " << std::lround(GetParam(kGain)->GetNormalized() * 16383.0)
    << "\ngain.led " << st.gain << "\n";
  o << "audio.frames " << dn << "\naudio.rms_db " << (dn > 0 ? 10.0 * std::log10(de / dn + 1e-30) : -999.0) << "\n";
  o << "nrpn.sent " << mNrpnSent.load() << "\nnrpn.last " << mLastNrpn.load() << " " << mLastNrpnValue.load() << "\n";
}

void KernAmp::RunUiTestStep()
{
  if (mUiTestPos >= mUiTest.size() || std::chrono::steady_clock::now() < mUiTestNext) return;
  IGraphics* g = GetUI();
  auto* panel = g ? dynamic_cast<kernamp::RackPanel*>(g->GetControlWithTag(kCtrlPanel)) : nullptr;
  if (!panel) return;
  std::istringstream in(mUiTest[mUiTestPos++]);
  std::string cmd;
  in >> cmd;
  float x = 0, y = 0, d = 0;
  int ms = 150;   // default pause between steps
  IMouseMod mod;
  // clicks go to the rig manager while it is open (it lies over the panel), else to the panel
  auto* rigMgr = dynamic_cast<RigListView*>(g->GetControlWithTag(kCtrlRigMgr));
  IControl* dspInfo = g->GetControlWithTag(kCtrlDspInfo);
  IControl* target = rigMgr && !rigMgr->IsHidden() ? static_cast<IControl*>(rigMgr)
                     : dspInfo && !dspInfo->IsHidden() ? dspInfo : static_cast<IControl*>(panel);
  if (cmd == "click") { in >> x >> y; target->OnMouseDown(x, y, mod); target->OnMouseUp(x, y, mod); }
  else if (cmd == "rigmgr") { ToggleRigManager(); }   // the "Rig Manager" button
  else if (cmd == "dspinfo") { ToggleDspInfo(); }     // the "DSP Info" button
  else if (cmd == "rmlink") { ToggleRmLink(); }       // the "RM Link" button
  else if (cmd == "live") { ToggleLiveMode(); }       // the "Live" button
  else if (cmd == "inputlevel") { int v = 1; in >> v; SetInputStage(v != 0); }   // the "Kemper Input Level" parameter
  else if (cmd == "savestate" || cmd == "loadstate")   // the project state a host keeps, to / from a file
  {
    std::string f; std::getline(in >> std::ws, f);
    IByteChunk c;
    if (cmd == "savestate") { SerializeState(c); std::ofstream(f, std::ios::binary).write((const char*)c.GetData(), c.Size()); }
    else
    {
      std::ifstream i(f, std::ios::binary);
      const std::string b((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>());
      c.PutBytes(b.data(), (int)b.size());
      const int end = UnserializeState(c, 0);
      std::ofstream(f + ".read") << end << " of " << b.size() << "\n";
    }
  }
  else if (cmd == "fx") { int i = 0, v = 0; in >> i >> v; mRack.EffectButton(i, v != 0); FlushPanelWrites(); RedrawPanel(); }   // effect key press 1 / release 0
  else if (cmd == "fxpage") { int i = 0; in >> i; mRack.OpenEffectButtonPage(i); RedrawPanel(); }   // its assignment page (right-click)
  else if (cmd == "mode") { int m = 2; in >> m; SetMode(m); }   // the mode knob: 0 off .. 4 profiler
  else if (cmd == "cc")   // a MIDI Control Change: cc <number> <value>, through the audio thread's hand-off
  {
    int c = 0, v = 0;
    in >> c >> v;
    IMidiMsg m;   // raw bytes: MakeControlChangeMsg goes through value / 127 and back, and truncates
    m.mStatus = (uint8_t)(IMidiMsg::kControlChange << 4);
    m.mData1 = (uint8_t)(c & 0x7f);
    m.mData2 = (uint8_t)(v & 0x7f);
    ProcessMidiMsg(m);
  }
  else if (cmd == "pc")   // a MIDI Program Change (data byte 0..127), through the audio thread's hand-off
  {
    int p = 0;
    in >> p;
    IMidiMsg m;
    m.MakeProgramChange(p, 0);
    ProcessMidiMsg(m);
  }
  else if (cmd == "import") { std::string p; std::getline(in >> std::ws, p); ImportKaos(p); }   // "Import kaos.bin..."
  else if (cmd == "segments") { std::string p; std::getline(in >> std::ws, p); SetSegmentFolder(p); }   // "Segments..."
  else if (cmd == "key")
  {
    std::string k;
    in >> k;
    IKeyPress kp("", k == "up" ? kVK_UP : k == "down" ? kVK_DOWN : kVK_ESCAPE);
    target->OnKeyDown(0, 0, kp);
  }
  else if (cmd == "drag")
  {
    std::string fine;
    in >> x >> y >> d >> fine;
    mod.S = fine == "shift";
    panel->OnMouseDown(x, y, mod);
    const int steps = 10;
    for (int i = 1; i <= steps; ++i) panel->OnMouseDrag(x, y + d * i / steps, 0.f, d / steps, mod);
    panel->OnMouseUp(x, y + d, mod);
  }
  else if (cmd == "wheel") { in >> x >> y >> d; target->OnMouseWheel(x, y, mod, d); }
  else if (cmd == "wait") { in >> ms; }
  else if (cmd == "scale") { float f = 1.f; in >> f; g->Resize(PLUG_WIDTH, PLUG_HEIGHT, f); }   // window size (not saved)
  else if (cmd == "waitready")
  {
    // stay on this step until the engine is ready (or 60 s pass)
    static auto since = std::chrono::steady_clock::now();
    if (mRack.GetStatus() != kernamp::RackEngine::kReady && std::chrono::steady_clock::now() - since < std::chrono::seconds(60))
    { --mUiTestPos; ms = 100; }
    else since = std::chrono::steady_clock::now();
  }
  else if (cmd == "dump") { std::string name; in >> name; DumpUiTestState(name); }
  else if (cmd == "snap")
  {
    // ask the outside harness for a screenshot: write the name, hold still for a while
    std::string name; in >> name;
    std::ofstream(mUiTestDir + "snap") << name << "\n";
    ms = 1500;
  }
  std::ofstream(mUiTestDir + "progress") << mUiTestPos << " / " << mUiTest.size() << "\n";
  mUiTestNext = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
}

#endif // IPLUG_DSP
