/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio MMIO transport
 *   Desktop Virtio Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>

namespace desktop::virtio {

// Modern virtio register access over MMIO or PCI. The driver uses the same feature,
// status and queue operations on either bus. Legacy transports are unsupported.
// The transport does not own its register mappings; the driver must retain them.
class Export Transport {
public:
  virtual ~Transport() = default;

  // Device status bits, written in the order the specification requires. The driver reports
  // progress one step at a time; the last step lets the device start using its queues.
  static constexpr uint32_t kStatusAcknowledge = 1;
  static constexpr uint32_t kStatusDriver = 2;
  static constexpr uint32_t kStatusDriverOk = 4;
  static constexpr uint32_t kStatusFeaturesOk = 8;
  static constexpr uint32_t kStatusNeedsReset = 64;
  static constexpr uint32_t kStatusFailed = 128;

  // The one required feature: the device is a virtio 1.0 device. Refusing a device without it means
  // the transport does not support the legacy layout.
  static constexpr unsigned kFeatureVersion1 = 32;

  // VIRTIO_F_ACCESS_PLATFORM: the device reaches memory as the platform's other devices do, through
  // an IOMMU where there is one, rather than at physical addresses. Accepted whenever it is
  // offered, since drivers give the device only device addresses (see drivers/README.md#devices),
  // and a device that offers it may refuse a driver that does not.
  static constexpr unsigned kFeatureAccessPlatform = 33;

  // What negotiate() accepts besides what the driver asks for.
  static constexpr uint64_t kTransportFeatures =
      (uint64_t{1} << kFeatureVersion1) | (uint64_t{1} << kFeatureAccessPlatform);

  // InterruptStatus bits: a used buffer (the normal case), or a configuration space change.
  static constexpr uint32_t kInterruptUsedBuffer = 1;
  static constexpr uint32_t kInterruptConfigurationChanged = 2;

  // Device types this tree has drivers for.
  static constexpr uint32_t kDeviceNetwork = 1;
  static constexpr uint32_t kDeviceBlock = 2;
  static constexpr uint32_t kDeviceEntropy = 4;
  static constexpr uint32_t kDeviceGpu = 16;
  static constexpr uint32_t kDeviceInput = 18;
  static constexpr uint32_t kDeviceSound = 25;

  uint32_t deviceId() const { return deviceId_; }
  uint32_t vendorId() const { return vendorId_; }

  // Resets the device and takes it through acknowledge and driver. All setup happens between this
  // and finish().
  virtual void begin() = 0;

  // Resets the device and leaves it reset: it forgets its queues and features and stops using
  // memory. How a driver stops a device before a suspend; begin() starts it again.
  virtual void reset() = 0;

  // Negotiates features with the device.
  //
  // `wanted` is the features the driver understands besides the version bit, as a mask of the low
  // 64. False if the device rejects the result, which the specification makes final: a device that
  // clears FEATURES_OK cannot be driven.
  virtual bool negotiate(uint64_t wanted, uint64_t &settled) = 0;

  // Reports the driver ready; the device may then use the queues.
  virtual void finish() = 0;

  // Gives up in the way the specification provides: tells the device the driver failed rather than
  // leaving it half configured.
  virtual void fail() = 0;

  virtual uint16_t queueSizeMax(uint16_t queue) = 0;

  // Points a queue at its three rings and starts it. Addresses are device addresses, from
  // deviceAllocate or the bind's pool, which are physical ones unless an IOMMU translates the
  // device.
  virtual void startQueue(uint16_t queue, uint16_t size, uint64_t descriptors, uint64_t driverRing,
                          uint64_t deviceRing) = 0;

  virtual void notify(uint16_t queue) = 0;

  // Reads and acknowledges the device's interrupt status. The interrupt line stays masked until the
  // driver acknowledges the kernel object, and the device keeps asserting until acknowledged here,
  // so both are needed; this one quiets the device.
  virtual uint32_t interruptStatus() = 0;
  virtual void acknowledgeInterrupt(uint32_t status) = 0;

  // The device's configuration space, after the transport's registers.
  virtual uint32_t readConfiguration(size_t offset) = 0;
  virtual uint8_t readConfiguration8(size_t offset) = 0;
  virtual void writeConfiguration(size_t offset, uint32_t value) = 0;
  virtual void writeConfiguration8(size_t offset, uint8_t value) = 0;

protected:
  uint32_t deviceId_ = 0;
  uint32_t vendorId_ = 0;
  uint32_t status_ = 0;
};

// The modern MMIO transport: virtio 1.x with Version reading 2, as the virt board's 32 transports
// are when the run target requests it.
class Export MmioTransport : public Transport {
public:
  // Attaches to a mapped register window, checking that a device is present.
  //
  // False for an empty slot, which is normal: the virt board publishes 32 transports regardless of
  // what is attached, and an empty one reads device ID zero. `reason` explains the cases worth
  // reporting.
  bool attach(volatile void *registers, const char *&reason);

  void begin() override;
  void reset() override;
  bool negotiate(uint64_t wanted, uint64_t &settled) override;
  void finish() override;
  void fail() override;
  uint16_t queueSizeMax(uint16_t queue) override;
  void startQueue(uint16_t queue, uint16_t size, uint64_t descriptors, uint64_t driverRing,
                  uint64_t deviceRing) override;
  void notify(uint16_t queue) override;
  uint32_t interruptStatus() override;
  void acknowledgeInterrupt(uint32_t status) override;
  uint32_t readConfiguration(size_t offset) override;
  uint8_t readConfiguration8(size_t offset) override;
  void writeConfiguration(size_t offset, uint32_t value) override;
  void writeConfiguration8(size_t offset, uint8_t value) override;

private:
  uint32_t read(size_t offset) const;
  void write(size_t offset, uint32_t value);
  void writeStatus(uint32_t bits);

  volatile uint8_t *registers_ = nullptr;
};
} // namespace desktop::virtio
