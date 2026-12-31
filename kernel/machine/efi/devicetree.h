/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Adding to a devicetree
 *   Desktop Boot Loader
 **********************************************************/
#pragma once
#include <desktop/devicetree.h>
#include <stdint.h>

// Copies the firmware's devicetree with what the loader has to tell the kernel added: properties
// of /chosen, and memory the kernel must leave alone. Independent of UEFI, so that
// devicetree_test.cpp can run it on the build machine.
namespace desktop::efi {

// A property given to /chosen, in place of any of that name the firmware's tree has. The value is
// written as it is, so numbers in it have to be big-endian.
struct ChosenProperty {
  const char *name;
  const void *value;
  uint32_t length;
};

// The most runs of memory reserveMemory() can add to a copy.
constexpr uint32_t kMaxReservations = 96;

class DevicetreeCopy {
public:
  DevicetreeCopy(const FdtHeader *from, const ChosenProperty *properties, unsigned count)
      : from_(from), properties_(properties), count_(count) {}

  // No fewer bytes than the copy takes, or zero if `from` is not a devicetree.
  uint64_t room() const {
    auto total = readBigEndian(from_->totalSize);
    auto structure = readBigEndian(from_->structureOffset);
    auto strings = readBigEndian(from_->stringsOffset);
    if ((readBigEndian(from_->magic) != kFdtMagic) || (structure > total) ||
        (readBigEndian(from_->structureSize) > total - structure) || (strings > total) ||
        (readBigEndian(from_->stringsSize) > total - strings) || (structure % 4)) {
      return 0;
    }

    uint64_t size = kStructure + readBigEndian(from_->structureSize) +
                    readBigEndian(from_->stringsSize) + kChosenNode;
    for (unsigned i = 0; i < count_; ++i) {
      size += 12 + cellsFor(properties_[i].length) * 4 + length(properties_[i].name) + 1;
    }
    return size;
  }

  // Writes the copy at `to`, which has room() bytes and is aligned to eight. False if the tree
  // is not well formed.
  //
  // It says nothing is reserved until reserveMemory() is called. The firmware's own list is left
  // out, since its memory map says the same, and more.
  bool write(void *to) {
    auto *bytes = static_cast<uint8_t *>(to);
    clear(bytes, kStructure);
    out_ = reinterpret_cast<uint32_t *>(bytes + kStructure);
    if (!copyStructure()) {
      return false;
    }

    auto structureSize = static_cast<uint32_t>(reinterpret_cast<uint8_t *>(out_) - bytes) -
                         static_cast<uint32_t>(kStructure);
    auto stringsSize = readBigEndian(from_->stringsSize);
    auto *strings = reinterpret_cast<uint8_t *>(out_);
    copy(strings, base() + readBigEndian(from_->stringsOffset), stringsSize);
    auto *end = strings + stringsSize;
    for (unsigned i = 0; i < count_; ++i) {
      auto size = length(properties_[i].name) + 1;
      copy(end, properties_[i].name, size);
      end += size;
    }

    FdtHeader header{};
    header.magic = readBigEndian(kFdtMagic);
    header.totalSize = readBigEndian(static_cast<uint32_t>(end - bytes));
    header.structureOffset = readBigEndian(static_cast<uint32_t>(kStructure));
    header.stringsOffset = readBigEndian(static_cast<uint32_t>(strings - bytes));
    header.reservedMemoryOffset = readBigEndian(static_cast<uint32_t>(kReservations));
    header.version = readBigEndian(17);
    header.lastCompatibleVersion = readBigEndian(16);
    header.bootPhysicalCpu = from_->bootPhysicalCpu;
    header.stringsSize = readBigEndian(static_cast<uint32_t>(end - strings));
    header.structureSize = readBigEndian(structureSize);
    copy(bytes, &header, sizeof(header));
    return true;
  }

  // Says in the copy at `tree` that memory is not the kernel's to use. `index` counts up from zero
  // and is below kMaxReservations.
  static void reserveMemory(void *tree, uint32_t index, uint64_t start, uint64_t size) {
    auto *entry =
        reinterpret_cast<uint64_t *>(static_cast<uint8_t *>(tree) + kReservations) + 2 * index;
    entry[0] = __builtin_bswap64(start);
    entry[1] = __builtin_bswap64(size);
  }

private:
  // The copy is the header, the list of what is reserved, which ends with an entry of zeros, the
  // nodes, and the names of their properties.
  static constexpr uint64_t kReservations = sizeof(FdtHeader);
  static constexpr uint64_t kStructure = kReservations + 16 * uint64_t{kMaxReservations + 1};

