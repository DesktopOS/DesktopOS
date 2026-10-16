/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Channels
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/channel.h>
#include <stddef.h>

namespace desktop::base {

class ChannelRef;

// An owned channel end. Closing it tells the far end nobody is left: reads there throw
// PeerClosedException instead of NotReadyException.
using Channel = Owned<ChannelRef>;

// Declared here and defined after the class, since holding two Channels by value needs a complete
// type.
struct ChannelPair;

// A bidirectional transport for bytes and handles, the only way a process obtains anything it was
// not created with. Most programs use it through <base/rpc/client.h> and <base/rpc/server.h>.
class ChannelRef : public ObjectRef<ChannelTag, ChannelRef> {
public:
  using ObjectRef::ObjectRef;

  // Writes one message. Every handle must have kTransfer and is moved to the receiver, so send a
  // duplicate to keep one. A message that cannot be delivered in full transfers nothing.
  //
  // At most 65536 bytes and 64 handles. Throws NotReadyException if the far end is full and
  // PeerClosedException if it has closed.
  void write(const void *buffer, size_t bufferSize, const Handle *handles = nullptr,
             size_t numHandles = 0) const {
    check(channelWrite(handle_, buffer, bufferSize, handles, numHandles));
  }

  // Reads one message. Both counts are required: capacity on input, amount used on output.
  //
  // No partial reads: a message too large throws BufferTooSmallException and stays queued, with
  // the counts set to what it needs, so callers can query, allocate and read again.
  //
  // With nothing to read, throws NotReadyException while the far end is open and
  // PeerClosedException once it has closed.
  void read(void *buffer, size_t *bufferSize, HandleInfo *handles, size_t *numHandles) const {
    check(channelRead(handle_, buffer, bufferSize, handles, numHandles));
  }

  // Like read, but returns false when nothing is available instead of throwing, as when draining a
  // channel after a packet. A closed far end still throws.
  bool tryRead(void *buffer, size_t *bufferSize, HandleInfo *handles, size_t *numHandles) const {
    auto error = channelRead(handle_, buffer, bufferSize, handles, numHandles);
    if (error == SystemCallError::kNotReady) {
      return false;
    }

    check(error);
    return true;
  }

  // The far end's object ID, or zero once it is gone. Compared with id() of an end this process
  // holds, it says whether a channel someone handed over leads to that end.
  uint64_t peerId() const { return info().channel.peerId; }

  // A new channel; both ends have every right.
  static ChannelPair create();
};

// Both ends of a new channel. They are identical, so which is which depends only on where each
// goes.
struct ChannelPair {
  Channel first;
  Channel second;
};

inline ChannelPair ChannelRef::create() {
  ChannelHandle first;
  ChannelHandle second;
  check(channelCreate(&first, &second));

  return ChannelPair{Channel(first), Channel(second)};
}
} // namespace desktop::base
