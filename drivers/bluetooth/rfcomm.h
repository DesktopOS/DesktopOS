/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A serial channel over Bluetooth
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// RFCOMM 1.2: numbered serial channels over one L2CAP channel, which either side may open. A
// session here carries one of them, this side's own or one the device offers, and refuses others.
// It holds no L2CAP channel, so the build machine tests it; headset.h carries it.
namespace desktop::bluetooth {
class Rfcomm {
public:
  using Bytes = std::vector<uint8_t>;

  struct Outcome {
    // Each an L2CAP packet, in order.
    std::vector<Bytes> send = {};
    // What the serial channel brought.
    Bytes data = {};
    // The serial channel opened, or it will not open or is over.
    bool opened = false, closed = false;
  };

  // `server` is the number this side's own channel is offered under, and `most` the longest packet
  // the L2CAP channel takes.
  Rfcomm(uint8_t server, size_t most)
      : server_(server),
        largest_(static_cast<uint16_t>(std::clamp<size_t>(most, 32, 512) - kOverhead)) {}

  // This side opened the L2CAP channel, and wants the device's serial channel `channel`.
  std::vector<Bytes> connect(uint8_t channel) {
    initiator_ = true;
    wanted_ = static_cast<uint8_t>(channel << 1);
    return {frame(0, kSabm | kPoll, true)};
  }

  bool open() const { return open_; }

  Outcome receive(std::span<const uint8_t> packet) {
    if (packet.size() < 4) {
      return {};
    }
    auto dlci = static_cast<uint8_t>(packet[0] >> 2);
    auto control = static_cast<uint8_t>(packet[1] & ~kPoll);
    auto poll = (packet[1] & kPoll) != 0;
    size_t at = 2, length = packet[at++];
    if (!(length & 1)) {
      length |= size_t{packet[at++]} << 8;
    }
    length >>= 1;
    auto header = at;
    auto credits = (control == kUih) && poll && dlci && credited_;
    if (packet.size() != at + credits + length + 1) {
      return {};
    }
    if (packet.back() != check(packet.first(control == kUih ? 2 : header))) {
      return {};
    }
    if (credits) {
      sendable_ += packet[at++];
    }
    auto information = packet.subspan(at, length);
    switch (control) {
    case kSabm:
      return asked(dlci);
    case kUa:
      return agreed(dlci);
    case kDm:
      return (dlci == 0) || (dlci == dlci_) ? over({}) : Outcome{};
    case kDisc: {
      auto answer = frame(dlci, kUa | kPoll, false);
      return (dlci == 0) || (dlci == dlci_) ? over({std::move(answer)})
                                            : Outcome{.send = {std::move(answer)}};
    }
    case kUih:
      return dlci ? carried(dlci, information) : multiplexed(information);
    default:
      return {};
    }
  }

  // Sends to the device, now or once it has room.
  std::vector<Bytes> write(std::span<const uint8_t> data) {
    waiting_.insert(waiting_.end(), data.begin(), data.end());
    return flush();
  }

private:
  // Kinds of frame.
  static constexpr uint8_t kSabm = 0x2f, kUa = 0x63, kDm = 0x0f, kDisc = 0x43, kUih = 0xef;
  static constexpr uint8_t kPoll = 0x10;

  // Kinds of message on channel zero, which runs the others.
  static constexpr uint8_t kParameters = 0x20, kModem = 0x38, kPort = 0x24, kLine = 0x14,
                           kTest = 0x08, kFlowOn = 0x28, kFlowOff = 0x18, kUnknown = 0x04;

  // Ready to communicate and to receive, and carrying valid data.
  static constexpr uint8_t kReady = 0x8d;

  // An address, a control byte, two of length, one of credits and a check.
  static constexpr size_t kOverhead = 6;

  // The frames the device may send ahead, as the first message can say, and when it is given more.
  static constexpr unsigned kCredits = 7, kFewCredits = 3;

