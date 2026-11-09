/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Channel object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <boost/intrusive/list.hpp>
#include <boost/intrusive_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <kernel/handle_table.h>
#include <kernel/object.h>
#include <kernel/semaphore.h>
#include <kernel/spinlock.h>
#include <memory>
#include <vector>

namespace desktop::kernel {

class Channel;
typedef boost::intrusive_ptr<Channel> ChannelRef;

// One queued message.
//
// The payload is a plain allocation rather than a vector because it is written once and read once:
// resize would zero up to 64 KB just before the copy from user space overwrites it. Messages are
// moved onto and off the queue, never copied, so the bytes cross the user/kernel boundary once in
// each direction.
//
// The payload is shared rather than owned so a partial read or a peek can copy out of a message
// that stays queued: the copy runs after the core lock is released, and meanwhile another reader
// may take the rest of the message and drop it.
struct ChannelMessage {
  std::shared_ptr<uint8_t[]> data;
  size_t size = 0;

  // How many bytes from the front partial reads have taken. Only nonzero for a message still queued
  // or taken whole after them.
  size_t offset = 0;

  std::vector<TransferredHandle> handles;

  // The kernel memory the message holds, charged to the process that wrote it until it is read or
  // destroyed: a reader that never reads is the writer's cost, bounded by the writer's limit.
  KernelCharge charge;

  size_t remaining() const { return size - offset; }
};

// A thread in channelCall waiting for its reply: the first message the peer writes to this end that
// starts with the call's transaction ID. Registered under the core lock in the same critical
// section that queues the call, so the reply cannot arrive first.
//
// Lives in the waiting call's frame. A call that stops waiting before its reply (a deadline, or its
// thread ending) leaves a heap copy marked `abandoned` in its place, so the late reply is discarded
// rather than queued for a reader that is not expecting it.
struct ChannelCaller : public boost::intrusive::list_base_hook<> {
  enum class State { kWaiting, kAnswered, kPeerClosed };

  uint32_t txid = 0;
  State state = State::kWaiting;
  bool abandoned = false;

  // The waiting thread's parking semaphore, released after the core lock once the state changes.
  // Held by reference so a waker that copied it under the lock can release it after the waiter
  // has gone. Null in an abandoned record.
  SemaphoreRef wake;

  ChannelMessage reply;
};

// State shared by a channel's two ends. The ends are separate objects so each can be named and
// waited on, so they cannot reference each other (reference counting cannot collect the cycle).
// Both reference this instead, and it holds the queues.
//
// Each side holds what was written to that end and waits to be read from it, so a writer uses the
// far side and a reader its own.
struct ChannelSide {
  std::deque<ChannelMessage> messages;
  size_t queuedBytes = 0;

  // Not a reference, since that would recreate the cycle. A writer signals the far end through
  // this; it is null once that end is destroyed.
  //
  // Only safe to use under the lock below and without taking a reference. An end whose last
  // reference is gone is in ~Channel, blocked on that lock before touching anything, so its Object
  // members stay intact while the lock is held. Taking a reference would raise the count from zero
  // and destroy the object twice.
  Channel *endpoint = nullptr;

  // Calls made through this end waiting for their replies, which messages written to this end are
  // matched against before they are queued. Few at once: one per thread calling.
  boost::intrusive::list<ChannelCaller> callers;
};

struct ChannelCore {
  // One lock for both sides. A write examines both (it refuses to send a channel its own ends), so
  // a lock per side would be taken in opposite orders by the two ends.
  //
  // Either end's object lock nests inside this, since a writer and a reader change signals while
  // holding it. Nothing takes this while holding an object lock.
  Spinlock lock{"channel"};
  ChannelSide sides[2];
};

typedef std::shared_ptr<ChannelCore> ChannelCoreRef;

// One end of a bidirectional transport for bytes and handles, reachable only through a handle.
//
// kSignalReady is set while messages wait to be read from this end, and packets count them.
// kSignalWritable is set while the far end exists and its queue has room for a message of the
// largest size (see hasRoom). kSignalPeerClosed is set when the far end is destroyed. All three
// change under the core lock, with the queues they describe. The user bits are the holders' own
// (changeUser). Programs watch it through ports; the one thread wait is channelCall's for its own
// reply (see ChannelCaller).
class Channel : public Object {
public:
  // Rights a handle to a channel can carry. HandleTable::lookup reads the type from here.
  using Rights = ChannelRights;

  // channelSignal: changes this end's user bits (kSignalUser), which say nothing about the queues,
  // so the core lock is not taken.
  void changeUser(uint32_t clear, uint32_t set) { changeSignals(clear, set); }

  ObjectType type() const override { return ObjectType::kChannel; }

  // The far end's ID, assigning it one if it has none yet.
  void fillInfo(ObjectInfo &info) override;

  // The largest message the interface accepts. Enforced by the handler, since refusing requests is
  // the interface's job; both limits are documented in common-include/base/system/channel.h.
  static constexpr size_t kMaxMessageSize = 65536;
  static constexpr size_t kMaxMessageHandles = 64;

