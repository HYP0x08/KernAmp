// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RmFolderBackend: the Rig Manager backend over the plugin's rig folder -- the device's rig pool is a
// folder of .kipr / .krig files (the rig browser's folder: the folder of the loaded rig), snapshots are
// <folder>/Snapshots. Thread-safe (one mutex): the network thread calls the RmBackend side, the owner
// (the plugin's UI thread, or the headless rm_server) feeds it and drains what RM asked for:
//   owner -> backend: SetFolder / SetFirmwareDir / SetNames / SetParams / SetStrings / SetCurrentRig
//   backend -> owner: TakeRequests() -- rig loads, parameter and string writes, folder changes
// So nothing here touches UI state, and file writes RM triggers (store / delete) happen on the network
// thread with only the file system shared.
//
// Element ids (RM's "foreign_id") must be stable across sessions -- RM keeps a per-device sync database
// keyed by them -- and never 0 (RM inserts its own new rows with foreign_id 0). They are derived from the
// file name (FNV-1a, 24 bits, collisions resolved in name order), so a rig keeps its id as long as its
// file keeps its name.
#pragma once

#include "net/RmDevice.h"
#include "panel/PerfBank.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace kernamp { namespace rmnet {

// A .kipr / .krig file <-> the "track" RM transfers (the KTrk chunk's body).
bool TrackFromRigFile(const std::vector<uint8_t>& file, std::vector<uint8_t>& track);
std::vector<uint8_t> RigFileFromTrack(const std::vector<uint8_t>& track);

class RmFolderBackend : public RmBackend {
 public:
  struct Request {
    enum class Kind { LoadRig, LoadTrack, Param, String, FolderChanged, PerfChanged, Restored } kind;
    std::string path;              // LoadRig: rig file; FolderChanged: the file; PerfChanged: what changed;
                                   // Restored: the new folder (+ what is in it)
    std::vector<uint8_t> track;    // LoadTrack: a rig to play without storing (RM preview)
    int id = 0, value = 0;         // Param: nrpn, value; String: id
    std::string text;              // String
  };

  // ---- owner side ----
  void SetFolder(const std::string& rigFolder);
  void SetFirmwareDir(const std::string& fwDir);           // <fwDir>/F/init.kipr = RM's "init rig"
  void SetNames(const std::string& device, const std::string& owner);
  void SetParams(const std::map<int, int>& values);        // the current values (replaces the snapshot)
  void SetParam(int nrpn, int value, bool fromOwner);      // one value; fromOwner=false: as RM wrote it
  void SetStrings(const std::map<int, std::string>& s);    // string parameters of the loaded rig etc.
  void SetCurrentRig(const std::string& path);
  std::vector<Request> TakeRequests();
  uint64_t IdForPath(const std::string& path);             // 0 if not in the pool
  std::string Folder() const;

  // ---- RmBackend (network thread) ----
  std::vector<RmElementInfo> List(int section) override;
  bool Get(int section, uint64_t id, std::vector<uint8_t>& track) override;
  bool Put(int section, uint64_t id, const std::vector<uint8_t>& track, RmElementInfo& stored) override;
  bool Delete(int section, uint64_t id) override;
  bool Load(int section, uint64_t id) override;
  bool LoadTrack(int section, const std::vector<uint8_t>& track) override;
  std::vector<std::pair<std::string, std::string>> NamedList(const std::string& list) override;
  bool GetNamed(const std::string& list, const std::string& name, std::vector<uint8_t>& track) override;
  std::vector<uint64_t> MidiAssignments() override;        // <folder>/MIDI Assignments.txt (panel/MidiAssign.h)
  // RM's "Restore backup": always into a NEW folder <folder>/Restored Backup <date time>/ -- the uploaded file
  // as is, and from a backup database (the device's backup format = the update's factory.db layout) its rigs
  // and snapshots as .kipr files, its performances as a Performances/ overlay and its MIDI assignments; from
  // a tar (.kpabackup) its rig files. Nothing outside the new folder is written; anything that is neither a
  // database nor a tar (e.g. a firmware image) is refused and not written at all.
  bool RestoreBackup(const std::string& name, const std::vector<uint8_t>& data, std::string& where) override;
  // performances: the folder's PerfBank (factory.db of the firmware dir + <folder>/Performances)
  std::vector<int> PerfMap() override;
  std::vector<RmElementInfo> PerfList() override;
  std::vector<RmPerfSlotInfo> PerfSlots() override;
  bool GetPerf(uint64_t id, std::vector<uint8_t>& meta) override;
  bool GetPerfSlot(uint64_t trackId, std::vector<uint8_t>& track) override;
  bool PutPerf(uint64_t id, const std::vector<uint8_t>& meta) override;
  bool PutPerfSlot(uint64_t trackId, const std::vector<uint8_t>& track) override;
  bool SetPerfMap(const std::vector<int>& ids) override;
  bool LoadPerf(uint64_t id, int slot) override;          // -> LoadRig "perf:<position>/<slot>"
  bool GetParam(int nrpn, int& value) override;
  bool GetString(int id, std::string& value) override;
  void SetParam(int nrpn, int value) override { SetParam(nrpn, value, false); }
  void SetString(int id, const std::string& value) override;
  std::vector<Change> Changes() override;
  void SessionStarted() override {
    std::lock_guard<std::mutex> g(m_mx);
    m_told.clear();
    m_toldPerf.clear();
    m_toldSlot.clear();
    m_perfCheckedKey.clear();
  }

 private:
  struct Entry {
    std::string path;
    int64_t mtime = 0, size = -1;
    RmElementInfo info;
  };
  std::string dirFor(int section) const;                   // "" for sections without a folder
  std::vector<Entry>& scan(int section);                   // refreshes m_pool[section]; lock held
  const Entry* find(int section, uint64_t id);             // lock held, after scan
  bool namedTrack(const std::string& list, const std::string& name, std::vector<uint8_t>& t) const;
  PerfBank& bank();                                        // lock held; reloaded when its sources changed
  void perfChanged(const std::string& what);               // lock held: tell the owner (panel refresh, log)

  mutable std::mutex m_mx;
  std::string m_folder, m_fwDir, m_device = "KernAmp", m_owner = "KernAmp", m_current;
  std::map<int, std::vector<Entry>> m_pool;                // section -> entries (by file name)
  std::map<int, std::map<uint64_t, std::string>> m_told;   // section -> id -> hash, as RM last heard it
  std::map<std::string, Entry> m_cache;                    // path -> parsed entry (name/date/hash)
  std::map<int, int> m_params;
  std::map<int, std::string> m_strings;
  std::vector<Request> m_requests;
  PerfBank m_bank;
  std::string m_bankKey;                                   // folder | fw dir | overlay stamp it was loaded for
  // Performances as RM last heard them (2026-11-19): meta hash per performance id, track hash per slot track
  // id -- seeded by the lists RM asked for, updated by RM's own stores (so they are not echoed back), and
  // compared in Changes() whenever the bank changed on disk (a slot STOREd on the panel, a file copied in):
  // a difference goes to RM as [0x60, 23, id, hash] / [0x60, 25, trackId, hash] (PROTOCOL.md 4.2).
  std::map<uint64_t, std::string> m_toldPerf, m_toldSlot;
  std::string m_perfCheckedKey;                            // the bank key Changes() last compared
};

}}  // namespace kernamp::rmnet
