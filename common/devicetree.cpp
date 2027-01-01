/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Devicetree reading
 *   Desktop Common Component
 **********************************************************/
#include <cstring>
#include <desktop/devicetree.h>
#include <desktop/interrupt_lines.h>

namespace desktop {

uint64_t DevicetreeProperty::number(uint32_t index, uint32_t count) const {
  uint64_t value = 0;
  for (uint32_t i = 0; i < count; ++i) {
    value = (value << 32) | cell(index + i);
  }
  return value;
}

const char *DevicetreeProperty::next(const char *previous) const {
  auto end = reinterpret_cast<const char *>(value_) + length_;
  auto at = previous ? previous + strlen(previous) + 1 : reinterpret_cast<const char *>(value_);
  return ((at < end) && memchr(at, 0, static_cast<size_t>(end - at))) ? at : nullptr;
}

const char *DevicetreeProperty::text() const {
  auto first = value_ ? next(nullptr) : nullptr;
  return first ? first : "";
}

bool DevicetreeProperty::contains(const char *wanted) const {
  if (!value_) {
    return false;
  }
  for (auto entry = next(nullptr); entry; entry = next(entry)) {
    if (!strcmp(entry, wanted)) {
      return true;
    }
  }
  return false;
}

DevicetreeProperty DevicetreeNode::property(const char *name) const {
  for (auto at = properties_;;) {
    auto token = readBigEndian(*at++);
    if (token == kFdtNop) {
      continue;
    }
    if (token != kFdtProperty) {
      return {};
    }

    auto length = readBigEndian(at[0]);
    if (!strcmp(strings_ + readBigEndian(at[1]), name)) {
      return {at + 2, length};
    }
    at += 2 + (length + sizeof(uint32_t) - 1) / sizeof(uint32_t);
  }
}

uint32_t DevicetreeNode::cell(const char *name, uint32_t otherwise) const {
  auto found = property(name);
  return found.cells() ? found.cell(0) : otherwise;
}

bool DevicetreeNode::enabled() const {
  for (auto node = this; node; node = node->parent_) {
    auto status = node->property("status");
    if (status && strcmp(status.text(), "okay") != 0 && strcmp(status.text(), "ok") != 0) {
      return false;
    }
  }
  return true;
}

bool DevicetreeNode::isAt(const char *path, size_t length) const {
  if (!parent_) {
    return !length;
  }

  auto size = strlen(name_);
  return (length > size) && (path[length - size - 1] == '/') &&
         !memcmp(path + length - size, name_, size) && parent_->isAt(path, length - size - 1);
}

uint32_t DevicetreeNode::phandle() const { return cell("phandle", cell("linux,phandle", 0)); }

// A node's own #address-cells and #size-cells are for what is under it, and are not inherited: the
// specification's defaults apply where they are absent.
bool DevicetreeNode::range(uint32_t index, uint64_t &address, uint64_t &size) const {
  if (!parent_) {
    return false;
  }

  auto reg = property("reg");
  auto addressCells = parent_->cell("#address-cells", 2);
  auto sizeCells = parent_->cell("#size-cells", 1);
  auto stride = addressCells + sizeCells;
  if (!stride || ((index + 1) * stride > reg.cells())) {
    return false;
  }

  address = reg.number(index * stride, addressCells);
  size = reg.number(index * stride + addressCells, sizeCells);
  return true;
}

// Each bus's `ranges` says where its children's addresses are on the bus above. An empty one passes
// them on as they are, and with none they are not addresses there at all. Only a simple-bus's
// windows are followed, whose children are where it says and nothing else.
bool DevicetreeNode::reach(uint64_t &address, uint64_t size) const {
  for (auto bus = parent_; bus && bus->parent_; bus = bus->parent_) {
    auto ranges = bus->property("ranges");
    if (!ranges) {
      return false;
    }
    if (!ranges.length()) {
      continue;
    }
    if (!bus->compatible("simple-bus")) {
      return false;
    }

    auto childCells = bus->cell("#address-cells", 2);
    auto parentCells = bus->parent_->cell("#address-cells", 2);
    auto sizeCells = bus->cell("#size-cells", 1);
    auto stride = childCells + parentCells + sizeCells;
    auto found = false;
    for (uint32_t at = 0; !found && (at + stride <= ranges.cells()); at += stride) {
      auto child = ranges.number(at, childCells);
      auto window = ranges.number(at + childCells + parentCells, sizeCells);
      if ((address >= child) && (size <= window) && (address - child <= window - size)) {
        address = ranges.number(at + childCells, parentCells) + (address - child);
        found = true;
      }
    }
    if (!found) {
      return false;
    }
  }
  return true;
}

bool DevicetreeNode::registers(uint32_t index, uint64_t &physical, uint64_t &size) const {
  return range(index, physical, size) && reach(physical, size);
}

uint32_t DevicetreeInterrupts::parentOf(const DevicetreeNode &node) {
  for (auto at = &node; at; at = at->parent()) {
    if (auto parent = at->property("interrupt-parent")) {
      return parent.cells() ? parent.cell(0) : 0;
    }
  }
  return 0;
}

bool DevicetreeInterrupts::select(uint32_t phandle) {
  if (phandle && (phandle == phandle_)) {
    return cells_;
  }

  phandle_ = phandle;
  cells_ = 0;
  forEachNode(fdt_, [&](const DevicetreeNode &node) {
    if (!phandle || (node.phandle() != phandle)) {
      return false;
    }

    // A specifier has no more cells than this for any controller there is.
    constexpr uint32_t kMaxCells = 16;
    auto cells = node.cell("#interrupt-cells", 0);
    cells_ = (cells <= kMaxCells) ? cells : 0;
    kind_ = Kind::kOther;
    if (node.compatible("arm,gic-v3") && (cells_ >= 3)) {
      kind_ = Kind::kGic;
    } else if (node.compatible("apple,aic2") && ((cells_ == 3) || (cells_ == 4))) {
      kind_ = Kind::kAic;
    }
    return true;
  });
  return cells_;
}

bool DevicetreeInterrupts::range(const DevicetreeNode &node, const char *name,
                                 DevicetreeInterrupt &first, uint32_t &count) {
  auto range = node.property(name);
  if (!range.cells() || !select(range.cell(0)) || (range.cells() < 1 + cells_ + 1) ||
      !decode(range, 1, first)) {
    return false;
  }
  count = range.cell(1 + cells_);
  return count;
}

// Both controllers' specifiers start with the kind of interrupt, shared between processors or
// private to each, and have the number within that kind and the trigger. An AIC2's may have the die
// before the number, and what is private to a processor on an Apple chip arrives as a FIQ.
bool DevicetreeInterrupts::decode(const DevicetreeProperty &property, uint32_t at,
                                  DevicetreeInterrupt &interrupt) const {
  constexpr uint32_t kGicShared = 0;
  constexpr uint32_t kGicPrivate = 1;
  constexpr uint32_t kAicShared = 0;
  constexpr uint32_t kAicPrivate = 1;
  constexpr uint32_t kTriggerMask = 0xf;
  constexpr uint32_t kEdgeFalling = 2;
  constexpr uint32_t kLevelHigh = 4;
  constexpr uint32_t kLevelLow = 8;

  if ((kind_ == Kind::kOther) || (at + cells_ > property.cells())) {
    return false;
  }

  auto kind = property.cell(at);
  auto number = property.cell(at + 1);
  auto trigger = property.cell(at + 2);
  bool isPrivate = false;
  if (kind_ == Kind::kGic) {
    isPrivate = kind == kGicPrivate;
    if (!isPrivate && (kind != kGicShared)) {
      return false;
    }
  } else {
    if (cells_ == 4) {
      // One die is all the chips the kernel runs on have.
      if (number) {
        return false;
      }
      number = property.cell(at + 2);
      trigger = property.cell(at + 3);
    }
    isPrivate = kind == kAicPrivate;
    if (!isPrivate && (kind != kAicShared)) {
      return false;
    }
  }

  trigger &= kTriggerMask;
  interrupt.line = (isPrivate ? kPrivateInterruptBase : kSharedInterruptBase) + number;
  interrupt.level = (trigger == kLevelHigh) || (trigger == kLevelLow);
  interrupt.activeLow = (trigger == kEdgeFalling) || (trigger == kLevelLow);
  return true;
}
} // namespace desktop
