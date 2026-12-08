// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Cbor: a minimal RFC 8949 decoder (all major types, indefinite lengths, tags) for the firmware's
// CBOR-encoded "*.xml" resources. Those files are a compact form of the same XML schema the plain files
// use: a self-describe tag, a version, a string table, and a tree of arrays whose first element is an
// element-kind number and whose other elements are string-table indices, integers or child arrays.
// This header only decodes CBOR; FirmwareUi.cpp interprets the tree.
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace kernamp { namespace cbor {

struct Value {
  enum class Type { Int, Bytes, Text, Array, Map, Tag, Simple, Float, Invalid };
  Type type = Type::Invalid;
  int64_t i = 0;          // Int (negative ints included), Tag number, Simple value
  double f = 0;           // Float
  std::string s;          // Text / Bytes
  std::vector<Value> a;   // Array items; Map as k,v,k,v...; Tag: a[0] is the tagged item

  bool isInt() const { return type == Type::Int; }
  bool isArray() const { return type == Type::Array; }
  bool isText() const { return type == Type::Text; }
};

class Reader {
 public:
  Reader(const uint8_t* p, size_t n) : m_p(p), m_n(n) {}
  bool atEnd() const { return m_i >= m_n; }
  bool ok() const { return m_ok; }

  // Decodes one item; on malformed input sets ok()=false and returns an Invalid value.
  Value read(int depth = 0) {
    Value v;
    if (depth > 256 || m_i >= m_n) { m_ok = false; return v; }
    const uint8_t ib = m_p[m_i++];
    const int mt = ib >> 5, ai = ib & 31;
    if (mt == 7) {
      if (ai == 25 || ai == 26 || ai == 27) {
        v.type = Value::Type::Float;
        if (ai == 25) { const uint16_t h = (uint16_t)arg(25); v.f = half(h); }
        else if (ai == 26) { const uint32_t b = (uint32_t)arg(26); float x; memcpy(&x, &b, 4); v.f = x; }
        else { const uint64_t b = arg(27); double x; memcpy(&x, &b, 8); v.f = x; }
        return v;
      }
      v.type = Value::Type::Simple;
      v.i = ai < 24 ? ai : (int64_t)arg(ai);
      return v;
    }
    const bool indef = ai == 31;
    const uint64_t n = indef ? 0 : arg(ai);
    if (!m_ok) return Value();
    switch (mt) {
      case 0: v.type = Value::Type::Int; v.i = (int64_t)n; break;
      case 1: v.type = Value::Type::Int; v.i = -1 - (int64_t)n; break;
      case 2: case 3:
        v.type = mt == 2 ? Value::Type::Bytes : Value::Type::Text;
        if (indef) {
          while (m_i < m_n && m_p[m_i] != 0xFF) { Value c = read(depth + 1); v.s += c.s; if (!m_ok) break; }
          ++m_i;
        } else {
          if (n > m_n - m_i) { m_ok = false; return Value(); }
          v.s.assign((const char*)m_p + m_i, (size_t)n);
          m_i += (size_t)n;
        }
        break;
      case 4: case 5: {
        v.type = mt == 4 ? Value::Type::Array : Value::Type::Map;
        const uint64_t count = mt == 5 && !indef ? n * 2 : n;
        if (indef) {
          while (m_i < m_n && m_p[m_i] != 0xFF) { v.a.push_back(read(depth + 1)); if (!m_ok) return Value(); }
          ++m_i;
        } else {
          if (count > m_n - m_i) { m_ok = false; return Value(); }   // every item needs >= 1 byte
          v.a.reserve((size_t)count);
          for (uint64_t k = 0; k < count; ++k) { v.a.push_back(read(depth + 1)); if (!m_ok) return Value(); }
        }
        break;
      }
      case 6: v.type = Value::Type::Tag; v.i = (int64_t)n; v.a.push_back(read(depth + 1)); break;
    }
    return v;
  }

 private:
  uint64_t arg(int ai) {
    auto need = [&](size_t k) { if (m_n - m_i < k) { m_ok = false; return false; } return true; };
    if (ai < 24) return (uint64_t)ai;
    uint64_t v = 0;
    const size_t k = ai == 24 ? 1 : ai == 25 ? 2 : ai == 26 ? 4 : ai == 27 ? 8 : 0;
    if (k == 0 || !need(k)) { m_ok = false; return 0; }
    for (size_t j = 0; j < k; ++j) v = (v << 8) | m_p[m_i++];
    return v;
  }
  static double half(uint16_t h) {
    const int e = (h >> 10) & 0x1F, m = h & 0x3FF;
    const double s = (h & 0x8000) ? -1.0 : 1.0;
    if (e == 0) return s * m / 16777216.0;
    if (e == 31) return m ? 0.0 : s * 1e300;
    return s * (1.0 + m / 1024.0) * double(1u << e) / 32768.0;
  }
  const uint8_t* m_p;
  size_t m_n, m_i = 0;
  bool m_ok = true;
};

}}  // namespace kernamp::cbor
