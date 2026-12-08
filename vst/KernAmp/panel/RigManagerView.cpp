// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "RigManagerView.h"

#include "IGraphics.h"

#include <algorithm>
#include <cctype>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

namespace {
const IColor kBack(250, 18, 19, 21), kHead(255, 30, 32, 36), kRowAlt(255, 24, 25, 28), kLine(255, 52, 55, 61),
    kText(255, 214, 218, 224), kDim(255, 132, 138, 148), kAccent(255, 255, 165, 0), kSel(255, 46, 52, 62),
    kCur(255, 70, 52, 18);
constexpr float kHeadH = 44, kChipH = 30, kColH = 24, kRowH = 22, kPad = 12;

// columns: label, share of the width, sort key (RackEngine sort code / 2)
struct Col { const char* label; float w; int key; };
const Col kCols[] = {{"Name", 0.33f, 0}, {"Author", 0.17f, 1}, {"Amp / Cabinet", 0.30f, 3}, {"Gain", 0.07f, 4}, {"Date", 0.13f, 2}};

std::string lower(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}
std::string baseName(const std::string& p) {
  const size_t s = p.find_last_of("\\/");
  return s == std::string::npos ? p : p.substr(s + 1);
}
}  // namespace

RigManagerView::RigManagerView(const IRECT& bounds, RackEngine& engine, std::function<void()> onClose)
    : IControl(bounds), m_engine(engine), m_onClose(std::move(onClose)) {
  mIgnoreMouse = false;
}

IRECT RigManagerView::closeRect() const { return IRECT(mRECT.R - kPad - 26, mRECT.T + 9, mRECT.R - kPad, mRECT.T + 35); }
IRECT RigManagerView::importRect() const { const IRECT s = searchRect(); return IRECT(s.L - 12 - 128, s.T, s.L - 12, s.B); }
IRECT RigManagerView::searchRect() const { return IRECT(mRECT.R - kPad - 26 - 12 - 240, mRECT.T + 9, mRECT.R - kPad - 26 - 12, mRECT.T + 35); }
IRECT RigManagerView::listRect() const {
  return IRECT(mRECT.L + kPad, mRECT.T + kHeadH + kChipH + kColH, mRECT.R - kPad, mRECT.B - kPad);
}
int RigManagerView::visibleRows() const { return std::max(1, (int)(listRect().H() / kRowH)); }

void RigManagerView::Open() {
  refresh();
  const auto it = std::find(m_rows.begin(), m_rows.end(), m_engine.Settings().rigPath);
  m_sel = it == m_rows.end() ? -1 : (int)(it - m_rows.begin());
  if (m_sel >= 0) ensureVisible(m_sel);
  Hide(false);
  SetDirty(false);
}

void RigManagerView::refresh() {
  m_rows = m_engine.BrowseList();
  if (!m_search.empty()) {
    const std::string q = lower(m_search);
    m_rows.erase(std::remove_if(m_rows.begin(), m_rows.end(), [&](const std::string& p) {
      const auto& r = m_engine.Info(p);
      return lower(r.name + " " + r.author + " " + r.amp + " " + baseName(p)).find(q) == std::string::npos;
    }), m_rows.end());
  }
  m_scroll = std::max(0, std::min(m_scroll, (int)m_rows.size() - visibleRows()));
  if (m_sel >= (int)m_rows.size()) m_sel = (int)m_rows.size() - 1;
}

void RigManagerView::ensureVisible(int row) {
  const int n = visibleRows();
  if (row < m_scroll) m_scroll = row;
  if (row >= m_scroll + n) m_scroll = row - n + 1;
  m_scroll = std::max(0, std::min(m_scroll, std::max(0, (int)m_rows.size() - n)));
}

void RigManagerView::load(int row) {
  if (row < 0 || row >= (int)m_rows.size()) return;
  m_sel = row;
  ensureVisible(row);
  m_engine.SelectRig(m_rows[(size_t)row]);
  SetDirty(false);
}

bool RigManagerView::IsDirty() {
  if (!IsHidden() && (m_engine.Settings().rigPath != m_drawnRig || m_engine.PendingRig() != m_drawnPending ||
                      m_engine.GetStatus() != m_drawnStatus))
    SetDirty(false);
  return IControl::IsDirty();
}

