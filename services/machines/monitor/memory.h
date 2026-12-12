/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A guest's memory
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::machines::monitor {

// The guest's physical address space. Memory is below kLowEnd and from kHighStart, devices in the
// gap between, and the system image above the memory.
inline constexpr uint64_t kLowEnd = 0xc0000000;
inline constexpr uint64_t kHighStart = uint64_t{1} << 32;

// The virtio devices, a page each.
inline constexpr uint64_t kDevicesStart = 0xd0000000;
inline constexpr uint64_t kDeviceSize = 0x1000;

#if defined(__x86_64__)
// Left out of the memory, where a PC has its display's memory, so that Linux finds no display
// there.
inline constexpr uint64_t kDisplayStart = 0xa0000;
inline constexpr uint64_t kDisplayEnd = 0xc0000;

inline constexpr uint64_t kIoApicStart = 0xfec00000;
inline constexpr uint64_t kIoApicSize = 0x1000;
#elif defined(__aarch64__)
// The GIC's distributor, and its redistributors: a pair of 64 KiB frames for each processor.
inline constexpr uint64_t kDistributorStart = 0xf0000000;
inline constexpr uint64_t kDistributorSize = 0x10000;
inline constexpr uint64_t kRedistributorsStart = 0xf0100000;
inline constexpr uint64_t kRedistributorSize = 0x20000;
#endif

// The guest's memory: one pageset, mapped into the guest at its physical addresses and into this
// process whole, so that the monitor reads and writes it where the guest does.
class Memory {
public:
  Memory() = default;
  Memory(const Memory &) = delete;
  Memory &operator=(const Memory &) = delete;
  ~Memory();

  // Makes `bytes` of memory, a multiple of 2 MiB, and maps it into `guest`, the guest's physical
  // address space, from address zero.
  SystemCallError create(VmarHandle guest, uint64_t bytes);

  // Maps `size` bytes of `pages` into the guest at `address`, to read and run but not write: the
  // guest runs programs from it in place.
  SystemCallError mapImage(PagesetHandle pages, uint64_t address, uint64_t size);

  // Where [address, address + size) of the guest's memory is in this process, or null where any of
  // it is not memory. Every address the guest gives the monitor goes through here.
  uint8_t *at(uint64_t address, uint64_t size) const;

  // Frees the whole pages of [at, at + size), memory `at` returned, which the guest has given up:
  // they cost nothing until it touches them again, and then read as zeroes.
  SystemCallError discard(const uint8_t *at, uint64_t size);

  uint64_t bytes() const { return bytes_; }

  // The first address above the memory.
  uint64_t top() const { return (bytes_ > kLowEnd) ? kHighStart + (bytes_ - kLowEnd) : bytes_; }

private:
  SystemCallError map(uint64_t address, uint64_t offset, uint64_t size);

  VmarHandle guest_;
  PagesetHandle pages_;
  VmarHandle window_;
  uint8_t *base_ = nullptr;
  uint64_t bytes_ = 0;
};
} // namespace desktop::machines::monitor
