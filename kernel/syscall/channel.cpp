/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Channel system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <algorithm>
#include <kernel/channel.h>
#include <memory>
#include <utility>

// The kernel side of common-include/base/system/channel.h.
namespace desktop::kernel::syscall {

SystemCallError channelCreate(ChannelHandle *channel0, ChannelHandle *channel1) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Both out parameters before anything is created, for the reason processCreate gives: the
  // handles are the only names for what this makes, so an end that could not be reported is one
  // nothing could ever close.
  if (!isWritable(space, channel0) || !isWritable(space, channel1)) {
    return SystemCallError::kAccess;
  }

  ChannelRef end0;
  ChannelRef end1;
  Channel::create(end0, end1);

  auto first = caller.handles().add(end0, ChannelRights::kAll);

  // Both handles or neither, as processCreate does. A caller left holding one end and an error
  // would have no way to name the other, and so no way to release it.
  handle second;
  try {
    second = caller.handles().add(end1, ChannelRights::kAll);
  } catch (...) {
    caller.handles().remove(first);
    throw;
  }

  auto value0 = ChannelHandle(first);
  auto value1 = ChannelHandle(second);
  space.copyIn(channel0, &value0, sizeof(value0));
  space.copyIn(channel1, &value1, sizeof(value1));

  return SystemCallError::kSuccess;
}

SystemCallError channelRead(ChannelHandle channel, void *buffer, size_t *bufferSize,
                            HandleInfo *handles, size_t *numHandles) {
  auto slot = slotOf(channel);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // The two counts arrive full and leave full, so both are proved writable before either is read.
  if (!isWritable(space, bufferSize) || !isWritable(space, numHandles)) {
    return SystemCallError::kAccess;
  }

  size_t maxSize;
  size_t maxHandles;
  if (!copyFromUserAddressSpace(space.root(), &maxSize, bufferSize, sizeof(maxSize)) ||
      !copyFromUserAddressSpace(space.root(), &maxHandles, numHandles, sizeof(maxHandles))) {
    return SystemCallError::kAccess;
  }

  // Only what a message could occupy is proved. A caller offering more than the largest message
  // there can be is offering more than this will ever write, and faulting the rest of it in would
  // be work done on the strength of a number user mode chose.
  auto provedSize = std::min(maxSize, Channel::kMaxMessageSize);
  auto provedHandles = std::min(maxHandles, Channel::kMaxMessageHandles);

  if ((provedSize && !isWritable(space, buffer, provedSize)) ||
      (provedHandles && !isWritable(space, handles, provedHandles * sizeof(HandleInfo)))) {
    return SystemCallError::kAccess;
  }

  ChannelRights rights;
  auto target = caller.handles().lookup<Channel>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, ChannelRights::kRead)) {
    return SystemCallError::kAccess;
  }

  ChannelMessage message;
  size_t size;
  size_t count;

  switch (target->receive(message, maxSize, maxHandles, size, count)) {
  case Channel::ReceiveResult::kRead:
    break;

  case Channel::ReceiveResult::kEmpty:
    return SystemCallError::kNotReady;

  case Channel::ReceiveResult::kPeerClosed:
    return SystemCallError::kNotFound;

  case Channel::ReceiveResult::kTooLarge:
    // Partial reads are not allowed, so the message is still queued. What comes back is what it
    // would take to read it, which is how a caller that does not know sizes its buffer.
    space.copyIn(bufferSize, &size, sizeof(size));
    space.copyIn(numHandles, &count, sizeof(count));
    return SystemCallError::kOutOfBounds;
  }

  // What each handle names and what it permits, read before the install below rather than after:
  // addAll moves the references out of the message, so by then there is nothing left to ask.
  //
  // reserved is written rather than left alone. What goes out below is this stack, and a field
  // nothing fills is that stack handed to the caller.
  HandleInfo values[Channel::kMaxMessageHandles];
  for (size_t i = 0; i < count; ++i) {
    values[i].type = message.handles[i].object->type();
    values[i].rights = message.handles[i].rights;
    values[i].reserved = 0;
  }

  // The handles the message carries, installed with the rights they left the sender with. This is
  // the one step here that can fail, and it fails without having installed any of them -- so the
  // message goes back whole, and what it carries is not lost to a caller whose table was full.
  handle installed[Channel::kMaxMessageHandles];
  if (count) {
    try {
      caller.handles().addAll(message.handles.data(), count, installed);
    } catch (...) {
      target->returnMessage(std::move(message));
      throw;
    }
  }

  for (size_t i = 0; i < count; ++i) {
    values[i].handle = Handle(installed[i]);
  }

  // The payload's one crossing, straight from where it has been waiting into the caller's buffer.
  if (size) {
    space.copyIn(buffer, message.data.get(), size);
  }

  if (count) {
    space.copyIn(handles, values, count * sizeof(HandleInfo));
  }

  space.copyIn(bufferSize, &size, sizeof(size));
  space.copyIn(numHandles, &count, sizeof(count));

  return SystemCallError::kSuccess;
}

