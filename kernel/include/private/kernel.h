/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Core kernel support (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <exception>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/runtime.h>
#include <muon/types.h>
#include <new>
#include <queue>
#include <set>
#include <time.h>
#include <x86intrin.h>
#define UNW_LOCAL_ONLY
#include <libunwind.h>
extern "C" {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "acpi/acpi.h"
#pragma clang diagnostic pop
}

namespace desktop::kernel {
struct TrapFrame;
typedef void (*InterruptHandler)();

enum class ApicDeliveryMode {
  Fixed = 0,
  LowestPriority = 1,
  Smi = 2,
  Nmi = 4,
  Init = 5,
  ExtInt = 6,
  StartUp = 6
};

enum class ApicRegister {
  LocalApicId = 0x20,
  SpuriousInterruptVector = 0xf0,
  IcrLow = 0x300,
  IcrHigh = 0x310,
  LvtTimer = 0x320,
  InitialCount = 0x380,
  CurrentCount = 0x390,
  DivideConfiguration = 0x3e0
};

enum class IrqTriggerMode { Edge = 0, Level = 1 };

void unexpectedTrap();

class IdtEntry {
public:
  enum class Type { Interrupt, Trap };

  IdtEntry(enum Type type = Type::Interrupt, InterruptHandler handler = unexpectedTrap, int dpl = 0,
           int ist = 0);

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-private-field"
private:
  uint32_t offset : 16;
  uint32_t segment : 16;
  uint32_t ist : 3;
  uint32_t reserved : 5;
  uint32_t type : 4;
  uint32_t reserved2 : 1;
  uint32_t dpl : 2;
  uint32_t p : 1;
  uint32_t offset2 : 16;
  uint32_t offset3;
  uint32_t reserved3;
} Packed(4);
#pragma clang diagnostic pop

struct Interrupt : public boost::intrusive::slist_base_hook<> {
  void *Context;
  IsrFunction Isr;
};

struct IoApic {
  volatile uint32_t *Address;
  uint_fast32_t IrqBase;
};

struct Tss {
  uint32_t Reserved;
  void *Rsp0;
  uint64_t Rsp1;
  uint64_t Rsp2;
  uint64_t Reserved2;
  void *Ist1;
  void *Ist2;
  void *Ist3;
  void *Ist4;
  void *Ist5;
  void *Ist6;
  void *Ist7;
  uint64_t Reserved3;
  uint16_t Reserved4;
  uint16_t IoMapAddress;
} Packed(4);

struct CompareTimersMax {
  inline constexpr bool operator()(const Timer &lhs, const Timer &rhs) const {
    return lhs.getMaxExpiration() < rhs.getMaxExpiration();
  }
};

struct CompareTimersMin {
  inline constexpr bool operator()(const Timer &lhs, const Timer &rhs) const {
    return lhs.getMinExpiration() < rhs.getMinExpiration();
  }
};

void exception00();
void exception01();
void exception03();
void exception04();
void exception05();
void exception06();
void exception07();
void exception08();
void exception0a();
void exception0b();
void exception0c();
void exception0d();
void exception0e();
void exception10();
void exception11();
void exception12();
void exception13();
void exception14();
uint64_t getRealtimeClock();
void interrupt20();
void interrupt30();
void interrupt31();
void interrupt32();
void interrupt33();
void interrupt34();
void interrupt35();
void interrupt36();
void interrupt37();
void interrupt38();
void interrupt39();
void interrupt3a();
void interrupt3b();
void interrupt3c();
void interrupt3d();
void interrupt3e();
void interrupt3f();
void interruptd0();
void interrupte0();
void invalidTssException();
void machineCheckException();
void nmiInterrupt();
uint32_t readApicRegister(ApicRegister reg);
uint64_t readMsr(uint32_t reg);
void schedulerInterrupt();
void segmentNotPresent();
void sendIpi(uint8_t vector, uint8_t apicId = currentPcb()->ApicId,
             ApicDeliveryMode mode = ApicDeliveryMode::Fixed);

void sendIpiToAll(uint8_t vector);
void sendNmi();
void setApicTimer(unsigned timeMs);
void simdFloatingPointException();
void spuriousInterrupt();
void terminateHandler();
void virtualizationException();
void writeApicRegister(ApicRegister reg, uint32_t value);
void writeIoApicIrq(int irq, bool activeHigh = true, IrqTriggerMode mode = IrqTriggerMode::Edge);

void writeMsr(uint32_t reg, uint64_t value);
void x87FpuFloatingPointError();

typedef boost::intrusive::multiset<Timer, boost::intrusive::base_hook<TimerMaxHook>,
                                   boost::intrusive::compare<CompareTimersMax>>
    MaxTimerQueue;

typedef boost::intrusive::multiset<Timer, boost::intrusive::base_hook<TimerMinHook>,
                                   boost::intrusive::compare<CompareTimersMin>>
    MinTimerQueue;

extern volatile uint32_t *ApicBase;
extern uint32_t ApicCyclesInOneMillisecond;
constexpr uint8_t DpcVector = 0x20;
extern std::vector<IoApic> IoApics;
constexpr uint8_t IpiVector = 0xe0;
constexpr uint8_t Irq0Vector = 0x30;
extern uint_fast32_t NumProcessors;
extern volatile bool PanicInProgress;
extern uint64_t RealtimeClockOffset;
constexpr uint8_t SchedulerVector = 0x21;
extern uint32_t GdtBsp[12] Aligned(16);
extern IdtEntry Idt[256] Aligned(8);
extern Spinlock IsrListLock[16];
extern std::vector<ProcessorControlBlock *> *Processors;
extern MaxTimerQueue TimerQueueMax;
extern MinTimerQueue TimerQueueMin;
extern Spinlock TimerQueueLock;
extern uint64_t TscCyclesInOneMicrosecond;
extern Tss TssBsp;
} // namespace desktop::kernel
