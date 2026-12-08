// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "FirmwareUi.h"

#include "Cbor.h"
#include "MiniXml.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>

namespace kernamp {

namespace {

bool readFile(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return true;
}

bool fileExists(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return (bool)f;
}

int parseInt(const std::string& s, int def = -1) {
  if (s.empty()) return def;
  char* end = nullptr;
  const long v = (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? strtol(s.c_str() + 2, &end, 16)
                                                                               : strtol(s.c_str(), &end, 10);
  return end && *end == 0 ? (int)v : def;
}

std::string noSpaces(const std::string& s) {
  std::string o;
  for (char c : s) if (c != ' ') o += c;
  return o;
}

// ---- CBOR tree helpers ---------------------------------------------------------------------------
// A CBOR resource file is a sequence of top-level items: a self-describe tag around the format
// version, then a string table (array of text), optionally further tables, and finally the element
// tree. Each element is an array: [kind, attribute..., children-array?] where attributes are integers
// that index the string table (or literal integers, depending on the element kind).
struct CborDoc {
  std::vector<std::string> strings;
  std::vector<const cbor::Value*> elements;   // every element node, depth-first
  std::vector<cbor::Value> items;

  const std::string* str(const cbor::Value& v) const {
    return v.isInt() && v.i >= 0 && (size_t)v.i < strings.size() ? &strings[(size_t)v.i] : nullptr;
  }
};

bool isElement(const cbor::Value& v) { return v.isArray() && !v.a.empty() && v.a[0].isInt(); }

void collect(const cbor::Value& v, std::vector<const cbor::Value*>& out) {
  if (isElement(v)) {
    out.push_back(&v);
    for (size_t k = 1; k < v.a.size(); ++k)
      if (v.a[k].isArray()) for (const auto& c : v.a[k].a) collect(c, out);
  } else if (v.isArray()) {
    for (const auto& c : v.a) collect(c, out);
  }
}

bool loadCbor(const std::string& path, CborDoc& doc, std::string& err) {
  std::string raw;
  if (!readFile(path, raw)) { err = "cannot read " + path; return false; }
  cbor::Reader r((const uint8_t*)raw.data(), raw.size());
  while (!r.atEnd() && r.ok()) doc.items.push_back(r.read());
  if (!r.ok() || doc.items.size() < 3) { err = "not a CBOR resource: " + path; return false; }
  for (const auto& it : doc.items) {
    if (it.isArray() && !it.a.empty() && it.a[0].isText()) {
      for (const auto& s : it.a) doc.strings.push_back(s.isText() ? s.s : std::string());
      break;
    }
  }
  if (doc.strings.empty()) { err = "no string table in " + path; return false; }
  collect(doc.items.back(), doc.elements);
  return true;
}

// Element kinds observed in Stomps.xml (format knowledge, not data): 7 = list, 8 = list entry,
// 9 = expression, 13 = set, 14 = integer table, 4 = parameter token, 27 = "in set" token,
// 44 = integer constant token.
enum : int { kDomain = 1, kGroup = 5, kCompactList = 6, kList = 7, kEntry = 8, kExpression = 9, kParam = 11, kSet = 13,
             kIntTable = 14, kAlias = 21, kTokParam = 4, kTokInSet = 27, kTokConst = 44 };

bool isDisplayRule(const std::string& s) {
  static const char* kinds[] = {"Ten:", "Percent:", "Valuetable:", "Scale:", "Decibel:", "Tempo:", "TimeMs:",
                                "Hertz:", "Degree:", "Distance:", "FxMix:"};
  for (const char* k : kinds) if (s.compare(0, strlen(k), k) == 0) return true;
  return false;
}

std::vector<std::string> splitPath(const std::string& p) {
  std::vector<std::string> out;
  size_t a = 0;
  while (a <= p.size()) {
    const size_t b = p.find('/', a);
    out.push_back(p.substr(a, b == std::string::npos ? std::string::npos : b - a));
    if (b == std::string::npos) break;
    a = b + 1;
  }
  return out;
}

}  // namespace

bool FirmwareUi::load(const std::string& dirIn, std::string& err) {
  *this = FirmwareUi();
  std::string dir = dirIn;
  while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
  std::string x = dir + "/X";
  if (!fileExists(x + "/ProfilerViews.xml") && fileExists(dir + "/ProfilerViews.xml")) x = dir;
  if (!fileExists(x + "/ProfilerViews.xml")) {
    err = "no X/ProfilerViews.xml under " + dirIn + " (point this at the folder kaos_unpack.py wrote)";
    return false;
  }
  if (!loadViews(x + "/ProfilerViews.xml", err)) return false;
  if (!loadProfMidi(x + "/ProfMIDI.xml", err)) return false;
  if (!loadDeviceTexts(x + "/ProfilerDeviceTexts.xml", err)) return false;
  if (!loadStomps(x + "/Stomps.xml", err)) return false;
  if (fileExists(x + "/Stack.xml")) {   // amp/cab aliases; optional
    std::string e2;
    loadStomps(x + "/Stack.xml", e2);
  }
  loadMatrix(x + "/Matrix.xml");   // effect-button targets; optional
  // value display: parameter definitions (ranges, display rules, value lists); all optional
  loadTemplates(x + "/ProfilerDeviceDefinitions.xml");
  // SystemMIDI.xml (2026-11-21): the pedal links (System/MIDI/VolumePedal_to_Wah ...) with their defaults
  for (const char* f : {"Stomps.xml", "Stack.xml", "Input.xml", "Patch.xml", "GlobalParameters.xml", "System.xml", "Repository.xml",
                        "Profiling.xml", "SystemMIDI.xml"})
    loadFormatsCbor(x + "/" + f);
  for (const char* f : {"GlobalInputOutput.xml", "Shared.xml", "Models.xml", "Legacymodules.xml"})
    loadFormatsXml(x + "/" + f);
  resolveFormats();
  addPanelViews();
  {   // Versions.xml: constant nodes [2, name, value]
    CborDoc vd;
    std::string e2;
    if (fileExists(x + "/Versions.xml") && loadCbor(x + "/Versions.xml", vd, e2))
      for (const cbor::Value* el : vd.elements)
        if (el->a.size() >= 3 && el->a[0].i == 2)
          if (const std::string* n = vd.str(el->a[1]))
            if (const std::string* v = vd.str(el->a[2])) {
              std::string clean;
              for (char c : *v) if (c != '\\') clean += c;
              m_versions[*n] = clean;
            }
  }
  // the ARM program's value tables (optional): <unpack root>/CPUV2/profiler.bin
  {
    const std::string root = x.size() > 2 && x.compare(x.size() - 2, 2, "/X") == 0 ? x.substr(0, x.size() - 2) : dir;
    std::string e2;
    if (!m_arm.loadTables(root + "/CPUV2/profiler.bin", e2)) m_armNote = e2;
  }
  m_dir = x;
  m_loaded = true;
  return true;
}

// The SYSTEM and QUICK keys' pages. The device's own are compiled into the ARM program (ProfilerGUI*.xml,
// not in the update file), so these are put together here from parameters the firmware does define: their
// ranges, display rules and value lists still come from the firmware. Only parameters this firmware's
// ProfMIDI knows are listed. SYSTEM: the global (not per rig) settings that change the sound; QUICK: the rig
// parameters played with most, from several modules, on one page. Labels are ours.
void FirmwareUi::addPanelViews() {
  struct Def { const char* kind; const char* path; const char* label; };
  auto add = [&](const char* id, std::initializer_list<Def> defs) {
    if (view(id)) return;   // a firmware that brings its own
    View v;
    v.id = id;
    for (const Def& d : defs) {
      if (nrpnFor(d.path) < 0) continue;
      ViewItem it;
      it.kind = d.kind;
      it.param = d.path;
      it.text = d.label;
      v.items.push_back(it);
    }
    if (v.items.empty()) return;
    m_viewIndex[v.id] = m_views.size();
    m_views.push_back(v);
  };
  add("System", {
    {"knob", "Global/Tuner/MasterTune", "Master Tune"},
    {"knob", "Global/Space", "Space"},
    {"knob", "Global/PureCabinet", "Pure Cabinet"},
    {"knob", "Global/Cabinet Blend", "Cabinet Blend"},
    {"knob", "Global/Main Volume", "Main Volume"},
    {"knob", "Global/Monitor Volume", "Monitor Volume"},
    {"knob", "Global/Headphone Volume", "Headphone Vol"},
    {"knob", "Global/Direct Volume", "Direct Volume"},
    {"knob", "Global/DelayMixCtrl", "Delay Mix"},
    {"knob", "Global/ReverbMixCtrl", "Reverb Mix"},
    {"knob", "Global/RigChangeCrossfadeTime", "Rig Crossfade"},
    // the DSP's looper (2026-11-21; MIDI CC 81 / 82, NRPN 125/88..94): its level and where it sits (Input = before the
    // rig, played through it; Output = after it, the default)
    {"knob", "Global/LooperVolume", "Looper Volume"},
    {"knob", "Global/LooperLocation", "Looper Loc."},
    {"togglebutton", "Global/Tuner/TunerMute", "Tuner Mute"},
    {"togglebutton", "Global/PureCabinetEnable", "Pure Cabinet"},
    {"togglebutton", "Global/MonitorCabinetOff", "Monitor Cab Off"},
    {"togglebutton", "Global/MainOutputPadSwitch", "Main Pad -12 dB"},
    // pedal links (2026-11-21; the device's System Settings "Pedal Links", PanelLogic WahToVolume / WahToPitch / MorphToWah /
    // MorphToPitch): what else a pedal moves. RackEngine keeps them (the model forgets globals at a rig change)
    {"togglebutton", "System/MIDI/VolumePedal_to_Wah", "WahPed > Vol"},
    {"togglebutton", "System/MIDI/PitchPedal_to_Wah", "WahPed > Pitch"},
    {"togglebutton", "System/MIDI/Morph_to_Wah", "MorphPed > Wah"},
    {"togglebutton", "System/MIDI/Morph_to_Pitch", "MorphPed > Pitch"},
  });
  add("Quick", {
    {"knob", "Patch/Volume", "Rig Volume"},
    {"knob", "Stack/Amp/Definition", "Definition"},
    {"knob", "Stack/Amp/Clarity", "Clarity"},
    {"knob", "Stack/Amp/PowerSagging", "Power Sagging"},
    {"knob", "Stack/Amp/Pick", "Pick"},
    {"knob", "Stack/Amp/Compressor", "Compressor"},
    {"knob", "Stack/Amp/TubeShape", "Tube Shape"},
    {"knob", "Stack/Amp/TubeBass", "Tube Bass"},
    {"knob", "Input/InputCleanSense", "Clean Sens"},
    {"knob", "Input/InputDistortedSense", "Dist Sens"},
    {"knob", "Patch/Transpose", "Transpose"},
    {"knob", "Patch/Panorama", "Panorama"},
  });
}

bool FirmwareUi::loadViews(const std::string& path, std::string& err) {
  std::string text;
  if (!readFile(path, text)) { err = "cannot read " + path; return false; }
  auto doc = xml::parse(text);
  int blockCounter = 0;
  xml::forEach(*doc, [&](const xml::Node& n) {
    if (n.name != "view") return;
    View v;
    v.id = n.get("id");
    // walk this view's subtree, tracking the nearest enclosing <block>
    struct Walker {
      View& v; int& blocks;
      void go(const xml::Node& p, int block) {
        for (const auto& c : p.children) {
          if (c->name == "block") { go(*c, blocks++); continue; }
          if (c->name == "ref") {
            ViewItem it;
            it.param = c->get("is");
            it.kind = c->get("as");
            it.text = c->get("text");
            it.visible = c->get("visible");
            it.block = block;
            v.items.push_back(std::move(it));
          }
          if (c->name != "view") go(*c, block);
        }
      }
    } w{v, blockCounter};
    w.go(n, -1);
    if (!v.id.empty()) { m_viewIndex[v.id] = m_views.size(); m_views.push_back(std::move(v)); }
  });
  if (m_views.empty()) { err = "no <view> elements in " + path; return false; }
  return true;
}

bool FirmwareUi::loadProfMidi(const std::string& path, std::string& err) {
  std::string text;
  if (!readFile(path, text)) { err = "cannot read " + path; return false; }
  m_profMidiPath = path;
  auto doc = xml::parse(text);
  xml::forEach(*doc, [&](const xml::Node& n) {
    if (n.name != "unit") return;
    ProfUnit u;
    u.id = n.get("id");
    u.ns = n.get("namespace");
    u.nrpnbase = parseInt(n.get("nrpnbase"), -1);
    int index = 0;
    for (const auto& c : n.children) {
      const std::string param = c->get("param");
      // some units repeat their namespace in the param ("Patch/MorphRampRise" in namespace "Patch")
      const bool qualified = !u.ns.empty() && param.compare(0, u.ns.size() + 1, u.ns + "/") == 0;
      const std::string full = u.ns.empty() || qualified ? param : u.ns + "/" + param;
      if (c->name == "nrpn") {
        const int explicitId = parseInt(c->get("id"), -1);
        const int nrpn = explicitId >= 0 ? explicitId : (u.nrpnbase >= 0 ? u.nrpnbase + index : -1);
        if (u.nrpnbase >= 0) u.params.push_back(param);
        ++index;
        if (nrpn >= 0 && !param.empty()) {
          m_nrpnByPath.emplace(full, nrpn);
          m_pathByNrpn.emplace(nrpn, full);
        }
      } else if (c->name == "string") {
        const int sid = parseInt(c->get("id"), -1);
        if (sid >= 0 && !param.empty()) m_stringParam.emplace(sid, full);
      }
    }
    if (u.nrpnbase >= 0 && !u.params.empty()) {   // last definition wins, as in kipr2stream.py
      m_unitByBase[u.nrpnbase] = m_units.size();
      m_units.push_back(std::move(u));
    }
  });
  if (m_nrpnByPath.empty()) { err = "no <nrpn> definitions in " + path; return false; }
  return true;
}

bool FirmwareUi::loadDeviceTexts(const std::string& path, std::string& err) {
  std::string text;
  if (!readFile(path, text)) { err = "cannot read " + path; return false; }
  // <globalconst> carries its value as element text, which MiniXml drops -- scan the raw text.
  // First definition wins: the file redefines some constants in later, device-specific sections.
  size_t i = 0;
  while ((i = text.find("<globalconst id=\"", i)) != std::string::npos) {
    const size_t a = i + 17, b = text.find('"', a);
    const size_t gt = text.find('>', b), lt = text.find('<', gt);
    if (b == std::string::npos || gt == std::string::npos || lt == std::string::npos) break;
    const std::string id = text.substr(a, b - a);
    std::string val = text.substr(gt + 1, lt - gt - 1);
    while (!val.empty() && (val.back() == ' ' || val.back() == '\n' || val.back() == '\r')) val.pop_back();
    const int v = parseInt(val, -1);
    if (v >= 0) m_consts.emplace(id, (uint32_t)v);
    i = lt;
  }
  if (m_consts.empty()) { err = "no colour constants in " + path; return false; }
  return true;
}

void FirmwareUi::loadMatrix(const std::string& path) {
  m_matrixTargets.clear();
  m_matrixModifiers.clear();
  CborDoc doc;
  std::string err;
  if (!fileExists(path) || !loadCbor(path, doc, err)) return;
  std::vector<std::string> names;   // list order
  std::vector<int> nrpns;           // by list position
  for (const cbor::Value* e : doc.elements) {
    const auto& a = e->a;
    const int kind = (int)a[0].i;
    const std::string* name = a.size() > 1 ? doc.str(a[1]) : nullptr;
    if (!name) continue;
    if (kind == kList && *name == "ModMatrixTargetList 8Stomps" && a.back().isArray()) {
      for (const auto& entry : a.back().a)
        if (isElement(entry) && entry.a[0].i == kEntry && entry.a.size() >= 2)
          if (const std::string* t = doc.str(entry.a[1])) names.push_back(*t);
    } else if (kind == kIntTable && *name == "ModMatrixTargetNRPNs 8Stomps") {
      for (size_t k = 2; k < a.size(); ++k) nrpns.push_back(a[k].isInt() ? (int)a[k].i : -1);
    } else if (kind == kCompactList && *name == "ModifierList" && a.size() > 3 && a[2].isInt() && a[3].isInt()) {
      for (int64_t k = 0; k < a[2].i && a[3].i + k < (int64_t)doc.strings.size(); ++k)
        m_matrixModifiers.push_back(doc.strings[(size_t)(a[3].i + k)]);
    }
  }
  if (names.size() != nrpns.size()) return;   // not the layout this was written against
  for (size_t k = 0; k < names.size(); ++k) m_matrixTargets.emplace_back(nrpns[k], names[k]);
}

bool FirmwareUi::loadStomps(const std::string& path, std::string& err) {
  CborDoc doc;
  if (!loadCbor(path, doc, err)) return false;
  for (const cbor::Value* e : doc.elements) {
    const auto& a = e->a;
    const int kind = (int)a[0].i;
    const std::string* name = a.size() > 1 ? doc.str(a[1]) : nullptr;
    if (!name) continue;
    if (kind == kList && (*name == "ClassicTypes" || *name == "ClassicType4DisplayList") && a.back().isArray()) {
      auto& dst = *name == "ClassicTypes" ? m_typeNames : m_typeAbbrev;
      for (const auto& entry : a.back().a) {
        if (isElement(entry) && entry.a[0].i == kEntry && entry.a.size() >= 3 && entry.a[2].isInt()) {
          const std::string* t = doc.str(entry.a[1]);
          if (t) dst.emplace((int)entry.a[2].i, *t);
        }
      }
    } else if (kind == kAlias && a.size() > 2) {
      // [alias name, target parameter, ...]: an effect-specific name for one of the slot's generic
      // parameters (a reverb's "DecayTime" is the slot's "Feedback"); only the target has an NRPN.
      const std::string* target = doc.str(a[2]);
      if (target) m_alias.emplace(*name, *target);
    } else if (kind == kSet) {
      auto& s = m_typeSets[*name];
      for (size_t k = 2; k < a.size(); ++k) if (a[k].isInt()) s.insert((int)a[k].i);
    } else if (kind == kIntTable && (*name == "ColorSetLedType" || *name == "ColorSetDisplayType" ||
                                     *name == "ColorSetSTKLedType")) {
      auto& dst = *name == "ColorSetLedType" ? m_ledColors : *name == "ColorSetDisplayType" ? m_displayColors : m_nominalColors;
      dst.clear();
      for (size_t k = 2; k < a.size(); ++k) dst.push_back(a[k].isInt() ? (uint32_t)a[k].i : 0u);
    } else if (kind == kExpression && name->size() > 9 &&
               name->compare(name->size() - 9, 9, " Selected") == 0 && a.back().isArray()) {
      // "<Name> Selected": [param Type] followed by [in-set S] or [const N] (then "and enabled")
      const auto& toks = a.back().a;
      if (toks.size() >= 2 && isElement(toks[0]) && toks[0].a[0].i == kTokParam && toks[0].a.size() > 1) {
        const std::string* p = doc.str(toks[0].a[1]);
        if (p && *p == "Type" && isElement(toks[1]) && toks[1].a.size() > 1) {
          SelectExpr se;
          if (toks[1].a[0].i == kTokInSet) {
            const std::string* sn = doc.str(toks[1].a[1]);
            if (sn) { se.isSet = true; se.set = *sn; }
          } else if (toks[1].a[0].i == kTokConst && toks[1].a[1].isInt()) {
            se.value = (int)toks[1].a[1].i;
          }
          if (se.isSet || se.value >= 0)
            m_selectExpr.emplace(noSpaces(name->substr(0, name->size() - 9)), se);
        }
      }
    }
  }
  if (m_typeNames.empty()) { err = "no effect type list in " + path; return false; }
  return true;
}

// ---- value display --------------------------------------------------------------------------------

void FirmwareUi::loadTemplates(const std::string& path) {
  std::string text;
  if (!readFile(path, text)) return;
  auto doc = xml::parse(text);
  xml::forEach(*doc, [&](const xml::Node& n) {
    if (n.name != "globaltemplate") return;
    auto& t = m_templates[n.get("id")];
    for (const auto& a : n.attrs) t[a.first] = a.second;
  });
}

const std::vector<std::pair<int, std::string>>* FirmwareUi::listEntries(const std::string& id) const {
  auto it = m_listOrder.find(id);
  return it == m_listOrder.end() ? nullptr : &it->second;
}

std::string FirmwareUi::listText(const std::string& id, int value) const {
  auto l = m_lists.find(id);
  if (l != m_lists.end()) {
    auto e = l->second.find(value);
    if (e != l->second.end()) return e->second;
  }
  if (const auto* o = listEntries(id))
    for (const auto& e : *o) if (e.first == value) return e.second;
  return std::string();
}

void FirmwareUi::loadFormatsCbor(const std::string& path) {
  CborDoc doc;
  std::string err;
  if (!fileExists(path) || !loadCbor(path, doc, err)) return;
  // items: [0] self-describe tag, [1] strings, [2] range table ([min,max,center,default] rows), [3..] trees
  const cbor::Value* ranges = nullptr;
  if (doc.items.size() > 2 && doc.items[2].isArray() && !doc.items[2].a.empty() && doc.items[2].a[0].isArray())
    ranges = &doc.items[2];
  auto rangeAt = [&](const cbor::Value& v, ParamFormat& f) {
    if (!ranges || !v.isInt() || v.i < 0 || (size_t)v.i >= ranges->a.size()) return false;
    const auto& r = ranges->a[(size_t)v.i].a;
    if (r.size() < 3 || !r[0].isInt() || !r[1].isInt() || !r[2].isInt()) return false;
    f.min = (int)r[0].i; f.max = (int)r[1].i; f.center = (int)r[2].i;
    if (r.size() > 3 && r[3].isInt()) f.def = (int)r[3].i;
    return true;
  };
  std::function<void(const cbor::Value&, std::vector<std::string>&)> walk =
      [&](const cbor::Value& n, std::vector<std::string>& chain) {
    if (!isElement(n)) {
      if (n.isArray()) for (const auto& c : n.a) walk(c, chain);
      return;
    }
    const auto& a = n.a;
    const int kind = (int)a[0].i;
    const std::string* name = a.size() > 1 ? doc.str(a[1]) : nullptr;
    bool pushed = false;
    if (kind == kGroup && a.size() > 1) {
      chain.push_back(name ? *name : std::string("*"));   // tagged (templated) group ids: wildcard
      pushed = true;
    } else if (kind == kList && name && a.back().isArray()) {
      std::map<int, std::string> entries;
      std::vector<std::pair<int, std::string>> ordered;
      for (const auto& e : a.back().a) {
        // [entry, text, value] or, with attributes, [entry, text, attrs, value] (e.g. System.xml's LooperStateList;
        // before 2026-11-21 those lists came out empty)
        if (!isElement(e) || e.a[0].i != kEntry || e.a.size() < 3) continue;
        const cbor::Value& val = e.a[2].isInt() ? e.a[2] : e.a.back();
        if (!val.isInt()) continue;
        if (const std::string* t = doc.str(e.a[1])) { entries[(int)val.i] = *t; ordered.emplace_back((int)val.i, *t); }
      }
      if (!entries.empty()) {
        std::string q;
        for (const auto& c : chain) q += c + "/";
        m_lists.emplace(*name, entries);
        m_lists.emplace(q + *name, entries);
        m_listOrder.emplace(*name, ordered);
        m_listOrder.emplace(q + *name, ordered);
      }
    } else if (kind == kCompactList && name && a.size() > 3 && a[2].isInt() && a[3].isInt()) {
      // [name, count, first string]: labels are `count` consecutive string-table entries, values 0..
      std::map<int, std::string> entries;
      for (int64_t k = 0; k < a[2].i && a[3].i + k < (int64_t)doc.strings.size(); ++k)
        entries[(int)k] = doc.strings[(size_t)(a[3].i + k)];
      if (!entries.empty()) {
        std::string q;
        for (const auto& c : chain) q += c + "/";
        m_lists.emplace(*name, entries);
        m_lists.emplace(q + *name, entries);
      }
    } else if ((kind == kParam || kind == kAlias) && name && a.size() > 3) {
      FmtEntry e;
      e.chain = chain;
      size_t k = 3;
      if (kind == kParam) {
        e.hasRange = rangeAt(a[2], e.f);
      } else {
        if (const std::string* t = doc.str(a[2])) { e.aliasOf = *t; m_alias.emplace(*name, *t); }
        const int flags = a[3].isInt() ? (int)a[3].i : 0;
        k = 4;
        if ((flags & 16) && a.size() > 4 && a[4].isInt()) { e.centerOverride = (int)a[4].i; k = 5; }
      }
      for (; k < a.size(); ++k)
        if (a[k].isInt())
          if (const std::string* t = doc.str(a[k])) if (!t->empty()) e.strings.push_back(*t);
      m_fmt[*name].push_back(std::move(e));
    }
    for (size_t k = 1; k < a.size(); ++k)
      if (a[k].isArray()) for (const auto& c : a[k].a) walk(c, chain);
    if (pushed) chain.pop_back();
  };
  for (size_t i = 3; i < doc.items.size(); ++i) {
    std::vector<std::string> chain;
    walk(doc.items[i], chain);
  }
}

void FirmwareUi::loadFormatsXml(const std::string& path) {
  std::string text;
  if (!readFile(path, text)) return;
  auto doc = xml::parse(text);
  std::function<void(const xml::Node&, std::vector<std::string>&)> walk = [&](const xml::Node& n, std::vector<std::string>& chain) {
    for (const auto& cp : n.children) {
      const xml::Node& c = *cp;
      if (c.name == "group") {
        // "Model <x>" groups hold per-model variants of the same global parameters, not a namespace.
        // The rack and the head are the "Classic" model; the other models' definitions are skipped.
        const std::string id = c.get("id", "*");
        if (id.compare(0, 6, "Model ") == 0) {
          if (id == "Model Classic") walk(c, chain);
          continue;
        }
        chain.push_back(id);
        walk(c, chain);
        chain.pop_back();
        continue;
      }
      if (c.name == "list") {
        std::map<int, std::string> entries;
        for (const auto& e : c.children)
          if (e->name == "entry") entries[parseInt(e->get("value", e->get("index")), 0)] = e->trimmedText();
        if (!entries.empty()) {
          std::string q;
          for (const auto& g : chain) q += g + "/";
          m_lists.emplace(c.get("id"), entries);
          m_lists.emplace(q + c.get("id"), entries);
        }
        continue;
      }
      if (c.name == "param" && !c.get("id").empty()) {
        // attributes, falling back through the globaltemplate chain (ref=)
        auto attr = [&](const char* key) -> std::string {
          if (const std::string* v = c.attr(key)) return *v;
          std::string ref = c.get("ref");
          for (int depth = 0; depth < 8 && !ref.empty(); ++depth) {
            auto it = m_templates.find(ref);
            if (it == m_templates.end()) break;
            auto v = it->second.find(key);
            if (v != it->second.end()) return v->second;
            auto r = it->second.find("ref");
            ref = r == it->second.end() ? std::string() : r->second;
          }
          return {};
        };
        FmtEntry e;
        e.chain = chain;
        const int mn = parseInt(attr("min"), INT32_MIN), mx = parseInt(attr("max"), INT32_MIN);
        if (mn != INT32_MIN && mx != INT32_MIN) {
          e.hasRange = true;
          e.f.min = mn; e.f.max = mx;
          const int ce = parseInt(attr("center"), INT32_MIN);
          e.f.center = ce == INT32_MIN ? mn : ce;
          const int de = parseInt(attr("default"), INT32_MIN);
          if (de != INT32_MIN) e.f.def = de;
        }
        if (!attr("display").empty()) e.strings.push_back(attr("display"));
        if (!attr("list").empty()) e.strings.push_back(attr("list"));
        m_fmt[c.get("id")].push_back(std::move(e));
        continue;
      }
      walk(c, chain);
    }
  };
  std::vector<std::string> chain;
  walk(*doc, chain);
}

void FirmwareUi::resolveFormats() {
  // classify the collected strings now that every list is known
  for (auto& kv : m_fmt)
    for (auto& e : kv.second)
      for (const auto& t : e.strings) {
        if (isDisplayRule(t)) e.f.display = t;
        else if (m_lists.count(t)) e.f.list = t;
      }
  // aliases take the generic parameter's range (and rule/list unless they declare their own)
  for (auto& kv : m_fmt)
    for (auto& e : kv.second) {
      if (e.aliasOf.empty()) continue;
      auto it = m_fmt.find(e.aliasOf);
      if (it == m_fmt.end()) continue;
      const FmtEntry* best = nullptr;
      for (const auto& t : it->second)
        if (t.aliasOf.empty() && t.hasRange && (!best || t.chain == e.chain)) best = &t;
      if (!best) continue;
      const std::string disp = e.f.display, list = e.f.list;
      e.f = best->f;
      e.hasRange = true;
      if (!disp.empty()) e.f.display = disp;
      if (!list.empty()) e.f.list = list;
      if (e.centerOverride >= 0) e.f.center = e.centerOverride;
    }
}

const FirmwareUi::FmtEntry* FirmwareUi::findFmt(const std::string& path) const {
  const auto seg = splitPath(path);
  if (seg.empty()) return nullptr;
  auto it = m_fmt.find(seg.back());
  if (it == m_fmt.end()) {
    // not defined under this name: an alias of a generic parameter may be (DecayTime -> Feedback)
    auto al = m_alias.find(seg.back());
    if (al == m_alias.end()) return nullptr;
    it = m_fmt.find(al->second);
    if (it == m_fmt.end()) return nullptr;
  }
  // the definition whose group chain matches the most trailing path segments (all of its chain)
  const FmtEntry* best = nullptr;
  int bestScore = -1;
  for (const auto& e : it->second) {
    if (!e.hasRange && e.f.list.empty() && e.f.display.empty()) continue;
    const size_t n = e.chain.size();
    if (n > seg.size() - 1) continue;
    bool ok = true;
    int score = 0;
    for (size_t k = 0; k < n && ok; ++k) {
      const std::string& want = e.chain[n - 1 - k];
      const std::string& have = seg[seg.size() - 2 - k];
      if (want == "*" || want == have) ++score;
      else ok = false;
    }
    if (ok && score > bestScore) { best = &e; bestScore = score; }
  }
  return best;
}

const ParamFormat* FirmwareUi::paramFormat(const std::string& path) const {
  const FmtEntry* e = findFmt(path);
  return e ? &e->f : nullptr;
}

std::string FirmwareUi::formatValue(const std::string& path, int v, bool* exact) const {
  if (exact) *exact = true;
  char buf[64];
  const ParamFormat* pf = paramFormat(path);
  ParamFormat f = pf ? *pf : ParamFormat();
  if (!f.list.empty()) {
    auto l = m_lists.find(f.list);
    if (l != m_lists.end()) {
      auto e = l->second.find(v);
      if (e != l->second.end()) return e->second;
    }
  }
  std::string out;
  if (pf && m_arm.format(f, v, out)) return out;
  // no rule we can reproduce (or its tables are not loaded): a 0..10 / -5..+5 approximation
  if (exact) *exact = false;
  ParamFormat g = f;
  g.display = "Ten:1";
  if (m_arm.format(g, v, out)) return out;
  snprintf(buf, sizeof buf, "%.1f", v * 10.0 / 16383.0);
  return buf;
}

const View* FirmwareUi::view(const std::string& id) const {
  auto it = m_viewIndex.find(id);
  return it == m_viewIndex.end() ? nullptr : &m_views[it->second];
}

std::string FirmwareUi::viewForType(int typeId) const {
  if (typeId <= 0) return {};
  for (const auto& v : m_views) {
    if (v.id.compare(0, 6, "stomp_") != 0) continue;
    const std::string key = noSpaces(v.id.substr(6));
    auto it = m_selectExpr.find(key);
    if (it != m_selectExpr.end()) {
      const SelectExpr& se = it->second;
      if (se.isSet ? typeInSet(typeId, se.set) : se.value == typeId) return v.id;
    } else if (typeInSet(typeId, v.id.substr(6))) {
      return v.id;
    }
  }
  return {};
}

int FirmwareUi::selectedMatches(const std::string& name, int typeId) const {
  auto it = m_selectExpr.find(noSpaces(name));
  if (it == m_selectExpr.end()) return -1;
  return (it->second.isSet ? typeInSet(typeId, it->second.set) : it->second.value == typeId) ? 1 : 0;
}

int FirmwareUi::nrpnFor(const std::string& path) const {
  auto it = m_nrpnByPath.find(path);
  if (it != m_nrpnByPath.end()) return it->second;
  const size_t slash = path.rfind('/');
  if (slash == std::string::npos) return -1;
  auto al = m_alias.find(path.substr(slash + 1));
  if (al == m_alias.end()) return -1;
  it = m_nrpnByPath.find(path.substr(0, slash + 1) + al->second);
  return it == m_nrpnByPath.end() ? -1 : it->second;
}
std::string FirmwareUi::pathFor(int nrpn) const {
  auto it = m_pathByNrpn.find(nrpn);
  return it == m_pathByNrpn.end() ? std::string() : it->second;
}
int FirmwareUi::unitBase(int nrpn) const {
  auto it = m_unitByBase.upper_bound(nrpn);
  if (it == m_unitByBase.begin()) return -1;
  --it;
  return nrpn < it->first + (int)m_units[it->second].params.size() ? it->first : -1;
}

int FirmwareUi::unitSize(int nrpnbase) const {
  auto it = m_unitByBase.find(nrpnbase);
  return it == m_unitByBase.end() ? 0 : (int)m_units[it->second].params.size();
}
const std::vector<std::string>* FirmwareUi::unitParams(int nrpnbase) const {
  auto it = m_unitByBase.find(nrpnbase);
  return it == m_unitByBase.end() ? nullptr : &m_units[it->second].params;
}
std::string FirmwareUi::stringParam(int stringId) const {
  auto it = m_stringParam.find(stringId);
  return it == m_stringParam.end() ? std::string() : it->second;
}
std::string FirmwareUi::typeName(int typeId) const {
  auto it = m_typeNames.find(typeId);
  return it == m_typeNames.end() ? std::string() : it->second;
}
std::string FirmwareUi::typeAbbrev(int typeId) const {
  auto it = m_typeAbbrev.find(typeId);
  return it == m_typeAbbrev.end() ? std::string() : it->second;
}
bool FirmwareUi::typeInSet(int typeId, const std::string& set) const {
  auto it = m_typeSets.find(set);
  return it != m_typeSets.end() && it->second.count(typeId);
}
// The colour tables (ColorSetLedType / ColorSetDisplayType / ColorSetSTKLedType, indexed by type id) have
// 183 entries in 14.2.x: types 0..182. Effects added later have larger ids -- Ionosphere Reverb 183, Spring
// Reverb 193 -- and got no colour, so their LED never lit and the rig page's effect chain showed them as off
// even while they were on (2026-11-19: a DLY slot holding Spring Reverb, as in the Profiling 2.0 pack's Soft
// Egg rig, had a dark LED while ON/OFF on its page said "On"; PanelModel::Rebuild lights only colours > 1).
// How the ARM resolves an id past the end of its table is not known (not disassembled). The firmware data does
// say which colour family such a type belongs to: Stomps.xml's "*ColorSet" sets (ReverbColorSet lists 64,
// 177-184 and 193; DelayColorSet, GateColorSet...). So an id outside a table takes the colour of a member of
// the same colour set that is inside it -- the colour most of those members have (all reverbs in the table
// are the same green; DelayColorSet mixes two greens). This is an inference from the data, not a value read
// from the ARM; ids that are in no colour set stay 0.
uint32_t FirmwareUi::colorOf(const std::vector<uint32_t>& table, int typeId) const {
  if (typeId < 0) return 0u;
  if ((size_t)typeId < table.size()) return table[(size_t)typeId];
  for (const auto& kv : m_typeSets) {
    const std::string& n = kv.first;
    if (n.size() < 8 || n.compare(n.size() - 8, 8, "ColorSet") != 0 || !kv.second.count(typeId)) continue;
    std::map<uint32_t, int> votes;
    for (int t : kv.second)
      if (t > 0 && (size_t)t < table.size() && table[(size_t)t] > 1) ++votes[table[(size_t)t]];
    uint32_t best = 0u;
    int most = 0;
    for (const auto& v : votes) if (v.second > most) { most = v.second; best = v.first; }
    if (most) return best;
  }
  return 0u;
}
uint32_t FirmwareUi::typeLedColor(int typeId) const { return colorOf(m_ledColors, typeId); }
uint32_t FirmwareUi::typeDisplayColor(int typeId) const { return colorOf(m_displayColors, typeId); }
uint32_t FirmwareUi::typeScreenColor(int typeId) const {
  const uint32_t c = colorOf(m_nominalColors, typeId);
  return c > 1 ? c : typeLedColor(typeId);
}
uint32_t FirmwareUi::ledConst(const std::string& name, uint32_t def) const {
  auto it = m_consts.find(name);
  return it == m_consts.end() ? def : it->second;
}

}  // namespace kernamp
