// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RigManagerView: a list of the rigs in the current rig folder for picking and switching rigs
// quickly -- the plugin's counterpart of a rig librarian. It shows the same list the panel's rig
// browser walks (RackEngine::BrowseList: the device's filter and sort order), plus a search box.
// One click loads a rig (the engine re-warms on the next idle); the list stays open so rigs can be
// auditioned one after another. Column headers sort, the chips along the top filter (labels from the
// firmware's lists). Keys: up/down move and load, Esc closes. Shown over the rack panel.
// Left pane = the library, like the Kemper Rig Manager's: locations (the factory rigs of the imported update first,
// then folders the user added with "Add Folder...") and the folders below them; a click on a folder shows its rigs.
// Loading a rig does not change the folder shown (RackEngine::SetBrowseFolder). Right-click an added location removes it
// from the list (never deletes anything on disk).
// File management (2026-12-11): click marks one rig (loads it on release), Cmd / Ctrl-click adds or removes a mark, Shift-click
// marks a range. Right-click a rig for the menu: Use as Amp / Use as Cabinet (the loaded rig with only that part replaced,
// RackEngine::UseRigPart), Edit Info (name / author / comment), Rename, Favourite, Duplicate, Copy / Move to a folder, Move to
// Trash. Drag rigs onto a folder in the left pane to move them (copy: Alt, or when they come from the factory rigs), or onto the
// AMP / CABINET tiles that appear over the filter chips while dragging. Right-click a folder: New Folder, Remove from Library.
// Nothing is deleted for good: removed and replaced files go to the Trash folder next to them.
// Columns (2026-12-11): right-click a column header for the list of columns (Kemper Rig Manager's: Amp Manufacturer, Amp Model,
// Mic Position, Speaker Model, ...); the ones the rig files store are offered, the choice is kept in config.json. Name stays.
// Impulse responses (2026-12-11): below the rig locations the left pane has an IMPULSE RESPONSES section: folders of .wav files
// added with "Add IR Folder...", their folder structure kept. A click on one of its folders lists the files (name, length, rate,
// channels); a click on a file loads it as the cabinet (the Kemper cabinet is switched off, plug-in side convolution -- KernAmp.cpp),
// dragging it onto the CABINET tile does the same. "Kemper Cabinet" in the bar above the list goes back to the Kemper cabinet.
// Files dropped from the Finder / Explorer onto the view: rigs go to the folder shown, a folder of rigs is imported, a .wav goes
// into the IR folder shown (or just loads, when no IR folder is shown).
// "Import Folder..." copies every rig in a chosen folder (and the folders below it) into the rig folder.
//
// Threading: UI thread only (it calls RackEngine's UI-side functions).
#pragma once

#include "RackEngine.h"
#include "RigLibrary.h"
#include "../IrConvolver.h"

#include "IControl.h"
#include "IGraphicsPopupMenu.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace kernamp {

// What the plug-in gives the library view for impulse responses and the column choice (all UI thread). Every member may be empty.
struct LibraryHost {
  std::function<std::string()> getIrLocations;                  // added IR folders, '|' joined
  std::function<void(const std::string&)> setIrLocations;
  std::function<std::string()> activeIr;                        // path of the IR in use, "" = the Kemper cabinet
  std::function<std::string(const std::string&)> loadIr;        // "" clears; returns an error text, "" when it worked
  std::function<std::string()> getColumns;                      // visible column keys, ',' joined ("" = the default set)
  std::function<void(const std::string&)> setColumns;
};

class RigManagerView : public iplug::igraphics::IControl {
 public:
  // `getLocations` / `setLocations`: the user's added library folders as stored in the config ('|' joined); the
  // plug-in saves config.json in setLocations.
  RigManagerView(const iplug::igraphics::IRECT& bounds, RackEngine& engine, std::function<void()> onClose,
                 std::function<std::string()> getLocations = {}, std::function<void(const std::string&)> setLocations = {});

