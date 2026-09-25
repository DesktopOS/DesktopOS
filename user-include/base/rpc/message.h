/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC messages
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/rpc/envelope.h>
#include <base/system/handle.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <desktop/export.h>
#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace desktop::base::rpc {

// The channel message size limit, repeated here because receivers size buffers against it.
inline constexpr size_t kMaxMessageSize = 65536;
inline constexpr size_t kMaxMessageHandles = 64;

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
  // The first read uses the current buffer; the second happens only if that was too small,
  // following the query, allocate, retry pattern the channel interface describes.
  SystemCallError receive(ChannelHandle channel);

  // Reads and validates the header. After this the framing can be trusted; the dispatcher still
  // decides what the ordinal means.
  HeaderError validate(uint64_t interfaceId);

  const MessageHeader &header() const { return header_; }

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
  MessageHeader header_ = {};
  HandleInfo handles_[kMaxMessageHandles] = {};
};

// Writes a header and payload as one channel message.
//
// Copied into one buffer rather than written separately: a channel message is the unit of delivery,
// so two writes would be two messages.
Export SystemCallError send(ChannelHandle channel, const MessageHeader &header,
                            capnp::MessageBuilder &payload, const Handle *handles,
                            size_t handleCount);

// A header-only message, such as an error reply.
Export SystemCallError send(ChannelHandle channel, const MessageHeader &header);
} // namespace desktop::base::rpc
