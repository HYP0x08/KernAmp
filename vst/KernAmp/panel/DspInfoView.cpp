// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "DspInfoView.h"

#include "IGraphics.h"
#include "Md5.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <iterator>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

namespace {
const IColor kBack(250, 18, 19, 21), kHead(255, 30, 32, 36), kLine(255, 52, 55, 61), kText(255, 214, 218, 224),
    kDim(255, 132, 138, 148), kAccent(255, 255, 165, 0), kGood(255, 120, 200, 120), kBad(255, 230, 110, 90);
constexpr float kPad = 12, kHeadH = 44, kRow = 17;

double nowSec() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::vector<std::string> listP24(const std::string& dir) {
  std::vector<std::string> out;
#ifdef _WIN32
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA((dir + "\\*.p24").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) { do out.push_back(fd.cFileName); while (FindNextFileA(h, &fd)); FindClose(h); }
#else
  if (DIR* d = opendir(dir.c_str())) {
    while (dirent* e = readdir(d)) {
      const std::string n = e->d_name;
      if (n.size() > 4 && n.compare(n.size() - 4, 4, ".p24") == 0) out.push_back(n);
    }
    closedir(d);
  }
#endif
  std::sort(out.begin(), out.end());
  return out;
}

// the last `n` components of a path ("…/a/b"), so long paths fit their column
std::string tail(const std::string& p, int n = 2) {
  size_t pos = p.size();
  for (int k = 0; k < n && pos != std::string::npos && pos > 0; ++k) pos = p.find_last_of("\\/", pos - 1);
  return pos == std::string::npos || pos == 0 ? p : "\xE2\x80\xA6" + p.substr(pos);
}

std::string fmt(const char* f, ...) {
  char b[256];
  va_list ap;
  va_start(ap, f);
  vsnprintf(b, sizeof b, f, ap);
  va_end(ap);
  return b;
}
}  // namespace

DspInfoView::DspInfoView(const IRECT& bounds, RackEngine& engine, std::function<void(const std::string&)> onModel,
                         std::function<void()> onClose, float scale)
    : IControl(bounds), m_k(scale), m_engine(engine), m_onModel(std::move(onModel)), m_onClose(std::move(onClose)) {}

IRECT DspInfoView::closeRect() const { return IRECT(mRECT.R - (kPad + 26) * m_k, mRECT.T + 9 * m_k, mRECT.R - kPad * m_k, mRECT.T + 35 * m_k); }
IRECT DspInfoView::modelRect() const {
  return IRECT(mRECT.L + (kPad + 70) * m_k, mRECT.T + (kHeadH + 22) * m_k, mRECT.L + (kPad + 230) * m_k, mRECT.T + (kHeadH + 22 + kRow + 4) * m_k);
}

IRECT DspInfoView::inputRect() const { return modelRect().GetVShifted((kRow + 6) * m_k); }

void DspInfoView::Open() {
  m_segDir = m_engine.Settings().segDir;
  m_segs.clear();
  for (const auto& n : listP24(m_segDir)) {
    std::ifstream f(m_segDir + "/" + n, std::ios::binary);
    const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    m_segs.push_back({n, b.size() / 3, Md5Hex(b.data(), b.size())});
  }
  Hide(false);
  SetDirty(false);
}

bool DspInfoView::IsDirty() {
  if (!IsHidden() && nowSec() - m_lastDraw > 0.25) SetDirty(false);
  return IControl::IsDirty();
}

