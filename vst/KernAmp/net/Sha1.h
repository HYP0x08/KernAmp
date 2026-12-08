// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// Sha1: FIPS 180-1 SHA-1 of a byte buffer, plus the hex form Rig Manager keys its rig cache with.
//
// Rig Manager's "hash" of a rig/preset (the `hash` column of its sync databases, the 4th field of a
// protocol3 element list entry) is `hex(sha1(data))` computed by its own SQL function (Kemper::doHash,
// connectivity 0x3cd0c). That function prints the five 32-bit digest words in LITTLE-endian byte order:
// FactoryContent.db row 3 has hash 0074EB8C4BA2C9C5DC8F99066E9C8190ECB582F6 while `shasum` of the same
// blob gives 8ceb7400c5c9a24b06998fdc90819c6ef682b5ec -- the same words, bytes reversed (checked
// 2026-11-19). RmHash() reproduces that so the hashes we announce match what RM computes itself.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace kernamp { namespace rmnet {

inline std::array<uint32_t, 5> Sha1Words(const uint8_t* data, size_t len) {
  uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
  auto rol = [](uint32_t x, int n) { return (x << n) | (x >> (32 - n)); };
  const uint64_t bits = (uint64_t)len * 8;
  std::vector<uint8_t> m(data, data + len);
  m.push_back(0x80);
  while (m.size() % 64 != 56) m.push_back(0);
  for (int s = 56; s >= 0; s -= 8) m.push_back((uint8_t)(bits >> s));
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i)
      w[i] = (uint32_t)m[off + 4 * i] << 24 | (uint32_t)m[off + 4 * i + 1] << 16 | (uint32_t)m[off + 4 * i + 2] << 8 |
             m[off + 4 * i + 3];
    for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
      uint32_t f, k;
      if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999u; }
      else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
      else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
      else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
      const uint32_t t = rol(a, 5) + f + e + k + w[i];
      e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
  }
  return {h[0], h[1], h[2], h[3], h[4]};
}

// Plain SHA-1 hex (lowercase, big-endian words) -- what `shasum` prints.
inline std::string Sha1Hex(const uint8_t* data, size_t len) {
  static const char* hx = "0123456789abcdef";
  std::string s;
  for (uint32_t w : Sha1Words(data, len))
    for (int sh = 24; sh >= 0; sh -= 8) { const uint8_t b = (uint8_t)(w >> sh); s += hx[b >> 4]; s += hx[b & 15]; }
  return s;
}

// Rig Manager's hash: uppercase hex, each digest word little-endian (see the header comment).
inline std::string RmHash(const uint8_t* data, size_t len) {
  static const char* hx = "0123456789ABCDEF";
  std::string s;
  for (uint32_t w : Sha1Words(data, len))
    for (int sh = 0; sh <= 24; sh += 8) { const uint8_t b = (uint8_t)(w >> sh); s += hx[b >> 4]; s += hx[b & 15]; }
  return s;
}
inline std::string RmHash(const std::vector<uint8_t>& v) { return RmHash(v.data(), v.size()); }

}}  // namespace kernamp::rmnet
