// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// rm_server: the plugin's Rig Manager network device without the plugin -- the same RmServer / RmSession /
// RmFolderBackend over a firmware folder and a rig folder, no engine, no GUI, no config.json. For trying
// the protocol against a Rig Manager quickly; everything is logged to stderr.
//
//   rm_server <unpacked update dir> <rig folder> [--model MK1|MK2] [--seconds N] [--port P]
//
// BYOF: the identity's GUIDs and version come from <update>/X/Versions.xml, rigs from the folder.
//
//   rm_server --ifaces
// (2026-11-19, Windows port) Prints the interfaces discovery would answer on (BroadcastInterfaces) and
// sends one datagram over loopback between two UDP sockets on ephemeral ports with the options the
// discovery sockets get -- a check of the platform shim that binds nothing on 5727 and talks to nobody.
#include "net/RmSocketApi.h"   // first: winsock2.h before any windows.h
#include "net/RmFolderBackend.h"
#include "net/RmServer.h"
#include "panel/FirmwareUi.h"
#include "panel/Kipr.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

using namespace kernamp;
using namespace kernamp::rmnet;

static volatile sig_atomic_t g_stop = 0;
static void onSig(int) { g_stop = 1; }

static std::mutex g_logMx;
static void logLine(const std::string& s) {
  std::lock_guard<std::mutex> g(g_logMx);
  static const auto t0 = std::chrono::steady_clock::now();
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  fprintf(stderr, "%8.3f %s\n", t, s.c_str());
  fflush(stderr);
}

static bool readFile(const std::string& p, std::vector<uint8_t>& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if (!f) return false;
  out.clear();
  uint8_t b[65536];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) out.insert(out.end(), b, b + n);
  fclose(f);
  return true;
}

// the rig's own parameter values, nrpn -> value (what the device's edit buffer holds after loading it)
static std::map<int, int> rigParams(const std::string& path, std::map<int, std::string>& strings) {
  std::map<int, int> v;
  std::vector<uint8_t> bytes;
  KiprRig rig;
  std::string err;
  strings.clear();
  if (readFile(path, bytes) && ParseKipr(bytes, rig, err)) {
    for (const auto& kv : rig.params)
      for (size_t k = 0; k < kv.second.size(); ++k) v[kv.first + (int)k] = kv.second[k];
    strings = rig.strings;
  }
  return v;
}

static int ifaceCheck() {
  if (!NetInit()) { fprintf(stderr, "WSAStartup failed\n"); return 1; }
  const auto ifs = BroadcastInterfaces();
  printf("%zu broadcast interface(s)\n", ifs.size());
  for (const auto& f : ifs)
    printf("  %-24s addr %-15s mask %-15s bcast %s\n", f.name.c_str(), IpString(f.addr).c_str(), IpString(f.mask).c_str(),
           IpString(f.bcast).c_str());
  SocketHandle s[2];
  sockaddr_in a[2];
  for (int k = 0; k < 2; ++k) {
    s[k] = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s[k] == kNoSocket) { fprintf(stderr, "socket: %s\n", SocketErrorText(LastSocketError()).c_str()); return 1; }
    ShareUdpPort(s[k]);
    UdpIgnoreConnReset(s[k]);
    a[k] = sockaddr_in{};
    a[k].sin_family = AF_INET;
    a[k].sin_port = 0;   // ephemeral: never 5727
    a[k].sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t l = sizeof a[k];
    if (::bind(s[k], (sockaddr*)&a[k], sizeof a[k]) != 0 || getsockname(s[k], (sockaddr*)&a[k], &l) != 0) {
      fprintf(stderr, "bind: %s\n", SocketErrorText(LastSocketError()).c_str());
      return 1;
    }
  }
  const char msg[] = "DSCV loopback check";
  const bool sent = ::sendto(s[0], msg, (int)sizeof msg, 0, (sockaddr*)&a[1], sizeof a[1]) == (int)sizeof msg;
  char buf[64] = {0};
  sockaddr_in src{};
  socklen_t sl = sizeof src;
  const bool got = sent && WaitReadable(s[1], 1000) &&
                   ::recvfrom(s[1], buf, (int)sizeof buf, 0, (sockaddr*)&src, &sl) == (int)sizeof msg &&
                   !memcmp(buf, msg, sizeof msg) && src.sin_port == a[0].sin_port;
  printf("udp loopback %s:%d -> %d: %s\n", IpString(a[0].sin_addr.s_addr).c_str(), ntohs(a[0].sin_port),
         ntohs(a[1].sin_port), got ? "ok" : "FAILED");
  CloseSocket(s[0]);
  CloseSocket(s[1]);
  return got ? 0 : 1;
}

