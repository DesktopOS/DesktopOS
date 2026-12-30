/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID keyboard reports
 *   Desktop Drivers
 **********************************************************/
#include "keyboard.h"

#include <algorithm>

namespace desktop::hid {
namespace {
// Keyboard page usages below four signal a non-report, most commonly too many keys down to list,
// and are never keys.
constexpr uint32_t kUsageFirstKey = 0x04;

// The most slots one array field is read for. The boot report holds six, and a descriptor claiming
// far more describes something other than a keyboard.
constexpr unsigned kMaximumSlots = 64;

// The fn key's usage on Apple's page.
constexpr uint32_t kUsageFn = 0x03;

// The index in KeysDown of `usage`, which has its page in the top half, if it is a key's.
std::optional<size_t> keyOf(uint32_t usage) {
  auto number = usage & 0xffff;
  switch (usage >> 16) {
  case kPageKeyboard:
    if ((number >= kUsageFirstKey) && (number < kConsumerKeys)) {
      return number;
    }
    break;
  case kPageConsumer:
    if (number && (number < kConsumerKeyCount)) {
      return kConsumerKeys + number;
    }
    break;
  case kPageApple:
    if (number == kUsageFn) {
      return kFnKey;
    }
    break;
  }
  return std::nullopt;
}

// Every key an array field can name, or more; those past the last in KeysDown are left out.
template <typename Visit> void eachUsage(const Field &field, Visit visit) {
  if (!field.usages.empty()) {
    std::for_each(field.usages.begin(), field.usages.end(), visit);
    return;
  }
  auto last = std::min(field.usageMaximum, static_cast<uint32_t>(KeysDown().size()));
  for (auto usage = field.usageMinimum; usage <= last; ++usage) {
    visit((uint32_t{field.usagePage} << 16) | usage);
  }
}
} // namespace

uint32_t appleKey(uint32_t key, bool fn) {
  // The keyboard page's F1 and its editing keys, then the consumer page's controls.
  constexpr uint32_t kF1 = 0x3a;
  constexpr uint32_t kBrightnessUp = kConsumerKeys + 0x6f;
  constexpr uint32_t kBrightnessDown = kConsumerKeys + 0x70;
  constexpr uint32_t kNextTrack = kConsumerKeys + 0xb5;
  constexpr uint32_t kPreviousTrack = kConsumerKeys + 0xb6;
  constexpr uint32_t kPlayPause = kConsumerKeys + 0xcd;
  constexpr uint32_t kMute = kConsumerKeys + 0xe2;
  constexpr uint32_t kVolumeUp = kConsumerKeys + 0xe9;
  constexpr uint32_t kVolumeDown = kConsumerKeys + 0xea;
  constexpr uint32_t kAllApplications = kConsumerKeys + 0x2a2;
  if (!fn) {
    switch (key) {
    case kF1:
      return kBrightnessDown;
    case kF1 + 1:
      return kBrightnessUp;
    case kF1 + 3:
      return kAllApplications;
    case kF1 + 6:
      return kPreviousTrack;
    case kF1 + 7:
      return kPlayPause;
    case kF1 + 8:
      return kNextTrack;
    case kF1 + 9:
      return kMute;
    case kF1 + 10:
      return kVolumeDown;
    case kF1 + 11:
      return kVolumeUp;
    default:
      return key;
    }
  }

  constexpr uint32_t kEnter = 0x28;
  constexpr uint32_t kBackspace = 0x2a;
  constexpr uint32_t kInsert = 0x49;
  constexpr uint32_t kHome = 0x4a;
  constexpr uint32_t kPageUp = 0x4b;
  constexpr uint32_t kDelete = 0x4c;
  constexpr uint32_t kEnd = 0x4d;
  constexpr uint32_t kPageDown = 0x4e;
  constexpr uint32_t kRight = 0x4f;
  constexpr uint32_t kLeft = 0x50;
  constexpr uint32_t kDown = 0x51;
  constexpr uint32_t kUp = 0x52;
  switch (key) {
  case kEnter:
    return kInsert;
  case kBackspace:
    return kDelete;
  case kRight:
    return kEnd;
  case kLeft:
    return kHome;
  case kDown:
    return kPageDown;
  case kUp:
    return kPageUp;
  default:
    return key;
  }
}

bool KeyboardLayout::describe(const ReportMap &reports, const std::vector<uint16_t> &applications) {
  *this = KeyboardLayout();
  reports_ = &reports;

  std::vector<uint16_t> collections;
  for (auto index : applications) {
    if (index >= reports.applications().size()) {
      continue;
    }
    const auto &application = reports.applications()[index];
    auto keyboard = (application.usagePage == kPageGenericDesktop) &&
                    ((application.usage == kUsageKeyboard) || (application.usage == kUsageKeypad));
    if (keyboard || ((application.usagePage == kPageConsumer) &&
                     (application.usage == kUsageConsumerControl))) {
      collections.push_back(application.collection);
      typing_ = typing_ || keyboard;
    }
  }
  auto ours = [&](const Field &field) {
    return std::find(collections.begin(), collections.end(), reports.outermost(field.collection)) !=
           collections.end();
  };

  for (const auto &field : reports.fields()) {
    auto fn = (field.usagePage == kPageApple) && field.variable && (field.usage == kUsageFn);
    if (ours(field) &&
        (fn || (field.usagePage == kPageKeyboard) || (field.usagePage == kPageConsumer))) {
      hasFn_ = hasFn_ || fn;
      fields_.push_back(field);
      keys_ += field.variable ? 1 : field.count;
    }
  }
  for (const auto &field : reports.outputs()) {
    if (ours(field) && (field.usagePage == kPageLeds) && field.variable &&
        (field.usage == kUsageCapsLockLight)) {
      capsLockLight_ = field;
      break;
    }
  }
  return keys_ != 0;
}

bool KeyboardLayout::decode(uint8_t reportId, const uint8_t *body, size_t length,
                            KeysDown &down) const {
  if (!reports_ || (length < reports_->length(reportId))) {
    return false;
  }

  // Every key the report covers is up but for those it says are down.
  bool covers = false;
  for (const auto &field : fields_) {
    if (field.reportId != reportId) {
      continue;
    }
    covers = true;
    auto release = [&](uint32_t usage) {
      if (auto key = keyOf(usage)) {
        down.reset(*key);
      }
    };
    if (field.variable) {
      release((uint32_t{field.usagePage} << 16) | field.usage);
    } else {
      eachUsage(field, release);
    }
  }

  for (const auto &field : fields_) {
    if (field.reportId != reportId) {
      continue;
    }
    if (field.variable) {
      auto key = keyOf((uint32_t{field.usagePage} << 16) | field.usage);
      if (key && fieldValue(field, body, length)) {
        down.set(*key);
      }
      continue;
    }
    for (unsigned slot = 0; (slot < field.count) && (slot < kMaximumSlots); ++slot) {
      if (auto key = keyOf(arrayUsage(field, body, length, slot))) {
        down.set(*key);
      }
    }
  }
  return covers;
}

std::optional<OutputReport> KeyboardLayout::lights(bool capsLock) const {
  if (!reports_ || !capsLockLight_) {
    return std::nullopt;
  }
  const auto &light = *capsLockLight_;
  OutputReport report{light.reportId,
                      std::vector<uint8_t>(reports_->outputLength(light.reportId), 0)};
  // A light is on at its logical maximum and off at its minimum, which for every keyboard seen is
  // one bit, 1 and 0.
  setFieldValue(light, report.body.data(), report.body.size(),
                capsLock ? light.logicalMaximum : light.logicalMinimum);
  return report;
}
} // namespace desktop::hid
