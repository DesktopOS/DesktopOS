/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's sound card
 *   Desktop VM Manager
 **********************************************************/
#include "sound.h"
#include <algorithm>
#include <atomic>
#include <base/log.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/thread.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <playback.rpc.h>
#include <string.h>
#include <utility>

namespace desktop::vms::worker::virtio {
namespace {

// Queues.
constexpr unsigned kControl = 0;
constexpr unsigned kOutput = 2;
constexpr unsigned kQueues = 4;

// Requests.
constexpr uint32_t kStreamInformation = 0x0100;
constexpr uint32_t kSetParameters = 0x0101;
constexpr uint32_t kPrepare = 0x0102;
constexpr uint32_t kRelease = 0x0103;
constexpr uint32_t kStart = 0x0104;
constexpr uint32_t kStop = 0x0105;
constexpr uint32_t kMapInformation = 0x0200;

// Answers.
constexpr uint32_t kOk = 0x8000;
constexpr uint32_t kMalformed = 0x8001;
constexpr uint32_t kUnsupported = 0x8002;

// Signed samples of 16 bits, the one format the Audio service takes.
constexpr uint8_t kSamples16 = 5;

// The rates it takes, by virtio's numbers for them.
constexpr uint32_t kRates[] = {0,     8000,  11025, 16000, 22050,  32000, 44100,
                               48000, 64000, 88200, 96000, 176400, 192000};

// A channel map's positions.
constexpr uint8_t kFrontLeft = 3;
constexpr uint8_t kFrontRight = 4;

struct Configuration {
  uint32_t jacks;
  uint32_t streams;
  uint32_t maps;
  uint32_t controls;
};
struct Query {
  uint32_t code;
  uint32_t start;
  uint32_t count;
  uint32_t size;
};
struct StreamInformation {
  uint32_t node;
  uint32_t features;
  uint64_t formats;
  uint64_t rates;
  uint8_t direction;
  uint8_t fewestChannels;
  uint8_t mostChannels;
  uint8_t unused[5];
};
struct MapInformation {
  uint32_t node;
  uint8_t direction;
  uint8_t channels;
  uint8_t positions[18];
};
struct StreamRequest {
  uint32_t code;
  uint32_t stream;
};
struct Parameters {
  StreamRequest request;
  uint32_t bufferBytes;
  uint32_t periodBytes;
  uint32_t features;
  uint8_t channels;
  uint8_t format;
  uint8_t rate;
  uint8_t unused;
};
// What precedes a buffer's samples, the stream's number, and what follows them.
constexpr size_t kSamplesAt = sizeof(uint32_t);
struct Played {
  uint32_t status;
  uint32_t latency;
};

// Buffers shorter than this, in a share of a second, say that Linux keeps little ahead.
constexpr uint32_t kInteractive = 50;

// How often the service is tried again while it cannot play.
constexpr auto kRetry = std::chrono::seconds(2);

std::chrono::nanoseconds timeOf(size_t bytes, uint32_t rate, uint32_t frame) {
  return std::chrono::nanoseconds(static_cast<int64_t>(bytes / frame * 1'000'000'000 / rate));
}
} // namespace

Sound::Sound(Memory &memory, std::function<void()> raise, std::mutex &lock)
    : Device(kSound, kIndirect, kQueues, memory, std::move(raise)), lock_(lock),
      queued_(executor_) {}

Sound::~Sound() {
  if (thread_.joinable()) {
    executor_.stop();
    thread_.join();
  }
}

uint32_t Sound::configuration(uint64_t offset, unsigned size) {
  Configuration configuration = {0, 1, 1, 0};
  return field(&configuration, sizeof(configuration), offset, size);
}

void Sound::reset() {
  end();
  // The queues are new, so nothing goes back.
  for (auto &piece : std::exchange(pieces_, {})) {
    piece->given = true;
  }
  format_ = {};
}

bool Sound::settle(std::unique_lock<std::mutex> &) {
  giveAll();
  return true;
}

bool Sound::save(Saved &saved) {
  Device::save(saved);
  saved.put(format_).put(playing_);
  return true;
}

bool Sound::load(Loaded &loaded) {
  auto playing = false;
  if (!Device::load(loaded) || !loaded.get(format_) || !loaded.get(playing)) {
    return false;
  }
  if (playing) {
    begin();
  }
  return true;
}

void Sound::notified(unsigned index) {
  // What Linux offers for events and for recordings is never used: there are none.
  if ((index != kControl) && (index != kOutput)) {
    return;
  }
  auto &requests = queue(index);
  Chain chain;
  auto any = false;
  while (requests.take(memory_, chain)) {
    if (index == kControl) {
      requests.give(memory_, chain.head, control(chain));
      any = true;
      continue;
    }
    uint32_t stream = 0;
    auto whole = (chain.read(0, &stream, sizeof(stream)) == sizeof(stream)) && !stream &&
                 (chain.writableSize() >= sizeof(Played));
    if (!whole || !format_.rate) {
      Played answer = {kMalformed, 0};
      auto written = chain.write(0, &answer, sizeof(answer));
      requests.give(memory_, chain.head, static_cast<uint32_t>(written));
      any = true;
      continue;
    }
    auto piece = std::make_shared<Piece>();
    piece->chain = std::move(chain);
    pieces_.push_back(std::move(piece));
  }
  if (any && requests.interrupts(memory_)) {
    used();
  }
  if ((index == kOutput) && playing_) {
    tell();
  }
}

uint32_t Sound::control(Chain &chain) {
  StreamRequest request = {};
  auto status = kOk;
  size_t written = 0;
  auto known = chain.read(0, &request, sizeof(request)) >= sizeof(request.code);
  switch (known ? request.code : 0) {
  case kStreamInformation:
  case kMapInformation: {
    // One of each, which the answer's structures follow the status for.
    Query query;
    if ((chain.read(0, &query, sizeof(query)) != sizeof(query)) || query.start ||
        (query.count != 1)) {
      status = kMalformed;
      break;
    }
    if (request.code == kStreamInformation) {
      StreamInformation information = {};
      information.formats = uint64_t{1} << kSamples16;
      for (size_t rate = 1; rate < std::size(kRates); ++rate) {
        information.rates |= uint64_t{1} << rate;
      }
      information.fewestChannels = 1;
      information.mostChannels = 2;
      written = chain.write(sizeof(status), &information,
                            std::min<size_t>(sizeof(information), query.size));
    } else {
      MapInformation information = {0, 0, 2, {kFrontLeft, kFrontRight}};
      written = chain.write(sizeof(status), &information,
                            std::min<size_t>(sizeof(information), query.size));
    }
    break;
  }
  case kSetParameters:
    status = set(chain);
    break;
  case kPrepare:
    status = (!request.stream && format_.rate) ? kOk : kMalformed;
    break;
  case kStart:
    if (request.stream || !format_.rate) {
      status = kMalformed;
    } else if (!playing_) {
      begin();
    }
    break;
  case kStop:
    end();
    break;
  case kRelease:
    // Once every buffer has gone back.
    end();
    giveAll();
    break;
  case 0:
    status = kMalformed;
    break;
  default:
    status = kUnsupported;
    break;
  }
  written += chain.write(0, &status, sizeof(status));
  return static_cast<uint32_t>(written);
}

uint32_t Sound::set(const Chain &chain) {
  Parameters parameters;
  if ((chain.read(0, &parameters, sizeof(parameters)) != sizeof(parameters)) ||
      parameters.request.stream || playing_) {
    return kMalformed;
  }
  if ((parameters.format != kSamples16) || !parameters.rate ||
      (parameters.rate >= std::size(kRates)) || !parameters.channels || (parameters.channels > 2) ||
      parameters.features) {
    return kUnsupported;
  }
  format_ = {kRates[parameters.rate], parameters.channels};
  format_.interactive =
      uint64_t{parameters.periodBytes} * kInteractive < uint64_t{format_.rate} * format_.frame();
  return kOk;
}

void Sound::begin() {
  playing_ = true;
  auto turn = ++turn_;
  if (!thread_.joinable()) {
    thread_ = std::thread([this] {
      (void)base::threadSetLatency(ThreadLatency::kInteractive);
      executor_.run();
    });
  }
  executor_.post([this, turn] { executor_.spawn(play(turn)); });
}

void Sound::end() {
  if (playing_) {
    playing_ = false;
    ++turn_;
    tell();
  }
}

void Sound::tell() {
  executor_.post([this] {
    ++told_;
    queued_.notify();
  });
}

void Sound::give(Piece &piece, uint32_t ahead) {
  if (std::exchange(piece.given, true)) {
    return;
  }
  Played answer = {kOk, ahead};
  auto written = piece.chain.write(0, &answer, sizeof(answer));
  auto &buffers = queue(kOutput);
  buffers.give(memory_, piece.chain.head, static_cast<uint32_t>(written));
  if (buffers.interrupts(memory_)) {
    used();
  }
}

void Sound::giveAll() {
  for (auto &piece : std::exchange(pieces_, {})) {
    give(*piece, 0);
  }
}

bool Sound::current(uint64_t turn, Format &format) {
  std::lock_guard held(lock_);
  format = format_;
  return playing_ && (turn == turn_);
}

Sound::Taken Sound::take(uint64_t turn, const Format &format, void *to, size_t room) {
  std::lock_guard held(lock_);
  if (!playing_ || (turn != turn_)) {
    return {};
  }
  // A buffer with less than a frame in it, which Linux does not send, goes back with the next.
  auto next = std::ranges::find_if(pieces_, [&](const auto &piece) {
    return piece->taken + format.frame() <= piece->chain.readableSize() - kSamplesAt;
  });
  if (next == pieces_.end()) {
    return {};
  }
  auto &piece = **next;
  auto left = piece.chain.readableSize() - kSamplesAt - piece.taken;
  auto bytes = std::min(left, room);
  bytes -= bytes % format.frame();
  if (to) {
    piece.chain.read(kSamplesAt + piece.taken, to, bytes);
  }
  piece.taken += bytes;
  return {bytes, (left - bytes < format.frame()) ? *next : nullptr};
}

void Sound::finish(const Taken &taken, uint32_t ahead) {
  if (!taken.finished) {
    return;
  }
  std::lock_guard held(lock_);
  while (!taken.finished->given && !pieces_.empty()) {
    give(*pieces_.front(), ahead);
    pieces_.pop_front();
  }
}

base::Task Sound::play(uint64_t turn) {
  Format format;
  auto told = false;
  while (current(turn, format) && !co_await sound(turn, format)) {
    if (!std::exchange(told, true)) {
      base::logInfo("Linux plays unheard: the Audio service has no output for it.");
    }
    if (!co_await pass(turn, format, kRetry)) {
      break;
    }
  }
}

base::Async<bool> Sound::sound(uint64_t turn, Format format) {
  auto opened = co_await base::openService(executor_, "audio");
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Audio::kInterfaceId);
  transport.start();
  struct Stop {
    base::rpc::Client &transport;
    ~Stop() { transport.stop(); }
  } stop{transport};
  rpc::Audio::Client audio(transport);
  auto configure = audio.configureRequest();
  configure.setSampleRate(format.rate);
  configure.setChannels(format.channels);
  configure.setLatency(format.interactive ? ::Audio::Latency::INTERACTIVE
                                          : ::Audio::Latency::PLAYBACK);
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    co_return false;
  }
  auto depth = std::max<uint32_t>(configured.results().getQueueBuffers(), 1);
  auto pages = configured.handles.pages.take();
  base::Vmar mapping;
  uint8_t *samples = nullptr;
  uint64_t size = 0;
  try {
    size = pages.size();
    mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    samples = reinterpret_cast<uint8_t *>(mapping.map(pages, size, MemoryPermissions::kReadWrite,
                                                      MemoryCache::kWriteBack, 0, mapping.start()));
  } catch (const std::exception &) {
    co_return false;
  }

