/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Previewer's end of the media extension protocol
 *   Desktop Libraries
 **********************************************************/
#include "client.h"
#include "protocol.h"
#include <base/executor.h>
#include <base/rpc/client.h>
#include <cstring>
#include <media_extension.rpc.h>
#include <mutex>
#include <thread>

namespace desktop::media::extension {
namespace {

// Serves an extension's reads of the file a container is in, on a thread of its own, so a read that
// waits on a disk or a network holds up nothing else of Previewer's.
class SourceServer final : public rpc::MediaSource::Service {
public:
  explicit SourceServer(std::shared_ptr<Source> source) : source_(std::move(source)) {}

  ~SourceServer() override {
    {
      std::lock_guard held(lock_);
      stopping_ = true;
      if (executor_) {
        auto *executor = executor_;
        executor->post([executor] { executor->stop(); });
      }
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  SourceServer(const SourceServer &) = delete;
  SourceServer &operator=(const SourceServer &) = delete;

  void start(base::Channel channel) {
    thread_ = std::thread([this, channel = std::move(channel)]() mutable {
      base::Executor executor;
      if (!executor.valid()) {
        return;
      }
      rpc::MediaSource::Server server(executor, std::move(channel), *this);
      // The extension closing its end, as it does once it has read the container, ends this.
      server.onEnded([](void *state) { static_cast<base::Executor *>(state)->stop(); }, &executor);
      {
        std::lock_guard held(lock_);
        if (stopping_) {
          return;
        }
        executor_ = &executor;
      }
      server.start();
      executor.run();
      executor.drain();
      std::lock_guard held(lock_);
      executor_ = nullptr;
    });
  }

  base::rpc::Handled read(ReadContext context) override {
    auto params = context.params();
    auto buffer = context.paramHandles.buffer.take();
    if (buffer.valid() && !buffer_.take(std::move(buffer), true)) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }
    auto size = params.getSize();
    auto *into = buffer_.at(0, size);
    context.results().setRead(into && source_->read(params.getOffset(), into, size));
    context.reply();
  }

private:
  std::shared_ptr<Source> source_;
  Incoming buffer_;
  std::mutex lock_;
  base::Executor *executor_ = nullptr;
  bool stopping_ = false;
  std::thread thread_;
};

// An object the extension keeps for this side, closed when this side is done with it.
class Remote {
public:
  Remote(std::shared_ptr<Connection> connection, uint32_t number = 0)
      : connection_(std::move(connection)), number_(number) {}
  ~Remote() { close(); }
  Remote(const Remote &) = delete;
  Remote &operator=(const Remote &) = delete;

protected:
  void close() {
    if (number_ != 0) {
      auto request = extension().closeRequest();
      request.setObject(number_);
      request.send().wait();
      number_ = 0;
    }
  }

  rpc::MediaExtension::Client extension() {
    return rpc::MediaExtension::Client(connection_->transport());
  }

  std::shared_ptr<Connection> connection_;
  uint32_t number_;
};

void describe(const Packet &packet, ::MediaPacket::Builder into) {
  auto data = into.initData();
  data.setOffset(0);
  data.setSize(packet.data.size());
  into.setPts(packet.pts);
  into.setDuration(packet.duration);
  into.setKey(packet.key);
}

class RemoteCursor final : public Cursor, Remote {
public:
  RemoteCursor(std::shared_ptr<Connection> connection, uint32_t number)
      : Remote(std::move(connection), number) {}

  bool next(Packet &packet) override {
    auto request = extension().nextRequest();
    request.setCursor(number_);
    auto answered = request.send().wait();
    if (!answered.ok() || !answered.results().getGot()) {
      return false;
    }
    auto handed = answered.handles.buffer.take();
    if (handed.valid() && !out_.take(std::move(handed))) {
      return false;
    }
    auto described = answered.results().getPacket();
    auto data = described.getData();
    const auto *bytes = out_.at(data);
    if (!bytes) {
      return false;
    }
    packet.data.assign(bytes, bytes + data.getSize());
    packet.pts = described.getPts();
    packet.duration = described.getDuration();
    packet.key = described.getKey();
    return true;
  }

  Time seek(Time time) override {
    auto request = extension().seekRequest();
    request.setCursor(number_);
    request.setTime(time);
    auto answered = request.send().wait();
    return answered.ok() ? answered.results().getTime() : 0;
  }

private:
  Incoming out_;
};

class RemoteContainer final : public Container, Remote {
public:
  RemoteContainer(std::shared_ptr<Connection> connection, std::shared_ptr<Source> source)
      : Remote(std::move(connection)), reads_(std::move(source)) {}
  // The extension lets the file go before the thread serving its reads stops.
  ~RemoteContainer() override { close(); }

