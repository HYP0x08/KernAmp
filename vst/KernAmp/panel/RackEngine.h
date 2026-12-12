// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RackEngine: everything between the front panel and the DSP engine, without iPlug2 -- so the plugin
// and the headless end-to-end tests (tests/rack_e2e.cpp) run the very same code:
//   - engine lifecycle: per-instance engine created at the first audio block, background (or offline, synchronous) warm-up, the ready
//     flag, abortable warm-up, and a teardown that waits for in-flight audio blocks;
//   - the rig: firmware resources (FirmwareUi), .kipr parsing / stream building, the panel model;
//   - panel writes: model -> host-parameter mirror (callback) or the lock-free SPSC ring -> audio thread;
//   - the rack controls' mapping onto the model, and debounced rig browsing.
//
// Threads: "UI" methods run on one UI/main thread; BeginBlock/EndBlock/DrainWrites on the audio thread.
#pragma once

#include "FirmwareUi.h"
#include "KemperCore.h"
#include "Kipr.h"
#include "PanelModel.h"
#include "Performances.h"
#include "RackControls.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

class KemperCore;

namespace kernamp {

struct RackSettings {
  std::string segDir;   // DSP segments (BYOF)
  std::string fwDir;    // unpacked update (X/, CPUV2/)
  std::string rigPath;  // .kipr/.krig, or a pre-converted .stream
  std::string model = "MK2";   // "MK1" / "MK2": which Profiler generation the ARM side behaves like
};

// What the DSP is doing: a snapshot the audio thread takes every ~100 ms (seqlock; any thread reads it).
struct DspInfo {
  bool running = false;           // an engine is warmed up and rendering
  uint64_t frames = 0;            // DSP audio frames (44.1 kHz) since boot
  uint64_t instructions = 0;      // instructions executed since boot
  double mips = 0;                // instructions per second of audio, millions
  double load = 0;                // time spent rendering / real time of the audio rendered (1.0 = 100 %)
  uint64_t rigLoadedFrame = 0, spinSkips = 0;
  size_t lookahead = 0;                 // Live mode: frames the main output is handed out early (0 = off)
  uint64_t lookaheadMismatches = 0;     // ...frames whose early sample was not what was played (should stay 0)
  KemperCore::Registers regs{};
};

// The engine settings the plugin runs the DSP with (fixed; see warm()).
struct DspConfigInfo {
  uint32_t entry, spinSkip, instrPerFrame, msgGap, msgGapSmall;
  int jitAfterFrame;
  double sampleRate;
};

class RackEngine {
 public:
  enum Status { kNotConfigured = 0, kWarming = 1, kReady = 2, kInUse = 3 /* unused since 2026-11-19 (one engine per instance) */, kFailed = 4 };
  // UI thread: offered every model write first; return true if a host parameter took it (that parameter
  // then reaches the DSP through its own path), false to send it through the ring.
  using Mirror = std::function<bool(int nrpn, int value)>;

  RackEngine();
  ~RackEngine();

  // ---- UI thread ----
  // Tear down the engine (if any), load firmware resources + rig, and let the next audio block claim
  // and warm a fresh engine.
  void Configure(const RackSettings& s);
  // Another rig (Idle: the panel, PERFORM slots, Rig Manager, MIDI program changes) -- 2026-11-20: into the
  // RUNNING engine, the way the real device changes rigs: the firmware crossfades from the old rig to the new
  // one ("Rig Change Crossfade Time", Browse and Performance mode) and lets DLY / REV tails spill over. No gap;
  // the new rig plays ~75 ms after the next audio block (the paced SHI feed), and from ~100 ms it matches a
  // freshly warmed engine (residual -45..-50 dB, < -60 dB after 1 s; research/rigswitch_probe.cpp). Until
  // 2026-11-20 every rig change re-warmed a new engine: ~1.5 s of silence. Falls back to Configure when the
  // engine is not ready, the segments / firmware data / model change, or the rig cannot be changed this way.
  // Returns true if the rig was changed live.
  bool ChangeRig(const RackSettings& s);
  uint32_t LiveRigChanges() const { return m_liveChanges; }   // UI: how many rig changes went live (tests, DSP Info)
  // Live mode (2026-11-19): the engine hands the main output out kLiveLookahead frames early, read from the
  // firmware's transmit ring (KemperCoreConfig::outputLookahead) -- the DSP's own latency drops from 193 to 129
  // frames (4.4 -> 2.9 ms), bit-exact (research/latency_probe). Audio thread, every block before rendering:
  // SetLiveMode, then the engine follows at once (KemperCore::setOutputLookahead, no re-warm; the output steps
  // by 64 frames once when it changes).
  static constexpr size_t kLiveLookahead = 64;
  void SetLiveMode(bool on) { m_live.store(on, std::memory_order_relaxed); }
  bool LiveMode() const { return m_live.load(std::memory_order_relaxed); }
  // Tear down; the next block may claim again. The next engine plays the same rig AND every panel change
  // the old one had been sent (host deactivation, e.g. around an offline export) -- see warm().
  void Release();
  const RackSettings& Settings() const { return m_settings; }
  PanelModel& Model() { return m_panel; }
  const PanelModel& Model() const { return m_panel; }
  const FirmwareUi& Firmware() const { return m_fw; }
  bool HaveRig() const { return m_haveRig; }
  const KiprRig& Rig() const { return m_rig; }   // the loaded rig (valid while HaveRig())
  const std::string& Error() const { return m_error; }
  int GetStatus() const { return m_status.load(std::memory_order_relaxed); }
  // An audio block has claimed the engine since the last (re)configure: the warm-up runs. kWarming without it means
  // no audio arrives at all (the standalone app's device did not start, a host that does not process yet).
  bool AudioStarted() const { return m_isOwner.load(std::memory_order_relaxed); }

