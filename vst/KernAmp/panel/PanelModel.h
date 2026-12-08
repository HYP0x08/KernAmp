// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// PanelModel: the front panel's logic ("what the ARM would do") behind a source-agnostic PanelState.
// Today it is driven by the firmware's own resource files (FirmwareUi) plus the loaded rig (KiprRig):
// page structure, labels, effect-type names/tags/colours and parameter numbering all come from there.
// The drawing code only ever sees PanelState, so an emulated ARM (framebuffer + LED registers) can
// later replace this class without touching the controls.
//
// Threading: UI thread only. Parameter changes are queued (TakePendingWrites) and the plugin forwards
// them to the audio thread, which is the only thread allowed to call KemperCore::sendSysEx.
#pragma once

#include "FirmwareUi.h"
#include "Kipr.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace kernamp {

enum class Module : int {
  Input, StompA, StompB, StompC, StompD, Amp, Eq, Cab, X, Mod, Delay, Reverb, Output, Rig,
  System, Quick,   // SYSTEM / QUICK keys: pages FirmwareUi puts together (the device's are not in the update file)
  Count
};

struct LedState {
  uint32_t rgb = 0;     // display colour (0xRRGGBB); meaningful when on
  bool on = false;
};

struct LcdState {
  bool noFirmware = true;          // nothing to show: FirmwareUi not loaded
  std::string message;             // shown instead of the pages when noFirmware or no rig
  bool home = true;                // rig/browse page vs. an edit page
  std::array<std::string, 4> softButton;
  std::array<bool, 4> softButtonOn{};
  std::array<uint8_t, 4> softIcon{};     // tab icon: 0 none, 1 filter (eye), 2 sort
  std::array<std::string, 9> chainTag;   // home: A B C D | stack | X MOD DLY REV
  std::array<bool, 9> chainOn{};
  std::array<bool, 9> chainEmpty{};      // no effect in that slot
  std::array<bool, 9> chainLocked{};     // module locked (kept across rig changes)
  bool locked = false;                   // edit page: the open module is locked
  std::string title;               // home: rig name; edit: module / effect type name
  std::string subtitle;            // edit: page "n/m"
  std::string info1, info2;        // home: rig author / date
  std::array<std::string, 4> knobLabel, knobValue;
  int page = 0, pages = 1;         // edit page index / count
  bool dialog = false;             // a question / notice over the page (title + text, soft-button answers)
  std::string dialogTitle, dialogText;
  // a knob's value while it turns (front knobs that have no place on the page: GAIN, NOISE GATE, delay /
  // reverb, volumes, BROWSE): a box over the middle of the page; soft keys still work under it
  bool popup = false;
  std::string popupLabel, popupValue;
  // PROFILER mode page (mode 4, RackEngine's Classic Profiling): state in the title box, a side note (Return
  // Level, time), the explanation / result text (may contain '\r' line breaks), soft-button tabs as usual
  bool profiling = false;
  std::string profTitle, profInfo, profText;
  bool edited = false;             // the rig has changes not stored yet
  // main mode (the mode knob): 0 off (screen dark), 1 tuner, 2 browser (the pages above), 3 performance,
  // 4 profiling (3 and 4 are not emulated: `message` says so)
  int mode = 2;
  bool tunerValid = false;         // tuner: a pitch was detected
  std::string tunerNote;           // "A", "C#" ...
  int tunerOctave = 0;
  float tunerCents = 0, tunerHz = 0;
  // performance mode (mode 3) rig page: the performance and its five slots
  bool perfValid = false;
  std::string perfName, perfSource;
  int perfNumber = 0, perfCount = 0, perfActive = -1;
  std::array<std::string, 5> perfSlot;
  std::array<bool, 5> perfSlotEmpty{};
};

struct ProfilingView {
  bool valid = false;
  std::string title, info, text;
  std::array<std::string, 4> soft;
  std::array<bool, 4> softOn{};
};

struct PerformView {
  bool valid = false;
  std::string name, source;
  int number = 0, count = 0, active = -1;
  std::array<std::string, 5> slots;
  std::array<bool, 5> empty{};
};

struct PanelState {
  std::array<LedState, (size_t)Module::Count> moduleLed{};
  LcdState lcd;
  double gain = 0;        // 0..1, Stack/Amp/Gain (drives the GAIN LED ring)
  std::array<bool, 3> sectionMuted{};   // STOMPS, STACK, EFFECTS sections bypassed
  bool rigLoaded = false;
};

