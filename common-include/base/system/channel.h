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

// Reads one whole message. Input capacities are replaced with actual byte/handle counts;
// handles include kind and rights. If capacities are insufficient, returns kBufferTooSmall
// with required sizes and leaves the message queued.
// An empty open channel returns kNotReady. After peer closure, queued messages can still
// be read, then the empty channel returns kPeerClosed. Wait through objectWaitAsync if needed:
// an end raises kSignalReady while messages are queued at it, and kSignalPeerClosed once the
// far end is gone, even while messages remain.
SystemCall SystemCallError channelRead(ChannelHandle channel, void *buffer, size_t *bufferSize,
                                       HandleInfo *handles, size_t *numHandles);

// Writes one message: at most 65536 bytes and 64 handles. Zero-length arrays may be null.
// Handles require transfer rights and move only if the complete write succeeds; duplicate
// first to retain access. Sending either endpoint through its own channel returns kInvalid.
// A full queue returns kNotReady; a closed peer returns kPeerClosed. This call never waits: to
// wait for room, watch the end for kSignalWritable (object.h), which is set while a message of the
// largest size would fit, so a writer it wakes is not refused again unless another writer took the
// room first. A smaller message may fit while it is clear.
SystemCall SystemCallError channelWrite(ChannelHandle channel, const void *buffer,
                                        size_t bufferSize, const Handle *handles,
                                        size_t numHandles);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/channel.calls.h>
