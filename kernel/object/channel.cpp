/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Channel object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <kernel/channel.h>
#include <utility>

namespace desktop::kernel {

// Writable while a message of the largest size fits under both limits, rather than any message:
// a writer refused for a full queue waits for this, and once woken a write of any size fits unless
// another writer took the room first. Waking it for room that only a smaller message fits would
// let it find the queue full again and wait on a signal that is already set.
bool Channel::hasRoom(const ChannelSide &side) {
  return (side.messages.size() < kMaxMessages) &&
         ((side.queuedBytes + kMaxMessageSize) <= kMaxQueuedBytes);
}

// Writable from the start: the peer is created next, and nothing can name this end before it is.
Channel::Channel(ChannelCoreRef core, unsigned index)
    : Object(Wait::kNone, kSignalReady | kSignalWritable | kSignalPeerClosed, kSignalWritable),
      core_(std::move(core)), index_(index) {
  Spinlock::Region lock(core_->lock);
  core_->sides[index_].endpoint = this;
}

Channel::~Channel() {
  // Outlives the lock below. Messages hold references to the handles sent with them, and dropping
  // the last one runs a destructor, which is arbitrary kernel code that may reach a handle table,
  // another channel, or this lock.
  std::deque<ChannelMessage> abandoned;

  // Likewise for notifying the far end that this one is gone: the signal must happen under the lock
  // and its delivery must not (see Channel::send).
  Object::Notifications pending;

  {
    Spinlock::Region lock(core_->lock);
    auto &side = core_->sides[index_];

    // Cleared first, under the lock. A writer reaches this end through this pointer and must not
    // find it being destroyed; the lock ensures a writer that got here first finishes before this
    // runs.
    side.endpoint = nullptr;

    // Unread messages addressed to this end go with it.
    abandoned = std::move(side.messages);
    side.queuedBytes = 0;

    // Tell the far end: once its queue is empty, a read there returns kNotFound immediately
    // instead of kNotReady. Otherwise a reader waiting on a channel whose peer is gone would wait
    // forever, and a process exiting closes exactly the ends services are reading.
    //
    // Reached through the raw pointer under the lock, as in send().
    //
    // Nothing the peer writes can be delivered any more, so it is no longer writable either.
    if (auto *peer = core_->sides[index_ ^ 1].endpoint) {
      peer->changeSignals(kSignalWritable, kSignalPeerClosed, pending);
    }
  }

  pending.flush();
}

void Channel::create(ChannelRef &end0, ChannelRef &end1) {
  // Created before either end, since neither constructor may fail once the other exists. This is
  // the only allocation here that can throw, so running out of memory creates nothing.
  auto core = std::make_shared<ChannelCore>();

  end0 = (new Channel(core, 0))->makeShared<Channel>();

  // If this allocation fails, unwinding releases the only reference to the first end, and the core
  // with it.
  end1 = (new Channel(std::move(core), 1))->makeShared<Channel>();
}

Channel::ReceiveResult Channel::receive(ChannelMessage &message, size_t maxSize, size_t maxHandles,
                                        size_t &size, size_t &handles) {
  // Declared before the lock so it outlives it and can be delivered afterwards.
  Object::Notifications pending;

  Spinlock::Region lock(core_->lock);
  auto &side = core_->sides[index_];

  // Nothing to read. Whether that is kNotReady or kPeerClosed depends on whether the far end is
  // gone.
  if (side.messages.empty()) {
    return core_->sides[index_ ^ 1].endpoint ? ReceiveResult::kEmpty : ReceiveResult::kPeerClosed;
  }

  auto &head = side.messages.front();
  size = head.size;
  handles = head.handles.size();

  // Partial reads are not allowed, so a message that does not fit stays queued.
  if ((size > maxSize) || (handles > maxHandles)) {
    return ReceiveResult::kTooLarge;
  }

  auto hadRoom = hasRoom(side);
  message = std::move(head);
  side.messages.pop_front();
  side.queuedBytes -= size;

  // The queue is this end's, and its signals follow it under the same lock.
  changeSignals(side.messages.empty() ? kSignalReady : 0, 0, side.messages.size(), pending);

  // It is also the queue the peer writes into, so taking from it can make room for the peer.
  if (auto *peer = core_->sides[index_ ^ 1].endpoint; peer && !hadRoom && hasRoom(side)) {
    peer->changeSignals(0, kSignalWritable, pending);
  }

  // Deliver after releasing the lock, as send() does.
  lock.release();
  pending.flush();
  return ReceiveResult::kRead;
}

void Channel::returnMessage(ChannelMessage &&message) {
  Object::Notifications pending;

  {
    Spinlock::Region lock(core_->lock);
    auto &side = core_->sides[index_];

    auto hadRoom = hasRoom(side);
    side.queuedBytes += message.size;
    side.messages.push_front(std::move(message));

    // On this end rather than the far one. This end cannot be destroyed while its own reader is
    // inside a call on it, so no lifetime reasoning is needed.
    changeSignals(0, kSignalReady, side.messages.size(), pending);

    // The peer may have filled the room the message left while it was out.
    if (auto *peer = core_->sides[index_ ^ 1].endpoint; peer && hadRoom && !hasRoom(side)) {
      peer->changeSignals(kSignalWritable, 0, pending);
    }
  }

  pending.flush();
}

Channel::SendResult Channel::send(ChannelMessage &&message, HandleTable &table,
                                  const handle *values, size_t count) {
  // Declared before the lock so it outlives it and can be delivered afterwards.
  Object::Notifications pending;

  Spinlock::Region lock(core_->lock);
  auto &side = core_->sides[index_ ^ 1];

  if (!side.endpoint) {
    return SendResult::kPeerClosed;
  }

  if ((side.messages.size() >= kMaxMessages) ||
      ((side.queuedBytes + message.size) > kMaxQueuedBytes)) {
    return SendResult::kFull;
  }

  if (count) {
    // Neither end of this channel may be sent through it: the message would reference an end whose
    // core holds the message, a cycle that would outlive both processes.
    const Object *forbidden[] = {core_->sides[0].endpoint, core_->sides[1].endpoint};

    // The last step that can fail. Done under the lock so the sender only gives up its handles once
    // the message is certain to be queued. The caller already reserved room, so nothing allocates
    // under the lock.
    switch (table.take(values, count, message.handles.data(), forbidden, 2)) {
    case HandleTable::TakeResult::kTaken:
      break;

    case HandleTable::TakeResult::kNoHandle:
      return SendResult::kNoHandle;

    case HandleTable::TakeResult::kNoTransferRight:
      return SendResult::kNoTransferRight;

    case HandleTable::TakeResult::kRefused:
      return SendResult::kRefusedHandle;
    }
  }

  auto hadRoom = hasRoom(side);
  side.queuedBytes += message.size;
  side.messages.push_back(std::move(message));

  // This end is a writer of the far queue, so filling it ends this end's room.
  if (hadRoom && !hasRoom(side)) {
    changeSignals(kSignalWritable, 0, pending);
  }

  // Signalled under the lock, unlike a port, because the far end is reached through a raw pointer
  // and the lock guarantees it still exists. See ChannelSide::endpoint for why that is safe and why
  // a reference would not be.
  side.endpoint->changeSignals(0, kSignalReady, side.messages.size(), pending);

  // Deliver after releasing the lock: delivery takes another object's lock, and no object lock may
  // be held while taking another.
  lock.release();
  pending.flush();
  return SendResult::kWritten;
}
} // namespace desktop::kernel
