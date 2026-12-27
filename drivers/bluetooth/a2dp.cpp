/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound to a Bluetooth audio device
 *   Desktop Drivers
 **********************************************************/
#include "a2dp.h"
#include "answer.h"

#include <algorithm>
#include <atomic>
#include <base/log.h>
#include <base/system/process.h>
#include <base/timer.h>
#include <cmath>
#include <cstring>
#include <utility>

namespace desktop::bluetooth {
namespace {
using avdtp::Kind;
using avdtp::Message;
using avdtp::Signal;

// How long a peer has to answer a command, and to open a channel.
constexpr auto kReplyWait = std::chrono::seconds(4);

// How long a peer that connected by itself has to set the stream up before this side does, as
// Android gives one, and how long lies between this side's attempts.
constexpr auto kPeerLeads = std::chrono::seconds(2);
constexpr auto kRetryWait = std::chrono::seconds(2);
constexpr int kTries = 3;

// How long after a session ends its stream is suspended, so one track after another does not stop
// the headphones' own amplifier, and how often a stream a session cannot play through is started
// again.
constexpr auto kRest = std::chrono::seconds(5);
constexpr auto kRestartWait = std::chrono::seconds(2);

// How long a peer has to say what volume it keeps before its output is listed without.
constexpr auto kVolumeWait = std::chrono::seconds(2);

// A session further behind its clock than this goes on from now, dropping nothing.
constexpr auto kLate = std::chrono::milliseconds(200);

// How long headphones take from a sample arriving to its being heard, until they say.
constexpr uint32_t kAssumedDelayFrames = avdtp::kRate * 150 / 1000;

// The media packets that wait for the radio before the oldest is dropped, about a quarter of a
// second of either codec, and the most a packet carries: what is left of the longest one the
// radio sends at once, after L2CAP's header.
constexpr uint16_t kMostWaiting = 14;
constexpr size_t kMostPacket = 1021 - 4;

constexpr const char *kOutput = "stream";

uint8_t endpoint(uint8_t id) { return static_cast<uint8_t>(id << 2); }

bool accepted(const std::optional<Message> &reply) {
  return reply && (reply->kind == Kind::kAccept);
}

base::Task expire(base::Executor &executor,
                  std::shared_ptr<Answer<std::optional<Message>>> answer) {
  auto timer = base::Timer::create();
  timer.setAfter(kReplyWait);
  (void)co_await base::Awaitable(executor, timer.handle());
  answer->offer(std::nullopt);
}

// A volume of the stream's as one of the voice link's, which has fewer, and back.
uint8_t voiceVolumeOf(uint8_t volume) {
  return static_cast<uint8_t>((volume * hfp::kLoudest + avrcp::kLoudest / 2) / avrcp::kLoudest);
}
uint8_t streamVolumeOf(uint8_t volume) {
  return static_cast<uint8_t>((volume * avrcp::kLoudest + hfp::kLoudest / 2) / hfp::kLoudest);
}

base::MonotonicClock::duration timeOf(uint64_t frames) {
  return std::chrono::nanoseconds(frames * 1'000'000'000 / avdtp::kRate);
}
uint32_t framesOf(base::MonotonicClock::duration time) {
  return static_cast<uint32_t>(time / std::chrono::microseconds(1) * avdtp::kRate / 1'000'000);
}
} // namespace

// One connection to the device.
class AudioPeer::Output : public rpc::AudioOutput::Service {
public:
  explicit Output(AudioPeer &peer) : peer_(peer) {}

  base::rpc::Handled info(InfoContext context) override {
    context.results().initSampleRates(1).set(0, avdtp::kRate);
    context.results().setPeriodFrames(1);
    context.results().setBufferFrames(kMaxFrames);
    context.results().setBuffers(kSlots);
    context.reply();
    co_return;
  }

