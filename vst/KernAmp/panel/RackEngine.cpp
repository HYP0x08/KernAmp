// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "RackEngine.h"

#include "KemperCore.h"
#include "PerfBank.h"

#include <algorithm>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace kernamp {

namespace {

bool readFile(const std::string& path, std::vector<uint8_t>& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !out.empty();
}

void encSingle(uint8_t out[8], int id, int value) {   // kwire.py enc_single: func 0x0B WriteSingle
  out[0] = 0xF4; out[1] = 0x0B; out[2] = 0x00;
  out[3] = (uint8_t)((id >> 7) & 0x7F); out[4] = (uint8_t)(id & 0x7F);
  out[5] = (uint8_t)((value >> 7) & 0x7F); out[6] = (uint8_t)(value & 0x7F);
  out[7] = 0xF7;
}

bool hasRigExtension(const std::string& name) {
  const size_t dot = name.find_last_of('.');
  if (dot == std::string::npos) return false;
  std::string ext = name.substr(dot + 1);
  for (auto& ch : ext) ch = (char)tolower((unsigned char)ch);
  return ext == "kipr" || ext == "krig";
}

std::vector<std::string> listRigFiles(const std::string& dir) {
  std::vector<std::string> out;
#ifdef _WIN32
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do { if (hasRigExtension(fd.cFileName)) out.push_back(dir + "\\" + fd.cFileName); } while (FindNextFileA(h, &fd));
    FindClose(h);
  }
#else
  if (DIR* d = opendir(dir.c_str())) {
    while (dirent* e = readdir(d))
      if (hasRigExtension(e->d_name)) out.push_back(dir + "/" + e->d_name);
    closedir(d);
  }
#endif
  std::sort(out.begin(), out.end());
  return out;
}

// Rig files in `dir` and all folders below it (not hidden ones, not a rig folder's own Trash / Snapshots),
// sorted. `depth` stops symlink loops.
void listRigFilesDeep(const std::string& dir, std::vector<std::string>& out, int depth = 0) {
  if (depth > 16) return;
  std::vector<std::string> sub;
  auto skipDir = [](const std::string& n) { return n.empty() || n[0] == '.' || n == "Trash" || n == "Snapshots"; };
#ifdef _WIN32
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      const std::string n = fd.cFileName;
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (!skipDir(n)) sub.push_back(dir + "\\" + n); }
      else if (hasRigExtension(n)) out.push_back(dir + "\\" + n);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }
#else
  if (DIR* d = opendir(dir.c_str())) {
    while (dirent* e = readdir(d)) {
      const std::string n = e->d_name, p = dir + "/" + n;
      struct stat st;
      if (stat(p.c_str(), &st) != 0) continue;
      if (S_ISDIR(st.st_mode)) { if (!skipDir(n)) sub.push_back(p); }
      else if (hasRigExtension(n)) out.push_back(p);
    }
    closedir(d);
  }
#endif
  std::sort(sub.begin(), sub.end());
  for (const auto& s : sub) listRigFilesDeep(s, out, depth + 1);
}

bool writeFile(const std::string& path, const std::vector<uint8_t>& b) {
  const std::string tmp = path + ".tmp";
  {
    std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
    if (!o) return false;
    o.write((const char*)b.data(), (std::streamsize)b.size());
    if (!o) return false;
  }
  std::remove(path.c_str());   // Windows rename does not replace
  return std::rename(tmp.c_str(), path.c_str()) == 0;
}

bool fileExists(const std::string& p) { std::ifstream f(p, std::ios::binary); return (bool)f; }

void makeDir(const std::string& p) {
#ifdef _WIN32
  CreateDirectoryA(p.c_str(), nullptr);
#else
  mkdir(p.c_str(), 0755);
#endif
}

std::string timestamp() {   // local "YYYY-MM-DD HH-MM-SS" (file-name safe)
  const std::time_t t = std::time(nullptr);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  char b[32];
  std::strftime(b, sizeof b, "%Y-%m-%d %H-%M-%S", &tm);
  return b;
}

std::string safeName(const std::string& s) {
  std::string o;
  for (char c : s) o += (strchr("/\\:*?\"<>|", c) || (unsigned char)c < 0x20) ? '_' : c;
  while (!o.empty() && (o.back() == ' ' || o.back() == '.')) o.pop_back();
  return o.empty() ? std::string("Rig") : o;
}

// <dir>/<stem><ext>, or <stem> 2, <stem> 3 ... if taken
std::string uniquePath(const std::string& dir, const std::string& stem, const std::string& ext) {
  std::string p = dir + "/" + stem + ext;
  for (int k = 2; fileExists(p) && k < 10000; ++k) p = dir + "/" + stem + " " + std::to_string(k) + ext;
  return p;
}

}  // namespace

RackEngine::RackEngine() = default;

RackEngine::~RackEngine() { releaseEngine(); }

// ---- lifecycle ---------------------------------------------------------------------------------

