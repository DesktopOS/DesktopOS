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
  Lock::Region lock(IoApicLock);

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
} // namespace desktop::kernel
