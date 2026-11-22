/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   RPC messages
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/envelope.h>
#include <base/system/handle.h>
#include <base/waiters.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <deque>
#include <desktop/export.h>
#include <memory>
#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace desktop::base::rpc {

// The channel message size limit, repeated here because receivers size buffers against it.
inline constexpr size_t kMaxMessageSize = 65536;
inline constexpr size_t kMaxMessageHandles = 64;

// The storage a Builder's first segment lives in. A base rather than a member, so it is zeroed
// before the builder is constructed over it, as Cap'n Proto requires of a first segment.
struct BuilderSegment {
  static constexpr size_t kWords = 128;
  alignas(capnp::word) uint64_t first[kWords] = {};
};

// A message being built for sending, whose first segment is part of this object.
//
// capnp::MallocMessageBuilder allocates and zeroes an 8 KiB first segment for each message, where a
// call or reply is typically a few dozen words. This holds 1 KiB, so building one allocates nothing
// more unless it outgrows that, when later segments are allocated as usual and send() joins them.
class Builder : private BuilderSegment, public capnp::MallocMessageBuilder {
public:
  Builder() : MallocMessageBuilder(kj::arrayPtr(reinterpret_cast<capnp::word *>(first), kWords)) {}
};

// A received message and its handles.
//
// Owns both, so a dispatch loop can hand it to a handler and keep reading: the handler's buffer
// must not be the one the next message arrives in.
//
// Stored as words so the payload after the header is word aligned, which Cap'n Proto requires.
class Export Message {
public:
  Message() = default;
  ~Message();

  Message(Message &&other) noexcept;
  Message &operator=(Message &&other) noexcept;

  Message(const Message &) = delete;
  Message &operator=(const Message &) = delete;

  // Reads one message, growing the buffer to fit. Returns kNotReady if nothing is waiting, telling
  // the caller to wait on the channel; not an error.
  //
  // The first read uses the current buffer, or one a message destroyed earlier on this thread left
  // behind; the second happens only if that was too small, following the query, allocate, retry
  // pattern the channel interface describes.
  SystemCallError receive(ChannelHandle channel);

  // After a successful receive: whether that read left nothing more to read and the far end open.
  // A reader that watches the channel with kWaitEdge can then wait without reading again. Read it
  // before the message is moved.
  bool drained() const { return drained_; }

  // Makes a call of `size` bytes with channelCall and holds its reply, as receive() holds a
  // message. `sent` says whether the call was written, so its handles have gone. A full channel is
  // waited out on this thread rather than refused.
  SystemCallError call(ChannelHandle channel, const void *bytes, size_t size, const Handle *handles,
                       size_t handleCount, bool &sent);

  // Reads and validates the header. After this the framing can be trusted; the dispatcher still
  // decides what the ordinal means.
  HeaderError validate(uint64_t interfaceId);

  const MessageHeader &header() const { return header_; }

  // Gives the message a flow, for a service that starts one for a call that came without; see
  // rpc::Arrival. Its replies carry it back.
  void setFlow(uint64_t flow) { header_.flow = flow; }

  // The payload, for building a reader over. Constructing a reader can throw, since it checks the
  // segment table and a sender can describe segments it did not send.
  kj::ArrayPtr<const capnp::word> payload() const;

  const HandleInfo *handles() const { return handles_; }
  size_t handleCount() const { return handleCount_; }

  // Closes every handle still held. Required when refusing a message: the kernel installed the
  // handles before the message was validated, and dropping it without closing them would leak them.
  void closeHandles();

  // Forgets the handles without closing them, once they have been moved to an owner.
  //
  // The counterpart of closeHandles: a refused message closes its handles, and one whose handles
  // were taken forgets them. Skipping the first leaks; skipping the second closes handles the
  // caller still holds.
  //
  // All or nothing, like taking handles: a take that leaves one unclaimed fails with kSurplus and
  // fills nothing in.
  void releaseHandles() { handleCount_ = 0; }

private:
  // Enough for typical messages, so the common case is one read. Larger messages grow the buffer.
  static constexpr size_t kInitialWords = 128;

  std::vector<uint64_t> words_;
  size_t size_ = 0;
  size_t handleCount_ = 0;
  bool drained_ = false;
  MessageHeader header_ = {};
  HandleInfo handles_[kMaxMessageHandles] = {};
};

