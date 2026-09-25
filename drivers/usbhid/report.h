/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   USB HID report descriptors
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace desktop::usb_hid {
// The usage pages and usages the two drivers look for. A HID usage is a page and a number within
// it, and a control's meaning is the pair.
constexpr uint16_t kPageGenericDesktop = 0x01;
constexpr uint16_t kPageKeyboard = 0x07;
constexpr uint16_t kPageButton = 0x09;
constexpr uint16_t kPageConsumer = 0x0c;

constexpr uint32_t kUsagePointer = 0x01;
constexpr uint32_t kUsageMouse = 0x02;
constexpr uint32_t kUsageKeyboard = 0x06;
constexpr uint32_t kUsageX = 0x30;
constexpr uint32_t kUsageY = 0x31;
constexpr uint32_t kUsageWheel = 0x38;

// Horizontal scrolling, which is on the consumer page rather than beside the wheel.
constexpr uint32_t kUsageAcPan = 0x0238;

// One bit range in a report.
//
// A variable field is one control, identified by `usage`. An array field has `count` slots, each
// holding the usage of something active, which is how keyboards report pressed keys; `usageMinimum`
// to `usageMaximum` bounds the values.
struct Field {
  uint8_t reportId = 0;
  uint16_t usagePage = 0;
  uint32_t usage = 0;
  uint32_t usageMinimum = 0;
  uint32_t usageMaximum = 0;
  bool variable = false;
  bool relative = false;
  int32_t logicalMinimum = 0;
  int32_t logicalMaximum = 0;

  // Bit offset from the start of the report body, after the report ID if any.
  unsigned offset = 0;
  unsigned size = 0;
  unsigned count = 1;
};

// What a report descriptor says the device sends.
class ReportMap {
public:
  const std::vector<Field> &fields() const { return fields_; }

  // Whether reports start with an ID byte. A descriptor declaring no report IDs describes one
  // report, starting at the first field.
  bool identified() const { return identified_; }

  // Bytes in an input report's body, excluding the ID. Zero for an ID this descriptor does not
  // describe.
  size_t length(uint8_t reportId) const;

  // Parses a report descriptor's input items. Output and feature items are skipped, since nothing
  // here writes to the device. False if the descriptor is malformed or larger than this driver
  // supports.
  bool parse(const uint8_t *bytes, size_t length);

private:
  struct ReportLength {
    uint8_t id;
    unsigned bits;
  };

  unsigned &bitsOf(uint8_t reportId);

  std::vector<Field> fields_;
  std::vector<ReportLength> lengths_;
  bool identified_ = false;
};

// The value of `field`'s `index`th slot in `report`, sign-extended when the field's logical minimum
// allows negative values. `report` is a report body, after any ID. Zero if the report is too short
// to contain the field, which devices may legitimately send.
int32_t fieldValue(const Field &field, const uint8_t *report, size_t length, unsigned index = 0);
} // namespace desktop::usb_hid
