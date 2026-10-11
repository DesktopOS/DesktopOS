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
#include <stdint.h>

namespace desktop {

// One call and the room for its reply, for channelCall.
struct ChannelCallArguments {
  // The call, as channelWrite takes it. Its first four bytes are its transaction ID, which must not
  // be zero.
  const void *bytes;
  size_t size;
  const Handle *handles;
  size_t handleCount;

  // Room for the reply, as channelRead takes it: capacities in, the reply's sizes out.
  void *replyBytes;
  size_t replySize;
  HandleInfo *replyHandles;
  size_t replyHandleCount;

  // Set nonzero once the call is written, so its handles have left the caller, whatever the call
  // returns afterwards.
  uint32_t written;
  uint32_t reserved;
};

// What objectInfo reports about a channel end beyond what every object has.
struct ChannelInfo {
  // The ID of the far end, or zero once that end is gone. This is how a service recognizes a
  // channel given back to it as one whose far end it serves: the GPU drivers' Gpu.import, for one.
  uint64_t peerId;
};
} // namespace desktop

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

// Writes a call and waits on this thread for its reply: the first message the far end writes to
// this end whose first four bytes match the call's. That message goes to this call instead of the
// end's queue, so any number of threads can wait for replies on one end at once, and messages that
// are no call's reply are queued and read as usual.
//
// The write is channelWrite's, and fails as it does without waiting: kNotReady for a full queue,
// kPeerClosed, or a handle error. `written` tells those from the failures below, after which the
// handles are gone. A transaction ID of zero, or a call shorter than one, returns kInvalid.
//
// Once written: kPeerClosed if the far end is destroyed before replying, kTimedOut at `deadline`,
// kBufferTooSmall with the sizes needed if the reply does not fit (it is discarded with its
// handles, so offer the limits channelWrite describes). A call that stops waiting has its reply
// discarded when it comes, if the kernel could record it, and queued otherwise. The end needs read
// and write rights.
SystemCall SystemCallError channelCall(ChannelHandle channel, ChannelCallArguments *call,
                                       uint64_t deadline);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/channel.calls.h>
