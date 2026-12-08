// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "net/RmFolderBackend.h"

#include "net/RmPortable.h"   // dirent / mkdir / localtime_r on Windows
#include "net/Sha1.h"
#include "panel/Kipr.h"
#include "panel/MidiAssign.h"
#include "panel/MiniSqlite.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace fs = std::filesystem;   // new code (2026-11-19) is std::filesystem only; the rest is being ported

namespace kernamp { namespace rmnet {

namespace {

bool readFile(const std::string& p, std::vector<uint8_t>& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  out.clear();
  uint8_t b[65536];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.insert(out.end(), b, b + n);
  fclose(f);
  return true;
}

bool writeFile(const std::string& p, const std::vector<uint8_t>& d) {
  const std::string tmp = p + ".part";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) return false;
  const bool ok = fwrite(d.data(), 1, d.size(), f) == d.size();
  if (fclose(f) != 0 || !ok) { remove(tmp.c_str()); return false; }
  return RenameReplacing(tmp.c_str(), p.c_str());   // Windows rename() does not replace
}

bool fileExists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }

std::string lower(std::string s) {
  for (auto& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  return s;
}

bool isRigFile(const std::string& n) {
  if (n.empty() || n[0] == '.') return false;
  const std::string l = lower(n);
  return l.size() > 5 && (l.compare(l.size() - 5, 5, ".kipr") == 0 || l.compare(l.size() - 5, 5, ".krig") == 0);
}

std::string baseName(const std::string& p) {
  const size_t s = p.find_last_of("/\\");
  return s == std::string::npos ? p : p.substr(s + 1);
}

std::string timestamp(time_t t, const char* fmt) {
  char b[32];
  struct tm tmv;
  localtime_r(&t, &tmv);
  strftime(b, sizeof b, fmt, &tmv);
  return b;
}

uint32_t fnv1a(const std::string& s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s) { h ^= c; h *= 16777619u; }
  return h;
}

// A file name for a rig called `name`: no path or reserved characters, not empty.
std::string safeStem(const std::string& name) {
  std::string s;
  for (char c : name) s += (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
                            c == '>' || c == '|' || (unsigned char)c < 32) ? '_' : c;
  while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
  while (!s.empty() && s.front() == '.') s.erase(s.begin());
  return s.empty() ? std::string("Rig") : s;
}

std::string uniquePath(const std::string& dir, const std::string& stem, const std::string& ext) {
  std::string p = dir + "/" + stem + ext;
  for (int k = 2; fileExists(p) && k < 10000; ++k) p = dir + "/" + stem + " " + std::to_string(k) + ext;
  return p;
}

// One track event carrying a Kemper extended string parameter (function 07), as the rig files store
// their string tags: <delta 0> F0 <len> 00 20 33 00 00 07 00 <id: 5 x 7 bit> <text> 00 F7.
void addExtString(std::vector<uint8_t>& t, uint32_t id, const std::string& text) {
  std::vector<uint8_t> p = {0x00, 0x20, 0x33, 0x00, 0x00, 0x07, 0x00};
  p.push_back((uint8_t)((id >> 28) & 0x0f));
  p.push_back((uint8_t)((id >> 21) & 0x7f));
  p.push_back((uint8_t)((id >> 14) & 0x7f));
  p.push_back((uint8_t)((id >> 7) & 0x7f));
  p.push_back((uint8_t)(id & 0x7f));
  for (char c : text) p.push_back((uint8_t)c & 0x7f);
  p.push_back(0);
  p.push_back(0xf7);
  t.push_back(0x00);   // delta time
  t.push_back(0xf0);
  size_t n = p.size();   // MIDI file sysex length (variable length quantity), counts the F7
  uint8_t vlq[5];
  int k = 0;
  vlq[k++] = (uint8_t)(n & 0x7f);
  while ((n >>= 7) > 0) vlq[k++] = (uint8_t)(0x80 | (n & 0x7f));
  while (k > 0) t.push_back(vlq[--k]);
  t.insert(t.end(), p.begin(), p.end());
}

}  // namespace

bool TrackFromRigFile(const std::vector<uint8_t>& f, std::vector<uint8_t>& track) {
  if (f.size() < 14 || f[0] != 'K' || f[1] != 'T' || f[2] != 'h' || f[3] != 'd') return false;
  const size_t hl = (size_t)f[4] << 24 | (size_t)f[5] << 16 | (size_t)f[6] << 8 | f[7];
  size_t i = 8 + hl;
  while (i + 8 <= f.size()) {
    const size_t len = (size_t)f[i + 4] << 24 | (size_t)f[i + 5] << 16 | (size_t)f[i + 6] << 8 | f[i + 7];
    if (f[i] == 'K' && f[i + 1] == 'T' && f[i + 2] == 'r' && f[i + 3] == 'k') {
      const size_t end = std::min(f.size(), i + 8 + len);
      track.assign(f.begin() + (long)(i + 8), f.begin() + (long)end);
      return true;
    }
    i += 8 + len;
  }
  return false;
}

