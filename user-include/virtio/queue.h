/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Virtio split virtqueue
 *   Desktop Virtio Library
 **********************************************************/
#pragma once
#include <virtio/transport.h>

#include <cstddef>
#include <cstdint>
#include <desktop/export.h>

namespace desktop::virtio {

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
// Buffers are offered as a chain, because that is the shape a device expects a request in: a block
// read is a header the device reads, a payload it writes and a status byte it writes, and the three
// are one request precisely because they are chained. A device with nothing to say beyond "fill
// this" is a chain of one, which is what an entropy read is.
class Export Queue {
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

  // One buffer of a request. `deviceWritable` says which way it goes: set for a buffer the device
  // fills, clear for one it reads.
  struct Buffer {
    uint64_t address;
    uint32_t length;
    bool deviceWritable;
  };

  // Offers a request to the device, as one chain of buffers in the order the device expects them.
  //
  // False when there are not that many descriptors free. The caller is expected to have taken the
  // completions it was told about before asking for another, and nothing here is consumed when it
  // fails -- a chain is offered whole or not at all.
  bool offer(const Buffer *buffers, size_t count, uint16_t &head);

  // The single-buffer case, which is a chain of one.
  bool offer(uint64_t address, uint32_t length, bool deviceWritable, uint16_t &head);

  // Takes one completion, if there is one. `head` is the first descriptor of the chain that
  // completed and `length` is how much the device wrote across it, which for a request it only read
  // is zero. The whole chain goes back to the free list.
  bool take(uint16_t &head, uint32_t &length);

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
} // namespace desktop::virtio
