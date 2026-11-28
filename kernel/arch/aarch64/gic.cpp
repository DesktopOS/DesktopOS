/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Generic interrupt controller
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/gic.h>
#include <arch/pte.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#include <kernel/spinlock.h>

// GICv3, the counterpart of kernel/arch/x86_64/apic.cpp. The QEMU command line requires
// gic-version=3 because its CPU interface is system registers rather than memory, so it works
// before anything can be mapped, and ICC_PMR_EL1 corresponds directly to the x86 task priority
// register that Irql is defined in terms of.
//
// The distributor and redistributors are memory-mapped below RAM, inside the Device gigabyte
// kernel/arch/aarch64 maps at Layout.earlyDevices (deviceAddress), so they need no mappings of
// their own.

namespace desktop::kernel {
namespace {

// Distributor.
constexpr size_t kDistributorControl = 0x0000;
constexpr size_t kDistributorType = 0x0004;
constexpr size_t kDistributorGroup = 0x0080;
constexpr size_t kDistributorSetEnable = 0x0100;
constexpr size_t kDistributorClearEnable = 0x0180;
constexpr size_t kDistributorPriority = 0x0400;
constexpr size_t kDistributorSetPending = 0x0200;
constexpr size_t kDistributorConfig = 0x0c00;
constexpr size_t kDistributorRoute = 0x6000;

// Affinity routing must be enabled before routes can be written, and the enable bits do nothing
// until it is. Only group 1 is used: with security disabled (as on a virt board without EL3), group
// 0 would be delivered as FIQ.
constexpr uint32_t kDistributorControlAffinityRouting = 1 << 4;
constexpr uint32_t kDistributorControlEnableGroup1 = 1 << 1;

// Redistributor. Each processor's frame is two 64 KB pages: the first holds the wake protocol and
// the identity register below, the second the registers for that processor's private interrupts.
constexpr size_t kRedistributorStride = 0x20000;

// GICR_TYPER. Bits 63:32 hold the affinity of the processor this frame belongs to, packed as four
// consecutive levels (unlike MPIDR_EL1's layout); bit 4 marks the last frame in the region, which
// terminates the walk below.
constexpr size_t kRedistributorType = 0x0008;
constexpr uint64_t kRedistributorTypeLast = 1 << 4;

constexpr size_t kRedistributorWake = 0x0014;
constexpr size_t kRedistributorPrivateBase = 0x10000;
constexpr size_t kRedistributorGroup = kRedistributorPrivateBase + 0x0080;
constexpr size_t kRedistributorSetEnable = kRedistributorPrivateBase + 0x0100;
constexpr size_t kRedistributorClearEnable = kRedistributorPrivateBase + 0x0180;
constexpr size_t kRedistributorPriority = kRedistributorPrivateBase + 0x0400;

constexpr uint32_t kWakeProcessorSleep = 1 << 1;
constexpr uint32_t kWakeChildrenAsleep = 1 << 2;

// Returned by ICC_IAR1_EL1 when there is nothing to acknowledge after all: the interrupt was
// withdrawn or another processor took it.
constexpr unsigned kSpuriousInterrupt = 1023;

volatile uint8_t *Distributor;
// Base of the redistributor region. Only this processor can determine which frame is its own; see
// below.
volatile uint8_t *RedistributorBase;

// Guards read-modify-write of GICD_ICFGR, which processors could otherwise do concurrently for
// different interrupts sharing a register. Dispatch level, the lowest a spinlock can use.
Spinlock ConfigurationLock{"interrupt configuration"};

uint32_t readRegister(const volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<const volatile uint32_t *>(base + offset);
}

void writeRegister(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

// Priority is a byte per interrupt, so the registers are indexed by interrupt number directly.
void writePriority(volatile uint8_t *base, size_t offset, unsigned interrupt, uint8_t priority) {
  base[offset + interrupt] = priority;
}

// Boost's empty intrusive list allocates nothing, but its constructor is not declared noexcept.
boost::intrusive::slist<Isr>
    IsrList[kLogicalInterruptCount]; // NOLINT(bugprone-throwing-static-initialization)
InterruptLineLock IsrListLock[kLogicalInterruptCount];

// This processor's redistributor, found by matching each frame's GICR_TYPER affinity against
// MPIDR_EL1 rather than indexing by processor number. The hardware decides the order, and indexing
// would silently program the wrong frame on a board that orders them differently from the
// devicetree.
volatile uint8_t *thisRedistributor() {
  auto affinity = readAffinity();
  auto packed = (affinity & 0xffffff) | (((affinity >> 32) & 0xff) << 24);

  for (auto frame = RedistributorBase;; frame += kRedistributorStride) {
    auto type = *reinterpret_cast<volatile const uint64_t *>(frame + kRedistributorType);
    if ((type >> 32) == packed) {
      return frame;
    }

    if (type & kRedistributorTypeLast) {
      panic("This processor has no redistributor");
    }
  }
}

// The level each interrupt is serviced at, recorded when its priority is set. Acknowledging raises
// the GIC's running priority, which blocks other interrupts; this makes the kernel's own IRQL
// match, so a handler taking a dispatch-level lock cannot take one the interrupted code already
// holds.
Irql InterruptLevel[kLogicalInterruptCount];

// The board's message interrupt controller (ITS or GICv2m), set by whichever initialized. Null on a
// board with neither, where message interrupts fail and wired interrupts still work.
const MessageInterruptController *MessageController;
} // namespace

void installMessageInterruptController(const MessageInterruptController &controller) {
  MessageController = &controller;
}

physaddr_t messageInterruptDoorbell() {
  return MessageController ? MessageController->doorbell() : 0;
}

bool allocateMessageInterrupt(uint32_t requester, unsigned &line) {
  return MessageController && MessageController->allocate(requester, line);
}

void releaseMessageInterrupt(uint32_t requester, unsigned line) {
  if (MessageController) {
    MessageController->release(requester, line);
  }
}

// Routes a shared interrupt to the processor with `affinity`. The low 32 bits of MPIDR_EL1 are
// affinity 0-2 and bits 32-39 are affinity 3, which is the layout GICD_IROUTER expects.
void routeSharedInterrupt(unsigned interrupt, uint64_t affinity) {
  auto route = (affinity & 0x00ffffff) | ((affinity >> 32) & 0xff) << 32;
  *reinterpret_cast<volatile uint64_t *>(Distributor + kDistributorRoute + interrupt * size_t{8}) =
      route;
}

bool messageInterruptTarget(uint32_t requester, unsigned line, unsigned processor,
                            uint64_t &address, uint32_t &data) {
  if (!MessageController || (processor >= processorCount())) {
    return false;
  }

  auto affinity = pcb(static_cast<int>(processor))->apicId;
  if (!MessageController->target(requester, line, affinity, address, data)) {
    return false;
  }

  // A GICv2m line is a shared interrupt, which the distributor routes. enableInterrupt routed it
  // to the processor that claimed it.
  if ((line >= kSharedInterruptBase) && (line < kMessageInterruptBase)) {
    routeSharedInterrupt(line, affinity);
  }
  return true;
}

// Per-processor controller setup, which is system registers only (nothing mapped, no devicetree
// yet). It must run before the first lock in the boot path: ICC_PMR_EL1 resets to zero, which masks
// everything and reads back as the highest protection level, so every raise to a real level looks
// like a lower. The first allocation in archPrepareKernelAddressSpace would hit this.
//
// Setting SRE cannot be undone, and needs an isb before the registers it enables are used.
void initializeInterruptProtection() {
  uint64_t sre;
  asm volatile("mrs %0, s3_0_c12_c12_5" : "=r"(sre));
  asm volatile("msr s3_0_c12_c12_5, %0\n"
               "isb" ::"r"(sre | 1));

  // No preemption grouping: every priority bit is significant, so the whole Irql range maps onto
  // the mask.
  asm volatile("msr s3_0_c12_c12_3, xzr" ::: "memory");

  // Written here rather than by swapIrql, which writes the mask only for a change to or from a
  // level of kDevice or above, and so would leave the reset value, which masks everything.
  asm volatile("msr s3_0_c4_c6_0, %0\n"
               "dsb sy\n"
               "isb" ::"r"(static_cast<uint64_t>(priorityForIrql(Irql::kNormal)))
               : "memory");
  swapIrql(Irql::kNormal);
}

void initializeInterruptController(physaddr_t distributor, physaddr_t redistributor) {
  Distributor = static_cast<volatile uint8_t *>(deviceAddress(distributor));
  RedistributorBase = static_cast<volatile uint8_t *>(deviceAddress(redistributor));

  // Enable affinity routing first, alone: the enables are undefined while it is being turned on,
  // and a route written before it is set goes nowhere.
  writeRegister(Distributor, kDistributorControl, kDistributorControlAffinityRouting);

  // Mask every shared interrupt and set its priority instead of trusting reset values.
  // ITLinesNumber is the number of 32-interrupt blocks, minus one.
  auto lines = (readRegister(Distributor, kDistributorType) & 0x1f) + 1;
  for (unsigned block = 1; block < lines; ++block) {
    writeRegister(Distributor, kDistributorClearEnable + block * size_t{4}, 0xffffffff);

    // Group 1, the only group delivered as IRQ.
    writeRegister(Distributor, kDistributorGroup + block * size_t{4}, 0xffffffff);
  }

  writeRegister(Distributor, kDistributorControl,
                kDistributorControlAffinityRouting | kDistributorControlEnableGroup1);

  initializeProcessorInterrupts();

  DbgPrintf("GICv3 at %lx and %lx, %u interrupt lines", distributor, redistributor, lines * 32);
}

// Per-processor setup. The distributor above is shared and programmed once; everything here belongs
// to one processor, so each secondary repeats it for itself.
void initializeProcessorInterrupts() {
  auto redistributor = thisRedistributor();

  // Wake this processor's redistributor and wait until it reports its children awake; until then
  // nothing it forwards arrives.
  auto wake = readRegister(redistributor, kRedistributorWake) & ~kWakeProcessorSleep;
  writeRegister(redistributor, kRedistributorWake, wake);
  while (readRegister(redistributor, kRedistributorWake) & kWakeChildrenAsleep) {
    cpuRelax();
  }

  // Software-generated and private interrupts live in the redistributor. All group 1, all masked
  // until requested.
  writeRegister(redistributor, kRedistributorClearEnable, 0xffffffff);
  writeRegister(redistributor, kRedistributorGroup, 0xffffffff);

  // Enable group 1 delivery. The system register interface and priority mask were already set up by
  // initializeInterruptProtection.
  asm volatile("msr s3_0_c12_c12_7, %0\n"
               "isb" ::"r"(1UL));

  // Unmask IRQs. PSTATE.I stays clear from here on; delivery is controlled by the priority mask,
  // which is what Irql sets, so there is only one switch to get right. The paths that really need
  // everything off (the end of a panic and the idle loop's wait) set it themselves.
  //
  // QEMU starts processors with all of DAIF masked, so without this nothing is ever delivered.
  asm volatile("msr daifclr, #2" ::: "memory");
}

void enableInterrupt(unsigned interrupt, Irql irql) {
  if (interrupt >= kLogicalInterruptCount) {
    throw InvalidParameterException();
  }

  auto priority = priorityForIrql(irql);
  InterruptLevel[interrupt] = irql;

  // The handler list is walked with the handler still on it (dispatchInterrupt calls the handler
  // inside the lock region), so the lock's level is the handler's level. Built here because this is
  // where the level becomes known; x86-64 can do it at startup because its vectors and levels share
  // one numbering.
  //
  // Safe to rebuild, since the interrupt has never been delivered and nothing can hold the lock.
  new (&IsrListLock[interrupt]) InterruptLineLock(irql);

  // LPIs are enabled in their property table. There is no distributor enable bit for an individual
  // message interrupt, so the driver's acknowledgement needs no unmask.
  if (interrupt >= kMessageInterruptBase) {
    return;
  }

  if (interrupt < kSharedInterruptBase) {
    // Private to this processor, so this processor's redistributor owns it; other processors must
    // enable the same interrupt themselves.
    auto redistributor = thisRedistributor();
    writePriority(redistributor, kRedistributorPriority, interrupt, priority);
    writeRegister(redistributor, kRedistributorSetEnable, 1u << interrupt);
    return;
  }

  // Shared, so it needs a route as well as a priority: to this processor, until a message
  // interrupt is given a processor of its own.
  routeSharedInterrupt(interrupt, readAffinity());
  writePriority(Distributor, kDistributorPriority, interrupt, priority);
  writeRegister(Distributor, kDistributorSetEnable + (interrupt / 32) * size_t{4},
                1u << (interrupt % 32));
}

// ICC_SGI1R_EL1 targets by the top three affinity levels plus a bitmap of the sixteen processors
// sharing the lowest level, with the interrupt number in bits 27:24. So one write reaches one
// processor here, but could reach up to sixteen where affinity 0 is a core within a cluster, as on
// the virt board.
void sendInterrupt(uint64_t affinity, unsigned interrupt) {
  uint64_t value = (static_cast<uint64_t>(interrupt & 0xf) << 24) |
                   (((affinity >> 8) & 0xff) << 16) | (((affinity >> 16) & 0xff) << 32) |
                   (((affinity >> 32) & 0xff) << 48) | (1UL << (affinity & 0xf));

  asm volatile("msr s3_0_c12_c11_5, %0\n"
               "isb" ::"r"(value)
               : "memory");
}

void sendSelfInterrupt(unsigned interrupt) { sendInterrupt(readAffinity(), interrupt); }

// Two bits per interrupt, of which only the upper one matters: set for edge-triggered, clear for
// level. The GIC has no notion of polarity, so an active-low description is recorded by the device
// table and ignored here.
//
// Only shared interrupts are configured. The first sixteen are software-generated with no trigger,
// and private interrupts belong to processors, not devices a driver could be given.
void configureInterrupt(int irq, bool level, bool, Irql irql) {
  if ((irq < 0) || (static_cast<unsigned>(irq) >= kLogicalInterruptCount)) {
    throw InvalidParameterException();
  }

  auto interrupt = static_cast<unsigned>(irq);
  if (interrupt >= kSharedInterruptBase) {
    auto index = interrupt / 16;
    auto shift = (interrupt % 16) * 2;
    auto offset = kDistributorConfig + index * size_t{4};

    Spinlock::Region lock(ConfigurationLock);
    auto value = readRegister(Distributor, offset) & ~(uint32_t{3} << shift);
    writeRegister(Distributor, offset, value | (level ? 0u : (uint32_t{2} << shift)));
  }

  enableInterrupt(interrupt, irql);
}

void maskInterrupt(int irq) {
  if ((irq < 0) || (static_cast<unsigned>(irq) >= kLogicalInterruptCount)) {
    throw InvalidParameterException();
  }

  auto interrupt = static_cast<unsigned>(irq);
  if (interrupt >= kMessageInterruptBase) {
    return;
  }
  if (interrupt < kSharedInterruptBase) {
    writeRegister(thisRedistributor(), kRedistributorClearEnable, 1u << interrupt);
    return;
  }

  writeRegister(Distributor, kDistributorClearEnable + (interrupt / 32) * size_t{4},
                1u << (interrupt % 32));
}

void unmaskInterrupt(int irq) {
  if ((irq < 0) || (static_cast<unsigned>(irq) >= kLogicalInterruptCount)) {
    throw InvalidParameterException();
  }

  auto interrupt = static_cast<unsigned>(irq);
  if (interrupt >= kMessageInterruptBase) {
    return;
  }
  if (interrupt < kSharedInterruptBase) {
    writeRegister(thisRedistributor(), kRedistributorSetEnable, 1u << interrupt);
    return;
  }

  writeRegister(Distributor, kDistributorSetEnable + (interrupt / 32) * size_t{4},
                1u << (interrupt % 32));
}

unsigned interruptLineCount() { return kLogicalInterruptCount; }

unsigned wiredInterruptLineCount() { return kMessageInterruptBase; }

// Raises a shared interrupt from software, the only way to deliver one on a line nothing is wired
// to. Only for the self test in kernel/object/interrupt_test.cpp.
void setInterruptPending(unsigned interrupt) {
  writeRegister(Distributor, kDistributorSetPending + (interrupt / 32) * size_t{4},
                1u << (interrupt % 32));
}

void removeInterruptHandler(int irq, IsrFunction isr, void *context) {
  if ((irq < 0) || (static_cast<unsigned>(irq) >= kLogicalInterruptCount)) {
    throw InvalidParameterException();
  }

  Isr *removed = nullptr;
  {
    Spinlock::Region lock(IsrListLock[irq]);
    for (auto itr = IsrList[irq].begin(); itr != IsrList[irq].end(); ++itr) {
      if ((itr->isr == isr) && (itr->context == context)) {
        removed = &*itr;
        IsrList[irq].erase(itr);
        break;
      }
    }
  }

  // Outside the lock, which is held at the handler's level; freeing memory there would nest the
  // heap lock inside a device interrupt's.
  delete removed;
}

void installInterruptHandler(int irq, IsrFunction isr, void *context) {
  if ((irq < 0) || (static_cast<unsigned>(irq) >= kLogicalInterruptCount) || !isr) {
    throw InvalidParameterException();
  }

  auto entry = new Isr();
  entry->context = context;
  entry->isr = isr;

  Spinlock::Region lock(IsrListLock[irq]);
  IsrList[irq].push_front(*entry);
}

// Acknowledging an interrupt raises the running priority to its own, blocking equal and lower
// priorities until the end-of-interrupt below. The hardware has already raised the level, so this
// only needs to tell the rest of the kernel.
uint64_t dispatchInterrupt(TrapFrame *frame) {
  uint64_t reschedule = 0;

  // For the timer's sampling, the one handler that looks at what was interrupted. Restored on the
  // way out in case this interrupted another dispatch.
  auto &interrupted = currentPcb()->interruptedFrame;
  auto *outer = interrupted;
  interrupted = frame;

  for (;;) {
    uint64_t acknowledged;
    asm volatile("mrs %0, s3_0_c12_c12_0" : "=r"(acknowledged));

    auto hardwareInterrupt = static_cast<unsigned>(acknowledged & 0xffffff);
    if (hardwareInterrupt == kSpuriousInterrupt) {
      interrupted = outer;
      return reschedule;
    }

    auto interrupt = hardwareInterrupt;
    if ((hardwareInterrupt >= kLpiBase) &&
        (hardwareInterrupt < kLpiBase + kMessageInterruptCount)) {
      interrupt = kMessageInterruptBase + hardwareInterrupt - kLpiBase;
    }

    // The dispatch-level interrupts, which the mask does not hold: one arriving while this
    // processor is at kDispatch or above waits in the control block until the level drops below it
    // (kernel/interrupt-levels.md). The level here is still the interrupted code's, since IRQs do
    // not nest and the lock below has not been taken.
    if (((interrupt == kSchedulerInterrupt) || (interrupt == kDpcInterrupt)) &&
        (getIrql() >= Irql::kDispatch)) {
      deferDispatch((interrupt == kSchedulerInterrupt) ? kDeferredScheduler : kDeferredDpc);
      asm volatile("msr s3_0_c12_c12_1, %0" ::"r"(acknowledged) : "memory");
      continue;
    }

    // The scheduler interrupt has no handler: it requests a stack switch, which happens on the way
    // out of the vector rather than inside a function.
    if (interrupt == kSchedulerInterrupt) {
      // Raised for the switch itself: Thread::selectThread takes the scheduler's dispatch-level
      // lock, and the scheduler must not be requested again until it is done, which the level
      // ensures by holding a second one. exceptionReturn restores the level from whichever
      // thread's frame it returns to.
      reschedule = 1;
      swapIrql(Irql::kDispatch);
      asm volatile("msr s3_0_c12_c12_1, %0" ::"r"(acknowledged) : "memory");
      continue;
    }

    if (interrupt < kLogicalInterruptCount) {
      // The lock raises to this interrupt's level and the handler runs inside it, so a handler
      // cannot take a lock the interrupted code already holds at a lower level.
      Spinlock::Region lock(IsrListLock[interrupt], Spinlock::Access::kShared);

      bool handled = false;
      auto outer = currentPcb()->servicing;
      for (auto itr = IsrList[interrupt].cbegin(); itr != IsrList[interrupt].cend(); ++itr) {
        currentPcb()->servicing = reinterpret_cast<const void *>(itr->isr);
        if (itr->isr(itr->context)) {
          handled = true;
          break;
        }
      }
      currentPcb()->servicing = outer;

      if (!handled) {
        DbgPrintf("IRQ %u unhandled", interrupt);
      }
    } else {
      DbgPrintf("IRQ %u out of range", interrupt);
    }

    // Deactivate, dropping the running priority so the next interrupt can arrive. Done even with no
    // handler, since an interrupt left active masks everything at or below its priority forever.
    asm volatile("msr s3_0_c12_c12_1, %0" ::"r"(acknowledged) : "memory");
  }
}
} // namespace desktop::kernel
