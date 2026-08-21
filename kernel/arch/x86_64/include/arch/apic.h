/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Local and I/O APIC
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <kernel/kernel.h>
#include <vector>

namespace desktop::kernel {
enum class ApicDeliveryMode {
  kFixed = 0,
  kLowestPriority = 1,
  kSmi = 2,
  kNmi = 4,
  kInit = 5,
  kExtInt = 6,
  kStartUp = 6
};

enum class ApicRegister {
  kLocalApicId = 0x20,
  kSpuriousInterruptVector = 0xf0,
  kIcrLow = 0x300,
  kIcrHigh = 0x310,
  kLvtTimer = 0x320,
  kInitialCount = 0x380,
  kCurrentCount = 0x390,
  kDivideConfiguration = 0x3e0
};

enum class IrqTriggerMode { kEdge = 0, kLevel = 1 };

struct IoApic {
  volatile uint32_t *address;
  uint_fast32_t irqBase;
};

constexpr uint8_t kDpcVector = 0x20;
constexpr uint8_t kSchedulerVector = 0x21;
constexpr uint8_t kIrq0Vector = 0x30;
constexpr uint8_t kSystemCallVector = 0x80;
constexpr uint8_t kIpiVector = 0xe0;

uint32_t readApicRegister(ApicRegister reg);
void sendIpi(uint8_t vector, uint8_t apicId = currentPcb()->apicId,
             ApicDeliveryMode mode = ApicDeliveryMode::kFixed);

void sendIpiToAll(uint8_t vector);
void sendNmi();
void setApicTimer(unsigned timeMs);
void writeApicRegister(ApicRegister reg, uint32_t value);
void writeIoApicIrq(int irq, bool activeHigh = true, IrqTriggerMode mode = IrqTriggerMode::kEdge);

// Stops and restarts delivery of one line, leaving everything else about its redirection entry as
// it was, and what that entry says now.
void maskIoApicIrq(int irq, bool masked);
uint32_t readIoApicIrq(int irq);

extern volatile uint32_t *ApicBase;
extern uint32_t ApicCyclesInOneMillisecond;
extern std::vector<IoApic> IoApics;
} // namespace desktop::kernel
