// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Audio on Linux, made for a phone with a USB audio interface on its USB-C port:
//   - a USB sound card is opened directly through ALSA (full duplex, 44.1 kHz when it can, so the DSP needs no
//     resampling; small periods), as soon as it is plugged in;
//   - without one, the output goes to PipeWire's default sink (the phone's speaker, Bluetooth...) and the input is
//     silent. The built-in microphone is left out on purpose: a high-gain rig fed by it howls through the speaker.
// Which of the two is in use changes while running (plug / unplug); the engine and the rig stay loaded.
//
// Settings: ~/.config/kernamp/audio.conf, lines "key = value" (all optional):
//   device = auto | hw:<card>[,<dev>] | pipewire    auto: the first USB card, else PipeWire
//   rate = 44100          the preferred rate for ALSA
//   period = 64           frames per block
//   periods = 3           the output buffer, in periods (2 = lowest latency)
//   input = 1             the interface input with the guitar (1 = left)
//   return = 2            PROFILER mode: the input with the Return
//   speaker = 256         frames per block through PipeWire
// MENU > Audio... changes them while running (AudioSettingsView).
#pragma once

#include "SpeedTest.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kernamp {

struct AudioConfig {
  std::string device = "auto";
  int rate = 44100;
  int period = 64;
  int periods = 3;
  int input = 1;
  int ret = 2;
  int speaker = 256;
  static AudioConfig Load(const std::string& path);
  bool Save(const std::string& path) const;   // changes the values in the file, keeps its other lines
};

struct AudioCard {
  std::string hw;                // "hw:<id>,<dev>": the same after plugging it in again
  std::string name;
};

struct AudioStatus {
  bool usb = false;              // an ALSA card is in use
  std::string name;              // "Scarlett 2i2 USB", "PipeWire"
  int rate = 0;
  int period = 0;
  int periods = 0;
  double outMs = 0;              // output buffer: how long a sample waits before it leaves the device; 0 = not known yet
  double convMs = 0;             // conversion to and from the DSP's 44.1 kHz (HostRate.h)
  uint64_t xruns = 0;
  double load = 0;               // the longest block of the last second, share of its time (1 = too slow)
  std::string error;             // why the USB card could not be used
};

class AudioIo {
 public:
  // in[0] = guitar, in[1] = Return; out[0..1] = left / right
  using Process = std::function<void(double** in, double** out, int frames)>;
  using Prepare = std::function<void(double rate, int maxBlock)>;

  AudioIo(AudioConfig cfg, Prepare prepare, Process process, std::string cfgPath = "");   // cfgPath: where Configure() saves
  ~AudioIo();
  void Start();
  void Stop();
  AudioStatus Status() const;
  AudioConfig Config() const;                   // as asked for (Status(): what is in use)
  void Configure(const AudioConfig& cfg);       // UI thread: saves it and opens the output again
  static std::vector<AudioCard> Cards();        // USB sound cards plugged in
  SpeedTest& Test() { return m_test; }          // MENU > Speed Test

 private:
  void Run();                                   // manager: picks the device, watches for plugging
  std::string PickAlsa(std::string& name) const;   // "hw:N,0" or empty
  bool RunAlsa(const std::string& hw, const std::string& name);   // until it goes away or Stop(); false = could not open
  struct Pw;                                    // PipeWire playback
  void Render(double** in, double** out, int frames, double rate);   // audio thread: process + load
  double Timed(double** in, double** out, int frames, double rate);  // one block; its share of the time it lasts

  AudioConfig m_cfg;                            // manager; only changed while no audio thread runs
  AudioConfig m_asked;                          // m_mutex
  std::string m_cfgPath;
  std::atomic<bool> m_reopen{false};
  int m_periods;                                // manager / its ALSA thread: m_cfg.periods, more after dropouts
  Prepare m_prepare;
  Process m_process;
  std::thread m_thread;
  std::atomic<bool> m_stop{false};
  mutable std::mutex m_mutex;                   // m_status' strings (never taken on an audio thread)
  AudioStatus m_status;
  std::atomic<uint64_t> m_xruns{0};
  std::atomic<double> m_peak{0.0}, m_load{0.0};
  SpeedTest m_test;
};

// Real-time scheduling for the calling thread: directly when allowed, else through rtkit. Also moves it to the fastest
// core(s): the engine needs a big core (an A510 runs it at 0.6x real time, measured 2026-12-28 on an SM8550).
bool MakeThreadRealtime(std::string* how = nullptr);
// Keeps the whole process off the slow cores (threads started later inherit it).
void UseBigCores();
// While alive, the core the calling thread is pinned to (or `cpu`) runs at `share` of its top clock or faster (see AudioIo.cpp;
// needs the write permission from kernamp-tmpfiles.conf, does nothing without it).
class ClockFloor {
 public:
  explicit ClockFloor(double share, int cpu = -1);
  ~ClockFloor();
  ClockFloor(const ClockFloor&) = delete;
  ClockFloor& operator=(const ClockFloor&) = delete;
  bool Active() const { return !m_path.empty(); }
  static void RestoreStale();   // after a crash: put back what that run had changed
 private:
  std::string m_path;
  long m_old = 0;
};
// Keeps the system awake and the screen from locking it while alive (logind inhibitor).
class StayAwake {
 public:
  StayAwake();
  ~StayAwake();
  bool Ok() const { return m_fd >= 0; }
 private:
  int m_fd = -1;
};

}  // namespace kernamp
