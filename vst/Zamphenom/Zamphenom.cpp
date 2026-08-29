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

#include "Zamphenom.h"
#include "IPlug_include_in_plug_src.h"
#include "IControls.h"
#include "IVNumberBoxControl.h"
#include "IVSpectrumAnalyzerControl.h"

#include "generated/nrpn_table.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <string>

// ---- constants -------------------------------------------------------------

static constexpr double kDspSampleRate = 44100.0;   // fixed internal DSP rate
static constexpr double k24BitScale = 8388608.0;    // 2^23
// The DSP tap is quiet (~-40 dBFS); a frontend Output makeup gain (kOutput param) makes it
// audible. This is a leveling stage, NOT a change to the emulation.
static constexpr double kDefaultOutputDb = 26.0;    // matches the old flat 20x

// ---- parameter -> NRPN map --------------------------------------------------
// Indexed by EParams. These 8 NRPNs are the ones measured to move the processed amp path.
// Values are 14-bit (0..16383); kCabinet is a 0/1 toggle.
static const int kParamNRPN[kNumNrpnParams] = {
  1284, // kGain
  1283, // kAmpVol
  1286, // kDefinition
  1291, // kTube
  1413, // kTreble
  1295, // kDirectMix
  513,  // kRigVol
  1536, // kCabinet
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

// ---- single-instance guard (process-global) --------------------------------
// kempercore/dsp56kEmu hold process-global mutable state (g_useJIT, g_esaiFrameSyncJitLoaded,
// ...), so only ONE instance may ever drive the engine. Claim happens at first ProcessBlock
// (never in the ctor -- scanners construct many copies fast and a heavy/throwing ctor = blacklist).
static std::atomic<bool> gEngineOwned{false};

// ---- helpers ---------------------------------------------------------------

static inline int32_t ToDsp24(double x)
{
  double v = x * k24BitScale;
  if (v > 8388607.0) v = 8388607.0;
  if (v < -8388608.0) v = -8388608.0;
  return (int32_t)v;
}

static inline sample FromDsp24(int32_t v, double gain)
{
  return (sample)((double)v / k24BitScale * gain);
}

// Read a whole file into memory. Returns false (leaving `out` untouched) on any failure.
static bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& out)
{
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !out.empty();
}

// ---- construction ----------------------------------------------------------