class PanelModel {
 public:
  void SetFirmware(const FirmwareUi* fw) { m_fw = fw; Rebuild(); }
  // nullptr: no rig (LCD says so). `bootStream` (the ARM->DSP stream the engine is given) seeds the
  // values of everything the rig file does not carry -- output volumes, EQs and other globals.
  void SetRig(const KiprRig* rig, const std::vector<uint8_t>* bootStream = nullptr);

  // ---- panel events ----
  void PressModule(Module m);               // open/close that module's page
  void PressExit() { m_open = Module::Count; m_page = 0; Rebuild(); }
  void PressOnOff();                        // toggle the open module's on/off parameter
  void PressPage(int dir);                  // -1 / +1
  void PressSoftButton(int i);              // toggle the parameter under soft button i (0..3)
  void TurnSoftKnob(int i, double delta);   // delta in full-scale units (1.0 = whole range)
  void SetGain(double v01);                 // GAIN knob
  // TYPE knob: the open stomp slot's effect type, one step through `types` (the firmware's type list,
  // in order); an empty slot gets switched on with its first effect. False if no stomp slot is open.
  bool StepType(int dir, const std::vector<std::pair<int, std::string>>& types);
  Module OpenModule() const { return m_open; }

  // A module's parameters (its ProfMIDI unit: a stomp slot, amp, EQ, cabinet, input), as NRPNs in
  // unit order; empty for modules without one (output, rig).
  std::vector<int> ModuleUnit(Module m) const;
  // Writes several values as one undo step (undoable) or as plain changes (e.g. a locked module
  // re-applied after a rig change).
  void ApplyValues(const std::vector<std::pair<int, int>>& values, bool undoable);
  // A device setting (not part of the rig): written to the DSP, not an edit, not undoable.
  void SetGlobal(int nrpn, int v);
  // main mode and the tuner reading (see LcdState::mode)
  void SetMode(int mode, const std::string& message = std::string());
  void SetTuner(bool valid, const std::string& note, int octave, float cents, float hz);
  void SetPerform(const PerformView& v) { m_perform = v; Rebuild(); }
  void SetProfiling(const ProfilingView& v) { m_profiling = v; Rebuild(); }
  // Modules shown as locked (kept across rig changes); drawn on the LCD.
  void SetLocked(const std::array<bool, (size_t)Module::Count>& locked) { m_locked = locked; Rebuild(); }
  // rig page soft-button tabs: the rig browser's filter, sort order and the two rig functions on the
  // device's browse page (delete, store snapshot); labels from the firmware
  void SetBrowseTabs(const std::array<std::string, 4>& tabs) { m_browseTab = tabs; Rebuild(); }
  // A page the engine fills itself (2026-11-21: the effect-button assignment page, RackEngine): shown instead of the
  // module page while open; its soft knobs / buttons are the engine's (SoftKnobNrpn / the button NRPNs are -1).
  struct CustomPage {
    bool open = false;
    std::string title, subtitle;
    std::array<std::string, 4> knobLabel, knobValue, soft;
    std::array<bool, 4> softOn{};
    std::array<double, 4> knob01{};   // the soft knobs' LED rings
  };
  void SetCustomPage(const CustomPage& p) { m_custom = p; Rebuild(); }
  const CustomPage& Custom() const { return m_custom; }

  const PanelState& State() const { return m_state; }

  // ---- edits, undo / redo ----
  // Every parameter change made on the panel (SetValue) or by the host (SyncValue) since the rig was
  // loaded or stored, as nrpn -> value: what STORE writes into the rig file.
  const std::map<int, int>& Edits() const { return m_edited; }
  // STORE wrote the edits into the rig file: they are what the file has now (LoadedValue)
  void ClearEdits() { for (const auto& kv : m_edited) m_loaded[kv.first] = kv.second; m_edited.clear(); Rebuild(); }
  // The value the loaded rig (with its boot stream) had when it was loaded or last stored, `def` if none: what a
  // double-click on a knob goes back to (2026-11-20)
  int LoadedValue(int nrpn, int def = -1) const { auto it = m_loaded.find(nrpn); return it == m_loaded.end() ? def : it->second; }
  bool CanUndo() const { return !m_undo.empty(); }
  int UndoNrpn() const { return m_undo.empty() ? -1 : m_undo.back().nrpn; }   // what UNDO / REDO would change
  int RedoNrpn() const { return m_redo.empty() ? -1 : m_redo.back().nrpn; }
  bool CanRedo() const { return !m_redo.empty(); }
  void Undo();
  void Redo();