void RackEngine::releaseEngine() {
  m_looperState = -1;   // the loop lives in the DSP's memory: a new engine starts with an empty looper
  // Take the engine away from the audio thread BEFORE destroying it: clear the ready flag, ask a running
  // warm-up to stop, and wait for a block that already passed the check to leave (m_inBlock).
  m_ready.store(false, std::memory_order_seq_cst);
  m_abortWarm.store(true, std::memory_order_seq_cst);
  for (int i = 0; i < 2000 && m_inBlock.load(std::memory_order_seq_cst) > 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  if (m_warmThread.joinable()) m_warmThread.join();
  m_abortWarm.store(false, std::memory_order_seq_cst);
  m_core.reset();
  m_engineGen.fetch_add(1, std::memory_order_release);   // the next engine gets the host tempo again
  for (auto& b : m_rigSlotBusy) b.store(false, std::memory_order_relaxed);   // no block runs: markers are dropped with the ring
  m_lamport = 131;   // a new engine boots through 129..131
  m_snapFrames = m_snapInstr = 0;   // the next engine counts from boot again
  m_renderSec = 0;
  m_isOwner = false;
}

void RackEngine::Release() {
  m_claimAttempted.store(true);
  releaseEngine();
  // The model -- and so the panel -- keeps every change made since the rig was loaded, but the next engine
  // boots from the rig stream, i.e. the rig FILE. Until 2026-11-19 nothing told it about those changes: a
  // delay switched off on the panel, then an offline export (VST3 hosts deactivate the plug-in to switch it
  // to offline processing and back, OnActivate(false) -> here), and the export -- and the playback after it
  // -- had the delay on again while the panel still showed it off. warm() now sends the new engine what the
  // old one had been sent through the ring (m_replay, handed over like m_stream: no warm-up runs now).
  // Configure (another rig, or the same one reloaded) starts from the file on purpose and clears this.
  m_replay.clear();
  for (const auto& kv : m_dspWrites) m_replay.push_back({(uint16_t)kv.first, (uint16_t)kv.second});
  // What still waits in the ring / m_unsent is in m_replay with its latest value. Left there it would reach the
  // new engine after the replay -- and with the ring full (more than 64 writes no block drained), its newest
  // entry for an NRPN is older than the replay's, the correction waiting in m_unsent for an Idle that need not
  // come during an export. No block can drain the ring now (claims are held), so it is ours to empty.
  m_tail.store(m_head.load(std::memory_order_acquire), std::memory_order_release);
  m_unsent.clear();
  m_claimAttempted.store(false);
}

void RackEngine::Configure(const RackSettings& s) {
  m_claimAttempted.store(true);   // hold claims: no block may start a warm-up while we rebuild
  releaseEngine();                // ...and any block already past that point has left
  m_settings = s;
  prepareRig();                   // warm thread is joined: safe to rebuild m_stream
  m_tail.store(m_head.load(std::memory_order_acquire), std::memory_order_release);   // old rig's writes
  m_unsent.clear();
  m_dspWrites.clear();   // the new engine starts from the rig file (the writes below are recorded again)
  m_replay.clear();
  m_status.store(m_settings.segDir.empty() || m_stream.empty() ? kNotConfigured : kWarming);
  m_liveOk = m_haveRig && profileSent(m_rig);
  m_claimAttempted.store(false);
  rigChanged();
  resendPedals();   // the new engine boots with its own pedal state; the pedal has not moved
}

bool RackEngine::ChangeRig(const RackSettings& s) {
  // Only into a running engine of the same kind: same segments, firmware data and model (the model is a
  // boot-time global), and only rigs whose profile the stream carries (v3 banks, or old-format 0x10/0x20 that the
  // DSP converts). The patch frame replaces parameters and profile data; a rig without any would keep the previous
  // rig's amp and cabinet: rigswitch_probe, ENGL Morse Lead before its old-format blobs were sent -- the DSP's
  // profile tables (X/Y:$4FA40.., the cabinet FIR at Y:$3E98) stayed the old rig's.
  auto rebuild = [&] { Configure(s); return false; };
  if (!m_liveOk || !m_ready.load(std::memory_order_acquire) || !m_isOwner.load(std::memory_order_acquire)) return rebuild();
  if (s.segDir != m_settings.segDir || s.fwDir != m_settings.fwDir || s.model != m_settings.model) return rebuild();
  int slot = -1;
  for (int i = 0; i < kRigSlots && slot < 0; ++i)
    if (!m_rigSlotBusy[i].load(std::memory_order_acquire)) slot = i;   // freed by the audio thread
  if (slot < 0 || m_head.load(std::memory_order_relaxed) - m_tail.load(std::memory_order_acquire) >= kRingSize) return rebuild();
  // From here the old rig is gone on the UI side; any failure below re-warms (Configure reloads it all).
  // The engine is ready, so no warm-up runs: m_stream is ours to rebuild.
  m_settings = s;
  prepareRig(true);   // the firmware data stays loaded (same folder): ~40 ms less per change
  if (!m_haveRig || m_stream.empty() || !profileSent(m_rig)) return rebuild();
  m_lamport = m_lamport >= 16383 ? 132 : m_lamport + 1;
  std::vector<uint8_t> change = RigChangeStream(m_stream, m_lamport);
  if (change.empty()) return rebuild();
  m_rigSlot[slot].swap(change);
  m_rigSlotBusy[slot].store(true, std::memory_order_release);
  // writes still waiting for ring space belonged to the old rig; queued ones go first and are overwritten
  m_unsent.clear();
  if (!pushRing(kRigMarker, (uint16_t)slot)) { m_rigSlotBusy[slot].store(false); return rebuild(); }
  // What a later re-warm (Release) replays on top of the new rig's stream: the globals sent so far stay set in
  // the running DSP (the change stream leaves them alone), the old rig's parameters do not.
  for (auto it = m_dspWrites.begin(); it != m_dspWrites.end();)
    it = it->first < 16000 ? m_dspWrites.erase(it) : std::next(it);
  m_replay.clear();
  ++m_liveChanges;
  rigChanged();
  resendPedals();   // after the rig in the ring; kept for a later re-warm too
  return true;
}

bool RackEngine::profileSent(const KiprRig& r) {
  return (r.blobs.count(0x11) && r.blobs.count(0x21) && r.blobs.count(0x31)) || r.blobs.count(0x10) || r.blobs.count(0x20);
}

void RackEngine::rigChanged() {
  syncLinksToModel();   // SetRig cleared the model's values, the SYSTEM page shows these
  if (m_fxPage >= 0) updateFxPage();   // the new rig's effect-button assignments
  // morph: the new rig's targets, the rig's own sound (its stream carries the parameters, not morphed)
  m_morphTarget.clear();
  m_morphPos = 0;
  m_morphRamp.on = false;
  if (m_haveRig)
    for (const auto& blk : m_rig.morph) {
      auto it = m_rig.params.find(blk.first);
      if (it == m_rig.params.end()) continue;
      for (size_t k = 0; k < blk.second.size() && k < it->second.size(); ++k)
        if (blk.second[k] != it->second[k]) m_morphTarget[blk.first + (int)k] = blk.second[k];
    }
  {   // Patch/Tempo for the audio thread's host tempo (it never reads m_fw)
    const int n = nrpn("Patch/Tempo");
    const ParamFormat* pf = n >= 0 ? m_fw.paramFormat("Patch/Tempo") : nullptr;
    m_tempoMin.store(pf ? pf->min : 0);
    m_tempoMax.store(pf && pf->max > 0 ? pf->max : 16383);
    m_tempoNrpn.store(n);
  }
  // a new engine with the rig's own profile: an unstored new profile is gone, a measurement with it; in
  // PROFILER mode the new engine is armed again (the write waits in the ring until it is ready)
  m_prof.blobs.clear();
  m_prof.burst = false;
  m_dspMsg.clear();
  if (m_prof.phase != ProfPhase::Off) {
    m_prof.phase = ProfPhase::Armed;
    m_prof.status = -1;
    sendNrpn(16064, 1);
    updateProfilingView();
  }
  applyLocks();   // locked modules keep their settings in the new rig
  if (Mode() == 3) updatePerformView();
  if (Mode() == 1) {   // the boot stream deselects the DSP's tuner; still tuning
    const int nSel = nrpn("Global/Tuner/TunerSelected");
    if (nSel >= 0) m_panel.SetGlobal(nSel, 1);
  }
}

void RackEngine::applyLocks() {
  std::array<bool, (size_t)Module::Count> flags{};
  std::vector<std::pair<int, int>> all;
  for (const auto& kv : m_lock) {
    flags[(size_t)kv.first] = true;
    all.insert(all.end(), kv.second.begin(), kv.second.end());
  }
  if (!all.empty()) m_panel.ApplyValues(all, false);
  m_panel.SetLocked(flags);
}

RackEngine::ClipKind RackEngine::kindOf(Module m) {
  switch (m) {
    case Module::StompA: case Module::StompB: case Module::StompC: case Module::StompD:
    case Module::X: case Module::Mod: case Module::Delay: case Module::Reverb: return ClipKind::Stomp;
    case Module::Amp: return ClipKind::Amp;
    case Module::Eq: return ClipKind::Eq;
    case Module::Cab: return ClipKind::Cab;
    case Module::Input: return ClipKind::Input;
    default: return ClipKind::None;
  }
}

namespace {
const Module kRigModules[] = {Module::Input, Module::StompA, Module::StompB, Module::StompC, Module::StompD, Module::Amp,
                              Module::Eq, Module::Cab, Module::X, Module::Mod, Module::Delay, Module::Reverb};
}

bool RackEngine::Copy() {
  using T = ArmDisplay::UiText;
  const Module open = m_panel.OpenModule();
  Clip c;
  auto take = [&](Module m) {
    std::vector<int> v;
    for (int n : m_panel.ModuleUnit(m)) v.push_back(m_panel.Value(n));
    if (!v.empty()) c.values[m] = v;
  };
  if (open == Module::Count) {
    if (!m_haveRig) return false;
    c.kind = ClipKind::Rig;
    for (Module m : kRigModules) take(m);
  } else {
    c.kind = kindOf(open);
    if (c.kind == ClipKind::None) return false;
    take(open);
  }
  if (c.values.empty()) return false;
  m_clip = c;
  const T label = c.kind == ClipKind::Rig ? T::CopyRig : c.kind == ClipKind::Stomp ? T::CopyEffect : c.kind == ClipKind::Amp ? T::CopyAmp
                  : c.kind == ClipKind::Eq ? T::CopyEq : c.kind == ClipKind::Cab ? T::CopyCabinet : T::Copy;
  notice(m_fw.uiText(label), open == Module::Count ? rigInfo(m_settings.rigPath).name : m_panel.State().lcd.title);
  return true;
}

bool RackEngine::CanPaste() const {
  if (m_clip.kind == ClipKind::None || !m_haveRig) return false;
  const Module open = m_panel.OpenModule();
  return open == Module::Count ? m_clip.kind == ClipKind::Rig : kindOf(open) == m_clip.kind;
}

bool RackEngine::Paste() {
  using T = ArmDisplay::UiText;
  if (!CanPaste()) return false;
  const Module open = m_panel.OpenModule();
  std::vector<std::pair<int, int>> w;
  auto put = [&](Module dst, const std::vector<int>& vals) {
    const auto unit = m_panel.ModuleUnit(dst);
    for (size_t k = 0; k < unit.size() && k < vals.size(); ++k) w.emplace_back(unit[k], vals[k]);
  };
  if (open == Module::Count) for (const auto& kv : m_clip.values) put(kv.first, kv.second);
  else put(open, m_clip.values.begin()->second);
  m_panel.ApplyValues(w, true);   // one undo step
  const T label = m_clip.kind == ClipKind::Rig ? T::PasteRig : m_clip.kind == ClipKind::Stomp ? T::PasteStompEffect
                  : m_clip.kind == ClipKind::Amp ? T::PasteAmp : m_clip.kind == ClipKind::Cab ? T::PasteCabinet
                  : m_clip.kind == ClipKind::Input ? T::PasteInput : T::Paste;
  notice(m_fw.uiText(label), open == Module::Count ? rigInfo(m_settings.rigPath).name : m_panel.State().lcd.title);
  return true;
}

void RackEngine::ToggleLock() {
  const Module open = m_panel.OpenModule();
  if (kindOf(open) == ClipKind::None) return;
  if (m_lock.count(open)) m_lock.erase(open);
  else {
    std::vector<std::pair<int, int>> v;
    for (int n : m_panel.ModuleUnit(open)) v.emplace_back(n, m_panel.Value(n));
    if (v.empty()) return;
    m_lock[open] = v;
  }
  std::array<bool, (size_t)Module::Count> flags{};
  for (const auto& kv : m_lock) flags[(size_t)kv.first] = true;
  m_panel.SetLocked(flags);
}

void RackEngine::prepareRig(bool keepFirmware) {
  m_error.clear();
  std::string err;
  if (!keepFirmware || !m_fw.loaded()) {
    m_fw = FirmwareUi();
    if (!m_settings.fwDir.empty() && !m_fw.load(m_settings.fwDir, err)) m_error = "firmware data: " + err;
  }
  m_haveRig = false;
  m_stream.clear();
  std::vector<uint8_t> bytes;
  m_rigBytes.clear();
  m_stringEdits.clear();   // they belonged to the rig loaded before
  m_dlg = Dlg::None;
  m_loadedBankId = 0;
  bool got = false;
  if (IsPerfPath(m_settings.rigPath)) {   // a performance slot: "perf:<index>/<slot>"
    m_perfLib.load(m_settings.fwDir, browseFolder());
    int pi = -1, si = -1;
    if (sscanf(m_settings.rigPath.c_str() + 5, "%d/%d", &pi, &si) == 2 && pi >= 0 && (size_t)pi < m_perfLib.size() && si >= 0 && si < 5) {
      bytes = m_perfLib.at((size_t)pi).slots[(size_t)si].rig;
      got = !bytes.empty();
      m_perfIndex = pi;
      m_perfSlot = si;
      m_loadedBankId = m_perfLib.at((size_t)pi).bankId;
    }
  } else if (IsPreviewPath(m_settings.rigPath)) {   // a rig Rig Manager sent to play (PreviewRig)
    bytes = m_previewBytes;
    got = !bytes.empty();
  } else if (!m_settings.rigPath.empty()) {
    got = readFile(m_settings.rigPath, bytes);
    if (got) m_browseRig = m_settings.rigPath;
  }
  if (got) {
    if (LooksLikeKipr(bytes)) {
      if (!m_fw.loaded()) { if (m_error.empty()) m_error = "a .kipr rig needs the firmware data folder"; }
      else if (ParseKipr(bytes, m_rig, err)) {
        // the DSP is told which generation it runs on (Global/DSPHardwareModel): MK1 2, MK2 4
        m_stream = BuildRigStream(m_rig, m_fw, false, m_settings.model == "MK1" ? 2 : 4);
        m_haveRig = true;
        m_rigBytes = bytes;
      }
      else m_error = "rig: " + err;
    } else {
      m_stream = bytes;   // a pre-converted .stream: plays, but carries no panel info
    }
  }
  m_panel.SetFirmware(&m_fw);
  m_panel.SetRig(m_haveRig ? &m_rig : nullptr, m_stream.empty() ? nullptr : &m_stream);
  m_rigInfo.clear();   // the firmware data (string ids, NRPNs) may have changed
  updateBrowseTabs();
}

void RackEngine::warm() {
  if (m_stream.empty()) { m_status.store(kFailed); return; }
  KemperCoreConfig cfg;
  cfg.segDir = m_settings.segDir;
  const DspConfigInfo dc = GetDspConfig();
  cfg.entry = dc.entry;               // the standard fast-boot shortcut
  cfg.spinSkip = {dc.spinSkip};       // firmware 14.2.x idle loop (806 used 0x89f -- do not mix)
  // JIT from frame 8000, not 2 (2026-11-18): around frame 2800-4600 the firmware's boot-time linker
  // patches code in the shared RAM through X writes, which the JIT does not track, so code it compiled
  // before the patch ran stale and every rig came out ~1.1 dB off the interpreter. From frame 8000 the
  // linker is done and the JIT compiles the patched code. Do not go back to <= 1: that switches modes
  // right as post-load NRPNs are processed.
  cfg.jitAfterFrame = dc.jitAfterFrame;
  cfg.aguBitreverse = true;
  cfg.instrPerFrame = dc.instrPerFrame;   // over-clocking below this creates audible artifacts
  cfg.msgGap = dc.msgGap;
  cfg.msgGapSmall = dc.msgGapSmall;
  // Live mode is switched on per block once the engine plays (KemperCore::setOutputLookahead), not during the
  // warm-up: right after boot the first rig load writes the transmit ring late (research/AGENTS.md, a few dozen
  // early samples at -126 dBFS would not be final), and the warm-up's output is thrown away anyway.
  cfg.outputLookahead = 0;
  m_core = std::make_unique<KemperCore>(cfg);
  if (!m_core->boot()) { m_core.reset(); m_status.store(kFailed); return; }

  const size_t CHUNK = 2048;
  std::vector<int32_t> zin(CHUNK, 0), ol(CHUNK), orr(CHUNK);
  auto run = [&](size_t frames) {
    for (size_t done = 0; done < frames && !m_abortWarm.load(std::memory_order_relaxed);) {
      const size_t c = std::min(CHUNK, frames - done);
      m_core->renderBlock(zin.data(), ol.data(), orr.data(), c);
      done += c;
    }
  };
  run(12000);                         // boot-settle before injection
  auto waitLoaded = [&] {             // the SHI feed is paced (msgGap / msgGapSmall frames per message)
    for (size_t guard = 0; m_core->isRigLoading() && guard < 600000 && !m_abortWarm.load(std::memory_order_relaxed); guard += CHUNK)
      m_core->renderBlock(zin.data(), ol.data(), orr.data(), CHUNK);
  };
  m_core->loadRig(m_stream.data(), m_stream.size());
  waitLoaded();
  // Let the load transient die out before going "ready" (otherwise the first seconds are a drone).
  run(18000);                         // the JIT activates during this window
  // A re-warm of the same rig (Release): what the previous engine had been sent on top of the rig stream --
  // panel edits, device settings (tuner, PROFILER armed), locks -- in the same single-value messages the ring
  // carries, before the engine is handed out. Not through the ring: it has 64 slots and its overflow waits for
  // the UI's Idle, which need not run during an offline export (this runs inside that export's first block);
  // and this way the first block the engine renders already has them. Writes made after Release still come
  // through the ring, later, and win. Host-parameter mirrored NRPNs never pass the ring:
  // KernAmp::SyncChangedParams sends those to every new engine itself.
  // After the settle, not straight after the rig stream (2026-11-19, rack_e2e, Soft Egg rig, its DLY slot's
  // Spring Reverb switched off): sent right after the stream, the switch left a lasting difference against an
  // engine switched off through the ring (residual -34 dB, not decaying, with a trace of the reverb in it);
  // sent here, where ring writes land too, -45 dB 3 s after ready and falling, and -70 dB -- as close as two
  // ring switches 1 s apart -- once the reference is given the same extra frames this wait costs. The firmware
  // is apparently still setting the rig up for a while after the last message.
  if (!m_replay.empty() && !m_abortWarm.load(std::memory_order_relaxed)) {
    for (const Cmd& c : m_replay) {
      uint8_t msg[8];
      encSingle(msg, c.id, c.value);
      m_core->sendSysEx(msg, 8);
      if (onSent) onSent(c.id, c.value);
    }
    waitLoaded();
  }
  if (m_abortWarm.load(std::memory_order_relaxed)) return;   // releaseEngine resets m_core
  m_ready.store(true, std::memory_order_release);
  m_status.store(kReady);
}

KemperCore* RackEngine::BeginBlock(bool offline) {
  // Count the block in before looking at any engine state -- including the claim, which may start the
  // warm thread. releaseEngine waits for this count to drop before tearing anything down.
  m_inBlock.fetch_add(1, std::memory_order_seq_cst);
  if (m_settings.segDir.empty() || m_stream.empty()) return nullptr;   // not configured: stay silent
  // The engine is created at the first audio block, never in a constructor: hosts construct many plugin
  // instances while scanning. Every instance has its own engine. Until 2026-11-19 only one engine could
  // run per process (a process-wide claim, other instances showed "engine in use"), because dsp56kEmu kept
  // the "first rig loaded, JIT may skip frame-sync spins" flag in a global (g_esaiFrameSyncJitLoaded); it is
  // a per-DSP member now, and the globals left are research switches the plugin never sets (KemperCore.cpp
  // configureJit). Each instance costs one more emulated DSP of CPU.
  if (!m_claimAttempted.load()) {
    m_claimAttempted.store(true);
    m_isOwner = true;
    m_status.store(kWarming);
    if (offline) warm();
    else m_warmThread = std::thread(&RackEngine::warm, this);
  }
  if (!m_isOwner || !m_ready.load(std::memory_order_seq_cst)) return nullptr;
  m_blockActive = true;
  m_blockStart = std::chrono::steady_clock::now();
  return m_core.get();
}

void RackEngine::EndBlock() {
  if (m_blockActive) {   // audio thread, engine still valid (teardown waits for this block)
    m_blockActive = false;
    const auto now = std::chrono::steady_clock::now();
    m_renderSec += std::chrono::duration<double>(now - m_blockStart).count();
    if (now - m_lastSnap >= std::chrono::milliseconds(100)) {
      m_lastSnap = now;
      snapshot();
    }
  }
  m_inBlock.fetch_sub(1, std::memory_order_seq_cst);
}

DspConfigInfo RackEngine::GetDspConfig() {
  // jitAfterFrame / instrPerFrame / message gaps: the values verified against the interpreter and by ear
  // (AGENTS.md); spinSkip is the 14.2.x idle loop (the P program is the same in 14.2.1 and 14.2.2)
  return DspConfigInfo{0x802, 0x893, 44000, 200, 40, 8000, 44100.0};
}

void RackEngine::snapshot() {
  DspInfo d;
  d.running = true;
  d.frames = m_core->frameCount();
  d.instructions = m_core->instructionCounter();
  const double sec = (double)(d.frames - m_snapFrames) / 44100.0;
  if (sec > 0 && d.frames > m_snapFrames) {
    d.load = m_renderSec / sec;
    d.mips = (double)(d.instructions - m_snapInstr) / sec / 1e6;
  } else {
    d.load = m_info.load;
    d.mips = m_info.mips;
  }
  m_renderSec = 0;
  m_snapFrames = d.frames;
  m_snapInstr = d.instructions;
  d.rigLoadedFrame = m_core->rigLoadedFrame();
  d.spinSkips = m_core->spinSkipCount();
  d.lookahead = m_core->outputLookahead();
  d.lookaheadMismatches = m_core->lookaheadMismatches();
  d.regs = m_core->getRegisters();
  m_infoSeq.fetch_add(1, std::memory_order_acq_rel);   // odd: writing
  m_info = d;
  m_infoSeq.fetch_add(1, std::memory_order_release);
}

DspInfo RackEngine::GetDspInfo() const {
  for (int tries = 0; tries < 1000; ++tries) {
    const uint32_t a = m_infoSeq.load(std::memory_order_acquire);
    if (a & 1) continue;
    DspInfo d = m_info;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (m_infoSeq.load(std::memory_order_relaxed) == a) {
      if (GetStatus() != kReady) d.running = false;
      return d;
    }
  }
  return DspInfo{};
}

// ---- panel writes --------------------------------------------------------------------------------

bool RackEngine::pushRing(uint16_t id, uint16_t value) {
  const uint32_t h = m_head.load(std::memory_order_relaxed);
  const uint32_t t = m_tail.load(std::memory_order_acquire);
  if (h - t >= kRingSize) return false;
  m_ring[h & (kRingSize - 1)] = {id, value};
  m_head.store(h + 1, std::memory_order_release);
  return true;
}

void RackEngine::pushUnsent() {
  for (auto it = m_unsent.begin(); it != m_unsent.end();) {
    if (!pushRing((uint16_t)it->first, (uint16_t)it->second)) break;
    it = m_unsent.erase(it);
  }
}

void RackEngine::Flush(const Mirror& mirror) {
  // NRPNs >= 16384 are ARM-side settings the DSP never sees: they stay in the model only.
  for (const auto& w : m_panel.TakePendingWrites()) {
    if (linkWrite(w.first, w.second)) continue;
    if (mirror && mirror(w.first, w.second)) continue;
    if (w.first >= 0 && w.first < 16384) queueDsp(w.first, w.second);
  }
  pushUnsent();
}

void RackEngine::queueDsp(int n, int v) {
  m_unsent[n] = v;
  // Profiling/StopStart and Profiling/PostProfiling are commands (start / abort a measurement, refine), not
  // settings: a new engine must not be told to start measuring again. Everything else is a state.
  // The looper keys (16088..16094) are key presses, not states either: a new engine starts with an empty looper.
  // Global/Tap (16002) is a key as well.
  if (n != 16067 && n != 16068 && n != 16002 && (n < kLooperKey0 || n >= kLooperKey0 + kLooperKeys)) m_dspWrites[n] = v;
}

void RackEngine::DrainWrites(KemperCore& core) {
  uint32_t t = m_tail.load(std::memory_order_relaxed);
  const uint32_t h = m_head.load(std::memory_order_acquire);
  for (; t != h; ++t) {
    const Cmd c = m_ring[t & (kRingSize - 1)];
    if (c.id == kRigMarker) {   // a live rig change (ChangeRig): after the writes before it, before those after it
      const int slot = c.value % kRigSlots;
      const auto& st = m_rigSlot[slot];
      core.sendSysEx(st.data(), st.size());
      m_rigSlotBusy[slot].store(false, std::memory_order_release);
      // the engine now plays a rig it has no host tempo / host parameters for: SendHostTempo (this block, after
      // this) and KernAmp::SyncChangedParams (next block) treat it like a new engine -- sent after the stream
      m_engineGen.fetch_add(1, std::memory_order_release);
      if (onSent) onSent(-1, slot);
      continue;
    }
    uint8_t msg[8];
    encSingle(msg, c.id, c.value);
    core.sendSysEx(msg, 8);
    if (onSent) onSent(c.id, c.value);
  }
  m_tail.store(t, std::memory_order_release);
}

void RackEngine::ShowKnobValue(const std::string& label, const std::string& value) {
  m_panel.ShowPopup(label, value);
  m_popupUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
}

std::string RackEngine::FormatValue(const char* path, int value) const {
  if (!m_fw.loaded()) return std::to_string(value);
  std::string s = m_fw.formatValue(path, value);
  return s.empty() ? std::to_string(value) : s;
}

bool RackEngine::Idle(int settleMs) {
  if (m_perfScroll.on) {   // CC 48 / 49 held in performance mode
    const auto now = std::chrono::steady_clock::now();
    if (Mode() != 3) m_perfScroll.on = false;
    else if (now >= m_perfScroll.next) {
      perfPreselectStep(m_perfScroll.dir);
      m_perfScroll.next = now + std::chrono::milliseconds(200);
    }
  }
  {   // ResetVolumePedalTrigger: the wah pedal stops being the volume pedal (a wah came on, a link went off)
    const bool now = wahToVolumeRouting();
    if (m_wahToVolume && !now) {
      // VolPedRangeIsNotPositive And Volume lt 25p (Patch/VolumePedalRange < 8192, the volume below 4096) -> 4096
      const int range = m_panel.Value(nrpn("Patch/VolumePedalRange"), 0);
      if (range < 8192 && m_pedal[2] >= 0 && m_pedal[2] < 4096) sendPedal(7, 4096);
    }
    m_wahToVolume = now;
  }
  if (m_morphRamp.on) {   // CC 80 (morph button): ramp to the morph / base sound over the rig's Rise / Fall time
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_morphRamp.start).count();
    const double k = m_morphRamp.seconds > 0 ? std::min(1.0, t / m_morphRamp.seconds) : 1.0;
    const int pos = m_morphRamp.from + (int)std::lround((m_morphRamp.to - m_morphRamp.from) * k);
    if (pos != m_morphPos) setMorph(pos);
    if (k >= 1.0) m_morphRamp.on = false;
  }
  pushUnsent();
  pollDsp();
  if (m_prof.phase != ProfPhase::Off) {   // Send / Return meters, about 6 times a second
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(now - m_meterAt).count();
    if (dt >= 0.15) {
      m_meterAt = now;
      auto db = [](float lin) { return lin > 1e-6f ? 20.f * std::log10(lin) : -120.f; };
      const float s = db(m_sendPk.exchange(0.f)), r = db(m_retPk.exchange(0.f));
      const float fall = (float)std::min(1.0, dt) * 30.f;   // dB per second
      const float ns = std::max(s, m_sendDb - fall), nr = std::max(r, m_retDb - fall);
      if ((int)ns != (int)m_sendDb || (int)nr != (int)m_retDb) { m_sendDb = ns; m_retDb = nr; updateProfilingView(); m_redraw = true; }
    }
  }
  if (m_prof.phase == ProfPhase::Measuring || m_prof.phase == ProfPhase::Refining || m_prof.phase == ProfPhase::Collecting) {
    const double sec = std::floor(std::chrono::duration<double>(std::chrono::steady_clock::now() - m_prof.t0).count());
    if (sec != m_prof.lastSec) { m_prof.lastSec = sec; updateProfilingView(); m_redraw = true; }
    // a result code without the profile data after it (the DSP did not send blobs): stop waiting
    if (m_prof.phase == ProfPhase::Collecting && sec > 90) { m_prof.phase = ProfPhase::Failed; updateProfilingView(); }
  }
  if (Mode() == 1) updateTuner();
  if (m_panel.PopupOpen() && std::chrono::steady_clock::now() >= m_popupUntil) {
    m_panel.HidePopup();
    m_redraw = true;
  }
  if (m_dlg == Dlg::Notice && std::chrono::steady_clock::now() >= m_noticeUntil) {
    m_dlg = Dlg::None;
    m_panel.CloseDialog();
    m_redraw = true;
  }
  if (m_pathChanged) {   // stored as a new file: the plugin saves the new path
    m_pathChanged = false;
    return true;
  }
  if (m_pendingRig.empty() || std::chrono::steady_clock::now() - m_pendingAt < std::chrono::milliseconds(settleMs))
    return false;
  const std::string target = m_pendingRig;
  m_pendingRig.clear();
  const bool force = m_forceReload;
  m_forceReload = false;
  if (target == m_settings.rigPath && !force) return false;
  RackSettings s = m_settings;
  s.rigPath = target;
  ChangeRig(s);   // live into the running engine, or a re-warm
  return true;
}

