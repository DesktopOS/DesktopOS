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
  // Deliberately outlives the lock below. A message carries references to whatever was sent with
  // it, and dropping the last one destroys an object, which is arbitrary kernel code -- it may
  // reach a handle table, or another channel, or this lock.
  std::deque<ChannelMessage> abandoned;

  // The same, for telling the far end that this one has gone. See Channel::send: the signal has to
  // happen under the lock and the delivery it produces must not.
  Object::Notifications pending;

  {
    Spinlock::Region lock(core_->lock);
    auto &side = core_->sides[index_];

    // First, and while the lock is held. A writer reaches this end through that pointer and must
    // not find one whose members are on their way out; holding the lock is what makes the two
    // orderly, since a writer that got here first finishes before this line runs.
    side.endpoint = nullptr;

    // What was written to this end and never read. It goes with the end it was addressed to.
    abandoned = std::move(side.messages);
    side.queuedBytes = 0;

    // The far end becomes ready, because from here on a read of it answers immediately: kNotFound
    // rather than kNotReady, for as long as it exists. Without this a reader waiting on a channel
    // whose peer has gone waits forever -- the state changed and nothing said so -- and closing the
    // end a service was reading is exactly what a process exiting does.
    //
    // Reached through the bare pointer under the lock, for the reason send() gives.
    //
    // Once is enough, which is why this is the same counting signal a message sends rather than
    // something that stays. What the wake tells a reader is that the far end has gone, and there is
    // nothing after that for a second one to add.
    if (auto *peer = core_->sides[index_ ^ 1].endpoint) {
      peer->signal(1, INT_MAX, pending);
    }
  }

  pending.flush();
}

void Channel::create(ChannelRef &end0, ChannelRef &end1) {
  // Before either end, because neither constructor may fail once the other exists. This is the
  // only allocation here that can throw, and a request that runs the kernel out of memory has
  // created nothing by the time it says so.
  auto core = std::make_shared<ChannelCore>();

  end0 = (new Channel(core, 0))->makeShared<Channel>();

  // If this one cannot be allocated, the reference above is the only one there is and unwinding
  // through the caller releases it, which takes the first end and then the core with it.
  end1 = (new Channel(std::move(core), 1))->makeShared<Channel>();
}

Channel::ReceiveResult Channel::receive(ChannelMessage &message, size_t maxSize, size_t maxHandles,
                                        size_t &size, size_t &handles) {
  // Claimed before the queue is looked at, so that a message and a signal are always spent
  // together and a later wait counts what is really there. Zero takes a signal only if one is
  // already available, which is what makes this the poll the interface describes.
  if (!wait(0)) {
    // Nothing to read. Which of the two answers that is depends on whether anything could ever
    // arrive, and the far end being gone is what settles it.
    Spinlock::Region lock(core_->lock);
    return core_->sides[index_ ^ 1].endpoint ? ReceiveResult::kEmpty : ReceiveResult::kPeerClosed;
  }

  Spinlock::Region lock(core_->lock);
  auto &side = core_->sides[index_];

  // A claimed signal stands for a message that was queued before it, with one exception: the far
  // end signals this one as it goes, so that a reader waiting on a channel whose peer has just
  // closed wakes up instead of waiting for a message that can no longer come. That signal stands
  // for the end going rather than for anything to read.
  //
  // So an empty queue here is that signal and only that signal, which is what the assertion says.
  // The two arrive in order -- whatever was queued before the close is still ahead of it -- so a
  // reader spends the message signals first and reaches this once there is nothing left.
  if (side.messages.empty()) {
    assert(!core_->sides[index_ ^ 1].endpoint);
    return ReceiveResult::kPeerClosed;
  }

  auto &head = side.messages.front();
  size = head.size;
  handles = head.handles.size();

  // Partial reads are not allowed, so a message that does not fit stays where it is. The signal
  // goes back with it: this reader is giving up its claim, not spending it.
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

  // Outside the lock, and on this end rather than the far one. Nobody can be destroying this end
  // while its own reader is inside a call on it, so this is the one signal that needs nothing said
  // about lifetimes.
  signal(1);
}

Channel::SendResult Channel::send(ChannelMessage &&message, HandleTable &table,
                                  const handle *values, size_t count) {
  // Declared before the lock, so that it is still here to be delivered once the lock has gone.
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
    // Neither end of this channel may travel through it: the message would hold a reference to an
    // end whose core holds the message, which is a cycle that outlives both processes.
    const Object *forbidden[] = {core_->sides[0].endpoint, core_->sides[1].endpoint};

    // The last thing that can fail, and it happens here rather than before the lock so that the
    // sender gives up its handles only once the message is certain to be queued. The room for them
    // was made by the caller, so nothing allocates under the lock.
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

  // Under the lock, unlike a port's, because the far end is reached through a bare pointer and the
  // lock is what says the object is still there. See ChannelSide::endpoint for why that is safe
  // and why taking a reference instead would not be.
  //
  // No cap on the count: what bounds a channel is the queue above, and returnMessage may leave it
  // briefly over that bound with a signal to match.
  side.endpoint->signal(1, INT_MAX, pending);

  // The signal had to happen inside the lock, because the far end is reached through a bare pointer
  // and the lock is what says the object is still there. Delivering what it fired reaches another
  // object's lock, and nothing may hold one while taking another -- so the lock goes first.
  lock.release();
  pending.flush();
  return SendResult::kWritten;
}
} // namespace desktop::kernel
