// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "RigManagerView.h"

#include "IGraphics.h"
#include "../IrConvolver.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <map>
#include <sstream>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

namespace {
const IColor kBack(250, 18, 19, 21), kHead(255, 30, 32, 36), kRowAlt(255, 24, 25, 28), kLine(255, 52, 55, 61),
    kText(255, 214, 218, 224), kDim(255, 132, 138, 148), kAccent(255, 255, 165, 0), kSel(255, 46, 52, 62),
    kCur(255, 70, 52, 18);
constexpr float kHeadH = 44, kChipH = 30, kColH = 24, kRowH = 22, kPad = 12, kTreeW = 230, kTreeRowH = 24, kAddH = 30, kStarW = 24;

// columns: label, share of the width, sort key (RackEngine sort code / 2), and for the extra ones the file string id they show
// (key = 10 + that id; RackEngine::BrowseList sorts by it). The first five are the long-standing ones; the rest are what the
// Kemper Rig Manager's column menu offers that the rig file stores (Quality, Liquid Amp Model, My Rating are not in the file;
// Instrument is a number, not a string -- not offered yet).
struct Col { const char* label; float w; int key; int str; };
const Col kCols[] = {{"Name", 0.33f, 0, -1}, {"Author", 0.17f, 1, -1}, {"Amp / Cabinet", 0.30f, 3, -1}, {"Gain", 0.07f, 4, -1},
                     {"Date", 0.13f, 2, -1},
                     {"Amp Manufacturer", 0.16f, 10 + 0x15, 0x15}, {"Amp Model", 0.16f, 10 + 0x18, 0x18}, {"Model Year", 0.09f, 10 + 0x1B, 0x1B},
                     {"Amp Location", 0.14f, 10 + 0x14, 0x14}, {"Channel", 0.10f, 10 + 0x19, 0x19}, {"Pickup", 0.10f, 10 + 0x1A, 0x1A},
                     {"Artist", 0.14f, 10 + 0x17, 0x17}, {"Cab Manufacturer", 0.16f, 10 + 0x25, 0x25}, {"Cab Model", 0.16f, 10 + 0x2A, 0x2A},
                     {"Cab Location", 0.14f, 10 + 0x24, 0x24}, {"Speaker Manufacturer", 0.16f, 10 + 0x2C, 0x2C},
                     {"Speaker Model", 0.16f, 10 + 0x2D, 0x2D}, {"Configuration", 0.12f, 10 + 0x29, 0x29}, {"Mic Model", 0.14f, 10 + 0x26, 0x26},
                     {"Mic Position", 0.14f, 10 + 0x28, 0x28}, {"Comment", 0.22f, 10 + 4, 4}};
constexpr int kNumCols = (int)(sizeof(kCols) / sizeof(kCols[0]));
constexpr int kDefaultCols = 5;   // the first five show until the user chooses
// the impulse-response list: label, share
struct IrCol { const char* label; float w; };
const IrCol kIrCols[] = {{"Name", 0.55f}, {"Length", 0.15f}, {"Rate", 0.15f}, {"Channels", 0.15f}};

std::string lower(std::string s) {
  for (auto& c : s) c = (char)tolower((unsigned char)c);
  return s;
}
std::string baseName(const std::string& p) {
  const size_t s = p.find_last_of("\\/");
  return s == std::string::npos ? p : p.substr(s + 1);
}

std::string timeText(const WavInfo& w) {
  if (!w.ok || w.sampleRate <= 0) return "?";
  const double sec = (double)w.frames / (double)w.sampleRate;
  char b[32];
  if (sec < 1.0) snprintf(b, sizeof b, "%d ms", (int)std::lround(sec * 1000.0));
  else snprintf(b, sizeof b, "%.2f s", sec);
  return b;
}
}  // namespace

RigManagerView::RigManagerView(const IRECT& bounds, RackEngine& engine, std::function<void()> onClose,
                               std::function<std::string()> getLocations, std::function<void(const std::string&)> setLocations)
    : IControl(bounds), m_getLocations(std::move(getLocations)), m_setLocations(std::move(setLocations)),
      m_engine(engine), m_onClose(std::move(onClose)) {
  mIgnoreMouse = false;
}

IRECT RigManagerView::closeRect() const { return IRECT(mRECT.R - kPad - 26, mRECT.T + 9, mRECT.R - kPad, mRECT.T + 35); }
IRECT RigManagerView::importRect() const { const IRECT s = searchRect(); return IRECT(s.L - 12 - 128, s.T, s.L - 12, s.B); }
IRECT RigManagerView::searchRect() const { return IRECT(mRECT.R - kPad - 26 - 12 - 240, mRECT.T + 9, mRECT.R - kPad - 26 - 12, mRECT.T + 35); }
IRECT RigManagerView::listRect() const {
  return IRECT(mRECT.L + kTreeW + kPad, mRECT.T + kHeadH + kChipH + kColH, mRECT.R - kPad, mRECT.B - kPad);
}
IRECT RigManagerView::treeRect() const { return IRECT(mRECT.L, mRECT.T + kHeadH, mRECT.L + kTreeW, mRECT.B - kAddH); }
IRECT RigManagerView::addRect() const { return IRECT(mRECT.L + 8, mRECT.B - kAddH + 3, mRECT.L + kTreeW / 2 - 3, mRECT.B - 4); }
IRECT RigManagerView::addIrRect() const { return IRECT(mRECT.L + kTreeW / 2 + 3, mRECT.B - kAddH + 3, mRECT.L + kTreeW - 8, mRECT.B - 4); }
IRECT RigManagerView::clearIrRect() const { return IRECT(mRECT.L + kTreeW + kPad, mRECT.T + kHeadH + 4, mRECT.L + kTreeW + kPad + 150, mRECT.T + kHeadH + kChipH - 4); }
int RigManagerView::treeRows() const { return std::max(1, (int)(treeRect().H() / kTreeRowH)); }

namespace {
// parent folder, '/' or '\\' separated
bool isUnder(const std::string& p, const std::string& root) {
  return p.size() > root.size() && p.compare(0, root.size(), root) == 0 && (p[root.size()] == '/' || p[root.size()] == '\\');
}
}  // namespace

