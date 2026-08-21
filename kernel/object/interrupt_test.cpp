/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Interrupt object self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/debug.h>
#include <kernel/interrupt.h>
#include <kernel/port.h>
#include <kernel/processor.h>

#ifdef DBG

#ifdef __aarch64__
#include <arch/gic.h>
#else
#include <arch/apic.h>
#endif

namespace desktop::kernel {
namespace {

// A shared interrupt at the top of what the virt board's controller has, which nothing on that
// board is wired to. The self test raises it from software, which is the only way to deliver an
// interrupt on a line no device is attached to.
#ifdef __aarch64__
constexpr unsigned kSpareLine = 95;
#else
// One of the sixteen legacy lines that nothing on a PC target claims: not the timer, not the
// keyboard, not the cascade, and not either of the two the PCI links are routed to.
constexpr unsigned kSpareLine = 5;
#endif

// How long to wait for one to arrive. It travels through the controller, a handler and a deferred
// call, all of which happen on this processor within microseconds; this is long enough that a
// failure means it is not coming rather than that the test was impatient.
#ifdef __aarch64__
constexpr uint64_t kArrivalTimeout = 100000;

// And how long to give one that must not arrive, before saying it did not.
//
// Waited out rather than waited for. Object::wait with a timeout that expires does not give a
// counting object its count back -- see the note in kernel/object/interrupt_test.cpp's comment on
// this constant -- so a test that timed out here would go on to lose the next arrival it was
// waiting for, and blame the interrupt for it.
constexpr uint64_t kSettleTime = 20000;
#endif
} // namespace

// The whole path, on a machine that can raise an interrupt without a device to raise it.
//
// What this proves is the part that cannot be proved from user space and cannot be proved by
// reading the code: that a handler running at kDevice can get a signal out through a deferred call
// without deadlocking against the locks that signal takes, and that the line is masked when the
// driver is told and unmasked when it acknowledges. A wrong answer to the second is a machine that
// livelocks the moment a real device is attached, which is a bad way to find out.
void interruptSelfTest() {
  auto interrupt = Interrupt::create(kSpareLine, 0);

  // Taken again, which has to be refused: two holders would each be masking and unmasking a line
  // the other was in the middle of servicing.
  auto refused = false;
  try {
    Interrupt::create(kSpareLine, 0);
  } catch (const std::exception &) {
    refused = true;
  }

  if (!refused) {
    panic("An interrupt line was handed out twice");
  }

  // Nothing has raised it, so there is nothing to take.
  if (interrupt->wait(0)) {
    panic("An interrupt was signalled before anything raised it");
  }

#ifdef __aarch64__
  setInterruptPending(kSpareLine);

  if (!interrupt->wait(kArrivalTimeout)) {
    panic("An interrupt that was raised never arrived");
  }

  // And the line is masked now, which is what makes it safe to have been told. Raising it again
  // while masked must produce nothing; acknowledging is what lets the next one through.
  setInterruptPending(kSpareLine);
  stall(kSettleTime);
  if (interrupt->wait(0)) {
    panic("A masked interrupt line was delivered anyway");
  }

  interrupt->acknowledge();

  // The one raised while it was masked is still pending in the controller, so unmasking delivers
  // it. That is the behaviour a driver depends on: an arrival during servicing is not lost.
  if (!interrupt->wait(kArrivalTimeout)) {
    panic("An interrupt raised while masked was lost");
  }

  DbgPrintf("The interrupt object masks, defers, signals and acknowledges");
#else
  // Nothing on a PC can raise an interrupt on a line no device is attached to, so what is checked
  // here is the primitive the delivery path is built on: that masking and unmasking reach the
  // controller and that the entry says so afterwards. The line itself is exercised for real in the
  // phase that attaches a device to one.
  constexpr uint32_t kMasked = 1u << 16;

  if (readIoApicIrq(kSpareLine) & kMasked) {
    panic("A line was masked as soon as it was configured");
  }

  maskInterrupt(kSpareLine);
  if (!(readIoApicIrq(kSpareLine) & kMasked)) {
    panic("Masking an interrupt line did not reach the controller");
  }

  interrupt->acknowledge();
  if (readIoApicIrq(kSpareLine) & kMasked) {
    panic("Acknowledging an interrupt did not unmask its line");
  }

  DbgPrintf("The interrupt object masks and unmasks its line at the controller");
#endif
}
} // namespace desktop::kernel
#endif
