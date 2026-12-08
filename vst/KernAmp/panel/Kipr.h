// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Kipr: read a user-supplied .kipr/.krig rig file and (a) turn it into the ARM->DSP boot stream the
// engine loads -- a C++ port of tools/kipr.py + tools/kipr2stream.py, byte-identical output -- and
// (b) expose what the ARM would show on the panel: rig/amp/cab names and the initial parameter values.
//
// File layout (see tools/kipr.py): 'KThd' header, 'KTrk' track, events `<varlen delta> f0 <varlen len>
// <payload> f7`; payload `00 20 33 <product> <device> <func> ...`:
//   func 2  parameter block  <slot> <id_hi> <id_lo> (<val_hi> <val_lo>)*
//   func 3  string           <slot> <id_hi> <id_lo> <text> 00
//   func 4  blob             00 00 <bank> 00 00 <len_hi> <len_lo> <data>
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace kernamp {

class FirmwareUi;

struct KiprRig {
  std::map<int, std::vector<int>> params;      // nrpn (block start) -> values
  // func 8 blocks: the morph targets of the block's parameters (same start, same length as its `params` entry). The
  // ARM interpolates between the two by the morph position and sends the result (RackEngine::applyMorph); the boot
  // stream carries the parameters only.
  std::map<int, std::vector<int>> morph;
  std::map<int, std::vector<uint8_t>> blobs;   // bank -> payload
  std::map<int, std::string> strings;          // string id -> text (ids per ProfMIDI <string id=>)

  // Value of a single parameter `nrpn` if some parameter block in the file covers it.
  bool value(int nrpn, int& out) const;
};

// Parses `bytes`. Returns false (with err) if it is not a .kipr container.
bool ParseKipr(const std::vector<uint8_t>& bytes, KiprRig& rig, std::string& err);

// Builds the full boot stream exactly like `kipr2stream.py --profmidi <fw>/X/ProfMIDI.xml` (slim=false)
// or with --slim (slim=true). Needs the firmware's ProfMIDI unit table, hence FirmwareUi.
// `hwModel`: Global/DSPHardwareModel, the stream's first message -- 2 = Profiler MK1 Head/Rack, 4 = MK2
std::vector<uint8_t> BuildRigStream(const KiprRig& rig, const FirmwareUi& fw, bool slim = false, int hwModel = 2);

// A rig change on a RUNNING engine (2026-11-20), cut from a boot stream above: 16097 (lamport time) = `lamport`,
// then the boot stream's last patch frame (16000=1, payload, 16000=0) and the per-rig messages after it (singles
// below 16000, blob 0x41) -- not the boot-time globals (16004, 16133, 16080 TunerSelected, 16282 DirectOutputSource,
// 16003). The firmware crossfades to the new rig itself, as the real device does (research/rigswitch_probe.cpp).
// `lamport` must grow from load to load (the boot stream uses 129..131). Empty if `bootStream` has no patch frame.
std::vector<uint8_t> RigChangeStream(const std::vector<uint8_t>& bootStream, int lamport);

// True if `bytes` starts like a .kipr container (as opposed to a pre-converted .stream).
bool LooksLikeKipr(const std::vector<uint8_t>& bytes);

// Writes a rig file: `original` (a .kipr/.krig) with the given parameter values (nrpn -> 14-bit value,
// only parameters the file already carries are changed) and string tags (ProfMIDI string id -> text,
// e.g. the rig name) replaced. Every other byte -- header, event order, blobs, unknown events -- is
// kept as it was, so the result is the original rig with exactly those edits. `blobs` (bank -> payload, as
// the DSP sends them after profiling) replace the payload of blob events the file already carries.
bool WriteKipr(const std::vector<uint8_t>& original, const std::map<int, int>& values,
               const std::map<int, std::string>& strings, std::vector<uint8_t>& out, std::string& err,
               const std::map<int, std::vector<uint8_t>>& blobs = {});

}  // namespace kernamp
