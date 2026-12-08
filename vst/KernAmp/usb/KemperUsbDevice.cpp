// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "KemperUsbDevice.h"

#include "../panel/Cbor.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>

namespace kernamp {

namespace {

// 14.2.1 CPUV2/profiler.bin (file offsets; the program loads at 0xA0000000)
constexpr size_t kDeviceDesc = 0xA13DC0;     // PID 0x0001 set ("no standard audio": MK1 Head / Rack)
constexpr size_t kConfigDesc = 0xA13DD2;
constexpr size_t kStrManufacturer = 0xB0B884, kStrProduct = 0xB023EC, kStrNoSerial = 0xB4FB18;
// the rest of the string table, in index order from 4 (key prefixes end in '=')
constexpr size_t kStrAudioIf = 0xB53578, kStrApp = 0xB535A0, kStrPort[4] = {0xB535B4, 0xB535C0, 0xB535CC, 0xB535D8},
                 kStrOutput = 0xB535E4, kStrInput = 0xB535F4, kKeyName = 0xB53570, kKeyOs = 0xB4FB04,
                 kKeyCpuId = 0xB4FB08, kKeyMac = 0xB4FB10, kKeyType = 0xB53604, kKeyMgr = 0xB4FB20, kKeyDef = 0xB4FB28,
                 kKeyDef2 = 0xB4FB30, kStrSynl = 0xB554C0;
constexpr size_t kImageHeaderBuild = 0x214;
// BOS (USB 2.0 extension + Microsoft OS 2.0 platform capability) and the MS OS 2.0 descriptor set
// (single function: set header, configuration / function subset headers, compatible ID, registry
// property) the firmware serves with its USB 2.01 device descriptors
constexpr size_t kBos = 0xA1403C, kMsOsSet = 0xA1408C;   // "Release: <version>.<build>" in the image header (not moved)

// X/Versions.xml (CBOR): constant nodes [2, name, value] -> value of the one called `name`, "\{...\}"
// unescaped to "{...}"
std::string versionsConst(const std::string& path, const std::string& name) {
  std::ifstream f(path, std::ios::binary);
  const std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  cbor::Reader r(raw.data(), raw.size());
  std::vector<cbor::Value> items;
  while (!r.atEnd() && r.ok()) items.push_back(r.read());
  const std::vector<cbor::Value>* strings = nullptr;
  for (const auto& it : items) if (it.isArray() && !it.a.empty() && it.a[0].isText()) { strings = &it.a; break; }
  if (!strings) return {};
  auto text = [&](const cbor::Value& v) -> std::string {
    return v.isInt() && v.i >= 0 && (size_t)v.i < strings->size() && (*strings)[(size_t)v.i].isText() ? (*strings)[(size_t)v.i].s : std::string();
  };
  std::string found;
  std::function<void(const cbor::Value&)> walk = [&](const cbor::Value& v) {
    if (!v.isArray() || !found.empty()) return;
    if (v.a.size() >= 3 && v.a[0].isInt() && v.a[0].i == 2 && text(v.a[1]) == name) {
      for (char c : text(v.a[2])) if (c != '\\') found += c;
      return;
    }
    for (const auto& c : v.a) walk(c);
  };
  for (const auto& it : items) walk(it);
  return found;
}

std::string cstr(const std::vector<uint8_t>& b, size_t off) {
  std::string s;
  for (size_t i = off; i < b.size() && b[i] && s.size() < 64; ++i) s += (char)b[i];
  return s;
}

std::string hex(const uint8_t* p, size_t n, size_t max = 96) {
  std::string s;
  char t[4];
  for (size_t i = 0; i < n && i < max; ++i) { snprintf(t, sizeof t, "%02x ", p[i]); s += t; }
  if (n > max) s += "...";
  return s;
}

}  // namespace

bool KemperUsbDevice::load(const std::string& unpackDir, const Identity& id, std::string& err) {
  const std::string path = unpackDir + "/CPUV2/profiler.bin";
  std::ifstream f(path, std::ios::binary);
  if (!f) { err = "cannot read " + path; return false; }
  const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < kStrNoSerial + 8) { err = "profiler.bin too small"; return false; }
  // 14.2.1, or 14.2.2 with the data 0x2A8 bytes further on: the first that has the expected shape
  size_t D = 0;
  for (const size_t delta : {(size_t)0, (size_t)0x2A8})
    if (b.size() > kStrNoSerial + delta + 8 && b[kDeviceDesc + delta] == 18 && b[kDeviceDesc + delta + 1] == 1 &&
        b[kDeviceDesc + delta + 8] == 0x3E && b[kDeviceDesc + delta + 9] == 0x13) { D = delta; break; }
  const uint8_t* d = b.data() + D + kDeviceDesc;
  const uint8_t* c = b.data() + D + kConfigDesc;
  const size_t total = (size_t)(c[2] | c[3] << 8);
  // device descriptor of the expected shape: 18 bytes, type 1, vendor 0x133E, product 0x0001, one
  // configuration; configuration: type 2, one vendor-specific interface (class FF), 46 bytes
  if (d[0] != 18 || d[1] != 1 || d[8] != 0x3E || d[9] != 0x13 || d[10] != 0x01 || d[11] != 0x00 || d[17] != 1 ||
      c[0] != 9 || c[1] != 2 || c[4] != 1 || total != 46 || c[9 + 5] != 0xFF) {
    err = "unexpected USB descriptors (not a 14.2.1 / 14.2.2 CPUV2 profiler.bin?)";
    return false;
  }
  m_device.assign(d, d + 18);
  m_config.assign(c, c + total);
  m_strings.clear();
  m_strings[d[14]] = cstr(b, D + kStrManufacturer);
  m_strings[d[15]] = cstr(b, D + kStrProduct);
  m_strings[d[16]] = id.serial.empty() ? cstr(b, D + kStrNoSerial) : id.serial;
  const std::string versions = unpackDir + "/X/Versions.xml";
  const std::string mgr = versionsConst(versions, "Rig Manager GUID"), def = versionsConst(versions, "Definition GUID"),
                    def2 = versionsConst(versions, "iOS Compatibility GUID");
  const std::string build = cstr(b, kImageHeaderBuild);
  if (mgr.empty() || def.empty() || def2.empty() || build.empty() || cstr(b, D + kKeyMgr) != "MGR=") {
    err = "string table data not found (X/Versions.xml GUIDs or the profiler.bin texts)";
    return false;
  }
  uint8_t i = 4;
  m_strings[i++] = cstr(b, D + kStrAudioIf);
  m_strings[i++] = cstr(b, D + kStrApp);
  for (int k = 0; k < 2; ++k) {   // the four ports twice, after each the output / input interface name
    for (size_t port : kStrPort) m_strings[i++] = cstr(b, D + port);
    m_strings[i++] = cstr(b, D + (k == 0 ? kStrOutput : kStrInput));
  }
  m_strings[i++] = cstr(b, D + kKeyName) + id.name;
  m_strings[i++] = cstr(b, D + kKeyOs) + build;
  m_strings[i++] = cstr(b, D + kKeyCpuId) + "0.0.0.0";
  m_strings[i++] = cstr(b, D + kKeyMac) + "00:00:00:00:00:00";
  m_strings[i++] = cstr(b, D + kKeyType) + std::to_string(id.model);
  m_strings[i++] = cstr(b, D + kKeyMgr) + mgr;
  m_strings[i++] = cstr(b, D + kKeyDef) + def;
  m_strings[i++] = cstr(b, D + kKeyDef2) + def2;
  m_strings[i++] = cstr(b, D + kStrSynl);

