// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// POSIX file calls rm_net_test uses, for the Windows build (2026-11-19): mkdtemp and utimensat, plus
// RemoveTree for the temp folder. On POSIX it is just the system headers (and RemoveTree = rm -rf as
// the test did before). Include after net/RmSocketApi.h. Sockets: net/RmSocketApi.h.
#pragma once

#include <string>
#include <sys/stat.h>

#ifdef _WIN32
#include "net/RmPortable.h"
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <sys/utime.h>

#ifndef UTIME_NOW
#define UTIME_NOW (-1L)
#endif
#ifndef AT_FDCWD
#define AT_FDCWD (-100)
#endif

// "/tmp/<name>XXXXXX": made under %TEMP% instead (there is no /tmp); returns the full path.
inline char* mkdtemp(char* tmpl) {
  static std::string made;
  std::string base = tmpl;
  const size_t slash = base.find_last_of("/\\");
  if (slash != std::string::npos) base = base.substr(slash + 1);
  if (base.size() < 6 || base.compare(base.size() - 6, 6, "XXXXXX") != 0) return nullptr;
  char tmpDir[MAX_PATH + 1] = {0};
  if (!GetTempPathA(sizeof tmpDir, tmpDir)) return nullptr;
  srand((unsigned)time(nullptr) ^ (unsigned)GetCurrentProcessId());
  static const char kChars[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  for (int attempt = 0; attempt < 100; ++attempt) {
    for (size_t i = base.size() - 6; i < base.size(); ++i) base[i] = kChars[rand() % 36];
    made = std::string(tmpDir) + base;
    if (_mkdir(made.c_str()) == 0) return &made[0];
  }
  return nullptr;
}

// Only what the test does: atime = now (UTIME_NOW), mtime = an explicit time.
inline int utimensat(int, const char* path, const struct timespec ts[2], int) {
  struct __utimbuf64 ub;
  ub.actime = ts[0].tv_nsec == UTIME_NOW ? _time64(nullptr) : ts[0].tv_sec;
  ub.modtime = ts[1].tv_nsec == UTIME_NOW ? _time64(nullptr) : ts[1].tv_sec;
  return _utime64(path, &ub);
}

inline bool RemoveTree(const std::string& dir) {
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  return !ec;
}

#else
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

inline bool RemoveTree(const std::string& dir) {
  const std::string cmd = "rm -rf '" + dir + "'";
  return system(cmd.c_str()) == 0;
}
#endif
