/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Port system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

// Namespace desktop rather than desktop::base, for the reason Handle is: both sides of a call name
// this type, and the generated kernel handlers sit in desktop::kernel::syscall, which does not nest
// inside desktop::base and so would not find a name declared there.
namespace desktop {

enum class PagerCommand : uint16_t {
  // A missing page whose contents the pager must supply or fail.
  kRead = 1,

  // The final packet for a pageset explicitly detached from a live pager.
  kComplete = 2,

  // A present page something is about to write to for the first time, which the pager must find
  // somewhere to put before the write is allowed to happen.
  //
  // Asked rather than assumed, and asked before rather than after: discovering at writeback time
  // that there was nowhere to put the bytes is the failure this exists to avoid. The pager answers
  // with pagerAllowWrites or pagerRefuseWrites. See services/files.md.
  kWrite = 3,
};

// What is queued on a port and what comes back off it.
//
// The key is the sender's, and the kernel does nothing with it but carry it: a waiter uses it to
// tell one source of packets from another, which for a kernel sender is what says which of the
// things it was watching this packet is about.
//
// The type says who may have sent it. Only kUser crosses portSend, so a waiter reading anything
// else knows the kernel produced it and can trust what the key means; every type past kUser is
// reserved for a kernel sender and belongs to whatever mechanism reports through the port.
struct PortPacket {
  uintptr_t key;
  enum class Type : uint32_t {
    kUser = 0,

    // A binding reporting that what it watches is ready. The key is the one the binding was made
    // with.
    kSignal = 1,

    kChannel = 2,

    // A request from a pager-backed pageset. The key identifies the pageset the way the pager
    // chose when it created it, and the payload identifies the range within that backing object.
    kPager = 3,
  } type;

  // A SystemCallError as a number. Success for a source that became ready, and kCanceled for the
  // last packet of a binding that was given up -- which is what lets a waiter let go of whatever it
  // was holding for that key rather than waiting for a packet nobody is going to send.
  int32_t status;

  union {
    struct {
      // What the source's count was when this was produced, and one for a source that is not a
      // count. It is a hint and no more: the count can have changed by the time it is read, and
      // reading the source until it says there is nothing left is the only thing that settles how
      // much there was.
      uint64_t count;
      uint64_t reserved[3];
    } signal;

    struct {
      PagerCommand command;
      uint16_t flags;
      uint32_t reserved0;
      uint64_t offset;
      uint64_t length;
      uint64_t reserved1;
    } pager;

    unsigned char user[32];
  };
};

static_assert(sizeof(((desktop::PortPacket *)nullptr)->pager) ==
              sizeof(((desktop::PortPacket *)nullptr)->user));
} // namespace desktop

namespace desktop::base {

// Creates a port, which is a waitable object that receives queued packets. The handle carries every
// right a port handle can; handleDuplicate is how a weaker one is made from it.
SystemCall SystemCallError portCreate(PortHandle *port);

// Sends a packet to the specified port, which the handle must carry kSend for.
//
// The packet's type must be kUser: the rest are the kernel's, and a kernel sender does not reach
// them through here. Anything else is kInvalid.
//
// A port holds a bounded number of packets, and a send to a full one is kNotReady rather than a
// wait. The bound is what stops a process holding a send handle from growing the kernel's memory
// without limit, and a sender that reaches it is one whose reader has stopped keeping up.
SystemCall SystemCallError portSend(PortHandle port, const PortPacket *packet);

// Waits for packets on the specified port and retrieves them, which the handle must carry kWait
// for. Packets come off in the order they arrived.
//
// The count is how many the array holds on the way in, and how many were written on the way out.
// The call waits for one and then takes whatever else is already there, up to that many, so a
// waiter with several things to collect pays for one call rather than one call each. A count of
// zero is kInvalid, and one larger than the kernel will hand back at once is quietly treated as
// that limit -- the number that comes back is the answer to how many there were.
//
// The timeout is in microseconds. Minus one waits for as long as it takes and zero takes only what
// is already there; anything below minus one is kInvalid. A wait that reaches its timeout with
// nothing to hand back is kNotReady.
//
// Packets are taken from the port only if they are all delivered. A call that cannot write where it
// was asked to takes nothing, and what it would have taken is still there for the next waiter.
SystemCall SystemCallError portWait(PortHandle port, PortPacket *packets, size_t *count,
                                    int64_t timeout);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