int main(int argc, char** argv) {
  if (argc == 2 && !strcmp(argv[1], "--ifaces")) return ifaceCheck();
  if (argc < 3) {
    fprintf(stderr, "usage: %s <unpacked update dir> <rig folder> [--model MK1|MK2] [--seconds N] [--port P]\n       %s --ifaces\n", argv[0], argv[0]);
    return 2;
  }
  std::string model = "MK1";
  double seconds = 0;
  int port = 5727;
  for (int i = 3; i + 1 < argc; i += 2) {
    if (!strcmp(argv[i], "--model")) model = argv[i + 1];
    else if (!strcmp(argv[i], "--seconds")) seconds = atof(argv[i + 1]);
    else if (!strcmp(argv[i], "--port")) port = atoi(argv[i + 1]);
  }
  FirmwareUi fw;
  std::string err;
  if (!fw.load(argv[1], err)) { fprintf(stderr, "firmware: %s\n", err.c_str()); return 1; }
  RmServer::Options o;
  if (!MakeIdentity(model, fw.versions(), o.identity, err)) { fprintf(stderr, "identity: %s\n", err.c_str()); return 1; }
  o.port = port;
  o.log = logLine;

  RmFolderBackend backend;
  std::string root = fw.sourceDir();   // .../X
  if (root.size() > 2 && (root.compare(root.size() - 2, 2, "/X") == 0 || root.compare(root.size() - 2, 2, "\\X") == 0))
    root.resize(root.size() - 2);
  backend.SetFirmwareDir(root);
  backend.SetFolder(argv[2]);
  backend.SetNames(o.identity.name, o.identity.owner);
  const auto rigs = backend.List(kSecRigs);
  logLine("rig folder: " + std::to_string(rigs.size()) + " rigs");
  std::map<int, std::string> strings;
  // device state RM asks for at connect: Panel/LCD/Last Selected Main Mode, Panel/LCD/Selected Mode
  // (the firmware's "Main Mode Names": 0 off, 1 tuner, 2 browser, 3 performance, 4 profiling)
  const std::map<int, int> deviceState = {{16381, 2}, {16382, 2}};
  backend.SetParams(deviceState);

  RmServer server;
  if (!server.Start(o, &backend, err)) { fprintf(stderr, "server: %s\n", err.c_str()); return 1; }
  logLine("identity: " + o.identity.name + " " + o.identity.serial + " TYPE " + o.identity.type + " " + o.identity.vstr);
  signal(SIGINT, onSig);
  signal(SIGTERM, onSig);
  // --commands <file>: lines appended to the file while we run are device-side events sent to RM:
  //   loaded <section> <id> | param <nrpn> <value> | string <id> <text> | changed <section> <id> <hash> |
  //   deleted <section> <id> | loadpath <rig file>  (the device switched rigs: Loaded with its id)
  FILE* cmdFile = nullptr;
  for (int i = 3; i + 1 < argc; i += 2)
    if (!strcmp(argv[i], "--commands")) cmdFile = fopen(argv[i + 1], "a+");
  if (cmdFile) fseek(cmdFile, 0, SEEK_END);
  const auto t0 = std::chrono::steady_clock::now();
  while (!g_stop && (seconds <= 0 || std::chrono::steady_clock::now() - t0 < std::chrono::duration<double>(seconds))) {
    char line[1024];
    while (cmdFile && fgets(line, sizeof line, cmdFile)) {
      std::string l = line;
      while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
      char word[32] = {0};
      int a = 0, b = 0;
      char rest[900] = {0};
      if (sscanf(l.c_str(), "%31s", word) != 1) continue;
      logLine("command: " + l);
      if (!strcmp(word, "loaded") && sscanf(l.c_str(), "%*s %d %d", &a, &b) == 2) server.Send(RmSession::LoadedMessage(a, (uint64_t)b));
      else if (!strcmp(word, "param") && sscanf(l.c_str(), "%*s %d %d", &a, &b) == 2) server.Send(RmSession::ParamMessage(a, b));
      else if (!strcmp(word, "string") && sscanf(l.c_str(), "%*s %d %899[^\n]", &a, rest) == 2) server.Send(RmSession::StringMessage(a, rest));
      else if (!strcmp(word, "changed") && sscanf(l.c_str(), "%*s %d %d %899s", &a, &b, rest) == 3) server.Send(RmSession::ChangedMessage(a, (uint64_t)b, rest));
      else if (!strcmp(word, "deleted") && sscanf(l.c_str(), "%*s %d %d", &a, &b) == 2) server.Send(RmSession::DeletedMessage(a, (uint64_t)b));
      else if (!strcmp(word, "loadpath") && sscanf(l.c_str(), "%*s %899[^\n]", rest) == 1) {
        const uint64_t id = backend.IdForPath(rest);
        logLine("  id " + std::to_string(id));
        server.Send(RmSession::LoadedMessage(kSecRigs, id));
      }
    }
    if (cmdFile) clearerr(cmdFile);
    for (auto& r : backend.TakeRequests()) {
      switch (r.kind) {
        case RmFolderBackend::Request::Kind::LoadRig: {
          logLine("owner: load rig " + r.path);
          {
            std::map<int, int> v = rigParams(r.path, strings);
            v.insert(deviceState.begin(), deviceState.end());
            backend.SetParams(v);
          }
          backend.SetStrings(strings);
          backend.SetCurrentRig(r.path);
          break;
        }
        case RmFolderBackend::Request::Kind::LoadTrack:
          logLine("owner: preview track of " + std::to_string(r.track.size()) + " bytes");
          break;
        case RmFolderBackend::Request::Kind::Param:
          logLine("owner: param " + std::to_string(r.id) + " (" + fw.pathFor(r.id) + ") = " + std::to_string(r.value));
          break;
        case RmFolderBackend::Request::Kind::String:
          logLine("owner: string " + std::to_string(r.id) + " = \"" + r.text + "\"");
          break;
        case RmFolderBackend::Request::Kind::FolderChanged:
          logLine("owner: folder changed (" + r.path + ")");
          break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  server.Stop();
  logLine("stopped");
  return 0;
}