  // Taken while the headphones are disconnected too, since they may have gone as it was asked for.
  base::rpc::Handled configure(ConfigureContext context) override {
    if (gone_ || peer_.ended_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (peer_.owner_ || std::ranges::any_of(peer_.slots_, &Slot::busy)) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (auto output = context.params().getOutput(); output.size() && (output != kOutput)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (context.params().getSampleRate() != avdtp::kRate) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    constexpr size_t kPoolSize = size_t{kSlots} * kStride;
    try {
      auto pages = base::Pageset::create(kPoolSize, kPagesetRevocable);
      pages.alloc(0, kPoolSize);
      auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPoolSize);
      auto samples = mapping.map(pages, kPoolSize, MemoryPermissions::kRead);
      context.handles.pages =
          pages.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                          PagesetRights::kObserve | PagesetRights::kRead | PagesetRights::kWrite);
      peer_.pages_ = std::move(pages);
      peer_.mapping_ = std::move(mapping);
      peer_.samples_ = reinterpret_cast<const uint8_t *>(samples);
      peer_.departure_ = 0;
      context.results().setLatencyFrames(peer_.delay());
      context.results().setReserveFrames(kReserveFrames);
    } catch (const std::exception &error) {
      context.fail(base::errorOf(error));
      co_return;
    }
    peer_.owner_ = this;
    peer_.slots_ = {};
    // The last session's stream is not suspended under this one.
    ++peer_.run_;
    if (context.reply() != SystemCallError::kSuccess) {
      peer_.release();
    }
  }