void RackEngine::StepRig(int dir) {
  const std::string& from = IsFilePath(m_pendingRig) ? m_pendingRig
                            : !IsFilePath(m_settings.rigPath) ? m_browseRig : m_settings.rigPath;
  const size_t sep = from.find_last_of("\\/");
  if (sep == std::string::npos) return;
  const auto files = BrowseList();
  if (files.empty()) return;
  auto it = std::find(files.begin(), files.end(), from);
  // a rig outside the current filter: start from the first (or last) one in the list
  long idx = it == files.end() ? (dir > 0 ? 0 : (long)files.size() - 1) : (long)(it - files.begin()) + dir;
  idx = ((idx % (long)files.size()) + (long)files.size()) % (long)files.size();
  m_pendingRig = files[(size_t)idx];
  m_pendingAt = std::chrono::steady_clock::now();
  m_browsePos += dir;
}

// ---- rig browser: filter and sort ------------------------------------------------------------------

namespace {
std::string lower(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}
// filter codes this browser can evaluate: all, favourites, non-favourites, current author, bass, acoustic.
// "My Rigs" (3) needs the device owner's name and "Last Imported" (5) an import history -- skipped.
}  // namespace

bool RackEngine::FilterSupported(int v) { return v == 0 || v == 1 || v == 2 || v == 4 || v == 6 || v == 7; }

void RackEngine::SetRigFilter(int code) {
  if (!FilterSupported(code)) return;
  m_filter = code;
  updateBrowseTabs();
}

void RackEngine::SetRigSort(int code) {
  if (code < 0 || code > 140) return;   // 0..9 the device's sort list; 20.. the library view's extra columns (key = 10 + string id)
  m_sort = code;
  updateBrowseTabs();
}

void RackEngine::SetFavourites(const std::string& joined, std::function<void(const std::string&)> onChange) {
  m_favs.clear();
  size_t a = 0;
  while (a <= joined.size()) {
    size_t b = joined.find('|', a);
    if (b == std::string::npos) b = joined.size();
    if (b > a) m_favs.insert(joined.substr(a, b - a));
    a = b + 1;
  }
  m_onFavs = std::move(onChange);
}

void RackEngine::ToggleFavourite(const std::string& path) {
  if (!m_favs.erase(path)) m_favs.insert(path);
  if (m_onFavs) {
    std::string s;
    for (const auto& f : m_favs) s += (s.empty() ? "" : "|") + f;
    m_onFavs(s);
  }
  updateBrowseTabs();   // the Favourites filter may now list a different set
}

const RackEngine::RigInfo& RackEngine::rigInfo(const std::string& path) const {
  auto it = m_rigInfo.find(path);
  if (it != m_rigInfo.end()) return it->second;
  RigInfo info;
  const size_t sep = path.find_last_of("\\/"), dot = path.find_last_of('.');
  info.name = IsPreviewPath(path) ? std::string("Rig Manager") : path.substr(sep + 1, dot == std::string::npos || dot < sep + 1 ? std::string::npos : dot - sep - 1);
  std::vector<uint8_t> bytes;
  KiprRig rig;
  std::string err;
  const bool got = IsPreviewPath(path) ? (bytes = m_previewBytes, !bytes.empty()) : readFile(path, bytes);
  if (m_fw.loaded() && got && LooksLikeKipr(bytes) && ParseKipr(bytes, rig, err)) {
    std::string cab;
    for (const auto& kv : rig.strings) {
      if (!kv.second.empty()) info.str[kv.first] = kv.second;
      const std::string p = m_fw.stringParam(kv.first);
      if (p == "Patch/Name" && !kv.second.empty()) info.name = kv.second;
      else if (p == "Patch/Tag/Author") info.author = kv.second;
      else if (p == "Patch/Tag/Date") info.date = kv.second;
      else if (p == "Patch/Tag/Comment") info.comment = kv.second;
      // 2026-12-11: "Patch/Tag/Favourite" is NOT a flag. In the 363 factory rigs of 14.2.2 it holds a person's name in 176
      // of them ("M Britt", "Uwe Bossert", "Kemper"...); the firmware's own comment (Shared.xml, "MyRig handling") says the
      // device writes the *owner name* there to mark "My Rigs", and the erase-all dialog lists "Favorites" and "My Rigs"
      // as two separate kinds. The old test (any non-empty text) put a star on about half the factory rigs and made the
      // Favourites filter show them. Only a literal flag value counts here; the name is kept for a future "My Rigs"
      // filter (needs the device owner name, which KernAmp does not store yet).
      else if (p == "Patch/Tag/Favourite") { info.owner = kv.second; info.favourite = (kv.second == "1"); }
      else if (p == "Stack/Amp/NameTag") info.amp = kv.second;
      else if (p == "Stack/Cabinet/NameTag") cab = kv.second;
    }
    info.amp += "/" + cab;   // the device sorts by amp, then cabinet ("Amp/C...")
    int v;
    if (nrpn("Stack/Amp/Gain") >= 0 && rig.value(nrpn("Stack/Amp/Gain"), v)) info.gain = v;
    if (nrpn("Patch/Category1") >= 0 && rig.value(nrpn("Patch/Category1"), v)) info.category = v;
  }
  return m_rigInfo.emplace(path, std::move(info)).first->second;
}

std::vector<std::string> RackEngine::BrowseList() const {
  const std::string from = !IsFilePath(m_settings.rigPath) ? m_browseRig : m_settings.rigPath;
  const std::string folder = browseFolder();
  if (folder.empty()) return {};
  std::vector<std::string> files = listRigFiles(folder);
  const std::string author = lower(rigInfo(from).author);
  files.erase(std::remove_if(files.begin(), files.end(), [&](const std::string& f) {
    const RigInfo& r = rigInfo(f);
    switch (m_filter) {
      case 1: return !IsFavourite(f);
      case 2: return IsFavourite(f);
      case 4: return lower(r.author) != author;
      case 6: return r.category != 2;
      case 7: return r.category != 3;
      default: return false;
    }
  }), files.end());
  // sorter codes come in pairs: key = code / 2 (name, author, date, amp/cab, gain); even = descending
  const int key = m_sort / 2;
  const bool desc = m_sort % 2 == 0;
  std::stable_sort(files.begin(), files.end(), [&](const std::string& a, const std::string& b) {
    const RigInfo &ra = rigInfo(a), &rb = rigInfo(b);
    int c = 0;
    switch (key) {
      case 1: c = lower(ra.author).compare(lower(rb.author)); break;
      case 2: c = ra.date.compare(rb.date); break;   // "YYYY-MM-DD hh:mm"
      case 3: c = lower(ra.amp).compare(lower(rb.amp)); break;
      case 4: c = ra.gain < rb.gain ? -1 : ra.gain > rb.gain ? 1 : 0; break;
      default:
        if (key >= 10) {   // a library-view column: key = 10 + the string id of the file's text (see RigManagerView's kExtraCols)
          const auto ia = ra.str.find(key - 10), ib = rb.str.find(key - 10);
          const std::string sa = ia == ra.str.end() ? std::string() : lower(ia->second), sb = ib == rb.str.end() ? std::string() : lower(ib->second);
          c = sa.compare(sb);
        }
        break;
    }
    if (desc) c = -c;
    if (c == 0) c = lower(ra.name).compare(lower(rb.name)) * (key == 0 && desc ? -1 : 1);
    if (c == 0) c = a.compare(b);
    return c < 0;
  });
  return files;
}

void RackEngine::CycleRigFilter() {
  const auto* l = m_fw.listEntries("FilterList");
  if (!l || l->empty()) return;
  size_t i = 0;
  while (i < l->size() && (*l)[i].first != m_filter) ++i;
  for (size_t k = 1; k <= l->size(); ++k) {
    const int v = (*l)[(i + k) % l->size()].first;
    if (FilterSupported(v)) { m_filter = v; break; }
  }
  updateBrowseTabs();
}

void RackEngine::CycleRigSort() {
  const auto* l = m_fw.listEntries("SortList");
  if (!l || l->empty()) return;
  size_t i = 0;
  while (i < l->size() && (*l)[i].first != m_sort) ++i;
  m_sort = (*l)[(i + 1) % l->size()].first;
  updateBrowseTabs();
}

void RackEngine::updateBrowseTabs() {
  auto label = [&](const char* list, int v) -> std::string {
    if (const auto* l = m_fw.listEntries(list))
      for (const auto& e : *l) if (e.first == v) return e.second;
    return {};
  };
  const bool files = CanStore();
  m_panel.SetBrowseTabs({label("FilterList", m_filter), label("SortList", m_sort),
                         files ? m_fw.uiText(ArmDisplay::UiText::Delete) : std::string(),
                         files ? m_fw.uiText(ArmDisplay::UiText::StoreSnapshot) : std::string()});
}

// ---- mode knob, tuner -------------------------------------------------------------------------------

void RackEngine::SetMode(int mode) {
  const int before = Mode();
  m_mode.store(mode, std::memory_order_relaxed);
  const int nSel = nrpn("Global/Tuner/TunerSelected");
  if (nSel >= 0 && (before == 1) != (mode == 1)) m_panel.SetGlobal(nSel, mode == 1 ? 1 : 0);
  std::string msg;
  if (mode == 3) {
    const auto& lib = Performances();
    if (lib.size() == 0) msg = "No performances: needs F/factory.db in the firmware folder, or .kipf files";
    else if (!IsPerfPath(m_settings.rigPath)) StepPerformance(0);   // the remembered performance, first slot
    updatePerformView();
  } else if (before == 3 && IsPerfPath(m_settings.rigPath) && !m_browseRig.empty()) {
    SelectRig(m_browseRig);   // back to the rig browser: the last rig file
  }
  // PROFILER: entering arms the DSP's profiling (Profiling/ProfilerArmed, as the device's ModeSwitch_Profiling
  // macro does); leaving stops a measurement / refinement and disarms (ModeSwitch_Browse: StopStart = 0,
  // PostProfiling = 0, ProfilerArmed = 0). A new profile stays in the engine (and STORE can still write it)
  // until the rig changes.
  if (mode == 4 && before != 4) {
    m_prof.phase = ProfPhase::Armed;
    m_prof.status = -1;
    sendNrpn(16064, 1);
  } else if (mode != 4 && before == 4) {
    if (m_prof.phase == ProfPhase::Measuring) sendNrpn(16067, 0);
    sendNrpn(16068, 0);
    sendNrpn(16064, 0);
    m_prof.phase = ProfPhase::Off;
  }
  if (mode == 4 && !m_fw.loaded()) msg = "PROFILER needs the firmware data";
  m_panel.SetMode(mode, msg);
  updateProfilingView();
  if (mode == 1) { m_panel.SetTuner(false, "", 0, 0, 0); m_tunerAt = {}; }
  m_redraw = true;
}

void RackEngine::FeedInput(const float* x, int n, double sampleRate) {
  if (Mode() != 1 || !x) return;
  m_tunerRate.store(sampleRate, std::memory_order_relaxed);
  uint32_t w = m_tunerW.load(std::memory_order_relaxed);
  for (int i = 0; i < n; ++i) m_tunerBuf[(w + (uint32_t)i) & (kTunerBuf - 1)] = x[i];
  m_tunerW.store(w + (uint32_t)n, std::memory_order_release);
}

void RackEngine::FeedInput(const double* x, int n, double sampleRate) {
  if (Mode() != 1 || !x) return;
  m_tunerRate.store(sampleRate, std::memory_order_relaxed);
  uint32_t w = m_tunerW.load(std::memory_order_relaxed);
  for (int i = 0; i < n; ++i) m_tunerBuf[(w + (uint32_t)i) & (kTunerBuf - 1)] = (float)x[i];
  m_tunerW.store(w + (uint32_t)n, std::memory_order_release);
}

// YIN pitch estimate of the latest input, ~20 times a second; a reading below -60 dBFS shows no note.
void RackEngine::updateTuner() {
  const auto now = std::chrono::steady_clock::now();
  if (now - m_tunerAt < std::chrono::milliseconds(50)) return;
  m_tunerAt = now;
  const double sr = m_tunerRate.load(std::memory_order_relaxed);
  const int W = (int)(sr * 0.04), tauMax = std::min((int)(sr / 50.0), W - 2), tauMin = (int)(sr / 1400.0);
  std::vector<float> x((size_t)(W + tauMax));
  const uint32_t w = m_tunerW.load(std::memory_order_acquire);
  for (size_t i = 0; i < x.size(); ++i) x[i] = m_tunerBuf[(w - (uint32_t)x.size() + (uint32_t)i) & (kTunerBuf - 1)];
  double e = 0;
  for (int i = 0; i < W; ++i) e += (double)x[(size_t)i] * x[(size_t)i];
  bool valid = false;
  double f0 = 0;
  if (10 * std::log10(e / W + 1e-30) > -60) {
    std::vector<double> d((size_t)tauMax + 1, 0.0);
    double run = 0;
    int best = -1;
    for (int tau = 1; tau <= tauMax; ++tau) {
      double acc = 0;
      for (int i = 0; i < W; ++i) { const double t = x[(size_t)i] - x[(size_t)(i + tau)]; acc += t * t; }
      run += acc;
      d[(size_t)tau] = run > 0 ? acc * tau / run : 1.0;   // cumulative mean normalised difference
    }
    for (int tau = tauMin; tau < tauMax; ++tau)
      if (d[(size_t)tau] < 0.12) {
        while (tau + 1 < tauMax && d[(size_t)tau + 1] < d[(size_t)tau]) ++tau;
        best = tau;
        break;
      }
    if (best > 0) {
      const double a = d[(size_t)best - 1], b = d[(size_t)best], c = d[(size_t)best + 1];
      const double den = a - 2 * b + c;
      const double t = best + (den != 0 ? 0.5 * (a - c) / den : 0.0);
      f0 = sr / t;
      valid = f0 > 25 && f0 < 2000;
    }
  }
  static const char* const kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  if (valid) {
    const double midi = 69 + 12 * std::log2(f0 / 440.0);
    const int m = (int)std::lround(midi);
    m_panel.SetTuner(true, kNames[((m % 12) + 12) % 12], m / 12 - 1, (float)((midi - m) * 100.0), (float)f0);
  } else {
    m_panel.SetTuner(false, "", 0, 0, 0);
  }
  m_redraw = true;
}

// ---- rig files: store, snapshot, delete ---------------------------------------------------------------

std::string RackEngine::PreviewRig(const std::vector<uint8_t>& kipr) {
  KiprRig r;
  std::string err;
  if (!LooksLikeKipr(kipr) || !ParseKipr(kipr, r, err)) return {};
  // A new path every time, so Idle sees a change even when the same rig is previewed again. The bytes are
  // swapped in only now: prepareRig reads them when Idle applies the change (UI thread, like this).
  m_previewBytes = kipr;
  const std::string path = "preview:" + std::to_string(++m_previewSeq);
  m_rigInfo.erase(m_settings.rigPath);
  SelectRig(path, false);
  return path;
}

void RackEngine::SelectRig(const std::string& path, bool debounce) {
  if (path.empty()) return;
  m_pendingRig = path;
  m_pendingAt = std::chrono::steady_clock::now() - (debounce ? std::chrono::hours(0) : std::chrono::hours(1));
}

std::string RackEngine::browseFolder() const {
  if (!m_browseDir.empty()) return m_browseDir;
  const std::string& p = !IsFilePath(m_settings.rigPath) ? m_browseRig : m_settings.rigPath;
  const size_t sep = p.find_last_of("\\/");
  return sep == std::string::npos ? std::string() : p.substr(0, sep);
}

const PerformanceLibrary& RackEngine::Performances() {
  m_perfLib.load(m_settings.fwDir, browseFolder());
  return m_perfLib;
}

void RackEngine::selectPerf(int perf, int slot, bool debounce) {
  const auto& lib = Performances();
  if (lib.size() == 0) return;
  m_perfIndex = ((perf % (int)lib.size()) + (int)lib.size()) % (int)lib.size();
  m_perfSlot = std::max(0, std::min(4, slot));
  updatePerformView();
  const auto& p = lib.at((size_t)m_perfIndex);
  if (!p.slots[(size_t)m_perfSlot].rig.empty())
    SelectRig("perf:" + std::to_string(m_perfIndex) + "/" + std::to_string(m_perfSlot), debounce);
}

void RackEngine::StepPerformance(int dir) {
  const auto& lib = Performances();
  if (lib.size() == 0) return;
  const int next = m_perfIndex + dir;
  const auto& p = lib.at((size_t)(((next % (int)lib.size()) + (int)lib.size()) % (int)lib.size()));
  int first = 0;   // the first slot that holds a rig
  while (first < 4 && p.slots[(size_t)first].rig.empty()) ++first;
  selectPerf(next, first, true);
}