  void Flush(const Mirror& mirror);                 // model writes -> mirror or ring
  // Call regularly (plugin OnIdle). Pushes writes the ring had no room for; applies a debounced rig
  // step once input has been still for `settleMs`. Returns true if it re-configured.
  bool Idle(int settleMs = 250);
  void StepRig(int dir);                            // BROWSE / RIG keys: choose the target only
  const std::string& PendingRig() const { return m_pendingRig; }
  // Rig browser: the rig folder filtered and sorted the way the rig page's first two soft buttons
  // show. Values are the firmware's "Repository/Rigs Filter" / "Repository/Rigs Sorter" codes.
  std::vector<std::string> BrowseList() const;
  std::string BrowseFolder() const { return browseFolder(); }   // the rig folder the browser shows
  // The Rig Manager view's library tree: show this folder's rigs (UI thread). Loading a rig from the list then
  // leaves the folder where it is -- before, the folder was always the current rig's own, so a rig loaded from
  // another folder switched the browser to it and the factory rigs could not be reached again (2026-12-11).
  // An empty path goes back to the current rig's folder.
  void SetBrowseFolder(const std::string& dir) { m_browseDir = dir; }
  // Favourites (2026-12-11): the rig files' own "Favourite" text is an owner name, not a flag (see rigInfo), so the star is
  // KernAmp's own list: full rig paths, '|' joined, kept in config.json. `onChange` gets the new joined list after a toggle.
  void SetFavourites(const std::string& joined, std::function<void(const std::string&)> onChange);
  bool IsFavourite(const std::string& path) const { return m_favs.count(path) != 0 || Info(path).favourite; }
  void ToggleFavourite(const std::string& path);
  int RigFilter() const { return m_filter; }
  int RigSort() const { return m_sort; }
  void CycleRigFilter();
  void CycleRigSort();
  void SetRigFilter(int code);                      // ignored if the browser cannot evaluate it
  void SetRigSort(int code);
  static bool FilterSupported(int code);
  void SelectRig(const std::string& path, bool debounce = false);   // load this rig (rig manager); applied by Idle

  struct RigInfo {   // what the browser sorts and filters by, read from each rig file once
    std::string name, author, date, amp;
    int gain = -1, category = 0;   // Stack/Amp/Gain, Patch/Category1 (1 guitar, 2 bass, 3 acoustic)
    bool favourite = false;
    std::string comment;   // Patch/Tag/Comment
    std::map<int, std::string> str;   // every string of the file by its id (amp 0x10.., cabinet 0x20..): the library view's extra columns
    std::string owner;   // raw Patch/Tag/Favourite text: the owner name that marks "My Rigs", not a favourite flag
  };
  const RigInfo& Info(const std::string& path) const { return rigInfo(path); }
  std::string RigComment(const std::string& path) const { return rigInfo(path).comment; }

  // Rig files (the plugin's equivalent of the device's rig pool, a folder of .kipr / .krig):
  // StoreRig writes the loaded rig with every panel edit since it was loaded -- over the file (the
  // previous version is moved to <folder>/Trash) or as a new file. StoreSnapshot writes the same into
  // <folder>/Snapshots/<name> <date time>. DeleteRig moves the file to <folder>/Trash and selects the
  // next rig. All return false (and leave files alone) without a loaded .kipr/.krig rig.
  bool StoreRig(bool asNew, std::string* written = nullptr);
  bool StoreSnapshot(std::string* written = nullptr);
  bool DeleteRig(std::string* movedTo = nullptr);

