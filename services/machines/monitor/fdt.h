/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A flattened devicetree
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include <initializer_list>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace desktop::machines::monitor {

// Writes a flattened devicetree, version 17, as the devicetree specification lays it out: nodes
// begun and ended in order, each node's properties before its children.
class DeviceTree {
public:
  void begin(const char *name);
  void end();

  void property(const char *name, const void *value, size_t size);
  void property(const char *name, const char *value) {
    property(name, value, std::char_traits<char>::length(value) + 1);
  }
  // Each a big-endian cell.
  void cells(const char *name, std::initializer_list<uint32_t> values);
  // A cell pair of each, as an address or size of two cells is.
  void pairs(const char *name, std::initializer_list<uint64_t> values);
  // Strings one after another, each with its terminator.
  void strings(const char *name, std::initializer_list<const char *> values);
  void empty(const char *name) { property(name, nullptr, 0); }

  // The blob, with no memory reserved.
  std::vector<uint8_t> finish();

private:
  void word(uint32_t value);
  void pad();
  uint32_t name(const char *value);

  std::vector<uint8_t> structure_;
  std::string strings_;
};
} // namespace desktop::machines::monitor