  // The extension's reading of it, through a channel this serves; false where it reads none.
  bool open(std::string_view type, uint64_t length) {
    base::ChannelPair pair;
    try {
      pair = base::Channel::create();
    } catch (const std::exception &) {
      return false;
    }
    reads_.start(std::move(pair.first));
    auto request = extension().openRequest();
    request.setType(capnp::Text::Reader(type.data(), type.size()));
    request.setLength(length);
    request.handles.source = std::move(pair.second);
    auto answered = request.send().wait();
    if (!answered.ok() || answered.results().getContainer() == 0) {
      return false;
    }
    number_ = answered.results().getContainer();
    auto handed = answered.handles.buffer.take();
    Incoming described;
    if (handed.valid() && !described.take(std::move(handed))) {
      return false;
    }
    auto results = answered.results();
    format = results.getFormat().cStr();
    tags.title = results.getTitle().cStr();
    tags.artist = results.getArtist().cStr();
    tags.album = results.getAlbum().cStr();
    duration = results.getDuration();
    if (auto picture = results.getPicture(); picture.getSize() != 0) {
      if (const auto *bytes = described.at(picture)) {
        tags.picture.assign(bytes, bytes + picture.getSize());
      }
    }
    for (auto track : results.getTracks()) {
      Track made;
      if (!read(track, described, made)) {
        return false;
      }
      tracks.push_back(std::move(made));
    }
    return true;
  }

  std::unique_ptr<Cursor> cursor(size_t track) override {
    auto request = extension().cursorRequest();
    request.setContainer(number_);
    request.setTrack(static_cast<uint32_t>(track));
    auto answered = request.send().wait();
    if (!answered.ok() || answered.results().getCursor() == 0) {
      return nullptr;
    }
    return std::make_unique<RemoteCursor>(connection_, answered.results().getCursor());
  }

private:
  SourceServer reads_;
};

// Where a track's configuration goes to the extension, in the buffer its packets go in later.
bool writeTrack(const Track &track, Outgoing &in, ::MediaTrack::Builder into) {
  auto *buffer = in.reserve(std::max<size_t>(track.config.size(), 1));
  if (!buffer) {
    return false;
  }
  size_t offset = 0;
  write(track, into, buffer, offset);
  return true;
}

// Packet bytes in the buffer they go in, and the buffer itself where it is new.
template <typename Request> bool attach(const Packet &packet, Outgoing &in, Request &request) {
  auto *into = in.reserve(std::max<size_t>(packet.data.size(), 1));
  if (!into) {
    return false;
  }
  std::memcpy(into, packet.data.data(), packet.data.size());
  describe(packet, request.initPacket());
  if (auto handed = in.give()) {
    request.handles.buffer = std::move(*handed);
  }
  return true;
}

class RemoteVideo final : public VideoDecoder, Remote {
public:
  explicit RemoteVideo(std::shared_ptr<Connection> connection) : Remote(std::move(connection)) {}

  bool open(const Track &track, unsigned threads) {
    auto request = extension().openVideoRequest();
    if (!writeTrack(track, in_, request.initTrack())) {
      return false;
    }
    request.setThreads(threads);
    if (auto handed = in_.give()) {
      request.handles.buffer = std::move(*handed);
    }
    auto answered = request.send().wait();
    number_ = answered.ok() ? answered.results().getDecoder() : 0;
    return number_ != 0;
  }

  bool send(const Packet &packet) override {
    auto request = extension().sendRequest();
    request.setDecoder(number_);
    if (!attach(packet, in_, request)) {
      return false;
    }
    auto answered = request.send().wait();
    return answered.ok() && answered.results().getDecoded();
  }

