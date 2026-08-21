/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio split virtqueue
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "transport.h"

#include <cstddef>
#include <cstdint>

namespace virtio {

// One split virtqueue, laid out in memory a device can reach.
//
// Three rings that the driver and the device pass buffers between. The driver fills a descriptor
// and puts its index in the available ring; the device takes it, does whatever the device does, and
// puts the index back in the used ring. Everything in all three is read by hardware, which is why
// the addresses in them are physical and why every step is fenced.
//
// This is the split layout rather than the packed one. Packed is newer and denser and QEMU
// implements it, but split is what every device offers and it is one ring layout rather than a
// negotiation, so it is the one to have first.
//
// Single-descriptor requests only: one buffer per request, no chaining. That is the whole of what
// an entropy device needs, and the shape a block device wants -- a header, a payload and a status
// byte chained together -- is what the phase that adds one will grow this into.
class Queue {
public:
  // The three rings, at the offsets this lays them out at within the memory it was given.
  //
  // The device reads all three, so they live in the pool the Device Manager minted rather than
  // anywhere this process allocated for itself: an ordinary pageset is pages gathered one at a
  // time from wherever the allocator had one, and a device pointed at one would be reading whatever
  // else those physical addresses happened to hold.
  struct Layout {
    uint64_t descriptors = 0;
    uint64_t driverRing = 0;
    uint64_t deviceRing = 0;
    size_t extent = 0;
  };

  // Lays a queue of `size` out at the start of the mapped memory.
  //
  // `memory` is where this process can reach it and `physical` is where the device can. False when
  // the memory is not large enough to hold the rings, which is the one way this can fail.
  bool create(uint16_t size, void *memory, uint64_t physical, size_t extent);

  uint16_t size() const { return size_; }
  const Layout &layout() const { return layout_; }

  // Offers one buffer to the device. `deviceWritable` says which way it goes: set for a buffer the
  // device fills, clear for one it reads.
  //
  // False when every descriptor is already outstanding. The caller is expected to have taken the
  // completions it was told about before asking for another.
  bool offer(uint64_t address, uint32_t length, bool deviceWritable, uint16_t &descriptor);

  // Takes one completion, if there is one. `length` is how much the device wrote, which for a
  // buffer it only read is zero.
  bool take(uint16_t &descriptor, uint32_t &length);

private:
  // The three ring structures, exactly as the specification lays them out. Packed because their
  // shape is fixed by the device on the other side and not by this compiler.
  struct Descriptor {
    uint64_t address;
    uint32_t length;
    uint16_t flags;
    uint16_t next;
  } __attribute__((packed));

  struct UsedElement {
    uint32_t id;
    uint32_t length;
  } __attribute__((packed));

  static constexpr uint16_t kDescriptorNext = 1;
  static constexpr uint16_t kDescriptorWrite = 2;

  volatile Descriptor *descriptors_ = nullptr;
  volatile uint16_t *driverFlags_ = nullptr;
  volatile uint16_t *driverIndex_ = nullptr;
  volatile uint16_t *driverRing_ = nullptr;
  volatile uint16_t *deviceFlags_ = nullptr;
  volatile uint16_t *deviceIndex_ = nullptr;
  volatile UsedElement *deviceRing_ = nullptr;

  Layout layout_;
  uint16_t size_ = 0;

  // What this has offered and what it has taken back. Both count up without wrapping, the way the
  // rings' own indices do; the ring position is the low bits.
  uint16_t offered_ = 0;
  uint16_t taken_ = 0;

  // Which descriptors are not outstanding, as a free list through the `next` fields.
  uint16_t free_ = 0;
  uint16_t available_ = 0;
};
} // namespace virtio
