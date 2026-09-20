/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// GICv3. The counterpart of kernel/arch/x86_64/apic.cpp, and the reason the QEMU command line pins
// gic-version=3: its CPU interface is a set of system registers rather than a window of memory, so
// it is usable before there is anything to map one with, and ICC_PMR_EL1 is a direct analogue of
// the x86 task priority register that Irql is defined in terms of.
//
// The distributor and the redistributors are memory mapped, and both live below RAM -- so they fall
// inside the Device block kernel/arch/aarch64 maps at kKernelMappingBase and need no mapping of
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

// Affinity routing has to be enabled before a route can be written, and the enable bits do nothing
// until it is. Group 1 is the only group this kernel uses: with security disabled -- which is what
// a virt board without EL3 gives -- group 0 would be delivered as FIQ, and nothing wants that.
constexpr uint32_t kDistributorControlAffinityRouting = 1 << 4;
constexpr uint32_t kDistributorControlEnableGroup1 = 1 << 1;

// Redistributor. Each processor's frame is two 64 KB pages: the first carries the wake protocol and
// the identity below, the second the registers for that processor's private interrupts.
constexpr size_t kRedistributorStride = 0x20000;

// GICR_TYPER. Bits 63:32 are the affinity of the processor this frame belongs to, packed as the
// four levels in order rather than spread out as MPIDR_EL1 spreads them; bit 4 says whether this is
// the last frame in the region, which is what makes the walk below terminate.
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

// What ICC_IAR1_EL1 returns when there was nothing to acknowledge after all -- the interrupt was
// withdrawn, or another processor took it first.
constexpr unsigned kSpuriousInterrupt = 1023;

volatile uint8_t *Distributor;
// The base of the region rather than one frame: which frame belongs to this processor is a question
// only this processor can answer, and it is answered below.
volatile uint8_t *RedistributorBase;

// Guards the read-modify-write of GICD_ICFGR, which several processors could otherwise do at once
// on different interrupts sharing one register. Dispatch level, which is the lowest a spinlock may
// be: holding one means not being preempted, and that is what dispatch level says.
Spinlock ConfigurationLock;

uint32_t readRegister(const volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<const volatile uint32_t *>(base + offset);
}

void writeRegister(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

// Priority is a byte per interrupt rather than a bit, so the register file is addressed by
// interrupt number directly.
void writePriority(volatile uint8_t *base, size_t offset, unsigned interrupt, uint8_t priority) {
  base[offset + interrupt] = priority;
}

// Boost's empty intrusive list allocates nothing, but its constructor is not declared noexcept.
boost::intrusive::slist<Isr>
    IsrList[kLogicalInterruptCount]; // NOLINT(bugprone-throwing-static-initialization)
Spinlock IsrListLock[kLogicalInterruptCount];

// This processor's redistributor, found by matching the affinity its GICR_TYPER reports against
// MPIDR_EL1 rather than by indexing the region with a processor number. Which frame belongs to
// which processor is the hardware's to say, and a board that orders them differently from the
// devicetree is a board this would otherwise program the wrong frame of -- silently, since every
// frame answers.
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

// The level each interrupt is serviced at, remembered when it was given its priority. Acknowledging
// raises the GIC's own running priority, which is what keeps other interrupts out; this is what
// keeps the *kernel* out of anything that runs below the level -- a lock taken at dispatch level by
// an interrupt handler has to be seen as such, or the handler can take one the interrupted code was
// already holding.
Irql InterruptLevel[kLogicalInterruptCount];

// The board's message interrupt controller, installed by whichever of the two initialized. Null on
// a board that has neither, where asking for a message interrupt fails and everything wired
// continues to work.
const MessageInterruptController *MessageController;
} // namespace

void installMessageInterruptController(const MessageInterruptController &controller) {
  MessageController = &controller;
}

bool allocateMessageInterrupt(uint32_t requester, unsigned &line) {
  return MessageController && MessageController->allocate(requester, line);
}

void releaseMessageInterrupt(uint32_t requester, unsigned line) {
  if (MessageController) {
    MessageController->release(requester, line);
  }
}

bool messageInterruptTarget(uint32_t requester, unsigned line, uint64_t &address, uint32_t &data) {
  return MessageController && MessageController->target(requester, line, address, data);
}

// The per-processor half of the controller, which is system registers and nothing else -- no
// addresses, nothing mapped, no devicetree read yet. It has to happen before the first lock in the
// boot path: ICC_PMR_EL1 resets to zero, and zero is the mask that admits nothing, so it reads back
// as the highest protection level and every attempt to raise to a real one looks like an attempt to
// lower. The first allocation in archPrepareKernelAddressSpace is what finds that out.
//
// Setting SRE is not reversible and needs an isb before the registers it enables are touched.
void initializeInterruptProtection() {
  uint64_t sre;
  asm volatile("mrs %0, s3_0_c12_c12_5" : "=r"(sre));
  asm volatile("msr s3_0_c12_c12_5, %0\n"
               "isb" ::"r"(sre | 1));

  // No preemption grouping: every priority bit is significant, so the whole Irql range maps onto
  // the mask rather than the top of it.
  asm volatile("msr s3_0_c12_c12_3, xzr" ::: "memory");

  setIrql(Irql::kNormal);
}

