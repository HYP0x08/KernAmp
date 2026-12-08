// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// MiniXml: a tiny, dependency-free XML DOM reader for the firmware's plain-text resource files
// (ProfilerViews.xml, ProfMIDI.xml, ProfilerDeviceTexts.xml ...) that the user unpacks from their
// own update file. Elements, attributes and (trimmed) direct text content -- list entries carry their
// label as text (`<entry value="0">Off</entry>`). Deliberately forgiving: the firmware files contain constructs a strict
// parser rejects -- e.g. `<!x-globalconst ...>...</globalconst-x>` used as a "commented out" element --
// so `<!...>` is skipped as a declaration and a close tag that does not match any open element is
// ignored instead of failing the whole file.
#pragma once

#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace kernamp { namespace xml {

struct Node {
  std::string name;
  std::vector<std::pair<std::string, std::string>> attrs;
  std::vector<std::unique_ptr<Node>> children;
  Node* parent = nullptr;
  std::string text;   // concatenated direct character data, entity-decoded (whitespace kept)

  std::string trimmedText() const {
    size_t a = 0, b = text.size();
    while (a < b && (text[a] == ' ' || text[a] == '\t' || text[a] == '\r' || text[a] == '\n')) ++a;
    while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\t' || text[b - 1] == '\r' || text[b - 1] == '\n')) --b;
    return text.substr(a, b - a);
  }

  const std::string* attr(const char* key) const {
    for (const auto& a : attrs) if (a.first == key) return &a.second;
    return nullptr;
  }
  std::string get(const char* key, const std::string& def = {}) const {
    const std::string* v = attr(key);
    return v ? *v : def;
  }
};

namespace detail {
inline void appendUtf8(std::string& out, unsigned cp) {
  if (cp < 0x80) out += char(cp);
  else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
  else { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
}
// The firmware files declare iso-8859-1; bytes >= 0x80 are re-encoded as UTF-8 so the UI layer
// only ever sees UTF-8.
inline std::string decodeValue(const char* s, size_t n, bool latin1) {
  std::string out;
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    const unsigned char c = (unsigned char)s[i];
    if (c == '&') {
      size_t j = i + 1;
      while (j < n && s[j] != ';' && j - i < 10) ++j;
      if (j < n && s[j] == ';') {
        const std::string ent(s + i + 1, j - i - 1);
        unsigned cp = 0; bool ok = true;
        if (ent == "amp") cp = '&'; else if (ent == "lt") cp = '<'; else if (ent == "gt") cp = '>';
        else if (ent == "quot") cp = '"'; else if (ent == "apos") cp = '\'';
        else if (ent.size() > 1 && ent[0] == '#')
          cp = (unsigned)strtoul(ent.c_str() + (ent[1] == 'x' ? 2 : 1), nullptr, ent[1] == 'x' ? 16 : 10);
        else ok = false;
        if (ok) { appendUtf8(out, cp); i = j; continue; }
      }
      out += '&';
    } else if (c >= 0x80 && latin1) {
      appendUtf8(out, c);
    } else {
      out += char(c);
    }
  }
  return out;
}
inline bool isNameChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
         c == '.' || c == ':';
}
}  // namespace detail

// Parses `text` into a synthetic root node whose children are the document's top-level elements.
// Never throws; malformed input yields whatever was parsed up to that point.
inline std::unique_ptr<Node> parse(const std::string& text) {
  auto root = std::make_unique<Node>();
  root->name = "#document";
  const bool latin1 = text.find("iso-8859-1") != std::string::npos || text.find("ISO-8859-1") != std::string::npos;
  Node* cur = root.get();
  const char* s = text.data();
  const size_t n = text.size();
  size_t i = 0;
  while (i < n) {
    if (s[i] != '<') {
      size_t j = text.find('<', i);
      if (j == std::string::npos) j = n;
      if (cur != root.get()) cur->text += detail::decodeValue(s + i, j - i, latin1);
      i = j;
      continue;
    }
    if (text.compare(i, 4, "<!--") == 0) {
      const size_t e = text.find("-->", i + 4);
      i = e == std::string::npos ? n : e + 3;
      continue;
    }
    if (text.compare(i, 9, "<![CDATA[") == 0) {
      const size_t e = text.find("]]>", i + 9);
      i = e == std::string::npos ? n : e + 3;
      continue;
    }
    if (i + 1 < n && (s[i + 1] == '?' || s[i + 1] == '!')) {
      const size_t e = text.find('>', i + 2);
      i = e == std::string::npos ? n : e + 1;
      continue;
    }
    if (i + 1 < n && s[i + 1] == '/') {  // close tag
      size_t j = i + 2;
      while (j < n && detail::isNameChar(s[j])) ++j;
      const std::string name(s + i + 2, j - i - 2);
      for (Node* p = cur; p && p != root.get(); p = p->parent)
        if (p->name == name) { cur = p->parent; break; }
      const size_t e = text.find('>', j);
      i = e == std::string::npos ? n : e + 1;
      continue;
    }
    // open tag
    size_t j = i + 1;
    while (j < n && detail::isNameChar(s[j])) ++j;
    if (j == i + 1) { ++i; continue; }
    auto node = std::make_unique<Node>();
    node->name.assign(s + i + 1, j - i - 1);
    node->parent = cur;
    bool selfClose = false;
    while (j < n) {
      while (j < n && (s[j] == ' ' || s[j] == '\t' || s[j] == '\r' || s[j] == '\n')) ++j;
      if (j >= n) break;
      if (s[j] == '/') { selfClose = true; ++j; continue; }
      if (s[j] == '>') { ++j; break; }
      size_t k = j;
      while (k < n && detail::isNameChar(s[k])) ++k;
      if (k == j) { ++j; continue; }
      std::string key(s + j, k - j);
      while (k < n && (s[k] == ' ' || s[k] == '\t' || s[k] == '\r' || s[k] == '\n')) ++k;
      std::string val;
      if (k < n && s[k] == '=') {
        ++k;
        while (k < n && (s[k] == ' ' || s[k] == '\t' || s[k] == '\r' || s[k] == '\n')) ++k;
        if (k < n && (s[k] == '"' || s[k] == '\'')) {
          const char q = s[k];
          const size_t e = text.find(q, k + 1);
          const size_t end = e == std::string::npos ? n : e;
          val = detail::decodeValue(s + k + 1, end - k - 1, latin1);
          k = end + 1;
        }
      }
      node->attrs.emplace_back(std::move(key), std::move(val));
      j = k;
    }
    Node* raw = node.get();
    cur->children.push_back(std::move(node));
    if (!selfClose) cur = raw;
    i = j;
  }
  return root;
}

// Depth-first visit of every element below `n` (excluding n itself).
template <typename F>
inline void forEach(const Node& n, F&& f) {
  for (const auto& c : n.children) { f(*c); forEach(*c, f); }
}

}}  // namespace kernamp::xml
