/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   GICv2m message interrupt frame
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/gic.h>
#include <arch/pte.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <kernel/spinlock.h>

// GICv2m raises an SPI when a device writes its number to the frame. Allocated
// interrupt numbers therefore use the normal shared-interrupt dispatch path.
// Unlike ITS, this transport has no per-device translation and ignores requester IDs.

namespace desktop::kernel {
namespace {
// GICv2m defines two registers. MSI_TYPER states which shared interrupts the frame owns, and
// SETSPI_NS is the one a device writes the number of one of them into.
constexpr size_t kType = 0x0008;
constexpr size_t kSetPending = 0x0040;

physaddr_t RegistersPhysical;
volatile uint8_t *Registers;

// The range the frame reports, and which of it is spoken for. Interrupt numbers, not indexes: what
// MSI_TYPER gives is what a device writes and what the distributor raises.
unsigned FirstInterrupt;
unsigned InterruptCount;
bool LineTaken[kInterruptCount];

Spinlock MessageLock;

bool allocate(uint32_t, unsigned &line) {
  if (!InterruptCount) {
    return false;
  }

  Spinlock::Region lock(MessageLock);
  for (unsigned i = 0; i < InterruptCount; ++i) {
    if (!LineTaken[FirstInterrupt + i]) {
      LineTaken[FirstInterrupt + i] = true;
      line = FirstInterrupt + i;
      return true;
    }
  }

  return false;
}

void release(uint32_t, unsigned line) {
  if ((line < FirstInterrupt) || (line >= FirstInterrupt + InterruptCount)) {
    return;
  }

  Spinlock::Region lock(MessageLock);
  LineTaken[line] = false;
}

bool target(uint32_t, unsigned line, uint64_t &address, uint32_t &data) {
  if ((line < FirstInterrupt) || (line >= FirstInterrupt + InterruptCount)) {
    return false;
  }

  Spinlock::Region lock(MessageLock);
  if (!LineTaken[line]) {
    return false;
  }

  address = RegistersPhysical + kSetPending;
  data = line;
  return true;
}

constexpr MessageInterruptController Controller = {allocate, release, target};
} // namespace

bool initializeV2mMessageInterrupts(physaddr_t registers) {
  RegistersPhysical = registers;
  Registers = static_cast<volatile uint8_t *>(deviceAddress(registers));

  auto type = *reinterpret_cast<volatile const uint32_t *>(Registers + kType);
  auto first = (type >> 16) & 0x3ff;
  auto count = type & 0x3ff;

  // A frame may only own shared interrupts, and only ones this kernel dispatches. Clamped rather
  // than refused, because a frame whose range runs past the end is still a frame the lines below
  // the end can be taken from -- and the alternative is a board with no message interrupts at all
  // over lines nothing was going to ask for.
  if ((first < kSharedInterruptBase) || (first >= kInterruptCount) || !count) {
    return false;
  }

  count = std::min(count, kInterruptCount - first);

  FirstInterrupt = first;
  InterruptCount = count;
  installMessageInterruptController(Controller);

  DbgPrintf("GICv2m frame at %lx raising interrupts %u-%u", registers, first, first + count - 1);
  return true;
}
} // namespace desktop::kernel