  struct Queued {
    rpc::Audio::SubmitSend send;
    Taken taken;
  };
  std::deque<Queued> queued;
  Format now;
  while (current(turn, now)) {
    auto told = told_;
    while (queued.size() < depth) {
      auto acquired = co_await audio.acquireRequest().send();
      if (!acquired.ok()) {
        co_return false;
      }
      auto lease = acquired.results();
      auto room = size_t{lease.getCapacityFrames()} * format.frame();
      if ((lease.getOffset() > size) || (room > size - lease.getOffset())) {
        co_return false;
      }
      auto taken = take(turn, format, samples + lease.getOffset(), room);
      if (!taken.bytes) {
        auto discard = audio.discardRequest();
        discard.setBuffer(lease.getBuffer());
        discard.setLease(lease.getLease());
        (void)co_await discard.send();
        break;
      }
      std::atomic_thread_fence(std::memory_order_release);
      auto submit = audio.submitRequest();
      submit.setBuffer(lease.getBuffer());
      submit.setLease(lease.getLease());
      submit.setFrames(static_cast<uint32_t>(taken.bytes / format.frame()));
      queued.push_back({submit.send(), std::move(taken)});
    }
    if (queued.empty()) {
      if (told == told_) {
        co_await queued_;
      }
      continue;
    }
    auto played = co_await queued.front().send;
    if (!played.ok()) {
      co_return false;
    }
    // What is still to be heard, which Linux tells programs as the card's delay.
    finish(queued.front().taken, static_cast<uint32_t>(uint64_t{played.results().getLatency()} *
                                                       format.rate / 1'000'000 * format.frame()));
    queued.pop_front();
  }
  co_return true;
}

base::Async<bool> Sound::pass(uint64_t turn, Format format, std::chrono::nanoseconds time) {
  // What a service took and then failed is over.
  {
    std::lock_guard held(lock_);
    while (!pieces_.empty() && pieces_.front()->taken) {
      give(*pieces_.front(), 0);
      pieces_.pop_front();
    }
  }
  auto timer = base::Timer::create();
  auto at = base::MonotonicClock::now();
  auto until = at + time;
  Format now;
  while (current(turn, now) && (at < until)) {
    auto taken = take(turn, format, nullptr, size_t{format.rate} / 100 * format.frame());
    if (!taken.bytes) {
      co_await queued_;
      at = std::max(at, base::MonotonicClock::now());
      continue;
    }
    at += timeOf(taken.bytes, format.rate, format.frame());
    timer.set(at);
    co_await base::Awaitable(executor_, timer.handle());
    finish(taken, 0);
  }
  co_return current(turn, now);
}
} // namespace desktop::vms::worker::virtio
