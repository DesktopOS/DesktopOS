/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   RPC messages
 *   Desktop Base Library
 **********************************************************/
#include <algorithm>
#include <base/rpc/message.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/time.h>
#include <base/trace.h>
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

  // A reply or call left for this thread's next wait (Executor::writeAtWait): the outbox it came
  // from, which of the two it is, and the handles it carries. Its bytes are in `outgoing`, so
  // anything else assembling there flushes it first.
  std::shared_ptr<Outbox::State> replying;
  bool replyIsCall = false;
  size_t replyBytes = 0;
  size_t replyHandleCount = 0;
  Handle replyHandles[kMaxMessageHandles];

  // Where a blocking call's reply lands: the largest a message can be, since a reply that does not
  // fit is discarded rather than kept for a second read. Copied into the reply's own buffer.
  std::vector<uint64_t> incoming;

  // Receive buffers left by destroyed messages, for the next message read on this thread. A reader
  // hands each message it reads to whoever answers or awaits it, so without these every message
  // read would allocate.
  std::vector<uint64_t> spare[kSpareBuffers];
  size_t spares = 0;

  // Where a traced message's record is assembled, allocated by the first.
  std::vector<uint8_t> noting;

  // The object IDs of the channel ends this thread last traced messages on, so a traced message
  // costs one objectInfo for each handle it carries rather than another for its channel too. A
  // closed handle's value is not given out again soon, since a handle carries a generation.
  struct Known {
    Handle handle;
    uint64_t id = 0;
    uint64_t peer = 0;
  };
  static constexpr size_t kKnown = 8;
  Known known[kKnown];
  size_t nextKnown = 0;
};

thread_local Buffers PerThread;

Buffers *buffers() { return BuffersGone ? nullptr : &PerThread; }

// Recording messages for tracing; see library/trace.md#messages.
//
// Every message a process writes or reads passes through this file with its header filled in, so
// recording here covers generated and hand-written callers alike and costs them nothing else. A
// message written is noted in two halves around the write: what it carries, read before the write
// gives its handles away, and the write's status after.
class Note {
public:
  // A message about to be written: `bytes` is all of it, header first. Records nothing until
  // written() says how the write went.
  Note(ChannelHandle channel, const void *bytes, size_t size, const Handle *handles,
       size_t handleCount) {
    if (!begin(channel, bytes, size, TraceMessageDirection::kWritten, handleCount)) {
      return;
    }

    for (size_t index = 0; index < described_; ++index) {
      ObjectInfo info{};
      TraceMessageHandle handle{};
      if (objectInfo(handles[index], &info) == SystemCallError::kSuccess) {
        handle.id = info.id;
        handle.type = static_cast<uint32_t>(info.type);
        handle.rights = static_cast<uint32_t>(static_cast<uint64_t>(info.rights));
      }
      describe(index, handle);
    }

    finish(bytes, size);
  }

  // A message just read, which is recorded at once.
  static void read(ChannelHandle channel, const void *bytes, size_t size, const HandleInfo *handles,
                   size_t handleCount) {
    Note note;
    if (!note.begin(channel, bytes, size, TraceMessageDirection::kRead, handleCount)) {
      return;
    }

    for (size_t index = 0; index < note.described_; ++index) {
      TraceMessageHandle handle{};
      handle.type = static_cast<uint32_t>(handles[index].type);
      handle.rights = static_cast<uint32_t>(static_cast<uint64_t>(handles[index].rights));
      ObjectInfo info{};
      if (objectInfo(handles[index].handle, &info) == SystemCallError::kSuccess) {
        handle.id = info.id;
      }
      note.describe(index, handle);
    }

    note.finish(bytes, size);
    note.written(SystemCallError::kSuccess);
  }

  // Records the message, unless `final` is false and the channel refused it for room, when whoever
  // wrote it keeps it and writes it again.
  void written(SystemCallError status, bool final = true) {
    if (!record_ || (!final && (status == SystemCallError::kNotReady))) {
      return;
    }

    auto &noting = *record_;
    auto writeStatus = static_cast<int32_t>(status);
    memcpy(noting.data() + offsetof(TraceMessage, status), &writeStatus, sizeof(writeStatus));
    traceMessage(flow_, noting.data(), used_, started_);
    record_ = nullptr;
  }

private:
  Note() = default;

