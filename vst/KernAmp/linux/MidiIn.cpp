// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
#include "MidiIn.h"

#include <alsa/asoundlib.h>
#include <poll.h>

#include <chrono>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace kernamp {

namespace {

// Bytes -> channel messages: running status, real-time bytes anywhere, SysEx skipped.
struct Parser {
  uint8_t status = 0, d1 = 0;
  bool have1 = false;
  template <class F> void Byte(uint8_t b, F&& out) {
    if (b >= 0xF8) return;
    if (b & 0x80) { status = b < 0xF0 ? b : 0; have1 = false; return; }
    if (!status) return;
    const uint8_t kind = status & 0xF0;
    if (kind == 0xC0 || kind == 0xD0) { out(status, b, (uint8_t)0); return; }
    if (!have1) { d1 = b; have1 = true; return; }
    have1 = false;
    out(status, d1, b);
  }
};

struct Port {
  snd_rawmidi_t* h = nullptr;
  Parser parser;
};

std::vector<std::string> ListPorts() {
  std::vector<std::string> v;
  for (int c = -1; snd_card_next(&c) == 0 && c >= 0;) {
    snd_ctl_t* ctl = nullptr;
    const std::string hw = "hw:" + std::to_string(c);
    if (snd_ctl_open(&ctl, hw.c_str(), 0) < 0) continue;
    for (int d = -1; snd_ctl_rawmidi_next_device(ctl, &d) == 0 && d >= 0;) v.push_back(hw + "," + std::to_string(d));
    snd_ctl_close(ctl);
  }
  return v;
}

}  // namespace

void MidiIn::Start() {
  m_stop = false;
  m_thread = std::thread([this] { Run(); });
}

void MidiIn::Stop() {
  m_stop = true;
  if (m_thread.joinable()) m_thread.join();
}

void MidiIn::Run() {
  std::map<std::string, Port> ports;
  auto nextScan = std::chrono::steady_clock::now();
  while (!m_stop) {
    if (std::chrono::steady_clock::now() >= nextScan) {
      nextScan = std::chrono::steady_clock::now() + std::chrono::seconds(1);
      for (const std::string& p : ListPorts())
        if (!ports.count(p)) {
          Port port;
          if (snd_rawmidi_open(&port.h, nullptr, p.c_str(), SND_RAWMIDI_NONBLOCK) < 0) continue;
          fprintf(stderr, "kernamp: MIDI in %s\n", p.c_str());
          ports[p] = port;
        }
      m_ports.store((int)ports.size(), std::memory_order_relaxed);
    }
    std::vector<pollfd> fds;
    for (auto& p : ports) {
      const size_t at = fds.size(), n = (size_t)snd_rawmidi_poll_descriptors_count(p.second.h);
      fds.resize(at + n);
      snd_rawmidi_poll_descriptors(p.second.h, &fds[at], (unsigned)n);
    }
    poll(fds.data(), fds.size(), 200);
    for (auto it = ports.begin(); it != ports.end();) {
      uint8_t buf[256];
      const ssize_t n = snd_rawmidi_read(it->second.h, buf, sizeof buf);
      for (ssize_t i = 0; i < n; ++i) it->second.parser.Byte(buf[i], m_message);
      if (n < 0 && n != -EAGAIN) {   // unplugged
        fprintf(stderr, "kernamp: MIDI in %s closed\n", it->first.c_str());
        snd_rawmidi_close(it->second.h);
        it = ports.erase(it);
      } else {
        ++it;
      }
    }
  }
  for (auto& p : ports) snd_rawmidi_close(p.second.h);
}

}  // namespace kernamp
