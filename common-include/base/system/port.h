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
  } type;
};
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

// Waits for a packet to become available on the specified port and retrieves it, which the handle
// must carry kWait for. Packets come off in the order they were sent.
//
// The timeout is in microseconds. Minus one waits for as long as it takes and zero takes a packet
// only if one is already there; anything below minus one is kInvalid. A wait that reaches its
// timeout with nothing to hand back is kNotReady.
//
// A packet is taken from the port only if it is delivered. A call that cannot write where it was
// asked to leaves what it took where the next waiter will find it.
SystemCall SystemCallError portWait(PortHandle port, PortPacket *packet, int64_t timeout);
} // namespace desktop::base
