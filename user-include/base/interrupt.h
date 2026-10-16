/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// An owned device interrupt line.
using Interrupt = Owned<InterruptRef>;

// A waitable object counting a device's interrupts. A driver binds it to its port with waitAsync
// and is notified when the device raises its line. Acknowledging after servicing the device
// consumes all arrivals accumulated behind that notification.
class InterruptRef : public ObjectRef<InterruptTag, InterruptRef> {
public:
  using ObjectRef::ObjectRef;

  // Claims a line. `number` is what <desktop/device_table.h> reports for the device and `flags` are
  // that header's kInterruptLevel and kInterruptActiveLow. Requires kCreateInterrupt; throws
  // AlreadyExistsException if the line is held.
  static Interrupt create(SystemHandle system, uint32_t number, uint32_t flags);

  // Allocates a message-signalled line. `address` and `data` receive the values to program into the
  // device, which only the driver can do since the registers are the device's.
  static Interrupt createMessage(SystemHandle system, uint32_t requester, uint64_t &address,
                                 uint32_t &data);

  // Reports the device serviced, so the line may be raised again.
  //
  // Drivers must call this after quieting the device, not before: the line is masked from the
  // moment the interrupt arrives, because end-of-interrupt is written on the way out of the vector
  // regardless, and an unmasked line whose device still asserts would fire again forever.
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
