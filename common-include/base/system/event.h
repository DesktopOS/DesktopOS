/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Event system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop::base {

// Creates an event pair: two ends, each holding the user signal bits (kSignalUser in object.h),
// created clear. One side changes the bits the other side watches, so a service and a client can
// tell each other that shared state changed without a message. Both handles have every event
// right.
//
// An end also raises kSignalPeerClosed when the other end is gone, whether it was closed or its
// process ended. Programs cannot set or clear it, so a watcher can trust it.
//
// An end is watched through a port like any object (see objectWaitAsync in object.h): a level
// binding reports while any bit in its mask is set and stays bound, so whoever consumes a bit
// clears it. objectSignals reads an end's bits. No system call waits on an event directly: waiting
// is portWait, as for every other source.
//
// The bits describe state kept elsewhere, such as indices in shared memory, so the order of
// operations is what prevents lost wakeups. A producer publishes its data and then sets the bit. A
// consumer clears the bit and then checks the data again before waiting, so a bit set between its
// last look and the clear is never lost: either the bit is still set or the data is there.
SystemCall SystemCallError eventCreate(EventHandle *end0, EventHandle *end1);

// Clears the bits in `clear`, then sets the bits in `set`, on this end. Requires kSignal. Never
// waits. kInvalid if either names a bit outside kSignalUser.
SystemCall SystemCallError eventSignal(EventHandle event, uint32_t clear, uint32_t set);

// The same on the peer end. Requires kSignalPeer. kPeerClosed if the peer is gone, which this end's
// kSignalPeerClosed also reports.
SystemCall SystemCallError eventSignalPeer(EventHandle event, uint32_t clear, uint32_t set);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/event.calls.h>
