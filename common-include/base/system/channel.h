/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

struct PortPacket;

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

// A message to write and a port to wait on afterwards, for channelWriteWait.
struct ChannelWriteWaitArguments {
  // The message, as channelWrite takes it.
  const void *bytes;
  size_t size;
  const Handle *handles;
  size_t handleCount;

  // The wait, as portWait takes it: `count` is the capacity in and the packets taken out.
  PortHandle port;
  PortPacket *packets;
  size_t count;
  uint64_t deadline;

  // Set nonzero once the message is written, so its handles have left the caller, whatever the call
  // returns afterwards.
  uint32_t written;
  uint32_t reserved;
};

// How channelReceive treats the message at the head of the queue.
enum class ChannelReadMode : uint32_t {
  // Takes it whole, as channelRead does: one that does not fit stays queued.
  kWhole = 0,

  // Copies as much of it as fits and leaves it queued, handles and all.
  kPeek = 1,

  // Takes as many of its bytes as fit and leaves the rest queued at the head, so the queue reads as
  // one stream of bytes. A message carrying handles is still taken whole or not at all. A message
  // with no bytes and no handles is a mark that a partial read does not take: it reads as zero
  // bytes, and stays at the head for every partial read after it.
  kPartial = 2,

  // Takes it whole and copies as many of its bytes as fit, discarding the rest, as a datagram
  // socket truncates. Its handles must still fit.
  kTruncate = 3,
};

// One channelReceive: the room offered, the mode, and what the head message held.
struct ChannelReceiveArguments {
  // Capacities in, as channelRead takes them; what was copied and delivered out.
  void *bytes;
  size_t size;
  HandleInfo *handles;
  size_t handleCount;

  ChannelReadMode mode;

  // Out, when the call succeeds: this end's signals as the call left them (see object.h). With
  // neither kSignalReady nor kSignalPeerClosed set, nothing more can be read until a later rise of
  // one of them, so a reader that watches with kWaitEdge can wait without reading again. A count
  // of the messages left would not do: a close that lands while a packet is on its way raises no
  // packet of its own, and only a further read or this field reveals it.
  uint32_t signals;

  // Out: the bytes the head message held before this call, not counting any earlier partial reads
  // took, and the handles it carried. Set whether or not anything was copied, unless the queue was
  // empty.
  size_t messageSize;
  size_t messageHandles;
};

// What objectInfo reports about a channel end beyond what every object has.
struct ChannelInfo {
  // The ID of the far end, or zero once that end is gone. This is how a service recognizes a
  // channel given back to it as one whose far end it serves: the GPU drivers' Gpu.import, for one.
  uint64_t peerId;

  // What is queued at this end to be read: the messages, and the bytes they hold that partial
  // reads have not taken.
  uint64_t queuedMessages;
  uint64_t queuedBytes;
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

// channelRead with a choice of what to do with the head message (see ChannelReadMode): copy it
// without taking it, take part of it, or take it and drop what does not fit. Fails as channelRead
// does, with kBufferTooSmall only where a message must be taken whole; kInvalid for an unknown
// mode. Reading needs the read right, peeking included.
//
// Partial reads let a channel carry a byte stream that readers take in pieces of their own size,
// with nothing held back in the reader's memory, so the end's kSignalReady stays the truth about
// whether there is more to read. Several threads or processes reading one end each take a separate
// run of bytes, and no run is taken twice or skipped.
SystemCall SystemCallError channelReceive(ChannelHandle channel,
                                          ChannelReceiveArguments *arguments);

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

// Writes one message and waits on a port, in one call: channelWrite on `channel`, then portWait
// with the arguments' port, packets and deadline. The wait returns packets as portWait does, a
// batch of whatever is queued, not the message's answer: nothing is read from any channel.
//
// A thread that writes and then blocks gives its processor to the thread the write wakes; see
// "Handing a processor over" in kernel/scheduling.md.
//
// Everything is checked before anything is written. A failure with `written` still zero means the
// message was not written and nothing waited: channelWrite's errors, including kNotReady for a full
// queue, or portWait's for its arguments. Once written, the call returns what portWait returns. The
// end needs the write right and the port kWait.
SystemCall SystemCallError channelWriteWait(ChannelHandle channel,
                                            ChannelWriteWaitArguments *arguments);

// Clears the bits in `clear`, then sets the bits in `set`, on this end, as eventSignal does on an
// event end (event.h). They are the user bits (kSignalUser in object.h), which the kernel never
// changes on a channel; what each means is agreed between the end's holders, who see them through
// objectWaitAsync and objectSignals like the kernel's own. The far end is not told. Requires
// kSignal. Never waits. kInvalid if either names a bit outside kSignalUser.
SystemCall SystemCallError channelSignal(ChannelHandle channel, uint32_t clear, uint32_t set);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/channel.calls.h>
