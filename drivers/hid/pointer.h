/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID pointer reports
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "report.h"

#include <cstddef>
#include <cstdint>

// What a mouse's or tablet's pointer collection reports: X and Y, the buttons, the wheel and the
// horizontal wheel. Kept apart from any driver so it can be tested on the build machine.
namespace desktop::hid {
// One report's controls.
struct PointerReport {
  // A relative device's distance, or an absolute device's position, offset from the axis minimum
  // so that it starts at zero.
  int32_t x = 0;
  int32_t y = 0;

  // Wheel detents, positive away from the user and to the right, as the device counts them.
  int32_t wheel = 0;
  int32_t pan = 0;

  // Bit n is the button page's button n + 1, for the first 32. Buttons the descriptor lacks are
  // never set.
  uint32_t buttons = 0;
};

class PointerLayout {
public:
  // Finds the report that carries X and Y in a Generic Desktop mouse or pointer application
  // collection, and that report's wheel, horizontal wheel and buttons. A device with several
  // reports is read through the one that moves; other reports, such as a mouse's extra keys or a
  // vendor's, are not the pointer's concern. False without X, Y and a first button in one report:
  // the button is what tells a pointer from a joystick or a keyboard's mouse keys.
  bool describe(const ReportMap &reports);

  uint8_t reportId() const { return reportId_; }

  // Whether X reports a position rather than a distance. Decided by the axis rather than by
  // whether anything is relative: a tablet reports its wheel as relative.
  bool absolute() const { return !x_.relative; }

  // An absolute device's coordinate range, one past its largest coordinate, or zero for a relative
  // device or an absolute one whose range is unusable.
  uint32_t width() const;
  uint32_t height() const;

  bool hasWheel() const { return hasWheel_; }
  bool hasPan() const { return hasPan_; }

  // Decodes one report body, after its ID. False for a report with another ID, or shorter than the
  // descriptor says, whose unread axes would read as zero.
  bool decode(uint8_t reportId, const uint8_t *body, size_t length, PointerReport &report) const;

private:
  const ReportMap *reports_ = nullptr;
  uint8_t reportId_ = 0;
  Field x_;
  Field y_;
  Field wheel_;
  Field pan_;
  bool hasWheel_ = false;
  bool hasPan_ = false;

  // The button fields, one per button. Buttons reported as an array, naming those down, are rare
  // enough on pointers that they are not read.
  static constexpr size_t kMaximumButtonFields = 32;
  Field buttons_[kMaximumButtonFields];
  size_t buttonCount_ = 0;
};
} // namespace desktop::hid