  // File management in the library view (2026-12-11): the same operations on any rig file, not just the loaded one.
  // None of them deletes anything for good: a replaced or removed file goes to the <folder>/Trash of its folder. `path` of
  // the result is the file as it is now (renamed / copied / moved); `error` says what failed.
  struct FileResult { bool ok = false; std::string path, error; };
  FileResult RenameRigFile(const std::string& path, const std::string& newName);   // the rig's name tag and its file name
  FileResult EditRigFileInfo(const std::string& path, const std::string& name, const std::string& author,
                             const std::string& comment);                           // tags only, the file name stays
  FileResult CopyRigFile(const std::string& path, const std::string& destDir, bool move);   // also "Export" to any folder
  FileResult TrashRigFile(const std::string& path);                                 // -> <folder>/Trash
  FileResult NewRigFolder(const std::string& parent, const std::string& name);
  // The current rig with its amp (or cabinet) replaced by the one in the rig file `srcPath`: everything else stays, and the
  // result plays as an unsaved rig (like a Rig Manager preview; STORE saves it as a new file). See ComposeRig.
  bool UseRigPart(const std::string& srcPath, bool amp);
  // Copies every rig (.kipr / .krig, also in folders below) from `srcDir` into the rig folder; see the .cpp.
  struct ImportResult { int imported = 0, skipped = 0, failed = 0; std::string error; };
  ImportResult ImportRigFolder(const std::string& srcDir);
  bool CanStore() const { return m_haveRig && !m_rigBytes.empty() && !IsPerfPath(m_settings.rigPath); }
  // A loaded slot of one of the device's 125 performances (PerfBank, the positions Rig Manager syncs) is stored
  // back into that slot: STORE in performance mode (2026-11-19). WriteKipr with the panel edits and string
  // edits, then PerfBank::SetSlot into <rig folder>/Performances; the previous overlay file of that
  // performance, if any, is kept in <rig folder>/Trash. Performances read from .kipf files are not written.
  bool CanStoreSlot() const { return m_haveRig && !m_rigBytes.empty() && IsPerfPath(m_settings.rigPath) && m_loadedBankId > 0; }
  bool StoreSlot(std::string* what = nullptr);
  // Rig Manager's "store into a performance slot" (MIDI3 Performance/Target Bank + Target Slot for Store As,
  // then Actions/Execute 11): the loaded rig with its edits into slot `slot` of the performance at library
  // position `index` (a bank performance). If that is the loaded slot it is StoreSlot; otherwise the loaded
  // rig and its edits stay as they are.
  bool StoreRigToSlot(int index, int slot, std::string* what = nullptr);
  // Rig Manager selects a performance / slot (Performance/Index, Performance/SlotIndex): performance mode,
  // that position, that slot (an empty slot is only selected, nothing loads).
  void SelectPerformance(int index, int slot);
  // The performance bank changed on disk (Rig Manager stored a performance, a slot or the order): the
  // performance view is refreshed; a loaded slot keeps pointing at its performance when the order changed,
  // and reloads when its rig changed and the panel has nothing unsaved (edits would be lost otherwise).
  void PerformancesChanged();
  // A string tag of the loaded rig changed in Rig Manager's editor (tag 1 [4, id, text]: name 1, author 2,
  // comment 4, amp / cab tags 0x10.. / 0x20..; 2026-11-19). Kept like a panel edit of the device's edit
  // buffer and written by the next StoreRig / StoreSnapshot (WriteKipr); dropped when another rig loads.
  // False if the loaded rig file has no such string (WriteKipr would not add it).
  bool SetRigString(int id, const std::string& text);
  const std::map<int, std::string>& RigStringEdits() const { return m_stringEdits; }

  // ---- performance mode ----
  // A slot rig is addressed as "perf:<performance index>/<slot 0..4>" (a RackSettings::rigPath like a
  // file). The library: the factory performances in <fwDir>/F/factory.db plus .kipf files in the rig folder.
  static bool IsPerfPath(const std::string& p) { return p.compare(0, 5, "perf:") == 0; }
  // A rig Rig Manager sent to play without storing ("preview:<n>", 2026-11-20): from RM's local library or Rig
  // Exchange, i.e. not in the device's rig list. Like a performance slot it is not a file: the rig browser keeps
  // its folder, the config and the project keep the last rig file. STORE stores it as a new rig in that folder.
  static bool IsPreviewPath(const std::string& p) { return p.compare(0, 8, "preview:") == 0; }
  static bool IsFilePath(const std::string& p) { return !p.empty() && !IsPerfPath(p) && !IsPreviewPath(p); }
  // UI: play `kipr` (a rig file's bytes) without storing it; the rig changes on the next Idle (live, like any rig
  // change). Returns the rig path it will have ("preview:<n>"), empty if `kipr` is not a rig.
  std::string PreviewRig(const std::vector<uint8_t>& kipr);
  const PerformanceLibrary& Performances();
  void StepPerformance(int dir);   // RIG up / down, BROWSE: the next performance (debounced), its first slot
  void StepSlot(int dir);          // RIG left / right: the slot (loads at once)
  int PerformanceIndex() const { return m_perfIndex; }
  int SlotIndex() const { return m_perfSlot; }
  // COPY / PASTE (module on an edit page, whole rig on the rig page) and LOCK (the open module keeps its
  // settings across rig changes). Public for the tests.
  bool Copy();
  bool Paste();
  bool CanPaste() const;
  void ToggleLock();
  bool IsLocked(Module m) const { return m_lock.count(m) != 0; }
  // Mode knob: 0 off, 1 tuner, 2 browser, 3 performance, 4 profiling. Tuner selects the DSP's tuner
  // (Global/Tuner/TunerSelected -- the DSP then applies its TunerMute setting itself) and shows the
  // pitch of the input on the LCD (our own pitch detection; the DSP's tuner result is not read back).
  void SetMode(int mode);
  int Mode() const { return m_mode.load(std::memory_order_relaxed); }
  // audio thread: the input as the engine receives it, for the tuner (cheap; ignored unless tuning)
  void FeedInput(const float* x, int n, double sampleRate);
  void FeedInput(const double* x, int n, double sampleRate);