  // Fills in what comes before the handles, if this message is traced.
  bool begin(ChannelHandle channel, const void *bytes, size_t size, TraceMessageDirection direction,
             size_t handleCount) {
    if (size < sizeof(MessageHeader)) {
      return false;
    }

    MessageHeader header;
    memcpy(&header, bytes, sizeof(header));
    if ((header.magic != kMagic) || !traceCaptures(header.flow)) {
      return false;
    }

    auto *kept = buffers();
    if (!kept) {
      return false;
    }
    kept->noting.resize(kMaxTraceMessageData);

    // Taken before the write, so the caller's round trip starts before the far end can read it.
    uint64_t nanoseconds = 0;
    if (clockGet(Clock::kMonotonic, &nanoseconds) == SystemCallError::kSuccess) {
      started_ = nanoseconds / 1000;
    }

    TraceMessage message{};
    identify(*kept, channel, message);
    message.length = static_cast<uint32_t>(size - sizeof(MessageHeader));
    message.direction = static_cast<uint8_t>(direction);
    message.handles = static_cast<uint8_t>(handleCount);
    described_ = std::min<size_t>(handleCount, kMaxTraceMessageHandles);
    message.described = static_cast<uint8_t>(described_);

    // A secret's payload is left out wherever it is recorded, whichever end marked it.
    secret_ = has(header.flags, MessageFlags::kSecret);
    if (secret_) {
      message.flags |= kTraceMessageWithheld;
    }
    if (traceCapturing()) {
      message.flags |= kTraceMessageTraced;
    }

    static_assert(sizeof(MessageHeader) == kTraceMessageHeaderBytes);
    memcpy(kept->noting.data(), &message, sizeof(message));
    memcpy(kept->noting.data() + sizeof(message), &header, sizeof(header));
    used_ = sizeof(message) + sizeof(header);
    flow_ = header.flow;
    record_ = &kept->noting;
    return true;
  }

  void describe(size_t index, const TraceMessageHandle &handle) {
    memcpy(record_->data() + used_ + (index * sizeof(handle)), &handle, sizeof(handle));
  }

  // Adds as much of the payload as fits after the handles.
  void finish(const void *bytes, size_t size) {
    used_ += described_ * sizeof(TraceMessageHandle);
    if (secret_) {
      return;
    }

    auto room = kMaxTraceMessageData - used_;
    auto length = std::min(size - sizeof(MessageHeader), room);
    memcpy(record_->data() + used_, static_cast<const uint8_t *>(bytes) + sizeof(MessageHeader),
           length);
    used_ += length;
  }

  // The channel end's object ID and its peer's, from the thread's cache when it has them.
  static void identify(Buffers &kept, ChannelHandle channel, TraceMessage &message) {
    for (auto &known : kept.known) {
      if (known.handle.isValid() && (known.handle == static_cast<Handle>(channel))) {
        message.channel = known.id;
        message.peer = known.peer;
        return;
      }
    }

    ObjectInfo info{};
    if (objectInfo(channel, &info) != SystemCallError::kSuccess) {
      return;
    }

    auto &known = kept.known[kept.nextKnown];
    kept.nextKnown = (kept.nextKnown + 1) % Buffers::kKnown;
    known.handle = channel;
    known.id = info.id;
    known.peer = (info.type == ObjectType::kChannel) ? info.channel.peerId : 0;
    message.channel = known.id;
    message.peer = known.peer;
  }