void RackEngine::StepSlot(int dir) {
  const auto& lib = Performances();
  if (lib.size() == 0) return;
  const auto& p = lib.at((size_t)m_perfIndex);
  int s = m_perfSlot;
  for (int k = 0; k < 5; ++k) {   // the next slot with a rig (empty slots are skipped)
    s = ((s + dir) % 5 + 5) % 5;
    if (!p.slots[(size_t)s].rig.empty()) break;
  }
  selectPerf(m_perfIndex, s, false);
}

void RackEngine::updatePerformView() {
  PerformView v;
  const auto& lib = m_perfLib;
  if (lib.size() && (size_t)m_perfIndex < lib.size()) {
    const auto& p = lib.at((size_t)m_perfIndex);
    v.valid = true;
    v.name = p.name;
    v.source = p.source;
    v.number = m_perfIndex + 1;
    v.count = (int)lib.size();
    v.active = IsPerfPath(m_settings.rigPath) || IsPerfPath(m_pendingRig) ? m_perfSlot : -1;
    for (size_t k = 0; k < 5; ++k) {
      v.empty[k] = p.slots[k].rig.empty();
      v.slots[k] = p.slots[k].name;
    }
  }
  m_panel.SetPerform(v);
}

namespace {
void splitPath(const std::string& p, std::string& dir, std::string& stem, std::string& ext) {
  const size_t sep = p.find_last_of("\\/");
  dir = sep == std::string::npos ? "." : p.substr(0, sep);
  const std::string file = sep == std::string::npos ? p : p.substr(sep + 1);
  const size_t dot = file.find_last_of('.');
  stem = dot == std::string::npos ? file : file.substr(0, dot);
  ext = dot == std::string::npos ? "" : file.substr(dot);
}
}  // namespace

RackEngine::ImportResult RackEngine::ImportRigFolder(const std::string& srcDir) {
  // Every rig file under srcDir that parses as a rig is copied into the rig folder (the one the browser
  // shows). A file with the same name and the same bytes is already there: skipped. Same name, other bytes:
  // stored as "<name> 2" etc. The source folder is only read.
  ImportResult r;
  const std::string dst = browseFolder();
  if (dst.empty()) { r.error = "no rig folder yet: load a rig first (Rig... or Import kaos.bin...)"; return r; }
  std::vector<std::string> files;
  listRigFilesDeep(srcDir, files);
  if (files.empty()) { r.error = "no .kipr / .krig files in " + srcDir; return r; }
  for (const auto& f : files) {
    std::vector<uint8_t> bytes;
    KiprRig rig;
    std::string err;
    if (!readFile(f, bytes) || !LooksLikeKipr(bytes) || !ParseKipr(bytes, rig, err)) { ++r.failed; continue; }
    std::string dir, stem, ext;
    splitPath(f, dir, stem, ext);
    const std::string same = dst + "/" + stem + ext;
    std::vector<uint8_t> there;
    if (readFile(same, there) && there == bytes) { ++r.skipped; continue; }
    const std::string path = uniquePath(dst, stem, ext);
    if (!writeFile(path, bytes)) { ++r.failed; continue; }
    ++r.imported;
  }
  return r;
}

bool RackEngine::SetRigString(int id, const std::string& text) {
  // Only the rig's own string tags (the ones its file carries: WriteKipr replaces existing string events and
  // adds none) -- Rig Manager also writes strings that are its own display texts (16378..16383).
  // A slot of a bank performance takes them too (StoreSlot writes them, 2026-11-19); a .kipf slot has nowhere
  // to store them.
  if (!m_haveRig || (IsPerfPath(m_settings.rigPath) && m_loadedBankId <= 0) || !m_rig.strings.count(id)) return false;
  auto it = m_rig.strings.find(id);
  if (it->second == text) m_stringEdits.erase(id);   // back to what the file says
  else m_stringEdits[id] = text;
  return true;
}

bool RackEngine::StoreRig(bool asNew, std::string* written) {
  if (!CanStore()) return false;
  std::vector<uint8_t> out;
  std::string err;
  if (!WriteKipr(m_rigBytes, m_panel.Edits(), m_stringEdits, out, err, m_prof.blobs)) { m_error = "store: " + err; return false; }
  std::string dir, stem, ext;
  splitPath(m_settings.rigPath, dir, stem, ext);
  if (IsPreviewPath(m_settings.rigPath)) {   // not a file: a new rig in the rig browser's folder
    asNew = true;
    dir = browseFolder();
    ext = ".kipr";
    if (dir.empty()) { m_error = "store: no rig folder"; return false; }
  }
  std::string path = m_settings.rigPath;
  if (asNew) {
    auto edited = m_stringEdits.find(1);   // a name Rig Manager gave the rig names the new file
    path = uniquePath(dir, safeName(edited != m_stringEdits.end() ? edited->second : rigInfo(m_settings.rigPath).name), ext);
  } else {
    // keep the previous version: <folder>/Trash/<file> <date time>
    makeDir(dir + "/Trash");
    const std::string backup = uniquePath(dir + "/Trash", stem + " " + timestamp(), ext);
    if (std::rename(m_settings.rigPath.c_str(), backup.c_str()) != 0) { m_error = "store: cannot back up " + m_settings.rigPath; return false; }
  }
  if (!writeFile(path, out)) { m_error = "store: cannot write " + path; return false; }
  KiprRig r;
  if (ParseKipr(out, r, err)) m_rig = r;   // the model keeps pointing at m_rig
  m_rigBytes = out;
  m_stringEdits.clear();  // in the file now
  m_prof.blobs.clear();   // in the file now (the engine already plays them)
  m_rigInfo.erase(m_settings.rigPath);
  m_rigInfo.erase(path);
  m_panel.ClearEdits();
  if (path != m_settings.rigPath) { m_settings.rigPath = path; m_pathChanged = true; }
  if (written) *written = path;
  return true;
}

namespace {
// the first KTrk chunk's body of a .kipr / .krig file (the "track" PerfBank and Rig Manager keep)
std::vector<uint8_t> kiprTrack(const std::vector<uint8_t>& b) {
  if (b.size() < 8 || memcmp(b.data(), "KThd", 4) != 0) return {};
  size_t i = 8 + ((size_t)b[4] << 24 | (size_t)b[5] << 16 | (size_t)b[6] << 8 | b[7]);
  while (i + 8 <= b.size()) {
    const size_t len = (size_t)b[i + 4] << 24 | (size_t)b[i + 5] << 16 | (size_t)b[i + 6] << 8 | b[i + 7];
    if (memcmp(b.data() + i, "KTrk", 4) == 0)
      return len <= b.size() - i - 8 ? std::vector<uint8_t>(b.begin() + (long)i + 8, b.begin() + (long)(i + 8 + len)) : std::vector<uint8_t>();
    i += 8 + len;
  }
  return {};
}
}  // namespace

bool RackEngine::StoreSlot(std::string* what) {
  if (!CanStoreSlot()) return false;
  return storeSlotTo(m_loadedBankId, m_perfSlot, what);
}

bool RackEngine::StoreRigToSlot(int index, int slot, std::string* what) {
  if (!m_haveRig || m_rigBytes.empty() || slot < 0 || slot > 4) return false;
  const auto& lib = Performances();
  if (index < 0 || (size_t)index >= lib.size() || lib.at((size_t)index).bankId <= 0) { m_error = "store: no such performance"; return false; }
  return storeSlotTo(lib.at((size_t)index).bankId, slot, what);
}

bool RackEngine::storeSlotTo(int bankId, int slot, std::string* what) {
  std::vector<uint8_t> out;
  std::string err;
  if (!WriteKipr(m_rigBytes, m_panel.Edits(), m_stringEdits, out, err, m_prof.blobs)) { m_error = "store: " + err; return false; }
  const std::vector<uint8_t> track = kiprTrack(out);
  if (track.empty()) { m_error = "store: no rig track"; return false; }
  const std::string folder = browseFolder();
  if (folder.empty()) { m_error = "store: no rig folder"; return false; }
  // keep the performance as it was: <rig folder>/Trash/Performance <id> <date time>.kipf (a factory
  // performance has no overlay file yet; factory.db itself is never written)
  {
    char n[24];
    snprintf(n, sizeof n, "%03d.kipf", bankId);
    const std::string cur = folder + "/Performances/" + n;
    std::vector<uint8_t> old;
    if (readFile(cur, old)) {
      makeDir(folder + "/Trash");
      writeFile(uniquePath(folder + "/Trash", "Performance " + std::to_string(bankId) + " " + timestamp(), ".kipf"), old);
    }
  }
  PerfBank bank;
  bank.Load(m_settings.fwDir, folder);
  if (!bank.SetSlot(PerfBank::TrackId(bankId, slot), track, err)) { m_error = "store: " + err; return false; }
  const bool loadedSlot = IsPerfPath(m_settings.rigPath) && bankId == m_loadedBankId && slot == m_perfSlot;
  if (loadedSlot) {   // the edits are in the slot now
    KiprRig r;
    if (ParseKipr(out, r, err)) m_rig = r;   // the model keeps pointing at m_rig
    m_rigBytes = out;
    m_stringEdits.clear();
    m_prof.blobs.clear();
    m_panel.ClearEdits();
  }
  m_perfLib.load(m_settings.fwDir, folder);   // the overlay's stamp changed: reread
  if (Mode() == 3) updatePerformView();
  if (what) {
    std::string name;
    for (size_t i = 0; i < m_perfLib.size(); ++i)
      if (m_perfLib.at(i).bankId == bankId) name = m_perfLib.at(i).name;
    *what = name + " / " + std::to_string(slot + 1);
  }
  return true;
}

void RackEngine::SelectPerformance(int index, int slot) {
  if (Mode() != 3) SetMode(3);
  selectPerf(index, slot, false);
}

void RackEngine::PerformancesChanged() {
  const std::string folder = browseFolder();
  m_perfLib.load(m_settings.fwDir, folder);
  if (IsPerfPath(m_settings.rigPath) && m_loadedBankId > 0) {
    // find the loaded performance by its id: Rig Manager may have moved it (a new order)
    size_t at = m_perfLib.size();
    for (size_t i = 0; i < m_perfLib.size(); ++i)
      if (m_perfLib.at(i).bankId == m_loadedBankId) { at = i; break; }
    if (at < m_perfLib.size()) {
      const std::string path = "perf:" + std::to_string(at) + "/" + std::to_string(m_perfSlot);
      if ((int)at != m_perfIndex) {   // same rig, new position: follow it without reloading
        m_perfIndex = (int)at;
        m_settings.rigPath = path;
        m_pathChanged = true;
      }
      const auto& slotRig = m_perfLib.at(at).slots[(size_t)m_perfSlot].rig;
      const bool unsaved = !m_panel.Edits().empty() || !m_stringEdits.empty() || !m_prof.blobs.empty();
      if (!slotRig.empty() && kiprTrack(slotRig) != kiprTrack(m_rigBytes) && !unsaved) {
        SelectRig(path, false);
        m_forceReload = true;
      }
    }
  }
  if (Mode() == 3) updatePerformView();
  m_redraw = true;
}

bool RackEngine::StoreSnapshot(std::string* written) {
  if (!CanStore()) return false;
  std::vector<uint8_t> out;
  std::string err;
  if (!WriteKipr(m_rigBytes, m_panel.Edits(), m_stringEdits, out, err, m_prof.blobs)) { m_error = "snapshot: " + err; return false; }
  std::string dir, stem, ext;
  splitPath(m_settings.rigPath, dir, stem, ext);
  if (IsPreviewPath(m_settings.rigPath)) { dir = browseFolder(); ext = ".kipr"; }
  if (dir.empty()) { m_error = "snapshot: no rig folder"; return false; }
  makeDir(dir + "/Snapshots");
  auto edited = m_stringEdits.find(1);
  const std::string name = edited != m_stringEdits.end() ? edited->second : rigInfo(m_settings.rigPath).name;
  const std::string path = uniquePath(dir + "/Snapshots", safeName(name) + " " + timestamp(), ext);
  if (!writeFile(path, out)) { m_error = "snapshot: cannot write " + path; return false; }
  if (written) *written = path;
  return true;
}

bool RackEngine::DeleteRig(std::string* movedTo) {
  if (m_settings.rigPath.empty() || !fileExists(m_settings.rigPath)) return false;
  const auto list = BrowseList();
  std::string next;
  auto it = std::find(list.begin(), list.end(), m_settings.rigPath);
  if (it != list.end()) {
    if (it + 1 != list.end()) next = *(it + 1);
    else if (it != list.begin()) next = *(it - 1);
  }
  std::string dir, stem, ext;
  splitPath(m_settings.rigPath, dir, stem, ext);
  makeDir(dir + "/Trash");
  const std::string to = uniquePath(dir + "/Trash", stem, ext);
  if (std::rename(m_settings.rigPath.c_str(), to.c_str()) != 0) { m_error = "delete: cannot move " + m_settings.rigPath; return false; }
  m_rigInfo.erase(m_settings.rigPath);
  if (movedTo) *movedTo = to;
  if (!next.empty()) SelectRig(next);
  return true;
}

// ---- library file management --------------------------------------------------------------------------

namespace {
bool moveToTrash(const std::string& path, std::string* to) {
  const size_t sep = path.find_last_of("\\/");
  const std::string dir = sep == std::string::npos ? "." : path.substr(0, sep);
  const std::string file = sep == std::string::npos ? path : path.substr(sep + 1);
  const size_t dot = file.find_last_of('.');
  makeDir(dir + "/Trash");
  const std::string dst = uniquePath(dir + "/Trash", dot == std::string::npos ? file : file.substr(0, dot),
                                     dot == std::string::npos ? std::string() : file.substr(dot));
  if (std::rename(path.c_str(), dst.c_str()) != 0) return false;
  if (to) *to = dst;
  return true;
}
}  // namespace

RackEngine::FileResult RackEngine::TrashRigFile(const std::string& path) {
  FileResult r;
  if (!fileExists(path)) { r.error = "the file is gone"; return r; }
  std::string next;
  if (path == m_settings.rigPath) {   // the loaded rig: move on to its neighbour, like DeleteRig
    const auto list = BrowseList();
    auto it = std::find(list.begin(), list.end(), path);
    if (it != list.end()) { if (it + 1 != list.end()) next = *(it + 1); else if (it != list.begin()) next = *(it - 1); }
  }
  std::string to;
  if (!moveToTrash(path, &to)) { r.error = "cannot move " + path + " to its Trash folder"; return r; }
  m_rigInfo.erase(path);
  if (m_favs.erase(path) && m_onFavs) { std::string s; for (const auto& f : m_favs) s += (s.empty() ? "" : "|") + f; m_onFavs(s); }
  if (!next.empty()) SelectRig(next);
  r.ok = true;
  r.path = to;
  return r;
}

RackEngine::FileResult RackEngine::NewRigFolder(const std::string& parent, const std::string& name) {
  FileResult r;
  const std::string n = safeName(name);
  if (parent.empty() || name.empty()) { r.error = "no name"; return r; }
  const std::string p = parent + "/" + n;
  if (fileExists(p)) { r.error = "\"" + n + "\" exists already"; return r; }
  makeDir(p);
  r.ok = true;
  r.path = p;
  return r;
}

RackEngine::FileResult RackEngine::CopyRigFile(const std::string& path, const std::string& destDir, bool move) {
  FileResult r;
  std::vector<uint8_t> bytes;
  KiprRig rig;
  std::string err;
  if (!readFile(path, bytes) || !LooksLikeKipr(bytes) || !ParseKipr(bytes, rig, err)) { r.error = "not a readable rig file"; return r; }
  std::string dir, stem, ext;
  splitPath(path, dir, stem, ext);
  if (move && dir == destDir) { r.ok = true; r.path = path; return r; }   // already there
  const std::string to = uniquePath(destDir, stem, ext);
  if (!writeFile(to, bytes)) { r.error = "cannot write " + to; return r; }
  if (move) {
    // the copy is on disk before the original goes (to its Trash, so it can be had back)
    if (path == m_settings.rigPath) SelectRig(to, false);
    std::string t;
    if (!moveToTrash(path, &t)) { r.error = "copied to " + to + " but cannot remove the original"; r.path = to; return r; }
    m_rigInfo.erase(path);
    if (m_favs.erase(path)) { m_favs.insert(to); if (m_onFavs) { std::string s; for (const auto& f : m_favs) s += (s.empty() ? "" : "|") + f; m_onFavs(s); } }
  }
  r.ok = true;
  r.path = to;
  return r;
}

RackEngine::FileResult RackEngine::EditRigFileInfo(const std::string& path, const std::string& name, const std::string& author,
                                                   const std::string& comment) {
  FileResult r;
  std::vector<uint8_t> bytes, out;
  KiprRig rig;
  std::string err;
  if (!readFile(path, bytes) || !LooksLikeKipr(bytes) || !ParseKipr(bytes, rig, err)) { r.error = "not a readable rig file"; return r; }
  // WriteKipr only replaces strings the file already has (string ids 1 / 2 / 4: Patch/Name, Tag/Author, Tag/Comment)
  std::map<int, std::string> edits;
  const struct { int id; const std::string* text; const char* label; } fields[] = {{1, &name, "name"}, {2, &author, "author"}, {4, &comment, "comment"}};
  for (const auto& f : fields) {
    auto it = rig.strings.find(f.id);
    const std::string cur = it == rig.strings.end() ? std::string() : it->second;
    if (*f.text == cur) continue;
    if (it == rig.strings.end()) { r.error = std::string("this file has no ") + f.label + " tag to change"; return r; }
    edits[f.id] = *f.text;
  }
  if (edits.empty()) { r.ok = true; r.path = path; return r; }
  if (!WriteKipr(bytes, {}, edits, out, err)) { r.error = err; return r; }
  std::string dir, stem, ext;
  splitPath(path, dir, stem, ext);
  makeDir(dir + "/Trash");
  if (!writeFile(uniquePath(dir + "/Trash", stem + " " + timestamp(), ext), bytes)) { r.error = "cannot write the backup in Trash"; return r; }
  if (!writeFile(path, out)) { r.error = "cannot write " + path; return r; }
  m_rigInfo.erase(path);
  r.ok = true;
  r.path = path;
  return r;
}