Zamphenom::Zamphenom(const InstanceInfo& info)
: Plugin(info, MakeConfig(kNumParams, kNumPresets))
{
  // NOTE: nothing heavy here -- no DSP, no threads, never throws (scanner safety).
  zamphenom::LoadConfig(mConfig);   // best-effort; leaves mConfig empty if no file yet
  mConfigLoadedOnce = true;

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
  GetParam(kOutputGain)->InitGain("Output", kDefaultOutputDb, 0., 48., 0.1);  // frontend makeup

  for (int p = 0; p < kNumNrpnParams; ++p) mLastSent[p] = -1;

#if IPLUG_EDITOR
  mMakeGraphicsFunc = [&]() {
    return MakeGraphics(*this, PLUG_WIDTH, PLUG_HEIGHT, PLUG_FPS, GetScaleForScreen(PLUG_WIDTH, PLUG_HEIGHT));
  };

  mLayoutFunc = [&](IGraphics* pGraphics) {
    pGraphics->AttachCornerResizer(EUIResizerMode::Scale, false);
    pGraphics->AttachPanelBackground(IColor(255, 34, 37, 44));
    pGraphics->LoadFont("Roboto-Regular", ROBOTO_FN);
    const IRECT b = pGraphics->GetBounds();
    // Accent bar -- a font-free marker so it is obvious IGraphics is rendering.
    pGraphics->AttachControl(new IPanelControl(b.GetFromTop(6.f), IColor(255, 224, 122, 40)));

    const IRECT header = b.GetFromTop(56.f).GetPadded(-10.f);
    pGraphics->AttachControl(new ITextControl(
      header.GetFromLeft(300.f), "Zamphenom Alpha", IText(24.f, EAlign::Near, COLOR_WHITE)));
    pGraphics->AttachControl(new ITextControl(
      header.GetFromRight(300.f), "not configured",
      IText(15.f, EAlign::Far, COLOR_LIGHT_GRAY)), kCtrlStatus);

    const IRECT body = b.GetReducedFromTop(60.f);
    const IRECT specR = body.GetFromTop(180.f).GetPadded(-10.f);
    const IRECT lower = body.GetReducedFromTop(180.f);
    const IRECT dbg = lower.GetFromBottom(56.f).GetPadded(-10.f);
    const IRECT loadRow = lower.GetFromBottom(96.f).GetReducedFromBottom(56.f).GetPadded(-10.f);
    const IRECT grid = lower.GetReducedFromBottom(116.f).GetPadded(-10.f);

    // Shared dark-chassis style: bright accent for the knob value arc (kX1) and white text,
    // so controls are legible and show their value on the dark panel.
    const IColor kAccent(255, 224, 122, 40);
    const IVStyle kStyle = DEFAULT_STYLE
      .WithColor(kBG, IColor(255, 44, 48, 56))
      .WithColor(kFG, IColor(255, 120, 128, 145))   // knob handle / body
      .WithColor(kPR, kAccent)                       // pressed
      .WithColor(kFR, IColor(255, 100, 106, 122))    // frame
      .WithColor(kX1, kAccent)                        // value arc / fill -- bright, visible
      .WithColor(kHL, IColor(70, 255, 255, 255))
      .WithLabelText(IText(14.f, COLOR_WHITE))
      .WithValueText(IText(14.f, COLOR_WHITE))
      .WithDrawShadows(false)
      .WithShowValue(true)
      .WithShowLabel(true);

    // Hero: input (blue) overlaid against amp output (orange) -- see the harmonics the amp adds.
    IVStyle specStyle = DEFAULT_STYLE
      .WithColor(kBG, COLOR_BLACK)
      .WithColor(kFG, IColor(255, 90, 96, 110))   // grid lines
      .WithLabelText(IText(14.f, COLOR_WHITE));
    pGraphics->AttachControl(
      new IVSpectrumAnalyzerControl<2>(specR, "input (blue) vs amp output (orange)", specStyle,
        {IColor(255, 110, 165, 255), kAccent}), kCtrlSpectrum);

    // The 8 measured NRPN params + the frontend Output gain -- all real IParams (host automation
    // + MIDI map). Cabinet is a bypass toggle; Output is the makeup level.
    const char* labels[kNumParams] = {
      "Gain", "Amp Vol", "Definition", "Tube", "Treble", "Direct Mix", "Rig Vol", "Cab", "Output" };
    for (int p = 0; p < kNumParams; ++p)
    {
      IRECT cell = grid.GetGridCell(p, 3, 3).GetPadded(-8.f);
      if (p == kCabinet)
        pGraphics->AttachControl(new IVToggleControl(cell, kCabinet, "Cabinet", kStyle));
      else
        pGraphics->AttachControl(new IVKnobControl(cell, p, labels[p], kStyle));
    }

    // BYOF/BYOR: point the plugin at your own DSP segments and rig stream (see the project
    // README's "Bring Your Own Firmware"/"Bring Your Own Rigs" sections). Saved to
    // ZamphenomConfig's config.json; changing either re-warms the engine.
    pGraphics->AttachControl(new IVButtonControl(
      loadRow.GetGridCell(0, 1, 2).GetPadded(-4.f),
      [this](IControl*) { OnLoadFirmwareClicked(); },
      "Load Firmware...", kStyle), kCtrlLoadFw);
    pGraphics->AttachControl(new IVButtonControl(
      loadRow.GetGridCell(1, 1, 2).GetPadded(-4.f),
      [this](IControl*) { OnLoadRigClicked(); },
      "Load Rig...", kStyle), kCtrlLoadRig);

    // Debug panel: pick a NAMED NRPN (grouped by category) and send an arbitrary value live --
    // for exploring the parameter space in RE. Names + ranges come from the factory XML/CBOR.
    BuildDebugMenu();
    auto* selBtn = new IVButtonControl(
      dbg.GetGridCell(0, 1, 4).GetPadded(-4.f),
      [this](IControl* pCaller) {
        float x, y; pCaller->GetUI()->GetMouseDownPoint(x, y);
        pCaller->GetUI()->CreatePopupMenu(*pCaller, mDbgMenu, x, y);
      },
      "NRPN", kStyle, false, true);
    pGraphics->AttachControl(selBtn, kCtrlDbgId);
    selBtn->SetValueStr("Stack/Amp/Gain");
    pGraphics->AttachControl(new IVNumberBoxControl(
      dbg.GetGridCell(1, 1, 4).GetPadded(-4.f), kNoParameter, nullptr, "Value",
      kStyle, false, 0., 0., 16383., "%0.0f"), kCtrlDbgVal);
    pGraphics->AttachControl(new IVButtonControl(
      dbg.GetGridCell(2, 1, 4).GetPadded(-4.f),
      [this](IControl* pCaller) {
        auto* vBox = pCaller->GetUI()->GetControlWithTag(kCtrlDbgVal)->As<IVNumberBoxControl>();
        PushDebugCmd((uint16_t)mDbgSelId, (uint16_t)vBox->GetRealValue());
      },
      "Send", kStyle));
    pGraphics->AttachControl(new ITextControl(
      dbg.GetGridCell(3, 1, 4).GetPadded(-4.f), "range 0..16383", IText(13.f, COLOR_LIGHT_GRAY)),
      kCtrlDbgInfo);

    UpdateStatusText();
  };
#endif
}