void RigManagerView::rebuildTree() {
  std::vector<LibraryLocation> locs;
  const std::string& fw = m_engine.Settings().fwDir;
  if (!fw.empty()) locs.push_back({"Factory Rigs", fw + "/Rigs", true, false});
  const std::vector<std::string> added = SplitLocations(m_getLocations ? m_getLocations() : std::string());
  for (const auto& a : added) locs.push_back({"", a, false, true});
  // the folder the current rig sits in, when it is in none of the above: still reachable, not removable
  const std::string cur = m_engine.BrowseFolder();
  if (!cur.empty()) {
    bool known = false;
    for (const auto& l : locs) if (cur == l.path || isUnder(cur, l.path)) known = true;
    if (!known) locs.push_back({"Current Folder", cur, false, false});
  }
  m_tree = ScanLibrary(locs);
  // the impulse-response section: a heading row (empty path), then each added IR folder with its folders
  {
    LibraryNode head;
    head.label = "IMPULSE RESPONSES";
    head.ir = true;
    m_tree.push_back(head);
    std::vector<LibraryLocation> irl;
    for (const auto& a : SplitLocations(m_host.getIrLocations ? m_host.getIrLocations() : std::string())) {
      LibraryLocation l;
      l.path = a;
      l.removable = true;
      l.ir = true;
      irl.push_back(l);
    }
    for (auto& n : ScanLibrary(irl)) m_tree.push_back(std::move(n));
  }
  m_treeScroll = std::max(0, std::min(m_treeScroll, std::max(0, (int)m_tree.size() - treeRows())));
}

void RigManagerView::selectFolder(const std::string& dir) {
  m_irMode = false;
  m_treeFolder = dir;
  m_engine.SetBrowseFolder(dir);
  m_scroll = 0;
  m_sel = -1;
  refresh();
  const auto it = std::find(m_rows.begin(), m_rows.end(), m_engine.Settings().rigPath);
  if (it != m_rows.end()) m_sel = (int)(it - m_rows.begin());
  SetDirty(false);
}

void RigManagerView::addFolder() {
  WDL_String dir;
  GetUI()->PromptForDirectory(dir);
  if (dir.GetLength() == 0) return;   // cancelled
  std::vector<std::string> list = SplitLocations(m_getLocations ? m_getLocations() : std::string());
  if (!AddLocation(list, dir.Get())) { m_note = "that folder is already in the library"; SetDirty(false); return; }
  if (m_setLocations) m_setLocations(JoinLocations(list));
  m_note = "added " + LocationLabel(dir.Get());
  rebuildTree();
  selectFolder(list.back());
}
void RigManagerView::addIrFolder() {
  WDL_String dir;
  GetUI()->PromptForDirectory(dir);
  if (dir.GetLength() == 0) return;   // cancelled
  std::vector<std::string> list = SplitLocations(m_host.getIrLocations ? m_host.getIrLocations() : std::string());
  if (!AddLocation(list, dir.Get())) { m_note = "that folder is already in the library"; SetDirty(false); return; }
  if (m_host.setIrLocations) m_host.setIrLocations(JoinLocations(list));
  m_note = "added IR folder " + LocationLabel(dir.Get());
  rebuildTree();
  selectIrFolder(list.back());
}

void RigManagerView::selectIrFolder(const std::string& dir) {
  m_irMode = true;
  m_irFolder = dir;
  m_scroll = 0;
  m_sel = -1;
  refreshIr();
  SetDirty(false);
}

void RigManagerView::refreshIr() {
  m_irRows = ListIrFiles(m_irFolder);
  if (!m_search.empty()) {
    const std::string q = lower(m_search);
    m_irRows.erase(std::remove_if(m_irRows.begin(), m_irRows.end(), [&](const std::string& p) { return lower(baseName(p)).find(q) == std::string::npos; }),
                   m_irRows.end());
  }
  m_scroll = std::max(0, std::min(m_scroll, (int)m_irRows.size() - visibleRows()));
  if (m_sel >= (int)m_irRows.size()) m_sel = (int)m_irRows.size() - 1;
}

void RigManagerView::loadIrRow(int row) {
  if (row < 0 || row >= (int)m_irRows.size() || !m_host.loadIr) return;
  m_sel = row;
  const std::string err = m_host.loadIr(m_irRows[(size_t)row]);
  m_note = err.empty() ? "cabinet: " + baseName(m_irRows[(size_t)row]) + " (Kemper cabinet off)" : "not loaded: " + err;
  SetDirty(false);
}

void RigManagerView::clearIr() {
  if (m_host.loadIr) m_host.loadIr("");
  m_note = "Kemper cabinet";
  SetDirty(false);
}

bool RigManagerView::useCabinetFrom(const std::string& rigPath) {
  const bool ok = m_engine.UseRigPart(rigPath, false);
  if (ok && m_host.activeIr && !m_host.activeIr().empty()) clearIr();   // the rig's cabinet is a Kemper one: it replaces the IR
  return ok;
}

int RigManagerView::visibleRows() const { return std::max(1, (int)(listRect().H() / kRowH)); }

void RigManagerView::Open() {
  rebuildTree();
  // first opening: show the folder the rig browser is on (the current rig's), else the factory rigs
  if (m_treeFolder.empty()) {
    m_treeFolder = m_engine.BrowseFolder();
    if (m_treeFolder.empty() && !m_tree.empty()) { m_treeFolder = m_tree[0].path; m_engine.SetBrowseFolder(m_treeFolder); }
  }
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
  for (auto it = m_marked.begin(); it != m_marked.end();)   // a mark on a rig that left the list (filter, move, trash) goes
    it = std::find(m_rows.begin(), m_rows.end(), *it) == m_rows.end() ? m_marked.erase(it) : std::next(it);
}

