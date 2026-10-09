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

// How many receive buffers a thread keeps, and the largest it keeps. A larger one is freed, so one
// large message does not hold its memory after it is gone.
constexpr size_t kSpareBuffers = 4;
constexpr size_t kSpareWords = 4096;

// Set as this thread's buffers are destroyed at its exit. Trivially destructible, so it can still
// be read afterwards: a message destroyed or sent later, by a static destructor say, uses buffers
// of its own instead.
thread_local bool BuffersGone = false;

// Buffers reused by every message sent and received on one thread. Per thread because a message can
// be destroyed on any thread, and only a thread's own can be reached without a lock.
struct Buffers {
  ~Buffers() { BuffersGone = true; }

  // Where send() assembles each message.
  std::vector<uint64_t> outgoing;

  // Receive buffers left by destroyed messages, for the next message read on this thread. A reader
  // hands each message it reads to whoever answers or awaits it, so without these every message
  // read would allocate.
  std::vector<uint64_t> spare[kSpareBuffers];
  size_t spares = 0;
};

thread_local Buffers PerThread;

Buffers *buffers() { return BuffersGone ? nullptr : &PerThread; }

// Keeps a buffer for a later receive on this thread, or frees it.
void recycle(std::vector<uint64_t> &&words) {
  auto *kept = buffers();
  if (!kept || (kept->spares == kSpareBuffers) || (words.capacity() > kSpareWords) ||
      words.empty()) {
    return;
  }

  kept->spare[kept->spares++] = std::move(words);
}

// A buffer for a receive, empty if this thread has none to reuse.
std::vector<uint64_t> reuse() {
  auto *kept = buffers();
  if (!kept || !kept->spares) {
    return {};
  }

  return std::move(kept->spare[--kept->spares]);
}
} // namespace

Message::~Message() {
  closeHandles();
  recycle(std::move(words_));
}

Message::Message(Message &&other) noexcept
    : words_(std::move(other.words_)), size_(other.size_), handleCount_(other.handleCount_),
      header_(other.header_) {
  // Only those in use: the array is sized for the most a message can carry, and messages are moved
  // several times between the reader and whoever takes the reply.
  memcpy(handles_, other.handles_, handleCount_ * sizeof(HandleInfo));

  // This object now owns the handles; leaving them in both would close them twice.
  other.size_ = 0;
  other.handleCount_ = 0;
}

