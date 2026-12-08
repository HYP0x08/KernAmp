// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// rack_e2e: end-to-end test of the front panel against the running DSP engine, through the same
// RackEngine the plugin uses (claim, warm-up, panel writes, SPSC ring, rig browsing, teardown).
// Needs your own data (BYOF/BYOR): DSP segments, the unpacked update, a folder of .kipr rigs and a mono
// WAV to loop as input.
//
//   rack_e2e <segDir> <unpack-dir> <rig.kipr> <input.wav> [--stress N] [--rewarm-only]
//
// Functional part: the input is looped with a period of exactly 1 s and output is measured in whole
// seconds, so with nothing changed two consecutive windows are nearly identical; a control "reaches the
// DSP" when the residual between the windows before and after it rises well above that floor.
// Stress part (--stress N): an audio thread renders continuously while the UI thread performs N random
// panel actions and keeps re-configuring (rig steps); at the end every value the model holds must be
// the last value the ring delivered for that NRPN, and the engine must be ready.
#include "KemperCore.h"
#include "panel/PerfBank.h"
#include "panel/Kipr.h"
#include "panel/RackEngine.h"

#include <dirent.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace kernamp;

static std::vector<int32_t> loadWav24(const char* path) {
  std::vector<int32_t> out;
  std::ifstream f(path, std::ios::binary);
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < 44) return out;
  size_t i = 12;
  int ch = 1, bits = 16;
  while (i + 8 <= b.size()) {
    const uint32_t n = b[i + 4] | (b[i + 5] << 8) | (b[i + 6] << 16) | ((uint32_t)b[i + 7] << 24);
    if (!memcmp(&b[i], "fmt ", 4)) { ch = b[i + 10]; bits = b[i + 22]; }
    if (!memcmp(&b[i], "data", 4)) {
      const size_t step = (size_t)ch * (bits / 8), end = std::min(b.size(), i + 8 + (size_t)n);
      for (size_t k = i + 8; k + step <= end; k += step) {
        int32_t v = bits == 24 ? (b[k] | (b[k + 1] << 8) | (b[k + 2] << 16)) : (int16_t)(b[k] | (b[k + 1] << 8)) * 256;
        if (bits == 24 && (v & 0x800000)) v -= 0x1000000;
        out.push_back(v);
      }
      break;
    }
    i += 8 + n + (n & 1);
  }
  return out;
}

struct Rig {
  RackEngine& e;
  std::vector<int32_t> input;    // one period (44100 frames) of the looped input
  size_t pos = 0;
  std::vector<float> lastWindow, prevWindow;
  std::map<int, int> delivered;  // nrpn -> last value the ring delivered
  std::mutex m;
  bool dspReports = false;       // hand the DSP's reports to the engine after every block, as the plugin does
  size_t muteFrames = 0;         // the next frames rendered get silence (the looped input still advances)

  explicit Rig(RackEngine& eng) : e(eng) {
    e.onSent = [this](int n, int v) { std::lock_guard<std::mutex> g(m); delivered[n] = v; };
  }
  // offline render of `sec` whole seconds; returns false if the engine was not ready
  bool render(int sec) { return renderFrames(44100 * (size_t)sec); }
  bool renderFrames(size_t frames) {
    const size_t B = 512;
    std::vector<int32_t> in(B), l(B), r(B);
    prevWindow.swap(lastWindow);
    lastWindow.clear();
    while (frames) {
      const size_t n = std::min(B, frames);
      for (size_t k = 0; k < n; ++k) {
        in[k] = muteFrames ? 0 : input[pos];
        if (muteFrames) --muteFrames;
        if (++pos >= input.size()) pos = 0;
      }
      {   // the tuner sees the input like the plugin passes it
        float f[512];
        for (size_t k = 0; k < n; ++k) f[k] = in[k] / 8388608.f;
        e.FeedInput(f, (int)n, 44100.0);
      }
      KemperCore* core = e.BeginBlock(true);
      if (!core) { e.EndBlock(); return false; }
      core->setOutputLookahead(e.LiveMode() ? RackEngine::kLiveLookahead : 0);   // as the plugin does
      e.DrainWrites(*core);
      e.SendHostTempo(*core);   // as the plugin does (no-op until a test gives a host tempo)
      core->renderBlock(in.data(), l.data(), r.data(), n);
      if (dspReports) e.AfterRender(*core);
      e.EndBlock();
      for (size_t k = 0; k < n; ++k) lastWindow.push_back(l[k] / 8388608.f);
      frames -= n;
    }
    return true;
  }
  static double db(double x) { return 10.0 * std::log10(x + 1e-30); }
  double rms() const { double s = 0; for (float v : lastWindow) s += (double)v * v; return db(s / std::max<size_t>(1, lastWindow.size())); }
  // energy of (last - previous) relative to the previous window, in dB
  double residual() const {
    double s = 0, d = 0;
    const size_t n = std::min(lastWindow.size(), prevWindow.size());
    for (size_t k = 0; k < n; ++k) { s += (double)prevWindow[k] * prevWindow[k]; const double x = lastWindow[k] - prevWindow[k]; d += x * x; }
    return db(d / (s + 1e-30));
  }
};

