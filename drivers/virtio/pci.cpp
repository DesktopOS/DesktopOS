/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio PCI transport
 *   Desktop Drivers
 **********************************************************/
#include "pci.h"

#include <atomic>

namespace desktop::virtio {
namespace {

// Configuration space, as far as this reads it.
constexpr size_t kCommandRegister = 0x04;
constexpr size_t kStatusRegister = 0x06;

// What a function is allowed to do. Firmware decodes and assigns, but it only turns on what it
// needed itself -- so a device nothing booted from is one whose memory windows may be closed and
// which certainly may not write to memory.
//
// Bus mastering is not only about the queues. A message signalled interrupt *is* a memory write, so
// a function without it cannot raise one however carefully its MSI-X table is programmed: it falls
// back to asserting a pin, which on a machine that routes none is an interrupt that never arrives.
constexpr uint16_t kCommandMemorySpace = 1 << 1;
constexpr uint16_t kCommandBusMaster = 1 << 2;
constexpr size_t kCapabilityPointer = 0x34;
constexpr uint16_t kStatusHasCapabilities = 1 << 4;

// A capability is a two-byte header and whatever its kind adds: an identifier and the offset of the
// next one, which is zero at the end of the chain.
constexpr size_t kCapabilityId = 0x00;
constexpr size_t kCapabilityNext = 0x01;

constexpr uint8_t kCapabilityVendor = 0x09;
constexpr uint8_t kCapabilityMsix = 0x11;

// A virtio capability: which structure it describes, which base address register it is in, and
// where in that register it begins.
constexpr size_t kVirtioType = 0x03;
constexpr size_t kVirtioBar = 0x04;
constexpr size_t kVirtioOffset = 0x08;
constexpr size_t kVirtioLength = 0x0c;
constexpr size_t kVirtioNotifyMultiplier = 0x10;

// MSI-X: how many vectors the table holds and whether it is on, then where the table is.
constexpr size_t kMsixControl = 0x02;
constexpr size_t kMsixTable = 0x04;
constexpr uint16_t kMsixEnable = 1 << 15;
constexpr uint16_t kMsixFunctionMask = 1 << 14;
constexpr uint32_t kMsixBarMask = 7;

// One table entry: where to write, what to write, and whether it is masked.
constexpr size_t kMsixEntryAddressLow = 0x00;
constexpr size_t kMsixEntryAddressHigh = 0x04;
constexpr size_t kMsixEntryData = 0x08;
constexpr size_t kMsixEntryControl = 0x0c;
constexpr uint32_t kMsixEntryMasked = 1;

// The common configuration structure, at the offsets the specification fixes.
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

// The one vector this uses. Every queue and the configuration change share it, because a driver
// here has one interrupt object and reads whatever is ready when it wakes.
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

  if (!(read16(configuration_, kStatusRegister) & kStatusHasCapabilities)) {
    reason = "the function has no capabilities, so it is not a modern virtio device";
    return false;
  }

  // The chain, walked with a bound: a list that points back at itself would otherwise be a driver
  // that never finishes starting.
  auto at = read8(configuration_, kCapabilityPointer);
  for (unsigned steps = 0; at && (steps < 64); ++steps) {
    auto capability = configuration_ + at;
    auto identifier = read8(capability, kCapabilityId);

    if (identifier == kCapabilityMsix) {
      auto table = read32(capability, kMsixTable);
      messageBar_ = static_cast<uint8_t>(table & kMsixBarMask);
      messageOffset_ = table & ~kMsixBarMask;
      messageCapability_ = at;
      message_ = true;
      needed_ |= 1u << messageBar_;
    } else if (identifier == kCapabilityVendor) {
      Region region;
      region.present = true;
      region.bar = read8(capability, kVirtioBar);
      region.offset = read32(capability, kVirtioOffset);
      region.length = read32(capability, kVirtioLength);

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
    reason = "the function has no modern virtio capabilities, so it is legacy or not virtio";
    return false;
  }

  // Turned on before anything is read out of a base address register or written into memory.
  auto command = read16(configuration_, kCommandRegister);
  write16(configuration_, kCommandRegister,
          static_cast<uint16_t>(command | kCommandMemorySpace | kCommandBusMaster));

  // What the function is, out of configuration space rather than out of any virtio structure.
  //
  // Two rules, because there are two kinds of virtio function on this bus. A *transitional* one
  // carries a device identifier in 0x1000..0x103f and says what it is in its subsystem identifier,
  // which is the arrangement legacy drivers had to use and which virtio-blk and virtio-rng still
  // present. A *modern only* one -- virtio-gpu is the first of them here -- carries 0x1040 plus the
  // device kind, and its subsystem identifier is whatever the implementation felt like: QEMU's GPU
  // says 0x1100 there, which is not a device kind at all and which read as one made this driver
  // decline the only device it exists for.
  //
  // The device identifier is preferred where it is meaningful, because it is the one the
  // specification says is authoritative for a 1.0 device.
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

    return bars[region.bar] + region.offset;
  };

  common_ = locate(common_region_);
  notify_ = locate(notify_region_);
  interrupt_ = locate(interrupt_region_);
  device_ = locate(device_region_);

  if (!common_ || !notify_ || !interrupt_) {
    reason = "a register the function's capabilities named was not mapped";
    return false;
  }

  return true;
}

bool PciTransport::useMessageInterrupt(volatile uint8_t *const *bars, uint64_t address,
                                       uint32_t data, const char *&reason) {
  reason = nullptr;

  if (!message_) {
    reason =
        "the function has no MSI-X capability, and a wire would need routing nothing publishes";
    return false;
  }

  if (!bars[messageBar_]) {
    reason = "the function's MSI-X table is in a register that was not mapped";
    return false;
  }

  auto entry = bars[messageBar_] + messageOffset_;

  // Masked while it is written, which is what the specification requires: an entry being changed is
  // an entry the device must not be sending from.
  write32(entry, kMsixEntryControl, kMsixEntryMasked);
  write32(entry, kMsixEntryAddressLow, static_cast<uint32_t>(address));
  write32(entry, kMsixEntryAddressHigh, static_cast<uint32_t>(address >> 32));
  write32(entry, kMsixEntryData, data);
  write32(entry, kMsixEntryControl, 0);

  // And the capability itself, whose enable bit is what makes the function send messages rather
  // than assert a pin. The function mask is cleared with it: leaving it set would be every vector
  // masked however this entry reads.
  auto control = read16(configuration_ + messageCapability_, kMsixControl);
  control |= kMsixEnable;
  control &= static_cast<uint16_t>(~kMsixFunctionMask);
  write16(configuration_ + messageCapability_, kMsixControl, control);

  return true;
}

void PciTransport::writeStatus(uint32_t bits) {
  status_ |= bits;
  write8(common_, kDeviceStatus, static_cast<uint8_t>(status_));
}

void PciTransport::selectQueue(uint16_t queue) { write16(common_, kQueueSelect, queue); }

void PciTransport::begin() {
  write8(common_, kDeviceStatus, 0);
  while (read8(common_, kDeviceStatus)) {
  }

  status_ = 0;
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
  // The configuration change vector, once there is somewhere for it to go. Written here rather than
  // with the queue's because a device may refuse it, and reading it back is the only way to know.
  if (message_) {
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

  if (message_) {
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

// Reading it is what clears it, which is the whole of acknowledging one here: there is no separate
// register to write, unlike the MMIO transport.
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
