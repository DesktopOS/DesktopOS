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

// A line nothing on the board is wired to, and how to raise it from software -- which is the only
// way to deliver an interrupt on a line no device is attached to. The GIC has a register that sets
// one pending; on a PC the local controller can be told to send this processor any vector.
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
constexpr uint64_t kArrivalTimeout = 100000;

// And how long to give one that must not arrive, before saying it did not.
//
// Waited out rather than waited for. Object::wait with a timeout that expires does not give a
// counting object its count back -- see the note in kernel/object/interrupt_test.cpp's comment on
// this constant -- so a test that timed out here would go on to lose the next arrival it was
// waiting for, and blame the interrupt for it.
#ifdef __aarch64__
constexpr uint64_t kSettleTime = 20000;
#endif

// Raises a spare line on this processor.
void raise(unsigned line) {
#ifdef __aarch64__
  setInterruptPending(line);
#else
  sendIpi(static_cast<uint8_t>(kIrq0Vector + line));
#endif
}
} // namespace

// The whole path, on a machine that can raise an interrupt without a device to raise it.
//
// What this proves is the part that cannot be proved from user space and cannot be proved by
// reading the code: that a handler running at device level can get a signal out through a deferred
// call without deadlocking against the locks that signal takes, and that the line is masked when
// the driver is told and unmasked when it acknowledges. A wrong answer to either is a machine that
// livelocks or panics the moment a real device is attached, which is a bad way to find out.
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

  raise(kSpareLine);

  if (!interrupt->wait(kArrivalTimeout)) {
    panic("An interrupt that was raised never arrived");
  }

  // And the line is masked now, which is what makes it safe to have been told. Raising it again
  // while masked must produce nothing; acknowledging is what lets the next one through.
#ifdef __aarch64__
  // Raised again while the handler has it masked. Nothing may arrive until it is acknowledged, and
  // then the one that was raised has to arrive rather than be lost.
  //
  // Only where masking means something. A local interrupt sent to this processor is not a line
  // anything holds up, so there is nothing for the mask to stop and nothing to be delivered late.
  raise(kSpareLine);
  stall(kSettleTime);
  if (interrupt->wait(0)) {
    panic("A masked interrupt line was delivered anyway");
  }
#endif

#ifdef __x86_64__
  // That the mask the handler set reached the controller, which is the other half of what a wired
  // line needs and the half aarch64 checks by nothing being delivered above. Read before the
  // acknowledgement, because that is what lifts it.
  constexpr uint32_t kMasked = 1u << 16;
  if (!(readIoApicIrq(kSpareLine) & kMasked)) {
    panic("The handler did not mask the line it was delivered on");
  }
#endif

  interrupt->acknowledge();

#ifdef __aarch64__
  // The one raised while it was masked is still pending in the controller, so unmasking delivers
  // it. That is the behaviour a driver depends on: an arrival during servicing is not lost.
  if (!interrupt->wait(kArrivalTimeout)) {
    panic("An interrupt raised while masked was lost");
  }
#endif

  DbgPrintf("The interrupt object masks, defers, signals and acknowledges");

#ifdef __x86_64__
  if (readIoApicIrq(kSpareLine) & kMasked) {
    panic("Acknowledging an interrupt did not unmask its line");
  }

  // A line for a device that raises its interrupt by writing one. Nothing is wired to it, so what
  // is checked is that one is handed out, that it says where to write, and that writing there
  // delivers -- which is the whole of what a PCI function needs.
  uint64_t address = 0;
  uint32_t data = 0;
  auto message = Interrupt::createMessage(address, data);

  if (!address || !data) {
    panic("A message interrupt says nowhere to write");
  }

  DbgPrintf("A message interrupt is line %u, written as %x to %llx", message->number(), data,
            address);

  // Raised the way the wired line above was, rather than by writing where the address says.
  //
  // Only a device can send one of these. A processor's own store to that address is decoded as a
  // register access to the local controller, not as a message -- the message path belongs to the
  // bus, and QEMU is no different. So what this checks is everything up to the write: that a line
  // is handed out, that it says where to write and with what, and that the vector it named reaches
  // this object. The write itself is proved by the first device programmed with one.
  if (data != kIrq0Vector + message->number()) {
    panic("A message interrupt names a vector that is not its own");
  }

  raise(message->number());
  if (!message->wait(kArrivalTimeout)) {
    panic("A message interrupt's vector does not reach it");
  }

  message->acknowledge();
#endif
}
} // namespace desktop::kernel
#endif
