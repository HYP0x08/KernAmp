// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RmServer: makes this process look like a Profiler on the network to Kemper's Rig Manager (experimental: the
// desktop Rig Manager ignores network devices by default) -- protocol notes in research/rm_net/PROTOCOL.md.
//   - UDP 5727: answers RM's "DSCV ... POLL" broadcast with our identity. The reply goes to the subnet
//     BROADCAST address on 5727: RM binds 5727 with SO_REUSEPORT as we do, and on one machine a unicast to
//     5727 lands in our own socket, not RM's. RM tells devices apart by the reply's source address, so each
//     reply is sent from a socket bound to the interface address the POLL came in on.
//   - TCP 5727: one Rig Manager session at a time (RmSession: GateKeeper, then protocol3).
// Threads: one for UDP, one for TCP (accept + the session); both wake every 100 ms to see Stop().
// One server per process: the plugin may have several instances; RM Link is off until the user turns it
// on in one of them (2026-11-19), and turning it on in another takes the claim over (TakeClaim).
// Windows too since 2026-11-19: the platform bits (Winsock, GetAdaptersAddresses, which reuse options a
// port gets there and why) are in net/RmSocket.h; this header stays free of winsock2.h.
#pragma once

#include "net/RmDevice.h"
#include "net/RmSession.h"
#include "net/RmSocket.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kernamp { namespace rmnet {

class RmServer {
 public:
  using Log = std::function<void(const std::string&)>;
  struct Options {
    RmIdentity identity;
    int port = 5727;
    bool discovery = true;      // answer UDP POLLs (tests may only use TCP)
    Log log;                    // any thread; may be empty
  };

  RmServer() = default;
  ~RmServer() { Stop(); }
  RmServer(const RmServer&) = delete;
  RmServer& operator=(const RmServer&) = delete;

  // Binds the sockets and starts the threads. `backend` must outlive Stop(). False (+ err) if the ports
  // are taken (another process is the device already) or sockets fail.
  bool Start(const Options& o, RmBackend* backend, std::string& err);
  void Stop();
  bool Running() const { return m_running.load(); }
  bool SessionActive() const { return m_inSession.load(); }
  bool SyncDone() const { return m_syncDone.load(); }   // RmSession::InitialSyncDone of the current session
  int Port() const { return m_boundPort; }   // the TCP port actually bound (Options::port 0 = any)
  void SetIdentity(const RmIdentity& id);    // e.g. the MK1/MK2 setting changed

  // Device -> RM (any thread): queued, sent by the session thread while a session is in protocol3,
  // dropped otherwise. See RmSession::*Message.
  void Send(std::vector<uint8_t> msg);

  // One server per process: claim / release by an owner token (the plugin instance). Claim succeeds
  // if nobody owns it or `owner` already does.
  static bool TryClaim(const void* owner);
  static void Release(const void* owner);
  // Take the claim over (the user turned RM Link on in this instance): the previous owner sees
  // ClaimOwner() != itself on its next idle tick, stops its server and turns itself off.
  static void TakeClaim(const void* owner);
  static const void* ClaimOwner();

 private:
  void udpLoop();
  void tcpLoop();
  void serve(SocketHandle fd);
  void log(const std::string& s) { if (m_opt.log) m_opt.log(s); }

  Options m_opt;
  RmBackend* m_backend = nullptr;
  std::atomic<bool> m_running{false}, m_stop{false}, m_inSession{false}, m_syncDone{false};
  SocketHandle m_udp = kNoSocket, m_tcp = kNoSocket;
  int m_boundPort = 0;
  std::thread m_udpThread, m_tcpThread;
  std::mutex m_mx;                         // m_out, m_reply
  std::vector<std::vector<uint8_t>> m_out;
  std::vector<uint8_t> m_reply;            // the discovery reply for the current identity
};

}}  // namespace kernamp::rmnet
