/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Object system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/channel.h>
#include <base/system/device.h>
#include <base/system/handle.h>
#include <base/system/pageset.h>
#include <base/system/process.h>
#include <base/system/systemcall.h>
#include <base/system/thread.h>
#include <stdint.h>

// In desktop rather than desktop::base, like Handle: both sides of a call use these, and the
// generated kernel handlers in desktop::kernel::syscall would not find names in desktop::base.
namespace desktop {

// Every object's readiness is a word of signal bits, which bindings watch through a mask. Which
// bits an object raises depends on its type; bits a type never raises stay clear. See
// kernel/object/signals.md for how the kernel keeps them.

// The object's primary condition holds: a channel has messages queued at this end, a port has
// packets, an interrupt has arrivals not yet acknowledged, a process or thread has ended, a timer's
// deadline has passed.
//
// For channels, ports and interrupts it is set while something is left to take and clears when the
// last is taken. A process or thread keeps it once ended. A timer keeps it until timerSet arms it
// again.
inline constexpr uint32_t kSignalReady = 1u << 0;

// A channel's peer is open and a message of the largest size the channel accepts would fit in the
// peer's queue. See channel.h.
inline constexpr uint32_t kSignalWritable = 1u << 1;

// The other end of a channel or event pair is gone, whether it was closed or its process ended. Set
// by the kernel and never cleared.
inline constexpr uint32_t kSignalPeerClosed = 1u << 2;

// The memory pressure level (see MemoryPressure in <desktop/types.h>). The pressure object has
// exactly one of these set, the current level.
inline constexpr uint32_t kSignalPressureNormal = 1u << 3;
inline constexpr uint32_t kSignalPressureWarning = 1u << 4;
inline constexpr uint32_t kSignalPressureCritical = 1u << 5;
inline constexpr uint32_t kSignalPressure =
    kSignalPressureNormal | kSignalPressureWarning | kSignalPressureCritical;

// A pager-backed pageset has no holder but its pager: no handle without PagesetRights::kPager
// refers to it, including one travelling in a message, and no reservation maps it. Set from
// creation until the pager gives out its first handle, and again each time the last holder goes.
// A pager uses it to learn that nothing can reach a file's pages any more. See pager.h.
inline constexpr uint32_t kSignalUnused = 1u << 6;

// A thread runs no ring-three instructions until something lets it: it is suspended (see
// threadSuspend) or held in an exception. Set once it has stopped, which may be after the call
// suspending it returns, and cleared when it may run again.
inline constexpr uint32_t kSignalSuspended = 1u << 7;

// An attention object's events (see attention.h), each set while it waits to be taken: an
// interrupt (SIGINT), a request to terminate (SIGTERM), a hang-up (SIGHUP), a window change
// (SIGWINCH), an alarm (SIGALRM), a child that ended (SIGCHLD) and a request to stop (SIGTSTP,
// Ctrl-Z at a terminal).
inline constexpr uint32_t kSignalInterrupt = 1u << 8;
inline constexpr uint32_t kSignalTerminate = 1u << 9;
inline constexpr uint32_t kSignalHangUp = 1u << 10;
inline constexpr uint32_t kSignalWindowChange = 1u << 11;
inline constexpr uint32_t kSignalAlarm = 1u << 12;
inline constexpr uint32_t kSignalChild = 1u << 13;
inline constexpr uint32_t kSignalStop = 1u << 14;
inline constexpr uint32_t kSignalAttention = kSignalInterrupt | kSignalTerminate | kSignalHangUp |
                                             kSignalWindowChange | kSignalAlarm | kSignalChild |
                                             kSignalStop;

// Bit 15 is reserved for the kernel.

// The bits programs set and clear on an event pair's ends (see event.h). What each means is agreed
// between the two holders; userSignal names them.
inline constexpr uint32_t kSignalUser = 0xffff0000u;

constexpr uint32_t userSignal(unsigned index) { return 1u << (16 + index); }

// objectWaitAsync options. With neither, a binding is level-triggered: it reports while any of its
// signals is set, and stays bound, reporting again after each packet is taken while one still is.
//
// The binding ends with its first packet, as a wait for one event would. A level binding on a
// signal nothing clears (an ended process, a closed peer) would otherwise report after every
// packet until canceled.
inline constexpr uint32_t kWaitOnce = 1u << 0;

// The binding reports when one of its signals goes from clear to set after it was made, rather than
// while one is set. Nothing is reported for signals already set when binding. A signal rising while
// the binding's packet is still queued adds nothing, since its reader has not yet looked; one
// rising after the packet is taken reports again.
//
// A reader that drains a source until it is empty before waiting needs only this: the source is
// empty when it waits, so the next arrival rises.
inline constexpr uint32_t kWaitEdge = 1u << 1;

// What objectInfo reports: what every object has, then what is particular to its type.
//
// A struct rather than a topic and a buffer, like SystemMemoryInfo, so fields can be added without
// changing the call. Information that costs more than a few loads to gather, or has no fixed size,
// stays in a call of its own (processMemoryInfo, threadList).
struct ObjectInfo {
  // Names the object for as long as it exists, and is never given to another, so two handles refer
  // to the same object exactly when their IDs are equal. A process's or thread's ID is its process
  // or thread ID. Other objects are numbered from the same counter when first asked, so the IDs of
  // objects other than processes and threads say nothing about their order of creation.
  uint64_t id;

