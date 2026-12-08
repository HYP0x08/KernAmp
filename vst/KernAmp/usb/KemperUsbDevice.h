// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// KemperUsbDevice: the USB side of a Profiler MK1 (Head / Rack) as a software device for
// UsbIpServer, so a librarian on the USB/IP client machine finds a "connected Profiler".
//
// BYOF: the USB descriptors are not in this repository. They are read at run time from the user's
// unpacked update (CPUV2/profiler.bin, OS 14.2.1 or 14.2.2) at fixed offsets and checked before use (device
// descriptor shape, vendor id, configuration length); a different build is refused.
//
// String table (index: text), as the device builds it: 1 manufacturer, 2 product, 3 serial, 4-15 the
// audio/MIDI interface names, then key=value entries NAME=, OS= (the build line from the image header),
// CPUID=, MAC=, TYPE=, MGR= / DEF= / DEF2= (GUIDs from X/Versions.xml), SYNL=1. The texts come from the
// user's files; the first index past the table stalls -- a librarian reads indices until one fails.
//
// Status: enumeration only. Bulk OUT data is logged; nothing is answered on the bulk IN endpoints
// yet (the librarian protocol is the next step).
#pragma once

#include "UsbIpServer.h"

#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace kernamp {

class KemperUsbDevice : public UsbDevice {
 public:
  // What the device reports about itself in its USB string table (a librarian reads it before talking).
  struct Identity {
    std::string serial;     // the unit's serial number ("KR..." Rack, "KP..." Head); "" = none ("UNDEF")
    std::string name;       // the device name set on the unit (NAME=), may be empty
    int model = 1;          // TYPE= : 0 MK1 Head, 1 MK1 Rack
    // Windows: declare USB 2.01 and serve the firmware's BOS + Microsoft OS 2.0 descriptors (WinUSB,
    // the librarian's DeviceInterfaceGUID), so Windows binds WinUSB by itself. A real MK1 declares
    // USB 1.01 and has no BOS -- this deviates from it, on purpose and only when asked for.
    bool winusb = false;
  };
  // `unpackDir`: the unpacked update (CPUV2/profiler.bin 14.2.1 / 14.2.2, X/Versions.xml)
  bool load(const std::string& unpackDir, const Identity& id, std::string& err);

  // string descriptors beyond those the device descriptor names (index -> text)
  void setString(uint8_t index, const std::string& text) { m_strings[index] = text; }

  std::vector<uint8_t> deviceDescriptor() const override { return m_device; }
  std::vector<uint8_t> configDescriptor() const override { return m_config; }
  std::vector<uint8_t> bosDescriptor() const override { return m_bos; }
  std::string stringDescriptor(uint8_t index) const override;
  bool control(const UsbSetup& s, const std::vector<uint8_t>& out, std::vector<uint8_t>& in) override;
  void bulkOut(uint8_t ep, const uint8_t* data, size_t n) override;
  bool bulkIn(uint8_t ep, size_t maxLen, std::vector<uint8_t>& out) override;
  void attached(bool on) override;

  // queue bytes for a bulk IN endpoint (e.g. 0x82); any thread
  void send(uint8_t ep, const std::vector<uint8_t>& data);
  std::function<void(uint8_t ep, const std::vector<uint8_t>& data)> onBulkOut;   // server thread
  std::function<void(const std::string&)> log;

 private:
  std::vector<uint8_t> m_device, m_config, m_bos, m_msos;   // m_bos / m_msos: winusb mode only
  uint8_t m_msVendorCode = 0;
  std::map<uint8_t, std::string> m_strings;
  std::mutex m_mx;
  std::map<uint8_t, std::deque<std::vector<uint8_t>>> m_in;   // per IN endpoint
};

}  // namespace kernamp
