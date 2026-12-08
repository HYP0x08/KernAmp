// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// MiniSqlite: a read-only reader for SQLite 3 database files, just enough to scan whole tables -- the
// device's own rig / performance databases (BYOF: the user's F/factory.db) -- without linking SQLite.
// Supports table b-trees (interior / leaf pages), overflow pages, the record format (NULL, integers,
// floats, text, blobs) and INTEGER PRIMARY KEY (the rowid). No indexes, no WAL, no writing.
// Reference: https://www.sqlite.org/fileformat2.html
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace kernamp {

struct SqlValue {
  enum Type { Null, Int, Real, Text, Blob } type = Null;
  int64_t i = 0;
  double r = 0;
  std::string s;               // Text
  std::vector<uint8_t> b;      // Blob
};

class MiniSqlite {
 public:
  bool open(const std::string& path, std::string& err);
  // Every row of `table` in rowid order: (rowid, columns). The INTEGER PRIMARY KEY column holds NULL in
  // the record; use the rowid. Returns false if the table does not exist or the file is damaged.
  bool scan(const std::string& table, const std::function<void(int64_t rowid, const std::vector<SqlValue>& cols)>& row) const;

 private:
  bool walk(uint32_t page, const std::function<void(int64_t, const std::vector<SqlValue>&)>& row, int depth) const;
  bool payload(const uint8_t* cell, size_t pageEnd, uint64_t total, std::vector<uint8_t>& out) const;
  const uint8_t* page(uint32_t n) const;   // 1-based; nullptr if out of range

  std::vector<uint8_t> m_db;
  uint32_t m_pageSize = 0, m_usable = 0;
};

}  // namespace kernamp