std::vector<uint8_t> RigFileFromTrack(const std::vector<uint8_t>& t) {
  // header as in every rig file we have seen: format 0, one track, division 0x01e0
  std::vector<uint8_t> f = {'K', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xe0, 'K', 'T', 'r', 'k'};
  const uint32_t n = (uint32_t)t.size();
  f.push_back((uint8_t)(n >> 24));
  f.push_back((uint8_t)(n >> 16));
  f.push_back((uint8_t)(n >> 8));
  f.push_back((uint8_t)n);
  f.insert(f.end(), t.begin(), t.end());
  return f;
}

// ---------------------------------------------------------------- owner side

void RmFolderBackend::SetFolder(const std::string& d) {
  std::lock_guard<std::mutex> g(m_mx);
  if (d != m_folder) { m_folder = d; m_pool.clear(); }
}
void RmFolderBackend::SetFirmwareDir(const std::string& d) { std::lock_guard<std::mutex> g(m_mx); m_fwDir = d; }
void RmFolderBackend::SetNames(const std::string& device, const std::string& owner) {
  std::lock_guard<std::mutex> g(m_mx);
  m_device = device;
  m_owner = owner;
}
void RmFolderBackend::SetParams(const std::map<int, int>& v) { std::lock_guard<std::mutex> g(m_mx); m_params = v; }
void RmFolderBackend::SetParam(int nrpn, int value, bool fromOwner) {
  std::lock_guard<std::mutex> g(m_mx);
  m_params[nrpn] = value;
  if (!fromOwner) {
    Request r{Request::Kind::Param};
    r.id = nrpn;
    r.value = value;
    m_requests.push_back(r);
  }
}
void RmFolderBackend::SetStrings(const std::map<int, std::string>& s) { std::lock_guard<std::mutex> g(m_mx); m_strings = s; }
void RmFolderBackend::SetCurrentRig(const std::string& p) { std::lock_guard<std::mutex> g(m_mx); m_current = p; }
std::string RmFolderBackend::Folder() const { std::lock_guard<std::mutex> g(m_mx); return m_folder; }

std::vector<RmFolderBackend::Request> RmFolderBackend::TakeRequests() {
  std::lock_guard<std::mutex> g(m_mx);
  std::vector<Request> r;
  r.swap(m_requests);
  return r;
}

uint64_t RmFolderBackend::IdForPath(const std::string& path) {
  std::lock_guard<std::mutex> g(m_mx);
  for (int pass = 0; pass < 2; ++pass)   // the pool as last scanned first (UI thread: avoid the rescan)
    for (int sec : {(int)kSecRigs, (int)kSecSnapshots})
      for (const auto& e : pass ? scan(sec) : m_pool[sec])
        if (e.path == path) return e.info.id;
  return 0;
}

// ---------------------------------------------------------------- pool

std::string RmFolderBackend::dirFor(int section) const {
  if (m_folder.empty()) return std::string();
  if (section == kSecRigs) return m_folder;
  if (section == kSecSnapshots) return m_folder + "/Snapshots";
  return std::string();
}