  // The record being assembled, or null if this message is not traced.
  std::vector<uint8_t> *record_ = nullptr;
  size_t used_ = 0;
  size_t described_ = 0;
  uint64_t flow_ = 0;
  uint64_t started_ = 0;
  bool secret_ = false;
};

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

  ChannelReceiveArguments arguments{};
  auto attempt = [&] {
    arguments.bytes = words_.data();
    arguments.size = words_.size() * sizeof(uint64_t);
    arguments.handles = handles_;
    arguments.handleCount = kMaxMessageHandles;
    arguments.mode = ChannelReadMode::kWhole;
    return channelReceive(channel, &arguments);
  };

  auto status = attempt();

  // When the buffer is too small, the message stays queued and the required size is reported, so
  // growing the buffer and retrying reads the same message.
  if (status == SystemCallError::kBufferTooSmall) {
    if (arguments.messageSize > kMaxMessageSize) {
      return SystemCallError::kOutOfBounds;
    }

    words_.resize(wordsFor(arguments.messageSize));
    status = attempt();
  }

  if (status != SystemCallError::kSuccess) {
    return status;
  }

  size_ = arguments.size;
  handleCount_ = arguments.handleCount;
  drained_ = !(arguments.signals & (kSignalReady | kSignalPeerClosed));
  Note::read(channel, words_.data(), size_, handles_, handleCount_);
  return SystemCallError::kSuccess;
}

namespace {

// Waits on this thread until `channel` has room for a message, or its peer has gone.
SystemCallError waitWritable(ChannelHandle channel) {
  PortHandle port;
  if (auto status = portCreate(&port); status != SystemCallError::kSuccess) {
    return status;
  }

  auto status = objectWaitAsync(channel, port, 0, kSignalWritable | kSignalPeerClosed, kWaitOnce);
  if (status == SystemCallError::kSuccess) {
    PortPacket packet{};
    size_t taken = 1;
    status = portWait(port, &packet, &taken, kDeadlineNever);
  }

  // The binding's last packet is taken before the port closes, since a port closed with packets
  // queued is never freed.
  (void)objectWaitCancel(channel, port, 0);
  for (;;) {
    PortPacket packets[2];
    size_t taken = 2;
    if ((portWait(port, packets, &taken, 0) != SystemCallError::kSuccess) || !taken) {
      break;
    }
  }
  (void)handleClose(port);
  return status;
}
} // namespace

