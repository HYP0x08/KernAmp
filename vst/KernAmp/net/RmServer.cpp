// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
// RmSocketApi.h first: on Windows winsock2.h must precede any windows.h
#include "net/RmSocketApi.h"
#include "net/RmServer.h"

#include <chrono>
#include <cstring>
#include <map>

// Platform differences (Winsock vs BSD sockets, 2026-11-19) are in net/RmSocket.{h,cpp}; this file has no
// #ifdef. Buffers are cast to char* and option values to const char* for Winsock (BSD takes void*).

namespace kernamp { namespace rmnet {

namespace {

std::mutex g_claimMx;
const void* g_claimOwner = nullptr;

SocketHandle udpSocket(uint32_t bindAddr, int port) {
  const SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, 0);
  if (s == kNoSocket) return kNoSocket;
  int one = 1;
  ShareUdpPort(s);   // SO_REUSEADDR (+ SO_REUSEPORT on BSD): RM binds 5727 the same way (0x58268)
  setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&one, sizeof one);
  UdpIgnoreConnReset(s);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)port);
  a.sin_addr.s_addr = bindAddr;
  if (::bind(s, (sockaddr*)&a, sizeof a) != 0) { CloseSocket(s); return kNoSocket; }
  return s;
}

}  // namespace

bool RmServer::TryClaim(const void* owner) {
  std::lock_guard<std::mutex> g(g_claimMx);
  if (g_claimOwner && g_claimOwner != owner) return false;
  g_claimOwner = owner;
  return true;
}

void RmServer::Release(const void* owner) {
  std::lock_guard<std::mutex> g(g_claimMx);
  if (g_claimOwner == owner) g_claimOwner = nullptr;
}

void RmServer::TakeClaim(const void* owner) {
  std::lock_guard<std::mutex> g(g_claimMx);
  g_claimOwner = owner;
}

const void* RmServer::ClaimOwner() {
  std::lock_guard<std::mutex> g(g_claimMx);
  return g_claimOwner;
}

void RmServer::SetIdentity(const RmIdentity& id) {
  std::lock_guard<std::mutex> g(m_mx);
  m_opt.identity = id;
  m_reply = BuildDiscoveryReply(id);
}

bool RmServer::Start(const Options& o, RmBackend* backend, std::string& err) {
  Stop();
  m_opt = o;
  m_backend = backend;
  m_reply = BuildDiscoveryReply(o.identity);
  m_stop = false;
  if (!NetInit()) { err = "WSAStartup failed"; return false; }

  // TCP first: binding it WITHOUT SO_REUSEPORT is what keeps a second process (another DAW, the
  // standalone app) from also claiming to be the device -- it gets EADDRINUSE and stays quiet.
  // (Windows: no SO_REUSEADDR here, it would let that second process bind too -- see RmSocket.h.)
  m_tcp = ::socket(AF_INET, SOCK_STREAM, 0);
  if (m_tcp == kNoSocket) { err = std::string("tcp socket: ") + SocketErrorText(LastSocketError()); return false; }
  ListenerAddrOptions(m_tcp);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)o.port);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (::bind(m_tcp, (sockaddr*)&a, sizeof a) != 0 || ::listen(m_tcp, 2) != 0) {
    err = std::string("tcp ") + std::to_string(o.port) + ": " + SocketErrorText(LastSocketError());
    CloseSocket(m_tcp);
    m_tcp = kNoSocket;
    return false;
  }
  socklen_t al = sizeof a;
  getsockname(m_tcp, (sockaddr*)&a, &al);
  m_boundPort = ntohs(a.sin_port);

  if (o.discovery) {
    m_udp = udpSocket(htonl(INADDR_ANY), o.port);
    if (m_udp == kNoSocket) {
      err = std::string("udp ") + std::to_string(o.port) + ": " + SocketErrorText(LastSocketError());
      CloseSocket(m_tcp);
      m_tcp = kNoSocket;
      return false;
    }
  }
  m_running = true;
  m_tcpThread = std::thread([this] { tcpLoop(); });
  if (m_udp != kNoSocket) m_udpThread = std::thread([this] { udpLoop(); });
  log("server: listening on tcp " + std::to_string(m_boundPort) + (m_udp != kNoSocket ? " + udp discovery" : ""));
  return true;
}

