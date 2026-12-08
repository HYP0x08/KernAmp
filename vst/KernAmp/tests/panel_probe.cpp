// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// panel_probe: headless check of the front-panel logic. Loads the user's unpacked firmware resources
// and a rig, then prints what the panel would show (LCD text, module LEDs) for the home page and for
// every module page, and optionally writes the rig's boot stream for a byte comparison with
// tools/kipr2stream.py. No firmware or rig data ships with this tool -- bring your own.
//
//   panel_probe <unpack-dir> <rig.kipr> [--stream <out.stream>] [--slim] [--model MK1|MK2] [--roundtrip]
#include "panel/FirmwareUi.h"
#include "panel/Kipr.h"
#include "panel/PanelModel.h"
#include "panel/Performances.h"
#include "panel/LcdRaster.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace kernamp;

// --lcd <prefix>: write each page's LCD framebuffer as <prefix>_<page>.bmp (4x, dot-matrix look)
static const char* g_lcdPrefix = nullptr;
static void writeLcd(const LcdState& L, const std::string& name) {
  if (!g_lcdPrefix) return;
  LcdRaster r;
  r.render(L);
  const int S = 4, W = LcdRaster::kW * S, H = LcdRaster::kH * S, row = (W * 3 + 3) & ~3;
  std::vector<uint8_t> img((size_t)row * H);
  const uint8_t bg[3] = {0xA8, 0xB4, 0xA6}, lv[4][3] = {{0x9C, 0xA9, 0x9B}, {0x80, 0x8C, 0x80}, {0x50, 0x58, 0x50}, {0x1C, 0x22, 0x1E}};
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      const bool gap = (x % S == S - 1) || (y % S == S - 1);
      const uint8_t* c = gap ? bg : lv[r.pixels()[(y / S) * LcdRaster::kW + x / S]];
      uint8_t* p = &img[(size_t)(H - 1 - y) * row + (size_t)x * 3];
      p[0] = c[2]; p[1] = c[1]; p[2] = c[0];
    }
  std::ofstream o(std::string(g_lcdPrefix) + "_" + name + ".bmp", std::ios::binary);
  auto u32 = [&](uint32_t v) { o.put((char)(v & 255)); o.put((char)((v >> 8) & 255)); o.put((char)((v >> 16) & 255)); o.put((char)(v >> 24)); };
  auto u16 = [&](uint16_t v) { o.put((char)(v & 255)); o.put((char)(v >> 8)); };
  o.write("BM", 2); u32(54 + (uint32_t)img.size()); u32(0); u32(54); u32(40); u32((uint32_t)W); u32((uint32_t)H);
  u16(1); u16(24); u32(0); u32((uint32_t)img.size()); u32(2835); u32(2835); u32(0); u32(0);
  o.write((const char*)img.data(), (std::streamsize)img.size());
}

static void dump(const PanelState& s, const char* title) {
  {
    std::string n = title;
    for (auto& c : n) if (c == ' ' || c == '/') c = '_';
    writeLcd(s.lcd, n);
  }
  const LcdState& L = s.lcd;
  printf("== %s ==\n", title);
  if (!L.message.empty()) printf("  message: %s\n", L.message.c_str());
  printf("  soft buttons:");
  for (int i = 0; i < 4; ++i) printf(" [%s%s]", L.softButton[(size_t)i].c_str(), L.softButtonOn[(size_t)i] ? "*" : "");
  printf("\n");
  if (L.home) {
    printf("  chain:");
    for (int i = 0; i < 9; ++i) printf(" %s%s", L.chainTag[(size_t)i].c_str(), L.chainOn[(size_t)i] ? "*" : "");
    printf("\n  title: %s   info: %s / %s\n", L.title.c_str(), L.info1.c_str(), L.info2.c_str());
  } else {
    printf("  title: %s  %s\n", L.title.c_str(), L.subtitle.c_str());
  }
  printf("  knobs:");
  for (int i = 0; i < 4; ++i) printf(" [%s %s]", L.knobLabel[(size_t)i].c_str(), L.knobValue[(size_t)i].c_str());
  printf("\n");
}