  // Creates both ends, since neither is useful alone.
  static void create(ChannelRef &end0, ChannelRef &end1);

  ~Channel();

  enum class SendResult {
    kWritten,

    // The far end is gone, so the message can never be delivered.
    kPeerClosed,

    // The far end's queue is at its limit. Not a failure: it tells the writer the reader has fallen
    // behind.
    kFull,

    // The three ways the message's handles can be refused, matching HandleTable::TakeResult.
    kNoHandle,
    kNoTransferRight,
    kRefusedHandle
  };

  // Queues a message for the far end and signals it.
  //
  // The handles named by `values` are removed from `table` in the same critical section that queues
  // the message, so a failed write leaves the sender with exactly the handles it had; putting a
  // handle back would give it a new value.
  //
  // `message.handles` must already have room for `count` handles, so taking them allocates nothing.
  // Growing the queue can, and running out of memory there throws before any handle is taken.
  SendResult send(ChannelMessage &&message, HandleTable &table, const handle *values, size_t count);

  // Queues a call as send() does, and in the same critical section registers `caller` to receive
  // the first message the far end writes back that starts with `caller.txid`. Only kWritten
  // registers it, and an exception leaves it unregistered; the caller then waits on its thread's
  // parking semaphore and reads callState(), or abandonCall() if it stops waiting.
  SendResult call(ChannelMessage &&message, HandleTable &table, const handle *values, size_t count,
                  ChannelCaller &caller);

  // Where a registered call stands. Anything but kWaiting means the record has been removed and,
  // for kAnswered, holds the reply.
  ChannelCaller::State callState(const ChannelCaller &caller);

  // Stops waiting for a call that is still kWaiting, as when its deadline passes. Puts `tombstone`
  // in its place if given, so the reply is discarded when it comes; without one (the kernel could
  // not allocate it) the reply is queued like any message. Returns kWaiting if the call was
  // abandoned, or the state it had already reached: a reply or close that raced the abandonment is
  // kept.
  ChannelCaller::State abandonCall(ChannelCaller &caller, std::unique_ptr<ChannelCaller> tombstone);

  enum class ReceiveResult {
    kRead,

    // Nothing queued, but the far end may still write.
    kEmpty,

    // Nothing queued and nothing coming: everything already written has been read, and the far end
    // is gone.
    kPeerClosed,

    // The head message does not fit what the caller offered. It stays queued, and `size` and
    // `handles` report what it needs.
    kTooLarge
  };

  // Takes or copies from the head message as `mode` says (see ChannelReadMode), given room for
  // `maxSize` bytes and `maxHandles` handles. `size` and `handles` receive what the message held
  // before the call either way: the bytes not yet taken and the handles it carries.
  //
  // On kRead, `message` holds what the caller is to copy: `copied` bytes of its payload, from its
  // offset, and the handles that left the queue with it. That is the message itself when it was
  // taken whole, and otherwise a reference to its payload with no handles, the queued message
  // keeping them. `signals` receives this end's signals as the read left them.
  //
  // Does not wait; callers either have been notified or will retry, as the interface describes.
  ReceiveResult receive(ChannelMessage &message, size_t maxSize, size_t maxHandles,
                        ChannelReadMode mode, size_t &copied, size_t &size, size_t &handles,
                        uint32_t &signals);

  // Queues a message the kernel wrote, with handles it built, for the far end. Exception channels
  // are written this way (see kernel/exceptions.md). Not bound by the queue's limits: each thread
  // has at most one exception outstanding, so the threads of the faulting process bound the queue.
  // False if the far end is gone, in which case the message is dropped with its handles.
  bool post(ChannelMessage &&message);

  // Whether the far end still exists.
  bool peerOpen();

  // Puts a message taken whole back at the head for the next reader, when the caller could not
  // deliver it. Unlike a port, the queue is not a ring, so this cannot fail and needs nothing
  // reserved: the message counted against the limit a moment ago, and the limit may be exceeded by
  // messages in flight.
  void returnMessage(ChannelMessage &&message);

private:
  // Limits on what may wait at one end: the message count limits many small messages and the byte
  // count a few large ones. A writer reaching either has a reader that has fallen behind.
  static constexpr size_t kMaxMessages = 256;
  static constexpr size_t kMaxQueuedBytes = 1024ull * 1024;

  Channel(ChannelCoreRef core, unsigned index);

  // Whether a message of the largest size fits in `side`'s queue, which is what kSignalWritable
  // reports for the end that writes into it. The core lock must be held.
  static bool hasRoom(const ChannelSide &side);

  // send() and call(): queues `message` at the far end, or hands it to a caller there waiting for
  // it. `caller`, if given, is registered on this end once the message is written.
  SendResult deliver(ChannelMessage &&message, HandleTable &table, const handle *values,
                     size_t count, ChannelCaller *caller);

  ChannelCoreRef core_;

  // Which side of the core belongs to this end. Readers take from it; writers fill the other.
  unsigned index_;
};
} // namespace desktop::kernel
