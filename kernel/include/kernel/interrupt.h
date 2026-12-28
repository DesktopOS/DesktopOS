/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <boost/intrusive_ptr.hpp>
#include <kernel/kernel.h>
#include <kernel/object.h>

namespace desktop::kernel {
namespace iommu {
class Translation;
}

class Interrupt;
using InterruptRef = boost::intrusive_ptr<Interrupt>;

// Exclusive device interrupt object. Arrivals accumulate until acknowledged.
// For wired interrupts, the ISR masks the line and queues deferred work; that work signals
// at dispatch level. The driver clears the device source before acknowledging to unmask, and
// reads the device's work after acknowledging; see drivers/README.md.
// The ISR cannot take the lower-IRQL object/port locks, and masking must precede the
// architecture stub's end-of-interrupt to prevent immediate level-triggered redelivery.
class Interrupt : public Object {
public:
  using Rights = InterruptRights;

  ~Interrupt();

  ObjectType type() const override { return ObjectType::kInterrupt; }

  // Claims a wired line, configures its signalling, and enables it. `flags` are the device table's
  // kInterruptLevel and kInterruptActiveLow.
  //
  // Throws AlreadyExistsException if the line is held, and InvalidParameterException if the number
  // is not a wired line on this machine: message vectors cannot be claimed by number, since the
  // allocator may give the same one to a device.
  static InterruptRef create(unsigned number, uint32_t flags);

  // Allocates an unwired line for a device that signals by writing a message, delivered to
  // `processor`, and returns the address and data it must write.
  //
  // The caller programs the device with them. The kernel cannot: the address and data registers
  // belong to the device's owner, and writing them would require knowing what kind of device it is.
  //
  // `translation`, the requester's, or null, enters the interrupt in the requester's table where
  // its unit remaps interrupts, and the address and data then name that entry; the entry goes when
  // the object does, before the line is given back.
  //
  // Throws NotImplementedException on machines without message interrupts, and what
  // iommu::Translation::enterInterrupt throws.
  static InterruptRef createMessage(uint32_t requester, iommu::Translation *translation,
                                    unsigned processor, uint64_t &address, uint32_t &data);

  // Called by the driver after quieting the device's interrupt source and before taking the work it
  // has ready. Discards the accumulated arrivals before unmasking, so an asynchronous observer does
  // not report the same work again; an arrival for work the driver has not yet read is discarded
  // too, so work must be read after this. Harmless on an unmasked line, so a driver may
  // acknowledge after being woken by something else.
  //
  // Returns when the first arrival it discards was taken, on the monotonic clock, or zero if none
  // was.
  uint64_t acknowledge();

  unsigned number() const { return number_; }

private:
  explicit Interrupt(unsigned number);

  // Shared by both of the above: claims the line and enables it, for a number already validated.
  static InterruptRef claim(unsigned number, uint32_t flags);

  // Called by the controller at kDevice. Masks the line, counts the arrival, notes when it came if
  // it is the first since the last acknowledgement, and queues the DPC, touching nothing that
  // belongs to the object.
  //
  // That is what makes teardown safe. Everything reachable from interrupt context is indexed by
  // line number and outlives every object that holds the line, so a handler still running when the
  // last handle closes cannot touch freed memory or revive an object whose count reached zero. The
  // DPC finds the object through the registry, under a lock the destructor also takes.
  static bool handler(void *context);

  // The DPC's body, at kDispatch, where signalling is allowed.
  static void deliver(void *context);

  const unsigned number_;

  // Whether the line came from the message pool and must be returned to it. Wired lines are claimed
  // by number; message lines have no number until allocated.
  bool message_ = false;
  uint32_t messageRequester_ = 0xffffffffu;

  // The translation whose table holds the message's entry, and the entry, when its unit remaps the
  // requester's interrupts. Translations outlive every object.
  iommu::Translation *remapping_ = nullptr;
  unsigned remapEntry_ = 0;
};

namespace boot {
// Makes room for a holder of every line the machine's interrupt controller has. Called once, when
// the controller is set up and before anything claims a line.
void initializeInterruptObjects();
} // namespace boot

#ifdef DBG
// Tests the delivery path as far as possible: aarch64 raises a spare line from software and follows
// it to a signal, and the PC checks that masking reaches its controller. Needs the scheduler, so it
// runs from the initialization thread rather than initializeMemory.
void interruptSelfTest();
#endif
} // namespace desktop::kernel
