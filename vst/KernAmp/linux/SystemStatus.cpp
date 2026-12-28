// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
#include "SystemStatus.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace kernamp {

namespace {
std::string Word(const std::string& path) {   // the first line, empty if there is no such file
  std::ifstream f(path);
  std::string s;
  std::getline(f, s);
  return s;
}
}  // namespace

void SystemReader::Battery(SystemStatus& s) const {
  s.battery = -1;
  s.charging = false;
  std::error_code ec;
  std::vector<std::string> dirs;
  for (std::filesystem::directory_iterator it(m_root + "/sys/class/power_supply", ec), end; !ec && it != end; it.increment(ec)) dirs.push_back(it->path().string());
  std::sort(dirs.begin(), dirs.end());
  for (const std::string& d : dirs) {
    // scope "Device": the battery of a Bluetooth keyboard or pedal, not the phone's
    if (Word(d + "/type") != "Battery" || Word(d + "/scope") == "Device" || Word(d + "/present") == "0") continue;
    const std::string c = Word(d + "/capacity");
    if (c.empty() || c[0] < '0' || c[0] > '9') continue;
    s.battery = std::min(100, atoi(c.c_str()));
    const std::string st = Word(d + "/status");
    s.charging = st == "Charging" || st == "Full";
    return;
  }
}

int SystemReader::Busy(const Times& now, const Times& before) {
  if (now.total <= before.total) return 0;
  const uint64_t total = now.total - before.total, idle = now.idle > before.idle ? std::min(total, now.idle - before.idle) : 0;   // iowait can go back
  return (int)((100 * (total - idle) + total / 2) / total);
}

void SystemReader::Cpu(SystemStatus& s) {
  std::ifstream f(m_root + "/proc/stat");
  std::vector<Times> now;
  for (std::string line; std::getline(f, line) && line.compare(0, 3, "cpu") == 0;) {
    std::istringstream in(line);
    std::string name;
    in >> name;
    const size_t i = name.size() > 3 ? 1 + (size_t)atoi(name.c_str() + 3) : 0;   // "cpu" = all, "cpu3"; a core that is off has no line
    if (i > 1024) break;
    if (now.size() <= i) now.resize(i + 1);
    uint64_t v = 0;
    for (int k = 0; k < 8 && in >> v; ++k) {   // user nice system idle iowait irq softirq steal; the guest times after them are part of user
      now[i].total += v;
      if (k == 3 || k == 4) now[i].idle += v;
    }
  }
  if (!now.empty() && !m_before.empty()) {
    s.cpu = Busy(now[0], m_before[0]);
    s.cores.assign(std::max(now.size(), m_before.size()) - 1, -1);
    for (size_t i = 1; i < now.size(); ++i)
      if (now[i].total) s.cores[i - 1] = i < m_before.size() && m_before[i].total ? Busy(now[i], m_before[i]) : 0;
  }
  if (s.size.empty())
    for (size_t c = 0; c + 1 < now.size(); ++c) {
      const int cap = atoi(Word(m_root + "/sys/devices/system/cpu/cpu" + std::to_string(c) + "/cpu_capacity").c_str());
      if (cap <= 0) { s.size.clear(); break; }
      s.size.push_back(cap);
    }
  m_before = std::move(now);
}

SystemMonitor::SystemMonitor(std::string root) : m_reader(std::move(root)), m_thread([this] { Run(); }) {}

SystemMonitor::~SystemMonitor() {
  { std::lock_guard<std::mutex> l(m_mutex); m_stop = true; }
  m_wake.notify_all();
  m_thread.join();
}

SystemStatus SystemMonitor::Get() const {
  std::lock_guard<std::mutex> l(m_mutex);
  return m_status;
}

void SystemMonitor::Run() {
  SystemStatus s;
  for (int n = 0;; ++n) {
    if (n % 5 == 0) m_reader.Battery(s);   // every 5 s, so plugging the charger in shows soon
    m_reader.Cpu(s);
    std::unique_lock<std::mutex> l(m_mutex);
    if (!(s == m_status)) {
      m_status = s;
      m_version.fetch_add(1, std::memory_order_release);
    }
    if (m_wake.wait_for(l, std::chrono::seconds(1), [this] { return m_stop; })) return;
  }
}

}  // namespace kernamp