Zamphenom::~Zamphenom()
{
  ReleaseEngine();
}

// ---- engine lifecycle ------------------------------------------------------

void Zamphenom::ReleaseEngine()
{
  if (mWarmThread.joinable())
    mWarmThread.join();
  mCore.reset();
  if (mIsEngineOwner)
  {
    bool expected = true;
    gEngineOwned.compare_exchange_strong(expected, false);  // release only if we own it
    mIsEngineOwner = false;
  }
  mReady.store(false, std::memory_order_release);
}

void Zamphenom::WarmCore()
{
  const auto t0 = std::chrono::steady_clock::now();

  std::vector<uint8_t> rigBytes;
  if (!ReadWholeFile(mConfig.rigStream, rigBytes))
  {
    mStatus.store(4, std::memory_order_relaxed);   // load failed
    return;
  }

  KemperCoreConfig cfg;
  cfg.segDir = mConfig.segDir;        // your own DSP segments (BYOF) -- see ZamphenomConfig
  cfg.entry = 0x802;                  // the standard fast-boot shortcut
  cfg.spinSkip = {0x893};             // firmware 14.2.1 idle loop (806 used 0x89f -- do not mix)
  // jitAfterFrame=2 (NOT the "wait for rig load" jitAfterFrame<=1 semantics -- see KemperCore.h):
  // activates JIT almost immediately, before rig loading even starts. Confirmed both faster AND
  // more correct than jitAfterFrame=1: the interpreter->JIT mode transition that jitAfterFrame<=1
  // forces lands exactly when post-load NRPN parameter messages are being processed, silently
  // corrupting them (e.g. Global/Monitor Volume not taking effect).
  // jitAfterFrame=2 has no such transition near that window, and turns the whole slow boot busy-
  // wait into JIT-compiled execution instead of the interpreter -- safe because the JIT's own
  // frame-sync fast-forward (skipToFrameSync) stays independently gated on rig-load completion
  // regardless of when JIT itself activates.
  cfg.jitAfterFrame = 2;
  cfg.aguBitreverse = true;
  cfg.instrPerFrame = 44000;          // over-clocking below this creates audible artifacts
  cfg.msgGap = 200;
  cfg.msgGapSmall = 40;

  mCore = std::make_unique<KemperCore>(cfg);
  if (!mCore->boot())
  {
    mCore.reset();
    mStatus.store(4, std::memory_order_relaxed);   // load failed (bad segDir?)
    return;
  }

  // Run the engine on silence to boot, inject the rig, and settle. renderBlock has no
  // wall-clock waits, so this is CPU-bound (fine on a background/offline thread).
  const size_t CHUNK = 2048;
  std::vector<int32_t> zin(CHUNK, 0), ol(CHUNK), orr(CHUNK);
  auto run = [&](size_t frames) {
    size_t done = 0;
    while (done < frames)
    {
      size_t c = std::min(CHUNK, frames - done);
      mCore->renderBlock(zin.data(), ol.data(), orr.data(), c);
      done += c;
    }
  };

  run(12000);                         // boot-settle before injection
  mCore->loadRig(rigBytes.data(), rigBytes.size());

  size_t guard = 0;
  while (mCore->isRigLoading() && guard < 600000)
  {
    mCore->renderBlock(zin.data(), ol.data(), orr.data(), CHUNK);
    guard += CHUNK;
  }
  // Let the load transient fully die out before going "ready" -- otherwise the first seconds
  // of live playing are a loud drone. The guitar must enter an already-settled engine.
  run(18000);                         // JIT activates during this window

  const auto t1 = std::chrono::steady_clock::now();
  mBootMillis = std::chrono::duration<double, std::milli>(t1 - t0).count();

  mReady.store(true, std::memory_order_release);
  mStatus.store(2, std::memory_order_relaxed);
}

