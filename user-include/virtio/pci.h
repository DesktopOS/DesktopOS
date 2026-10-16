/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio PCI transport
 *   Desktop Virtio Library
 **********************************************************/
#pragma once
#include <array>
#include <desktop/export.h>
#include <pci/pci.h>
#include <virtio/transport.h>

namespace desktop::virtio {

// The modern PCI transport: virtio 1.x on a PCI function, the same device the MMIO transport drives
// reached through a different bus.
//
// Nothing is at a fixed offset: the function's configuration space has a capability chain, and the
// virtio capabilities give the BAR and offset of each of the four structures. Attaching is a walk,
// and the driver must map whatever registers it finds.
//
// Two steps because the second needs mappings this cannot create: `probe` reads the capabilities
// and reports which registers are needed; the driver maps them (a round trip to the Device Manager)
// and calls `attach`.
class Export PciTransport : public Transport {
public:
  // Where modern-only device IDs start. kModernDeviceBase plus a device type identifies a virtio
  // 1.0 function; lower IDs are transitional functions, which report the type in their subsystem ID
  // instead.
  static constexpr uint16_t kModernDeviceBase = 0x1040;

  // How far above the base the specification assigns types, so an unrelated large device ID is not
  // read as a virtio type.
  static constexpr uint16_t kMaxDeviceKind = 0x40;

  // The four structures the specification defines, plus one this does not use.
  static constexpr uint8_t kCapabilityCommon = 1;
  static constexpr uint8_t kCapabilityNotify = 2;
  static constexpr uint8_t kCapabilityInterrupt = 3;
  static constexpr uint8_t kCapabilityDevice = 4;
  static constexpr uint8_t kCapabilitySharedMemory = 8;

  // Where one structure is: which BAR, and the offset in it.
  struct Region {
    bool present = false;
    uint8_t bar = 0;
    uint64_t offset = 0;
    uint64_t length = 0;
  };

  // Reads the capability chain. False if the function has no virtio capabilities: either not virtio
  // whatever its IDs say, or legacy, and unsupported either way.
  bool probe(volatile void *configuration, const char *&reason);

  // The BARs containing the structures `probe` found, as a bitmap. The driver maps each and passes
  // the mappings back.
  uint32_t neededRegisters() const { return needed_; }

  // A device-owned aperture described by a shared-memory capability. The returned address is an
  // offset in the named BAR, not a pointer. Shared memory is mapped according to the device
  // protocol that assigns `id`; it is not part of attach()'s register mappings.
  const Region *sharedMemory(uint8_t id) const {
    return sharedMemory_[id].present ? &sharedMemory_[id] : nullptr;
  }

  // Attaches to the mapped registers. `bars` is indexed by BAR number, with null for BARs not
  // needed.
  bool attach(volatile uint8_t *const *bars, const char *&reason);

  // Configures where and what the device writes to signal an interrupt. MSI-X is preferred with MSI
  // as fallback; legacy pins are not used.
  bool useMessageInterrupt(volatile uint8_t *const *bars, uint64_t address, uint32_t data,
                           const char *&reason);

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
  void writeStatus(uint32_t bits);
  void selectQueue(uint16_t queue);

  volatile uint8_t *configuration_ = nullptr;
  volatile uint8_t *common_ = nullptr;
  volatile uint8_t *notify_ = nullptr;
  volatile uint8_t *interrupt_ = nullptr;
  volatile uint8_t *device_ = nullptr;

  Region common_region_;
  Region notify_region_;
  Region interrupt_region_;
  Region device_region_;
  std::array<Region, 256> sharedMemory_{};

  uint32_t notifyMultiplier_ = 0;
  uint32_t needed_ = 0;
  desktop::pci::Function pci_;
};
} // namespace desktop::virtio