std::vector<RmFolderBackend::Entry>& RmFolderBackend::scan(int section) {
  std::vector<Entry>& pool = m_pool[section];
  const std::string dir = dirFor(section);
  std::vector<std::string> names;
  if (!dir.empty())
    if (DIR* d = opendir(dir.c_str())) {
      while (dirent* e = readdir(d))
        if (isRigFile(e->d_name)) names.push_back(e->d_name);
      closedir(d);
    }
  std::sort(names.begin(), names.end());
  std::vector<Entry> fresh;
  std::map<uint64_t, bool> used;
  for (const auto& n : names) {
    const std::string path = dir + "/" + n;
    struct stat st;
    if (stat(path.c_str(), &st) != 0) continue;
    Entry e;
    auto it = m_cache.find(path);
    if (it != m_cache.end() && it->second.mtime == (int64_t)st.st_mtime && it->second.size == (int64_t)st.st_size) {
      e = it->second;
    } else {
      e.path = path;
      e.mtime = (int64_t)st.st_mtime;
      e.size = (int64_t)st.st_size;
      std::vector<uint8_t> bytes, track;
      KiprRig rig;
      std::string err;
      if (!readFile(path, bytes) || !TrackFromRigFile(bytes, track)) continue;
      e.info.hash = RmHash(track);
      ParseKipr(bytes, rig, err);   // fills the string tags even if it then finds no parameter block
      {
        // string tags: 1 rig name, 3 date ("2023-12-12 13:46:34"), as in every rig file
        auto s = rig.strings.find(1);
        if (s != rig.strings.end()) e.info.name = s->second;
        s = rig.strings.find(3);
        if (s != rig.strings.end()) e.info.date = s->second;
      }
      if (e.info.name.empty()) {
        e.info.name = n.substr(0, n.size() - 5);
      }
      if (e.info.date.empty()) e.info.date = timestamp((time_t)st.st_mtime, "%Y-%m-%d %H:%M:%S");
      m_cache[path] = e;
    }
    // id: 24-bit FNV of the file name (stable while the name is), linear probing in name order
    uint64_t id = fnv1a(lower(n)) & 0xffffffu;
    if (section != kSecRigs) id |= (uint64_t)section << 24;   // never shared between sections
    if (id == 0) id = 1;
    while (used.count(id)) ++id;
    used[id] = true;
    e.info.id = id;
    fresh.push_back(e);
  }
  pool.swap(fresh);
  return pool;
}

const RmFolderBackend::Entry* RmFolderBackend::find(int section, uint64_t id) {
  for (const auto& e : m_pool[section])
    if (e.info.id == id) return &e;
  return nullptr;
}

// ---------------------------------------------------------------- RmBackend

std::vector<RmElementInfo> RmFolderBackend::List(int section) {
  std::lock_guard<std::mutex> g(m_mx);
  std::vector<RmElementInfo> v;
  auto& told = m_told[section];
  told.clear();
  for (const auto& e : scan(section)) {
    v.push_back(e.info);
    told[e.info.id] = e.info.hash;
  }
  return v;
}

std::vector<RmBackend::Change> RmFolderBackend::Changes() {
  std::lock_guard<std::mutex> g(m_mx);
  std::vector<Change> out;
  for (auto& kv : m_told) {   // only sections RM has listed
    std::map<uint64_t, std::string> now;
    for (const auto& e : scan(kv.first)) now[e.info.id] = e.info.hash;
    for (const auto& n : now) {
      auto it = kv.second.find(n.first);
      if (it == kv.second.end() || it->second != n.second) out.push_back({kv.first, n.first, n.second, false});
    }
    for (const auto& o : kv.second)
      if (!now.count(o.first)) out.push_back({kv.first, o.first, std::string(), true});
    kv.second.swap(now);
  }
  // performances: RM has no message for a new order (it reads the map only when it connects), but a changed
  // performance or slot is announced like a rig. An emptied slot is reported with RM's empty-track hash; RM
  // then asks [13, trackId] and gets empty bytes (connectivity receiveAddedOrChangedNotification 0x1445c).
  if ((!m_toldPerf.empty() || !m_toldSlot.empty()) && !m_folder.empty()) {
    PerfBank& b = bank();
    if (m_bankKey != m_perfCheckedKey && b.Available()) {
      m_perfCheckedKey = m_bankKey;
      for (int id = 1; id <= PerfBank::kCount; ++id) {
        const auto& p = b.Get(id);
        auto told = m_toldPerf.find((uint64_t)id);
        const std::string h = p.meta.empty() ? std::string(kRmEmptyTrackHash) : RmHash(p.meta);
        if (told != m_toldPerf.end() && told->second != h) {
          out.push_back({kSecPerformances, (uint64_t)id, h, false});
          told->second = h;
        }
        for (int sl = 0; sl < PerfBank::kSlots; ++sl) {
          const uint64_t tid = (uint64_t)PerfBank::TrackId(id, sl);
          auto ts = m_toldSlot.find(tid);
          if (ts == m_toldSlot.end()) continue;
          const auto& t = p.slots[(size_t)sl];
          const std::string th = t.empty() ? std::string(kRmEmptyTrackHash) : RmHash(t);
          if (ts->second != th) {
            out.push_back({kSecPerfSlots, tid, th, false});
            ts->second = th;
          }
        }
      }
    }
  }
  return out;
}

bool RmFolderBackend::Get(int section, uint64_t id, std::vector<uint8_t>& track) {
  std::lock_guard<std::mutex> g(m_mx);
  if (!find(section, id)) scan(section);
  const Entry* e = find(section, id);
  std::vector<uint8_t> bytes;
  return e && readFile(e->path, bytes) && TrackFromRigFile(bytes, track);
}

