// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// rm_net_test: the Rig Manager network device (net/) without Rig Manager and without any Kemper data.
//   1. CBOR: integer widths (RM's 'u' = 0x1b), streaming decode of split items
//   2. discovery: RM's recorded POLL is recognised; our reply parses as a tag stream with RM's tags
//   3. RmSession: GateKeeper, cipher setup, and the protocol3 bytes Rig Manager 4.3.13 sent on
//      2026-11-19 (research/rm_net/capture_2026-11-19_first_sync.txt), fed in the fragments it arrived in
//   4. RM's sync requests, answered with what RM's parser checks (connectivity checkFormat strings)
//   5. RmServer over loopback TCP (ephemeral port, no discovery): a client does what RM does
//   6. RmFolderBackend over a temporary rig folder: list, get, store (new and replace), delete, load
//   7. performances (2026-11-19): the session's answers against RM's own format strings (rmFormat), and
//      RmFolderBackend's bank over a temporary folder (RM's stores land in <folder>/Performances)
// The rigs and performances used here are synthetic (name / date string events), not Kemper data.
// Optional arguments: an unpacked update (fw dir with F/factory.db) -- then the factory bank is read and
// factory.db (the device's backup layout) restored too; then a COPY of one of RM's sync / autobackup
// databases, restored as RM's "Restore backup" would upload it.
#include "net/RmSocketApi.h"   // first: winsock2.h before any windows.h
#include "net/RmCbor.h"
#include "net/RmFolderBackend.h"
#include "net/RmServer.h"
#include "net/RmSession.h"
#include "net/Sha1.h"
#include "panel/MidiAssign.h"
#include "panel/PerfBank.h"
#include "panel/Performances.h"

#include "net/RmPortable.h"    // dirent / mkdir on Windows
#include "rm_test_compat.h"   // mkdtemp / utimensat on Windows

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

using namespace kernamp::rmnet;
using kernamp::PerfBank;
using kernamp::PerformanceLibrary;

static int g_fail = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } \
  } while (0)

// RigForProgram joins with the native separator, as the plugin's rig list does ('\\' on Windows)
static bool samePath(std::string a, std::string b) {
  std::replace(a.begin(), a.end(), '\\', '/');
  std::replace(b.begin(), b.end(), '\\', '/');
  return a == b;
}

static std::vector<uint8_t> hex(const char* s) {
  std::vector<uint8_t> v;
  while (*s) {
    while (*s == ' ') ++s;
    if (!s[0] || !s[1]) break;
    unsigned b;
    sscanf(s, "%2x", &b);
    v.push_back((uint8_t)b);
    s += 2;
  }
  return v;
}

// A synthetic rig track: string 1 (name) and string 3 (date) as Kemper string events (function 03).
static std::vector<uint8_t> fakeTrack(const std::string& name) {
  std::vector<uint8_t> t;
  auto str = [&](int id, const std::string& s) {
    std::vector<uint8_t> p = {0x00, 0x20, 0x33, 0x00, 0x00, 0x03, 0x00, (uint8_t)(id >> 7), (uint8_t)(id & 0x7f)};
    p.insert(p.end(), s.begin(), s.end());
    p.push_back(0);
    p.push_back(0xf7);
    t.push_back(0);
    t.push_back(0xf0);
    t.push_back((uint8_t)p.size());
    t.insert(t.end(), p.begin(), p.end());
  };
  str(1, name);
  str(3, "2026-11-19 12:00:00");
  // one parameter block (function 02): unit 1280, two values -- real rigs always carry these
  const std::vector<uint8_t> blk = {0x00, 0x20, 0x33, 0x00, 0x00, 0x02, 0x00, 0x0a, 0x00, 0x40, 0x00, 0x20, 0x00, 0xf7};
  t.push_back(0);
  t.push_back(0xf0);
  t.push_back((uint8_t)blk.size());
  t.insert(t.end(), blk.begin(), blk.end());
  return t;
}

// RM's requests from the 2026-11-19 capture (after the 8 zero bytes), in the fragments they arrived in
static const char* kCapture[] = {
    "c1 83 01 19 42 03 00 c1 83 01 19 42 01 00 c1 83 01 19 42 00 01 c1",
    "88 02 1a 00 01 90 00 13 0b 19 07 ea 0b 18 39 18 2d",
    "c1 82 06 4c 00 20 33 02 7f 47 00 00 00 0c 1a 41 c1 82 06 49 00 20 33 02 7f 41 00 7f 7d c1 82 06 49 00 20 33 "
    "02 7f 41 00 7f 7e",
    "c1 83 04 19 3f fc 78 1f 53 79 6e 63 69 6e 67 20 69 6e 69 74 69 61 6c 20 69 6e 66 6f 72 6d 61 74 69 6f 6e 20 "
    "31 2f 33 c1 83 04 19 3f fd 67 53 79 6e 63 69 6e 67",
    "c3 82 06 64 69 6e 69 74",
};

struct TestBackend : RmBackend {
  std::map<int, int> params{{16381, 2}, {16382, 3}};
  std::vector<std::pair<int, int>> writes;
  std::vector<std::string> strings;
  std::vector<uint8_t> rig = fakeTrack("Test Rig");
  uint64_t loaded = 0;
  std::vector<RmElementInfo> List(int section) override {
    if (section != kSecRigs) return {};
    return {RmElementInfo{7, "Test Rig", "2026-11-19 12:00:00", RmHash(rig)}};
  }
  bool Get(int section, uint64_t id, std::vector<uint8_t>& t) override {
    if (section != kSecRigs || id != 7) return false;
    t = rig;
    return true;
  }
  bool Put(int, uint64_t id, const std::vector<uint8_t>& t, RmElementInfo& st) override {
    st.id = id ? id : 8;
    st.hash = RmHash(t);
    return true;
  }
  bool Delete(int, uint64_t id) override { return id == 7; }
  bool Load(int, uint64_t id) override { loaded = id; return id == 7; }
  std::vector<std::pair<int, size_t>> previews;   // LoadTrack: section, track size
  bool LoadTrack(int section, const std::vector<uint8_t>& t) override { previews.push_back({section, t.size()}); return true; }
  std::vector<std::pair<std::string, std::string>> NamedList(const std::string& l) override {
    if (l == "edit") return {{"globals", RmHash(rig)}};
    return {};
  }
  bool GetNamed(const std::string& l, const std::string& n, std::vector<uint8_t>& t) override {
    if (l != "edit" || n != "globals") return false;
    t = rig;
    return true;
  }
  bool GetParam(int nrpn, int& v) override {
    auto it = params.find(nrpn);
    if (it == params.end()) return false;
    v = it->second;
    return true;
  }
  bool GetString(int id, std::string& v) override {
    if (id == 200001) { v = "Owner"; return true; }
    return false;
  }
  void SetParam(int nrpn, int v) override { writes.emplace_back(nrpn, v); }
  void SetString(int id, const std::string& s) override { strings.push_back(std::to_string(id) + "=" + s); }
};

