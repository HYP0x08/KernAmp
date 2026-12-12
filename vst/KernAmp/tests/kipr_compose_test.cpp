// ComposeRig / HasRigPart (panel/Kipr.cpp): a rig made of one rig's amp and another's cabinet.
//   kipr_compose_test                 synthetic rigs built in memory, needs nothing
//   kipr_compose_test <rig-dir>       also composes real rigs from a folder (e.g. the factory Rigs exported by kaos_probe --import):
//                                     the rig files are the user's own and are never part of the repository
#include "panel/Kipr.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

using namespace kernamp;
namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using Bytes = std::vector<uint8_t>;

static void ev(Bytes& track, const Bytes& payload) {
  track.push_back(0x00);                       // delta
  track.push_back(0xF0);
  track.push_back((uint8_t)payload.size());     // < 128 in these tests
  track.insert(track.end(), payload.begin(), payload.end());
}
static Bytes hdr() { return {0x00, 0x20, 0x33, 0x02, 0x7F}; }
static Bytes params(int id, std::vector<int> v) {
  Bytes p = hdr(); p.push_back(0x02);
  p.push_back((uint8_t)(id >> 14)); p.push_back((uint8_t)((id >> 7) & 0x7F)); p.push_back((uint8_t)(id & 0x7F));
  for (int x : v) { p.push_back((uint8_t)(x >> 7)); p.push_back((uint8_t)(x & 0x7F)); }
  p.push_back(0xF7);
  return p;
}
static Bytes str(int id, const std::string& s) {
  Bytes p = hdr(); p.push_back(0x03); p.push_back(0); p.push_back((uint8_t)(id >> 7)); p.push_back((uint8_t)(id & 0x7F));
  p.insert(p.end(), s.begin(), s.end()); p.push_back(0); p.push_back(0xF7);
  return p;
}
static Bytes blob(int bank, uint8_t fill) {
  Bytes p = hdr(); p.push_back(0x04); p.push_back(0); p.push_back(0); p.push_back((uint8_t)bank); p.push_back(0); p.push_back(0);
  p.push_back(0); p.push_back(4);   // length 4
  for (int i = 0; i < 4; ++i) p.push_back(fill);
  p.push_back(0xF7);
  return p;
}
static Bytes func6(int unit) {
  Bytes p = hdr(); p.push_back(0x06); p.push_back(0); p.push_back(0); p.push_back(0); p.push_back(1);
  p.push_back((uint8_t)(unit >> 7)); p.push_back((uint8_t)(unit & 0x7F)); p.push_back(0); p.push_back(0); p.push_back(0xF7);
  return p;
}
static Bytes file(const Bytes& track) {
  Bytes f = {'K', 'T', 'h', 'd', 0, 0, 0, 6, 0, 1, 0, 1, 0, 96, 'K', 'T', 'r', 'k'};
  const uint32_t L = (uint32_t)track.size();
  f.push_back((uint8_t)(L >> 24)); f.push_back((uint8_t)(L >> 16)); f.push_back((uint8_t)(L >> 8)); f.push_back((uint8_t)L);
  f.insert(f.end(), track.begin(), track.end());
  return f;
}
// a rig: name, input, amp (params + strings + blobs + func 6), tonestack, cabinet (...), then an effect block
static Bytes rig(const std::string& name, int ampTag, int cabTag, uint8_t ampFill, uint8_t cabFill, int tone) {
  Bytes t;
  ev(t, str(1, name));
  ev(t, params(1152, {7, 7}));
  ev(t, str(0x20, "cab" + std::to_string(cabTag))); ev(t, str(0x25, "cabsrc" + std::to_string(cabTag)));
  ev(t, blob(0x31, cabFill)); ev(t, blob(0x41, cabFill));
  ev(t, str(0x10, "amp" + std::to_string(ampTag))); ev(t, str(0x15, "ampsrc" + std::to_string(ampTag)));
  ev(t, blob(0x21, ampFill)); ev(t, blob(0x11, ampFill));
  ev(t, params(1280, {ampTag, ampTag + 1, ampTag + 2}));
  ev(t, params(1408, {tone, tone}));
  ev(t, params(1536, {cabTag, cabTag + 1}));
  ev(t, params(6400, {100, 101, 102}));
  ev(t, func6(1280)); ev(t, func6(1536)); ev(t, func6(512));
  return file(t);
}

