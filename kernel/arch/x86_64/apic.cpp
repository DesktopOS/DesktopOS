/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   APIC support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <emmintrin.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>

namespace desktop::kernel {

enum class IpiShorthand { kNone, kSelf, kAll, kAllExcludingSelf };

volatile uint32_t *ApicBase;
uint32_t ApicCyclesInOneMillisecond;
static Spinlock IoApicLock("io apic", Irql::kHigh);
std::vector<IoApic> IoApics;

uint32_t readApicRegister(ApicRegister reg) {
  return *addPtr(ApicBase, static_cast<unsigned>(reg));
}

void sendIpi(uint8_t vector, uint8_t apicId, ApicDeliveryMode mode) {
  InterruptProtection::Region ipr(Irql::kHigh);

  // Wait until the ICR status is clear.
  while (readApicRegister(ApicRegister::kIcrLow) & 0x1000) {
    _mm_pause();
  }

  writeApicRegister(ApicRegister::kIcrHigh, static_cast<uint32_t>(apicId) << 24);
  writeApicRegister(ApicRegister::kIcrLow, (static_cast<uint32_t>(mode) << 8) | 0x4000 | vector);
}

void sendSelfIpi(uint8_t vector) {
  while (readApicRegister(ApicRegister::kIcrLow) & 0x1000) {
    _mm_pause();
  }

  writeApicRegister(ApicRegister::kIcrLow,
                    (static_cast<uint32_t>(IpiShorthand::kSelf) << 18) | 0x4000 | vector);
}

void sendIpiToAll(uint8_t vector) {
  InterruptProtection::Region ipr(Irql::kHigh);

  // Wait until the ICR status is clear.
  while (readApicRegister(ApicRegister::kIcrLow) & 0x1000) {
    _mm_pause();
  }

  writeApicRegister(ApicRegister::kIcrLow,
                    (static_cast<uint32_t>(IpiShorthand::kAll) << 18) | 0x4000 | vector);
}

void sendNmi() {
  InterruptProtection::Region ipr(Irql::kHigh);

  // Wait until the ICR status is clear.
  while (readApicRegister(ApicRegister::kIcrLow) & 0x1000) {
    _mm_pause();
  }

  writeApicRegister(ApicRegister::kIcrLow,
                    (static_cast<uint32_t>(IpiShorthand::kAllExcludingSelf) << 18) |
                        (static_cast<uint32_t>(ApicDeliveryMode::kNmi) << 8) | 0x4000);
}

// The count is in APIC cycles, so microseconds are scaled by the calibrated cycles per millisecond
// rather than per microsecond: the divisor is a few thousand, and truncating it to a
// per-microsecond integer would lose several percent.
//
// A count of zero stops the timer rather than firing it, so the minimum is one cycle, the soonest
// the timer can fire. The maximum is the 32-bit register's; a later deadline fires early and the
// caller rearms for the remainder.
void setApicTimer(uint64_t microseconds) {
  auto cycles = (microseconds * ApicCyclesInOneMillisecond) / 1000;

  cycles = std::max(cycles, uint64_t{1});
  cycles = std::min(cycles, uint64_t{UINT32_MAX});
  writeApicRegister(ApicRegister::kInitialCount, static_cast<uint32_t>(cycles));
}

// Stops the timer when there is nothing to wait for. An initial count of zero stops it; it is not a
// deadline of zero.
void stopApicTimer() { writeApicRegister(ApicRegister::kInitialCount, 0); }

void writeApicRegister(ApicRegister reg, uint32_t value) {
  *addPtr(ApicBase, static_cast<unsigned>(reg)) = value;
}

void writeIoApicIrq(int irq, bool activeHigh, IrqTriggerMode mode) {
  // Lock IO APIC access and mask interrupts.
  Spinlock::Region lock(IoApicLock);

  for (auto itr = IoApics.cbegin(); itr != IoApics.cend(); ++itr) {
    // The IO APIC vector is sorted from highest base IRQ to lowest.
    if (itr->irqBase <= irq) {
      // Program the high dword with the BSP as the destination.
      *(itr->address) = 0x11 + irq * 2;
      *(itr->address + 4) = 0;

      // Program the low dword of the IRQ register.
      uint32_t value = irq + kIrq0Vector + (static_cast<uint32_t>(ApicDeliveryMode::kFixed) << 8) +
                       (static_cast<uint32_t>(mode) << 15);

      if (!activeHigh) {
        value |= 1 << 13;
      }

      *(itr->address) = 0x10 + irq * 2;
      *(itr->address + 4) = value;

      DbgPrintf("Programming IRQ %d, active %d, trigger %d", irq, static_cast<int>(activeHigh),
                static_cast<int>(mode));
      return;
    }
  }

  throw InvalidOperationException();
}

// Masks or unmasks one line, leaving its vector, destination and trigger mode unchanged. Bit 16 of
// the entry's low half is the mask.
//
// Read-modify-write under the same lock writeIoApicIrq takes, since the index register write and
// data window access must not be interleaved with another processor's.
void maskIoApicIrq(int irq, bool masked) {
  Spinlock::Region lock(IoApicLock);

  for (auto itr = IoApics.cbegin(); itr != IoApics.cend(); ++itr) {
    if (itr->irqBase <= irq) {
      *(itr->address) = 0x10 + irq * 2;
      auto value = *(itr->address + 4);

      if (masked) {
        value |= 1u << 16;
      } else {
        value &= ~(1u << 16);
      }

      *(itr->address) = 0x10 + irq * 2;
      *(itr->address + 4) = value;
      return;
    }
  }

  throw InvalidOperationException();
}

// Every wired line's redirection entry, for restoring after a suspend: power removal resets the
// I/O APICs to every line masked, and the entries are the only record of which lines user space
// has unmasked and how each was configured. Indexed by line, so no allocation is needed while the
// other processors are stopped.
static uint64_t SavedRedirections[kWiredLineCount];
static bool SavedRedirectionValid[kWiredLineCount];

// The number of redirection entries an I/O APIC has, from its version register's maximum entry
// field (the count minus one).
static unsigned redirectionCount(const IoApic &ioApic) {
  *(ioApic.address) = 1;
  return ((*(ioApic.address + 4) >> 16) & 0xff) + 1;
}

void saveIoApics() {
  Spinlock::Region lock(IoApicLock);

  for (unsigned line = 0; line < kWiredLineCount; ++line) {
    SavedRedirectionValid[line] = false;
  }

  for (const auto &ioApic : IoApics) {
    auto count = redirectionCount(ioApic);
    for (unsigned entry = 0; entry < count; ++entry) {
      auto line = ioApic.irqBase + entry;
      if (line >= kWiredLineCount) {
        break;
      }

      *(ioApic.address) = 0x10 + entry * 2;
      uint64_t low = *(ioApic.address + 4);
      *(ioApic.address) = 0x11 + entry * 2;
      uint64_t high = *(ioApic.address + 4);
      SavedRedirections[line] = (high << 32) | low;
      SavedRedirectionValid[line] = true;
    }
  }
}

void restoreIoApics() {
  Spinlock::Region lock(IoApicLock);

  for (const auto &ioApic : IoApics) {
    auto count = redirectionCount(ioApic);
    for (unsigned entry = 0; entry < count; ++entry) {
      auto line = ioApic.irqBase + entry;
      if ((line >= kWiredLineCount) || !SavedRedirectionValid[line]) {
        continue;
      }

      // The destination first, then the low half, whose mask bit may enable the line.
      *(ioApic.address) = 0x11 + entry * 2;
      *(ioApic.address + 4) = static_cast<uint32_t>(SavedRedirections[line] >> 32);
      *(ioApic.address) = 0x10 + entry * 2;
      *(ioApic.address + 4) = static_cast<uint32_t>(SavedRedirections[line]);
    }
  }
}

// The current redirection entry, for the self test, which has no other way to check the mask.
uint32_t readIoApicIrq(int irq) {
  Spinlock::Region lock(IoApicLock);

  for (auto itr = IoApics.cbegin(); itr != IoApics.cend(); ++itr) {
    if (itr->irqBase <= irq) {
      *(itr->address) = 0x10 + irq * 2;
      return *(itr->address + 4);
    }
  }

  throw InvalidOperationException();
}
} // namespace desktop::kernel
