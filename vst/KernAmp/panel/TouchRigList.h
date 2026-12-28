// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// TouchRigList: the rigs of the current rig folder on the phone layout (panel/TouchPanel). The same list the panel's rig
// browser walks (RackEngine::BrowseList: the device's filter and sort order), plus a search box. The desktop has
// TouchRigList, a library with folders, menus and columns made for a mouse; until 2026-12-28 this was a mode of it.
// Rows for a finger; the list scrolls by dragging, with momentum, the right edge is a scroll bar to grab, and a rig loads
// when the finger lifts without having moved. The list stays open, so rigs can be tried one after another. Column
// headers sort, the chips along the top filter. "Import Folder..." copies the rigs of a folder into the rig folder.
//
// Threading: UI thread only (it calls RackEngine's UI-side functions).
#pragma once

#include "RackEngine.h"

#include "IControl.h"

#include <chrono>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace kernamp {

class TouchRigList : public iplug::igraphics::IControl {
 public:
  TouchRigList(const iplug::igraphics::IRECT& bounds, RackEngine& engine, std::function<void()> onClose);

  void Open();    // refreshes the list and shows the view
  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDrag(float x, float y, float dX, float dY, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod, float d) override;
  bool OnKeyDown(float x, float y, const iplug::IKeyPress& key) override;
  void OnTextEntryCompletion(const char* str, int valIdx) override;
  bool IsDirty() override;   // also when the loaded rig changed

 private:
  void refresh();                 // rebuild m_rows from the engine (filter, sort, search)
  void load(int row);
  void ensureVisible(int row);
  int visibleRows() const;
  iplug::igraphics::IRECT listRect() const;
  iplug::igraphics::IRECT searchRect() const;
  iplug::igraphics::IRECT closeRect() const;
  iplug::igraphics::IRECT importRect() const;
  void importFolder();
  std::string m_note;                         // result of the last folder import

  RackEngine& m_engine;
  std::function<void()> m_onClose;
  std::vector<std::string> m_rows;            // rig paths, in display order
  std::string m_search;
  int m_scroll = 0, m_sel = -1;
  // scrolling: position in units (m_scroll = its whole rows), speed after a flick (units per second)
  void setPos(float pos);
  float m_pos = 0, m_speed = 0, m_moved = 0;
  int m_pressRow = -1;                        // -1: not a tap on a row (any more)
  bool m_dragging = false, m_bar = false;     // a finger on the list / on its scroll bar
  std::chrono::steady_clock::time_point m_at{};
  // where the finger was lately: the speed at the lift is measured over the last 100 ms, not from one move to the next
  // (several moves arrive in one frame, microseconds apart, which made every flick a very fast one)
  std::vector<std::pair<std::chrono::steady_clock::time_point, float>> m_trail;
  int m_finger = 0;                           // the touch that drags; others are ignored meanwhile
  std::string m_drawnRig, m_drawnPending;
  int m_drawnStatus = -1;
  struct Hit { iplug::igraphics::IRECT r; int kind, value; };   // kind 0 filter chip, 1 column header
  std::vector<Hit> m_hits;
};

}  // namespace kernamp
