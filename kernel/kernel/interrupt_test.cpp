/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt object self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include <desktop/device_table.h>
#include <kernel/debug.h>
#include <kernel/interrupt.h>
#include <kernel/observer.h>
#include <kernel/port.h>
#include <kernel/processor.h>

#ifdef DBG

#ifdef __aarch64__
#include <arch/interrupt_controller.h>
#else
#include <arch/apic.h>
#endif

namespace desktop::kernel {
void waitHandoffSelfTest();

namespace {

// A line nothing on the board is wired to, and how to raise it from software, the only way to
// deliver an interrupt with no device attached. The GIC has a register to set one pending; on a PC
// the local APIC can send this processor any vector.
#ifdef __aarch64__
constexpr unsigned kSpareLine = 95;
#else
// A legacy line nothing on the PC target uses: not the timer, keyboard, cascade, or either line the
// PCI links are routed to.
constexpr unsigned kSpareLine = 5;

// And one above the legacy sixteen, where a global system interrupt from an ACPI _CRS lands. The
// I/O APIC here has 24 inputs and nothing is wired to this one.
constexpr unsigned kSpareHighLine = 20;
#endif

// How long to wait for an interrupt to arrive. It passes through the controller, a handler and a
// DPC, all on this processor within microseconds, so timing out means it is not coming.
constexpr uint64_t kArrivalTimeout = 100000;

// How long to wait for an interrupt that must not arrive.
//
// Waited out with a delay rather than a timed wait, so the check covers only the controller and not
// the wait path too.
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

std::atomic<unsigned> Arrivals;
std::atomic<unsigned> ArrivedOn;

bool countArrival(void *) {
  ArrivedOn.store(currentPcb()->number, std::memory_order_relaxed);
  Arrivals.fetch_add(1, std::memory_order_release);
  return true;
}

// Tests that a protection level holds out the interrupts it should while letting in the ones above
// it, and that what it held arrives, once, when it drops. How a level reaches the hardware differs
// by architecture and by interrupt controller; see kernel/interrupt-levels.md.
void testLevels() {
  constexpr unsigned kRounds = 8;
  constexpr uint64_t kHeldTime = 200;

  installInterruptHandler(kSpareLine, countArrival, nullptr);
  {
    // At kDispatch throughout, which keeps this on the processor the line is routed to.
    InterruptProtection::Region dispatch(Irql::kDispatch);
    configureInterrupt(kSpareLine, false, false, Irql::kDevice);

    for (unsigned round = 1; round <= kRounds; ++round) {
      {
        InterruptProtection::Region device(Irql::kDevice);
        raise(kSpareLine);
        stall(kHeldTime);

        // With the timer due before its own level drops, and then back at a level that still holds
        // the line out.
        requestPreemption(kHeldTime / 2);
        {
          InterruptProtection::Region timer(Irql::kTimer);
          stall(kHeldTime);
        }
        stall(kHeldTime);

        // Interrupts every processor, this one included, and returns once each has answered.
        ipiCall([](void *) {});

        // Apple's controller gives a line to any processor that will have it, so another may have
        // taken this one.
        if ((Arrivals.load(std::memory_order_acquire) != round - 1) &&
            (ArrivedOn.load(std::memory_order_relaxed) == currentPcb()->number)) {
          panic("An interrupt arrived at a protection level that holds it out");
        }
      }

      auto deadline = getMonotonicTicks() + kArrivalTimeout;
      while ((Arrivals.load(std::memory_order_relaxed) < round) &&
             (getMonotonicTicks() < deadline)) {
        cpuRelax();
      }
      if (Arrivals.load(std::memory_order_relaxed) != round) {
        panic("An interrupt a protection level held did not arrive once when it dropped");
      }
      if (currentPcb()->interruptsHeld) {
        panic("Interrupts are still held below the levels that hold any");
      }
    }

    maskInterrupt(kSpareLine);
  }
  removeInterruptHandler(kSpareLine, countArrival, nullptr);

  DbgPrintf("Protection levels hold interrupts and let them in");
}

// The user-mode executor's path: an observer delivers the interrupt through a port and re-offers
// its source once the packet is taken. Acknowledging must clear the count before that, or the
// unchanged count produces another packet and the executor never goes idle.
void testAsyncAcknowledge(const InterruptRef &interrupt) {
  auto port = Port::create();
  ObserverRef observer(new Observer(interrupt, port, 1, kSignalReady));
  interrupt->observe(*observer);

  raise(kSpareLine);
  if (port->claimPackets(1, kArrivalTimeout) != 1) {
    panic("An asynchronously observed interrupt never arrived");
  }

  Port::Delivery delivery{};
  port->take(&delivery, 1);

  interrupt->acknowledge();
  port->rearm(&delivery, 1);

  if (port->claimPackets(1, 0)) {
    panic("Acknowledging an interrupt left its asynchronous observer signalled");
  }

  if (!observer->detach()) {
    panic("A quiet interrupt observer still had a packet in flight");
  }
}
} // namespace

// Tests the whole interrupt path on a machine that can raise an interrupt without a device.
//
// This proves what cannot be tested from user space or by reading the code: that a handler at
// device level can deliver a signal through a DPC without deadlocking against the locks the signal
// takes, and that the line is masked when the driver is notified and unmasked when it acknowledges.
// Getting either wrong would livelock or panic as soon as a real device is attached.
void interruptSelfTest() {
  waitHandoffSelfTest();
  testLevels();

  auto interrupt = Interrupt::create(kSpareLine, 0);

  // A second claim must be refused, or two holders would mask and unmask a line the other is
  // servicing.
  auto refused = false;
  try {
    Interrupt::create(kSpareLine, 0);
  } catch (const std::exception &) {
    refused = true;
  }

  if (!refused) {
    panic("An interrupt line was handed out twice");
  }

  // Nothing has raised it yet, so nothing should be pending.
  if (interrupt->wait(0)) {
    panic("An interrupt was signalled before anything raised it");
  }

  raise(kSpareLine);

  if (!interrupt->wait(kArrivalTimeout)) {
    panic("An interrupt that was raised never arrived");
  }

  // The line is now masked. Raising it again while masked must deliver nothing; acknowledging lets
  // the next one through.
#ifdef __aarch64__
  // Raised again while the handler has it masked. Nothing may arrive until it is acknowledged, and
  // then the pending one must arrive rather than be lost.
  //
  // Only where masking applies. A local interrupt sent to this processor is not a maskable line, so
  // there is nothing to delay.
  raise(kSpareLine);
  stall(kSettleTime);
  if (interrupt->wait(0)) {
    panic("A masked interrupt line was delivered anyway");
  }
#endif

#ifdef __x86_64__
  // Check that the handler's mask reached the controller, which aarch64 checks above by nothing
  // being delivered. Read before acknowledging, which lifts it.
  constexpr uint32_t kMasked = 1u << 16;
  if (!(readIoApicIrq(kSpareLine) & kMasked)) {
    panic("The handler did not mask the line it was delivered on");
  }
#endif

  interrupt->acknowledge();

#ifdef __aarch64__
  // The one raised while masked is still pending in the controller, so unmasking delivers it.
  // Drivers depend on this: an arrival during servicing is not lost.
  if (!interrupt->wait(kArrivalTimeout)) {
    panic("An interrupt raised while masked was lost");
  }

  interrupt->acknowledge();
#endif

  DbgPrintf("The interrupt object masks, defers, signals and acknowledges");

#ifdef __x86_64__
  if (readIoApicIrq(kSpareLine) & kMasked) {
    panic("Acknowledging an interrupt did not unmask its line");
  }

  // A message-signalled line. Nothing is wired to it, so this checks that one is allocated, that it
  // reports where to write, and that writing there delivers, which is everything a PCI function
  // needs.
  uint64_t address = 0;
  uint32_t data = 0;
  auto message =
      Interrupt::createMessage(0xffffffffu, nullptr, currentPcb()->number, address, data);

  if (!address || !data) {
    panic("A message interrupt says nowhere to write");
  }

  DbgPrintf("A message interrupt is line %u, written as %x to %lx", message->number(), data,
            address);

  // Raised like the wired line above rather than by writing to the address.
  //
  // Only a device can send a message interrupt. A processor's store to that address is decoded as a
  // local APIC register access, not a message, on QEMU as on hardware. So this checks everything up
  // to the write: that a line is allocated, that it reports the address and data, and that its
  // vector reaches this object. The write itself is proven by the first device programmed with one.
  if (data != kIrq0Vector + message->number()) {
    panic("A message interrupt names a vector that is not its own");
  }

  raise(message->number());
  if (!message->wait(kArrivalTimeout)) {
    panic("A message interrupt's vector does not reach it");
  }

  message->acknowledge();

  // Aimed at another processor, a message names that processor's local APIC as its destination.
  if (processorCount() > 1) {
    auto other = (currentPcb()->number + 1) % processorCount();
    uint64_t elsewhere = 0;
    uint32_t elsewhereData = 0;
    auto aimed = Interrupt::createMessage(0xffffffffu, nullptr, other, elsewhere, elsewhereData);
    if (((elsewhere >> 12) & 0xff) != pcb(static_cast<int>(other))->apicId) {
      panic("A message interrupt aimed at another processor names the wrong one");
    }
    DbgPrintf("A message interrupt aimed at processor %u is written to %lx", other, elsewhere);
  }

  // A wired line above the legacy sixteen, described the way firmware describes a shared line:
  // level triggered and active low. Every global system interrupt above 15 in an ACPI resource list
  // arrives here, each with its own redirection entry.
  auto high = Interrupt::create(kSpareHighLine, kInterruptLevel | kInterruptActiveLow);

  constexpr uint32_t kLevel = 1u << 15;
  constexpr uint32_t kActiveLow = 1u << 13;
  auto entry = readIoApicIrq(kSpareHighLine);
  if (!(entry & kLevel) || !(entry & kActiveLow)) {
    panic("A wired line past the legacy sixteen was not programmed as it was described");
  }

  raise(kSpareHighLine);
  if (!high->wait(kArrivalTimeout)) {
    panic("A wired line past the legacy sixteen never arrived");
  }

  high->acknowledge();
  DbgPrintf("Wired line %u carries what its description asked for", kSpareHighLine);

  // A number past the wired lines is a message vector. Claiming one by number must be refused: the
  // allocator above may give the same vector to a device, and both holders would think the line was
  // theirs.
  auto refusedMessageLine = false;
  try {
    Interrupt::create(wiredInterruptLineCount(), 0);
  } catch (const std::exception &) {
    refusedMessageLine = true;
  }

  if (!refusedMessageLine) {
    panic("A message vector was claimed as though it were a wired line");
  }
#endif

  testAsyncAcknowledge(interrupt);
}
} // namespace desktop::kernel
#endif