RackEngine::FileResult RackEngine::RenameRigFile(const std::string& path, const std::string& newName) {
  FileResult r;
  if (newName.empty()) { r.error = "no name"; return r; }
  std::vector<uint8_t> bytes, out;
  KiprRig rig;
  std::string err;
  if (!readFile(path, bytes) || !LooksLikeKipr(bytes) || !ParseKipr(bytes, rig, err)) { r.error = "not a readable rig file"; return r; }
  std::string dir, stem, ext;
  splitPath(path, dir, stem, ext);
  out = bytes;
  if (rig.strings.count(1) && rig.strings[1] != newName && !WriteKipr(bytes, {}, {{1, newName}}, out, err)) { r.error = err; return r; }
  std::string to = path;
  if (safeName(newName) != stem) to = uniquePath(dir, safeName(newName), ext);
  makeDir(dir + "/Trash");
  if (!writeFile(uniquePath(dir + "/Trash", stem + " " + timestamp(), ext), bytes)) { r.error = "cannot write the backup in Trash"; return r; }
  if (!writeFile(to, out)) { r.error = "cannot write " + to; return r; }
  if (to != path) {
    std::remove(path.c_str());   // the old version is in Trash already
    if (path == m_settings.rigPath) SelectRig(to, false);
    if (m_favs.erase(path)) { m_favs.insert(to); if (m_onFavs) { std::string s; for (const auto& f : m_favs) s += (s.empty() ? "" : "|") + f; m_onFavs(s); } }
  }
  m_rigInfo.erase(path);
  m_rigInfo.erase(to);
  r.ok = true;
  r.path = to;
  return r;
}

bool RackEngine::UseRigPart(const std::string& srcPath, bool amp) {
  std::vector<uint8_t> base, src, out;
  if (IsPreviewPath(m_settings.rigPath)) base = m_previewBytes;
  else if (IsFilePath(m_settings.rigPath)) readFile(m_settings.rigPath, base);
  std::string err;
  if (base.empty() || !LooksLikeKipr(base)) { notice("Rig", "Load a rig first"); return false; }
  if (!readFile(srcPath, src) || !LooksLikeKipr(src)) { notice("Rig", "Cannot read that file"); return false; }
  if (!ComposeRig(base, amp ? src : std::vector<uint8_t>(), amp ? std::vector<uint8_t>() : src, out, err)) { notice("Rig", err); return false; }
  if (PreviewRig(out).empty()) { notice("Rig", "That rig does not load"); return false; }
  const std::string& nm = rigInfo(srcPath).name;
  ShowKnobValue(amp ? "Amp from" : "Cabinet from", nm);
  return true;
}

void RackEngine::notice(const std::string& title, const std::string& text) {
  m_dlg = Dlg::Notice;
  m_noticeUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
  m_panel.ShowDialog(title, text, {});
}

void RackEngine::handleDialog(RackButton b) {
  using B = RackButton;
  using T = ArmDisplay::UiText;
  const Dlg d = m_dlg;
  // a soft button without a label does nothing (2026-11-20: the STORE dialog of a Rig Manager preview has no
  // Replace; pressing that empty button closed the dialog). A notice has no buttons and closes on any key.
  if (d != Dlg::Notice && b >= B::Soft1 && b <= B::Soft4 && m_panel.State().lcd.softButton[(size_t)((int)b - (int)B::Soft1)].empty()) return;
  m_dlg = Dlg::None;
  m_panel.CloseDialog();
  std::string path;
  auto fileName = [](const std::string& p) { const size_t s = p.find_last_of("\\/"); return s == std::string::npos ? p : p.substr(s + 1); };
  if (d == Dlg::ConfirmDelete && b == B::Soft3) {
    if (DeleteRig(&path)) notice(m_fw.uiText(T::Deleted), fileName(m_settings.rigPath));
  } else if (d == Dlg::StoreChoice && (b == B::Soft2 || (b == B::Soft1 && !IsPreviewPath(m_settings.rigPath)))) {
    if (StoreRig(b == B::Soft2, &path)) notice(b == B::Soft2 ? m_fw.uiText(T::StoreNewRig) : m_fw.uiText(T::Replace), fileName(path));
  } else if (d == Dlg::StoreSlot && b == B::Soft1) {
    if (StoreSlot(&path)) notice(m_fw.uiText(T::Replace), path);
  }
  updateBrowseTabs();
}

// ---- rack controls -> model ---------------------------------------------------------------------

namespace {
const char* knobLabel(RackKnob k) {   // as engraved on the front panel
  switch (k) {
    case RackKnob::NoiseGate: return "Noise Gate";
    case RackKnob::MasterVolume: return "Master Volume";
    case RackKnob::DelayFeedback: return "Delay Feedback";
    case RackKnob::DelayMix: return "Delay Mix";
    case RackKnob::ReverbTime: return "Reverb Time";
    case RackKnob::ReverbMix: return "Reverb Mix";
    default: return "";
  }
}

const char* knobPath(RackKnob k) {
  switch (k) {
    case RackKnob::NoiseGate: return "Input/NoiseGate Intensity";
    case RackKnob::MasterVolume: return "Global/Main Volume";
    case RackKnob::DelayFeedback: return "Effects/StompEffects/Stomp 7/Feedback";
    case RackKnob::DelayMix: return "Effects/StompEffects/Stomp 7/DelayMix";
    case RackKnob::ReverbTime: return "Effects/StompEffects/Stomp 8/DecayTime";
    case RackKnob::ReverbMix: return "Effects/StompEffects/Stomp 8/DelayMix";
    default: return nullptr;
  }
}
}  // namespace

bool RackEngine::KnobValue(RackKnob k, double& v) const {
  if (const char* p = knobPath(k)) {
    const int n = nrpn(p);
    v = n < 0 ? 0.0 : m_panel.Value(n) / 16383.0;
    return true;
  }
  switch (k) {
    case RackKnob::Soft1: case RackKnob::Soft2: case RackKnob::Soft3: case RackKnob::Soft4:
      // PROFILER page: soft knob 1 is the Return Level, the others have nothing
      if (m_prof.phase != ProfPhase::Off) { v = k == RackKnob::Soft1 ? m_panel.Value(16077, 0) / 16383.0 : 0.0; return true; }
      v = m_panel.SoftKnobValue01((int)k - (int)RackKnob::Soft1);
      return true;
    case RackKnob::Browse: v = (m_browsePos % 24 + 24) % 24 / 24.0; return true;
    case RackKnob::Type: v = 0.0; return true;
    default: return false;   // GAIN, VOLUME: host parameters
  }
}

// ---- MIDI CC / NRPN from a floorboard (2026-11-20, owner's request; the map is the device's, see HandleMidiCC) ------

namespace {
const char* const kCcModuleName[9] = {"", "Stomp A", "Stomp B", "Stomp C", "Stomp D", "Stomp X", "Stomp MOD", "Delay", "Reverb"};
std::string ccStomp(int slot, const char* param) { return "Effects/StompEffects/Stomp " + std::to_string(slot) + "/" + param; }
bool ccIsDelay(int type) { return type >= 145 && type <= 166; }    // Appendix B: Legacy Delay .. Quad Harmonic
bool ccIsReverb(int type) { return type >= 177 && type <= 193; }   // Legacy Reverb .. Spring Reverb
constexpr int kCcRotaryType = 69;                                  // Rotary Speaker
constexpr int kCcRotarySpeed = 30, kCcInfinity = 95;               // module parameters (address numbers)
}  // namespace

int RackEngine::ccSlotBase(int slot) const { return nrpn(ccStomp(slot, "Type").c_str()); }

// A module switch from MIDI: the module's On/Off as the panel's ON/OFF key sets it (an edit of the rig, as on the
// device). CC 26 / 28 switch DLY / REV off "without spillover": the slot's StompMuteTail action (ActionController1 in
// ProfMIDI.xml) cuts the tail first; CC 27 / 29 just switch off and the tail rings out.
void RackEngine::ccSetModule(int slot, bool on, bool cutTail) {
  const int base = ccSlotBase(slot);
  const int en = nrpn(ccStomp(slot, "[EnableParam]").c_str());
  if (base < 0 || en < 0 || m_panel.Value(base, 0) == 0) return;   // an empty slot has nothing to switch
  if (!on && cutTail) {
    const int mute = nrpn(ccStomp(slot, "StompMuteTail").c_str());
    if (mute >= 0) sendNrpn(mute, 1);
  }
  m_panel.SetValue(en, on ? 1 : 0);
  ShowKnobValue(kCcModuleName[slot], on ? "On" : "Off");
}

int RackEngine::linkNrpn(int i) const {
  static const char* const path[4] = {"System/MIDI/VolumePedal_to_Wah", "System/MIDI/PitchPedal_to_Wah", "System/MIDI/Morph_to_Wah",
                                      "System/MIDI/Morph_to_Pitch"};
  return i >= 0 && i < 4 ? nrpn(path[i]) : -1;
}

void RackEngine::syncLinksToModel() {
  for (int i = 0; i < 4; ++i) {
    const int n = linkNrpn(i);
    if (n >= 0) m_panel.Receive(n, m_link[i], false);   // shown, not an edit of the rig
  }
}

void RackEngine::SetPedalLinks(const std::string& links) {
  for (int i = 0; i < 4; ++i) m_link[i] = i < (int)links.size() ? (links[(size_t)i] == '1' ? 1 : 0) : (i >= 2 ? 1 : 0);
  if (m_link[kLinkWahToVol] && m_link[kLinkMorphToWah]) m_link[kLinkMorphToWah] = 0;       // the pairs exclude each other
  if (m_link[kLinkWahToPitch] && m_link[kLinkMorphToPitch]) m_link[kLinkMorphToPitch] = 0;
  syncLinksToModel();
}

std::string RackEngine::PedalLinks() const {
  std::string s;
  for (int i = 0; i < 4; ++i) s += m_link[i] ? '1' : '0';
  return s;
}

bool RackEngine::linkWrite(int n, int v) {
  int i = 0;
  while (i < 4 && linkNrpn(i) != n) ++i;
  if (i == 4 || n < 0) return false;
  m_link[i] = v ? 1 : 0;
  m_panel.ForgetEdit(n);   // a device setting: not stored with the rig, not undone with it
  // SystemMIDI: switching one of a pair on switches the other off (..._is_activated -> DeActivate...)
  static const int partner[4] = {kLinkMorphToWah, kLinkMorphToPitch, kLinkWahToVol, kLinkWahToPitch};
  if (m_link[i]) {
    m_link[partner[i]] = 0;
    const int pn = linkNrpn(partner[i]);
    if (pn >= 0) m_panel.Receive(pn, 0, false);
  }
  m_linksChanged = true;
  return true;
}

// Stomps.xml: PedalWahType Used = (Type 1..10, or 12 with PedalMode > 1, or 116 Wah Pedal Booster) AND the module is on;
// PedalPitchType Used = (Type 11 Pedal Pitch or 13 Pedal Vinyl Stop) AND on. PedalMode 2 = On, 3..5 = Bypass @ ...
int RackEngine::activeStompsOfKind(bool wah) const {
  int count = 0;
  for (int slot = 1; slot <= 8; ++slot) {
    const int base = ccSlotBase(slot), en = nrpn(ccStomp(slot, "[EnableParam]").c_str());
    if (base < 0 || en < 0 || m_panel.Value(en, 0) == 0) continue;
    const int type = m_panel.Value(base, 0);
    const int mode = m_panel.Value(nrpn(ccStomp(slot, "PedalMode").c_str()), 2);
    const bool used = wah ? ((type >= 1 && type <= 10) || (type == 12 && mode > 1) || type == 116) : (type == 11 || type == 13);
    count += used;
  }
  return count;
}

bool RackEngine::wahToVolumeRouting() const {
  return activeStompsOfKind(true) == 0 && m_link[kLinkWahToVol] && !(m_link[kLinkWahToPitch] && activeStompsOfKind(false) > 0);
}

void RackEngine::looperKey(int index, bool press) {
  if (index < 0 || index >= kLooperKeys) return;
  // pushed one by one: press and release in the same idle tick must both reach the DSP, in order (m_unsent keeps the
  // last value of a parameter only)
  queueDsp(kLooperKey0 + index, press ? 1 : 0);
  pushUnsent();
}

void RackEngine::sendPedal(int id, int v) {
  const int i = id == 1 ? 0 : id == 4 ? 1 : 2;
  m_pedal[i] = std::max(0, std::min(16383, v));
  queueDsp(id, m_pedal[i]);
  pushUnsent();
}

void RackEngine::resendPedals() {
  const int ids[3] = {1, 4, 7};
  for (int i = 0; i < 3; ++i)
    if (m_pedal[i] >= 0) queueDsp(ids[i], m_pedal[i]);
  pushUnsent();
}

// The rig's parameters with morph targets, at morph position `pos` (0..16383). Continuous parameters as the ARM computes
// them (GetMorphedValueRaw, the rounding included); parameters with a value list or fewer than 128 steps (a delay's
// note value, a switch) jump at the middle -- an inference: how the ARM's other Parameter classes morph is not traced.
// The model keeps the rig's values (what the panel shows and STORE writes); a panel edit of a morphed parameter goes to
// the DSP as is until the position moves again.
void RackEngine::setMorph(int pos) {
  m_morphPos = std::max(0, std::min(16383, pos));
  for (const auto& kv : m_morphTarget) {
    const int n = kv.first, b = kv.second, a = m_panel.Value(n, b);
    const std::string path = m_fw.pathFor(n);
    const ParamFormat* f = path.empty() ? nullptr : m_fw.paramFormat(path);
    const bool discrete = !f || !f->list.empty() || f->max - f->min < 128;
    const int v = discrete ? (m_morphPos >= 8192 ? b : a) : a + (int)((((int64_t)(b - a) * m_morphPos) + 0x2000) >> 14);
    queueDsp(n, v);
  }
  if (m_link[kLinkMorphToWah]) sendPedal(1, m_morphPos);     // MorphToWah
  if (m_link[kLinkMorphToPitch]) sendPedal(4, m_morphPos);   // MorphToPitch
  pushUnsent();
}

// Patch/MorphRampRise / Fall: an index 0..115 into the firmware's RiseFallListTime ("0 s" .. "32.0 s")
double RackEngine::morphRampSeconds(bool rise) const {
  const char* path = rise ? "Patch/MorphRampRise_AsTime" : "Patch/MorphRampFall_AsTime";
  const int n = nrpn(rise ? "Patch/MorphRampRise" : "Patch/MorphRampFall");
  const ParamFormat* f = m_fw.paramFormat(path);
  const int idx = n >= 0 ? m_panel.Value(n, f && f->def >= 0 ? f->def : 67) : 67;
  const std::string s = m_fw.formatValue(path, idx);
  return s.empty() ? 2.0 : std::max(0.0, std::atof(s.c_str()));
}

