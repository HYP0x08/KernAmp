// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "MiniSqlite.h"

#include <cstring>
#include <fstream>
#include <iterator>

namespace kernamp {

namespace {

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

// SQLite varint: 1..9 bytes, big-endian 7-bit groups, the 9th byte contributes 8 bits
size_t varint(const uint8_t* p, const uint8_t* end, uint64_t& v) {
  v = 0;
  for (size_t i = 0; i < 9 && p + i < end; ++i) {
    if (i == 8) { v = (v << 8) | p[i]; return 9; }
    v = (v << 7) | (p[i] & 0x7F);
    if (!(p[i] & 0x80)) return i + 1;
  }
  return 0;
}

bool decodeRecord(const std::vector<uint8_t>& rec, std::vector<SqlValue>& cols) {
  const uint8_t* p = rec.data();
  const uint8_t* end = p + rec.size();
  uint64_t hdr;
  size_t n = varint(p, end, hdr);
  if (!n || hdr > rec.size()) return false;
  const uint8_t* h = p + n;
  const uint8_t* body = p + hdr;
  while (h < p + hdr) {
    uint64_t t;
    const size_t k = varint(h, p + hdr, t);
    if (!k) return false;
    h += k;
    SqlValue v;
    size_t len = 0;
    if (t == 0) v.type = SqlValue::Null;
    else if (t <= 6 || t == 8 || t == 9) {
      static const size_t kLen[] = {0, 1, 2, 3, 4, 6, 8};
      v.type = SqlValue::Int;
      if (t == 8 || t == 9) v.i = t == 9;
      else {
        len = kLen[t];
        if (body + len > end) return false;
        int64_t x = (int8_t)body[0];   // sign-extended big-endian
        for (size_t i = 1; i < len; ++i) x = (x << 8) | body[i];
        v.i = x;
      }
    } else if (t == 7) {
      len = 8;
      if (body + 8 > end) return false;
      uint64_t u = 0;
      for (int i = 0; i < 8; ++i) u = (u << 8) | body[i];
      v.type = SqlValue::Real;
      memcpy(&v.r, &u, 8);
    } else if (t >= 12) {
      len = (size_t)((t - (t & 1 ? 13 : 12)) / 2);
      if (body + len > end) return false;
      if (t & 1) { v.type = SqlValue::Text; v.s.assign((const char*)body, len); }
      else { v.type = SqlValue::Blob; v.b.assign(body, body + len); }
    } else return false;   // 10, 11: reserved
    body += len;
    cols.push_back(std::move(v));
  }
  return true;
}

}  // namespace

bool MiniSqlite::open(const std::string& path, std::string& err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { err = "cannot read " + path; return false; }
  m_db.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  if (m_db.size() < 100 || memcmp(m_db.data(), "SQLite format 3\0", 16) != 0) { err = "not an SQLite 3 database: " + path; return false; }
  const uint16_t ps = be16(&m_db[16]);
  m_pageSize = ps == 1 ? 65536u : ps;
  m_usable = m_pageSize - m_db[20];
  if (m_pageSize < 512 || m_db.size() < m_pageSize) { err = "bad page size in " + path; return false; }
  return true;
}

const uint8_t* MiniSqlite::page(uint32_t n) const {
  if (n == 0 || (size_t)n * m_pageSize > m_db.size()) return nullptr;
  return m_db.data() + (size_t)(n - 1) * m_pageSize;
}

// cell points at the payload's first local byte; the record may continue on overflow pages
bool MiniSqlite::payload(const uint8_t* cell, size_t localAvail, uint64_t total, std::vector<uint8_t>& out) const {
  const uint64_t U = m_usable, X = U - 35, M = ((U - 12) * 32 / 255) - 23;
  uint64_t local = total;
  if (total > X) {
    const uint64_t K = M + ((total - M) % (U - 4));
    local = K <= X ? K : M;
  }
  if (local > localAvail) return false;
  out.assign(cell, cell + local);
  if (local == total) return true;
  uint32_t next = be32(cell + local);
  while (out.size() < total) {
    const uint8_t* ov = page(next);
    if (!ov) return false;
    const size_t take = (size_t)std::min<uint64_t>(U - 4, total - out.size());
    out.insert(out.end(), ov + 4, ov + 4 + take);
    next = be32(ov);
  }
  return true;
}

bool MiniSqlite::walk(uint32_t pn, const std::function<void(int64_t, const std::vector<SqlValue>&)>& row, int depth) const {
  const uint8_t* pg = page(pn);
  if (!pg || depth > 32) return false;
  const uint8_t* h = pg + (pn == 1 ? 100 : 0);   // page 1 carries the file header first
  const uint8_t type = h[0];
  const uint16_t nCells = be16(h + 3);
  const uint8_t* ptrs = h + (type == 0x05 ? 12 : 8);
  const uint8_t* end = pg + m_usable;
  for (uint16_t i = 0; i < nCells; ++i) {
    const uint16_t off = be16(ptrs + 2 * i);
    if (off >= m_usable) return false;
    const uint8_t* c = pg + off;
    if (type == 0x05) {          // interior table page: left child, rowid key
      if (!walk(be32(c), row, depth + 1)) return false;
    } else if (type == 0x0D) {   // leaf table page: payload size, rowid, payload
      uint64_t size, rowid;
      size_t n = varint(c, end, size);
      if (!n) return false;
      c += n;
      n = varint(c, end, rowid);
      if (!n) return false;
      c += n;
      std::vector<uint8_t> rec;
      std::vector<SqlValue> cols;
      if (!payload(c, (size_t)(end - c), size, rec) || !decodeRecord(rec, cols)) return false;
      row((int64_t)rowid, cols);
    } else {
      return false;              // index pages are never reached from a table root
    }
  }
  if (type == 0x05) return walk(be32(h + 8), row, depth + 1);   // right-most child
  return true;
}

bool MiniSqlite::scan(const std::string& table, const std::function<void(int64_t, const std::vector<SqlValue>&)>& row) const {
  if (m_db.empty()) return false;
  // sqlite_master (page 1): type, name, tbl_name, rootpage, sql
  uint32_t root = 0;
  walk(1, [&](int64_t, const std::vector<SqlValue>& c) {
    if (c.size() >= 4 && c[0].type == SqlValue::Text && c[0].s == "table" && c[1].s == table && c[3].type == SqlValue::Int)
      root = (uint32_t)c[3].i;
  }, 0);
  return root && walk(root, row, 0);
}

}  // namespace kernamp