bool RmFolderBackend::Put(int section, uint64_t id, const std::vector<uint8_t>& track, RmElementInfo& stored) {
  std::lock_guard<std::mutex> g(m_mx);
  const std::string dir = dirFor(section);
  if (dir.empty() || track.empty()) return false;
  if (section == kSecSnapshots) mkdir(dir.c_str(), 0755);
  const std::vector<uint8_t> file = RigFileFromTrack(track);
  KiprRig rig;
  std::string err, name;
  if (!ParseKipr(file, rig, err)) return false;   // not a rig: do not write it into the pool
  auto s = rig.strings.find(1);
  if (s != rig.strings.end()) name = s->second;
  scan(section);
  if (id == 0) {
    // RM sets no "request in flight" mark for a store (scheduleNextTask's AddElement lambda, 0x28acc),
    // so if it ever sent the same new rig twice, the second must not become "Name 2.kipr": a rig with
    // the same content already in the pool is that rig.
    const std::string h = RmHash(track);
    for (const auto& e : m_pool[section])
      if (e.info.hash == h) {
        stored = e.info;
        m_told[section][stored.id] = stored.hash;
        return true;
      }
  }
  std::string path;
  if (const Entry* e = id ? find(section, id) : nullptr) {
    // Replace: the file keeps its name (and so its id); the previous version goes to <folder>/Trash,
    // the way the panel's STORE (Replace) keeps it.
    path = e->path;
    const std::string trash = m_folder + "/Trash";
    mkdir(trash.c_str(), 0755);
    std::string stem = baseName(path);
    const std::string ext = stem.size() > 5 ? stem.substr(stem.size() - 5) : std::string(".kipr");
    stem = stem.substr(0, stem.size() - ext.size());
    rename(path.c_str(), uniquePath(trash, stem + " " + timestamp(time(nullptr), "%Y-%m-%d %H-%M-%S"), ext).c_str());
  } else {
    path = uniquePath(dir, safeStem(name), ".kipr");   // never over an existing file
  }
  if (!writeFile(path, file)) return false;
  m_cache.erase(path);
  for (const auto& e : scan(section))
    if (e.path == path) stored = e.info;
  if (stored.id) m_told[section][stored.id] = stored.hash;   // RM hears it in the store answer
  Request r{Request::Kind::FolderChanged};
  r.path = path;
  m_requests.push_back(r);
  return stored.id != 0;
}

bool RmFolderBackend::Delete(int section, uint64_t id) {
  std::lock_guard<std::mutex> g(m_mx);
  scan(section);
  const Entry* e = find(section, id);
  if (!e) return false;
  const std::string trash = m_folder + "/Trash";
  mkdir(trash.c_str(), 0755);
  std::string stem = baseName(e->path);
  const std::string ext = stem.size() > 5 ? stem.substr(stem.size() - 5) : std::string(".kipr");
  stem = stem.substr(0, stem.size() - ext.size());
  const std::string path = e->path;
  if (rename(path.c_str(), uniquePath(trash, stem, ext).c_str()) != 0) return false;
  m_cache.erase(path);
  m_told[section].erase(id);   // RM hears it in the delete answer
  scan(section);
  Request r{Request::Kind::FolderChanged};
  r.path = path;
  m_requests.push_back(r);
  return true;
}

bool RmFolderBackend::Load(int section, uint64_t id) {
  std::lock_guard<std::mutex> g(m_mx);
  if (!find(section, id)) scan(section);
  const Entry* e = find(section, id);
  if (!e) return false;
  Request r{Request::Kind::LoadRig};
  r.path = e->path;
  m_requests.push_back(r);
  m_current = e->path;
  return true;
}

bool RmFolderBackend::LoadTrack(int section, const std::vector<uint8_t>& track) {
  std::lock_guard<std::mutex> g(m_mx);
  if (section != kSecRigs || track.empty()) return false;
  Request r{Request::Kind::LoadTrack};
  r.track = track;
  m_requests.push_back(r);
  return true;
}