// Rig Manager's Profiler::checkFormat (connectivity 0x8df0) for the messages it receives: one letter per
// item, the whole array must match. i = int that RM decodes as variant 1 (any short form), u = variant 2
// (only the 8-byte form 0x1b), s = text, x = bytes, a = array, b = bool.
static bool rmFormat(const CborValue& arr, const char* f) {
  if (!arr.isArray() || arr.a.size() != strlen(f)) return false;
  for (size_t k = 0; f[k]; ++k) {
    const CborValue& v = arr.a[k];
    switch (f[k]) {
      case 'i': if (!v.isInt() || v.wide) return false; break;
      case 'u': if (!v.isInt() || !v.wide) return false; break;
      case 's': if (!v.isText()) return false; break;
      case 'x': if (!v.isBytes()) return false; break;
      case 'a': if (!v.isArray()) return false; break;
      case 'b': if (!v.isBool()) return false; break;
      default: return false;
    }
  }
  return true;
}

// all complete CBOR items in `b`
static std::vector<CborValue> items(const std::vector<uint8_t>& b) {
  std::vector<CborValue> v;
  size_t pos = 0;
  while (pos < b.size()) {
    CborValue x;
    const long r = CborDecode(b.data() + pos, b.size() - pos, x);
    if (r <= 0) break;
    pos += (size_t)r;
    v.push_back(x);
  }
  return v;
}

static void testCbor() {
  CborWriter w;
  w.Tag(3).Array(4).Int(0x43).Int(1).UInt64(7).Bytes(std::vector<uint8_t>{1, 2, 3});
  CHECK(w.Data() == hex("c3 84 18 43 01 1b 00 00 00 00 00 00 00 07 43 01 02 03"));
  CborValue v;
  CHECK(CborDecode(w.Data().data(), 5, v) == 0);   // truncated: wait for more
  CHECK(CborDecode(w.Data().data(), w.Data().size(), v) == (long)w.Data().size());
  CHECK(v.isTag() && v.i == 3 && v.a[0].a[2].wide && v.a[0].a[2].i == 7 && !v.a[0].a[1].wide);
  CHECK(CborDecode(hex("bf").data(), 1, v) < 0);    // maps / indefinite: malformed for protocol3
  CborWriter n;
  n.Int(-3).Int(16899).Int(102400).Text("ab");
  CHECK(n.Data() == hex("22 19 42 03 1a 00 01 90 00 62 61 62"));
  // Rig Manager's hash: SHA-1 words little-endian (Sha1.h); SHA1("abc") = a9993e36 4706816a ...
  const uint8_t abc[] = {'a', 'b', 'c'};
  CHECK(Sha1Hex(abc, 3) == "a9993e364706816aba3e25717850c26c9cd0d89d");
  CHECK(RmHash(abc, 3) == "363E99A96A81064771253EBA6CC250789DD8D09C");
}

static void testDiscovery() {
  // RM's POLL as captured (feasibility 9)
  const std::vector<uint8_t> poll = hex("44 53 43 56 16 4d 41 43 23 30 30 3a 30 30 3a 30 30 3a 30 30 3a 30 30 3a 30 30 07 "
                                        "50 4f 4c 4c 3a 29 00");
  CHECK(IsDiscoveryPoll(poll.data(), poll.size()));
  RmIdentity id;
  std::map<std::string, std::string> ver = {{"Rig Manager GUID", "{MGR}"}, {"Definition GUID", "{DEF}"},
                                            {"iOS Compatibility GUID", "{MOB}"}, {"Version.Number", "14.2.1"}};
  std::string err;
  CHECK(MakeIdentity("MK1", ver, id, err));
  CHECK(id.type == "1" && id.serial == "KRDiUWFA8jz" && id.vstr == "Release: 14.2.1.67566" && id.swvs == "67566");
  CHECK(MakeIdentity("MK2", ver, id, err) && id.type == "6" && id.serial == "RPDiUWFA8jz");
  CHECK(!MakeIdentity("MK2", {}, id, err));
  const std::vector<uint8_t> r = BuildDiscoveryReply(id);
  CHECK(!IsDiscoveryPoll(r.data(), r.size()));
  std::map<std::string, std::string> tags;
  size_t i = 4;
  while (i < r.size() && r[i]) {
    tags[std::string((const char*)&r[i + 1], 4)] = std::string((const char*)&r[i + 5], r[i] - 5);
    i += r[i];
  }
  CHECK(i == r.size() - 1);
  CHECK(tags["TYPE"] == "6" && tags["SER#"] == "RPDiUWFA8jz" && tags["MGR#"] == "{MGR}" && tags["DEF#"] == "{DEF}");
  CHECK(tags.count("NAME") && tags.count("VSTR") && tags.count("MAC#"));
  CHECK(tags["MGR2"] == "{MOB}" && tags["APPR"] == "PROFILINGAMP" && tags["SYNL"] == "1");   // for the tablet Rig Manager
  CHECK(r.size() <= 512);   // the device's own packet buffer
}