bool RackEngine::HandleMidiCC(int cc, int v) {
  v = std::max(0, std::min(127, v));
  switch (cc) {
    case 1: {   // wah pedal: the wah, and what the links add
      const int p = Midi7To14(v);
      sendPedal(1, p);
      if (m_link[kLinkWahToPitch]) sendPedal(4, p);
      if (wahToVolumeRouting()) sendPedal(7, p);
      return true;
    }
    case 4: case 7: sendPedal(cc, Midi7To14(v)); return true;   // pitch / volume pedal
    case 11:   // morph pedal: the position directly
      m_morphRamp.on = false;
      setMorph(Midi7To14(v));
      return true;
    // Looper Start / Stop (the doc: 1 when the button is hit, 0 at release): the Remote's first two looper keys,
    // Record / Play / Overdub and Stop (NRPN 125/88, 125/89)
    case 81: case 82: looperKey(cc - 81, v != 0); return true;
    case 80: morphButton(v != 0); return true;   // the morph button (1 press / 0 release; Momentary per rig)
    case 17: case 18: case 19: case 20: ccSetModule(cc - 16, v != 0, false); return true;   // A..D
    case 22: ccSetModule(5, v != 0, false); return true;                                    // X
    case 24: ccSetModule(6, v != 0, false); return true;                                    // MOD
    case 26: case 27: ccSetModule(7, v != 0, cc == 26); return true;                        // DLY
    case 28: case 29: ccSetModule(8, v != 0, cc == 28); return true;                        // REV
    case 16: {   // "toggles all modules A-REV between on and off": off if any is on (remembered), else those back on
      std::vector<int> on;
      for (int slot = 1; slot <= 8; ++slot) {
        const int base = ccSlotBase(slot), en = nrpn(ccStomp(slot, "[EnableParam]").c_str());
        if (base >= 0 && en >= 0 && m_panel.Value(base, 0) != 0 && m_panel.Value(en, 0) != 0) on.push_back(slot);
      }
      if (!on.empty()) {
        for (int slot : on) ccSetModule(slot, false, false);
        m_ccAllOn = on;
      } else {
        std::vector<int> back = m_ccAllOn;
        if (back.empty()) for (int slot = 1; slot <= 8; ++slot) back.push_back(slot);
        for (int slot : back) ccSetModule(slot, true, false);
        m_ccAllOn.clear();
      }
      ShowKnobValue("All Modules", on.empty() ? "On" : "Off");
      return true;
    }
    case 30: {   // TAP: 1 on press, 0 on release (one tap per press), or a lone 0 from a floorboard that sends one event
      // Into the DSP's own TAP (dspTap): it measures the taps, and held (no 0 for a while) it runs its beat scanner.
      // Following the host's tempo, TAP only moves the beat (tap()).
      const bool dsp = !HostTempoActive();
      if (v != 0) { if (dsp) dspTap(true); else tap(); m_ccTapHeld = true; }
      else if (m_ccTapHeld) { m_ccTapHeld = false; dspTap(false); }
      else if (dsp) { dspTap(true); dspTap(false); }
      else tap();
      return true;
    }
    case 75: case 76: case 77: case 78: effectButton(cc - 75, v != 0); return true;   // effect buttons I-IIII
    case 33: case 34: case 35: {   // rotary speed / delay infinity / delay + reverb freeze, across the modules
      for (int slot = 1; slot <= 8; ++slot) {
        const int base = ccSlotBase(slot);
        if (base < 0) continue;
        const int type = m_panel.Value(base, 0);
        int n = -1;
        if (cc == 33 && type == kCcRotaryType) n = base + kCcRotarySpeed;
        if (cc == 34 && ccIsDelay(type)) n = base + kCcInfinity;
        if (cc == 35 && (ccIsDelay(type) || ccIsReverb(type))) n = nrpn(ccStomp(slot, "Freeze").c_str());
        // playing controls, not edits of the rig (as the device's footswitch macros)
        if (n >= 0) m_panel.SetGlobal(n, v != 0 ? 1 : 0);
      }
      ShowKnobValue(cc == 33 ? "Rotary Speed" : cc == 34 ? "Delay Infinity" : "Freeze", v != 0 ? (cc == 33 ? "Fast" : "On") : (cc == 33 ? "Slow" : "Off"));
      return true;
    }
    case 47:   // performance mode: the performance a following slot selection (50-54) loads
      if (Mode() == 3 && Performances().size() > 0) {
        m_ccPerfPreselect = std::min(v, (int)Performances().size() - 1);
        ShowKnobValue("Performance " + std::to_string(m_ccPerfPreselect + 1), Performances().at((size_t)m_ccPerfPreselect).name);
      }
      return true;
    case 48: case 49: {
      const int dir = cc == 48 ? 1 : -1;
      if (Mode() == 3) {   // the preselected performance: 0 = one step; 1 = one step, then (held) scrolling until the 0
        if (v == 0 && m_ccPerfHeld) { m_ccPerfHeld = false; m_perfScroll.on = false; return true; }
        m_ccPerfHeld = v != 0;
        perfPreselectStep(dir);
        if (v != 0) {   // "after a timeout the PROFILER starts to scroll": 600 ms, then a step every 200 ms (inferred)
          m_perfScroll.on = true;
          m_perfScroll.dir = dir;
          m_perfScroll.next = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
        }
        return true;
      }
      // browser: 0 = the next / previous rig, 1 = five rigs on, 2 = the first rig of the next bank of five (up) / the
      // last rig of the next lower bank (down); view and sorting apply (BrowseList)
      const auto list = BrowseList();
      if (list.empty()) return true;
      const int n = (int)list.size();
      int cur = (int)(std::find(list.begin(), list.end(), m_settings.rigPath) - list.begin());
      if (cur >= n) cur = 0;
      int to = v == 1 ? cur + 5 * dir : v >= 2 ? (dir > 0 ? (cur / 5 + 1) * 5 : (cur / 5) * 5 - 1) : cur + dir;
      to = ((to % n) + n) % n;
      SelectRig(list[(size_t)to]);
      ShowKnobValue("Rig", rigInfo(list[(size_t)to]).name);
      return true;
    }
    case 50: case 51: case 52: case 53: case 54: {
      // "value 0 closes transaction"; the slot / rig that is already loaded: its 1 and 0 are the morph button
      // ("subsequent #50 with alternating value 1 and 0 trigger Morphing", Rise / Fall / Momentary apply)
      if (v == 0) {
        if (m_ccSlotMorphHeld) { m_ccSlotMorphHeld = false; morphButton(false); }
        return true;
      }
      const int k = cc - 50;
      if (Mode() == 3) {
        if ((m_ccPerfPreselect < 0 || m_ccPerfPreselect == m_perfIndex) && k == m_perfSlot) {
          m_ccPerfPreselect = -1;
          m_ccSlotMorphHeld = true;
          morphButton(true);
          return true;
        }
        const int perf = m_ccPerfPreselect >= 0 ? m_ccPerfPreselect : m_perfIndex;
        m_ccPerfPreselect = -1;
        SelectPerformance(perf, k);
        return true;
      }
      // browser: the k-th of the five rigs around the current one (its bank of five)
      const auto list = BrowseList();
      if (list.empty()) return true;
      int cur = (int)(std::find(list.begin(), list.end(), m_settings.rigPath) - list.begin());
      if (cur >= (int)list.size()) cur = 0;
      const int to = (cur / 5) * 5 + k;
      if (to == cur && list[(size_t)cur] == m_settings.rigPath) {
        m_ccSlotMorphHeld = true;
        morphButton(true);
        return true;
      }
      if (to < (int)list.size()) {
        SelectRig(list[(size_t)to]);
        ShowKnobValue("Rig", rigInfo(list[(size_t)to]).name);
      }
      return true;
    }
    case 10: case 68: case 69: case 70: case 71: case 73: {
      const char* path = cc == 10 ? "Patch/Panorama" : cc == 68 ? knobPath(RackKnob::DelayMix) : cc == 69 ? knobPath(RackKnob::DelayFeedback)
                       : cc == 70 ? knobPath(RackKnob::ReverbMix) : cc == 71 ? knobPath(RackKnob::ReverbTime) : "Global/MonitorOutputVolume";
      const int n = nrpn(path);
      if (n < 0) return true;
      const int value = Midi7To14(v);
      if (cc == 73) m_panel.SetGlobal(n, value);   // a device setting (MIDI-only monitor volume, NRPN 16285)
      else m_panel.SetValue(n, value);
      const char* label = cc == 10 ? "Panorama" : cc == 68 ? "Delay Mix" : cc == 69 ? "Delay Feedback" : cc == 70 ? "Reverb Mix"
                        : cc == 71 ? "Reverb Time" : "Monitor Volume";
      ShowKnobValue(label, FormatValue(path, value));
      return true;
    }
    default:
      return false;
  }
}

void RackEngine::HandleMidiNrpn(int n, int v) {
  constexpr int kFirstGlobal = 16256;   // as Rig Manager's writes (RmLink): rig units below, device globals from here
  if (n >= kLooperKey0 && n < kLooperKey0 + kLooperKeys) {   // page 125, 88..94: the looper keys (not in ProfMIDI.xml)
    looperKey(n - kLooperKey0, v != 0);
    return;
  }
  if (n < 0 || n > 16383 || m_fw.pathFor(n).empty()) return;   // not a parameter of this firmware
  v = std::max(0, std::min(16383, v));
  if (n < kFirstGlobal) m_panel.SetValue(n, v);
  else m_panel.SetGlobal(n, v);
}

bool RackEngine::ResetKnob(RackKnob k) {
  int n = -1;
  std::string path, label;
  if (const char* p = knobPath(k)) {
    path = p;
    label = knobLabel(k);
    n = nrpn(p);
  } else if (k >= RackKnob::Soft1 && k <= RackKnob::Soft4) {
    if (m_prof.phase != ProfPhase::Off) return true;   // PROFILER page: Return Level, a measurement setting
    const int i = (int)k - (int)RackKnob::Soft1;
    n = m_panel.SoftKnobNrpn(i);
    path = n >= 0 ? m_fw.pathFor(n) : std::string();
    label = m_panel.State().lcd.knobLabel[(size_t)i];
  } else {
    return k == RackKnob::Type || k == RackKnob::Browse;
  }
  if (n < 0) return true;
  int target = m_panel.LoadedValue(n, -1);
  if (target < 0) {
    const ParamFormat* f = path.empty() ? nullptr : m_fw.paramFormat(path);
    if (!f || f->def < 0) return true;
    target = f->def;
  }
  constexpr int kFirstGlobal = 16256;   // rig units below (an edit), device settings from here
  if (n < kFirstGlobal) m_panel.SetValue(n, target);
  else m_panel.SetGlobal(n, target);
  ShowKnobValue(label.empty() ? path : label, FormatValue(path.c_str(), target));
  return true;
}

bool RackEngine::HandleKnob(RackKnob k, double delta) {
  if (const char* p = knobPath(k)) {
    const int n = nrpn(p);
    if (n >= 0) {
      m_panel.SetValue(n, m_panel.Value(n) + (int)std::lround(delta * 16383.0));
      ShowKnobValue(knobLabel(k), FormatValue(p, m_panel.Value(n)));
    }
    return true;
  }
  switch (k) {
    case RackKnob::Soft1: case RackKnob::Soft2: case RackKnob::Soft3: case RackKnob::Soft4: {
      const int i = (int)k - (int)RackKnob::Soft1;
      if (m_fxPage >= 0 && Mode() == 2) {   // effect-button assignment: soft knob n steps target n through the list
        const auto& list = m_fw.matrixTargets();
        constexpr double kStep = 0.025;   // ~a full knob sweep over the 41 targets
        m_fxKnobAcc[i] += delta;
        const int steps = (int)(m_fxKnobAcc[i] / kStep);
        if (steps != 0 && !list.empty()) {
          m_fxKnobAcc[i] -= steps * kStep;
          const int cur = m_panel.Value(fxParam(m_fxPage, "NRPN", i + 1), 0);
          int idx = 0;
          for (size_t k2 = 0; k2 < list.size(); ++k2) if (list[k2].first == cur) idx = (int)k2;
          idx = std::max(0, std::min((int)list.size() - 1, idx + steps));
          fxSetTarget(m_fxPage, i + 1, list[(size_t)idx].first);
        }
        return true;
      }
      if (m_prof.phase != ProfPhase::Off) {   // PROFILER: soft knob 1 is the Return Level (the DSP sets it too)
        if (i == 0) {
          const int n = 16077;
          sendNrpn(n, std::max(0, std::min(16383, m_panel.Value(n, 0) + (int)std::lround(delta * 16383.0))));
          ShowKnobValue("Return Level", FormatValue("Profiling/Return Level", m_panel.Value(n, 0)));
          updateProfilingView();
        }
        return true;
      }
      m_panel.TurnSoftKnob(i, delta);
      // An edit page shows each soft knob's value under its name; the rig page shows only the names
      // (Bass / Middle / Treble / Presence), so there the value pops up like the front knobs'.
      const LcdState& L = m_panel.State().lcd;
      if (L.home && m_panel.SoftKnobNrpn(i) >= 0 && !L.knobValue[(size_t)i].empty())
        ShowKnobValue(L.knobLabel[(size_t)i], L.knobValue[(size_t)i]);
      return true;
    }
    case RackKnob::Browse:
      if (Mode() == 3) StepPerformance(delta > 0 ? 1 : -1);
      else {
        StepRig(delta > 0 ? 1 : -1);
        if (!m_pendingRig.empty() && !IsPerfPath(m_pendingRig)) ShowKnobValue("Rig", rigInfo(m_pendingRig).name);
      }
      return true;
    case RackKnob::Type:   // effect type of the open stomp slot, one detent per call
      if (const auto* types = m_fw.listEntries("ClassicTypes")) m_panel.StepType(delta > 0 ? 1 : -1, *types);
      return true;
    default: return false;
  }
}

void RackEngine::HandleButton(RackButton b) {
  using B = RackButton;
  using M = Module;
  using T = ArmDisplay::UiText;
  if (m_dlg != Dlg::None) {   // a dialog takes the soft buttons and EXIT; any other key just closes it
    const bool answer = b == B::Soft1 || b == B::Soft2 || b == B::Soft3 || b == B::Soft4 || b == B::Exit;
    handleDialog(b);
    if (answer) return;
  }
  if (fxPageButton(b)) return;   // the effect-button assignment page takes its keys
  const bool home = m_panel.State().lcd.home;
  if (m_prof.phase != ProfPhase::Off && (b == B::Soft1 || b == B::Soft2 || b == B::Soft3 || b == B::Soft4)) {
    profilingButton((int)b - (int)B::Soft1);
    return;
  }
  switch (b) {
    case B::Input: m_panel.PressModule(M::Input); break;
    case B::StompA: m_panel.PressModule(M::StompA); break;
    case B::StompB: m_panel.PressModule(M::StompB); break;
    case B::StompC: m_panel.PressModule(M::StompC); break;
    case B::StompD: m_panel.PressModule(M::StompD); break;
    case B::Amp: m_panel.PressModule(M::Amp); break;
    case B::Eq: m_panel.PressModule(M::Eq); break;
    case B::Cab: m_panel.PressModule(M::Cab); break;
    case B::X: m_panel.PressModule(M::X); break;
    case B::Mod: m_panel.PressModule(M::Mod); break;
    case B::Delay: m_panel.PressModule(M::Delay); break;
    case B::Reverb: m_panel.PressModule(M::Reverb); break;
    case B::Output: m_panel.PressModule(M::Output); break;
    case B::Rig: m_panel.PressModule(M::Rig); break;
    case B::System: m_panel.PressModule(M::System); break;
    case B::Quick: m_panel.PressModule(M::Quick); break;
    case B::Soft1: case B::Soft2: case B::Soft3: case B::Soft4:
      // rig page: soft buttons 1 / 2 are the browser's filter and sort order
      if (home && b == B::Soft1) CycleRigFilter();
      else if (home && b == B::Soft2) CycleRigSort();
      else if (home && b == B::Soft3 && CanStore()) {
        m_dlg = Dlg::ConfirmDelete;
        m_panel.ShowDialog(m_fw.uiText(T::DeleteItemQ), rigInfo(m_settings.rigPath).name, {"", "", m_fw.uiText(T::Yes), m_fw.uiText(T::No)});
      } else if (home && b == B::Soft4 && CanStore()) {
        std::string path;
        if (StoreSnapshot(&path)) notice(m_fw.uiText(T::SnapshotTaken), path.substr(path.find_last_of("\\/") + 1));
      } else m_panel.PressSoftButton((int)b - (int)B::Soft1);
      break;
    case B::Store:
      if (CanStore()) {
        m_dlg = Dlg::StoreChoice;
        // a Rig Manager preview is no file: nothing to replace
        m_panel.ShowDialog(m_fw.uiText(T::StoreAs), rigInfo(m_settings.rigPath).name,
                           {IsPreviewPath(m_settings.rigPath) ? std::string() : m_fw.uiText(T::Replace), m_fw.uiText(T::StoreNewRig), "", m_fw.uiText(T::Cancel)});
      } else if (CanStoreSlot()) {   // performance mode: the slot, in its performance
        m_dlg = Dlg::StoreSlot;
        const auto& lib = Performances();
        std::string title = (size_t)m_perfIndex < lib.size() ? lib.at((size_t)m_perfIndex).name : std::string();
        title += " / " + std::to_string(m_perfSlot + 1);
        m_panel.ShowDialog(m_fw.uiText(T::StoreAs), title, {m_fw.uiText(T::Replace), "", "", m_fw.uiText(T::Cancel)});
      }
      break;
    case B::Copy: Copy(); break;
    case B::Paste: Paste(); break;
    case B::Lock: ToggleLock(); break;
    // section keys: the whole section in / out of the signal path
    // section keys: the "Mute" parameters are 1 while the section plays (see PanelModel::Rebuild)
    case B::Stomps: case B::Stack: case B::Effects: {
      const char* path = b == B::Stomps ? "Effects/StompEffects/Mute" : b == B::Stack ? "Stack/Mute" : "Effects/Mute";
      const int n = nrpn(path);
      if (n < 0) break;
      m_panel.SetValue(n, m_panel.Value(n) ? 0 : 1);
      ShowKnobValue(b == B::Stomps ? "STOMPS" : b == B::Stack ? "STACK" : "EFFECTS", m_panel.Value(n) ? "On" : "Bypassed");
      break;
    }
    case B::Undo: case B::Redo: {   // what was undone / redone, with its value now
      const int n = b == B::Undo ? m_panel.UndoNrpn() : m_panel.RedoNrpn();
      if (n < 0) break;
      if (b == B::Undo) m_panel.Undo(); else m_panel.Redo();
      const std::string path = m_fw.pathFor(n);
      const std::string name = path.substr(path.rfind('/') + 1);
      ShowKnobValue(b == B::Undo ? "Undo" : "Redo", name + ": " + FormatValue(path.c_str(), m_panel.Value(n)));
      break;
    }
    case B::Exit: m_panel.PressExit(); break;
    case B::OnOff:
      m_panel.PressOnOff();
      if (m_panel.CanToggleOnOff()) ShowKnobValue(m_panel.State().lcd.title, m_panel.OpenModuleOn() ? "On" : "Off");
      break;
    case B::PageLeft: m_panel.PressPage(-1); break;
    case B::PageRight: m_panel.PressPage(+1); break;
    // performance mode: up / down = performance, left / right = slot; browser: rigs (5 at a time up/down)
    case B::RigLeft: if (Mode() == 3) StepSlot(-1); else StepRig(-1); break;
    case B::RigRight: if (Mode() == 3) StepSlot(+1); else StepRig(+1); break;
    case B::RigUp: if (Mode() == 3) StepPerformance(+1); else StepRig(-5); break;
    case B::RigDown: if (Mode() == 3) StepPerformance(-1); else StepRig(+5); break;
    case B::Tap:   // the tempo shows while tapping (the DSP's answer replaces it when it comes, onDspValue)
      if (HostTempoActive()) tap();
      else { dspTap(true); dspTap(false); }
      ShowKnobValue(HostTempoActive() ? "Tempo (host)" : "Tempo", FormatValue("Patch/Tempo", m_panel.Value(nrpn("Patch/Tempo"), 120 * 64)));
      break;
    default: break;
  }
}