  // DSP status for an info page (any thread)
  DspInfo GetDspInfo() const;
  static DspConfigInfo GetDspConfig();
  bool TakeRedraw() { const bool r = m_redraw; m_redraw = false; return r; }   // panel state changed in Idle
  int BrowsePos() const { return m_browsePos; }

  // Rack controls -> model. HandleKnob/HandleButton return false for controls the host owns (GAIN and
  // VOLUME are host parameters in the plugin), which the caller handles itself.
  bool HandleKnob(RackKnob k, double delta);
  // Double-click on a knob (2026-11-20, owner's request): its parameter back to the value of the loaded rig (as loaded or
  // last stored; an undoable edit), or for a device setting without one, the firmware's default. False for the knobs
  // the plug-in owns (GAIN, VOLUME: host parameters); TYPE / BROWSE have nothing to reset (true, nothing done).
  bool ResetKnob(RackKnob k);
  bool KnobValue(RackKnob k, double& v01) const;
  void HandleButton(RackButton b);
  float ButtonLight(RackButton b) const;            // see RackHost::ButtonLight
  // The LCD shows a turned knob's value for a moment (LcdState::popup); HandleKnob does it for the knobs
  // it owns, the plugin for GAIN / VOLUME. FormatValue: the parameter's value the way the device shows it.
  void ShowKnobValue(const std::string& label, const std::string& value);
  // MIDI from a floorboard, UI thread (the plug-in hands the audio thread's messages over). The device's CC map
  // (KEMPER PROFILER MIDI Parameter Documentation 14.2, "MIDI Commands"): module switches 16-29, TAP 30, rotary speed /
  // delay infinity / freeze 33-35, performance and rig selection 47-54, Panorama 10, Delay / Reverb Mix and Feedback /
  // Time 68-71, Monitor Volume 73, the pedals 1 / 4 / 7 (wah / pitch / volume, sendPedal) and 11 (morph), the morph
  // button 80. Through the same model writes as the panel keys and knobs. True if `cc` is handled here; 31 (Tuner: the
  // mode knob) and 72 (Gain: a host parameter) are the plug-in's. Not done: Beat Scanner, performance scrolling, morph
  // by repeated slot presses (50-54), effect buttons 75-78, looper (81, 82).
  bool HandleMidiCC(int cc, int value);
  // An NRPN write (CC 99/98 address, 6/38 or 119 value; the documented addresses are the model's numbers): like a
  // parameter write from Rig Manager -- a rig edit below the device globals, a device setting from there on
  void HandleMidiNrpn(int nrpn, int value);
  // The DSP's looper: its state as the DSP reports it (System/LooperState 15914: 0 Empty, 1 Stopped, 2 Trigger,
  // 3 Overdub, 4 Playback, 5 First Recording -- System.xml LooperStateList), -1 before the first report
  int LooperState() const { return m_looperState; }
  // Effect buttons I-IIII (2026-11-21; the Remote / Stage keys, here in the plug-in's bottom bar and on CC 75-78):
  // press / release; the assignment page (the LCD: soft knob n = target n from the firmware's target list, soft
  // button n = its Thru / Toggle, a module key adds / removes that module's on / off, EXIT closes); the key's LED
  // (the firmware's FlbSlotOnOff: target 1's state, in the module's colour; nothing assigned: module A..D's LED).
  void EffectButton(int index, bool press) { effectButton(index, press); }
  void OpenEffectButtonPage(int index);   // the same index again closes it
  int EffectButtonPage() const { return m_fxPage; }
  struct FxLed { bool on = false; uint32_t rgb = 0; };
  FxLed EffectButtonLed(int index) const;
  int MorphPosition() const { return m_morphPos; }   // 0 = the rig's sound, 16383 = its morph sound
  const std::map<int, int>& MorphTargets() const { return m_morphTarget; }
  // Pedal links (SYSTEM page; the firmware's System/MIDI/VolumePedal_to_Wah, PitchPedal_to_Wah, Morph_to_Wah,
  // Morph_to_Pitch). As a 4-digit string for the config ("0011" = the firmware's defaults); "" = defaults.
  void SetPedalLinks(const std::string& links);
  std::string PedalLinks() const;
  bool TakePedalLinksChanged() { const bool c = m_linksChanged; m_linksChanged = false; return c; }
  int Pedal(int id) const { return id == 1 ? m_pedal[0] : id == 4 ? m_pedal[1] : id == 7 ? m_pedal[2] : -1; }
  static int Midi7To14(int v) { return v <= 64 ? v * 128 : 8192 + ((v - 64) * 8191 + 31) / 63; }   // 64 -> 8192, 127 -> 16383
  std::string FormatValue(const char* path, int value) const;
  double TempoBpm() const;                          // the rig's tempo (Patch/Tempo)

