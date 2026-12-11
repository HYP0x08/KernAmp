// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "RigLibrary.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

namespace kernamp {

namespace {

std::string lowerCase(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}

bool isRigFile(const fs::path& p) {
  const std::string ext = lowerCase(p.extension().string());
  return ext == ".kipr" || ext == ".krig";
}

bool isIrFile(const fs::path& p) { return lowerCase(p.extension().string()) == ".wav"; }

bool skipFolder(const std::string& name) {
  return name.empty() || name[0] == '.' || name == "Trash" || name == "Snapshots" || name == "Performances" ||
         name == "Segments";
}

std::string stripTrailingSeparators(std::string p) {
  while (p.size() > 1 && (p.back() == '/' || p.back() == '\\')) p.pop_back();
  return p;
}

void walk(const fs::path& dir, int depth, int maxDepth, const LibraryLocation& loc, std::vector<LibraryNode>& out) {
  std::vector<fs::path> subs;
  std::error_code ec;
  for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code e2;
    if (!it->is_directory(e2) || e2) continue;
    if (skipFolder(it->path().filename().string())) continue;
    subs.push_back(it->path());
  }
  std::sort(subs.begin(), subs.end(), [](const fs::path& a, const fs::path& b) {
    return lowerCase(a.filename().string()) < lowerCase(b.filename().string());
  });
  for (const auto& s : subs) {
    LibraryNode n;
    n.label = s.filename().string();
    n.path = s.string();
    n.depth = depth;
    n.ir = loc.ir;
    n.rigs = loc.ir ? CountIrFiles(n.path) : CountRigFiles(n.path);
    n.factory = loc.factory;
    out.push_back(n);
    if (depth < maxDepth) walk(s, depth + 1, maxDepth, loc, out);
  }
}

}  // namespace

int CountRigFiles(const std::string& dir) {
  int n = 0;
  std::error_code ec;
  for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code e2;
    if (it->is_regular_file(e2) && !e2 && isRigFile(it->path())) ++n;
  }
  return n;
}

int CountIrFiles(const std::string& dir) { return (int)ListIrFiles(dir).size(); }

std::vector<std::string> ListIrFiles(const std::string& dir) {
  std::vector<std::string> out;
  std::error_code ec;
  for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code e2;
    if (it->is_regular_file(e2) && !e2 && isIrFile(it->path()) && it->path().filename().string()[0] != '.') out.push_back(it->path().string());
  }
  std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return lowerCase(a) < lowerCase(b); });
  return out;
}

std::vector<LibraryNode> ScanLibrary(const std::vector<LibraryLocation>& locations, int maxDepth) {
  std::vector<LibraryNode> out;
  for (const auto& loc : locations) {
    LibraryNode n;
    n.label = loc.label.empty() ? LocationLabel(loc.path) : loc.label;
    n.path = loc.path;
    n.depth = 0;
    n.ir = loc.ir;
    n.rigs = loc.ir ? CountIrFiles(loc.path) : CountRigFiles(loc.path);
    n.location = true;
    n.factory = loc.factory;
    n.removable = loc.removable;
    out.push_back(n);
    walk(fs::path(loc.path), 1, maxDepth, loc, out);
  }
  return out;
}

std::vector<std::string> SplitLocations(const std::string& joined) {
  std::vector<std::string> out;
  size_t from = 0;
  while (from <= joined.size()) {
    size_t bar = joined.find('|', from);
    if (bar == std::string::npos) bar = joined.size();
    const std::string part = stripTrailingSeparators(joined.substr(from, bar - from));
    if (!part.empty()) out.push_back(part);
    from = bar + 1;
  }
  return out;
}

std::string JoinLocations(const std::vector<std::string>& paths) {
  std::string s;
  for (const auto& p : paths) {
    if (p.empty()) continue;
    if (!s.empty()) s += '|';
    s += p;
  }
  return s;
}

bool AddLocation(std::vector<std::string>& paths, const std::string& path) {
  const std::string p = stripTrailingSeparators(path);
  if (p.empty() || p.find('|') != std::string::npos) return false;
  if (std::find(paths.begin(), paths.end(), p) != paths.end()) return false;
  paths.push_back(p);
  return true;
}

bool RemoveLocation(std::vector<std::string>& paths, const std::string& path) {
  const std::string p = stripTrailingSeparators(path);
  const auto it = std::find(paths.begin(), paths.end(), p);
  if (it == paths.end()) return false;
  paths.erase(it);
  return true;
}

std::string LocationLabel(const std::string& path) {
  const std::string p = stripTrailingSeparators(path);
  const size_t sep = p.find_last_of("\\/");
  const std::string name = sep == std::string::npos ? p : p.substr(sep + 1);
  if (name != "Rigs" && name != "rigs" && !name.empty()) return name;
  if (sep == std::string::npos) return name;
  const std::string up = p.substr(0, sep);
  const size_t s2 = up.find_last_of("\\/");
  const std::string parent = s2 == std::string::npos ? up : up.substr(s2 + 1);
  return parent.empty() ? name : parent + "/" + name;
}

}  // namespace kernamp
