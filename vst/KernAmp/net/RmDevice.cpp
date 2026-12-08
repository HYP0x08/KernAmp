// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "net/RmDevice.h"

#include <cstring>

namespace kernamp { namespace rmnet {

const char* const kRmEmptyTrackHash = "9D3CA95B3FF9CFB0D721B552F6430E424F78A2ED";

bool MakeIdentity(const std::string& model, const std::map<std::string, std::string>& versions, RmIdentity& out,
                  std::string& err) {
  RmIdentity id = out;
  auto get = [&](const char* k) { auto it = versions.find(k); return it == versions.end() ? std::string() : it->second; };
  id.mgrGuid = get("Rig Manager GUID");
  id.defGuid = get("Definition GUID");
  const std::string ver = get("Version.Number");
  if (id.mgrGuid.empty() || id.defGuid.empty() || ver.empty()) {
    err = "the unpacked update has no X/Versions.xml GUIDs / version";
    return false;
  }
  // The build number is not in Versions.xml's constant nodes; these are the two updates the project
  // works with (README / AGENTS.md md5s). Anything else shows the bare version, which RM accepts too.
  std::string build;
  if (ver == "14.2.1") build = "67566";
  else if (ver == "14.2.2") build = "68644";
  id.swvr = ver;
  id.swvs = build.empty() ? ver : ver + "." + build;
  id.vstr = "Release: " + id.swvs;
  // Serials and TYPE chosen 2026-11-19: MK1 = Profiler Rack ("KR",
  // TYPE 1), MK2 = Profiler Rack MK2 ("RP", TYPE 6).
  if (model == "MK1") { id.serial = "KRDiUWFA8jz"; id.type = "1"; id.name = "KernAmp MK1"; }
  else { id.serial = "RPDiUWFA8jz"; id.type = "6"; id.name = "KernAmp MK2"; }
  out = id;
  return true;
}

std::vector<uint8_t> BuildDiscoveryReply(const RmIdentity& id) {
  std::vector<uint8_t> b = {'D', 'S', 'C', 'V'};
  auto tag = [&](const char* t, const std::string& v) {
    const size_t n = 1 + 4 + v.size();
    if (n > 255) return;
    b.push_back((uint8_t)n);
    b.insert(b.end(), t, t + 4);
    b.insert(b.end(), v.begin(), v.end());
  };
  tag("NAME", id.name);
  tag("OWNR", id.owner);
  tag("SER#", id.serial);
  tag("TYPE", id.type);
  tag("SWVS", id.swvs);
  tag("SWVR", id.swvr);
  tag("VSTR", id.vstr);
  tag("MGR#", id.mgrGuid);
  tag("DEF#", id.defGuid);
  tag("MAC#", id.mac);
  b.push_back(0);
  return b;
}

bool IsDiscoveryPoll(const uint8_t* p, size_t n) {
  if (n < 5 || memcmp(p, "DSCV", 4) != 0) return false;
  size_t i = 4;
  while (i < n && p[i] != 0) {
    const size_t len = p[i];
    if (len < 5 || i + len > n) return false;
    if (memcmp(p + i + 1, "POLL", 4) == 0) return true;
    i += len;
  }
  return false;
}

}}  // namespace kernamp::rmnet