  // ---- host tempo (DAW sync) ----
  // While following is on and the host reports a tempo, the rig tempo (Patch/Tempo, which the DSP's tempo
  // synced effects use) follows the host, the way the device follows MIDI clock: the audio thread sends it
  // to the engine at once (SendHostTempo -- also covers offline renders and a freshly warmed engine, whose
  // rig stream just set the rig's own tempo), and FollowHostTempo (UI) shows it in the model and undoes a
  // tempo edited by hand. TAP then only moves the beat; with the transport running the TAP key flashes on
  // the host's beats. Not a rig edit, not undoable.
  void SetFollowHostTempo(bool on) { m_followHost.store(on, std::memory_order_relaxed); }
  bool FollowsHostTempo() const { return m_followHost.load(std::memory_order_relaxed); }
  bool HostTempoActive() const;                     // following, and the host gives a tempo
  bool FollowHostTempo();                           // UI, every idle: true if it changed the model (Flush next)
  // audio thread, every block before BeginBlock: the host's tempo (<= 0: none), song position in quarter
  // notes, and whether the transport runs
  void SetHostTime(double bpm, double ppq, bool playing);
  void SendHostTempo(KemperCore& core);             // audio thread, after DrainWrites

  // ---- PROFILER mode: Classic Profiling ----
  // The firmware's DSP does the whole measurement and computation: it plays its test signal on the Send (TX slot
  // 0), reads the reference amp back from the Return (RX slot 2), reports a status code (Profiling/StopStart) and
  // then sends the new profile -- amp parameters plus four 524-byte blobs (banks 0x11 / 0x21 / 0x31 / 0x41, the
  // rig file's own format) -- back over SHI. This is the ARM's part: arm the mode, Start / Abort / Refine,
  // collect what the DSP sends, show it, and STORE writes the blobs into the rig file. Profiling 2.0 (MK2 native
  // mode) does not run in the emulator and is not offered.
  enum class ProfPhase { Off, Armed, Measuring, Collecting, Done, Failed, Refining };
  ProfPhase ProfilingPhase() const { return m_prof.phase; }
  int ProfilingStatus() const { return m_prof.status; }       // last Profiling/StopStart from the DSP
  bool HasNewProfile() const { return !m_prof.blobs.empty(); }
  const std::map<int, std::vector<uint8_t>>& NewProfileBlobs() const { return m_prof.blobs; }
  int NewProfileGeneration() const { return m_prof.generation; }   // changes with every new blob set (profile, refine)
  bool TakeProfileChanged() { const bool c = m_prof.changed; m_prof.changed = false; return c; }   // UI: re-seed host params
  // Rig Manager's Profiling Assistant writes the Profiling parameters (2026-11-19): they go through the same
  // steps as the PROFILER page's keys -- Start / Abort (16067), Refine / Finish (16068) run this state machine,
  // the settings (monitor A/B, Clean, Return Level, No Cabinet, the EQ presets...) are set as the page sets them.
  // Returns false for numbers it does not handle. `refused` is set when RM asked for something this device cannot
  // do (Profiling 2.0, 16079 = 1: the emulator does not run it) -- the caller tells RM the value stays.
  bool ProfilingFromRemote(int nrpn, int value, bool& refused);
  // Audio thread: whether this block routes the Return input and the Send output (PROFILER mode).
  bool ProfilingIo() const { return Mode() == 4; }
  // Audio thread, after every renderBlock: the bytes the DSP queued for the ARM, handed to the UI thread
  // (Idle decodes them).
  void AfterRender(KemperCore& core);
  // Audio thread, PROFILER blocks: the Send and Return as the DSP sees them (24-bit) -- level meters on the page,
  // so a missing cable / routing shows before the DSP gives up with "No reference amp connected".
  void MeterProfilingIo(const int32_t* send, const int32_t* ret, size_t n);

  // ---- audio thread ----
  // Every block: BeginBlock (claims and starts the warm-up on the first block after Configure; offline
  // warms synchronously), then -- only if it returned an engine -- DrainWrites + render, then EndBlock.
  KemperCore* BeginBlock(bool offline);
  void EndBlock();
  void DrainWrites(KemperCore& core);
  // changes whenever the engine is torn down: a new engine (possibly at the old one's address) follows
  uint32_t EngineGeneration() const { return m_engineGen.load(std::memory_order_acquire); }
  // test hook: every NRPN delivered -- audio thread (ring, host tempo), or the warm-up (re-sends after Release)
  std::function<void(int nrpn, int value)> onSent;

 private:
  void releaseEngine();
  void prepareRig(bool keepFirmware = false);
  void rigChanged();          // Configure / ChangeRig: what follows any rig change (locks, views, tempo range)
  // the rig's profile is in banks the stream sends: v3 (0x11/0x21/0x31) or the old format (0x10/0x20)
  static bool profileSent(const KiprRig& r);
  void warm();
  bool pushRing(uint16_t id, uint16_t value);
  void pushUnsent();
  int nrpn(const char* path) const { return m_fw.nrpnFor(path); }

  RackSettings m_settings;
  FirmwareUi m_fw;
  KiprRig m_rig;
  bool m_haveRig = false;
  std::vector<uint8_t> m_stream;    // what warm() feeds the engine; written only while no warm thread runs
  PanelModel m_panel;
  std::string m_error;

