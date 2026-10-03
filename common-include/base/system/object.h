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

// Watches object readiness on port. Requires kObserve on the object and kSend on the port.
// Packets return the caller's key unchanged.
//
// For an event (see event.h), options are the mask of bits the binding reports, which must be
// nonzero, and a packet's count holds the end's bits. For every other object, options must be zero.
//
// Broadcast sources (such as terminated processes) complete the binding after one packet.
// Counting sources retain it and report while their count is nonzero, without consuming it.
// Edge sources (the memory pressure object) retain it and report once per change made since the
// binding's last packet was taken, and never just for being bound. Events retain it and report
// while a masked bit is set. Other already-ready objects notify immediately. Counting notifications
// may be stale by delivery; drain the source until empty.
//
// Closing or transferring the watched handle, or ending its process, cancels the binding
// and produces a final kCanceled packet so the caller can release state associated with key.
SystemCall SystemCallError objectWaitAsync(Handle object, PortHandle port, uintptr_t key,
                                           long options);

// Cancels a binding made by objectWaitAsync, identified by object, port and key.
//
// kSuccess if the binding was removed before producing anything. kNotReady if a packet is already
// on its way, which cannot be recalled (it may already be in a waiter's buffer), so a caller
// tearing down must expect one more packet with that key. kNotFound if there was no such binding.
SystemCall SystemCallError objectWaitCancel(Handle object, PortHandle port, uintptr_t key);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/calls.h>
