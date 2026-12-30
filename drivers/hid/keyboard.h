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
#include <optional>
#include <vector>

// Which keys a keyboard's report says are down, those of its consumer control collection (volume,
// brightness and media keys) included. HID reports state, not presses: a driver compares
// successive reports to find what changed. Kept apart from any driver so it can be tested on the
// build machine.
namespace desktop::hid {
// Where consumer page usages start in KeysDown.
constexpr uint32_t kConsumerKeys = 0x100;

constexpr uint32_t kConsumerKeyCount = 0x400;

// Where the fn key of an Apple keyboard is in KeysDown.
constexpr uint32_t kFnKey = kConsumerKeys + kConsumerKeyCount;

// One bit for each key: a keyboard page usage is its own index, where usages from 0xe0 are the
// modifiers, and a consumer page usage is at kConsumerKeys plus its number.
using KeysDown = std::bitset<kFnKey + 1>;

// What a key of an Apple keyboard with an fn key means, as an index in KeysDown. Such a keyboard
// sends the same usage whether or not fn is held, and leaves what fn changes to the computer: the
// top row's keys do what is printed on them unless it is held, and the arrows, Backspace and Enter
// stand for the editing keys the keyboard has no room for while it is. F3, F5 and F6, whose
// pictures have no counterpart here, are always themselves.
uint32_t appleKey(uint32_t key, bool fn);

// An output report to send: its ID, or zero for a descriptor declaring none, and its body.
struct OutputReport {
  uint8_t reportId = 0;
  std::vector<uint8_t> body;
};

class KeyboardLayout {
public:
  // Finds the keyboard and consumer page fields in the keyboard and consumer control collections
  // among `applications`, indexes into ReportMap::applications(), which are the function's the
  // driver has bound. False if there are none.
  bool describe(const ReportMap &reports, const std::vector<uint16_t> &applications);

  // Whether a keyboard collection is among them, rather than consumer controls alone.
  bool typing() const { return typing_; }

  // Whether the keyboard reports an fn key, which only Apple's do.
  bool hasFn() const { return hasFn_; }

  // How many keys a report can say are down: one per variable field, as modifiers are reported,
  // and one per slot of an array field.
  unsigned keys() const { return keys_; }

  // Decodes one report body, after its ID, into `down`: the keys the report covers become as it
  // says, and the others, which another report carries, stay as they are. False, leaving `down`
  // alone, for a report covering no keys, or shorter than the descriptor says.
  bool decode(uint8_t reportId, const uint8_t *body, size_t length, KeysDown &down) const;

  // The output report that lights the Caps Lock light as `capsLock` says, with the report's other
  // lights out: nothing follows Num Lock or Scroll Lock. Nothing for a keyboard without the light.
  std::optional<OutputReport> lights(bool capsLock) const;

private:
  const ReportMap *reports_ = nullptr;
  std::vector<Field> fields_;
  std::optional<Field> capsLockLight_;
  unsigned keys_ = 0;
  bool typing_ = false;
  bool hasFn_ = false;
};
} // namespace desktop::hid