// ---- BYOF/BYOR: load firmware / rig -----------------------------------------

void Zamphenom::RequestRewarm()
{
  ReleaseEngine();
  mClaimAttempted = false;   // let the next ProcessBlock re-claim + re-warm
  mParamsPrimed = false;     // re-capture current knob values before sending anything
  mStatus.store(mConfig.segDir.empty() || mConfig.rigStream.empty() ? 0 : 1, std::memory_order_relaxed);
}

void Zamphenom::OnLoadFirmwareClicked()
{
  IGraphics* g = GetUI();
  if (!g) return;

  // NOTE: verify this exact PromptForDirectory() signature against the iPlug2 version pinned
  // in vst/bootstrap.sh when building -- iPlug2's IGraphics file-dialog API has changed shape
  // across versions and this couldn't be compiled against the real SDK in the environment this
  // was written in.
  WDL_String dir;
  g->PromptForDirectory(dir);
  if (dir.GetLength() == 0) return;   // cancelled

  mConfig.segDir = dir.Get();
  zamphenom::SaveConfig(mConfig);
  RequestRewarm();
}

void Zamphenom::OnLoadRigClicked()
{
  IGraphics* g = GetUI();
  if (!g) return;

  // NOTE: verify this exact PromptForFile() signature against the iPlug2 version pinned in
  // vst/bootstrap.sh when building -- same caveat as OnLoadFirmwareClicked above.
  WDL_String fileName, path;
  g->PromptForFile(fileName, path, EFileAction::Open, "stream");
  if (fileName.GetLength() == 0) return;   // cancelled

  mConfig.rigStream = fileName.Get();
  zamphenom::SaveConfig(mConfig);
  RequestRewarm();
}

void Zamphenom::UpdateStatusText()
{
  IGraphics* g = GetUI();
  if (!g) return;
  IControl* c = g->GetControlWithTag(kCtrlStatus);
  if (!c) return;

  const char* msg = "not configured";
  switch (mStatus.load(std::memory_order_relaxed))
  {
    case 0: msg = "not configured -- load your DSP firmware and rig above"; break;
    case 1: msg = "loading engine..."; break;
    case 2: msg = (mHostSampleRate == kDspSampleRate) ? "ready" : "ready (best at 44.1 kHz)"; break;
    case 3: msg = "engine in use - only one instance (v0)"; break;
    case 4: msg = "failed to load -- check the firmware/rig paths"; break;
    default: break;
  }
  c->As<ITextControl>()->SetStr(msg);
}

// Audio thread, engine ready. Prime once (capture current values without sending, so the loaded
// profile is not overwritten), then push only CHANGED values as single-NRPN SysEx (coalesced,
// once per block). No cross-thread race: only the audio thread ever calls sendSysEx here.
void Zamphenom::SyncChangedParams()
{
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    const int val14 = (p == kCabinet)
      ? (GetParam(p)->Value() > 0.5 ? 1 : 0)
      : (int)std::lround(GetParam(p)->GetNormalized() * 16383.0);

    if (!mParamsPrimed)
    {
      mLastSent[p] = val14;
      continue;
    }
    if (val14 != mLastSent[p])
    {
      uint8_t msg[8];
      EncSingle(msg, kParamNRPN[p], val14);
      mCore->sendSysEx(msg, 8);
      mLastSent[p] = val14;
    }
  }
  mParamsPrimed = true;
}

