// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// UsbIpServer: a USB/IP server (the Linux usbip wire protocol, TCP port 3240) that exports ONE
// software USB device -- no hardware, no kernel driver on this side. A USB/IP client (e.g.
// usbip-win2 in a Windows VM, or Linux's vhci-hcd) attaches it, and programs on the client machine
// see a real USB device whose control and bulk transfers end up in a UsbDevice implementation here.
//
// Protocol (all big-endian): OP_REQ_DEVLIST / OP_REQ_IMPORT, then URBs: USBIP_CMD_SUBMIT (control
// transfers on endpoint 0 with the 8-byte setup packet, bulk transfers on the others),
// USBIP_CMD_UNLINK. Bulk IN requests stay pending until the device has data (or are unlinked).
// One client at a time. Interrupt and isochronous endpoints are not supported (the devices this is
// for use control + bulk only).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace kernamp {

struct UsbSetup {
  uint8_t bmRequestType = 0, bRequest = 0;
  uint16_t wValue = 0, wIndex = 0, wLength = 0;
};

// The exported device. Called from the server thread only.
class UsbDevice {
 public:
  virtual ~UsbDevice() = default;
  virtual std::vector<uint8_t> deviceDescriptor() const = 0;   // 18 bytes
  virtual std::vector<uint8_t> configDescriptor() const = 0;   // full configuration (wTotalLength bytes)
  virtual std::string stringDescriptor(uint8_t index) const = 0;   // UTF-8; "" = none (stall)
  virtual std::vector<uint8_t> bosDescriptor() const { return {}; }   // empty = none (stall)
  // Class / vendor control requests (standard ones are handled by the server). Return false to stall;
  // for IN requests fill `in` (at most wLength bytes).
  virtual bool control(const UsbSetup& s, const std::vector<uint8_t>& out, std::vector<uint8_t>& in) {
    (void)s; (void)out; (void)in;
    return false;
  }
  virtual void bulkOut(uint8_t ep, const uint8_t* data, size_t n) = 0;
  // Data for a bulk IN request on `ep` (at most maxLen bytes). Return false while there is none: the
  // request then stays pending and is asked again shortly.
  virtual bool bulkIn(uint8_t ep, size_t maxLen, std::vector<uint8_t>& out) = 0;
  virtual void configured(uint8_t config) { (void)config; }
  virtual void attached(bool on) { (void)on; }   // a client imported / released the device
};

class UsbIpServer {
 public:
  explicit UsbIpServer(UsbDevice& dev, std::string busid = "1-1") : m_dev(dev), m_busid(std::move(busid)) {}
  ~UsbIpServer() { stop(); }

  // Listens on bindAddr:port (e.g. "0.0.0.0" to reach a VM on a host-only / shared network).
  bool start(const std::string& bindAddr = "0.0.0.0", uint16_t port = 3240, std::string* err = nullptr);
  void stop();
  std::function<void(const std::string&)> log;   // diagnostic lines (server thread)

 private:
  void run();
  void serve(int fd);
  bool handleSubmit(int fd, const uint8_t* hdr, std::map<uint32_t, struct Pending>& pending);
  void say(const std::string& s) { if (log) log(s); }

  UsbDevice& m_dev;
  std::string m_busid;
  int m_listen = -1;
  std::atomic<bool> m_stop{false};
  std::thread m_thread;
  uint8_t m_config = 0;
};

}  // namespace kernamp
