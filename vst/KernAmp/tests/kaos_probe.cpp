// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// kaos_probe <kaos.bin> <out-dir>: unpacks an update file with the plugin's C++ unpacker (to compare
// with tools/kaos_unpack.py: the trees must be identical).
#include "update/FirmwareImport.h"
#include "update/KaosPackage.h"

#include <cstdio>
#include <fstream>
#include <iterator>

int main(int argc, char** argv) {
  if (argc == 4 && std::string(argv[1]) == "--import") {   // the plug-in's one-step import
    kernamp::ImportResult r;
    std::string err;
    if (!kernamp::ImportUpdate(argv[2], argv[3], r, err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
    printf("version %s (engine constants known: %s)\nfirmware folder %s\n%d factory rigs in %s, first %s\n%d DSP segments in %s\n",
           r.version.c_str(), r.engineVersion ? "yes" : "no", r.fwDir.c_str(), r.rigs, r.rigDir.c_str(), r.firstRig.c_str(),
           r.segments, r.segDir.c_str());
    return 0;
  }
  if (argc != 3) { fprintf(stderr, "usage: kaos_probe <kaos.bin> <out-dir>\n"); return 2; }
  std::ifstream f(argv[1], std::ios::binary);
  const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::vector<kernamp::KaosComponent> comps;
  std::string err;
  if (!kernamp::UnpackKaos(b, comps, err) || !kernamp::WriteComponents(comps, argv[2], err)) {
    fprintf(stderr, "%s\n", err.c_str());
    return 1;
  }
  printf("%zu components\n", comps.size());
  return 0;
}
