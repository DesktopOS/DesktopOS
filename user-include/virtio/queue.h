/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// A split virtqueue in DMA-accessible memory: descriptor table, available ring and
// used ring. Requests use descriptor chains containing physical buffer addresses.
// Memory barriers order access shared with the device. Packed queues are unsupported.
class Export Queue {
public:
  // The offsets of the three rings within the queue's memory.
  //
  // The device reads all three, so they are in the DMA pool the Device Manager provided, not memory
  // this process allocated: an ordinary pageset's pages are scattered physically, so a device given
  // it would read whatever else those addresses held.
  struct Layout {
    uint64_t descriptors = 0;
    uint64_t driverRing = 0;
    uint64_t deviceRing = 0;
    size_t extent = 0;
  };

  // Lays out a queue of `size` entries at the start of the memory.
  //
  // `memory` is this process's address and `physical` the device's. False if the memory is too
  // small for the rings, the only failure.
  bool create(uint16_t size, void *memory, uint64_t physical, size_t extent);

  uint16_t size() const { return size_; }
  const Layout &layout() const { return layout_; }

  // One buffer of a request. `deviceWritable` is set for buffers the device fills and clear for
  // those it reads.
  struct Buffer {
    uint64_t address;
    uint32_t length;
    bool deviceWritable;
  };

  // Offers a request to the device as one chain of buffers, in the order the device expects.
  //
  // False if not enough descriptors are free. Callers should take reported completions before
  // offering more, and nothing is consumed on failure: a chain is offered whole or not at all.
  bool offer(const Buffer *buffers, size_t count, uint16_t &head);

  // A chain of one buffer.
  bool offer(uint64_t address, uint32_t length, bool deviceWritable, uint16_t &head);

  // Takes one completion, if any. `head` is the chain's first descriptor and `length` how much the
  // device wrote across it (zero for requests it only read). The chain returns to the free list.
  bool take(uint16_t &head, uint32_t &length);

private:
  // The ring structures, laid out exactly as the specification requires. Packed because the device
  // defines their layout, not this compiler.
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

  // Counts of chains offered and taken back. Both increase without wrapping, like the rings'
  // indices; the ring position is the low bits.
  uint16_t offered_ = 0;
  uint16_t taken_ = 0;

  // Head of the free descriptor list, linked through the `next` fields.
  uint16_t free_ = 0;
  uint16_t available_ = 0;
};
} // namespace desktop::virtio
