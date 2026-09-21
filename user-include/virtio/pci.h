/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The modern PCI transport: virtio 1.x on a PCI function, which is the same device the MMIO
// transport drives reached a different way.
//
// Nothing about it is at a fixed offset. A function's configuration space carries a chain of
// capabilities, and the virtio ones say which base address register each of the four structures is
// in and where in it -- so attaching is a walk, and a driver has to map whatever registers the walk
// names rather than a window somebody decided in advance.
//
// Two steps, because the second needs memory this cannot get for itself. `probe` reads the
// capabilities out of configuration space and says which registers it needs; the driver maps those
// and calls `attach`. What sits between them is a round trip to the Device Manager, which is why it
// cannot be one call.
class Export PciTransport : public Transport {
public:
  // Where a modern-only function's device identifier starts. A PCI device identifier of
  // kModernDeviceBase plus a kind is a virtio 1.0 function saying what it is; anything below it is
  // a transitional function, which says the same thing in its subsystem identifier instead.
  static constexpr uint16_t kModernDeviceBase = 0x1040;

  // How far above that the specification assigns kinds. Bounded so that a device identifier which
  // merely happens to be large is not read as a virtio kind.
  static constexpr uint16_t kMaxDeviceKind = 0x40;

  // The four structures the specification defines, and the one this does not use.
  static constexpr uint8_t kCapabilityCommon = 1;
  static constexpr uint8_t kCapabilityNotify = 2;
  static constexpr uint8_t kCapabilityInterrupt = 3;
  static constexpr uint8_t kCapabilityDevice = 4;
  static constexpr uint8_t kCapabilitySharedMemory = 8;

  // Where one structure lives: which base address register, and where in it.
  struct Region {
    bool present = false;
    uint8_t bar = 0;
    uint64_t offset = 0;
    uint64_t length = 0;
  };

  // Reads the capability chain. False for a function with no virtio capabilities, which is a device
  // that is not virtio however its identifiers read, or a legacy one -- and either way not this.
  bool probe(volatile void *configuration, const char *&reason);

  // Which base address registers the structures found by `probe` are in, as a bitmap. The driver
  // maps each and hands the mappings back.
  uint32_t neededRegisters() const { return needed_; }

  // A device-owned aperture described by a shared-memory capability. The returned address is an
  // offset in the named BAR, not a pointer. Shared memory is mapped according to the device
  // protocol that assigns `id`; it is not part of attach()'s register mappings.
  const Region *sharedMemory(uint8_t id) const {
    return sharedMemory_[id].present ? &sharedMemory_[id] : nullptr;
  }

  // Points the transport at the mapped registers. `bars` is indexed by base address register number
  // and holds null for the ones that were not needed.
  bool attach(volatile uint8_t *const *bars, const char *&reason);

  // Where the interrupt this device sends has to be written, and with what. MSI-X is preferred and
  // MSI is the fallback; a legacy pin is not used.
  bool useMessageInterrupt(volatile uint8_t *const *bars, uint64_t address, uint32_t data,
                           const char *&reason);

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
