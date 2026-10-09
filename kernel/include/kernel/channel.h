/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Channel object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <boost/intrusive_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <kernel/handle_table.h>
#include <kernel/object.h>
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
struct ChannelMessage {
  std::unique_ptr<uint8_t[]> data;
  size_t size = 0;
  std::vector<TransferredHandle> handles;

  // The kernel memory the message holds, charged to the process that wrote it until it is read or
  // destroyed: a reader that never reads is the writer's cost, bounded by the writer's limit.
  KernelCharge charge;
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
};

struct ChannelCore {
  // One lock for both sides. A write examines both (it refuses to send a channel its own ends), so
  // a lock per side would be taken in opposite orders by the two ends.
  //
  // Either end's object lock nests inside this, since a writer and a reader change signals while
  // holding it. Nothing takes this while holding an object lock.
  Spinlock lock;
  ChannelSide sides[2];
};

typedef std::shared_ptr<ChannelCore> ChannelCoreRef;

// One end of a bidirectional transport for bytes and handles, reachable only through a handle.
//
// kSignalReady is set while messages wait to be read from this end, and packets count them.
// kSignalWritable is set while the far end exists and its queue has room for a message of the
// largest size (see hasRoom). kSignalPeerClosed is set when the far end is destroyed. All three
// change under the core lock, with the queues they describe. No thread waits on a channel; programs
// watch it through ports.
class Channel : public Object {
public:
  // Rights a handle to a channel can carry. HandleTable::lookup reads the type from here.
  using Rights = ChannelRights;

  ObjectType type() const override { return ObjectType::kChannel; }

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
  // `message.handles` must already have room for `count` handles, so nothing allocates under the
  // lock.
  SendResult send(ChannelMessage &&message, HandleTable &table, const handle *values, size_t count);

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

  // Takes the head message if it fits in `maxSize` bytes and `maxHandles` handles. `size` and
  // `handles` receive the message's actual size and handle count either way.
  //
  // Does not wait; callers either have been notified or will retry, as the interface describes.
  ReceiveResult receive(ChannelMessage &message, size_t maxSize, size_t maxHandles, size_t &size,
                        size_t &handles);

  // Puts a message back at the head for the next reader, when the caller could not deliver it.
  // Unlike a port, the queue is not a ring, so this cannot fail and needs nothing reserved: the
  // message counted against the limit a moment ago, and the limit may be exceeded by messages in
  // flight.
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

  ChannelCoreRef core_;

  // Which side of the core belongs to this end. Readers take from it; writers fill the other.
  unsigned index_;
};
} // namespace desktop::kernel
