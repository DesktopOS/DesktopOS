/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Interrupts
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/interrupt.h>
#include <stdint.h>

namespace desktop::base {

class InterruptRef;

// A device interrupt line this holds the last word on.
using Interrupt = Owned<InterruptRef>;

// A waitable object that counts a device's interrupts. A driver binds one to its port with
// waitAsync and is told when the device raised its line, the same way it is told about anything
// else. Acknowledging after draining the device consumes every arrival accumulated behind that
// notification and makes the object quiet again.
class InterruptRef : public ObjectRef<InterruptTag, InterruptRef> {
public:
  using ObjectRef::ObjectRef;

  // Takes a line. `number` is what <desktop/device_table.h> reports for a device and `flags` are
  // that header's kInterruptLevel and kInterruptActiveLow. Requires a system handle carrying
  // kCreateInterrupt; AlreadyExistsException when something else already holds the line.
  static Interrupt create(SystemHandle system, uint32_t number, uint32_t flags);

  // A line for a device that raises its interrupt by writing a message. `address` and `data` come
  // back with what the device has to be programmed with; nothing else can write them, because those
  // registers are the device's own.
  static Interrupt createMessage(SystemHandle system, uint32_t requester, uint64_t &address,
                                 uint32_t &data);

  // Says the device has been dealt with, so the line may be raised again.
  //
  // A driver has to call this, and after quieting the device rather than before: the line is masked
  // from the moment the interrupt arrives, because end of interrupt is written on the way out of
  // the vector whether anything handled it or not, and an unmasked line whose device is still
  // asserting would be raised again immediately and forever.
  void acknowledge() const { check(interruptAck(handle_)); }
};

inline Interrupt InterruptRef::create(SystemHandle system, uint32_t number, uint32_t flags) {
  InterruptHandle interrupt;
  check(interruptCreate(system, number, flags, &interrupt));

  return Interrupt(InterruptRef(interrupt));
}

inline Interrupt InterruptRef::createMessage(SystemHandle system, uint32_t requester,
                                             uint64_t &address, uint32_t &data) {
  InterruptHandle interrupt;
  check(interruptCreateMessage(system, requester, &interrupt, &address, &data));

  return Interrupt(InterruptRef(interrupt));
}
} // namespace desktop::base