  std::unique_ptr<KemperCore> m_core;
  std::thread m_warmThread;
  std::atomic<bool> m_ready{false}, m_claimAttempted{false}, m_isOwner{false}, m_abortWarm{false};
  std::atomic<int> m_inBlock{0};
  std::atomic<int> m_status{kNotConfigured};

  // host tempo: written by the audio thread (SetHostTime), read by the UI; Patch/Tempo's NRPN and range
  // are cached by Configure so the audio thread never touches m_fw
  std::atomic<bool> m_followHost{true}, m_hostPlaying{false};
  std::atomic<double> m_hostBpm{0.0}, m_hostPpq{0.0};
  std::atomic<int64_t> m_hostStampNs{0};            // steady_clock time of the block m_hostPpq belongs to
  std::atomic<int> m_tempoNrpn{-1}, m_tempoMin{0}, m_tempoMax{16383};
  // audio thread: last host tempo sent, and to which engine (a generation, not the pointer: a new engine
  // can be allocated where the old one was)
  std::atomic<uint32_t> m_engineGen{0};             // bumped by releaseEngine
  int m_tempoSent = -1;
  uint32_t m_tempoGen = 0;
  int hostTempoValue() const;                       // the host tempo in Patch/Tempo units, -1 if none

  struct Cmd { uint16_t id, value; };
  static constexpr uint32_t kRingSize = 64;   // power of two
  // A live rig change travels through the ring as a marker, in order with the writes around it: those queued
  // before it are the old rig's, those after it (locks, a re-armed PROFILER) the new one's. The stream itself
  // sits in one of a few slots (written by the UI while free, freed by the audio thread once sent).
  static constexpr uint16_t kRigMarker = 0xFFFF;
  static constexpr int kRigSlots = 4;
  std::vector<uint8_t> m_rigSlot[kRigSlots];
  std::atomic<bool> m_rigSlotBusy[kRigSlots] = {};
  int m_lamport = 131;                        // UI: the last lamport time sent (the boot stream ends at 131)
  // UI: the running engine has only ever played rigs whose profile the stream carries. Warmed with a rig without
  // one, the DSP keeps state later patch frames do not reset: rigswitch_probe, ENGL Morse Lead loaded before its
  // old-format blobs were sent -> 6505 #2 stayed -17 dB off a fresh 6505 engine, and so did every live change after
  // it (with the blobs sent: -42 dB and below). So the change after such a rig re-warms too.
  bool m_liveOk = false;
  std::vector<uint8_t> m_previewBytes;        // UI: the rig PreviewRig was given (what "preview:<n>" loads)
  int m_previewSeq = 0;
  uint32_t m_liveChanges = 0;
  Cmd m_ring[kRingSize];
  std::atomic<uint32_t> m_head{0}, m_tail{0};
  std::map<int, int> m_unsent;                // UI side: last value per NRPN waiting for ring space
  // What the engine has been told on top of its rig stream, so a new engine for the same rig can be told
  // again (Release; see warm()). m_dspWrites: UI side, the last value per NRPN queued for the DSP since the
  // rig was loaded (Configure clears it). m_replay: the copy Release hands to the next warm-up; like
  // m_stream, written only while no warm-up runs.
  std::map<int, int> m_dspWrites;
  std::vector<Cmd> m_replay;
  void queueDsp(int n, int v);                // UI: m_unsent + m_dspWrites

  std::string m_pendingRig;
  std::chrono::steady_clock::time_point m_pendingAt;
  int m_browsePos = 0;

