/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID touchpad and touchscreen reports
 *   Desktop Drivers
 **********************************************************/
#include "contacts.h"

#include <algorithm>
#include <cmath>

namespace desktop::hid {
namespace {
// The unit item's low nibble is the system and the next its length exponent (HID 1.11, 6.2.2.7).
constexpr uint32_t kUnitSystemMask = 0xf;
constexpr uint32_t kUnitSiLinear = 0x1;
constexpr uint32_t kUnitEnglishLinear = 0x3;
constexpr uint32_t kUnitLengthMask = 0xf0;
constexpr uint32_t kUnitLength = 0x10;

// The Precision Touchpad specification fixes the scan time's unit at 100 microseconds, so that is
// what a descriptor without units means.
constexpr uint32_t kDefaultScanTimeUnit = 100;

// Scan times are sixteen bits and wrap every 6.5 seconds at the usual unit. A gap longer than half
// a wrap is measured by arrival instead, since the counter cannot say how many times it wrapped.
constexpr uint32_t kScanTimeMask = 0xffff;

// A pad type of zero is a depressible surface, a clickpad; one is a pressure pad, which is also the
// button; two has separate buttons.
constexpr int32_t kPadSeparateButtons = 2;

bool within(const ReportMap &reports, uint16_t collection, uint16_t ancestor) {
  const auto &collections = reports.collections();
  for (unsigned steps = 0; collection != kNoCollection && steps < collections.size(); ++steps) {
    if (collection == ancestor) {
      return true;
    }
    collection = collections[collection].parent;
  }
  return false;
}

// A physical extent in micrometers, zero when the descriptor gives no length unit.
uint32_t micrometers(const Field &field) {
  auto span = static_cast<double>(field.physicalMaximum) - field.physicalMinimum;
  if ((span <= 0) || ((field.unit & kUnitLengthMask) != kUnitLength)) {
    return 0;
  }

  double perUnit = 0;
  switch (field.unit & kUnitSystemMask) {
  case kUnitSiLinear:
    perUnit = 10000; // centimeters
    break;
  case kUnitEnglishLinear:
    perUnit = 25400; // inches
    break;
  default:
    return 0;
  }

  return static_cast<uint32_t>(std::lround(span * std::pow(10.0, field.unitExponent) * perUnit));
}

void setField(const Field &field, int32_t value, std::vector<uint8_t> &body) {
  for (unsigned bit = 0; (bit < field.size) && (bit < 32); ++bit) {
    auto at = field.offset + bit;
    if ((at / 8 < body.size()) && ((static_cast<uint32_t>(value) >> bit) & 1)) {
      body[at / 8] = static_cast<uint8_t>(body[at / 8] | (1u << (at % 8)));
    }
  }
}
} // namespace

bool ContactLayout::describe(const ReportMap &reports, uint16_t usage) {
  const auto &collections = reports.collections();
  auto application = kNoCollection;
  for (uint16_t i = 0; i < collections.size(); ++i) {
    if ((collections[i].parent == kNoCollection) && (collections[i].usagePage == kPageDigitizer) &&
        (collections[i].usage == usage)) {
      application = i;
      break;
    }
  }

  if (application == kNoCollection) {
    return false;
  }

  // Slots in descriptor order, one per finger collection.
  std::vector<uint16_t> fingers;
  auto slotOf = [&](uint16_t collection) -> Slot & {
    auto found = std::find(fingers.begin(), fingers.end(), collection);
    if (found != fingers.end()) {
      return slots_[static_cast<size_t>(found - fingers.begin())];
    }
    fingers.push_back(collection);
    slots_.emplace_back();
    return slots_.back();
  };

  // The report is the one carrying the first slot's X.
  auto found = false;
  for (const auto &field : reports.fields()) {
    if (field.variable && (field.usagePage == kPageGenericDesktop) && (field.usage == kUsageX) &&
        within(reports, field.collection, application) && (field.collection != kNoCollection) &&
        (collections[field.collection].usage == kUsageFinger)) {
      reportId_ = field.reportId;
      found = true;
      break;
    }
  }

  if (!found) {
    return false;
  }

  for (const auto &field : reports.fields()) {
    if (!field.variable || (field.reportId != reportId_) ||
        !within(reports, field.collection, application)) {
      continue;
    }

    auto inFinger = (field.collection != kNoCollection) &&
                    (collections[field.collection].usagePage == kPageDigitizer) &&
                    (collections[field.collection].usage == kUsageFinger);
    if (inFinger) {
      auto &slot = slotOf(field.collection);
      if ((field.usagePage == kPageGenericDesktop) && (field.usage == kUsageX)) {
        slot.x = field;
        slot.hasX = true;
      } else if ((field.usagePage == kPageGenericDesktop) && (field.usage == kUsageY)) {
        slot.y = field;
        slot.hasY = true;
      } else if (field.usagePage == kPageDigitizer) {
        switch (field.usage) {
        case kUsageTipSwitch:
          slot.tip = field;
          slot.hasTip = true;
          break;
        case kUsageConfidence:
          slot.confidence = field;
          slot.hasConfidence = true;
          break;
        case kUsageContactIdentifier:
          slot.identifier = field;
          slot.hasIdentifier = true;
          break;
        default:
          break;
        }
      }
      continue;
    }

    if ((field.usagePage == kPageDigitizer) && (field.usage == kUsageContactCount)) {
      count_ = field;
      hasCount_ = true;
    } else if ((field.usagePage == kPageDigitizer) && (field.usage == kUsageScanTime)) {
      scanTime_ = field;
      hasScanTime_ = true;
    } else if ((field.usagePage == kPageButton) && (field.usage == 1)) {
      button_ = field;
      hasButton_ = true;
    }
  }

  // A slot without both axes and a tip switch cannot say where a finger is or whether it is down.
  std::erase_if(slots_, [](const Slot &slot) { return !slot.hasX || !slot.hasY || !slot.hasTip; });
  if (slots_.empty()) {
    return false;
  }

  reportLength_ = reports.length(reportId_);

  const auto &x = slots_.front().x;
  const auto &y = slots_.front().y;
  surface_.width = static_cast<uint32_t>(x.logicalMaximum - x.logicalMinimum + 1);
  surface_.height = static_cast<uint32_t>(y.logicalMaximum - y.logicalMinimum + 1);
  surface_.widthMicrometers = micrometers(x);
  surface_.heightMicrometers = micrometers(y);
  surface_.contacts = static_cast<uint8_t>(std::min<size_t>(slots_.size(), 255));

  if (hasScanTime_) {
    scanTimeUnit_ = kDefaultScanTimeUnit;
    // Seconds (SI linear, time exponent one) scaled by ten to the exponent.
    if ((scanTime_.unit == 0x1001) && (scanTime_.unitExponent >= -6) &&
        (scanTime_.unitExponent <= 0)) {
      scanTimeUnit_ =
          static_cast<uint32_t>(std::lround(std::pow(10.0, scanTime_.unitExponent + 6)));
    }
  }

  for (const auto &field : reports.features()) {
    if (!field.variable || (field.usagePage != kPageDigitizer)) {
      continue;
    }

    // Input Mode and Selective Reporting belong to the Device Configuration collection rather than
    // the touch pad's, so they are accepted anywhere. A report count above one with the one usage
    // repeats it, which is how some pads come to declare two Input Mode fields; the first is kept.
    if (field.usage == kUsageInputMode) {
      if (!hasInputMode_) {
        inputMode_ = field;
        hasInputMode_ = true;
        inputModeLength_ = reports.featureLength(field.reportId);
      }
    } else if ((field.usage == kUsageSurfaceSwitch) && !hasSurfaceSwitch_) {
      surfaceSwitch_ = field;
      hasSurfaceSwitch_ = true;
    } else if ((field.usage == kUsageButtonSwitch) && !hasButtonSwitch_) {
      buttonSwitch_ = field;
      hasButtonSwitch_ = true;
    } else if ((field.usage == kUsageContactCountMaximum) &&
               within(reports, field.collection, application)) {
      countMaximum_ = field;
      hasCountMaximum_ = true;
    } else if ((field.usage == kUsagePadType) && within(reports, field.collection, application)) {
      padType_ = field;
      hasPadType_ = true;
    }
  }

  // The switches share a report; a button switch elsewhere than the surface switch is left alone.
  if (hasSurfaceSwitch_ && hasButtonSwitch_ &&
      (buttonSwitch_.reportId != surfaceSwitch_.reportId)) {
    hasButtonSwitch_ = false;
  }
  if (auto report = selectiveReportingReport()) {
    selectiveReportingLength_ = reports.featureLength(*report);
  }

  return true;
}

std::optional<uint8_t> ContactLayout::selectiveReportingReport() const {
  if (hasSurfaceSwitch_) {
    return surfaceSwitch_.reportId;
  }
  if (hasButtonSwitch_) {
    return buttonSwitch_.reportId;
  }
  return std::nullopt;
}

std::vector<uint8_t> ContactLayout::selectiveReportingBody() const {
  std::vector<uint8_t> body(selectiveReportingLength_, 0);
  if (hasSurfaceSwitch_) {
    setField(surfaceSwitch_, 1, body);
  }
  if (hasButtonSwitch_) {
    setField(buttonSwitch_, 1, body);
  }
  return body;
}

std::optional<uint8_t> ContactLayout::inputModeReport() const {
  if (!hasInputMode_) {
    return std::nullopt;
  }
  return inputMode_.reportId;
}

std::vector<uint8_t> ContactLayout::inputModeBody(int32_t mode) const {
  std::vector<uint8_t> body(inputModeLength_, 0);
  setField(inputMode_, mode, body);
  return body;
}

std::optional<uint8_t> ContactLayout::capabilitiesReport() const {
  if (hasCountMaximum_) {
    return countMaximum_.reportId;
  }
  if (hasPadType_) {
    return padType_.reportId;
  }
  return std::nullopt;
}

void ContactLayout::readCapabilities(const uint8_t *body, size_t length) {
  if (hasCountMaximum_ && (countMaximum_.reportId == *capabilitiesReport())) {
    auto most = fieldValue(countMaximum_, body, length);
    if (most > 0) {
      surface_.contacts = static_cast<uint8_t>(std::min(most, 255));
    }
  }

  if (hasPadType_ && (padType_.reportId == *capabilitiesReport())) {
    surface_.clickpad = fieldValue(padType_, body, length) != kPadSeparateButtons;
  }
}

bool ContactLayout::decode(const uint8_t *body, size_t length, ContactReport &into) const {
  if (length < reportLength_) {
    return false;
  }

  into = {};
  into.contacts.reserve(slots_.size());
  for (size_t i = 0; i < slots_.size(); ++i) {
    const auto &slot = slots_[i];
    Contact contact;
    contact.touching = fieldValue(slot.tip, body, length) != 0;
    contact.finger = !slot.hasConfidence || (fieldValue(slot.confidence, body, length) != 0);
    contact.identifier = slot.hasIdentifier
                             ? static_cast<uint32_t>(fieldValue(slot.identifier, body, length))
                             : static_cast<uint32_t>(i);
    contact.x = fieldValue(slot.x, body, length) - slot.x.logicalMinimum;
    contact.y = fieldValue(slot.y, body, length) - slot.y.logicalMinimum;
    into.contacts.push_back(contact);
  }

  // A device without a contact count reports every slot, with the tip switch saying which hold one.
  into.count = hasCount_ ? static_cast<uint32_t>(fieldValue(count_, body, length))
                         : static_cast<uint32_t>(slots_.size());
  into.button = hasButton_ && (fieldValue(button_, body, length) != 0);
  if (hasScanTime_) {
    into.timed = true;
    into.scanTime = static_cast<uint32_t>(fieldValue(scanTime_, body, length));
  }

  return true;
}

std::optional<ContactFrame> ContactFrames::add(const ContactReport &report, uint64_t arrived) {
  // A report with a count starts a frame, and so does any report when none is being gathered. One
  // arriving with a count while another is still being gathered means a report was lost; the
  // partial frame is dropped rather than reported with contacts missing.
  if (report.count || !remaining_) {
    if (report.timed && scanTimeUnit_ && started_) {
      auto ticks = (report.scanTime - lastScan_) & kScanTimeMask;
      auto measured = static_cast<uint64_t>(ticks) * scanTimeUnit_;
      auto elapsed = arrived - lastArrival_;
      auto wrap = static_cast<uint64_t>(kScanTimeMask + 1) * scanTimeUnit_;
      time_ += (elapsed > wrap / 2) ? elapsed : measured;
    } else if (!started_) {
      time_ = arrived;
    } else {
      time_ = std::max(time_, arrived);
    }

    started_ = true;
    lastScan_ = report.scanTime;
    lastArrival_ = arrived;

    pending_ = {};
    pending_.time = time_;
    pending_.button = report.button;
    remaining_ = report.count;
  }

  auto take = std::min<size_t>(remaining_, report.contacts.size());
  pending_.contacts.insert(pending_.contacts.end(), report.contacts.begin(),
                           report.contacts.begin() + static_cast<std::ptrdiff_t>(take));
  remaining_ -= static_cast<uint32_t>(take);
  pending_.button = pending_.button || report.button;

  if (remaining_) {
    return std::nullopt;
  }

  return std::move(pending_);
}
} // namespace desktop::hid