void RmServer::Stop() {
  if (!m_running.load() && !m_tcpThread.joinable() && !m_udpThread.joinable()) return;
  m_stop = true;
  if (m_udpThread.joinable()) m_udpThread.join();
  if (m_tcpThread.joinable()) m_tcpThread.join();
  if (m_udp != kNoSocket) CloseSocket(m_udp);
  if (m_tcp != kNoSocket) CloseSocket(m_tcp);
  m_udp = m_tcp = kNoSocket;
  m_running = false;
  m_inSession = false;
  m_syncDone = false;
  std::lock_guard<std::mutex> g(m_mx);
  m_out.clear();
}

void RmServer::Send(std::vector<uint8_t> msg) {
  if (!m_inSession.load()) return;
  std::lock_guard<std::mutex> g(m_mx);
  if (m_out.size() < 4096) m_out.push_back(std::move(msg));
}

void RmServer::udpLoop() {
  std::vector<Iface> ifs = BroadcastInterfaces();
  auto ifsAt = std::chrono::steady_clock::now();
  std::map<uint32_t, SocketHandle> senders;   // interface address -> socket bound to it (source of our replies)
  // Rig Manager drops a device it has not heard from for 20 s (ProfilerDetector::onIdle, 0x54bf4:
  // 20 000 000 us) -- "Location vanished" in its log, and the session with it. Besides answering every
  // POLL we repeat the reply once a second on our own (beacon).
  //
  // One machine, several interfaces (2026-11-19: en0 192.168.31.x and en1 10.162.49.x): RM polls every
  // broadcast address and keys devices by the reply's source address, so answering on both made it see
  // the same serial at two addresses, and it dropped the session after ~20 s and reconnected to the
  // other address. When the POLL comes from one of our own addresses (RM on this machine) we answer on
  // one interface only -- the first one RM's poll arrived on.
  uint32_t pref = 0;
  int polls = 0, lastErr = 0;
  auto lastBeacon = std::chrono::steady_clock::now(), lastStat = lastBeacon;
  auto reply = [&](const Iface* hit, uint32_t unicastTo) {
    std::vector<uint8_t> r;
    {
      std::lock_guard<std::mutex> g(m_mx);
      r = m_reply;
    }
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)m_opt.port);
    SocketHandle s = m_udp;
    if (hit) {
      auto it = senders.find(hit->addr);
      if (it == senders.end()) it = senders.emplace(hit->addr, udpSocket(hit->addr, m_opt.port)).first;
      if (it->second != kNoSocket) s = it->second;
      dst.sin_addr.s_addr = hit->bcast;
    } else {
      dst.sin_addr.s_addr = unicastTo;   // a routed RM: no shared subnet, unicast works (not our machine)
    }
    if (::sendto(s, (const char*)r.data(), (int)r.size(), 0, (sockaddr*)&dst, sizeof dst) < 0) {
      // EHOSTUNREACH / EPERM on a broadcast usually means macOS' "local network" permission was denied
      const int e = LastSocketError();
      if (e != lastErr) log("discovery: sendto " + IpString(dst.sin_addr.s_addr) + ": " + SocketErrorText(e));
      lastErr = e;
      return false;
    }
    return true;
  };
  uint32_t beacon = 0;   // interface the last answered POLL came in on (local RM: pref; else RM's subnet)
  uint32_t beaconUnicast = 0;   // a routed RM (no shared subnet): its address
  while (!m_stop.load()) {
    const auto now = std::chrono::steady_clock::now();
    if (now - ifsAt > std::chrono::seconds(5)) {
      ifs = BroadcastInterfaces();
      ifsAt = now;
      bool still = false;
      for (const auto& f : ifs) still = still || f.addr == pref;
      if (pref && !still) { log("discovery: interface " + IpString(pref) + " is gone"); pref = beacon = 0; }
    }
    if ((beacon || beaconUnicast) && now - lastBeacon > std::chrono::seconds(1)) {
      lastBeacon = now;
      const Iface* hit = nullptr;
      for (const auto& f : ifs)
        if (f.addr == beacon) hit = &f;
      if (hit || beaconUnicast) reply(hit, beaconUnicast);
    }
    if (now - lastStat > std::chrono::seconds(30)) {
      lastStat = now;
      if (polls) log("discovery: " + std::to_string(polls) + " POLLs in the last 30 s");
      polls = 0;
    }
    if (!WaitReadable(m_udp, 100)) continue;
    uint8_t buf[1600];
    sockaddr_in src{};
    socklen_t sl = sizeof src;
    const auto n = ::recvfrom(m_udp, (char*)buf, (int)sizeof buf, 0, (sockaddr*)&src, &sl);
    if (n <= 0 || !IsDiscoveryPoll(buf, (size_t)n)) continue;
    ++polls;
    const uint32_t from = src.sin_addr.s_addr;
    const Iface* hit = nullptr;
    bool local = false;
    for (const auto& f : ifs) {
      if (f.addr == from) local = true;
      if (!hit && (from & f.mask) == (f.addr & f.mask)) hit = &f;
    }
    if (local) {
      if (!pref && hit) {
        pref = hit->addr;
        log("discovery: Rig Manager on this machine, answering on " + hit->name + " " + IpString(pref));
      }
      if (!hit || hit->addr != pref) continue;
    }
    if (reply(hit, from) && !local && polls <= 2) log("discovery: POLL from " + IpString(from) + " answered");
    beacon = hit ? hit->addr : 0;
    beaconUnicast = hit ? 0 : from;
  }
  for (auto& kv : senders)
    if (kv.second != kNoSocket) CloseSocket(kv.second);
}

