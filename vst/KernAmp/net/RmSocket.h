// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RmSocket: the platform shim under RmServer (2026-11-19, Windows port of the Rig Manager network device).
// Everything that differs between BSD sockets (macOS / Linux) and Winsock lives here and in RmSocket.cpp;
// RmServer.cpp itself has no #ifdef. The POSIX side of every helper is the exact call RmServer made
// before the port (same options, same order), so macOS behaves as it did.
//
// This header does NOT include winsock2.h on purpose: RmServer.h -> RmLink.h is included by KernAmp.cpp,
// where iPlug2 has already pulled in windows.h, and winsock2.h after windows.h is a redefinition storm.
// Code that calls the socket API itself (RmServer.cpp, the tests) includes net/RmSocketApi.h instead.
//
// Windows specifics, and why (MSDN "Using SO_REUSEADDR and SO_EXCLUSIVEADDRUSE"):
//   - TCP listener: NO SO_REUSEADDR. On Windows it does not mean "reuse a TIME_WAIT port" as on BSD, it
//     lets a second socket bind the very same listening port (which one gets a connection is then
//     undefined) -- the "second process gets EADDRINUSE and stays quiet" rule of RmServer::Start would be
//     gone. A default bind already gives that rule on Windows Server 2003+ / Vista+ ("enhanced socket
//     security"): a second default bind gets WSAEADDRINUSE, a second SO_REUSEADDR bind WSAEACCES.
//     SO_EXCLUSIVEADDRUSE is not used either: MSDN warns that a port held that way cannot be bound again
//     until the connections it accepted are gone, which would make RM Link off -> on fail for a while
//     after a session (RmLink retries every 2 s, but the user would see an error).
//   - UDP 5727: SO_REUSEADDR takes the role of SO_REUSEPORT (Windows has none). It only shares the port
//     with a Rig Manager on the same PC if RM ALSO binds with SO_REUSEADDR (the macOS RM uses
//     SO_REUSEPORT, so probably yes, unverified). If RM binds without it first, our bind fails
//     (WSAEACCES) and RM Link shows the error; if we bind first and RM does not share, RM's bind fails.
//     MSDN only promises delivery to every sharing socket for multicast; that broadcasts reach both RM
//     and us is the behaviour seen on BSD and assumed here (unverified on Windows). Also unverified: the
//     per-interface reply sockets share 5727 with the wildcard one and are never read; if Windows hands
//     a broadcast POLL to the socket bound to that interface's address instead of the wildcard one, later
//     POLLs go unseen (the 1 s beacon keeps going, so RM should still keep the device).
//   - SO_SNDTIMEO is a DWORD of milliseconds on Windows, a timeval on BSD: a timeval{2,0} passed to
//     Winsock would read as 2 ms -- hence SetSendTimeoutMs.
//   - No SIGPIPE on Windows (send just fails); errors come from WSAGetLastError(), not errno.
//   - SIO_UDP_CONNRESET off: otherwise an ICMP "port unreachable" for a unicast reply (routed RM that
//     went away) turns into a WSAECONNRESET on the next recvfrom.
//   - WSAStartup once per process (NetInit, from RmServer::Start), never from DllMain; no WSACleanup --
//     the plugin DLL may be loaded by several hosts' scanners and the process ends anyway.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kernamp { namespace rmnet {

#ifdef _WIN32
using SocketHandle = std::uintptr_t;   // == SOCKET (UINT_PTR); RmSocketApi.h static_asserts it
#else
using SocketHandle = int;
#endif
// INVALID_SOCKET on Windows (~0), -1 elsewhere
constexpr SocketHandle kNoSocket = static_cast<SocketHandle>(~static_cast<SocketHandle>(0));

bool NetInit();                       // WSAStartup once (Windows); true elsewhere
void CloseSocket(SocketHandle s);
int LastSocketError();                // errno / WSAGetLastError()
std::string SocketErrorText(int e);   // strerror / FormatMessage

// Wait up to `ms` for `s` to be readable (poll POLLIN). False on timeout or error.
bool WaitReadable(SocketHandle s, int ms);
// Several sockets: returns poll()'s result (> 0 = something ready); per socket, `in[i]` = POLLIN and
// `hupErr[i]` = POLLHUP | POLLERR. Windows: select(); a hang-up shows as readable there (recv returns 0).
int WaitReadable(const SocketHandle* s, int n, int ms, bool* in, bool* hupErr);

bool SendAll(SocketHandle s, const uint8_t* p, size_t n);   // no SIGPIPE; retries EINTR
void NoSigPipe(SocketHandle s);                             // SO_NOSIGPIPE where it exists
void SetSendTimeoutMs(SocketHandle s, int ms);
void ShareUdpPort(SocketHandle s);         // SO_REUSEADDR (+ SO_REUSEPORT on BSD; see above)
void ListenerAddrOptions(SocketHandle s);  // SO_REUSEADDR on BSD; nothing on Windows (see above)
void UdpIgnoreConnReset(SocketHandle s);   // SIO_UDP_CONNRESET off on Windows; nothing elsewhere

std::string IpString(uint32_t netOrder);

// IPv4 interfaces that are up, not loopback, and have a broadcast address (addresses in network order).
// BSD: getifaddrs + IFF_UP / IFF_LOOPBACK / IFF_BROADCAST. Windows: GetAdaptersAddresses, adapters that
// are up and not loopback / PPP / tunnel, prefixes /1 to /30 (no broadcast below that), mask from
// OnLinkPrefixLength; `name` is the adapter's friendly name (UTF-8).
struct Iface { uint32_t addr, mask, bcast; std::string name; };
std::vector<Iface> BroadcastInterfaces();

}}  // namespace kernamp::rmnet
