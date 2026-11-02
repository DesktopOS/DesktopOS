/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Symbol tables
 *   Desktop Crash Reporter
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// What an object's ELF headers and symbol table say, for naming a crash's frames and listing its
// modules. See services/crashreporter.md#naming-frames.
namespace desktop::crashreporter {

// Reads `size` bytes at `offset` of an object, the whole of them or nothing.
using ByteReader = std::function<bool(uint64_t offset, void *buffer, size_t size)>;

// The GNU build ID an object's program headers lead to, or empty. `read` reads the object as it is
// laid out in memory, from its ELF header at offset zero, or as a file, which for the objects the
// tree links lays out the headers and notes the same way.
std::vector<uint8_t> buildIdOf(const ByteReader &read);

// A function an object defines, by its offset from the object's load bias.
struct Function {
  uint64_t start;
  uint64_t size;
  uint32_t name;
};

// The functions of one object: its symbol table if it kept one, or its dynamic symbols, which name
// only what it exports.
class SymbolTable {
public:
  // Reads `read`'s section headers, its symbol table and its string table. Empty if it is not an
  // ELF object or has neither table.
  static SymbolTable read(const ByteReader &read);

  // The function holding `offset` and how far into it `offset` is, or nothing. A function whose
  // size the table does not give holds what lies between it and the next.
  struct Found {
    std::string name;
    uint64_t offset;
  };
  std::optional<Found> find(uint64_t offset) const;

  bool empty() const { return functions_.empty(); }
  size_t size() const { return functions_.size(); }
  const std::vector<uint8_t> &buildId() const { return buildId_; }

  // Whether the names came from the full symbol table rather than the dynamic one.
  bool complete() const { return complete_; }

private:
  std::vector<Function> functions_;
  std::vector<char> names_;
  std::vector<uint8_t> buildId_;
  bool complete_ = false;
};

// A C++ name as a person writes it, or `name` itself if it is not a mangled one.
std::string demangle(const std::string &name);

// Symbol tables by file, the most recently used kept. A table is read again if the file's build ID
// has changed since, as an object replaced by an update has.
class SymbolCache {
public:
  explicit SymbolCache(size_t capacity) : capacity_(capacity) {}

  // The table of the object at `path`, read through `opener` if it is not kept, or null if the file
  // cannot be read. `buildId`, when not empty, is what the crashed process had loaded; a file whose
  // own differs is a different object, and gives no table.
  using Opener = std::function<std::optional<ByteReader>(const std::string &path)>;
  std::shared_ptr<const SymbolTable>
  find(const std::string &path, const std::vector<uint8_t> &buildId, const Opener &opener);

private:
  struct Entry {
    std::string path;
    std::shared_ptr<const SymbolTable> table;
  };

  size_t capacity_;
  std::list<Entry> entries_;
};
} // namespace desktop::crashreporter
