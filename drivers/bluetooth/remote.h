/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Bluetooth audio device's buttons and volume
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "avrcp.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/channel.h"

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::bluetooth {
// The control channel of one audio device over Classic, which carries avrcp.h's Remote. Belongs to
// an AudioPeer, which says when the link comes and goes and hears of what the device says.
class RemotePeer {
public:
  using Channel = bt::l2cap::Channel::WeakPtr;

  // Asks for a new AVCTP channel to the peer, and answers with a dead one if it does not open.
  using Opener = std::function<void(bt::l2cap::ChannelCallback)>;

  // `pressed` hears each button, and `changed` that the volume did, or that it is settled.
  RemotePeer(Opener open, std::function<void(avrcp::Button)> pressed,
             std::function<void()> changed);

  // The link is up and encrypted, or gone.
  void attach();
  void detach();

  // The peer opened a control channel. One that comes before attach waits for it.
  void take(Channel channel);

  // Opens the channel, unless the peer has.
  void open();

  // Whether the peer has said what volume it keeps, or that it keeps none.
  bool settled() const { return settled_; }
  std::optional<uint8_t> volume() const { return remote_.volume(); }
  void setVolume(uint8_t volume);

  void setPlayback(avrcp::Playback playback);

private:
  void use(Channel channel);
  void send(const std::vector<avrcp::Bytes> &packets);
  void closed();

  Opener open_;
  std::function<void(avrcp::Button)> pressed_;
  std::function<void()> changed_;

  avrcp::Remote remote_;
  avrcp::Playback playback_ = avrcp::Playback::kStopped;
  bool attached_ = false;
  bool settled_ = false;

  // Names this link and channel, so what an earlier one's calls say late is not taken for theirs.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  Channel channel_, early_;
};
} // namespace desktop::bluetooth
