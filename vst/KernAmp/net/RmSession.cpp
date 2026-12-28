// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "net/RmSession.h"

#include <cstdio>

namespace kernamp { namespace rmnet {

const char* RmSession::kConnectivityGuid = "{774CDB9E-74ED-4740-AF09-AC96B3A69A11}";
const char* RmSession::kProfilerGuid = "{77DB6B28-785E-4641-B840-42F0F06A11FC}";

namespace {

// PresetManagement message numbers. RM -> device: Profiler::Command::* (connectivity 0xd13c..0xe550);
// device -> RM: PresetManagement::parseMessage (0x12744).
enum : int {
  kCmdGetSectionList = 1, kCmdGetMidiAssignments = 2, kCmdGetElement = 3, kCmdAddElement = 4,
  kCmdDeleteElement = 5, kCmdGetNamedList = 6, kCmdGetNamed = 7, kCmdLoadElement = 8,
  kCmdPurgePostMortems = 9, kCmdGetPerfTrack = 12, kCmdGetPerfSlotTrack = 13, kCmdSetPerfMap = 14,
  kRspElementList = 0x41, kRspMidiAssignments = 0x42, kRspElement = 0x43, kRspNamed = 0x46,
  kRspChanged = 0x60, kRspDeleted = 0x61, kRspLoaded = 0x62,
};

// Performances (connectivity, 2026-11-19): RM asks for a performance's meta track with [12, id] and a slot
// track with [13, trackId] (Command::GetPerformanceTrack / GetPerformanceSlotTrack, 0xe1bc / 0xe2b8, ids
// as 'u'); the answers are 0x44 / 0x45 "iux" (receivePerformanceTrack / ...SlotTrack, 0x141c8 / 0x142c8).
// RM stores with AddElement on two sections that are NOT the list sections: 24 = a slot track by track id
// (scheduleNextTask $_6, fed by Performances::slotNeedsSending), 25 = a meta track by performance id ($_7,
// trackNeedsSending), and SetPerformanceMap [14, 25, bytes] (one byte per position = the performance id,
// performanceMapNeedsSending 0x365ec).
enum : int { kRspPerfTrack = 0x44, kRspPerfSlotTrack = 0x45, kStoreSecPerfSlot = 24, kStoreSecPerf = 25 };

// MIDI3 message types (Profiler::MIDI3Encoder, 0x536a4..0x53e00 / MIDI3Decoder::int32 0x52cc0)
enum : int { kM3Param = 1, kM3Dump = 2, kM3DumpAB = 3, kM3String = 4, kM3Blob = 5, kM3Sysex = 6 };

// DeviceManagement (tag 2; connectivity devicemanagement.cpp, 0x694c..0x8ba4, read 2026-11-19). Every
// message RM sends there except a small loadPatch pushes a callback onto a queue; each device answer
// [0x70, bool] (DeviceManagement::parseMessage 0x7a3c: "first int 0x70, then a bool") pops and runs one.
//   [2]                firmware update start (applyFirmwareUpdate 0x714c: the static vector at 0x22b408)
//   [2, "Backup.<ext>"] restore backup start (restoreBackup 0x72f8; <ext> = the backup file's extension)
//   [1, "perf"]        loadPatch start for data over 8 KB (the static vector at 0x22b3f0)
//   [type, bytes]      one portion of the file (FileUpload::Block 0x67dc); sent only after [0x70, true]
//   [true] / [false]   end of the file / cancelled by the user (0x22b420 / 0x22b438)
//   [1, text, bytes(, text)]  loadPatch of up to 8 KB: no callback queued -- no answer
// [0x70, false] to a start or a portion makes RM report -1 (failure) to its progress callback (NextCall
// 0x8810); to the end message: -1, [0x70, true]: 100 (CompletionCall 0x892c); after a cancel: -2.
constexpr uint8_t kHeartbeat = 0xc0;   // between messages, from the tablet's Rig Manager (RmSession::OnBytes)
constexpr int kDmAnswer = 0x70, kDmUpload = 2, kDmPatch = 1;   // loadPatch: type 1 (a "rig" is played, 2026-11-20)
constexpr size_t kMaxRestoreBytes = (size_t)256 << 20;   // a backup is a few MB (factory.db: 3.3 MB)
constexpr size_t kMaxPatchBytes = (size_t)4 << 20;       // a rig is a few KB (Profiling 2.0 rigs: ~15 KB)

constexpr int kTagMidi3 = 1, kTagDevice = 2, kTagPreset = 3, kTagBye = 23;

bool intAt(const CborValue& a, size_t i, int64_t& v) {
  if (i >= a.a.size() || !a.a[i].isInt()) return false;
  v = a.a[i].i;
  return true;
}
bool textAt(const CborValue& a, size_t i, std::string& s) {
  if (i >= a.a.size() || !a.a[i].isText()) return false;
  s = a.a[i].s;
  return true;
}

std::vector<uint8_t> tagged(int tag, const std::function<void(CborWriter&)>& body) {
  CborWriter w;
  w.Tag((uint64_t)tag);
  body(w);
  return w.Take();
}

void append(std::vector<uint8_t>& out, const std::vector<uint8_t>& v) { out.insert(out.end(), v.begin(), v.end()); }

// Kemper SysEx, as MIDI3 carries it: without F0 / F7, "00 20 33 <product> <device> <function> ...".
// Replies use product 00 (Profiler) and device 00, like the rig files' events.
std::vector<uint8_t> sysexHead(uint8_t func) { return {0x00, 0x20, 0x33, 0x00, 0x00, func, 0x00}; }
void put5(std::vector<uint8_t>& b, uint32_t v) {   // 32-bit value as 5 7-bit bytes, big endian (MIDI doc p. 39)
  b.push_back((uint8_t)((v >> 28) & 0x0f));
  b.push_back((uint8_t)((v >> 21) & 0x7f));
  b.push_back((uint8_t)((v >> 14) & 0x7f));
  b.push_back((uint8_t)((v >> 7) & 0x7f));
  b.push_back((uint8_t)(v & 0x7f));
}
uint32_t get5(const std::string& s, size_t i) {
  uint32_t v = 0;
  for (size_t k = 0; k < 5; ++k) v = (v << 7) | ((uint8_t)s[i + k] & 0x7f);
  return v;
}

}  // namespace

std::vector<uint8_t> RmSession::Start() {
  m_state = State::GateKeeper;
  std::string s = std::string(kConnectivityGuid) + "\r\n" + kProfilerGuid + "\r\n.\r\n";
  return std::vector<uint8_t>(s.begin(), s.end());
}

bool RmSession::OnBytes(const uint8_t* p, size_t n, std::vector<uint8_t>& out) {
  size_t i = 0;
  while (i < n && m_state == State::GateKeeper) {
    const char c = (char)p[i++];
    if (c != '\n') {
      if (m_line.size() > 256) { log("gatekeeper: line too long"); m_state = State::Closed; return false; }
      m_line += c;
      continue;
    }
    std::string sel = m_line;
    m_line.clear();
    while (!sel.empty() && (sel.back() == '\r' || sel.back() == ' ')) sel.pop_back();
    log("gatekeeper: RM selects " + sel);
    if (sel == kConnectivityGuid) {
      // GateKeeper::select compares "+" + GUID byte for byte; a bare "+" makes RM continue with a
      // half-open connector and crash (PresetManagement::startSync null pointer, 2026-11-19).
      const std::string ok = "+" + sel + "\r\n";
      out.insert(out.end(), ok.begin(), ok.end());
      m_state = State::Cipher;
    } else {
      const std::string no = "-" + sel + "\r\n";
      out.insert(out.end(), no.begin(), no.end());
      m_state = State::Closed;
      return false;
    }
  }
  if (i < n) m_buf.insert(m_buf.end(), p + i, p + n);
  if (m_state == State::Cipher) {
    if (m_buf.size() < 8) return true;
    bool zero = true;
    for (int k = 0; k < 8; ++k) zero = zero && m_buf[(size_t)k] == 0;
    if (!zero) {
      // A cipher key: RM 4.3.13 never sends one (USB::Connector writes 8 zero bytes after DEADC0DE; the
      // network connector the same). We do not implement the cipher.
      log("protocol3: non-zero cipher setup, closing");
      m_state = State::Closed;
      return false;
    }
    m_buf.erase(m_buf.begin(), m_buf.begin() + 8);
    m_state = State::Protocol3;
    log("protocol3: plain (no cipher)");
  }
  if (m_state != State::Protocol3) return m_state != State::Closed;
  size_t pos = 0;
  while (pos < m_buf.size()) {
    // The tablet's Rig Manager sends a lone 0xc0 every 0.5 s for as long as it is connected: a sign of life, nothing
    // answers it. Read as CBOR it is the head of a tag 0 around whatever comes next, which hid that message ("unknown
    // channel"), and with nothing coming the heads nested until the decoder's depth limit: we closed the connection after
    // 16 s without a message (2026-12-28, captured). The desktop Rig Manager does not send it.
    if (m_buf[pos] == kHeartbeat) { ++pos; continue; }
    CborValue v;
    const long r = CborDecode(m_buf.data() + pos, m_buf.size() - pos, v);
    if (r == 0) break;
    if (r < 0) {
      char b[64];
      snprintf(b, sizeof b, "protocol3: malformed CBOR at byte 0x%02x, closing", m_buf[pos]);
      log(b);
      m_state = State::Closed;
      return false;
    }
    pos += (size_t)r;
    handleItem(v, out);
    if (m_state == State::Closed) return false;
  }
  m_buf.erase(m_buf.begin(), m_buf.begin() + (long)pos);
  return true;
}

void RmSession::handleItem(const CborValue& v, std::vector<uint8_t>& out) {
  if (!v.isTag() || v.a.empty()) { log("rx (untagged) " + v.Dump()); return; }
  const CborValue* inner = &v.a[0];
  while (inner->isTag() && inner->i == 0 && !inner->a.empty()) inner = &inner->a[0];   // a heartbeat between tag and message
  const CborValue& msg = *inner;
  switch (v.i) {
    case kTagMidi3: handleMidi3(msg, out); break;
    case kTagPreset: handlePreset(msg, out); break;
    case kTagDevice: handleDevice(msg, out); break;
    case kTagBye:
      log("rx goodbye " + msg.Dump());
      m_state = State::Closed;
      break;
    default: log("rx " + v.Dump() + " (unknown channel)"); break;
  }
}

void RmSession::handleMidi3(const CborValue& msg, std::vector<uint8_t>& out) {
  log("rx midi3 " + msg.Dump());
  if (!msg.isArray()) return;
  size_t k = 0;
  // A negative first int is the event's source flags (MIDI3Encoder::emitArrayBeginWithSourceFlags).
  if (k < msg.a.size() && msg.a[k].isInt() && msg.a[k].i < 0) ++k;
  int64_t type = 0;
  if (!intAt(msg, k++, type)) return;
  int64_t id = 0;
  switch (type) {
    case kM3Param: {
      int64_t v = 0;
      if (intAt(msg, k, id) && intAt(msg, k + 1, v)) m_backend.SetParam((int)id, (int)v);
      break;
    }
    case kM3Dump:
    case kM3DumpAB: {
      // values of consecutive parameters from `id` (kM3DumpAB: then their morph "B" values -- dropped)
      if (!intAt(msg, k++, id)) break;
      const size_t n = msg.a.size() - k;
      const size_t count = type == kM3DumpAB ? n / 2 : n;
      for (size_t j = 0; j < count; ++j) {
        int64_t v = 0;
        if (intAt(msg, k + j, v)) m_backend.SetParam((int)(id + (int64_t)j), (int)v);
      }
      break;
    }
    case kM3String: {
      std::string s;
      if (intAt(msg, k, id) && textAt(msg, k + 1, s)) m_backend.SetString((int)id, s);
      break;
    }
    case kM3Sysex:
      if (k < msg.a.size() && msg.a[k].isBytes()) handleSysex(msg.a[k].s, out);
      break;
    default: break;
  }
}

void RmSession::handleSysex(const std::string& sx, std::vector<uint8_t>& out) {
  if (sx.size() < 7 || (uint8_t)sx[0] != 0x00 || (uint8_t)sx[1] != 0x20 || (uint8_t)sx[2] != 0x33) return;
  const uint8_t func = (uint8_t)sx[5];
  auto reply = [&](const std::vector<uint8_t>& b) {
    append(out, tagged(kTagMidi3, [&](CborWriter& w) { w.Array(2).Int(kM3Sysex).Bytes(b); }));
  };
  // sx[6] is the instance (always 0)
  if (func == 0x41 && sx.size() >= 9) {          // request single parameter -> function 01
    const int nrpn = ((uint8_t)sx[7] & 0x7f) << 7 | ((uint8_t)sx[8] & 0x7f);
    int v = 0;
    if (!m_backend.GetParam(nrpn, v)) { log("  sysex: no value for " + std::to_string(nrpn)); return; }
    std::vector<uint8_t> b = sysexHead(0x01);
    b.push_back((uint8_t)(nrpn >> 7));
    b.push_back((uint8_t)(nrpn & 0x7f));
    b.push_back((uint8_t)((v >> 7) & 0x7f));
    b.push_back((uint8_t)(v & 0x7f));
    reply(b);
  } else if (func == 0x43 && sx.size() >= 9) {   // request string -> function 03
    const int id = ((uint8_t)sx[7] & 0x7f) << 7 | ((uint8_t)sx[8] & 0x7f);
    std::string s;
    if (!m_backend.GetString(id, s)) { log("  sysex: no string " + std::to_string(id)); return; }
    std::vector<uint8_t> b = sysexHead(0x03);
    b.push_back((uint8_t)(id >> 7));
    b.push_back((uint8_t)(id & 0x7f));
    b.insert(b.end(), s.begin(), s.end());
    b.push_back(0);
    reply(b);
  } else if (func == 0x47 && sx.size() >= 12) {  // request extended string -> function 07
    const uint32_t id = get5(sx, 7);
    std::string s;
    if (!m_backend.GetString((int)id, s)) { log("  sysex: no string " + std::to_string(id)); return; }
    std::vector<uint8_t> b = sysexHead(0x07);
    put5(b, id);
    b.insert(b.end(), s.begin(), s.end());
    b.push_back(0);
    reply(b);
  } else if (func == 0x01 && sx.size() >= 11) {  // single parameter change
    const int nrpn = ((uint8_t)sx[7] & 0x7f) << 7 | ((uint8_t)sx[8] & 0x7f);
    m_backend.SetParam(nrpn, ((uint8_t)sx[9] & 0x7f) << 7 | ((uint8_t)sx[10] & 0x7f));
  } else if (func == 0x06 && sx.size() >= 17) {  // extended parameter change
    m_backend.SetParam((int)get5(sx, 7), (int)get5(sx, 12));
  } else if ((func == 0x03 && sx.size() >= 10) || (func == 0x07 && sx.size() >= 13)) {   // string changes
    const size_t at = func == 0x03 ? 9 : 12;
    const int id = func == 0x03 ? (((uint8_t)sx[7] & 0x7f) << 7 | ((uint8_t)sx[8] & 0x7f)) : (int)get5(sx, 7);
    std::string s = sx.substr(at);
    const size_t z = s.find('\0');
    if (z != std::string::npos) s.resize(z);
    m_backend.SetString(id, s);
  } else {
    char b[48];
    snprintf(b, sizeof b, "  sysex: function %02x not handled", func);
    log(b);
  }
}

void RmSession::handleDevice(const CborValue& msg, std::vector<uint8_t>& out) {
  // One [0x70, ok] per message RM queued a callback for (see the table at the top). The device never
  // takes a firmware image: the plugin cannot be flashed, and the bytes are not even buffered -- a bare [2]
  // is answered "no" before RM sends any (2026-11-19).
  auto answer = [&](bool ok) {
    append(out, tagged(kTagDevice, [&](CborWriter& w) { w.Array(2).Int(kDmAnswer).Bool(ok); }));
    log(std::string("tx device-management [112, ") + (ok ? "true]" : "false]"));
  };
  auto reset = [&] {
    m_upload = Upload::None;
    m_uploadName.clear();
    std::vector<uint8_t>().swap(m_uploadData);
  };
  if (!msg.isArray() || msg.a.empty()) { log("rx device-management " + msg.Dump() + " (ignored)"); return; }
  const CborValue& a0 = msg.a[0];
  if (a0.isBool()) {   // end of the upload / cancelled
    const bool end = a0.i == 21;
    log(std::string("rx device-management ") + (end ? "[true] (end of file)" : "[false] (cancelled)"));
    if (!end) { reset(); answer(true); return; }   // RM reports -2 (cancelled) whatever we answer
    if (m_upload == Upload::Rig) {   // the last portion of a large rig: play it
      const bool ok = m_backend.LoadTrack(kSecRigs, m_uploadData);
      log(ok ? "  rig (" + std::to_string(m_uploadData.size()) + " bytes) played without storing" : "  rig not played");
      reset();
      answer(ok);
      return;
    }
    if (m_upload != Upload::Restore) { reset(); answer(false); return; }
    std::string where;
    const bool ok = m_backend.RestoreBackup(m_uploadName, m_uploadData, where);
    log(ok ? "  backup kept in " + where : "  backup not kept" + (where.empty() ? std::string() : ": " + where));
    reset();
    answer(ok);
    return;
  }
  int64_t type = 0;
  if (!intAt(msg, 0, type)) { log("rx device-management " + msg.Dump() + " (ignored)"); return; }
  if (msg.a.size() == 1 && type == kDmUpload) {
    log("rx device-management [2]: firmware update -- refused (this device cannot be flashed)");
    reset();
    answer(false);
    return;
  }
  if (msg.a.size() == 2 && msg.a[1].isText()) {
    log("rx device-management " + msg.Dump());
    reset();
    if (type == kDmUpload && msg.a[1].s.compare(0, 7, "Backup.") == 0) {
      m_upload = Upload::Restore;
      m_uploadName = msg.a[1].s;
      answer(true);
    } else if (type == kDmPatch && msg.a[1].s == "rig") {   // a rig larger than 8 KB follows in portions
      m_upload = Upload::Rig;
      m_uploadName = msg.a[1].s;
      answer(true);
    } else {
      answer(false);   // e.g. [1, "perf"]: loadPatch of a large performance -- not supported
    }
    return;
  }
  if (msg.a.size() == 2 && msg.a[1].isBytes()) {   // a portion of the file
    const bool rig = m_upload == Upload::Rig && type == kDmPatch && m_uploadData.size() + msg.a[1].s.size() <= kMaxPatchBytes;
    if (rig || (m_upload == Upload::Restore && type == kDmUpload && m_uploadData.size() + msg.a[1].s.size() <= kMaxRestoreBytes)) {
      m_uploadData.insert(m_uploadData.end(), msg.a[1].s.begin(), msg.a[1].s.end());
      answer(true);
    } else {
      log("rx device-management " + msg.Dump() + " (no upload accepted -- refused)");
      reset();
      answer(false);
    }
    return;
  }
  // [1, text, bytes(, text)]: a small loadPatch (<= 8 KB), which queues no callback -- so no answer either.
  // "rig": RM plays a rig that is not on the device -- a double click in Rig Exchange or its local library
  // (2026-11-20, real RM 4.3.13: [1, "rig", <3793-byte KTrk body>]). Until then dropped: the click did nothing.
  if (type == kDmPatch && msg.a.size() >= 3 && msg.a[1].isText() && msg.a[1].s == "rig" && msg.a[2].isBytes()) {
    const std::vector<uint8_t> track(msg.a[2].s.begin(), msg.a[2].s.end());
    const bool ok = m_backend.LoadTrack(kSecRigs, track);
    log("rx device-management [1, \"rig\", " + std::to_string(track.size()) + " bytes]: " + (ok ? "played without storing" : "not played"));
    return;
  }
  log("rx device-management " + msg.Dump() + " (not supported, no answer expected)");
}

void RmSession::handlePreset(const CborValue& msg, std::vector<uint8_t>& out) {
  log("rx preset " + msg.Dump());
  int64_t cmd = 0;
  if (!msg.isArray() || !intAt(msg, 0, cmd)) return;
  m_lastRequest = std::chrono::steady_clock::now();
  {
    int64_t sec = 0;
    if (cmd == kCmdGetSectionList && intAt(msg, 1, sec) && sec == kSecPerfSection24) m_sawLastList = true;
  }
  auto send = [&](const std::function<void(CborWriter&)>& body) {
    std::vector<uint8_t> b = tagged(kTagPreset, body);
    CborValue dbg;
    if (CborDecode(b.data(), b.size(), dbg) > 0) log("tx " + dbg.Dump());
    append(out, b);
  };
  int64_t section = 0, id = 0;
  std::string s1, s2;
  switch (cmd) {
    case kCmdGetSectionList: {
      if (!intAt(msg, 1, section)) return;
      // Every request gets exactly one answer: RM's PresetManagement keeps one request in flight and
      // waits (with no timeout we could find) -- an unanswered request stalls the whole sync.
      if (section == kSecPerfSlots) {
        // the performance map: 125 short ints (variant 1; a 'u' throws bad_variant_access in RM),
        // performance ids in display order (receiveElementList 0x13aa4 -> setPerformanceMapFromProfiler,
        // which ignores a map of any other length). Sent first in the sync ("mapped list").
        const std::vector<int> map = m_backend.PerfMap();
        send([&](CborWriter& w) {
          w.Array(3).Int(kRspElementList).Int(section).Array(map.size());
          for (int id : map) w.Int(id);
        });
      } else if (section == kSecPerfSection24) {
        // the slots: "uiis" = performance id, slot 0..4, track id, hash (0x13684)
        const std::vector<RmPerfSlotInfo> slots = m_backend.PerfSlots();
        send([&](CborWriter& w) {
          w.Array(3).Int(kRspElementList).Int(section).Array(slots.size());
          for (const auto& e : slots) w.Array(4).UInt64(e.perf).Int(e.slot).Int(e.trackId).Text(e.hash);
        });
      } else {
        // rigs etc. and performances (23): "usss" = id, name, date, hash
        const std::vector<RmElementInfo> list = section == kSecPerformances ? m_backend.PerfList() : m_backend.List((int)section);
        send([&](CborWriter& w) {
          w.Array(3).Int(kRspElementList).Int(section).Array(list.size());
          for (const auto& e : list) w.Array(4).UInt64(e.id).Text(e.name).Text(e.date).Text(e.hash);
        });
      }
      break;
    }
    case kCmdGetMidiAssignments: {
      // 128 'u' values (parseMessage 0x12820 checks 129 items, all variant 2): the rig id for programs
      // 1..128, 0 = none. RM keeps them for its backups only (createBackupIntoDatabase 0x155e4: "insert into
      // midi values(?1,?2)", 0 -> NULL); it has no command to change them (2026-11-19).
      std::vector<uint64_t> m = m_backend.MidiAssignments();
      m.resize(128, 0);
      send([&](CborWriter& w) {
        w.Array(129).Int(kRspMidiAssignments);
        for (uint64_t v : m) w.UInt64(v);
      });
      break;
    }
    case kCmdGetPerfTrack:
    case kCmdGetPerfSlotTrack: {
      if (!intAt(msg, 1, id)) return;
      std::vector<uint8_t> t;
      const bool slot = cmd == kCmdGetPerfSlotTrack;
      if (!(slot ? m_backend.GetPerfSlot((uint64_t)id, t) : m_backend.GetPerf((uint64_t)id, t))) log("  track not found");
      send([&](CborWriter& w) {   // "iux"
        w.Array(3).Int(slot ? kRspPerfSlotTrack : kRspPerfTrack).UInt64((uint64_t)id).Bytes(t);
      });
      break;
    }
    case kCmdSetPerfMap: {
      if (!intAt(msg, 1, section) || msg.a.size() < 3 || !msg.a[2].isBytes()) return;
      std::vector<int> ids;
      for (unsigned char c : msg.a[2].s) ids.push_back(c);
      if (!m_backend.SetPerfMap(ids)) log("  performance map refused");
      break;   // RM expects no answer (no request mark is set for it)
    }
    case kCmdGetElement: {
      if (!intAt(msg, 1, section) || !intAt(msg, 2, id)) return;
      std::vector<uint8_t> t;
      if (!m_backend.Get((int)section, (uint64_t)id, t)) log("  element not found");
      send([&](CborWriter& w) { w.Array(4).Int(kRspElement).Int(section).UInt64((uint64_t)id).Bytes(t); });   // "iiux"
      break;
    }
    case kCmdAddElement: {
      if (!intAt(msg, 1, section) || !intAt(msg, 2, id) || msg.a.size() < 4 || !msg.a[3].isBytes()) return;
      const std::vector<uint8_t> t(msg.a[3].s.begin(), msg.a[3].s.end());
      if (section == kStoreSecPerfSlot || section == kStoreSecPerf) {
        // A performance store. Not echoed: RM sets no request mark for it and has already marked the
        // element as sent; and the 0x60 sections differ from these (23 = performance, 25 = slot by track
        // id), so echoing the store section would flag the wrong element as changed.
        const bool ok = section == kStoreSecPerfSlot ? m_backend.PutPerfSlot((uint64_t)id, t) : m_backend.PutPerf((uint64_t)id, t);
        if (!ok) log("  performance store refused");
        break;
      }
      RmElementInfo st;
      if (m_backend.Put((int)section, (uint64_t)id, t, st))
        send([&](CborWriter& w) { w.Array(4).Int(kRspChanged).Int(section).UInt64(st.id).Text(st.hash); });   // "iius"
      else
        log("  store refused");
      break;
    }
    case kCmdDeleteElement:
      if (!intAt(msg, 1, section) || !intAt(msg, 2, id)) return;
      if (m_backend.Delete((int)section, (uint64_t)id))
        send([&](CborWriter& w) { w.Array(3).Int(kRspDeleted).Int(section).UInt64((uint64_t)id); });   // "iiu"
      break;
    case kCmdGetNamedList: {
      if (!textAt(msg, 1, s1)) return;
      const auto list = m_backend.NamedList(s1);
      send([&](CborWriter& w) {
        w.Array(3).Int(kRspElementList).Int(kSecNamed).Array(list.size());
        for (const auto& e : list) w.Array(3).Text(s1).Text(e.first).Text(e.second);   // "sss": list, name, hash
      });
      break;
    }
    case kCmdGetNamed: {
      if (!textAt(msg, 1, s1) || !textAt(msg, 2, s2)) return;
      std::vector<uint8_t> t;
      if (!m_backend.GetNamed(s1, s2, t)) log("  named track not found");
      send([&](CborWriter& w) { w.Array(4).Int(kRspNamed).Text(s1).Text(s2).Bytes(t); });   // "issx"
      break;
    }
    case kCmdLoadElement:
      if (!intAt(msg, 1, section)) return;
      if (msg.a.size() >= 3 && msg.a[2].isBytes()) {
        m_backend.LoadTrack((int)section, std::vector<uint8_t>(msg.a[2].s.begin(), msg.a[2].s.end()));
      } else if (intAt(msg, 2, id) && section == kSecPerformances) {
        // a performance slot: [8, 23, perfId, text, slot] (PresetManagement::loadPreset / loadPresetToSlot,
        // 0x11d24 / 0x12468: the performance's foreign id, then Command::LoadElement 0xded0). The "loaded"
        // answer for section 23 carries perfId * 5 + slot (receiveLoadedNotification 0x14cdc divides by 5).
        int64_t slot = 0;
        intAt(msg, 4, slot);
        if (slot >= 0 && slot < 5 && m_backend.LoadPerf((uint64_t)id, (int)slot))
          send([&](CborWriter& w) { w.Array(3).Int(kRspLoaded).Int(section).UInt64((uint64_t)id * 5 + (uint64_t)slot); });
        else
          log("  performance slot not loaded");
      } else if (intAt(msg, 2, id)) {
        if (m_backend.Load((int)section, (uint64_t)id))
          send([&](CborWriter& w) { w.Array(3).Int(kRspLoaded).Int(section).UInt64((uint64_t)id); });   // "iiu"
      }
      break;
    default:
      log("  (not handled)");
      break;
  }
}

std::vector<uint8_t> RmSession::ParamMessage(int nrpn, int value) {
  return tagged(kTagMidi3, [&](CborWriter& w) { w.Array(3).Int(kM3Param).Int(nrpn).Int(value); });
}
std::vector<uint8_t> RmSession::SysexParamMessage(int nrpn, int value) {
  std::vector<uint8_t> b = sysexHead(0x01);
  b.push_back((uint8_t)((nrpn >> 7) & 0x7f));
  b.push_back((uint8_t)(nrpn & 0x7f));
  b.push_back((uint8_t)((value >> 7) & 0x7f));
  b.push_back((uint8_t)(value & 0x7f));
  return tagged(kTagMidi3, [&](CborWriter& w) { w.Array(2).Int(kM3Sysex).Bytes(b); });
}
std::vector<uint8_t> RmSession::DumpMessage(int firstNrpn, const std::vector<int>& values) {
  return tagged(kTagMidi3, [&](CborWriter& w) {
    w.Array(2 + values.size()).Int(kM3Dump).Int(firstNrpn);
    for (int v : values) w.Int(v);
  });
}
std::vector<uint8_t> RmSession::BlobMessage(int id, const std::vector<uint8_t>& bytes) {
  return tagged(kTagMidi3, [&](CborWriter& w) { w.Array(3).Int(kM3Blob).Int(id).Bytes(bytes); });
}
std::vector<uint8_t> RmSession::StringMessage(int id, const std::string& value) {
  return tagged(kTagMidi3, [&](CborWriter& w) { w.Array(3).Int(kM3String).Int(id).Text(value); });
}
std::vector<uint8_t> RmSession::LoadedMessage(int section, uint64_t id) {
  return tagged(kTagPreset, [&](CborWriter& w) { w.Array(3).Int(kRspLoaded).Int(section).UInt64(id); });
}
std::vector<uint8_t> RmSession::ChangedMessage(int section, uint64_t id, const std::string& hash) {
  return tagged(kTagPreset, [&](CborWriter& w) { w.Array(4).Int(kRspChanged).Int(section).UInt64(id).Text(hash); });
}
std::vector<uint8_t> RmSession::DeletedMessage(int section, uint64_t id) {
  return tagged(kTagPreset, [&](CborWriter& w) { w.Array(3).Int(kRspDeleted).Int(section).UInt64(id); });
}

}}  // namespace kernamp::rmnet
