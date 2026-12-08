// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "net/RmCbor.h"

#include <cstdio>

namespace kernamp { namespace rmnet {

namespace {

constexpr int kMaxDepth = 32;
constexpr uint64_t kMaxLen = 16u << 20;   // 16 MB: a rig track is ~10 kB, anything near this is garbage

// >0 consumed, 0 need more, <0 malformed
long decodeAt(const uint8_t* p, size_t n, CborValue& v, int depth) {
  if (depth > kMaxDepth) return -1;
  if (n == 0) return 0;
  const uint8_t ib = p[0];
  const int mt = ib >> 5, ai = ib & 31;
  size_t pos = 1;
  uint64_t arg = 0;
  bool wide = false;
  if (ai < 24) {
    arg = (uint64_t)ai;
  } else if (ai <= 27) {
    const size_t w = (size_t)1 << (ai - 24);
    if (n < 1 + w) return 0;
    for (size_t k = 0; k < w; ++k) arg = (arg << 8) | p[1 + k];
    pos += w;
    wide = ai == 27;
  } else {
    return -1;   // indefinite lengths / reserved: protocol3 does not use them
  }
  switch (mt) {
    case 0: v.type = CborValue::Type::Int; v.i = (int64_t)arg; v.wide = wide; return (long)pos;
    case 1: v.type = CborValue::Type::Int; v.i = -1 - (int64_t)arg; v.wide = wide; return (long)pos;
    case 2:
    case 3: {
      if (arg > kMaxLen) return -1;
      if (n - pos < arg) return 0;
      v.type = mt == 2 ? CborValue::Type::Bytes : CborValue::Type::Text;
      v.s.assign((const char*)p + pos, (size_t)arg);
      return (long)(pos + arg);
    }
    case 4: {
      if (arg > 65536) return -1;
      v.type = CborValue::Type::Array;
      v.a.clear();
      v.a.reserve((size_t)arg);
      for (uint64_t k = 0; k < arg; ++k) {
        CborValue item;
        const long r = decodeAt(p + pos, n - pos, item, depth + 1);
        if (r <= 0) return r;
        pos += (size_t)r;
        v.a.push_back(std::move(item));
      }
      return (long)pos;
    }
    case 6: {
      v.type = CborValue::Type::Tag;
      v.i = (int64_t)arg;
      v.a.assign(1, CborValue());
      const long r = decodeAt(p + pos, n - pos, v.a[0], depth + 1);
      if (r <= 0) return r;
      return (long)(pos + (size_t)r);
    }
    case 7:
      if (ai < 24) { v.type = CborValue::Type::Simple; v.i = ai; return (long)pos; }
      return -1;   // floats: unused
    default:
      return -1;   // maps: unused
  }
}

void dumpTo(const CborValue& v, std::string& o) {
  char buf[64];
  switch (v.type) {
    case CborValue::Type::Int:
      snprintf(buf, sizeof buf, "%lld%s", (long long)v.i, v.wide ? "u" : "");
      o += buf;
      break;
    case CborValue::Type::Text:
      o += '"';
      for (char c : v.s) o += (c >= 32 && c < 127) ? c : '.';
      o += '"';
      break;
    case CborValue::Type::Bytes: {
      snprintf(buf, sizeof buf, "h'%zu:", v.s.size());
      o += buf;
      for (size_t k = 0; k < v.s.size() && k < 24; ++k) {
        snprintf(buf, sizeof buf, "%02x", (uint8_t)v.s[k]);
        o += buf;
      }
      if (v.s.size() > 24) o += "..";
      o += '\'';
      break;
    }
    case CborValue::Type::Array:
      o += '[';
      for (size_t k = 0; k < v.a.size(); ++k) {
        if (k) o += ", ";
        dumpTo(v.a[k], o);
      }
      o += ']';
      break;
    case CborValue::Type::Tag:
      snprintf(buf, sizeof buf, "%lld(", (long long)v.i);
      o += buf;
      if (!v.a.empty()) dumpTo(v.a[0], o);
      o += ')';
      break;
    case CborValue::Type::Simple:
      snprintf(buf, sizeof buf, "simple(%lld)", (long long)v.i);
      o += buf;
      break;
    default:
      o += "?";
  }
}

}  // namespace

long CborDecode(const uint8_t* p, size_t n, CborValue& out) {
  out = CborValue();
  return decodeAt(p, n, out, 0);
}

std::string CborValue::Dump() const {
  std::string o;
  dumpTo(*this, o);
  return o;
}

void CborWriter::head(int major, uint64_t v) {
  const uint8_t m = (uint8_t)(major << 5);
  if (v < 24) {
    m_b.push_back((uint8_t)(m | v));
  } else if (v <= 0xff) {
    m_b.push_back(m | 24);
    m_b.push_back((uint8_t)v);
  } else if (v <= 0xffff) {
    m_b.push_back(m | 25);
    m_b.push_back((uint8_t)(v >> 8));
    m_b.push_back((uint8_t)v);
  } else if (v <= 0xffffffffull) {
    m_b.push_back(m | 26);
    for (int s = 24; s >= 0; s -= 8) m_b.push_back((uint8_t)(v >> s));
  } else {
    m_b.push_back(m | 27);
    for (int s = 56; s >= 0; s -= 8) m_b.push_back((uint8_t)(v >> s));
  }
}

CborWriter& CborWriter::UInt64(uint64_t v) {
  m_b.push_back(0x1b);
  for (int s = 56; s >= 0; s -= 8) m_b.push_back((uint8_t)(v >> s));
  return *this;
}

}}  // namespace kernamp::rmnet
