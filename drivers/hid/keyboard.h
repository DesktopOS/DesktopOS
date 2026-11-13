/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID keyboard reports
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "report.h"

#include <bitset>
#include <cstddef>
#include <cstdint>

// Which keys a keyboard collection's report says are down. HID reports state, not presses: a
// driver compares successive reports to find what changed. Kept apart from any driver so it can be
// tested on the build machine.
namespace desktop::hid {
// Keyboard page usages, one bit each. Usages from 0xe0 are the modifiers.
using KeysDown = std::bitset<256>;

class KeyboardLayout {
public:
  // Finds the keyboard page fields. False if the descriptor has none: a pointer's interface has the
  // same class on the same bus and is told apart by what it reports.
  bool describe(const ReportMap &reports);

  // How many keys a report can say are down: one per variable field, as modifiers are reported,
  // and one per slot of an array field.
  unsigned keys() const { return keys_; }

  // Decodes one report body, after its ID, into the keys it says are down. False for a report
  // carrying no keyboard fields, such as a keyboard's media keys, or shorter than the descriptor
  // says: taken literally, either would release every key held.
  bool decode(uint8_t reportId, const uint8_t *body, size_t length, KeysDown &down) const;

private:
  const ReportMap *reports_ = nullptr;
  unsigned keys_ = 0;
};
} // namespace desktop::hid
