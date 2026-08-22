/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Descriptor tables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
typedef void (*InterruptHandler)();

// Segment selectors, matching the GDT built in arch/x86_64/descriptor.cpp. The kernel ones are also
// spelled numerically in boot.S and startup.S, which run before any of this is reachable.
//
// The user selectors carry RPL 3 because the only thing that ever loads them is an iretq into ring
// three, which requires the requested privilege level to match the descriptor privilege level.
// kUserCode32Selector does not, because nothing loads it: it is what sysretq counts its own user cs
// and ss from, and the selectors it forms carry RPL 3 whatever the base holds.
constexpr uint16_t kKernelCodeSelector = 0x08;
constexpr uint16_t kKernelDataSelector = 0x10;
constexpr uint16_t kTssSelector = 0x20;
constexpr uint16_t kUserCode32Selector = 0x30;
constexpr uint16_t kUserDataSelector = 0x38 | 3;
constexpr uint16_t kUserCodeSelector = 0x40 | 3;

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
  uint16_t ioMapAddress;
} Packed(4);

extern uint32_t GdtBsp[18] Aligned(16);
extern IdtEntry Idt[256] Aligned(8);
extern Tss TssBsp;
} // namespace desktop::kernel
