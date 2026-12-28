// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "TouchRigList.h"
#include "ListMarks.h"

#include "IGraphics.h"

#include <algorithm>
#include <cctype>
#include <cmath>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

namespace {
const IColor kBack(255, 18, 19, 21), kHead(255, 30, 32, 36), kRowAlt(255, 24, 25, 28), kLine(255, 52, 55, 61),
    kText(255, 214, 218, 224), kDim(255, 132, 138, 148), kAccent(255, 255, 165, 0), kSel(255, 46, 52, 62),
    kCur(255, 70, 52, 18);
constexpr float k = 1.6f;                                            // the size of everything against the desktop view's
constexpr float kHeadH = 44, kChipH = 30, kColH = 24, kPad = 12;      // before that factor
constexpr float kRowH = 62, kBarW = 56;                               // 62 units = 6.8 mm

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

TouchRigList::TouchRigList(const IRECT& bounds, RackEngine& engine, std::function<void()> onClose)
    : IControl(bounds), m_engine(engine), m_onClose(std::move(onClose)) {
  mIgnoreMouse = false;
}

IRECT TouchRigList::closeRect() const { return IRECT(mRECT.R - (kPad + 26) * k, mRECT.T + 9 * k, mRECT.R - kPad * k, mRECT.T + 35 * k); }
IRECT TouchRigList::importRect() const { const IRECT s = searchRect(); return IRECT(s.L - (12 + 128) * k, s.T, s.L - 12 * k, s.B); }
IRECT TouchRigList::searchRect() const {
  return IRECT(mRECT.R - (kPad + 26 + 12 + 240) * k, mRECT.T + 9 * k, mRECT.R - (kPad + 26 + 12) * k, mRECT.T + 35 * k);
}
IRECT TouchRigList::listRect() const {
  return IRECT(mRECT.L + kPad * k, mRECT.T + (kHeadH + kChipH + kColH) * k, mRECT.R - kPad * k, mRECT.B - kPad * k);
}
int TouchRigList::visibleRows() const { return std::max(1, (int)(listRect().H() / kRowH)); }

void TouchRigList::setPos(float pos) {
  const float most = std::max(0.f, (float)m_rows.size() * kRowH - listRect().H());
  m_pos = std::max(0.f, std::min(most, pos));
  if (m_pos != pos) m_speed = 0;   // at an end
  m_scroll = (int)(m_pos / kRowH);
  SetDirty(false);
}

void TouchRigList::Open() {
  refresh();
  const auto it = std::find(m_rows.begin(), m_rows.end(), m_engine.Settings().rigPath);
  m_sel = it == m_rows.end() ? -1 : (int)(it - m_rows.begin());
  if (m_sel >= 0) ensureVisible(m_sel);
  Hide(false);
  SetDirty(false);
}

void TouchRigList::refresh() {
  m_rows = m_engine.BrowseList();
  if (!m_search.empty()) {
    const std::string q = lower(m_search);
    m_rows.erase(std::remove_if(m_rows.begin(), m_rows.end(), [&](const std::string& p) {
      const auto& r = m_engine.Info(p);
      return lower(r.name + " " + r.author + " " + r.amp + " " + baseName(p)).find(q) == std::string::npos;
    }), m_rows.end());
  }
  if (m_sel >= (int)m_rows.size()) m_sel = (int)m_rows.size() - 1;
  m_speed = 0;
  setPos(m_pos);
}

void TouchRigList::ensureVisible(int row) {
  const float y = (float)row * kRowH, h = listRect().H();
  if (y < m_pos) setPos(y);
  else if (y + kRowH > m_pos + h) setPos(y + kRowH - h);
}

void TouchRigList::load(int row) {
  if (row < 0 || row >= (int)m_rows.size()) return;
  m_sel = row;
  ensureVisible(row);
  m_engine.SelectRig(m_rows[(size_t)row]);
  SetDirty(false);
}

bool TouchRigList::IsDirty() {
  if (!IsHidden() && (m_engine.Settings().rigPath != m_drawnRig || m_engine.PendingRig() != m_drawnPending ||
                      m_engine.GetStatus() != m_drawnStatus))
    SetDirty(false);
  if (!IsHidden() && m_speed != 0 && !m_dragging) {   // after a flick
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::min(0.05f, std::chrono::duration<float>(now - m_at).count());
    m_at = now;
    setPos(m_pos + m_speed * dt);
    m_speed *= std::exp(-dt * 2.2f);
    if (std::fabs(m_speed) < 25.f) m_speed = 0;
  }
  return IControl::IsDirty();
}

void TouchRigList::Draw(IGraphics& g) {
  m_drawnRig = m_engine.Settings().rigPath;
  m_drawnPending = m_engine.PendingRig();
  m_drawnStatus = m_engine.GetStatus();
  m_hits.clear();
  const FirmwareUi& fw = m_engine.Firmware();
  const IText title(17.f * k, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText txt(13.f * k, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText dim(12.f * k, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText centre(12.f * k, kText, "Roboto-Regular", EAlign::Center, EVAlign::Middle);

  g.FillRect(kBack, mRECT);
  // header: title, folder, count, search, close
  const IRECT head(mRECT.L, mRECT.T, mRECT.R, mRECT.T + kHeadH * k);
  g.FillRect(kHead, head);
  g.DrawText(title, "Rig Manager", IRECT(head.L + kPad * k, head.T, head.L + 160 * k, head.B));
  const std::string& cur = m_engine.Settings().rigPath;
  g.DrawText(dim, (std::to_string(m_rows.size()) + " rigs" + (m_note.empty() ? "" : "   |   " + m_note)).c_str(),
             IRECT(head.L + 160 * k, head.T, importRect().L - 10, head.B));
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
  g.DrawLine(kText, cr.L + 8 * k, cr.T + 8 * k, cr.R - 8 * k, cr.B - 8 * k, nullptr, 1.5f);
  g.DrawLine(kText, cr.R - 8 * k, cr.T + 8 * k, cr.L + 8 * k, cr.B - 8 * k, nullptr, 1.5f);

  // filter chips (the firmware's filter list, those this browser can evaluate)
  float x = mRECT.L + kPad * k;
  const float cy = mRECT.T + (kHeadH + 4) * k;
  if (const auto* l = fw.listEntries("FilterList"))
    for (const auto& e : *l) {
      if (!RackEngine::FilterSupported(e.first)) continue;
      float w = 0;
      {
        IRECT measure;
        g.MeasureText(centre, e.second.c_str(), measure);
        w = measure.W() + 22 * k;
      }
      const IRECT chip(x, cy, x + w, cy + (kChipH - 8) * k);
      const bool on = m_engine.RigFilter() == e.first;
      g.FillRoundRect(on ? kAccent : IColor(255, 40, 43, 49), chip, 11.f * k);
      g.DrawText(on ? IText(12.f * k, IColor(255, 20, 20, 20), "Roboto-Regular", EAlign::Center, EVAlign::Middle) : centre,
                 e.second.c_str(), chip);
      m_hits.push_back({chip, 0, e.first});
      x += w + 6 * k;
    }
  // sort order label (the device's text)
  if (const auto* l = fw.listEntries("SortList"))
    for (const auto& e : *l)
      if (e.first == m_engine.RigSort())
        g.DrawText(IText(12.f * k, kDim, "Roboto-Regular", EAlign::Far, EVAlign::Middle), e.second.c_str(),
                   IRECT(x, cy, mRECT.R - kPad * k, cy + (kChipH - 8) * k));

  // column headers
  const IRECT lr = listRect();
  const float hy = lr.T - kColH * k;
  g.FillRect(kHead, IRECT(lr.L, hy, lr.R, lr.T));
  float cx = lr.L;
  for (const auto& c : kCols) {
    const IRECT hr(cx, hy, cx + lr.W() * c.w, lr.T);
    const bool sorted = m_engine.RigSort() / 2 == c.key;
    const IText ht(12.f * k, sorted ? kAccent : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
    g.DrawText(ht, c.label, hr.GetHPadded(-6.f));
    if (sorted) marks::sortArrow(g, ht, c.label, hr.GetHPadded(-6.f), m_engine.RigSort() % 2 != 0);
    m_hits.push_back({hr, 1, c.key});
    cx = hr.R;
  }

  // rows
  const int n = visibleRows() + 2;   // a part of a row at each end
  const float top = lr.T - std::fmod(m_pos, kRowH);
  g.PathClipRegion(lr);
  for (int i = 0; i < n && m_scroll + i < (int)m_rows.size(); ++i) {
    const int row = m_scroll + i;
    const std::string& path = m_rows[(size_t)row];
    const auto& r = m_engine.Info(path);
    const IRECT rr(lr.L, top + i * kRowH, lr.R, top + (i + 1) * kRowH);
    const bool isCur = path == cur, isPending = path == m_engine.PendingRig();
    g.FillRect(isCur ? kCur : row == m_sel ? kSel : (row % 2 ? kRowAlt : kBack), rr);
    if (isCur) g.FillRect(kAccent, IRECT(rr.L, rr.T, rr.L + 3, rr.B));
    std::string gain;
    if (r.gain >= 0) gain = fw.formatValue("Stack/Amp/Gain", r.gain);
    std::string name = r.name;
    const bool fav = m_engine.IsFavourite(path);
    if (fav) marks::star(g, kAccent, rr.L + 16.f, rr.MH(), 9.f);
    if (isPending || (isCur && m_engine.GetStatus() == RackEngine::kWarming)) name += "   (loading)";
    const std::string cells[] = {name, r.author, r.amp == "/" ? std::string() : r.amp, gain, r.date};
    float c0 = lr.L;
    for (size_t c = 0; c < 5; ++c) {
      const IRECT cell(c0, rr.T, c0 + lr.W() * kCols[c].w, rr.B);
      g.DrawText(c == 0 ? txt : IText(12.f * k, isCur ? kText : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
                 cells[c].c_str(), c == 0 && fav ? IRECT(cell.L + 30.f, cell.T, cell.R - 6.f, cell.B) : cell.GetHPadded(-6.f));
      c0 = cell.R;
    }
  }
  g.PathClipRegion(IRECT());
  if (m_rows.empty())
    g.DrawText(IText(14.f * k, kDim, "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               m_search.empty() ? "No rigs in this view" : "No rigs match the search", lr);
  // scroll bar
  if ((int)m_rows.size() > visibleRows()) {
    const float frac = lr.H() / kRowH / (float)m_rows.size();
    const float pos = m_pos / kRowH / (float)m_rows.size();
    g.FillRoundRect(m_bar ? kAccent : IColor(255, 70, 74, 82), IRECT(lr.R - 12, lr.T + pos * lr.H(), lr.R, lr.T + (pos + frac) * lr.H()), 2.f);
  }
  g.DrawRect(kLine, mRECT);
}

void TouchRigList::OnMouseDown(float x, float y, const IMouseMod& mod) {
  if (closeRect().Contains(x, y)) { Hide(true); if (m_onClose) m_onClose(); return; }
  if (importRect().Contains(x, y)) { importFolder(); return; }
  if (searchRect().Contains(x, y)) {
    GetUI()->CreateTextEntry(*this, IText(13.f * k, COLOR_BLACK, "Roboto-Regular", EAlign::Near), searchRect(), m_search.c_str());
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
  if (!lr.Contains(x, y)) return;
  if (m_dragging) return;   // a second finger
  m_pressRow = std::fabs(m_speed) > 250.f ? -1 : (int)((m_pos + y - lr.T) / kRowH);   // a touch on a moving list only stops it
  m_speed = 0;
  m_moved = 0;
  m_dragging = true;
  m_finger = (int)mod.touchID;
  m_bar = x > lr.R - kBarW;
  m_trail.assign(1, {std::chrono::steady_clock::now(), y});
  if (m_bar) OnMouseDrag(x, y, 0, 0, mod);
}

void TouchRigList::OnMouseDrag(float x, float y, float dX, float dY, const IMouseMod& mod) {
  if (!m_dragging || (int)mod.touchID != m_finger) return;
  const IRECT lr = listRect();
  if (m_bar) {   // the finger is the middle of the bar
    m_pressRow = -1;
    setPos((y - lr.T) / lr.H() * (float)m_rows.size() * kRowH - lr.H() / 2);
    return;
  }
  m_moved += std::fabs(dX) + std::fabs(dY);
  if (m_moved < 14.f) return;   // still a tap (1.5 mm)
  m_pressRow = -1;
  const auto now = std::chrono::steady_clock::now();
  m_trail.emplace_back(now, y);
  while (m_trail.size() > 2 && now - m_trail.front().first > std::chrono::milliseconds(100)) m_trail.erase(m_trail.begin());
  setPos(m_pos - dY);
}

void TouchRigList::OnMouseUp(float x, float y, const IMouseMod& mod) {
  if (!m_dragging || (int)mod.touchID != m_finger) return;
  m_dragging = false;
  const auto now = std::chrono::steady_clock::now();
  m_speed = 0;
  if (!m_bar && m_pressRow < 0 && m_moved >= 14.f && now - m_trail.back().first < std::chrono::milliseconds(80)) {   // not held still before lifting
    const float dt = std::chrono::duration<float>(now - m_trail.front().first).count();
    m_speed = std::max(-9000.f, std::min(9000.f, (m_trail.front().second - m_trail.back().second) / std::max(0.02f, dt)));
  }
  m_at = now;
  m_bar = false;
  if (m_pressRow >= 0) load(m_pressRow);
  m_pressRow = -1;
  SetDirty(false);
}

void TouchRigList::importFolder() {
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

void TouchRigList::OnMouseWheel(float x, float y, const IMouseMod& mod, float d) {
  m_speed = 0;
  setPos(m_pos - d * kRowH);
}

bool TouchRigList::OnKeyDown(float x, float y, const IKeyPress& key) {
  if (IsHidden()) return false;
  if (key.VK == kVK_ESCAPE) { Hide(true); if (m_onClose) m_onClose(); return true; }
  if (key.VK == kVK_DOWN && !m_rows.empty()) { load(std::min((int)m_rows.size() - 1, m_sel + 1)); return true; }
  if (key.VK == kVK_UP && !m_rows.empty()) { load(std::max(0, m_sel - 1)); return true; }
  return false;
}

void TouchRigList::OnTextEntryCompletion(const char* str, int valIdx) {
  m_search = str ? str : "";
  m_pos = 0;
  refresh();
  SetDirty(false);
}

}  // namespace kernamp
