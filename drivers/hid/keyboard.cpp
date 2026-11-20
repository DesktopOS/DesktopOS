/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID keyboard reports
 *   Desktop Drivers
 **********************************************************/
#include "keyboard.h"

namespace desktop::hid {
namespace {
// Usages below four signal a non-report, most commonly too many keys down to list, and are never
// keys.
constexpr uint32_t kUsageFirstKey = 0x04;

// The most slots one array field is read for. The boot report holds six, and a descriptor claiming
// far more describes something other than a keyboard.
constexpr unsigned kMaximumSlots = 64;
} // namespace

bool KeyboardLayout::describe(const ReportMap &reports) {
  *this = KeyboardLayout();
  reports_ = &reports;
  for (const auto &field : reports.fields()) {
    if (field.usagePage == kPageKeyboard) {
      keys_ += field.variable ? 1 : field.count;
    }
  }
  return keys_ != 0;
}

bool KeyboardLayout::decode(uint8_t reportId, const uint8_t *body, size_t length,
                            KeysDown &down) const {
  if (!reports_ || (length < reports_->length(reportId))) {
    return false;
  }

  bool keyboard = false;
  down.reset();
  for (const auto &field : reports_->fields()) {
    if ((field.usagePage != kPageKeyboard) || (field.reportId != reportId)) {
      continue;
    }
    keyboard = true;

    if (field.variable) {
      if ((field.usage < down.size()) && fieldValue(field, body, length)) {
        down.set(field.usage);
      }
      continue;
    }

    // An array: each slot names a key that is down.
    for (unsigned slot = 0; (slot < field.count) && (slot < kMaximumSlots); ++slot) {
      auto usage = static_cast<uint32_t>(fieldValue(field, body, length, slot));
      if ((usage >= kUsageFirstKey) && (usage < down.size()) && (usage >= field.usageMinimum) &&
          (usage <= field.usageMaximum)) {
        down.set(usage);
      }
    }
  }
  return keyboard;
}

std::optional<OutputReport> KeyboardLayout::lights(bool capsLock) const {
  if (!reports_) {
    return std::nullopt;
  }
  const Field *light = nullptr;
  for (const auto &field : reports_->outputs()) {
    if ((field.usagePage == kPageLeds) && field.variable && (field.usage == kUsageCapsLockLight)) {
      light = &field;
      break;
    }
  }
  if (!light) {
    return std::nullopt;
  }
  OutputReport report{light->reportId,
                      std::vector<uint8_t>(reports_->outputLength(light->reportId), 0)};
  // A light is on at its logical maximum and off at its minimum, which for every keyboard seen is
  // one bit, 1 and 0.
  setFieldValue(*light, report.body.data(), report.body.size(),
                capsLock ? light->logicalMaximum : light->logicalMinimum);
  return report;
}
} // namespace desktop::hid
