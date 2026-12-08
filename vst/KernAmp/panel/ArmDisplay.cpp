// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Reverse-engineered from the 14.2.1 ARM program (CPUV2/profiler.bin, load address 0xA0000000):
// the display-class registry pairs each rule name with a factory; each class's vtable slot 2 formats a
// value. Notes per class are next to the code. Arithmetic is single-precision float where the ARM code
// uses the EABI float helpers, and C integer division (truncation) where it uses __aeabi_idiv(mod).
// The format strings are taken from the user's binary too and run through a minimal formatter that
// accepts only %s, %f, %d and %% -- never through printf with an externally supplied format.
#include "ArmDisplay.h"

#include "FirmwareUi.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

namespace kernamp {

namespace {

// ---- 14.2.1 (CPUV2) layout: file offsets = address - 0xA0000000 ----
constexpr uint32_t kMarkerValuetable = 0xAF023C, kMarkerDecibel = 0xAF01E4, kMarkerFxMix = 0xAF01EC;
constexpr uint32_t kVtDivisor = 0xAF206C, kVtShift = 0xAF20C4, kVtPoints = 0xAF20F0, kVtCentreZero = 0xAF219C,
                   kVtPlus = 0xAF21C8;
constexpr int kVtCount = 43;
constexpr uint32_t kDbBipolar = 0xAF1F34, kDbUnipolar = 0xAF1FBC;
constexpr uint32_t kFxDry1 = 0xAF1EAC, kFxWet1 = 0xAF1EC4, kFxDry0 = 0xAF1EDC, kFxWet0 = 0xAF1EF4;
constexpr uint32_t kDistance = 0xAF1F0C;
constexpr uint32_t kLoad = 0xA0000000;

// strings used by the formatters (same build), by role
enum Str {
  sVt, sVtPlus, sVt0, sVtCentre0, sVtCentre, sOff, sInfinite, sBand1, sBand2, sBand3, sBand4, sBand5,
  sNum, sPlus, sMinus, sCentre, sBracket, sMinusInf, sDb, sMs, sBpm, sDeg, sPct, sFx2, sFxDry, sFxWet, sCm,
  sTempo, sEmpty, kStrCount
};
const uint32_t kStrOffset[kStrCount] = {
    0xAEDE18, 0xAEDE04, 0xAEDE34, 0xAEDDE8, 0xAEDDF4, 0xB083CC, 0xAEDE28, 0xAEDE48, 0xAEDE54, 0xAEDE60, 0xAEDE6C,
    0xAEDE78, 0xAEDD54, 0xAEDD60, 0xAEDD6C, 0xAEDD78, 0xAEDDA8, 0xAEDDA0, 0xAEDD9C, 0xAEDD8C, 0xAEDD94, 0xAEDD88,
    0x9EC944, 0xAEDDD0, 0xAEDDB8, 0xAEDDC4, 0xAF76A8, 0xAEDE1C, 0x9F33A0};

std::map<int, std::string> g_str;   // filled by loadTables (single firmware per process)

// panel function labels (ArmDisplay::UiText order), same build
const uint32_t kUiTextOffset[ArmDisplay::kUiTextCount] = {
    0xB062C0, 0xB04E78, 0xB137BC, 0xB13EB8, 0xB137C8, 0xB094CC, 0xB6D23C, 0xB3BBC8,
    0xB3BBF0, 0xB0A048, 0xB0A128, 0xB572B0, 0xB572B8, 0xB572BC, 0xB1376C, 0xB58D2C,
    0xB05CD8, 0xB05CE0, 0xB0A018, 0xB0A060, 0xB0A07C, 0xB0A06C, 0xB0A0C0, 0xB0A0D4, 0xB0A0E0,
    0xB0A0EC, 0xB4AED8};
std::map<int, std::string> g_ui;

struct Arg { enum { S, F, D } t; std::string s; double f; long d; };

// Minimal printf: %s, %[-+ 0#][width][.prec]f, %[...]d, %%. Anything else -> output as-is.
std::string sfmt(const std::string& fmt, const std::vector<Arg>& args) {
  std::string out;
  size_t ai = 0;
  for (size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] != '%') { out += fmt[i]; continue; }
    if (i + 1 < fmt.size() && fmt[i + 1] == '%') { out += '%'; ++i; continue; }
    size_t j = i + 1;
    while (j < fmt.size() && strchr("-+ 0#", fmt[j])) ++j;
    while (j < fmt.size() && isdigit((unsigned char)fmt[j])) ++j;
    if (j < fmt.size() && fmt[j] == '.') { ++j; while (j < fmt.size() && isdigit((unsigned char)fmt[j])) ++j; }
    if (j >= fmt.size() || !strchr("sfd", fmt[j]) || j - i > 12) { out += fmt[i]; continue; }
    const std::string spec = fmt.substr(i, j - i + 1);
    char buf[96];
    buf[0] = 0;
    if (ai < args.size()) {
      const Arg& a = args[ai++];
      if (fmt[j] == 's' && a.t == Arg::S) out += a.s;
      else if (fmt[j] == 'f' && a.t == Arg::F) { snprintf(buf, sizeof buf, spec.c_str(), a.f); out += buf; }
      else if (fmt[j] == 'd' && a.t == Arg::D) { snprintf(buf, sizeof buf, (spec.substr(0, spec.size() - 1) + "ld").c_str(), a.d); out += buf; }
    }
    i = j;
  }
  return out;
}