bool RmFolderBackend::namedTrack(const std::string& list, const std::string& name, std::vector<uint8_t>& t) const {
  t.clear();
  if (list == "init" && name == "rig") {
    // The firmware's init rig (the update's F/init.kipr): what RM starts a new rig from.
    std::vector<uint8_t> bytes;
    return !m_fwDir.empty() && readFile(m_fwDir + "/F/init.kipr", bytes) && TrackFromRigFile(bytes, t);
  }
  if (list == "edit" && name == "globals") {
    // RM reads the device and owner names from here: sval(200000 / 200001, data) of edit/globals
    // (PresetManagement::getDeviceName / getOwnerName, connectivity 0x15ce0 / 0x15eb8).
    addExtString(t, 200000, m_device);
    addExtString(t, 200001, m_owner);
    return true;
  }
  return false;
}

std::vector<std::pair<std::string, std::string>> RmFolderBackend::NamedList(const std::string& list) {
  std::lock_guard<std::mutex> g(m_mx);
  std::vector<std::pair<std::string, std::string>> v;
  std::vector<uint8_t> t;
  const char* names[] = {"rig", "globals"};
  for (const char* n : names)
    if (namedTrack(list, n, t)) v.emplace_back(n, RmHash(t));
  return v;
}

bool RmFolderBackend::GetNamed(const std::string& list, const std::string& name, std::vector<uint8_t>& track) {
  std::lock_guard<std::mutex> g(m_mx);
  return namedTrack(list, name, track);
}

bool RmFolderBackend::GetParam(int nrpn, int& value) {
  std::lock_guard<std::mutex> g(m_mx);
  auto it = m_params.find(nrpn);
  if (it == m_params.end()) return false;
  value = it->second;
  return true;
}

bool RmFolderBackend::GetString(int id, std::string& value) {
  std::lock_guard<std::mutex> g(m_mx);
  if (id == 200000) { value = m_device; return true; }
  if (id == 200001) { value = m_owner; return true; }
  auto it = m_strings.find(id);
  if (it == m_strings.end()) return false;
  value = it->second;
  return true;
}

// ---------------------------------------------------------------- MIDI assignments

std::vector<uint64_t> RmFolderBackend::MidiAssignments() {
  // The folder's assignment file names rigs by file name; RM gets their ids. Without the file the plugin
  // falls back to "program n -> n-th rig in browse order" (MidiAssign.h) -- that is not reported: RM shows
  // (and backs up) only real assignments.
  std::lock_guard<std::mutex> g(m_mx);
  std::vector<uint64_t> ids(128, 0);
  kernamp::MidiAssignments a;
  if (m_folder.empty() || !LoadMidiAssignments(m_folder, a)) return ids;
  const auto& pool = scan(kSecRigs);
  for (size_t k = 0; k < 128; ++k) {
    if (a.rig[k].empty()) continue;
    for (const auto& e : pool)
      if (baseName(e.path) == a.rig[k]) { ids[k] = e.info.id; break; }
  }
  return ids;
}

// ---------------------------------------------------------------- backup restore

namespace {

bool putFile(const fs::path& p, const std::vector<uint8_t>& d) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  f.write((const char*)d.data(), (std::streamsize)d.size());
  return (bool)f;
}

// a new file in `dir` named after `stem` (never over an existing one)
fs::path freshFile(const fs::path& dir, const std::string& stem, const std::string& ext) {
  std::error_code ec;
  fs::path p = dir / fs::u8path(stem + ext);
  for (int k = 2; fs::exists(p, ec) && k < 100000; ++k) p = dir / fs::u8path(stem + " " + std::to_string(k) + ext);
  return p;
}

std::string rigNameOf(const std::vector<uint8_t>& track) {
  KiprRig rig;
  std::string err;
  ParseKipr(RigFileFromTrack(track), rig, err);
  auto s = rig.strings.find(1);
  return s == rig.strings.end() ? std::string() : s->second;
}

}  // namespace