// UI thread (single producer): enqueue a debug NRPN command. Drops if the ring is full.
void Zamphenom::PushDebugCmd(uint16_t id, uint16_t value)
{
  const uint32_t h = mDbgHead.load(std::memory_order_relaxed);
  const uint32_t t = mDbgTail.load(std::memory_order_acquire);
  if (h - t >= kDbgRingSize) return;                 // full
  mDbgRing[h & (kDbgRingSize - 1)] = {id, value};
  mDbgHead.store(h + 1, std::memory_order_release);
}

// Build the grouped named-NRPN menu (UI thread). Groups by the first path segment; each leaf
// item's tag is its index into kNrpnTable. On selection: set mDbgSelId + update the button label
// and the range readout.
void Zamphenom::BuildDebugMenu()
{
  mDbgMenu.Clear();
  mDbgMenu.SetFunction([this](IPopupMenu* pMenu) {
    IPopupMenu::Item* item = pMenu->GetChosenItem();
    if (!item) return;
    const int idx = item->GetTag();
    if (idx < 0 || idx >= zamphenom_nrpn::kNrpnCount) return;
    const auto& d = zamphenom_nrpn::kNrpnTable[idx];
    mDbgSelId = d.id;
    if (IGraphics* g = GetUI())
    {
      if (auto* c = g->GetControlWithTag(kCtrlDbgId))
        c->As<IVButtonControl>()->SetValueStr(d.name);
      if (auto* info = g->GetControlWithTag(kCtrlDbgInfo))
      {
        WDL_String s;
        s.SetFormatted(64, "range %d..%d  def %d", d.min, d.max, d.def);
        info->As<ITextControl>()->SetStr(s.Get());
      }
    }
  });

  std::map<std::string, IPopupMenu*> groups;
  for (int i = 0; i < zamphenom_nrpn::kNrpnCount; ++i)
  {
    std::string name = zamphenom_nrpn::kNrpnTable[i].name;
    const size_t slash = name.find('/');
    const std::string grp = (slash == std::string::npos) ? std::string("(misc)") : name.substr(0, slash);
    const std::string leaf = (slash == std::string::npos) ? name : name.substr(slash + 1);
    IPopupMenu*& sm = groups[grp];
    if (!sm)
    {
      sm = new IPopupMenu();
      mDbgMenu.AddItem(grp.c_str(), sm);
    }
    sm->AddItem(new IPopupMenu::Item(leaf.c_str(), IPopupMenu::Item::kNoFlags, i));
  }
}

// Audio thread (single consumer): drain queued debug commands into the engine.
void Zamphenom::DrainDebugCommands()
{
  uint32_t t = mDbgTail.load(std::memory_order_relaxed);
  const uint32_t h = mDbgHead.load(std::memory_order_acquire);
  while (t != h)
  {
    const DebugCmd c = mDbgRing[t & (kDbgRingSize - 1)];
    uint8_t msg[8];
    EncSingle(msg, c.id, c.value);
    mCore->sendSysEx(msg, 8);
    ++t;
  }
  mDbgTail.store(t, std::memory_order_release);
}

#if IPLUG_DSP

void Zamphenom::OnActivate(bool active)
{
  if (active)
  {
    mHostSampleRate = GetSampleRate();
    const double ratio = kDspSampleRate / mHostSampleRate;
    const size_t cap = (size_t)(GetBlockSize() * std::max(1.0, ratio)) + 8;
    mDspIn.assign(cap, 0);
    mDspOutL.assign(cap, 0);
    mDspOutR.assign(cap, 0);
    mDspFramesAccum = 0.0;
  }
  else
  {
    ReleaseEngine();
    mClaimAttempted = false;          // allow re-claim on next activation
  }
}

void Zamphenom::OnIdle()
{
  mSender.TransmitData(*this);   // push analyzer data + run the FFT (main thread)
#if IPLUG_EDITOR
  UpdateStatusText();
#endif
}