// Two-stage formatting as on the device: the template is first expanded with the decimals
// ("%%3.%df" -> "%3.1f"), then used with the value(s).
std::string tmpl(int s, int dec) {
  // generic numeric templates have a built-in equivalent, so Ten/Scale work without the binary
  static const std::map<int, std::string> builtin = {
      {sNum, "%%3.%df%%s"}, {sPlus, "+%%3.%df%%s"}, {sMinus, "-%%3.%df%%s"}, {sCentre, "<%%3.%df%%s>"}};
  auto it = g_str.find(s);
  const std::string& t = it != g_str.end() && !it->second.empty() ? it->second
                         : builtin.count(s) ? builtin.at(s) : std::string();
  return sfmt(t, {{Arg::D, "", 0, dec}, {Arg::D, "", 0, dec}});
}
Arg F(float v) { return {Arg::F, "", (double)v, 0}; }
Arg S(const std::string& s) { return {Arg::S, s, 0, 0}; }

std::string device(const std::string& s) {   // the LCD font's glyphs: 0x7F is infinity, '~' is degrees
  std::string o;
  for (char c : s) { if (c == 0x7F) o += "\xE2\x88\x9E"; else o += c; }
  return o;
}

std::string trim(std::string s) {
  while (!s.empty() && s.front() == ' ') s.erase(0, 1);
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

bool readAll(const std::string& p, std::string& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

}  // namespace

bool ArmDisplay::loadTables(const std::string& path, std::string& err) {
  m_loaded = false;
  std::string b;
  if (!readAll(path, b)) { err = "cannot read " + path; return false; }
  auto cstr = [&](uint32_t off) -> std::string {
    if (off >= b.size()) return {};
    const size_t e = b.find('\0', off);
    return b.substr(off, (e == std::string::npos ? b.size() : e) - off);
  };
  // Known builds: 14.2.1, and 14.2.2, whose ARM program has this whole data area 0x2A8 bytes further on
  // (checked for every table and string used here). The marker strings decide which one this is.
  uint32_t D = 0;
  bool found = false;
  for (const uint32_t d : {0u, 0x2A8u})
    if (cstr(d + kMarkerValuetable) == "Valuetable" && cstr(d + kMarkerDecibel) == "Decibel" && cstr(d + kMarkerFxMix) == "FxMix") {
      D = d;
      found = true;
      break;
    }
  if (!found) {
    err = "profiler.bin is not one of the builds the display tables were located in (14.2.1, 14.2.2)";
    return false;
  }
  m_build = D ? "14.2.2" : "14.2.1";
  auto i32 = [&](uint32_t off) -> int32_t {
    int32_t v = 0;
    if (off + 4 <= b.size()) memcpy(&v, b.data() + off, 4);
    return v;
  };
  auto ptrOff = [&](uint32_t off) -> uint32_t { return (uint32_t)i32(off) - kLoad; };
  m_vt.assign(kVtCount, VTable());
  for (int i = 0; i < kVtCount; ++i) {
    VTable& t = m_vt[(size_t)i];
    int16_t dv;
    memcpy(&dv, b.data() + D + kVtDivisor + 2 * i, 2);
    t.divisor = dv;
    t.shift = (int8_t)b[D + kVtShift + (size_t)i];
    t.centreZero = b[D + kVtCentreZero + (size_t)i] != 0;
    t.plusSign = b[D + kVtPlus + (size_t)i] != 0;
    const uint32_t p = ptrOff(D + kVtPoints + 4 * (uint32_t)i);
    if (t.divisor == 0 || t.shift < 0 || t.shift > 10 || p + 4u * ((1u << t.shift) + 1) > b.size()) {
      err = "unexpected value table layout";
      return false;
    }
    for (int k = 0; k <= (1 << t.shift); ++k) t.points.push_back(i32(p + 4 * (uint32_t)k));
  }
  auto block = [&](uint32_t off, int n) { std::vector<int32_t> v; for (int k = 0; k < n; ++k) v.push_back(i32(off + 4 * (uint32_t)k)); return v; };
  m_dbBipolar = block(D + kDbBipolar, 34);
  m_dbUnipolar = block(D + kDbUnipolar, 34);
  m_fxDry[1] = block(D + kFxDry1, 6); m_fxWet[1] = block(D + kFxWet1, 6);
  m_fxDry[0] = block(D + kFxDry0, 6); m_fxWet[0] = block(D + kFxWet0, 6);
  m_distance = block(D + kDistance, 10);
  for (int s = 0; s < kStrCount; ++s) g_str[s] = cstr(D + kStrOffset[s]);
  for (int t = 0; t < kUiTextCount; ++t) g_ui[t] = cstr(D + kUiTextOffset[t]);
  m_loaded = true;
  return true;
}

std::string ArmDisplay::text(UiText t) const {
  if (!m_loaded) return {};
  auto it = g_ui.find(t);
  return it == g_ui.end() ? std::string() : it->second;
}

bool ArmDisplay::format(const ParamFormat& f, int v, std::string& out) const {
  const std::string& d = f.display;
  const size_t colon = d.find(':');
  if (colon == std::string::npos) return false;
  const std::string kind = d.substr(0, colon);
  std::vector<std::string> a;
  for (size_t p = colon + 1; p <= d.size();) {
    const size_t c = d.find(',', p);
    a.push_back(d.substr(p, c == std::string::npos ? std::string::npos : c - p));
    if (c == std::string::npos) break;
    p = c + 1;
  }
  auto argi = [&](size_t i, int def) { return i < a.size() && !a[i].empty() ? atoi(a[i].c_str()) : def; };
  const int dec = argi(0, 1);
  const int mn = f.min, mx = f.max, ce = f.center;
  if (mx <= mn) return false;

  // Ten / Percent / Degree share one shape: unipolar (min == centre) scales over the range;
  // bipolar prints an explicit sign, and exactly 8192 at a centre of 8192 prints "<0.0>".
  auto signedScale = [&](float uni, float bi, bool hasMaxCentre, const std::string& unit) {
    float x;
    int t;
    if (mn == ce) { x = float(v - mn) * uni / float(mx - mn); t = sNum; }
    else if (hasMaxCentre && ce == mx) { x = float(ce - v) * uni / float(ce - mn); t = sNum; }
    else if (ce > v) { x = -(float(ce - v) * bi / float(mn - ce)); t = sMinus; }
    else { x = float(v - ce) * bi / float(mx - ce); t = (ce == 0x2000 && v == 0x2000) ? sCentre : sPlus; }
    out = trim(device(sfmt(tmpl(t, dec), {F(x), S(unit)})));
    return true;
  };
  if (kind == "Ten") return signedScale(10.f, 5.f, true, "");
  if (kind == "Percent") return m_loaded && signedScale(100.f, 100.f, false, g_str[sPct]);
  if (kind == "Degree") return m_loaded && signedScale(360.f, 180.f, false, "\xC2\xB0");   // LCD '~' = degree sign
  if (kind == "Tempo") {   // 1/64 bpm steps
    if (!m_loaded) return false;
    out = trim(sfmt(tmpl(sTempo, dec), {F(float(v) * 0.015625f), S(g_str[sBpm])}));
    return true;
  }
  if (kind == "Scale") {   // integer (v - centre) * factor + offset
    char buf[32];
    snprintf(buf, sizeof buf, "%d", (v - ce) * argi(0, 1) + argi(1, 0));
    out = buf;
    return true;
  }
  if (!m_loaded) return false;
  if (kind == "TimeMs") {   // linear up to the given maximum, whole milliseconds
    const float x = float(argi(0, 1000)) * float(v - mn) / float(mx - mn);
    out = trim(sfmt(tmpl(sNum, 0), {F(x), S(g_str[sMs])}));
    return true;
  }
  if (kind == "Decibel") {
    // 32 segments over the range, curve in 1/100 dB: -96 dB .. +12 dB (bipolar) or .. 0 dB (unipolar).
    // Minimum shows "- inf", values >= 0.1 dB get a '+', the unipolar maximum is bracketed.
    const auto& P = mn != ce ? m_dbBipolar : m_dbUnipolar;
    const int step = (mx - mn) >> 5;
    if (step <= 0 || v < 0) return false;
    const int q = v / step, r = v % step;
    if (q + 1 >= (int)P.size()) return false;
    const int t = ((P[(size_t)q] - P[(size_t)q + 1]) * r) / step;
    const float fv = float(t - P[(size_t)q]) / 100.f;
    float val = -fv;
    int tm;
    if (mn == ce && mx == v) {
      if (mn == mx) { out = trim(device(g_str[sMinusInf])); return true; }
      val = fv;
      tm = sBracket;
    } else if (mn == v) {
      out = trim(device(g_str[sMinusInf]));
      return true;
    } else {
      tm = (double)val >= 0.1 ? sPlus : sNum;
    }
    out = trim(sfmt(tmpl(tm, dec), {F(val), S(g_str[sDb])}));
    return true;
  }
  if (kind == "FxMix") {
    // 4 segments; set 1 ("FxMix:1,1") or set 0. Ends say dry/wet; the lower part shows one amount, the
    // upper part "a / b%".
    const int set = argi(1, 0) != 0 ? 1 : 0, threshold = set ? 1 : 2;
    const int step = (mx - mn) >> 2;
    if (step <= 0 || v < 0) return false;
    const int q = v / step, r = v % step;
    const auto& A = m_fxDry[set];
    const auto& B = m_fxWet[set];
    if (q + 1 >= (int)A.size()) return false;
    const float first = float(A[(size_t)q] + ((A[(size_t)q + 1] - A[(size_t)q]) * r) / step) / 10.f;
    const float second = float(B[(size_t)q] + ((B[(size_t)q + 1] - B[(size_t)q]) * r) / step) / 10.f;
    if (mn == v) out = sfmt(g_str[sFxDry], {});
    else if (mx == v) out = sfmt(g_str[sFxWet], {});
    else if (threshold >= q) out = sfmt(tmpl(sNum, dec), {F(second), S(g_str[sPct])});
    else out = sfmt(tmpl(sFx2, dec), {F(second), F(first), S(g_str[sPct])});
    out = trim(out);
    return true;
  }
  if (kind == "Distance") {   // 8 segments, 1/100 cm
    const int step = (mx - mn) >> 3;
    if (step <= 0 || v < 0) return false;
    const int q = v / step, r = v % step;
    if (q + 1 >= (int)m_distance.size()) return false;
    const auto& P = m_distance;
    const int t = ((P[(size_t)q] - P[(size_t)q + 1]) * r) / step;
    out = trim(sfmt(tmpl(sNum, dec), {F(-(float(t - P[(size_t)q]) / 100.f)), S(g_str[sCm])}));
    return true;
  }
  if (kind == "Valuetable") {
    // Piecewise-linear curve number `table` (1..43) with 2^shift segments over [min, max]; value =
    // point / divisor, printed "<prefix> <value> <unit>". Per-table special cases follow the ARM code.
    const int table = argi(1, 0);
    if (table < 1 || table > (int)m_vt.size()) return false;
    const VTable& T = m_vt[(size_t)table - 1];
    const std::string unit = a.size() > 2 ? a[2] : std::string();
    const std::string prefix = a.size() > 3 ? a[3] : std::string();
    const int step = (mx + 1 - mn) >> T.shift;
    if (step <= 0) return false;
    const int q = (v - mn) / step, r = (v - mn) % step;
    if (q < 0 || q + 1 >= (int)T.points.size()) return false;
    const int y = (mx == v) ? T.points[(size_t)q + 1]
                            : T.points[(size_t)q] + ((T.points[(size_t)q + 1] - T.points[(size_t)q]) * r) / step;
    const float val = float(y) / float(T.divisor);
    if (table == 40) {   // band selector: five named bands
      const int th = mx / 5;
      const int band = v <= th ? sBand1 : v <= 2 * th ? sBand2 : v <= 3 * th ? sBand3 : v <= 4 * th ? sBand4 : sBand5;
      out = trim(g_str[band]);
      return true;
    }
    std::string t;
    if (T.centreZero && mn != ce && ce == v) t = dec == 0 ? tmpl(sVtCentre0, dec) : tmpl(sVtCentre, dec);
    else if (T.plusSign && ce < v) t = tmpl(sVtPlus, dec);
    else t = tmpl(sVt, dec);
    if (table == 21 || table == 23) t = mx == v ? g_str[sInfinite] : tmpl(sVt0, dec);
    if (table == 29 && mx == v) t = g_str[sOff];
    if ((table == 30 || table == 31 || (table >= 36 && table <= 39)) && mn == v) t = g_str[sOff];
    out = trim(sfmt(t, {S(prefix), F(val), S(unit)}));
    return true;
  }
  return false;
}

}  // namespace kernamp
