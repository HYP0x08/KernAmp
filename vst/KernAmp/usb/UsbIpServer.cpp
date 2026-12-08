// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "UsbIpServer.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>

namespace kernamp {

namespace {

constexpr uint16_t kVersion = 0x0111;
constexpr uint16_t OP_REQ_DEVLIST = 0x8005, OP_REP_DEVLIST = 0x0005, OP_REQ_IMPORT = 0x8003, OP_REP_IMPORT = 0x0003;
constexpr uint32_t CMD_SUBMIT = 1, CMD_UNLINK = 2, RET_SUBMIT = 3, RET_UNLINK = 4;
constexpr uint32_t kBusnum = 1, kDevnum = 1, kSpeedFull = 2;   // Linux enum usb_device_speed
constexpr int32_t kEPIPE = -32, kECONNRESET = -104;

void put16(std::vector<uint8_t>& b, uint16_t v) { b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v); }
void put32(std::vector<uint8_t>& b, uint32_t v) { for (int s = 24; s >= 0; s -= 8) b.push_back((uint8_t)(v >> s)); }
uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

bool readAll(int fd, void* buf, size_t n) {
  auto* p = (uint8_t*)buf;
  while (n) {
    const ssize_t r = ::recv(fd, p, n, 0);
    if (r <= 0) { if (r < 0 && errno == EINTR) continue; return false; }
    p += r;
    n -= (size_t)r;
  }
  return true;
}
bool writeAll(int fd, const std::vector<uint8_t>& b) {
  size_t off = 0;
  while (off < b.size()) {
    const ssize_t w = ::send(fd, b.data() + off, b.size() - off, 0);
    if (w <= 0) { if (w < 0 && errno == EINTR) continue; return false; }
    off += (size_t)w;
  }
  return true;
}

std::string hex(const uint8_t* p, size_t n, size_t max = 64) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n && i < max; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; s += ' '; }
  if (n > max) s += "...";
  return s;
}

// UTF-8 -> USB string descriptor (UTF-16LE)
std::vector<uint8_t> stringDesc(const std::string& s) {
  std::vector<uint8_t> o = {0, 3};
  for (size_t i = 0; i < s.size();) {
    uint32_t c = (unsigned char)s[i++];
    if (c >= 0xC0 && i < s.size()) {
      const int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
      c &= 0x3F >> n;
      for (int k = 0; k < n && i < s.size(); ++k) c = (c << 6) | ((unsigned char)s[i++] & 0x3F);
    }
    if (c > 0xFFFF) c = '?';
    o.push_back((uint8_t)c);
    o.push_back((uint8_t)(c >> 8));
  }
  o[0] = (uint8_t)std::min<size_t>(o.size(), 254);
  o.resize(o[0]);
  return o;
}

}  // namespace

struct Pending { uint32_t seq, ep, len; };

bool UsbIpServer::start(const std::string& bindAddr, uint16_t port, std::string* err) {
  stop();
  m_listen = ::socket(AF_INET, SOCK_STREAM, 0);
  if (m_listen < 0) { if (err) *err = "socket failed"; return false; }
  int one = 1;
  setsockopt(m_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  if (inet_pton(AF_INET, bindAddr.c_str(), &a.sin_addr) != 1) { if (err) *err = "bad bind address " + bindAddr; ::close(m_listen); m_listen = -1; return false; }
  if (::bind(m_listen, (sockaddr*)&a, sizeof a) != 0 || ::listen(m_listen, 1) != 0) {
    if (err) *err = std::string("bind/listen ") + bindAddr + ":" + std::to_string(port) + ": " + std::strerror(errno);
    ::close(m_listen);
    m_listen = -1;
    return false;
  }
  m_stop = false;
  m_thread = std::thread([this] { run(); });
  return true;
}

void UsbIpServer::stop() {
  m_stop = true;
  if (m_listen >= 0) { ::shutdown(m_listen, SHUT_RDWR); ::close(m_listen); m_listen = -1; }
  if (m_thread.joinable()) m_thread.join();
}

void UsbIpServer::run() {
  while (!m_stop) {
    pollfd p{m_listen, POLLIN, 0};
    if (::poll(&p, 1, 200) <= 0) continue;
    sockaddr_in peer{};
    socklen_t pl = sizeof peer;
    const int fd = ::accept(m_listen, (sockaddr*)&peer, &pl);
    if (fd < 0) continue;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    char ip[64];
    inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof ip);
    say(std::string("client ") + ip + " connected");
    serve(fd);
    ::close(fd);
    say("client disconnected");
  }
}

