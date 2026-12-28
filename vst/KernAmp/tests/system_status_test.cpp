// system_status_test: battery and CPU use (linux/SystemStatus.h) from made-up kernel files, no firmware.
#include "SystemStatus.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>

#include <unistd.h>

namespace fs = std::filesystem;
using kernamp::SystemMonitor;
using kernamp::SystemReader;
using kernamp::SystemStatus;

static int g_fail = 0, g_pass = 0;
#define CHECK(c, ...) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void Put(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p) << text;
}
static void Supply(const fs::path& root, const std::string& name, const std::map<std::string, std::string>& v) {
  fs::remove_all(root / "sys/class/power_supply" / name);
  for (const auto& e : v) Put(root / "sys/class/power_supply" / name / e.first, e.second + "\n");
}
static SystemStatus Battery(const fs::path& root) {
  SystemStatus s;
  SystemReader(root.string()).Battery(s);
  return s;
}

int main() {
  const fs::path t = fs::temp_directory_path() / ("kernamp_system_status_" + std::to_string(getpid()));

  {  // battery
    const fs::path r = t / "battery";
    fs::create_directories(r);
    CHECK(Battery(r).battery == -1, "no power_supply folder: %d", Battery(r).battery);
    Supply(r, "a-usb", {{"type", "USB"}, {"online", "1"}, {"capacity", "77"}});
    Supply(r, "b-keyboard", {{"type", "Battery"}, {"scope", "Device"}, {"present", "1"}, {"capacity", "55"}, {"status", "Discharging"}});
    CHECK(Battery(r).battery == -1, "charger and keyboard only: %d", Battery(r).battery);
    Supply(r, "c-empty-bay", {{"type", "Battery"}, {"present", "0"}, {"capacity", "0"}});
    Supply(r, "d-no-gauge", {{"type", "Battery"}, {"status", "Discharging"}});
    CHECK(Battery(r).battery == -1, "nothing usable: %d", Battery(r).battery);
    const std::map<std::string, bool> states{{"Charging", true}, {"Full", true}, {"Discharging", false}, {"Not charging", false}, {"Unknown", false}};
    for (const auto& st : states) {
      Supply(r, "e-phone", {{"type", "Battery"}, {"present", "1"}, {"capacity", "42"}, {"status", st.first}});
      const SystemStatus s = Battery(r);
      CHECK(s.battery == 42 && s.charging == st.second, "%s: %d %d", st.first.c_str(), s.battery, s.charging);
    }
    Supply(r, "e-phone", {{"type", "Battery"}, {"capacity", "104"}, {"status", "Full"}});
    CHECK(Battery(r).battery == 100, "over 100: %d", Battery(r).battery);
  }

  {  // CPU: user nice system idle iowait irq softirq steal guest guest_nice
    const fs::path r = t / "cpu";
    for (int c = 0; c < 3; ++c) Put(r / ("sys/devices/system/cpu/cpu" + std::to_string(c) + "/cpu_capacity"), c < 2 ? "206\n" : "1024\n");
    SystemReader reader(r.string());
    SystemStatus s;
    Put(r / "proc/stat", "cpu  300 0 0 700 0 0 0 0 0 0\ncpu0 100 0 0 200 0 0 0 0 0 0\ncpu1 100 0 0 200 50 0 0 0 0 0\ncpu2 100 0 0 300 0 0 0 0 0 0\nintr 5 cpu9\n");
    reader.Cpu(s);
    CHECK(s.cpu == -1 && s.cores.empty(), "first reading has no result: %d", s.cpu);
    CHECK(s.size == (std::vector<int>{206, 206, 1024}), "capacities: %zu", s.size.size());
    // core 0: 25 of 100 busy (nice, system, irq, softirq, steal count; guest does not again); core 1: iowait went back; core 2: full
    Put(r / "proc/stat", "cpu  425 0 0 875 0 0 0 0 0 0\ncpu0 105 5 5 270 5 5 3 2 90 0\ncpu1 100 0 0 300 40 0 0 0 0 0\ncpu2 200 0 0 300 0 0 0 0 0 0\nintr 5\n");
    reader.Cpu(s);
    CHECK(s.cpu == 42, "all cores: %d, want 42", s.cpu);
    CHECK(s.cores == (std::vector<int>{25, 0, 100}), "cores: %d %d %d", s.cores[0], s.cores[1], s.cores[2]);
    // core 1 is switched off, then comes back
    Put(r / "proc/stat", "cpu  525 0 0 975 0 0 0 0 0 0\ncpu0 155 5 5 320 5 5 3 2 0 0\ncpu2 200 0 0 400 0 0 0 0 0 0\n");
    reader.Cpu(s);
    CHECK(s.cores == (std::vector<int>{50, -1, 0}), "core 1 off: %d %d %d", s.cores[0], s.cores[1], s.cores[2]);
    Put(r / "proc/stat", "cpu  600 0 0 1100 0 0 0 0 0 0\ncpu0 155 5 5 420 5 5 3 2 0 0\ncpu1 150 0 0 350 40 0 0 0 0 0\ncpu2 300 0 0 400 0 0 0 0 0 0\n");
    reader.Cpu(s);
    CHECK(s.cores == (std::vector<int>{0, 0, 100}), "core 1 back: %d %d %d", s.cores[0], s.cores[1], s.cores[2]);
    // nothing passed between two readings
    reader.Cpu(s);
    CHECK(s.cpu == 0 && s.cores == (std::vector<int>{0, 0, 0}), "no time passed: %d", s.cpu);
    SystemReader none((t / "nowhere").string());
    SystemStatus e;
    none.Cpu(e);
    none.Cpu(e);
    CHECK(e.cpu == -1 && e.cores.empty() && e.size.empty(), "no /proc: %d", e.cpu);
  }

  {  // the thread: a result, a version that stands still with the values, a quick end
    using clk = std::chrono::steady_clock;
    const fs::path r = t / "monitor";
    Supply(r, "phone", {{"type", "Battery"}, {"capacity", "9"}, {"status", "Discharging"}});
    Put(r / "proc/stat", "cpu  100 0 0 100 0 0 0 0 0 0\ncpu0 100 0 0 100 0 0 0 0 0 0\n");
    const auto start = clk::now();
    clk::time_point end;
    {
      SystemMonitor m(r.string());
      while (m.Get().cpu < 0 && clk::now() - start < std::chrono::seconds(10)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
      const uint32_t v = m.Version();
      CHECK(m.Get().battery == 9 && m.Get().cpu == 0 && v > 0, "monitor: %d%% cpu %d version %u", m.Get().battery, m.Get().cpu, v);
      std::this_thread::sleep_for(std::chrono::milliseconds(1300));
      CHECK(m.Version() == v, "version moved without a change");
      end = clk::now();
    }
    CHECK(clk::now() - end < std::chrono::milliseconds(500), "slow end");
  }

  fs::remove_all(t);
  printf("%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
