/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio split virtqueue
 *   Desktop Drivers
 **********************************************************/
#include "queue.h"

#include <atomic>
#include <cstring>

namespace virtio {
namespace {

// What the specification requires of each ring's address in the modern transport. The three are
// separate registers, so each is placed on its own alignment rather than the whole queue being one
// contiguous block with padding between the parts, which is what the legacy layout wanted.
constexpr size_t kDescriptorAlignment = 16;
constexpr size_t kDriverAlignment = 2;
constexpr size_t kDeviceAlignment = 4;

size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace

bool Queue::create(uint16_t size, void *memory, uint64_t physical, size_t extent) {
  if (!size || (size & (size - 1))) {
    return false;
  }

  auto base = static_cast<uint8_t *>(memory);

  // Descriptor table, then the driver's ring, then the device's, each on its own alignment.
  // Flags and index are the first two halfwords of both rings, and the entries follow.
  size_t descriptors = 0;
  size_t driver = alignUp(descriptors + size_t{size} * sizeof(Descriptor), kDriverAlignment);
  size_t device = alignUp(driver + 4 + size_t{size} * sizeof(uint16_t), kDeviceAlignment);
  size_t end = device + 4 + size_t{size} * sizeof(UsedElement);

  // The two bytes past each ring are its event suppression field, which this does not use but the
  // device may read: they are part of the ring and have to be inside the memory.
  end += 2 * sizeof(uint16_t);
  if (end > extent) {
    return false;
  }

  memset(base, 0, end);

  descriptors_ = reinterpret_cast<volatile Descriptor *>(base + descriptors);
  driverFlags_ = reinterpret_cast<volatile uint16_t *>(base + driver);
  driverIndex_ = driverFlags_ + 1;
  driverRing_ = driverFlags_ + 2;
  deviceFlags_ = reinterpret_cast<volatile uint16_t *>(base + device);
  deviceIndex_ = deviceFlags_ + 1;
  deviceRing_ = reinterpret_cast<volatile UsedElement *>(deviceFlags_ + 2);

  layout_.descriptors = physical + descriptors;
  layout_.driverRing = physical + driver;
  layout_.deviceRing = physical + device;
  layout_.extent = end;

  static_assert(sizeof(Descriptor) == 16);
  static_assert(sizeof(UsedElement) == 8);
  static_assert(kDescriptorAlignment == 16);

  // Every descriptor free, chained through the field the device uses for chaining. The device never
  // sees this: a descriptor is only its while it is outstanding, and it is on this list only when
  // it is not.
  for (uint16_t i = 0; i < size; ++i) {
    descriptors_[i].next = static_cast<uint16_t>(i + 1);
  }

  size_ = size;
  free_ = 0;
  available_ = size;
  offered_ = 0;
  taken_ = 0;
  return true;
}

bool Queue::offer(uint64_t address, uint32_t length, bool deviceWritable, uint16_t &descriptor) {
  if (!available_) {
    return false;
  }

  auto index = free_;
  free_ = descriptors_[index].next;
  --available_;

  descriptors_[index].address = address;
  descriptors_[index].length = length;
  descriptors_[index].flags = deviceWritable ? kDescriptorWrite : 0;
  descriptors_[index].next = 0;

  driverRing_[offered_ % size_] = index;

  // The descriptor and the ring entry both have to be visible before the index that says they are
  // there. This is the fence that makes the ring a queue rather than a race.
  std::atomic_thread_fence(std::memory_order_seq_cst);

  ++offered_;
  *driverIndex_ = offered_;

  descriptor = index;
  return true;
}

bool Queue::take(uint16_t &descriptor, uint32_t &length) {
  // Read once and fenced after, so that what is read out of the ring below is what the device wrote
  // before it moved the index rather than whatever the ring holds by the time this looks.
  auto used = *deviceIndex_;
  if (used == taken_) {
    return false;
  }

  std::atomic_thread_fence(std::memory_order_seq_cst);

  const auto &element = deviceRing_[taken_ % size_];
  auto index = static_cast<uint16_t>(element.id);
  length = element.length;

  if (index >= size_) {
    return false;
  }

  ++taken_;

  descriptors_[index].next = free_;
  free_ = index;
  ++available_;

  descriptor = index;
  return true;
}
} // namespace virtio
