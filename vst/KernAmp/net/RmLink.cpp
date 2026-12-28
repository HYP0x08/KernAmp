// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "net/RmLink.h"

#include "net/RmPortable.h"   // localtime_r on Windows
#include "net/RmSession.h"
#include "panel/RackEngine.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>

namespace kernamp {

namespace {

// Read once: AGENTS.md -- no getenv() on paths that run often (Windows' getenv locks and converts).
const bool kDisabled = [] { const char* e = getenv("KERNAMP_NO_RIGMANAGER"); return e && *e && *e != '0'; }();
const std::string kLogPath = [] { const char* e = getenv("KERNAMP_RMLOG"); return std::string(e ? e : ""); }();
std::mutex g_logMx;

void writeLog(const std::string& s) {
  if (kLogPath.empty()) return;
  std::lock_guard<std::mutex> g(g_logMx);
  if (FILE* f = fopen(kLogPath.c_str(), "a")) {
    char ts[32];
    const time_t t = time(nullptr);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(ts, sizeof ts, "%H:%M:%S", &tmv);
    fprintf(f, "%s %s\n", ts, s.c_str());
    fclose(f);
  }
}

std::string parentDir(const std::string& p) {
  const size_t s = p.find_last_of("\\/");
  return s == std::string::npos ? std::string() : p.substr(0, s);
}

// Parameters Rig Manager writes that are its own bookkeeping, not device settings for the DSP: the
// "RigManager" strings / LCD mode numbers (16378..16383), the editor switches (0x19080..).
bool rmControl(int nrpn) { return (nrpn >= 16378 && nrpn <= 16383) || (nrpn >= 0x19080 && nrpn <= 0x1909f); }

constexpr int kLastMainMode = 16381, kSelectedMode = 16382;   // Panel/LCD/(Last) Selected (Main) Mode
// Performance commands Rig Manager writes on tag 1 (ProfMIDI units action_controllers, LastPerformanceSettings,
// editor_performance_actions_and_states; RM 4.3.13 main / connectivity, 2026-11-19, PROTOCOL.md 5):
constexpr int kActionExecute = 32512;            // 20 Profiling, 21 Browse, 22 Perform; 11 store the edit buffer
                                                 // into Target Bank / Slot; 14 move (with 100752); 10 unknown
constexpr int kPerfIndex = 100701, kPerfSlotIndex = 100702;   // select a performance (position) / its slot
constexpr int kStoreTargetBank = 100750, kStoreTargetSlot = 100751, kScheduleProgram = 100752, kMoveSource = 100753;
// RigEditor/Enable (0x19080): RM's rig editor is open and waits for the device's edit buffer. RM writes it
// [-1, 1, 102528, 1] right after the device reports the loaded rig, then expects the device to send that rig's
// parameters -- its editor showed every effect slot "empty" and a generic amp until we did (2026-11-19).
constexpr int kRigEditorEnable = 0x19080;
// Below this a MIDI3 controller is no parameter but a MIDI Control Change: ProfMIDI.xml / ProfMIDI2.xml name nothing
// there, and the tablet's Rig Manager sends its next / previous rig buttons as [1, 48, 0] / [1, 49, 0], the device's
// CC 48 / 49 (2026-12-28, captured; until then dropped as an unknown parameter, and the buttons did nothing). The
// desktop Rig Manager was never seen sending one.
constexpr int kFirstParam = 128;
// wah, pitch, volume and morph pedal, panorama, the delay / reverb knobs, gain, monitor volume (RackEngine::HandleMidiCC)
bool ccIsPosition(int cc) { return cc == 1 || cc == 4 || cc == 7 || cc == 10 || cc == 11 || (cc >= 68 && cc <= 73); }
// Performance mode and connectivity's edit cache (profiler::cache::Cache, RM 4.3.13; 2026-11-19): the cache sees
// MIDI3 controllers only (not SysEx) -- 16381 (0 Browse / 1 Perform) switches it, 100702 tells it the slot, and
// a rig is stored into that slot's track only between 16000 = 1 / 2 and 16000 = 0 ("Patch Transmission Frame").
// RM fills the other four slots from its own copy when [0x62, 23, ...] names a performance position other than
// its cached 100701 Index (which starts at 0, so position 1 would never be filled).
constexpr int kTransmissionFrame = 16000;
constexpr int kFirstGlobal = 16256;   // ProfMIDI: rig units below, device globals ("globals1" ...) from here

}  // namespace

RmLink::~RmLink() { shutDown(); }

void RmLink::shutDown() {
  if (m_server.Running()) log("rig manager: stopped");
  m_server.Stop();
  if (m_claimed) rmnet::RmServer::Release(m_owner);
  m_claimed = false;
  m_model.clear();
  m_startError.clear();
  m_nextTry = {};
  m_wasActive = false;
  m_announcePending = false;
  m_rigPath.clear();
  m_sent.clear();
  m_held.clear();
  m_waitRig.clear();
}

void RmLink::SetEnabled(bool on) {
  if (on == m_enabled) return;
  m_enabled = on;
  if (on) {
    rmnet::RmServer::TakeClaim(m_owner);   // the instance serving now (if any) stops on its next tick
    m_claimed = true;
    m_nextTry = {};
  } else {
    shutDown();
  }
}

RmLink::State RmLink::GetState() const {
  if (!m_enabled || kDisabled) return State::Off;
  if (m_server.SessionActive()) return State::Connected;
  if (m_server.Running()) return State::Waiting;
  return m_startError.empty() ? State::Starting : State::Error;
}

void RmLink::log(const std::string& s) { writeLog(s); }

void RmLink::tryStart(RackEngine& rack) {
  const auto now = std::chrono::steady_clock::now();
  if (now < m_nextTry) return;
  m_nextTry = now + std::chrono::seconds(5);
  // Only an instance that renders audio serves: a host scanning plugins creates instances that never
  // warm an engine, and those must not open sockets.
  if (rack.GetStatus() != RackEngine::kReady || !rack.Firmware().loaded()) return;
  if (!rmnet::RmServer::TryClaim(m_owner)) return;   // (SetEnabled took it; another instance took it since)
  m_claimed = true;
  rmnet::RmServer::Options o;
  std::string err;
  if (!rmnet::MakeIdentity(rack.Settings().model, rack.Firmware().versions(), o.identity, err)) {
    if (err != m_startError) log("rig manager: " + err);
    m_startError = err;
    return;
  }
  o.log = [](const std::string& s) { writeLog(s); };
  m_backend.SetNames(o.identity.name, o.identity.owner);
  if (!m_server.Start(o, &m_backend, err)) {
    // Port 5727 taken: another process (a second DAW, the standalone app) already is the device.
    if (err != m_startError) log("rig manager: " + err);
    m_startError = err;
    // keep the claim (the user turned it on here); retry soon -- when this instance just took over from
    // another one, that one closes its sockets on its next idle tick
    m_nextTry = now + std::chrono::seconds(2);
    return;
  }
  m_startError.clear();
  m_model = rack.Settings().model;
  log("rig manager: serving as " + o.identity.name + " (" + o.identity.serial + ")");
}

// Rig Manager's performance / mode commands (MIDI3 writes that are actions, not parameters). True if `id` was
// one of them (it is then not handed on as a parameter). Which performance "Target Bank" / "Index" count from
// is inferred (0-based list positions, as RM's own table rows are): every command is logged with its values.
bool RmLink::handlePerfCommand(RackEngine& rack, int id, int value) {
  switch (id) {
    case kActionExecute:
      log("rig manager: action " + std::to_string(value));
      if (value == 21) rack.SetMode(2);
      else if (value == 22) rack.SetMode(3);
      else if (value == 20) rack.SetMode(4);
      else if (value == 11) {   // store the edit buffer into the target performance slot
        std::string what;
        if (m_storeBank >= 0 && m_storeSlot >= 0 && rack.StoreRigToSlot(m_storeBank, m_storeSlot, &what))
          log("rig manager: stored the rig into " + what);
        else
          log("rig manager: store into performance " + std::to_string(m_storeBank) + " slot " + std::to_string(m_storeSlot) +
              " not done" + (rack.Error().empty() ? std::string() : ": " + rack.Error()));
      }
      return true;
    case kPerfIndex:
      m_selPerf = value;
      log("rig manager: select performance " + std::to_string(value));
      rack.SelectPerformance(value, 0);
      return true;
    case kPerfSlotIndex:
      log("rig manager: select slot " + std::to_string(value));
      if (value >= 0 && value <= 4) rack.SelectPerformance(m_selPerf >= 0 ? m_selPerf : rack.PerformanceIndex(), value);
      m_selPerf = -1;
      return true;
    case kStoreTargetBank: m_storeBank = value; log("rig manager: store target performance " + std::to_string(value)); return true;
    case kStoreTargetSlot: m_storeSlot = value; log("rig manager: store target slot " + std::to_string(value)); return true;
    case kScheduleProgram: case kMoveSource:
      log("rig manager: " + std::string(id == kScheduleProgram ? "schedule program " : "move source slot ") + std::to_string(value) + " (not handled)");
      return true;
    default:
      return false;
  }
}

// Every device parameter of the loaded rig, as dumps of consecutive numbers (the rig as it plays now, panel
// edits included). In Browse mode that is all RM's editor needs. A performance slot is framed for connectivity's
// edit cache (see kTransmissionFrame): the slot (100702), 16000 = 1, the dumps, 16000 = 0; then the slot's
// [0x62, 23, ...] with the cached Index pushed off the position first (so RM refills the other four slots from
// its copy) and set to it after (RM 4.3.13 Cache::process 0x4b67c, DeviceBase::onElementLoaded 0x41ff8).
void RmLink::sendEditBuffer(RackEngine& rack, const std::map<int, int>& values, const std::string& rigPath) {
  int pi = -1, si = -1;
  const bool perf = sscanf(rigPath.c_str(), "perf:%d/%d", &pi, &si) == 2 && pi >= 0 && si >= 0 && si < 5;
  int bankId = 0;
  if (perf) {
    const auto& lib = rack.Performances();
    if ((size_t)pi < lib.size()) bankId = lib.at((size_t)pi).bankId;
  }
  if (perf) {
    m_server.Send(rmnet::RmSession::ParamMessage(kPerfSlotIndex, si));
    m_server.Send(rmnet::RmSession::ParamMessage(kTransmissionFrame, 1));
  }
  int first = -1, prev = -2, params = 0, msgs = 0;
  std::vector<int> run;
  auto flush = [&] {
    if (!run.empty()) { m_server.Send(rmnet::RmSession::DumpMessage(first, run)); ++msgs; }
    run.clear();
  };
  for (const auto& kv : values) {
    if (kv.first >= kFirstGlobal) break;   // rig parameters only (ProfMIDI: the device globals start here)
    const std::string path = rack.Firmware().pathFor(kv.first);
    if (path.empty() || path.compare(0, 3, "UI/") == 0) continue;
    if (kv.first != prev + 1 || run.size() >= 127) { flush(); first = kv.first; }
    run.push_back(kv.second);
    prev = kv.first;
    ++params;
  }
  flush();
  // the rig's string tags (name, author, amp / cabinet names...), with RM's own edits of them: without them RM
  // showed a performance slot loaded from the device with empty name / amp / cabinet (2026-11-19)
  int strings = 0;
  if (rack.HaveRig()) {
    std::map<int, std::string> str = rack.Rig().strings;
    for (const auto& e : rack.RigStringEdits()) str[e.first] = e.second;
    for (const auto& e : str) { m_server.Send(rmnet::RmSession::StringMessage(e.first, e.second)); ++strings; }
  }
  if (perf) {
    m_server.Send(rmnet::RmSession::ParamMessage(kTransmissionFrame, 0));
    if (bankId > 0) {
      // not the position, so RM refills the other slots from its copy -- a valid position: 127 was not taken
      // (2026-11-19, real RM: position 1 stayed unfilled with 127, the cache's Index stayed at its initial 0)
      m_server.Send(rmnet::RmSession::ParamMessage(kPerfIndex, (pi + 62) % 125));   // far from it, whichever base RM counts from
      m_server.Send(rmnet::RmSession::LoadedMessage(rmnet::kSecPerformances, (uint64_t)bankId * 5 + (uint64_t)si));
      m_server.Send(rmnet::RmSession::ParamMessage(kPerfIndex, pi));
    }
  }
  log("rig manager: edit buffer -> RM (" + std::to_string(params) + " parameters, " + std::to_string(msgs) + " messages, " +
      std::to_string(strings) + " strings" +
      (perf ? ", performance " + std::to_string(bankId) + " slot " + std::to_string(si + 1) : std::string()) + ")");
}

bool RmLink::Idle(RackEngine& rack, const std::function<void(int cc, int value)>& midiCc) {
  if (kDisabled || !m_enabled) return false;
  if (rmnet::RmServer::ClaimOwner() != m_owner) {   // turned on in another instance: that one serves now
    log("rig manager: taken over by another instance");
    m_enabled = false;
    shutDown();
    return false;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - m_lastTick < std::chrono::milliseconds(30)) return false;
  m_lastTick = now;
  if (!m_server.Running()) {
    tryStart(rack);
    if (!m_server.Running()) return false;
  }
  const RackSettings& st = rack.Settings();
  if (st.model != m_model) {   // MK1 / MK2 changed: RM sees a different device (serial, TYPE)
    rmnet::RmIdentity id;
    std::string err;
    if (rmnet::MakeIdentity(st.model, rack.Firmware().versions(), id, err)) {
      m_server.SetIdentity(id);
      m_backend.SetNames(id.name, id.owner);
    }
    m_model = st.model;
  }
  // The backend's paths are '/'-joined; on Windows RackEngine's are '\\'-joined (net/RmPortable.h):
  // every path handed to or compared with the backend goes through BackendPath, every one handed to the
  // rack through RackPath (both the identity on POSIX).
  const std::string rigPathB = rmnet::BackendPath(st.rigPath);
  // the device's rig pool = the rig browser's folder (a performance slot keeps the last folder)
  if (RackEngine::IsFilePath(st.rigPath)) m_backend.SetFolder(parentDir(rigPathB));
  {
    std::string fw = st.fwDir;   // FirmwareUi accepts the unpack root or its X/
    if (fw.size() > 2 && (fw.compare(fw.size() - 2, 2, "/X") == 0 || fw.compare(fw.size() - 2, 2, "\\X") == 0)) fw.resize(fw.size() - 2);
    m_backend.SetFirmwareDir(fw);
  }

  // ---- Rig Manager -> plugin ----
  bool changed = false;
  PanelModel& model = rack.Model();
  {
    std::vector<rmnet::RmFolderBackend::Request> more = m_backend.TakeRequests();
    m_held.insert(m_held.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
  }
  // After a rig load, what RM sends next (its edits of that rig) waits until the rig is the loaded one:
  // RackEngine applies SelectRig in its own Idle, and a value written before that would land on the
  // old rig and be gone (2026-11-19, the fake-RM run: Bass = 0 sent right after the load was lost).
  if (!m_waitRig.empty() && rigPathB != m_waitRig && now < m_waitUntil) return false;
  m_waitRig.clear();
  std::vector<rmnet::RmFolderBackend::Request> batch;
  batch.swap(m_held);
  for (size_t k = 0; k < batch.size(); ++k) {
    auto& r = batch[k];
    using K = rmnet::RmFolderBackend::Request::Kind;
    switch (r.kind) {
      case K::LoadRig:
        log("rig manager: load " + r.path);
        rack.SelectRig(rmnet::RackPath(r.path), false);   // applied by RackEngine::Idle right after this
        if (r.path != rigPathB) {
          m_waitRig = r.path;
          m_waitUntil = now + std::chrono::seconds(5);
          m_held.assign(std::make_move_iterator(batch.begin() + (long)k + 1), std::make_move_iterator(batch.end()));
          k = batch.size();   // the rest waits for the next ticks
        }
        break;
      case K::Param: {
        if (r.id >= 0 && r.id < kFirstParam) {
          // A position comes with 14 bits (the tablet's morph slider, [1, 11, 0..16383], captured 2026-12-28; for the
          // other pedals and knobs inferred), a switch as the plain CC value.
          const int raw = std::max(0, std::min(r.value, 16383));
          const int v = ccIsPosition(r.id) ? raw >> 7 : std::min(raw, 127);
          log("rig manager: CC " + std::to_string(r.id) + " = " + std::to_string(r.value));
          if (midiCc) midiCc(r.id, v);
          // It may have picked another rig: what follows waits for that one, as after a LoadRig. The next press too,
          // so that two quick presses go two rigs on (HandleMidiCC steps from the loaded rig).
          const std::string next = rmnet::BackendPath(rack.PendingRig());
          if (!next.empty() && next != rigPathB) {
            m_waitRig = next;
            m_waitUntil = now + std::chrono::seconds(5);
            m_held.assign(std::make_move_iterator(batch.begin() + (long)k + 1), std::make_move_iterator(batch.end()));
            k = batch.size();
          }
          break;
        }
        if (handlePerfCommand(rack, r.id, r.value)) { changed = true; break; }
        {   // RM's Profiling Assistant: through the plug-in's profiling steps, not straight to the DSP
          bool refused = false;
          if (rack.ProfilingFromRemote(r.id, r.value, refused)) {
            log("rig manager: profiling " + std::to_string(r.id) + " = " + std::to_string(r.value) + (refused ? " (refused)" : ""));
            if (refused) {   // RM shows what it asked for: tell it the device's value
              const int keep = model.Value(r.id, 0);
              m_server.Send(rmnet::RmSession::ParamMessage(r.id, keep));
              m_sent[r.id] = keep;
            } else {
              m_sent[r.id] = model.Value(r.id, r.value);
            }
            changed = true;
            break;
          }
        }
        if (r.id == kRigEditorEnable) {
          m_editorOn = r.value != 0;
          m_dumpPending = m_editorOn;
          log(std::string("rig manager: rig editor ") + (m_editorOn ? "on" : "off"));
          break;
        }
        if (rmControl(r.id) || rack.Firmware().pathFor(r.id).empty()) break;   // RM bookkeeping / unknown
        if (r.id < kFirstGlobal) model.SetValue(r.id, r.value);   // a rig edit (undoable, STORE writes it)
        else model.SetGlobal(r.id, r.value);                      // a device setting
        m_sent[r.id] = r.value;                                   // RM has it: do not echo it back
        changed = true;
        break;
      }
      case K::String:
        // Rig name / author / comment etc. edited in RM's editor: an edit of the loaded rig, written into
        // its .kipr by the next STORE (RackEngine::SetRigString -> WriteKipr), like a panel edit. RM's own
        // display strings (16378..16383) are not rig data.
        if (rmControl(r.id)) break;
        // 0 = Patch/Version/VersionRequired: RM writes "2" there when a performance slot is selected in its list
        // (2026-11-19, real RM) -- not an edit of the rig, and not to be stored into it
        if (r.id == 0) { log("rig manager: string 0 (VersionRequired) = \"" + r.text + "\" ignored"); break; }
        if (rack.SetRigString(r.id, r.text)) log("rig manager: rig string " + std::to_string(r.id) + " = \"" + r.text + "\" (stored with the rig)");
        else log("rig manager: string " + std::to_string(r.id) + " = \"" + r.text + "\" (not a string of the loaded rig)");
        break;
      case K::LoadTrack: {
        // A rig that is not on the device (RM's local library, Rig Exchange): RM sends the rig itself, to play
        // without storing (2026-11-20; until then only logged, and a click in RM did nothing). Played like any
        // rig change; what RM sends after it waits for it, as after a LoadRig.
        const std::string path = rack.PreviewRig(rmnet::RigFileFromTrack(r.track));
        if (path.empty()) { log("rig manager: rig preview -- not a rig (" + std::to_string(r.track.size()) + " bytes)"); break; }
        log("rig manager: rig preview (" + std::to_string(r.track.size()) + " bytes) -> " + path);
        m_waitRig = rmnet::BackendPath(path);
        m_waitUntil = now + std::chrono::seconds(5);
        m_held.assign(std::make_move_iterator(batch.begin() + (long)k + 1), std::make_move_iterator(batch.end()));
        k = batch.size();
        break;
      }
      case K::FolderChanged:
        log("rig manager: stored / removed " + r.path);
        break;
      case K::Restored:
        // RM's "Restore backup": kept in a new folder next to the rigs, nothing replaced (RmFolderBackend)
        log("rig manager: backup restored into " + r.path);
        break;
      case K::PerfChanged:
        // written into <rig folder>/Performances: the performance view shows it now, and a loaded slot follows
        // a new order / reloads a changed rig (RackEngine::PerformancesChanged; 2026-11-19 -- before, the view
        // only noticed on the next RIG key)
        log("rig manager: stored " + r.path);
        rack.PerformancesChanged();
        changed = true;
        break;
    }
  }

  // ---- plugin -> backend snapshot and Rig Manager ----
  const bool active = m_server.SessionActive();
  if (active && !m_wasActive) {
    // a new session: once RM's initial sync is through, tell it which rig is loaded and what has been
    // edited since. RM drops a "loaded" notification while it syncs, and its editor only starts from one that
    // comes after (RmSession::InitialSyncDone; 2026-11-19 -- a fixed 3 s was too early with 125 performances).
    // 30 s: a fallback if RM never asks for its last list.
    m_announcePending = true;
    m_announceAt = now + std::chrono::seconds(30);
  }
  if (!active && m_wasActive) { m_editorOn = false; m_dumpPending = false; }   // a new session starts closed
  m_wasActive = active;
  std::map<int, int> values = model.Values();
  // 16381 is 0 = Browse, 1 = Perform: RM ignores anything else (main 0x1001f83d4; until 2026-11-19 we sent
  // 2 / 3, which RM dropped). 16382 is the mode knob position 0..4.
  values[kLastMainMode] = rack.Mode() == 3 ? 1 : 0;
  values[kSelectedMode] = rack.Mode();
  const bool rigChanged = st.rigPath != m_rigPath;
  const bool synced = m_server.SyncDone() || now >= m_announceAt;
  if (rigChanged || (m_announcePending && synced)) {
    m_rigPath = st.rigPath;
    m_backend.SetCurrentRig(rigPathB);
    m_backend.SetParams(values);
    m_sent = values;
    if (active && (!m_announcePending || synced)) {   // a rig change during the sync waits for its end
      const uint64_t id = RackEngine::IsFilePath(st.rigPath) ? m_backend.IdForPath(rigPathB) : 0;
      // The performance slot first, also in Browse mode: [0x62, 23, perfId * 5 + slot] (RM's
      // receiveLoadedNotification divides by 5). RM starts its editor only once it knows a performance slot
      // (ProfilerLocation::CheckEditorReady wants +0x648 >= 0, set only by PerformanceChangedByProfiler from this
      // notification) -- in Browse mode too, where the device's last performance / slot is reported
      // (LastPerformanceSettings). 2026-11-19: without it RM's editor stayed off until the knob went to PERFORM.
      {
        int pi = rack.PerformanceIndex(), si = rack.SlotIndex();
        sscanf(st.rigPath.c_str(), "perf:%d/%d", &pi, &si);
        const auto& lib = rack.Performances();
        if (si < 0 || si > 4) si = 0;
        // In Browse mode the performance next to the remembered one: RM refills a performance's other slots from
        // its copy only when the device reports a performance other than the one it last heard of, so the first
        // PERFORM entry after connecting must not repeat this one (2026-11-19, real RM: it showed slots 2..5 empty;
        // a change of performance filled them, a repeat or another slot of the same one did not).
        const bool slot = RackEngine::IsPerfPath(st.rigPath);   // not id == 0: a Rig Manager preview has no id either
        if (!slot && lib.size() > 1) pi = (pi + 1) % (int)lib.size();
        const int bankId = (size_t)pi < lib.size() && lib.at((size_t)pi).bankId > 0 ? lib.at((size_t)pi).bankId : 1;
        // In performance mode with RM's editor open, the slot's notification goes out after its parameters
        // (sendEditBuffer): RM reads the edit buffer as soon as it hears it.
        if (!slot ? m_announcePending : !m_editorOn)
          m_server.Send(rmnet::RmSession::LoadedMessage(rmnet::kSecPerformances, (uint64_t)bankId * 5 + (uint64_t)si));
      }
      if (id) m_server.Send(rmnet::RmSession::LoadedMessage(rmnet::kSecRigs, id));
      // the mode, in the SysEx form RM's main application takes it from (a mode change usually comes with a rig
      // change, so it is reported here, not by the per-parameter loop below), and as a MIDI3 controller for
      // connectivity's edit cache, which sees no SysEx
      m_server.Send(rmnet::RmSession::SysexParamMessage(kLastMainMode, values[kLastMainMode]));
      m_server.Send(rmnet::RmSession::SysexParamMessage(kSelectedMode, values[kSelectedMode]));
      m_server.Send(rmnet::RmSession::ParamMessage(kLastMainMode, values[kLastMainMode]));
      for (const auto& e : model.Edits())   // panel edits not stored in the rig file yet
        m_server.Send(rmnet::RmSession::ParamMessage(e.first, e.second));
      // Also for a rig RM asked for: its editor takes the rig only from the device (2026-11-19, real RM: without
      // the dump a rig RM loaded showed "Amplifier off" and no effects).
      if (m_editorOn) m_dumpPending = true;
      m_announcePending = false;
      log("rig manager: announced " + st.rigPath + " (id " + std::to_string(id) + ", " +
          std::to_string(model.Edits().size()) + " edits)");
    }
    return changed;
  }
  // a new profile (PROFILER mode, after the measurement and after each refinement): RM counts the four profile
  // blobs and only then takes the run as a success (ProfilerLocation::ProfilingSuccess, main 0x1001f8cc4: >= 4
  // blobs while Selected Mode is 4 and PostProfiling is 0 -- 2026-11-19; the status code 7 alone left its
  // assistant on the start page). The new amp / cabinet parameters reach RM through the loop below.
  if (active && !m_announcePending && rack.NewProfileGeneration() != m_profileSent) {
    m_profileSent = rack.NewProfileGeneration();
    const auto& blobs = rack.NewProfileBlobs();
    for (int id : {0x11, 0x21, 0x31, 0x41}) {
      auto it = blobs.find(id);
      if (it != blobs.end()) m_server.Send(rmnet::RmSession::BlobMessage(id, it->second));
    }
    log("rig manager: new profile -> RM (" + std::to_string(blobs.size()) + " blobs)");
  }
  // the edit buffer for RM's rig editor (sendEditBuffer)
  if (m_dumpPending && active && !m_announcePending) {
    m_dumpPending = false;
    sendEditBuffer(rack, values, st.rigPath);
  }
  // panel edits / host automation since the last tick
  for (const auto& kv : values) {
    auto it = m_sent.find(kv.first);
    if (it != m_sent.end() && it->second == kv.second) continue;
    m_sent[kv.first] = kv.second;
    m_backend.SetParam(kv.first, kv.second, true);
    // Only device parameters go to RM: the model also holds panel-side values that change all the time
    // (LED levels "UI/LED/...", ids ProfMIDI does not name -- 2026-11-19 the first version flooded RM
    // with 15872 toggling 0 / 16383 at the tap tempo).
    // The mode (16381 Browse / Perform, 16382 knob position) IS reported when it changes: RM reads it once at
    // connect, and refuses to load a performance ("PROFILER not in Performance Mode") until it hears the device
    // is in Perform -- 2026-11-19, the owner turned the knob to PERFORM after connecting and RM never learned it.
    const bool mode = kv.first == kLastMainMode || kv.first == kSelectedMode;
    const std::string path = rack.Firmware().pathFor(kv.first);
    if (!mode && (path.empty() || path.compare(0, 3, "UI/") == 0 || rmControl(kv.first))) continue;
    if (active && !m_announcePending) {
      m_server.Send(mode ? rmnet::RmSession::SysexParamMessage(kv.first, kv.second) : rmnet::RmSession::ParamMessage(kv.first, kv.second));
      if (!kLogPath.empty()) log("rig manager: -> " + std::to_string(kv.first) + " = " + std::to_string(kv.second));
    }
  }
  return changed;
}

}  // namespace kernamp