void UsbIpServer::serve(int fd) {
  const auto dd = m_dev.deviceDescriptor(), cd = m_dev.configDescriptor();
  if (dd.size() < 18 || cd.size() < 9) { say("device has no descriptors"); return; }
  auto deviceInfo = [&](std::vector<uint8_t>& b, bool withInterfaces) {
    std::string path = "/sys/devices/kernamp/" + m_busid;
    path.resize(256, '\0');
    b.insert(b.end(), path.begin(), path.end());
    std::string bus = m_busid;
    bus.resize(32, '\0');
    b.insert(b.end(), bus.begin(), bus.end());
    put32(b, kBusnum); put32(b, kDevnum); put32(b, kSpeedFull);
    put16(b, (uint16_t)(dd[8] | dd[9] << 8)); put16(b, (uint16_t)(dd[10] | dd[11] << 8)); put16(b, (uint16_t)(dd[12] | dd[13] << 8));
    b.push_back(dd[4]); b.push_back(dd[5]); b.push_back(dd[6]);
    b.push_back(m_config); b.push_back(dd[17]);
    // interfaces (alternate setting 0) from the configuration descriptor
    std::vector<std::array<uint8_t, 3>> ifs;
    for (size_t i = 0; i + 1 < cd.size() && cd[i] >= 2; i += cd[i])
      if (cd[i + 1] == 4 && i + 8 < cd.size() && cd[i + 3] == 0) ifs.push_back({cd[i + 5], cd[i + 6], cd[i + 7]});
    b.push_back((uint8_t)ifs.size());
    if (withInterfaces)
      for (const auto& f : ifs) { b.push_back(f[0]); b.push_back(f[1]); b.push_back(f[2]); b.push_back(0); }
  };

  // ---- operation phase: DEVLIST (then close) or IMPORT (then URBs) ----
  uint8_t op[8];
  if (!readAll(fd, op, 8)) return;
  const uint16_t code = get16(op + 2);
  if (code == OP_REQ_DEVLIST) {
    std::vector<uint8_t> b;
    put16(b, kVersion); put16(b, OP_REP_DEVLIST); put32(b, 0);
    put32(b, 1);
    deviceInfo(b, true);
    writeAll(fd, b);
    say("devlist sent");
    return;
  }
  if (code != OP_REQ_IMPORT) { say("unknown operation " + std::to_string(code)); return; }
  char busid[33] = {};
  if (!readAll(fd, busid, 32)) return;
  std::vector<uint8_t> b;
  put16(b, kVersion); put16(b, OP_REP_IMPORT);
  if (m_busid != busid) {
    put32(b, 1);
    writeAll(fd, b);
    say(std::string("import of unknown busid ") + busid);
    return;
  }
  put32(b, 0);
  deviceInfo(b, false);
  if (!writeAll(fd, b)) return;
  say("device imported");
  m_dev.attached(true);

  // ---- URB phase ----
  std::map<uint32_t, Pending> pending;   // bulk IN requests waiting for data, by seqnum
  while (!m_stop) {
    // complete pending IN requests that now have data
    for (auto it = pending.begin(); it != pending.end();) {
      std::vector<uint8_t> data;
      if (!m_dev.bulkIn((uint8_t)(0x80 | it->second.ep), it->second.len, data)) { ++it; continue; }
      if (data.size() > it->second.len) data.resize(it->second.len);
      std::vector<uint8_t> r;
      put32(r, RET_SUBMIT); put32(r, it->second.seq); put32(r, 0); put32(r, 0); put32(r, 0);
      put32(r, 0); put32(r, (uint32_t)data.size()); put32(r, 0); put32(r, 0); put32(r, 0);
      for (int k = 0; k < 8; ++k) r.push_back(0);
      r.insert(r.end(), data.begin(), data.end());
      if (!writeAll(fd, r)) { m_dev.attached(false); return; }
      it = pending.erase(it);
    }
    pollfd p{fd, POLLIN, 0};
    const int pr = ::poll(&p, 1, pending.empty() ? 200 : 2);
    if (pr < 0) break;
    if (pr == 0) continue;
    uint8_t hdr[48];
    if (!readAll(fd, hdr, 48)) break;
    const uint32_t cmd = get32(hdr), seq = get32(hdr + 4);
    if (cmd == CMD_SUBMIT) {
      if (!handleSubmit(fd, hdr, pending)) break;
    } else if (cmd == CMD_UNLINK) {
      const uint32_t victim = get32(hdr + 20);
      const bool found = pending.erase(victim) != 0;
      std::vector<uint8_t> r;
      put32(r, RET_UNLINK); put32(r, seq); put32(r, 0); put32(r, 0); put32(r, 0);
      put32(r, (uint32_t)(found ? kECONNRESET : 0));
      for (int k = 0; k < 24; ++k) r.push_back(0);
      if (!writeAll(fd, r)) break;
    } else {
      say("unknown URB command " + std::to_string(cmd));
      break;
    }
  }
  m_dev.attached(false);
}

