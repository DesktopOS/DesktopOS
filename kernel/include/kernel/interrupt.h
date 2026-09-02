/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

class Interrupt;
using InterruptRef = boost::intrusive_ptr<Interrupt>;

// One device interrupt line, held by whoever is driving that device.
//
// It counts rather than latching, the way a channel's queued messages do: every arrival adds one,
// and a waiter that drains its device sees one packet for however many arrived while it was
// working. So a driver waits on this with the same objectWaitAsync it waits on everything else
// with, and acknowledging consumes every arrival accumulated while the driver was working.
//
// The line is exclusive. Two holders would each be masking and unmasking a line the other was in
// the middle of servicing, and there is no way to divide one line's arrivals between them, so a
// second create for a number already held is refused.
//
//     device raises  ->  the handler masks the line and queues a deferred call
//                    ->  the deferred call signals this, which wakes the driver
//                    ->  the driver quiets the device and acknowledges
//                    ->  the line is unmasked
//
// Several arrivals before the driver is scheduled cost one deferred call and one signal of a count
// that says how many, because a deferred call already queued is not queued again.
//
// Every step of that is forced by something. The handler cannot signal, because it runs at kDevice
// and an object's lock and a port's are taken at kDispatch -- signalling from inside it would be a
// lower level lock taken at a higher level, which is the deadlock the whole scheme exists to
// prevent. And the handler must mask before it returns, because the end-of-interrupt is written by
// the vector on the way out whether a handler ran or not: a level triggered device that nobody has
// quieted yet would raise the line again immediately and forever.
class Interrupt : public Object {
public:
  using Rights = InterruptRights;

  ~Interrupt();

  ObjectType type() const override { return ObjectType::kInterrupt; }

  // Takes the line, programs how it is signalled, and enables it. `flags` are the device table's
  // kInterruptLevel and kInterruptActiveLow.
  //
  // AlreadyExistsException when something already holds this line, InvalidParameterException when
  // the number is not one this machine's controller has.
  static InterruptRef create(unsigned number, uint32_t flags);

  // Takes one of the lines nothing is wired to, for a device that raises its interrupt by writing a
  // message, and says what it has to write and where.
  //
  // The caller programs the device with those two values. Nothing here can: the address and the
  // data live in the device's own registers, which belong to whoever was handed them, and a kernel
  // that reached in to write them would need to know what kind of device it was.
  //
  // NotImplementedException on a machine with no message interrupts.
  static InterruptRef createMessage(uint32_t requester, uint64_t &address, uint32_t &data);

  // The driver saying it has dealt with everything the device has ready. Consumes the accumulated
  // arrivals before unmasking the line, so an asynchronous observer does not report the same work
  // again. Harmless on a line that is not masked: a driver that was woken by something else and
  // looked anyway is not an error.
  void acknowledge();

  unsigned number() const { return number_; }

private:
  explicit Interrupt(unsigned number);

  // What the controller calls, at kDevice. Masks the line, counts the arrival and queues the
  // deferred call, and touches nothing that belongs to this object.
  //
  // That last part is the whole of how teardown is safe. Everything reachable from interrupt
  // context is indexed by line number and outlives every object that ever held that line, so a
  // handler still in flight when the last handle closes cannot be looking at freed memory and
  // cannot resurrect an object whose count has already reached zero. What the deferred call needs
  // in order to find the object again is the registry, which it reads under a lock the destructor
  // also takes.
  static bool handler(void *context);

  // What the deferred call runs, at kDispatch, where signalling is allowed.
  static void deliver(void *context);

  const unsigned number_;

  // Whether the line came out of the message pool and has to go back to it. A wired line belongs to
  // the board and is claimed by its number; a message line has no number until one is handed out.
  bool message_ = false;
  uint32_t messageRequester_ = 0xffffffffu;
};

#ifdef DBG
// The delivery path, checked where it can be: aarch64 raises a spare line from software and follows
// it all the way to a signal, and the PC checks that masking reaches its controller. Needs the
// scheduler, so it runs from the machine's initialization thread rather than from initializeMemory.
void interruptSelfTest();
#endif
} // namespace desktop::kernel
