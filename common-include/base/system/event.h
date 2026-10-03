/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Event system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop {

// Set by the kernel on an end when its peer end is destroyed, and never cleared. Programs may not
// set or clear it, so a watcher can trust it: the other side is gone, whether it closed its end or
// its process ended.
inline constexpr uint32_t kEventPeerClosed = 1u << 31;

// The bits programs may change. What they mean is agreed between the two holders.
inline constexpr uint32_t kEventUserSignals = ~kEventPeerClosed;
} // namespace desktop

namespace desktop::base {

// Creates an event pair: two ends, each holding 32 signal bits, created clear. One side changes
// the bits the other side watches, so a service and a client can tell each other that shared state
// changed without a message. Both handles have every event right.
//
// An end is watched only through a port: objectWaitAsync's options are the mask of bits a binding
// reports, and the binding is ready while any of them is set. It stays bound across packets, so it
// reports again after each packet while those bits remain set; whoever consumes a bit clears it.
// A packet's count is the end's bits when it was queued, which may have changed by the time it is
// read. No system call waits on an event directly: waiting is portWait, as for every other source.
//
// The bits describe state kept elsewhere, such as indices in shared memory, so the order of
// operations is what prevents lost wakeups. A producer publishes its data and then sets the bit. A
// consumer clears the bit and then checks the data again before waiting, so a bit set between its
// last look and the clear is never lost: either the bit is still set or the data is there.
SystemCall SystemCallError eventCreate(EventHandle *end0, EventHandle *end1);

// Clears the bits in `clear`, then sets the bits in `set`, on this end. Requires kSignal. Never
// waits. kInvalid if either names kEventPeerClosed.
SystemCall SystemCallError eventSignal(EventHandle event, uint32_t clear, uint32_t set);

// The same on the peer end. Requires kSignalPeer. kNotFound if the peer is gone, which this end's
// kEventPeerClosed also reports.
SystemCall SystemCallError eventSignalPeer(EventHandle event, uint32_t clear, uint32_t set);

// Reads this end's bits. Requires kObserve.
SystemCall SystemCallError eventRead(EventHandle event, uint32_t *bits);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