static void syntheticTests() {
  const Bytes A = rig("A", 10, 20, 0x11, 0x12, 5), B = rig("B", 30, 40, 0x21, 0x22, 6), C = rig("C", 50, 60, 0x31, 0x32, 7);
  CHECK(HasRigPart(A, RigPart::Amp) && HasRigPart(A, RigPart::Cabinet));

  // identity: a rig's own amp and cabinet put back give the same bytes
  Bytes out; std::string err;
  CHECK(ComposeRig(A, A, A, out, err));
  CHECK(out == A);
  CHECK(ComposeRig(A, {}, {}, out, err) && out == A);

  // amp from B, cabinet from C, everything else from A
  CHECK(ComposeRig(A, B, C, out, err));
  KiprRig r;
  CHECK(ParseKipr(out, r, err));
  CHECK(r.strings[1] == "A");                                    // name stays
  CHECK(r.strings[0x10] == "amp30" && r.strings[0x15] == "ampsrc30");
  CHECK(r.strings[0x20] == "cab60" && r.strings[0x25] == "cabsrc60");
  CHECK(r.params[1280] == (std::vector<int>{30, 31, 32}));
  CHECK(r.params[1536] == (std::vector<int>{60, 61}));
  CHECK(r.params[1408] == (std::vector<int>{5, 5}));             // tonestack stays with the rig
  CHECK(r.params[1152] == (std::vector<int>{7, 7}));
  CHECK(r.params[6400] == (std::vector<int>{100, 101, 102}));    // effects stay
  CHECK(r.blobs[0x21][0] == 0x21 && r.blobs[0x11][0] == 0x21);   // B's amp blobs
  CHECK(r.blobs[0x31][0] == 0x32 && r.blobs[0x41][0] == 0x32);   // C's cabinet blobs
  CHECK(out.size() == A.size());                                 // same layout, same size here

  // only the amp
  CHECK(ComposeRig(A, B, {}, out, err));
  CHECK(ParseKipr(out, r, err));
  CHECK(r.strings[0x10] == "amp30" && r.strings[0x20] == "cab20" && r.params[1536] == (std::vector<int>{20, 21}));

  // chaining: composing the result again behaves the same as composing from scratch
  Bytes ab, abc;
  CHECK(ComposeRig(A, B, {}, ab, err));
  CHECK(ComposeRig(ab, {}, C, abc, err));
  CHECK(ParseKipr(abc, r, err) && r.strings[0x10] == "amp30" && r.strings[0x20] == "cab60");

  // a source without the part is refused, a non-kipr too
  Bytes noCab; { Bytes t; ev(t, str(1, "x")); ev(t, params(1280, {1})); noCab = file(t); }
  CHECK(!HasRigPart(noCab, RigPart::Cabinet));
  CHECK(!ComposeRig(A, {}, noCab, out, err) && !err.empty());
  CHECK(!ComposeRig(A, Bytes{1, 2, 3, 4, 5, 6, 7, 8, 9}, {}, out, err));
  CHECK(!ComposeRig(Bytes{1, 2, 3}, A, {}, out, err));

  // a base without an amp gets one (appended)
  CHECK(ComposeRig(noCab, A, {}, out, err));
  CHECK(ParseKipr(out, r, err) && r.params[1280] == (std::vector<int>{10, 11, 12}) && r.strings[0x10] == "amp10");
}

static Bytes readAll(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static void realTests(const std::string& dir) {
  std::vector<fs::path> files;
  for (const auto& e : fs::directory_iterator(dir)) if (e.path().extension() == ".kipr") files.push_back(e.path());
  std::sort(files.begin(), files.end());
  if (files.size() < 3) { std::printf("real rigs: fewer than 3 files in %s, skipped\n", dir.c_str()); return; }
  int composed = 0, identical = 0, noAmp = 0, noCab = 0;
  for (size_t i = 0; i < files.size(); ++i) {
    const Bytes C = readAll(files[i]), A = readAll(files[(i * 7 + 1) % files.size()]), B = readAll(files[(i * 13 + 2) % files.size()]);
    if (!HasRigPart(C, RigPart::Amp)) { ++noAmp; continue; }
    if (!HasRigPart(C, RigPart::Cabinet)) { ++noCab; continue; }
    Bytes out; std::string err;
    if (ComposeRig(C, C, C, out, err) && out == C) ++identical; else { CHECK(false); std::printf("  identity differs: %s %s\n", files[i].string().c_str(), err.c_str()); }
    if (!HasRigPart(A, RigPart::Amp) || !HasRigPart(B, RigPart::Cabinet)) continue;
    CHECK(ComposeRig(C, A, B, out, err));
    KiprRig rc, ra, rb, ro;
    std::string e2;
    CHECK(ParseKipr(C, rc, e2) && ParseKipr(A, ra, e2) && ParseKipr(B, rb, e2) && ParseKipr(out, ro, e2));
    // amp side from A, cabinet side from B, the rest from C
    for (int bank : {0x10, 0x11, 0x21}) { CHECK(ro.blobs.count(bank) == ra.blobs.count(bank)); if (ra.blobs.count(bank)) CHECK(ro.blobs[bank] == ra.blobs[bank]); }
    for (int bank : {0x20, 0x31, 0x41}) { CHECK(ro.blobs.count(bank) == rb.blobs.count(bank)); if (rb.blobs.count(bank)) CHECK(ro.blobs[bank] == rb.blobs[bank]); }
    for (int id = 0x10; id <= 0x1B; ++id) CHECK(ro.strings.count(id) == ra.strings.count(id) && (!ra.strings.count(id) || ro.strings[id] == ra.strings[id]));
    for (int id = 0x20; id <= 0x2E; ++id) CHECK(ro.strings.count(id) == rb.strings.count(id) && (!rb.strings.count(id) || ro.strings[id] == rb.strings[id]));
    CHECK(ro.params[1280] == ra.params[1280]);
    CHECK(ro.params[1536] == rb.params[1536]);
    CHECK(ro.params[1408] == rc.params[1408]);
    CHECK(ro.params[1152] == rc.params[1152]);
    CHECK(ro.strings[1] == rc.strings[1] && ro.strings[2] == rc.strings[2]);   // name and author of the base
    for (const auto& kv : rc.params) if (kv.first != 1280 && kv.first != 1536 && !(kv.first >= 17664 && kv.first < 17674) && !(kv.first >= 17920 && kv.first < 17930))
      CHECK(ro.params.count(kv.first) && ro.params[kv.first] == kv.second);    // every other block unchanged
    ++composed;
  }
  std::printf("real rigs: %zu files, %d identity-exact, %d composed, %d without amp, %d without cabinet\n", files.size(), identical, composed, noAmp, noCab);
}

int main(int argc, char** argv) {
  syntheticTests();
  if (argc > 1) realTests(argv[1]);
  if (g_fail) { std::printf("kipr_compose_test: %d FAILED\n", g_fail); return 1; }
  std::printf("kipr_compose_test: all passed\n");
  return 0;
}
