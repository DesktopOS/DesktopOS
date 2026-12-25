/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <base/system/time.h>
#include <stddef.h>
#include <stdint.h>

// In desktop rather than desktop::base, like Handle: both sides of a call use it, and the generated
// kernel handlers in desktop::kernel::syscall would not find names in desktop::base.
namespace desktop {

enum class PagerCommand : uint16_t {
  // A run of missing pages, each of which the pager must supply, fail or release.
  kRead = 1,

  // The final packet for a pageset explicitly detached from a live pager.
  kComplete = 2,

  // A present page about to be written for the first time; the pager must allocate space for it
  // before the write proceeds.
  //
  // Asked before the write rather than discovered at writeback, so running out of space is caught
  // while it can still be refused. The pager answers with pagerAllowWrites or pagerRefuseWrites.
  // See services/files.md.
  kWrite = 3,
};

// A packet queued on and received from a port.
//
// The key belongs to the sender and the kernel only carries it; waiters use it to tell packet
// sources apart, and for kernel senders it identifies which watched object the packet concerns.
//
// The type identifies who may have sent it. Only kUser can be sent with portSend, so any other type
// comes from the kernel and its key can be trusted; types after kUser are reserved for kernel
// mechanisms.
struct PortPacket {
  uintptr_t key;
  enum class Type : uint32_t {
    kUser = 0,

    // A binding reporting that its object is ready. The key is the binding's.
    kSignal = 1,

    // A request from a pager-backed pageset. The key identifies the pageset as the pager chose when
    // creating it, and the payload identifies the range.
    kPager = 2,
  } type;

  // A SystemCallError. Success when the source became ready, or kCanceled for the last packet of a
  // released binding, so the waiter can release what it held for that key.
  int32_t status;

  union {
    // What a binding reported, as of when the packet was queued (see objectWaitAsync in object.h).
    // All three are zero in a kCanceled packet.
    struct {
      // The binding's signals that made it fire: those set, or for an edge binding those that rose.
      uint32_t trigger;

      // Every signal the object had.
      uint32_t observed;

      // What is waiting to be taken: messages queued at a channel end, packets on a port, arrivals
      // at an interrupt. Zero for other objects. Only a hint: it can change before it is read, and
      // only reading until the source reports empty says how much there was.
      uint64_t count;

      uint64_t reserved[2];
    } signal;

    struct {
      PagerCommand command;
      uint16_t flags;
      uint32_t reserved0;
      uint64_t offset;
      uint64_t length;

      // The offset of the page whose fault asked for the run, which is inside it.
      uint64_t fault;
    } pager;

    unsigned char user[32];
  };
};

static_assert(sizeof(((desktop::PortPacket *)nullptr)->pager) ==
              sizeof(((desktop::PortPacket *)nullptr)->user));
} // namespace desktop

namespace desktop::base {

// Creates a port: a waitable object that receives queued packets. The handle has every port right;
// handleDuplicate makes weaker ones.
SystemCall SystemCallError portCreate(PortHandle *port);

// Sends a packet to a port. Requires kSend.
//
// The type must be kUser; the others belong to the kernel, which does not send through here.
// Anything else returns kInvalid.
//
// A port holds a bounded number of packets, and sending to a full one returns kNotReady rather than
// waiting. The bound stops a sender from growing kernel memory without limit; reaching it means the
// reader has fallen behind.
SystemCall SystemCallError portSend(PortHandle port, const PortPacket *packet);

// Waits for packets and removes them in arrival order. Requires kWait.
// `count` is in and out (see systemcall.h); a capacity above the kernel's batch limit is taken as
// the limit.
//
// Waits until `deadline` (see time.h): kTimedOut once it passes with nothing queued, and at once
// for a deadline already passed. If the destination cannot be written, no packets are removed.
SystemCall SystemCallError portWait(PortHandle port, PortPacket *packets, size_t *count,
                                    uint64_t deadline);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/port.calls.h>
