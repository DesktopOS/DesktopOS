/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI function helpers
 *   Desktop PCI Library
 **********************************************************/
#include <pci/pci.h>

namespace desktop::pci {
namespace {
constexpr size_t kCommand = 0x04;
constexpr size_t kStatus = 0x06;
constexpr size_t kCapabilityPointer = 0x34;
constexpr uint16_t kCommandMemory = 1 << 1;
constexpr uint16_t kCommandBusMaster = 1 << 2;
constexpr uint16_t kStatusCapabilities = 1 << 4;

constexpr size_t kCapabilityId = 0;
constexpr size_t kCapabilityNext = 1;
constexpr uint8_t kCapabilityMsi = 0x05;
constexpr uint8_t kCapabilityMsix = 0x11;

constexpr size_t kMsixControl = 0x02;
constexpr size_t kMsixTable = 0x04;
constexpr size_t kMsixPending = 0x08;
constexpr uint16_t kMsixEnable = 1 << 15;
constexpr uint16_t kMsixFunctionMask = 1 << 14;
constexpr uint16_t kMsixTableSizeMask = 0x7ff;
constexpr size_t kMsixEntrySize = 16;
constexpr uint32_t kMsixBarMask = 7;
constexpr size_t kMsixAddressLow = 0x00;
constexpr size_t kMsixAddressHigh = 0x04;
constexpr size_t kMsixData = 0x08;
constexpr size_t kMsixVectorControl = 0x0c;
constexpr uint32_t kMsixMasked = 1;

constexpr size_t kMsiControl = 0x02;
constexpr size_t kMsiAddressLow = 0x04;
constexpr size_t kMsiAddressHigh = 0x08;
constexpr size_t kMsiData32 = 0x08;
constexpr size_t kMsiData64 = 0x0c;
constexpr size_t kMsiMask32 = 0x0c;
constexpr size_t kMsiMask64 = 0x10;
constexpr uint16_t kMsiEnable = 1 << 0;
constexpr uint16_t kMsiMultipleEnableMask = 7 << 4;
constexpr uint16_t kMsi64Bit = 1 << 7;
constexpr uint16_t kMsiMaskable = 1 << 8;

// Where MSI's pending bits are, four bytes after its mask bits.
constexpr size_t kMsiPendingAfterMask = 0x04;

uint8_t read8(volatile const uint8_t *base, size_t offset) { return base[offset]; }

uint16_t read16(volatile const uint8_t *base, size_t offset) {
  return *reinterpret_cast<volatile const uint16_t *>(base + offset);
}

uint32_t read32(volatile const uint8_t *base, size_t offset) {
  return *reinterpret_cast<volatile const uint32_t *>(base + offset);
}

void write16(volatile uint8_t *base, size_t offset, uint16_t value) {
  *reinterpret_cast<volatile uint16_t *>(base + offset) = value;
}

void write32(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}
} // namespace

void Function::probe(volatile void *configuration, bool table) {
  configuration_ = static_cast<volatile uint8_t *>(configuration);
  msixCapability_ = 0;
  msiCapability_ = 0;
  msixTableSize_ = 0;
  needed_ = 0;
  selected_ = Selection::kNone;

  auto command = read16(configuration_, kCommand);
  write16(configuration_, kCommand,
          static_cast<uint16_t>(command | kCommandMemory | kCommandBusMaster));

  if (!(read16(configuration_, kStatus) & kStatusCapabilities)) {
    return;
  }

  auto at = read8(configuration_, kCapabilityPointer);
  for (unsigned steps = 0; at && (steps < 64); ++steps) {
    auto capability = configuration_ + at;
    auto identifier = read8(capability, kCapabilityId);
    if ((identifier == kCapabilityMsix) && table && !msixCapability_) {
      auto place = read32(capability, kMsixTable);
      auto pending = read32(capability, kMsixPending);
      msixCapability_ = at;
      msixBar_ = static_cast<uint8_t>(place & kMsixBarMask);
      msixOffset_ = place & ~kMsixBarMask;
      pendingBar_ = static_cast<uint8_t>(pending & kMsixBarMask);
      pendingOffset_ = pending & ~kMsixBarMask;
      msixTableSize_ = (read16(capability, kMsixControl) & kMsixTableSizeMask) + 1u;
      needed_ |= 1u << msixBar_;
    } else if ((identifier == kCapabilityMsi) && !msiCapability_) {
      msiCapability_ = at;
    }
    at = read8(capability, kCapabilityNext);
  }
}

unsigned Function::vectorCount() const {
  if (msixCapability_) {
    return msixTableSize_;
  }
  return msiCapability_ ? 1 : 0;
}

bool Function::programVectors(volatile uint8_t *const *bars, const Message *messages,
                              unsigned count, const char *&reason) {
  reason = nullptr;
  selected_ = Selection::kNone;

  if (!count || (count > vectorCount())) {
    reason = vectorCount() ? "more vectors than the function has" : "no MSI-X or MSI capability";
    return false;
  }

  // Prefer MSI-X because its independently maskable table entries have no width restrictions and
  // it is also the form xHCI and modern virtio implementations normally provide.
  if (msixCapability_) {
    if (!bars || !bars[msixBar_]) {
      reason = "MSI-X table BAR was not mapped";
      return false;
    }

    for (unsigned vector = 0; vector < count; ++vector) {
      auto entry = bars[msixBar_] + msixOffset_ + vector * kMsixEntrySize;
      write32(entry, kMsixVectorControl, kMsixMasked);
      write32(entry, kMsixAddressLow, static_cast<uint32_t>(messages[vector].address));
      write32(entry, kMsixAddressHigh, static_cast<uint32_t>(messages[vector].address >> 32));
      write32(entry, kMsixData, messages[vector].data);
      write32(entry, kMsixVectorControl, 0);
    }

    auto capability = configuration_ + msixCapability_;
    auto control = read16(capability, kMsixControl);
    control = static_cast<uint16_t>((control | kMsixEnable) & ~kMsixFunctionMask);
    write16(capability, kMsixControl, control);
    selected_ = Selection::kMsix;
    return true;
  }

  if (msiCapability_) {
    auto address = messages[0].address;
    auto data = messages[0].data;
    auto capability = configuration_ + msiCapability_;
    auto control = read16(capability, kMsiControl);
    auto is64Bit = (control & kMsi64Bit) != 0;
    if (!is64Bit && (address >> 32)) {
      reason = "only 32-bit MSI, but the interrupt target is above 4 GB";
      return false;
    }

    // Disable while changing the message, and request exactly one vector regardless of how many the
    // function supports.
    write16(capability, kMsiControl,
            static_cast<uint16_t>(control & ~(kMsiEnable | kMsiMultipleEnableMask)));
    write32(capability, kMsiAddressLow, static_cast<uint32_t>(address));
    if (is64Bit) {
      write32(capability, kMsiAddressHigh, static_cast<uint32_t>(address >> 32));
      write16(capability, kMsiData64, static_cast<uint16_t>(data));
    } else {
      write16(capability, kMsiData32, static_cast<uint16_t>(data));
    }

    if (control & kMsiMaskable) {
      auto maskOffset = is64Bit ? kMsiMask64 : kMsiMask32;
      write32(capability, maskOffset, read32(capability, maskOffset) & ~uint32_t{1});
    }

    control = static_cast<uint16_t>((control & ~kMsiMultipleEnableMask) | kMsiEnable);
    write16(capability, kMsiControl, control);
    selected_ = Selection::kMsi;
    return true;
  }

  reason = "no MSI-X or MSI capability";
  return false;
}

Function::Health Function::health(volatile uint8_t *const *bars, const Message &expected) const {
  Health health;
  health.command = read16(configuration_, kCommand);
  health.status = read16(configuration_, kStatus);
  health.access = (health.command & (kCommandMemory | kCommandBusMaster)) ==
                  (kCommandMemory | kCommandBusMaster);

  if (selected_ == Selection::kMsix && bars && bars[msixBar_]) {
    auto control = read16(configuration_ + msixCapability_, kMsixControl);
    health.enabled = (control & kMsixEnable) && !(control & kMsixFunctionMask);

    auto entry = bars[msixBar_] + msixOffset_;
    health.unmasked = !(read32(entry, kMsixVectorControl) & kMsixMasked);
    health.matches =
        read32(entry, kMsixAddressLow) == static_cast<uint32_t>(expected.address) &&
        read32(entry, kMsixAddressHigh) == static_cast<uint32_t>(expected.address >> 32) &&
        read32(entry, kMsixData) == expected.data;
    if (bars[pendingBar_]) {
      health.pending = read32(bars[pendingBar_] + pendingOffset_, 0) & 1;
    }
  } else if (selected_ == Selection::kMsi) {
    auto capability = configuration_ + msiCapability_;
    auto control = read16(capability, kMsiControl);
    auto is64Bit = (control & kMsi64Bit) != 0;
    health.enabled = control & kMsiEnable;

    uint64_t address = read32(capability, kMsiAddressLow);
    if (is64Bit) {
      address |= uint64_t{read32(capability, kMsiAddressHigh)} << 32;
    }
    auto data = read16(capability, is64Bit ? kMsiData64 : kMsiData32);
    health.matches = address == expected.address && data == static_cast<uint16_t>(expected.data);

    health.unmasked = true;
    if (control & kMsiMaskable) {
      auto maskOffset = is64Bit ? kMsiMask64 : kMsiMask32;
      health.unmasked = !(read32(capability, maskOffset) & 1);
      health.pending = read32(capability, maskOffset + kMsiPendingAfterMask) & 1;
    }
  }
  return health;
}
} // namespace desktop::pci