  void SetHost(LibraryHost host) { m_host = std::move(host); }
  void OnDrop(const char* str) override { handleDropped({str}); }
  void OnDropMultiple(const std::vector<const char*>& paths) override { handleDropped(paths); }
  void Open();    // refreshes the list and shows the view
  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod, float d) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDrag(float x, float y, float dX, float dY, const iplug::igraphics::IMouseMod& mod) override;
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
  void addFolder();
  void rebuildTree();             // rescan the library folders
  void selectFolder(const std::string& dir);
  iplug::igraphics::IRECT treeRect() const;
  iplug::igraphics::IRECT addRect() const;
  int treeRows() const;
  // marks, context menus, the edit panel and dragging (2026-12-11)
  std::vector<std::string> targetsFor(int row) const;        // the marked rigs when `row` is one of them, else just `row`
  void showRigMenu(int row, float x, float y);
  void runRigMenu(int tag);
  void showFolderMenu(const LibraryNode& nd, float x, float y);
  void startEdit(const std::string& path);
  void saveEdit();
  void copyOrMove(const std::vector<std::string>& paths, const std::string& destDir, bool move);
  void copyOrMoveTo(bool move);                              // asks for the folder
  void trash(const std::vector<std::string>& paths);
  void fileOpDone(const std::string& note);
  iplug::igraphics::IRECT rowRect(int row) const;
  iplug::igraphics::IRECT ampTile() const;
  iplug::igraphics::IRECT cabTile() const;
  iplug::igraphics::IRECT editBox() const;
  iplug::igraphics::IRECT editField(int i) const;
  iplug::igraphics::IRECT editButton(bool save) const;
  int treeRowAt(float x, float y) const;
  // columns, impulse responses, Finder drops (2026-12-11)
  std::vector<int> visibleCols() const;                      // indices into the column table, in table order
  void showColumnMenu(float x, float y);
  void saveColumns();
  void addIrFolder();
  void selectIrFolder(const std::string& dir);
  void refreshIr();
  void loadIrRow(int row);
  void clearIr();
  bool useCabinetFrom(const std::string& rigPath);           // drops the IR first: the rig's cabinet is the Kemper one
  void handleDropped(const std::vector<const char*>& paths);
  iplug::igraphics::IRECT clearIrRect() const;
  iplug::igraphics::IRECT addIrRect() const;
  const std::vector<std::string>& shownRows() const { return m_irMode ? m_irRows : m_rows; }
  mutable std::map<std::string, kernamp::WavInfo> m_irInfo;   // header data of the IR files shown (read lazily)
  LibraryHost m_host;
  std::set<int> m_hiddenCols;                                // table indices; empty until the user chooses
  bool m_colsLoaded = false;
  bool m_irMode = false;                                     // the list shows the IR folder, not rigs
  std::string m_irFolder;
  std::vector<std::string> m_irRows;
  bool m_dragIr = false;                     // index into m_tree, -1 outside
  std::set<std::string> m_marked;
  int m_anchor = -1;
  iplug::igraphics::IPopupMenu m_menu;
  std::vector<std::string> m_menuPaths;                      // what the open rig menu acts on
  int m_menuRow = -1;
  LibraryNode m_menuNode;                                    // the folder of the open folder menu
  int m_pressRow = -1;                                       // left button went down on this row (click loads it on release)
  float m_pressX = 0, m_pressY = 0, m_curX = 0, m_curY = 0;
  bool m_dragging = false;
  bool m_dragCopy = false;
  std::vector<std::string> m_dragPaths;
  bool m_editing = false;
  std::string m_editPath, m_ef[3];                           // name, author, comment
  std::string m_entryPath;                                   // rename: the file; new folder: the parent folder
  std::function<std::string()> m_getLocations;
  std::function<void(const std::string&)> m_setLocations;
  std::vector<LibraryNode> m_tree;
  std::string m_treeFolder;                   // the folder whose rigs the list shows
  int m_treeScroll = 0;
  std::string m_note;                         // result of the last folder import

  RackEngine& m_engine;
  std::function<void()> m_onClose;
  std::vector<std::string> m_rows;            // rig paths, in display order
  std::string m_search;
  int m_scroll = 0, m_sel = -1;
  std::string m_drawnRig, m_drawnPending;
  int m_drawnStatus = -1;
  struct Hit { iplug::igraphics::IRECT r; int kind, value; };   // kind 0 filter chip, 1 column header
  std::vector<Hit> m_hits;
};

}  // namespace kernamp
