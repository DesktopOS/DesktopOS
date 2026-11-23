/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A media extension's end of the protocol
 *   Desktop Libraries
 **********************************************************/
#include "protocol.h"
#include <base/async.h>
#include <base/channel.h>
#include <base/delivery.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <media/extension.h>
#include <media_extension.rpc.h>
#include <mutex>
#include <thread>

// Serves Previewer for an extension's Provider: each object the provider gives is kept under a
// number, with a thread of its own its calls run on, and the executor's thread answers calls as
// those threads finish them. See library/media/extensions.md#the-protocol.
namespace desktop::media::extension {
namespace {

// How much of the file one read from Previewer brings.
constexpr size_t kReadChunk = 1u << 20;

// A thread that runs jobs in the order they are posted.
class Worker {
public:
  Worker() : thread_([this] { run(); }) {}
  ~Worker() {
    {
      std::lock_guard held(lock_);
      stopping_ = true;
    }
    wake_.notify_one();
    // Its own last job letting it go would wait for itself.
    if (std::this_thread::get_id() == thread_.get_id()) {
      thread_.detach();
    } else {
      thread_.join();
    }
  }
  Worker(const Worker &) = delete;
  Worker &operator=(const Worker &) = delete;

  void post(std::function<void()> job) {
    {
      std::lock_guard held(lock_);
      jobs_.push_back(std::move(job));
    }
    wake_.notify_one();
  }

private:
  void run() {
    for (;;) {
      std::function<void()> job;
      {
        std::unique_lock held(lock_);
        wake_.wait(held, [this] { return stopping_ || !jobs_.empty(); });
        if (jobs_.empty()) {
          return;
        }
        job = std::move(jobs_.front());
        jobs_.pop_front();
      }
      job();
    }
  }

  std::mutex lock_;
  std::condition_variable wake_;
  std::deque<std::function<void()>> jobs_;
  bool stopping_ = false;
  // Last, so it starts once the rest is made.
  std::thread thread_;
};

// The file a container is read from, which Previewer reads for the extension into a buffer the
// extension made, a chunk at a time.
class RemoteSource : public Source {
public:
  RemoteSource(base::Channel channel, uint64_t length)
      : transport_(std::move(channel), rpc::MediaSource::kInterfaceId), length_(length) {}

  uint64_t length() const override { return length_; }