double RackEngine::TempoBpm() const {
  const int n = nrpn("Patch/Tempo");   // 1/64 bpm steps (the ARM's Tempo display class)
  const int v = n >= 0 ? m_panel.Value(n, 120 * 64) : 120 * 64;
  return v > 0 ? v / 64.0 : 120.0;
}

// TAP: the interval between taps sets the rig tempo (average of the last few taps; a pause of more
// than 2 s starts over), and every tap puts the beat -- the flashing TAP key -- on the tap. While the
// tempo follows the host, the host's tempo wins (as on the device with MIDI clock): TAP only moves the beat.
void RackEngine::dspTap(bool press) {
  if (!press && !m_dspTapHeld) return;
  m_dspTapHeld = press;
  const auto now = std::chrono::steady_clock::now();
  if (press) m_beatOrigin = now;
  m_tapEditUntil = now + std::chrono::seconds(3);   // the DSP answers from the second tap on
  queueDsp(16002, press ? 1 : 0);
  pushUnsent();
}

void RackEngine::startMorphRamp(int to) {
  m_morphRamp.on = true;
  m_morphRamp.from = m_morphPos;
  m_morphRamp.to = to;
  m_morphRamp.seconds = morphRampSeconds(to > m_morphPos) * std::abs(to - m_morphPos) / 16383.0;
  m_morphRamp.start = std::chrono::steady_clock::now();
  ShowKnobValue("Morph", to != 0 ? "On" : "Off");
}

void RackEngine::morphButton(bool press) {
  const char* path = "Patch/MorphSwitchMode";   // Off / On (momentary); rigs that do not store it: the default
  int mode = m_panel.Value(nrpn(path), -1);
  if (mode < 0) {
    const ParamFormat* f = m_fw.paramFormat(path);
    mode = f && f->def >= 0 ? f->def : 0;
  }
  if (mode != 0) startMorphRamp(press ? 16383 : 0);
  else if (press) startMorphRamp((m_morphRamp.on ? m_morphRamp.to : m_morphPos) >= 8192 ? 0 : 16383);
}

void RackEngine::perfPreselectStep(int dir) {
  const int n = (int)Performances().size();
  if (n == 0) return;
  const int from = m_ccPerfPreselect >= 0 ? m_ccPerfPreselect : m_perfIndex;
  m_ccPerfPreselect = ((from + dir) % n + n) % n;
  ShowKnobValue("Performance " + std::to_string(m_ccPerfPreselect + 1), Performances().at((size_t)m_ccPerfPreselect).name);
}

void RackEngine::effectButton(int i, bool press) {
  static const char* const kRoman[4] = {"I", "II", "III", "IIII"};
  if (i < 0 || i >= 4) return;
  if (!press && !m_fxBtnHeld[i]) {   // a lone 0 (a floorboard that sends one event per press): press and release
    effectButton(i, true);
  }
  m_fxBtnHeld[i] = press;
  const int source = fxParam(i, "Source");
  std::string what;
  // a target's name for the LCD: module on/off, the module's freeze / infinity / rotary speed, else the path's tail
  auto targetName = [&](int n) -> std::string {
    for (int st = 1; st <= 8; ++st) {
      const int base = ccSlotBase(st);
      if (base < 0) continue;
      if (n == nrpn(ccStomp(st, "[EnableParam]").c_str())) return kCcModuleName[st];
      if (n == base + kCcRotarySpeed) return std::string(kCcModuleName[st]) + " Rotary Fast";
      if (n == base + kCcInfinity) return std::string(kCcModuleName[st]) + " Infinity";
      if (n == nrpn(ccStomp(st, "Freeze").c_str())) return std::string(kCcModuleName[st]) + " Freeze";
    }
    const std::string p = m_fw.pathFor(n);
    return p.empty() ? std::to_string(n) : p.substr(p.rfind('/') + 1);
  };
  // freeze / infinity / rotary speed are playing controls (not rig edits), as with CC 33-35; the rest (module and
  // fixed-effect switches) are edits, as the module keys
  auto isControl = [&](int n) {
    for (int st = 1; st <= 8; ++st) {
      const int base = ccSlotBase(st);
      if (base >= 0 && (n == base + kCcRotarySpeed || n == base + kCcInfinity || n == nrpn(ccStomp(st, "Freeze").c_str()))) return true;
    }
    return false;
  };
  if (source >= 0 && m_panel.Value(source, 0) != 0) {   // assigned in the rig
    for (int t = 1; t <= 4; ++t) {
      const int type = m_panel.Value(fxParam(i, "Type", t), 1), mod = m_panel.Value(fxParam(i, "Modifier", t), 1);
      const int n = m_panel.Value(fxParam(i, "NRPN", t), 0);
      if (type == 0 || n <= 0 || n >= 16384) continue;
      int val;
      if (mod == 0) val = press ? 1 : 0;                  // Thru: follows the key
      else if (press) val = m_panel.Value(n, 0) ? 0 : 1;  // Toggle: each press inverts
      else continue;
      if (isControl(n)) m_panel.SetGlobal(n, val);
      else m_panel.SetValue(n, val);
      what += (what.empty() ? "" : ", ") + targetName(n) + (val ? " On" : " Off");
    }
  } else if (press) {   // nothing assigned: module A..D on / off
    const int st = i + 1, base = ccSlotBase(st), en = nrpn(ccStomp(st, "[EnableParam]").c_str());
    if (base < 0 || en < 0 || m_panel.Value(base, 0) == 0) what = std::string(kCcModuleName[st]) + " empty";
    else {
      const bool on = m_panel.Value(en, 0) == 0;
      m_panel.SetValue(en, on ? 1 : 0);
      what = std::string(kCcModuleName[st]) + (on ? " On" : " Off");
    }
  }
  if (!what.empty()) ShowKnobValue(std::string("Effect Button ") + kRoman[i], what);
  if (m_fxPage >= 0) updateFxPage();
}

int RackEngine::fxParam(int index, const char* what, int target) const {
  std::string p = "ModMatrix/Slot" + std::to_string(index + 1) + "/";
  if (target) p += "Target" + std::to_string(target) + "/";
  return nrpn((p + what).c_str());
}

std::string RackEngine::fxTargetName(int n) const {
  for (const auto& t : m_fw.matrixTargets()) if (t.first == n) return t.second;   // the firmware's name ("DLY: Freeze")
  const std::string p = m_fw.pathFor(n);
  return p.empty() ? std::to_string(n) : p.substr(p.rfind('/') + 1);
}

void RackEngine::OpenEffectButtonPage(int index) {
  m_fxPage = (index < 0 || index > 3 || index == m_fxPage || Mode() != 2) ? -1 : index;
  for (double& a : m_fxKnobAcc) a = 0;
  updateFxPage();
  m_redraw = true;
}

void RackEngine::updateFxPage() {
  static const char* const kRoman[4] = {"I", "II", "III", "IIII"};
  PanelModel::CustomPage cp;
  if (m_fxPage >= 0) {
    const auto& list = m_fw.matrixTargets();
    cp.open = true;
    cp.title = std::string("Effect Button ") + kRoman[m_fxPage];
    for (int t = 1; t <= 4; ++t) {
      const size_t k = (size_t)(t - 1);
      const int n = m_panel.Value(fxParam(m_fxPage, "NRPN", t), 0), type = m_panel.Value(fxParam(m_fxPage, "Type", t), 1);
      const int mod = m_panel.Value(fxParam(m_fxPage, "Modifier", t), 1);
      int idx = 0;
      for (size_t j = 0; j < list.size(); ++j) if (list[j].first == n) idx = (int)j;
      const bool used = n > 0 && type != 0;
      cp.knobLabel[k] = "Target " + std::to_string(t);
      cp.knobValue[k] = used ? fxTargetName(n) : (list.empty() ? "-" : list[0].second);   // list[0]: "Clear"
      cp.knob01[k] = list.size() > 1 ? (double)idx / (double)(list.size() - 1) : 0.0;
      if (used) {
        cp.soft[k] = m_fw.matrixModifierText(mod);   // Thru / Toggle
        cp.softOn[k] = mod != 0;
      }
    }
  }
  m_panel.SetCustomPage(cp);
}

void RackEngine::fxSetTarget(int index, int target, int n) {
  // as the device's assign macro (PedalLogic MatrixSetSlot<n> -> Modmatrix::Assign): Source = the Remote key
  // (UI/KeystateFLB_STOMP_<n>, ProfMIDI2.xml 0x5100 + n-1) while anything is assigned, else 0. Its range is wider than
  // a 14-bit value (and the model, the file and Rig Manager carry 14 bits): the key's low 14 bits, 0x1100 + n-1 --
  // how the device writes it into a file is not known (no rig at hand has one); anything non-zero is "assigned".
  constexpr int kKeystateFlbStomp1 = 0x5100 & 0x3FFF;
  std::vector<std::pair<int, int>> w;
  w.emplace_back(fxParam(index, "NRPN", target), n);
  w.emplace_back(fxParam(index, "Type", target), n ? 1 : 0);
  if (n && m_panel.Value(fxParam(index, "Modifier", target), -1) < 0) w.emplace_back(fxParam(index, "Modifier", target), 1);   // Toggle
  bool any = n != 0;
  for (int t = 1; t <= 4; ++t)
    if (t != target && m_panel.Value(fxParam(index, "NRPN", t), 0) > 0 && m_panel.Value(fxParam(index, "Type", t), 1) != 0) any = true;
  w.emplace_back(fxParam(index, "Source"), any ? kKeystateFlbStomp1 + index : 0);
  for (const auto& kv : w) if (kv.first < 0) return;   // a firmware without the ModMatrix units
  m_panel.ApplyValues(w, true);   // one undo step; rig edits (STORE writes them)
  updateFxPage();
}

bool RackEngine::fxPageButton(RackButton b) {
  using B = RackButton;
  if (m_fxPage < 0) return false;
  if (Mode() != 2) { m_fxPage = -1; updateFxPage(); return false; }
  switch (b) {
    case B::Exit: OpenEffectButtonPage(-1); return true;
    case B::Soft1: case B::Soft2: case B::Soft3: case B::Soft4: {   // Thru <-> Toggle of that target
      const int t = (int)b - (int)B::Soft1 + 1;
      if (m_panel.Value(fxParam(m_fxPage, "NRPN", t), 0) > 0) {
        const int m = fxParam(m_fxPage, "Modifier", t);
        m_panel.ApplyValues({{m, m_panel.Value(m, 1) ? 0 : 1}}, true);
        updateFxPage();
      }
      return true;
    }
    case B::StompA: case B::StompB: case B::StompC: case B::StompD: case B::X: case B::Mod: case B::Delay: case B::Reverb: {
      // a module key: that module's on / off in or out of this button (the device's "hold the effect button, press
      // the module keys")
      const int st = b == B::X ? 5 : b == B::Mod ? 6 : b == B::Delay ? 7 : b == B::Reverb ? 8 : (int)b - (int)B::StompA + 1;
      const int en = nrpn(ccStomp(st, "[EnableParam]").c_str());
      if (en < 0) return true;
      for (int t = 1; t <= 4; ++t)
        if (m_panel.Value(fxParam(m_fxPage, "NRPN", t), 0) == en) { fxSetTarget(m_fxPage, t, 0); return true; }
      for (int t = 1; t <= 4; ++t)
        if (m_panel.Value(fxParam(m_fxPage, "NRPN", t), 0) <= 0 || m_panel.Value(fxParam(m_fxPage, "Type", t), 1) == 0) {
          fxSetTarget(m_fxPage, t, en);
          return true;
        }
      ShowKnobValue("Effect Button", "4 targets in use");
      return true;
    }
    default:   // any other key leaves the page and does its own thing
      m_fxPage = -1;
      updateFxPage();
      return false;
  }
}

RackEngine::FxLed RackEngine::EffectButtonLed(int i) const {
  FxLed r;
  if (i < 0 || i > 3) return r;
  const int src = fxParam(i, "Source");
  if (src >= 0 && m_panel.Value(src, 0) != 0) {   // assigned: the firmware's FlbSlotOnOff, target 1's state
    const int n = m_panel.Value(fxParam(i, "NRPN", 1), 0), type = m_panel.Value(fxParam(i, "Type", 1), 1);
    if (n <= 0 || type == 0) return r;
    r.on = m_panel.Value(n, 0) != 0;
    r.rgb = 0xFFFFFF;
    for (int st = 1; st <= 8; ++st) {
      const int base = ccSlotBase(st);
      if (base < 0) continue;
      const bool en = n == nrpn(ccStomp(st, "[EnableParam]").c_str());
      if (en || n == base + kCcRotarySpeed || n == base + kCcInfinity || n == nrpn(ccStomp(st, "Freeze").c_str())) {
        const int typeId = m_panel.Value(base, 0);
        if (en && typeId == 0) r.on = false;   // an empty slot
        if (const uint32_t c = m_fw.typeScreenColor(typeId)) if (c > 1) r.rgb = c;
        break;
      }
    }
    return r;
  }
  const auto& led = m_panel.State().moduleLed[(size_t)Module::StompA + (size_t)i];   // nothing assigned: A..D
  r.on = led.on;
  r.rgb = led.rgb;
  return r;
}

void RackEngine::tap() {
  const auto now = std::chrono::steady_clock::now();
  if (!m_taps.empty() && now - m_taps.back() > std::chrono::seconds(2)) m_taps.clear();
  m_taps.push_back(now);
  if (m_taps.size() > 5) m_taps.erase(m_taps.begin());
  m_beatOrigin = now;
  const int n = nrpn("Patch/Tempo");
  if (m_taps.size() < 2 || n < 0 || HostTempoActive()) return;
  const double sec = std::chrono::duration<double>(m_taps.back() - m_taps.front()).count() / (double)(m_taps.size() - 1);
  // the firmware's range for Patch/Tempo: 1280..16383 in 1/64 bpm = 20..256 bpm (one 14-bit value)
  const double bpm = std::min(16383.0 / 64.0, std::max(20.0, 60.0 / sec));
  m_panel.SetValue(n, std::min(16383, (int)std::lround(bpm * 64)));
}

// ---- PROFILER mode ---------------------------------------------------------------------------------
// The DSP side and the message sequence: research notes (private), summarised in RackEngine.h. NRPNs (ProfMIDI
// unit "profiling"): 16064 ProfilerArmed, 16065 MonitorAB, 16066 CleanMode, 16067 StopStart (ARM: 1 start /
// 0 abort; DSP: the status code), 16068 PostProfiling (refine), 16077 Return Level, 16097 lamport time (the
// DSP echoes the ARM's before a profile burst and sends 0 after it).

void RackEngine::AfterRender(KemperCore& core) {
  uint8_t buf[1024];
  for (;;) {
    const size_t n = core.readDspToArm(buf, sizeof buf);
    if (!n) break;
    const uint32_t h = m_dspHead.load(std::memory_order_relaxed), t = m_dspTail.load(std::memory_order_acquire);
    const size_t room = kDspRing - (h - t);
    const size_t put = std::min(n, room);
    for (size_t i = 0; i < put; ++i) m_dspBytes[(h + (uint32_t)i) & (kDspRing - 1)] = buf[i];
    m_dspHead.store(h + (uint32_t)put, std::memory_order_release);
    if (put < n) m_dspDropped.fetch_add((uint32_t)(n - put), std::memory_order_relaxed);
    if (n < sizeof buf) break;
  }
}

void RackEngine::MeterProfilingIo(const int32_t* send, const int32_t* ret, size_t n) {
  int32_t ps = 0, pr = 0;
  for (size_t i = 0; i < n; ++i) {
    if (send) ps = std::max(ps, std::abs(send[i]));
    if (ret) pr = std::max(pr, std::abs(ret[i]));
  }
  const float s = ps / 8388608.f, r = pr / 8388608.f;
  if (s > m_sendPk.load(std::memory_order_relaxed)) m_sendPk.store(s, std::memory_order_relaxed);
  if (r > m_retPk.load(std::memory_order_relaxed)) m_retPk.store(r, std::memory_order_relaxed);
}

