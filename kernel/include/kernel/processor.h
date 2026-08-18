/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
// The interrupt protection level. The kernel's own abstraction, not the architecture's, even
// though the values are the x86 task priority classes the local APIC compares against: every
// portable subsystem names these, and a port supplies its own encoding rather than its own enum.
enum class Irql : uint64_t {
  kNormal = 0,
  kDispatch = 2,
  kSync = 0xc,
  kTimer = 0xd,
  kIpi = 0xe,
  kHigh = 0xf
};

typedef bool (*IsrFunction)(void *context);

uint64_t getMonotonicTicks();
uint64_t getRealtimeClock();
void installInterruptHandler(int irq, IsrFunction isr, void *context);
void panic(const char *message, TrapFrame *frame = nullptr) NoReturn;
uint_fast32_t processorCount();
void sleep(uint64_t minTime, uint64_t maxTime = 0);
void stall(uint64_t microseconds);

// What the portable kernel needs the processor itself to do, supplied by kernel/arch/<arch>/. These
// are here rather than in an <arch/...> header for the reason invokeScheduler() is: a subsystem
// that has to interrupt a processor or spin waiting for one is naming a processor service, not an
// interrupt controller, and reaching for <arch/apic.h> to say so is what put x86 instructions in
// files that have nothing else architecture specific in them.
//
// Every one of these is a handful of instructions, and the cross-translation-unit call costs
// nothing an inline function would have saved: the kernel is one ThinLTO unit.

// The spin-loop hint. PAUSE, YIELD.
void cpuRelax();

// The interrupt protection level as the processor holds it, which is what makes Irql an encoding a
// port supplies rather than a number the kernel keeps for itself. CR8, ICC_PMR_EL1.
Irql getIrql();
void setIrql(Irql irql);

// Stop this processor with interrupts disabled, and wait with them enabled, respectively. The tail
// of panic() and the body of the idle thread.
void haltForever() NoReturn;
void idleForever() NoReturn;

// Stop every other processor. Called once, from panic(), and it must not wait for them: they may be
// the reason there is a panic.
void stopOtherProcessors();

// Load the register user mode reads its thread local storage through. IA32_FS_BASE, TPIDR_EL0.
// Named for the register rather than the concept, because Thread::setThreadPointer is the caller.
void writeThreadPointer(void *address);

// Interrupt another processor to make it run its deferred procedure calls. The counterpart of
// invokeScheduler(), and named here for the same reason.
void invokeDpc(int number);

// Everything panic() knows how to say about a trap frame. The register names are the
// architecture's, so the printing is too.
void dumpTrapFrame(const TrapFrame *frame);

// Set by the first processor into panic(), and tested by the fault handlers so that a fault raised
// while the panic is printing does not start a second one.
extern volatile bool PanicInProgress;
} // namespace desktop::kernel
