/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth audio's remote control protocol
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// AVRCP 1.6 over AVCTP: what headphones' buttons ask of this computer, what they are told of what
// plays, and the volume they keep, which each side can set. It holds no channel and reads no clock,
// so the build machine tests it; remote.h carries it over L2CAP. See
// drivers/bluetooth.md#buttons-and-volume.
namespace desktop::bluetooth::avrcp {
using Bytes = std::vector<uint8_t>;

enum class Button : uint8_t {
  kPlay,
  kPause,
  kStop,
  kNext,
  kPrevious,
  kVolumeUp,
  kVolumeDown,
};

// As GetPlayStatus gives it.
enum class Playback : uint8_t { kStopped = 0, kPlaying = 1, kPaused = 2 };

// The volume headphones keep, from 0 to 127, as a place on the scale the master volume has, whose
// hundred steps are half a decibel each (audio/volume.h), and back. Zero is silence.
constexpr uint8_t kLoudest = 127;
inline uint8_t volumeOf(float decibels) {
  auto part = std::clamp(1.0f + decibels / 50.0f, 0.0f, 1.0f);
  return static_cast<uint8_t>(std::lround(part * kLoudest));
}
inline float decibelsOf(uint8_t volume) {
  return volume ? (static_cast<float>(volume) / kLoudest - 1.0f) * 50.0f
                : -std::numeric_limits<float>::infinity();
}

// Both ends of one device's control channel: the target its buttons control, and the controller of
// its volume. Each call gives the packets to send.
class Remote {
public:
  using Time = std::chrono::steady_clock::time_point;

  struct Outcome {
    std::vector<Bytes> send = {};
    std::optional<Button> pressed = {};
    // The device said what its volume is, for the first time or since something there changed it.
    bool volumeChanged = false;
    // The device said that it keeps no volume.
    bool noVolume = false;
  };

  // The channel opened: asks what the device tells of.
  std::vector<Bytes> begin() { return {command(kStatus, Pdu::kGetCapabilities, {kEvents})}; }

  // The volume the device keeps, once it has said.
  std::optional<uint8_t> volume() const { return volume_; }

  Outcome receive(std::span<const uint8_t> packet, Time now) {
    // Nothing here is long enough for a device to split.
    if ((packet.size() < 3) || ((packet[0] >> 2) & 3)) {
      return {};
    }
    auto label = static_cast<uint8_t>(packet[0] >> 4);
    auto response = (packet[0] & 2) != 0;
    if ((packet[1] != kProfile[0]) || (packet[2] != kProfile[1])) {
      if (!response) {
        // Not a profile this side has.
        return {.send = {{static_cast<uint8_t>((label << 4) | 3), packet[1], packet[2]}}};
      }
      return {};
    }
    if (response && (packet[0] & 1)) {
      return {.noVolume = !volume_};
    }
    auto frame = packet.subspan(3);
    if (frame.size() < 3) {
      return {};
    }
    return response ? answered(label, frame, now) : asked(label, frame);
  }

  // What plays here changed, which a device that asked to be told is.
  std::vector<Bytes> setPlayback(Playback playback) {
    if (std::exchange(playback_, playback) == playback) {
      return {};
    }
    if (auto label = std::exchange(playbackAsked_, std::nullopt)) {
      return {vendor(*label, true, kChanged, Pdu::kRegisterNotification,
                     {kPlaybackChanged, static_cast<uint8_t>(playback)})};
    }
    return {};
  }

  // Sets the volume of a device that keeps one, one command at a time, so a slider's last place is
  // what it is left at.
  std::vector<Bytes> setVolume(uint8_t volume, Time now) {
    if (!volume_) {
      return {};
    }
    volume = std::min(volume, kLoudest);
    if (setting_ && (now - setSince_ < kAnswerWait)) {
      next_ = volume;
      return {};
    }
    next_.reset();
    if (volume == *volume_) {
      return {};
    }
    volume_ = volume;
    setSince_ = now;
    auto packet = command(kControl, Pdu::kSetAbsoluteVolume, {volume});
    setting_ = static_cast<uint8_t>(packet[0] >> 4);
    return {std::move(packet)};
  }

private:
  static constexpr std::array<uint8_t, 2> kProfile{0x11, 0x0e};
  static constexpr std::array<uint8_t, 3> kBluetoothSig{0x00, 0x19, 0x58};

  // The kinds of command and response.
  static constexpr uint8_t kControl = 0x0, kStatus = 0x1, kNotify = 0x3;
  static constexpr uint8_t kNotImplemented = 0x8, kAccepted = 0x9, kRejected = 0xa, kStable = 0xc,
                           kChanged = 0xd, kInterim = 0xf;

