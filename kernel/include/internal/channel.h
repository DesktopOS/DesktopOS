/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Channel object (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <boost/intrusive_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <desktop/object.h>
#include <desktop/syncbase.h>
#include <internal/handle_table.h>
#include <memory>
#include <vector>

namespace desktop::kernel {

class Channel;
typedef boost::intrusive_ptr<Channel> ChannelRef;

// One message, as it waits between being written and being read.
//
// The payload is a plain allocation rather than a vector because it is written once and read once:
// resize would zero every one of up to sixty-four thousand bytes immediately before the copy from
// user space overwrites them, which is a pass over the whole message that buys nothing. It is also
// why nothing here is ever copied -- a message is moved onto the queue and moved off it, so the
// bytes cross the user and kernel boundary once in each direction and are not touched in between.
struct ChannelMessage {
  std::unique_ptr<uint8_t[]> data;
  size_t size = 0;
  std::vector<TransferredHandle> handles;
};

// What the two ends of a channel share. The ends are separate objects so that each can be named
// and waited on by itself, which means they cannot hold references to one another -- two objects
// pointing at each other are a cycle that reference counting does not collect. This is held by
// both instead, and holds the queues.
//
// Each side is what has been written *to* that end and is waiting to be read from it, which is why
// a writer works on the far side and a reader on its own.
struct ChannelSide {
  std::deque<ChannelMessage> messages;
  size_t queuedBytes = 0;

  // Not a reference, because a reference back from here is the cycle described above. It is what a
  // writer signals the far end through, and it is null once that end has been destroyed.
  //
  // Reaching it is safe only under the lock below and only without taking a reference on it. An
  // end whose last reference has gone is inside ~Channel, blocked on that lock before it has
  // touched anything, so its Object members are intact for as long as the lock is held; taking a
  // reference instead would raise it back off zero and destroy the object twice.
  Channel *endpoint = nullptr;
};

struct ChannelCore {
  // One lock for both sides rather than one each. A write reads the far side and the near one --
  // it refuses to send a channel its own ends, which means asking what both of them are -- so a
  // lock per side would be two acquisitions in an order the other end takes in reverse.
  //
  // The far end's object lock nests inside this, since a writer signals while holding it. Nothing
  // takes this while holding an object lock, so that direction is the only one there is.
  Spinlock lock;
  ChannelSide sides[2];
};

typedef std::shared_ptr<ChannelCore> ChannelCoreRef;

// One end of a bi-directional transport carrying bytes and handles.
//
// It has no name in the object namespace, for the reason a port has none: a handle is the only way
// to reach one, and it belongs to whoever holds a handle rather than to a process.
//
// A channel is created kWaitableSync and the signal count is the number of messages waiting to be
// read from this end, exactly as a port's is: a write signals the far end once, and a read claims
// one signal before it takes anything. That is what will let a thread wait on a channel rather
// than asking it repeatedly, once there is a call that waits on a handle.
class Channel : public Object {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler
  // that resolved a channel can only check a channel's rights.
  using Rights = ChannelRights;

  // The largest message the interface accepts. Checked by the handler rather than here, because
  // refusing a request is the interface's business and both halves of the limit are documented in
  // common-include/base/system/channel.h.
  static constexpr size_t kMaxMessageSize = 65536;
  static constexpr size_t kMaxMessageHandles = 64;

  // Both ends at once, since neither is useful without the other and nothing else can make one.
  static void create(ChannelRef &end0, ChannelRef &end1);

  ~Channel();

  enum class SendResult {
    kWritten,

    // The far end is gone, so there is nobody the message could ever reach.
    kPeerClosed,

    // The far end has as much queued as it is allowed. An ordinary answer rather than a failure:
    // it says the reader has stopped keeping up, which the writer can act on.
    kFull,

    // The three ways the handles named with the message can be refused, which are
    // HandleTable::TakeResult's.
    kNoHandle,
    kNoTransferRight,
    kRefusedHandle
  };

  // Queues a message for the far end and tells it there is one.
  //
  // The handles named by `values` are taken out of `table` inside the same critical section that
  // queues the message. The table arrives here rather than the caller emptying it first because a
  // write that fails must leave the sender holding exactly what it held: putting a handle back
  // would give it a new value, which a call that did nothing has no business doing.
  //
  // `message.handles` must already have room for `count` of them, so that nothing allocates while
  // the lock is held.
  SendResult send(ChannelMessage &&message, HandleTable &table, const handle *values, size_t count);

  enum class ReceiveResult {
    kRead,

    // Nothing queued, and the far end may yet write something.
    kEmpty,

    // Nothing queued and nothing coming. Everything already written is read out first, so this
    // means the far end is gone rather than that it has gone quiet.
    kPeerClosed,

    // The message at the head does not fit what the caller offered. It stays where it is, and
    // `size` and `handles` say what it would take to read it.
    kTooLarge
  };

  // Takes the message at the head, if it fits in `maxSize` bytes and `maxHandles` handles.
  // `size` and `handles` come back as the message's own, whether it was taken or was too large for
  // what was offered.
  //
  // This does not wait. A channel is read by someone who has been told there is something there or
  // who is willing to ask again, which is what the interface describes.
  ReceiveResult receive(ChannelMessage &message, size_t maxSize, size_t maxHandles, size_t &size,
                        size_t &handles);

  // Puts a message taken by receive() back where the next reader will find it, for a caller that
  // could not deliver it. The queue is not a ring, so unlike a port this cannot fail and needs
  // nothing held back for it: what is handed back was counted against the bound until a moment
  // ago, and the bound is allowed to be over by what is in flight.
  void returnMessage(ChannelMessage &&message);

private:
  // How much a writer may leave waiting at one end. Both are needed: the message count is what
  // stops many small messages, and the byte count is what stops a few large ones. A writer that
  // reaches either is one whose reader has stopped keeping up.
  static constexpr size_t kMaxMessages = 256;
  static constexpr size_t kMaxQueuedBytes = 1024ull * 1024;

  Channel(ChannelCoreRef core, unsigned index);

  ChannelCoreRef core_;

  // Which side of the core is this end's. A reader takes from it and a writer fills the other.
  unsigned index_;
};
} // namespace desktop::kernel
