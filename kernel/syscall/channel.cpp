/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Channel system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#include "syscall_int.h"
#include <algorithm>
#include <kernel/channel.h>
#include <kernel/port.h>
#include <memory>
#include <new>
#include <utility>

// The kernel side of common-include/base/system/channel.h.
namespace desktop::kernel::syscall {

namespace {

SystemCallError sendError(Channel::SendResult result) {
  switch (result) {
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

// A message being written, checked and copied in from the caller, ready for Channel::send or
// Channel::call.
struct Outgoing {
  ChannelRef target;
  ChannelMessage message;
  handle slots[Channel::kMaxMessageHandles];
  size_t count = 0;
};

// Everything channelWrite checks and copies before queuing. `rights` are what the handle must
// carry.
SystemCallError prepare(Process &caller, ChannelHandle channel, ChannelRights needed,
                        const void *buffer, size_t bufferSize, const Handle *handles,
                        size_t numHandles, Outgoing &out) {
  auto slot = slotOf(channel);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  if ((bufferSize > Channel::kMaxMessageSize) || (numHandles > Channel::kMaxMessageHandles)) {
    return SystemCallError::kInvalid;
  }

  auto &space = caller.addressSpace();

  // Pointers describing no bytes are not validated, so a message with no payload or no handles can
  // pass null for the one it lacks.
  if ((bufferSize && !isReadable(space, buffer, bufferSize)) ||
      (numHandles && !isReadable(space, handles, numHandles * sizeof(Handle)))) {
    return SystemCallError::kFault;
  }

  ChannelRights rights;
  out.target = caller.handles().lookup<Channel>(slot, rights);
  if (!out.target) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(rights, needed)) {
    return SystemCallError::kAccessDenied;
  }

  // Copied out of user memory, as portSend does, so a handle cannot change after it is checked.
  Handle named[Channel::kMaxMessageHandles];
  if (numHandles && !space.copyOut(named, handles, numHandles * sizeof(Handle))) {
    return SystemCallError::kFault;
  }

  for (size_t i = 0; i < numHandles; ++i) {
    // A reserved handle refers to what the sender is running in, not a slot it holds, so there is
    // nothing to move; on the receiving side the value would mean the receiver's own process. To
    // send its own process, a sender duplicates the reserved handle and sends that.
    if (isReserved(named[i])) {
      return SystemCallError::kInvalid;
    }

    out.slots[i] = slotOf(named[i]);
    if (!out.slots[i]) {
      return SystemCallError::kBadFile;
    }
  }
  out.count = numHandles;

  auto &message = out.message;

  // Charged to the writer until the message is read, before anything is allocated for it. Refused
  // rather than queued past the writer's limit: kNoMemory says the writer holds too much, where
  // kNotReady would say the reader has fallen behind.
  if (!message.charge.take(space.account(), sizeof(ChannelMessage) + bufferSize +
                                                numHandles * sizeof(TransferredHandle))) {
    return SystemCallError::kNoMemory;
  }

  // Make room for the handles before queuing, since they are taken under the channel's lock, where
  // nothing may allocate.
  message.handles.resize(numHandles);

  if (bufferSize) {
    // Not zeroed: the copy below overwrites every byte, and a message can be 64 KB.
    message.data = std::make_shared_for_overwrite<uint8_t[]>(bufferSize);
    message.size = bufferSize;

    // The payload's only copy. It lands in the storage it waits in, so it is not copied again
    // before the reader's buffer.
    if (!space.copyOut(message.data.get(), buffer, bufferSize)) {
      return SystemCallError::kFault;
    }
  }

  return SystemCallError::kSuccess;
}

// Installs a received message's handles in the caller's table and copies `copied` bytes of its
// payload out from its offset, as channelRead delivers it. The caller has checked that it fits.
void deliver(Process &caller, ChannelMessage &message, size_t copied, void *buffer,
             HandleInfo *handles, const ChannelRef &target) {
  auto &space = caller.addressSpace();
  auto count = message.handles.size();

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
  // fail, and it fails without installing any, so a queued message is returned whole and its
  // handles are not lost when the caller's table is full. A reply has no queue to go back to, and
  // its handles close with it.
  handle installed[Channel::kMaxMessageHandles];
  if (count) {
    try {
      caller.handles().addAll(message.handles.data(), count, installed);
    } catch (...) {
      if (target) {
        target->returnMessage(std::move(message));
      }
      throw;
    }
  }

  for (size_t i = 0; i < count; ++i) {
    values[i].handle = Handle(installed[i]);
  }

  // The payload's only copy, straight from the queue into the caller's buffer.
  if (copied) {
    space.copyIn(buffer, message.data.get() + message.offset, copied);
  }

  if (count) {
    space.copyIn(handles, values, count * sizeof(HandleInfo));
  }
}
} // namespace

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
  size_t copied;
  size_t size;
  size_t count;
  uint32_t signals;