  void tap();
  // TAP into the DSP (2026-11-21): Global/Tap (16002) press = 1 / release = 0. The DSP measures the taps itself and
  // reports Patch/Tempo (512); held, it runs its beat scanner (Global/BeatDetectionActive 16086 reported 16383 / 0)
  // and reports the tempo it hears. research/AGENTS.md "TAP / Beat Scanner".
  void dspTap(bool press);
  std::chrono::steady_clock::time_point m_tapEditUntil{};   // DSP tempo reports until then are the tap's (rig edits)
  bool m_dspTapHeld = false, m_beatScan = false;
  // Effect buttons I-IIII (CC 75-78; the Remote / Stage UI/KeystateFLB_STOMP_n): the rig's ModMatrix slot n
  // (Remote I..IIII, NRPN 0x5200 + 32 (n-1): Source, then 4 x {Type, Modifier, NRPN}). Source != 0 = assigned
  // (the device's assign macro writes 0x5100 + n-1, the key). Type 0 Off / 1 Simple; Modifier 0 Thru (the target
  // follows the key: press 1, release 0) / 1 Toggle (each press inverts the target). Nothing assigned: the key
  // switches module A..D like the original Remote's I-IIII (inferred, see AGENTS.md).
  void effectButton(int index, bool press);
  bool m_fxBtnHeld[4] = {false, false, false, false};
  int m_fxPage = -1;                 // the effect button whose assignment page is open
  double m_fxKnobAcc[4] = {0, 0, 0, 0};
  int fxParam(int index, const char* what, int target = 0) const;   // ModMatrix/Slot<n>/[Target<t>/]<what> NRPN
  void updateFxPage();
  void fxSetTarget(int index, int target, int nrpn);
  bool fxPageButton(RackButton b);   // a key while the assignment page is open; true if it was used
  std::string fxTargetName(int nrpn) const;
  // The morph button (CC 80; CC 50-54 on the slot / rig already loaded): the rig's Patch/MorphSwitchMode (16658)
  // On = momentary (held = morph sound), Off = each press toggles.
  void morphButton(bool press);
  void startMorphRamp(int to);
  bool m_ccSlotMorphHeld = false;   // a CC 50-54 press that was the morph button: its 0 is the release
  // CC 48 / 49 value 1 in performance mode: one step, then (held) scrolling until the 0 (inferred timing)
  struct PerfScroll { bool on = false; int dir = 0; std::chrono::steady_clock::time_point next; } m_perfScroll;
  void perfPreselectStep(int dir);
  // MIDI CC state (HandleMidiCC)
  bool m_ccTapHeld = false;         // CC 30 value 1 came, its 0 (release) not yet
  bool m_ccPerfHeld = false;        // CC 48/49 value 1 came in performance mode, its 0 stops (no second step)
  int m_ccPerfPreselect = -1;       // CC 47/48/49: performance a following CC 50-54 loads, -1 = the current one
  std::vector<int> m_ccAllOn;       // CC 16: the slots that were on when it switched them all off
  int ccSlotBase(int slot) const;   // NRPN of a module's parameter 0 (Type), -1 if unknown
  void ccSetModule(int slot, bool on, bool cutTail);
  // Pedals (CC 1 wah, 4 pitch, 7 volume): the DSP's own parameters 1, 4, 7. The ARM's DSPOutFilter sends its
  // System/MIDI/Controller00x_ToDSP (ids 400001 / 400004 / 400007) as id - 400000 (2026-11-21, 14.2.1 profiler.bin
  // 0xA07B149C..0xA07B18B0). Kept here (-1 = never moved) and sent again after a rig change or a new engine, so the
  // DSP follows the pedal as it stands; not part of the model, not an edit.
  int m_pedal[3] = {-1, -1, -1};
  // Looper (2026-11-21): the DSP program has it all (NRPN 16088..16094 = UI/KeystateFLB_1..5_Looper,
  // KeystateFLB_BANK_UP_Looper, Global/LooperStopAndErase, handlers P:$5D8B0..$5DB80; ProfMIDI2.xml "looperkeys"). The
  // ARM only passes the Remote's looper keys on, press = 1, release = 0, and shows the state the DSP reports back.
  static constexpr int kLooperKey0 = 16088, kLooperKeys = 7;
  int m_looperState = -1;
  void looperKey(int index, bool press);
  // Pedal links (PanelLogic, decoded 2026-11-21): the logic engine's connections [17, kind, name, source, target, condition]
  //   WahToPitch   Controller001 -> Controller004_ToDSP  if PitchPedal_to_Wah   ("WahPedal > Pitch")
  //   WahToVolume  Controller001 -> Controller007_ToDSP  if WahToVolumeRouting  ("WahPedal > Volume")
  //   MorphToWah   Global/Morph  -> Controller001_ToDSP  if Morph_to_Wah        (default on)
  //   MorphToPitch Global/Morph  -> Controller004_ToDSP  if Morph_to_Pitch      (default on)
  // WahToVolumeRouting = no active wah effect AND VolumePedal_to_Wah AND NOT (PitchPedal_to_Wah AND an active pedal pitch
  // effect). On and off pairs are exclusive (SystemMIDI ..._is_activated -> DeActivate...): Volume<->MorphToWah,
  // Pitch<->MorphToPitch. When WahToVolumeRouting turns off with the volume below 25 % and the rig's volume pedal range
  // not positive, ResetVolumePedal sets the volume to 4096.
  enum { kLinkWahToVol, kLinkWahToPitch, kLinkMorphToWah, kLinkMorphToPitch };
  int m_link[4] = {0, 0, 1, 1};
  bool m_linksChanged = false;
  bool m_wahToVolume = false;   // WahToVolumeRouting as last evaluated (Idle), for ResetVolumePedal
  int linkNrpn(int i) const;
  void syncLinksToModel();
  bool linkWrite(int nrpn, int v);   // Flush: a SYSTEM page toggle of a link; true if it was one
  int activeStompsOfKind(bool wah) const;   // Stomps.xml "PedalWahType Used" / "PedalPitchType Used", counted
  bool wahToVolumeRouting() const;
  void sendPedal(int id, int v);
  void resendPedals();
  // Morph (CC 11 pedal, CC 80 button): done by the ARM, not the DSP -- Access::LogicEngine::Parameter::GetMorphedValueRaw
  // (0xA00CA1F8): value = base + (((morph - base) * position + 0x2000) >> 14), position 0..16383; the result goes to the
  // DSP like any write. The rig's morph targets (func 8 blocks, KiprRig::morph) where they differ from the parameter.
  std::map<int, int> m_morphTarget;   // nrpn -> morph value
  int m_morphPos = 0;
  struct MorphRamp { bool on = false; int from = 0, to = 0; double seconds = 0; std::chrono::steady_clock::time_point start; } m_morphRamp;
  void setMorph(int position);
  double morphRampSeconds(bool rise) const;
  std::chrono::steady_clock::time_point m_popupUntil;

