// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
//
// MIDI input on Linux: every raw MIDI port (USB floorboards, a MIDI socket on the audio interface), opened as it is
// plugged in. Raw MIDI, not the ALSA sequencer: phone kernels are often built without CONFIG_SND_SEQUENCER.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

namespace kernamp {

class MidiIn {
 public:
  using Message = std::function<void(uint8_t status, uint8_t d1, uint8_t d2)>;   // channel messages, one thread
  explicit MidiIn(Message m) : m_message(std::move(m)) {}
  ~MidiIn() { Stop(); }
  void Start();
  void Stop();
  int Ports() const { return m_ports.load(std::memory_order_relaxed); }

 private:
  void Run();
  Message m_message;
  std::thread m_thread;
  std::atomic<bool> m_stop{false};
  std::atomic<int> m_ports{0};
};

}  // namespace kernamp
