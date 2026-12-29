/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's watchdog timer
 *   Desktop Kernel Core Component
 **********************************************************/
#include "watchdog.h"
#include "boot_int.h"
#include <algorithm>
#include <arch/pte.h>
#include <kernel/kernel.h>
#include <kernel/power.h>
#include <kernel/spinlock.h>

// The watchdog of Apple's chips, which is also the one way the kernel has to reset a Mac: it has no
// PSCI. A counter resets the machine once it reaches a limit. OpenBSD's apldog.c is the reference.
// The virt board has none. See kernel/watchdog.md.

namespace desktop::kernel {
namespace {
// Of the block's three timers, the one whose limit resets the whole machine.
constexpr size_t kCounter = 0x10;
constexpr size_t kLimit = 0x14;
constexpr size_t kControl = 0x1c;
constexpr uint32_t kControlReset = 1 << 2;

constexpr uint32_t kRate = 24000000;

// How long to wait for a reset that was asked for, in microseconds, before saying it did not come.
// One takes a few tens of milliseconds.
constexpr uint64_t kResetWait = 500000;

// Null where there is none.
volatile uint8_t *Registers;
bool Armed;
Spinlock Lock{"hardware watchdog"};

void write(size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(Registers + offset) = value;
}
} // namespace

namespace boot {
void initializeWatchdog(const MemoryRange &registers) {
  Registers = mapDeviceRegisters(registers.start, registers.size);
  write(kControl, 0);
}
} // namespace boot

// Nothing says what ended the last boot.
const char *machineWatchdogStart(unsigned seconds, bool &fired) {
  fired = false;
  if (!Registers) {
    return nullptr;
  }

  Spinlock::Region region(Lock);
  write(kControl, 0);
  write(kCounter, 0);
  write(kLimit, std::min(seconds, UINT32_MAX / kRate) * kRate);
  write(kControl, kControlReset);
  Armed = true;
  return "Apple watchdog";
}

void machineWatchdogPet() {
  Spinlock::Region region(Lock);
  if (Armed) {
    write(kCounter, 0);
  }
}

void machineWatchdogStop() {
  Spinlock::Region region(Lock);
  if (Armed) {
    write(kControl, 0);
    Armed = false;
  }
}

// Takes no lock, since a panic resets the machine too and a processor it stopped may hold it.
void resetThroughWatchdog() {
  if (!Registers) {
    return;
  }

  write(kControl, kControlReset);
  write(kLimit, 0);
  write(kCounter, 0);
  completeWrites();
  stall(kResetWait);
}
} // namespace desktop::kernel
