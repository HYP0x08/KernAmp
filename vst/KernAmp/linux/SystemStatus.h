// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Battery and CPU use of the phone (owner's request 2026-12-28): the app fills the screen, so the system's own status bar
// with the battery is hidden. SystemReader reads the kernel's files, SystemMonitor does it in a thread, SystemStatusView
// draws it. Plain C++, no iPlug2 (tests/system_status_test.cpp).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kernamp {

struct SystemStatus {
  int battery = -1;          // %, -1 = this machine has none
  bool charging = false;     // or full, on external power
  int cpu = -1;              // busy time of all cores together, %; -1 = not known yet
  std::vector<int> cores;    // the same per core; -1 = the core is off
  std::vector<int> size;     // the cores' capacity (the fastest: 1024), empty = not reported
  bool operator==(const SystemStatus& o) const {
    return battery == o.battery && charging == o.charging && cpu == o.cpu && cores == o.cores && size == o.size;
  }
};

class SystemReader {
 public:
  explicit SystemReader(std::string root = "") : m_root(std::move(root)) {}   // root: a folder with a made-up proc/ and sys/ (tests)
  void Battery(SystemStatus& s) const;
  void Cpu(SystemStatus& s);   // the time since the call before; the first call only takes the start values

 private:
  struct Times { uint64_t total = 0, idle = 0; };
  static int Busy(const Times& now, const Times& before);
  std::string m_root;
  std::vector<Times> m_before;   // [0] = all cores, [1 + n] = core n
};

// A thread of its own: the phone's battery driver asks a coprocessor for every value, 0.7 ms as a rule (measured), but it
// waits up to a second for an answer. The UI thread also carries the MIDI controllers and must not hang on that.
class SystemMonitor {
 public:
  explicit SystemMonitor(std::string root = "");
  ~SystemMonitor();
  uint32_t Version() const { return m_version.load(std::memory_order_acquire); }   // changes with the values
  SystemStatus Get() const;

 private:
  void Run();
  SystemReader m_reader;
  mutable std::mutex m_mutex;
  std::condition_variable m_wake;
  bool m_stop = false;
  SystemStatus m_status;
  std::atomic<uint32_t> m_version{0};
  std::thread m_thread;   // last: it uses the rest
};

}  // namespace kernamp
