// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
// Platform shim for RmServer -- see RmSocket.h for what differs on Windows and why.
#include "net/RmSocketApi.h"

#include <cstring>

#ifdef _WIN32
#include <mswsock.h>   // SIO_UDP_CONNRESET
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0   // macOS: SO_NOSIGPIPE on the socket instead; Windows has no SIGPIPE
#endif

namespace kernamp { namespace rmnet {

#ifdef _WIN32

bool NetInit() {
  // Once per process; the result is kept (a failed WSAStartup will not succeed on a retry either).
  static const bool ok = [] {
    WSADATA d;
    return WSAStartup(MAKEWORD(2, 2), &d) == 0;
  }();
  return ok;
}

void CloseSocket(SocketHandle s) { ::closesocket(s); }

int LastSocketError() { return WSAGetLastError(); }

std::string SocketErrorText(int e) {
  char b[256] = {0};
  const DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, (DWORD)e,
                                 MAKELANGID(LANG_ENGLISH, SUBLANG_DEFAULT), b, sizeof b, nullptr);
  std::string s(b, n);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '.')) s.pop_back();
  return (s.empty() ? std::string("error") : s) + " (" + std::to_string(e) + ")";
}

bool WaitReadable(SocketHandle s, int ms) {
  fd_set rd;
  FD_ZERO(&rd);
  FD_SET(s, &rd);
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  return ::select(0, &rd, nullptr, nullptr, &tv) > 0;
}

int WaitReadable(const SocketHandle* s, int n, int ms, bool* in, bool* hupErr) {
  // select(), not WSAPoll: WSAPoll had long-standing bugs (no POLLHUP/POLLERR for failed connects until
  // Windows 10 2004) and select is what Winsock has always done right. A peer's close or a reset makes
  // the socket readable; recv then returns 0 / an error, which is how serve() notices.
  fd_set rd, ex;
  FD_ZERO(&rd);
  FD_ZERO(&ex);
  for (int i = 0; i < n; ++i) {
    FD_SET(s[i], &rd);
    FD_SET(s[i], &ex);
  }
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  const int r = ::select(0, &rd, nullptr, &ex, &tv);
  for (int i = 0; i < n; ++i) {
    in[i] = r > 0 && FD_ISSET(s[i], &rd);
    hupErr[i] = r > 0 && FD_ISSET(s[i], &ex);
  }
  return r;
}

bool SendAll(SocketHandle s, const uint8_t* p, size_t n) {
  while (n > 0) {
    const int chunk = n > 0x40000000 ? 0x40000000 : (int)n;
    const int r = ::send(s, (const char*)p, chunk, 0);
    if (r == SOCKET_ERROR) {
      if (WSAGetLastError() == WSAEINTR) continue;
      return false;
    }
    p += r;
    n -= (size_t)r;
  }
  return true;
}

void NoSigPipe(SocketHandle) {}

void SetSendTimeoutMs(SocketHandle s, int ms) {
  const DWORD v = (DWORD)ms;   // DWORD milliseconds on Windows, not a timeval
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&v, sizeof v);
}

void ShareUdpPort(SocketHandle s) {
  BOOL one = TRUE;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
}

void ListenerAddrOptions(SocketHandle) {}   // default bind = exclusive enough (RmSocket.h)

void UdpIgnoreConnReset(SocketHandle s) {
  BOOL off = FALSE;
  DWORD ret = 0;
  WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &ret, nullptr, nullptr);
}

std::string IpString(uint32_t netOrder) {
  char b[INET_ADDRSTRLEN] = {0};
  in_addr a;
  a.s_addr = netOrder;
  inet_ntop(AF_INET, &a, b, sizeof b);
  return b;
}

