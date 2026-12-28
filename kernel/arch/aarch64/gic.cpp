/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Generic interrupt controller
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/gic.h>
#include <arch/interrupt_controller.h>
#include <arch/pte.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/spinlock.h>

// GICv3, the counterpart of kernel/arch/x86_64/apic.cpp. The QEMU command line asks for it with
// gic-version=3; its CPU interface is system registers rather than an older GIC's memory.
//
// The distributor and redistributors are memory-mapped inside the Device gigabyte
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

// Routes a wired line to the processor with `affinity`. The low 32 bits of MPIDR_EL1 are affinity
// 0-2 and bits 32-39 are affinity 3, which is the layout GICD_IROUTER expects.
void route(unsigned interrupt, uint64_t affinity) {
  auto route = (affinity & 0x00ffffff) | ((affinity >> 32) & 0xff) << 32;
  *reinterpret_cast<volatile uint64_t *>(Distributor + kDistributorRoute + interrupt * size_t{8}) =
      route;
}

// ICC_PMR_EL1, at the priority of what `level` keeps out. The barriers are because a raised mask
// must keep a pending interrupt out before the next instruction and a lowered one let it in, and
// neither is guaranteed without them.
void writePriorityMask(Irql level) {
  asm volatile("msr s3_0_c4_c6_0, %0\n"
               "dsb sy\n"
               "isb" ::"r"(static_cast<uint64_t>(priorityForIrql(level)))
               : "memory");
}

// The distributor above is shared and programmed once; everything here belongs to one processor, so
// each repeats it for itself.
void initializeProcessor() {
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

  // The CPU interface as system registers. Setting SRE cannot be undone, and needs an isb before
  // the registers it enables are used.
  uint64_t sre;
  asm volatile("mrs %0, s3_0_c12_c12_5" : "=r"(sre));
  asm volatile("msr s3_0_c12_c12_5, %0\n"
               "isb" ::"r"(sre | 1));

  // No preemption grouping: every priority bit is significant, so the whole Irql range maps onto
  // the mask. The mask resets to zero, which keeps everything out.
  asm volatile("msr s3_0_c12_c12_3, xzr" ::: "memory");
  writePriorityMask(Irql::kNormal);

  // Enable group 1 delivery.
  asm volatile("msr s3_0_c12_c12_7, %0\n"
               "isb" ::"r"(1UL));
}

// Has the priority mask keep out what `level` does, which is nothing at kNormal. interruptsHeld is
// the level the mask is at.
void maskLevel(Irql level) {
  auto &held = currentPcb()->interruptsHeld;
  if (held != static_cast<uint8_t>(level)) {
    held = static_cast<uint8_t>(level);
    writePriorityMask(level);
  }
}

// What outranks the level can still be taken straight away.
bool hold(TrapFrame &, Irql level, bool) {
  maskLevel(level);
  return true;
}

void release(Irql level, uint64_t &) {
  maskLevel((level >= Irql::kDevice) ? level : Irql::kNormal);
}

void mask(unsigned interrupt) {
  if (interrupt < kSharedInterruptBase) {
    writeRegister(thisRedistributor(), kRedistributorClearEnable, 1u << interrupt);
    return;
  }

  writeRegister(Distributor, kDistributorClearEnable + (interrupt / 32) * size_t{4},
                1u << (interrupt % 32));
}

void unmask(unsigned interrupt) {
  if (interrupt < kSharedInterruptBase) {
    writeRegister(thisRedistributor(), kRedistributorSetEnable, 1u << interrupt);
    return;
  }

  writeRegister(Distributor, kDistributorSetEnable + (interrupt / 32) * size_t{4},
                1u << (interrupt % 32));
}

