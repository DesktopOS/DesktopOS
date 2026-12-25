/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Bluetooth headset's microphone
 *   Desktop Drivers
 **********************************************************/
#include "headset.h"
#include "a2dp.h"
#include "answer.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <chrono>
#include <utility>

namespace desktop::bluetooth {
namespace {
namespace emboss = pw::bluetooth::emboss;

constexpr const char *kInput = "microphone";

// The periods it records, from 5 ms.
constexpr uint32_t kMinFrames = Voice::kRate / 200, kMaxFrames = 1024;

// How long a peer's services may take to be known, how long it has to answer, how long each attempt
// at its hands-free service may take, how long lies between them, and how many there are.
constexpr auto kFoundWait = std::chrono::seconds(10);
constexpr auto kReplyWait = std::chrono::seconds(4);
constexpr auto kReadyWait = std::chrono::seconds(6);
constexpr auto kRetryWait = std::chrono::seconds(2);
constexpr int kTries = 3;

// How long a voice link may take to open, and may bring nothing that can be heard.
constexpr auto kOpenWait = std::chrono::seconds(10);
constexpr auto kSilence = std::chrono::seconds(2);

// How often the link is looked at while it brings sound, and before it has brought any, when it is
// sent as much as falls due.
constexpr auto kWatch = std::chrono::milliseconds(500);
constexpr auto kPrompt = std::chrono::milliseconds(15);

// The packets of silence sent ahead of those the link's own clock asks for, so one that is late is
// not missed, and the payload of one before the link has shown its own.
constexpr int kCushion = 2;
constexpr size_t kPayload = 60;

// What the link and the headset add to what waits here: two packets, the link's own interval, and
// the headset.
constexpr uint32_t kLinkDelay = Voice::kPlayedRate * 45 / 1000;

// A set of the profile's parameters for a voice link (HFP 1.8, 5.7.1).
struct Set {
  // The most that may pass between a sample and its arrival, in milliseconds.
  uint16_t latency;
  // Whether packets may take the radio's faster rate, and are not repeated at all, as on a link of
  // the older kind.
  bool fast, plain;
  emboss::SynchronousConnectionParameters::ScoRetransmissionEffort effort;
};

std::vector<Set> setsFor(hfp::Codec codec) {
  using Effort = emboss::SynchronousConnectionParameters::ScoRetransmissionEffort;
  if (codec == hfp::Codec::kMsbc) {
    // T2 and T1.
    return {{13, true, false, Effort::QUALITY_OPTIMIZED},
            {8, false, false, Effort::QUALITY_OPTIMIZED}};
  }
  // S4, S3, S1 and D1.
  return {{12, true, false, Effort::QUALITY_OPTIMIZED},
          {10, true, false, Effort::POWER_OPTIMIZED},
          {7, false, false, Effort::POWER_OPTIMIZED},
          {0xffff, false, true, Effort::NONE}};
}

// mSBC passes through the controller as it is. CVSD is the controller's codec, given 16-bit
// samples.
HeadsetPeer::Parameters parametersOf(hfp::Codec codec, const Set &set) {
  auto wide = codec == hfp::Codec::kMsbc;
  auto air = wide ? emboss::CodingFormat::TRANSPARENT : emboss::CodingFormat::CVSD;
  auto host = wide ? emboss::CodingFormat::TRANSPARENT : emboss::CodingFormat::LINEAR_PCM;
  uint32_t rate = wide ? 8000 : 16000;
  uint8_t unit = wide ? 1 : 16;

  HeadsetPeer::Parameters parameters;
  auto view = parameters.view();
  view.transmit_bandwidth().Write(8000);
  view.receive_bandwidth().Write(8000);
  view.transmit_coding_format().coding_format().Write(air);
  view.receive_coding_format().coding_format().Write(air);
  view.transmit_codec_frame_size_bytes().Write(60);
  view.receive_codec_frame_size_bytes().Write(60);
  view.input_bandwidth().Write(rate);
  view.output_bandwidth().Write(rate);
  view.input_coding_format().coding_format().Write(host);
  view.output_coding_format().coding_format().Write(host);
  view.input_coded_data_size_bits().Write(16);
  view.output_coded_data_size_bits().Write(16);
  view.input_pcm_data_format().Write(emboss::PcmDataFormat::TWOS_COMPLEMENT);
  view.output_pcm_data_format().Write(emboss::PcmDataFormat::TWOS_COMPLEMENT);
  view.input_data_path().Write(emboss::ScoDataPath::HCI);
  view.output_data_path().Write(emboss::ScoDataPath::HCI);
  view.input_transport_unit_size_bits().Write(unit);
  view.output_transport_unit_size_bits().Write(unit);
  view.max_latency_ms().Write(set.latency);
  view.packet_types().hv3().Write(set.plain);
  view.packet_types().ev3().Write(!set.plain);
  view.packet_types().not_2_ev3().Write(!set.fast);
  view.packet_types().not_3_ev3().Write(true);
  view.packet_types().not_2_ev5().Write(true);
  view.packet_types().not_3_ev5().Write(true);
  view.retransmission_effort().Write(set.effort);
  return parameters;
}

void close(const HeadsetPeer::Link &link) {
  if (link.is_alive()) {
    link->Deactivate();
  }
}

base::Task expire(base::Executor &executor, std::shared_ptr<Answer<HeadsetPeer::Link>> answer) {
  auto timer = base::Timer::create();
  timer.setAfter(kOpenWait);
  (void)co_await base::Awaitable(executor, timer.handle());
  (void)answer->offer({});
}
} // namespace

HeadsetPeer::HeadsetPeer(base::Executor &executor, std::string name, Owner &owner, Opener open,
                         LinkOpener openLink)
    : executor_(executor), name_(std::move(name)), owner_(owner), open_(std::move(open)),
      openLink_(std::move(openLink)), device_(executor, *this), events_(executor) {
  device_.describe({{Voice::kRate}, kMinFrames, kMaxFrames});
}

void HeadsetPeer::setLabel(std::string label) {
  label_ = std::move(label);
  publish();
}

// Lists the microphone while the headset would take a call.
void HeadsetPeer::publish() {
  std::vector<audio_input::Input> inputs;
  if (gateway_.ready()) {
    inputs.push_back({kInput, label_.empty() ? name_ : label_, "bluetooth:" + name_,
                      audio_input::Kind::BLUETOOTH});
  }
  device_.publish(std::move(inputs));
}

void HeadsetPeer::attach() {
  attached_ = true;
  if (auto channel = std::exchange(early_, {}); channel.is_alive()) {
    use(std::move(channel), /*ours=*/false);
  }
}

void HeadsetPeer::detach() {
  ++link_;
  attached_ = false;
  if (auto channel = std::exchange(early_, {}); channel.is_alive()) {
    AudioPeer::drop(channel);
  }
  if (std::exchange(recording_, false)) {
    device_.ended(SystemCallError::kCanceled);
  }
  closeVoice();
  dropChannel();
  events_.notify();
}

void HeadsetPeer::end() {
  ended_ = true;
  detach();
  device_.close();
}

void HeadsetPeer::found(uint8_t server) {
  server_ = server;
  events_.notify();
}

void HeadsetPeer::take(Channel channel) {
  if (attached_ && !channel_.is_alive()) {
    use(std::move(channel), /*ours=*/false);
  } else if (!attached_ && !ended_ && !early_.is_alive()) {
    early_ = std::move(channel);
  } else {
    AudioPeer::drop(channel);
  }
}

void HeadsetPeer::connect() {
  if (attached_ && !establishing_) {
    executor_.spawn(establish(link_));
  }
}

base::Task HeadsetPeer::establish(uint64_t link) {
  Working working(*this);
  establishing_ = true;
  auto over = [this, link] { return (link != link_) || gateway_.ready(); };
  // A peer without the service is never found to have it.
  (void)co_await events_.until(kFoundWait, [this, over] { return over() || server_; });
  for (int tries = 0; !over() && server_ && (tries < kTries); ++tries) {
    if (tries) {
      (void)co_await events_.until(kRetryWait, over);
    }
    if (!over() && !channel_.is_alive()) {
      auto opened = std::make_shared<Answer<bool>>(executor_);
      open_([this, link, opened](Channel channel) {
        if ((link != link_) || channel_.is_alive()) {
          AudioPeer::drop(channel);
        } else if (channel.is_alive()) {
          use(std::move(channel), /*ours=*/true);
        }
        opened->set(true);
      });
      (void)co_await opened->wait();
    }
    (void)co_await events_.until(kReadyWait,
                                 [this, over] { return over() || !channel_.is_alive(); });
    if (!over()) {
      dropChannel();
    }
  }
  establishing_ = false;
  if (link != link_) {
    connect();
  } else if (server_ && !gateway_.ready()) {
    base::logWarning("%s has a microphone, but would not be connected to for it.", name_.c_str());
  }
}

void HeadsetPeer::use(Channel channel, bool ours) {
  channel_ = channel;
  serial_ = std::make_unique<Rfcomm>(kServer, channel->max_tx_sdu_size());
  auto use = ++channelUse_;
  // Packets that came already are received here.
  if (!channel->Activate(
          [this, use](bt::ByteBufferPtr packet) {
            if (packet && (use == channelUse_)) {
              received(std::span(packet->data(), packet->size()));
            }
          },
          [this, use] {
            if (use == channelUse_) {
              channel_ = {};
              dropChannel();
            }
          })) {
    channel_ = {};
    return;
  }
  if (ours && server_) {
    send(serial_->connect(*server_));
  }
}

// Lets go of the channel, and with it the service. A voice link outlives it.
void HeadsetPeer::dropChannel() {
  ++channelUse_;
  if (auto channel = std::exchange(channel_, {}); channel.is_alive()) {
    channel->Deactivate();
  }
  serial_ = nullptr;
  gateway_ = {};
  publish();
  events_.notify();
}

void HeadsetPeer::received(std::span<const uint8_t> packet) {
  auto outcome = serial_->receive(packet);
  send(outcome.send);
  if (!outcome.data.empty()) {
    auto said = gateway_.receive(outcome.data);
    say(said.send);
    if (said.taken) {
      taken_ = said.taken;
    }
    if (said.volumeChanged) {
      owner_.voiceVolumeChanged();
    }
    if (said.ready) {
      base::logInfo("%s has a microphone, at %s kHz.", name_.c_str(),
                    gateway_.codecs().front() == hfp::Codec::kMsbc ? "16" : "8");
      publish();
    }
    events_.notify();
  }
  if (outcome.closed) {
    dropChannel();
  }
}

void HeadsetPeer::send(const std::vector<Rfcomm::Bytes> &packets) {
  for (const auto &packet : packets) {
    if (channel_.is_alive()) {
      (void)channel_->Send(
          std::make_unique<bt::DynamicByteBuffer>(bt::BufferView(packet.data(), packet.size())));
    }
  }
}

void HeadsetPeer::say(const std::string &text) {
  if (serial_ && !text.empty()) {
    send(serial_->write({reinterpret_cast<const uint8_t *>(text.data()), text.size()}));
  }
}

base::Async<SystemCallError> HeadsetPeer::startRecording(const std::string &, uint32_t,
                                                         uint32_t frames) {
  Working working(*this);
  auto link = link_;
  if (!gateway_.ready()) {
    co_return SystemCallError::kNotReady;
  }
  frames_ = frames;
  period_.clear();
  (void)co_await owner_.quiet();
  if ((link == link_) && (co_await openVoice(link))) {
    recording_ = true;
    co_return SystemCallError::kSuccess;
  }
  owner_.voiceEnded();
  if (link == link_) {
    base::logWarning("%s did not open a voice link.", name_.c_str());
  }
  co_return SystemCallError::kNotReady;
}

base::Async<bool> HeadsetPeer::stopRecording() {
  recording_ = false;
  closeVoice();
  co_return true;
}

// Opens the voice link in the best codec that will do, telling the headset of a call first.
base::Async<bool> HeadsetPeer::openVoice(uint64_t link) {
  say(gateway_.call(true));
  for (auto codec : gateway_.codecs()) {
    if (gateway_.negotiates()) {
      taken_.reset();
      say(gateway_.offer(codec));
      (void)co_await events_.until(kReplyWait, [this, link] { return (link != link_) || taken_; });
      if (link != link_) {
        co_return false;
      }
      if (!taken_.value_or(false)) {
        continue;
      }
    }
    for (const auto &set : setsFor(codec)) {
      auto opened = co_await openLink(parametersOf(codec, set));
      if (link != link_) {
        close(opened);
        co_return false;
      }
      if (opened.is_alive()) {
        useVoice(std::move(opened), codec);
        co_return talking();
      }
    }
  }
  say(gateway_.call(false));
  co_return false;
}

base::Async<HeadsetPeer::Link> HeadsetPeer::openLink(Parameters parameters) {
  auto answer = std::make_shared<Answer<Link>>(executor_);
  auto asked = openLink_(parameters, [answer](Link link) {
    if (!answer->offer(link)) {
      close(link);
    }
  });
  executor_.spawn(expire(executor_, answer));
  co_return co_await answer->wait();
}

void HeadsetPeer::useVoice(Link link, hfp::Codec codec) {
  voiceLink_ = link;
  voice_ = Voice::create(codec);
  answering_ = false;
  heardAt_ = base::MonotonicClock::now();
  auto use = ++voiceUse_;
  (void)link->Activate(
      [this, use] {
        if (use == voiceUse_) {
          arrived();
        }
      },
      [this, use] {
        if (use == voiceUse_) {
          voiceFailed("closed its voice link");
        }
      });
  if (use != voiceUse_) {
    return;
  }
  base::logInfo("%s hears and is heard in %s.", name_.c_str(),
                codec == hfp::Codec::kMsbc ? "mSBC at 16 kHz" : "CVSD at 8 kHz");
  executor_.spawn(watch(use));
}

// Closes the voice link, if it is up, and goes back to music.
void HeadsetPeer::closeVoice() {
  ++voiceUse_;
  auto link = std::exchange(voiceLink_, {});
  if (!std::exchange(voice_, nullptr)) {
    return;
  }
  close(link);
  say(gateway_.call(false));
  owner_.voiceEnded();
}

// The voice link ended by itself.
void HeadsetPeer::voiceFailed(const char *why) {
  base::logInfo("%s %s.", name_.c_str(), why);
  closeVoice();
  if (std::exchange(recording_, false)) {
    device_.ended(SystemCallError::kTimedOut);
  }
}

// Ends a link that brings nothing, and sends silence to one that has yet to bring anything, since a
// controller may wait for that.
base::Task HeadsetPeer::watch(uint64_t use) {
  Working working(*this);
  auto timer = base::Timer::create();
  for (;;) {
    timer.setAfter(answering_ ? std::chrono::nanoseconds(kWatch) : kPrompt);
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (use != voiceUse_) {
      co_return;
    }
    if (base::MonotonicClock::now() - heardAt_ > kSilence) {
      voiceFailed("sent no sound");
      co_return;
    }
    if (!answering_) {
      auto due = voice_->bytesPerSecond() * static_cast<size_t>(kPrompt.count()) / 1000;
      for (; due >= kPayload; due -= kPayload) {
        sendVoice(kPayload);
      }
    }
  }
}

void HeadsetPeer::arrived() {
  auto use = voiceUse_;
  while ((use == voiceUse_) && voiceLink_.is_alive()) {
    auto packet = voiceLink_->Read();
    if (!packet) {
      return;
    }
    using Status = bt::hci_spec::SynchronousDataPacketStatusFlag;
    auto payload = packet->view().payload_data();
    auto status = packet->packet_status_flag();
    auto take = [this](std::span<const int16_t> samples) { heard(samples); };
    if ((status == Status::kNoDataReceived) || (status == Status::kDataPartiallyLost)) {
      voice_->lost(payload.size(), take);
    } else {
      voice_->receive({payload.data(), payload.size()}, take);
    }
    if (!payload.size()) {
      continue;
    }
    for (int extra = std::exchange(answering_, true) ? 0 : kCushion; extra > 0; --extra) {
      sendVoice(payload.size());
    }
    sendVoice(payload.size());
    if (wants()) {
      owner_.voiceWants();
    }
  }
}

void HeadsetPeer::heard(std::span<const int16_t> samples) {
  heardAt_ = base::MonotonicClock::now();
  for (auto sample : samples) {
    period_.push_back(sample);
    period_.push_back(sample);
    if (period_.size() == size_t{frames_} * 2) {
      auto now = std::chrono::duration_cast<std::chrono::microseconds>(heardAt_.time_since_epoch())
                     .count();
      device_.deliver(period_.data(),
                      static_cast<uint64_t>(now) - uint64_t{frames_} * 1'000'000 / Voice::kRate);
      period_.clear();
    }
  }
}

void HeadsetPeer::sendVoice(size_t bytes) {
  if (!voiceLink_.is_alive() || !voice_) {
    return;
  }
  auto packet = std::make_unique<bt::DynamicByteBuffer>(
      std::min<size_t>(bytes, voiceLink_->max_tx_sdu_size()));
  voice_->send({packet->mutable_data(), packet->size()});
  (void)voiceLink_->Send(std::move(packet));
}

void HeadsetPeer::play(std::span<const int16_t> samples) {
  if (voice_) {
    voice_->play(samples);
  }
}

uint32_t HeadsetPeer::delay() const { return (voice_ ? voice_->queued() : 0) + kLinkDelay; }
} // namespace desktop::bluetooth
