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
// The usage pages and usages the two drivers here look for. A HID usage is a page and a number
// within it, and what a control means is the whole pair.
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

// Horizontal scrolling, which lives on the consumer page rather than with the wheel it sits beside.
constexpr uint32_t kUsageAcPan = 0x0238;

// One run of bits in a report.
//
// A variable field is one control, and `usage` says which. An array field is `count` slots, each
// holding the usage of something that is on, which is how a keyboard says which keys are down;
// `usageMinimum` to `usageMaximum` bound what may appear in one.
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

  // Bits from the start of the report body, which is past the report id where there is one.
  unsigned offset = 0;
  unsigned size = 0;
  unsigned count = 1;
};

// What a report descriptor says the device sends.
class ReportMap {
public:
  const std::vector<Field> &fields() const { return fields_; }

  // Whether reports carry a leading id byte. A descriptor that declares no report id describes one
  // report, and its bytes start at the first field.
  bool identified() const { return identified_; }

  // Bytes in the body of an input report, the id excluded. Zero for an id this descriptor does not
  // describe.
  size_t length(uint8_t reportId) const;

  // Parses the input items of a report descriptor. Output and feature items are stepped over:
  // nothing here writes to a device. False when the descriptor is malformed, or larger than this
  // driver holds.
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

// The value of `field`'s `index`th slot in `report`, sign extended where the field's logical
// minimum says its values can be negative. `report` is a report body, with any id stepped over.
// Zero where the report is too short to hold the field, which a device is entitled to send.
int32_t fieldValue(const Field &field, const uint8_t *report, size_t length, unsigned index = 0);
} // namespace desktop::usb_hid