bool RmFolderBackend::RestoreBackup(const std::string& name, const std::vector<uint8_t>& data, std::string& where) {
  std::unique_lock<std::mutex> lk(m_mx);
  const std::string folder = m_folder;
  lk.unlock();   // a restore of a few hundred rigs takes a while: RmLink::Idle (UI thread) must not wait for it
  where.clear();
  if (folder.empty()) { where = "no rig folder"; return false; }
  if (data.empty()) { where = "empty file"; return false; }
  // What it is comes from the bytes, never from RM's name ("Backup.<ext>" -- logged only).
  const bool sqlite = data.size() >= 100 && memcmp(data.data(), "SQLite format 3", 16) == 0;
  const bool tar = data.size() >= 512 && memcmp(&data[257], "ustar", 5) == 0;
  if (!sqlite && !tar) {
    // Anything else is not a backup -- e.g. a firmware image picked in RM's restore dialog. Not written
    // anywhere: the device never keeps a firmware upload (owner, 2026-11-19).
    where = "not a backup (neither a database nor a tar archive), not kept";
    return false;
  }
  std::error_code ec;
  fs::path dir;
  {
    const std::string base = "Restored Backup " + timestamp(time(nullptr), "%Y-%m-%d %H-%M-%S");
    for (int k = 1; k < 1000; ++k) {
      dir = fs::u8path(folder) / fs::u8path(k == 1 ? base : base + " " + std::to_string(k));
      if (fs::create_directory(dir, ec)) break;   // false if it exists: try the next name
      dir.clear();
      if (ec) break;
    }
  }
  if (dir.empty()) { where = "cannot create a folder in " + folder; return false; }
  const fs::path raw = dir / (sqlite ? "Backup.db" : "Backup.tar");
  if (!putFile(raw, data)) { where = "cannot write " + raw.u8string(); return false; }
  int rigs = 0, snaps = 0, perfs = 0, midi = 0;
  if (sqlite) {
    MiniSqlite db;
    std::string err;
    if (db.open(raw.u8string(), err)) {
      // Two layouts can arrive: the device backup RM's "Backup PROFILER" writes (DeviceBase::createBackup:
      // the factory.db tables, rigs(id, fdate, sdate, data), perfs(id, perfdata)) and RM's sync / autobackup
      // databases (rigs(id, foreign_id, state, hash, name, sdate, data), perfs(id, name, sdate, hash, state,
      // perfdata)). The track is the LAST column in both, so that is where it is taken from.
      auto lastBlob = [](const std::vector<SqlValue>& c) -> const std::vector<uint8_t>* {
        return !c.empty() && c.back().type == SqlValue::Blob && !c.back().b.empty() ? &c.back().b : nullptr;
      };
      std::map<int64_t, std::string> rigFile;
      auto rigTable = [&](const char* table, const fs::path& to, int& count, bool remember) {
        db.scan(table, [&](int64_t id, const std::vector<SqlValue>& c) {
          const std::vector<uint8_t>* track = lastBlob(c);
          if (!track) return;
          const std::string nm = rigNameOf(*track);
          if (nm.empty()) return;   // not a rig
          fs::create_directories(to, ec);
          const fs::path p = freshFile(to, safeStem(nm), ".kipr");
          if (!putFile(p, RigFileFromTrack(*track))) return;
          if (remember) rigFile[id] = p.filename().u8string();
          ++count;
        });
      };
      rigTable("rigs", dir, rigs, true);
      rigTable("snapshots", dir / "Snapshots", snaps, false);   // device backup layout
      rigTable("snap", dir / "Snapshots", snaps, false);        // sync layout
      // midi(id = program 1..128, rig_id)
      kernamp::MidiAssignments ma;
      db.scan("midi", [&](int64_t id, const std::vector<SqlValue>& c) {
        if (id < 1 || id > 128 || c.size() < 2 || c[1].type != SqlValue::Int) return;
        auto f = rigFile.find(c[1].i);
        if (f != rigFile.end()) { ma.rig[(size_t)id - 1] = f->second; ++midi; }
      });
      if (midi) SaveMidiAssignments(dir.u8string(), ma, err);
      // performances: perfs(id, perfdata), perfslots(id, perfid, slot, trackid), perftracks(id, track),
      // perflist(id, perfid) -> <new folder>/Performances (PerfBank's overlay layout)
      std::map<int64_t, std::vector<uint8_t>> tracks;
      db.scan("perftracks", [&](int64_t id, const std::vector<SqlValue>& c) {
        if (c.size() >= 2 && c[1].type == SqlValue::Blob) tracks[id] = c[1].b;
      });
      std::map<int, PerfBank::Perf> ps;
      db.scan("perfs", [&](int64_t id, const std::vector<SqlValue>& c) {
        if (id >= 1 && id <= PerfBank::kCount && lastBlob(c)) ps[(int)id].meta = *lastBlob(c);
      });
      db.scan("perfslots", [&](int64_t, const std::vector<SqlValue>& c) {
        if (c.size() < 4 || c[1].type != SqlValue::Int || c[2].type != SqlValue::Int || c[3].type != SqlValue::Int) return;
        if (c[1].i < 1 || c[1].i > PerfBank::kCount || c[2].i < 0 || c[2].i >= PerfBank::kSlots) return;
        auto t = tracks.find(c[3].i);
        if (t != tracks.end()) ps[(int)c[1].i].slots[(size_t)c[2].i] = t->second;
      });
      std::vector<int> order;
      db.scan("perflist", [&](int64_t, const std::vector<SqlValue>& c) {
        if (c.size() >= 2 && c[1].type == SqlValue::Int) order.push_back((int)c[1].i);
      });
      PerfBank bank;
      bank.Load(std::string(), dir.u8string());   // an empty bank writing into the new folder
      for (const auto& kv : ps) {
        bool any = !kv.second.meta.empty();
        for (const auto& s : kv.second.slots) any = any || !s.empty();
        if (any && bank.SetPerf(kv.first, kv.second, err)) ++perfs;
      }
      if (perfs) bank.SetOrder(order, err);   // kept only if it is a permutation of 1..125
    } else {
      where = "kept " + raw.u8string() + " (not readable as a database: " + err + ")";
    }
  } else if (tar) {
    // ustar: 512-byte headers (name 0..99, size octal 124..135, type 156), data padded to 512
    size_t i = 0;
    while (i + 512 <= data.size() && data[i]) {
      std::string nm((const char*)&data[i], strnlen((const char*)&data[i], 100));
      size_t size = 0;
      for (size_t k = 124; k < 136 && data[i + k] >= '0' && data[i + k] <= '7'; ++k) size = size * 8 + (size_t)(data[i + k] - '0');
      const char type = (char)data[i + 156];
      const size_t at = i + 512;
      if (at + size > data.size()) break;
      const size_t slash = nm.find_last_of('/');
      const std::string file = slash == std::string::npos ? nm : nm.substr(slash + 1);   // never a path
      if ((type == '0' || type == 0) && isRigFile(file)) {
        const std::vector<uint8_t> body(data.begin() + (long)at, data.begin() + (long)(at + size));
        std::vector<uint8_t> track;
        if (TrackFromRigFile(body, track)) {
          const std::string ext = file.substr(file.size() - 5);
          if (putFile(freshFile(dir, safeStem(file.substr(0, file.size() - 5)), ext), body)) ++rigs;
        }
      }
      i = at + (size + 511) / 512 * 512;
    }
  }
  const std::string summary = std::to_string(rigs) + " rigs, " + std::to_string(snaps) + " snapshots, " +
                              std::to_string(perfs) + " performances, " + std::to_string(midi) + " MIDI assignments";
  if (where.empty()) where = dir.u8string() + " (" + summary + ")";
  Request r{Request::Kind::Restored};
  r.path = where + " [RM: " + name + "]";
  lk.lock();
  m_requests.push_back(r);
  return true;
}

