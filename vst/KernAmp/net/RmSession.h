// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RmSession: one Rig Manager TCP connection (port 5727) as a byte-in / byte-out state machine, without
// sockets, so the tests can drive it with recorded traffic:
//   1. GateKeeper: the device lists its protocols (one GUID per line, "." ends the list); RM answers with
//      the one it picks; the device confirms with "+" + that GUID. (connectivity 0x55814..0x55ef0)
//   2. 8 bytes from RM: the cipher setup. All zero = no encryption (RM 4.3.13 always sends zeros).
//   3. protocol3: a stream of CBOR items, each `tag(channel) [message...]`:
//        tag 1  "MIDI3": parameter traffic (Profiler::MIDI3Encoder / MIDI3Decoder)
//        tag 2  DeviceManagement: firmware upload (always refused) and backup restore (kept in a new folder)
//        tag 3  PresetManagement: rig lists, rig transfer, named tracks (Profiler::Command / parseMessage)
//      RM ends a session with tag(23)[0] (Net::Connector::disconnect "discmsg").
// research/rm_net/PROTOCOL.md has the message tables.
#pragma once

#include <chrono>

#include "net/RmCbor.h"
#include "net/RmDevice.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace kernamp { namespace rmnet {

class RmSession {
 public:
  using Log = std::function<void(const std::string&)>;
  RmSession(RmBackend& backend, Log log) : m_backend(backend), m_log(std::move(log)) {}

  // Bytes to send right after accepting the connection (the GateKeeper protocol list).
  std::vector<uint8_t> Start();
  // Feed received bytes; appends what to send back to `out`. Returns false if the session must close.
  bool OnBytes(const uint8_t* p, size_t n, std::vector<uint8_t>& out);
  bool Closed() const { return m_state == State::Closed; }
  bool InProtocol3() const { return m_state == State::Protocol3; }
  // RM's initial sync is through: it has asked for its last list (the performance slots, section 24, which RM
  // asks for even when it gets 0 items) and has asked nothing for `quietMs` since. Only then may the device tell
  // RM which rig is loaded: RM starts its editor from that notification (ProfilerLocation::onElementLoaded ->
  // CheckEditorReady), but drops it while syncing -- 2026-11-19, a fixed 3 s after connecting was too early with
  // 125 performances, and RM's editor stayed off until the next rig change (the owner had to turn a knob).
  bool InitialSyncDone(int quietMs = 1000) const {
    return m_sawLastList && std::chrono::steady_clock::now() - m_lastRequest >= std::chrono::milliseconds(quietMs);
  }

  // ---- device -> RM notifications (encoded protocol3 items; send only while InProtocol3()) ----
  static std::vector<uint8_t> ParamMessage(int nrpn, int value);                 // tag(1)[1, nrpn, value]
  // tag(1)[6, Kemper SysEx function 01 "single parameter"]: what the device answers to RM's request 41. RM's
  // main application handles some parameters only in this form -- the mode (16381 / 16382) is taken from it
  // (Access::ProfilerLocation::processMessage) but not from [1, nrpn, value] (2026-11-19, real RM).
  static std::vector<uint8_t> SysexParamMessage(int nrpn, int value);
  static std::vector<uint8_t> StringMessage(int id, const std::string& value);   // tag(1)[4, id, text]
  // tag(1)[2, first nrpn, v0, v1, ...]: values of consecutive parameters (MIDI3 "Dump", <= 127 values)
  static std::vector<uint8_t> DumpMessage(int firstNrpn, const std::vector<int>& values);
  // tag(1)[5, id, bytes]: a blob parameter (MIDI3 "Blob"), e.g. a profile blob 0x11 / 0x21 / 0x31 / 0x41
  static std::vector<uint8_t> BlobMessage(int id, const std::vector<uint8_t>& bytes);
  static std::vector<uint8_t> LoadedMessage(int section, uint64_t id);           // tag(3)[98, section, id]
  static std::vector<uint8_t> ChangedMessage(int section, uint64_t id, const std::string& hash);  // [96 ...]
  static std::vector<uint8_t> DeletedMessage(int section, uint64_t id);          // tag(3)[97, section, id]

  // GUIDs of the GateKeeper exchange
  static const char* kConnectivityGuid;   // {774CDB9E-...}: the protocol RM selects (Net::Connector)
  static const char* kProfilerGuid;       // {77DB6B28-...}: RM's GateKeeper::isProfiler checks it is listed

 private:
  enum class State { GateKeeper, Cipher, Protocol3, Closed };
  void handleItem(const CborValue& v, std::vector<uint8_t>& out);
  void handleMidi3(const CborValue& msg, std::vector<uint8_t>& out);
  void handlePreset(const CborValue& msg, std::vector<uint8_t>& out);
  void handleSysex(const std::string& sx, std::vector<uint8_t>& out);
  void handleDevice(const CborValue& msg, std::vector<uint8_t>& out);
  void log(const std::string& s) { if (m_log) m_log(s); }

  RmBackend& m_backend;
  Log m_log;
  State m_state = State::GateKeeper;
  std::string m_line;               // GateKeeper: the line being received
  std::vector<uint8_t> m_buf;       // Cipher / Protocol3: bytes not consumed yet
  // DeviceManagement upload: refused unless it started as a backup restore ([2, "Backup.<ext>"]). A bare
  // [2] (firmware) or anything unexpected resets this; portions are only taken while it is Restore.
  bool m_sawLastList = false;                                 // InitialSyncDone
  std::chrono::steady_clock::time_point m_lastRequest{};
  enum class Upload { None, Restore, Rig } m_upload = Upload::None;   // Rig: a loadPatch "rig" in portions
  std::string m_uploadName;
  std::vector<uint8_t> m_uploadData;
};

}}  // namespace kernamp::rmnet
