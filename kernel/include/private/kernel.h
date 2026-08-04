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
#include <desktop/debug.h>
#include <desktop/io.h>
#include <desktop/runtime.h>
#include <desktop/types.h>
#include <emmintrin.h>
#include <exception>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <internal/syscall.h>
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
// ACPI_MADT_OEM_DATA is an empty struct: trailing OEM bytes with no fixed
// length. Sizing it 0 in C and 1 here is exactly what upstream intends.
#pragma clang diagnostic ignored "-Wextern-c-compat"
#include "acpi.h"
#pragma clang diagnostic pop
}

namespace desktop::kernel {
struct TrapFrame;
typedef void (*InterruptHandler)();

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

void unexpectedTrap();

class IdtEntry {
public:
  enum class Type { kInterrupt, kTrap };

  IdtEntry(enum Type type = Type::kInterrupt, InterruptHandler handler = unexpectedTrap,
           int dpl = 0, int ist = 0);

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

struct Interrupt : public boost::intrusive::slist_base_hook<> {
  void *context;
  IsrFunction isr;
};

struct IoApic {
  volatile uint32_t *address;
  uint_fast32_t irqBase;
};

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
void sendIpi(uint8_t vector, uint8_t apicId = currentPcb()->apicId,
             ApicDeliveryMode mode = ApicDeliveryMode::kFixed);

void sendIpiToAll(uint8_t vector);
void sendNmi();
void setApicTimer(unsigned timeMs);
void simdFloatingPointException();
void spuriousInterrupt();
void systemCallEntry();
void systemCallHandler(TrapFrame *frame);
void terminateHandler();
void virtualizationException();
void writeApicRegister(ApicRegister reg, uint32_t value);
void writeIoApicIrq(int irq, bool activeHigh = true, IrqTriggerMode mode = IrqTriggerMode::kEdge);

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

// The base of fs in long mode, where the segment descriptor's own base is ignored. It belongs to
// user space: the kernel reaches its per-processor block through gs, and this is what a thread's
// C library keeps its thread control block at. Set per thread by Thread::setThreadPointer.
constexpr uint32_t kIA32FsBase = 0xc0000100;
constexpr uint8_t kDpcVector = 0x20;
extern std::vector<IoApic> IoApics;
constexpr uint8_t kIpiVector = 0xe0;
constexpr uint8_t kIrq0Vector = 0x30;
extern uint_fast32_t NumProcessors;
extern volatile bool PanicInProgress;
extern uint64_t RealtimeClockOffset;
constexpr uint8_t kSchedulerVector = 0x21;
constexpr uint8_t kSystemCallVector = 0x80;
extern uint32_t GdtBsp[16] Aligned(16);
extern IdtEntry Idt[256] Aligned(8);
extern Spinlock IsrListLock[16];
extern std::vector<ProcessorControlBlock *> *Processors;
extern MaxTimerQueue TimerQueueMax;
extern MinTimerQueue TimerQueueMin;
extern Spinlock TimerQueueLock;
extern uint64_t TscCyclesInOneMicrosecond;
extern Tss TssBsp;
} // namespace desktop::kernel
