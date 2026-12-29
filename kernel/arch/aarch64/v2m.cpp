/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GICv2m message interrupt frame
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/gic.h>
#include <arch/interrupt_controller.h>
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
// GICv2m's two registers: MSI_TYPER reports which shared interrupts the frame owns, and SETSPI_NS
// is where a device writes one of their numbers.
constexpr size_t kType = 0x0008;
constexpr size_t kSetPending = 0x0040;

physaddr_t RegistersPhysical;
volatile uint8_t *Registers;

// The frame's interrupt range and which of it is allocated. These are interrupt numbers, not
// indexes: MSI_TYPER reports what devices write and the distributor raises.
unsigned FirstInterrupt;
unsigned InterruptCount;
bool *LineTaken;

Spinlock MessageLock{"interrupt messages"};

bool allocate(uint32_t, unsigned &line) {
  if (!InterruptCount) {
    return false;
  }

  Spinlock::Region lock(MessageLock);
  for (unsigned i = 0; i < InterruptCount; ++i) {
    if (!LineTaken[i]) {
      LineTaken[i] = true;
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
  LineTaken[line - FirstInterrupt] = false;
}

bool target(uint32_t, unsigned line, uint64_t, uint64_t &address, uint32_t &data) {
  if ((line < FirstInterrupt) || (line >= FirstInterrupt + InterruptCount)) {
    return false;
  }

  Spinlock::Region lock(MessageLock);
  if (!LineTaken[line - FirstInterrupt]) {
    return false;
  }

  address = RegistersPhysical + kSetPending;
  data = line;
  return true;
}

physaddr_t doorbell() { return RegistersPhysical + (kSetPending & ~(kPageSize - 1)); }

constexpr MessageInterruptController Controller = {allocate, release, target, doorbell};
} // namespace

bool initializeV2m(const boot::MemoryRange &registers) {
  RegistersPhysical = registers.start;
  Registers = mapDeviceRegisters(registers.start, registers.size);

  auto type = *reinterpret_cast<volatile const uint32_t *>(Registers + kType);
  auto first = (type >> 16) & 0x3ff;
  auto count = type & 0x3ff;

  // A frame may only own shared interrupts, and only ones the controller has. Clamped rather than
  // refused: a range running past the end still has usable lines below it, and refusing would leave
  // the board with no message interrupts at all.
  if ((first < kSharedInterruptBase) || (first >= wiredInterruptLineCount()) || !count) {
    return false;
  }

  count = std::min(count, wiredInterruptLineCount() - first);
  LineTaken = new bool[count]();

  FirstInterrupt = first;
  InterruptCount = count;
  installMessageInterruptController(Controller);

  DbgPrintf("GICv2m frame at %lx raising interrupts %u-%u", RegistersPhysical, first,
            first + count - 1);
  return true;
}
} // namespace desktop::kernel