// Writes a header and payload as one channel message.
//
// The header, Cap'n Proto's segment table and the segments are copied once, into a buffer this
// thread reuses, rather than written separately: a channel message is the unit of delivery, so two
// writes would be two messages.
Export SystemCallError send(ChannelHandle channel, const MessageHeader &header,
                            capnp::MessageBuilder &payload, const Handle *handles,
                            size_t handleCount);

// A header-only message, such as an error reply.
Export SystemCallError send(ChannelHandle channel, const MessageHeader &header);

// Writes a call as send() does and waits on this thread for its reply, with channelCall. `sent`
// says whether the call was written. The reply is not validated.
Export SystemCallError call(ChannelHandle channel, const MessageHeader &header,
                            capnp::MessageBuilder &payload, const Handle *handles,
                            size_t handleCount, Message &reply, bool &sent);

// What a client or server writes through, so a sender whose reader has fallen behind waits rather
// than fails. A message the channel refuses as full is kept, with its handles, and written once the
// channel reports room (kSignalWritable); messages after it are kept behind it, so the order is the
// order sent. Belongs to one executor, as the client or server holding it does.
//
// A kept message counts as written: send() returns kSuccess, and its handles belong to the outbox
// from then on, which closes them if the message is never written. A kept message that later fails
// for another reason is reported through onFailure, with its header, so whoever waits on it can be
// answered.
class Export Outbox {
public:
  // How much a full channel may leave kept. A call or a reply always is, since its caller already
  // waits for something; a one-way message is refused with kNotReady past the limits below, so a
  // sender that never waits cannot grow its memory without bound.
  enum class Limit { kNone, kBounded };

  // The bounded limits, the same as the channel's own queue.
  static constexpr size_t kMaxKeptMessages = 256;
  static constexpr size_t kMaxKeptBytes = 1024 * 1024;

  // `channel` is not owned. It must stay open while anything is kept, or be given up with
  // abandon() before it closes.
  Outbox(Executor &executor, ChannelHandle channel);
  ~Outbox();

  Outbox(const Outbox &) = delete;
  Outbox &operator=(const Outbox &) = delete;

  // As rpc::send, keeping the message instead when the channel is full or something is already
  // kept.
  SystemCallError send(const MessageHeader &header, capnp::MessageBuilder &payload,
                       const Handle *handles, size_t handleCount, Limit limit);
  SystemCallError send(const MessageHeader &header, Limit limit);

  // As send() with no limit, for a reply, but leaving the write for the executor's next wait when
  // it can (Executor::writeAtWait). It counts as written, as a kept message does: its handles are
  // the outbox's from then on.
  SystemCallError reply(const MessageHeader &header, capnp::MessageBuilder &payload,
                        const Handle *handles, size_t handleCount);

  // As send() with no limit, for a call, but leaving the write for the executor's next wait as
  // reply() does when the call carries no handles, so the thread it wakes takes this one's
  // processor as the caller blocks. A call with handles is written now, so that a refusal leaves
  // them with the caller as rpc::Client::Awaiter::sent promises. A write refused at the wait, for
  // anything but room, is reported to onFailure with the call's header, a closed peer included, so
  // the call fails as one refused here would.
  SystemCallError call(const MessageHeader &header, capnp::MessageBuilder &payload,
                       const Handle *handles, size_t handleCount);

  // Whether nothing is kept.
  bool empty() const;

  // Resumed whenever the outbox becomes empty, including by abandon() or destruction. Await it as
  // `while (!outbox.empty()) co_await outbox.drained();`.
  Waiters &drained();

  // Called for a kept message that will never be written, after its handles were closed: the
  // channel refused it for a reason other than room, or it needed room and waiting for room failed
  // (with kNoMemory, for one), which refuses everything kept with that status. Not called for
  // messages discarded because the peer closed, which the reader learns on its own.
  using Failed = void (*)(void *state, const MessageHeader &header, SystemCallError status);
  void onFailure(Failed failed, void *state);

  // Discards everything kept, closing its handles, and writes nothing more. For an owner about to
  // close the channel.
  void abandon();

  struct State;

private:
  // reply() and call(): `isCall` says which, for how a refusal at the wait is reported.
  SystemCallError leaveForWait(const MessageHeader &header, capnp::MessageBuilder &payload,
                               const Handle *handles, size_t handleCount, bool isCall);

  std::shared_ptr<State> state_;
};
} // namespace desktop::base::rpc