static void testSession() {
  TestBackend be;
  std::vector<std::string> log;
  RmSession s(be, [&](const std::string& l) { log.push_back(l); });
  const std::vector<uint8_t> hello = s.Start();
  const std::string h(hello.begin(), hello.end());
  CHECK(h == std::string(RmSession::kConnectivityGuid) + "\r\n" + RmSession::kProfilerGuid + "\r\n.\r\n");
  std::vector<uint8_t> out;
  const std::string sel = std::string(RmSession::kConnectivityGuid) + "\r\n";
  CHECK(s.OnBytes((const uint8_t*)sel.data(), 10, out) && out.empty());   // split line
  CHECK(s.OnBytes((const uint8_t*)sel.data() + 10, sel.size() - 10, out));
  CHECK(std::string(out.begin(), out.end()) == "+" + std::string(RmSession::kConnectivityGuid) + "\r\n");
  out.clear();
  const uint8_t zeros[8] = {0};
  CHECK(s.OnBytes(zeros, 5, out) && !s.InProtocol3());
  CHECK(s.OnBytes(zeros, 3, out) && s.InProtocol3());
  for (const char* frag : kCapture) {
    const std::vector<uint8_t> b = hex(frag);
    CHECK(s.OnBytes(b.data(), b.size(), out));
  }
  // MIDI3 writes: AppMode etc. as parameters, RTC as a dump; the two string displays
  CHECK(be.writes.size() >= 3 && be.writes[0] == std::make_pair(16899, 0) && be.writes[2] == std::make_pair(16896, 1));
  CHECK(be.strings.size() == 2 && be.strings[0] == "16380=Syncing initial information 1/3");
  const auto rep = items(out);
  // expected: sysex replies to 47 (owner name, function 07) and 41 x2 (function 01), then the named list
  CHECK(rep.size() == 4);
  if (rep.size() == 4) {
    CHECK(rep[0].i == 1 && rep[0].a[0].a[0].i == 6);
    const std::string& sx = rep[0].a[0].a[1].s;
    CHECK(sx.size() > 12 && (uint8_t)sx[5] == 0x07 && sx.substr(12, 5) == "Owner");
    const std::string& p1 = rep[1].a[0].a[1].s;
    CHECK(p1 == std::string("\x00\x20\x33\x00\x00\x01\x00\x7f\x7d\x00\x02", 11));
    CHECK(rep[3].i == 3 && rep[3].a[0].a.size() == 3 && rep[3].a[0].a[0].i == 0x41 && rep[3].a[0].a[1].i == 22);
    CHECK(rep[3].a[0].a[2].a.empty());   // "init": nothing in the test backend
  }
  // the tablet's Rig Manager (2026-12-28, captured): a lone c0 every 0.5 s, for minutes, also right before a message;
  // its next-rig button = controller 48
  {
    const std::vector<uint8_t> beat = hex("c0"), next = hex("c1 83 01 18 30 00"), mid = hex("c1 c0 83 01 18 31 00");
    for (int i = 0; i < 1000; ++i) CHECK(s.OnBytes(beat.data(), 1, out));
    const size_t w0 = be.writes.size();
    CHECK(s.OnBytes(next.data(), 1, out) && s.OnBytes(next.data() + 1, next.size() - 1, out));   // as it arrived: in two pieces
    CHECK(be.writes.size() == w0 + 1 && be.writes.back() == std::make_pair(48, 0));
    CHECK(s.OnBytes(beat.data(), 1, out) && s.OnBytes(mid.data(), mid.size(), out));
    CHECK(be.writes.size() == w0 + 2 && be.writes.back() == std::make_pair(49, 0) && s.InProtocol3());
  }
  // sync requests
  out.clear();
  CborWriter q;
  q.Tag(3).Array(2).Int(6).Text("edit");
  q.Tag(3).Array(2).Int(1).Int(1);
  q.Tag(3).Array(1).Int(2);
  q.Tag(3).Array(3).Int(3).Int(1).UInt64(7);
  q.Tag(3).Array(3).Int(7).Text("edit").Text("globals");
  q.Tag(3).Array(4).Int(8).Int(1).UInt64(7).Text("x");
  q.Tag(3).Array(2).Int(1).Int(23);
  CHECK(s.OnBytes(q.Data().data(), q.Data().size(), out));
  const auto r2 = items(out);
  CHECK(r2.size() == 7);
  if (r2.size() == 7) {
    const auto& nl = r2[0].a[0];   // [65, 22, [["edit","globals",hash]]]  entries "sss"
    CHECK(nl.a[2].a.size() == 1 && nl.a[2].a[0].a[0].s == "edit" && nl.a[2].a[0].a[1].s == "globals");
    const auto& sl = r2[1].a[0];   // [65, 1, [[id u, name, date, hash]]]  "usss"
    CHECK(sl.a[0].i == 0x41 && sl.a[1].i == 1 && sl.a[2].a.size() == 1);
    if (sl.a[2].a.size() == 1) {
      const auto& e = sl.a[2].a[0];
      CHECK(e.a[0].wide && e.a[0].i == 7 && e.a[1].s == "Test Rig" && e.a[3].s == RmHash(be.rig));
    }
    CHECK(r2[2].a[0].a.size() == 129 && r2[2].a[0].a[0].i == 0x42 && r2[2].a[0].a[128].wide);
    const auto& el = r2[3].a[0];   // "iiux"
    CHECK(el.a[0].i == 0x43 && !el.a[1].wide && el.a[2].wide && el.a[3].isBytes() &&
          std::vector<uint8_t>(el.a[3].s.begin(), el.a[3].s.end()) == be.rig);
    CHECK(r2[4].a[0].a[0].i == 0x46 && r2[4].a[0].a[3].isBytes());   // "issx"
    CHECK(r2[5].a[0].a[0].i == 0x62 && r2[5].a[0].a[2].wide && be.loaded == 7);   // "iiu"
    CHECK(r2[6].a[0].a[1].i == 23 && r2[6].a[0].a[2].a.empty());
  }
  // RM's goodbye
  out.clear();
  const std::vector<uint8_t> bye = hex("d7 81 00");
  CHECK(!s.OnBytes(bye.data(), bye.size(), out) && s.Closed());
}

// Performances over the session: RM's requests as Profiler::Command builds them (ids as 0x1b), the answers
// checked with RM's own format strings (receiveElementList 0x13684 / 0x138b0, receivePerformanceTrack 0x141ec)
struct PerfTestBackend : TestBackend {
  std::vector<int> map;
  std::vector<std::pair<uint64_t, size_t>> perfPuts, slotPuts;
  PerfTestBackend() { for (int k = 125; k >= 1; --k) map.push_back(k); }
  std::vector<int> PerfMap() override { return map; }
  std::vector<RmElementInfo> PerfList() override {
    return {RmElementInfo{1, "Song A", "2019-05-08 14:44:23", "AB"}, RmElementInfo{2, "", "", kRmEmptyTrackHash}};
  }
  std::vector<RmPerfSlotInfo> PerfSlots() override { return {RmPerfSlotInfo{1, 0, 1, "CD"}, RmPerfSlotInfo{1, 1, 2, kRmEmptyTrackHash}}; }
  bool GetPerf(uint64_t id, std::vector<uint8_t>& t) override { t = {1, 2, (uint8_t)id}; return id == 1; }
  bool GetPerfSlot(uint64_t id, std::vector<uint8_t>& t) override { t = rig; return id == 1; }
  bool PutPerf(uint64_t id, const std::vector<uint8_t>& t) override { perfPuts.emplace_back(id, t.size()); return true; }
  bool PutPerfSlot(uint64_t id, const std::vector<uint8_t>& t) override { slotPuts.emplace_back(id, t.size()); return true; }
  bool SetPerfMap(const std::vector<int>& ids) override { map = ids; return true; }
  bool LoadPerf(uint64_t id, int slot) override { return id == 1 && slot == 2; }
};

