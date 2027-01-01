/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: IOMMUs
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

// One of the Mac's IOMMUs, which translates the addresses of up to 16 streams. Each device behind
// one takes its lock around every call.
namespace desktop::macmodel {
// The memory devices and IOMMUs may reach, and where an address in it is, which stops the run if it
// is not.
void setMemory(uint64_t base, uint64_t size);
void *memoryAt(uint64_t physical, uint64_t size);

class Dart {
public:
  static constexpr uint32_t kStreams = 16;
  static constexpr uint32_t kPageBits = 14;
  static constexpr uint64_t kPageSize = uint64_t{1} << kPageBits;
  static constexpr uint32_t kIndexBits = 11;

  // Raises `line` while there is an error to read.
  constexpr explicit Dart(uint32_t line) : line_(line) {}

  // Its registers.
  uint32_t read(uint64_t offset) const;
  void write(uint64_t offset, uint32_t value);

  // Where a device's address is in memory. False if it is nowhere, having raised the error.
  bool translate(uint32_t stream, uint64_t address, uint64_t &physical);

  // The same, raising nothing and without what it has kept.
  bool maps(uint32_t stream, uint64_t address) const;

  // Has a stream translate through the tables at `root`, as the boot loader leaves a device that
  // runs. After `lock`, which streams do and through what stays.
  void serve(uint32_t stream, uint64_t root);
  void lock() { locked_ = true; }

  // An entry for a table or a page at an address.
  static constexpr uint64_t entryFor(uint64_t physical) {
    return ((physical >> 4) & 0xfffffffc00) | kWholePage | 1;
  }

private:
  static constexpr uint32_t kTablesPerStream = 4;
  static constexpr uint32_t kCacheSize = 64;
  static constexpr uint64_t kWholePage = uint64_t{0xfff} << 40;

  uint32_t find(uint32_t stream, uint64_t address, uint64_t &entry) const;

  uint32_t line_;
  bool locked_ = false;
  uint32_t selected_ = 0;
  uint32_t enabled_ = 0;
  uint32_t control_[kStreams] = {};
  uint32_t tables_[kStreams * kTablesPerStream] = {};
  uint32_t error_ = 0;
  uint64_t errorAddress_ = 0;

  // Translations it has made, which it goes on using until it is told to forget them.
  struct Cached {
    uint64_t page;
    uint64_t entry;
    uint32_t stream;
    bool valid;
  } cache_[kCacheSize] = {};
};
} // namespace desktop::macmodel
