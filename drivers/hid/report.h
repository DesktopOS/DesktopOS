/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID report descriptors
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Shared by every HID transport and class driver, since a report descriptor does not depend on the
// bus that carried it.
namespace desktop::hid {
// The usage pages and usages the drivers look for. A HID usage is a page and a number within
// it, and a control's meaning is the pair.
constexpr uint16_t kPageGenericDesktop = 0x01;
constexpr uint16_t kPageKeyboard = 0x07;
constexpr uint16_t kPageLeds = 0x08;
constexpr uint16_t kPageButton = 0x09;
constexpr uint16_t kPageDigitizer = 0x0d;
constexpr uint16_t kPageConsumer = 0x0c;

// Apple's own page, on which its keyboards report their fn key.
constexpr uint16_t kPageApple = 0xff;

constexpr uint32_t kUsagePointer = 0x01;
constexpr uint32_t kUsageMouse = 0x02;
constexpr uint32_t kUsageKeyboard = 0x06;
constexpr uint32_t kUsageKeypad = 0x07;
constexpr uint32_t kUsageX = 0x30;
constexpr uint32_t kUsageY = 0x31;
constexpr uint32_t kUsageWheel = 0x38;

// The consumer page's collection for media, volume and brightness controls.
constexpr uint32_t kUsageConsumerControl = 0x01;

// The keyboard lights, on the LED page.
constexpr uint32_t kUsageNumLockLight = 0x01;
constexpr uint32_t kUsageCapsLockLight = 0x02;
constexpr uint32_t kUsageScrollLockLight = 0x03;

// Horizontal scrolling, which is on the consumer page rather than beside the wheel.
constexpr uint32_t kUsageAcPan = 0x0238;

// One bit range in a report.
//
// A variable field is one control, identified by `usage`, or `count` of them where the descriptor's
// last usage covered the slots after it, as a vendor's blob of bytes does. An array field has
// `count` slots, each naming something active, which is how keyboards report pressed keys:
// `usages` lists what its values name, or where the descriptor gave a range, `usageMinimum` to
// `usageMaximum` does. See arrayUsage.
struct Field {
  uint8_t reportId = 0;
  uint16_t usagePage = 0;
  uint32_t usage = 0;
  uint32_t usageMinimum = 0;
  uint32_t usageMaximum = 0;

  // Each with its page in the top half, since one list may mix pages.
  std::vector<uint32_t> usages;
  bool variable = false;
  bool relative = false;
  int32_t logicalMinimum = 0;
  int32_t logicalMaximum = 0;

  // The physical extent the logical range covers, in `unit` scaled by ten to `unitExponent`. Zero
  // for both when the descriptor gives none.
  int32_t physicalMinimum = 0;
  int32_t physicalMaximum = 0;
  int8_t unitExponent = 0;
  uint32_t unit = 0;

  // The innermost collection the field is in, as an index into ReportMap::collections(), or
  // kNoCollection for a field outside every collection.
  uint16_t collection = 0xffff;

  // Bit offset from the start of the report body, after the report ID if any.
  unsigned offset = 0;
  unsigned size = 0;
  unsigned count = 1;
};

constexpr uint16_t kNoCollection = 0xffff;

// A top-level application collection: what the device, or one part of it, is. A touchpad lists a
// touch pad collection and usually a mouse collection beside it.
struct Application {
  uint16_t usagePage = 0;
  uint16_t usage = 0;

  // Its index in ReportMap::collections().
  uint16_t collection = 0;
};

// Any collection. The fields of one touchpad contact share a logical collection, which is how a
// driver tells the third contact's X from the fourth's.
struct Collection {
  uint16_t usagePage = 0;
  uint16_t usage = 0;
  uint8_t kind = 0;
  uint16_t parent = kNoCollection;
};

// What a report descriptor says the device sends and accepts.
class ReportMap {
public:
  const std::vector<Field> &fields() const { return fields_; }

  // Feature report fields, which the host reads and writes rather than the device sending them. A
  // field's offset is within its feature report's body, after any ID.
  const std::vector<Field> &features() const { return features_; }

  // Output report fields, which the host sends the device, such as a keyboard's lights. A field's
  // offset is within its output report's body, after any ID.
  const std::vector<Field> &outputs() const { return outputs_; }

  const std::vector<Application> &applications() const { return applications_; }
  const std::vector<Collection> &collections() const { return collections_; }

  // The top-level collection that collection `index` is in, which is the application it belongs
  // to: an index into collections(), or kNoCollection for kNoCollection.
  uint16_t outermost(uint16_t index) const;

  // Whether reports start with an ID byte. A descriptor declaring no report IDs describes one
  // report, starting at the first field.
  bool identified() const { return identified_; }

  // Bytes in an input report's body, excluding the ID. Zero for an ID this descriptor does not
  // describe.
  size_t length(uint8_t reportId) const;