static void testPerfSession() {
  PerfTestBackend be;
  RmSession s(be, nullptr);
  std::vector<uint8_t> out;
  s.Start();
  const std::string sel = std::string(RmSession::kConnectivityGuid) + "\r\n";
  s.OnBytes((const uint8_t*)sel.data(), sel.size(), out);
  const uint8_t zeros[8] = {0};
  s.OnBytes(zeros, 8, out);
  out.clear();
  CborWriter q;   // the sync order RM uses: 25 (map), 23, 24, then the tracks it does not have
  q.Tag(3).Array(2).Int(1).Int(25);
  q.Tag(3).Array(2).Int(1).Int(23);
  q.Tag(3).Array(2).Int(1).Int(24);
  q.Tag(3).Array(2).Int(12).UInt64(1);
  q.Tag(3).Array(2).Int(13).UInt64(1);
  CHECK(s.OnBytes(q.Data().data(), q.Data().size(), out));
  const auto r = items(out);
  CHECK(r.size() == 5);
  if (r.size() != 5) return;
  const auto& m = r[0].a[0];
  CHECK(rmFormat(m, "iia") && m.a[0].i == 0x41 && m.a[1].i == 25 && m.a[2].a.size() == 125);
  bool shortInts = true;
  for (const auto& v : m.a[2].a) shortInts = shortInts && v.isInt() && !v.wide;
  CHECK(shortInts && m.a[2].a[0].i == 125);
  const auto& l23 = r[1].a[0];
  CHECK(rmFormat(l23, "iia") && l23.a[1].i == 23 && l23.a[2].a.size() == 2);
  for (const auto& e : l23.a[2].a) CHECK(rmFormat(e, "usss"));
  const auto& l24 = r[2].a[0];
  CHECK(rmFormat(l24, "iia") && l24.a[1].i == 24 && l24.a[2].a.size() == 2);
  for (const auto& e : l24.a[2].a) CHECK(rmFormat(e, "uiis"));
  CHECK(l24.a[2].a.size() == 2 && l24.a[2].a[1].a[3].s == kRmEmptyTrackHash);
  CHECK(r[3].i == 3 && rmFormat(r[3].a[0], "iux") && r[3].a[0].a[0].i == 0x44 && r[3].a[0].a[1].i == 1 &&
        r[3].a[0].a[2].s == std::string("\x01\x02\x01", 3));
  CHECK(rmFormat(r[4].a[0], "iux") && r[4].a[0].a[0].i == 0x45 &&
        std::vector<uint8_t>(r[4].a[0].a[2].s.begin(), r[4].a[0].a[2].s.end()) == be.rig);
  // RM stores: [4, 24, trackId, slot track], [4, 25, perfId, meta], [14, 25, map bytes] -- no answers
  out.clear();
  CborWriter st;
  st.Tag(3).Array(4).Int(4).Int(24).UInt64(7).Bytes(be.rig);
  st.Tag(3).Array(4).Int(4).Int(25).UInt64(3).Bytes(std::vector<uint8_t>{9, 9});
  std::vector<uint8_t> mb;
  for (int k = 1; k <= 125; ++k) mb.push_back((uint8_t)k);
  st.Tag(3).Array(3).Int(14).Int(25).Bytes(mb);
  CHECK(s.OnBytes(st.Data().data(), st.Data().size(), out));
  CHECK(out.empty());
  CHECK(be.slotPuts.size() == 1 && be.slotPuts[0].first == 7 && be.slotPuts[0].second == be.rig.size());
  CHECK(be.perfPuts.size() == 1 && be.perfPuts[0].first == 3 && be.perfPuts[0].second == 2);
  CHECK(be.map.size() == 125 && be.map[0] == 1 && be.map[124] == 125);
  // RM selects a performance slot: [8, 23, perfId, text, slot] (Command::LoadElement 0xded0, 5 items)
  out.clear();
  CborWriter ld;
  ld.Tag(3).Array(5).Int(8).Int(23).UInt64(1).Text("").Int(2);
  ld.Tag(3).Array(5).Int(8).Int(23).UInt64(4).Text("").Int(0);   // refused by the backend: no answer
  CHECK(s.OnBytes(ld.Data().data(), ld.Data().size(), out));
  const auto lr = items(out);
  CHECK(lr.size() == 1 && rmFormat(lr[0].a[0], "iiu") && lr[0].a[0].a[0].i == 0x62 && lr[0].a[0].a[1].i == 23 &&
        lr[0].a[0].a[2].i == 1 * 5 + 2);
  // RM plays a rig that is not on the device (its local library, Rig Exchange): [8, 1, track bytes, text] -- the
  // rig itself, to play without storing (2026-11-20; RmLink hands it to RackEngine::PreviewRig)
  out.clear();
  CborWriter pv;
  pv.Tag(3).Array(4).Int(8).Int(1).Bytes(be.rig).Text("Exchange Rig");
  CHECK(s.OnBytes(pv.Data().data(), pv.Data().size(), out));
  CHECK(be.previews.size() == 1 && be.previews[0].first == 1 && be.previews[0].second == be.rig.size());
  // ...and the folder backend turns it into a request with the rig file RackEngine loads
  {
    RmFolderBackend fb;
    CHECK(fb.LoadTrack(1, be.rig));
    const auto req = fb.TakeRequests();
    CHECK(req.size() == 1 && req[0].kind == RmFolderBackend::Request::Kind::LoadTrack && req[0].track == be.rig);
    const auto file = RigFileFromTrack(req[0].track);
    CHECK(file.size() == be.rig.size() + 22 && memcmp(file.data(), "KThd", 4) == 0 && memcmp(file.data() + 14, "KTrk", 4) == 0);
  }
}

static bool recvSome(SocketHandle fd, std::vector<uint8_t>& into, int ms) {
  if (!WaitReadable(fd, ms)) return false;
  uint8_t b[65536];
  const auto n = ::recv(fd, (char*)b, (int)sizeof b, 0);
  if (n <= 0) return false;
  into.insert(into.end(), b, b + n);
  return true;
}