void RigManagerView::Draw(IGraphics& g) {
  m_drawnRig = m_engine.Settings().rigPath;
  m_drawnPending = m_engine.PendingRig();
  m_drawnStatus = m_engine.GetStatus();
  m_hits.clear();
  const FirmwareUi& fw = m_engine.Firmware();
  const IText title(17.f, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText txt(13.f, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText dim(12.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText centre(12.f, kText, "Roboto-Regular", EAlign::Center, EVAlign::Middle);

  g.FillRect(kBack, mRECT);
  // header: title, folder, count, search, close
  const IRECT head(mRECT.L, mRECT.T, mRECT.R, mRECT.T + kHeadH);
  g.FillRect(kHead, head);
  g.DrawText(title, "Rig Manager", IRECT(head.L + kPad, head.T, head.L + 160, head.B));
  const std::string& cur = m_engine.Settings().rigPath;
  const size_t sep = cur.find_last_of("\\/");
  const std::string folder = sep == std::string::npos ? std::string("(no rig folder -- choose a rig with Rig...)") : cur.substr(0, sep);
  g.DrawText(dim, (folder + "   " + std::to_string(m_rows.size()) + " rigs" + (m_note.empty() ? "" : "   |   " + m_note)).c_str(),
             IRECT(head.L + 160, head.T, importRect().L - 10, head.B));
  const IRECT ir = importRect();
  g.FillRoundRect(IColor(255, 44, 47, 53), ir, 4.f);
  g.DrawRoundRect(kLine, ir, 4.f);
  g.DrawText(centre, "Import Folder...", ir);
  const IRECT sr = searchRect();
  g.FillRoundRect(IColor(255, 12, 13, 15), sr, 4.f);
  g.DrawRoundRect(kLine, sr, 4.f);
  g.DrawText(m_search.empty() ? dim : txt, m_search.empty() ? "Search name, author, amp..." : m_search.c_str(), sr.GetPadded(-8.f));
  const IRECT cr = closeRect();
  g.FillRoundRect(IColor(255, 44, 47, 53), cr, 4.f);
  g.DrawLine(kText, cr.L + 8, cr.T + 8, cr.R - 8, cr.B - 8, nullptr, 1.5f);
  g.DrawLine(kText, cr.R - 8, cr.T + 8, cr.L + 8, cr.B - 8, nullptr, 1.5f);

  // filter chips (the firmware's filter list, those this browser can evaluate)
  float x = mRECT.L + kPad;
  const float cy = mRECT.T + kHeadH + 4;
  if (const auto* l = fw.listEntries("FilterList"))
    for (const auto& e : *l) {
      if (!RackEngine::FilterSupported(e.first)) continue;
      float w = 0;
      {
        IRECT measure;
        g.MeasureText(centre, e.second.c_str(), measure);
        w = measure.W() + 22;
      }
      const IRECT chip(x, cy, x + w, cy + kChipH - 8);
      const bool on = m_engine.RigFilter() == e.first;
      g.FillRoundRect(on ? kAccent : IColor(255, 40, 43, 49), chip, 11.f);
      g.DrawText(on ? IText(12.f, IColor(255, 20, 20, 20), "Roboto-Regular", EAlign::Center, EVAlign::Middle) : centre,
                 e.second.c_str(), chip);
      m_hits.push_back({chip, 0, e.first});
      x += w + 6;
    }
  // sort order label (the device's text)
  if (const auto* l = fw.listEntries("SortList"))
    for (const auto& e : *l)
      if (e.first == m_engine.RigSort())
        g.DrawText(IText(12.f, kDim, "Roboto-Regular", EAlign::Far, EVAlign::Middle), e.second.c_str(),
                   IRECT(x, cy, mRECT.R - kPad, cy + kChipH - 8));

  // column headers
  const IRECT lr = listRect();
  const float hy = lr.T - kColH;
  g.FillRect(kHead, IRECT(lr.L, hy, lr.R, lr.T));
  float cx = lr.L;
  for (const auto& c : kCols) {
    const IRECT hr(cx, hy, cx + lr.W() * c.w, lr.T);
    std::string label = c.label;
    if (m_engine.RigSort() / 2 == c.key) label += m_engine.RigSort() % 2 ? "  \xE2\x96\xB2" : "  \xE2\x96\xBC";   // up / down triangle
    g.DrawText(IText(12.f, m_engine.RigSort() / 2 == c.key ? kAccent : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               label.c_str(), hr.GetHPadded(-6.f));
    m_hits.push_back({hr, 1, c.key});
    cx = hr.R;
  }

  // rows
  const int n = visibleRows();
  for (int i = 0; i < n && m_scroll + i < (int)m_rows.size(); ++i) {
    const int row = m_scroll + i;
    const std::string& path = m_rows[(size_t)row];
    const auto& r = m_engine.Info(path);
    const IRECT rr(lr.L, lr.T + i * kRowH, lr.R, lr.T + (i + 1) * kRowH);
    const bool isCur = path == cur, isPending = path == m_engine.PendingRig();
    g.FillRect(isCur ? kCur : row == m_sel ? kSel : (row % 2 ? kRowAlt : kBack), rr);
    if (isCur) g.FillRect(kAccent, IRECT(rr.L, rr.T, rr.L + 3, rr.B));
    std::string gain;
    if (r.gain >= 0) gain = fw.formatValue("Stack/Amp/Gain", r.gain);
    std::string name = (r.favourite ? "\xE2\x98\x85 " : "") + r.name;   // star
    if (isPending || (isCur && m_engine.GetStatus() == RackEngine::kWarming)) name += "   (loading)";
    const std::string cells[] = {name, r.author, r.amp == "/" ? std::string() : r.amp, gain, r.date};
    float c0 = lr.L;
    for (size_t k = 0; k < 5; ++k) {
      const IRECT cell(c0, rr.T, c0 + lr.W() * kCols[k].w, rr.B);
      g.DrawText(k == 0 ? txt : IText(12.f, isCur ? kText : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
                 cells[k].c_str(), cell.GetHPadded(-6.f));
      c0 = cell.R;
    }
  }
  if (m_rows.empty())
    g.DrawText(IText(14.f, kDim, "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               m_search.empty() ? "No rigs in this view" : "No rigs match the search", lr);
  // scroll bar
  if ((int)m_rows.size() > n) {
    const float frac = (float)n / (float)m_rows.size(), pos = (float)m_scroll / (float)m_rows.size();
    g.FillRoundRect(IColor(255, 70, 74, 82), IRECT(lr.R - 4, lr.T + pos * lr.H(), lr.R, lr.T + (pos + frac) * lr.H()), 2.f);
  }
  g.DrawRect(kLine, mRECT);
}

void RigManagerView::OnMouseDown(float x, float y, const IMouseMod& mod) {
  if (closeRect().Contains(x, y)) { Hide(true); if (m_onClose) m_onClose(); return; }
  if (importRect().Contains(x, y)) { importFolder(); return; }
  if (searchRect().Contains(x, y)) {
    GetUI()->CreateTextEntry(*this, IText(13.f, COLOR_BLACK, "Roboto-Regular", EAlign::Near), searchRect(), m_search.c_str());
    return;
  }
  for (const auto& h : m_hits)
    if (h.r.Contains(x, y)) {
      if (h.kind == 0) m_engine.SetRigFilter(h.value);
      else {   // same column: flip direction; another column: ascending (odd code)
        const int code = m_engine.RigSort() / 2 == h.value ? (m_engine.RigSort() ^ 1) : h.value * 2 + 1;
        m_engine.SetRigSort(code);
      }
      refresh();
      SetDirty(false);
      return;
    }
  const IRECT lr = listRect();
  if (lr.Contains(x, y)) load(m_scroll + (int)((y - lr.T) / kRowH));
}

void RigManagerView::importFolder() {
  WDL_String dir;
  GetUI()->PromptForDirectory(dir);
  if (dir.GetLength() == 0) return;   // cancelled
  const auto r = m_engine.ImportRigFolder(dir.Get());
  if (!r.error.empty()) m_note = r.error;
  else {
    m_note = std::to_string(r.imported) + " imported";
    if (r.skipped) m_note += ", " + std::to_string(r.skipped) + " already there";
    if (r.failed) m_note += ", " + std::to_string(r.failed) + " not readable";
  }
  refresh();
  SetDirty(false);
}

void RigManagerView::OnMouseWheel(float x, float y, const IMouseMod& mod, float d) {
  m_scroll = std::max(0, std::min(m_scroll - (int)std::lround(d * 3), std::max(0, (int)m_rows.size() - visibleRows())));
  SetDirty(false);
}

bool RigManagerView::OnKeyDown(float x, float y, const IKeyPress& key) {
  if (IsHidden()) return false;
  if (key.VK == kVK_ESCAPE) { Hide(true); if (m_onClose) m_onClose(); return true; }
  if (key.VK == kVK_DOWN && !m_rows.empty()) { load(std::min((int)m_rows.size() - 1, m_sel + 1)); return true; }
  if (key.VK == kVK_UP && !m_rows.empty()) { load(std::max(0, m_sel - 1)); return true; }
  return false;
}

void RigManagerView::OnTextEntryCompletion(const char* str, int valIdx) {
  m_search = str ? str : "";
  m_scroll = 0;
  refresh();
  SetDirty(false);
}

}  // namespace kernamp