SystemCallError Message::call(ChannelHandle channel, const void *bytes, size_t size,
                              const Handle *handles, size_t handleCount, bool &sent) {
  closeHandles();
  sent = false;

  std::vector<uint64_t> own;
  auto *kept = buffers();
  auto &incoming = kept ? kept->incoming : own;
  incoming.resize(kMaxMessageSize / sizeof(uint64_t));

  ChannelCallArguments arguments{};
  arguments.bytes = bytes;
  arguments.size = size;
  arguments.handles = handles;
  arguments.handleCount = handleCount;

  Note note(channel, bytes, size, handles, handleCount);

  SystemCallError status;
  for (;;) {
    arguments.replyBytes = incoming.data();
    arguments.replySize = kMaxMessageSize;
    arguments.replyHandles = handles_;
    arguments.replyHandleCount = kMaxMessageHandles;
    arguments.written = 0;

    status = channelCall(channel, &arguments, kDeadlineNever);
    sent = arguments.written != 0;

    // A full channel refuses before writing anything, so the call can be made again once there is
    // room, as the outbox does for a call on an executor.
    if ((status != SystemCallError::kNotReady) || sent) {
      break;
    }
    if (auto waited = waitWritable(channel); waited != SystemCallError::kSuccess) {
      note.written(waited);
      return waited;
    }
  }

  // A call whose reply failed was still written.
  note.written(sent ? SystemCallError::kSuccess : status);
  if (status != SystemCallError::kSuccess) {
    return status;
  }

  if (words_.empty()) {
    words_ = reuse();
  }
  words_.resize(std::max(wordsFor(arguments.replySize), kInitialWords));
  memcpy(words_.data(), incoming.data(), arguments.replySize);
  size_ = arguments.replySize;
  handleCount_ = arguments.replyHandleCount;
  Note::read(channel, words_.data(), size_, handles_, handleCount_);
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

namespace {

// rpc::send, for the outbox too. `final` is false where a message the channel refuses for room is
// kept and written later, which records it then.
SystemCallError sendMessage(ChannelHandle channel, const MessageHeader &header,
                            capnp::MessageBuilder &payload, const Handle *handles,
                            size_t handleCount, bool final) {
  Executor::flushWrites();

  // Refused here rather than by the channel, so a message that could never be written is never kept
  // for a full one either. The caller still holds the handles.
  if (handleCount > kMaxMessageHandles) {
    return SystemCallError::kOutOfBounds;
  }

  // This thread's own buffer once its buffers are gone at exit.
  std::vector<uint64_t> own;
  auto *kept = buffers();
  auto &buffer = kept ? kept->outgoing : own;

  auto bytes = assemble(header, payload, buffer);
  if (!bytes) {
    return SystemCallError::kOutOfBounds;
  }

  Note note(channel, buffer.data(), bytes, handles, handleCount);
  auto status = channelWrite(channel, buffer.data(), bytes, handles, handleCount);
  note.written(status, final);

  // Kept for the next message unless it grew past what a receive buffer may keep, so one large
  // message does not hold its memory for the thread's life.
  if (buffer.capacity() > kSpareWords) {
    std::vector<uint64_t>().swap(buffer);
  }

  return status;
}

SystemCallError sendHeader(ChannelHandle channel, const MessageHeader &header, bool final) {
  Executor::flushWrites();

  Note note(channel, &header, sizeof(header), nullptr, 0);
  auto status = channelWrite(channel, &header, sizeof(header), nullptr, 0);
  note.written(status, final);
  return status;
}
} // namespace

SystemCallError send(ChannelHandle channel, const MessageHeader &header,
                     capnp::MessageBuilder &payload, const Handle *handles, size_t handleCount) {
  return sendMessage(channel, header, payload, handles, handleCount, true);
}

SystemCallError send(ChannelHandle channel, const MessageHeader &header) {
  return sendHeader(channel, header, true);
}

SystemCallError call(ChannelHandle channel, const MessageHeader &header,
                     capnp::MessageBuilder &payload, const Handle *handles, size_t handleCount,
                     Message &reply, bool &sent) {
  Executor::flushWrites();

  sent = false;
  if (handleCount > kMaxMessageHandles) {
    return SystemCallError::kOutOfBounds;
  }

  // Assembled in this thread's buffer as send() does; the reply lands in a different one.
  std::vector<uint64_t> own;
  auto *kept = buffers();
  auto &buffer = kept ? kept->outgoing : own;

  auto bytes = assemble(header, payload, buffer);
  if (!bytes) {
    return SystemCallError::kOutOfBounds;
  }

  auto status = reply.call(channel, buffer.data(), bytes, handles, handleCount, sent);
  if (buffer.capacity() > kSpareWords) {
    std::vector<uint64_t>().swap(buffer);
  }
  return status;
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
  // Why room cannot be waited for, once a wait could not be made: the handle was closed, or the
  // binding was refused, as it is with kNoMemory when the kernel is short of memory or this process
  // is at its kernel memory limit. Nothing kept can be written then, so everything left is refused
  // with this status and reported like any other refusal, since dropping it would leave its callers
  // waiting for an answer that never comes. That includes what a failure handler sends in answer.
  // The next message kept starts a new writer, which tries waiting again.
  auto unwaitable = SystemCallError::kSuccess;

  while (state->alive && !state->kept.empty()) {
    auto &next = state->kept.front();
    auto status = unwaitable;
    if (status == SystemCallError::kSuccess) {
      Note note(state->channel, next.words.data(), next.bytes, next.handles.data(),
                next.handles.size());
      status = channelWrite(state->channel, next.words.data(), next.bytes, next.handles.data(),
                            next.handles.size());
      note.written(status, false);

      if (status == SystemCallError::kNotReady) {
        // Room for the largest message, so the head fits when this resumes unless something else
        // wrote first. The peer closing ends the wait too, and the write after it says so.
        unwaitable = co_await Awaitable(state->executor, state->channel,
                                        kSignalWritable | kSignalPeerClosed);
        if (!state->alive) {
          co_return;
        }

        continue;
      }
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
  // A reply left for the wait goes now, while the channel it is written to is still open.
  Executor::flushWrites();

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

// Reports how a reply or call left for the wait went. Written, it is done. Refused for room, it is
// kept and counts as written, as any message a full channel refuses does. Refused for anything
// else, its handles are still this process's, and it is reported as a kept message would be; a
// call is reported for a closed peer too, since its caller is waiting for an answer that will not
// come, where a reply's caller learns of the closed channel from its reader.
static void replyFinished(void *context, SystemCallError status) {
  auto &buffers = *static_cast<Buffers *>(context);
  auto owner = std::move(buffers.replying);
  auto &state = *owner;
  auto isCall = std::exchange(buffers.replyIsCall, false);

  auto *words = buffers.outgoing.data();
  auto bytes = buffers.replyBytes;
  auto count = buffers.replyHandleCount;

  if (status == SystemCallError::kNotReady && state.alive) {
    KeptMessage message;
    message.words.assign(words, words + (bytes + sizeof(uint64_t) - 1) / sizeof(uint64_t));
    message.bytes = bytes;
    message.handles.assign(buffers.replyHandles, buffers.replyHandles + count);
    (void)keep(owner, std::move(message), Outbox::Limit::kNone);
  } else if (status != SystemCallError::kSuccess) {
    for (size_t index = 0; index < count; ++index) {
      (void)handleClose(buffers.replyHandles[index]);
    }

    MessageHeader header;
    memcpy(&header, words, sizeof(header));
    if ((isCall || (status != SystemCallError::kPeerClosed)) && state.alive && state.failed) {
      state.failed(state.failedState, header, status);
    }
  }

  // As sendMessage does after a write.
  if (buffers.outgoing.capacity() > kSpareWords) {
    std::vector<uint64_t>().swap(buffers.outgoing);
  }
}

SystemCallError Outbox::reply(const MessageHeader &header, capnp::MessageBuilder &payload,
                              const Handle *handles, size_t handleCount) {
  return leaveForWait(header, payload, handles, handleCount, false);
}

SystemCallError Outbox::call(const MessageHeader &header, capnp::MessageBuilder &payload,
                             const Handle *handles, size_t handleCount) {
  if (handleCount) {
    return send(header, payload, handles, handleCount, Limit::kNone);
  }
  return leaveForWait(header, payload, handles, handleCount, true);
}

SystemCallError Outbox::leaveForWait(const MessageHeader &header, capnp::MessageBuilder &payload,
                                     const Handle *handles, size_t handleCount, bool isCall) {
  Executor::flushWrites();

  auto &state = *state_;
  auto *kept = buffers();

  // Whatever cannot be left for the wait goes the ordinary way. A traced message is one of them, so
  // its write is timed where it happens, and a message already behind others must stay behind them.
  if (!state.alive || (handleCount > kMaxMessageHandles) || !kept || !state.kept.empty() ||
      traceCaptures(header.flow)) {
    return send(header, payload, handles, handleCount, Limit::kNone);
  }

  auto bytes = assemble(header, payload, kept->outgoing);
  if (!bytes) {
    return SystemCallError::kOutOfBounds;
  }

  kept->replying = state_;
  kept->replyIsCall = isCall;
  kept->replyBytes = bytes;
  kept->replyHandleCount = handleCount;
  if (handleCount) {
    memcpy(kept->replyHandles, handles, handleCount * sizeof(Handle));
  }

  Executor::WriteAtWait write;
  write.channel = state.channel;
  write.bytes = kept->outgoing.data();
  write.size = bytes;
  write.handles = kept->replyHandles;
  write.handleCount = handleCount;
  write.finished = &replyFinished;
  write.context = kept;
  Executor::writeAtWait(write);
  return SystemCallError::kSuccess;
}

SystemCallError Outbox::send(const MessageHeader &header, capnp::MessageBuilder &payload,
                             const Handle *handles, size_t handleCount, Limit limit) {
  Executor::flushWrites();

  auto &state = *state_;
  if (!state.alive) {
    return SystemCallError::kBadFile;
  }
  if (handleCount > kMaxMessageHandles) {
    return SystemCallError::kOutOfBounds;
  }

  // Nothing ahead of it, so the channel decides.
  if (state.kept.empty()) {
    auto status = sendMessage(state.channel, header, payload, handles, handleCount, false);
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
  Executor::flushWrites();

  auto &state = *state_;
  if (!state.alive) {
    return SystemCallError::kBadFile;
  }

  if (state.kept.empty()) {
    auto status = sendHeader(state.channel, header, false);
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