  base::rpc::Handled acquire(AcquireContext context) override {
    if (auto error = held(); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    auto free = std::ranges::find_if(peer_.slots_,
                                     [](const Slot &slot) { return !slot.busy && !slot.leased; });
    if (free == peer_.slots_.end()) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    free->leased = true;
    free->lease = ++peer_.nextLease_;
    auto index = static_cast<uint32_t>(free - peer_.slots_.begin());
    context.results().setBuffer(index);
    context.results().setLease(free->lease);
    context.results().setOffset(uint64_t{index} * kStride);
    context.results().setCapacityFrames(kMaxFrames);
    if (context.reply() != SystemCallError::kSuccess) {
      free->leased = false;
    }
  }

  base::rpc::Handled discard(DiscardContext context) override {
    if (auto error = held(); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    auto *slot = leased(context.params().getBuffer(), context.params().getLease());
    if (!slot) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    slot->leased = false;
    context.reply();
    co_return;
  }

  base::rpc::Handled submit(SubmitContext context) override {
    if (auto error = held(); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    auto index = context.params().getBuffer();
    auto *slot = leased(index, context.params().getLease());
    if (!slot) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    slot->leased = false;
    auto frames = context.params().getFrames();
    if (!frames || (frames > kMaxFrames)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    slot->busy = true;
    slot->done = slot->canceled = false;
    slot->frames = frames;
    peer_.queue_.push_back(index);
    peer_.submitted_.notify();
    while (!slot->done && !slot->canceled) {
      co_await peer_.completed_;
    }
    slot->busy = false;
    if (slot->canceled) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.results().setLatencyFrames(peer_.latency(slot->frames));
    context.results().setLateFrames(slot->late);
    context.reply();
  }

  // The clock starts once the headphones have, so what plays first is heard.
  base::rpc::Handled start(StartContext context) override {
    if (auto error = held(); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    if (peer_.running_) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    peer_.running_ = true;
    auto run = ++peer_.run_;
    (void)co_await peer_.begin();
    if (run != peer_.run_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    peer_.executor_.spawn(peer_.pace(run));
    context.reply();
  }

  base::rpc::Handled stop(StopContext context) override {
    if (gone_ || peer_.ended_) {
      context.fail(SystemCallError::kCanceled);
    } else if (peer_.owner_ != this) {
      context.fail(SystemCallError::kNotReady);
    } else {
      peer_.release();
      context.reply();
    }
    co_return;
  }

  base::rpc::Handled setVolume(SetVolumeContext context) override {
    auto decibels = context.params().getDecibels();
    if (auto error = held(); error != SystemCallError::kSuccess) {
      context.fail(error);
    } else if (std::isnan(decibels)) {
      context.fail(SystemCallError::kInvalid);
    } else if (!peer_.volume()) {
      context.fail(SystemCallError::kNotFound);
    } else {
      peer_.setVolume(avrcp::volumeOf(decibels));
      context.reply();
    }
    co_return;
  }

  base::rpc::Handled volume(VolumeContext context) override {
    auto since = context.params().getSince();
    if (since == peer_.volumeGeneration_) {
      if (volumeWaiting_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      volumeWaiting_ = true;
      while (!gone_ && !peer_.ended_ && peer_.volumeListed_ && (since == peer_.volumeGeneration_)) {
        co_await peer_.volumeChanged_;
      }
      volumeWaiting_ = false;
    }
    if (gone_ || peer_.ended_) {
      context.fail(SystemCallError::kCanceled);
    } else if (!peer_.volumeListed_ || !peer_.volume()) {
      context.fail(SystemCallError::kNotFound);
    } else {
      context.results().setDecibels(avrcp::decibelsOf(*peer_.volume()));
      context.results().setGeneration(peer_.volumeGeneration_);
      context.reply();
    }
    co_return;
  }

  base::rpc::Handled outputs(OutputsContext context) override {
    auto since = context.params().getSince();
    if (since == peer_.outputsGeneration_) {
      if (waiting_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      waiting_ = true;
      while (!gone_ && !peer_.ended_ && (since == peer_.outputsGeneration_)) {
        co_await peer_.outputsChanged_;
      }
      waiting_ = false;
    }
    if (gone_ || peer_.ended_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto list = context.results().initOutputs(peer_.listed_ ? 1 : 0);
    if (peer_.listed_) {
      auto output = list[0];
      output.setIdentifier(kOutput);
      output.setName(peer_.label_.empty() ? peer_.name_.c_str() : peer_.label_.c_str());
      output.setIdentity(("bluetooth:" + peer_.name_).c_str());
      output.setKind(::AudioOutput::OutputKind::BLUETOOTH);
      output.setVolume(peer_.volumeListed_);
    }
    context.results().setGeneration(peer_.outputsGeneration_);
    context.reply();
  }

  // The connection closed.
  static void disconnected(void *state) {
    auto &output = *static_cast<Output *>(state);
    output.gone_ = true;
    if (output.peer_.owner_ == &output) {
      output.peer_.release();
    }
    output.peer_.outputsChanged_.notify();
    output.peer_.volumeChanged_.notify();
  }

private:
  // Whether this connection holds the session.
  SystemCallError held() const {
    return (gone_ || peer_.ended_)  ? SystemCallError::kCanceled
           : (peer_.owner_ != this) ? SystemCallError::kNotReady
                                    : SystemCallError::kSuccess;
  }

  Slot *leased(uint32_t index, uint64_t lease) {
    if ((index >= kSlots) || !peer_.slots_[index].leased || (peer_.slots_[index].lease != lease)) {
      return nullptr;
    }
    return &peer_.slots_[index];
  }

  AudioPeer &peer_;
  bool gone_ = false;
  bool waiting_ = false;
  bool volumeWaiting_ = false;
};

struct AudioPeer::Caller {
  explicit Caller(AudioPeer &peer) : output(peer) {}
  Output output;
  std::unique_ptr<rpc::AudioOutput::Server> server;
};

AudioPeer::AudioPeer(base::Executor &executor, std::string name, Openers openers,
                     std::function<void(avrcp::Button)> pressed)
    : executor_(executor), name_(std::move(name)), open_(std::move(openers.stream)),
      events_(executor), remote_(std::move(openers.control), std::move(pressed),
                                 [this] {
                                   // One set on the peer in a call is the call's too.
                                   if (voiceVolume_ && remote_.volume()) {
                                     setVolume(*remote_.volume());
                                   }
                                   volumeChanged();
                                   events_.notify();
                                 }),
      headset_(executor, name_, *this, std::move(openers.headset), std::move(openers.voice)),
      volumeChanged_(executor), outputsChanged_(executor), submitted_(executor),
      completed_(executor) {}

AudioPeer::~AudioPeer() = default;

void AudioPeer::attach(bool ours) {
  if (attached_ || ended_) {
    return;
  }
  attached_ = true;
  tries_ = 0;
  remote_.attach();
  headset_.attach();
  for (auto &channel : std::exchange(early_, {})) {
    accept(std::move(channel));
  }
  executor_.spawn(establish(link_, !ours));
}

void AudioPeer::detach() {
  ++link_;
  attached_ = false;
  for (auto &channel : std::exchange(early_, {})) {
    drop(channel);
  }
  if (auto opening = std::exchange(opening_, nullptr)) {
    (void)opening->offer({});
  }
  ++signalingUse_;
  if (auto channel = std::exchange(signaling_, {}); channel.is_alive()) {
    channel->Deactivate();
  }
  for (auto &[label, reply] : std::exchange(replies_, {})) {
    reply->offer(std::nullopt);
  }
  source_.reset();
  dropMedia();
  headset_.detach();
  remote_.detach();
  volumeAsked_ = volumeKnown_ = false;
  reconsider();
}

void AudioPeer::take(Channel channel) {
  if (ended_) {
    drop(channel);
  } else if (attached_) {
    accept(std::move(channel));
  } else {
    early_.push_back(std::move(channel));
  }
}

void AudioPeer::accept(Channel channel) {
  if (!signaling_.is_alive()) {
    listen(std::move(channel));
  } else if (source_.open() && !media_.is_alive()) {
    useMedia(std::move(channel));
  } else {
    drop(channel);
  }
  reconsider();
}

void AudioPeer::connect(base::Channel client) {
  reap();
  auto caller = std::make_unique<Caller>(*this);
  caller->server =
      std::make_unique<rpc::AudioOutput::Server>(executor_, std::move(client), caller->output);
  caller->server->onEnded(&Output::disconnected, &caller->output);
  caller->server->start();
  callers_.push_back(std::move(caller));
}

void AudioPeer::end() {
  ended_ = true;
  detach();
  headset_.end();
  release();
  for (auto &caller : callers_) {
    caller->server->close();
  }
  outputsChanged_.notify();
  volumeChanged_.notify();
}

bool AudioPeer::finished() const {
  return ended_ && !working_ && events_.idle() && headset_.finished() &&
         std::ranges::all_of(callers_, [](const auto &caller) {
           return caller->server->finished() && caller->server->idle();
         });
}

void AudioPeer::reap() {
  std::erase_if(callers_, [](const auto &caller) {
    return caller->server->finished() && caller->server->idle();
  });
}

// Closes a channel this has no use for and never activated. Sapphire closes only one that was, and
// stops the driver if one is activated twice.
void AudioPeer::drop(const Channel &channel) {
  if (channel.is_alive()) {
    (void)channel->Activate([](bt::ByteBufferPtr) {}, [] {});
  }
  if (channel.is_alive()) {
    channel->Deactivate();
  }
}

void AudioPeer::listen(Channel channel) {
  if (!channel.is_alive()) {
    return;
  }
  signaling_ = channel;
  unpacker_ = {};
  auto use = ++signalingUse_;
  // Packets that came already are received here.
  if (!channel->Activate(
          [this, use](bt::ByteBufferPtr packet) {
            if (packet && (use == signalingUse_)) {
              received(*packet);
            }
          },
          [this, use] {
            if (use == signalingUse_) {
              signalingClosed();
            }
          })) {
    signaling_ = {};
  }
}

void AudioPeer::received(const bt::ByteBuffer &packet) {
  auto message = unpacker_.add(std::span(packet.data(), packet.size()));
  if (!message) {
    return;
  }
  if (message->kind != Kind::kCommand) {
    if (auto found = replies_.find(message->label); found != replies_.end()) {
      auto reply = std::move(found->second);
      replies_.erase(found);
      reply->offer(std::move(message));
    }
    return;
  }
  auto before = source_.state();
  auto answer = source_.answer(*message);
  (void)send(answer);
  if (answer.kind != Kind::kAccept) {
    base::logInfo("%s: refused signal %u, %zu byte(s).", name_.c_str(),
                  static_cast<unsigned>(message->signal), message->body.size());
  } else if (message->signal == Signal::kAbort) {
    dropMedia();
  } else if ((message->signal == Signal::kReconfigure) && media_.is_alive()) {
    useCodec();
    reconsider();
  } else if (message->signal == Signal::kDelayReport) {
    base::logInfo("%s takes %u ms to play what it receives.", name_.c_str(),
                  source_.delay().value_or(0) / 10u);
  }
  if (source_.state() != before) {
    reconsider();
    events_.notify();
  }
}

void AudioPeer::signalingClosed() {
  signaling_ = {};
  for (auto &[label, reply] : std::exchange(replies_, {})) {
    reply->offer(std::nullopt);
  }
  source_.reset();
  dropMedia();
  reconsider();
}

bool AudioPeer::send(const Message &message) {
  if (!signaling_.is_alive()) {
    return false;
  }
  for (const auto &packet : avdtp::pack(message, signaling_->max_tx_sdu_size())) {
    if (!signaling_->Send(std::make_unique<bt::DynamicByteBuffer>(
            bt::BufferView(packet.data(), packet.size())))) {
      return false;
    }
  }
  return true;
}

base::Async<std::optional<Message>> AudioPeer::command(Signal signal, avdtp::Bytes body) {
  auto label = nextLabel_;
  nextLabel_ = (nextLabel_ + 1) & 15;
  auto reply = std::make_shared<Reply>(executor_);
  replies_[label] = reply;
  if (!send({label, Kind::kCommand, signal, std::move(body)})) {
    replies_.erase(label);
    co_return std::nullopt;
  }
  executor_.spawn(expire(executor_, reply));
  auto answer = co_await reply->wait();
  if (auto found = replies_.find(label); (found != replies_.end()) && (found->second == reply)) {
    replies_.erase(found);
  }
  if (!answer) {
    base::logWarning("%s did not answer signal %u.", name_.c_str(), static_cast<unsigned>(signal));
  } else if (answer->kind != Kind::kAccept) {
    base::logWarning("%s refused signal %u, code %#x.", name_.c_str(),
                     static_cast<unsigned>(signal),
                     answer->body.empty() ? 0u : answer->body.back());
  }
  co_return answer;
}

base::Async<AudioPeer::Channel> AudioPeer::openChannel() {
  auto link = link_;
  auto opened = std::make_shared<Answer<Channel>>(executor_);
  opening_ = opened;
  open_([opened](Channel channel) {
    if (!opened->offer(channel)) {
      drop(channel);
    }
  });
  auto channel = co_await opened->wait();
  if (link != link_) {
    drop(channel);
    co_return Channel();
  }
  opening_ = nullptr;
  co_return channel;
}

// Sets the stream up on the link numbered `link`, unless the peer does.
base::Task AudioPeer::establish(uint64_t link, bool wait) {
  if (establishing_) {
    co_return;
  }
  Working working(*this);
  establishing_ = true;
  auto over = [this, link] { return (link != link_) || ready(); };
  if (wait) {
    (void)co_await events_.until(kPeerLeads, over);
  }
  while (!over() && (tries_ < kTries)) {
    if (tries_++) {
      (void)co_await events_.until(kRetryWait, over);
    }
    if (!over() && !(co_await setUp(link)) && !over()) {
      (void)co_await tearDown();
    }
  }
  establishing_ = false;
  if (link != link_) {
    // The link that replaced it could not start its own meanwhile.
    if (attached_ && !ready()) {
      executor_.spawn(establish(link_, true));
    }
  } else {
    if (!ready()) {
      base::logWarning("%s is connected, but no stream to it could be set up.", name_.c_str());
    }
    // After the stream, since some headsets take one service at a time.
    headset_.connect();
  }
}

base::Async<bool> AudioPeer::setUp(uint64_t link) {
  // Whether the peer began to set the stream up meanwhile, which is then left to it.
  auto theirs = [this] { return source_.state() != avdtp::Source::State::kIdle; };
  auto yield = [this, link]() -> base::Async<bool> {
    co_return co_await events_.until(kReplyWait,
                                     [this, link] { return (link != link_) || ready(); });
  };
  if (!signaling_.is_alive()) {
    auto channel = co_await openChannel();
    if (link != link_) {
      co_return false;
    }
    if (signaling_.is_alive()) {
      drop(channel);
    } else {
      listen(std::move(channel));
    }
    if (!signaling_.is_alive()) {
      base::logWarning("%s would not open a signaling channel.", name_.c_str());
      co_return false;
    }
  }
  if (theirs()) {
    co_return co_await yield();
  }

  auto found = co_await command(Signal::kDiscover, {});
  if (link != link_ || !accepted(found)) {
    co_return false;
  }
  struct Choice {
    uint8_t peer = 0;
    avdtp::Format codec;
    bool delayReporting = false;
  };
  std::optional<Choice> aac, sbc;
  for (const auto &candidate : avdtp::readEndpoints(found->body)) {
    if (!candidate.audio || !candidate.sink || candidate.inUse) {
      continue;
    }
    // A peer older than AVDTP 1.3 knows only the first command, which leaves delay reporting out.
    auto can = co_await command(Signal::kGetAllCapabilities, {endpoint(candidate.id)});
    if (can && !accepted(can)) {
      can = co_await command(Signal::kGetCapabilities, {endpoint(candidate.id)});
    }
    if (link != link_ || !can) {
      co_return false;
    }
    auto read = accepted(can) ? avdtp::readCapabilities(can->body) : std::nullopt;
    if (!read || !read->transport || !read->codec) {
      continue;
    }
    if (auto codec = avdtp::choose(*read->codec)) {
      auto &choice = std::holds_alternative<avdtp::Aac>(*codec) ? aac : sbc;
      if (!choice) {
        choice = {candidate.id, *codec, read->delayReporting};
      }
      if (aac && sbc) {
        break;
      }
    }
  }
  if (theirs()) {
    co_return co_await yield();
  }
  if (!aac && !sbc) {
    base::logWarning("%s offers no free endpoint that takes AAC or SBC at 48 kHz.", name_.c_str());
    co_return false;
  }

  // AAC first, and SBC for a peer that refuses it, or with which two tries at it came to nothing.
  if (sbc && (tries_ >= kTries)) {
    aac.reset();
  }
  for (const auto &choice : {aac, sbc}) {
    if (!choice) {
      continue;
    }
    // Taken before the peer answers, so it cannot configure this side's endpoints at the same time.
    source_.set(choice->peer, choice->codec, choice->delayReporting);
    avdtp::Bytes set{endpoint(choice->peer), endpoint(source_.id())};
    auto configuration = source_.configuration();
    set.insert(set.end(), configuration.begin(), configuration.end());
    auto configured = co_await command(Signal::kSetConfiguration, std::move(set));
    if (link != link_ || !configured) {
      co_return false;
    }
    if (accepted(configured)) {
      break;
    }
    source_.reset();
  }
  if (!theirs()) {
    co_return false;
  }
  auto opened = co_await command(Signal::kOpen, {endpoint(source_.peer())});
  if (link != link_ || !accepted(opened) || !theirs()) {
    co_return false;
  }
  source_.opened();
  auto channel = co_await openChannel();
  if (link != link_ || !source_.open()) {
    drop(channel);
    co_return false;
  }
  useMedia(std::move(channel));
  reconsider();
  co_return ready();
}

// Undoes a stream that was set up in part, so the next attempt starts over.
base::Async<bool> AudioPeer::tearDown() {
  auto link = link_;
  if (source_.state() != avdtp::Source::State::kIdle) {
    (void)co_await command(Signal::kAbort, {endpoint(source_.peer())});
  }
  if (link == link_) {
    source_.reset();
    dropMedia();
    reconsider();
  }
  co_return true;
}

void AudioPeer::useMedia(Channel channel) {
  if (!channel.is_alive()) {
    return;
  }
  auto use = ++mediaUse_;
  media_ = channel;
  channel->set_max_tx_queued(kMostWaiting);
  useCodec();
  if (!channel->Activate([](bt::ByteBufferPtr) {},
                         [this, use] {
                           if (use == mediaUse_) {
                             media_ = {};
                             source_.reset();
                             reconsider();
                           }
                         })) {
    media_ = {};
  }
}

void AudioPeer::useCodec() {
  encoder_ =
      Encoder::create(source_.codec(), std::min<size_t>(media_->max_tx_sdu_size(), kMostPacket));
  if (!encoder_) {
    base::logWarning("%s takes packets too short for its codec.", name_.c_str());
  }
}

void AudioPeer::dropMedia() {
  ++mediaUse_;
  encoder_ = nullptr;
  if (auto channel = std::exchange(media_, {}); channel.is_alive()) {
    channel->Deactivate();
  }
}

void AudioPeer::reconsider() {
  events_.notify();
  auto up = ready();
  if (std::exchange(wasReady_, up) && !up && attached_) {
    // The peer ended the stream but not the link.
    executor_.spawn(establish(link_, true));
  }
  if (up && !std::exchange(volumeAsked_, true)) {
    executor_.spawn(askVolume(link_));
  }
  if ((up && volumeKnown_) == listed_) {
    return;
  }
  listed_ = !listed_;
  volumeListed_ = listed_ && remote_.volume();
  volumeChanged_.notify();
  // Zero stays an immediate read.
  if (!++outputsGeneration_) {
    ++outputsGeneration_;
  }
  outputsChanged_.notify();
  if (listed_) {
    base::logInfo("%s plays %s.", name_.c_str(), encoder_->describe().c_str());
  }
}

base::Task AudioPeer::askVolume(uint64_t link) {
  Working working(*this);
  remote_.open();
  (void)co_await events_.until(kVolumeWait,
                               [this, link] { return (link != link_) || remote_.settled(); });
  if (link == link_) {
    volumeKnown_ = true;
    reconsider();
  }
}

// Starts the stream, answering whether it plays.
base::Async<bool> AudioPeer::begin() {
  if (!ready() || held_) {
    co_return false;
  }
  if (source_.streaming()) {
    co_return true;
  }
  auto link = link_;
  ++starting_;
  auto started = co_await command(Signal::kStart, {endpoint(source_.peer())});
  --starting_;
  events_.notify();
  if (link != link_ || !ready()) {
    co_return false;
  }
  if (accepted(started)) {
    source_.started();
  } else if (!started) {
    (void)co_await tearDown();
  }
  // A peer that started it itself refuses to again.
  co_return source_.streaming();
}

base::Task AudioPeer::restart() {
  Working working(*this);
  if (!std::exchange(restarting_, true)) {
    (void)co_await begin();
    restarting_ = false;
  }
}

// Suspends the stream, for a voice link to take its place.
base::Async<bool> AudioPeer::quiet() {
  held_ = true;
  (void)co_await events_.until(kReplyWait, [this] { return !starting_; });
  if (source_.streaming()) {
    source_.suspended();
    // A headset may suspend it by itself, and then refuses to again.
    (void)co_await command(Signal::kSuspend, {endpoint(source_.peer())});
  }
  if (headset_.volume() && remote_.volume()) {
    voiceVolume_ = remote_.volume();
    headset_.setVolume(voiceVolumeOf(*voiceVolume_));
  }
  co_return true;
}

void AudioPeer::voiceEnded() {
  held_ = false;
  if (auto volume = std::exchange(voiceVolume_, std::nullopt)) {
    remote_.setVolume(*volume);
  }
  submitted_.notify();
  if (running_) {
    executor_.spawn(restart());
  }
}

void AudioPeer::setVolume(uint8_t volume) {
  if (voiceVolume_) {
    voiceVolume_ = volume;
    headset_.setVolume(voiceVolumeOf(volume));
  } else {
    remote_.setVolume(volume);
  }
}

void AudioPeer::voiceVolumeChanged() {
  if (voiceVolume_ && headset_.volume()) {
    voiceVolume_ = streamVolumeOf(*headset_.volume());
    volumeChanged();
  }
}

void AudioPeer::volumeChanged() {
  if (!++volumeGeneration_) {
    ++volumeGeneration_;
  }
  volumeChanged_.notify();
}

// Plays what the session submits, each period as it falls due by this side's clock, or while the
// voice link is up, as that has room for it.
base::Task AudioPeer::pace(uint64_t run) {
  Working working(*this);
  if (encoder_) {
    encoder_->reset();
  }
  auto timer = base::Timer::create();
  auto origin = base::MonotonicClock::now();
  auto retry = origin + kRestartWait;
  uint64_t position = 0;
  uint32_t late = 0;
  auto talking = false;
  while (run == run_) {
    if (std::exchange(talking, headset_.talking()) != talking) {
      origin = base::MonotonicClock::now() - timeOf(position);
    }
    if (talking && !headset_.wants()) {
      co_await submitted_;
      continue;
    }
    auto due = origin + timeOf(position);
    if (queue_.empty()) {
      co_await submitted_;
      // What the owner left out is not made up.
      if (auto now = base::MonotonicClock::now(); now > due) {
        origin += now - due;
        late += position ? framesOf(now - due) : 0;
      }
      continue;
    }
    auto now = base::MonotonicClock::now();
    if ((now < due) && !talking) {
      timer.set(due, std::chrono::milliseconds(1));
      if (co_await base::Awaitable(executor_, timer.handle()) != SystemCallError::kSuccess) {
        break;
      }
      continue;
    }
    if (now - due > kLate) {
      origin += now - due;
    }
    if (!source_.streaming() && ready() && !held_ && (now >= retry)) {
      retry = now + kRestartWait;
      executor_.spawn(restart());
    }
    auto index = queue_.front();
    queue_.pop_front();
    std::atomic_thread_fence(std::memory_order_acquire);
    auto frames = slots_[index].frames;
    if (encoder_ && (position < encoder_->packetFrames())) {
      departure_ = static_cast<uint32_t>(position);
    }
    encode(samples_ + size_t{index} * kStride, frames);
    position += frames;
    slots_[index].late = std::exchange(late, 0);
    slots_[index].done = true;
    completed_.notify();
  }
}

void AudioPeer::encode(const uint8_t *samples, uint32_t frames) {
  if (headset_.talking()) {
    headset_.play({reinterpret_cast<const int16_t *>(samples), size_t{2} * frames});
    return;
  }
  if (!ready()) {
    return;
  }
  if (!source_.streaming() || held_) {
    encoder_->reset();
    return;
  }
  encoder_->encode({reinterpret_cast<const int16_t *>(samples), size_t{2} * frames},
                   [this](avdtp::Bytes packet) { sendMedia(packet); });
}

void AudioPeer::sendMedia(const avdtp::Bytes &packet) {
  // A stream that plays may be set up again as often as a new one.
  tries_ = 0;
  if (media_.is_alive()) {
    (void)media_->Send(
        std::make_unique<bt::DynamicByteBuffer>(bt::BufferView(packet.data(), packet.size())));
  }
}

// The period just taken has all of its time still to go.
uint32_t AudioPeer::latency(uint32_t taken) const {
  auto queued = taken;
  for (auto index : queue_) {
    queued += slots_[index].frames;
  }
  return queued + delay();
}

// The peer plays at a steady rate from when the first packet reaches it, so this does not depend on
// how full the next one is. The first leaves with the period that fills it, each of which is
// encoded whole as it falls due.
uint32_t AudioPeer::delay() const {
  if (headset_.talking()) {
    return headset_.delay();
  }
  auto told = source_.delay();
  auto device = told ? *told * (avdtp::kRate / 1000) / 10 : kAssumedDelayFrames;
  return encoder_ ? departure_ + encoder_->delay() + device : device;
}

void AudioPeer::release() {
  if (!owner_) {
    return;
  }
  // What was taken counts as played, so the end of it leaves too.
  if (running_ && ready() && source_.streaming() && !held_) {
    encoder_->finish([this](avdtp::Bytes packet) { sendMedia(packet); });
  }
  owner_ = nullptr;
  running_ = false;
  auto run = ++run_;
  queue_.clear();
  for (auto &slot : slots_) {
    slot.leased = false;
    slot.canceled = slot.busy && !slot.done;
  }
  completed_.notify();
  submitted_.notify();
  samples_ = nullptr;
  pages_.revoke();
  mapping_ = {};
  pages_ = {};
  executor_.spawn(rest(run));
}

// Suspends the stream a while after a session ended, unless another began.
base::Task AudioPeer::rest(uint64_t run) {
  Working working(*this);
  auto timer = base::Timer::create();
  timer.setAfter(kRest);
  (void)co_await base::Awaitable(executor_, timer.handle());
  if ((run != run_) || !source_.streaming()) {
    co_return;
  }
  // Counted as suspended from here, so a session that starts meanwhile starts the stream after.
  source_.suspended();
  auto link = link_;
  auto suspended = co_await command(Signal::kSuspend, {endpoint(source_.peer())});
  if ((link == link_) && suspended && !accepted(suspended) && (run == run_) && source_.open()) {
    source_.started();
  }
}
} // namespace desktop::bluetooth
