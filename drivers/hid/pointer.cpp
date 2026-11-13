/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID pointer reports
 *   Desktop Drivers
 **********************************************************/
#include "pointer.h"

#include <algorithm>

namespace desktop::hid {
namespace {
// Whether `field` is in a Generic Desktop mouse or pointer application collection.
bool pointing(const ReportMap &reports, const Field &field) {
  auto top = reports.outermost(field.collection);
  if (top == kNoCollection) {
    return false;
  }
  const auto &collection = reports.collections()[top];
  return (collection.usagePage == kPageGenericDesktop) &&
         ((collection.usage == kUsageMouse) || (collection.usage == kUsagePointer));
}

uint32_t extent(const Field &field) {
  auto span = static_cast<int64_t>(field.logicalMaximum) - field.logicalMinimum + 1;
  return ((span < 2) || (span > 0xffffffff)) ? 0 : static_cast<uint32_t>(span);
}
} // namespace

bool PointerLayout::describe(const ReportMap &reports) {
  *this = PointerLayout();
  reports_ = &reports;

  bool found = false;
  for (const auto &field : reports.fields()) {
    if (field.variable && (field.usagePage == kPageGenericDesktop) &&
        ((field.usage == kUsageX) || (field.usage == kUsageY)) && pointing(reports, field)) {
      reportId_ = field.reportId;
      found = true;
      break;
    }
  }
  if (!found) {
    return false;
  }

  bool hasX = false;
  bool hasY = false;
  bool hasFirstButton = false;
  for (const auto &field : reports.fields()) {
    if (!field.variable || (field.reportId != reportId_) || !pointing(reports, field)) {
      continue;
    }

    if (field.usagePage == kPageGenericDesktop) {
      if ((field.usage == kUsageX) && !hasX) {
        x_ = field;
        hasX = true;
      } else if ((field.usage == kUsageY) && !hasY) {
        y_ = field;
        hasY = true;
      } else if ((field.usage == kUsageWheel) && !hasWheel_) {
        wheel_ = field;
        hasWheel_ = true;
      }
    } else if ((field.usagePage == kPageConsumer) && (field.usage == kUsageAcPan) && !hasPan_) {
      pan_ = field;
      hasPan_ = true;
    } else if ((field.usagePage == kPageButton) && (field.usage >= 1) && (field.usage <= 32) &&
               (buttonCount_ < kMaximumButtonFields)) {
      buttons_[buttonCount_++] = field;
      hasFirstButton = hasFirstButton || (field.usage == 1);
    }
  }

  return hasX && hasY && hasFirstButton;
}

uint32_t PointerLayout::width() const { return absolute() ? extent(x_) : 0; }

uint32_t PointerLayout::height() const { return absolute() ? extent(y_) : 0; }

bool PointerLayout::decode(uint8_t reportId, const uint8_t *body, size_t length,
                           PointerReport &report) const {
  if (!reports_ || (reportId != reportId_) || (length < reports_->length(reportId_))) {
    return false;
  }

  report = PointerReport();
  report.x = fieldValue(x_, body, length);
  report.y = fieldValue(y_, body, length);
  if (absolute()) {
    report.x = std::clamp<int64_t>(int64_t{report.x} - x_.logicalMinimum, 0,
                                   std::max<int64_t>(int64_t{width()} - 1, 0));
    report.y = std::clamp<int64_t>(int64_t{report.y} - y_.logicalMinimum, 0,
                                   std::max<int64_t>(int64_t{height()} - 1, 0));
  }
  if (hasWheel_) {
    report.wheel = fieldValue(wheel_, body, length);
  }
  if (hasPan_) {
    report.pan = fieldValue(pan_, body, length);
  }
  for (size_t i = 0; i < buttonCount_; ++i) {
    if (fieldValue(buttons_[i], body, length)) {
      report.buttons |= 1u << (buttons_[i].usage - 1);
    }
  }
  return true;
}
} // namespace desktop::hid