void initializeInterruptController(physaddr_t distributor, physaddr_t redistributor) {
  Distributor = static_cast<volatile uint8_t *>(deviceAddress(distributor));
  RedistributorBase = static_cast<volatile uint8_t *>(deviceAddress(redistributor));

  // Affinity routing first and on its own: the architecture leaves the effect of the enables
  // undefined while it is being turned on, and a route written before it is set goes nowhere.
  writeRegister(Distributor, kDistributorControl, kDistributorControlAffinityRouting);

  // Mask every shared interrupt and give it a priority, rather than trusting what reset left. The
  // count comes from the distributor: ITLinesNumber is the number of 32-interrupt blocks, less one.
  auto lines = (readRegister(Distributor, kDistributorType) & 0x1f) + 1;
  for (unsigned block = 1; block < lines; ++block) {
    writeRegister(Distributor, kDistributorClearEnable + block * size_t{4}, 0xffffffff);

    // Group 1, which is the only group delivered as an IRQ.
    writeRegister(Distributor, kDistributorGroup + block * size_t{4}, 0xffffffff);
  }

  writeRegister(Distributor, kDistributorControl,
                kDistributorControlAffinityRouting | kDistributorControlEnableGroup1);

  initializeProcessorInterrupts();

  DbgPrintf("GICv3 at %lx and %lx, %u interrupt lines", distributor, redistributor, lines * 32);
}

// What every processor does for itself. The distributor above is programmed once and is shared;
// everything here is a register file or a system register that belongs to one processor, so a
// secondary has to do all of it again and none of it for anyone else.
void initializeProcessorInterrupts() {
  auto redistributor = thisRedistributor();

  // Wake this processor's redistributor and wait for it to say its children are awake. Until that
  // happens nothing it forwards arrives.
  auto wake = readRegister(redistributor, kRedistributorWake) & ~kWakeProcessorSleep;
  writeRegister(redistributor, kRedistributorWake, wake);
  while (readRegister(redistributor, kRedistributorWake) & kWakeChildrenAsleep) {
    cpuRelax();
  }

  // The software generated and private interrupts, which live in the redistributor rather than in
  // the distributor. All group 1, all masked until something asks for one.
  writeRegister(redistributor, kRedistributorClearEnable, 0xffffffff);
  writeRegister(redistributor, kRedistributorGroup, 0xffffffff);

  // Group 1 delivery on. The system register interface and the priority mask are already up --
  // initializeInterruptProtection did them, long before this.
  asm volatile("msr s3_0_c12_c12_7, %0\n"
               "isb" ::"r"(1UL));

  // Interrupts on. PSTATE.I is the master switch and stays clear from here on: what decides whether
  // an interrupt is delivered is the priority mask, which is what Irql sets, and a second switch
  // that also has to be open would be a second thing to get wrong. The paths that genuinely need
  // everything off -- the tail of a panic, and the wait in the idle loop -- set it themselves.
  //
  // QEMU starts a processor with the whole of DAIF masked, so without this nothing is ever
  // delivered no matter what the controller and the mask say.
  asm volatile("msr daifclr, #2" ::: "memory");
}

void enableInterrupt(unsigned interrupt, Irql irql) {
  if (interrupt >= kLogicalInterruptCount) {
    throw InvalidParameterException();
  }

  auto priority = priorityForIrql(irql);
  InterruptLevel[interrupt] = irql;

  // The list is walked with the handler still on it -- dispatchInterrupt calls the handler inside
  // the region -- so the lock's level is the level the handler runs at, and not the other way
  // round. Built here rather than at startup because that is where the level becomes known; the
  // x86-64 port can do it up front only because its vectors and its levels are one numbering.
  //
  // Safe to rebuild: nothing can be holding it, because the interrupt it belongs to has never been
  // delivered.
  new (&IsrListLock[interrupt]) Spinlock(irql);

  // LPIs are enabled in their property table. There is no distributor enable bit for an
  // individual message line, and the driver's acknowledgement consequently needs no unmask.
  if (interrupt >= kMessageInterruptBase) {
    return;
  }

  if (interrupt < kSharedInterruptBase) {
    // Private to this processor, so it is this processor's redistributor that owns it -- and every
    // other processor has to ask for the same interrupt itself.
    auto redistributor = thisRedistributor();
    writePriority(redistributor, kRedistributorPriority, interrupt, priority);
    writeRegister(redistributor, kRedistributorSetEnable, 1u << interrupt);
    return;
  }

  // Shared, so it needs somewhere to go as well as a priority. Routed to this processor by its
  // affinity, which is what MPIDR_EL1 holds -- the low 32 bits are affinity 0 through 2 and bits
  // 32 to 39 are affinity 3, which is where GICD_IROUTER wants it.
  auto affinity = readAffinity();
  auto route = (affinity & 0x00ffffff) | ((affinity >> 32) & 0xff) << 32;

  *reinterpret_cast<volatile uint64_t *>(Distributor + kDistributorRoute + interrupt * size_t{8}) =
      route;
  writePriority(Distributor, kDistributorPriority, interrupt, priority);
  writeRegister(Distributor, kDistributorSetEnable + (interrupt / 32) * size_t{4},
                1u << (interrupt % 32));
}