void RmServer::tcpLoop() {
  while (!m_stop.load()) {
    if (!WaitReadable(m_tcp, 100)) continue;
    sockaddr_in peer{};
    socklen_t pl = sizeof peer;
    const SocketHandle fd = ::accept(m_tcp, (sockaddr*)&peer, &pl);
    if (fd == kNoSocket) continue;
    log("session: connection from " + IpString(peer.sin_addr.s_addr) + ":" + std::to_string(ntohs(peer.sin_port)));
    serve(fd);
    CloseSocket(fd);
    log("session: closed");
  }
}

void RmServer::serve(SocketHandle fd) {
  NoSigPipe(fd);
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
  SetSendTimeoutMs(fd, 2000);   // a timeval on BSD, a DWORD of ms on Windows
  {
    std::lock_guard<std::mutex> g(m_mx);
    m_out.clear();
  }
  m_backend->SessionStarted();
  RmSession session(*m_backend, m_opt.log);
  std::vector<uint8_t> out = session.Start();
  if (!SendAll(fd, out.data(), out.size())) return;
  m_inSession = true;
  m_syncDone = false;
  auto nextChanges = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  uint8_t buf[65536];
  while (!m_stop.load()) {
    const SocketHandle socks[2] = {fd, m_tcp};
    bool in[2], hupErr[2];
    const int r = WaitReadable(socks, 2, 50, in, hupErr);
    if (r > 0 && in[1]) {
      // A new connection while one is open: RM restarted (or crashed) without closing the old one.
      // Serve the newcomer; the old socket is dropped.
      log("session: new connection, dropping the old one");
      break;
    }
    if (r > 0 && (in[0] || hupErr[0])) {
      const auto n = ::recv(fd, (char*)buf, (int)sizeof buf, 0);
      if (n <= 0) {
        log(n == 0 ? "session: peer closed" : std::string("session: recv: ") + SocketErrorText(LastSocketError()));
        break;
      }
      out.clear();
      const bool keep = session.OnBytes(buf, (size_t)n, out);
      if (!out.empty() && !SendAll(fd, out.data(), out.size())) {
        log(std::string("session: send: ") + SocketErrorText(LastSocketError()));
        break;
      }
      if (!keep) break;
    }
    if (session.InProtocol3() && !m_syncDone.load() && session.InitialSyncDone()) {
      m_syncDone = true;
      log("session: RM's initial sync is through");
    }
    if (session.InProtocol3() && std::chrono::steady_clock::now() >= nextChanges) {
      // rigs stored / deleted / copied on the device side (panel STORE, Finder): RM's list follows
      nextChanges = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      for (const auto& c : m_backend->Changes()) {
        log(std::string("tx ") + (c.removed ? "deleted" : "changed") + " section " + std::to_string(c.section) +
            " id " + std::to_string(c.id));
        Send(c.removed ? RmSession::DeletedMessage(c.section, c.id) : RmSession::ChangedMessage(c.section, c.id, c.hash));
      }
    }
    if (session.InProtocol3()) {
      std::vector<std::vector<uint8_t>> q;
      {
        std::lock_guard<std::mutex> g(m_mx);
        q.swap(m_out);
      }
      bool ok = true;
      for (const auto& m : q)
        if (!(ok = SendAll(fd, m.data(), m.size()))) break;
      if (!ok) break;
    }
  }
  m_inSession = false;
}

}}  // namespace kernamp::rmnet