void enable(unsigned interrupt, Irql irql) {
  auto priority = priorityForIrql(irql);
  if (interrupt < kSharedInterruptBase) {
    // Private to this processor, so this processor's redistributor owns it; other processors must
    // enable the same interrupt themselves.
    writePriority(thisRedistributor(), kRedistributorPriority, interrupt, priority);
  } else {
    // Shared, so it needs a route as well as a priority: to this processor, until a message
    // interrupt is given a processor of its own.
    route(interrupt, readAffinity());
    writePriority(Distributor, kDistributorPriority, interrupt, priority);
  }

  unmask(interrupt);
}

// Two bits per interrupt, of which only the upper one matters: set for edge-triggered, clear for
// level.
void configure(unsigned interrupt, bool level) {
  auto shift = (interrupt % 16) * 2;
  auto offset = kDistributorConfig + (interrupt / 16) * size_t{4};

  Spinlock::Region lock(ConfigurationLock);
  auto value = readRegister(Distributor, offset) & ~(uint32_t{3} << shift);
  writeRegister(Distributor, offset, value | (level ? 0u : (uint32_t{2} << shift)));
}

void setPending(unsigned interrupt) {
  writeRegister(Distributor, kDistributorSetPending + (interrupt / 32) * size_t{4},
                1u << (interrupt % 32));
}

// ICC_SGI1R_EL1 targets by the top three affinity levels plus a bitmap of the sixteen processors
// sharing the lowest level, with the interrupt number in bits 27:24. So one write reaches one
// processor here, but could reach up to sixteen where affinity 0 is a core within a cluster, as on
// the virt board.
void writeSoftwareInterrupt(uint64_t value) {
  asm volatile("msr s3_0_c12_c11_5, %0\n"
               "isb" ::"r"(value)
               : "memory");
}

void send(uint64_t affinity, unsigned interrupt) {
  writeSoftwareInterrupt((static_cast<uint64_t>(interrupt & 0xf) << 24) |
                         (((affinity >> 8) & 0xff) << 16) | (((affinity >> 16) & 0xff) << 32) |
                         (((affinity >> 32) & 0xff) << 48) | (1UL << (affinity & 0xf)));
}

// The routing mode bit targets every processor except this one, so using it to interrupt oneself
// silently goes nowhere.
void sendOthers(unsigned interrupt) {
  writeSoftwareInterrupt((1UL << 40) | (static_cast<uint64_t>(interrupt) << 24));
}

// Acknowledging raises the running priority to the interrupt's own, and ending it drops it again.
//
// Every interrupt is in group 1, which arrives as an IRQ.
unsigned acknowledge(bool fast, uint64_t &token) {
  if (fast) {
    panic("The interrupt controller raised a fast interrupt");
  }

  asm volatile("mrs %0, s3_0_c12_c12_0" : "=r"(token));

  auto interrupt = static_cast<unsigned>(token & 0xffffff);
  if (interrupt == kSpuriousInterrupt) {
    return kNoInterrupt;
  }

  return (interrupt >= kLpiBase) ? wiredInterruptLineCount() + (interrupt - kLpiBase) : interrupt;
}

void end(uint64_t token) { asm volatile("msr s3_0_c12_c12_1, %0" ::"r"(token) : "memory"); }

constexpr InterruptController Controller = {
    .initializeProcessor = initializeProcessor,
    .enable = enable,
    .configure = configure,
    .mask = mask,
    .unmask = unmask,
    .route = route,
    .setPending = setPending,
    .send = send,
    .sendOthers = sendOthers,
    .hold = hold,
    .release = release,
    .acknowledge = acknowledge,
    .end = end,
};
} // namespace

void initializeGic(physaddr_t distributor, physaddr_t redistributor) {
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

  // Interrupt IDs from 1020 up mean something else (kSpuriousInterrupt).
  installInterruptController(Controller, std::min(lines * 32, 1020u));
  initializeProcessorInterrupts();

  DbgPrintf("GICv3 at %lx and %lx, %u interrupt lines", distributor, redistributor,
            wiredInterruptLineCount());
}
} // namespace desktop::kernel
