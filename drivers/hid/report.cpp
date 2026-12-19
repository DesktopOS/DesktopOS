/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID report descriptors
 *   Desktop Drivers
 **********************************************************/
#include "report.h"

#include <algorithm>
#include <cstdio>

namespace desktop::hid {
namespace {
// A report descriptor is a stream of items: a one-byte prefix giving the item type and data size,
// followed by the data bytes.
constexpr uint8_t kLongItem = 0xfe;

constexpr unsigned kTypeMain = 0;
constexpr unsigned kTypeGlobal = 1;
constexpr unsigned kTypeLocal = 2;

constexpr unsigned kMainInput = 8;
constexpr unsigned kMainOutput = 9;
constexpr unsigned kMainFeature = 11;
constexpr unsigned kMainCollection = 10;
constexpr unsigned kMainEndCollection = 12;

constexpr unsigned kGlobalUsagePage = 0;
constexpr unsigned kGlobalLogicalMinimum = 1;
constexpr unsigned kGlobalLogicalMaximum = 2;
constexpr unsigned kGlobalPhysicalMinimum = 3;
constexpr unsigned kGlobalPhysicalMaximum = 4;
constexpr unsigned kGlobalUnitExponent = 5;
constexpr unsigned kGlobalUnit = 6;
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

constexpr uint32_t kCollectionApplication = 1;
constexpr unsigned kMaximumDepth = 32;

// Limits on what one descriptor may describe. Both are far beyond any keyboard or mouse; they keep
// a device from exhausting this driver's memory with a huge descriptor.
constexpr size_t kMaximumDescriptor = 4096;
constexpr size_t kMaximumFields = 512;
constexpr size_t kMaximumCollections = 256;
constexpr unsigned kMaximumReportBits = 8 * 1024;
constexpr unsigned kMaximumUsages = 512;

struct GlobalState {
  uint16_t usagePage = 0;
  int32_t logicalMinimum = 0;
  int32_t logicalMaximum = 0;
  int32_t physicalMinimum = 0;
  int32_t physicalMaximum = 0;
  int8_t unitExponent = 0;
  uint32_t unit = 0;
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

unsigned &ReportMap::bitsOf(std::vector<ReportLength> &lengths, uint8_t reportId) {
  for (auto &length : lengths) {
    if (length.id == reportId) {
      return length.bits;
    }
  }
  lengths.push_back({reportId, 0});
  return lengths.back().bits;
}

size_t ReportMap::lengthOf(const std::vector<ReportLength> &lengths, uint8_t reportId) {
  for (const auto &length : lengths) {
    if (length.id == reportId) {
      return (length.bits + 7) / 8;
    }
  }
  return 0;
}

size_t ReportMap::length(uint8_t reportId) const { return lengthOf(lengths_, reportId); }

size_t ReportMap::featureLength(uint8_t reportId) const {
  return lengthOf(featureLengths_, reportId);
}

size_t ReportMap::outputLength(uint8_t reportId) const {
  return lengthOf(outputLengths_, reportId);
}

bool ReportMap::parse(const uint8_t *bytes, size_t length) {
  if (!bytes || !length || (length > kMaximumDescriptor)) {
    return false;
  }

  GlobalState global;
  std::vector<GlobalState> stack;
  LocalState local;
  std::vector<uint16_t> open;

  for (size_t at = 0; at < length;) {
    auto prefix = bytes[at];
    if (prefix == kLongItem) {
      // Long items carry their own size and are not defined for anything read here.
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
        // Unsigned when the minimum is not negative: a byte-wide field with range 0 to 255 encodes
        // its maximum as 0xff, which read as signed would be -1.
        global.logicalMaximum =
            global.logicalMinimum < 0 ? signedItem(value, size) : static_cast<int32_t>(value);
        break;
      case kGlobalPhysicalMinimum:
        global.physicalMinimum = signedItem(value, size);
        break;
      case kGlobalPhysicalMaximum:
        global.physicalMaximum =
            global.physicalMinimum < 0 ? signedItem(value, size) : static_cast<int32_t>(value);
        break;
      case kGlobalUnitExponent: {
        // A four-bit signed value (0x0e is -2), though some descriptors write a full signed byte.
        auto exponent = static_cast<int32_t>(value);
        if (value > 0xf) {
          exponent = signedItem(value, size);
        } else if (value & 0x8) {
          exponent -= 0x10;
        }
        global.unitExponent = static_cast<int8_t>(exponent);
        break;
      }
      case kGlobalUnit:
        global.unit = value;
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
      // A four-byte usage carries its page in the top half; shorter ones use the current page.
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

    // Every main item resets the local state, whether or not it used it.
    if (tag == kMainCollection) {
      if ((open.size() >= kMaximumDepth) || (collections_.size() >= kMaximumCollections)) {
        return false;
      }

      auto usage = local.usages.empty() ? 0 : local.usages.front();
      Collection collection;
      collection.usagePage = static_cast<uint16_t>(usage >> 16);
      collection.usage = static_cast<uint16_t>(usage & 0xffff);
      collection.kind = static_cast<uint8_t>(value);
      collection.parent = open.empty() ? kNoCollection : open.back();

      if (open.empty() && ((value & 0xff) == kCollectionApplication) && usage) {
        applications_.push_back(
            {collection.usagePage, collection.usage, static_cast<uint16_t>(collections_.size())});
      }

      open.push_back(static_cast<uint16_t>(collections_.size()));
      collections_.push_back(collection);
      local.clear();
      continue;
    }

    if (tag == kMainEndCollection) {
      if (!open.empty()) {
        open.pop_back();
      }
      local.clear();
      continue;
    }

    if ((tag != kMainInput) && (tag != kMainOutput) && (tag != kMainFeature)) {
      local.clear();
      continue;
    }

    // Input, output and feature reports are separate reports, each with its own offsets, even
    // where they share an ID.
    auto &fields = (tag == kMainFeature) ? features_ : (tag == kMainOutput) ? outputs_ : fields_;
    auto &lengths = (tag == kMainFeature)  ? featureLengths_
                    : (tag == kMainOutput) ? outputLengths_
                                           : lengths_;

    if (!global.reportSize || !global.reportCount || (global.reportSize > 32)) {
      local.clear();
      continue;
    }

    auto &bits = bitsOf(lengths, global.reportId);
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
      field.physicalMinimum = global.physicalMinimum;
      field.physicalMaximum = global.physicalMaximum;
      field.unitExponent = global.unitExponent;
      field.unit = global.unit;
      field.collection = open.empty() ? kNoCollection : open.back();
      field.size = global.reportSize;

      if (field.variable) {
        // One control per slot. Where the descriptor lists fewer usages than slots, the last one
        // covers the rest, as the specification requires, and those slots are one field of that
        // many values: a vendor's blob of hundreds of bytes under one usage, as touchpads' feature
        // reports carry, would otherwise be hundreds of fields.
        for (unsigned i = 0; i < global.reportCount; ++i) {
          if (fields.size() >= kMaximumFields) {
            return false;
          }
          uint32_t usage = 0;
          auto repeated = false;
          if (i < local.usages.size()) {
            usage = local.usages[i];
          } else if (local.hasRange) {
            usage = std::min(local.usageMinimum + i, local.usageMaximum);
          } else {
            usage = local.usages.empty() ? 0 : local.usages.back();
            repeated = true;
          }

          auto one = field;
          one.usagePage = static_cast<uint16_t>(usage >> 16);
          one.usage = usage & 0xffff;
          one.offset = bits + i * global.reportSize;
          one.count = repeated ? global.reportCount - i : 1;
          fields.push_back(one);
          if (repeated) {
            break;
          }
        }
      } else if (fields.size() < kMaximumFields) {
        // An array: each slot names something active.
        if (local.hasRange) {
          field.usagePage = static_cast<uint16_t>(local.usageMinimum >> 16);
          field.usageMinimum = local.usageMinimum & 0xffff;
          field.usageMaximum = local.usageMaximum & 0xffff;
        } else if (!local.usages.empty()) {
          field.usagePage = static_cast<uint16_t>(local.usages.front() >> 16);
          field.usages = local.usages;
        }
        field.offset = bits;
        field.count = global.reportCount;
        fields.push_back(field);
      } else {
        return false;
      }
    }

    bits += span;
    local.clear();
  }

  return !fields_.empty();
}

std::vector<uint8_t> descriptorOf(const uint8_t *bytes, size_t length,
                                  const std::vector<uint16_t> &applications) {
  std::vector<uint8_t> kept;
  // What is said of the next collection, before it is known whether it is kept.
  std::vector<uint8_t> locals;
  auto usage = false;
  unsigned depth = 0;
  uint16_t application = 0;
  auto keeping = false;
  for (size_t at = 0; at < length;) {
    auto prefix = bytes[at];
    auto size = static_cast<size_t>(prefix & 3);
    size = 1 + ((size == 3) ? 4 : size);
    if (prefix == kLongItem) {
      size = (at + 2 > length) ? length : 3 + size_t{bytes[at + 1]};
    }
    if (size > length - at) {
      return {};
    }
    const auto *item = bytes + at;
    at += size;
    if (prefix == kLongItem) {
      continue;
    }
    auto type = static_cast<unsigned>((prefix >> 2) & 3);
    auto tag = static_cast<unsigned>(prefix >> 4);
    // The global state lasts from one collection into the next, so it is kept whole.
    if (type == kTypeGlobal) {
      kept.insert(kept.end(), item, item + size);
      continue;
    }
    if (type == kTypeLocal) {
      auto &into = depth ? kept : locals;
      if (!depth || keeping) {
        into.insert(into.end(), item, item + size);
      }
      usage = usage || (!depth && (tag == kLocalUsage));
      continue;
    }
    if (type != kTypeMain) {
      continue;
    }
    if (tag == kMainCollection) {
      if (!depth) {
        // Counted as parse counts them.
        auto counted = usage && (size > 1) && (item[1] == kCollectionApplication);
        keeping = counted && std::ranges::contains(applications, application);
        application += counted ? 1 : 0;
        if (keeping) {
          kept.insert(kept.end(), locals.begin(), locals.end());
        }
      }
      ++depth;
    }
    if (depth && keeping) {
      kept.insert(kept.end(), item, item + size);
    }
    if (tag == kMainEndCollection) {
      if (!depth) {
        return {};
      }
      --depth;
    }
    if (!depth) {
      locals.clear();
      usage = false;
    }
  }
  return depth ? std::vector<uint8_t>() : kept;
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

uint32_t arrayUsage(const Field &field, const uint8_t *report, size_t length, unsigned index) {
  // A slot holds a logical value, the first of which names the first usage.
  auto value = fieldValue(field, report, length, index);
  if ((index >= field.count) || (value < field.logicalMinimum) || (value > field.logicalMaximum)) {
    return 0;
  }
  auto at = static_cast<uint32_t>(value) - static_cast<uint32_t>(field.logicalMinimum);
  if (!field.usages.empty()) {
    return (at < field.usages.size()) ? field.usages[at] : 0;
  }
  if (at > field.usageMaximum - std::min(field.usageMinimum, field.usageMaximum)) {
    return 0;
  }
  return (uint32_t{field.usagePage} << 16) | (field.usageMinimum + at);
}

void setFieldValue(const Field &field, uint8_t *report, size_t length, int32_t value,
                   unsigned index) {
  if (!field.size || (field.size > 32) || (index >= field.count)) {
    return;
  }
  auto start = field.offset + index * field.size;
  if (start + field.size > 8 * length) {
    return;
  }
  auto bits = static_cast<uint32_t>(value);
  for (unsigned i = 0; i < field.size; ++i) {
    auto bit = start + i;
    auto mask = static_cast<uint8_t>(1u << (bit % 8));
    if (bits & (1u << i)) {
      report[bit / 8] |= mask;
    } else {
      report[bit / 8] &= static_cast<uint8_t>(~mask);
    }
  }
}

uint16_t ReportMap::outermost(uint16_t index) const {
  // Parents come before their children, so a walk up ends; the bound guards a corrupt table.
  for (size_t steps = 0; (index < collections_.size()) && (steps <= collections_.size()); ++steps) {
    auto parent = collections_[index].parent;
    if (parent == kNoCollection) {
      return index;
    }
    index = parent;
  }
  return kNoCollection;
}

std::vector<Function> deviceFunctions(uint16_t vendor, uint16_t product, const ReportMap &reports) {
  char text[40];
  snprintf(text, sizeof(text), "hid:%04x:%04x", vendor, product);
  std::string device = text;
  auto collectionName = [&](const Application &application) {
    snprintf(text, sizeof(text), "%04x:%04x", application.usagePage, application.usage);
    return std::string(text);
  };
  auto addIds = [&](std::vector<uint8_t> &ids, const std::vector<Field> &fields,
                    uint16_t application) {
    for (const auto &field : fields) {
      if ((reports.outermost(field.collection) == application) &&
          (std::find(ids.begin(), ids.end(), field.reportId) == ids.end())) {
        ids.push_back(field.reportId);
      }
    }
  };
  auto addReports = [&](Function &function, uint16_t application) {
    addIds(function.reportIds, reports.fields(), application);
    addIds(function.outputIds, reports.outputs(), application);
    addIds(function.featureIds, reports.features(), application);
  };
  auto addApplication = [&](Function &function, size_t index) {
    const auto &application = reports.applications()[index];
    function.identifiers.push_back("hid-collection:" + collectionName(application));
    function.applications.push_back(static_cast<uint16_t>(index));
    function.withheld = function.withheld || withheld(application.usagePage, application.usage);
  };

  const auto &applications = reports.applications();
  auto whole = !reports.identified() ||
               std::any_of(applications.begin(), applications.end(), [](const auto &application) {
                 return application.usagePage == kPageDigitizer;
               });
  std::vector<Function> functions;
  if (whole) {
    Function function;
    function.identifiers.push_back(device);
    for (auto rank : {0, 1, 2}) {
      for (size_t index = 0; index < applications.size(); ++index) {
        auto page = applications[index].usagePage;
        if (((page == kPageDigitizer) ? 0 : (page == kPageConsumer) ? 2 : 1) == rank) {
          addApplication(function, index);
        }
      }
    }
    if (!reports.identified()) {
      function.reportIds.push_back(0);
      if (!reports.outputs().empty()) {
        function.outputIds.push_back(0);
      }
      if (!reports.features().empty()) {
        function.featureIds.push_back(0);
      }
    } else {
      for (const auto &application : applications) {
        addReports(function, application.collection);
      }
    }
    functions.push_back(std::move(function));
    return functions;
  }

  for (size_t index = 0; index < applications.size(); ++index) {
    const auto &application = applications[index];
    Function function;
    auto name = collectionName(application);
    function.identifiers = {device};
    addApplication(function, index);
    auto same = std::count_if(functions.begin(), functions.end(), [&](const Function &other) {
      return other.identifiers[1] == function.identifiers[1];
    });
    function.suffix = same ? name + "." + std::to_string(same + 1) : name;
    addReports(function, application.collection);
    functions.push_back(std::move(function));
  }
  if (functions.size() == 1) {
    functions.front().suffix.clear();
  }
  return functions;
}

bool withheld(uint16_t usagePage, uint16_t usage) {
  if ((usagePage == kPageKeyboard) || (usagePage == kPageDigitizer)) {
    return true;
  }
  if (usagePage != kPageGenericDesktop) {
    return false;
  }
  // System Control to System Warm Restart, and System Dock to System Display Swap.
  return (usage == kUsagePointer) || (usage == kUsageMouse) || (usage == kUsageKeyboard) ||
         (usage == kUsageKeypad) || ((usage >= 0x80) && (usage <= 0x8f)) ||
         ((usage >= 0xa0) && (usage <= 0xb7));
}

size_t functionOf(const std::vector<Function> &functions, const ReportMap &reports,
                  const uint8_t *data, size_t length) {
  uint8_t id = 0;
  if (reports.identified()) {
    if (!length) {
      return functions.size();
    }
    id = data[0];
  }
  for (size_t i = 0; i < functions.size(); ++i) {
    const auto &ids = functions[i].reportIds;
    if (std::find(ids.begin(), ids.end(), id) != ids.end()) {
      return i;
    }
  }
  return functions.size();
}
} // namespace desktop::hid
