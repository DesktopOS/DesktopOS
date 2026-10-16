/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio PCI transport
 *   Desktop Virtio Library
 **********************************************************/
#include <atomic>
#include <virtio/pci.h>

namespace desktop::virtio {
namespace {

// The configuration space registers this reads.
constexpr size_t kStatusRegister = 0x06;
constexpr size_t kCapabilityPointer = 0x34;
constexpr uint16_t kStatusHasCapabilities = 1 << 4;

// A capability is a two-byte header (an identifier and the offset of the next capability, zero at
// the end of the chain) followed by kind-specific fields.
constexpr size_t kCapabilityId = 0x00;
constexpr size_t kCapabilityNext = 0x01;
constexpr size_t kCapabilityLength = 0x02;

constexpr uint8_t kCapabilityVendor = 0x09;

// A virtio capability: which structure it describes, which base address register holds it, and its
// offset within that register.
constexpr size_t kVirtioType = 0x03;
constexpr size_t kVirtioBar = 0x04;
constexpr size_t kVirtioId = 0x05;
constexpr size_t kVirtioOffset = 0x08;
constexpr size_t kVirtioLength = 0x0c;
constexpr size_t kVirtioNotifyMultiplier = 0x10;
constexpr size_t kVirtioOffsetHigh = 0x10;
constexpr size_t kVirtioLengthHigh = 0x14;
constexpr uint8_t kVirtioCapabilitySize = 16;
constexpr uint8_t kVirtioCapability64Size = 24;

// The common configuration structure, at the offsets the specification defines.
constexpr size_t kDeviceFeatureSelect = 0x00;
constexpr size_t kDeviceFeature = 0x04;
constexpr size_t kDriverFeatureSelect = 0x08;
constexpr size_t kDriverFeature = 0x0c;
constexpr size_t kConfigMessageVector = 0x10;
constexpr size_t kDeviceStatus = 0x14;
constexpr size_t kQueueSelect = 0x16;
constexpr size_t kQueueSize = 0x18;
constexpr size_t kQueueMessageVector = 0x1a;
constexpr size_t kQueueEnable = 0x1c;
constexpr size_t kQueueNotifyOffset = 0x1e;
constexpr size_t kQueueDescriptor = 0x20;
constexpr size_t kQueueDriver = 0x28;
constexpr size_t kQueueDevice = 0x30;

// The only vector used. Every queue and the configuration change share it, since a driver here has
// one interrupt object and reads whatever is ready when it wakes.
constexpr uint16_t kVector = 0;

uint8_t read8(volatile const uint8_t *base, size_t offset) { return base[offset]; }

uint16_t read16(volatile const uint8_t *base, size_t offset) {
  return *reinterpret_cast<volatile const uint16_t *>(base + offset);
}

uint32_t read32(volatile const uint8_t *base, size_t offset) {
  return *reinterpret_cast<volatile const uint32_t *>(base + offset);
}

void write8(volatile uint8_t *base, size_t offset, uint8_t value) { base[offset] = value; }

void write16(volatile uint8_t *base, size_t offset, uint16_t value) {
  *reinterpret_cast<volatile uint16_t *>(base + offset) = value;
}

void write32(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

void write64(volatile uint8_t *base, size_t offset, uint64_t value) {
  write32(base, offset, static_cast<uint32_t>(value));
  write32(base, offset + 4, static_cast<uint32_t>(value >> 32));
}
} // namespace

bool PciTransport::probe(volatile void *configuration, const char *&reason) {
  configuration_ = static_cast<volatile uint8_t *>(configuration);
  reason = nullptr;
  common_region_ = {};
  notify_region_ = {};
  interrupt_region_ = {};
  device_region_ = {};
  sharedMemory_.fill({});
  notifyMultiplier_ = 0;
  needed_ = 0;
  pci_.probe(configuration);

  if (!(read16(configuration_, kStatusRegister) & kStatusHasCapabilities)) {
    reason = "no PCI capabilities; not a modern virtio device";
    return false;
  }

  // Walked with a bound, so a cyclic list cannot hang driver startup.
  auto at = read8(configuration_, kCapabilityPointer);
  for (unsigned steps = 0; at && (steps < 64); ++steps) {
    auto capability = configuration_ + at;
    auto identifier = read8(capability, kCapabilityId);

    if (identifier == kCapabilityVendor) {
      auto capabilityLength = read8(capability, kCapabilityLength);
      if (capabilityLength < kVirtioCapabilitySize) {
        reason = "a virtio capability is shorter than its fixed header";
        return false;
      }

      Region region;
      region.present = true;
      region.bar = read8(capability, kVirtioBar);
      region.offset = read32(capability, kVirtioOffset);
      region.length = read32(capability, kVirtioLength);

      if (region.bar >= 6) {
        reason = "a virtio capability names an invalid base address register";
        return false;
      }

      switch (read8(capability, kVirtioType)) {
      case kCapabilityCommon:
        common_region_ = region;
        break;
      case kCapabilityNotify:
        notify_region_ = region;
        notifyMultiplier_ = read32(capability, kVirtioNotifyMultiplier);
        break;
      case kCapabilityInterrupt:
        interrupt_region_ = region;
        break;
      case kCapabilityDevice:
        device_region_ = region;
        break;
      case kCapabilitySharedMemory: {
        if (capabilityLength < kVirtioCapability64Size) {
          reason = "a virtio shared-memory capability is missing its 64-bit extent";
          return false;
        }
        region.offset |= uint64_t{read32(capability, kVirtioOffsetHigh)} << 32;
        region.length |= uint64_t{read32(capability, kVirtioLengthHigh)} << 32;
        if (!region.length || region.offset + region.length < region.offset) {
          reason = "a virtio shared-memory capability has an invalid extent";
          return false;
        }
        sharedMemory_[read8(capability, kVirtioId)] = region;
        region.present = false;
        break;
      }
      default:
        region.present = false;
        break;
      }

      if (region.present) {
        needed_ |= 1u << region.bar;
      }
    }

    at = read8(capability, kCapabilityNext);
  }

  if (!common_region_.present || !notify_region_.present || !interrupt_region_.present) {
    reason = "no modern virtio capabilities; legacy or not virtio";
    return false;
  }

  needed_ |= pci_.neededRegisters();

  // Modern PCI IDs encode the virtio device kind as ID - 0x1040.
  // Transitional IDs (0x1000..0x103f) use the subsystem ID instead.
  vendorId_ = read16(configuration_, 0x00);

  auto function = read16(configuration_, 0x02);
  if ((function >= kModernDeviceBase) && (function < kModernDeviceBase + kMaxDeviceKind)) {
    deviceId_ = static_cast<uint32_t>(function - kModernDeviceBase);
  } else {
    deviceId_ = read16(configuration_, 0x2e);
  }

  return true;
}

bool PciTransport::attach(volatile uint8_t *const *bars, const char *&reason) {
  reason = nullptr;

  auto locate = [&](const Region &region)->volatile uint8_t * {
    if (!region.present || !bars[region.bar]) {
      return nullptr;
    }

    return bars[region.bar] + static_cast<size_t>(region.offset);
  };

  common_ = locate(common_region_);
  notify_ = locate(notify_region_);
  interrupt_ = locate(interrupt_region_);
  device_ = locate(device_region_);

  if (!common_ || !notify_ || !interrupt_) {
    reason = "a register named by a capability was not mapped";
    return false;
  }

  return true;
}

bool PciTransport::useMessageInterrupt(volatile uint8_t *const *bars, uint64_t address,
                                       uint32_t data, const char *&reason) {
  return pci_.programOneVector(bars, address, data, reason);
}

void PciTransport::writeStatus(uint32_t bits) {
  status_ |= bits;
  write8(common_, kDeviceStatus, static_cast<uint8_t>(status_));
}

void PciTransport::selectQueue(uint16_t queue) { write16(common_, kQueueSelect, queue); }

void PciTransport::reset() {
  write8(common_, kDeviceStatus, 0);
  while (read8(common_, kDeviceStatus)) {
  }

  status_ = 0;
}

void PciTransport::begin() {
  reset();
  writeStatus(kStatusAcknowledge);
  writeStatus(kStatusDriver);
}

bool PciTransport::negotiate(uint64_t wanted, uint64_t &settled) {
  write32(common_, kDeviceFeatureSelect, 0);
  uint64_t offered = read32(common_, kDeviceFeature);
  write32(common_, kDeviceFeatureSelect, 1);
  offered |= uint64_t{read32(common_, kDeviceFeature)} << 32;

  if (!(offered & (uint64_t{1} << kFeatureVersion1))) {
    settled = 0;
    return false;
  }

  settled = offered & (wanted | (uint64_t{1} << kFeatureVersion1));

  write32(common_, kDriverFeatureSelect, 0);
  write32(common_, kDriverFeature, static_cast<uint32_t>(settled));
  write32(common_, kDriverFeatureSelect, 1);
  write32(common_, kDriverFeature, static_cast<uint32_t>(settled >> 32));

  writeStatus(kStatusFeaturesOk);
  return (read8(common_, kDeviceStatus) & kStatusFeaturesOk) != 0;
}

void PciTransport::finish() {
  // The configuration change vector. Set separately from the queues' because a device may refuse
  // it, and reading it back is the only way to find out.
  if (pci_.usesMsix()) {
    write16(common_, kConfigMessageVector, kVector);
  }

  writeStatus(kStatusDriverOk);
}

void PciTransport::fail() { writeStatus(kStatusFailed); }

uint16_t PciTransport::queueSizeMax(uint16_t queue) {
  selectQueue(queue);
  return read16(common_, kQueueSize);
}

void PciTransport::startQueue(uint16_t queue, uint16_t size, uint64_t descriptors,
                              uint64_t driverRing, uint64_t deviceRing) {
  selectQueue(queue);
  write16(common_, kQueueSize, size);
  write64(common_, kQueueDescriptor, descriptors);
  write64(common_, kQueueDriver, driverRing);
  write64(common_, kQueueDevice, deviceRing);

  if (pci_.usesMsix()) {
    write16(common_, kQueueMessageVector, kVector);
  }

  std::atomic_thread_fence(std::memory_order_seq_cst);
  write16(common_, kQueueEnable, 1);
}

void PciTransport::notify(uint16_t queue) {
  selectQueue(queue);
  auto offset = read16(common_, kQueueNotifyOffset);

  std::atomic_thread_fence(std::memory_order_seq_cst);
  write16(notify_, size_t{offset} * notifyMultiplier_, queue);
}

// Reading the register clears it, which acknowledges the interrupt; unlike the MMIO transport there
// is no separate register to write.
uint32_t PciTransport::interruptStatus() { return read8(interrupt_, 0); }

void PciTransport::acknowledgeInterrupt(uint32_t) {}

uint32_t PciTransport::readConfiguration(size_t offset) {
  return device_ ? read32(device_, offset) : 0;
}

uint8_t PciTransport::readConfiguration8(size_t offset) {
  return device_ ? read8(device_, offset) : 0;
}

void PciTransport::writeConfiguration(size_t offset, uint32_t value) {
  if (device_) {
    write32(device_, offset, value);
  }
}

void PciTransport::writeConfiguration8(size_t offset, uint8_t value) {
  if (device_) {
    write8(device_, offset, value);
  }
}
} // namespace desktop::virtio