  // ---- dialog: replaces the soft-button tabs and the page body until closed ----
  void ShowDialog(const std::string& title, const std::string& text, const std::array<std::string, 4>& buttons);
  void CloseDialog() { m_dialog.open = false; Rebuild(); }
  void ShowPopup(const std::string& label, const std::string& value) { m_popup = {true, label, value}; Rebuild(); }
  void HidePopup() { m_popup.open = false; Rebuild(); }
  bool PopupOpen() const { return m_popup.open; }
  bool DialogOpen() const { return m_dialog.open; }
  int SoftKnobNrpn(int i) const { return i >= 0 && i < 4 ? m_knobNrpn[(size_t)i] : -1; }
  int SoftButtonNrpn(int i) const { return i >= 0 && i < 4 ? m_buttonNrpn[(size_t)i] : -1; }
  bool CanToggleOnOff() const { return OnOffNrpn() >= 0; }   // the open module has an on/off switch
  bool OpenModuleOn() const { const int n = OnOffNrpn(); return n >= 0 && Value(n, 0) != 0; }
  double SoftKnobValue01(int i) const;

  // (nrpn, 14-bit value) writes the DSP should receive, in order; clears the queue.
  std::vector<std::pair<int, int>> TakePendingWrites();

  int Value(int nrpn, int def = 0) const;   // current 14-bit value
  const std::map<int, int>& Values() const { return m_values; }   // all of them (Rig Manager link)
  void SetValue(int nrpn, int v);           // updates the model and queues the write
  void SyncValue(int nrpn, int v);          // updates the model only (the value reached the DSP another way)
  // A value the DSP reported (DSP -> ARM): the model only, never written back. `edit`: it changes the rig
  // (a new profile's amp parameters), so STORE writes it.
  void Receive(int nrpn, int v, bool edit);
  // A panel write that turned out to be a device setting kept elsewhere (RackEngine's pedal links): not an edit of
  // the rig, not an undo step
  void ForgetEdit(int nrpn);

 private:
  void Rebuild();
  int StompSlot(Module m) const;            // 1..8 for stomp modules, 0 otherwise
  int TypeOf(Module m) const;               // effect type id in a stomp slot, 0 if empty/not a stomp
  int OnOffNrpn() const;                    // on/off NRPN of the open module, -1 if none (or an empty slot)
  std::string ViewIdFor(Module m) const;
  std::string SlotPath(const std::string& viewParam, int slot) const;
  bool ItemVisible(const ViewItem& it, int slot) const;
  void CollectPage(std::vector<const ViewItem*>& knobs, std::vector<const ViewItem*>& buttons, int& pages) const;

  const FirmwareUi* m_fw = nullptr;
  const KiprRig* m_rig = nullptr;
  std::map<int, int> m_values;                 // nrpn -> 14-bit value
  std::map<int, int> m_loaded;   // the rig's values as loaded / last stored (LoadedValue)
  std::vector<std::pair<int, int>> m_pending;
  Module m_open = Module::Count;               // Count = home page
  int m_page = 0;
  std::array<int, 4> m_knobNrpn{{-1, -1, -1, -1}}, m_buttonNrpn{{-1, -1, -1, -1}};
  PanelState m_state;
  std::array<std::string, 4> m_browseTab;
  std::array<bool, (size_t)Module::Count> m_locked{};
  int m_mode = 2;
  PerformView m_perform;
  CustomPage m_custom;
  ProfilingView m_profiling;
  struct { bool open = false; std::string label, value; } m_popup;
  std::string m_modeMessage;
  struct { bool valid = false; std::string note; int octave = 0; float cents = 0, hz = 0; } m_tuner;

  struct Change { int nrpn, before, after; double at; int group; };   // group != 0: undone together
  int m_group = 0, m_groupNext = 1;   // current undo group (StepType), 0 = none
  void apply(int nrpn, int v, bool record, bool edit = true);
  std::map<int, int> m_edited;
  std::vector<Change> m_undo, m_redo;
  struct Dialog { bool open = false; std::string title, text; std::array<std::string, 4> buttons; } m_dialog;
};

}  // namespace kernamp