  // Bytes in a feature report's body, excluding the ID. Zero for an ID with no feature fields.
  size_t featureLength(uint8_t reportId) const;

  // Bytes in an output report's body, excluding the ID. Zero for an ID with no output fields.
  size_t outputLength(uint8_t reportId) const;

  // Parses a report descriptor's input, output and feature items and its application collections.
  // False if the descriptor is malformed, has no input fields, or is larger than this driver
  // supports.
  bool parse(const uint8_t *bytes, size_t length);

private:
  struct ReportLength {
    uint8_t id;
    unsigned bits;
  };

  static unsigned &bitsOf(std::vector<ReportLength> &lengths, uint8_t reportId);
  static size_t lengthOf(const std::vector<ReportLength> &lengths, uint8_t reportId);

  std::vector<Field> fields_;
  std::vector<Field> features_;
  std::vector<Field> outputs_;
  std::vector<Application> applications_;
  std::vector<Collection> collections_;
  std::vector<ReportLength> lengths_;
  std::vector<ReportLength> featureLengths_;
  std::vector<ReportLength> outputLengths_;
  bool identified_ = false;
};

// The report descriptor `bytes` with only those of its top-level application collections that
// `applications` names, as indexes into ReportMap::applications(), as if the device had no others.
// Empty if it is malformed.
std::vector<uint8_t> descriptorOf(const uint8_t *bytes, size_t length,
                                  const std::vector<uint16_t> &applications);

// The value of `field`'s `index`th slot in `report`, sign-extended when the field's logical minimum
// allows negative values. `report` is a report body, after any ID. Zero if the report is too short
// to contain the field, which devices may legitimately send.
int32_t fieldValue(const Field &field, const uint8_t *report, size_t length, unsigned index = 0);

// The usage the array field `field`'s `index`th slot names in `report`, with its page in the top
// half. Zero for a slot naming nothing, as one whose value is outside the field's logical range
// does.
uint32_t arrayUsage(const Field &field, const uint8_t *report, size_t length, unsigned index);

// Writes `value` into `field`'s `index`th slot of the report body `report`, leaving its other bits
// as they are. Nothing happens if the report is too short to contain the field.
void setFieldValue(const Field &field, uint8_t *report, size_t length, int32_t value,
                   unsigned index = 0);

// One part of a HID device that a transport publishes as a device of its own, so that a class
// driver binds each part: a keyboard that is also a mouse is bound by both drivers. See
// drivers/i2c.md#hid-devices.
struct Function {
  // Added to the transport's name for the device, after a slash, or empty when the device is one
  // function and keeps the transport's name: the function's first collection, as `<page>:<usage>`,
  // with `.<n>` after it for the nth collection of the same usage.
  std::string suffix;

  // `hid:<vendor>:<product>`, then `hid-collection:<page>:<usage>` for each application collection
  // in the function, in four hex digits apiece.
  std::vector<std::string> identifiers;

  // The input reports the function receives, by ID, or 0 alone when the descriptor declares no IDs.
  std::vector<uint8_t> reportIds;

  // The output and feature reports whose fields are in the function's collections, by ID, or 0
  // alone when the descriptor declares no IDs and has any.
  std::vector<uint8_t> outputIds;
  std::vector<uint8_t> featureIds;

  // The function's application collections, as indexes into ReportMap::applications(), in the order
  // `identifiers` names them.
  std::vector<uint16_t> applications;

  // Whether any of them is one whose input and output the system keeps from programs; see withheld.
  bool withheld = false;
};

// Whether the system keeps an application collection's input and output reports from programs, so
// that only its own drivers read them: keyboards and keypads, mice and other pointers, digitizers
// (touchpads, touchscreens and pens), and system controls such as the power and sleep buttons. A
// program reading them could see what a person types or where they point, and one sending them
// could act as the person. Their feature reports are not withheld. Chromium protects the same
// collections from web pages, but digitizers. See drivers/i2c.md#programs.
bool withheld(uint16_t usagePage, uint16_t usage);

// The functions a transport publishes a device as. Each application collection is a function,
// except that a device with a digitizer collection, or one declaring no report IDs, is one function
// holding every collection, digitizers first: a touchpad's mouse collection is only its
// compatibility mode and its configuration collection holds the touchpad's input mode, so they are
// the touchpad driver's, and a device without IDs sends one report for every collection. Consumer
// controls come last there, so that a mouse with media buttons is the pointer driver's.
std::vector<Function> deviceFunctions(uint16_t vendor, uint16_t product, const ReportMap &reports);

// Which of `functions` receives the input report `data`, which starts with its ID when `reports`
// declares IDs, or functions.size() for a report none of them does.
size_t functionOf(const std::vector<Function> &functions, const ReportMap &reports,
                  const uint8_t *data, size_t length);
} // namespace desktop::hid