void DspInfoView::Draw(IGraphics& g) {
  m_lastDraw = nowSec();
  const float k = m_k, kPad = kernamp::kPad * k, kHeadH = kernamp::kHeadH * k, kRow = kernamp::kRow * k;
  const FirmwareUi& fw = m_engine.Firmware();
  const DspInfo d = m_engine.GetDspInfo();
  const DspConfigInfo c = RackEngine::GetDspConfig();
  const IText title(17.f * k, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText head(13.f * k, kAccent, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText lab(12.f * k, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText val(12.f * k, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);

  g.FillRect(m_k > 1.f ? kBack.WithOpacity(1.f) : kBack, mRECT);
  g.FillRect(kHead, IRECT(mRECT.L, mRECT.T, mRECT.R, mRECT.T + kHeadH));
  g.DrawText(title, "DSP Info", IRECT(mRECT.L + kPad, mRECT.T, mRECT.L + 200 * k, mRECT.T + kHeadH));
  static const char* kStatus[] = {"not configured", "warming up", "running", "engine in use by another instance", "failed"};
  const int st = m_engine.GetStatus();
  g.DrawText(IText(13.f * k, st == RackEngine::kReady ? kGood : st == RackEngine::kFailed ? kBad : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
             (std::string("DSP56720 core 0: ") + kStatus[std::max(0, std::min(4, st))]).c_str(), IRECT(mRECT.L + 130 * k, mRECT.T, mRECT.L + 600 * k, mRECT.T + kHeadH));
  const IRECT cr = closeRect();
  g.FillRoundRect(IColor(255, 44, 47, 53), cr, 4.f);
  g.DrawLine(kText, cr.L + 8 * k, cr.T + 8 * k, cr.R - 8 * k, cr.B - 8 * k, nullptr, 1.5f);
  g.DrawLine(kText, cr.R - 8 * k, cr.T + 8 * k, cr.L + 8 * k, cr.B - 8 * k, nullptr, 1.5f);

  const float top = mRECT.T + kHeadH + 8, colW = (mRECT.W() - 2 * kPad) / 4.f;
  auto column = [&](int i) { return mRECT.L + kPad + colW * (float)i; };
  auto line = [&](float x, float& y, const std::string& l, const std::string& v, const IText* vt = nullptr) {
    g.DrawText(lab, l.c_str(), IRECT(x, y, x + 78 * k, y + kRow));
    g.DrawText(vt ? *vt : val, v.c_str(), IRECT(x + 78 * k, y, x + colW - 8, y + kRow));
    y += kRow;
  };
  auto get = [&](const char* k) { auto it = fw.versions().find(k); return it == fw.versions().end() ? std::string("-") : it->second; };

  // ---- Firmware ----
  float x = column(0), y = top;
  g.DrawText(head, "Firmware", IRECT(x, y, x + colW, y + kRow)); y += kRow + 2;
  {
    const IRECT mr = modelRect();
    g.FillRoundRect(IColor(255, 40, 43, 49), mr, 4.f);
    g.DrawText(lab, "Model", IRECT(x, y, x + 78 * k, y + kRow));
    const std::string model = m_engine.Settings().model;
    g.DrawText(IText(12.f * k, kAccent, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               ("Profiler " + model + "   (click: " + (model == "MK2" ? "MK1" : "MK2") + ")").c_str(), mr.GetHPadded(-6.f));
    y += 6 * k + kRow;
  }
  if (m_input) {
    const IRECT ir = inputRect();
    const bool on = m_input();
    g.FillRoundRect(IColor(255, 40, 43, 49), ir, 4.f);
    g.DrawText(lab, "Guitar input", IRECT(x, ir.T, x + 78 * k, ir.B));
    g.DrawText(IText(12.f * k, kAccent, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               on ? "Profiler   (click: raw)" : "raw   (click: Profiler)", ir.GetHPadded(-6.f));
    y = ir.B + 4 * k;
  }
  line(x, y, "OS", fw.loaded() ? get("Version.Number") : "-");
  line(x, y, "DSP build", fw.loaded() ? get("Version.DSP") : "-");
  line(x, y, "ARM data", fw.armTablesLoaded() ? fw.armBuild() + " (panel texts, value tables)" : "not found");
  line(x, y, "Firmware", fw.loaded() ? tail(fw.sourceDir()) : "not loaded");
  y += 6;
  g.DrawText(head, "Engine settings", IRECT(x, y, x + colW, y + kRow)); y += kRow + 2;
  line(x, y, "Sample rate", fmt("%.1f kHz (fixed)", c.sampleRate / 1000.0));
  line(x, y, "Entry", fmt("P:$%04X", c.entry));
  line(x, y, "Idle skip", fmt("P:$%04X", c.spinSkip));
  line(x, y, "Instr/frame", fmt("%u", c.instrPerFrame));
  line(x, y, "JIT", fmt("from frame %d", c.jitAfterFrame));
  line(x, y, "Rig pacing", fmt("%u / %u frames", c.msgGap, c.msgGapSmall));

  // ---- Program (segments) ----
  x = column(1); y = top;
  g.DrawText(head, ("DSP program  (" + std::to_string(m_segs.size()) + " segments)").c_str(), IRECT(x, y, x + colW * 1.4f, y + kRow)); y += kRow + 2;
  g.DrawText(lab, m_segDir.empty() ? "no segment folder" : tail(m_segDir, 3).c_str(), IRECT(x, y, x + colW * 1.4f, y + kRow)); y += kRow;
  const IText mono(11.f * k, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  for (const auto& s : m_segs) {
    g.DrawText(mono, s.name.c_str(), IRECT(x, y, x + colW * 0.86f, y + kRow - 2));
    g.DrawText(IText(11.f * k, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle), s.md5.substr(0, 16).c_str(), IRECT(x + colW * 0.86f, y, x + colW * 1.4f, y + kRow - 2));
    y += kRow - 2;
  }

  // ---- Engine (live) ----
  x = column(2) + colW * 0.4f; y = top;
  const float cw = colW * 0.8f;
  g.DrawText(head, "Engine (live)", IRECT(x, y, x + cw, y + kRow)); y += kRow + 2;
  auto line2 = [&](const std::string& l, const std::string& v, const IText* vt = nullptr) {
    g.DrawText(lab, l.c_str(), IRECT(x, y, x + 78 * k, y + kRow));
    g.DrawText(vt ? *vt : val, v.c_str(), IRECT(x + 78 * k, y, x + cw, y + kRow));
    y += kRow;
  };
  if (d.running) {
    line2("Frames", fmt("%llu  (%.1f s)", (unsigned long long)d.frames, (double)d.frames / 44100.0));
    line2("Instructions", fmt("%.3f G", (double)d.instructions / 1e9));
    line2("Speed", fmt("%.1f MIPS (emulated)", d.mips));
    const IText lt(12.f * k, d.load < 0.7 ? kGood : d.load < 1.0 ? kAccent : kBad, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
    line2("DSP load", fmt("%.0f %% of real time", d.load * 100.0), &lt);
    line2("Rig loaded", d.rigLoadedFrame ? fmt("at frame %llu", (unsigned long long)d.rigLoadedFrame) : std::string("loading..."));
    line2("Idle skips", fmt("%llu", (unsigned long long)d.spinSkips));
    {   // Live mode: the main output handed out early; a mismatch = an early sample that was not final
      const IText lt2(12.f * k, d.lookaheadMismatches ? kBad : kGood, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
      line2("Live mode", d.lookahead ? fmt("on: output %zu frames early (%.1f ms), %llu mismatches", d.lookahead, d.lookahead / 44.1,
                                          (unsigned long long)d.lookaheadMismatches)
                                     : std::string("off"), d.lookahead ? &lt2 : nullptr);
    }
  } else {
    line2("", "no engine running");
  }

  // ---- Registers ----
  x = column(3) + colW * 0.2f; y = top;
  g.DrawText(head, "Registers", IRECT(x, y, x + colW, y + kRow)); y += kRow + 2;
  if (d.running) {
    const auto& r = d.regs;
    auto acc = [](uint64_t v) {   // 56-bit accumulator, left-aligned in 64 bits -> A2:A1:A0
      const uint64_t a = v >> 8;
      return fmt("%02X:%06X:%06X", (unsigned)((a >> 48) & 0xFF), (unsigned)((a >> 24) & 0xFFFFFF), (unsigned)(a & 0xFFFFFF));
    };
    auto reg48 = [](uint64_t v) { return fmt("%06X:%06X", (unsigned)((v >> 24) & 0xFFFFFF), (unsigned)(v & 0xFFFFFF)); };
    const float w = colW * 0.8f;
    auto rl = [&](const std::string& l, const std::string& v) {
      g.DrawText(lab, l.c_str(), IRECT(x, y, x + 30 * k, y + kRow));
      g.DrawText(mono, v.c_str(), IRECT(x + 30 * k, y, x + w, y + kRow));
      y += kRow - 2;
    };
    rl("PC", fmt("$%06X", r.pc));
    rl("SR", fmt("$%06X", r.sr));
    rl("OMR", fmt("$%06X", r.omr));
    rl("SP", fmt("$%06X  SC $%02X", r.sp, r.sc));
    rl("LA", fmt("$%06X  LC $%06X", r.la, r.lc));
    rl("A", acc(r.a));
    rl("B", acc(r.b));
    rl("X", reg48(r.x));
    rl("Y", reg48(r.y));
    for (int i = 0; i < 8; ++i) rl(fmt("R%d", i), fmt("$%06X  N $%06X  M $%06X", r.r[i], r.n[i], r.m[i]));
  } else {
    g.DrawText(val, "-", IRECT(x, y, x + colW, y + kRow));
  }
  g.DrawRect(kLine, mRECT);
}

void DspInfoView::OnMouseDown(float x, float y, const IMouseMod& mod) {
  if (closeRect().Contains(x, y)) { Hide(true); if (m_onClose) m_onClose(); return; }
  if (modelRect().Contains(x, y) && m_onModel) m_onModel(m_engine.Settings().model == "MK2" ? "MK1" : "MK2");
  if (m_onInput && inputRect().Contains(x, y)) { m_onInput(!m_input()); SetDirty(false); }
}

bool DspInfoView::OnKeyDown(float x, float y, const IKeyPress& key) {
  if (IsHidden() || key.VK != kVK_ESCAPE) return false;
  Hide(true);
  if (m_onClose) m_onClose();
  return true;
}

}  // namespace kernamp
