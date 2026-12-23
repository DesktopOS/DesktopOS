/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Bluetooth audio device's buttons and volume
 *   Desktop Drivers
 **********************************************************/
#include "remote.h"
#include "a2dp.h"

#include <chrono>
#include <utility>

namespace desktop::bluetooth {
RemotePeer::RemotePeer(Opener open, std::function<void(avrcp::Button)> pressed,
                       std::function<void()> changed)
    : open_(std::move(open)), pressed_(std::move(pressed)), changed_(std::move(changed)) {}

void RemotePeer::attach() {
  attached_ = true;
  if (auto channel = std::exchange(early_, {}); channel.is_alive()) {
    use(std::move(channel));
  }
}

void RemotePeer::detach() {
  attached_ = false;
  *std::exchange(alive_, std::make_shared<bool>(true)) = false;
  if (auto channel = std::exchange(early_, {}); channel.is_alive()) {
    AudioPeer::drop(channel);
  }
  if (auto channel = std::exchange(channel_, {}); channel.is_alive()) {
    channel->Deactivate();
  }
  remote_ = {};
  settled_ = false;
}

void RemotePeer::take(Channel channel) {
  if (attached_ && !channel_.is_alive()) {
    use(std::move(channel));
  } else if (!attached_ && !early_.is_alive()) {
    early_ = std::move(channel);
  } else {
    AudioPeer::drop(channel);
  }
}

void RemotePeer::open() {
  if (!attached_ || channel_.is_alive()) {
    return;
  }
  open_([this, alive = alive_](Channel channel) {
    if (!*alive || channel_.is_alive()) {
      AudioPeer::drop(channel);
    } else if (channel.is_alive()) {
      use(std::move(channel));
    } else {
      settled_ = true;
      changed_();
    }
  });
}

void RemotePeer::use(Channel channel) {
  channel_ = channel;
  remote_ = {};
  (void)remote_.setPlayback(playback_);
  // Packets that came already are received here.
  if (!channel->Activate(
          [this, alive = alive_](bt::ByteBufferPtr packet) {
            if (!packet || !*alive) {
              return;
            }
            auto outcome = remote_.receive(std::span(packet->data(), packet->size()),
                                           std::chrono::steady_clock::now());
            send(outcome.send);
            if (outcome.pressed) {
              pressed_(*outcome.pressed);
            }
            if (outcome.volumeChanged || (outcome.noVolume && !settled_)) {
              settled_ = true;
              changed_();
            }
          },
          [this, alive = alive_] {
            if (*alive) {
              closed();
            }
          })) {
    channel_ = {};
    return;
  }
  send(remote_.begin());
}

void RemotePeer::closed() {
  channel_ = {};
  // Its volume can no longer be set.
  remote_ = {};
  settled_ = true;
  changed_();
}

void RemotePeer::send(const std::vector<avrcp::Bytes> &packets) {
  for (const auto &packet : packets) {
    if (channel_.is_alive()) {
      (void)channel_->Send(
          std::make_unique<bt::DynamicByteBuffer>(bt::BufferView(packet.data(), packet.size())));
    }
  }
}

void RemotePeer::setVolume(uint8_t volume) {
  send(remote_.setVolume(volume, std::chrono::steady_clock::now()));
}

void RemotePeer::setPlayback(avrcp::Playback playback) {
  playback_ = playback;
  send(remote_.setPlayback(playback));
}
} // namespace desktop::bluetooth
