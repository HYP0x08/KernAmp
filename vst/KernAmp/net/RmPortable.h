// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The few POSIX file / time calls net/ uses, for Windows (2026-11-19, Windows port of the Rig Manager
// network device; sockets are in RmSocket.h). On POSIX this header is just the system headers, so the
// code that includes it is unchanged there. On Windows it supplies, in the global namespace:
//   - opendir / readdir / closedir / DIR / dirent (d_name only), on FindFirstFileA like panel/RackEngine
//   - mkdir(path, mode): _mkdir, the mode is ignored
//   - localtime_r: localtime_s (argument order swapped)
// `struct stat` / stat() / rename() come from the UCRT as they are.
//
// RenameReplacing(from, to): rename() that replaces an existing `to`. POSIX rename does; Windows' fails
// with EEXIST. RmFolderBackend's writeFile (".part" -> the rig file) normally never meets an existing
// file -- a replace first moves the old version to Trash -- but if that move fails (file open in another
// program), POSIX still overwrites and Windows would fail the store; MoveFileExA with
// MOVEFILE_REPLACE_EXISTING keeps the two the same (one call, no moment without the file as
// remove()+rename() has).
//
// Paths are narrow strings in the ANSI code page on Windows (the A functions), like the rest of the
// plugin: a rig name with characters outside that code page cannot be stored there. Not handled yet.
#pragma once

#include <cstdio>
#include <ctime>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <direct.h>
#include <cstring>
#include <string>

struct dirent {
  char d_name[MAX_PATH];
};

struct DIR {
  HANDLE h = INVALID_HANDLE_VALUE;
  WIN32_FIND_DATAA fd{};
  bool first = true;
  dirent ent{};
};

inline DIR* opendir(const char* path) {
  std::string pat = path;
  if (!pat.empty() && pat.back() != '/' && pat.back() != '\\') pat += '\\';
  pat += '*';
  DIR* d = new DIR;
  d->h = FindFirstFileA(pat.c_str(), &d->fd);
  if (d->h == INVALID_HANDLE_VALUE) {
    delete d;
    return nullptr;
  }
  return d;
}

inline dirent* readdir(DIR* d) {
  if (!d->first && !FindNextFileA(d->h, &d->fd)) return nullptr;
  d->first = false;
  strncpy(d->ent.d_name, d->fd.cFileName, sizeof d->ent.d_name - 1);
  d->ent.d_name[sizeof d->ent.d_name - 1] = 0;
  return &d->ent;
}

inline int closedir(DIR* d) {
  if (!d) return -1;
  FindClose(d->h);
  delete d;
  return 0;
}

inline int mkdir(const char* path, int /*mode*/) { return _mkdir(path); }

inline struct tm* localtime_r(const time_t* t, struct tm* out) { return localtime_s(out, t) == 0 ? out : nullptr; }

#else
#include <dirent.h>
#endif

namespace kernamp { namespace rmnet {

// Rig paths across the RmLink <-> RmFolderBackend boundary (2026-11-19). The backend joins paths with
// '/' and finds rigs by comparing whole path strings (IdForPath, the current rig); on Windows RackEngine
// joins with '\' (FindFirstFileA listings, file dialogs), so "C:\Rigs\A.kipr" never matched the
// backend's "C:\Rigs/A.kipr" and the plugin-side rig change was never reported to RM. RmLink hands the
// backend BackendPath(...) ('/' only) and the rack RackPath(...) ('\' only). Identity on POSIX.
// A performance slot "perf:<index>/<slot>" is not a file path and keeps its '/' both ways: RackEngine
// and RmLink parse it with "perf:%d/%d" (found when the performance and Windows branches were merged,
// 2026-11-19: RM's slot click would have handed the rack "perf:3\2").
// not a file: a performance slot ("perf:<i>/<s>") or a Rig Manager preview ("preview:<n>") -- never converted
inline bool IsPerfSlotPath(const std::string& p) { return p.compare(0, 5, "perf:") == 0 || p.compare(0, 8, "preview:") == 0; }
inline std::string BackendPath(std::string p) {
#ifdef _WIN32
  if (IsPerfSlotPath(p)) return p;
  for (auto& c : p)
    if (c == '\\') c = '/';
#endif
  return p;
}
inline std::string RackPath(std::string p) {
#ifdef _WIN32
  if (IsPerfSlotPath(p)) return p;
  for (auto& c : p)
    if (c == '/') c = '\\';
#endif
  return p;
}

inline bool RenameReplacing(const char* from, const char* to) {
#ifdef _WIN32
  return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0;
#else
  return rename(from, to) == 0;
#endif
}

}}  // namespace kernamp::rmnet