std::vector<Iface> BroadcastInterfaces() {
  std::vector<Iface> v;
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG size = 16 * 1024;
  std::vector<unsigned char> buf;
  ULONG ret = ERROR_BUFFER_OVERFLOW;
  for (int tries = 0; tries < 4 && ret == ERROR_BUFFER_OVERFLOW; ++tries) {   // the list can grow in between
    buf.resize(size);
    ret = GetAdaptersAddresses(AF_INET, flags, nullptr, (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
  }
  if (ret != NO_ERROR) return v;
  for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
    // IFF_UP / IFF_LOOPBACK / IFF_BROADCAST of the BSD side: PPP and tunnel adapters are point-to-point
    if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->IfType == IF_TYPE_PPP ||
        a->IfType == IF_TYPE_TUNNEL)
      continue;
    std::string name;
    if (a->FriendlyName) {
      char nb[256] = {0};
      const int k = WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, nb, sizeof nb, nullptr, nullptr);
      if (k > 0) name = nb;
    }
    for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
      if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
      const ULONG len = u->OnLinkPrefixLength;
      if (len < 1 || len > 30) continue;   // /31 and /32 have no broadcast address
      Iface f;
      f.addr = ((sockaddr_in*)u->Address.lpSockaddr)->sin_addr.s_addr;
      f.mask = htonl(0xFFFFFFFFu << (32 - len));
      f.bcast = (f.addr & f.mask) | ~f.mask;
      f.name = name;
      v.push_back(f);
    }
  }
  return v;
}

#else  // BSD sockets: the calls RmServer.cpp made before the Windows port, unchanged

bool NetInit() { return true; }

void CloseSocket(SocketHandle s) { ::close(s); }

int LastSocketError() { return errno; }

std::string SocketErrorText(int e) { return strerror(e); }

bool WaitReadable(SocketHandle s, int ms) {
  pollfd pf{s, POLLIN, 0};
  return ::poll(&pf, 1, ms) > 0;
}

int WaitReadable(const SocketHandle* s, int n, int ms, bool* in, bool* hupErr) {
  pollfd pf[4];
  if (n > 4) n = 4;
  for (int i = 0; i < n; ++i) pf[i] = {s[i], POLLIN, 0};
  const int r = ::poll(pf, (nfds_t)n, ms);
  for (int i = 0; i < n; ++i) {
    in[i] = r > 0 && (pf[i].revents & POLLIN);
    hupErr[i] = r > 0 && (pf[i].revents & (POLLHUP | POLLERR));
  }
  return r;
}

bool SendAll(SocketHandle s, const uint8_t* p, size_t n) {
  while (n > 0) {
    const ssize_t r = ::send(s, p, n, MSG_NOSIGNAL);
    if (r < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    p += r;
    n -= (size_t)r;
  }
  return true;
}

void NoSigPipe(SocketHandle s) {
#ifdef SO_NOSIGPIPE
  // RM can vanish mid-write (it crashes on half-working connections); a SIGPIPE would take the whole
  // DAW down with it.
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#else
  (void)s;
#endif
}

void SetSendTimeoutMs(SocketHandle s, int ms) {
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

void ShareUdpPort(SocketHandle s) {
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef SO_REUSEPORT
  setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);   // RM binds 5727 the same way (0x58268)
#endif
}

void ListenerAddrOptions(SocketHandle s) {
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
}

void UdpIgnoreConnReset(SocketHandle) {}

std::string IpString(uint32_t netOrder) {
  char b[INET_ADDRSTRLEN] = {0};
  in_addr a;
  a.s_addr = netOrder;
  inet_ntop(AF_INET, &a, b, sizeof b);
  return b;
}

std::vector<Iface> BroadcastInterfaces() {
  std::vector<Iface> v;
  ifaddrs* ifs = nullptr;
  if (getifaddrs(&ifs) != 0) return v;
  for (ifaddrs* i = ifs; i; i = i->ifa_next) {
    if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !i->ifa_netmask) continue;
    if ((i->ifa_flags & IFF_UP) == 0 || (i->ifa_flags & IFF_LOOPBACK) || (i->ifa_flags & IFF_BROADCAST) == 0) continue;
    Iface f;
    f.addr = ((sockaddr_in*)i->ifa_addr)->sin_addr.s_addr;
    f.mask = ((sockaddr_in*)i->ifa_netmask)->sin_addr.s_addr;
    f.bcast = (f.addr & f.mask) | ~f.mask;
    f.name = i->ifa_name ? i->ifa_name : "";
    v.push_back(f);
  }
  freeifaddrs(ifs);
  return v;
}

#endif

}}  // namespace kernamp::rmnet
