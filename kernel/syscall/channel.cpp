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

  // Validate both out parameters before creating anything, as processCreate does: an end whose
  // handle could not be reported would leak.
  if (!isWritable(space, channel0) || !isWritable(space, channel1)) {
    return SystemCallError::kFault;
  }

  ChannelRef end0;
  ChannelRef end1;
  Channel::create(end0, end1);

  // Both ends and the state they share, charged once, to the first end.
  if (!chargeCreated(caller, *end0, 2 * sizeof(Channel) + sizeof(ChannelCore))) {
    return SystemCallError::kNoMemory;
  }

  auto first = caller.handles().add(end0, ChannelRights::kAll);

  // Both handles or neither, as in processCreate: a caller given one end and an error could not
  // release the other.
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

  // Both counts are read and written, so validate both before reading either.
  if (!isWritable(space, bufferSize) || !isWritable(space, numHandles)) {
    return SystemCallError::kFault;
  }

  size_t maxSize;
  size_t maxHandles;
  if (!space.copyOut(&maxSize, bufferSize, sizeof(maxSize)) ||
      !space.copyOut(&maxHandles, numHandles, sizeof(maxHandles))) {
    return SystemCallError::kFault;
  }

  // Only validate as much as a message could fill. Faulting in the rest of a larger buffer would be
  // work done because user mode chose a big number.
  auto provedSize = std::min(maxSize, Channel::kMaxMessageSize);
  auto provedHandles = std::min(maxHandles, Channel::kMaxMessageHandles);

  if ((provedSize && !isWritable(space, buffer, provedSize)) ||
      (provedHandles && !isWritable(space, handles, provedHandles * sizeof(HandleInfo)))) {
    return SystemCallError::kFault;
  }

  ChannelRights rights;
  auto target = caller.handles().lookup<Channel>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, ChannelRights::kRead)) {
    return SystemCallError::kAccessDenied;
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
    return SystemCallError::kPeerClosed;

  case Channel::ReceiveResult::kTooLarge:
    // Partial reads are not allowed, so the message stays queued. The caller receives the sizes
    // needed to read it, which is how a caller sizes its buffer.
    space.copyIn(bufferSize, &size, sizeof(size));
    space.copyIn(numHandles, &count, sizeof(count));
    return SystemCallError::kBufferTooSmall;
  }

  // Read each handle's object and rights before the install below, since addAll moves the
  // references out of the message.
  //
  // reserved is written explicitly: this array is copied to the caller, and an unwritten field
  // would leak kernel stack contents.
  HandleInfo values[Channel::kMaxMessageHandles];
  for (size_t i = 0; i < count; ++i) {
    values[i].type = message.handles[i].object->type();
    values[i].rights = message.handles[i].rights;
    values[i].reserved = 0;
  }

  // Install the message's handles with the rights they left the sender with. The only step that can
  // fail, and it fails without installing any, so the whole message is returned and its handles are
  // not lost when the caller's table is full.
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

  // The payload's only copy, straight from the queue into the caller's buffer.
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

  // Pointers describing no bytes are not validated, so a message with no payload or no handles can
  // pass null for the one it lacks.
  if ((bufferSize && !isReadable(space, buffer, bufferSize)) ||
      (numHandles && !isReadable(space, handles, numHandles * sizeof(Handle)))) {
    return SystemCallError::kFault;
  }

  ChannelRights rights;
  auto target = caller.handles().lookup<Channel>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, ChannelRights::kWrite)) {
    return SystemCallError::kAccessDenied;
  }

  // Copied out of user memory, as portSend does, so a handle cannot change after it is checked.
  Handle named[Channel::kMaxMessageHandles];
  if (numHandles && !space.copyOut(named, handles, numHandles * sizeof(Handle))) {
    return SystemCallError::kFault;
  }

  handle slots[Channel::kMaxMessageHandles];
  for (size_t i = 0; i < numHandles; ++i) {
    // A reserved handle refers to what the sender is running in, not a slot it holds, so there is
    // nothing to move; on the receiving side the value would mean the receiver's own process. To
    // send its own process, a sender duplicates the reserved handle and sends that.
    if (isReserved(named[i])) {
      return SystemCallError::kInvalid;
    }

    slots[i] = slotOf(named[i]);
    if (!slots[i]) {
      return SystemCallError::kBadFile;
    }
  }

  ChannelMessage message;

  // Charged to the writer until the message is read, before anything is allocated for it. Refused
  // rather than queued past the writer's limit: kNoMemory says the writer holds too much, where
  // kNotReady would say the reader has fallen behind.
  if (!message.charge.take(caller.addressSpace().account(),
                           sizeof(ChannelMessage) + bufferSize +
                               numHandles * sizeof(TransferredHandle))) {
    return SystemCallError::kNoMemory;
  }

  // Make room for the handles before queuing, since they are taken under the channel's lock, where
  // nothing may allocate.
  message.handles.resize(numHandles);

  if (bufferSize) {
    // Not zeroed: the copy below overwrites every byte, and a message can be 64 KB.
    message.data = std::make_unique_for_overwrite<uint8_t[]>(bufferSize);
    message.size = bufferSize;

    // The payload's only copy. It lands in the storage it waits in, so it is not copied again
    // before the reader's buffer.
    if (!space.copyOut(message.data.get(), buffer, bufferSize)) {
      return SystemCallError::kFault;
    }
  }

  switch (target->send(std::move(message), caller.handles(), slots, numHandles)) {
  case Channel::SendResult::kWritten:
    return SystemCallError::kSuccess;

  case Channel::SendResult::kPeerClosed:
    return SystemCallError::kPeerClosed;

  // The reader has fallen behind, which the writer can act on; not a failure.
  case Channel::SendResult::kFull:
    return SystemCallError::kNotReady;

  case Channel::SendResult::kNoHandle:
    return SystemCallError::kBadFile;

  case Channel::SendResult::kNoTransferRight:
    return SystemCallError::kAccessDenied;

  // A handle listed twice, or one of this channel's own ends.
  case Channel::SendResult::kRefusedHandle:
    return SystemCallError::kInvalid;
  }

  return SystemCallError::kUnexpected;
}
} // namespace desktop::kernel::syscall