  // The panel, which is the one part of the unit a player has.
  static constexpr uint8_t kPanel = 0x48;
  static constexpr uint8_t kVendor = 0x00, kUnitInfo = 0x30, kSubunitInfo = 0x31,
                           kPassThrough = 0x7c;

  enum class Pdu : uint8_t {
    kGetCapabilities = 0x10,
    kGetElementAttributes = 0x20,
    kGetPlayStatus = 0x30,
    kRegisterNotification = 0x31,
    kSetAbsoluteVolume = 0x50,
  };
  static constexpr uint8_t kCompanies = 0x02, kEvents = 0x03;
  static constexpr uint8_t kPlaybackChanged = 0x01, kTrackChanged = 0x02, kVolumeChanged = 0x0d;
  static constexpr uint8_t kInvalidCommand = 0x00, kInvalidParameter = 0x01;

  // How long a volume command's answer holds up the next.
  static constexpr auto kAnswerWait = std::chrono::seconds(1);

  static Bytes packet(uint8_t label, bool response, uint8_t kind, uint8_t unit, uint8_t opcode,
                      std::span<const uint8_t> operands) {
    Bytes bytes{static_cast<uint8_t>((label << 4) | (response ? 2 : 0)),
                kProfile[0],
                kProfile[1],
                kind,
                unit,
                opcode};
    bytes.insert(bytes.end(), operands.begin(), operands.end());
    return bytes;
  }

  static Bytes vendor(uint8_t label, bool response, uint8_t kind, Pdu pdu,
                      const Bytes &parameters) {
    Bytes operands(kBluetoothSig.begin(), kBluetoothSig.end());
    operands.push_back(static_cast<uint8_t>(pdu));
    operands.push_back(0);
    operands.push_back(static_cast<uint8_t>(parameters.size() >> 8));
    operands.push_back(static_cast<uint8_t>(parameters.size()));
    operands.insert(operands.end(), parameters.begin(), parameters.end());
    return packet(label, response, kind, kPanel, kVendor, operands);
  }

  // A command of this side's, under a label that no notification waits under.
  Bytes command(uint8_t kind, Pdu pdu, const Bytes &parameters) {
    if (nextLabel_ == volumeAsked_) {
      nextLabel_ = (nextLabel_ + 1) & 15;
    }
    auto label = nextLabel_;
    nextLabel_ = (nextLabel_ + 1) & 15;
    return vendor(label, false, kind, pdu, parameters);
  }

  Bytes followVolume() {
    auto packet = command(kNotify, Pdu::kRegisterNotification, {kVolumeChanged, 0, 0, 0, 0});
    volumeAsked_ = static_cast<uint8_t>(packet[0] >> 4);
    return packet;
  }

  // A command of the device's.
  Outcome asked(uint8_t label, std::span<const uint8_t> frame) {
    auto unit = frame[1], opcode = frame[2];
    auto operands = frame.subspan(3);
    auto refuse = [&] {
      return Outcome{.send = {packet(label, true, kNotImplemented, unit, opcode, operands)}};
    };
    switch (opcode) {
    case kUnitInfo: {
      const std::array<uint8_t, 5> unitInfo{0x07, kPanel, kBluetoothSig[0], kBluetoothSig[1],
                                            kBluetoothSig[2]};
      return {.send = {packet(label, true, kStable, unit, opcode, unitInfo)}};
    }
    case kSubunitInfo: {
      const std::array<uint8_t, 5> subunits{0x07, kPanel, 0xff, 0xff, 0xff};
      return {.send = {packet(label, true, kStable, unit, opcode, subunits)}};
    }
    case kPassThrough: {
      auto button = operands.empty() ? std::nullopt : buttonOf(operands[0] & 0x7f);
      if (!button || (unit != kPanel)) {
        return refuse();
      }
      Outcome outcome{.send = {packet(label, true, kAccepted, unit, opcode, operands)}};
      if (!(operands[0] & 0x80)) {
        outcome.pressed = button;
      }
      return outcome;
    }
    case kVendor:
      break;
    default:
      return refuse();
    }
    if ((unit != kPanel) || (operands.size() < 7) ||
        !std::equal(kBluetoothSig.begin(), kBluetoothSig.end(), operands.begin())) {
      return refuse();
    }
    auto pdu = static_cast<Pdu>(operands[3]);
    auto parameters = operands.subspan(7);
    auto answer = [&](uint8_t kind, const Bytes &with) {
      return Outcome{.send = {vendor(label, true, kind, pdu, with)}};
    };
    switch (pdu) {
    case Pdu::kGetCapabilities:
      if (!parameters.empty() && (parameters[0] == kCompanies)) {
        return answer(kStable,
                      {kCompanies, 1, kBluetoothSig[0], kBluetoothSig[1], kBluetoothSig[2]});
      }
      if (!parameters.empty() && (parameters[0] == kEvents)) {
        return answer(kStable, {kEvents, 2, kPlaybackChanged, kTrackChanged});
      }
      return answer(kRejected, {kInvalidParameter});
    case Pdu::kGetElementAttributes:
      // An empty title, in UTF-8: what plays is not named.
      return answer(kStable, {1, 0, 0, 0, 1, 0, 0x6a, 0, 0});
    case Pdu::kGetPlayStatus:
      // The length and the position are not known.
      return answer(kStable, {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                              static_cast<uint8_t>(playback_)});
    case Pdu::kRegisterNotification:
      if (!parameters.empty() && (parameters[0] == kPlaybackChanged)) {
        playbackAsked_ = label;
        return answer(kInterim, {kPlaybackChanged, static_cast<uint8_t>(playback_)});
      }
      if (!parameters.empty() && (parameters[0] == kTrackChanged)) {
        // One track, of which nothing more is said, or none.
        auto track = static_cast<uint8_t>(playback_ == Playback::kStopped ? 0xff : 0x00);
        return answer(kInterim,
                      {kTrackChanged, track, track, track, track, track, track, track, track});
      }
      return answer(kRejected, {kInvalidParameter});
    default:
      return answer(kRejected, {kInvalidCommand});
    }
  }