  // The check: a CRC of eight bits, over the header alone where the frame carries data.
  static uint8_t check(std::span<const uint8_t> bytes) {
    uint8_t value = 0xff;
    for (auto byte : bytes) {
      value ^= byte;
      for (int bit = 0; bit < 8; ++bit) {
        value = static_cast<uint8_t>((value >> 1) ^ ((value & 1) ? 0xe0 : 0));
      }
    }
    return static_cast<uint8_t>(0xff - value);
  }

  // `command` is false for an answer.
  Bytes frame(uint8_t dlci, uint8_t control, bool command,
              std::span<const uint8_t> information = {},
              std::optional<uint8_t> credits = std::nullopt) const {
    auto side = static_cast<uint8_t>(command == initiator_ ? 2 : 0);
    Bytes bytes{static_cast<uint8_t>((dlci << 2) | side | 1), control};
    auto length = information.size();
    if (length < 128) {
      bytes.push_back(static_cast<uint8_t>((length << 1) | 1));
    } else {
      bytes.push_back(static_cast<uint8_t>(length << 1));
      bytes.push_back(static_cast<uint8_t>(length >> 7));
    }
    auto sum = check(std::span(bytes).first((control & ~kPoll) == kUih ? size_t{2} : bytes.size()));
    if (credits) {
      bytes.push_back(*credits);
    }
    bytes.insert(bytes.end(), information.begin(), information.end());
    bytes.push_back(sum);
    return bytes;
  }

  Bytes message(uint8_t kind, bool command, std::span<const uint8_t> values) const {
    Bytes bytes{static_cast<uint8_t>((kind << 2) | (command ? 2 : 0) | 1),
                static_cast<uint8_t>((values.size() << 1) | 1)};
    bytes.insert(bytes.end(), values.begin(), values.end());
    return frame(0, kUih, true, bytes);
  }

  Bytes parameters(bool command) const {
    // Credits asked for, or agreed to.
    auto credits = static_cast<uint8_t>(command ? 0xf0 : (credited_ ? 0xe0 : 0));
    const std::array<uint8_t, 8> values{dlci_,
                                        credits,
                                        0,
                                        0,
                                        static_cast<uint8_t>(largest_),
                                        static_cast<uint8_t>(largest_ >> 8),
                                        0,
                                        static_cast<uint8_t>(credits ? kCredits : 0)};
    return message(kParameters, command, values);
  }

  Bytes modem(bool command, uint8_t signals) const {
    const std::array<uint8_t, 2> values{static_cast<uint8_t>((dlci_ << 2) | 3), signals};
    return message(kModem, command, values);
  }

  // The number the device reaches this side's own channel by, which says who opened the session.
  uint8_t ours() const { return static_cast<uint8_t>((server_ << 1) | (initiator_ ? 1 : 0)); }

  Outcome over(std::vector<Bytes> send) {
    auto closed = !std::exchange(closed_, true);
    open_ = false;
    return {.send = std::move(send), .closed = closed};
  }

  Outcome start(std::vector<Bytes> send) {
    open_ = true;
    send.push_back(modem(true, kReady));
    return {.send = std::move(send), .opened = true};
  }

  // The device opens the session or a channel.
  Outcome asked(uint8_t dlci) {
    if (dlci == 0) {
      return {.send = {frame(0, kUa | kPoll, false)}};
    }
    if ((dlci != ours()) || (dlci_ && (dlci_ != dlci)) || wanted_) {
      return {.send = {frame(dlci, kDm | kPoll, false)}};
    }
    if (open_) {
      return {.send = {frame(dlci, kUa | kPoll, false)}};
    }
    dlci_ = dlci;
    return start({frame(dlci, kUa | kPoll, false)});
  }

  // The device agreed to open the session or the channel.
  Outcome agreed(uint8_t dlci) {
    if ((dlci == 0) && wanted_) {
      dlci_ = wanted_;
      return {.send = {parameters(true)}};
    }
    return dlci && (dlci == dlci_) && !open_ ? start({}) : Outcome{};
  }

