/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   USB HID report descriptors
 *   Desktop Drivers
 **********************************************************/
#include "report.h"

#include <algorithm>

namespace desktop::usb_hid {
namespace {
// A report descriptor is a stream of items: a one byte prefix saying what the item is and how many
// data bytes follow, and then those bytes.
constexpr uint8_t kLongItem = 0xfe;

constexpr unsigned kTypeMain = 0;
constexpr unsigned kTypeGlobal = 1;
constexpr unsigned kTypeLocal = 2;

constexpr unsigned kMainInput = 8;
constexpr unsigned kMainCollection = 10;
constexpr unsigned kMainEndCollection = 12;

constexpr unsigned kGlobalUsagePage = 0;
constexpr unsigned kGlobalLogicalMinimum = 1;
constexpr unsigned kGlobalLogicalMaximum = 2;
constexpr unsigned kGlobalReportSize = 7;
constexpr unsigned kGlobalReportId = 8;
constexpr unsigned kGlobalReportCount = 9;
constexpr unsigned kGlobalPush = 10;
constexpr unsigned kGlobalPop = 11;

constexpr unsigned kLocalUsage = 0;
constexpr unsigned kLocalUsageMinimum = 1;
constexpr unsigned kLocalUsageMaximum = 2;

constexpr uint32_t kInputConstant = 1 << 0;
constexpr uint32_t kInputVariable = 1 << 1;
constexpr uint32_t kInputRelative = 1 << 2;

// What one descriptor may describe. Both are far past any keyboard or mouse and are here so that a
// device cannot spend this driver's memory by describing itself at length.
constexpr size_t kMaximumDescriptor = 4096;
constexpr size_t kMaximumFields = 512;
constexpr unsigned kMaximumReportBits = 8 * 1024;
constexpr unsigned kMaximumUsages = 512;

struct GlobalState {
  uint16_t usagePage = 0;
  int32_t logicalMinimum = 0;
  int32_t logicalMaximum = 0;
  unsigned reportSize = 0;
  unsigned reportCount = 0;
  uint8_t reportId = 0;
};

struct LocalState {
  std::vector<uint32_t> usages;
  uint32_t usageMinimum = 0;
  uint32_t usageMaximum = 0;
  bool hasRange = false;

