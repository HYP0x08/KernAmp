// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// kernamp_usbip: exports a software Profiler MK1 USB device over USB/IP, for bringing up a USB
// librarian connection (e.g. a Windows VM running usbip-win2: `usbip attach -r <mac-ip> -b 1-1`).
//
//   kernamp_usbip <unpacked-update-dir> [--bind <addr>] [--port <n>] [--serial <s>] [--name <s>] [--head] [--winusb]
//
// <unpacked-update-dir> is the folder kaos_unpack.py wrote (with CPUV2/profiler.bin). Logs every
// enumeration request and all bulk data to stderr. Stop with Ctrl-C.
#include "KemperUsbDevice.h"
#include "UsbIpServer.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

using namespace kernamp;

static volatile std::sig_atomic_t g_quit = 0;

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: kernamp_usbip <unpacked-update-dir> [--bind addr] [--port n] [--serial s] [--name s] [--head]\n"
                    "  --serial  your unit's serial number (KR... Rack / KP... Head); default: none\n"
                    "  --name    the device name (NAME=); --head reports an MK1 Head instead of a Rack\n"
                    "  --winusb  USB 2.01 + Microsoft OS 2.0 descriptors so Windows binds WinUSB by itself\n");
    return 2;
  }
  std::string bind = "0.0.0.0";
  int port = 3240;
  KemperUsbDevice::Identity id;
  for (int i = 2; i < argc; ++i) {
    if (!strcmp(argv[i], "--bind") && i + 1 < argc) bind = argv[++i];
    else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
    else if (!strcmp(argv[i], "--serial") && i + 1 < argc) id.serial = argv[++i];
    else if (!strcmp(argv[i], "--name") && i + 1 < argc) id.name = argv[++i];
    else if (!strcmp(argv[i], "--head")) id.model = 0;
    else if (!strcmp(argv[i], "--winusb")) id.winusb = true;
  }
  std::mutex logMx;
  auto log = [&](const std::string& s) {
    std::lock_guard<std::mutex> g(logMx);
    const auto t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    fprintf(stderr, "[%.3f] %s\n", t, s.c_str());
  };
  KemperUsbDevice dev;
  std::string err;
  if (!dev.load(argv[1], id, err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
  dev.log = log;
  UsbIpServer srv(dev);
  srv.log = log;
  if (!srv.start(bind, (uint16_t)port, &err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
  log("exporting 133e:0001 as busid 1-1 on " + bind + ":" + std::to_string(port));
  std::signal(SIGINT, [](int) { g_quit = 1; });
  std::signal(SIGTERM, [](int) { g_quit = 1; });
  while (!g_quit) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  srv.stop();
  return 0;
}