  bool read(uint64_t offset, void *into, size_t size) const override {
    if (offset > length_ || size > length_ - offset) {
      return false;
    }
    std::lock_guard held(lock_);
    auto *bytes = static_cast<uint8_t *>(into);
    auto *buffer = buffer_.reserve(kReadChunk);
    if (!buffer) {
      return false;
    }
    rpc::MediaSource::Client source(transport_);
    while (size > 0) {
      auto chunk = std::min(size, kReadChunk);
      auto request = source.readRequest();
      request.setOffset(offset);
      request.setSize(chunk);
      if (auto handed = buffer_.give(true)) {
        request.handles.buffer = std::move(*handed);
      }
      auto answered = request.send().wait();
      if (!answered.ok() || !answered.results().getRead()) {
        return false;
      }
      std::memcpy(bytes, buffer, chunk);
      bytes += chunk;
      offset += chunk;
      size -= chunk;
    }
    return true;
  }

private:
  mutable std::mutex lock_;
  mutable base::rpc::Client transport_;
  uint64_t length_;
  mutable Outgoing buffer_;
};

// One object the provider gave, kept under a number until Previewer closes it.
struct Object {
  virtual ~Object() = default;
  virtual Worker &worker() = 0;
};

// An object's state and the thread its calls run on, which is stopped before the state goes.
template <typename State> struct Held final : Object {
  Worker &worker() override { return worker_; }
  State state;
  Worker worker_;
};

struct Reader {
  std::shared_ptr<RemoteSource> source;
  std::unique_ptr<Container> container;
  Outgoing out;
};

struct Reading {
  // The container's object, which lasts as long as its cursors do.
  std::shared_ptr<Object> container;
  std::unique_ptr<Cursor> cursor;
  Outgoing out;
};

struct Pictures {
  std::unique_ptr<VideoDecoder> decoder;
  Incoming in;
  Outgoing out;
};

struct Sounds {
  std::unique_ptr<AudioDecoder> decoder;
  Incoming in;
  Outgoing out;
  std::vector<int16_t> samples;
};

// A packet a message describes, its bytes in `in`; false where they are not there.
bool packetOf(::MediaPacket::Reader described, const Incoming &in, Packet &packet) {
  auto data = described.getData();
  const auto *bytes = in.at(data);
  if (!bytes) {
    return false;
  }
  packet.data.assign(bytes, bytes + data.getSize());
  packet.pts = described.getPts();
  packet.duration = described.getDuration();
  packet.key = described.getKey();
  return true;
}

// A picture's planes, each `rows` rows of `width` bytes, copied one after another into `out`.
struct Planes {
  uint64_t offsets[3] = {};
  uint64_t strides[3] = {};
  int count = 0;
};

bool copyPlanes(const Picture &picture, Outgoing &out, Planes &planes) {
  if (!picture.planes[0] || picture.width == 0 || picture.height == 0) {
    return false;
  }
  size_t sample = picture.depth > 8 ? 2 : 1;
  size_t widths[3] = {picture.width}, heights[3] = {picture.height};
  planes.count = picture.chroma == Picture::Chroma::kGray ? 1 : 3;
  for (int plane = 1; plane < planes.count; ++plane) {
    auto halfWidth = picture.chroma != Picture::Chroma::kFull444;
    auto halfHeight = picture.chroma == Picture::Chroma::kHalf420;
    widths[plane] = halfWidth ? (picture.width + 1) / 2 : picture.width;
    heights[plane] = halfHeight ? (picture.height + 1) / 2 : picture.height;
    if (!picture.planes[plane]) {
      return false;
    }
  }
  size_t total = 0;
  for (int plane = 0; plane < planes.count; ++plane) {
    planes.offsets[plane] = total;
    planes.strides[plane] = widths[plane] * sample;
    total += planes.strides[plane] * heights[plane];
  }
  auto *into = out.reserve(total);
  if (!into) {
    return false;
  }
  for (int plane = 0; plane < planes.count; ++plane) {
    for (size_t row = 0; row < heights[plane]; ++row) {
      std::memcpy(into + planes.offsets[plane] + row * planes.strides[plane],
                  picture.planes[plane] + row * picture.strides[plane], planes.strides[plane]);
    }
  }
  return true;
}

class Service : public rpc::MediaExtension::Service {
public:
  Service(base::Executor &executor, Provider &provider)
      : executor_(executor), provider_(provider) {}

  base::rpc::Handled open(OpenContext context) override {
    auto params = context.params();
    auto source = context.paramHandles.source.take();
    std::string type(params.getType().cStr(), params.getType().size());
    if (!source.valid() || !isContainerType(type)) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }
    auto held = std::make_shared<Held<Reader>>();
    held->state.source = std::make_shared<RemoteSource>(std::move(source), params.getLength());
    // Jobs borrow their object, which the handler awaiting them holds, so that its thread never
    // lets it go itself.
    auto *reader = held.get();
    auto opened = co_await perform<bool>(*held, [this, reader, type] {
      reader->state.container = provider_.open(reader->state.source, type);
      return reader->state.container != nullptr;
    });
    auto answer = context.results();
    if (!opened.value_or(false)) {
      answer.setContainer(0);
      context.reply();
      co_return;
    }
    // Its tracks' configurations, then its picture, in its buffer.
    const auto &container = *held->state.container;
    size_t total = container.tags.picture.size();
    for (const auto &track : container.tracks) {
      total += track.config.size();
    }
    auto *buffer = held->state.out.reserve(std::max<size_t>(total, 1));
    if (!buffer) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }
    size_t offset = 0;
    auto tracks = answer.initTracks(static_cast<unsigned>(container.tracks.size()));
    for (size_t index = 0; index < container.tracks.size(); ++index) {
      write(container.tracks[index], tracks[static_cast<unsigned>(index)], buffer, offset);
    }
    auto picture = answer.initPicture();
    picture.setOffset(offset);
    picture.setSize(container.tags.picture.size());
    if (!container.tags.picture.empty()) {
      std::memcpy(buffer + offset, container.tags.picture.data(), container.tags.picture.size());
    }
    answer.setFormat(container.format.c_str());
    answer.setTitle(container.tags.title.c_str());
    answer.setArtist(container.tags.artist.c_str());
    answer.setAlbum(container.tags.album.c_str());
    answer.setDuration(container.duration);
    if (auto handed = held->state.out.give()) {
      context.handles.buffer = std::move(*handed);
    }
    answer.setContainer(keep(held));
    context.reply();
  }

