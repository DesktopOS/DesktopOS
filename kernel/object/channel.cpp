/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Channel object
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <algorithm>
#include <kernel/channel.h>
#include <string.h>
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
    : Object(Wait::kNone, kSignalReady | kSignalWritable | kSignalPeerClosed | kSignalUser,
             kSignalWritable),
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

  // Abandoned calls' records on either side, which nothing will answer now. Freed after the lock.
  boost::intrusive::list<ChannelCaller> tombstones;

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

    // Calls through the far end waiting for a reply from this one will not get it. Their threads
    // are woken under the lock, since a record may be gone as soon as its state is seen; the
    // semaphore's lock nests inside this one as an end's object lock does. Calls through this end
    // hold a reference to it while they wait, so only abandoned ones can remain here.
    for (auto *callers : {&core_->sides[index_ ^ 1].callers, &side.callers}) {
      while (!callers->empty()) {
        auto &caller = callers->front();
        callers->pop_front();
        if (caller.abandoned) {
          tombstones.push_back(caller);
          continue;
        }
        caller.state = ChannelCaller::State::kPeerClosed;
        caller.wake->release();
      }
    }
  }

  pending.flush();
  tombstones.clear_and_dispose([](ChannelCaller *caller) { delete caller; });
}

void Channel::fillInfo(ObjectInfo &info) {
  // Under the lock, the far end cannot finish being destroyed, and its ID is only an atomic; see
  // ChannelSide::endpoint.
  Spinlock::Region lock(core_->lock);
  auto *peer = core_->sides[index_ ^ 1].endpoint;
  info.channel.peerId = peer ? peer->id() : 0;

  const auto &side = core_->sides[index_];
  info.channel.queuedMessages = side.messages.size();
  info.channel.queuedBytes = side.queuedBytes;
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
                                        ChannelReadMode mode, size_t &copied, size_t &size,
                                        size_t &handles, uint32_t &signals) {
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
  size = head.remaining();
  handles = head.handles.size();

  // A copy that leaves the message queued shares its payload; the reader copies from it after the
  // lock is released.
  if (mode == ChannelReadMode::kPeek) {
    message.data = head.data;
    message.offset = head.offset;
    copied = std::min(size, maxSize);
    signals = this->signals();
    return ReceiveResult::kRead;
  }

  // A message with handles is never split, since the handles cannot go with only part of it. A
  // mark, a message with neither bytes nor handles, has nothing a partial read could take.
  if ((mode == ChannelReadMode::kPartial) && !handles && (size > maxSize || !size)) {
    message.data = head.data;
    message.offset = head.offset;
    copied = maxSize;
    signals = this->signals();
    if (!size) {
      copied = 0;
      return ReceiveResult::kRead;
    }

    auto hadRoom = hasRoom(side);
    head.offset += maxSize;
    side.queuedBytes -= maxSize;
    if (auto *peer = core_->sides[index_ ^ 1].endpoint; peer && !hadRoom && hasRoom(side)) {
      peer->changeSignals(0, kSignalWritable, pending);
    }

    lock.release();
    pending.flush();
    return ReceiveResult::kRead;
  }

  // A message that must be taken whole and does not fit stays queued.
  if ((handles > maxHandles) || ((mode != ChannelReadMode::kTruncate) && (size > maxSize))) {
    return ReceiveResult::kTooLarge;
  }

  auto hadRoom = hasRoom(side);
  message = std::move(head);
  side.messages.pop_front();
  side.queuedBytes -= size;
  copied = std::min(size, maxSize);

  // The queue is this end's, and its signals follow it under the same lock.
  signals =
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
    side.queuedBytes += message.remaining();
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
  return deliver(std::move(message), table, values, count, nullptr);
}

Channel::SendResult Channel::call(ChannelMessage &&message, HandleTable &table,
                                  const handle *values, size_t count, ChannelCaller &caller) {
  return deliver(std::move(message), table, values, count, &caller);
}

