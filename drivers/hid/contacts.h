/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID touchpad and touchscreen reports
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "report.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// The layout Windows asks of touchpads and touchscreens: an application collection, a touch pad or
// a touch screen, holding one logical collection per contact slot, each with a tip switch, an
// optional confidence bit, a contact identifier and a position, then a scan time, a contact count
// and, on a touchpad, the button. Microsoft's HID requirements for Precision Touchpads and for
// touch screens define it. Kept apart from any driver so it can be tested on the build machine.
namespace desktop::hid {
constexpr uint16_t kUsageTouchScreen = 0x04;
constexpr uint16_t kUsageTouchPad = 0x05;
constexpr uint16_t kUsageDeviceConfiguration = 0x0e;
constexpr uint16_t kUsageFinger = 0x22;
constexpr uint16_t kUsageTipSwitch = 0x42;
constexpr uint16_t kUsageConfidence = 0x47;
constexpr uint16_t kUsageContactIdentifier = 0x51;
constexpr uint16_t kUsageInputMode = 0x52;
constexpr uint16_t kUsageContactCount = 0x54;
constexpr uint16_t kUsageContactCountMaximum = 0x55;
constexpr uint16_t kUsageScanTime = 0x56;
constexpr uint16_t kUsageSurfaceSwitch = 0x57;
constexpr uint16_t kUsageButtonSwitch = 0x58;
constexpr uint16_t kUsagePadType = 0x59;

// The Input Modes that make a device report contacts rather than act as a mouse: a touchscreen's
// "multiple input" and a Precision Touchpad's own.
constexpr int32_t kInputModeTouchScreen = 2;
constexpr int32_t kInputModeTouchpad = 3;

struct Contact {
  uint32_t identifier = 0;
  int32_t x = 0;
  int32_t y = 0;
  bool touching = false;
  bool finger = false;
};

struct ContactSurface {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t widthMicrometers = 0;
  uint32_t heightMicrometers = 0;
  uint8_t contacts = 0;

  // A touchpad's whole surface is its button. Meaningless for a touchscreen.
  bool clickpad = true;
};

// One input report, decoded. `count` is the report's contact count, which in hybrid mode (more
// contacts than slots) is the frame's total in its first report and zero in the rest.
struct ContactReport {
  std::vector<Contact> contacts;
  uint32_t count = 0;
  bool button = false;
  bool timed = false;
  uint32_t scanTime = 0;
};

// One frame: every contact at one instant. `time` is in microseconds.
struct ContactFrame {
  uint64_t time = 0;
  std::vector<Contact> contacts;
  bool button = false;
};

class ContactLayout {
public:
  // Finds the input report and contact slots of the application collection with `usage`, the touch
  // pad or the touch screen, and the features beside it. False if the descriptor has no such
  // collection with at least one slot holding a position.
  bool describe(const ReportMap &reports, uint16_t usage);

  uint8_t reportId() const { return reportId_; }

  // The Input Mode feature, if the device has one: its report ID and a body that selects `mode`. A
  // device declaring several Input Mode fields has the first set, as Linux's hid-multitouch does,
  // since some ignore a value written to a later one.
  std::optional<uint8_t> inputModeReport() const;
  std::vector<uint8_t> inputModeBody(int32_t mode) const;

  // The Selective Reporting feature, if the device has one: its report ID and a body that turns on
  // both the surface's contacts and the button, as Windows and Linux leave a Precision Touchpad.
  // Only the switches in the surface switch's report are set.
  std::optional<uint8_t> selectiveReportingReport() const;
  std::vector<uint8_t> selectiveReportingBody() const;

  // The feature report holding the contact count maximum and pad type, if any.
  std::optional<uint8_t> capabilitiesReport() const;

  // Reads that feature report's body into the surface description.
  void readCapabilities(const uint8_t *body, size_t length);

  const ContactSurface &surface() const { return surface_; }

  // Microseconds per scan time count, zero if the descriptor gives no scan time.
  uint32_t scanTimeUnit() const { return scanTimeUnit_; }

  // Decodes an input report body, after its ID. False if it is too short for the layout.
  bool decode(const uint8_t *body, size_t length, ContactReport &into) const;

private:
  struct Slot {
    Field x;
    Field y;
    Field tip;
    Field confidence;
    Field identifier;
    bool hasTip = false;
    bool hasConfidence = false;
    bool hasIdentifier = false;
    bool hasX = false;
    bool hasY = false;
  };

  std::vector<Slot> slots_;
  uint8_t reportId_ = 0;
  size_t reportLength_ = 0;
  Field count_;
  Field scanTime_;
  Field button_;
  bool hasCount_ = false;
  bool hasScanTime_ = false;
  bool hasButton_ = false;

  Field inputMode_;
  bool hasInputMode_ = false;
  size_t inputModeLength_ = 0;
  Field surfaceSwitch_;
  Field buttonSwitch_;
  bool hasSurfaceSwitch_ = false;
  bool hasButtonSwitch_ = false;
  size_t selectiveReportingLength_ = 0;
  Field countMaximum_;
  Field padType_;
  bool hasCountMaximum_ = false;
  bool hasPadType_ = false;

  ContactSurface surface_;
  uint32_t scanTimeUnit_ = 0;
};

// Gathers reports into frames, joining a hybrid-mode frame's reports and turning the device's
// wrapping scan time into a clock that only increases.
class ContactFrames {
public:
  explicit ContactFrames(uint32_t scanTimeUnit) : scanTimeUnit_(scanTimeUnit) {}

  // One report and when it arrived, in microseconds on any increasing clock. Returns the frame it
  // completes, if it does.
  std::optional<ContactFrame> add(const ContactReport &report, uint64_t arrived);

private:
  uint32_t scanTimeUnit_;
  ContactFrame pending_;
  uint32_t remaining_ = 0;
  bool started_ = false;
  uint32_t lastScan_ = 0;
  uint64_t lastArrival_ = 0;
  uint64_t time_ = 0;
};
} // namespace desktop::hid
