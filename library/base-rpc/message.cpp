/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC messages
 *   Desktop Base Library
 **********************************************************/
#include <base/rpc/message.h>
#include <string.h>
#include <utility>

namespace desktop::base::rpc {

namespace {

// Words needed to hold a byte count, rounded up. Messages are read into words so the payload after
// the header is word-aligned.
size_t wordsFor(size_t bytes) { return (bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t); }
} // namespace

Message::~Message() { closeHandles(); }

Message::Message(Message &&other) noexcept
    : words_(std::move(other.words_)), size_(other.size_), handleCount_(other.handleCount_),
      header_(other.header_) {
  memcpy(handles_, other.handles_, sizeof(handles_));

  // This object now owns the handles; leaving them in both would close them twice.
  other.size_ = 0;
  other.handleCount_ = 0;
}

Message &Message::operator=(Message &&other) noexcept {
  if (this != &other) {
    closeHandles();

    words_ = std::move(other.words_);
    size_ = other.size_;
    handleCount_ = other.handleCount_;
    header_ = other.header_;
    memcpy(handles_, other.handles_, sizeof(handles_));

    other.size_ = 0;
    other.handleCount_ = 0;
  }

  return *this;
}

void Message::closeHandles() {
  for (size_t i = 0; i < handleCount_; ++i) {
    handleClose(handles_[i].handle);
  }

  handleCount_ = 0;
}

SystemCallError Message::receive(ChannelHandle channel) {
  closeHandles();

  if (words_.size() < kInitialWords) {
    words_.resize(kInitialWords);
  }

  auto attempt = [&](size_t &size, size_t &count) {
    size = words_.size() * sizeof(uint64_t);
    count = kMaxMessageHandles;
    return channelRead(channel, words_.data(), &size, handles_, &count);
  };

  size_t size = 0;
  size_t count = 0;
  auto status = attempt(size, count);

  // When the buffer is too small, the message stays queued and the required size is reported, so
  // growing the buffer and retrying reads the same message.
  if (status == SystemCallError::kOutOfBounds) {
    if (size > kMaxMessageSize) {
      return SystemCallError::kOutOfBounds;
    }

    words_.resize(wordsFor(size));
    status = attempt(size, count);
  }

  if (status != SystemCallError::kSuccess) {
    return status;
  }

  size_ = size;
  handleCount_ = count;
  return SystemCallError::kSuccess;
}

HeaderError Message::validate(uint64_t interfaceId) {
  return readHeader(words_.data(), size_, interfaceId, header_);
}

kj::ArrayPtr<const capnp::word> Message::payload() const {
  if (size_ < sizeof(MessageHeader)) {
    return {};
  }

  // Whole words only: payloads are written as words, and capnp could not read a trailing partial
  // word.
  auto words = (size_ - sizeof(MessageHeader)) / sizeof(capnp::word);
  auto *begin = reinterpret_cast<const capnp::word *>(
      reinterpret_cast<const uint8_t *>(words_.data()) + sizeof(MessageHeader));

  return kj::arrayPtr(begin, words);
}

SystemCallError send(ChannelHandle channel, const MessageHeader &header,
                     capnp::MessageBuilder &payload, const Handle *handles, size_t handleCount) {
  auto flat = capnp::messageToFlatArray(payload);
  auto payloadSize = flat.size() * sizeof(capnp::word);

  if (sizeof(header) + payloadSize > kMaxMessageSize) {
    return SystemCallError::kOutOfBounds;
  }

  // One buffer, since a channel message is the unit of delivery. Words rather than bytes so the
  // payload is copied in already aligned, as the receiver reads it.
  std::vector<uint64_t> buffer(wordsFor(sizeof(header) + payloadSize));
  memcpy(buffer.data(), &header, sizeof(header));
  memcpy(reinterpret_cast<uint8_t *>(buffer.data()) + sizeof(header), flat.begin(), payloadSize);

  return channelWrite(channel, buffer.data(), sizeof(header) + payloadSize, handles, handleCount);
}

SystemCallError send(ChannelHandle channel, const MessageHeader &header) {
  return channelWrite(channel, &header, sizeof(header), nullptr, 0);
}
} // namespace desktop::base::rpc