  void clear() {
    usages.clear();
    usageMinimum = 0;
    usageMaximum = 0;
    hasRange = false;
  }
};

int32_t signedItem(uint32_t value, unsigned bytes) {
  if (!bytes || (bytes > 4)) {
    return static_cast<int32_t>(value);
  }
  auto bits = bytes * 8;
  if (bits < 32 && (value & (1u << (bits - 1)))) {
    return static_cast<int32_t>(value | (0xffffffffu << bits));
  }
  return static_cast<int32_t>(value);
}
} // namespace

unsigned &ReportMap::bitsOf(uint8_t reportId) {
  for (auto &length : lengths_) {
    if (length.id == reportId) {
      return length.bits;
    }
  }
  lengths_.push_back({reportId, 0});
  return lengths_.back().bits;
}

size_t ReportMap::length(uint8_t reportId) const {
  for (const auto &length : lengths_) {
    if (length.id == reportId) {
      return (length.bits + 7) / 8;
    }
  }
  return 0;
}

bool ReportMap::parse(const uint8_t *bytes, size_t length) {
  if (!bytes || !length || (length > kMaximumDescriptor)) {
    return false;
  }

  GlobalState global;
  std::vector<GlobalState> stack;
  LocalState local;

  for (size_t at = 0; at < length;) {
    auto prefix = bytes[at];
    if (prefix == kLongItem) {
      // Long items carry their own size and are defined for nothing this reads.
      if (at + 2 > length) {
        return false;
      }
      auto size = static_cast<size_t>(bytes[at + 1]);
      if (at + 3 + size > length) {
        return false;
      }
      at += 3 + size;
      continue;
    }

    auto size = static_cast<unsigned>(prefix & 3);
    if (size == 3) {
      size = 4;
    }
    if (at + 1 + size > length) {
      return false;
    }

    uint32_t value = 0;
    for (unsigned i = 0; i < size; ++i) {
      value |= uint32_t{bytes[at + 1 + i]} << (i * 8);
    }
    auto type = static_cast<unsigned>((prefix >> 2) & 3);
    auto tag = static_cast<unsigned>(prefix >> 4);
    at += 1 + size;

    if (type == kTypeGlobal) {
      switch (tag) {
      case kGlobalUsagePage:
        global.usagePage = static_cast<uint16_t>(value);
        break;
      case kGlobalLogicalMinimum:
        global.logicalMinimum = signedItem(value, size);
        break;
      case kGlobalLogicalMaximum:
        // Unsigned where the minimum is not negative: a byte-wide field whose range is 0 to 255
        // writes its maximum as 0xff, which read as a signed item would be -1.
        global.logicalMaximum =
            global.logicalMinimum < 0 ? signedItem(value, size) : static_cast<int32_t>(value);
        break;
      case kGlobalReportSize:
        global.reportSize = value;
        break;
      case kGlobalReportId:
        global.reportId = static_cast<uint8_t>(value);
        identified_ = true;
        break;
      case kGlobalReportCount:
        global.reportCount = value;
        break;
      case kGlobalPush:
        if (stack.size() >= 16) {
          return false;
        }
        stack.push_back(global);
        break;
      case kGlobalPop:
        if (stack.empty()) {
          return false;
        }
        global = stack.back();
        stack.pop_back();
        break;
      default:
        break;
      }
      continue;
    }

    if (type == kTypeLocal) {
      if (local.usages.size() >= kMaximumUsages) {
        return false;
      }
      // A four byte usage carries its page in the top half; a shorter one takes the page in force.
      switch (tag) {
      case kLocalUsage:
        local.usages.push_back(size == 4 ? value : ((uint32_t{global.usagePage} << 16) | value));
        break;
      case kLocalUsageMinimum:
        local.usageMinimum = size == 4 ? value : ((uint32_t{global.usagePage} << 16) | value);
        local.hasRange = true;
        break;
      case kLocalUsageMaximum:
        local.usageMaximum = size == 4 ? value : ((uint32_t{global.usagePage} << 16) | value);
        local.hasRange = true;
        break;
      default:
        break;
      }
      continue;
    }

    if (type != kTypeMain) {
      continue;
    }

    // Every main item ends the local state, whether or not this one used it.
    if ((tag == kMainCollection) || (tag == kMainEndCollection)) {
      local.clear();
      continue;
    }

    if (tag != kMainInput) {
      // Output and feature items occupy their own reports, so they move nothing here. The local
      // state still ends with them.
      local.clear();
      continue;
    }

    if (!global.reportSize || !global.reportCount || (global.reportSize > 32)) {
      local.clear();
      continue;
    }

    auto &bits = bitsOf(global.reportId);
    auto span = global.reportSize * global.reportCount;
    if ((span > kMaximumReportBits) || (bits > kMaximumReportBits - span)) {
      return false;
    }

    if (!(value & kInputConstant)) {
      Field field;
      field.reportId = global.reportId;
      field.variable = (value & kInputVariable) != 0;
      field.relative = (value & kInputRelative) != 0;
      field.logicalMinimum = global.logicalMinimum;
      field.logicalMaximum = global.logicalMaximum;
      field.size = global.reportSize;

      if (field.variable) {
        // One control per slot. Where the descriptor named fewer usages than there are slots, the
        // last one it named covers the rest, which is what the specification says to do.
        for (unsigned i = 0; i < global.reportCount; ++i) {
          if (fields_.size() >= kMaximumFields) {
            return false;
          }
          uint32_t usage = 0;
          if (i < local.usages.size()) {
            usage = local.usages[i];
          } else if (local.hasRange) {
            usage = std::min(local.usageMinimum + i, local.usageMaximum);
          } else if (!local.usages.empty()) {
            usage = local.usages.back();
          }

          auto one = field;
          one.usagePage = static_cast<uint16_t>(usage >> 16);
          one.usage = usage & 0xffff;
          one.offset = bits + i * global.reportSize;
          one.count = 1;
          fields_.push_back(one);
        }
      } else if (fields_.size() < kMaximumFields) {
        // An array: every slot holds the usage of something that is on.
        field.usagePage = static_cast<uint16_t>(local.usageMinimum >> 16);
        field.usageMinimum = local.usageMinimum & 0xffff;
        field.usageMaximum = local.usageMaximum & 0xffff;
        field.offset = bits;
        field.count = global.reportCount;
        fields_.push_back(field);
      } else {
        return false;
      }
    }

    bits += span;
    local.clear();
  }

  return !fields_.empty();
}

int32_t fieldValue(const Field &field, const uint8_t *report, size_t length, unsigned index) {
  if (!field.size || (field.size > 32) || (index >= field.count)) {
    return 0;
  }

  auto start = field.offset + index * field.size;
  if ((start + field.size + 7) / 8 > length) {
    return 0;
  }

  uint32_t value = 0;
  for (unsigned i = 0; i < field.size; ++i) {
    auto bit = start + i;
    if (report[bit / 8] & (1u << (bit % 8))) {
      value |= 1u << i;
    }
  }

  if ((field.logicalMinimum < 0) && (field.size < 32) && (value & (1u << (field.size - 1)))) {
    return static_cast<int32_t>(value | (0xffffffffu << field.size));
  }
  return static_cast<int32_t>(value);
}
} // namespace desktop::usb_hid