SystemCallError channelWrite(ChannelHandle channel, const void *buffer, size_t bufferSize,
                             const Handle *handles, size_t numHandles) {
  auto slot = slotOf(channel);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if ((bufferSize > Channel::kMaxMessageSize) || (numHandles > Channel::kMaxMessageHandles)) {
    return SystemCallError::kInvalid;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  // Nothing is asked of a pointer that describes no bytes, which is what lets a caller send a
  // message with no payload or no handles by passing null for the one it does not have.
  if ((bufferSize && !isReadable(space, buffer, bufferSize)) ||
      (numHandles && !isReadable(space, handles, numHandles * sizeof(Handle)))) {
    return SystemCallError::kAccess;
  }

  ChannelRights rights;
  auto target = caller.handles().lookup<Channel>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, ChannelRights::kWrite)) {
    return SystemCallError::kAccess;
  }

  // Copied out of user memory rather than read through the pointer, for the reason portSend gives:
  // another thread of the caller can rewrite it at any point, and a handle that changed after it
  // was checked would be a different handle from the one that is taken.
  Handle named[Channel::kMaxMessageHandles];
  if (numHandles &&
      !copyFromUserAddressSpace(space.root(), named, handles, numHandles * sizeof(Handle))) {
    return SystemCallError::kAccess;
  }

  handle slots[Channel::kMaxMessageHandles];
  for (size_t i = 0; i < numHandles; ++i) {
    // A reserved handle names what the sender is inside rather than a slot it holds, so there is
    // nothing here to move out and nothing the receiver could be given -- the value means the
    // receiver's own process on the other side. A sender that means to hand over its own duplicates
    // the reserved handle and sends what it gets back.
    if (isReserved(named[i])) {
      return SystemCallError::kInvalid;
    }

    slots[i] = slotOf(named[i]);
    if (!slots[i]) {
      return SystemCallError::kBadFile;
    }
  }

  ChannelMessage message;

  // Room for the handles before the message is queued, because taking them happens with the
  // channel's lock held and nothing may allocate there.
  message.handles.resize(numHandles);

  if (bufferSize) {
    // Not zeroed on the way out of the allocator. Every byte of it is about to be overwritten by
    // the copy below, and a message can be sixty-four thousand of them.
    message.data = std::make_unique_for_overwrite<uint8_t[]>(bufferSize);
    message.size = bufferSize;

    // The payload's one crossing. It lands in the storage it will wait in, so nothing copies it
    // again between here and the reader's buffer.
    if (!copyFromUserAddressSpace(space.root(), message.data.get(), buffer, bufferSize)) {
      return SystemCallError::kAccess;
    }
  }

  switch (target->send(std::move(message), caller.handles(), slots, numHandles)) {
  case Channel::SendResult::kWritten:
    return SystemCallError::kSuccess;

  case Channel::SendResult::kPeerClosed:
    return SystemCallError::kNotFound;

  // The reader has stopped keeping up, which is the writer's to act on rather than a failure.
  case Channel::SendResult::kFull:
    return SystemCallError::kNotReady;

  case Channel::SendResult::kNoHandle:
    return SystemCallError::kBadFile;

  case Channel::SendResult::kNoTransferRight:
    return SystemCallError::kAccess;

  // One handle named twice, or one of this channel's own ends.
  case Channel::SendResult::kRefusedHandle:
    return SystemCallError::kInvalid;
  }

  return SystemCallError::kUnexpected;
}
} // namespace desktop::kernel::syscall
