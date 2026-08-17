/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// One end of a channel, held by whoever will close it. Closing it is what tells the far end that
// nobody is left: a read there becomes NotFoundException rather than NotReadyException.
using Channel = Owned<ChannelRef>;

// Declared here and defined below the class, since holding two Channels by value is what needs one
// of them to be a complete type.
struct ChannelPair;

// A bidirectional transport for bytes and handles, and the only way a process comes to hold
// anything it was not created with. <base/rpc/client.h> and <base/rpc/server.h> are what most
// programs speak over one.
class ChannelRef : public ObjectRef<ChannelTag, ChannelRef> {
public:
  using ObjectRef::ObjectRef;

  // Writes one message. Every handle must carry kTransfer and is moved to the receiver -- the
  // sender does not hold it afterwards -- so a caller that means to keep one sends a duplicate.
  // A message that cannot be delivered in full transfers nothing.
  //
  // The buffer may not exceed 65536 bytes and the handles may not exceed 64. A full far end is
  // NotReadyException, and one that has closed is NotFoundException.
  void write(const void *buffer, size_t bufferSize, const Handle *handles = nullptr,
             size_t numHandles = 0) const {
    check(channelWrite(handle_, buffer, bufferSize, handles, numHandles));
  }

  // Reads one message. Both counts say how much room there is on the way in and how much was used
  // on the way out, and both are required.
  //
  // Partial reads do not happen. A message too large for what was supplied is OutOfBoundsException
  // and stays where it is, with the two counts overwritten by what it needs -- so a caller that
  // does not know what is coming asks once, allocates, and asks again.
  //
  // Nothing to read is NotReadyException while the far end is open and NotFoundException once it
  // has closed, which is the difference between nothing yet and nobody left.
  void read(void *buffer, size_t *bufferSize, HandleInfo *handles, size_t *numHandles) const {
    check(channelRead(handle_, buffer, bufferSize, handles, numHandles));
  }

  // The same, answering false when there is nothing to read yet rather than raising, which is what
  // a caller draining a channel after a packet wants. A far end that has closed still raises: there
  // is a difference between asking again later and never asking again.
  bool tryRead(void *buffer, size_t *bufferSize, HandleInfo *handles, size_t *numHandles) const {
    auto error = channelRead(handle_, buffer, bufferSize, handles, numHandles);
    if (error == SystemCallError::kNotReady) {
      return false;
    }

    check(error);
    return true;
  }

  // A new channel. Both ends carry every right a channel handle can.
  static ChannelPair create();
};

// Both ends of a new channel. They are alike -- same rights, same semantics -- so which is which is
// decided by what each is given to.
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