// ---------------------------------------------------------------- performances

PerfBank& RmFolderBackend::bank() {
  // Reloaded when the folder, the firmware dir or the overlay changed (the overlay stamp also catches what
  // this backend wrote itself -- harmless, the reload reads the same data back).
  const std::string key = m_folder + "\n" + m_fwDir + "\n" + PerfBank::OverlayStamp(m_folder);
  if (key != m_bankKey) {
    m_bank.Load(m_fwDir, m_folder);
    m_bankKey = key;
  }
  return m_bank;
}

void RmFolderBackend::perfChanged(const std::string& what) {
  m_bankKey.clear();   // reload on next use
  Request r{Request::Kind::PerfChanged};
  r.path = what;
  m_requests.push_back(r);
}

std::vector<int> RmFolderBackend::PerfMap() {
  std::lock_guard<std::mutex> g(m_mx);
  if (m_folder.empty()) return {};
  PerfBank& b = bank();
  return b.Available() ? b.Order() : std::vector<int>();
}

std::vector<RmElementInfo> RmFolderBackend::PerfList() {
  std::lock_guard<std::mutex> g(m_mx);
  std::vector<RmElementInfo> v;
  if (m_folder.empty() || !bank().Available()) return v;
  for (int id = 1; id <= PerfBank::kCount; ++id) {
    const auto& p = m_bank.Get(id);
    RmElementInfo e;
    e.id = (uint64_t)id;
    // the names RM shows and the hash it compares with its own hex(sha1(perfdata)) ("update perfs set
    // name=sval(16384,?2),sdate=sval(16406,?2),...,hash=hex(sha1(?2))", Performances, 2026-11-19)
    e.name = PerfBank::MetaString(p.meta, 16384);
    e.date = PerfBank::MetaString(p.meta, 16406);
    e.hash = p.meta.empty() ? std::string(kRmEmptyTrackHash) : RmHash(p.meta);
    m_toldPerf[e.id] = e.hash;
    v.push_back(e);
  }
  return v;
}

