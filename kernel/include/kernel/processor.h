/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <atomic>
#include <base/system/timer.h>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>

namespace desktop::kernel {
// The interrupt protection level. A kernel abstraction rather than an architectural one, although
// the values are the x86 task priority classes the local APIC compares against: portable code uses
// these names, and each port supplies its own encoding.
enum class Irql : uint64_t {
  kNormal = 0,
  kDispatch = 2,

  // Level at which device interrupts are serviced: above dispatch, so a handler cannot be
  // interrupted by the deferred work it queues, and below the levels the kernel reserves.
  //
  // Three because x86-64 has no choice: its level is the TPR's upper nibble and device vectors
  // start at 0x30, so the first one raises to three. Later vectors raise higher (vector 0x51 is
  // serviced at five), so this is the minimum level for a device interrupt, and which level a
  // device gets follows from its line number, not its priority. aarch64 could use any level and
  // uses this one, so drivers run at the same level on both.
  kDevice = 3,
  kSync = 0xc,
  kTimer = 0xd,
  kIpi = 0xe,
  kHigh = 0xf
};

typedef bool (*IsrFunction)(void *context);

uint64_t getMonotonicTicks();
uint64_t getRealtimeClock();

// Makes getRealtimeClock read `microseconds` since the epoch now and advance from there. Timers run
// on the monotonic clock, so none fires earlier or later because of it.
void setRealtimeClock(uint64_t microseconds);
void installInterruptHandler(int irq, IsrFunction isr, void *context);

// Removes a handler registration, identified as it was added. Nothing is left pointing at the
// handler's owner, so an interrupt a process owned can safely outlive the process.
void removeInterruptHandler(int irq, IsrFunction isr, void *context);

// Configures how a line is signalled and enables it at the controller.
//
// `level` and `activeLow` come from the firmware description (the device table's kInterruptLevel
// and kInterruptActiveLow). `irql` is the level the handler runs at; x86-64 ignores it because
// vectors and levels share one numbering and a device vector fixes the level at kDevice.
void configureInterrupt(int irq, bool level, bool activeLow, Irql irql);

// Stops and restarts delivery of one line without changing anything else about it.
//
// This makes user-mode drivers possible. The handler masks the line before returning, because the
// end-of-interrupt written on the way out of the vector would otherwise let a level-triggered
// device that has not been quieted raise it again immediately, forever. Unmasking means the driver
// has handled the device.
void maskInterrupt(int irq);
void unmaskInterrupt(int irq);

// Number of lines on this machine's controller, bounding every irq above.
unsigned interruptLineCount();

// Number of wired lines: lines driven by devices, numbered as the firmware numbers them, each with
// a redirection entry and mask. Lines beyond these are message vectors handed out by
// allocateMessageInterrupt, which is why wired lines are claimed by number and message lines are
// not.
unsigned wiredInterruptLineCount();

// Allocates an unwired line for a device that signals by writing a message, and reports what to
// write and where.
//
// `requester` is the PCI requester ID sent with the device's message write. x86 does not need it;
// an aarch64 ITS uses it to select the device table and ITT that translate the message.
//
// messageInterruptTarget delivers the line to `processor`, a kernel processor number, and may be
// called again to move it. On a GIC it is called after the line is enabled.
bool allocateMessageInterrupt(uint32_t requester, unsigned &line);
void releaseMessageInterrupt(uint32_t requester, unsigned line);
bool messageInterruptTarget(uint32_t requester, unsigned line, unsigned processor,
                            uint64_t &address, uint32_t &data);
// What a panic was, for the record a machine keeps across a reset (machineRecordPanic in
// <kernel/power.h>). The values are the record's, so they stay as they are.
enum class PanicKind : uint8_t {
  kOther = 1,
  kSoftLockup = 2,
  kHardLockup = 3,
  kMachineCheck = 4,
};

// Stops the other processors, reports `message` and, where there is one, the frame of the code that
// was interrupted, records the panic for the next boot and restarts the machine (finishPanic).
// `processor` is the one the panic is about, such as a processor a lockup found stuck, or -1 for
// the one panicking.
void panic(const char *message, TrapFrame *frame = nullptr, PanicKind kind = PanicKind::kOther,
           int processor = -1) NoReturn;
uint_fast32_t processorCount();
// Waits `duration` microseconds, and at most `slack` more; kDefaultSlack asks for the calling
// thread's default (defaultSlack in <kernel/timer.h>).
void sleep(uint64_t duration, uint64_t slack = kDefaultSlack);
void stall(uint64_t microseconds);

// Processor services the portable kernel needs, implemented in kernel/arch/<arch>/. Declared here
// rather than in an <arch/...> header, like invokeScheduler(): interrupting or waiting for a
// processor is a processor service, not an interrupt controller one, and including <arch/apic.h>
// for it put x86 instructions into otherwise portable files.
//
// Each is a few instructions, and the kernel is one ThinLTO unit, so the calls cost nothing over
// inline functions.

// Spin-loop hint: PAUSE, YIELD.
void cpuRelax();

// Drains buffered stores. A write-combining mapping (such as a scanout) can hold stores in a buffer
// until something forces them out, so without this the end of a drawing may stay invisible. SFENCE,
// DSB SY.
void completeWrites();

// The processor's current protection level (ProcessorControlBlock::irql). Read in one step that a
// migration cannot divide.
Irql getIrql();

// Sets the processor's protection level, returning the one it replaces. The hardware's own mask
// matters only at kDevice and above, since below that only the dispatch-level interrupts remain,
// and those are held in software (deferDispatch): x86-64 writes CR8 for a level up there, and
// aarch64 has the interrupt controller mask once something arrives that the level keeps out.
// Dropping below kDispatch sends this processor what was deferred. One step that no interrupt or
// migration divides. See kernel/interrupt-levels.md.
Irql swapIrql(Irql irql);

// Bits of ProcessorControlBlock::deferredDispatch: the dispatch-level interrupts a processor holds.
constexpr uint8_t kDeferredDpc = 1;
constexpr uint8_t kDeferredScheduler = 2;

// Holds this processor's dispatch-level interrupt `bit` until its level drops below kDispatch. Only
// at kDispatch or above, where the processor cannot change under the caller.
void deferDispatch(uint8_t bit);

// Sends this processor the dispatch-level interrupts it holds, as interrupts to itself, which it
// takes once its interrupts are enabled. Below kDispatch.
void deliverDeferredDispatch();

// Halt this processor with interrupts disabled, or wait with them enabled. Used by the end of
// panic() and the idle thread respectively.
void haltForever() NoReturn;
void idleForever() NoReturn;

// Ends a panic whose report is recorded: restarts the machine, or halts this processor where the
// command line has panicrestart=0 or the machine cannot restart itself. Called last by panic(), and
// on the PC by the writer of the panic's firmware variables, which runs on a stack of its own (see
// kernel/watchdog.md#restarting-after-a-panic).
void finishPanic() NoReturn;

// Stops every other processor. Called once, from panic(), and waits at most a moment, since they
// may be the cause of the panic. False if one that requestPanicSnapshots asked did not answer, as
// one stalled on a device access that never completes does not.
bool stopOtherProcessors();

// Asks the next panic's stopOtherProcessors to report what each processor in `processors`, a mask
// of processor numbers, was running when it stopped, for a panic whose cause may be running on
// another. x86-64 stops them with an NMI, which arrives whatever they were doing; aarch64's halt
// interrupt does not reach a processor that masked it, so it reports nothing.
void requestPanicSnapshots(uint64_t processors);

// A value from the processor's hardware random number generator. False if there is none or it
// failed after a few attempts. RDSEED then RDRAND, RNDR.
bool processorRandom(uint64_t &value);

// The instruction set extensions user programs may use, as Linux encodes them in AT_HWCAP and
// AT_HWCAP2 for this architecture, which is what C libraries and ports such as OpenSSL read. On
// aarch64 they come from the ID registers, which a program cannot read itself; on x86-64, AT_HWCAP
// is CPUID leaf 1's EDX and AT_HWCAP2 is zero, and programs use CPUID directly.
void processorCapabilities(uint64_t &hwcap, uint64_t &hwcap2);

// Loads the register user mode uses for thread-local storage: IA32_FS_BASE, TPIDR_EL0. Named for
// the register because Thread::setThreadPointer is the caller.
void writeThreadPointer(void *address);

// Interrupts another processor to make it run its DPCs. The counterpart of invokeScheduler().
void invokeDpc(int number);

// Prints a trap frame for panic(). Register names are architecture-specific, so the printing is
// too.
void dumpTrapFrame(const TrapFrame *frame);

// Claimed before touching the panic display. Other panicking CPUs and recursive faults halt.
extern std::atomic<bool> PanicInProgress;
} // namespace desktop::kernel