  base::rpc::Handled cursor(CursorContext context) override {
    auto params = context.params();
    auto container = objects_.find(params.getContainer());
    auto *reader = container == objects_.end()
                       ? nullptr
                       : dynamic_cast<Held<Reader> *>(container->second.get());
    if (!reader) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto held = std::make_shared<Held<Reading>>();
    held->state.container = container->second;
    auto track = params.getTrack();
    auto *reading = held.get();
    auto made = co_await perform<bool>(*held, [reading, reader, track] {
      reading->state.cursor = track < reader->state.container->tracks.size()
                                  ? reader->state.container->cursor(track)
                                  : nullptr;
      return reading->state.cursor != nullptr;
    });
    context.results().setCursor(made.value_or(false) ? keep(held) : 0);
    context.reply();
  }

  base::rpc::Handled next(NextContext context) override {
    auto *held = find<Reading>(context.params().getCursor());
    if (!held) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    struct Next {
      bool got = false, failed = false;
      Packet packet;
      std::optional<base::Pageset> handed;
    };
    auto result = co_await perform<Next>(*held, [held] {
      Next next;
      auto &reading = held->state;
      if (!reading.cursor->next(next.packet)) {
        return next;
      }
      auto *into = reading.out.reserve(std::max<size_t>(next.packet.data.size(), 1));
      if (!into) {
        next.failed = true;
        return next;
      }
      std::memcpy(into, next.packet.data.data(), next.packet.data.size());
      next.handed = reading.out.give();
      next.got = true;
      return next;
    });
    if (!result || result->failed) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }
    auto answer = context.results();
    answer.setGot(result->got);
    if (result->got) {
      describe(result->packet, 0, answer.initPacket());
      if (result->handed) {
        context.handles.buffer = std::move(*result->handed);
      }
    }
    context.reply();
  }

  base::rpc::Handled seek(SeekContext context) override {
    auto params = context.params();
    auto *held = find<Reading>(params.getCursor());
    if (!held) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto time = params.getTime();
    auto reached =
        co_await perform<Time>(*held, [held, time] { return held->state.cursor->seek(time); });
    context.results().setTime(reached.value_or(0));
    context.reply();
  }

  base::rpc::Handled openVideo(OpenVideoContext context) override {
    auto params = context.params();
    auto held = std::make_shared<Held<Pictures>>();
    auto *pictures = held.get();
    auto buffer = std::make_shared<base::Pageset>(context.paramHandles.buffer.take());
    // The track's configuration is in the buffer, read on the decoder's thread with the rest.
    auto described = std::make_shared<capnp::MallocMessageBuilder>();
    described->setRoot(params.getTrack());
    auto threads = std::clamp(params.getThreads(), 1u, 64u);
    auto opened = co_await perform<bool>(*held, [this, pictures, described, buffer, threads] {
      Track track;
      if (buffer->valid() && !pictures->state.in.take(std::move(*buffer))) {
        return false;
      }
      if (!read(described->getRoot<::MediaTrack>().asReader(), pictures->state.in, track) ||
          !track.video) {
        return false;
      }
      pictures->state.decoder = provider_.openVideo(track, threads);
      return pictures->state.decoder != nullptr;
    });
    context.results().setDecoder(opened.value_or(false) ? keep(held) : 0);
    context.reply();
  }

  base::rpc::Handled send(SendContext context) override {
    auto params = context.params();
    auto *held = find<Pictures>(params.getDecoder());
    if (!held) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto buffer = std::make_shared<base::Pageset>(context.paramHandles.buffer.take());
    auto described = std::make_shared<capnp::MallocMessageBuilder>();
    described->setRoot(params.getPacket());
    auto decoded = co_await perform<bool>(*held, [held, buffer, described] {
      auto &pictures = held->state;
      if (buffer->valid() && !pictures.in.take(std::move(*buffer))) {
        return false;
      }
      Packet packet;
      return packetOf(described->getRoot<::MediaPacket>().asReader(), pictures.in, packet) &&
             pictures.decoder->send(packet);
    });
    context.results().setDecoded(decoded.value_or(false));
    context.reply();
  }

  base::rpc::Handled receive(ReceiveContext context) override {
    auto *held = find<Pictures>(context.params().getDecoder());
    if (!held) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    struct Received {
      bool got = false;
      Picture picture;
      Planes planes;
      std::optional<base::Pageset> handed;
    };
    auto result = co_await perform<Received>(*held, [held] {
      Received received;
      auto &pictures = held->state;
      if (pictures.decoder->receive(received.picture) &&
          copyPlanes(received.picture, pictures.out, received.planes)) {
        received.got = true;
        received.handed = pictures.out.give();
      }
      return received;
    });
    auto answer = context.results();
    answer.setGot(result && result->got);
    if (result && result->got) {
      const auto &picture = result->picture;
      auto described = answer.initPicture();
      described.setPts(picture.pts);
      described.setWidth(picture.width);
      described.setHeight(picture.height);
      described.setDepth(picture.depth);
      described.setChroma(static_cast<uint8_t>(picture.chroma));
      described.setMatrix(picture.matrix);
      described.setFullRange(picture.fullRange);
      auto count = static_cast<unsigned>(result->planes.count);
      auto offsets = described.initOffsets(count);
      auto strides = described.initStrides(count);
      for (unsigned plane = 0; plane < count; ++plane) {
        offsets.set(plane, result->planes.offsets[plane]);
        strides.set(plane, result->planes.strides[plane]);
      }
      if (result->handed) {
        context.handles.buffer = std::move(*result->handed);
      }
    }
    context.reply();
  }

  base::rpc::Handled drain(DrainContext context) override {
    auto *held = find<Pictures>(context.params().getDecoder());
    if (!held) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    co_await perform<bool>(*held, [held] {
      held->state.decoder->drain();
      return true;
    });
    context.reply();
  }

  base::rpc::Handled reset(ResetContext context) override {
    auto object = context.params().getDecoder();
    if (auto *pictures = find<Pictures>(object)) {
      co_await perform<bool>(*pictures, [pictures] {
        pictures->state.decoder->reset();
        return true;
      });
    } else if (auto *sounds = find<Sounds>(object)) {
      co_await perform<bool>(*sounds, [sounds] {
        sounds->state.decoder->reset();
        return true;
      });
    } else {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled openAudio(OpenAudioContext context) override {
    auto params = context.params();
    auto held = std::make_shared<Held<Sounds>>();
    auto *sounds = held.get();
    auto buffer = std::make_shared<base::Pageset>(context.paramHandles.buffer.take());
    auto described = std::make_shared<capnp::MallocMessageBuilder>();
    described->setRoot(params.getTrack());
    auto opened = co_await perform<bool>(*held, [this, sounds, described, buffer] {
      Track track;
      if (buffer->valid() && !sounds->state.in.take(std::move(*buffer))) {
        return false;
      }
      if (!read(described->getRoot<::MediaTrack>().asReader(), sounds->state.in, track) ||
          track.video) {
        return false;
      }
      sounds->state.decoder = provider_.openAudio(track);
      return sounds->state.decoder != nullptr;
    });
    auto answer = context.results();
    if (!opened.value_or(false)) {
      answer.setDecoder(0);
      context.reply();
      co_return;
    }
    const auto &decoder = *held->state.decoder;
    answer.setRate(decoder.rate);
    answer.setChannels(decoder.channels);
    answer.setDelay(decoder.delay);
    answer.setDecoder(keep(held));
    context.reply();
  }

  base::rpc::Handled decode(DecodeContext context) override {
    auto params = context.params();
    auto *held = find<Sounds>(params.getDecoder());
    if (!held) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto buffer = std::make_shared<base::Pageset>(context.paramHandles.buffer.take());
    auto described = std::make_shared<capnp::MallocMessageBuilder>();
    described->setRoot(params.getPacket());
    struct Decoded {
      bool decoded = false;
      size_t samples = 0;
      uint32_t rate = 0, channels = 0;
      std::optional<base::Pageset> handed;
    };
    auto result = co_await perform<Decoded>(*held, [held, buffer, described] {
      Decoded decoded;
      auto &sounds = held->state;
      if (buffer->valid() && !sounds.in.take(std::move(*buffer))) {
        return decoded;
      }
      Packet packet;
      sounds.samples.clear();
      if (!packetOf(described->getRoot<::MediaPacket>().asReader(), sounds.in, packet) ||
          !sounds.decoder->decode(packet, sounds.samples)) {
        return decoded;
      }
      auto bytes = sounds.samples.size() * sizeof(int16_t);
      auto *into = sounds.out.reserve(std::max<size_t>(bytes, 1));
      if (!into) {
        return decoded;
      }
      std::memcpy(into, sounds.samples.data(), bytes);
      decoded.decoded = true;
      decoded.samples = sounds.samples.size();
      decoded.rate = sounds.decoder->rate;
      decoded.channels = sounds.decoder->channels;
      decoded.handed = sounds.out.give();
      return decoded;
    });
    auto answer = context.results();
    answer.setDecoded(result && result->decoded);
    if (result && result->decoded) {
      auto samples = answer.initSamples();
      samples.setOffset(0);
      samples.setSize(result->samples * sizeof(int16_t));
      answer.setRate(result->rate);
      answer.setChannels(result->channels);
      if (result->handed) {
        context.handles.buffer = std::move(*result->handed);
      }
    }
    context.reply();
  }

  base::rpc::Handled close(CloseContext context) override {
    auto number = context.params().getObject();
    auto found = objects_.find(number);
    if (found == objects_.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    // Whatever its thread was doing finishes before it goes, so that no job outlives it.
    auto object = found->second;
    co_await perform<bool>(*object, [] { return true; });
    objects_.erase(number);
    object.reset();
    context.reply();
  }

private:
  // Runs `job` on `object`'s thread, and gives what it answers once it has; nothing if the job was
  // dropped unanswered.
  template <typename Result, typename Job>
  base::Async<std::optional<Result>> perform(Object &object, Job job) {
    base::Delivery<Result> delivery(executor_);
    auto deliver = delivery.sender();
    object.worker().post([job = std::move(job), deliver]() mutable { deliver(job()); });
    co_return co_await delivery;
  }

  template <typename State> Held<State> *find(uint32_t number) {
    auto found = objects_.find(number);
    return found == objects_.end() ? nullptr : dynamic_cast<Held<State> *>(found->second.get());
  }

  // Keeps an object under a number of its own, which answers name it by.
  uint32_t keep(std::shared_ptr<Object> object) {
    while (next_ == 0 || objects_.contains(next_)) {
      ++next_;
    }
    objects_[next_] = std::move(object);
    return next_++;
  }

  static void describe(const Packet &packet, uint64_t offset, ::MediaPacket::Builder into) {
    auto data = into.initData();
    data.setOffset(offset);
    data.setSize(packet.data.size());
    into.setPts(packet.pts);
    into.setDuration(packet.duration);
    into.setKey(packet.key);
  }

  base::Executor &executor_;
  Provider &provider_;
  std::map<uint32_t, std::shared_ptr<Object>> objects_;
  uint32_t next_ = 1;
};
} // namespace

int serve(Provider &provider) {
  base::Channel channel(
      ChannelHandle(static_cast<uint64_t>(base::takeStartupHandle(kExtensionStartupHandle))));
  if (!channel.valid()) {
    return 2;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  // The objects go before the executor, each thread finishing what it was doing first.
  {
    Service service(executor, provider);
    rpc::MediaExtension::Server server(executor, std::move(channel), service);
    // Previewer closing its end, as it does once it has shown the file, ends this.
    server.onEnded([](void *state) { static_cast<base::Executor *>(state)->stop(); }, &executor);
    server.start();
    executor.run();
    executor.drain();
  }
  return 0;
}
} // namespace desktop::media::extension
