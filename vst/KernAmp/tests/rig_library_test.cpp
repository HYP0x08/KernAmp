// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// rig_library_test: the Rig Manager view's folder tree (panel/RigLibrary). Needs no firmware: it makes a temporary
// folder tree with empty .kipr / .krig files and checks what ScanLibrary and the location-list helpers report.
#include "panel/RigLibrary.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace kernamp;

static int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); ++g_fail; } \
  } while (0)

static void touch(const fs::path& p) {
  fs::create_directories(p.parent_path());
  std::ofstream(p).put('x');
}

int main() {
  const fs::path root = fs::temp_directory_path() / ("kernamp_rig_library_test_" + std::to_string((long)std::rand()));
  fs::remove_all(root);
  const fs::path factory = root / "Firmware" / "14.2.2" / "Rigs";
  const fs::path mine = root / "My Profiles";
  touch(factory / "A.kipr");
  touch(factory / "B.KRIG");        // extension case does not matter
  touch(factory / "notes.txt");     // not a rig
  touch(factory / "Trash" / "gone.kipr");        // folders a rig folder keeps for itself are skipped
  touch(factory / "Snapshots" / "snap.kipr");
  touch(factory / ".hidden" / "h.kipr");
  touch(mine / "Metal" / "High Gain" / "x.kipr");
  touch(mine / "Metal" / "y.kipr");
  touch(mine / "Clean" / "z.krig");
  touch(mine / "root.kipr");

  CHECK(CountRigFiles(factory.string()) == 2);
  CHECK(CountRigFiles((root / "nope").string()) == 0);

  std::vector<LibraryLocation> locs;
  locs.push_back({"Factory", factory.string(), true, false});
  locs.push_back({"", mine.string(), false, true});
  locs.push_back({"Gone", (root / "missing").string(), false, true});
  const auto tree = ScanLibrary(locs);

  // Factory (no visible sub folders), My Profiles, Clean, Metal, Metal/High Gain, Gone
  CHECK(tree.size() == 6);
  if (tree.size() == 6) {
    CHECK(tree[0].location && tree[0].factory && !tree[0].removable && tree[0].label == "Factory" && tree[0].rigs == 2);
    CHECK(tree[1].location && tree[1].removable && tree[1].label == "My Profiles" && tree[1].rigs == 1);
    CHECK(tree[2].label == "Clean" && tree[2].depth == 1 && tree[2].rigs == 1 && !tree[2].location);
    CHECK(tree[3].label == "Metal" && tree[3].depth == 1 && tree[3].rigs == 1);
    CHECK(tree[4].label == "High Gain" && tree[4].depth == 2 && tree[4].rigs == 1);
    CHECK(tree[4].path == (mine / "Metal" / "High Gain").string());
    CHECK(tree[5].location && tree[5].label == "Gone" && tree[5].rigs == 0);
  }

  // a depth limit stops the walk
  const auto shallow = ScanLibrary({{"M", mine.string(), false, true}}, 1);
  CHECK(shallow.size() == 3);   // M, Clean, Metal (no High Gain)

  // location list helpers
  std::vector<std::string> list;
  CHECK(AddLocation(list, "/a/b/"));
  CHECK(!AddLocation(list, "/a/b"));        // same folder after normalising
  CHECK(!AddLocation(list, ""));
  CHECK(!AddLocation(list, "/a|b"));        // would break the stored string
  CHECK(AddLocation(list, "/c"));
  CHECK(JoinLocations(list) == "/a/b|/c");
  CHECK(SplitLocations("/a/b|/c||/d/") == (std::vector<std::string>{"/a/b", "/c", "/d"}));
  CHECK(SplitLocations("").empty());
  CHECK(RemoveLocation(list, "/a/b"));
  CHECK(!RemoveLocation(list, "/a/b"));
  CHECK(list.size() == 1 && list[0] == "/c");

  CHECK(LocationLabel("/Users/x/Documents/My Rigs/") == "My Rigs");
  CHECK(LocationLabel("/x/Application Support/KernAmp/Firmware/14.2.2/Rigs") == "14.2.2/Rigs");
  CHECK(LocationLabel("C:\\Profiles\\Rigs") == "Profiles/Rigs");

  // impulse-response folders (2026-12-11): .wav files counted and listed, folder structure kept, rig files ignored
  {
    const fs::path ir = root / "irs";
    fs::create_directories(ir / "sub" / "deep");
    std::ofstream((ir / "a.WAV").string());
    std::ofstream((ir / "b.wav").string());
    std::ofstream((ir / "sub" / "c.wav").string());
    std::ofstream((ir / "sub" / "x.kipr").string());
    LibraryLocation l;
    l.path = ir.string();
    l.ir = true;
    const auto t = ScanLibrary({l});
    CHECK(t.size() == 3 && t[0].rigs == 2 && t[0].ir && t[1].rigs == 1 && t[1].ir);
    const auto f = ListIrFiles(ir.string());
    CHECK(f.size() == 2 && f[0] == (ir / "a.WAV").string());
  }

  fs::remove_all(root);
  std::printf(g_fail ? "rig_library_test: %d FAILED\n" : "rig_library_test: all passed\n", g_fail);
  return g_fail ? 1 : 0;
}
