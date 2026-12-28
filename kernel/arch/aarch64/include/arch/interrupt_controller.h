/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt controller interface
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>
#include <kernel/processor.h>

// Every board this architecture runs on has an interrupt controller of its own kind. This is what
// the rest of the kernel knows of it: how interrupts are numbered, what a controller's driver
// provides, and the calls that reach whichever one the board has. The handlers and their dispatch,
// in interrupt_controller.cpp, are the same for all of them.
namespace desktop::kernel {
// Interrupt numbers, which mean the same kind of interrupt whatever the controller. The first
// sixteen are software's, which processors raise on each other; the next sixteen are private to
// each processor, where the timers arrive; and from 32 up to wiredInterruptLineCount() are the
// lines devices are wired to. Message interrupts that are not wired lines follow those, so that PCI
// and driver code need not know how the controller numbers them.
constexpr unsigned kSoftwareInterruptCount = 16;
constexpr unsigned kPrivateInterruptBase = 16;
constexpr unsigned kSharedInterruptBase = 32;
constexpr unsigned kMessageInterruptCount = 32;

// The software interrupts the kernel uses: one makes a processor re-examine what it should run, one
// makes it run its DPCs. The counterparts of the x86-64 scheduler and DPC vectors, with priorities
// from the same levels.
constexpr unsigned kSchedulerInterrupt = 0;
constexpr unsigned kDpcInterrupt = 1;

// A processor asking every other processor to run something. At Irql::kIpi, above those two and
// below the timer, as on x86-64.
constexpr unsigned kIpiInterrupt = 2;

// A panic telling every other processor to stop writing to the console.
constexpr unsigned kHaltInterrupt = 3;

// What InterruptController::acknowledge returns when nothing is pending.
constexpr unsigned kNoInterrupt = ~0u;

struct TrapFrame;

// What an interrupt controller's driver provides. The numbers it is given are always ones it can
// raise itself, below wiredInterruptLineCount().
//
// An interrupt arrives as an IRQ or, if `fast`, a FIQ. The processor masks both while it takes
// either, so none of the calls below is interrupted by another.
struct InterruptController {
  // Readies this processor's part of the controller, with no interrupt kept out by its priority.
  // Its interrupts stay masked in the processor.
  void (*initializeProcessor)();

  // Delivers an interrupt to this processor, at the priority `irql` is serviced at.
  void (*enable)(unsigned interrupt, Irql irql);

  // Says whether a wired line signals by its level or by an edge.
  void (*configure)(unsigned interrupt, bool level);

  void (*mask)(unsigned interrupt);
  void (*unmask)(unsigned interrupt);

  // Delivers a wired line to the processor with `affinity`.
  void (*route)(unsigned interrupt, uint64_t affinity);

  // Raises a wired line from software.
  void (*setPending)(unsigned interrupt);

  // Raises a software interrupt on the processor with `affinity`, which may be this one, or on
  // every processor but this one.
  void (*send)(uint64_t affinity, unsigned interrupt);
  void (*sendOthers)(unsigned interrupt);

  // Keeps the interrupts `level` holds out from arriving once `frame` is returned to: by the
  // controller's priority mask, or by masking IRQs or FIQs in the frame's PSTATE on one that has
  // none. Called when an interrupt arrives at a processor whose level is kDevice or above, which
  // until then is only a byte in memory. Returns whether some of what arrived may still be taken.
  // What it did goes in ProcessorControlBlock::interruptsHeld, which is zero for nothing.
  bool (*hold)(TrapFrame &frame, Irql level, bool fast);

  // The level has fallen to `level` while something was held: lets in what it no longer holds out,
  // by the mask or by clearing bits of `daif`, which the caller is about to put in PSTATE. At a
  // level below kDevice nothing stays held.
  void (*release)(Irql level, uint64_t &daif);

  // Takes the next pending interrupt and returns its number, which may be a message interrupt's, or
  // kNoInterrupt. No more at its priority or below arrive until `end` is given the token.
  unsigned (*acknowledge)(bool fast, uint64_t &token);
  void (*end)(uint64_t token);
};

// Makes `controller` the board's, with `lines` interrupts of its own, wired lines and the
// thirty-two below them, and sets up its handler lists. Called once, by the driver, when it has
// readied what the processors share.
void installInterruptController(const InterruptController &controller, unsigned lines);

// What a board's message interrupt controller provides to the rest of the kernel. A board has at
// most one, and the kind does not matter above this struct: a GIC's ITS turns a device's write into
// an LPI, a GICv2m frame turns it into a wired line's interrupt, and either way a driver gets a
// line to handle and an address and value to write.
//
// `target` delivers the line to a processor, given by its affinity. A wired line is routed by the
// interrupt controller, so a GICv2m frame has nothing to do for it; the ITS moves the LPI to that
// processor's collection.
//
// `doorbell` is the page every address `target` gives lies in: the frame's own page, or the ITS's
// translation register's.
struct MessageInterruptController {
  bool (*allocate)(uint32_t requester, unsigned &line);
  void (*release)(uint32_t requester, unsigned line);
  bool (*target)(uint32_t requester, unsigned line, uint64_t affinity, uint64_t &address,
                 uint32_t &data);
  physaddr_t (*doorbell)();
};

void installMessageInterruptController(const MessageInterruptController &controller);

// The page devices write their message interrupts into, or zero on a board without message
// interrupts. A message is a write like any other to an IOMMU in front of the device, so the IOMMU
// maps this page into every translated device's tables at its own address.
physaddr_t messageInterruptDoorbell();

// This processor's part of the controller, after which its interrupts are delivered. Called by the
// boot processor once the controller is installed, and by each processor the kernel starts.
void initializeProcessorInterrupts();

// Unmasks an interrupt with the priority for the level it is serviced at. Handlers are attached
// separately, through installInterruptHandler.
void enableInterrupt(unsigned interrupt, Irql irql);

// Raises a software interrupt on the processor with the given affinity, or on every processor but
// this one.
void sendInterrupt(uint64_t affinity, unsigned interrupt);
void sendInterruptToOthers(unsigned interrupt);

// Raises a wired line from software, the only way to deliver one nothing is wired to. Only for the
// interrupt object's self test.
void setInterruptPending(unsigned interrupt);

// This processor's affinity from MPIDR_EL1: how targets are named above, and where wired lines are
// routed.
inline uint64_t readAffinity() {
  uint64_t mpidr;
  asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
  return mpidr & 0xff00ffffff;
}

// Services every pending interrupt the level lets in, after an IRQ or, if `fast`, a FIQ, and
// returns whether one asked this processor to switch threads. The caller must do the switch, since
// it means returning on a different stack.
uint64_t dispatchInterrupt(TrapFrame *frame, bool fast);

// Lets in what this processor's level, which has fallen to `level`, no longer holds out; see
// InterruptController::release. For swapIrql, when something is held.
void releaseInterrupts(Irql level, uint64_t &daif);

// The IPI handler, in processor.cpp next to the code that raises it.
void runInterprocessorCalls();
} // namespace desktop::kernel