std::vector<RmPerfSlotInfo> RmFolderBackend::PerfSlots() {
  std::lock_guard<std::mutex> g(m_mx);
  std::vector<RmPerfSlotInfo> v;
  if (m_folder.empty() || !bank().Available()) return v;
  for (int id = 1; id <= PerfBank::kCount; ++id)
    for (int s = 0; s < PerfBank::kSlots; ++s) {
      const auto& t = m_bank.Get(id).slots[(size_t)s];
      v.push_back({(uint64_t)id, s, PerfBank::TrackId(id, s), t.empty() ? std::string(kRmEmptyTrackHash) : RmHash(t)});
      m_toldSlot[(uint64_t)PerfBank::TrackId(id, s)] = v.back().hash;
    }
  m_perfCheckedKey = m_bankKey;
  return v;
}

bool RmFolderBackend::GetPerf(uint64_t id, std::vector<uint8_t>& meta) {
  std::lock_guard<std::mutex> g(m_mx);
  if (m_folder.empty() || id < 1 || id > (uint64_t)PerfBank::kCount) return false;
  meta = bank().Get((int)id).meta;
  return true;
}

bool RmFolderBackend::GetPerfSlot(uint64_t trackId, std::vector<uint8_t>& track) {
  std::lock_guard<std::mutex> g(m_mx);
  int id, slot;
  if (m_folder.empty() || trackId > (uint64_t)(PerfBank::kCount * PerfBank::kSlots) ||
      !PerfBank::FromTrackId((int)trackId, id, slot))
    return false;
  track = bank().Get(id).slots[(size_t)slot];
  return true;
}

bool RmFolderBackend::PutPerf(uint64_t id, const std::vector<uint8_t>& meta) {
  std::lock_guard<std::mutex> g(m_mx);
  std::string err;
  if (m_folder.empty() || id < 1 || id > (uint64_t)PerfBank::kCount) return false;
  if (!bank().SetMeta((int)id, meta, err)) return false;
  m_toldPerf[id] = meta.empty() ? std::string(kRmEmptyTrackHash) : RmHash(meta);   // RM has it: no echo
  perfChanged("performance " + std::to_string(id));
  return true;
}

bool RmFolderBackend::PutPerfSlot(uint64_t trackId, const std::vector<uint8_t>& track) {
  std::lock_guard<std::mutex> g(m_mx);
  std::string err;
  int id, slot;
  if (m_folder.empty() || trackId > (uint64_t)(PerfBank::kCount * PerfBank::kSlots) ||
      !PerfBank::FromTrackId((int)trackId, id, slot))
    return false;
  if (!track.empty()) {   // a slot rig must be a rig (what RM stores is a KTrk body, as for rigs)
    KiprRig rig;
    if (!ParseKipr(RigFileFromTrack(track), rig, err)) return false;
  }
  if (!bank().SetSlot((int)trackId, track, err)) return false;
  m_toldSlot[trackId] = track.empty() ? std::string(kRmEmptyTrackHash) : RmHash(track);   // RM has it: no echo
  perfChanged("performance " + std::to_string(id) + " slot " + std::to_string(slot + 1));
  return true;
}

bool RmFolderBackend::SetPerfMap(const std::vector<int>& ids) {
  std::lock_guard<std::mutex> g(m_mx);
  std::string err;
  if (m_folder.empty() || !bank().SetOrder(ids, err)) return false;
  perfChanged("performance order");
  return true;
}

bool RmFolderBackend::LoadPerf(uint64_t id, int slot) {
  // The panel's PerformanceLibrary lists the same bank in the same order first, so the position in the
  // map is the index RackEngine's "perf:<index>/<slot>" paths use.
  std::lock_guard<std::mutex> g(m_mx);
  if (m_folder.empty() || id < 1 || id > (uint64_t)PerfBank::kCount || slot < 0 || slot >= PerfBank::kSlots) return false;
  PerfBank& b = bank();
  if (!b.Available() || b.Get((int)id).slots[(size_t)slot].empty()) return false;   // an empty slot: nothing to play
  const auto& order = b.Order();
  const auto it = std::find(order.begin(), order.end(), (int)id);
  if (it == order.end()) return false;
  Request r{Request::Kind::LoadRig};
  r.path = "perf:" + std::to_string(it - order.begin()) + "/" + std::to_string(slot);
  m_requests.push_back(r);
  return true;
}

void RmFolderBackend::SetString(int id, const std::string& value) {
  std::lock_guard<std::mutex> g(m_mx);
  m_strings[id] = value;
  Request r{Request::Kind::String};
  r.id = id;
  r.text = value;
  m_requests.push_back(r);
}

}}  // namespace kernamp::rmnet