  m_bos.clear();
  m_msos.clear();
  if (id.winusb) {
    const uint8_t* bos = b.data() + D + kBos;
    const uint8_t* set = b.data() + D + kMsOsSet;
    // expected: BOS 40 bytes with 2 capabilities, the last one MS OS 2.0 (set length at +36, vendor code
    // at +38); set: header (10) + configuration subset (8) + function subset (8) + compatible ID (20)
    // + registry property
    const size_t setLen = (size_t)(bos[36] | bos[37] << 8);
    if (bos[0] != 5 || bos[1] != 0x0F || bos[2] != 40 || bos[4] != 2 || set[0] != 10 || (set[8] | set[9] << 8) != setLen ||
        set[12] != 1 || set[20] != 2 || set[28] != 3 || set[48] != 4 || setLen > 0x400) {
      err = "unexpected BOS / Microsoft OS 2.0 descriptors";
      return false;
    }
    // A single-interface device must not carry the subset headers: keep header + compatible ID +
    // registry property, fix the two length fields, declare USB 2.01
    m_msos.assign(set, set + 10);
    m_msos.insert(m_msos.end(), set + 26, set + setLen);
    m_msos[8] = (uint8_t)m_msos.size();
    m_msos[9] = (uint8_t)(m_msos.size() >> 8);
    m_bos.assign(bos, bos + 40);
    m_bos[36] = m_msos[8];
    m_bos[37] = m_msos[9];
    m_msVendorCode = bos[38];
    m_device[2] = 0x01;
    m_device[3] = 0x02;
  }
  return true;
}

std::string KemperUsbDevice::stringDescriptor(uint8_t index) const {
  auto it = m_strings.find(index);
  return it == m_strings.end() ? std::string() : it->second;
}

bool KemperUsbDevice::control(const UsbSetup& s, const std::vector<uint8_t>& out, std::vector<uint8_t>& in) {
  // Microsoft OS 2.0 descriptor set request (winusb mode): vendor IN, the BOS's vendor code, index 7
  if (!m_msos.empty() && s.bmRequestType == 0xC0 && s.bRequest == m_msVendorCode && s.wIndex == 7) {
    in = m_msos;
    if (log) log("MS OS 2.0 descriptor set (" + std::to_string(in.size()) + " bytes)");
    return true;
  }
  if (log) {
    char b[200];
    snprintf(b, sizeof b, "unhandled control request %02x %02x %04x %04x len %u data %s", s.bmRequestType, s.bRequest,
             s.wValue, s.wIndex, s.wLength, hex(out.data(), out.size()).c_str());
    log(b);
  }
  return false;
}

void KemperUsbDevice::bulkOut(uint8_t ep, const uint8_t* data, size_t n) {
  if (log) log("bulk OUT ep " + std::to_string(ep) + " (" + std::to_string(n) + " bytes): " + hex(data, n));
  if (onBulkOut) onBulkOut(ep, std::vector<uint8_t>(data, data + n));
}

bool KemperUsbDevice::bulkIn(uint8_t ep, size_t maxLen, std::vector<uint8_t>& out) {
  std::lock_guard<std::mutex> g(m_mx);
  auto& q = m_in[ep];
  if (q.empty()) return false;
  auto& front = q.front();
  const size_t n = std::min(maxLen, front.size());
  out.assign(front.begin(), front.begin() + (long)n);
  front.erase(front.begin(), front.begin() + (long)n);
  if (front.empty()) q.pop_front();
  return true;
}

void KemperUsbDevice::send(uint8_t ep, const std::vector<uint8_t>& data) {
  std::lock_guard<std::mutex> g(m_mx);
  m_in[ep].push_back(data);
}

void KemperUsbDevice::attached(bool on) {
  if (log) log(on ? "attached by a USB/IP client" : "released");
  if (!on) {
    std::lock_guard<std::mutex> g(m_mx);
    m_in.clear();
  }
}

}  // namespace kernamp
