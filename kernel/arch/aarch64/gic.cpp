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
#include <kernel/lock.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>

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
constexpr size_t kDistributorRoute = 0x6000;

// Affinity routing has to be enabled before a route can be written, and the enable bits do nothing
// until it is. Group 1 is the only group this kernel uses: with security disabled -- which is what
// a virt board without EL3 gives -- group 0 would be delivered as FIQ, and nothing wants that.
constexpr uint32_t kDistributorControlAffinityRouting = 1 << 4;
constexpr uint32_t kDistributorControlEnableGroup1 = 1 << 1;

// Redistributor. Each processor's frame is two 64 KB pages: the first carries the wake protocol,
// the second the registers for that processor's private interrupts.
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
volatile uint8_t *Redistributor;

uint32_t readRegister(volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<volatile uint32_t *>(base + offset);
}

void writeRegister(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

// Priority is a byte per interrupt rather than a bit, so the register file is addressed by
// interrupt number directly.
void writePriority(volatile uint8_t *base, size_t offset, unsigned interrupt, uint8_t priority) {
  base[offset + interrupt] = priority;
}

boost::intrusive::slist<Interrupt> IsrList[kInterruptCount];
Spinlock IsrListLock[kInterruptCount];

// The level each interrupt is serviced at, remembered when it was given its priority. Acknowledging
// raises the GIC's own running priority, which is what keeps other interrupts out; this is what
// keeps the *kernel* out of anything that runs below the level -- a lock taken at dispatch level by
// an interrupt handler has to be seen as such, or the handler can take one the interrupted code was
// already holding.
Irql InterruptLevel[kInterruptCount];
} // namespace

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
  Redistributor = static_cast<volatile uint8_t *>(deviceAddress(redistributor));

  // Affinity routing first and on its own: the architecture leaves the effect of the enables
  // undefined while it is being turned on, and a route written before it is set goes nowhere.
  writeRegister(Distributor, kDistributorControl, kDistributorControlAffinityRouting);

  // Mask every shared interrupt and give it a priority, rather than trusting what reset left. The
  // count comes from the distributor: ITLinesNumber is the number of 32-interrupt blocks, less one.
  auto lines = (readRegister(Distributor, kDistributorType) & 0x1f) + 1;
  for (unsigned block = 1; block < lines; ++block) {
    writeRegister(Distributor, kDistributorClearEnable + block * 4, 0xffffffff);

    // Group 1, which is the only group delivered as an IRQ.
    writeRegister(Distributor, kDistributorGroup + block * 4, 0xffffffff);
  }

  writeRegister(Distributor, kDistributorControl,
                kDistributorControlAffinityRouting | kDistributorControlEnableGroup1);

  // Wake this processor's redistributor and wait for it to say its children are awake. Until that
  // happens nothing it forwards arrives.
  auto wake = readRegister(Redistributor, kRedistributorWake) & ~kWakeProcessorSleep;
  writeRegister(Redistributor, kRedistributorWake, wake);
  while (readRegister(Redistributor, kRedistributorWake) & kWakeChildrenAsleep) {
    cpuRelax();
  }

  // The software generated and private interrupts, which live in the redistributor rather than in
  // the distributor. All group 1, all masked until something asks for one.
  writeRegister(Redistributor, kRedistributorClearEnable, 0xffffffff);
  writeRegister(Redistributor, kRedistributorGroup, 0xffffffff);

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

  DbgPrintf("GICv3 at %p and %p, %u interrupt lines", distributor, redistributor, lines * 32);
}

void enableInterrupt(unsigned interrupt, Irql irql) {
  if (interrupt >= kInterruptCount) {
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

  if (interrupt < kSharedInterruptBase) {
    // Private to this processor, so it is the redistributor that owns it.
    writePriority(Redistributor, kRedistributorPriority, interrupt, priority);
    writeRegister(Redistributor, kRedistributorSetEnable, 1u << interrupt);
    return;
  }

  // Shared, so it needs somewhere to go as well as a priority. Routed to this processor by its
  // affinity, which is what MPIDR_EL1 holds -- the low 32 bits are affinity 0 through 2 and bits
  // 32 to 39 are affinity 3, which is where GICD_IROUTER wants it.
  uint64_t mpidr;
  asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
  auto route = (mpidr & 0x00ffffff) | ((mpidr >> 32) & 0xff) << 32;

  *reinterpret_cast<volatile uint64_t *>(Distributor + kDistributorRoute + interrupt * 8) = route;
  writePriority(Distributor, kDistributorPriority, interrupt, priority);
  writeRegister(Distributor, kDistributorSetEnable + (interrupt / 32) * 4, 1u << (interrupt % 32));
}

void sendSelfInterrupt(unsigned interrupt) {
  uint64_t mpidr;
  asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));

  // ICC_SGI1R_EL1 names its targets by affinity and a bitmap of the sixteen processors sharing the
  // lowest level of it, with the interrupt number in bits 27:24.
  //
  // Not the interrupt routing mode bit at 40, which is the obvious way to say "everyone" and means
  // every processor *except* this one -- so using it to interrupt yourself sends the interrupt
  // nowhere at all, silently.
  uint64_t value = (static_cast<uint64_t>(interrupt & 0xf) << 24) | (((mpidr >> 8) & 0xff) << 16) |
                   (((mpidr >> 16) & 0xff) << 32) | (((mpidr >> 32) & 0xff) << 48) |
                   (1UL << (mpidr & 0xf));

  asm volatile("msr s3_0_c12_c11_5, %0\n"
               "isb" ::"r"(value)
               : "memory");
}

void installInterruptHandler(int irq, IsrFunction isr, void *context) {
  if ((irq < 0) || (static_cast<unsigned>(irq) >= kInterruptCount) || !isr) {
    throw InvalidParameterException();
  }

  auto interrupt = new Interrupt();
  interrupt->context = context;
  interrupt->isr = isr;

  Lock::Region lock(IsrListLock[irq]);
  IsrList[irq].push_front(*interrupt);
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

    auto interrupt = static_cast<unsigned>(acknowledged & 0xffffff);
    if (interrupt == kSpuriousInterrupt) {
      return reschedule;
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

    if (interrupt < kInterruptCount) {
      // The lock is what raises to the level this interrupt is serviced at, and the handler runs
      // inside it -- so a handler cannot take a lock the code it interrupted was already holding at
      // a lower level.
      Lock::Region lock(IsrListLock[interrupt], Lock::Access::kShared);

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
