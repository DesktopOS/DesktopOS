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

// What a channel will carry, restated here because a receiver has to size a buffer against it.
inline constexpr size_t kMaxMessageSize = 65536;
inline constexpr size_t kMaxMessageHandles = 64;

// A message that has arrived, with the handles it brought.
//
// It owns both, which is what lets a dispatch loop hand one to a handler and go back to reading:
// the buffer a handler is decoding out of cannot be the buffer the next message lands in.
//
// Held as words rather than bytes so that the payload behind the header is word aligned without
// anything having to arrange it. Cap'n Proto reads nothing that is not.
class Export Message {
public:
  Message() = default;
  ~Message();

  Message(Message &&other) noexcept;
  Message &operator=(Message &&other) noexcept;

  Message(const Message &) = delete;
  Message &operator=(const Message &) = delete;

  // Reads one message, growing to fit whatever is waiting. Nothing to read is kNotReady, which is
  // the caller's cue to wait on the channel rather than an error.
  //
  // The first read offers what is already here and the second is only reached when that was not
  // enough, which is the ask, allocate and ask again the channel interface describes.
  SystemCallError receive(ChannelHandle channel);

  // Reads and checks the header. Everything past this point may be believed as far as the framing
  // goes; what the ordinal means is still the dispatcher's to decide.
  HeaderError validate(uint64_t interfaceId);

  const MessageHeader &header() const { return header_; }

  // The payload, for a reader to be built over. Constructing one can throw: the segment table is
  // checked there, and a sender is free to describe segments it did not send.
  kj::ArrayPtr<const capnp::word> payload() const;

  const HandleInfo *handles() const { return handles_; }
  size_t handleCount() const { return handleCount_; }

  // Releases every handle this still holds. A message that is refused has to do this: the kernel
  // installed them before anything decided the message was any good, and dropping the message
  // without them is a handle nothing will ever close.
  void closeHandles();

  // Gives up the handles without closing them, for the point where they have been moved into
  // something that owns them now.
  //
  // The other half of closeHandles, and the two are what a message's handles need: a message that
  // was refused closes them, and one whose handles were taken forgets them. Neither is optional --
  // skipping the first leaks, and skipping the second closes a handle the caller is still holding,
  // which is what a reply going out of scope used to do.
  //
  // Everything or nothing, because taking handles is everything or nothing: a take that leaves one
  // unclaimed is kSurplus and does not fill anything in.
  void releaseHandles() { handleCount_ = 0; }

private:
  // Enough for the messages an interface actually sends, so that the common case is one read. A
  // larger one grows to fit rather than being refused.
  static constexpr size_t kInitialWords = 128;

  std::vector<uint64_t> words_;
  size_t size_ = 0;
  size_t handleCount_ = 0;
  MessageHeader header_ = {};
  HandleInfo handles_[kMaxMessageHandles] = {};
};

// Writes a header and a payload as one channel message.
//
// The two are copied into one buffer rather than written separately, because a channel message is
// the unit of delivery: two writes would be two messages, and a receiver would read a header with
// no payload behind it.
Export SystemCallError send(ChannelHandle channel, const MessageHeader &header,
                            capnp::MessageBuilder &payload, const Handle *handles,
                            size_t handleCount);

// The same for a message with nothing but a header, which is what an error reply is.
Export SystemCallError send(ChannelHandle channel, const MessageHeader &header);
} // namespace desktop::base::rpc
