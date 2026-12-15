/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio devices on the guest's memory bus
 *   Desktop VM Manager
 **********************************************************/
#include "virtio.h"
#include <algorithm>
#include <base/log.h>
#include <string.h>
#include <utility>

namespace desktop::vms::worker::virtio {
namespace {

// The registers (virtio 1.2, 4.2.2).
constexpr uint64_t kMagic = 0x000;
constexpr uint64_t kVersion = 0x004;
constexpr uint64_t kDeviceType = 0x008;
constexpr uint64_t kVendor = 0x00c;
constexpr uint64_t kFeatures = 0x010;
constexpr uint64_t kFeaturesSelect = 0x014;
constexpr uint64_t kDriverFeatures = 0x020;
constexpr uint64_t kDriverFeaturesSelect = 0x024;
constexpr uint64_t kQueueSelect = 0x030;
constexpr uint64_t kQueueMostSize = 0x034;
constexpr uint64_t kQueueSize = 0x038;
constexpr uint64_t kQueueReady = 0x044;
constexpr uint64_t kQueueNotify = 0x050;
constexpr uint64_t kInterruptStatus = 0x060;
constexpr uint64_t kInterruptAcknowledge = 0x064;
constexpr uint64_t kStatus = 0x070;
constexpr uint64_t kQueueDescriptorsLow = 0x080;
constexpr uint64_t kQueueDescriptorsHigh = 0x084;
constexpr uint64_t kQueueDriverLow = 0x090;
constexpr uint64_t kQueueDriverHigh = 0x094;
constexpr uint64_t kQueueDeviceLow = 0x0a0;
constexpr uint64_t kQueueDeviceHigh = 0x0a4;
constexpr uint64_t kSharedSelect = 0x0ac;
constexpr uint64_t kSharedLengthLow = 0x0b0;
constexpr uint64_t kSharedLengthHigh = 0x0b4;
constexpr uint64_t kSharedBaseLow = 0x0b8;
constexpr uint64_t kSharedBaseHigh = 0x0bc;
constexpr uint64_t kConfigurationGeneration = 0x0fc;
constexpr uint64_t kConfiguration = 0x100;

constexpr uint32_t kMagicValue = 0x74726976;
// "DESK".
constexpr uint32_t kVendorValue = 0x4b534544;

constexpr uint32_t kDriverOk = 4;
constexpr uint32_t kInterruptUsed = 1;
constexpr uint32_t kInterruptConfiguration = 2;

// A descriptor's flags.
constexpr uint16_t kNext = 1;
constexpr uint16_t kWrite = 2;
constexpr uint16_t kTable = 4;

// The most descriptors in a table of a chain's own: Linux allocates one whole, and no larger.
constexpr uint32_t kMostNested = 1u << 18;

// The driver's ring's flag asking for no interrupts.
constexpr uint16_t kNoInterrupt = 1;

struct Descriptor {
  uint64_t address;
  uint32_t length;
  uint16_t flags;
  uint16_t next;
};

struct UsedElement {
  uint32_t id;
  uint32_t length;
};

void setLow(uint64_t &field, uint32_t value) { field = (field & ~uint64_t{0xffffffff}) | value; }
void setHigh(uint64_t &field, uint32_t value) {
  field = (field & 0xffffffff) | (uint64_t{value} << 32);
}
} // namespace

size_t Chain::readableSize() const {
  size_t total = 0;
  for (auto &buffer : readable) {
    total += buffer.size;
  }
  return total;
}

size_t Chain::writableSize() const {
  size_t total = 0;
  for (auto &buffer : writable) {
    total += buffer.size;
  }
  return total;
}

size_t Chain::read(size_t offset, void *to, size_t size) const {
  size_t done = 0;
  for (auto &buffer : readable) {
    if (done == size) {
      break;
    }
    if (offset >= buffer.size) {
      offset -= buffer.size;
      continue;
    }
    auto count = std::min<size_t>(buffer.size - offset, size - done);
    memcpy(static_cast<uint8_t *>(to) + done, buffer.data + offset, count);
    done += count;
    offset = 0;
  }
  return done;
}

size_t Chain::write(size_t offset, const void *from, size_t size) {
  size_t done = 0;
  for (auto &buffer : writable) {
    if (done == size) {
      break;
    }
    if (offset >= buffer.size) {
      offset -= buffer.size;
      continue;
    }
    auto count = std::min<size_t>(buffer.size - offset, size - done);
    memcpy(buffer.data + offset, static_cast<const uint8_t *>(from) + done, count);
    done += count;
    offset = 0;
  }
  return done;
}

void Queue::reset() {
  auto kept = most;
  *this = Queue();
  most = size = kept;
}

void Queue::limit(uint16_t buffers) { most = size = buffers; }

bool Queue::fail(const char *why) {
  if (!broken) {
    base::logError("Linux's driver broke a device's queue: %s.", why);
  }
  broken = true;
  return false;
}

bool Queue::take(const Memory &memory, Chain &chain) {
  if (!usable()) {
    return false;
  }
  auto *ring = reinterpret_cast<uint16_t *>(memory.at(driver, 4 + 2 * size));
  auto *table = memory.at(descriptors, sizeof(Descriptor) * size);
  if (!ring || !table || (driver & 1) || (descriptors & 15)) {
    return fail("its rings are not in memory");
  }
  auto available = __atomic_load_n(&ring[1], __ATOMIC_ACQUIRE);
  if (available == nextAvailable_) {
    return false;
  }
  if (static_cast<uint16_t>(available - nextAvailable_) > size) {
    return fail("more buffers were made available than it holds");
  }
  auto head = ring[2 + nextAvailable_ % size];
  ++nextAvailable_;

  chain.head = head;
  chain.readable.clear();
  chain.writable.clear();
  const auto *why = follow(memory, table, size, head, chain, false);
  return why ? fail(why) : true;
}

const char *Queue::follow(const Memory &memory, const uint8_t *table, uint32_t count,
                          uint32_t index, Chain &chain, bool nested) {
  for (uint32_t followed = 0;; ++followed) {
    if ((index >= count) || (followed >= count)) {
      return "a chain leaves the table or loops";
    }
    Descriptor descriptor;
    memcpy(&descriptor, table + index * sizeof(descriptor), sizeof(descriptor));
    auto *data = memory.at(descriptor.address, descriptor.length);
    if (!data) {
      return "a buffer is not in memory";
    }
    if (descriptor.flags & kTable) {
      auto entries = descriptor.length / static_cast<uint32_t>(sizeof(descriptor));
      if (nested || (descriptor.flags & kNext) || (entries > kMostNested)) {
        return "a table is in another, or is too long";
      }
      return follow(memory, data, entries, 0, chain, true);
    }
    if (descriptor.flags & kWrite) {
      chain.writable.push_back({data, descriptor.length});
    } else if (!chain.writable.empty()) {
      return "a buffer to read follows one to write";
    } else {
      chain.readable.push_back({data, descriptor.length});
    }
    if (!(descriptor.flags & kNext)) {
      return nullptr;
    }
    index = descriptor.next;
  }
}

void Queue::give(const Memory &memory, uint16_t head, uint32_t written) {
  auto *ring = memory.at(device, 4 + 8 * size);
  if (!ring || (device & 3)) {
    fail("its rings are not in memory");
    return;
  }
  UsedElement element = {head, written};
  memcpy(ring + 4 + 8 * (nextUsed_ % size), &element, sizeof(element));
  ++nextUsed_;
  __atomic_store_n(reinterpret_cast<uint16_t *>(ring) + 1, nextUsed_, __ATOMIC_RELEASE);
}

void Queue::save(Saved &saved) const {
  saved.put(most).put(size).put(ready).put(descriptors).put(driver).put(device).put(broken);
  saved.put(nextAvailable_).put(nextUsed_);
}

bool Queue::load(Loaded &loaded) {
  uint16_t savedMost = 0;
  return loaded.get(savedMost) && (savedMost == most) && loaded.get(size) && (size <= most) &&
         loaded.get(ready) && loaded.get(descriptors) && loaded.get(driver) && loaded.get(device) &&
         loaded.get(broken) && loaded.get(nextAvailable_) && loaded.get(nextUsed_);
}

bool Queue::interrupts(const Memory &memory) const {
  auto *ring = reinterpret_cast<uint16_t *>(memory.at(driver, 4));
  return !ring || !(__atomic_load_n(&ring[0], __ATOMIC_ACQUIRE) & kNoInterrupt);
}

Device::Device(uint32_t type, uint64_t features, unsigned queues, Memory &memory,
               std::function<void()> raise)
    : memory_(memory), type_(type), features_(features | kVersion1), queues_(queues),
      raise_(std::move(raise)) {}

bool Device::running() const { return status_ & kDriverOk; }

bool Device::save(Saved &saved) {
  saved.put(type_).put(features_).put(static_cast<uint32_t>(queues_.size()));
  saved.put(status_).put(interruptStatus_).put(generation_).put(featureWord_);
  saved.put(driverFeatureWord_).put(driverFeatures_).put(selected_).put(sharedSelected_);
  for (const auto &queue : queues_) {
    queue.save(saved);
  }
  return true;
}

bool Device::load(Loaded &loaded) {
  uint32_t type = 0;
  uint64_t features = 0;
  uint32_t queues = 0;
  if (!loaded.get(type) || (type != type_) || !loaded.get(features) || (features != features_) ||
      !loaded.get(queues) || (queues != queues_.size()) || !loaded.get(status_) ||
      !loaded.get(interruptStatus_) || !loaded.get(generation_) || !loaded.get(featureWord_) ||
      !loaded.get(driverFeatureWord_) || !loaded.get(driverFeatures_) || !loaded.get(selected_) ||
      !loaded.get(sharedSelected_)) {
    return false;
  }
  for (auto &queue : queues_) {
    if (!queue.load(loaded)) {
      return false;
    }
  }
  return true;
}

uint32_t Device::configuration(uint64_t, unsigned) { return 0; }

bool Device::sharedMemory(uint32_t, uint64_t &, uint64_t &) const { return false; }

uint32_t Device::field(const void *bytes, size_t length, uint64_t offset, unsigned size) {
  uint32_t value = 0;
  if ((offset < length) && (size <= 4) && (size <= length - offset)) {
    memcpy(&value, static_cast<const uint8_t *>(bytes) + offset, size);
  }
  return value;
}

void Device::used() {
  // An edge only as the status becomes set: until the driver acknowledges it, the driver has yet to
  // look at its queues, and will find these buffers when it does.
  if (!(interruptStatus_ & kInterruptUsed)) {
    interruptStatus_ |= kInterruptUsed;
    raise_();
  }
}

void Device::changed() {
  ++generation_;
  if (!(interruptStatus_ & kInterruptConfiguration)) {
    interruptStatus_ |= kInterruptConfiguration;
    raise_();
  }
}

uint32_t Device::read(uint64_t offset, unsigned size) {
  if (offset >= kConfiguration) {
    return configuration(offset - kConfiguration, size);
  }
  auto *queue = (selected_ < queues_.size()) ? &queues_[selected_] : nullptr;
  switch (offset) {
  case kMagic:
    return kMagicValue;
  case kVersion:
    return 2;
  case kDeviceType:
    return type_;
  case kVendor:
    return kVendorValue;
  case kFeatures:
    return (featureWord_ < 2) ? static_cast<uint32_t>(features_ >> (featureWord_ * 32)) : 0;
  case kQueueMostSize:
    return queue ? queue->most : 0;
  case kQueueReady:
    return (queue && queue->ready) ? 1 : 0;
  case kInterruptStatus:
    return interruptStatus_;
  case kStatus:
    return status_;
  case kSharedLengthLow:
  case kSharedLengthHigh:
  case kSharedBaseLow:
  case kSharedBaseHigh: {
    // A region the device does not have reads as all ones.
    uint64_t address = ~uint64_t{0};
    uint64_t length = ~uint64_t{0};
    if (!sharedMemory(sharedSelected_, address, length)) {
      address = length = ~uint64_t{0};
    }
    auto value = (offset < kSharedBaseLow) ? length : address;
    return static_cast<uint32_t>((offset & 4) ? (value >> 32) : value);
  }
  case kConfigurationGeneration:
    return generation_;
  default:
    return 0;
  }
}

void Device::write(uint64_t offset, unsigned size, uint32_t value) {
  if (offset >= kConfiguration) {
    configure(offset - kConfiguration, size, value);
    return;
  }
  auto *queue = (selected_ < queues_.size()) ? &queues_[selected_] : nullptr;
  switch (offset) {
  case kFeaturesSelect:
    featureWord_ = value;
    break;
  case kDriverFeatures:
    if (driverFeatureWord_ < 2) {
      auto shift = driverFeatureWord_ * 32;
      driverFeatures_ = (driverFeatures_ & ~(uint64_t{0xffffffff} << shift)) |
                        ((uint64_t{value} << shift) & features_);
    }
    break;
  case kDriverFeaturesSelect:
    driverFeatureWord_ = value;
    break;
  case kQueueSelect:
    selected_ = value;
    break;
  case kSharedSelect:
    sharedSelected_ = value;
    break;
  case kQueueSize:
    if (queue && !queue->ready && value && (value <= queue->most)) {
      queue->size = static_cast<uint16_t>(value);
    }
    break;
  case kQueueReady:
    if (queue) {
      queue->ready = value & 1;
    }
    break;
  case kQueueNotify:
    if (running() && (value < queues_.size()) && queues_[value].usable()) {
      notified(value);
    }
    break;
  case kInterruptAcknowledge:
    interruptStatus_ &= ~value;
    break;
  case kStatus:
    if (!value) {
      for (auto &each : queues_) {
        each.reset();
      }
      status_ = interruptStatus_ = 0;
      driverFeatures_ = 0;
      reset();
      break;
    }
    if (!(status_ & kDriverOk) && (value & kDriverOk)) {
      status_ = value;
      started();
    }
    status_ = value;
    break;
  case kQueueDescriptorsLow:
  case kQueueDescriptorsHigh:
  case kQueueDriverLow:
  case kQueueDriverHigh:
  case kQueueDeviceLow:
  case kQueueDeviceHigh:
    if (!queue || queue->ready) {
      break;
    }
    {
      auto &field = (offset < kQueueDriverLow)
                        ? queue->descriptors
                        : ((offset < kQueueDeviceLow) ? queue->driver : queue->device);
      if (offset & 4) {
        setHigh(field, value);
      } else {
        setLow(field, value);
      }
    }
    break;
  default:
    break;
  }
}
} // namespace desktop::vms::worker::virtio
