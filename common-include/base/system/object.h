/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Object system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop::base {

// Asks to be told, on `port`, when `object` becomes ready. The object handle must carry kObserve
// and the port handle must carry kSend.
//
// The key is the caller's, and the kernel does nothing with it but hand it back in the packet: it
// is what a waiter tells one source from another by, and holding several bindings on one port is
// the whole point of the arrangement.
//
// What ready means is the object's own, and there are two answers because there are two kinds of
// object. Something that becomes signalled once and stays that way -- a process or a thread that
// has ended, a timer that has expired -- produces one packet, and the binding is finished.
// Something that counts -- a channel with messages waiting, a port with packets, a semaphore --
// produces a packet saying the count was not zero, and goes on producing them for as long as it is
// not zero. The binding watches that count without taking any of it, so a thread blocked on the
// same object is still the one handed what arrives, and there is no call to re-arm one because
// there is nothing to re-arm.
//
// A counting source may produce a packet whose source the caller has already drained. Whether it is
// still ready is asked when the previous packet is delivered, which can be before the caller has
// finished reading, so a packet means it is worth looking rather than that something is certainly
// there. Reading until the source says there is nothing left is what settles it, and doing that is
// also what makes a packet impossible to miss.
//
// An object that is ready already produces a packet at once.
//
// The binding belongs to the handle it was made through. Closing that handle, sending it to another
// process, or ending the process cancels the binding and produces one last packet whose status is
// kCanceled -- so a waiter holding something for that key can let it go rather than waiting for a
// packet that is never coming.
//
// Options must be zero.
SystemCall SystemCallError objectWaitAsync(Handle object, PortHandle port, uintptr_t key,
                                           long options);

// Takes back a binding made by objectWaitAsync, naming it the way it was made: the object, the port
// and the key together.
//
// kSuccess when the binding was removed before it produced anything. kNotReady when a packet of it
// is already on its way, which nothing can recall -- it may already be in a waiter's buffer -- so a
// caller that is tearing something down has to expect one more packet on that key. kNotFound when
// there was no such binding.
SystemCall SystemCallError objectWaitCancel(Handle object, PortHandle port, uintptr_t key);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
