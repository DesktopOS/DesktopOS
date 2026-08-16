/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Channel system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base {

// Creates a channel, which is a bi-directional transport which can transfer raw bytes and handles.
//
// Returns handles to both ends of the channel. Both handles have the same rights and semantics.
SystemCall SystemCallError channelCreate(ChannelHandle *channel0, ChannelHandle *channel1);

// Reads a message from the specified channel.
//
// The size of the buffer and number of entries in the handle array must be supplied. On return,
// those values are overwritten with the actual size of the buffer and number of handles.
//
// What comes back for each handle is a HandleInfo rather than a bare handle: the handle itself,
// what it names, and what it permits. A receiver cannot ask either question of a handle afterwards,
// and a message may carry sixty-four of them, so the answers come back at the one point that
// already has both rather than through a call per handle that does not exist.
//
// Partial reads are not allowed and will result in an error. A message too large for what was
// supplied is kOutOfBounds and stays where it is, with the two counts overwritten by what it needs
// -- so a caller that does not know what is coming asks once, allocates, and asks again.
//
// If a message is not available, the call fails. The caller can opt to wait on the channel before
// reading or use an out of band mechanism to signal when data is available. Nothing to read is
// kNotReady while the other end is open and kNotFound once it has been closed, which is the
// difference between nothing yet and nobody left; messages already queued are read out first.
SystemCall SystemCallError channelRead(ChannelHandle channel, void *buffer, size_t *bufferSize,
                                       HandleInfo *handles, size_t *numHandles);

// Writes a message to the specified channel.
//
// The size of the buffer may not exceed 65536. The number of handles may not exceed 64. Buffer or
// handles are permitted to be null and of 0 size.
//
// Any handles supplied to this function must have the transfer right and will be transferred to the
// receiver. These handles are no longer valid for the message sender. If the sender needs to retain
// access to the handle it can instead duplicate the handle and send the duplicate. A message that
// cannot be delivered in full transfers nothing: every handle is still the sender's afterwards.
//
// Neither end of the channel being written to may be sent through it. A message holding one is a
// cycle nothing collects, and the attempt is kInvalid.
//
// A channel end holds a bounded number of messages, and a write to a full one is kNotReady rather
// than a wait. The bound is what stops a writer from spending the kernel's memory on a reader that
// has stopped keeping up. Writing to a channel whose other end has been closed is kNotFound.
SystemCall SystemCallError channelWrite(ChannelHandle channel, const void *buffer,
                                        size_t bufferSize, const Handle *handles,
                                        size_t numHandles);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