int main(int argc, char** argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: panel_probe <unpack-dir> <rig.kipr> [--stream <out.stream>] [--slim]\n");
    return 1;
  }
  const char* streamOut = nullptr;
  bool slim = false;
  int hwModel = 2;
  for (int i = 3; i < argc; ++i) {
    if (!strcmp(argv[i], "--stream") && i + 1 < argc) streamOut = argv[++i];
    else if (!strcmp(argv[i], "--slim")) slim = true;
    else if (!strcmp(argv[i], "--model") && i + 1 < argc) hwModel = !strcmp(argv[++i], "MK2") ? 4 : 2;
    else if (!strcmp(argv[i], "--lcd") && i + 1 < argc) g_lcdPrefix = argv[++i];
  }
  FirmwareUi fw;
  std::string err;
  if (!fw.load(argv[1], err)) { fprintf(stderr, "firmware: %s\n", err.c_str()); return 2; }
  printf("firmware: %zu views from %s; ARM value tables: %s\n", fw.views().size(), fw.sourceDir().c_str(),
         fw.armTablesLoaded() ? "loaded" : fw.armTablesNote().c_str());

  // --fmt: print how each listed value of a parameter is displayed, then exit
  if (!strcmp(argv[2], "--perfs")) {   // performance library: names, slots, every slot rig parses
    PerformanceLibrary lib;
    lib.load(argv[1], argc > 3 ? argv[3] : "");
    if (!lib.error().empty()) printf("error: %s\n", lib.error().c_str());
    int rigs = 0, bad = 0;
    for (size_t i = 0; i < lib.size(); ++i) {
      const Performance& p = lib.at(i);
      if (i < 3 || i + 1 == lib.size()) {
        printf("%3zu %-24s [%s]", i + 1, p.name.c_str(), p.source.c_str());
        for (const auto& s : p.slots) printf(" | %s", s.name.c_str());
        printf("\n");
      }
      for (const auto& s : p.slots) {
        if (s.rig.empty()) continue;
        KiprRig r;
        std::string e;
        ++rigs;
        if (!ParseKipr(s.rig, r, e)) ++bad;
      }
    }
    printf("%zu performances, %d slot rigs, %d unparsable\n", lib.size(), rigs, bad);
    return bad ? 1 : 0;
  }
  if (!strcmp(argv[2], "--fmt") && argc >= 5) {
    for (int i = 4; i < argc; ++i) {
      bool exact = true;
      const std::string t = fw.formatValue(argv[3], atoi(argv[i]), &exact);
      printf("%s\t%s%s\n", argv[i], t.c_str(), exact ? "" : "\t(approx)");
    }
    return 0;
  }
  std::ifstream f(argv[2], std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  KiprRig rig;
  if (!ParseKipr(bytes, rig, err)) { fprintf(stderr, "rig: %s\n", err.c_str()); return 3; }
  printf("rig: %zu parameter blocks, %zu blobs, %zu strings\n", rig.params.size(), rig.blobs.size(), rig.strings.size());
  for (int i = 3; i < argc; ++i)
    if (!strcmp(argv[i], "--roundtrip")) {
      // WriteKipr: unchanged -> identical bytes; edited -> re-parses with exactly those edits
      std::vector<uint8_t> same, edited;
      std::string e2;
      const bool ok1 = WriteKipr(bytes, {}, {}, same, e2);
      printf("roundtrip unchanged: %s (%zu -> %zu bytes)\n", ok1 && same == bytes ? "identical" : "DIFFERENT", bytes.size(), same.size());
      const int gain = fw.nrpnFor("Stack/Amp/Gain");
      int sidName = -1;
      for (const auto& kv : rig.strings) if (fw.stringParam(kv.first) == "Patch/Name") sidName = kv.first;
      const bool ok2 = WriteKipr(bytes, {{gain, 1234}}, {{sidName, "Roundtrip Test Name"}}, edited, e2);
      KiprRig r2;
      int g = -1;
      const bool ok3 = ok2 && ParseKipr(edited, r2, e2) && r2.value(gain, g);
      bool othersSame = ok3 && r2.blobs == rig.blobs && r2.params.size() == rig.params.size();
      for (const auto& kv : rig.params)
        for (size_t k = 0; othersSame && k < kv.second.size(); ++k) {
          int v;
          othersSame = r2.value(kv.first + (int)k, v) && (kv.first + (int)k == gain || v == kv.second[k]);
        }
      for (const auto& kv : rig.strings)
        if (kv.first != sidName) othersSame = othersSame && r2.strings[kv.first] == kv.second;
      printf("roundtrip edited: gain %d, name '%s', everything else %s\n", g, ok3 ? r2.strings[sidName].c_str() : "?",
             othersSame ? "unchanged" : "CHANGED");
      return ok1 && same == bytes && g == 1234 && othersSame && r2.strings[sidName] == "Roundtrip Test Name" ? 0 : 1;
    }

  const auto stream = BuildRigStream(rig, fw, slim, hwModel);
  if (streamOut) {
    std::ofstream o(streamOut, std::ios::binary);
    o.write((const char*)stream.data(), (std::streamsize)stream.size());
    printf("stream: %zu bytes -> %s\n", stream.size(), streamOut);
  }

  PanelModel pm;
  pm.SetFirmware(&fw);
  pm.SetRig(&rig, &stream);
  dump(pm.State(), "home");
  const char* names[] = {"INPUT", "A", "B", "C", "D", "AMPLIFIER", "EQ", "CABINET", "X", "MOD", "DELAY", "REVERB", "OUTPUT", "RIG"};
  printf("LEDs:");
  for (int m = 0; m < (int)Module::Count; ++m) {
    const auto& l = pm.State().moduleLed[(size_t)m];
    if (l.on) printf(" %s=#%06X", names[m], l.rgb);
  }
  printf("\n");
  for (int m = 0; m < (int)Module::Count; ++m) {
    pm.PressModule((Module)m);
    dump(pm.State(), names[m]);
    for (int p = 0; p < 6; ++p) {
      const std::string before = pm.State().lcd.subtitle;
      pm.PressPage(+1);
      if (pm.State().lcd.subtitle == before) break;
      dump(pm.State(), (std::string(names[m]) + " next page").c_str());
    }
    pm.PressExit();
  }
  // a knob turn must queue exactly one parameter write
  pm.PressModule(Module::Amp);
  pm.TurnSoftKnob(0, 0.1);
  const auto w = pm.TakePendingWrites();
  printf("knob turn -> %zu write(s)", w.size());
  for (const auto& x : w) printf(" nrpn %d (%s) = %d", x.first, fw.pathFor(x.first).c_str(), x.second);
  printf("\n");
  return 0;
}