  // The device's answer to a command of this side's.
  Outcome answered(uint8_t label, std::span<const uint8_t> frame, Time now) {
    auto kind = static_cast<uint8_t>(frame[0] & 0x0f);
    auto operands = frame.subspan(3);
    if ((frame[2] != kVendor) || (operands.size() < 7)) {
      return {};
    }
    auto pdu = static_cast<Pdu>(operands[3]);
    auto parameters = operands.subspan(7);
    switch (pdu) {
    case Pdu::kGetCapabilities: {
      if ((kind == kStable) && (parameters.size() >= 2) && (parameters[0] == kEvents)) {
        auto events = parameters.subspan(2);
        events = events.first(std::min<size_t>(events.size(), parameters[1]));
        if (std::ranges::find(events, kVolumeChanged) != events.end()) {
          return {.send = {followVolume()}};
        }
      }
      return {.noVolume = true};
    }
    case Pdu::kRegisterNotification: {
      if (label != volumeAsked_) {
        return {};
      }
      auto told = ((kind == kInterim) || (kind == kChanged)) && (parameters.size() >= 2) &&
                  (parameters[0] == kVolumeChanged);
      if (!told) {
        volumeAsked_.reset();
        return {.noVolume = !volume_};
      }
      Outcome outcome;
      if (kind == kChanged) {
        volumeAsked_.reset();
        outcome.send.push_back(followVolume());
      }
      // While a command of this side's is under way, this is the volume it takes the place of.
      auto said = static_cast<uint8_t>(parameters[1] & 0x7f);
      if (!setting_ && (said != volume_)) {
        volume_ = said;
        outcome.volumeChanged = true;
      }
      return outcome;
    }
    case Pdu::kSetAbsoluteVolume: {
      if (label != setting_) {
        return {};
      }
      setting_.reset();
      // What it made of it, which is not a change made there.
      if ((kind == kAccepted) && !parameters.empty()) {
        volume_ = static_cast<uint8_t>(parameters[0] & 0x7f);
      }
      if (auto next = std::exchange(next_, std::nullopt)) {
        return {.send = setVolume(*next, now)};
      }
      return {};
    }
    default:
      return {};
    }
  }

  static std::optional<Button> buttonOf(uint8_t operation) {
    switch (operation) {
    case 0x41:
      return Button::kVolumeUp;
    case 0x42:
      return Button::kVolumeDown;
    case 0x44:
      return Button::kPlay;
    case 0x45:
      return Button::kStop;
    case 0x46:
      return Button::kPause;
    case 0x4b:
      return Button::kNext;
    case 0x4c:
      return Button::kPrevious;
    default:
      return std::nullopt;
    }
  }

  uint8_t nextLabel_ = 0;
  Playback playback_ = Playback::kStopped;
  // The labels of the notifications each side waits for.
  std::optional<uint8_t> playbackAsked_, volumeAsked_;

  std::optional<uint8_t> volume_;
  // The label of the volume command under way, when it was sent, and what to set after it.
  std::optional<uint8_t> setting_, next_;
  Time setSince_;
};
} // namespace desktop::bluetooth::avrcp