  bool receive(Picture &picture) override {
    auto request = extension().receiveRequest();
    request.setDecoder(number_);
    auto answered = request.send().wait();
    if (!answered.ok() || !answered.results().getGot()) {
      return false;
    }
    auto handed = answered.handles.buffer.take();
    if (handed.valid() && !out_.take(std::move(handed))) {
      return false;
    }
    auto described = answered.results().getPicture();
    auto chroma = described.getChroma();
    auto depth = described.getDepth();
    auto offsets = described.getOffsets();
    auto strides = described.getStrides();
    auto count = chroma == 0 ? 1u : 3u;
    if (chroma > 3 || depth < 8 || depth > 16 || offsets.size() != count ||
        strides.size() != count || described.getWidth() == 0 || described.getHeight() == 0) {
      return false;
    }
    picture = Picture{};
    picture.pts = described.getPts();
    picture.width = described.getWidth();
    picture.height = described.getHeight();
    picture.depth = depth;
    picture.chroma = static_cast<Picture::Chroma>(chroma);
    picture.matrix = described.getMatrix();
    picture.fullRange = described.getFullRange();
    size_t sample = depth > 8 ? 2 : 1;
    for (unsigned plane = 0; plane < count; ++plane) {
      size_t width = picture.width, rows = picture.height;
      if (plane > 0 && picture.chroma != Picture::Chroma::kFull444) {
        width = (width + 1) / 2;
      }
      if (plane > 0 && picture.chroma == Picture::Chroma::kHalf420) {
        rows = (rows + 1) / 2;
      }
      auto stride = strides[plane];
      const auto *bytes =
          stride >= width * sample ? out_.at(offsets[plane], stride * rows) : nullptr;
      if (!bytes) {
        return false;
      }
      picture.planes[plane] = bytes;
      picture.strides[plane] = static_cast<size_t>(stride);
    }
    return true;
  }

  void drain() override {
    auto request = extension().drainRequest();
    request.setDecoder(number_);
    request.send().wait();
  }

  void reset() override {
    auto request = extension().resetRequest();
    request.setDecoder(number_);
    request.send().wait();
  }

private:
  Outgoing in_;
  Incoming out_;
};

class RemoteAudio final : public AudioDecoder, Remote {
public:
  explicit RemoteAudio(std::shared_ptr<Connection> connection) : Remote(std::move(connection)) {}

  bool open(const Track &track) {
    auto request = extension().openAudioRequest();
    if (!writeTrack(track, in_, request.initTrack())) {
      return false;
    }
    if (auto handed = in_.give()) {
      request.handles.buffer = std::move(*handed);
    }
    auto answered = request.send().wait();
    number_ = answered.ok() ? answered.results().getDecoder() : 0;
    if (number_ == 0) {
      return false;
    }
    rate = answered.results().getRate();
    channels = answered.results().getChannels();
    delay = answered.results().getDelay();
    return true;
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    auto request = extension().decodeRequest();
    request.setDecoder(number_);
    if (!attach(packet, in_, request)) {
      return false;
    }
    auto answered = request.send().wait();
    if (!answered.ok() || !answered.results().getDecoded()) {
      return false;
    }
    auto handed = answered.handles.buffer.take();
    if (handed.valid() && !out_.take(std::move(handed))) {
      return false;
    }
    auto results = answered.results();
    auto samples = results.getSamples();
    const auto *bytes = out_.at(samples);
    if (!bytes || samples.getSize() % sizeof(int16_t) != 0) {
      return false;
    }
    auto at = into.size();
    into.resize(at + samples.getSize() / sizeof(int16_t));
    std::memcpy(into.data() + at, bytes, samples.getSize());
    rate = results.getRate();
    channels = results.getChannels();
    return true;
  }

  void reset() override {
    auto request = extension().resetRequest();
    request.setDecoder(number_);
    request.send().wait();
  }

private:
  Outgoing in_;
  Incoming out_;
};
} // namespace

Connection::Connection(base::Channel channel)
    : transport_(std::make_unique<base::rpc::Client>(std::move(channel),
                                                     rpc::MediaExtension::kInterfaceId)) {}

Connection::~Connection() = default;

std::unique_ptr<Container> Connection::open(std::shared_ptr<Source> source, std::string_view type) {
  if (!source) {
    return nullptr;
  }
  auto length = source->length();
  auto container = std::make_unique<RemoteContainer>(shared_from_this(), std::move(source));
  return container->open(type, length) ? std::move(container) : nullptr;
}

std::unique_ptr<VideoDecoder> Connection::openVideo(const Track &track, unsigned threads) {
  auto decoder = std::make_unique<RemoteVideo>(shared_from_this());
  return decoder->open(track, threads) ? std::move(decoder) : nullptr;
}

std::unique_ptr<AudioDecoder> Connection::openAudio(const Track &track) {
  auto decoder = std::make_unique<RemoteAudio>(shared_from_this());
  return decoder->open(track) ? std::move(decoder) : nullptr;
}
} // namespace desktop::media::extension
