// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Port of tools/kipr.py + tools/kipr2stream.py. Keep the two in sync: the message order, padding
// rules and constant globals below are the same ones the Python documents (with the reasons), and
// the C++ output must stay byte-identical to the Python's for the same rig + ProfMIDI.xml
// (checked with vst/KernAmp/tests/panel_probe.cpp --stream).
#include "Kipr.h"

#include "FirmwareUi.h"

#include <algorithm>
#include <map>
#include <set>

namespace kernamp {

namespace {

size_t varlen(const std::vector<uint8_t>& b, size_t i, uint32_t& v) {
  v = 0;
  while (i < b.size()) {
    v = (v << 7) | (b[i] & 0x7F);
    if (!(b[i++] & 0x80)) break;
  }
  return i;
}

using Msg = std::vector<uint8_t>;

Msg encBlob(int bank, const std::vector<uint8_t>& payload, int func = 7) {
  const size_t n = payload.size();
  Msg m = {0xF4, (uint8_t)func, 0x00, (uint8_t)bank, (uint8_t)((n >> 7) & 0x7F), (uint8_t)(n & 0x7F)};
  m.insert(m.end(), payload.begin(), payload.end());
  m.push_back(0xF7);
  return m;
}

Msg encMulti(int id, const std::vector<int>& values, int slot = 0, int func = 6) {
  const size_t n = values.size();
  Msg m = {0xF4, (uint8_t)func, (uint8_t)slot, (uint8_t)((id >> 7) & 0x7F), (uint8_t)(id & 0x7F),
           (uint8_t)((n >> 7) & 0x7F), (uint8_t)(n & 0x7F)};
  for (int v : values) { m.push_back((uint8_t)((v >> 7) & 0x7F)); m.push_back((uint8_t)(v & 0x7F)); }
  m.push_back(0xF7);
  return m;
}

Msg encSingle(int id, int value, int slot = 0, int func = 0x0B) {
  return {0xF4, (uint8_t)func, (uint8_t)slot, (uint8_t)((id >> 7) & 0x7F), (uint8_t)(id & 0x7F),
          (uint8_t)((value >> 7) & 0x7F), (uint8_t)(value & 0x7F), 0xF7};
}

// kipr2stream.py: _apply_amp_copy_rules
std::vector<int> ampCopyRules(const std::vector<int>& vals, int target) {
  if ((int)vals.size() >= target) return std::vector<int>(vals.begin(), vals.begin() + target);
  std::vector<int> out(vals);
  out.resize((size_t)target, 0);
  if (target > 23) {
    out[17] = vals.size() > 0 ? vals[0] : 1;      // AmpModelOriginal = Type
    out[18] = 0;
    out[19] = 0;
    out[20] = vals.size() > 4 ? vals[4] : 8192;   // AmpModelGain = Gain
    out[21] = 16383;                              // BrightCabIntensity
    out[22] = 0;
    out[23] = 0;
  }
  return out;
}

// kipr2stream.py: _PARAM_DEFAULTS (fill values for missing tail params, keyed by ProfMIDI name)
int paramDefault(const std::string& name) {
  static const std::map<std::string, int> d = {
      {"BassOriginal", 8192}, {"MiddleOriginal", 8192}, {"TrebleOriginal", 8192}, {"PresenceOriginal", 8192},
      {"TonestackPositionOriginal", 0}, {"ImprintSelectRig", 127}, {"CabLowCut", 0}, {"CabHighCut", 16383},
      {"CabinetResonanceFrequency", 0}, {"CabinetResonanceQFactor", 8192},
      {"CabinetResonanceFrequencyOriginal", 0}, {"CabinetResonanceQFactorOriginal", 0}};
  auto it = d.find(name);
  return it == d.end() ? 0 : it->second;
}

std::vector<int> padValues(int nrpnbase, const std::vector<int>& vals, const FirmwareUi& fw) {
  const int size = fw.unitSize(nrpnbase);
  const int target = size > 0 ? size : (int)vals.size();
  if (nrpnbase == 1280) return ampCopyRules(vals, target);
  if ((int)vals.size() >= target) return std::vector<int>(vals.begin(), vals.begin() + target);
  std::vector<int> out(vals);
  const auto* names = fw.unitParams(nrpnbase);
  for (int i = (int)vals.size(); i < target; ++i)
    out.push_back(names && i < (int)names->size() ? paramDefault((*names)[(size_t)i]) : 0);
  return out;
}

std::vector<Msg> rigPayload(const KiprRig& r, const FirmwareUi& fw) {
  auto get = [&](int n) -> const std::vector<int>* { auto it = r.params.find(n); return it == r.params.end() ? nullptr : &it->second; };
  auto getOr = [&](int n, std::vector<int> def) { const auto* v = get(n); return v ? *v : def; };
  std::vector<Msg> m;
  m.push_back(encMulti(583, padValues(583, getOr(583, {0, 8192, 0, 0}), fw)));
  m.push_back(encSingle(512, get(512) && !get(512)->empty() ? (*get(512))[0] : 7680));
  m.push_back(encSingle(514, get(514) && !get(514)->empty() ? (*get(514))[0] : 0));
  m.push_back(encMulti(513, getOr(513, {8192})));
  m.push_back(encMulti(515, getOr(515, {8192, 64})));
  for (int n : {15104, 15116}) m.push_back(encMulti(n, padValues(n, getOr(n, {}), fw)));
  // Rigs from older OS versions carry their profile as "old blobs" in banks 0x10 / 0x20 (e.g. 1065 bytes, first
  // byte 01). The ARM forwards those to the DSP as well, which converts them when the patch frame closes (P:$324D)
  // and reports v3 blobs back (2026-11-20; until then they were dropped and such rigs played without their own
  // amp and cabinet). Same order as kipr2stream.py.
  for (int bank : {0x31, 0x11, 0x21, 0x10, 0x20}) {
    auto it = r.blobs.find(bank);
    if (it != r.blobs.end()) m.push_back(encBlob(bank, it->second));
  }
  for (int n : {576, 577, 578, 580}) {
    const auto* v = get(n);
    if (v && !v->empty()) m.push_back(encMulti(n, padValues(n, *v, fw)));
  }
  if (const auto* v = get(1152)) if (!v->empty()) m.push_back(encMulti(1152, padValues(1152, *v, fw)));
  for (int n : {1280, 1408, 1536}) m.push_back(encMulti(n, padValues(n, getOr(n, {}), fw)));
  for (int n : {6400, 6528, 6656, 6784, 7168, 7424, 7680, 7808}) m.push_back(encMulti(n, padValues(n, getOr(n, {}), fw)));
  m.push_back(encSingle(512, 7680));
  return m;
}

std::vector<Msg> postRigSettings(bool slim) {
  std::vector<Msg> m;
  m.push_back(encSingle(16000, 2));
  m.push_back(encSingle(512, 7680));
  m.push_back(encSingle(16000, 0));
  if (slim) {
    const int mainVol = (int)(16383 * 0.9);
    m.push_back(encMulti(16256, {mainVol, 8192, 8192, 8192, 16383, 8192, 0, 8192}));
    m.push_back(encMulti(16264, {0}));
    m.push_back(encMulti(16268, {8192, 8192, 8192, 8192, 0, 8192, 8192, 8192, 8192, 16383, 9, 12, 9, 7, 2, 0, 0}));
    m.push_back(encMulti(16287, {8192}));
    m.push_back(encMulti(16288, {0, 0, 0}));
    m.push_back(encMulti(16291, {0}));
    m.push_back(encMulti(16292, {4915, 1}));
    m.push_back(encMulti(16300, {0, 8192}));
    m.push_back(encMulti(16306, {0, 4915}));
    m.push_back(encMulti(16314, {8192, 0, 1, 0, 0, 0}));
    m.push_back(encMulti(16133, {4096, 12}));
    m.push_back(encMulti(16077, {4096}));
  } else {
    m.push_back(encMulti(16320, {0, 0, 0, 0, 3, 0, 0, 1}));
    m.push_back(encMulti(16256, {8192, 8192, 8192, 8192, 16383, 8192, 0, 8192}));
    m.push_back(encMulti(16264, {0}));
    m.push_back(encMulti(16268, {8192, 8192, 8192, 8192, 0, 8192, 8192, 8192, 8192, 16383, 9, 12, 9, 7, 2, 0, 0}));
    m.push_back(encMulti(16287, {8192}));
    m.push_back(encMulti(16288, {0, 0, 0}));
    m.push_back(encMulti(16291, {0}));
    m.push_back(encMulti(16292, {4915, 1}));
    m.push_back(encMulti(16294, {0, 0, 0, 8192, 0}));
    m.push_back(encMulti(16300, {0, 8192}));
    m.push_back(encMulti(16306, {0, 4915}));
    m.push_back(encMulti(16308, {16383}));
    m.push_back(encMulti(16309, {1, 1}));
    m.push_back(encMulti(16312, {4915, 0}));
    m.push_back(encMulti(16314, {8192, 0, 1, 0, 0, 0}));
    m.push_back(encMulti(16133, {4096, 12}));
    m.push_back(encMulti(16350, {0, 13926, 16383, 128, 1, 1, 0, 6, 1, 1, 1, 0}));
    m.push_back(encMulti(16077, {4096}));
    m.push_back(encMulti(15873, {75}));
    m.push_back(encMulti(15874, {16383, 16383, 16383, 16383, 16383, 16383, 16383}));
    m.push_back(encMulti(15883, {16383, 16383}));
    m.push_back(encMulti(15888, {13926, 8192, 16383, 16383, 16383, 16383, 16383, 16383}));
    m.push_back(encMulti(15902, {13926, 90}));
    m.push_back(encMulti(16081, {1, 0, 1}));
  }
  return m;
}

}  // namespace

bool LooksLikeKipr(const std::vector<uint8_t>& b) {
  return b.size() >= 8 && b[0] == 'K' && b[1] == 'T' && b[2] == 'h' && b[3] == 'd';
}

bool KiprRig::value(int nrpn, int& out) const {
  auto it = params.upper_bound(nrpn);
  if (it == params.begin()) return false;
  --it;
  const size_t k = (size_t)(nrpn - it->first);
  if (k >= it->second.size()) return false;
  out = it->second[k];
  return true;
}

bool ParseKipr(const std::vector<uint8_t>& b, KiprRig& rig, std::string& err) {
  rig = KiprRig();
  if (!LooksLikeKipr(b)) { err = "not a .kipr/.krig file (no KThd header)"; return false; }
  size_t i = 0;
  for (; i + 4 <= b.size(); ++i) if (b[i] == 'K' && b[i + 1] == 'T' && b[i + 2] == 'r' && b[i + 3] == 'k') break;
  if (i + 8 > b.size()) { err = "no KTrk track"; return false; }
  i += 8;   // 'KTrk' + track length
  while (i < b.size()) {
    uint32_t delta;
    i = varlen(b, i, delta);
    if (i >= b.size()) break;
    if (b[i] != 0xF0) { ++i; continue; }
    ++i;
    uint32_t n;
    i = varlen(b, i, n);
    if (n > b.size() - i) break;
    const uint8_t* p = b.data() + i;
    i += n;
    if (n < 6 || p[0] != 0x00 || p[1] != 0x20 || p[2] != 0x33) continue;
    const int func = p[5];
    std::vector<uint8_t> rest(p + 6, p + n);
    if (!rest.empty() && rest.back() == 0xF7) rest.pop_back();
    if ((func == 2 || func == 8) && rest.size() >= 3) {
      // func 8 (2026-11-19): the same parameter block with the morph targets appended -- a unit's values, then
      // as many morph values; seen for DLY / REV (7680 / 7808) in rigs with morphing. The first half are the
      // parameters. Before, these blocks were skipped and such rigs loaded without their delay and reverb.
      // (tools/kipr2stream.py does the same; the two must stay byte-identical.)
      // rest[0]: the bits above 14 -- ids >= 16384 are ARM-side parameters (the effect-button slots, ModMatrix
      // 0x5200.., which STORE appends since 2026-11-21); rigPayload picks DSP units by id, so they never reach the DSP
      const int nrpn = rest[0] * 16384 + rest[1] * 128 + rest[2];
      std::vector<int> vals;
      for (size_t k = 3; k + 1 < rest.size(); k += 2) vals.push_back(rest[k] * 128 + rest[k + 1]);
      if (func == 8 && vals.size() % 2 == 0) {
        rig.morph[nrpn].assign(vals.begin() + (long)(vals.size() / 2), vals.end());
        vals.resize(vals.size() / 2);
      }
      rig.params[nrpn] = vals;
    } else if (func == 4 && rest.size() >= 7) {
      rig.blobs[rest[2]] = std::vector<uint8_t>(rest.begin() + 7, rest.end());
    } else if (func == 3 && rest.size() >= 3) {
      const int sid = rest[1] * 128 + rest[2];
      std::string s;
      for (size_t k = 3; k < rest.size() && rest[k]; ++k) s += (char)rest[k];
      rig.strings[sid] = s;
    }
  }
  if (rig.params.empty()) { err = "no parameter blocks in the rig file"; return false; }
  return true;
}

bool WriteKipr(const std::vector<uint8_t>& b, const std::map<int, int>& values,
               const std::map<int, std::string>& strings, std::vector<uint8_t>& out, std::string& err,
               const std::map<int, std::vector<uint8_t>>& blobs) {
  if (!LooksLikeKipr(b)) { err = "not a .kipr/.krig file (no KThd header)"; return false; }
  size_t t = 0;
  for (; t + 4 <= b.size(); ++t) if (b[t] == 'K' && b[t + 1] == 'T' && b[t + 2] == 'r' && b[t + 3] == 'k') break;
  if (t + 8 > b.size()) { err = "no KTrk track"; return false; }
  const size_t trackLen = ((size_t)b[t + 4] << 24) | ((size_t)b[t + 5] << 16) | ((size_t)b[t + 6] << 8) | b[t + 7];
  const size_t start = t + 8, end = std::min(b.size(), start + trackLen);
  auto putVarlen = [](std::vector<uint8_t>& o, uint32_t v) {
    uint8_t tmp[5];
    int n = 0;
    tmp[n++] = (uint8_t)(v & 0x7F);
    while (v >>= 7) tmp[n++] = (uint8_t)(0x80 | (v & 0x7F));
    while (n) o.push_back(tmp[--n]);
  };
  std::vector<uint8_t> track, tail;
  std::set<int> carried;              // parameter ids the file has blocks for
  uint8_t product = 0, device = 0;    // of the file's own Kemper SysEx, for appended blocks
  bool haveIds = false;
  size_t i = start;
  while (i < end) {
    const size_t evStart = i;
    uint32_t delta;
    i = varlen(b, i, delta);
    if (i >= end || b[i] != 0xF0) {   // not a SysEx event: copy the rest verbatim (after any appended blocks)
      tail.assign(b.begin() + (long)evStart, b.begin() + (long)end);
      break;
    }
    ++i;
    uint32_t n;
    const size_t lenAt = i;
    i = varlen(b, i, n);
    if (n > end - i) { err = "truncated event"; return false; }
    std::vector<uint8_t> p(b.begin() + (long)i, b.begin() + (long)(i + n));
    i += n;
    (void)lenAt;
    if (p.size() >= 9 && p[0] == 0x00 && p[1] == 0x20 && p[2] == 0x33) {
      const int func = p[5];
      const bool f7 = p.back() == 0xF7;
      const size_t restEnd = p.size() - (f7 ? 1 : 0);
      if (!haveIds) { product = p[3]; device = p[4]; haveIds = true; }
      if (func == 2 || func == 8) {   // <slot> <id_hi> <id_lo> <val_hi val_lo>* (func 8: + morph targets, kept)
        const int base = p[6] * 16384 + p[7] * 128 + p[8];
        const size_t nVals = (restEnd - 9) / 2;
        const size_t edit = func == 8 && nVals % 2 == 0 ? nVals / 2 : nVals;   // func 8: only the parameter half
        for (size_t idx = 0; idx < edit; ++idx) carried.insert(base + (int)idx);
        for (size_t k = 9, idx = 0; k + 1 < restEnd && idx < edit; k += 2, ++idx) {
          auto it = values.find(base + (int)idx);
          if (it == values.end()) continue;
          const int v = std::max(0, std::min(16383, it->second));
          p[k] = (uint8_t)(v >> 7);
          p[k + 1] = (uint8_t)(v & 0x7F);
        }
      } else if (func == 4 && p.size() >= 13) {   // <slot> 00 <bank> 00 00 <len_hi> <len_lo> <data>
        auto it = blobs.find(p[8]);
        if (it != blobs.end()) {
          std::vector<uint8_t> q(p.begin(), p.begin() + 13);
          const size_t n = it->second.size();
          q[11] = (uint8_t)((n >> 7) & 0x7F);
          q[12] = (uint8_t)(n & 0x7F);
          for (uint8_t c : it->second) q.push_back(c & 0x7F);   // SysEx data: 7-bit
          if (f7) q.push_back(0xF7);
          p.swap(q);
        }
      } else if (func == 3) {   // <slot> <id_hi> <id_lo> <chars> [0]
        const int sid = p[7] * 128 + p[8];
        auto it = strings.find(sid);
        if (it != strings.end()) {
          bool nul = false;
          for (size_t k = 9; k < restEnd; ++k) if (!p[k]) { nul = true; break; }
          std::vector<uint8_t> q(p.begin(), p.begin() + 9);
          for (unsigned char c : it->second) q.push_back(c >= 0x20 && c < 0x7F ? c : '?');   // 7-bit text only
          if (nul) q.push_back(0);
          if (f7) q.push_back(0xF7);
          p.swap(q);
        }
      }
    }
    putVarlen(track, delta);
    track.push_back(0xF0);
    putVarlen(track, (uint32_t)p.size());
    track.insert(track.end(), p.begin(), p.end());
  }
  // The effect-button slots (ModMatrix "Remote I..IIII", 0x5200 + 32 k, 13 values: Source, 4 x Type / Modifier / NRPN;
  // 2026-11-21): no rig file at hand carries them, so assignments made here are appended as parameter blocks of their
  // own -- the whole unit, values not edited at the firmware's defaults (Source 0, Type 1, Modifier 1, NRPN 0). The
  // byte before the id holds the bits above 14 (ParseKipr reads it back).
  for (int k = 0; k < 4; ++k) {
    const int base = 0x5200 + 32 * k;
    bool edited = false;
    for (int j = 0; j < 13; ++j) if (values.count(base + j) && !carried.count(base + j)) edited = true;
    if (!edited) continue;
    std::vector<uint8_t> p = {0x00, 0x20, 0x33, product, device, 0x02, (uint8_t)(base >> 14), (uint8_t)((base >> 7) & 0x7F),
                              (uint8_t)(base & 0x7F)};
    for (int j = 0; j < 13; ++j) {
      auto it = values.find(base + j);
      const int def = j == 0 ? 0 : (j % 3 == 0 ? 0 : 1);   // Source / NRPN 0, Type / Modifier 1
      const int v = std::max(0, std::min(16383, it != values.end() ? it->second : def));
      p.push_back((uint8_t)(v >> 7));
      p.push_back((uint8_t)(v & 0x7F));
    }
    p.push_back(0xF7);
    putVarlen(track, 0);
    track.push_back(0xF0);
    putVarlen(track, (uint32_t)p.size());
    track.insert(track.end(), p.begin(), p.end());
  }
  track.insert(track.end(), tail.begin(), tail.end());
  out.assign(b.begin(), b.begin() + (long)t + 4);
  const uint32_t L = (uint32_t)track.size();
  out.push_back((uint8_t)(L >> 24)); out.push_back((uint8_t)(L >> 16)); out.push_back((uint8_t)(L >> 8)); out.push_back((uint8_t)L);
  out.insert(out.end(), track.begin(), track.end());
  out.insert(out.end(), b.begin() + (long)end, b.end());   // anything after the track
  return true;
}

namespace {

// one event of the track: its delta time and SysEx payload (without the F0 / length framing)
struct KEvent { uint32_t delta; std::vector<uint8_t> payload; RigPart part; };

RigPart classifyEvent(const std::vector<uint8_t>& p) {
  if (p.size() < 9 || p[0] != 0x00 || p[1] != 0x20 || p[2] != 0x33) return RigPart::Other;
  const int func = p[5];
  if (func == 3) {   // <slot> <id_hi> <id_lo> <chars>
    const int id = p[7] * 128 + p[8];
    if (id >= 0x10 && id <= 0x1B) return RigPart::Amp;
    if (id >= 0x20 && id <= 0x2E) return RigPart::Cabinet;
  } else if (func == 4 && p.size() >= 9) {   // <slot> 00 <bank> ...
    switch (p[8]) {
      case 0x10: case 0x11: case 0x21: return RigPart::Amp;
      case 0x20: case 0x31: case 0x41: return RigPart::Cabinet;
      default: break;
    }
  } else if (func == 2 || func == 8) {
    const int id = p[6] * 16384 + p[7] * 128 + p[8];
    if (id == 1280 || (id >= 17664 && id < 17674)) return RigPart::Amp;
    if (id == 1536 || (id >= 17920 && id < 17930)) return RigPart::Cabinet;
  } else if (func == 6 && p.size() >= 12 && p[9] == 0x01) {   // 00 00 00 01 <unit_hi> <unit_lo> ... (file offsets 9..11)
    const int id = p[10] * 128 + p[11];
    if (id == 1280) return RigPart::Amp;
    if (id == 1536) return RigPart::Cabinet;
  }
  return RigPart::Other;
}

// splits a .kipr: bytes up to and including the track length, the SysEx events, and what follows the last one
bool splitKipr(const std::vector<uint8_t>& b, std::vector<uint8_t>& head, std::vector<KEvent>& ev, std::vector<uint8_t>& tail,
               std::vector<uint8_t>& after, std::string& err) {
  if (!LooksLikeKipr(b)) { err = "not a .kipr/.krig file (no KThd header)"; return false; }
  size_t t = 0;
  for (; t + 4 <= b.size(); ++t) if (b[t] == 'K' && b[t + 1] == 'T' && b[t + 2] == 'r' && b[t + 3] == 'k') break;
  if (t + 8 > b.size()) { err = "no KTrk track"; return false; }
  const size_t trackLen = ((size_t)b[t + 4] << 24) | ((size_t)b[t + 5] << 16) | ((size_t)b[t + 6] << 8) | b[t + 7];
  const size_t start = t + 8, end = std::min(b.size(), start + trackLen);
  head.assign(b.begin(), b.begin() + (long)t + 4);
  after.assign(b.begin() + (long)end, b.end());
  size_t i = start;
  while (i < end) {
    const size_t evStart = i;
    KEvent e;
    i = varlen(b, i, e.delta);
    if (i >= end || b[i] != 0xF0) { tail.assign(b.begin() + (long)evStart, b.begin() + (long)end); break; }
    ++i;
    uint32_t n;
    i = varlen(b, i, n);
    if (n > end - i) { err = "truncated event"; return false; }
    e.payload.assign(b.begin() + (long)i, b.begin() + (long)(i + n));
    i += n;
    e.part = classifyEvent(e.payload);
    ev.push_back(std::move(e));
  }
  return true;
}

void putVarlenK(std::vector<uint8_t>& o, uint32_t v) {
  uint8_t tmp[5];
  int n = 0;
  tmp[n++] = (uint8_t)(v & 0x7F);
  while (v >>= 7) tmp[n++] = (uint8_t)(0x80 | (v & 0x7F));
  while (n) o.push_back(tmp[--n]);
}

}  // namespace

bool HasRigPart(const std::vector<uint8_t>& kipr, RigPart part) {
  std::vector<uint8_t> head, tail, after;
  std::vector<KEvent> ev;
  std::string err;
  if (!splitKipr(kipr, head, ev, tail, after, err)) return false;
  for (const auto& e : ev) if (e.part == part) return true;
  return false;
}

bool ComposeRig(const std::vector<uint8_t>& base, const std::vector<uint8_t>& ampFrom, const std::vector<uint8_t>& cabFrom,
                std::vector<uint8_t>& out, std::string& err) {
  std::vector<uint8_t> head, tail, after, h2, t2, a2;
  std::vector<KEvent> ev, ampEv, cabEv;
  if (!splitKipr(base, head, ev, tail, after, err)) return false;
  auto sources = [&](const std::vector<uint8_t>& file, RigPart part, std::vector<KEvent>& dst, const char* what) {
    if (file.empty()) return true;
    std::vector<KEvent> all;
    if (!splitKipr(file, h2, all, t2, a2, err)) return false;
    for (auto& e : all) if (e.part == part) dst.push_back(std::move(e));
    if (dst.empty()) { err = std::string("that file has no ") + what + " profile"; return false; }
    return true;
  };
  const bool swapAmp = !ampFrom.empty(), swapCab = !cabFrom.empty();
  if (!sources(ampFrom, RigPart::Amp, ampEv, "amp") || !sources(cabFrom, RigPart::Cabinet, cabEv, "cabinet")) return false;
  std::vector<uint8_t> track;
  auto emit = [&](const KEvent& e) {
    putVarlenK(track, e.delta);
    track.push_back(0xF0);
    putVarlenK(track, (uint32_t)e.payload.size());
    track.insert(track.end(), e.payload.begin(), e.payload.end());
  };
  // Events are replaced in place by key (function + id / bank / unit), so a rig keeps its own event order and composing a
  // rig with its own amp and cabinet gives back the same bytes. A base event the source lacks is dropped; a source event
  // the base lacks is written after the last event of that part (or at the end when the base had none).
  auto keyOf = [](const KEvent& e) {
    const auto& p = e.payload;
    const int func = p[5];
    long id = 0;
    if (func == 3) id = p[7] * 128 + p[8];
    else if (func == 4) id = p[8];
    else if (func == 2 || func == 8) id = p[6] * 16384 + p[7] * 128 + p[8];
    else if (func == 6) id = p[10] * 128 + p[11];
    return (long)func * 1000000L + id;
  };
  struct Swap { bool on; std::vector<KEvent>* src; std::map<long, size_t> at; std::set<long> used; size_t lastBase = (size_t)-1; };
  Swap sw[2] = {{swapAmp, &ampEv, {}, {}, (size_t)-1}, {swapCab, &cabEv, {}, {}, (size_t)-1}};
  for (int k = 0; k < 2; ++k)
    for (size_t j = 0; j < sw[k].src->size(); ++j) sw[k].at.emplace(keyOf((*sw[k].src)[j]), j);   // first of equal keys wins
  for (size_t i = 0; i < ev.size(); ++i) {
    if (ev[i].part == RigPart::Amp) sw[0].lastBase = i;
    if (ev[i].part == RigPart::Cabinet) sw[1].lastBase = i;
  }
  for (size_t i = 0; i < ev.size(); ++i) {
    const auto& e = ev[i];
    const int k = e.part == RigPart::Amp ? 0 : e.part == RigPart::Cabinet ? 1 : -1;
    if (k < 0 || !sw[k].on) { emit(e); continue; }
    const long key = keyOf(e);
    auto it = sw[k].at.find(key);
    if (it != sw[k].at.end() && !sw[k].used.count(key)) {
      KEvent z = (*sw[k].src)[it->second];
      z.delta = e.delta;
      emit(z);
      sw[k].used.insert(key);
    }
    if (i == sw[k].lastBase)   // the rest of the source's part: events the base did not have
      for (const auto& s : *sw[k].src) if (!sw[k].used.count(keyOf(s))) { KEvent z = s; z.delta = 0; emit(z); sw[k].used.insert(keyOf(s)); }
  }
  for (int k = 0; k < 2; ++k)   // a base without that part at all
    if (sw[k].on && sw[k].lastBase == (size_t)-1)
      for (const auto& s : *sw[k].src) { KEvent z = s; z.delta = 0; emit(z); }
  track.insert(track.end(), tail.begin(), tail.end());
  out = head;
  const uint32_t L = (uint32_t)track.size();
  out.push_back((uint8_t)(L >> 24)); out.push_back((uint8_t)(L >> 16)); out.push_back((uint8_t)(L >> 8)); out.push_back((uint8_t)L);
  out.insert(out.end(), track.begin(), track.end());
  out.insert(out.end(), after.begin(), after.end());
  return true;
}

std::vector<uint8_t> BuildRigStream(const KiprRig& rig, const FirmwareUi& fw, bool slim, int hwModel) {
  const auto payload = rigPayload(rig, fw);
  std::vector<Msg> m;
  m.push_back(encSingle(16135, hwModel));   // Global/DSPHardwareModel
  m.push_back(encSingle(16003, 1));
  m.push_back(encSingle(16097, 129));
  m.push_back(encSingle(16000, 1));
  m.insert(m.end(), payload.begin(), payload.end());
  m.push_back(encSingle(16000, 0));
  m.push_back(encSingle(16299, 1));
  m.push_back(encSingle(16097, 130));
  m.push_back(encSingle(16000, 1));
  m.insert(m.end(), payload.begin(), payload.end());
  m.push_back(encSingle(16000, 0));
  const auto post = postRigSettings(slim);
  m.insert(m.end(), post.begin(), post.end());
  m.push_back(encSingle(16097, 131));
  m.push_back(encSingle(16000, 1));
  m.insert(m.end(), payload.begin(), payload.end());
  m.push_back(encSingle(16000, 0));
  m.push_back(encMulti(16004, {1, 1}));
  m.push_back(encMulti(16133, {4096, 12}));
  m.push_back(encSingle(16080, 0));
  m.push_back(encSingle(16282, 2));
  m.push_back(encSingle(16003, 0));
  m.push_back(encSingle(1500, 1));
  m.push_back(encSingle(7, 16383));
  m.push_back(encSingle(1, 16383));
  m.push_back(encSingle(4, 16383));
  auto b41 = rig.blobs.find(0x41);
  if (b41 != rig.blobs.end()) m.push_back(encBlob(0x41, b41->second));
  std::vector<uint8_t> out;
  for (const auto& x : m) out.insert(out.end(), x.begin(), x.end());
  return out;
}

std::vector<uint8_t> RigChangeStream(const std::vector<uint8_t>& boot, int lamport) {
  // the stream is a sequence of F4 ... F7 messages (7-bit data inside)
  std::vector<std::pair<size_t, size_t>> msgs;   // [begin, end)
  for (size_t i = 0; i < boot.size();) {
    size_t j = i + 1;
    while (j < boot.size() && boot[j] != 0xF7) ++j;
    msgs.emplace_back(i, std::min(j + 1, boot.size()));
    i = j + 1;
  }
  auto id = [&](size_t k) {   // the NRPN of a single (func 0B) or multi (func 06) message, else -1
    const uint8_t* p = boot.data() + msgs[k].first;
    const size_t n = msgs[k].second - msgs[k].first;
    return n >= 5 && (p[1] == 0x0B || p[1] == 0x06) ? p[3] * 128 + p[4] : -1;
  };
  auto value = [&](size_t k) { const uint8_t* p = boot.data() + msgs[k].first; return p[5] * 128 + p[6]; };
  size_t last = msgs.size();
  for (size_t k = 0; k < msgs.size(); ++k)
    if (id(k) == 16097) last = k;
  if (last == msgs.size()) return {};
  std::vector<uint8_t> out = encSingle(16097, std::max(0, std::min(16383, lamport)));
  bool closed = false;
  for (size_t k = last + 1; k < msgs.size(); ++k) {
    if (closed && id(k) >= 16000) continue;   // a boot-time global, not part of the rig
    out.insert(out.end(), boot.begin() + (long)msgs[k].first, boot.begin() + (long)msgs[k].second);
    if (id(k) == 16000 && msgs[k].second - msgs[k].first == 8 && value(k) == 0) closed = true;
  }
  return out;
}

}  // namespace kernamp
