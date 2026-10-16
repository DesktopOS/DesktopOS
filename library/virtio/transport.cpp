/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio MMIO transport
 *   Desktop Virtio Library
 **********************************************************/
#include <virtio/transport.h>

#include <atomic>

namespace desktop::virtio {
namespace {

// The register file, at the offsets the specification defines. Every register is 32 bits and must
// be accessed at exactly that width: this is uncached device memory, and merging two accesses into
// a wider one would produce a transaction the device does not implement.
constexpr size_t kMagic = 0x000;
constexpr size_t kVersion = 0x004;
constexpr size_t kDeviceId = 0x008;
constexpr size_t kVendorId = 0x00c;
constexpr size_t kDeviceFeatures = 0x010;
constexpr size_t kDeviceFeaturesSelect = 0x014;
constexpr size_t kDriverFeatures = 0x020;
constexpr size_t kDriverFeaturesSelect = 0x024;
constexpr size_t kQueueSelect = 0x030;
constexpr size_t kQueueSizeMax = 0x034;
constexpr size_t kQueueSize = 0x038;
constexpr size_t kQueueReady = 0x044;
constexpr size_t kQueueNotify = 0x050;
constexpr size_t kInterruptStatus = 0x060;
constexpr size_t kInterruptAcknowledge = 0x064;
constexpr size_t kStatus = 0x070;
constexpr size_t kQueueDescriptorLow = 0x080;
constexpr size_t kQueueDescriptorHigh = 0x084;
constexpr size_t kQueueDriverLow = 0x090;
constexpr size_t kQueueDriverHigh = 0x094;
constexpr size_t kQueueDeviceLow = 0x0a0;
constexpr size_t kQueueDeviceHigh = 0x0a4;
constexpr size_t kConfiguration = 0x100;

// "virt" in little-endian order, the first four bytes of every virtio MMIO transport.
constexpr uint32_t kMagicValue = 0x74726976;

// The modern transport. Version 1 is the legacy transport, which has a different interface.
constexpr uint32_t kModernVersion = 2;
} // namespace

uint32_t MmioTransport::read(size_t offset) const {
  return *reinterpret_cast<volatile const uint32_t *>(registers_ + offset);
}

void MmioTransport::write(size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
}

bool MmioTransport::attach(volatile void *registers, const char *&reason) {
  registers_ = static_cast<volatile uint8_t *>(registers);
  reason = nullptr;

  if (read(kMagic) != kMagicValue) {
    reason = "no virtio transport at that address";
    registers_ = nullptr;
    return false;
  }

  auto version = read(kVersion);
  if (version != kModernVersion) {
    reason = "legacy virtio transport is not supported";
    registers_ = nullptr;
    return false;
  }

  deviceId_ = read(kDeviceId);
  vendorId_ = read(kVendorId);

  // Zero is an empty slot, not an unknown device. The virt board exposes all 32 transports whether
  // or not a device is attached, so this is the normal result for most and is not reported.
  if (!deviceId_) {
    registers_ = nullptr;
    return false;
  }

  return true;
}

void MmioTransport::writeStatus(uint32_t bits) {
  status_ |= bits;
  write(kStatus, status_);
}

void MmioTransport::reset() {
  // Writing zero resets the device, and the specification requires waiting until the status reads
  // back as zero before its registers are meaningful.
  write(kStatus, 0);
  while (read(kStatus)) {
  }

  status_ = 0;
}

void MmioTransport::begin() {
  reset();
  writeStatus(kStatusAcknowledge);
  writeStatus(kStatusDriver);
}

bool MmioTransport::negotiate(uint64_t wanted, uint64_t &settled) {
  write(kDeviceFeaturesSelect, 0);
  uint64_t offered = read(kDeviceFeatures);
  write(kDeviceFeaturesSelect, 1);
  offered |= uint64_t{read(kDeviceFeatures)} << 32;

  // VIRTIO_F_VERSION_1 is required. A device that does not offer it is a legacy device, which this
  // transport does not support.
  if (!(offered & (uint64_t{1} << kFeatureVersion1))) {
    settled = 0;
    return false;
  }

  settled = offered & (wanted | (uint64_t{1} << kFeatureVersion1));

  write(kDriverFeaturesSelect, 0);
  write(kDriverFeatures, static_cast<uint32_t>(settled));
  write(kDriverFeaturesSelect, 1);
  write(kDriverFeatures, static_cast<uint32_t>(settled >> 32));

  writeStatus(kStatusFeaturesOk);

  // Read back rather than assumed: this is where the device can reject the feature set. Once a
  // device clears the bit it will not accept any other set either.
  return (read(kStatus) & kStatusFeaturesOk) != 0;
}

void MmioTransport::finish() { writeStatus(kStatusDriverOk); }

void MmioTransport::fail() { writeStatus(kStatusFailed); }

uint16_t MmioTransport::queueSizeMax(uint16_t queue) {
  write(kQueueSelect, queue);
  return static_cast<uint16_t>(read(kQueueSizeMax));
}

void MmioTransport::startQueue(uint16_t queue, uint16_t size, uint64_t descriptors,
                               uint64_t driverRing, uint64_t deviceRing) {
  write(kQueueSelect, queue);
  write(kQueueSize, size);

  write(kQueueDescriptorLow, static_cast<uint32_t>(descriptors));
  write(kQueueDescriptorHigh, static_cast<uint32_t>(descriptors >> 32));
  write(kQueueDriverLow, static_cast<uint32_t>(driverRing));
  write(kQueueDriverHigh, static_cast<uint32_t>(driverRing >> 32));
  write(kQueueDeviceLow, static_cast<uint32_t>(deviceRing));
  write(kQueueDeviceHigh, static_cast<uint32_t>(deviceRing >> 32));

  // The device is about to read the rings, so everything written to them must be visible before it
  // is told they exist.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  write(kQueueReady, 1);
}

void MmioTransport::notify(uint16_t queue) {
  // This write notifies the device, and the fence orders it after the ring updates; without it the
  // device could read a ring that does not yet hold what the notification announces.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  write(kQueueNotify, queue);
}

uint32_t MmioTransport::interruptStatus() { return read(kInterruptStatus); }

void MmioTransport::acknowledgeInterrupt(uint32_t status) { write(kInterruptAcknowledge, status); }

uint32_t MmioTransport::readConfiguration(size_t offset) { return read(kConfiguration + offset); }

uint8_t MmioTransport::readConfiguration8(size_t offset) {
  return registers_[kConfiguration + offset];
}

void MmioTransport::writeConfiguration(size_t offset, uint32_t value) {
  write(kConfiguration + offset, value);
}

void MmioTransport::writeConfiguration8(size_t offset, uint8_t value) {
  registers_[kConfiguration + offset] = value;
}
} // namespace desktop::virtio
