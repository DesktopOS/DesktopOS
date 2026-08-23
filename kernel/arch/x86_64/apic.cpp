/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
static Spinlock IoApicLock(Irql::kHigh);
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

void setApicTimer(unsigned timeMs) {
  writeApicRegister(ApicRegister::kInitialCount,
                    std::max(static_cast<unsigned>(1), timeMs * ApicCyclesInOneMillisecond));
}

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

// Stops and restarts delivery of one line, leaving the vector, the destination and the trigger mode
// as they were. Bit 16 of the low half of the redirection entry is the mask.
//
// Read-modify-write under the same lock writeIoApicIrq takes, because the index register and the
// data window are two writes that another processor must not get between.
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

// What the redirection entry says now, for the self test that has no other way to see whether the
// mask took.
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
