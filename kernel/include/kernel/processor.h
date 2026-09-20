/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <atomic>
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

  // Where a device's interrupt is serviced. Above dispatch, so that a handler cannot be interrupted
  // by the deferred work it queues, and below everything the kernel reserves for itself.
  //
  // Three because x86-64 has no choice: its protection level is the task priority register's upper
  // nibble, and device vectors begin at 0x30, so the first of them raises to three whatever anyone
  // would prefer. The later ones raise higher -- a device given vector 0x51 is serviced at five --
  // so this is the level a device interrupt is at least at rather than the one it is at. Which
  // device lands where follows from its line number and means nothing about its priority. aarch64
  // is free to use any level and uses this one, so that a driver is serviced at the same level on
  // both.
  kDevice = 3,
  kSync = 0xc,
  kTimer = 0xd,
  kIpi = 0xe,
  kHigh = 0xf
};

typedef bool (*IsrFunction)(void *context);

uint64_t getMonotonicTicks();
uint64_t getRealtimeClock();
void installInterruptHandler(int irq, IsrFunction isr, void *context);

// Takes a registration back off a line, named the way it was made. Nothing is left pointing into
// whatever the handler belonged to, which is what lets an interrupt a process owned outlive that
// process safely.
void removeInterruptHandler(int irq, IsrFunction isr, void *context);

// Programs how a line is signalled and enables it at the controller.
//
// `level` and `activeLow` are the two the firmware descriptions carry, and are what the device
// table's kInterruptLevel and kInterruptActiveLow say. `irql` is the protection level the handler
// runs at; x86-64 ignores it, because its levels and its vectors are one numbering and a device
// vector fixes the level at kDevice.
void configureInterrupt(int irq, bool level, bool activeLow, Irql irql);

// Stops and restarts delivery of one line without disturbing anything else about it.
//
// This is what makes a user mode driver possible. The handler masks before it returns, because the
// end-of-interrupt written on the way out of the vector would otherwise let a level triggered
// device that nobody has quieted yet raise the line again immediately, forever. Unmasking is the
// driver saying it has dealt with the device.
void maskInterrupt(int irq);
void unmaskInterrupt(int irq);

// How many lines this machine's controller has, which bounds every irq above.
unsigned interruptLineCount();

// How many of those are wired: lines a device holds up, numbered the way the firmware description
// numbers them, with a redirection entry to program and a mask to lift. The lines past this one are
// the message vectors allocateMessageInterrupt hands out, and are nobody's to name -- which is why
// a wired line is claimed by number and a message line is not.
unsigned wiredInterruptLineCount();

// Takes one of the lines nothing is wired to, for a device that raises its interrupt by writing a
// message rather than by holding a wire up, and says what it has to write and where.
//
// `requester` is the PCI requester ID that accompanies a device's message write. x86 does not need
// it; an aarch64 ITS uses it to select the device table and ITT that translate the message.
bool allocateMessageInterrupt(uint32_t requester, unsigned &line);
void releaseMessageInterrupt(uint32_t requester, unsigned line);
bool messageInterruptTarget(uint32_t requester, unsigned line, uint64_t &address, uint32_t &data);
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

// Pushes out stores the processor is allowed to be holding. A write-combining mapping -- which is
// what a scanout is -- lets a store sit in a buffer until something forces it, so without this the
// tail of what was drawn stays invisible for as long as nothing else happens to flush it. SFENCE,
// DSB SY.
void completeWrites();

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

// A value from the processor's own random number generator. False when it has none, or it did not
// deliver after a few attempts. RDSEED then RDRAND, RNDR.
bool processorRandom(uint64_t &value);

// Load the register user mode reads its thread local storage through. IA32_FS_BASE, TPIDR_EL0.
// Named for the register rather than the concept, because Thread::setThreadPointer is the caller.
void writeThreadPointer(void *address);

// Interrupt another processor to make it run its deferred procedure calls. The counterpart of
// invokeScheduler(), and named here for the same reason.
void invokeDpc(int number);

// Everything panic() knows how to say about a trap frame. The register names are the
// architecture's, so the printing is too.
void dumpTrapFrame(const TrapFrame *frame);

// Claimed before touching the panic display. Other panicking CPUs and recursive faults halt.
extern std::atomic<bool> PanicInProgress;
} // namespace desktop::kernel