  switch (target->receive(message, maxSize, maxHandles, ChannelReadMode::kWhole, copied, size,
                          count, signals)) {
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

  deliver(caller, message, copied, buffer, handles, target);

  space.copyIn(bufferSize, &size, sizeof(size));
  space.copyIn(numHandles, &count, sizeof(count));

  return SystemCallError::kSuccess;
}

SystemCallError channelReceive(ChannelHandle channel, ChannelReceiveArguments *arguments) {
  auto slot = slotOf(channel);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, arguments)) {
    return SystemCallError::kFault;
  }

  ChannelReceiveArguments taken;
  if (!space.copyOut(&taken, arguments, sizeof(taken))) {
    return SystemCallError::kFault;
  }

  switch (taken.mode) {
  case ChannelReadMode::kWhole:
  case ChannelReadMode::kPeek:
  case ChannelReadMode::kPartial:
  case ChannelReadMode::kTruncate:
    break;

  default:
    return SystemCallError::kInvalid;
  }

  // Only validate as much as a message could fill, as channelRead does.
  auto provedSize = std::min(taken.size, Channel::kMaxMessageSize);
  auto provedHandles = std::min(taken.handleCount, Channel::kMaxMessageHandles);
  if ((provedSize && !isWritable(space, taken.bytes, provedSize)) ||
      (provedHandles && !isWritable(space, taken.handles, provedHandles * sizeof(HandleInfo)))) {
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
  size_t copied = 0;
  size_t size = 0;
  size_t count = 0;
  uint32_t signals = 0;
  auto result =
      target->receive(message, provedSize, provedHandles, taken.mode, copied, size, count, signals);

  switch (result) {
  case Channel::ReceiveResult::kEmpty:
    return SystemCallError::kNotReady;

  case Channel::ReceiveResult::kPeerClosed:
    return SystemCallError::kPeerClosed;

  case Channel::ReceiveResult::kTooLarge:
  case Channel::ReceiveResult::kRead:
    break;
  }

  taken.signals = signals;
  taken.messageSize = size;
  taken.messageHandles = count;
  taken.size = 0;
  taken.handleCount = 0;

  if (result == Channel::ReceiveResult::kRead) {
    // Counted first, since delivering moves the handles out. A peek or partial read took none.
    taken.handleCount = message.handles.size();
    deliver(caller, message, copied, taken.bytes, taken.handles, target);
    taken.size = copied;
  }

  space.copyIn(arguments, &taken, sizeof(taken));
  return (result == Channel::ReceiveResult::kRead) ? SystemCallError::kSuccess
                                                   : SystemCallError::kBufferTooSmall;
}

SystemCallError channelWrite(ChannelHandle channel, const void *buffer, size_t bufferSize,
                             const Handle *handles, size_t numHandles) {
  auto &caller = *currentProcess();
  Outgoing out;
  if (auto error = prepare(caller, channel, ChannelRights::kWrite, buffer, bufferSize, handles,
                           numHandles, out);
      error != SystemCallError::kSuccess) {
    return error;
  }

  return sendError(
      out.target->send(std::move(out.message), caller.handles(), out.slots, out.count));
}

SystemCallError channelCall(ChannelHandle channel, ChannelCallArguments *call, uint64_t deadline) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, call)) {
    return SystemCallError::kFault;
  }

  ChannelCallArguments arguments;
  if (!space.copyOut(&arguments, call, sizeof(arguments))) {
    return SystemCallError::kFault;
  }

  // Only validate as much as a reply could fill, as channelRead does.
  auto provedSize = std::min(arguments.replySize, Channel::kMaxMessageSize);
  auto provedHandles = std::min(arguments.replyHandleCount, Channel::kMaxMessageHandles);
  if ((provedSize && !isWritable(space, arguments.replyBytes, provedSize)) ||
      (provedHandles &&
       !isWritable(space, arguments.replyHandles, provedHandles * sizeof(HandleInfo)))) {
    return SystemCallError::kFault;
  }

  uint32_t txid = 0;
  if ((arguments.size < sizeof(txid)) || !isReadable(space, arguments.bytes, sizeof(txid)) ||
      !space.copyOut(&txid, arguments.bytes, sizeof(txid))) {
    return (arguments.size < sizeof(txid)) ? SystemCallError::kInvalid : SystemCallError::kFault;
  }
  if (!txid) {
    return SystemCallError::kInvalid;
  }

  Outgoing out;
  if (auto error =
          prepare(caller, channel, ChannelRights::kRead | ChannelRights::kWrite, arguments.bytes,
                  arguments.size, arguments.handles, arguments.handleCount, out);
      error != SystemCallError::kSuccess) {
    return error;
  }

  auto &thread = *currentThread();
  ChannelCaller waiting;
  waiting.txid = txid;
  waiting.wake = SemaphoreRef(&thread.parking());

  // The caller blocks next, so the far end's thread can have this processor.
  Thread::Handoff handoff;

  if (auto error = sendError(out.target->call(std::move(out.message), caller.handles(), out.slots,
                                              out.count, waiting));
      error != SystemCallError::kSuccess) {
    return error;
  }

  // Reported at once, so the caller knows its handles are gone however this ends.
  uint32_t written = 1;
  space.copyIn(&call->written, &written, sizeof(written));

  // A wake this call cannot account for is a futex's or an earlier call's whose waker was late; the
  // state decides.
  auto state = ChannelCaller::State::kWaiting;
  for (;;) {
    auto woken = thread.parking().wait(timeoutFor(deadline));
    state = out.target->callState(waiting);
    if (state != ChannelCaller::State::kWaiting) {
      break;
    }
    if (woken) {
      continue;
    }

    // The deadline passed, or the thread is being terminated. The record is allocated only now, so
    // a call answered in time allocates nothing for it.
    std::unique_ptr<ChannelCaller> tombstone(new (std::nothrow) ChannelCaller);
    state = out.target->abandonCall(waiting, std::move(tombstone));
    if (state == ChannelCaller::State::kWaiting) {
      return SystemCallError::kTimedOut;
    }
    break;
  }

  if (state == ChannelCaller::State::kPeerClosed) {
    return SystemCallError::kPeerClosed;
  }

  auto &reply = waiting.reply;
  auto size = reply.size;
  auto count = reply.handles.size();
  space.copyIn(&call->replySize, &size, sizeof(size));
  space.copyIn(&call->replyHandleCount, &count, sizeof(count));

  // Discarded rather than kept, since nothing could read it later: it was never queued.
  if ((size > arguments.replySize) || (count > arguments.replyHandleCount)) {
    return SystemCallError::kBufferTooSmall;
  }

  deliver(caller, reply, size, arguments.replyBytes, arguments.replyHandles, nullptr);
  return SystemCallError::kSuccess;
}

