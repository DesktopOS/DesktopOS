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

Channel::Channel(ChannelCoreRef core, unsigned index)
    : Object(Kind::kCounting), core_(std::move(core)), index_(index) {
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

    // Wake the far end: from now on a read there returns kNotFound immediately instead of
    // kNotReady. Otherwise a reader waiting on a channel whose peer is gone would wait forever, and
    // a process exiting closes exactly the ends services are reading.
    //
    // Reached through the raw pointer under the lock, as in send().
    //
    // One ordinary counting signal is enough: it tells the reader the far end is gone, and there is
    // nothing more to say after that.
    if (auto *peer = core_->sides[index_ ^ 1].endpoint) {
      peer->signal(1, INT_MAX, pending);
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
  // Claim a signal before looking at the queue, so a message and a signal are always consumed
  // together and later waits count what is really there. A zero timeout only takes an available
  // signal, making this the non-blocking poll the interface describes.
  if (!wait(0)) {
    // Nothing to read. Whether that is kNotReady or kNotFound depends on whether the far end is
    // gone.
    Spinlock::Region lock(core_->lock);
    return core_->sides[index_ ^ 1].endpoint ? ReceiveResult::kEmpty : ReceiveResult::kPeerClosed;
  }

  Spinlock::Region lock(core_->lock);
  auto &side = core_->sides[index_];

  // A claimed signal stands for a message queued before it, with one exception: the far end signals
  // this one as it closes, so a waiting reader wakes instead of waiting for a message that cannot
  // come.
  //
  // So an empty queue here means that close signal, which the assertion checks. Signals arrive in
  // order, so a reader consumes all message signals before reaching the close.
  if (side.messages.empty()) {
    assert(!core_->sides[index_ ^ 1].endpoint);
    return ReceiveResult::kPeerClosed;
  }

  auto &head = side.messages.front();
  size = head.size;
  handles = head.handles.size();

  // Partial reads are not allowed, so a message that does not fit stays queued, and the signal is
  // returned with it.
  if ((size > maxSize) || (handles > maxHandles)) {
    signal(1);
    return ReceiveResult::kTooLarge;
  }

  message = std::move(head);
  side.messages.pop_front();
  side.queuedBytes -= size;

  return ReceiveResult::kRead;
}

void Channel::returnMessage(ChannelMessage &&message) {
  {
    Spinlock::Region lock(core_->lock);
    auto &side = core_->sides[index_];

    side.queuedBytes += message.size;
    side.messages.push_front(std::move(message));
  }

  // Outside the lock, on this end rather than the far one. This end cannot be destroyed while its
  // own reader is inside a call on it, so no lifetime reasoning is needed.
  signal(1);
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

  side.queuedBytes += message.size;
  side.messages.push_back(std::move(message));

  // Signalled under the lock, unlike a port, because the far end is reached through a raw pointer
  // and the lock guarantees it still exists. See ChannelSide::endpoint for why that is safe and why
  // a reference would not be.
  //
  // No cap on the count: the queue bounds the channel, and returnMessage may briefly exceed that
  // bound, with a matching signal.
  side.endpoint->signal(1, INT_MAX, pending);

  // Deliver after releasing the lock: delivery takes another object's lock, and no object lock may
  // be held while taking another.
  lock.release();
  pending.flush();
  return SendResult::kWritten;
}
} // namespace desktop::kernel
