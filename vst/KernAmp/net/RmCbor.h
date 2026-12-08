// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RmCbor: the CBOR subset Rig Manager's "protocol3" uses on its TCP link (research/rm_net/PROTOCOL.md),
// as a streaming decoder (TCP hands us arbitrary fragments: the 2026-11-19 capture shows a lone `c1`
// arriving before the rest of its message) and an encoder.
//
// Why not panel/Cbor.h: that reader decodes complete resource files and cannot tell "truncated, wait for
// more bytes" from "malformed". Here the difference decides whether a session lives or is dropped.
//
// Integer widths matter on the wire. Rig Manager's decoder (gobosh::cbor, connectivity 0x5f444) reports
// an unsigned integer as an `int` (Profiler::Value variant 1, checkFormat letter 'i') unless it was
// encoded with the 8-byte form 0x1b (or does not fit in 31 bits) -- only then it is an `unsigned long long`
// (variant 2, letter 'u'). Its message checks are strict ("iiux": element ids MUST be 'u'), and a wrong
// width makes it silently skip the message. So the encoder has UInt64() for 'u' fields (always 0x1b) and
// Int() for everything else (shortest form).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kernamp { namespace rmnet {

struct CborValue {
  enum class Type { Int, Bytes, Text, Array, Tag, Simple, Invalid };
  Type type = Type::Invalid;
  int64_t i = 0;                 // Int (negative included), Tag number, Simple value
  bool wide = false;             // Int encoded with the 8-byte form (Rig Manager's 'u')
  std::string s;                 // Text / Bytes
  std::vector<CborValue> a;      // Array items; Tag: a[0] is the tagged item

  bool isInt() const { return type == Type::Int; }
  bool isArray() const { return type == Type::Array; }
  bool isText() const { return type == Type::Text; }
  bool isBytes() const { return type == Type::Bytes; }
  bool isTag() const { return type == Type::Tag; }
  bool isBool() const { return type == Type::Simple && (i == 20 || i == 21); }   // i == 21: true
  std::string Dump() const;      // compact diagnostic notation, e.g. 1([1, 16899, 0])
};

// Decodes one complete item from the front of [p, p+n).
// Returns >0: bytes consumed (item complete); 0: need more bytes; <0: malformed.
// Maps and floats are not used by protocol3 and are rejected as malformed.
long CborDecode(const uint8_t* p, size_t n, CborValue& out);

class CborWriter {
 public:
  CborWriter& Tag(uint64_t t) { head(6, t); return *this; }
  CborWriter& Array(uint64_t n) { head(4, n); return *this; }
  CborWriter& Int(int64_t v) { if (v >= 0) head(0, (uint64_t)v); else head(1, (uint64_t)(-1 - v)); return *this; }
  CborWriter& UInt64(uint64_t v);                   // always 0x1b + 8 bytes (Rig Manager's 'u')
  CborWriter& Text(const std::string& s) { head(3, s.size()); m_b.insert(m_b.end(), s.begin(), s.end()); return *this; }
  CborWriter& Bytes(const uint8_t* p, size_t n) { head(2, n); m_b.insert(m_b.end(), p, p + n); return *this; }
  CborWriter& Bytes(const std::vector<uint8_t>& v) { return Bytes(v.data(), v.size()); }
  // false / true (simple values 20 / 21): Profiler::Value variant 0, e.g. DeviceManagement's [0x70, bool]
  CborWriter& Bool(bool b) { m_b.push_back(b ? 0xf5 : 0xf4); return *this; }
  const std::vector<uint8_t>& Data() const { return m_b; }
  std::vector<uint8_t> Take() { std::vector<uint8_t> r; r.swap(m_b); return r; }

 private:
  void head(int major, uint64_t v);
  std::vector<uint8_t> m_b;
};

}}  // namespace kernamp::rmnet