SystemCallError channelWriteWait(ChannelHandle channel, ChannelWriteWaitArguments *call) {
  auto &caller = *currentProcess();
  auto &space = caller.addressSpace();

  if (!isWritable(space, call)) {
    return SystemCallError::kFault;
  }

  ChannelWriteWaitArguments arguments;
  if (!space.copyOut(&arguments, call, sizeof(arguments))) {
    return SystemCallError::kFault;
  }

  // portWait's checks, all made before the write, so a wait that could not be made is reported
  // with the message unwritten.
  size_t requested = 0;
  if (auto error = readCapacity(space, &call->count, Port::kMaxBatch, requested);
      error != SystemCallError::kSuccess) {
    return error;
  }

  if (!isWritable(space, arguments.packets, requested * sizeof(*arguments.packets))) {
    return SystemCallError::kFault;
  }

  auto portSlot = slotOf(arguments.port);
  if (!portSlot) {
    return SystemCallError::kBadFile;
  }

  PortRights portRights;
  auto port = caller.handles().lookup<Port>(portSlot, portRights);
  if (!port) {
    return SystemCallError::kBadFile;
  }

  if (!hasRights(portRights, PortRights::kWait)) {
    return SystemCallError::kAccessDenied;
  }

  auto timeout = timeoutFor(arguments.deadline);

  Outgoing out;
  if (auto error = prepare(caller, channel, ChannelRights::kWrite, arguments.bytes, arguments.size,
                           arguments.handles, arguments.handleCount, out);
      error != SystemCallError::kSuccess) {
    return error;
  }

  // The caller waits next, so the far end's thread can have this processor.
  Thread::Handoff handoff;

  if (auto error = sendError(
          out.target->send(std::move(out.message), caller.handles(), out.slots, out.count));
      error != SystemCallError::kSuccess) {
    return error;
  }

  // Reported at once, as channelCall does.
  uint32_t written = 1;
  space.copyIn(&call->written, &written, sizeof(written));

  return waitForPackets(*port, arguments.packets, requested, &call->count, timeout);
}

SystemCallError channelSignal(ChannelHandle channel, uint32_t clear, uint32_t set) {
  // Programs change only the bits whose meaning they agree on; the kernel owns the rest.
  if ((clear | set) & ~kSignalUser) {
    return SystemCallError::kInvalid;
  }

  auto slot = slotOf(channel);
  if (!slot) {
    return SystemCallError::kBadFile;
  }

  ChannelRights rights;
  auto target = currentProcess()->handles().lookup<Channel>(slot, rights);
  if (!target) {
    return SystemCallError::kBadFile;
  }
  if (!hasRights(rights, ChannelRights::kSignal)) {
    return SystemCallError::kAccessDenied;
  }

  target->changeUser(clear, set);
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel::syscall