// ICC_SGI1R_EL1 names its target by the top three affinity levels and a bitmap of the sixteen
// processors sharing the lowest one, with the interrupt number in bits 27:24. So one write reaches
// one processor here, and would reach up to sixteen on a machine whose affinity 0 is a core number
// within a cluster -- which is what the virt board's is.
void sendInterrupt(uint64_t affinity, unsigned interrupt) {
  uint64_t value = (static_cast<uint64_t>(interrupt & 0xf) << 24) |
                   (((affinity >> 8) & 0xff) << 16) | (((affinity >> 16) & 0xff) << 32) |
                   (((affinity >> 32) & 0xff) << 48) | (1UL << (affinity & 0xf));

  asm volatile("msr s3_0_c12_c11_5, %0\n"
               "isb" ::"r"(value)
               : "memory");
}

void sendSelfInterrupt(unsigned interrupt) { sendInterrupt(readAffinity(), interrupt); }

// Two bits per interrupt, of which only the upper one means anything: set for edge triggered, clear
// for level. Polarity is not the GIC's to know -- the distributor sees whatever the board wired
// into it -- so a description that says active low is recorded by the device table and does nothing
// here.
//
// Only shared interrupts are configured here. The first sixteen are software generated and have no
// trigger to set, and a private interrupt belongs to a processor rather than to a device -- nothing
// a driver can be handed is one.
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

// Raises a shared interrupt from software, which is the only way to deliver one on a board where
// nothing is wired to that line. For the self test in kernel/object/interrupt_test.cpp and for
// nothing else.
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

  // Outside the lock, which is held at the level the handler runs at: freeing memory there would
  // put the heap's lock underneath a device interrupt's.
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

// Acknowledging an interrupt raises the running priority to that interrupt's own, which is what
// keeps anything of equal or lower importance out until the end-of-interrupt below drops it again.
// So the protection level is not something this has to raise for itself -- the hardware has already
// done it, and this only has to tell the rest of the kernel what happened.
uint64_t dispatchInterrupt(TrapFrame *frame) {
  uint64_t reschedule = 0;

  for (;;) {
    uint64_t acknowledged;
    asm volatile("mrs %0, s3_0_c12_c12_0" : "=r"(acknowledged));

    auto hardwareInterrupt = static_cast<unsigned>(acknowledged & 0xffffff);
    if (hardwareInterrupt == kSpuriousInterrupt) {
      return reschedule;
    }

    auto interrupt = hardwareInterrupt;
    if ((hardwareInterrupt >= kLpiBase) &&
        (hardwareInterrupt < kLpiBase + kMessageInterruptCount)) {
      interrupt = kMessageInterruptBase + hardwareInterrupt - kLpiBase;
    }

    // The scheduler's own interrupt has no handler and cannot have one: what it asks for is a
    // change of stack, which happens on the way out of the vector rather than in a function called
    // from inside it.
    if (interrupt == kSchedulerInterrupt) {
      // Raised for the switch itself, not for a handler: Thread::selectThread takes the scheduler's
      // lock, which is a dispatch level lock, and nothing may ask for the scheduler again until it
      // is done. exceptionReturn puts the level back from whichever thread's frame it ends up on.
      reschedule = 1;
      setIrql(Irql::kDispatch);
      asm volatile("msr s3_0_c12_c12_1, %0" ::"r"(acknowledged) : "memory");
      continue;
    }

    if (interrupt < kLogicalInterruptCount) {
      // The lock is what raises to the level this interrupt is serviced at, and the handler runs
      // inside it -- so a handler cannot take a lock the code it interrupted was already holding at
      // a lower level.
      Spinlock::Region lock(IsrListLock[interrupt], Spinlock::Access::kShared);

      bool handled = false;
      for (auto itr = IsrList[interrupt].cbegin(); itr != IsrList[interrupt].cend(); ++itr) {
        if (itr->isr(itr->context)) {
          handled = true;
          break;
        }
      }

      if (!handled) {
        DbgPrintf("IRQ %u unhandled", interrupt);
      }
    } else {
      DbgPrintf("IRQ %u out of range", interrupt);
    }

    // Deactivate, which drops the running priority back and lets the next one through. Written even
    // for an interrupt with no handler: leaving it active masks everything at or below its priority
    // for good.
    asm volatile("msr s3_0_c12_c12_1, %0" ::"r"(acknowledged) : "memory");
  }
}
} // namespace desktop::kernel