  Outcome carried(uint8_t dlci, std::span<const uint8_t> information) {
    if (!open_ || (dlci != dlci_)) {
      return {.send = {frame(dlci, kDm | kPoll, false)}};
    }
    Outcome outcome{.data = Bytes(information.begin(), information.end())};
    if (credited_ && !information.empty()) {
      receivable_ -= receivable_ ? 1 : 0;
      if (receivable_ <= kFewCredits) {
        outcome.send.push_back(
            frame(dlci_, kUih | kPoll, true, {}, static_cast<uint8_t>(kCredits - receivable_)));
        receivable_ = kCredits;
      }
    }
    // What it gave may let out what waits.
    for (auto &each : flush()) {
      outcome.send.push_back(std::move(each));
    }
    return outcome;
  }

  Outcome multiplexed(std::span<const uint8_t> information) {
    if ((information.size() < 2) || !(information[1] & 1) ||
        (information.size() < 2u + (information[1] >> 1))) {
      return {};
    }
    auto kind = static_cast<uint8_t>(information[0] >> 2);
    auto command = (information[0] & 2) != 0;
    auto values = information.subspan(2, information[1] >> 1);
    if (!command) {
      return (kind == kParameters) && (values.size() >= 8) ? granted(values) : Outcome{};
    }
    switch (kind) {
    case kParameters:
      return values.size() >= 8 ? proposed(values) : Outcome{};
    case kModem:
    case kLine:
    case kTest:
    case kFlowOn:
    case kFlowOff:
      // Answered with what it said.
      return {.send = {message(kind, false, values)}};
    case kPort: {
      if (values.size() >= 8) {
        return {.send = {message(kind, false, values)}};
      }
      // 9600 bits a second, eight to a byte, which mean nothing here.
      const std::array<uint8_t, 8> port{
          values.empty() ? uint8_t{0} : values[0], 0x03, 0x03, 0x00, 0x11, 0x13, 0x00, 0x00};
      return {.send = {message(kind, false, port)}};
    }
    default: {
      const std::array<uint8_t, 1> what{information[0]};
      return {.send = {message(kUnknown, false, what)}};
    }
    }
  }

  void settle(std::span<const uint8_t> values, uint8_t credits) {
    credited_ = (values[1] & 0xf0) == credits;
    auto largest = static_cast<uint16_t>(values[4] | (values[5] << 8));
    largest_ = std::min(largest_, std::max<uint16_t>(largest, 1));
    sendable_ = values[7] & 7;
    receivable_ = kCredits;
  }

  // The device proposes how a channel works before it opens it.
  Outcome proposed(std::span<const uint8_t> values) {
    auto dlci = static_cast<uint8_t>(values[0] & 0x3f);
    if ((dlci != ours()) || wanted_ || open_) {
      return {.send = {frame(dlci, kDm | kPoll, false)}};
    }
    dlci_ = dlci;
    settle(values, 0xf0);
    return {.send = {parameters(false)}};
  }

  // The device answered this side's proposal.
  Outcome granted(std::span<const uint8_t> values) {
    if (!wanted_ || open_ || ((values[0] & 0x3f) != dlci_)) {
      return {};
    }
    settle(values, 0xe0);
    return {.send = {frame(dlci_, kSabm | kPoll, true)}};
  }

  std::vector<Bytes> flush() {
    std::vector<Bytes> send;
    while (open_ && !waiting_.empty() && (!credited_ || sendable_)) {
      auto count = std::min<size_t>(waiting_.size(), largest_);
      send.push_back(frame(dlci_, kUih, true, std::span(waiting_).first(count)));
      waiting_.erase(waiting_.begin(), waiting_.begin() + static_cast<ptrdiff_t>(count));
      sendable_ -= credited_ ? 1 : 0;
    }
    return send;
  }

  uint8_t server_;
  uint16_t largest_;
  // Whether this side opened the session; the channel it then wants; and the one there is.
  bool initiator_ = false;
  uint8_t wanted_ = 0, dlci_ = 0;
  bool open_ = false, closed_ = false;

  // Whether each side counts the frames the other may send, and how many each has left.
  bool credited_ = false;
  unsigned sendable_ = 0, receivable_ = 0;
  Bytes waiting_;
};
} // namespace desktop::bluetooth