void RigManagerView::ensureVisible(int row) {
  const int n = visibleRows();
  if (row < m_scroll) m_scroll = row;
  if (row >= m_scroll + n) m_scroll = row - n + 1;
  m_scroll = std::max(0, std::min(m_scroll, std::max(0, (int)shownRows().size() - n)));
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
  const std::string folderPath = m_irMode ? m_irFolder : m_engine.BrowseFolder();
  const std::string folder = folderPath.empty() ? std::string("(no rig folder -- add one with Add Folder...)") : folderPath;
  g.DrawText(dim, (folder + "   " + std::to_string(shownRows().size()) + (m_irMode ? " impulse responses" : " rigs") + (m_note.empty() ? "" : "   |   " + m_note)).c_str(),
             IRECT(head.L + 130, head.T, importRect().L - 10, head.B));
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

  // library tree (left pane): locations in bold, folders indented, rig counts on the right
  {
    const IRECT tr = treeRect();
    g.FillRect(IColor(255, 16, 17, 19), tr);
    g.DrawLine(kLine, tr.R, tr.T, tr.R, mRECT.B);
    const int tn = treeRows();
    for (int i = 0; i < tn && m_treeScroll + i < (int)m_tree.size(); ++i) {
      const LibraryNode& nd = m_tree[(size_t)(m_treeScroll + i)];
      const IRECT rr(tr.L, tr.T + i * kTreeRowH, tr.R, tr.T + (i + 1) * kTreeRowH);
      if (nd.path.empty()) {   // the IMPULSE RESPONSES heading
        g.FillRect(IColor(255, 22, 23, 26), rr);
        g.DrawText(IText(11.f, kAccent, "Roboto-Regular", EAlign::Near, EVAlign::Middle), nd.label.c_str(), IRECT(rr.L + 12, rr.T, rr.R - 8, rr.B));
        continue;
      }
      const bool on = nd.ir ? (m_irMode && nd.path == m_irFolder) : (!m_irMode && nd.path == m_engine.BrowseFolder());
      if (on) { g.FillRect(kSel, rr); g.FillRect(kAccent, IRECT(rr.L, rr.T, rr.L + 3, rr.B)); }
      const float ind = 12.f + 14.f * (float)nd.depth;
      g.DrawText(IText(nd.location ? 13.f : 12.f, nd.location || on ? kText : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
                 ((nd.location ? "" : "\xE2\x96\xB8 ") + nd.label).c_str(), IRECT(rr.L + ind, rr.T, rr.R - 44, rr.B));
      g.DrawText(IText(11.f, kDim, "Roboto-Regular", EAlign::Far, EVAlign::Middle), std::to_string(nd.rigs).c_str(),
                 IRECT(rr.L, rr.T, rr.R - 10, rr.B));
    }
    if (m_tree.empty())
      g.DrawText(IText(12.f, kDim, "Roboto-Regular", EAlign::Center, EVAlign::Middle),
                 "Import kaos.bin for the factory rigs,\nor add a folder below", tr.GetPadded(-10.f));
    const IRECT ar = addRect();
    g.FillRoundRect(IColor(255, 44, 47, 53), ar, 4.f);
    g.DrawRoundRect(kLine, ar, 4.f);
    g.DrawText(centre, "Add Folder...", ar);
    const IRECT air = addIrRect();
    g.FillRoundRect(IColor(255, 44, 47, 53), air, 4.f);
    g.DrawRoundRect(kLine, air, 4.f);
    g.DrawText(centre, "Add IR Folder...", air);
  }

  // filter chips (the firmware's filter list, those this browser can evaluate); in the IR view: the Kemper-cabinet button
  float x = mRECT.L + kTreeW + kPad;
  const float cy = mRECT.T + kHeadH + 4;
  if (m_irMode) {
    const std::string active = m_host.activeIr ? m_host.activeIr() : std::string();
    const IRECT cb = clearIrRect();
    g.FillRoundRect(active.empty() ? kAccent : IColor(255, 40, 43, 49), cb, 11.f);
    g.DrawText(active.empty() ? IText(12.f, IColor(255, 20, 20, 20), "Roboto-Regular", EAlign::Center, EVAlign::Middle) : centre, "Kemper Cabinet", cb);
    g.DrawText(IText(12.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               active.empty() ? "Click an impulse response to use it as the cabinet"
                              : ("Cabinet: " + baseName(active)).c_str(),
               IRECT(cb.R + 12, cb.T, mRECT.R - kPad, cb.B));
  } else if (const auto* l = fw.listEntries("FilterList"))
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
  if (const auto* l = m_irMode ? nullptr : fw.listEntries("SortList"))
    for (const auto& e : *l)
      if (e.first == m_engine.RigSort())
        g.DrawText(IText(12.f, kDim, "Roboto-Regular", EAlign::Far, EVAlign::Middle), e.second.c_str(),
                   IRECT(x, cy, mRECT.R - kPad, cy + kChipH - 8));

  // column headers
  const IRECT lr = listRect();
  const float hy = lr.T - kColH;
  g.FillRect(kHead, IRECT(lr.L, hy, lr.R, lr.T));
  const std::vector<int> vis = visibleCols();
  float shareSum = 0;
  for (int ci : vis) shareSum += kCols[ci].w;
  const float colsW = lr.W() - kStarW;
  const int n = visibleRows();
  if (m_irMode) {
    float cx2 = lr.L;
    for (const auto& c : kIrCols) {
      const IRECT hr(cx2, hy, cx2 + lr.W() * c.w, lr.T);
      g.DrawText(IText(12.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle), c.label, hr.GetHPadded(-6.f));
      cx2 = hr.R;
    }
    const std::string active = m_host.activeIr ? m_host.activeIr() : std::string();
    for (int i = 0; i < n && m_scroll + i < (int)m_irRows.size(); ++i) {
      const int row = m_scroll + i;
      const std::string& path = m_irRows[(size_t)row];
      const IRECT rr(lr.L, lr.T + i * kRowH, lr.R, lr.T + (i + 1) * kRowH);
      const bool isAct = path == active;
      g.FillRect(isAct ? kCur : row == m_sel ? kSel : (row % 2 ? kRowAlt : kBack), rr);
      if (isAct) g.FillRect(kAccent, IRECT(rr.L, rr.T, rr.L + 3, rr.B));
      auto it = m_irInfo.find(path);
      if (it == m_irInfo.end()) it = m_irInfo.emplace(path, ReadWavInfo(path)).first;
      const WavInfo& wi = it->second;
      const std::string cells[] = {baseName(path), timeText(wi), wi.ok ? std::to_string(wi.sampleRate) + " Hz" : std::string("?"),
                                   wi.ok ? (wi.channels == 1 ? std::string("mono") : wi.channels == 2 ? std::string("stereo") : std::to_string(wi.channels)) : std::string("?")};
      float c0 = lr.L;
      for (size_t k = 0; k < 4; ++k) {
        const IRECT cell(c0, rr.T, c0 + lr.W() * kIrCols[k].w, rr.B);
        g.PathClipRegion(cell);
        g.DrawText(k == 0 ? txt : IText(12.f, isAct ? kText : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle), cells[k].c_str(), cell.GetHPadded(-6.f));
        g.PathClipRegion();
        c0 = cell.R;
      }
    }
    if (m_irRows.empty())
      g.DrawText(IText(14.f, kDim, "Roboto-Regular", EAlign::Center, EVAlign::Middle),
                 m_search.empty() ? "No .wav files in this folder" : "No impulse responses match the search", lr);
  } else {
  float cx = lr.L + kStarW;   // the star column sits in front of Name
  for (int ci : vis) {
    const Col& c = kCols[ci];
    const IRECT hr(cx, hy, cx + colsW * c.w / shareSum, lr.T);
    std::string label = c.label;
    if (m_engine.RigSort() / 2 == c.key) label += m_engine.RigSort() % 2 ? "  \xE2\x96\xB2" : "  \xE2\x96\xBC";   // up / down triangle
    g.PathClipRegion(hr);
    g.DrawText(IText(12.f, m_engine.RigSort() / 2 == c.key ? kAccent : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               label.c_str(), hr.GetHPadded(-6.f));
    g.PathClipRegion();
    m_hits.push_back({hr, 1, c.key});
    cx = hr.R;
  }

  // rows
  for (int i = 0; i < n && m_scroll + i < (int)m_rows.size(); ++i) {
    const int row = m_scroll + i;
    const std::string& path = m_rows[(size_t)row];
    const auto& r = m_engine.Info(path);
    const IRECT rr(lr.L, lr.T + i * kRowH, lr.R, lr.T + (i + 1) * kRowH);
    const bool isCur = path == cur, isPending = path == m_engine.PendingRig();
    const bool marked = m_marked.count(path) != 0;
    g.FillRect(isCur ? kCur : (row == m_sel || marked) ? kSel : (row % 2 ? kRowAlt : kBack), rr);
    if (marked) g.FillRect(IColor(255, 120, 86, 20), IRECT(rr.L, rr.T, rr.L + 3, rr.B));
    if (isCur) g.FillRect(kAccent, IRECT(rr.L, rr.T, rr.L + 3, rr.B));
    std::string gain;
    if (r.gain >= 0) gain = fw.formatValue("Stack/Amp/Gain", r.gain);
    std::string name = r.name;
    if (isPending || (isCur && m_engine.GetStatus() == RackEngine::kWarming)) name += "   (loading)";
    // star column (click to toggle): bright = favourite, dim = not; the name starts after it
    const bool fav = m_engine.IsFavourite(path);
    g.DrawText(IText(14.f, fav ? kAccent : IColor(255, 70, 74, 82), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               "\xE2\x98\x85", IRECT(rr.L, rr.T, rr.L + kStarW, rr.B));
    float c0 = lr.L + kStarW;
    for (int ci : vis) {
      const Col& c = kCols[ci];
      std::string text;
      if (c.str >= 0) { const auto it = r.str.find(c.str); if (it != r.str.end()) text = it->second; }
      else if (c.key == 0) text = name;
      else if (c.key == 1) text = r.author;
      else if (c.key == 3) text = r.amp == "/" ? std::string() : r.amp;
      else if (c.key == 4) text = gain;
      else text = r.date;
      const IRECT cell(c0, rr.T, c0 + colsW * c.w / shareSum, rr.B);
      g.PathClipRegion(cell);
      g.DrawText(c.key == 0 ? txt : IText(12.f, isCur ? kText : kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
                 text.c_str(), cell.GetHPadded(-6.f));
      g.PathClipRegion();
      c0 = cell.R;
    }
  }
  }
  if (!m_irMode && m_rows.empty())
    g.DrawText(IText(14.f, kDim, "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               m_search.empty() ? "No rigs in this view" : "No rigs match the search", lr);
  // scroll bar
  if ((int)shownRows().size() > n) {
    const float frac = (float)n / (float)shownRows().size(), pos = (float)m_scroll / (float)shownRows().size();
    g.FillRoundRect(IColor(255, 70, 74, 82), IRECT(lr.R - 4, lr.T + pos * lr.H(), lr.R, lr.T + (pos + frac) * lr.H()), 2.f);
  }
  // while dragging: the folder under the cursor, the two drop tiles over the chips, and a label that follows the cursor
  if (m_dragging) {
    const int ti = m_dragIr ? -1 : treeRowAt(m_curX, m_curY);
    if (ti >= 0 && !m_tree[(size_t)ti].path.empty() && !m_tree[(size_t)ti].ir) {
      const IRECT rr(treeRect().L, treeRect().T + (ti - m_treeScroll) * kTreeRowH, treeRect().R, treeRect().T + (ti - m_treeScroll + 1) * kTreeRowH);
      g.DrawRect(kAccent, rr, nullptr, 2.f);
    }
    for (int k = m_dragIr ? 1 : 0; k < 2; ++k) {
      const IRECT t = k == 0 ? ampTile() : cabTile();
      const bool over = t.Contains(m_curX, m_curY);
      g.FillRoundRect(over ? kAccent : IColor(255, 52, 56, 64), t, 6.f);
      g.DrawText(IText(13.f, over ? IColor(255, 20, 20, 20) : kText, "Roboto-Regular", EAlign::Center, EVAlign::Middle),
                 k == 0 ? "Drop here: use its AMP" : m_dragIr ? "Drop here: use as CABINET" : "Drop here: use its CABINET", t);
    }
    const std::string what = m_dragIr ? baseName(m_dragPaths[0]) : m_dragPaths.size() == 1 ? m_engine.Info(m_dragPaths[0]).name : std::to_string(m_dragPaths.size()) + " rigs";
    IRECT m;
    g.MeasureText(txt, what.c_str(), m);
    const IRECT lab(m_curX + 12, m_curY + 4, m_curX + 12 + m.W() + 16, m_curY + 26);
    g.FillRoundRect(IColor(235, 40, 43, 49), lab, 5.f);
    g.DrawRoundRect(kAccent, lab, 5.f);
    g.DrawText(txt, what.c_str(), lab.GetHPadded(-8.f));
  }
  // the Edit Info panel (modal)
  if (m_editing) {
    g.FillRect(IColor(170, 0, 0, 0), mRECT);
    const IRECT bx = editBox();
    g.FillRoundRect(kHead, bx, 8.f);
    g.DrawRoundRect(kLine, bx, 8.f);
    g.DrawText(title, "Edit Info", IRECT(bx.L + 16, bx.T + 6, bx.R - 16, bx.T + 36));
    static const char* const kLabels[3] = {"Name", "Author", "Comment"};
    for (int i = 0; i < 3; ++i) {
      const IRECT f = editField(i);
      g.DrawText(dim, kLabels[i], IRECT(bx.L + 16, f.T, bx.L + 100, f.B));
      g.FillRoundRect(IColor(255, 12, 13, 15), f, 4.f);
      g.DrawRoundRect(kLine, f, 4.f);
      g.DrawText(txt, m_ef[i].c_str(), f.GetPadded(-8.f));
    }
    g.DrawText(IText(11.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               "Click a field to type. The old file goes to the Trash folder.", IRECT(bx.L + 16, bx.B - 78, bx.R - 16, bx.B - 56));
    for (int s = 0; s < 2; ++s) {
      const IRECT b = editButton(s == 0);
      g.FillRoundRect(s == 0 ? kAccent : IColor(255, 44, 47, 53), b, 4.f);
      g.DrawText(s == 0 ? IText(12.f, IColor(255, 20, 20, 20), "Roboto-Regular", EAlign::Center, EVAlign::Middle) : centre,
                 s == 0 ? "Save" : "Cancel", b);
    }
  }
  g.DrawRect(kLine, mRECT);
}

IRECT RigManagerView::rowRect(int row) const {
  const IRECT lr = listRect();
  return IRECT(lr.L, lr.T + (row - m_scroll) * kRowH, lr.R, lr.T + (row - m_scroll + 1) * kRowH);
}
IRECT RigManagerView::ampTile() const {
  const float x0 = mRECT.L + kTreeW + kPad, x1 = mRECT.R - kPad, mid = (x0 + x1) * 0.5f, y0 = mRECT.T + kHeadH + 2;
  return IRECT(x0, y0, mid - 4, y0 + kChipH - 4);
}
IRECT RigManagerView::cabTile() const {
  const float x0 = mRECT.L + kTreeW + kPad, x1 = mRECT.R - kPad, mid = (x0 + x1) * 0.5f, y0 = mRECT.T + kHeadH + 2;
  return IRECT(mid + 4, y0, x1, y0 + kChipH - 4);
}
IRECT RigManagerView::editBox() const {
  const float w = 520, h = 250;
  return IRECT(mRECT.MW() - w / 2, mRECT.MH() - h / 2, mRECT.MW() + w / 2, mRECT.MH() + h / 2);
}
IRECT RigManagerView::editField(int i) const {
  const IRECT bx = editBox();
  return IRECT(bx.L + 100, bx.T + 48 + i * 40, bx.R - 16, bx.T + 48 + i * 40 + 30);
}
IRECT RigManagerView::editButton(bool save) const {
  const IRECT bx = editBox();
  return save ? IRECT(bx.R - 16 - 200, bx.B - 46, bx.R - 16 - 104, bx.B - 14) : IRECT(bx.R - 16 - 92, bx.B - 46, bx.R - 16, bx.B - 14);
}
int RigManagerView::treeRowAt(float x, float y) const {
  if (!treeRect().Contains(x, y)) return -1;
  const int i = m_treeScroll + (int)((y - treeRect().T) / kTreeRowH);
  return i >= 0 && i < (int)m_tree.size() ? i : -1;
}

void RigManagerView::OnMouseDown(float x, float y, const IMouseMod& mod) {
  m_curX = x; m_curY = y;
  if (m_editing) {   // modal: only the panel answers
    for (int i = 0; i < 3; ++i)
      if (editField(i).Contains(x, y)) { GetUI()->CreateTextEntry(*this, IText(13.f, COLOR_BLACK, "Roboto-Regular", EAlign::Near), editField(i), m_ef[i].c_str(), i + 1); return; }
    if (editButton(true).Contains(x, y)) saveEdit();
    else if (editButton(false).Contains(x, y) || !editBox().Contains(x, y)) { m_editing = false; SetDirty(false); }
    return;
  }
  if (closeRect().Contains(x, y)) { Hide(true); if (m_onClose) m_onClose(); return; }
  if (importRect().Contains(x, y)) { importFolder(); return; }
  if (searchRect().Contains(x, y)) {
    GetUI()->CreateTextEntry(*this, IText(13.f, COLOR_BLACK, "Roboto-Regular", EAlign::Near), searchRect(), m_search.c_str());
    return;
  }
  if (addRect().Contains(x, y)) { addFolder(); return; }
  if (addIrRect().Contains(x, y)) { addIrFolder(); return; }
  if (treeRect().Contains(x, y)) {
    const int i = treeRowAt(x, y);
    if (i < 0) return;
    const LibraryNode& nd = m_tree[(size_t)i];
    if (nd.path.empty()) return;   // the IMPULSE RESPONSES heading
    if (mod.R) { showFolderMenu(nd, x, y); return; }
    if (nd.ir) selectIrFolder(nd.path); else selectFolder(nd.path);
    return;
  }
  if (m_irMode && clearIrRect().Contains(x, y)) { clearIr(); return; }
  for (const auto& h : m_hits)
    if (h.r.Contains(x, y)) {
      if (h.kind == 1 && mod.R) { showColumnMenu(x, y); return; }   // right-click on a header: which columns to show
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
  if (m_irMode && lr.Contains(x, y)) {   // impulse responses: a click loads on release, a drag goes to the CABINET tile
    const int row = m_scroll + (int)((y - lr.T) / kRowH);
    if (row < 0 || row >= (int)m_irRows.size() || mod.R) return;
    m_sel = m_anchor = row;
    m_pressRow = row;
    m_pressX = x; m_pressY = y;
    SetDirty(false);
    return;
  }
  if (!m_irMode && mod.R && !lr.Contains(x, y) && y > lr.T - kColH && y <= lr.T && x >= lr.L && x <= lr.R) { showColumnMenu(x, y); return; }
  if (lr.Contains(x, y)) {
    const int row = m_scroll + (int)((y - lr.T) / kRowH);
    if (row < 0 || row >= (int)m_rows.size()) return;
    if (!mod.R && x < lr.L + kStarW) {   // the star: toggle the favourite, don't load the rig
      m_engine.ToggleFavourite(m_rows[(size_t)row]);
      refresh();   // a Favourites filter drops / adds rows
      SetDirty(false);
      return;
    }
    const std::string& path = m_rows[(size_t)row];
    if (mod.R) {   // the menu acts on the marks when the rig is one of them, else on this rig alone
      if (!m_marked.count(path)) { m_marked.clear(); m_marked.insert(path); m_sel = m_anchor = row; }
      showRigMenu(row, x, y);
      SetDirty(false);
      return;
    }
    if (mod.C) {   // Cmd / Ctrl: add or take out one mark
      if (!m_marked.erase(path)) m_marked.insert(path);
      m_sel = m_anchor = row;
    } else if (mod.S && m_anchor >= 0) {   // Shift: the range from the last mark
      m_marked.clear();
      for (int k = std::min(m_anchor, row); k <= std::max(m_anchor, row) && k < (int)m_rows.size(); ++k) m_marked.insert(m_rows[(size_t)k]);
      m_sel = row;
    } else {   // plain: this rig alone; it loads on release unless it was dragged
      if (!m_marked.count(path)) m_marked.clear();
      m_anchor = m_sel = row;
      m_pressRow = row;
      m_pressX = x; m_pressY = y;
    }
    SetDirty(false);
  }
}

void RigManagerView::OnMouseDrag(float x, float y, float dX, float dY, const IMouseMod& mod) {
  m_curX = x; m_curY = y;
  if (m_pressRow < 0 || m_pressRow >= (int)shownRows().size()) return;
  if (!m_dragging && std::fabs(x - m_pressX) + std::fabs(y - m_pressY) > 8.f) {
    m_dragging = true;
    m_dragIr = m_irMode;
    const std::string& p = shownRows()[(size_t)m_pressRow];
    m_dragPaths.clear();
    if (!m_irMode && m_marked.count(p)) m_dragPaths.assign(m_marked.begin(), m_marked.end());
    else m_dragPaths.push_back(p);
  }
  if (m_dragging) SetDirty(false);
}

void RigManagerView::OnMouseUp(float x, float y, const IMouseMod& mod) {
  m_curX = x; m_curY = y;
  const int row = m_pressRow;
  const bool dragged = m_dragging;
  m_pressRow = -1;
  m_dragging = false;
  if (dragged) {
    const std::vector<std::string> paths = m_dragPaths;
    m_dragPaths.clear();
    if (paths.empty()) { SetDirty(false); return; }
    if (m_dragIr) {   // an impulse response: only the CABINET tile takes it
      m_dragIr = false;
      if (cabTile().Contains(x, y) && m_host.loadIr) {
        const std::string err = m_host.loadIr(paths[0]);
        m_note = err.empty() ? "cabinet: " + baseName(paths[0]) + " (Kemper cabinet off)" : "not loaded: " + err;
      }
      SetDirty(false);
      return;
    }
    if (ampTile().Contains(x, y)) {
      if (m_engine.UseRigPart(paths[0], true)) m_note = "amp from " + m_engine.Info(paths[0]).name;
    } else if (cabTile().Contains(x, y)) {
      if (useCabinetFrom(paths[0])) m_note = "cabinet from " + m_engine.Info(paths[0]).name;
    } else if (const int ti = treeRowAt(x, y); ti >= 0) {
      // a folder: move; copy with Alt, and always copy out of the factory rigs (they come from the user's update file)
      const std::string factory = m_engine.Settings().fwDir + "/Rigs";
      const bool fromFactory = !m_engine.Settings().fwDir.empty() && isUnder(paths[0], factory);
      copyOrMove(paths, m_tree[(size_t)ti].path, !(mod.A || fromFactory));
      return;
    }
    SetDirty(false);
    return;
  }
  if (m_irMode) { if (row >= 0 && row < (int)m_irRows.size() && !mod.R) loadIrRow(row); return; }
  if (row >= 0 && row < (int)m_rows.size() && !mod.R && !mod.C && !mod.S) load(row);   // a plain click
}

std::vector<std::string> RigManagerView::targetsFor(int row) const {
  if (row >= 0 && row < (int)m_rows.size() && m_marked.count(m_rows[(size_t)row]) && m_marked.size() > 1)
    return std::vector<std::string>(m_marked.begin(), m_marked.end());
  if (row >= 0 && row < (int)m_rows.size()) return {m_rows[(size_t)row]};
  return {};
}

// ---- menus ----------------------------------------------------------------------------------------------------------

namespace {
enum MenuTag { kUseAmp = 1, kUseCab, kEdit, kRename, kFavourite, kDuplicate, kCopyTo, kMoveTo, kTrash, kNewFolder, kRemoveLocation };
}

void RigManagerView::showRigMenu(int row, float x, float y) {
  m_menuPaths = targetsFor(row);
  m_menuRow = row;
  if (m_menuPaths.empty()) return;
  const bool one = m_menuPaths.size() == 1;
  const bool loaded = !m_engine.Settings().rigPath.empty();
  bool allFav = true;
  for (const auto& p : m_menuPaths) allFav = allFav && m_engine.IsFavourite(p);
  const std::string n = one ? std::string() : " (" + std::to_string(m_menuPaths.size()) + " rigs)";
  auto add = [&](const std::string& label, int tag, bool on = true) {
    m_menu.AddItem(new IPopupMenu::Item(label.c_str(), on ? IPopupMenu::Item::kNoFlags : IPopupMenu::Item::kDisabled, tag));
  };
  m_menu.Clear();
  add("Use as Amp", kUseAmp, one && loaded);
  add("Use as Cabinet", kUseCab, one && loaded);
  m_menu.AddSeparator();
  add("Edit Info...", kEdit, one);
  add("Rename...", kRename, one);
  add(allFav ? "Remove from Favourites" : "Add to Favourites", kFavourite);
  m_menu.AddSeparator();
  add("Duplicate" + n, kDuplicate);
  add("Copy to Folder..." + n, kCopyTo);
  add("Move to Folder..." + n, kMoveTo);
  m_menu.AddSeparator();
  add("Move to Trash" + n, kTrash);
  m_menu.SetFunction([this](IPopupMenu* menu) {
    const IPopupMenu::Item* it = menu->GetChosenItem();
    if (it) runRigMenu(it->GetTag());
  });
  GetUI()->CreatePopupMenu(*this, m_menu, x, y);
}

void RigManagerView::runRigMenu(int tag) {
  if (m_menuPaths.empty()) return;
  const std::string first = m_menuPaths[0];
  switch (tag) {
    case kUseAmp:
    case kUseCab:
      if (tag == kUseAmp ? m_engine.UseRigPart(first, true) : useCabinetFrom(first)) m_note = std::string(tag == kUseAmp ? "amp" : "cabinet") + " from " + m_engine.Info(first).name;
      SetDirty(false);
      break;
    case kEdit: startEdit(first); break;
    case kRename: {
      m_entryPath = first;
      const int row = std::find(m_rows.begin(), m_rows.end(), first) - m_rows.begin();
      const IRECT rr = row >= m_scroll && row < m_scroll + visibleRows() ? rowRect(row) : listRect();
      GetUI()->CreateTextEntry(*this, IText(13.f, COLOR_BLACK, "Roboto-Regular", EAlign::Near), rr, m_engine.Info(first).name.c_str(), 10);
      break;
    }
    case kFavourite: {
      bool allFav = true;
      for (const auto& p : m_menuPaths) allFav = allFav && m_engine.IsFavourite(p);
      for (const auto& p : m_menuPaths) if (m_engine.IsFavourite(p) == allFav) m_engine.ToggleFavourite(p);
      refresh();
      SetDirty(false);
      break;
    }
    case kDuplicate: {
      int ok = 0;
      for (const auto& p : m_menuPaths) {
        const size_t sep = p.find_last_of("\\/");
        if (m_engine.CopyRigFile(p, sep == std::string::npos ? std::string(".") : p.substr(0, sep), false).ok) ++ok;
      }
      fileOpDone(std::to_string(ok) + " duplicated");
      break;
    }
    case kCopyTo: copyOrMoveTo(false); break;
    case kMoveTo: copyOrMoveTo(true); break;
    case kTrash: trash(m_menuPaths); break;
    default: break;
  }
}

void RigManagerView::showFolderMenu(const LibraryNode& nd, float x, float y) {
  m_menuNode = nd;
  m_menu.Clear();
  m_menu.AddItem(new IPopupMenu::Item("New Folder...", IPopupMenu::Item::kNoFlags, kNewFolder));
  if (nd.ir) m_menu.Clear();   // an IR folder: only the removal (an IR folder is not where rigs go)
  if (nd.location && nd.removable)
    m_menu.AddItem(new IPopupMenu::Item("Remove from Library (keeps the files)", IPopupMenu::Item::kNoFlags, kRemoveLocation));
  m_menu.SetFunction([this](IPopupMenu* menu) {
    const IPopupMenu::Item* it = menu->GetChosenItem();
    if (!it) return;
    const LibraryNode nd = m_menuNode;
    if (it->GetTag() == kNewFolder) {
      m_entryPath = nd.path;
      const int i = (int)(std::find_if(m_tree.begin(), m_tree.end(), [&](const LibraryNode& t) { return t.path == nd.path; }) - m_tree.begin());
      const IRECT rr = i >= m_treeScroll && i < m_treeScroll + treeRows()
                           ? IRECT(treeRect().L, treeRect().T + (i - m_treeScroll) * kTreeRowH, treeRect().R, treeRect().T + (i - m_treeScroll + 1) * kTreeRowH)
                           : treeRect();
      GetUI()->CreateTextEntry(*this, IText(13.f, COLOR_BLACK, "Roboto-Regular", EAlign::Near), rr, "New Folder", 11);
    } else if (it->GetTag() == kRemoveLocation) {   // takes an added folder out of the list; nothing on disk changes
      if (nd.ir) {
        std::vector<std::string> list = SplitLocations(m_host.getIrLocations ? m_host.getIrLocations() : std::string());
        if (RemoveLocation(list, nd.path) && m_host.setIrLocations) m_host.setIrLocations(JoinLocations(list));
        m_note = "removed " + nd.label + " from the library (nothing deleted)";
        const bool wasShown = m_irMode && m_irFolder.compare(0, nd.path.size(), nd.path) == 0;
        rebuildTree();
        if (wasShown && !m_tree.empty()) selectFolder(m_tree[0].path); else SetDirty(false);
        return;
      }
      std::vector<std::string> list = SplitLocations(m_getLocations ? m_getLocations() : std::string());
      if (RemoveLocation(list, nd.path) && m_setLocations) m_setLocations(JoinLocations(list));
      m_note = "removed " + nd.label + " from the library (nothing deleted)";
      const bool wasShown = m_engine.BrowseFolder() == nd.path || m_engine.BrowseFolder().compare(0, nd.path.size(), nd.path) == 0;
      rebuildTree();
      if (wasShown && !m_tree.empty()) selectFolder(m_tree[0].path); else SetDirty(false);
    }
  });
  GetUI()->CreatePopupMenu(*this, m_menu, x, y);
}

// ---- file operations -------------------------------------------------------------------------------------------------

void RigManagerView::fileOpDone(const std::string& note) {
  m_note = note;
  rebuildTree();
  refresh();
  SetDirty(false);
}

void RigManagerView::trash(const std::vector<std::string>& paths) {
  int ok = 0;
  std::string err;
  for (const auto& p : paths) {
    const auto r = m_engine.TrashRigFile(p);
    if (r.ok) ++ok; else err = r.error;
  }
  m_marked.clear();
  fileOpDone(std::to_string(ok) + (ok == 1 ? " rig" : " rigs") + " moved to Trash" + (err.empty() ? "" : " (" + err + ")"));
}

void RigManagerView::copyOrMove(const std::vector<std::string>& paths, const std::string& destDir, bool move) {
  int ok = 0;
  std::string err;
  for (const auto& p : paths) {
    const auto r = m_engine.CopyRigFile(p, destDir, move);
    if (r.ok) ++ok; else err = r.error;
  }
  if (move) m_marked.clear();
  fileOpDone(std::to_string(ok) + (move ? " moved" : " copied") + (err.empty() ? "" : " (" + err + ")"));
}

void RigManagerView::copyOrMoveTo(bool move) {
  WDL_String dir;
  GetUI()->PromptForDirectory(dir);
  if (dir.GetLength() == 0) return;   // cancelled
  copyOrMove(m_menuPaths, dir.Get(), move);
}

void RigManagerView::startEdit(const std::string& path) {
  const auto& r = m_engine.Info(path);
  m_editPath = path;
  m_ef[0] = r.name;
  m_ef[1] = r.author;
  m_ef[2] = m_engine.RigComment(path);
  m_editing = true;
  SetDirty(false);
}

void RigManagerView::saveEdit() {
  const auto r = m_engine.EditRigFileInfo(m_editPath, m_ef[0], m_ef[1], m_ef[2]);
  m_editing = false;
  fileOpDone(r.ok ? "saved" : "not saved: " + r.error);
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
  rebuildTree();
  refresh();
  SetDirty(false);
}

void RigManagerView::OnMouseWheel(float x, float y, const IMouseMod& mod, float d) {
  if (treeRect().Contains(x, y)) {
    m_treeScroll = std::max(0, std::min(m_treeScroll - (int)std::lround(d * 3), std::max(0, (int)m_tree.size() - treeRows())));
    SetDirty(false);
    return;
  }
  m_scroll = std::max(0, std::min(m_scroll - (int)std::lround(d * 3), std::max(0, (int)shownRows().size() - visibleRows())));
  SetDirty(false);
}

bool RigManagerView::OnKeyDown(float x, float y, const IKeyPress& key) {
  if (IsHidden()) return false;
  if (key.VK == kVK_ESCAPE) { Hide(true); if (m_onClose) m_onClose(); return true; }
  if (m_editing) return true;   // modal
  if (m_irMode) {
    if (key.VK == kVK_DOWN && !m_irRows.empty()) { loadIrRow(std::min((int)m_irRows.size() - 1, m_sel + 1)); ensureVisible(m_sel); return true; }
    if (key.VK == kVK_UP && !m_irRows.empty()) { loadIrRow(std::max(0, m_sel - 1)); ensureVisible(m_sel); return true; }
    return false;
  }
  if (key.VK == kVK_DELETE && m_sel >= 0) { trash(targetsFor(m_sel)); return true; }
  if (key.VK == kVK_DOWN && !m_rows.empty()) { load(std::min((int)m_rows.size() - 1, m_sel + 1)); return true; }
  if (key.VK == kVK_UP && !m_rows.empty()) { load(std::max(0, m_sel - 1)); return true; }
  return false;
}

void RigManagerView::OnTextEntryCompletion(const char* str, int valIdx) {
  const std::string text = str ? str : "";
  if (valIdx >= 1 && valIdx <= 3) { m_ef[valIdx - 1] = text; SetDirty(false); return; }   // an Edit Info field
  if (valIdx == 10) {   // rename
    if (!text.empty()) {
      const auto r = m_engine.RenameRigFile(m_entryPath, text);
      fileOpDone(r.ok ? "renamed" : "not renamed: " + r.error);
    }
    return;
  }
  if (valIdx == 11) {   // new folder
    if (!text.empty()) {
      const auto r = m_engine.NewRigFolder(m_entryPath, text);
      fileOpDone(r.ok ? "created " + text : "not created: " + r.error);
    }
    return;
  }
  m_search = text;
  m_scroll = 0;
  if (m_irMode) refreshIr();
  refresh();
  SetDirty(false);
}

// ---- columns -----------------------------------------------------------------------------------------------------------

std::vector<int> RigManagerView::visibleCols() const {
  auto* self = const_cast<RigManagerView*>(this);
  if (!m_colsLoaded) {   // the stored choice: ',' joined sort keys; empty = the default five
    self->m_colsLoaded = true;
    const std::string stored = m_host.getColumns ? m_host.getColumns() : std::string();
    if (!stored.empty()) {
      std::set<int> keys;
      std::stringstream ss(stored);
      for (std::string tok; std::getline(ss, tok, ',');) if (!tok.empty() && std::all_of(tok.begin(), tok.end(), ::isdigit)) keys.insert(std::atoi(tok.c_str()));
      for (int i = 0; i < kNumCols; ++i) if (i != 0 && !keys.count(kCols[i].key)) self->m_hiddenCols.insert(i);
    } else {
      for (int i = kDefaultCols; i < kNumCols; ++i) self->m_hiddenCols.insert(i);
    }
  }
  std::vector<int> v;
  for (int i = 0; i < kNumCols; ++i) if (!m_hiddenCols.count(i)) v.push_back(i);
  return v;
}

void RigManagerView::saveColumns() {
  std::string s;
  for (int i : visibleCols()) { if (!s.empty()) s += ','; s += std::to_string(kCols[i].key); }
  if (m_host.setColumns) m_host.setColumns(s);
}

void RigManagerView::showColumnMenu(float x, float y) {
  visibleCols();
  m_menu.Clear();
  for (int i = 0; i < kNumCols; ++i) {
    int flags = m_hiddenCols.count(i) ? IPopupMenu::Item::kNoFlags : IPopupMenu::Item::kChecked;
    if (i == 0) flags |= IPopupMenu::Item::kDisabled;   // the name stays
    m_menu.AddItem(new IPopupMenu::Item(kCols[i].label, flags, i));
    if (i == kDefaultCols - 1) m_menu.AddSeparator();
  }
  m_menu.SetFunction([this](IPopupMenu* menu) {
    const IPopupMenu::Item* it = menu->GetChosenItem();
    if (!it) return;
    const int i = it->GetTag();
    if (i <= 0 || i >= kNumCols) return;
    if (m_hiddenCols.count(i)) m_hiddenCols.erase(i); else m_hiddenCols.insert(i);
    // a sort on a column that is now hidden goes back to Name
    if (m_hiddenCols.count(i) && m_engine.RigSort() / 2 == kCols[i].key) { m_engine.SetRigSort(1); refresh(); }
    saveColumns();
    SetDirty(false);
  });
  GetUI()->CreatePopupMenu(*this, m_menu, x, y);
}

// ---- Finder / Explorer drops --------------------------------------------------------------------------------------------

void RigManagerView::handleDropped(const std::vector<const char*>& paths) {
  namespace fs = std::filesystem;
  int rigs = 0, irs = 0, folders = 0, bad = 0;
  std::string err;
  for (const char* cp : paths) {
    if (!cp) continue;
    const std::string p = cp;
    std::error_code ec;
    const std::string ext = lower(fs::path(p).extension().string());
    if (fs::is_directory(p, ec)) {
      if (m_irMode) {   // a folder of impulse responses joins the library
        std::vector<std::string> list = SplitLocations(m_host.getIrLocations ? m_host.getIrLocations() : std::string());
        if (AddLocation(list, p) && m_host.setIrLocations) { m_host.setIrLocations(JoinLocations(list)); ++folders; }
      } else {
        const auto r = m_engine.ImportRigFolder(p);
        if (r.error.empty()) rigs += r.imported; else err = r.error;
      }
    } else if (ext == ".kipr" || ext == ".krig") {
      const std::string dest = m_engine.BrowseFolder();
      if (dest.empty()) { err = "no rig folder to copy into"; continue; }
      const auto r = m_engine.CopyRigFile(p, dest, false);
      if (r.ok) ++rigs; else { ++bad; err = r.error; }
    } else if (ext == ".wav") {
      if (m_irMode && !m_irFolder.empty()) {   // into the folder shown
        const fs::path dst = fs::path(m_irFolder) / fs::path(p).filename();
        if (fs::exists(dst, ec)) { err = "already there: " + dst.filename().string(); continue; }
        fs::copy_file(p, dst, ec);
        if (ec) { ++bad; err = ec.message(); } else ++irs;
      } else if (m_host.loadIr) {   // no IR folder shown: just use it
        err = m_host.loadIr(p);
        if (err.empty()) ++irs;
      }
    } else { ++bad; err = "not a rig, folder or .wav"; }
  }
  std::string note;
  if (rigs) note += std::to_string(rigs) + (rigs == 1 ? " rig" : " rigs") + " added";
  if (irs) note += (note.empty() ? "" : ", ") + std::to_string(irs) + (m_irMode ? " IR added" : " IR loaded");
  if (folders) note += (note.empty() ? "" : ", ") + std::string("IR folder added");
  if (!err.empty()) note += (note.empty() ? "" : " | ") + err;
  m_note = note.empty() ? "nothing dropped" : note;
  rebuildTree();
  if (m_irMode) refreshIr();
  refresh();
  SetDirty(false);
}

}  // namespace kernamp