static int g_fail = 0, g_pass = 0;
static void check(bool ok, const std::string& what, const std::string& detail = "") {
  printf("  [%s] %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : "  -- ", detail.c_str());
  (ok ? g_pass : g_fail)++;
}
static std::string fmtd(double v) { char b[32]; snprintf(b, sizeof b, "%.1f", v); return b; }

// One control action, then: settle 1 s, measure 1 s; compare against the window before the action.
// Returns {rms change dB, residual dB}.
static std::pair<double, double> act(Rig& R, const std::function<void()>& f) {
  R.render(1);
  const std::vector<float> before = R.lastWindow;
  const double rmsBefore = R.rms();
  f();
  R.e.Flush(nullptr);
  R.render(1);   // settle (parameter smoothing, reverb tails)
  R.render(1);
  R.prevWindow = before;
  return {R.rms() - rmsBefore, R.residual()};
}


// The engine torn down and warmed again for the same rig -- what a VST3 host does around an offline export
// (it deactivates the plug-in to switch it to offline processing, and back afterwards: OnActivate(false) ->
// RackEngine::Release, then the next block warms a new engine; offline, synchronously in that block). Until
// 2026-11-19 the new engine played the rig FILE: a delay switched off on the panel came back on in the export
// and afterwards, while the panel kept showing it off. Now the new engine is told what the panel changed.
// Also: the module LED agrees with the module's on/off state for every effect type (Spring Reverb, type
// 193, and Ionosphere Reverb, 183, are past the end of the firmware's colour tables and had no LED colour).
//
// Sound is compared against fresh engines of the same age (seconds rendered since ready, same place in the
// looped input): the emulation is deterministic, so two engines with the same history match to the last bit,
// while windows of one engine taken at different times differ by the slow drift after a warm-up (~-30 dB on
// the 6505 rig -- as much as switching its reverb). An engine that got the same change at another moment (the
// re-warm sends it before the engine is ready, the reference after) is close but not identical, and gets
// closer with time (3 s after ready: 6505 reverb off -54 dB, Soft Egg spring reverb off -45 dB); "plays X"
// means within -40 dB of the X reference, at least 15 dB closer to it than to the other one, and carrying
// the difference between the two (the effect's wet signal) to the extent X does.
static void rewarmChecks(const RackSettings& s, const std::vector<int32_t>& input) {
  printf("== re-warm (host deactivation, offline export): the new engine plays what the panel shows\n");
  RackEngine e;
  Rig R(e);
  R.dspReports = true;   // the DSP's reports reach the model as in the plugin (they must not undo the edit)
  R.input = input;
  e.Configure(s);
  const FirmwareUi& fw = e.Firmware();
  auto sent = [&](int n) { std::lock_guard<std::mutex> g(R.m); auto it = R.delivered.find(n); return it == R.delivered.end() ? -1 : it->second; };
  auto forget = [&](int n) { std::lock_guard<std::mutex> g(R.m); R.delivered.erase(n); };
  auto settle = [&](int sec) { for (int i = 0; i < sec; ++i) { R.render(1); e.Idle(100000); } };
  auto res = [](const std::vector<float>& a, const std::vector<float>& ref) {   // energy of a - ref over ref, dB
    double s0 = 0, d = 0;
    for (size_t k = 0; k < std::min(a.size(), ref.size()); ++k) { s0 += (double)ref[k] * ref[k]; d += (double)(a[k] - ref[k]) * (a[k] - ref[k]); }
    return Rig::db(d / (s0 + 1e-30));
  };
  const PanelState& st = e.Model().State();

  // every effect type the firmware offers can light its LED (a type without a colour never does)
  {
    std::string dark;
    int types = 0;
    if (const auto* list = fw.listEntries("ClassicTypes"))
      for (const auto& t : *list)
        if (t.first > 0) { ++types; if (fw.typeScreenColor(t.first) <= 1) dark += " " + std::to_string(t.first) + " " + t.second; }
    check(types > 0 && dark.empty(), "every effect type has an LED colour", dark.empty() ? std::to_string(types) + " types" : "none for" + dark);
  }

  // DLY if this rig has it on, else REV
  struct Pick { Module m; RackButton key; int slot; const char* name; };
  const Pick picks[] = {{Module::Delay, RackButton::Delay, 7, "DLY"}, {Module::Reverb, RackButton::Reverb, 8, "REV"}};
  const Pick* p = nullptr;
  int nOn = -1;
  for (const Pick& c : picks) {
    const std::string ns = "Effects/StompEffects/Stomp " + std::to_string(c.slot) + "/";
    const int n = fw.nrpnFor(ns + "[EnableParam]");
    if (e.Model().Value(fw.nrpnFor(ns + "Type"), 0) && e.Model().Value(n, 0)) { p = &c; nOn = n; break; }
  }
  if (!p) { printf("  [info] neither DLY nor REV is on in this rig; re-warm checks skipped\n"); return; }
  const int type = e.Model().Value(fw.nrpnFor("Effects/StompEffects/Stomp " + std::to_string(p->slot) + "/Type"));
  const std::string what = std::string(p->name) + " (" + fw.typeName(type) + ")";
  auto ledMatchesPage = [&](bool on) {
    return e.Model().Value(nOn) == (on ? 1 : 0) && st.moduleLed[(size_t)p->m].on == on && e.Model().OpenModuleOn() == on;
  };

  // references: fresh engines with the effect on (the rig file) and off (switched off through the ring, i.e.
  // at the first block), their 3rd and 6th second after ready. Every engine compared gets silence for its
  // first second after ready, so a change sent at the first block lands before any signal reaches the effect.
  struct Ref { std::vector<float> s3, s6; };
  auto reference = [&](bool off) {
    RackEngine r;
    Rig RR(r);
    RR.dspReports = true;
    RR.input = input;
    r.Configure(s);
    RR.muteFrames = 44100;
    if (off) {
      r.HandleButton(p->key);
      r.HandleButton(RackButton::OnOff);
      r.Flush(nullptr);
    }
    Ref out;
    for (int sec = 1; sec <= 6; ++sec) {
      RR.render(1);
      r.Idle(100000);
      if (sec == 3) out.s3 = RR.lastWindow;
    }
    out.s6 = RR.lastWindow;
    return out;
  };
  const Ref refOn = reference(false), refOff = reference(true);
  const double effect = res(refOn.s3, refOff.s3);
  check(effect > -40, "switching " + what + " changes the output (the checks below would prove nothing otherwise)",
        "residual on vs off " + fmtd(effect) + " dB");
  // the last window matches `ref` far better than the other reference does, and of the difference between
  // the two states (on: the effect's wet signal) it carries what `ref` carries: share 1 = all of it, 0 = none
  struct Match { bool ok; std::string detail; };
  auto plays = [&](const std::vector<float>& w, const std::vector<float>& ref, const std::vector<float>& other) {
    const double r = res(w, ref), ro = res(w, other);
    double dot = 0, dd = 0;
    for (size_t k = 0; k < std::min(w.size(), std::min(ref.size(), other.size())); ++k) {
      const double d = (double)ref[k] - other[k];
      dot += ((double)w[k] - other[k]) * d;
      dd += d * d;
    }
    const double share = dd > 0 ? dot / dd : 0;
    char b[160];
    snprintf(b, sizeof b, "residual %.1f dB, against the other state %.1f dB, share of the difference %.3f", r, ro, share);
    return Match{r < -40 && r < ro - 15 && std::fabs(share - 1) < 0.1, b};
  };
  auto quiet3 = [&](Rig& rig, RackEngine& eng) { for (int i = 0; i < 3; ++i) { rig.render(1); eng.Idle(100000); } };

  {
    R.muteFrames = 44100;
    const bool ok = R.render(1);
    e.Idle(100000);
    settle(2);
    const Match m = plays(R.lastWindow, refOn.s3, refOff.s3);
    check(ok && m.ok, "engine warms, plays the rig", m.detail);
  }
  e.HandleButton(p->key);
  check(ledMatchesPage(true), what + " on: LED lit, page On");
  e.HandleButton(RackButton::OnOff);
  e.Flush(nullptr);
  settle(1);
  check(sent(nOn) == 0 && ledMatchesPage(false), what + " switched off on the panel: LED dark, page Off, DSP told");

  // export: deactivate, then the first offline block warms a new engine
  e.Release();
  forget(nOn);
  R.muteFrames = 44100;
  check(R.render(1), "after Release the next offline block warms a new engine");
  e.Idle(100000);
  settle(2);
  {
    const Match m = plays(R.lastWindow, refOff.s3, refOn.s3);
    check(sent(nOn) == 0 && m.ok, "the export (offline re-warm) plays " + what + " off, as the panel shows", m.detail);
  }
  check(ledMatchesPage(false) && e.Model().Edits().count(nOn), "...LED dark, page Off, the edit kept");

  // back in the DAW: activated again, the warm-up runs on a background thread (as during playback)
  e.Release();
  forget(nOn);
  for (int i = 0; i < 3000 && e.GetStatus() != RackEngine::kReady; ++i) {
    e.BeginBlock(false);
    e.EndBlock();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  check(e.GetStatus() == RackEngine::kReady, "re-activated: the engine warms in the background");
  R.muteFrames = 44100;
  settle(3);
  {
    const Match m = plays(R.lastWindow, refOff.s3, refOn.s3);
    check(sent(nOn) == 0 && m.ok && ledMatchesPage(false), "...and still plays " + what + " off", m.detail);
  }

  // the project saved and reopened (KernAmp::UnserializeState: the rig, then its edits through the ring),
  // then exported
  {
    RackEngine e2;
    Rig R2(e2);
    R2.dspReports = true;
    R2.input = input;
    e2.Configure(e.Settings());
    const auto saved = e.Model().Edits();
    e2.Model().ApplyValues(std::vector<std::pair<int, int>>(saved.begin(), saved.end()), false);
    e2.Flush(nullptr);
    R2.muteFrames = 44100;
    quiet3(R2, e2);
    e2.Release();
    R2.muteFrames = 44100;
    quiet3(R2, e2);
    const Match m = plays(R2.lastWindow, refOff.s3, refOn.s3);
    check(m.ok && e2.Model().Value(nOn) == 0 && !e2.Model().State().moduleLed[(size_t)p->m].on,
          "reopened project, exported: " + what + " still off", m.detail);
  }

  // on again by hand: LED, page and the DSP's message agree. (Not compared by sound: switched on with signal
  // running, a long reverb's tail differs from the reference's for many seconds.)
  e.HandleButton(RackButton::OnOff);
  e.Flush(nullptr);
  settle(1);
  check(sent(nOn) == 1 && ledMatchesPage(true), what + " on again by hand: LED lit, page On, DSP told");

  // reloading the rig (Configure) starts from the file on purpose: edits gone in the model and the DSP alike
  e.HandleButton(RackButton::OnOff);
  e.Flush(nullptr);
  R.render(1);
  e.Configure(e.Settings());
  R.muteFrames = 44100;
  quiet3(R, e);
  {
    const Match m = plays(R.lastWindow, refOn.s3, refOff.s3);
    check(e.Model().Edits().empty() && e.Model().Value(nOn) == 1 && st.moduleLed[(size_t)p->m].on && m.ok,
          "reloading the rig: the file's " + what + " on, in the model and the DSP", m.detail);
  }

  // more panel writes than the ring holds (64) with no block in between -- the host not processing, say --
  // then Release: the new engine must end on the model's value, not on the last one that fit into the ring
  {
    const int n = fw.nrpnFor("Stack/Tonestack/Bass");
    for (int k = 0; k < 100; ++k) {
      e.Model().SetValue(n, 4000 + 40 * k);
      e.Flush(nullptr);
    }
    e.Release();
    forget(n);
    R.render(1);   // no Idle: during an export the UI may not get to push what waited for ring space
    check(sent(n) == e.Model().Value(n), "writes queued beyond the ring before Release: the new engine gets the latest",
          "DSP " + std::to_string(sent(n)) + ", model " + std::to_string(e.Model().Value(n)));
  }

  // a type past the end of the firmware's colour tables, on the panel: LED and page agree
  {
    const int nType = fw.nrpnFor("Effects/StompEffects/Stomp " + std::to_string(p->slot) + "/Type");
    const auto* list = fw.listEntries("ClassicTypes");
    int target = 0;
    if (list) for (const auto& t : *list) if (t.first == 193 || (!target && t.first == 183)) target = t.first;
    if (!target) { printf("  [info] no Spring / Ionosphere Reverb in this firmware's type list\n"); return; }
    e.HandleButton(RackButton::Exit);
    e.HandleButton(p->key);
    for (int k = 0; k < 200 && e.Model().Value(nType) != target; ++k) e.HandleKnob(RackKnob::Type, 1);
    if (!e.Model().Value(nOn)) e.HandleButton(RackButton::OnOff);
    check(e.Model().Value(nType) == target && ledMatchesPage(true), fw.typeName(target) + " in " + p->name + ": LED lit while on",
          "LED rgb " + std::to_string(st.moduleLed[(size_t)p->m].rgb));
    e.HandleButton(RackButton::OnOff);
    check(ledMatchesPage(false), "...and dark while off");
  }
}

int main(int argc, char** argv) {
  if (argc < 5) {
    fprintf(stderr, "usage: rack_e2e <segDir> <unpack-dir> <rig.kipr> <input.wav> [--stress N] [--rewarm-only]\n");
    return 2;
  }
  int stress = 0;
  bool rewarmOnly = false;   // --rewarm-only: just the re-warm checks (rewarmChecks)
  for (int i = 5; i < argc; ++i) {
    if (!strcmp(argv[i], "--stress") && i + 1 < argc) stress = atoi(argv[++i]);
    if (!strcmp(argv[i], "--rewarm-only")) rewarmOnly = true;
  }

  RackEngine e;
  Rig R(e);
  R.input = loadWav24(argv[4]);
  if (R.input.size() < 44100) { fprintf(stderr, "input must be at least 1 s\n"); return 2; }
  R.input.resize(44100);
  RackSettings s{argv[1], argv[2], argv[3]};
  if (rewarmOnly) {
    rewarmChecks(s, R.input);
    printf("== %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
  }

  // "The level does not match the rig on the first load" (2026-11-19): the engine side of a rig's first load
  // (the plugin's constructor + first audio block) and of a later load (after another rig) must be the same.
  // Measured bit-identical (6505 #2 / MeBo Sing Rect 2), so the engine is ruled out. The suspected causes are
  // on the plugin side (not reproduced): the host's copy of the mirrored params and old project states
  // (KernAmp.cpp OnHostIdentified / UnserializeState), which this test cannot reach (no iPlug2 here) -- it
  // only keeps the engine side honest.
  {
    printf("== first load vs. reload\n");
    const std::string rig = argv[3], dir = rig.substr(0, rig.find_last_of('/') + 1);
    std::string other;
    if (DIR* d = opendir(dir.c_str())) {
      while (dirent* x = readdir(d)) {
        const std::string n = x->d_name;
        if (other.empty() && n.size() > 5 && n.substr(n.size() - 5) == ".kipr" && dir + n != rig) other = dir + n;
      }
      closedir(d);
    }
    if (other.empty()) printf("  [info] no second .kipr next to the rig; first load vs. reload not tested\n");
    else {
      e.Configure(s);
      R.pos = 0;
      const bool ok1 = R.render(3);
      const std::vector<float> first = R.lastWindow;
      const double rms1 = R.rms();
      RackSettings sb = s;
      sb.rigPath = other;
      e.Configure(sb);
      const bool okB = R.render(1);
      e.Configure(s);
      R.pos = 0;
      const bool ok2 = R.render(3);
      R.prevWindow = first;
      check(ok1 && okB && ok2 && R.residual() < -100, "a rig plays the same on its first load and when loaded again after another rig",
            "first " + fmtd(rms1) + " dBFS, again " + fmtd(R.rms()) + " dBFS, residual " + fmtd(R.residual()) + " dB");
    }
  }

  e.Configure(s);
  printf("== functional (rig %s)\n", e.Model().State().lcd.title.c_str());
  check(e.Firmware().loaded() && e.HaveRig(), "firmware data + rig loaded", e.Error());
  check(e.Firmware().armTablesLoaded(), "ARM value tables loaded", e.Firmware().armTablesNote());
  check(R.render(2), "engine warms (offline) and renders");
  check(e.GetStatus() == RackEngine::kReady, "status ready");
  R.render(2);
  R.render(1);
  R.render(1);
  const double floorRes = R.residual();
  check(floorRes < -30, "steady state: consecutive 1 s windows match", "residual " + fmtd(floorRes) + " dB, rms " + fmtd(R.rms()) + " dBFS");
  check(R.rms() > -45 && R.rms() < -5, "output level plausible", fmtd(R.rms()) + " dBFS");

  const LcdState& L = e.Model().State().lcd;
  auto sent = [&](int n) { std::lock_guard<std::mutex> g(R.m); auto it = R.delivered.find(n); return it == R.delivered.end() ? -1 : it->second; };
  const FirmwareUi& fw = e.Firmware();

  // EQ page: Bass to minimum and maximum
  e.HandleButton(RackButton::Eq);
  check(!L.home && L.title == "EQ" && L.knobLabel[0] == "Bass", "EQ key opens the EQ page", L.title + " / " + L.knobLabel[0]);
  auto r = act(R, [&] { e.HandleKnob(RackKnob::Soft1, -1.0); });
  check(L.knobValue[0] == "-5.0", "Bass min shows -5.0", L.knobValue[0]);
  check(sent(fw.nrpnFor("Stack/Tonestack/Bass")) == 0, "Bass min reached the DSP (1412=0)");
  check(r.second > floorRes + 15 && r.first < -0.5, "Bass min changes the output", "rms " + fmtd(r.first) + " dB, residual " + fmtd(r.second) + " dB");
  r = act(R, [&] { e.HandleKnob(RackKnob::Soft1, +2.0); });
  check(L.knobValue[0] == "+5.0", "Bass max shows +5.0", L.knobValue[0]);
  check(r.first > 0.5, "Bass max raises the output", "rms " + fmtd(r.first) + " dB");
  act(R, [&] { e.HandleKnob(RackKnob::Soft1, -0.5); });
  check(L.knobValue[0] == "<0.0>" || L.knobValue[0] == "-0.0" || L.knobValue[0] == "+0.0", "Bass back to centre", L.knobValue[0]);
  e.HandleButton(RackButton::Exit);
  check(L.home, "EXIT returns to the rig page");

  // Treble via the Amplifier page? No: EQ page soft knob 3
  e.HandleButton(RackButton::Eq);
  r = act(R, [&] { e.HandleKnob(RackKnob::Soft3, -1.0); });
  check(L.knobValue[2] == "-5.0" && r.second > floorRes + 15, "Treble min shows -5.0 and changes the output", L.knobValue[2] + ", residual " + fmtd(r.second) + " dB");
  act(R, [&] { e.HandleKnob(RackKnob::Soft3, +0.5); });
  e.HandleButton(RackButton::Exit);

  // fixed knobs
  r = act(R, [&] { e.HandleKnob(RackKnob::MasterVolume, +1.0); });
  check(sent(16256) == 16383, "MASTER VOLUME reached the DSP (16256=16383)");
  check(r.first > 1.0, "MASTER VOLUME up raises the output", "rms " + fmtd(r.first) + " dB");
  act(R, [&] { e.HandleKnob(RackKnob::MasterVolume, -0.5); });
  r = act(R, [&] { e.HandleKnob(RackKnob::NoiseGate, +1.0); });
  check(sent(1155) == 16383, "NOISE GATE reached the DSP (1155=16383)");
  check(r.second > floorRes + 10, "NOISE GATE changes the output", "rms " + fmtd(r.first) + " dB, residual " + fmtd(r.second) + " dB");
  act(R, [&] { e.HandleKnob(RackKnob::NoiseGate, -1.0); });

  // the cabinet's ON/OFF (Stack/Cabinet/[EnableParam] = 1538, 2026-11-19): it must change the sound -- the
  // cabinet Type (1536) and "Enabled" (1537) do not, and the host parameter "Cabinet" sent 1536 until then
  {
    const int nCab = fw.nrpnFor("Stack/Cabinet/[EnableParam]");
    e.HandleButton(RackButton::Cab);
    auto rc = act(R, [&] { e.HandleButton(RackButton::OnOff); });
    check(nCab == 1538 && sent(nCab) == 0 && rc.second > floorRes + 10, "CABINET ON/OFF switches the cabinet off (1538 = 0, sound changes)",
          "residual " + fmtd(rc.second) + " dB, rms " + fmtd(rc.first) + " dB");
    act(R, [&] { e.HandleButton(RackButton::OnOff); });
    check(sent(nCab) == 1, "...and on again (1538 = 1)");
    e.HandleButton(RackButton::Exit);
  }

  // module on/off: every stomp slot that holds an effect
  const Module mods[] = {Module::StompA, Module::StompB, Module::StompC, Module::StompD, Module::X, Module::Mod, Module::Delay, Module::Reverb};
  const RackButton keys[] = {RackButton::StompA, RackButton::StompB, RackButton::StompC, RackButton::StompD, RackButton::X, RackButton::Mod, RackButton::Delay, RackButton::Reverb};
  const char* names[] = {"A", "B", "C", "D", "X", "MOD", "DLY", "REV"};
  for (int i = 0; i < 8; ++i) {
    const int slot = i + 1;
    const int type = e.Model().Value(fw.nrpnFor("Effects/StompEffects/Stomp " + std::to_string(slot) + "/Type"), 0);
    if (!type) continue;
    e.HandleButton(keys[i]);
    const bool ledBefore = e.Model().State().moduleLed[(size_t)mods[i]].on;
    r = act(R, [&] { e.HandleButton(RackButton::OnOff); });
    const bool ledAfter = e.Model().State().moduleLed[(size_t)mods[i]].on;
    check(ledBefore != ledAfter, std::string("ON/OFF toggles the ") + names[i] + " LED (" + fw.typeName(type) + ")",
          std::string(ledBefore ? "on" : "off") + " -> " + (ledAfter ? "on" : "off"));
    // A noise gate only acts below its threshold: with a continuously loud input, switching it is
    // (correctly) inaudible. Every other effect must leave a residual above the steady-state floor.
    const bool gate = fw.typeInSet(type, "GateSet");
    if (gate) printf("  [info] %s is a noise gate: on/off residual %s dB (inaudible with this input, not a failure)\n", names[i], fmtd(r.second).c_str());
    else check(r.second > floorRes + 3, std::string("ON/OFF of ") + names[i] + " changes the output", "residual " + fmtd(r.second) + " dB (floor " + fmtd(floorRes) + ")");
    act(R, [&] { e.HandleButton(RackButton::OnOff); });
    check(e.Model().State().moduleLed[(size_t)mods[i]].on == ledBefore, std::string(names[i]) + " LED restored");
    e.HandleButton(RackButton::Exit);
  }

  // paging
  e.HandleButton(RackButton::Amp);
  const std::string p1 = L.subtitle, k1 = L.knobLabel[0];
  e.HandleButton(RackButton::PageRight);
  check(L.subtitle != p1 && L.knobLabel[0] != k1, "PAGE > shows the next amplifier page", p1 + " -> " + L.subtitle);
  e.HandleButton(RackButton::PageLeft);
  check(L.subtitle == p1 && L.knobLabel[0] == k1, "PAGE < returns");

  // TYPE knob: put Green Scream (type 33) into empty slot B, then back to empty
  e.HandleButton(RackButton::Exit);
  e.HandleButton(RackButton::StompB);
  {
    const int nType = fw.nrpnFor("Effects/StompEffects/Stomp 2/Type");
    const int t0 = e.Model().Value(nType);
    if (t0 != 0) printf("  [info] slot B is not empty in this rig (type %d); TYPE test uses it anyway\n", t0);
    auto r = act(R, [&] { for (int k = 0; k < 120 && e.Model().Value(nType) != 33; ++k) e.HandleKnob(RackKnob::Type, 1); });
    const bool led = e.Model().State().moduleLed[(size_t)Module::StompB].on;
    check(e.Model().Value(nType) == 33 && led && L.title == fw.typeName(33) && sent(nType) == 33,
          "TYPE knob sets slot B to " + fw.typeName(33) + ", LED on, page shown", L.title);
    check(r.second > floorRes + 10, "the new effect changes the output", "rms " + fmtd(r.first) + " dB, residual " + fmtd(r.second) + " dB");
    {
      int withDefault = 0, total = 0;
      if (const auto* names = fw.unitParams(nType))
        for (size_t k = 1; k < names->size(); ++k) {
          ++total;
          const ParamFormat* f = fw.paramFormat("Effects/StompEffects/Stomp 2/" + (*names)[k]);
          withDefault += f && f->def >= 0;
        }
      check(withDefault > 0, "new effect gets the firmware's default settings", std::to_string(withDefault) + " of " + std::to_string(total) + " parameters have a declared default");
      e.HandleButton(RackButton::Undo);
      const int afterUndo = e.Model().Value(nType);
      e.HandleButton(RackButton::Redo);
      check(afterUndo != 33 && e.Model().Value(nType) == 33, "UNDO / REDO a type change as one step", std::to_string(afterUndo) + " <-> 33");
    }
    r = act(R, [&] { for (int k = 0; k < 120 && e.Model().Value(nType) != t0; ++k) e.HandleKnob(RackKnob::Type, -1); });
    check(e.Model().Value(nType) == t0 && e.Model().State().moduleLed[(size_t)Module::StompB].on == (t0 != 0),
          "TYPE back to the original type", std::to_string(t0));
  }
  e.HandleButton(RackButton::Exit);
  e.HandleButton(RackButton::Amp);

  // mode knob: TUNER selects the DSP's tuner (which mutes the output itself, TunerMute) and shows the pitch
  {
    const int nSel = fw.nrpnFor("Global/Tuner/TunerSelected");
    const std::vector<int32_t> loop = R.input;
    for (size_t i = 0; i < R.input.size(); ++i)   // A2 = 110 Hz, -12 dBFS
      R.input[i] = (int32_t)(0.25 * 8388607.0 * std::sin(2 * M_PI * 110.0 * (double)i / 44100.0));
    auto r = act(R, [&] { e.SetMode(1); });
    std::string seen;
    for (int k = 0; k < 10 && !L.tunerValid; ++k) { R.render(1); std::this_thread::sleep_for(std::chrono::milliseconds(60)); e.Idle(100000); }
    check(sent(nSel) == 1 && r.first < -30, "TUNER mode: DSP tuner selected, output muted by the DSP", "rms " + fmtd(r.first) + " dB");
    check(L.mode == 1 && L.tunerValid && L.tunerNote == "A" && L.tunerOctave == 2 && std::fabs(L.tunerCents) < 3,
          "tuner reads a 110 Hz sine as A2", L.tunerNote + std::to_string(L.tunerOctave) + " " + fmtd(L.tunerCents) + " ct, " + fmtd(L.tunerHz) + " Hz");
    R.input = loop;
    r = act(R, [&] { e.SetMode(2); });
    check(sent(nSel) == 0 && r.first > 30 && L.mode == 2, "BROWSER mode: tuner off, sound back", "rms " + fmtd(r.first) + " dB");
  }

  // mode knob: PERFORM -- performances from the firmware's factory.db (and .kipf files), five slots each
  {
    const std::string rigBefore = e.Settings().rigPath;
    e.SetMode(3);
    if (e.Performances().size() == 0) {
      printf("  [info] no performance library in this firmware folder (F/factory.db); PERFORM not tested\n");
      e.SetMode(2);
    } else {
      check(e.Idle(0) && RackEngine::IsPerfPath(e.Settings().rigPath) && e.HaveRig(), "PERFORM loads a performance slot",
            e.Settings().rigPath);
      check(R.render(2), "performance slot warms and renders");
      R.render(1);
      check(R.rms() > -50 && L.mode == 3 && L.perfValid && !L.perfName.empty() && L.perfActive == e.SlotIndex(),
            "slot is audible, LCD shows the performance", L.perfName + " / slot " + std::to_string(L.perfActive + 1) + " " +
            L.perfSlot[(size_t)std::max(0, L.perfActive)] + ", " + fmtd(R.rms()) + " dBFS");
      const int slot0 = e.SlotIndex();
      const uint32_t liveSlots = e.LiveRigChanges();
      e.HandleButton(RackButton::RigRight);
      check(e.Idle(0) && e.SlotIndex() != slot0 && L.perfActive == e.SlotIndex(), "RIG > selects the next slot",
            std::to_string(slot0 + 1) + " -> " + std::to_string(e.SlotIndex() + 1) + " " + L.perfSlot[(size_t)e.SlotIndex()]);
      R.render(1);
      // 2026-11-20: into the running engine (the factory rigs carry the standard profile banks)
      check(e.LiveRigChanges() == liveSlots + 1 && e.GetStatus() == RackEngine::kReady && R.rms() > -50,
            "the slot change goes into the running engine, no re-warm", fmtd(R.rms()) + " dBFS");
      const std::string name0 = L.perfName;
      e.HandleButton(RackButton::RigUp);
      check(e.Idle(0) && L.perfName != name0 && L.perfNumber == e.PerformanceIndex() + 1, "RIG up selects the next performance",
            name0 + " -> " + L.perfName);
      check(R.render(2), "next performance renders");
      {   // CC 48 held (value 1): one step, then scrolling until the 0 (600 ms, then every 200 ms)
        const int from = e.PerformanceIndex();
        e.HandleMidiCC(48, 1);
        for (int i = 0; i < 22; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); e.Idle(0); }
        e.HandleMidiCC(48, 0);
        const std::string label = L.popupLabel;
        for (int i = 0; i < 8; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); e.Idle(0); }
        const int n = (int)e.Performances().size();
        const int steps = n ? ((std::atoi(label.c_str() + 12) - 1 - from) % n + n) % n : 0;
        check(steps >= 3 && steps <= 5 && L.popupLabel == label, "CC 48 1 held 1.1 s in PERFORM: scrolls, the 0 stops it",
              std::to_string(steps) + " steps (" + label + "), then " + L.popupLabel);
        e.HandleMidiCC(47, from);   // back to the current performance (nothing loads without a slot)
      }
      e.SetMode(2);
      check(e.Idle(0) && e.Settings().rigPath == rigBefore && L.mode == 2, "BROWSER returns to the rig file", e.Settings().rigPath);
      R.render(2);
    }
  }

  // LIVE mode (2026-11-19): the main output 64 frames early, from the firmware's transmit ring; every early
  // sample must turn out to be the one played (KemperCore's self-check), also across a rig change and edits
  {
    e.SetLiveMode(true);
    R.render(2);
    DspInfo d = e.GetDspInfo();
    check(d.lookahead == RackEngine::kLiveLookahead && d.lookaheadMismatches == 0 && R.rms() > -50,
          "LIVE: output 64 frames early, every early sample final, still audible",
          std::to_string(d.lookahead) + " frames, " + std::to_string(d.lookaheadMismatches) + " mismatches, " + fmtd(R.rms()) + " dBFS");
    act(R, [&] { e.HandleKnob(RackKnob::Gain, 0.3); });
    const auto list = e.BrowseList();
    const std::string before = e.Settings().rigPath;
    // Counted across the rig change only (2026-11-20). Until rig changes went into the running engine, the change
    // re-warmed and the new engine's count started at 0. On 6505 #2 with this input the engine itself hands out
    // ~70 early frames that are not final every few seconds, with or without edits (latency_probe, WAV input,
    // 6.8 s: 70 frames at -81 dBFS output, difference -87.6 dBFS -- inaudible); that is not what this checks.
    const uint64_t mm0 = e.GetDspInfo().lookaheadMismatches;
    for (const auto& p : list) if (p != before) { e.SelectRig(p, false); break; }
    e.Idle(0);
    R.render(3);
    d = e.GetDspInfo();
    check(e.Settings().rigPath != before && d.lookahead == RackEngine::kLiveLookahead && d.lookaheadMismatches == mm0,
          "LIVE: a rig change after a GAIN edit, no mismatch from the change", e.Settings().rigPath.substr(e.Settings().rigPath.find_last_of('/') + 1) +
          ", " + std::to_string(d.lookahead) + " frames, " + std::to_string(d.lookaheadMismatches - mm0) + " new mismatches (" + std::to_string(mm0) + " before)");
    e.SelectRig(before, false);
    e.Idle(0);
    e.SetLiveMode(false);
    R.render(1);
    check(e.GetDspInfo().lookahead == 0 && R.rms() > -50, "LIVE off: back to the firmware's own timing");
  }

  // RIG CHANGE into the running engine (2026-11-20): like the real device, no new engine (the old way: ~1.5 s of
  // silence while one warmed). Offline rendering hides a re-warm (it happens inside one block), so this checks
  // that none happened, that the result plays like a freshly warmed engine with the new rig (same input from the
  // switch on; the live one starts ~75 ms later, after the paced feed, so not bit-exact: rigswitch_probe measured
  // -45 dB at 2 s), that the host tempo is sent again after the new rig's own, that a rig with an old-format profile
  // (banks 0x10/0x20, which the DSP converts and reports back as v3) changes live too and its report is not taken for
  // a new profile, and that a rig without any profile the stream carries still re-warms.
  {
    printf("== rig change into the running engine\n");
    auto standard = [](const std::string& p) {
      std::ifstream f(p, std::ios::binary);
      const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      KiprRig k;
      std::string err;
      // a profile the stream carries: v3 banks, or the old format (0x10/0x20, converted by the DSP; 2026-11-20)
      return ParseKipr(b, k, err) && ((k.blobs.count(0x11) && k.blobs.count(0x21) && k.blobs.count(0x31)) || k.blobs.count(0x10) || k.blobs.count(0x20));
    };
    auto oldFmtOf = [](const std::string& p) {
      std::ifstream f(p, std::ios::binary);
      const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      KiprRig k;
      std::string err;
      return ParseKipr(b, k, err) && (k.blobs.count(0x10) || k.blobs.count(0x20));
    };
    const std::string before = e.Settings().rigPath;
    std::string target, odd, oldFmt;
    for (const auto& p : e.BrowseList()) {
      if (p == before) continue;
      if (standard(p)) { if (target.empty() && !(oldFmtOf(p))) target = p; }
      else if (odd.empty()) odd = p;
      if (oldFmt.empty() && oldFmtOf(p)) oldFmt = p;
    }
    if (target.empty()) printf("  [info] no second rig with a profile in the folder; not tested\n");
    else {
      e.SetHostTime(111.0, 0.0, false);
      R.render(1);   // the host tempo reaches the engine
      const uint64_t frames0 = e.GetDspInfo().frames;
      const uint32_t live0 = e.LiveRigChanges();
      const size_t pos0 = R.pos;
      { std::lock_guard<std::mutex> g(R.m); R.delivered.clear(); }
      e.SelectRig(target, false);
      check(e.Idle(0) && e.LiveRigChanges() == live0 + 1 && e.Settings().rigPath == target && e.GetStatus() == RackEngine::kReady,
            "a rig change goes into the running engine (no re-warm)", target.substr(target.find_last_of('/') + 1));
      R.render(3);
      const uint64_t frames1 = e.GetDspInfo().frames;
      // (DSP Info's frame count is a snapshot the audio thread refreshes every so often: offline it lags behind;
      // a new engine would have started again from 0, far below what this one had counted)
      check(frames1 > frames0 + 2 * 44100 && frames1 - frames0 < 4 * 44100, "the DSP kept running through it (frames counted on)",
            std::to_string(frames0) + " -> " + std::to_string(frames1));
      const int tn = e.Firmware().nrpnFor("Patch/Tempo");
      {
        std::lock_guard<std::mutex> g(R.m);
        check(R.delivered.count(-1) && R.delivered.count(tn) && R.delivered[tn] == 111 * 64, "the host tempo is sent again after the new rig");
      }
      // The reference: the same engine re-warmed (Release: a new engine with the new rig's stream and the writes this
      // one was given -- the globals earlier sections set stay set in a running DSP, a brand-new engine would not
      // have them), the same input from the switch on.
      const std::vector<float> live = R.lastWindow;
      auto compare = [&](const std::vector<float>& ref) {
        double sig = 0, dif = 0;
        for (size_t k = 2 * 44100; k < 3 * 44100 && k < live.size() && k < ref.size(); ++k) {
          sig += (double)ref[k] * ref[k];
          const double x = live[k] - ref[k];
          dif += x * x;
        }
        return std::make_pair(Rig::db(dif / (sig + 1e-30)), Rig::db(sig / 44100));
      };
      e.Release();
      R.pos = pos0;
      R.render(3);
      const auto rw = compare(R.lastWindow);
      check(rw.first < -30 && rw.second > -60, "it plays like the engine warmed with that rig (2-3 s after the change)",
            "residual " + fmtd(rw.first) + " dB, level " + fmtd(rw.second) + " dBFS");
      if (!oldFmt.empty()) {   // the engine plays `target` (standard), re-warmed by the comparison above
        const uint32_t live1 = e.LiveRigChanges();
        const int gen0 = e.NewProfileGeneration();
        const size_t posO = R.pos;
        R.dspReports = true;   // the DSP's conversion report reaches the engine, as in the plug-in
        e.SelectRig(oldFmt, false);
        e.Idle(0);
        R.render(3);
        for (int k = 0; k < 3; ++k) e.Idle(100000);   // decode what the DSP reported
        const std::vector<float> liveO = R.lastWindow;
        check(e.LiveRigChanges() == live1 + 1 && !e.HasNewProfile() && e.NewProfileGeneration() == gen0,
              "a rig with an old-format profile changes live; the DSP's converted blobs are not a new profile",
              oldFmt.substr(oldFmt.find_last_of('/') + 1));
        e.Release();
        R.pos = posO;
        R.render(3);
        double sig = 0, dif = 0;
        for (size_t k = 2 * 44100; k < 3 * 44100 && k < liveO.size() && k < R.lastWindow.size(); ++k) {
          sig += (double)R.lastWindow[k] * R.lastWindow[k];
          const double x = liveO[k] - R.lastWindow[k];
          dif += x * x;
        }
        const double res = Rig::db(dif / (sig + 1e-30));
        check(res < -30, "...and plays like that rig warmed (2-3 s after the change)", "residual " + fmtd(res) + " dB");
        R.dspReports = false;
      }
      if (!odd.empty()) {
        const uint32_t live1 = e.LiveRigChanges();
        e.SelectRig(odd, false);
        e.Idle(0);
        check(e.LiveRigChanges() == live1 && R.render(1) && e.Settings().rigPath == odd,
              "a rig without a profile the stream carries re-warms instead", odd.substr(odd.find_last_of('/') + 1));
      }
      e.SetHostTime(0.0, 0.0, false);
      e.SelectRig(before, false);
      e.Idle(0);
      R.render(1);
    }
  }

  // Rig Manager's Profiling Assistant (2026-11-19): its writes run the plug-in's profiling steps
  {
    using P = RackEngine::ProfPhase;
    bool refused = false;
    e.SetMode(4);
    check(e.ProfilingPhase() == P::Armed, "PROFILER mode arms profiling");
    bool ok = false;
    act(R, [&] { ok = e.ProfilingFromRemote(16067, 1, refused); });
    check(ok && !refused && e.ProfilingPhase() == P::Measuring && sent(16067) == 1,
          "RM's Start Profiling starts the measurement (16067 = 1 to the DSP)");
    act(R, [&] { ok = e.ProfilingFromRemote(16067, 0, refused); });
    check(ok && e.ProfilingPhase() == P::Armed && sent(16067) == 0, "RM's Abort stops it");
    check(e.ProfilingFromRemote(16079, 1, refused) && refused, "RM's Profiling 2.0 is refused (not emulated)");
    act(R, [&] { ok = e.ProfilingFromRemote(16066, 1, refused); });
    check(ok && !refused && e.Model().Value(16066) == 1 && sent(16066) == 1, "RM's Clean / Distorted is set");
    check(e.ProfilingFromRemote(16077, 5000, refused) && e.Model().Value(16077) == 5000, "RM's Return Level is set");
    e.ProfilingFromRemote(16066, 0, refused);
    e.SetMode(2);
    e.Idle(0);
    check(e.ProfilingFromRemote(16067, 1, refused) && refused && e.ProfilingPhase() == P::Off, "RM's Start outside PROFILER mode is refused");
    check(!e.ProfilingFromRemote(1412, 0, refused), "a rig parameter is not a profiling command");
  }

  // section keys: STACK / EFFECTS take the section out of the signal path
  e.HandleButton(RackButton::Exit);
  {
    auto r = act(R, [&] { e.HandleButton(RackButton::Stack); });
    check(e.Model().State().sectionMuted[1] && !L.chainOn[4] && r.second > floorRes + 10, "STACK bypasses the stack",
          "rms " + fmtd(r.first) + " dB, residual " + fmtd(r.second) + " dB");
    act(R, [&] { e.HandleButton(RackButton::Stack); });
    check(!e.Model().State().sectionMuted[1] && L.chainOn[4], "STACK again restores it");
    const bool revOn = e.Model().State().moduleLed[(size_t)Module::Reverb].on;
    r = act(R, [&] { e.HandleButton(RackButton::Effects); });
    check(e.Model().State().sectionMuted[2] && !e.Model().State().moduleLed[(size_t)Module::Reverb].on && (!revOn || r.second > floorRes + 3),
          "EFFECTS bypasses X / MOD / DLY / REV (LEDs off)", "residual " + fmtd(r.second) + " dB");
    act(R, [&] { e.HandleButton(RackButton::Effects); });
    check(e.Model().State().moduleLed[(size_t)Module::Reverb].on == revOn, "EFFECTS again restores them");
  }

  // COPY / PASTE: the reverb slot into empty slot B, then UNDO
  {
    const int nTypeB = fw.nrpnFor("Effects/StompEffects/Stomp 2/Type"), nTypeR = fw.nrpnFor("Effects/StompEffects/Stomp 8/Type");
    const int tB = e.Model().Value(nTypeB), tR = e.Model().Value(nTypeR);
    e.HandleButton(RackButton::Reverb);
    check(e.ButtonLight(RackButton::Copy) > 0.5f && e.ButtonLight(RackButton::Lock) > 0.5f, "COPY / LOCK lit on a module page");
    e.HandleButton(RackButton::Copy);
    check(L.dialog && L.dialogTitle == fw.uiText(ArmDisplay::UiText::CopyEffect), "COPY copies the effect", L.dialogTitle + " " + L.dialogText);
    e.HandleButton(RackButton::Exit);
    e.HandleButton(RackButton::Exit);
    e.HandleButton(RackButton::StompB);
    check(e.ButtonLight(RackButton::Paste) > 0.5f, "PASTE lit on another effect slot");
    auto r = act(R, [&] { e.HandleButton(RackButton::Paste); });
    const bool revLed = e.Model().State().moduleLed[(size_t)Module::Reverb].on;
    check(e.Model().Value(nTypeB) == tR && sent(nTypeB) == tR && e.Model().State().moduleLed[(size_t)Module::StompB].on == revLed,
          "PASTE puts the copied effect into slot B (same on/off state)", fw.typeName(tR) + (revLed ? " on" : " off") + ", residual " + fmtd(r.second) + " dB");
    e.HandleButton(RackButton::Exit);   // close the notice
    act(R, [&] { e.HandleButton(RackButton::Undo); });
    check(e.Model().Value(nTypeB) == tB, "UNDO takes the paste back in one step");
    e.HandleButton(RackButton::Exit);
    e.HandleButton(RackButton::Amp);
    check(e.ButtonLight(RackButton::Paste) < 0.5f, "PASTE dark where the clip does not fit (effect -> amp)");
    e.HandleButton(RackButton::Exit);
  }
  e.HandleButton(RackButton::Amp);

  // key backlights: lit where the key does something in the current state
  auto lit = [&](RackButton b) { return e.ButtonLight(b) > 0.5f; };
  check(lit(RackButton::Exit) && lit(RackButton::OnOff) && !lit(RackButton::PageLeft) && lit(RackButton::PageRight),
        "edit page 1: EXIT, ON/OFF, PAGE > lit, PAGE < dark");
  e.HandleButton(RackButton::Exit);
  check(!lit(RackButton::Exit) && !lit(RackButton::OnOff) && !lit(RackButton::PageLeft) && !lit(RackButton::PageRight),
        "rig page: EXIT, ON/OFF, PAGE keys dark");
  check(lit(RackButton::Amp) && lit(RackButton::StompA) && lit(RackButton::RigRight) && !lit(RackButton::Lock),
        "rig page: module and RIG keys lit, unwired LOCK dark");

  // TAP: flashes at the rig tempo; four taps 400 ms apart set 150 bpm (the rig is at 120) (Patch/Tempo, 1/64 bpm)
  {
    int on = 0, n = 0, edges = 0;
    bool prev = lit(RackButton::Tap);
    for (auto t0 = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2); ++n) {
      const bool l = lit(RackButton::Tap);
      on += l; edges += l && !prev; prev = l;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const double bpm0 = e.TempoBpm();
    check(edges >= (int)(bpm0 / 30) - 1 && edges <= (int)(bpm0 / 30) + 1 && on > n / 10 && on < n / 3,
          "TAP flashes on the beat", fmtd(bpm0) + " bpm, " + std::to_string(edges) + " flashes in 2 s, lit " + std::to_string(on * 100 / n) + "%");
    // 2026-11-21: TAP goes into the DSP (Global/Tap), which measures the taps in audio time and reports the tempo
    R.dspReports = true;
    e.Idle(100000);   // the DSP's report ring, filled by the renders above, drained
    for (int i = 0; i < 4; ++i) {
      e.HandleButton(RackButton::Tap);
      e.Flush(nullptr);
      R.renderFrames(17640);   // 400 ms
      e.Idle(100000);
    }
    R.render(1);
    e.Idle(100000);
    const int tempo = fw.nrpnFor("Patch/Tempo");
    check(e.Model().Value(tempo) >= 149 * 64 && e.Model().Value(tempo) <= 151 * 64 && e.Model().Edits().count(tempo) &&
          L.popupLabel == "Tempo", "TAP x4 at 400 ms: the DSP measures 150 bpm (a rig edit, shown on the LCD)",
          std::to_string(e.Model().Value(tempo)) + " (" + fmtd(e.TempoBpm()) + " bpm), " + L.popupLabel + " = " + L.popupValue);
  }

  // host tempo (DAW sync): the rig tempo follows the host; TAP then only moves the beat; with the transport
  // running TAP flashes on the host's beats; a fresh engine gets the host tempo again after its rig stream
  // set the rig's own; following off leaves the rig tempo alone
  {
    const int tempo = fw.nrpnFor("Patch/Tempo");
    check(!e.HostTempoActive(), "host tempo: inactive while the host gives none");
    e.SetHostTime(97.5, 0.0, false);
    check(e.HostTempoActive() && e.FollowHostTempo(), "host tempo: the model follows the host");
    e.Flush(nullptr);
    R.render(1);
    check(sent(tempo) == 97 * 64 + 32 && std::fabs(e.TempoBpm() - 97.5) < 0.01, "host tempo 97.5 bpm reaches the DSP",
          std::to_string(sent(tempo)) + " (" + fmtd(e.TempoBpm()) + " bpm)");
    {   // the TAP test above left its own tempo edit (150 bpm): the host's must not replace it
      const auto& ed = e.Model().Edits();
      check(!ed.count(tempo) || ed.at(tempo) != 97 * 64 + 32, "host tempo is not a rig edit");
    }
    for (int i = 0; i < 3; ++i) {
      if (i) std::this_thread::sleep_for(std::chrono::milliseconds(300));
      e.HandleButton(RackButton::Tap);
    }
    e.Flush(nullptr);
    R.render(1);
    check(sent(tempo) == 97 * 64 + 32 && std::fabs(e.TempoBpm() - 97.5) < 0.01, "TAP does not override the host tempo",
          fmtd(e.TempoBpm()) + " bpm");
    e.Model().SetValue(tempo, 140 * 64);   // a tempo edited by hand (rig page) goes back to the host's
    check(e.FollowHostTempo() && e.Model().Value(tempo) == 97 * 64 + 32, "a hand-edited tempo goes back to the host's");
    e.Flush(nullptr);
    R.render(1);
    check(sent(tempo) == 97 * 64 + 32, "...and the DSP gets the host tempo again", std::to_string(sent(tempo)));
    // transport running at 120 bpm, song position on a beat: lit now, dark half a beat later
    e.SetHostTime(120.0, 8.0, true);
    const bool onBeat = lit(RackButton::Tap);
    e.SetHostTime(120.0, 8.5, true);
    check(onBeat && !lit(RackButton::Tap), "TAP flashes on the host's beats while the transport runs");
    // a new engine (same rig, re-warmed): its rig stream sets the rig tempo; the host tempo must follow it
    e.SetHostTime(133.0, 0.0, false);
    { std::lock_guard<std::mutex> g(R.m); R.delivered.erase(tempo); }
    e.Configure(e.Settings());
    R.render(2);
    check(sent(tempo) == 133 * 64, "a re-warmed engine gets the host tempo after its rig loads", std::to_string(sent(tempo)));
    e.SetFollowHostTempo(false);
    e.SetHostTime(90.0, 0.0, false);
    { std::lock_guard<std::mutex> g(R.m); R.delivered.erase(tempo); }
    check(!e.HostTempoActive() && !e.FollowHostTempo(), "following off: the host tempo is ignored");
    R.render(1);
    check(sent(tempo) == -1, "following off: nothing sent", std::to_string(sent(tempo)));
    e.SetHostTime(0.0, 0.0, false);
    e.SetFollowHostTempo(true);
  }

  // rig browser tabs: soft button 1 = filter, 2 = sort order (labels from the firmware's lists)
  {
    auto label = [&](const char* list, int v) -> std::string {
      if (const auto* l = fw.listEntries(list)) for (const auto& x : *l) if (x.first == v) return x.second;
      return "?";
    };
    check(L.home && L.softButton[0] == label("FilterList", 0) && L.softButton[1] == label("SortList", 1) && !L.softButton[0].empty(),
          "rig page tabs show the filter and sort order", L.softButton[0] + " | " + L.softButton[1]);
    check(lit(RackButton::Soft1) && lit(RackButton::Soft2), "filter / sort soft keys lit");
    const auto byName = e.BrowseList();
    bool namesOk = byName.size() > 1;
    e.HandleButton(RackButton::Soft2);   // next sort order in the firmware's list
    const auto next = e.BrowseList();
    check(e.RigSort() != 1 && L.softButton[1] == label("SortList", e.RigSort()) && next.size() == byName.size(),
          "SORT key steps the sort order", L.softButton[1] + " (code " + std::to_string(e.RigSort()) + ")");
    int guard = 0;
    while (e.RigSort() != 0 && guard++ < 12) e.HandleButton(RackButton::Soft2);
    const auto za = e.BrowseList();
    check(e.RigSort() == 0 && za.size() == byName.size() && std::equal(za.begin(), za.end(), byName.rbegin()) && namesOk,
          "name Z-A is the reverse of A-Z", std::to_string(za.size()) + " rigs");
    guard = 0;
    while (e.RigSort() != 1 && guard++ < 12) e.HandleButton(RackButton::Soft2);
    check(e.RigSort() == 1, "sort order cycles back to by-name");
    guard = 0;
    while (e.RigFilter() != 4 && guard++ < 10) e.HandleButton(RackButton::Soft1);
    const auto same = e.BrowseList();
    check(e.RigFilter() == 4 && !same.empty() && same.size() <= byName.size() && L.softButton[0] == label("FilterList", 4),
          "FILTER key: current author", L.softButton[0] + ", " + std::to_string(same.size()) + " of " + std::to_string(byName.size()) + " rigs");
    guard = 0;
    while (e.RigFilter() != 0 && guard++ < 10) e.HandleButton(RackButton::Soft1);
    check(e.RigFilter() == 0 && e.BrowseList().size() == byName.size(), "filter cycles back to all rigs");
  }

  // LOCK the amplifier, then change rigs: the amp keeps its settings
  e.HandleButton(RackButton::Amp);
  e.HandleButton(RackButton::Lock);
  const auto ampUnit = e.Model().ModuleUnit(Module::Amp);
  std::vector<int> ampLocked;
  for (int n : ampUnit) ampLocked.push_back(e.Model().Value(n));
  check(e.IsLocked(Module::Amp) && L.locked && !ampUnit.empty(), "LOCK locks the open module", std::to_string(ampUnit.size()) + " parameters");
  e.HandleButton(RackButton::Exit);
  check(L.chainLocked[4], "rig page marks the locked amp");

  // rig browsing: RIG > then re-warm
  const std::string rig1 = L.title;
  e.HandleButton(RackButton::RigRight);
  check(!e.PendingRig().empty(), "RIG > selects a target", e.PendingRig());
  check(e.Idle(0), "debounced step re-configures");
  check(L.title != rig1 && !L.title.empty(), "LCD shows the next rig", rig1 + " -> " + L.title);
  check(R.render(2), "new rig warms and renders");
  R.render(2);
  check(R.rms() > -45, "new rig is audible", fmtd(R.rms()) + " dBFS");
  {
    int same = 0;
    for (size_t k = 0; k < ampUnit.size(); ++k) same += e.Model().Value(ampUnit[k]) == ampLocked[k];
    int deliveredOk = 0;
    for (size_t k = 0; k < ampUnit.size(); ++k) deliveredOk += sent(ampUnit[k]) == ampLocked[k] || e.Model().Value(ampUnit[k]) == ampLocked[k];
    check(same == (int)ampUnit.size() && L.chainLocked[4], "locked amp kept across the rig change",
          std::to_string(same) + " of " + std::to_string(ampUnit.size()) + " parameters");
    e.HandleButton(RackButton::Amp);
    e.HandleButton(RackButton::Lock);
    check(!e.IsLocked(Module::Amp), "LOCK again unlocks");
    e.HandleButton(RackButton::Exit);
  }

  // a front knob's value on the LCD while it turns (popup), gone 1.5 s after the last turn; soft keys work
  // under it
  {
    e.HandleKnob(RackKnob::NoiseGate, 0.05);
    check(L.popup && L.popupLabel == "Noise Gate" && !L.popupValue.empty(), "NOISE GATE shows its value on the LCD",
          L.popupLabel + " = " + L.popupValue);
    const std::string v1 = L.popupValue;
    e.HandleKnob(RackKnob::NoiseGate, 0.2);
    check(L.popup && L.popupValue != v1, "...and the value follows the knob", v1 + " -> " + L.popupValue);
    e.HandleKnob(RackKnob::DelayMix, 0.1);
    check(L.popup && L.popupLabel == "Delay Mix", "DELAY MIX shows its value", L.popupLabel + " = " + L.popupValue);
    e.HandleButton(RackButton::Eq);
    check(!L.home && L.title == "EQ", "a key works while the value shows", L.title);
    e.HandleButton(RackButton::Exit);
    e.Idle();
    check(L.popup, "value still shown right after turning");
    std::this_thread::sleep_for(std::chrono::milliseconds(1600));
    e.Idle();
    check(!L.popup, "value gone 1.5 s after the last turn");
    e.Idle();
    e.HandleKnob(RackKnob::Soft2, 0.05);   // rig page: Middle -- only its name is on the page
    check(L.home && L.popup && L.popupLabel == L.knobLabel[1] && !L.popupValue.empty(), "rig page soft knob shows its value",
          L.popupLabel + " = " + L.popupValue);
    e.HandleKnob(RackKnob::Soft2, -0.05);
    e.HandleKnob(RackKnob::NoiseGate, -0.25);   // back where it was
    e.HandleKnob(RackKnob::DelayMix, -0.1);
    e.Flush(nullptr);
    R.render(1);
  }

  // SYSTEM / QUICK pages (put together from firmware parameters), and the keys that show what they did
  {
    e.HandleButton(RackButton::System);
    check(!L.home && L.title == "System" && L.knobLabel[0] == "Master Tune" && !L.knobValue[0].empty() && lit(RackButton::System),
          "SYSTEM opens the system page", L.title + ": " + L.knobLabel[0] + " = " + L.knobValue[0] + ", " + L.knobLabel[1] + " = " + L.knobValue[1]);
    check(L.pages >= 2, "system page has more than one page", std::to_string(L.pages));
    {   // the pedal links are soft buttons there; MorphPed > Wah pressed: off, pressed again: on (the defaults)
      e.SetPedalLinks("");
      int page = -1, btn = -1;
      for (int pg = 0; pg < L.pages && btn < 0; ++pg) {
        for (int i = 0; i < 4; ++i) if (L.softButton[(size_t)i] == "MorphPed > Wah") { page = pg; btn = i; }
        if (btn < 0) e.HandleButton(RackButton::PageRight);
      }
      const RackButton soft[4] = {RackButton::Soft1, RackButton::Soft2, RackButton::Soft3, RackButton::Soft4};
      const bool shownOn = btn >= 0 && L.softButtonOn[(size_t)btn];
      if (btn >= 0) { e.HandleButton(soft[btn]); e.Flush(nullptr); }
      const std::string after = e.PedalLinks();
      const bool shownOff = btn >= 0 && !L.softButtonOn[(size_t)btn];
      if (btn >= 0) { e.HandleButton(soft[btn]); e.Flush(nullptr); }
      check(btn >= 0 && shownOn && shownOff && after == "0001" && e.PedalLinks() == "0011" && !e.Model().Edits().count(fw.nrpnFor("System/MIDI/Morph_to_Wah")),
            "SYSTEM page: MorphPed > Wah soft button toggles the link", "page " + std::to_string(page + 1) + " button " + std::to_string(btn + 1) + ", " + after);
      e.TakePedalLinksChanged();
      while (L.page > 0) e.HandleButton(RackButton::PageLeft);
    }
    e.HandleButton(RackButton::Quick);
    const int nDef = fw.nrpnFor("Stack/Amp/Definition");
    check(!L.home && L.title == "Quick" && L.knobLabel[1] == "Definition", "QUICK opens the quick page",
          L.knobLabel[0] + " / " + L.knobLabel[1] + " / " + L.knobLabel[2] + " / " + L.knobLabel[3]);
    const int d0 = e.Model().Value(nDef);
    auto r2 = act(R, [&] { e.HandleKnob(RackKnob::Soft2, d0 > 8192 ? -0.4 : 0.4); });
    check(sent(nDef) == e.Model().Value(nDef) && sent(nDef) != d0, "QUICK: Definition reaches the DSP", std::to_string(d0) + " -> " + std::to_string(sent(nDef)));
    e.Idle();
    e.HandleButton(RackButton::Undo);
    check(L.popup && L.popupLabel == "Undo" && L.popupValue.find("Definition") != std::string::npos && e.Model().Value(nDef) == d0,
          "UNDO shows what it undid", L.popupValue);
    e.HandleButton(RackButton::Redo);
    check(L.popup && L.popupLabel == "Redo", "REDO shows what it redid", L.popupValue);
    e.HandleButton(RackButton::Undo);
    e.HandleButton(RackButton::Exit);
    e.HandleButton(RackButton::Stack);
    check(L.popup && L.popupLabel == "STACK" && L.popupValue == "Bypassed", "STACK shows its state", L.popupValue);
    e.HandleButton(RackButton::Stack);
    check(L.popupValue == "On", "...and On again", L.popupValue);
    e.HandleButton(RackButton::Tap);
    check(L.popup && L.popupLabel.compare(0, 5, "Tempo") == 0 && !L.popupValue.empty(), "TAP shows the tempo", L.popupLabel + " = " + L.popupValue);
    e.HandleButton(RackButton::Delay);
    if (e.Model().CanToggleOnOff()) {
      e.HandleButton(RackButton::OnOff);
      check(L.popup && (L.popupValue == "On" || L.popupValue == "Off"), "ON/OFF shows the module's state", L.popupLabel + " " + L.popupValue);
      e.HandleButton(RackButton::OnOff);
    }
    e.HandleButton(RackButton::Exit);
    e.Flush(nullptr);
    R.render(1);
  }

  // MIDI from a floorboard (2026-11-20): the device's CC map (KEMPER PROFILER MIDI Parameter Documentation 14.2) through
  // RackEngine::HandleMidiCC, an NRPN write, and a double-click on a knob (ResetKnob)
  {
    printf("== MIDI CC / NRPN, knob reset\n");
    auto stompP = [](int slot, const char* p) { return std::string("Effects/StompEffects/Stomp ") + std::to_string(slot) + "/" + p; };
    // the documented NRPN addresses are the model's numbers: module A page 50, DLY page 60, REV page 61
    check(fw.nrpnFor(stompP(1, "Type")) == 50 * 128 && fw.nrpnFor(stompP(7, "Type")) == 60 * 128 && fw.nrpnFor(stompP(8, "Type")) == 61 * 128 &&
          fw.nrpnFor(stompP(1, "[EnableParam]")) == 50 * 128 + 3 && fw.nrpnFor("Patch/Panorama") == 4 * 128 + 3,
          "documented NRPN addresses = the firmware's parameter numbers (A 50, DLY 60, REV 61, On/Off +3, Panorama 4/3)");
    // a module switch: the first of A..D, X, MOD that holds an effect (CC 17-20, 22, 24)
    int slot = 0;
    for (int k = 1; k <= 6 && !slot; ++k) if (e.Model().Value(fw.nrpnFor(stompP(k, "Type"))) != 0) slot = k;
    bool placed = false;   // the rig has none: a Pure Booster (type 115) into A for the test, taken out afterwards
    if (!slot) {
      slot = 1;
      e.Model().SetValue(fw.nrpnFor(stompP(1, "Type")), 115);
      e.Model().SetValue(fw.nrpnFor(stompP(1, "[EnableParam]")), 1);
      e.Flush(nullptr);
      R.render(1);
      placed = true;
    }
    const int ccSlot = slot <= 4 ? 16 + slot : slot == 5 ? 22 : 24;
    const size_t ledOf[7] = {0, (size_t)Module::StompA, (size_t)Module::StompB, (size_t)Module::StompC, (size_t)Module::StompD, (size_t)Module::X, (size_t)Module::Mod};
    if (slot) {
      const int en = fw.nrpnFor(stompP(slot, "[EnableParam]"));
      const int was = e.Model().Value(en);
      const size_t led = ledOf[slot];
      check(e.HandleMidiCC(ccSlot, 0), "CC " + std::to_string(ccSlot) + " handled");
      e.Flush(nullptr);
      R.render(1);
      check(e.Model().Value(en) == 0 && sent(en) == 0 && !e.Model().State().moduleLed[led].on, "CC " + std::to_string(ccSlot) + " 0: the module is off (DSP told, LED off)");
      e.HandleMidiCC(ccSlot, 1);
      e.Flush(nullptr);
      R.render(1);
      check(e.Model().Value(en) == 1 && sent(en) == 1 && e.Model().State().moduleLed[led].on, "CC " + std::to_string(ccSlot) + " 1: on again");
      e.HandleMidiCC(16, 0);   // all modules off ...
      e.Flush(nullptr);
      int anyOn = 0;
      for (int k = 1; k <= 8; ++k) anyOn += e.Model().Value(fw.nrpnFor(stompP(k, "Type"))) != 0 && e.Model().Value(fw.nrpnFor(stompP(k, "[EnableParam]"))) != 0;
      check(anyOn == 0, "CC 16: all modules off");
      e.HandleMidiCC(16, 0);   // ... and the same ones back on
      e.Flush(nullptr);
      check(e.Model().Value(en) == 1, "CC 16 again: back on");
      e.HandleMidiCC(ccSlot, was);
      if (placed) e.Model().SetValue(fw.nrpnFor(stompP(1, "Type")), 0);
      e.Flush(nullptr);
    }
    // DLY off without spillover: the slot's StompMuteTail action goes to the DSP first
    {
      const int nT7 = fw.nrpnFor(stompP(7, "Type"));
      const int t7 = e.Model().Value(nT7);
      const int en7 = fw.nrpnFor(stompP(7, "[EnableParam]")), mute7 = fw.nrpnFor(stompP(7, "StompMuteTail"));
      if (t7 == 0) { e.Model().SetValue(nT7, 146); e.Model().SetValue(en7, 1); e.Flush(nullptr); R.render(1); }   // a Single Delay
      check(mute7 >= 0, "DLY has a StompMuteTail action (ActionController1)");
      if (mute7 >= 0) {
        const int was = e.Model().Value(en7);
        e.HandleMidiCC(26, 0);
        e.Flush(nullptr);
        R.render(1);
        check(sent(mute7) == 1 && sent(en7) == 0, "CC 26 0: DLY off, tail cut (StompMuteTail sent)");
        e.HandleMidiCC(27, 1);
        e.Flush(nullptr);
        R.render(1);
        check(sent(en7) == 1, "CC 27 1: DLY on again");
        e.HandleMidiCC(27, was ? 1 : 0);
        if (t7 == 0) e.Model().SetValue(nT7, 0);
        e.Flush(nullptr);
      }
    }
    // continuous controllers: 7 bits mapped like the device's CC 119 (64 -> 8192, 127 -> 16383)
    check(RackEngine::Midi7To14(0) == 0 && RackEngine::Midi7To14(64) == 8192 && RackEngine::Midi7To14(127) == 16383, "7-bit -> 14-bit: 0, 8192, 16383");
    {
      const int nMix = fw.nrpnFor(stompP(7, "DelayMix")), nPan = fw.nrpnFor("Patch/Panorama");
      const int mix0 = e.Model().Value(nMix), pan0 = e.Model().Value(nPan);
      e.HandleMidiCC(68, 100);
      e.HandleMidiCC(10, 80);
      e.Flush(nullptr);
      R.render(1);
      check(e.Model().Value(nMix) == RackEngine::Midi7To14(100) && sent(nMix) == RackEngine::Midi7To14(100), "CC 68 sets Delay Mix", std::to_string(sent(nMix)));
      check(e.Model().Value(nPan) == RackEngine::Midi7To14(80) && sent(nPan) == RackEngine::Midi7To14(80), "CC 10 sets Panorama",
            "nrpn " + std::to_string(nPan) + " model " + std::to_string(e.Model().Value(nPan, -1)) + " sent " + std::to_string(sent(nPan)) + " was " + std::to_string(pan0));
      // NRPN: address page/number, 14-bit value (CC 99, 98, 6, 38 are assembled by the plug-in)
      e.HandleMidiNrpn(nMix, 5000);
      e.Flush(nullptr);
      R.render(1);
      check(e.Model().Value(nMix) == 5000 && sent(nMix) == 5000, "NRPN write (Delay Mix = 5000)");
      e.HandleMidiNrpn(16383 - 7, 1);   // not a parameter of this firmware (or a global): no crash, model sane
      // double-click reset: back to the rig's value
      e.HandleKnob(RackKnob::DelayMix, +0.2);
      check(e.ResetKnob(RackKnob::DelayMix) && e.Model().Value(nMix) == e.Model().LoadedValue(nMix), "double-click on DELAY MIX: back to the rig's value",
            std::to_string(e.Model().Value(nMix)) + " (rig " + std::to_string(e.Model().LoadedValue(nMix)) + ", was " + std::to_string(mix0) + ")");
      check(!e.ResetKnob(RackKnob::Gain), "GAIN / VOLUME: reset by the plug-in (host parameters)");
      e.HandleMidiNrpn(nPan, pan0);
      e.Flush(nullptr);
    }
    // pedals: the DSP's own parameters 1 / 4 / 7 (the ARM's Controller00x_ToDSP), not edits of the rig
    {
      auto r = act(R, [&] { e.HandleMidiCC(7, 0); });
      check(sent(7) == 0 && r.first < -30, "CC 7 0 (volume pedal): the output drops", "rms change " + fmtd(r.first) + " dB");
      r = act(R, [&] { e.HandleMidiCC(7, 127); });
      check(sent(7) == 16383 && r.first > 30, "CC 7 127: back up", "rms change " + fmtd(r.first) + " dB");
      e.HandleMidiCC(1, 64);
      e.HandleMidiCC(4, 0);
      e.Flush(nullptr);
      R.render(1);
      check(sent(1) == 8192 && sent(4) == 0 && e.Pedal(1) == 8192 && e.Pedal(4) == 0, "CC 1 / CC 4 reach the DSP as parameters 1 / 4 (wah / pitch pedal)");
      check(!e.Model().Edits().count(1) && !e.Model().Edits().count(4) && !e.Model().Edits().count(7), "pedals are not edits of the rig");
    }
    // pedal links (SYSTEM page, the device's System Settings): defaults MorphPed > Wah / Pitch on, WahPed > Vol / Pitch off
    {
      const int nVol = fw.nrpnFor("System/MIDI/VolumePedal_to_Wah"), nPit = fw.nrpnFor("System/MIDI/PitchPedal_to_Wah");
      const int nMw = fw.nrpnFor("System/MIDI/Morph_to_Wah"), nMp = fw.nrpnFor("System/MIDI/Morph_to_Pitch");
      e.SetPedalLinks("");
      check(nVol >= 0 && nPit >= 0 && nMw >= 0 && nMp >= 0 && e.PedalLinks() == "0011" && e.Model().Value(nMw) == 1 && e.Model().Value(nVol) == 0,
            "pedal links: the firmware's defaults, shown on the SYSTEM page", e.PedalLinks());
      e.HandleMidiCC(11, 127);   // morph pedal: also the wah and the pitch pedal
      e.Flush(nullptr);
      R.render(1);
      check(sent(1) == 16383 && sent(4) == 16383, "CC 11 127 with MorphPed > Wah / Pitch: DSP parameters 1 and 4 follow",
            std::to_string(sent(1)) + " / " + std::to_string(sent(4)));
      e.HandleMidiCC(11, 0);
      e.HandleMidiCC(4, 0);
      // WahPed > Vol on (the SYSTEM page toggle): MorphPed > Wah goes off (they exclude each other)
      e.Model().SetValue(nVol, 1);
      e.Flush(nullptr);
      check(e.PedalLinks() == "1001" && e.Model().Value(nMw) == 0 && e.TakePedalLinksChanged() && !e.Model().Edits().count(nVol),
            "WahPed > Vol on: MorphPed > Wah off, not an edit of the rig", e.PedalLinks());
      e.Idle(0);
      auto r = act(R, [&] { e.HandleMidiCC(1, 0); });
      check(sent(7) == 0 && r.first < -30, "WahPed > Vol: CC 1 0 is also the volume pedal (no wah in the rig)", "rms change " + fmtd(r.first) + " dB");
      e.HandleMidiCC(11, 127);
      e.Flush(nullptr);
      R.render(1);
      check(sent(1) == 0, "...and the morph pedal no longer moves the wah", std::to_string(sent(1)));
      e.HandleMidiCC(11, 0);
      // off again: ResetVolumePedal brings the volume up to 25 % if the rig's volume pedal range is not positive
      const int range = e.Model().Value(fw.nrpnFor("Patch/VolumePedalRange"), 0);
      e.Model().SetValue(nVol, 0);
      e.Flush(nullptr);
      e.Idle(0);
      e.Flush(nullptr);
      R.render(1);
      check(range >= 8192 ? sent(7) == 0 : sent(7) == 4096, "WahPed > Vol off with the volume at 0: ResetVolumePedal",
            "volume " + std::to_string(sent(7)) + ", range " + std::to_string(range));
      // WahPed > Pitch on: MorphPed > Pitch off, CC 1 also moves the pitch pedal
      e.Model().SetValue(nPit, 1);
      e.Flush(nullptr);
      e.HandleMidiCC(1, 64);
      e.Flush(nullptr);
      R.render(1);
      check(e.PedalLinks() == "0100" && sent(4) == 8192 && sent(7) == (range >= 8192 ? 0 : 4096), "WahPed > Pitch: CC 1 also the pitch pedal, MorphPed > Pitch off",
            e.PedalLinks() + ", pitch " + std::to_string(sent(4)));
      // a wah effect in the rig (Stomps.xml PedalWahType: type 1 Wah Wah, on): the wah pedal is its own again
      {
        const int nT = fw.nrpnFor(stompP(1, "Type")), nE = fw.nrpnFor(stompP(1, "[EnableParam]"));
        const int t0 = e.Model().Value(nT), e0 = e.Model().Value(nE);
        e.Model().SetValue(nPit, 0);
        e.Model().SetValue(nVol, 1);
        e.Flush(nullptr);
        e.HandleMidiCC(7, 127);
        e.Model().SetValue(nT, 1);
        e.Model().SetValue(nE, 1);
        e.Flush(nullptr);
        e.Idle(0);
        e.HandleMidiCC(1, 0);
        e.Flush(nullptr);
        R.render(1);
        check(sent(7) == 16383 && sent(1) == 0, "WahPed > Vol with a Wah Wah in A: CC 1 is the wah only", "volume " + std::to_string(sent(7)));
        e.Model().SetValue(nE, 0);   // the wah off: the pedal is the volume pedal again
        e.Flush(nullptr);
        e.Idle(0);
        e.HandleMidiCC(1, 20);
        e.Flush(nullptr);
        R.render(1);
        check(sent(7) == RackEngine::Midi7To14(20), "...the wah switched off: CC 1 is the volume pedal again", "volume " + std::to_string(sent(7)));
        e.Model().SetValue(nT, t0);
        e.Model().SetValue(nE, e0);
        e.Flush(nullptr);
      }
      // a rig change keeps them (the model forgets globals: synced back)
      e.SetPedalLinks("");
      e.HandleMidiCC(1, 64);
      e.HandleMidiCC(7, 127);
      e.Flush(nullptr);
      R.render(1);
      e.TakePedalLinksChanged();
    }
    // looper (the DSP's own): CC 81 Looper Start, CC 82 Looper Stop, press 1 / release 0 in the same tick; NRPN 125/94
    // erase. The DSP reports System/LooperState (15914), shown on the LCD with the firmware's LooperStateList text.
    {
      R.dspReports = true;
      auto run = [&](int sec) { for (int i = 0; i < sec; ++i) { R.render(1); e.Idle(100000); } };
      auto stateText = [&](int v) { return fw.listText("LooperStateList", v); };
      // the checks before rendered for minutes without Idle: the report ring is full (new reports dropped) until drained
      run(1);
      const int st0 = e.LooperState();
      e.HandleMidiCC(81, 1);
      e.HandleMidiCC(81, 0);
      run(2);   // records two seconds of the looped input
      check(e.LooperState() == 5 && L.popupLabel == "Looper" && L.popupValue == stateText(5) && !stateText(5).empty(),
            "CC 81 1/0: the looper records, the LCD says so", std::to_string(st0) + " -> " + std::to_string(e.LooperState()) + ", " + L.popupValue);
      e.HandleMidiCC(81, 127);   // a controller sending 127 for "on"
      e.HandleMidiCC(81, 0);
      R.muteFrames = 44100 * 3;
      run(1);
      run(2);
      check(e.LooperState() == 4 && L.popupValue == stateText(4) && R.rms() > -45, "CC 81 again: plays the loop, input silent",
            std::to_string(e.LooperState()) + " " + L.popupValue + ", " + fmtd(R.rms()) + " dBFS");
      check(!sent(16088) && !e.Model().Edits().count(16088), "looper keys are not edits; the release reached the DSP last");
      {   // a rig change (into the running engine) keeps the loop playing, as on the device
        const auto list = e.BrowseList();
        const std::string from = e.Settings().rigPath;
        const auto it = std::find(list.begin(), list.end(), from);
        if (list.size() > 1 && it != list.end()) {
          const uint32_t live0 = e.LiveRigChanges();
          e.SelectRig(list[(size_t)((it - list.begin() + 1) % (long)list.size())], false);
          e.Idle(0);
          R.muteFrames = 44100 * 4;
          run(2);
          const bool live = e.LiveRigChanges() == live0 + 1;
          check(!live || (e.LooperState() == 4 && R.rms() > -45), "the loop keeps playing across a rig change",
                (live ? "live change, state " : "re-warmed (loop gone), state ") + std::to_string(e.LooperState()) + ", " + fmtd(R.rms()) + " dBFS");
          e.SelectRig(from, false);
          e.Idle(0);
          run(2);
        }
      }
      e.HandleMidiCC(82, 1);
      e.HandleMidiCC(82, 0);
      R.muteFrames = 44100 * 2;
      run(1);
      run(1);
      check(e.LooperState() == 1 && L.popupValue == stateText(1) && R.rms() < -60, "CC 82 1/0: stopped, silent",
            std::to_string(e.LooperState()) + " " + L.popupValue + ", " + fmtd(R.rms()) + " dBFS");
      e.HandleMidiNrpn(125 * 128 + 94, 1);
      e.HandleMidiNrpn(125 * 128 + 94, 0);
      e.HandleMidiCC(81, 1);   // play after the erase: nothing to play (the key starts a new recording instead)
      e.HandleMidiCC(81, 0);
      e.HandleMidiCC(82, 1);   // ...stopped at once (an empty recording)
      e.HandleMidiCC(82, 0);
      R.muteFrames = 44100 * 2;
      run(2);
      check(e.LooperState() == 0 || e.LooperState() == 1, "NRPN 125/94 (erase): the loop is gone", std::to_string(e.LooperState()));
      e.HandleMidiNrpn(125 * 128 + 94, 1);
      e.HandleMidiNrpn(125 * 128 + 94, 0);
      run(1);
      check(e.LooperState() == 0, "...and the looper empty after another erase", std::to_string(e.LooperState()) + " " + L.popupValue);
    }
    // TAP from a floorboard that sends 1 on press and 0 on release: one tap per press
    if (!e.HostTempoActive()) {
      const double tempoBefore = e.TempoBpm();
      R.render(3);   // the taps before are another tapping sequence
      e.Idle(100000);
      // four presses 500 ms apart (audio time: the DSP measures them); a release counted as a tap would put intervals
      // of ~0 ms in and the tempo far off
      for (int i = 0; i < 4; ++i) {
        e.HandleMidiCC(30, 1);
        e.HandleMidiCC(30, 0);
        e.Flush(nullptr);
        R.renderFrames(22050);
        e.Idle(100000);
      }
      R.render(1);
      e.Idle(100000);
      const double bpm = e.TempoBpm();
      check(std::fabs(bpm - 120.0) < 1.0, "CC 30 1/0 x4: one tap per press (the DSP's tap)", fmtd(bpm) + " bpm for presses 500 ms apart, before " + fmtd(tempoBefore));
      // held: the DSP's beat scanner (Global/BeatDetectionActive reported back), off again at the release
      e.HandleMidiCC(30, 1);
      e.Flush(nullptr);
      R.render(2);
      e.Idle(100000);
      const bool scanOn = e.Model().Value(16086, 0) != 0;
      e.HandleMidiCC(30, 0);
      e.Flush(nullptr);
      R.render(1);
      e.Idle(100000);
      check(scanOn && e.Model().Value(16086, 0) == 0,
            "CC 30 held: the DSP's beat scanner on, off at the release", std::string(scanOn ? "on" : "off") + " -> " + std::to_string(e.Model().Value(16086, 0)) +
            ", " + L.popupLabel + " = " + L.popupValue + ", tempo " + fmtd(e.TempoBpm()));
      e.Flush(nullptr);
    }
    // morph button (CC 80) and the rig's Momentary option (Patch/MorphSwitchMode); CC 50-54 on the rig already loaded
    {
      const int nMode = fw.nrpnFor("Patch/MorphSwitchMode");
      e.Model().Receive(nMode, 1, false);   // momentary: held = morph sound
      e.HandleMidiCC(80, 1);
      const std::string a = L.popupValue;
      e.HandleMidiCC(80, 0);
      const std::string b = L.popupValue;
      e.Model().Receive(nMode, 0, false);   // latching: each press toggles, the release does nothing
      e.HandleMidiCC(80, 1);
      const std::string c = L.popupValue;
      e.ShowKnobValue("x", "x");
      e.HandleMidiCC(80, 0);
      const std::string d = L.popupValue;
      e.HandleMidiCC(80, 1);
      const std::string f = L.popupValue;
      check(a == "On" && b == "Off" && c == "On" && d == "x" && f == "Off", "CC 80: momentary follows press / release, latching toggles per press",
            a + " " + b + " / " + c + " " + d + " " + f);
      const auto list = e.BrowseList();
      const auto it = std::find(list.begin(), list.end(), e.Settings().rigPath);
      if (it != list.end() && e.Mode() == 2) {
        const int k = (int)(it - list.begin()) % 5;
        const std::string rig = e.Settings().rigPath;
        e.Model().Receive(nMode, 1, false);
        e.HandleMidiCC(50 + k, 1);
        e.Idle(0);
        const std::string on = L.popupLabel + " " + L.popupValue;
        e.HandleMidiCC(50 + k, 0);
        e.Idle(0);
        check(on == "Morph On" && L.popupValue == "Off" && e.Settings().rigPath == rig, "CC 5x on the rig already loaded: the morph button",
              "CC " + std::to_string(50 + k) + ": " + on + ", then " + L.popupValue);
      }
      e.Model().Receive(nMode, 0, false);
      for (int i = 0; i < 4; ++i) e.Idle(0);
    }
    // effect buttons I-IIII (CC 75-78)
    {
      R.dspReports = true;
      const int tA = fw.nrpnFor(stompP(1, "Type")), enA = fw.nrpnFor(stompP(1, "[EnableParam]"));
      const int t0 = e.Model().Value(tA), e0 = e.Model().Value(enA);
      if (!t0) { e.Model().SetValue(tA, 115); e.Model().SetValue(enA, 1); e.Flush(nullptr); R.render(1); }
      const int before = e.Model().Value(enA);
      e.HandleMidiCC(75, 1);
      e.HandleMidiCC(75, 0);
      e.Flush(nullptr);
      R.render(1);
      check(e.Model().Value(enA) == !before && sent(enA) == !before && L.popupLabel == "Effect Button I",
            "CC 75 with nothing assigned: module A on / off (the original Remote's I)", L.popupLabel + " = " + L.popupValue);
      {
        const auto led = e.EffectButtonLed(0);
        const auto& m = e.Model().State().moduleLed[(size_t)Module::StompA];
        check(led.on == m.on && led.rgb == m.rgb && led.on == (e.Model().Value(enA) != 0), "LED I (nothing assigned) = module A's LED",
              std::string(led.on ? "on " : "off ") + std::to_string(led.rgb));
      }
      e.HandleMidiCC(75, 1);
      e.HandleMidiCC(75, 0);
      e.Flush(nullptr);
      // assigned (as a rig with effect buttons stores it): II = DLY on / off (Toggle) + DLY freeze (Thru, held)
      const int src = fw.nrpnFor("ModMatrix/Slot2/Source");
      const int nT1 = fw.nrpnFor("ModMatrix/Slot2/Target1/Type"), nM1 = fw.nrpnFor("ModMatrix/Slot2/Target1/Modifier"), nN1 = fw.nrpnFor("ModMatrix/Slot2/Target1/NRPN");
      const int nT2 = fw.nrpnFor("ModMatrix/Slot2/Target2/Type"), nM2 = fw.nrpnFor("ModMatrix/Slot2/Target2/Modifier"), nN2 = fw.nrpnFor("ModMatrix/Slot2/Target2/NRPN");
      const int enD = fw.nrpnFor(stompP(7, "[EnableParam]")), frD = fw.nrpnFor(stompP(7, "Freeze"));
      check(src == 21024 && nN2 == 21030 && enD > 0 && frD > 0, "ModMatrix slot 2 (Remote II) at 0x5220", std::to_string(src) + " .. " + std::to_string(nN2));
      for (auto kv : std::vector<std::pair<int, int>>{{src, 20737}, {nT1, 1}, {nM1, 1}, {nN1, enD}, {nT2, 1}, {nM2, 0}, {nN2, frD}})
        e.Model().Receive(kv.first, kv.second, false);
      const int d0 = e.Model().Value(enD);
      e.HandleMidiCC(76, 1);
      e.Flush(nullptr);
      R.renderFrames(4410);
      const bool pressOk = e.Model().Value(enD) == !d0 && sent(enD) == !d0 && sent(frD) == 1;
      const std::string shown = L.popupLabel + " = " + L.popupValue;
      e.HandleMidiCC(76, 0);
      e.Flush(nullptr);
      R.renderFrames(4410);
      check(pressOk && sent(frD) == 0 && e.Model().Value(enD) == !d0 && !e.Model().Edits().count(frD),
            "CC 76 on an assigned button: Toggle flips DLY, Thru holds freeze while pressed", shown);
      e.HandleMidiCC(76, 1);
      e.HandleMidiCC(76, 0);
      e.Flush(nullptr);
      R.render(1);
      check(e.Model().Value(enD) == d0, "...pressed again: DLY back", std::to_string(e.Model().Value(enD)));
      R.muteFrames = 44100 * 3;
      R.render(1);
      R.render(1);
      check(R.rms() < -70, "...and nothing left ringing (freeze released), input muted", fmtd(R.rms()) + " dBFS");
      e.Model().Receive(src, 0, false);
      if (!t0) { e.Model().SetValue(tA, t0); e.Model().SetValue(enA, e0); e.Flush(nullptr); R.render(1); }
    }
    // effect-button assignment page (right-click on a key in the bottom bar; the plug-in's "hold the key, press the
    // module keys"), LEDs, and STORE of the assignment (no rig file at hand carries one: appended blocks)
    {
      const auto& targets = fw.matrixTargets();
      auto p = [&](const char* w, int t) {
        return fw.nrpnFor(std::string("ModMatrix/Slot2/") + (t ? "Target" + std::to_string(t) + "/" : std::string()) + w);
      };
      const int enD = fw.nrpnFor(stompP(7, "[EnableParam]")), frD = fw.nrpnFor(stompP(7, "Freeze"));
      for (int t = 1; t <= 4; ++t) {
        e.Model().Receive(p("NRPN", t), 0, false);
        e.Model().Receive(p("Type", t), 1, false);
        e.Model().Receive(p("Modifier", t), 1, false);
      }
      e.Model().Receive(p("Source", 0), 0, false);
      check(targets.size() == 41 && targets[0].first == 0 && targets[7].first == 6403, "Matrix.xml: 41 effect-button targets, A: on/off = 6403",
            std::to_string(targets.size()) + (targets.size() > 7 ? ", [7] = " + targets[7].second : std::string()));
      e.OpenEffectButtonPage(1);
      check(e.EffectButtonPage() == 1 && !L.home && L.title == "Effect Button II" && L.knobValue[0] == targets[0].second,
            "right-click II: its assignment page, nothing assigned", L.title + ": " + L.knobLabel[0] + " = " + L.knobValue[0]);
      e.HandleButton(RackButton::Delay);   // module key: DLY on / off into the first free target
      check(e.Model().Value(p("NRPN", 1)) == enD && e.Model().Value(p("Source", 0)) == 0x1101 && L.knobValue[0] == targets[33].second &&
            L.softButton[0] == fw.matrixModifierText(1) && e.EffectButtonPage() == 1,
            "DLY key on the page: target 1 = DLY on/off (Toggle), Source = the Remote key", L.knobValue[0] + " / " + L.softButton[0]);
      int frIdx = 0;
      for (size_t k = 0; k < targets.size(); ++k) if (targets[k].first == frD) frIdx = (int)k;
      e.HandleKnob(RackKnob::Soft2, frIdx * 0.025 + 0.0125);   // soft knob 2 through the list to "DLY: Freeze"
      e.HandleButton(RackButton::Soft2);                      // Thru
      check(e.Model().Value(p("NRPN", 2)) == frD && e.Model().Value(p("Modifier", 2)) == 0 && L.knobValue[1] == targets[(size_t)frIdx].second &&
            L.softButton[1] == fw.matrixModifierText(0), "soft knob 2 picks DLY: Freeze, soft button 2 makes it Thru",
            L.knobValue[1] + " / " + L.softButton[1]);
      e.Flush(nullptr);
      const int d0 = e.Model().Value(enD);
      const bool led0 = e.EffectButtonLed(1).on;
      e.HandleMidiCC(76, 1);
      e.HandleMidiCC(76, 0);
      e.Flush(nullptr);
      R.render(1);
      const auto led1 = e.EffectButtonLed(1);
      check(led0 == (d0 != 0 && e.Model().Value(fw.nrpnFor(stompP(7, "Type"))) != 0) && e.Model().Value(enD) == !d0 &&
            led1.on == (e.Model().Value(enD) != 0 && e.Model().Value(fw.nrpnFor(stompP(7, "Type"))) != 0),
            "LED II = target 1 (DLY on/off), follows the key", std::string(led0 ? "on" : "off") + " -> " + (led1.on ? "on" : "off"));
      // STORE: the slot goes into the rig file as an appended block, comes back, and the DSP stream does not change
      {
        std::ifstream f(e.Settings().rigPath, std::ios::binary);
        const std::vector<uint8_t> orig((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::vector<uint8_t> out, without;
        std::string err;
        KiprRig a, b;
        int nr = -1, src = -1, mod2 = -1;
        std::map<int, int> other = e.Model().Edits();   // the same rig with the test's other edits, no effect buttons
        for (auto it = other.begin(); it != other.end();) it = it->first >= 0x5200 && it->first < 0x5280 ? other.erase(it) : std::next(it);
        const bool ok = WriteKipr(orig, e.Model().Edits(), {}, out, err) && WriteKipr(orig, other, {}, without, err) &&
                        ParseKipr(without, a, err) && ParseKipr(out, b, err) &&
                        b.value(p("NRPN", 1), nr) && b.value(p("Source", 0), src) && b.value(p("Modifier", 2), mod2);
        check(ok && nr == enD && src == 0x1101 && mod2 == 0 && out.size() > orig.size(),
              "STORE: the assignment is written into the rig file and read back", err + " " + std::to_string(out.size() - orig.size()) + " bytes more");
        check(ok && BuildRigStream(a, fw, false, 4) == BuildRigStream(b, fw, false, 4), "...the DSP stream of the stored rig is the same (ARM-side)");
      }
      e.HandleButton(RackButton::Delay);   // again: out
      check(e.Model().Value(p("NRPN", 1)) == 0 && e.Model().Value(p("Source", 0)) == 0x1101 && L.knobValue[0] == targets[0].second,
            "DLY key again: removed (freeze still assigned, Source stays)", L.knobValue[0]);
      e.HandleButton(RackButton::Exit);
      check(e.EffectButtonPage() == -1 && L.title != "Effect Button II", "EXIT closes the page", L.title);
      for (int t = 1; t <= 4; ++t) e.Model().Receive(p("NRPN", t), 0, false);
      e.Model().Receive(p("Source", 0), 0, false);
      e.HandleMidiCC(76, 1);   // DLY back where it was
      e.HandleMidiCC(76, 0);
      if (e.Model().Value(enD) != d0) { e.Model().SetValue(enD, d0); }
      e.Flush(nullptr);
      R.render(1);
    }
    // rig selection in the browser: CC 48 0 = the next rig of the list, CC 49 0 back
    {
      const auto list = e.BrowseList();
      const std::string from = e.Settings().rigPath;
      const auto it = std::find(list.begin(), list.end(), from);
      if (list.size() > 1 && it != list.end() && e.Mode() == 2) {
        const std::string next = list[(size_t)((it - list.begin() + 1) % (long)list.size())];
        e.HandleMidiCC(48, 0);
        e.Idle(0);
        R.render(2);
        check(e.Settings().rigPath == next, "CC 48 0: the next rig", next);
        e.HandleMidiCC(49, 0);
        e.Idle(0);
        R.render(2);
        check(e.Settings().rigPath == from, "CC 49 0: back to the previous rig", from);
        // the pedal stays where it is across a rig change (sent again after the new rig)
        e.HandleMidiCC(7, 0);
        e.Flush(nullptr);
        R.render(1);
        e.HandleMidiCC(48, 0);
        e.Idle(0);
        // the third second: the delay tail of the rig before (pedal before the delay) rings into the first two, and
        // tails carry over a rig change on purpose (spillover); with the DSP's TAP setting the tempo it is longer
        for (int i = 0; i < 3; ++i) R.render(1);
        check(R.rms() < -60, "volume pedal at 0 stays at 0 after a rig change", fmtd(R.rms()) + " dBFS, pedal " + std::to_string(e.Pedal(7)) +
              " sent " + std::to_string(sent(7)) + ", wah " + std::to_string(e.Pedal(1)) + ", morph " + std::to_string(e.MorphPosition()) + ", links " + e.PedalLinks() +
              ", rig " + e.Settings().rigPath.substr(e.Settings().rigPath.find_last_of('/') + 1));
        e.HandleMidiCC(49, 0);
        e.Idle(0);
        e.HandleMidiCC(7, 127);
        e.Flush(nullptr);
        R.render(2);
        check(R.rms() > -45, "...and the rig plays again with the pedal up", fmtd(R.rms()) + " dBFS");
      }
    }
  }

  // project state: the plugin saves the panel edits with the project and, on reopening, applies them to a
  // freshly loaded rig (ApplyValues, not undoable, through the ring once the engine is ready). A second
  // engine given this one's edits that way must sound like this one.
  {
    e.HandleButton(RackButton::Eq);
    e.HandleKnob(RackKnob::Soft1, -0.3);   // Bass down
    e.HandleButton(RackButton::Exit);
    e.Flush(nullptr);
    R.render(2);
    R.render(1);
    const auto saved = e.Model().Edits();
    const std::vector<float> ref = R.lastWindow;
    const double refRms = R.rms();

    RackEngine e2;
    Rig R2(e2);
    R2.input = R.input;
    R2.pos = R.pos;   // the same place in the looped input (whole seconds: the loop is 1 s)
    e2.Configure(e.Settings());
    e2.Model().ApplyValues(std::vector<std::pair<int, int>>(saved.begin(), saved.end()), false);
    e2.Flush(nullptr);
    const bool ok2 = R2.render(2);
    R2.render(1);
    R2.render(1);
    R2.prevWindow = ref;   // residual of the restored engine against the original
    // (an edit turned back to the rig's own value is not an edit any more: compare values)
    int same = 0;
    for (const auto& kv : saved) same += e2.Model().Value(kv.first, -1) == kv.second;
    check(ok2 && same == (int)saved.size() && !e2.Model().CanUndo(), "restored edits: the saved values, no undo steps",
          std::to_string(same) + " of " + std::to_string(saved.size()) + " values");
    check(R2.residual() < -25 && std::fabs(R2.rms() - refRms) < 0.5, "restored edits sound like the original",
          "residual " + fmtd(R2.residual()) + " dB, rms " + fmtd(R2.rms()) + " vs " + fmtd(refRms) + " dBFS");
    RackEngine e3;   // the same rig without the edits: must differ (or the check above proves nothing)
    Rig R3(e3);
    R3.input = R.input;
    R3.pos = R.pos;
    e3.Configure(RackSettings{e.Settings().segDir, e.Settings().fwDir, e.Settings().rigPath});
    R3.render(2);
    R3.render(1);
    R3.render(1);
    R3.prevWindow = ref;
    check(R3.residual() > R2.residual() + 10, "...and without them it does not", "residual " + fmtd(R3.residual()) + " dB");
    e.HandleButton(RackButton::Eq);
    e.HandleKnob(RackKnob::Soft1, +0.3);
    e.HandleButton(RackButton::Exit);
    e.Flush(nullptr);
  }

  rewarmChecks(s, R.input);   // the rig given on the command line, in engines of its own

  // Rig Manager "Import Folder...": every rig below a folder is copied into the rig folder; one already there
  // (same name, same bytes) is skipped, a file that is not a rig is not copied, the source is left alone
  {
    printf("== import a folder of rigs\n");
    const std::string rigPath = argv[3];
    const std::string srcDir = rigPath.substr(0, rigPath.find_last_of('/'));
    const std::string file = rigPath.substr(rigPath.find_last_of('/') + 1);
    char t1[] = "/tmp/rack_e2e_dst_XXXXXX", t2[] = "/tmp/rack_e2e_src_XXXXXX";
    const std::string dst = mkdtemp(t1) ? std::string(t1) : std::string(), src = mkdtemp(t2) ? std::string(t2) : std::string();
    std::vector<std::string> others;
    if (DIR* d = opendir(srcDir.c_str())) {
      while (dirent* x = readdir(d)) { const std::string n = x->d_name; if (n.size() > 5 && n.substr(n.size() - 5) == ".kipr" && n != file) others.push_back(n); }
      closedir(d);
    }
    std::sort(others.begin(), others.end());
    const bool setup = !dst.empty() && !src.empty() && others.size() >= 2 &&
        std::system(("cp \"" + rigPath + "\" \"" + dst + "/\" && mkdir -p \"" + src + "/Sub/Trash\" && cp \"" + rigPath + "\" \"" + src + "/\" && cp \"" +
                     srcDir + "/" + others[0] + "\" \"" + srcDir + "/" + others[1] + "\" \"" + src + "/Sub/\" && cp \"" + srcDir + "/" + others[0] +
                     "\" \"" + src + "/Sub/Trash/\" && echo junk > \"" + src + "/Broken.kipr\"").c_str()) == 0;
    check(setup, "source folder: 1 rig already there, 2 new in a subfolder, 1 broken file, 1 in Trash", src);
    RackEngine e4;
    e4.Configure(RackSettings{argv[1], argv[2], dst + "/" + file});
    const size_t before = e4.BrowseList().size();
    const auto r = e4.ImportRigFolder(src);
    check(r.error.empty() && r.imported == 2 && r.skipped == 1 && r.failed == 1, "import: 2 imported, 1 already there, 1 not a rig",
          std::to_string(r.imported) + " / " + std::to_string(r.skipped) + " / " + std::to_string(r.failed) + " " + r.error);
    const auto after = e4.BrowseList();
    check(after.size() == before + 2, "the rig browser lists them", std::to_string(before) + " -> " + std::to_string(after.size()));
    const auto again = e4.ImportRigFolder(src);
    check(again.imported == 0 && again.skipped == 3, "importing again copies nothing", std::to_string(again.imported) + " / " + std::to_string(again.skipped));
    RackEngine e5;   // no rig folder yet: a clear error, nothing written
    check(!e5.ImportRigFolder(src).error.empty(), "without a rig folder: refused with a message");
    std::system(("rm -rf \"" + dst + "\" \"" + src + "\"").c_str());
  }

  if (stress > 0) {
    printf("== stress: %d random panel actions with re-configures while audio runs\n", stress);
    std::atomic<bool> stop{false};
    std::atomic<long> blocks{0}, silent{0};
    std::thread audio([&] {
      std::vector<int32_t> in(256), l(256), rr(256);
      size_t p = 0;
      while (!stop.load()) {
        for (auto& v : in) { v = R.input[p]; if (++p >= R.input.size()) p = 0; }
        KemperCore* core = e.BeginBlock(false);
        if (core) { e.DrainWrites(*core); core->renderBlock(in.data(), l.data(), rr.data(), in.size()); }
        else { silent++; std::this_thread::sleep_for(std::chrono::microseconds(500)); }
        e.EndBlock();
        blocks++;
      }
    });
    std::mt19937 rng(1234);
    const RackKnob knobs[] = {RackKnob::Soft1, RackKnob::Soft2, RackKnob::Soft3, RackKnob::Soft4, RackKnob::NoiseGate,
                              RackKnob::MasterVolume, RackKnob::DelayMix, RackKnob::ReverbMix, RackKnob::ReverbTime};
    const RackButton btns[] = {RackButton::Eq, RackButton::Amp, RackButton::Cab, RackButton::Reverb, RackButton::Delay,
                               RackButton::StompA, RackButton::PageRight, RackButton::PageLeft, RackButton::Exit,
                               RackButton::Soft1, RackButton::Soft2, RackButton::Input, RackButton::Output};
    int reconfigs = 0;
    for (int i = 0; i < stress; ++i) {
      const int what = (int)(rng() % 100);
      if (what < 60) e.HandleKnob(knobs[rng() % 9], ((int)(rng() % 2001) - 1000) / 10000.0);
      else if (what < 98) e.HandleButton(btns[rng() % 13]);
      else {
        e.StepRig((rng() % 2) ? 1 : -1);
        if (e.Idle(0)) {   // a new engine: values delivered to the old one no longer count
          ++reconfigs;
          std::lock_guard<std::mutex> g(R.m);
          R.delivered.clear();
        }
      }
      e.Flush(nullptr);
      e.Idle(100000);
      if (i % 50 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // quiesce: wait for ready, then let every queued write reach the DSP
    for (int i = 0; i < 600 && e.GetStatus() != RackEngine::kReady; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    for (int i = 0; i < 100; ++i) { e.Flush(nullptr); e.Idle(100000); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    stop = true;
    audio.join();
    check(e.GetStatus() == RackEngine::kReady, "engine ready after the storm", std::to_string(reconfigs) + " re-configures, " +
          std::to_string(blocks.load()) + " blocks (" + std::to_string(silent.load()) + " silent)");
    // every NRPN delivered since the last re-configure must hold the model's value
    int mismatches = 0, checked = 0;
    {
      std::lock_guard<std::mutex> g(R.m);
      for (const auto& kv : R.delivered) {
        ++checked;
        if (e.Model().Value(kv.first, -1) != kv.second) {
          if (++mismatches <= 5) printf("    nrpn %d: model %d, DSP got %d\n", kv.first, e.Model().Value(kv.first, -1), kv.second);
        }
      }
    }
    // (R.delivered spans re-configures: a mismatch is only real if the NRPN was written after the last one)
    check(mismatches == 0, "last delivered value == model value for every NRPN written", std::to_string(checked) + " NRPNs, " + std::to_string(mismatches) + " mismatches");
  }

  // ---- rig files: UNDO/REDO, STORE (new file / replace), snapshot, delete -- on a copy of the rig folder
  {
    printf("== rig files (on a temporary copy of the rig folder)\n");
    const std::string rigPath = argv[3];
    const std::string srcDir = rigPath.substr(0, rigPath.find_last_of('/'));
    char tmpl[] = "/tmp/rack_e2e_rigs_XXXXXX";
    const std::string tmp = mkdtemp(tmpl) ? std::string(tmpl) : std::string();
    const std::string cmd = "cp \"" + srcDir + "\"/*.kipr \"" + srcDir + "\"/*.krig \"" + tmp + "\"/ 2>/dev/null";
    check(!tmp.empty() && std::system(cmd.c_str()) >= 0, "temporary rig folder", tmp);
    const std::string file = rigPath.substr(rigPath.find_last_of('/') + 1);
    RackSettings s2 = s;
    s2.rigPath = tmp + "/" + file;
    e.Configure(s2);
    const FirmwareUi& fw2 = e.Firmware();
    const LcdState& L2 = e.Model().State().lcd;
    auto lit2 = [&](RackButton b) { return e.ButtonLight(b) > 0.5f; };
    auto readRig = [&](const std::string& p, KiprRig& r) {
      std::ifstream f(p, std::ios::binary);
      std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      std::string err;
      return ParseKipr(b, r, err);
    };
    auto exists = [](const std::string& p) { std::ifstream f(p); return (bool)f; };
    auto countFiles = [](const std::string& dir) {
      int n = 0;
      if (DIR* d = opendir(dir.c_str())) { while (dirent* x = readdir(d)) n += x->d_name[0] != '.'; closedir(d); }
      return n;
    };
    {   // a Rig Manager preview (2026-11-20): a rig RM sends to play without storing (its local library, Rig
        // Exchange). It changes like any rig, the browser keeps its folder, STORE stores it as a new rig there.
      R.render(1);
      std::string other;
      for (const auto& p : e.BrowseList()) if (p != s2.rigPath) { other = p; break; }
      std::ifstream pf(other, std::ios::binary);
      const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(pf)), std::istreambuf_iterator<char>());
      const size_t listed = e.BrowseList().size();
      const int files0 = countFiles(tmp);
      const uint32_t live0 = e.LiveRigChanges();
      const std::string pv = e.PreviewRig(bytes);
      check(!pv.empty() && e.Idle(0) && e.Settings().rigPath == pv && e.HaveRig() && RackEngine::IsPreviewPath(pv) && e.LiveRigChanges() == live0 + 1,
            "a Rig Manager preview plays (into the running engine)", pv + " <- " + other.substr(other.find_last_of('/') + 1));
      R.render(1);
      check(R.rms() > -50 && !L2.title.empty() && L2.title != "Rig Manager" && e.BrowseList().size() == listed && countFiles(tmp) == files0,
            "...shows the rig's name, keeps the browser's folder, writes nothing", L2.title + ", " + fmtd(R.rms()) + " dBFS");
      check(e.PreviewRig(std::vector<uint8_t>(10, 0)).empty(), "a preview that is not a rig is refused");
      e.HandleButton(RackButton::Store);
      const bool noReplace = L2.softButton[0].empty();
      e.HandleButton(RackButton::Soft1);   // Replace: none for a preview
      const int files1 = countFiles(tmp);
      e.HandleButton(RackButton::Soft2);   // Store New Rig
      const std::string stored = e.Settings().rigPath;
      check(noReplace && files1 == files0 && countFiles(tmp) == files0 + 1 && RackEngine::IsFilePath(stored) &&
            stored.compare(0, tmp.size(), tmp) == 0 && exists(stored),
            "STORE: a preview is stored as a new rig in the browser's folder (no Replace)", stored.substr(stored.find_last_of('/') + 1));
      std::remove(stored.c_str());
      e.Configure(s2);
      R.render(1);
    }
    const int bass = fw2.nrpnFor("Stack/Tonestack/Bass");
    KiprRig orig;
    int b0 = -1;
    readRig(s2.rigPath, orig);
    orig.value(bass, b0);
    check(e.CanStore() && lit2(RackButton::Store) && !lit2(RackButton::Undo) && L2.softButton[2] == fw2.uiText(ArmDisplay::UiText::Delete)
          && L2.softButton[3] == fw2.uiText(ArmDisplay::UiText::StoreSnapshot) && !L2.softButton[3].empty(),
          "rig page: DELETE / STORE SNAPSHOT tabs, STORE lit, UNDO dark", L2.softButton[2] + " | " + L2.softButton[3]);
    e.HandleKnob(RackKnob::Soft1, 0.25);   // home soft knob 1 = Bass
    const int b1 = e.Model().Value(bass);
    check(b1 != b0 && L2.edited && lit2(RackButton::Undo) && !lit2(RackButton::Redo), "edit marks the rig edited, UNDO lit",
          std::to_string(b0) + " -> " + std::to_string(b1));
    e.HandleButton(RackButton::Undo);
    check(e.Model().Value(bass) == b0 && lit2(RackButton::Redo), "UNDO restores the value, REDO lit");
    e.HandleButton(RackButton::Redo);
    check(e.Model().Value(bass) == b1 && !lit2(RackButton::Redo), "REDO re-applies it");
    e.HandleButton(RackButton::Store);
    check(L2.dialog && L2.softButton[0] == fw2.uiText(ArmDisplay::UiText::Replace) && L2.softButton[1] == fw2.uiText(ArmDisplay::UiText::StoreNewRig)
          && lit2(RackButton::Exit), "STORE opens the store dialog", L2.dialogTitle + ": " + L2.softButton[0] + " / " + L2.softButton[1] + " / " + L2.softButton[3]);
    e.HandleButton(RackButton::Soft2);   // store as a new rig
    const std::string newPath = e.Settings().rigPath;
    KiprRig r1, r0;
    int v1 = -1, v0 = -1;
    const bool ok1 = newPath != s2.rigPath && readRig(newPath, r1) && r1.value(bass, v1);
    readRig(s2.rigPath, r0);
    r0.value(bass, v0);
    check(ok1 && v1 == b1 && v0 == b0 && !L2.edited, "store as new rig: new file has the edit, original untouched",
          newPath.substr(newPath.find_last_of('/') + 1) + ": bass " + std::to_string(v1));
    check(e.Idle(0), "new rig path reported (config save)");
    e.HandleKnob(RackKnob::Soft1, -0.5);
    const int b2 = e.Model().Value(bass);
    e.HandleButton(RackButton::Store);
    e.HandleButton(RackButton::Soft1);   // replace
    KiprRig r2;
    int v2 = -1;
    check(readRig(newPath, r2) && r2.value(bass, v2) && v2 == b2 && countFiles(tmp + "/Trash") == 1,
          "store / replace: file updated, previous version in Trash", "bass " + std::to_string(v2));
    e.HandleButton(RackButton::Exit);    // close the "replaced" notice
    // rig strings edited in Rig Manager (tag 1 [4, id, text], 2026-11-19): kept like panel edits until
    // STORE, then written by WriteKipr -- the file changes in exactly those strings
    {
      auto bytesOf = [](const std::string& p) {
        std::ifstream f(p, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      };
      const std::vector<uint8_t> before = bytesOf(newPath);
      check(!e.SetRigString(12345, "x"), "a string the rig file does not carry is refused");
      check(e.SetRigString(1, "RM Renamed") && e.SetRigString(4, "Comment \xC3\xA4 from RM") && e.RigStringEdits().size() == 2,
            "rig name / comment from Rig Manager kept as edits");
      e.HandleButton(RackButton::Store);
      e.HandleButton(RackButton::Soft1);   // replace
      e.HandleButton(RackButton::Exit);
      KiprRig r3;
      int v3 = -1;
      const std::vector<uint8_t> after = bytesOf(newPath);
      std::vector<uint8_t> expect;
      std::string err;
      WriteKipr(before, {}, {{1, "RM Renamed"}, {4, "Comment \xC3\xA4 from RM"}}, expect, err);
      check(readRig(newPath, r3) && r3.strings[1] == "RM Renamed" && r3.value(bass, v3) && v3 == b2 && e.RigStringEdits().empty()
            && after == expect && countFiles(tmp + "/Trash") == 2,
            "STORE writes them: only those strings changed (non-ASCII as '?')", r3.strings[1] + " / " + r3.strings[4]);
    }
    e.HandleButton(RackButton::Soft4);   // store snapshot
    check(countFiles(tmp + "/Snapshots") == 1 && L2.dialog, "STORE SNAPSHOT writes a snapshot", L2.dialogTitle + " " + L2.dialogText);
    std::this_thread::sleep_for(std::chrono::milliseconds(1600));
    e.Idle(100000);
    check(!L2.dialog, "notice closes by itself");
    e.HandleButton(RackButton::Soft3);   // delete?
    check(L2.dialog && L2.softButton[2] == fw2.uiText(ArmDisplay::UiText::Yes), "DELETE asks first", L2.dialogTitle + " " + L2.dialogText);
    e.HandleButton(RackButton::Soft4);   // no
    check(!L2.dialog && exists(newPath), "answering No keeps the rig");
    e.HandleButton(RackButton::Soft3);
    e.HandleButton(RackButton::Soft3);   // yes
    check(!exists(newPath) && countFiles(tmp + "/Trash") == 3, "DELETE moves the rig to Trash");
    check(e.Idle(0) && e.Settings().rigPath != newPath && e.HaveRig(), "the next rig is selected",
          e.Settings().rigPath.substr(e.Settings().rigPath.find_last_of('/') + 1));
    // ---- performances (2026-11-19): STORE of a loaded slot writes it into the performance (the overlay
    // <folder>/Performances that Rig Manager syncs); a change Rig Manager stores (new order, new slot rig)
    // reaches the loaded slot through PerformancesChanged
    e.SetMode(3);
    e.Idle(0);
    if (e.Performances().size() == 0 || e.Performances().at((size_t)e.PerformanceIndex()).bankId <= 0) {
      printf("  [info] no performance bank (F/factory.db) in this firmware folder: slot STORE not tested\n");
    } else {
      auto trackOf = [](const std::vector<uint8_t>& b) {   // first KTrk body
        if (b.size() < 8) return std::vector<uint8_t>();
        size_t i = 8 + ((size_t)b[4] << 24 | (size_t)b[5] << 16 | (size_t)b[6] << 8 | b[7]);
        if (i + 8 > b.size() || memcmp(b.data() + i, "KTrk", 4) != 0) return std::vector<uint8_t>();
        const size_t len = (size_t)b[i + 4] << 24 | (size_t)b[i + 5] << 16 | (size_t)b[i + 6] << 8 | b[i + 7];
        return std::vector<uint8_t>(b.begin() + (long)i + 8, b.begin() + (long)std::min(b.size(), i + 8 + len));
      };
      const int pidx = e.PerformanceIndex(), slot = e.SlotIndex();
      const int bankId = e.Performances().at((size_t)pidx).bankId;
      check(RackEngine::IsPerfPath(e.Settings().rigPath) && e.HaveRig() && e.CanStoreSlot() && !e.CanStore() && lit2(RackButton::Store),
            "a bank performance slot: STORE lit (stores the slot), rig-file STORE off", e.Settings().rigPath);
      const int sb0 = e.Model().Value(bass);
      e.Model().SetValue(bass, sb0 > 8192 ? 2000 : 14000);
      const int sb1 = e.Model().Value(bass);
      check(e.SetRigString(1, "Slot From RM"), "a slot of a bank performance takes Rig Manager's string edits");
      e.HandleButton(RackButton::Store);
      check(L2.dialog && L2.softButton[0] == fw2.uiText(ArmDisplay::UiText::Replace), "STORE in performance mode offers Replace (the slot)",
            L2.dialogTitle + ": " + L2.dialogText);
      e.HandleButton(RackButton::Soft1);
      e.HandleButton(RackButton::Exit);
      PerfBank pb;
      pb.Load(s2.fwDir, tmp);
      KiprRig sr;
      int sv = -1;
      std::string err;
      const auto& stored = pb.Get(bankId).slots[(size_t)slot];
      const bool parsed = !stored.empty() && ParseKipr(PerformanceLibrary::WrapRigTrack(stored.data(), stored.size()), sr, err);
      check(parsed && sr.value(bass, sv) && sv == sb1 && sr.strings[1] == "Slot From RM" && pb.Get(bankId).overlay &&
            e.Model().Edits().empty() && countFiles(tmp + "/Performances") == 1,
            "STORE writes the slot into its performance (Performances/<id>.kipf), edits cleared",
            "perf " + std::to_string(bankId) + " slot " + std::to_string(slot + 1) + ": bass " + std::to_string(sv));
      e.Model().SetValue(bass, sb0);
      e.HandleButton(RackButton::Store);
      e.HandleButton(RackButton::Soft1);
      e.HandleButton(RackButton::Exit);
      check(countFiles(tmp + "/Trash") == 4, "storing again keeps the previous performance file in Trash");
      // Rig Manager moves the loaded performance to another position: the slot follows it, no reload
      {
        PerfBank b;
        b.Load(s2.fwDir, tmp);
        std::vector<int> order = b.Order();
        const auto it = std::find(order.begin(), order.end(), bankId);
        const size_t to = (size_t)(it - order.begin()) + 3 < order.size() ? (size_t)(it - order.begin()) + 3 : 0;
        std::swap(*it, order[to]);
        check(b.SetOrder(order, err), "a new order stored (as Rig Manager's map store does)", err);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        e.PerformancesChanged();
        check(e.PerformanceIndex() == (int)to && e.Settings().rigPath == "perf:" + std::to_string(to) + "/" + std::to_string(slot) &&
              e.Idle(0) && e.HaveRig() && L2.perfNumber == (int)to + 1,
              "the loaded slot follows its performance to the new position", e.Settings().rigPath);
      }
      // Rig Manager stores another rig into the loaded slot: it is reloaded (nothing unsaved)
      {
        std::ifstream f(s2.rigPath, std::ios::binary);
        const std::vector<uint8_t> other((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        KiprRig o;
        ParseKipr(other, o, err);
        PerfBank b;
        b.Load(s2.fwDir, tmp);
        check(b.SetSlot(PerfBank::TrackId(bankId, slot), trackOf(other), err), "another rig stored into the loaded slot", err);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        e.PerformancesChanged();
        const bool reloadAsked = e.PendingRig() == e.Settings().rigPath;
        e.Idle(0);
        check(reloadAsked && e.HaveRig() && e.Rig().strings.count(1) && e.Rig().strings.at(1) == o.strings[1],
              "...the loaded slot reloads with it", e.HaveRig() && e.Rig().strings.count(1) ? e.Rig().strings.at(1) : std::string("-"));
      }
      // Rig Manager's commands (MIDI3 Performance/Index + SlotIndex; Target Bank / Slot + Actions/Execute 11):
      // select a performance slot from browser mode; store the loaded rig file into another performance's slot
      e.SetMode(2);
      e.Idle(0);
      check(!RackEngine::IsPerfPath(e.Settings().rigPath) && e.Mode() == 2, "back in browser mode with a rig file", e.Settings().rigPath);
      e.SelectPerformance(2, 1);
      e.Idle(0);
      const auto& lib = e.Performances();
      const bool slotFilled = lib.size() > 2 && !lib.at(2).slots[1].rig.empty();
      check(e.Mode() == 3 && e.PerformanceIndex() == 2 && e.SlotIndex() == 1 &&
            (!slotFilled || e.Settings().rigPath == "perf:2/1"),
            "Rig Manager selects performance 3 slot 2: performance mode, that slot", e.Settings().rigPath);
      e.SetMode(2);
      e.Idle(0);
      const std::string fileRig = e.Settings().rigPath;
      e.Model().SetValue(bass, 3000);
      const int targetId = lib.size() > 4 ? lib.at(4).bankId : 0;
      std::string what;
      check(targetId > 0 && e.StoreRigToSlot(4, 3, &what) && e.Settings().rigPath == fileRig && e.Model().Edits().count(bass),
            "Rig Manager's store into a performance slot: the rig file stays loaded, its edit kept", what);
      PerfBank b;
      b.Load(s2.fwDir, tmp);
      KiprRig st;
      int tv = -1;
      const auto& tr = b.Get(targetId).slots[3];
      check(!tr.empty() && ParseKipr(PerformanceLibrary::WrapRigTrack(tr.data(), tr.size()), st, err) && st.value(bass, tv) && tv == 3000,
            "...the slot holds the rig with the edit", "perf " + std::to_string(targetId) + " slot 4: bass " + std::to_string(tv));
      check(!e.StoreRigToSlot(999, 0) && !e.StoreRigToSlot(4, 5), "a store into a performance / slot that does not exist is refused");
    }
    e.SetMode(2);
    e.Idle(0);
    std::system(("rm -rf \"" + tmp + "\"").c_str());
  }

  printf("== %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
