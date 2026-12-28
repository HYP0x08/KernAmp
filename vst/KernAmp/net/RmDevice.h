// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RmDevice: what the Rig Manager network server (RmServer / RmSession) needs to know about the "device"
// it pretends to be -- its identity in the discovery reply, and a backend that holds the rigs and the
// parameter values. Protocol notes: research/rm_net/PROTOCOL.md.
//
// Threading: every RmBackend method is called on the server's network thread. Implementations must not
// touch UI-thread state directly (the plugin's backend works on snapshots and queues its writes for the
// UI thread; see RmFolderBackend).
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace kernamp { namespace rmnet {

// Rig Manager's "Profiler::Section" numbers (connectivity PresetManagement::connectDatabase, 0x29d30:
// the Type objects and their tables) and the protocol3 pseudo sections.
enum RmSection : int {
  kSecRigs = 1, kSecSnapshots = 2, kSecStomps = 3, kSecAmps = 4, kSecCabs = 6, kSecStacks = 8,
  kSecInputs = 10, kSecOutputs = 11, kSecScales = 12,
  kSecNamed = 22,          // named tracks (lists "init", "edit", "postmortem")
  kSecPerformances = 23, kSecPerfSection24 = 24, kSecPerfSlots = 25,
};

// The discovery reply (UDP 5727, a "DSCV" tag stream). Rig Manager's ProfilerDevice(ip, TagStream)
// (connectivity 0x55fc0) reads these tags; TYPE is required (decimal: 1 = Profiler Rack, 6 = Rack MK2),
// the version shown is VSTR, and MGR# must equal RM's kRequiredGuid or RM asks for an OS update.
struct RmIdentity {
  std::string name = "KernAmp";
  std::string owner = "KernAmp";
  std::string serial;      // SER#
  std::string type;        // TYPE, decimal text
  std::string swvs;        // SWVS, the build number alone, e.g. "67566"
  std::string vstr;        // VSTR, e.g. "Release: 14.2.1.67566"
  std::string mgrGuid;     // MGR#  (X/Versions.xml "Rig Manager GUID")
  std::string defGuid;     // DEF#  (X/Versions.xml "Definition GUID")
  std::string mobileGuid;  // MGR2  (X/Versions.xml "iOS Compatibility GUID"); may be empty
  std::string mac = "02:5A:4D:00:00:01";   // MAC#: locally administered, not a real NIC
};

// Identity for the plugin's MK1 / MK2 setting (RackSettings::model). The serials (chosen
// 2026-11-19): RM only looks at the first two letters (KR = Profiler Rack,
// RP = Rack MK2, see research/rigmanager_usb_spec.md 1.3). `versions`: FirmwareUi::versions() of the
// user's unpacked update -- the GUIDs and the version come from there, not from this source.
// Returns false (identity unusable) if the GUIDs or the version are missing.
bool MakeIdentity(const std::string& model, const std::map<std::string, std::string>& versions, RmIdentity& id,
                  std::string& err);

// The discovery reply payload: "DSCV" + [len][4cc][value]... + 00
std::vector<uint8_t> BuildDiscoveryReply(const RmIdentity& id);
// True for Rig Manager's POLL broadcast ("DSCV" ... 'POLL' tag).
bool IsDiscoveryPoll(const uint8_t* p, size_t n);

struct RmElementInfo {
  uint64_t id = 0;         // the device's id for the element ("foreign_id" in RM's database); never 0
  std::string name, date, hash;
};

// Performances (sections 23 / 24 / 25; PROTOCOL.md 4.2). A performance is known to RM by its id 1..125,
// each of its five slots by a track id; see panel/PerfBank.h for the numbering.
struct RmPerfSlotInfo {
  uint64_t perf = 0;       // performance id
  int slot = 0;            // 0..4
  int trackId = 0;         // the slot track's id (GetPerformanceSlotTrack / AddElement 24 use it)
  std::string hash;
};
// The hash a Profiler reports for an empty performance / slot: RM's receiveElementList (0x138b8 / 0x1368c)
// compares the listed hash with this constant and then stores empty content without asking for the track.
extern const char* const kRmEmptyTrackHash;

class RmBackend {
 public:
  virtual ~RmBackend() = default;

  // ---- PresetManagement (CBOR tag 3) ----
  // Elements of a section (rigs, presets ...). Unsupported sections: an empty list.
  virtual std::vector<RmElementInfo> List(int section) = 0;
  // An element's content: a rig "track" (the body of a .kipr file's KTrk chunk).
  virtual bool Get(int section, uint64_t id, std::vector<uint8_t>& track) = 0;
  // RM stores a new element (id == 0) or replaces one. Returns the element as stored (id, hash), or
  // false if the backend refused it.
  virtual bool Put(int section, uint64_t id, const std::vector<uint8_t>& track, RmElementInfo& stored) = 0;
  virtual bool Delete(int section, uint64_t id) = 0;
  // RM selects an element on the device (e.g. a rig: the device loads it).
  virtual bool Load(int section, uint64_t id) = 0;
  // RM sends a track to play without storing it (rig preview).
  virtual bool LoadTrack(int section, const std::vector<uint8_t>& track) { (void)section; (void)track; return false; }
  // Named tracks: the entries (name, hash) of a list ("init", "edit", "postmortem") and their content.
  virtual std::vector<std::pair<std::string, std::string>> NamedList(const std::string& list) = 0;
  virtual bool GetNamed(const std::string& list, const std::string& name, std::vector<uint8_t>& track) = 0;
  // MIDI program -> rig: 128 rig ids (0 = not assigned), program 1 first. RM only reads them.
  virtual std::vector<uint64_t> MidiAssignments() { return std::vector<uint64_t>(128, 0); }

  // ---- performances (sections 23 / 24 / 25). Empty results: the device has no performances. ----
  virtual std::vector<int> PerfMap() { return {}; }                   // 125 ids, display order
  virtual std::vector<RmElementInfo> PerfList() { return {}; }        // id, name, date, hash (meta track)
  virtual std::vector<RmPerfSlotInfo> PerfSlots() { return {}; }
  virtual bool GetPerf(uint64_t id, std::vector<uint8_t>& meta) { (void)id; (void)meta; return false; }
  virtual bool GetPerfSlot(uint64_t trackId, std::vector<uint8_t>& track) { (void)trackId; (void)track; return false; }
  virtual bool PutPerf(uint64_t id, const std::vector<uint8_t>& meta) { (void)id; (void)meta; return false; }
  virtual bool PutPerfSlot(uint64_t trackId, const std::vector<uint8_t>& track) { (void)trackId; (void)track; return false; }
  virtual bool SetPerfMap(const std::vector<int>& ids) { (void)ids; return false; }
  // RM selects a performance slot on the device ([8, 23, perfId, text, slot])
  virtual bool LoadPerf(uint64_t id, int slot) { (void)id; (void)slot; return false; }

  // ---- DeviceManagement (CBOR tag 2): RM's "Restore backup" uploads a file. The backend keeps it in a
  // NEW folder (never over existing files); `where` says which. Firmware is never accepted (RmSession).
  virtual bool RestoreBackup(const std::string& name, const std::vector<uint8_t>& data, std::string& where) {
    (void)name; (void)data; (void)where;
    return false;
  }

  // ---- live parameters (CBOR tag 1, "MIDI3") ----
  virtual bool GetParam(int nrpn, int& value) = 0;            // false: unknown parameter
  virtual bool GetString(int id, std::string& value) = 0;     // string parameters (ProfMIDI <string id>)
  virtual void SetParam(int nrpn, int value) = 0;
  virtual void SetString(int id, const std::string& value) = 0;

  // ---- changes on the device side (polled by the session every ~2 s) ----
  // Elements that appeared, changed or disappeared since RM last heard about them (in a list answer,
  // a store or a delete) -- e.g. the panel stored a rig, or a file was copied into the rig folder.
  struct Change { int section; uint64_t id; std::string hash; bool removed; };
  virtual std::vector<Change> Changes() { return {}; }
  virtual void SessionStarted() {}   // a new RM session: nothing has been told yet
};

}}  // namespace kernamp::rmnet