void Zamphenom::ProcessBlock(sample** inputs, sample** outputs, int nFrames)
{
  const int nOut = NOutChansConnected();
  const int nIn = NInChansConnected();

  // Not configured yet (no segDir/rig set) -- stay silent, don't attempt to claim the engine.
  if (mConfig.segDir.empty() || mConfig.rigStream.empty())
  {
    for (int c = 0; c < nOut; ++c)
      for (int s = 0; s < nFrames; ++s)
        outputs[c][s] = (sample)0;
    FeedAnalyzer(inputs, outputs, nIn, nFrames);
    return;
  }

  // First-block single-instance claim + warm-up kickoff.
  if (!mClaimAttempted)
  {
    mClaimAttempted = true;
    bool expected = false;
    if (gEngineOwned.compare_exchange_strong(expected, true))
    {
      mIsEngineOwner = true;
      mStatus.store(1, std::memory_order_relaxed);
      if (GetRenderingOffline())
        WarmCore();                   // no realtime deadline offline: warm synchronously
      else
        mWarmThread = std::thread(&Zamphenom::WarmCore, this);
    }
    else
    {
      mIsEngineOwner = false;         // lost: stay silent, show "engine in use"
      mStatus.store(3, std::memory_order_relaxed);
    }
  }

  // Not the owner, or still warming -> emit silence.
  if (!mIsEngineOwner || !mReady.load(std::memory_order_acquire))
  {
    for (int c = 0; c < nOut; ++c)
      for (int s = 0; s < nFrames; ++s)
        outputs[c][s] = (sample)0;
    FeedAnalyzer(inputs, outputs, nIn, nFrames);
    return;
  }

  // Push any changed knob/automation values + queued debug NRPNs into the engine (live).
  SyncChangedParams();
  DrainDebugCommands();

  const double outGain = DBToAmp(GetParam(kOutputGain)->Value());
  const bool native = std::fabs(mHostSampleRate - kDspSampleRate) < 1.0;

  if (native)
  {
    // 1:1 fast path (the tested configuration).
    for (int s = 0; s < nFrames; ++s)
      mDspIn[s] = ToDsp24(nIn > 0 ? inputs[0][s] : (sample)0);

    mCore->renderBlock(mDspIn.data(), mDspOutL.data(), mDspOutR.data(), (size_t)nFrames);

    for (int s = 0; s < nFrames; ++s)
    {
      const sample l = FromDsp24(mDspOutL[s], outGain);
      const sample r = FromDsp24(mDspOutR[s], outGain);
      if (nOut > 0) outputs[0][s] = l;
      for (int c = 1; c < nOut; ++c) outputs[c][s] = r;
    }
    FeedAnalyzer(inputs, outputs, nIn, nFrames);
    return;
  }

  // Non-44.1k host: simple block-local linear resample (v0 fallback).
  mDspFramesAccum += nFrames * (kDspSampleRate / mHostSampleRate);
  int k = (int)std::floor(mDspFramesAccum);
  mDspFramesAccum -= k;
  if (k < 1) k = 1;
  if ((size_t)k > mDspIn.size()) { mDspIn.resize(k); mDspOutL.resize(k); mDspOutR.resize(k); }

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
    mDspIn[j] = ToDsp24(a + (b - a) * frac);
  }

  mCore->renderBlock(mDspIn.data(), mDspOutL.data(), mDspOutR.data(), (size_t)k);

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
  }
  mSender.ProcessBlock(outputs, nFrames, kCtrlSpectrum, nOut);
}

// Feed the analyzer with dry input (ch0) overlaid against amp output (ch1) for comparison.
void Zamphenom::FeedAnalyzer(sample** inputs, sample** outputs, int nIn, int nFrames)
{
  sample* viz[2] = { (nIn > 0 && inputs && inputs[0]) ? inputs[0] : outputs[0], outputs[0] };
  mSender.ProcessBlock(viz, nFrames, kCtrlSpectrum, 2);
}

// Spectrum analyzer plumbing (mirrors the iPlug2 IPlugVisualizer example).
void Zamphenom::SyncSpectrumUI()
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

bool Zamphenom::OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData)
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

void Zamphenom::OnUIOpen()
{
  SyncSpectrumUI();
}

#endif // IPLUG_DSP
