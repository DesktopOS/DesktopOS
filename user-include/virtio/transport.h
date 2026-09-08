/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

  // Device status, written in the order the specification requires and never out of it. A device is
  // told what the driver has understood one step at a time, and the last of them is what makes it
  // start looking at its queues.
  static constexpr uint32_t kStatusAcknowledge = 1;
  static constexpr uint32_t kStatusDriver = 2;
  static constexpr uint32_t kStatusDriverOk = 4;
  static constexpr uint32_t kStatusFeaturesOk = 8;
  static constexpr uint32_t kStatusNeedsReset = 64;
  static constexpr uint32_t kStatusFailed = 128;

  // The one feature this insists on. It is what a device says to mean that it is a virtio 1.0
  // device rather than one pretending, and refusing it is the transport saying it will not fall
  // back to the legacy layout.
  static constexpr unsigned kFeatureVersion1 = 32;

  // What InterruptStatus says. A used buffer is the ordinary one; a configuration change is the
  // device saying its configuration space now reads differently.
  static constexpr uint32_t kInterruptUsedBuffer = 1;
  static constexpr uint32_t kInterruptConfigurationChanged = 2;

  // The device kinds this tree has a driver for, out of the many the specification numbers.
  static constexpr uint32_t kDeviceBlock = 2;
  static constexpr uint32_t kDeviceEntropy = 4;
  static constexpr uint32_t kDeviceGpu = 16;
  static constexpr uint32_t kDeviceInput = 18;

  uint32_t deviceId() const { return deviceId_; }
  uint32_t vendorId() const { return vendorId_; }

  // Puts the device back to the state it starts in, and takes it through acknowledge and driver.
  // Everything a driver does to set a device up happens between this and finish().
  virtual void begin() = 0;

  // Offers the driver's features against the device's and settles what both will use.
  //
  // `wanted` is what the driver understands beyond the version bit, as a mask of the low 64
  // features. False when the device would not accept the result, which the specification makes a
  // one-way door: a device that clears FEATURES_OK is one this driver cannot drive.
  virtual bool negotiate(uint64_t wanted, uint64_t &settled) = 0;

  // Says the driver is ready. After this the device may use the queues.
  virtual void finish() = 0;

  // Gives up, in the way the specification provides for: the device is told that the driver failed
  // rather than left half configured with nobody coming back.
  virtual void fail() = 0;

  virtual uint16_t queueSizeMax(uint16_t queue) = 0;

  // Points a queue at its three rings and starts it. The addresses are physical, because that is
  // what the device reads them with and there is nothing on either architecture to translate one.
  virtual void startQueue(uint16_t queue, uint16_t size, uint64_t descriptors, uint64_t driverRing,
                          uint64_t deviceRing) = 0;

  virtual void notify(uint16_t queue) = 0;

  // What the device raised, and telling it that has been seen. The interrupt line stays masked
  // until the driver acknowledges the kernel object, and the device goes on asserting until it is
  // acknowledged here, so both have to happen and this is the one that quiets the device.
  virtual uint32_t interruptStatus() = 0;
  virtual void acknowledgeInterrupt(uint32_t status) = 0;

  // The device's own configuration space, which begins after the transport's registers.
  virtual uint32_t readConfiguration(size_t offset) = 0;
  virtual uint8_t readConfiguration8(size_t offset) = 0;
  virtual void writeConfiguration(size_t offset, uint32_t value) = 0;
  virtual void writeConfiguration8(size_t offset, uint8_t value) = 0;

protected:
  uint32_t deviceId_ = 0;
  uint32_t vendorId_ = 0;
  uint32_t status_ = 0;
};

// The modern MMIO transport: virtio 1.x with the Version register reading 2, which is what the virt
// board's thirty-two transports are once the run target asks for it.
class Export MmioTransport : public Transport {
public:
  // Points this at a mapped register window, checking that a device is really there.
  //
  // False for a window with no device in it, which is not a failure: the virt board publishes
  // thirty-two transports whatever is plugged into them, and an empty one reads a device identifier
  // of zero. `reason` says why for the cases that are worth reporting.
  bool attach(volatile void *registers, const char *&reason);

  void begin() override;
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