  // The rights of the handle asked through, which may be fewer than another handle to the same
  // object has.
  HandleRights rights;

  ObjectType type;
  uint32_t reserved;

  // The member `type` names. An object type with nothing more to report has none, and every byte
  // of this is zero.
  union {
    PagesetInfo pageset;
    ProcessInfo process;
    ThreadInfo thread;
    ChannelInfo channel;
    DeviceInfo device;
  };
};
} // namespace desktop

namespace desktop::base {

// Watches an object's signals on a port. Requires kObserve on the object and kSend on the port.
// Packets carry the caller's key unchanged.
//
// `signals` is the mask the binding watches. It must name at least one signal the object's type can
// raise, or this returns kInvalid; other bits in it are ignored, so one mask can serve objects of
// several types. Objects with no signals (address spaces, VMARs, pagesets other than pager-backed
// ones, pagers, the system) cannot be watched. `options` combines kWaitOnce and kWaitEdge; anything
// else is kInvalid.
//
// A level binding already ready reports immediately. Each packet records the watched signals that
// made it fire, all of the object's signals at that moment, and a count; see PortPacket in port.h.
// They describe the object when the packet was queued, which may have changed by the time it is
// read, so a reader drains a source until it reports empty rather than taking a count at its word.
//
// Closing or transferring the watched handle, or ending its process, cancels the binding
// and produces a final kCanceled packet so the caller can release state associated with key.
//
// A call that fails delivers nothing for the key, so the caller can release that state at once.
// One racing another thread's close of the handle either fails with kBadFile or succeeds and is
// then canceled as above.
SystemCall SystemCallError objectWaitAsync(Handle object, PortHandle port, uintptr_t key,
                                           uint32_t signals, uint32_t options);

// Cancels a binding made by objectWaitAsync, identified by object, port and key.
//
// kSuccess if the binding was removed before producing anything. kAlready if a packet is already
// on its way, which cannot be recalled (it may already be in a waiter's buffer), so a caller
// tearing down must expect one more packet with that key. kNotFound if there was no such binding.
SystemCall SystemCallError objectWaitCancel(Handle object, PortHandle port, uintptr_t key);

// Reads an object's signals now. Requires kObserve. An object with no signals reads as zero.
SystemCall SystemCallError objectSignals(Handle object, uint32_t *signals);

// Describes the object a handle refers to, and the handle's rights. Works on any handle, including
// the reserved ones, and needs no right: it reports only what using the handle could find out,
// such as how large a pageset is. Signals are not included; reading them needs kObserve, through
// objectSignals.
//
// A receiver checks a handle another process sent before relying on it: a server mapping a client's
// pageset needs it large enough, anonymous or physical rather than served by a pager the client may
// control, and not revocable, or an access can fault.
//
// kBadFile for a handle that refers to nothing.
SystemCall SystemCallError objectInfo(Handle object, desktop::ObjectInfo *info);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/object.calls.h>
