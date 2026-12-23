/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound to a Bluetooth audio device
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "avdtp.h"
#include "encoder.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/channel.h"
#include "remote.h"

#include <array>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace desktop::bluetooth {
template <typename T> class Answer;

// One audio device over Classic, such as headphones: its A2DP stream, set up over AVDTP when it
// connects, and the AudioOutput (drivers/audio.capnp) it is published as, which the Audio service
// plays through. It keeps its device while it is disconnected, and lists an output only while its
// stream is set up. See drivers/bluetooth.md#audio-devices.
//
// A session plays by this side's clock, a period at a time, encoded and sent as the period falls
// due. While the stream cannot take it, as when the headphones are switched off, a session
// goes on to nobody, until its owner follows the output list elsewhere.
class AudioPeer {
public:
  // Asks for a new AVDTP channel to the peer, and answers with a dead one if it does not open.
  using Opener = std::function<void(bt::l2cap::ChannelCallback)>;

  // `name` names it in the log and across restarts. `openControl` asks for its control channel, and
  // `pressed` hears its buttons.
  AudioPeer(base::Executor &executor, std::string name, Opener open, Opener openControl,
            std::function<void(avrcp::Button)> pressed);
  ~AudioPeer();
  AudioPeer(const AudioPeer &) = delete;
  AudioPeer &operator=(const AudioPeer &) = delete;

  // What a person calls it.
  void setLabel(std::string label) { label_ = std::move(label); }

  // Its link is up and encrypted. One that connected by itself, which `ours` false says, is given
  // the time to set the stream up itself before this side does.
  void attach(bool ours);

  // Its link is gone.
  void detach();

  // The peer opened an AVDTP channel: for signaling first, then for the stream's media. One that
  // comes before attach waits for it.
  void take(bt::l2cap::Channel::WeakPtr channel);

  // Its buttons and volume, whose control channel the peer may open too.
  RemotePeer &remote() { return remote_; }

  // Closes a channel nothing here uses.
  static void drop(const bt::l2cap::Channel::WeakPtr &channel);

  // A program opened the device.
  void connect(base::Channel client);

  // The peer is forgotten, or its controller turned off: every connection closes. Kept until
  // finished, since calls and waits may still be in flight.
  void end();
  bool ended() const { return ended_; }
  bool finished() const;

  // The device's identity, as Device Manager published it, or zero.
  uint64_t device = 0;

private:
  using Channel = bt::l2cap::Channel::WeakPtr;
  using Reply = Answer<std::optional<avdtp::Message>>;
  using Time = base::MonotonicClock::time_point;
  class Output;
  struct Caller;

  // Counts coroutines that use this across a wait.
  class Working {
  public:
    explicit Working(AudioPeer &peer) : peer_(peer) { ++peer_.working_; }
    ~Working() { --peer_.working_; }
    Working(const Working &) = delete;
    Working &operator=(const Working &) = delete;

  private:
    AudioPeer &peer_;
  };

  // Signaling.
  void accept(Channel channel);
  void listen(Channel channel);
  void received(const bt::ByteBuffer &packet);
  void signalingClosed();
  bool send(const avdtp::Message &message);
  // The peer's answer, or nothing for one that did not come. One refused is logged.
  base::Async<std::optional<avdtp::Message>> command(avdtp::Signal signal, avdtp::Bytes body);
  // The channel, dead if it did not open or the link it was for went away.
  base::Async<Channel> openChannel();

  // Setting the stream up.
  base::Task establish(uint64_t link, bool wait);
  base::Async<bool> setUp(uint64_t link);
  base::Async<bool> tearDown();
  void useMedia(Channel channel);
  // Encodes for the media channel in the codec the stream is configured for.
  void useCodec();
  void dropMedia();
  bool ready() const { return source_.open() && media_.is_alive() && encoder_; }
  // The stream may have become ready, or ceased to be.
  void reconsider();
  // Gives the peer a while to say what volume it keeps before its output is listed.
  base::Task askVolume(uint64_t link);
  // Waits until `done`, for at most `most`, and answers whether it is.
  template <typename Done> base::Async<bool> until(std::chrono::nanoseconds most, Done done);
  base::Task wakeAfter(std::chrono::nanoseconds delay);

  // Playing.
  base::Async<bool> begin();
  base::Task restart();
  base::Task pace(uint64_t run);
  base::Task rest(uint64_t run);
  void encode(const uint8_t *samples, uint32_t frames);
  void sendMedia(const avdtp::Bytes &packet);
  // How long the last frame queued takes to be heard, in frames.
  uint32_t latency() const;
  // How long after its time by this side's clock a frame is heard, played in periods of `period`.
  uint32_t delay(uint32_t period) const;
  // Ends the session `owner_` holds, canceling what it submitted.
  void release();
  void reap();

  base::Executor &executor_;
  std::string name_;
  std::string label_;
  Opener open_;
  bool ended_ = false;
  unsigned working_ = 0;

  // Counts links, so what waited across one going away knows; whether there is one now; the
  // channels that came before attach; and how many times this one's stream was set up.
  uint64_t link_ = 1;
  bool attached_ = false;
  std::vector<Channel> early_;
  int tries_ = 0;
  bool establishing_ = false;

  // The channel being opened, which Sapphire need not answer for once the link goes away.
  std::shared_ptr<Answer<Channel>> opening_;

  // Hears the stream and the link change, and each wait of `until` expire.
  base::Waiters events_;

  Channel signaling_;
  uint64_t signalingUse_ = 0;
  avdtp::Unpacker unpacker_;
  uint8_t nextLabel_ = 0;
  std::map<uint8_t, std::shared_ptr<Reply>> replies_;

  avdtp::Source source_;
  Channel media_;
  uint64_t mediaUse_ = 0;
  std::unique_ptr<Encoder> encoder_;

  RemotePeer remote_;
  // Whether the peer was asked for its volume on this link, and has had its while to answer.
  bool volumeAsked_ = false;
  bool volumeKnown_ = false;
  uint32_t volumeGeneration_ = 1;
  base::Waiters volumeChanged_;

  // Whether the stream was ready, what `outputs` last listed, whether with the peer's own volume,
  // and when it changed.
  bool wasReady_ = false;
  bool listed_ = false;
  bool volumeListed_ = false;
  uint32_t outputsGeneration_ = 1;
  base::Waiters outputsChanged_;

  // The session: its owner, its pool, and the periods it submitted, in order.
  static constexpr uint32_t kSlots = 3;
  static constexpr uint32_t kStride = 4096;
  static constexpr uint32_t kMinFrames = 128;
  static constexpr uint32_t kMaxFrames = kStride / 4;
  struct Slot {
    uint64_t lease = 0;
    bool leased = false, busy = false, done = false, canceled = false;
  };
  Output *owner_ = nullptr;
  std::array<Slot, kSlots> slots_{};
  uint64_t nextLease_ = 0;
  base::Pageset pages_;
  base::Vmar mapping_;
  const uint8_t *samples_ = nullptr;
  uint32_t periodFrames_ = 0;
  std::deque<uint32_t> queue_;
  base::Waiters submitted_;
  base::Waiters completed_;

  // Counts runs of `pace`, and is ahead of the last while nothing plays.
  uint64_t run_ = 0;
  bool running_ = false;
  bool restarting_ = false;

  std::vector<std::unique_ptr<Caller>> callers_;
};
} // namespace desktop::bluetooth
