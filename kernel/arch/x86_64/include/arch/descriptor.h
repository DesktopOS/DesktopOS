/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Descriptor tables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
typedef void (*InterruptHandler)();

// Segment selectors, matching the GDT in arch/x86_64/descriptor.cpp. boot.S and startup.S also use
// the kernel values numerically, since they run before this is reachable.
//
// User selectors carry RPL 3 because they are only loaded by an iretq to ring three, which requires
// RPL to match DPL. kUserCode32Selector does not: nothing loads it; sysretq computes its user cs
// and ss from it, with RPL 3 regardless.
constexpr uint16_t kKernelCodeSelector = 0x08;
constexpr uint16_t kKernelDataSelector = 0x10;
constexpr uint16_t kTssSelector = 0x20;
constexpr uint16_t kUserCode32Selector = 0x30;
constexpr uint16_t kUserDataSelector = 0x38 | 3;
constexpr uint16_t kUserCodeSelector = 0x40 | 3;

// The TSS descriptor's busy bit, in the descriptor's second word: ltr sets it, and refuses a
// descriptor that already has it.
constexpr unsigned kTssDescriptorHigh = (kTssSelector / 4) + 1;
constexpr uint32_t kTssDescriptorBusy = 0x200;

void unexpectedTrap();

struct GdtRegister {
  uint16_t limit;
  uint64_t base;
} Packed(2);

class IdtEntry {
public:
  enum class Type { kInterrupt, kTrap };

  IdtEntry(enum Type type = Type::kInterrupt, InterruptHandler handler = unexpectedTrap,
           int dpl = 0, int ist = 0) noexcept;

  InterruptHandler handler() const {
    return reinterpret_cast<InterruptHandler>((uint64_t{offset3_} << 32) |
                                              (uint64_t{offset2_} << 16) | offset_);
  }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-private-field"
private:
  uint32_t offset_ : 16;
  uint32_t segment_ : 16;
  uint32_t ist_ : 3;
  uint32_t reserved_ : 5;
  uint32_t type_ : 4;
  uint32_t reserved2_ : 1;
  uint32_t dpl_ : 2;
  uint32_t p_ : 1;
  uint32_t offset2_ : 16;
  uint32_t offset3_;
  uint32_t reserved3_;
} Packed(4);
#pragma clang diagnostic pop

// Ports covered by the permission bitmap: the whole x86 I/O space.
inline constexpr size_t kIoPortCount = 0x10000;

struct Tss {
  uint32_t reserved;
  void *rsp0;
  uint64_t rsp1;
  uint64_t rsp2;
  uint64_t reserved2;
  void *ist1;
  void *ist2;
  void *ist3;
  void *ist4;
  void *ist5;
  void *ist6;
  void *ist7;
  uint64_t reserved3;
  uint16_t reserved4;

  // Offset of `ioMap` from the start of this structure. A base at or past the segment limit means
  // no map, so this must agree with the descriptor's limit: GdtBsp's limit covers everything below,
  // and startProcessor uses the same value.
  uint16_t ioMapAddress;

  // One bit per port, set to deny. The processor checks the bits for every port an `in` or `out`
  // names whenever CPL is above IOPL, which in ring three is always (IOPL is zero for every
  // thread). Each processor has its own, holding the running process's grants; see
  // setIoPortPermissions.
  uint8_t ioMap[kIoPortCount / 8];

  // The all-ones byte the specification requires after the map: a four-byte access to port 0xffff
  // reads two bytes of the bitmap, and this is the second.
  uint8_t ioMapTerminator;
} Packed(4);

// Fills a TSS's bitmap to deny every port and points ioMapAddress at it. Used for the boot
// processor's TSS and each one startProcessor allocates.
void initializeIoMap(Tss &tss);

// Loads the task register again, from this processor's TSS descriptor, giving it back the limit
// that covers the I/O permission bitmap. An exit from an Intel guest leaves the limit at the TSS's
// header.
void reloadTaskRegister();

// The TSS descriptor limit, which must include the segment's last byte for the bitmap to be used.
inline constexpr uint32_t kTssLimit = sizeof(Tss) - 1;

alignas(16) extern uint32_t GdtBsp[18];
alignas(8) extern IdtEntry Idt[256];
extern Tss TssBsp;
} // namespace desktop::kernel