  // A /chosen of the loader's own, where the tree has none.
  static constexpr uint64_t kChosenNode = 16;
  static constexpr const char *kChosen = "chosen";

  const uint8_t *base() const { return reinterpret_cast<const uint8_t *>(from_); }

  static uint32_t length(const char *text) {
    uint32_t count = 0;
    while (text[count]) {
      ++count;
    }
    return count;
  }

  static bool same(const char *left, const char *right) {
    while (*left && (*left == *right)) {
      ++left;
      ++right;
    }
    return *left == *right;
  }

  static uint64_t cellsFor(uint64_t bytes) { return (bytes + 3) / 4; }

  static void copy(uint8_t *to, const void *from, uint64_t size) {
    const auto *bytes = static_cast<const uint8_t *>(from);
    for (uint64_t at = 0; at < size; ++at) {
      to[at] = bytes[at];
    }
  }

  static void clear(uint8_t *to, uint64_t size) {
    for (uint64_t at = 0; at < size; ++at) {
      to[at] = 0;
    }
  }

  void put(uint32_t cell) { *out_++ = readBigEndian(cell); }

  // `size` bytes, with zeros after them up to a whole cell.
  void put(const void *value, uint32_t size) {
    auto cells = cellsFor(size);
    if (cells) {
      out_[cells - 1] = 0;
    }
    copy(reinterpret_cast<uint8_t *>(out_), value, size);
    out_ += cells;
  }

  void putProperties() {
    auto name = readBigEndian(from_->stringsSize);
    for (unsigned i = 0; i < count_; ++i) {
      put(kFdtProperty);
      put(properties_[i].length);
      put(name);
      put(properties_[i].value, properties_[i].length);
      name += length(properties_[i].name) + 1;
    }
  }

  bool replaced(uint32_t name) const {
    if (name >= readBigEndian(from_->stringsSize)) {
      return false;
    }
    auto *text =
        reinterpret_cast<const char *>(base()) + readBigEndian(from_->stringsOffset) + name;
    for (unsigned i = 0; i < count_; ++i) {
      if (same(text, properties_[i].name)) {
        return true;
      }
    }
    return false;
  }

  // Copies the nodes, a tag at a time, up to the tag that ends them.
  bool copyStructure() {
    auto *at = reinterpret_cast<const uint32_t *>(base() + readBigEndian(from_->structureOffset));
    auto *end = at + readBigEndian(from_->structureSize) / 4;
    unsigned depth = 0;
    bool inChosen = false;
    bool sawChosen = false;
    while (at < end) {
      auto tag = readBigEndian(*at++);
      switch (tag) {
      case kFdtBeginNode: {
        auto *name = reinterpret_cast<const char *>(at);
        uint64_t left = static_cast<uint64_t>(end - at) * 4;
        uint32_t size = 0;
        while ((size < left) && name[size]) {
          ++size;
        }
        if (size == left) {
          return false;
        }

        put(tag);
        put(name, size + 1);
        at += cellsFor(size + 1);
        ++depth;
        if ((depth == 2) && !sawChosen && same(name, kChosen)) {
          inChosen = true;
          sawChosen = true;
          putProperties();
        }
        break;
      }

      case kFdtEndNode:
        if (!depth) {
          return false;
        }
        if ((depth == 1) && !sawChosen) {
          put(kFdtBeginNode);
          put(kChosen, length(kChosen) + 1);
          putProperties();
          put(kFdtEndNode);
        }
        inChosen = inChosen && (depth != 2);
        --depth;
        put(tag);
        break;

      case kFdtProperty: {
        if (end - at < 2) {
          return false;
        }
        auto size = readBigEndian(at[0]);
        auto name = readBigEndian(at[1]);
        at += 2;
        if (cellsFor(size) > static_cast<uint64_t>(end - at)) {
          return false;
        }
        if (!inChosen || (depth != 2) || !replaced(name)) {
          put(tag);
          put(size);
          put(name);
          put(at, size);
        }
        at += cellsFor(size);
        break;
      }

      case kFdtNop:
        break;

      case kFdtEnd:
        put(tag);
        return !depth;

      default:
        return false;
      }
    }
    return false;
  }

  const FdtHeader *from_;
  const ChosenProperty *properties_;
  unsigned count_;
  uint32_t *out_ = nullptr;
};
} // namespace desktop::efi
