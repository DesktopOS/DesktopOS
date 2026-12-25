/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Bluetooth headset's microphone
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../audio/input.h"
#include "events.h"
#include "hfp.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/channel.h"
#include "pw_bluetooth_sapphire/internal/host/sco/sco_connection.h"
#include "rfcomm.h"
#include "voice.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <pw_bluetooth/hci_commands.emb.h>
#include <span>
#include <string>
#include <vector>

namespace desktop::bluetooth {
// The hands-free side of one audio device over Classic, for a device that has one: its microphone,
// published as an AudioInput (drivers/audio.capnp), and what it plays while that records. Belongs
// to an AudioPeer, which says when the link comes and goes, and stops the music's stream while the
// voice link is up, which carries sound both ways. See drivers/bluetooth.md#a-headsets-microphone.
class HeadsetPeer : public audio_input::Recorder {
public:
  using Channel = bt::l2cap::Channel::WeakPtr;
  using Link = bt::sco::ScoConnection::WeakPtr;
  using Parameters = bt::StaticPacket<pw::bluetooth::emboss::SynchronousConnectionParametersWriter>;

  // Asks for a new RFCOMM channel to the peer, and for a voice link, and each answers with a dead
  // one if it does not open. A voice link is asked for while what `openLink` returns is held.
  using Opener = std::function<void(bt::l2cap::ChannelCallback)>;
  using LinkOpener =
      std::function<std::shared_ptr<void>(const Parameters &, std::function<void(Link)>)>;

  // The serial channel this side's gateway is offered on.
  static constexpr uint8_t kServer = 1;

  // What the rest of the device does for the voice link.
  class Owner {
  public:
    // Stops music before the link opens, and may go on with it once the link has closed.
    virtual base::Async<bool> quiet() = 0;
    virtual void voiceEnded() = 0;
    // The link has room for more of what plays.
    virtual void voiceWants() = 0;
    // The headset's volume was changed on it.
    virtual void voiceVolumeChanged() = 0;

  protected:
    ~Owner() = default;
  };

  // `name` names it in the log and across restarts.
  HeadsetPeer(base::Executor &executor, std::string name, Owner &owner, Opener open,
              LinkOpener openLink);

  // What a person calls it.
  void setLabel(std::string label);

  // The link is up and encrypted, or gone.
  void attach();
  void detach();

  // The serial channel its hands-free service is on, as its services say.
  void found(uint8_t server);

  // The peer opened an RFCOMM channel. One that comes before attach waits for it.
  void take(Channel channel);

  // Connects to its hands-free service, unless the peer has connected to this side's.
  void connect();

  // A program opened the microphone.
  void open(base::Channel client) { device_.connect(std::move(client)); }

  // The peer is forgotten, or its controller turned off. Kept until finished.
  void end();
  bool finished() const { return !working_ && events_.idle() && device_.finished(); }

  // While the voice link is up, what plays goes over it: whether it is, whether it has room for
  // more, which it has once it has brought something, the samples, interleaved stereo at
  // Voice::kPlayedRate, and how long one given now takes to be heard, in frames.
  bool talking() const { return voice_ != nullptr; }
  bool wants() const { return voice_ && answering_ && (voice_->queued() < kAhead); }
  void play(std::span<const int16_t> samples);
  uint32_t delay() const;

  // The volume of its speakers over the voice link, from 0 to hfp::kLoudest, if it lets it be set.
  std::optional<uint8_t> volume() const { return gateway_.volume(); }
  void setVolume(uint8_t volume) { say(gateway_.setVolume(volume)); }

  base::Async<SystemCallError> startRecording(const std::string &input, uint32_t rate,
                                              uint32_t frames) override;
  base::Async<bool> stopRecording() override;

private:
  // How much of what plays waits for the link, which may bring a few packets at once: 20 ms.
  static constexpr uint32_t kAhead = Voice::kPlayedRate * 20 / 1000;

  // Counts coroutines that use this across a wait.
  class Working {
  public:
    explicit Working(HeadsetPeer &peer) : peer_(peer) { ++peer_.working_; }
    ~Working() { --peer_.working_; }
    Working(const Working &) = delete;
    Working &operator=(const Working &) = delete;

  private:
    HeadsetPeer &peer_;
  };

  base::Task establish(uint64_t link);
  void use(Channel channel, bool ours);
  void received(std::span<const uint8_t> packet);
  void send(const std::vector<Rfcomm::Bytes> &packets);
  void say(const std::string &text);
  void dropChannel();
  void publish();

  base::Async<bool> openVoice(uint64_t link);
  base::Async<Link> openLink(Parameters parameters);
  void useVoice(Link link, hfp::Codec codec);
  void closeVoice();
  void voiceFailed(const char *why);
  base::Task watch(uint64_t use);
  void arrived();
  void heard(std::span<const int16_t> samples);
  void sendVoice(size_t bytes);

  base::Executor &executor_;
  std::string name_, label_;
  Owner &owner_;
  Opener open_;
  LinkOpener openLink_;
  audio_input::InputDevice device_;
  Events events_;
  unsigned working_ = 0;
  bool ended_ = false;

  // Counts links, so what waited across one going away knows; whether there is one now; and the
  // channel that came before attach.
  uint64_t link_ = 1;
  bool attached_ = false, establishing_ = false;
  Channel early_;
  std::optional<uint8_t> server_;

  // The channel, which use of it is the latest, and what it carries.
  Channel channel_;
  uint64_t channelUse_ = 0;
  std::unique_ptr<Rfcomm> serial_;
  hfp::Gateway gateway_;
  std::optional<bool> taken_;

  // The voice link, which use of it is the latest, and what is made of its sound. It answers each
  // packet that arrives with one as long, which keeps it to the link's own clock.
  Link voiceLink_;
  uint64_t voiceUse_ = 0;
  std::unique_ptr<Voice> voice_;
  bool answering_ = false;
  base::MonotonicClock::time_point heardAt_;

  // The recording, and the period of it that fills.
  bool recording_ = false;
  uint32_t frames_ = 0;
  std::vector<int16_t> period_;
};
} // namespace desktop::bluetooth