static void testServer() {
  TestBackend be;
  RmServer srv;
  RmServer::Options o;
  o.port = 0;
  o.discovery = false;
  std::string err;
  CHECK(RmServer::TryClaim(&be) && RmServer::TryClaim(&be) && !RmServer::TryClaim(&srv));
  CHECK(srv.Start(o, &be, err));
  if (!srv.Running()) { fprintf(stderr, "server: %s\n", err.c_str()); ++g_fail; return; }
  const SocketHandle c = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)srv.Port());
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  CHECK(::connect(c, (sockaddr*)&a, sizeof a) == 0);
  std::vector<uint8_t> in;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (std::string(in.begin(), in.end()).find(".\r\n") == std::string::npos && std::chrono::steady_clock::now() < deadline)
    recvSome(c, in, 100);
  CHECK(std::string(in.begin(), in.end()).find(RmSession::kProfilerGuid) != std::string::npos);
  const std::string sel = std::string(RmSession::kConnectivityGuid) + "\r\n";
  ::send(c, sel.data(), (int)sel.size(), 0);
  in.clear();
  while (in.size() < sel.size() + 1 && recvSome(c, in, 1000)) {}
  CHECK(std::string(in.begin(), in.end()) == "+" + sel);
  std::vector<uint8_t> req(8, 0);
  CborWriter q;
  q.Tag(3).Array(2).Int(1).Int(1);
  req.insert(req.end(), q.Data().begin(), q.Data().end());
  ::send(c, (const char*)req.data(), (int)req.size(), 0);
  in.clear();
  std::vector<CborValue> got;
  for (int k = 0; k < 20 && got.empty(); ++k) { recvSome(c, in, 100); got = items(in); }
  CHECK(got.size() == 1 && got[0].i == 3 && got[0].a[0].a[0].i == 0x41);
  // device -> RM notification while the session is up
  for (int k = 0; k < 20 && !srv.SessionActive(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  srv.Send(RmSession::ParamMessage(1284, 9000));
  in.clear();
  got.clear();
  for (int k = 0; k < 20 && got.empty(); ++k) { recvSome(c, in, 100); got = items(in); }
  CHECK(got.size() == 1 && got[0].i == 1 && got[0].a[0].a[1].i == 1284 && got[0].a[0].a[2].i == 9000);
  const std::vector<uint8_t> bye = hex("d7 81 00");
  ::send(c, (const char*)bye.data(), (int)bye.size(), 0);
  in.clear();
  CHECK(!recvSome(c, in, 1000));   // server closes after the goodbye
  CloseSocket(c);
  // a second server on the same port must fail (one device per machine)
  RmServer second;
  RmServer::Options o2 = o;
  o2.port = srv.Port();
  CHECK(!second.Start(o2, &be, err));
  srv.Stop();
  RmServer::Release(&be);
  CHECK(RmServer::TryClaim(&srv));
  // RM Link turned on in another instance: the claim moves, the old owner's TryClaim fails and its
  // Release does not drop the new owner's claim
  RmServer::TakeClaim(&be);
  CHECK(RmServer::ClaimOwner() == &be && !RmServer::TryClaim(&srv));
  RmServer::Release(&srv);
  CHECK(RmServer::ClaimOwner() == &be);
  RmServer::Release(&be);
  CHECK(RmServer::ClaimOwner() == nullptr);
}

static bool writeBytes(const std::string& p, const std::vector<uint8_t>& d) {
  FILE* f = fopen(p.c_str(), "wb");
  if (!f) return false;
  fwrite(d.data(), 1, d.size(), f);
  fclose(f);
  return true;
}

static void testFolderBackend() {
  char tmpl[] = "/tmp/rm_net_test_XXXXXX";
  const char* dirp = mkdtemp(tmpl);
  CHECK(dirp != nullptr);
  if (!dirp) return;
  const std::string dir = dirp;
  const std::vector<uint8_t> a = fakeTrack("Alpha"), b = fakeTrack("Beta");
  CHECK(writeBytes(dir + "/Alpha.kipr", RigFileFromTrack(a)));
  CHECK(writeBytes(dir + "/notes.txt", {1, 2, 3}));
  RmFolderBackend be;
  be.SetFolder(dir);
  auto l = be.List(kSecRigs);
  CHECK(l.size() == 1 && l[0].name == "Alpha" && l[0].hash == RmHash(a) && l[0].id != 0 && l[0].date == "2026-11-19 12:00:00");
  const uint64_t idA = l.empty() ? 0 : l[0].id;
  std::vector<uint8_t> t;
  CHECK(be.Get(kSecRigs, idA, t) && t == a);
  CHECK(be.List(kSecRigs)[0].id == idA);   // stable
  RmElementInfo st;
  CHECK(be.Put(kSecRigs, 0, b, st) && st.name == "Beta" && st.id != idA && st.hash == RmHash(b));
  struct stat sb;
  CHECK(stat((dir + "/Beta.kipr").c_str(), &sb) == 0);
  std::vector<uint8_t> b2 = b;   // another rig called "Beta" (one parameter value differs)
  b2[b2.size() - 2] = 0x01;
  CHECK(be.Put(kSecRigs, 0, b2, st) && stat((dir + "/Beta 2.kipr").c_str(), &sb) == 0);   // never overwrites
  const std::vector<uint8_t> a2 = fakeTrack("Alpha v2");
  RmElementInfo st2;
  CHECK(be.Put(kSecRigs, idA, a2, st2) && st2.id == idA && st2.name == "Alpha v2");   // replace keeps the id
  CHECK(be.Get(kSecRigs, idA, t) && t == a2);
  CHECK(!be.Put(kSecRigs, 0, {1, 2, 3}, st));   // not a rig
  CHECK(be.List(kSecRigs).size() == 3);
  CHECK(be.Load(kSecRigs, idA));
  CHECK(be.Delete(kSecRigs, st.id) && be.List(kSecRigs).size() == 2);
  int loads = 0, changes = 0;
  for (const auto& r : be.TakeRequests()) {
    if (r.kind == RmFolderBackend::Request::Kind::LoadRig) { ++loads; CHECK(r.path == dir + "/Alpha.kipr"); }
    if (r.kind == RmFolderBackend::Request::Kind::FolderChanged) ++changes;
  }
  CHECK(loads == 1 && changes == 4);
  CHECK(be.IdForPath(dir + "/Alpha.kipr") == idA);
  // the same new rig stored twice is one file (RM sets no in-flight mark for stores)
  RmElementInfo dup;
  const size_t before = be.List(kSecRigs).size();
  CHECK(be.Put(kSecRigs, 0, a2, dup) && dup.id == idA && be.List(kSecRigs).size() == before);
  be.TakeRequests();
  // device-side changes RM has not heard of: a file copied in, one changed, one removed
  CHECK(be.Changes().empty());
  const std::vector<uint8_t> c = fakeTrack("Gamma");
  CHECK(writeBytes(dir + "/Gamma.kipr", RigFileFromTrack(c)));
  CHECK(writeBytes(dir + "/Alpha.kipr", RigFileFromTrack(a)));   // back to the first version
  CHECK(rename((dir + "/Beta.kipr").c_str(), (dir + "/gone.bin").c_str()) == 0);
  {
    // the rewrite may land in the same second as the old mtime: make it visibly newer
    struct timespec ts[2] = {{0, UTIME_NOW}, {time(nullptr) + 5, 0}};
    utimensat(AT_FDCWD, (dir + "/Alpha.kipr").c_str(), ts, 0);
  }
  auto ch = be.Changes();
  int added = 0, upd = 0, rem = 0;
  for (const auto& x : ch) {
    if (x.removed) ++rem;
    else if (x.id == idA) { ++upd; CHECK(x.hash == RmHash(a)); }
    else ++added;
  }
  CHECK(added == 1 && upd == 1 && rem == 1);
  CHECK(be.Changes().empty());   // told once
  be.SetNames("Dev", "Me");
  auto named = be.NamedList("edit");
  CHECK(named.size() == 1 && named[0].first == "globals");
  CHECK(be.GetNamed("edit", "globals", t) && !t.empty());
  std::string s;
  CHECK(be.GetString(200001, s) && s == "Me");
  be.SetParam(1284, 5, false);
  int v = 0;
  CHECK(be.GetParam(1284, v) && v == 5);
  const auto rq = be.TakeRequests();
  CHECK(rq.size() == 1 && rq[0].kind == RmFolderBackend::Request::Kind::Param && rq[0].id == 1284);
  if (!RemoveTree(dir)) fprintf(stderr, "could not remove %s\n", dir.c_str());
}

// A performance meta track: extended strings 16384 (name) and 16406 (date), as in factory.db perfdata
static std::vector<uint8_t> fakeMeta(const std::string& name) {
  std::vector<uint8_t> t;
  auto ext = [&](uint32_t id, const std::string& s) {
    std::vector<uint8_t> p = {0x00, 0x20, 0x33, 0x00, 0x00, 0x07, 0x00, (uint8_t)((id >> 28) & 0x0f), (uint8_t)((id >> 21) & 0x7f),
                              (uint8_t)((id >> 14) & 0x7f), (uint8_t)((id >> 7) & 0x7f), (uint8_t)(id & 0x7f)};
    p.insert(p.end(), s.begin(), s.end());
    p.push_back(0);
    p.push_back(0xf7);
    t.push_back(0);
    t.push_back(0xf0);
    t.push_back((uint8_t)p.size());
    t.insert(t.end(), p.begin(), p.end());
  };
  ext(16384, name);
  ext(16385, "Slot One");
  ext(16406, "2026-11-19 12:00:00");
  return t;
}

// RmFolderBackend's performances over a temporary rig folder: no firmware -> only what RM stores (the
// overlay); with `fwDir` (optional argument: an unpacked update with F/factory.db) the factory bank too.
static void testFolderPerformances(const char* fwDir) {
  char tmpl[] = "/tmp/rm_net_perf_XXXXXX";
  const char* dirp = mkdtemp(tmpl);
  CHECK(dirp != nullptr);
  if (!dirp) return;
  const std::string dir = dirp;
  RmFolderBackend be;
  be.SetFolder(dir);
  CHECK(be.PerfMap().empty() && be.PerfList().empty());   // no factory.db, no overlay: no performances
  // RM stores a slot rig of performance 3 (slot 2 -> track id 12) and that performance's meta track
  const std::vector<uint8_t> rig = fakeTrack("Slot Rig"), meta = fakeMeta("My Perf");
  CHECK(be.PutPerfSlot(PerfBank::TrackId(3, 1), rig));
  CHECK(PerfBank::TrackId(3, 1) == 12);
  CHECK(be.PutPerf(3, meta));
  CHECK(!be.PutPerfSlot(12, {1, 2, 3}));     // not a rig
  CHECK(!be.PutPerfSlot(626, rig));          // no such slot
  struct stat sb;
  CHECK(stat((dir + "/Performances/003.kipf").c_str(), &sb) == 0);
  const auto map = be.PerfMap();
  CHECK(map.size() == 125 && map[0] == 1 && map[124] == 125);
  const auto pl = be.PerfList();
  CHECK(pl.size() == 125);
  if (pl.size() == 125) {
    CHECK(pl[2].id == 3 && pl[2].name == "My Perf" && pl[2].date == "2026-11-19 12:00:00" && pl[2].hash == RmHash(meta));
    CHECK(pl[0].hash == kRmEmptyTrackHash && pl[0].name.empty());
  }
  const auto sl = be.PerfSlots();
  CHECK(sl.size() == 625);
  if (sl.size() == 625) {
    CHECK(sl[11].perf == 3 && sl[11].slot == 1 && sl[11].trackId == 12 && sl[11].hash == RmHash(rig));
    CHECK(sl[10].hash == kRmEmptyTrackHash);
  }
  std::vector<uint8_t> t;
  CHECK(be.GetPerf(3, t) && t == meta);
  CHECK(be.GetPerfSlot(12, t) && t == rig);
  CHECK(be.GetPerfSlot(11, t) && t.empty());
  // a new order: performance 3 first
  std::vector<int> order = {3};
  for (int k = 1; k <= 125; ++k) if (k != 3) order.push_back(k);
  CHECK(be.SetPerfMap(order) && be.PerfMap() == order);
  CHECK(!be.SetPerfMap({1, 2, 3}));
  // RM selects performance 3, slot 2: the panel's path for that position (now the first)
  CHECK(be.LoadPerf(3, 1) && !be.LoadPerf(3, 0) && !be.LoadPerf(3, 5));   // slot 1 empty, 6 does not exist
  int changes = 0, loads = 0;
  for (const auto& r : be.TakeRequests()) {
    changes += r.kind == RmFolderBackend::Request::Kind::PerfChanged;
    if (r.kind == RmFolderBackend::Request::Kind::LoadRig) { ++loads; CHECK(r.path == "perf:0/1"); }
  }
  CHECK(changes == 3 && loads == 1);
  // the panel's library reads the same bank: performance 3 is now the first, with its slot rig
  PerformanceLibrary lib;
  lib.load("", dir);
  CHECK(lib.size() == 125 && lib.at(0).bankId == 3 && lib.at(0).name == "My Perf" && lib.at(0).slots[0].name == "Slot One");
  CHECK(lib.size() == 125 && !lib.at(0).slots[1].rig.empty() && lib.at(0).slots[0].rig.empty());
  // a second backend (a new session / process) reads the same from the files
  RmFolderBackend be2;
  be2.SetFolder(dir);
  CHECK(be2.PerfMap() == order && be2.GetPerfSlot(12, t) && t == rig);

  // device-side changes reach RM (2026-11-19): after RM's lists, a slot / performance changed on the device
  // (the panel's STORE writes through its own PerfBank) is announced as [0x60, 25, trackId, hash] /
  // [0x60, 23, id, hash]; RM's own stores are not echoed; an emptied slot gets RM's empty-track hash
  {
    auto perfChanges = [&](RmFolderBackend& b) {
      std::vector<RmBackend::Change> v;
      for (const auto& c : b.Changes()) if (c.section == kSecPerformances || c.section == kSecPerfSlots) v.push_back(c);
      return v;
    };
    be.PerfList();
    be.PerfSlots();
    CHECK(perfChanges(be).empty());
    CHECK(be.PutPerfSlot(PerfBank::TrackId(7, 3), rig));   // RM stores a slot: no echo
    CHECK(perfChanges(be).empty());
    be.TakeRequests();
    const std::vector<uint8_t> rig2 = fakeTrack("Panel Rig"), meta2 = fakeMeta("Renamed Perf");
    std::string err;
    PerfBank pb;
    pb.Load("", dir);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(pb.SetSlot(PerfBank::TrackId(7, 0), rig2, err));
    auto c = perfChanges(be);
    CHECK(c.size() == 1 && c[0].section == kSecPerfSlots && c[0].id == 31 && c[0].hash == RmHash(rig2) && !c[0].removed);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(pb.SetSlot(PerfBank::TrackId(7, 3), {}, err));   // emptied (RM stored it above)
    c = perfChanges(be);
    CHECK(c.size() == 1 && c[0].section == kSecPerfSlots && c[0].id == 34 && c[0].hash == kRmEmptyTrackHash);
    CHECK(be.GetPerfSlot(34, t) && t.empty());   // what RM's [13, 34] then gets
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(pb.SetMeta(7, meta2, err));
    c = perfChanges(be);
    CHECK(c.size() == 1 && c[0].section == kSecPerformances && c[0].id == 7 && c[0].hash == RmHash(meta2));
    CHECK(perfChanges(be).empty());
    // a store from a PerfBank that has not seen the other side's writes keeps them (it rereads the file)
    PerfBank stale;
    stale.Load("", dir);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(pb.SetSlot(PerfBank::TrackId(7, 4), rig2, err));
    CHECK(stale.SetSlot(PerfBank::TrackId(7, 2), rig, err));
    PerfBank check;
    check.Load("", dir);
    CHECK(check.Get(7).slots[4] == rig2 && check.Get(7).slots[2] == rig && check.Get(7).slots[0] == rig2 && check.Get(7).meta == meta2);
    // a new session: nothing is announced before RM has listed again
    be.SessionStarted();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(pb.SetSlot(PerfBank::TrackId(7, 0), rig, err));
    CHECK(perfChanges(be).empty());
  }

  if (fwDir) {
    // the factory bank (BYOF): F/factory.db's perflist order and names, the overlay on top
    RmFolderBackend fb;
    fb.SetFolder(dir);
    fb.SetFirmwareDir(fwDir);
    const auto fm = fb.PerfMap();
    CHECK(fm == order);   // the overlay's order wins
    const auto fl = fb.PerfList();
    int named = 0, filled = 0;
    for (const auto& e : fl) named += !e.name.empty();
    for (const auto& e : fb.PerfSlots()) filled += e.hash != kRmEmptyTrackHash;
    CHECK(fl.size() == 125 && named == 125 && fl[2].name == "My Perf");
    printf("  factory bank: %d performances named, %d slots with a rig; perf 1 = \"%s\"\n", named, filled,
           fl.empty() ? "" : fl[0].name.c_str());
    char tmpl2[] = "/tmp/rm_net_perf2_XXXXXX";
    const char* d2 = mkdtemp(tmpl2);
    RmFolderBackend f2;   // no overlay: factory.db alone, in its perflist order
    f2.SetFolder(d2 ? d2 : "");
    f2.SetFirmwareDir(fwDir);
    const auto m2 = f2.PerfMap();
    CHECK(m2.size() == 125);
    if (!m2.empty()) printf("  factory map starts %d %d %d %d %d\n", m2[0], m2[1], m2[2], m2[3], m2[4]);
    if (d2) RemoveTree(d2);
  }
  if (!RemoveTree(dir)) fprintf(stderr, "could not remove %s\n", dir.c_str());
}

// MIDI assignments: <folder>/MIDI Assignments.txt -> RM's [0x42, 128 rig ids], and the plugin's
// program-change lookup (panel/MidiAssign.h) with and without the file
static void testMidiAssignments() {
  char tmpl[] = "/tmp/rm_net_midi_XXXXXX";
  const char* dirp = mkdtemp(tmpl);
  CHECK(dirp != nullptr);
  if (!dirp) return;
  const std::string dir = dirp;
  CHECK(writeBytes(dir + "/A.kipr", RigFileFromTrack(fakeTrack("A"))));
  CHECK(writeBytes(dir + "/B.kipr", RigFileFromTrack(fakeTrack("B"))));
  RmFolderBackend be;
  be.SetFolder(dir);
  const auto l = be.List(kSecRigs);
  uint64_t idB = 0;
  for (const auto& e : l) if (e.name == "B") idB = e.id;
  // no file: nothing reported to RM; the plugin falls back to the browse order
  auto m = be.MidiAssignments();
  bool allZero = m.size() == 128;
  for (auto v : m) allZero = allZero && v == 0;
  CHECK(allZero);
  const std::vector<std::string> browse = {dir + "/A.kipr", dir + "/B.kipr"};
  CHECK(kernamp::RigForProgram(dir, browse, 1) == dir + "/B.kipr" && kernamp::RigForProgram(dir, browse, 2).empty());
  // with the file: only what it lists (program 1-based in the file, data byte 0-based)
  const std::string txt = "# test\n1\tB.kipr\n3\tmissing.kipr\n4\t../escape.kipr\n200\tA.kipr\nx\tA.kipr\n";
  CHECK(writeBytes(dir + "/" + kernamp::kMidiAssignmentsFile, std::vector<uint8_t>(txt.begin(), txt.end())));
  m = be.MidiAssignments();
  CHECK(m.size() == 128 && m[0] == idB && idB != 0 && m[1] == 0 && m[2] == 0 && m[3] == 0);
  CHECK(samePath(kernamp::RigForProgram(dir, browse, 0), dir + "/B.kipr"));
  CHECK(kernamp::RigForProgram(dir, browse, 1).empty());   // not listed: no action once the file exists
  CHECK(kernamp::RigForProgram(dir, browse, 2).empty());   // listed, but the file is gone
  CHECK(kernamp::RigForProgram(dir, browse, 3).empty());   // paths are not accepted
  kernamp::MidiAssignments a;
  CHECK(kernamp::LoadMidiAssignments(dir, a) && a.present && a.rig[0] == "B.kipr" && a.rig[3].empty());
  std::string err;
  a.rig[127] = "A.kipr";
  CHECK(kernamp::SaveMidiAssignments(dir, a, err));
  CHECK(samePath(kernamp::RigForProgram(dir, browse, 127), dir + "/A.kipr"));
  if (!RemoveTree(dir)) fprintf(stderr, "could not remove %s\n", dir.c_str());
}

// DeviceManagement (tag 2) as RM drives it (connectivity devicemanagement.cpp): one [0x70, bool] per
// queued message, firmware always refused before any byte is taken, a restore only after its start message
struct DmBackend : TestBackend {
  std::vector<size_t> rigs;   // LoadTrack (loadPatch "rig"): track sizes
  bool LoadTrack(int section, const std::vector<uint8_t>& t) override { if (section == 1) rigs.push_back(t.size()); return section == 1; }
  int restores = 0;
  std::string name;
  std::vector<uint8_t> data;
  bool RestoreBackup(const std::string& n, const std::vector<uint8_t>& d, std::string& where) override {
    ++restores;
    name = n;
    data = d;
    where = "test";
    return true;
  }
};

static void testDeviceManagement() {
  DmBackend be;
  RmSession s(be, nullptr);
  std::vector<uint8_t> out;
  s.Start();
  const std::string sel = std::string(RmSession::kConnectivityGuid) + "\r\n";
  s.OnBytes((const uint8_t*)sel.data(), sel.size(), out);
  const uint8_t zeros[8] = {0};
  s.OnBytes(zeros, 8, out);
  // send `w`, return the answers (each must be tag 2 [0x70, bool], RM's parseMessage 0x7a3c)
  auto run = [&](const CborWriter& w, std::vector<bool>& answers) {
    out.clear();
    answers.clear();
    CHECK(s.OnBytes(w.Data().data(), w.Data().size(), out));
    for (const auto& v : items(out)) {
      CHECK(v.isTag() && v.i == 2 && rmFormat(v.a[0], "ib") && v.a[0].a[0].i == 0x70);
      if (v.isTag() && !v.a.empty() && v.a[0].a.size() == 2) answers.push_back(v.a[0].a[1].i == 21);
    }
  };
  std::vector<bool> a;
  const std::vector<uint8_t> blk1 = {1, 2, 3}, blk2 = {4, 5};
  {   // firmware update: [2] -> no; a portion after it -> no (nothing buffered)
    CborWriter w;
    w.Tag(2).Array(1).Int(2);
    w.Tag(2).Array(2).Int(2).Bytes(blk1);
    run(w, a);
    CHECK(a == std::vector<bool>({false, false}) && be.restores == 0);
  }
  {   // restore: start, two portions, end -> yes x 4, the backend gets the whole file
    CborWriter w;
    w.Tag(2).Array(2).Int(2).Text("Backup.db");
    w.Tag(2).Array(2).Int(2).Bytes(blk1);
    w.Tag(2).Array(2).Int(2).Bytes(blk2);
    w.Tag(2).Array(1).Bool(true);
    run(w, a);
    CHECK(a == std::vector<bool>({true, true, true, true}) && be.restores == 1 && be.name == "Backup.db" &&
          be.data == std::vector<uint8_t>({1, 2, 3, 4, 5}));
  }
  {   // restore cancelled by the user: [false] -> answered, nothing restored
    CborWriter w;
    w.Tag(2).Array(2).Int(2).Text("Backup.db");
    w.Tag(2).Array(2).Int(2).Bytes(blk1);
    w.Tag(2).Array(1).Bool(false);
    run(w, a);
    CHECK(a == std::vector<bool>({true, true, true}) && be.restores == 1);
  }
  {   // a firmware start in the middle of a restore resets it: the next portion is refused
    CborWriter w;
    w.Tag(2).Array(2).Int(2).Text("Backup.db");
    w.Tag(2).Array(1).Int(2);
    w.Tag(2).Array(2).Int(2).Bytes(blk1);
    w.Tag(2).Array(1).Bool(true);
    run(w, a);
    CHECK(a == std::vector<bool>({true, false, false, false}) && be.restores == 1);
  }
  {   // loadPatch: a large one starts with [1, "perf"] -> no; a small one queues nothing -> no answer
    CborWriter w;
    w.Tag(2).Array(2).Int(1).Text("perf");
    w.Tag(2).Array(4).Int(1).Text("perf").Bytes(blk1).Text("name");
    run(w, a);
    CHECK(a == std::vector<bool>({false}));
  }
  {   // loadPatch "rig" (2026-11-20, real RM 4.3.13: a double click in Rig Exchange): small -> played, no answer;
      // large -> [1, "rig"] yes, portions yes, [true] yes and played as one track
    CborWriter w;
    w.Tag(2).Array(3).Int(1).Text("rig").Bytes(blk1);
    run(w, a);
    CHECK(a.empty() && be.rigs == std::vector<size_t>({3}));
    CborWriter w2;
    w2.Tag(2).Array(2).Int(1).Text("rig");
    w2.Tag(2).Array(2).Int(1).Bytes(blk1);
    w2.Tag(2).Array(2).Int(1).Bytes(blk2);
    w2.Tag(2).Array(1).Bool(true);
    run(w2, a);
    CHECK(a == std::vector<bool>({true, true, true, true}) && be.rigs == std::vector<size_t>({3, 5}));
    CborWriter w3;   // a portion without a start is still refused
    w3.Tag(2).Array(2).Int(1).Bytes(blk1);
    run(w3, a);
    CHECK(a == std::vector<bool>({false}) && be.rigs.size() == 2);
  }
}

// RmFolderBackend::RestoreBackup: always a new folder, the rig folder otherwise untouched
static void testRestoreBackup(const char* fwDir, const char* syncDb) {
  char tmpl[] = "/tmp/rm_net_restore_XXXXXX";
  const char* dirp = mkdtemp(tmpl);
  CHECK(dirp != nullptr);
  if (!dirp) return;
  const std::string dir = dirp;
  CHECK(writeBytes(dir + "/Mine.kipr", RigFileFromTrack(fakeTrack("Mine"))));
  RmFolderBackend be;
  std::string where;
  CHECK(!be.RestoreBackup("Backup.db", {1, 2, 3}, where));   // no rig folder yet
  be.SetFolder(dir);
  auto entries = [&](const std::string& d) {
    int n = 0;
    if (DIR* x = opendir(d.c_str())) { while (dirent* e = readdir(x)) n += e->d_name[0] != '.'; closedir(x); }
    return n;
  };
  // a tar (.kpabackup) with one rig file and one other file, built here
  std::vector<uint8_t> tar;
  auto addTar = [&](const std::string& name, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> h(512, 0);
    memcpy(h.data(), name.data(), std::min<size_t>(name.size(), 99));
    char sz[12];
    snprintf(sz, sizeof sz, "%011o", (unsigned)body.size());
    memcpy(&h[124], sz, 11);
    h[156] = '0';
    memcpy(&h[257], "ustar", 5);
    tar.insert(tar.end(), h.begin(), h.end());
    tar.insert(tar.end(), body.begin(), body.end());
    tar.resize((tar.size() + 511) / 512 * 512, 0);
  };
  addTar("Rigs/From Tar.kipr", RigFileFromTrack(fakeTrack("From Tar")));
  addTar("../../evil.kipr", RigFileFromTrack(fakeTrack("Evil")));   // only the base name is used
  addTar("notes.txt", {'x'});
  tar.resize(tar.size() + 1024, 0);
  CHECK(be.RestoreBackup("Backup.kpabackup", tar, where));
  CHECK(entries(dir) == 2);   // Mine.kipr + the new folder
  std::string folder;
  if (DIR* x = opendir(dir.c_str())) {
    while (dirent* e = readdir(x)) if (!strncmp(e->d_name, "Restored Backup ", 16)) folder = dir + "/" + e->d_name;
    closedir(x);
  }
  struct stat sb;
  CHECK(!folder.empty() && stat((folder + "/From Tar.kipr").c_str(), &sb) == 0 && stat((folder + "/evil.kipr").c_str(), &sb) == 0 &&
        stat((folder + "/Backup.tar").c_str(), &sb) == 0 && entries(folder) == 3);
  CHECK(stat((dir + "/../evil.kipr").c_str(), &sb) != 0);
  // anything else (a firmware image picked in the restore dialog ...) is refused and not written at all
  std::vector<uint8_t> other(4096, 0x5a);
  CHECK(!be.RestoreBackup("Backup.bin", other, where) && entries(dir) == 2);
  if (fwDir) {
    // the update's F/factory.db has the device's backup layout: restoring it yields its rigs, its
    // performances (overlay) and its MIDI assignments, in one more new folder
    std::ifstream f(std::string(fwDir) + "/F/factory.db", std::ios::binary);
    const std::vector<uint8_t> db((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    CHECK(!db.empty() && be.RestoreBackup("Backup.db", db, where) && entries(dir) == 3);
    printf("  restore of factory.db: %s\n", where.c_str());
    const std::string nf = where.substr(0, where.find(" ("));
    kernamp::MidiAssignments ma;
    CHECK(kernamp::LoadMidiAssignments(nf, ma) && !ma.rig[0].empty() && stat((nf + "/" + ma.rig[0]).c_str(), &sb) == 0);
    RmFolderBackend rb;   // the restored folder works as a rig folder (with its own performances)
    rb.SetFolder(nf);
    CHECK(rb.List(kSecRigs).size() > 300 && rb.PerfMap().size() == 125);
    const auto mi = rb.MidiAssignments();
    int assigned = 0;
    for (auto v : mi) assigned += v != 0;
    CHECK(assigned == 128);
  }
  if (syncDb) {
    // a database in RM's sync / autobackup layout (a COPY of <serial>.db or Backups/*R2.db): rigs and
    // performances by their last column
    std::ifstream f(syncDb, std::ios::binary);
    const std::vector<uint8_t> db((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    CHECK(!db.empty() && be.RestoreBackup("Backup.db", db, where));
    printf("  restore of %s: %s\n", syncDb, where.c_str());
    CHECK(where.find(" (0 rigs") == std::string::npos);
  }
  int restored = 0;
  for (const auto& r : be.TakeRequests()) restored += r.kind == RmFolderBackend::Request::Kind::Restored;
  CHECK(restored == 1 + (fwDir ? 1 : 0) + (syncDb ? 1 : 0));
  if (!RemoveTree(dir)) fprintf(stderr, "could not remove %s\n", dir.c_str());
}

// RmLink's path conversion: a performance slot keeps its '/' (RackEngine parses "perf:%d/%d") on Windows too
static void testPathConversion() {
  CHECK(RackPath("perf:3/2") == "perf:3/2" && BackendPath("perf:3/2") == "perf:3/2");
  CHECK(BackendPath(RackPath("C:/Rigs/A.kipr")) == "C:/Rigs/A.kipr");
}

int main(int argc, char** argv) {
  const char* fwDir = argc > 1 ? argv[1] : nullptr;   // optional: an unpacked update (F/factory.db)
  testCbor();
  testPathConversion();
  testDiscovery();
  testSession();
  testPerfSession();
  testServer();
  testFolderBackend();
  testFolderPerformances(fwDir);
  testMidiAssignments();
  testDeviceManagement();
  testRestoreBackup(fwDir, argc > 2 ? argv[2] : nullptr);
  if (g_fail) { fprintf(stderr, "rm_net_test: %d check(s) failed\n", g_fail); return 1; }
  printf("rm_net_test: all checks passed\n");
  return 0;
}
