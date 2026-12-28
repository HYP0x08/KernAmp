// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RmLink: the plugin side of the Rig Manager network device (net/RmServer + RmFolderBackend), driven from
// the plugin's UI thread (KernAmp::OnIdle). Kept out of RackEngine so the engine tests do not link the
// network code; it only uses RackEngine's public UI-thread API.
//
// Off until the user turns it on (bottom bar "RM Link", per instance, not saved -- owner, 2026-11-19: the
// plugin runs as several instances, and every connection makes Rig Manager write an autobackup of the
// device). Turning it on in one instance takes the process-wide server over from another (the other one
// turns itself off: one device per process -- RM sees one serial).
// What it does every idle tick while on:
//   - starts the server once the instance has a warmed engine (not while a host scans plugins);
//   - mirrors the plugin into the backend: the rig folder (the browser's folder), firmware dir, MK1/MK2
//     identity, parameter values (PanelModel), the main mode;
//   - applies what Rig Manager asked for: load a rig (RackEngine::SelectRig), parameter writes
//     (PanelModel -- the caller then flushes them to the DSP and the host-mirrored parameters);
//   - reports the plugin's own changes to RM: a rig change as "loaded" (RM refills its edit buffer from
//     its copy of that rig), panel edits as MIDI3 parameter messages -- except the values RM itself just
//     wrote (no echo).
// KERNAMP_NO_RIGMANAGER=1: never, even when turned on. Log: KERNAMP_RMLOG=<file> (both read once).
#pragma once

#include "net/RmFolderBackend.h"
#include "net/RmServer.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace kernamp {

class RackEngine;

class RmLink {
 public:
  explicit RmLink(const void* owner) : m_owner(owner) {}
  ~RmLink();
  // UI thread. True if it changed the panel model (the caller flushes the writes and redraws).
  // `midiCc`: a controller number below 128 (see kFirstParam in RmLink.cpp) -- a MIDI Control Change, for the plug-in's
  // own handler (KernAmp::HandleMidiCC), which does the ones RackEngine cannot (tuner, GAIN).
  bool Idle(RackEngine& rack, const std::function<void(int cc, int value)>& midiCc);
  bool Serving() const { return m_server.Running(); }
  bool Connected() const { return m_server.SessionActive(); }
  // UI thread. On: claims the server (taking it from another instance). Off: stops it, forgets the session.
  void SetEnabled(bool on);
  bool Enabled() const { return m_enabled; }
  // for the status line: what the user should know while it is on
  enum class State { Off, Starting, Error, Waiting, Connected };
  State GetState() const;
  const std::string& LastError() const { return m_startError; }   // State::Error

 private:
  void log(const std::string& s);
  void tryStart(RackEngine& rack);
  void shutDown();   // stop the server, release the claim, reset the session bookkeeping

  const void* m_owner;
  rmnet::RmServer m_server;
  rmnet::RmFolderBackend m_backend;
  bool m_enabled = false;
  bool m_claimed = false;
  std::string m_model;                      // identity the server announces
  std::chrono::steady_clock::time_point m_nextTry{}, m_lastTick{};
  std::string m_startError;
  // reporting
  bool m_wasActive = false;
  std::chrono::steady_clock::time_point m_announceAt{};
  bool m_announcePending = false;
  std::string m_rigPath;                    // rig the model values belong to
  std::map<int, int> m_sent;                // values RM has (as far as we know)
  // RM requests held back until a rig RM asked for is the loaded one
  std::vector<rmnet::RmFolderBackend::Request> m_held;
  bool handlePerfCommand(RackEngine& rack, int id, int value);
  void sendEditBuffer(RackEngine& rack, const std::map<int, int>& values, const std::string& rigPath);
  int m_storeBank = -1, m_storeSlot = -1;   // RM's Target Bank / Slot for Store As (then Actions/Execute 11)
  int m_selPerf = -1;                       // RM's Performance/Index, until its SlotIndex follows
  bool m_editorOn = false, m_dumpPending = false;   // RM's rig editor is open: it gets the edit buffer
  int m_profileSent = 0;                             // RackEngine::NewProfileGeneration last sent to RM
  std::string m_waitRig;
  std::chrono::steady_clock::time_point m_waitUntil{};
};

}  // namespace kernamp