void RackEngine::pollDsp() {
  uint32_t t = m_dspTail.load(std::memory_order_relaxed);
  const uint32_t h = m_dspHead.load(std::memory_order_acquire);
  for (; t != h; ++t) {
    const uint8_t b = m_dspBytes[t & (kDspRing - 1)];
    if (b == 0xF4 || b == 0xF0) m_dspMsg.clear();
    if (m_dspMsg.empty() && b != 0xF4 && b != 0xF0) continue;   // between frames (idle $FF etc.)
    m_dspMsg.push_back(b);
    if (m_dspMsg.size() > 4096) { m_dspMsg.clear(); continue; }
    if (b != 0xF7) continue;
    // F4 <func> <payload> F7, or F0 00 20 33 00 00 <func> <payload> F7; payload starts with the slot byte
    const std::vector<uint8_t>& m = m_dspMsg;
    size_t o;
    int func;
    if (m[0] == 0xF4 && m.size() >= 3) { func = m[1]; o = 2; }
    else if (m[0] == 0xF0 && m.size() > 7 && m[1] == 0 && m[2] == 0x20 && m[3] == 0x33) { func = m[6]; o = 7; }
    else { m_dspMsg.clear(); continue; }
    const uint8_t* p = m.data() + o;
    const size_t n = m.size() - o - 1;
    switch (func & 0xF) {
      case 7: case 1:   // blob: <slot> <bank> <len 14 bit> <data>
        if (n >= 4) onDspBlob(p[1], std::vector<uint8_t>(p + 4, p + n));
        break;
      case 6: case 0: {   // several values: <slot> <id 14 bit> <count 14 bit> <values 14 bit>...
        if (n < 5) break;
        const int id = p[1] * 128 + p[2], cnt = p[3] * 128 + p[4];
        for (int k = 0; k < cnt && 5 + 2 * (size_t)k + 1 < n; ++k) onDspValue(id + k, p[5 + 2 * k] * 128 + p[6 + 2 * k]);
        break;
      }
      default:   // one value (func 0x0B): <slot> <id 14 bit> <value 14 bit>
        if (n >= 5) onDspValue(p[1] * 128 + p[2], p[3] * 128 + p[4]);
        break;
    }
    m_dspMsg.clear();
  }
  m_dspTail.store(t, std::memory_order_release);
}

void RackEngine::onDspValue(int id, int v) {
  if (id == 512 && !HostTempoActive()) {   // Patch/Tempo: the DSP's answer to TAP / its beat scanner
    const auto now = std::chrono::steady_clock::now();
    if (m_dspTapHeld || m_beatScan || now < m_tapEditUntil) {
      if (m_dspTapHeld || m_beatScan) m_tapEditUntil = now + std::chrono::seconds(3);
      m_panel.Receive(id, v, true);   // a tapped tempo is an edit of the rig, as on the device
      ShowKnobValue(m_beatScan ? "Tempo (Beat Scanner)" : "Tempo", FormatValue("Patch/Tempo", v));
      m_redraw = true;
      return;
    }
  }
  if (id == 16086) {   // Global/BeatDetectionActive: the DSP's beat scanner (TAP held) on / off
    const bool on = v != 0;
    if (on != m_beatScan) ShowKnobValue("Beat Scanner", on ? "On" : "Off");
    m_beatScan = on;
    m_panel.Receive(id, v, false);
    m_redraw = true;
    return;
  }
  if (id == 15914) {   // System/LooperState, reported when it changes (and with the looper keys' LEDs, 15904..15913)
    if (v != m_looperState && (m_looperState >= 0 || v != 0)) {   // not the first "Empty" of a new engine
      std::string text = m_fw.listText("LooperStateList", v);
      ShowKnobValue("Looper", text.empty() ? std::to_string(v) : text);
      m_redraw = true;
    }
    m_looperState = v;
    return;
  }
  if (id == 16097) {   // lamport time: non-zero opens a profile burst, 0 closes it
    if (v != 0) {
      // Only while a measurement / refine is waiting for its result. The DSP also answers every load of a rig whose
      // profile is in the old format (banks 0x10/0x20) with such a burst: the profile converted to v3 (2026-11-20,
      // research/oldblob_probe). That is the loaded rig, not a new profile -- taken for one, it was stored as
      // "new profile", marked the rig changed and went to Rig Manager as a profiling result.
      const ProfPhase ph = m_prof.phase;
      m_prof.burst = ph == ProfPhase::Measuring || ph == ProfPhase::Collecting || ph == ProfPhase::Refining;
      m_prof.burstBlobs.clear();
    } else if (m_prof.burst) {
      m_prof.burst = false;
      if (m_prof.burstBlobs.count(0x11) && m_prof.burstBlobs.count(0x21) && m_prof.burstBlobs.count(0x31)) {
        m_prof.blobs = m_prof.burstBlobs;
        m_prof.changed = true;
        ++m_prof.generation;
        if (m_prof.phase == ProfPhase::Collecting) m_prof.phase = ProfPhase::Done;
        updateProfilingView();
        m_redraw = true;
      }
    }
    return;
  }
  if (id == 16067) {   // StopStart: the measurement's status code
    m_prof.status = v;
    m_panel.Receive(id, v, false);
    if (m_prof.phase == ProfPhase::Measuring && v != 1) {
      switch (v) {
        case 2: case 3: case 4: case 5: case 9: m_prof.phase = ProfPhase::Failed; break;   // ProfilingErrorSet
        case 16: m_prof.phase = ProfPhase::Armed; break;                                   // aborted
        default: m_prof.phase = ProfPhase::Collecting; break;   // 0 / 7 / 8 created (6 / 10 with a warning)
      }
      updateProfilingView();
      m_redraw = true;
    }
    return;
  }
  // Anything else is a value: the profile's amp parameters after a measurement (edits: the rig changed, STORE
  // writes them), or what the DSP reports in passing (Return Level, LEDs, AmpModelGain...): the model only.
  const bool edit = id < 16000 && m_prof.phase == ProfPhase::Collecting;
  m_panel.Receive(id, v, edit);
  if (edit) m_prof.changed = true;
  if (id == 16077 && m_prof.phase != ProfPhase::Off) updateProfilingView();
}

void RackEngine::onDspBlob(int bank, const std::vector<uint8_t>& data) {
  if (m_prof.burst) m_prof.burstBlobs[bank] = data;
}

void RackEngine::sendNrpn(int n, int v) {
  m_panel.Receive(n, v, false);
  queueDsp(n, v);
  pushUnsent();
}

void RackEngine::profilingButton(int i) {
  using P = ProfPhase;
  const P ph = m_prof.phase;
  const bool busy = ph == P::Measuring || ph == P::Collecting || ph == P::Refining;
  switch (i) {
    case 0:   // Distorted / Clean (Clean lowers the test signal)
      if (!busy) sendNrpn(16066, m_panel.Value(16066, 0) ? 0 : 1);
      break;
    case 1:   // listen to the Kemper / the reference amp
      sendNrpn(16065, m_panel.Value(16065, 0) ? 0 : 1);
      break;
    case 2:   // Start / Abort
      if (ph == P::Measuring) {
        sendNrpn(16067, 0);
        m_prof.phase = P::Armed;
        m_prof.status = 16;
      } else if (!busy) {
        m_prof.status = 1;
        m_prof.blobs.clear();
        m_prof.phase = P::Measuring;
        m_prof.t0 = std::chrono::steady_clock::now();
        m_prof.lastSec = -1;
        sendNrpn(16067, 1);
      }
      break;
    case 3:   // Refine (play chords through it) / Finish (the DSP sends the refined profile)
      if (ph == P::Done) {
        m_prof.phase = P::Refining;
        m_prof.t0 = std::chrono::steady_clock::now();
        m_prof.lastSec = -1;
        sendNrpn(16068, 1);
      } else if (ph == P::Refining) {
        m_prof.phase = P::Collecting;
        sendNrpn(16068, 0);
      }
      break;
    default: break;
  }
  updateProfilingView();
  m_redraw = true;
}

bool RackEngine::ProfilingFromRemote(int nrpn, int value, bool& refused) {
  using P = ProfPhase;
  refused = false;
  if (nrpn < 16064 || nrpn > 16127) return false;
  const P ph = m_prof.phase;
  const bool busy = ph == P::Measuring || ph == P::Collecting || ph == P::Refining;
  switch (nrpn) {
    case 16067:   // Start (1) / Abort (0): only in PROFILER mode, as on the page
      if (Mode() != 4) { refused = true; return true; }
      if (value && !busy) profilingButton(2);
      else if (!value && ph == P::Measuring) profilingButton(2);
      return true;
    case 16068:   // Refine (1) / Finish (0)
      if ((value && ph == P::Done) || (!value && ph == P::Refining)) profilingButton(3);
      return true;
    case 16079:   // Profiling 2.0 (native mode): the emulated DSP does not run it (research/profiling_mode.md)
      if (value) refused = true;
      return true;
    case 16066:   // Clean / Distorted: not while measuring
      if (busy) { refused = true; return true; }
      sendNrpn(nrpn, value ? 1 : 0);
      break;
    case 16065: case 16077: case 16078:
    case 16070: case 16071: case 16072: case 16073: case 16121: case 16122: case 16123:
      sendNrpn(nrpn, value);   // monitor A/B, Return Level, No Cabinet, the EQ / amp model presets
      break;
    default:
      return false;
  }
  if (ph != P::Off) updateProfilingView();
  m_redraw = true;
  return true;
}

void RackEngine::updateProfilingView() {
  ProfilingView v;
  using P = ProfPhase;
  const P ph = m_prof.phase;
  if (ph == P::Off || !m_fw.loaded()) { m_panel.SetProfiling(v); return; }
  v.valid = true;
  const int sec = (int)std::max(0.0, std::floor(std::chrono::duration<double>(std::chrono::steady_clock::now() - m_prof.t0).count()));
  const std::string ret = "Return " + FormatValue("Profiling/Return Level", m_panel.Value(16077, 0));
  // the firmware's own texts for the status codes (Profiling.xml's profilinglist)
  const std::string statusText = m_prof.status >= 2 ? FormatValue("Profiling/StopStart", m_prof.status) : std::string();
  switch (ph) {
    case P::Armed:
      v.title = "PROFILER";
      v.info = ret;
      v.text = m_prof.status == 16 ? std::string("Aborted.\r") : std::string();
      v.text += "Right output -> reference amp; its mic / DI -> right input. No guitar needed. Then Start.";
      break;
    case P::Measuring:
      v.title = "Profiling...";
      v.info = std::to_string(sec) + " s";
      v.text = "Measuring the reference amp (about 45 s). Do not play.";
      break;
    case P::Collecting:
      v.title = "Profiling...";
      v.info = std::to_string(sec) + " s";
      v.text = statusText.empty() ? std::string("Receiving the profile...") : statusText;
      break;
    case P::Done:
      v.title = "Profile created";
      v.info = ret;
      v.text = (m_prof.status >= 6 && !statusText.empty() ? statusText + "\r" : std::string()) +
               "Refine: press Refine and play chords. STORE keeps this profile.";
      break;
    case P::Failed:
      v.title = "Profiling stopped";
      v.info = ret;
      v.text = statusText.empty() ? std::string("No profile data from the DSP.") : statusText;
      if (m_prof.status == 2 || m_prof.status == 5)   // nothing / too little came back
        v.text = "Nothing came back on the right input: right output -> amp, amp mic / DI -> right input.";
      break;
    case P::Refining:
      v.title = "Refining...";
      v.info = std::to_string(sec) + " s";
      v.text = "Play chords and single notes through it, then press Finish.";
      break;
    default: break;
  }
  // the meters: what goes out on the Send and what comes back on the Return (peak, dBFS)
  auto meter = [](float d) { if (d <= -90.f) return std::string("--"); char b[16]; snprintf(b, sizeof b, "%.0f", d); return std::string(b); };
  v.text += "\rSend " + meter(m_sendDb) + " dBFS    Return " + meter(m_retDb) + " dBFS";
  if (ph == P::Armed && m_retDb <= -90.f) v.text += "  (nothing on the right input)";
  const bool busy = ph == P::Measuring || ph == P::Collecting || ph == P::Refining;
  v.soft[0] = busy ? std::string() : FormatValue("Profiling/CleanMode", m_panel.Value(16066, 0));
  v.soft[1] = FormatValue("Profiling/MonitorAB", m_panel.Value(16065, 0));
  v.softOn[1] = m_panel.Value(16065, 0) != 0;
  v.soft[2] = ph == P::Measuring ? "Abort" : busy ? std::string() : "Start";
  v.soft[3] = ph == P::Done ? "Refine" : ph == P::Refining ? "Finish" : std::string();
  m_panel.SetProfiling(v);
}

// ---- host tempo ----------------------------------------------------------------------------------

void RackEngine::SetHostTime(double bpm, double ppq, bool playing) {
  m_hostBpm.store(bpm, std::memory_order_relaxed);
  m_hostPpq.store(ppq, std::memory_order_relaxed);
  m_hostPlaying.store(playing, std::memory_order_relaxed);
  m_hostStampNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count(),
                      std::memory_order_relaxed);
}

int RackEngine::hostTempoValue() const {
  if (!m_followHost.load(std::memory_order_relaxed) || m_tempoNrpn.load(std::memory_order_relaxed) < 0) return -1;
  const double bpm = m_hostBpm.load(std::memory_order_relaxed);
  if (!(bpm > 0.0) || bpm > 1000.0) return -1;   // no tempo (or nonsense) from the host
  const int v = (int)std::lround(bpm * 64.0);   // Patch/Tempo: 1/64 bpm
  return std::max(m_tempoMin.load(std::memory_order_relaxed), std::min(m_tempoMax.load(std::memory_order_relaxed), v));
}

bool RackEngine::HostTempoActive() const { return hostTempoValue() >= 0; }

void RackEngine::SendHostTempo(KemperCore& core) {
  // Sent on every change, and once to every new engine: the engine is only handed out once its rig has
  // loaded, so this lands after the rig stream's own tempo.
  const int v = hostTempoValue();
  if (v < 0) { m_tempoSent = -1; return; }
  const uint32_t gen = m_engineGen.load(std::memory_order_acquire);
  if (v == m_tempoSent && gen == m_tempoGen) return;
  const int n = m_tempoNrpn.load(std::memory_order_relaxed);
  uint8_t msg[8];
  encSingle(msg, n, v);
  core.sendSysEx(msg, 8);
  if (onSent) onSent(n, v);
  m_tempoSent = v;
  m_tempoGen = gen;
}

bool RackEngine::FollowHostTempo() {
  // The model shows the host's tempo; a tempo changed by hand (rig page) is put back. SetGlobal: not an
  // edit, not undoable; its write reaches the DSP through the ring once the caller flushes.
  const int v = hostTempoValue();
  const int n = m_tempoNrpn.load(std::memory_order_relaxed);
  if (v < 0 || m_panel.Value(n, -1) == v) return false;
  m_panel.SetGlobal(n, v);
  m_redraw = true;
  return true;
}

float RackEngine::ButtonLight(RackButton b) const {
  using B = RackButton;
  const LcdState& L = m_panel.State().lcd;
  const bool fw = !L.noFirmware;
  switch (b) {
    // module keys always open their page
    case B::Input: case B::StompA: case B::StompB: case B::StompC: case B::StompD: case B::Amp: case B::Eq:
    case B::Cab: case B::X: case B::Mod: case B::Delay: case B::Reverb: case B::Output: case B::Rig:
    case B::System: case B::Quick:
      return fw ? 1.f : 0.f;
    case B::Soft1: case B::Soft2: case B::Soft3: case B::Soft4:
      return fw && !L.softButton[(size_t)((int)b - (int)B::Soft1)].empty() ? 1.f : 0.f;
    case B::Exit: return fw && (!L.home || L.dialog) ? 1.f : 0.f;
    case B::Store: return CanStore() || CanStoreSlot() ? 1.f : 0.f;
    case B::Undo: return m_panel.CanUndo() ? 1.f : 0.f;
    case B::Copy: return m_haveRig && (L.home || kindOf(m_panel.OpenModule()) != ClipKind::None) && !L.dialog ? 1.f : 0.f;
    case B::Paste: return CanPaste() && !L.dialog ? 1.f : 0.f;
    case B::Lock: return !L.home && kindOf(m_panel.OpenModule()) != ClipKind::None ? 1.f : 0.f;
    case B::Stomps: return fw && nrpn("Effects/StompEffects/Mute") >= 0 ? 1.f : 0.f;
    case B::Stack: return fw && nrpn("Stack/Mute") >= 0 ? 1.f : 0.f;
    case B::Effects: return fw && nrpn("Effects/Mute") >= 0 ? 1.f : 0.f;
    case B::Redo: return m_panel.CanRedo() ? 1.f : 0.f;
    case B::OnOff: return m_panel.CanToggleOnOff() ? 1.f : 0.f;
    case B::PageLeft: return fw && !L.home && L.page > 0 ? 1.f : 0.f;
    case B::PageRight: return fw && !L.home && L.page + 1 < L.pages ? 1.f : 0.f;
    case B::RigLeft: case B::RigRight: case B::RigUp: case B::RigDown:
      return m_settings.rigPath.empty() ? 0.f : 1.f;
    case B::Tap: {
      // flashes on every beat: lit for the first fifth of the beat
      if (!fw) return 0.f;
      double beats;
      if (HostTempoActive() && m_hostPlaying.load(std::memory_order_relaxed)) {
        // the host's beats: song position of the last block, moved on by the time since
        const double since = (double)(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch()).count() -
                                      m_hostStampNs.load(std::memory_order_relaxed)) * 1e-9;
        beats = m_hostPpq.load(std::memory_order_relaxed) + std::max(0.0, since) * m_hostBpm.load(std::memory_order_relaxed) / 60.0;
      } else {
        beats = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_beatOrigin).count() * TempoBpm() / 60.0;
      }
      return beats - std::floor(beats) < 0.2 ? 1.f : 0.f;
    }
    default: return 0.f;   // functions not wired yet stay dark
  }
}

}  // namespace kernamp