Message &Message::operator=(Message &&other) noexcept {
  if (this != &other) {
    closeHandles();
    recycle(std::move(words_));

    words_ = std::move(other.words_);
    size_ = other.size_;
    handleCount_ = other.handleCount_;
    header_ = other.header_;
    memcpy(handles_, other.handles_, handleCount_ * sizeof(HandleInfo));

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

  if (words_.empty()) {
    words_ = reuse();
  }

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
  if (status == SystemCallError::kBufferTooSmall) {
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

namespace {

// Writes a header and payload into `buffer` as one channel message: Cap'n Proto's stream framing,
// as messageToFlatArray writes it (the segment count less one and each segment's size in words, as
// 32-bit values padded to a whole word), then the segments. Returns the message's size in bytes,
// or zero if it is larger than a channel accepts.
size_t assemble(const MessageHeader &header, capnp::MessageBuilder &payload,
                std::vector<uint64_t> &buffer) {
  auto segments = payload.getSegmentsForOutput();

  auto tableWords = (segments.size() + 2) / 2;
  auto payloadWords = tableWords;
  for (auto segment : segments) {
    payloadWords += segment.size();
  }

  auto bytes = sizeof(header) + (payloadWords * sizeof(capnp::word));
  if (bytes > kMaxMessageSize) {
    return 0;
  }

  // Words rather than bytes so the payload is copied in already aligned, as the receiver reads it.
  if (buffer.size() < (bytes / sizeof(uint64_t))) {
    buffer.resize(bytes / sizeof(uint64_t));
  }

  auto *out = reinterpret_cast<uint8_t *>(buffer.data());
  memcpy(out, &header, sizeof(header));

  auto *table = reinterpret_cast<uint32_t *>(out + sizeof(header));
  table[0] = static_cast<uint32_t>(segments.size() - 1);
  for (size_t index = 0; index < segments.size(); ++index) {
    table[index + 1] = static_cast<uint32_t>(segments[index].size());
  }
  if ((segments.size() % 2) == 0) {
    table[segments.size() + 1] = 0;
  }

  auto *cursor = out + sizeof(header) + (tableWords * sizeof(capnp::word));
  for (auto segment : segments) {
    memcpy(cursor, segment.begin(), segment.size() * sizeof(capnp::word));
    cursor += segment.size() * sizeof(capnp::word);
  }

  return bytes;
}
} // namespace

SystemCallError send(ChannelHandle channel, const MessageHeader &header,
                     capnp::MessageBuilder &payload, const Handle *handles, size_t handleCount) {
  // This thread's own buffer once its buffers are gone at exit.
  std::vector<uint64_t> own;
  auto *kept = buffers();
  auto &buffer = kept ? kept->outgoing : own;

  auto bytes = assemble(header, payload, buffer);
  if (!bytes) {
    return SystemCallError::kOutOfBounds;
  }

  auto status = channelWrite(channel, buffer.data(), bytes, handles, handleCount);

  // Kept for the next message unless it grew past what a receive buffer may keep, so one large
  // message does not hold its memory for the thread's life.
  if (buffer.capacity() > kSpareWords) {
    std::vector<uint64_t>().swap(buffer);
  }

  return status;
}

SystemCallError send(ChannelHandle channel, const MessageHeader &header) {
  return channelWrite(channel, &header, sizeof(header), nullptr, 0);
}

// One message a full channel refused, as it will be written.
struct KeptMessage {
  std::vector<uint64_t> words;
  size_t bytes = 0;
  std::vector<Handle> handles;

  const MessageHeader &header() const {
    return *reinterpret_cast<const MessageHeader *>(words.data());
  }

  void closeHandles() {
    for (auto handle : handles) {
      (void)handleClose(handle);
    }
    handles.clear();
  }
};

// Shared with the writer, which can be suspended when the outbox is destroyed, and checks `alive`
// whenever it resumes.
struct Outbox::State {
  State(Executor &running, ChannelHandle writing)
      : executor(running), channel(writing), drained(running) {}

  Executor &executor;
  ChannelHandle channel;
  std::deque<KeptMessage> kept;
  size_t bytes = 0;
  bool writing = false;
  bool alive = true;
  Waiters drained;
  Failed failed = nullptr;
  void *failedState = nullptr;

  void discard() {
    for (auto &message : kept) {
      message.closeHandles();
    }
    kept.clear();
    bytes = 0;
  }
};

namespace {

// Writes what the outbox kept, in order, waiting for room whenever the channel is full. Ends when
// nothing is left, when the outbox is gone, or when the channel closes.
Task writeKept(std::shared_ptr<Outbox::State> state) {
  while (state->alive && !state->kept.empty()) {
    auto &next = state->kept.front();
    auto status = channelWrite(state->channel, next.words.data(), next.bytes, next.handles.data(),
                               next.handles.size());

    if (status == SystemCallError::kNotReady) {
      // Room for the largest message, so the head fits when this resumes unless something else
      // wrote first. The peer closing ends the wait too, and the write after it says so.
      auto woken =
          co_await Awaitable(state->executor, state->channel, kSignalWritable | kSignalPeerClosed);
      if (!state->alive) {
        co_return;
      }

      // The handle was closed or cannot be watched, so nothing kept can be written.
      if (woken != SystemCallError::kSuccess) {
        state->discard();
        break;
      }

      continue;
    }

    // Written, its handles with it; or refused for good, and its handles are still this process's.
    if (status != SystemCallError::kSuccess) {
      next.closeHandles();
    }

    auto message = std::move(next);
    state->bytes -= message.bytes;
    state->kept.pop_front();

    // A closed peer refuses everything after it too, and the reader learns the connection is over
    // on its own, so only other refusals are reported.
    if (status == SystemCallError::kPeerClosed) {
      state->discard();
    } else if ((status != SystemCallError::kSuccess) && state->failed) {
      state->failed(state->failedState, message.header(), status);
    }
  }

  if (state->alive) {
    state->writing = false;
    state->drained.notify();
  }
}
} // namespace

Outbox::Outbox(Executor &executor, ChannelHandle channel)
    : state_(std::make_shared<State>(executor, channel)) {}

Outbox::~Outbox() { abandon(); }

void Outbox::abandon() {
  auto &state = *state_;
  state.alive = false;
  state.discard();

  // A coroutine waiting for the outbox to empty would otherwise wait forever.
  state.drained.notify();
}

bool Outbox::empty() const { return state_->kept.empty(); }

Waiters &Outbox::drained() { return state_->drained; }

void Outbox::onFailure(Failed failed, void *state) {
  state_->failed = failed;
  state_->failedState = state;
}

// Keeps a message the channel refused for room, behind any already kept, and starts the writer if
// it is not already waiting.
static SystemCallError keep(const std::shared_ptr<Outbox::State> &shared, KeptMessage &&message,
                            Outbox::Limit limit) {
  auto &state = *shared;
  if ((limit == Outbox::Limit::kBounded) &&
      ((state.kept.size() >= Outbox::kMaxKeptMessages) ||
       ((state.bytes + message.bytes) > Outbox::kMaxKeptBytes))) {
    message.handles.clear();
    return SystemCallError::kNotReady;
  }

  state.bytes += message.bytes;
  state.kept.push_back(std::move(message));

  if (!state.writing) {
    state.writing = true;
    state.executor.spawn(writeKept(shared));
  }

  return SystemCallError::kSuccess;
}

SystemCallError Outbox::send(const MessageHeader &header, capnp::MessageBuilder &payload,
                             const Handle *handles, size_t handleCount, Limit limit) {
  auto &state = *state_;
  if (!state.alive) {
    return SystemCallError::kBadFile;
  }

  // Nothing ahead of it, so the channel decides.
  if (state.kept.empty()) {
    auto status = rpc::send(state.channel, header, payload, handles, handleCount);
    if (status != SystemCallError::kNotReady) {
      return status;
    }
  }

  KeptMessage message;
  message.bytes = assemble(header, payload, message.words);
  if (!message.bytes) {
    return SystemCallError::kOutOfBounds;
  }

  // Refused rather than kept leaves the caller holding its handles, so they are recorded only here,
  // and forgotten again by keep() if it refuses.
  message.handles.assign(handles, handles + handleCount);
  return keep(state_, std::move(message), limit);
}

SystemCallError Outbox::send(const MessageHeader &header, Limit limit) {
  auto &state = *state_;
  if (!state.alive) {
    return SystemCallError::kBadFile;
  }

  if (state.kept.empty()) {
    auto status = rpc::send(state.channel, header);
    if (status != SystemCallError::kNotReady) {
      return status;
    }
  }

  KeptMessage message;
  message.words.resize((sizeof(header) + sizeof(uint64_t) - 1) / sizeof(uint64_t));
  memcpy(message.words.data(), &header, sizeof(header));
  message.bytes = sizeof(header);
  return keep(state_, std::move(message), limit);
}
} // namespace desktop::base::rpc