Channel::SendResult Channel::deliver(ChannelMessage &&message, HandleTable &table,
                                     const handle *values, size_t count, ChannelCaller *caller) {
  // Declared before the lock so they outlive it and can be delivered or destroyed afterwards: a
  // reply to an abandoned call is dropped, and dropping it releases handles, which runs arbitrary
  // destructors.
  Object::Notifications pending;
  SemaphoreRef wake;
  std::unique_ptr<ChannelCaller> abandoned;
  ChannelMessage discarded;

  Spinlock::Region lock(core_->lock);
  auto &side = core_->sides[index_ ^ 1];

  if (!side.endpoint) {
    return SendResult::kPeerClosed;
  }

  // A reply to a call waiting at the far end goes to that call rather than the queue, so the
  // queue's limits do not apply to it.
  ChannelCaller *answered = nullptr;
  if ((message.size >= sizeof(uint32_t)) && !side.callers.empty()) {
    uint32_t txid;
    memcpy(&txid, message.data.get(), sizeof(txid));
    for (auto &waiting : side.callers) {
      if (waiting.txid == txid) {
        answered = &waiting;
        break;
      }
    }
  }

  if (!answered && ((side.messages.size() >= kMaxMessages) ||
                    ((side.queuedBytes + message.size) > kMaxQueuedBytes))) {
    return SendResult::kFull;
  }

  // Queued before the handles are taken: growing the queue needs memory, which can run out, and
  // handles once taken cannot be given back. Nothing sees the queue until the lock is released, so
  // a refused handle below takes the message out again unseen.
  auto hadRoom = hasRoom(side);
  auto *sent = &message;
  if (!answered) {
    side.messages.push_back(std::move(message));
    sent = &side.messages.back();
  }

  if (count) {
    // Neither end of this channel may be sent through it: the message would reference an end whose
    // core holds the message, a cycle that would outlive both processes.
    const Object *forbidden[] = {core_->sides[0].endpoint, core_->sides[1].endpoint};

    // The last step that can fail. Done under the lock so the sender only gives up its handles once
    // the message is certain to be delivered. The caller already reserved room for them.
    auto refused = SendResult::kWritten;
    switch (table.take(values, count, sent->handles.data(), forbidden, 2)) {
    case HandleTable::TakeResult::kTaken:
      break;

    case HandleTable::TakeResult::kNoHandle:
      refused = SendResult::kNoHandle;
      break;

    case HandleTable::TakeResult::kNoTransferRight:
      refused = SendResult::kNoTransferRight;
      break;

    case HandleTable::TakeResult::kRefused:
      refused = SendResult::kRefusedHandle;
      break;
    }

    if (refused != SendResult::kWritten) {
      // Back to the sender, which destroys it after the lock.
      if (!answered) {
        message = std::move(side.messages.back());
        side.messages.pop_back();
      }
      return refused;
    }
  }

  // Registered with the write, under the same lock, so the reply finds it however soon it comes.
  // Only once nothing can fail: the record is in the calling thread's frame, which a failure
  // returns through.
  if (caller) {
    core_->sides[index_].callers.push_back(*caller);
  }

  if (answered) {
    side.callers.erase(side.callers.iterator_to(*answered));
    if (answered->abandoned) {
      abandoned.reset(answered);
      discarded = std::move(message);
    } else {
      answered->reply = std::move(message);
      answered->state = ChannelCaller::State::kAnswered;
      wake = answered->wake;
    }

    lock.release();
    if (wake) {
      wake->release();
    }
    return SendResult::kWritten;
  }

  side.queuedBytes += sent->size;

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

bool Channel::post(ChannelMessage &&message) {
  Object::Notifications pending;

  // Outlives the lock, as in deliver: a message that cannot be delivered is dropped with its
  // handles, whose destructors are arbitrary kernel code.
  ChannelMessage dropped;

  {
    Spinlock::Region lock(core_->lock);
    auto &side = core_->sides[index_ ^ 1];
    if (!side.endpoint) {
      dropped = std::move(message);
      return false;
    }

    auto hadRoom = hasRoom(side);
    side.queuedBytes += message.size;
    side.messages.push_back(std::move(message));

    if (hadRoom && !hasRoom(side)) {
      changeSignals(kSignalWritable, 0, pending);
    }

    side.endpoint->changeSignals(0, kSignalReady, side.messages.size(), pending);
  }

  pending.flush();
  return true;
}

bool Channel::peerOpen() {
  Spinlock::Region lock(core_->lock);
  return core_->sides[index_ ^ 1].endpoint != nullptr;
}

ChannelCaller::State Channel::callState(const ChannelCaller &caller) {
  Spinlock::Region lock(core_->lock);
  return caller.state;
}

ChannelCaller::State Channel::abandonCall(ChannelCaller &caller,
                                          std::unique_ptr<ChannelCaller> tombstone) {
  Spinlock::Region lock(core_->lock);
  if (caller.state != ChannelCaller::State::kWaiting) {
    // Freed after the lock, as the record it would have replaced is gone already.
    lock.release();
    return caller.state;
  }

  auto &callers = core_->sides[index_].callers;
  if (tombstone) {
    tombstone->txid = caller.txid;
    tombstone->abandoned = true;
    callers.insert(callers.iterator_to(caller), *tombstone.release());
  }
  callers.erase(callers.iterator_to(caller));
  return ChannelCaller::State::kWaiting;
}
} // namespace desktop::kernel