  // DSP -> ARM: bytes from the audio thread (SPSC), decoded on the UI thread
  static constexpr uint32_t kDspRing = 1u << 15;   // power of two; a profile burst is ~2.3 kB
  std::array<uint8_t, kDspRing> m_dspBytes{};
  std::atomic<uint32_t> m_dspHead{0}, m_dspTail{0};
  std::atomic<uint32_t> m_dspDropped{0};
  std::vector<uint8_t> m_dspMsg;                    // UI: the frame being assembled
  void pollDsp();
  void onDspValue(int id, int v);
  void onDspBlob(int bank, const std::vector<uint8_t>& data);

  struct Profiling {
    ProfPhase phase = ProfPhase::Off;
    int status = -1;                                // Profiling/StopStart as reported
    std::chrono::steady_clock::time_point t0;       // Start / Refine pressed
    double lastSec = -1;                            // elapsed seconds shown (redraw once a second)
    bool burst = false;                             // between the DSP's lamport echo and its 16097 = 0
    std::map<int, std::vector<uint8_t>> burstBlobs, blobs;
    bool changed = false;
    int generation = 0;                             // +1 for every complete blob set from the DSP
  } m_prof;
  std::atomic<float> m_sendPk{0.f}, m_retPk{0.f};   // peaks since the UI last looked (linear, audio -> UI)
  float m_sendDb = -120.f, m_retDb = -120.f;        // UI: shown levels (peak hold with a fall-off)
  std::chrono::steady_clock::time_point m_meterAt;
  void sendNrpn(int n, int v);                      // straight to the DSP, model updated, not an edit
  void profilingButton(int i);
  void updateProfilingView();
  std::string browseFolder() const;   // the rig folder (also while a performance slot is loaded)
  void updatePerformView();
  void selectPerf(int perf, int slot, bool debounce);
  bool storeSlotTo(int bankId, int slot, std::string* what);   // StoreSlot / StoreRigToSlot
  PerformanceLibrary m_perfLib;
  int m_perfIndex = 0, m_perfSlot = 0;
  std::string m_browseDir;            // chosen in the library tree; empty = the current rig's folder
  std::string m_browseRig;            // the last rig file loaded (to return to from performance mode)

  const RigInfo& rigInfo(const std::string& path) const;
  void updateBrowseTabs();
  mutable std::map<std::string, RigInfo> m_rigInfo;
  std::set<std::string> m_favs;
  std::function<void(const std::string&)> m_onFavs;
  int m_filter = 0, m_sort = 1;   // all rigs, sorted by name

  enum class Dlg { None, ConfirmDelete, StoreChoice, StoreSlot, Notice };
  void handleDialog(RackButton b);
  void notice(const std::string& title, const std::string& text);
  Dlg m_dlg = Dlg::None;
  std::chrono::steady_clock::time_point m_noticeUntil;
  std::vector<uint8_t> m_rigBytes;   // the loaded rig file as read (StoreRig rewrites it)
  std::map<int, std::string> m_stringEdits;   // SetRigString: string tags changed since the rig was loaded
  bool m_pathChanged = false, m_redraw = false;
  std::atomic<bool> m_live{false};
  int m_loadedBankId = 0;        // the loaded slot's performance (PerfBank id 1..125), 0 = not a bank slot
  bool m_forceReload = false;    // Idle reloads m_pendingRig even if it is the loaded path

  void updateTuner();
  static constexpr uint32_t kTunerBuf = 16384;   // power of two
  std::array<float, kTunerBuf> m_tunerBuf{};
  std::atomic<uint32_t> m_tunerW{0};
  std::atomic<double> m_tunerRate{44100.0};
  std::atomic<int> m_mode{2};
  std::chrono::steady_clock::time_point m_tunerAt;

  // DspInfo snapshot (audio thread writes, seqlock)
  void snapshot();
  mutable std::atomic<uint32_t> m_infoSeq{0};
  DspInfo m_info;
  std::chrono::steady_clock::time_point m_blockStart, m_lastSnap;
  double m_renderSec = 0;
  uint64_t m_snapFrames = 0, m_snapInstr = 0;
  bool m_blockActive = false;

  enum class ClipKind { None, Stomp, Amp, Eq, Cab, Input, Rig };
  static ClipKind kindOf(Module m);
  void applyLocks();
  struct Clip { ClipKind kind = ClipKind::None; std::map<Module, std::vector<int>> values; } m_clip;
  std::map<Module, std::vector<std::pair<int, int>>> m_lock;   // locked module -> its values
  std::chrono::steady_clock::time_point m_beatOrigin = std::chrono::steady_clock::now();
  std::vector<std::chrono::steady_clock::time_point> m_taps;
};

}  // namespace kernamp