bool UsbIpServer::handleSubmit(int fd, const uint8_t* hdr, std::map<uint32_t, Pending>& pending) {
  const uint32_t seq = get32(hdr + 4), dir = get32(hdr + 12), ep = get32(hdr + 16);
  const uint32_t len = get32(hdr + 24);
  const uint32_t nIso = get32(hdr + 32);
  const uint8_t* sp = hdr + 40;
  std::vector<uint8_t> out;
  if (dir == 0 && len) {
    out.resize(len);
    if (!readAll(fd, out.data(), len)) return false;
  }
  if (nIso != 0 && nIso != 0xFFFFFFFFu) {   // isochronous: descriptors follow; not supported
    std::vector<uint8_t> skip((size_t)nIso * 16);
    if (!readAll(fd, skip.data(), skip.size())) return false;
  }
  int32_t status = 0;
  std::vector<uint8_t> in;
  if (ep == 0) {
    UsbSetup s;
    s.bmRequestType = sp[0]; s.bRequest = sp[1];
    s.wValue = (uint16_t)(sp[2] | sp[3] << 8); s.wIndex = (uint16_t)(sp[4] | sp[5] << 8); s.wLength = (uint16_t)(sp[6] | sp[7] << 8);
    const uint8_t type = s.bmRequestType & 0x60;
    bool ok = true;
    if (type == 0x00 && s.bRequest == 6 && (s.bmRequestType & 0x80)) {   // GET_DESCRIPTOR
      const uint8_t dt = (uint8_t)(s.wValue >> 8), di = (uint8_t)s.wValue;
      if (dt == 1) in = m_dev.deviceDescriptor();
      else if (dt == 2) in = m_dev.configDescriptor();
      else if (dt == 3) {
        if (di == 0) in = {4, 3, 0x09, 0x04};   // LANGID: English (US)
        else {
          const std::string t = m_dev.stringDescriptor(di);
          if (t.empty()) ok = false;
          else in = stringDesc(t);
        }
      } else if (dt == 15) {   // BOS
        in = m_dev.bosDescriptor();
        ok = !in.empty();
      } else ok = false;
      say("GET_DESCRIPTOR type " + std::to_string(dt) + " index " + std::to_string(di) + " len " + std::to_string(s.wLength) + (ok ? "" : " -> stall"));
    } else if (type == 0x00 && s.bRequest == 9 && s.bmRequestType == 0x00) {   // SET_CONFIGURATION
      m_config = (uint8_t)s.wValue;
      m_dev.configured(m_config);
      say("SET_CONFIGURATION " + std::to_string(m_config));
    } else if (type == 0x00 && s.bRequest == 8 && s.bmRequestType == 0x80) {   // GET_CONFIGURATION
      in = {m_config};
    } else if (type == 0x00 && s.bRequest == 0) {                                // GET_STATUS
      in = {0, 0};
    } else if (type == 0x00 && (s.bRequest == 11 || s.bRequest == 1 || s.bRequest == 3)) {   // SET_INTERFACE / CLEAR / SET_FEATURE
      say("standard request " + std::to_string(s.bRequest) + " wValue " + std::to_string(s.wValue) + " wIndex " + std::to_string(s.wIndex));
    } else if (type == 0x00 && s.bRequest == 10) {                               // GET_INTERFACE
      in = {0};
    } else {
      ok = m_dev.control(s, out, in);
      char b[160];
      snprintf(b, sizeof b, "control %02x %02x wValue %04x wIndex %04x wLength %u -> %s", s.bmRequestType, s.bRequest,
               s.wValue, s.wIndex, s.wLength, ok ? "ok" : "stall");
      say(b);
    }
    if (!ok) { status = kEPIPE; in.clear(); }
    if (in.size() > s.wLength) in.resize(s.wLength);
  } else if (dir == 0) {   // bulk OUT
    m_dev.bulkOut((uint8_t)ep, out.data(), out.size());
  } else {                 // bulk IN: wait for data
    std::vector<uint8_t> data;
    if (!m_dev.bulkIn((uint8_t)(0x80 | ep), len, data)) {
      pending[seq] = Pending{seq, ep, len};
      return true;
    }
    in.swap(data);
    if (in.size() > len) in.resize(len);
  }
  std::vector<uint8_t> r;
  put32(r, RET_SUBMIT); put32(r, seq); put32(r, 0); put32(r, 0); put32(r, 0);
  put32(r, (uint32_t)status);
  put32(r, dir == 0 ? (uint32_t)out.size() : (uint32_t)in.size());
  put32(r, 0); put32(r, 0); put32(r, 0);
  for (int k = 0; k < 8; ++k) r.push_back(0);
  if (dir != 0) r.insert(r.end(), in.begin(), in.end());
  return writeAll(fd, r);
}

}  // namespace kernamp
