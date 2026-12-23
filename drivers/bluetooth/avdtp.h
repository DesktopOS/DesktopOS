/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth audio's stream protocol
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
#include <variant>
#include <vector>

// AVDTP 1.3, the protocol A2DP sets up and controls an audio stream with, and the parameters of the
// codecs A2DP carries: messages and their fragments, what an endpoint says it can do, this side's
// endpoints, which are sources, and the headers of the stream's packets. It holds no channel and no
// clock, so the build machine tests it; encoder.h fills the packets, and a2dp.h carries it all over
// L2CAP. See drivers/bluetooth.md#audio-devices.
namespace desktop::bluetooth::avdtp {
using Bytes = std::vector<uint8_t>;

enum class Signal : uint8_t {
  kDiscover = 0x01,
  kGetCapabilities = 0x02,
  kSetConfiguration = 0x03,
  kGetConfiguration = 0x04,
  kReconfigure = 0x05,
  kOpen = 0x06,
  kStart = 0x07,
  kClose = 0x08,
  kSuspend = 0x09,
  kAbort = 0x0a,
  kSecurityControl = 0x0b,
  kGetAllCapabilities = 0x0c,
  kDelayReport = 0x0d,
};

enum class Kind : uint8_t { kCommand = 0, kGeneralReject = 1, kAccept = 2, kReject = 3 };

// Why a command is refused: AVDTP's codes, then A2DP's.
enum class Error : uint8_t {
  kBadLength = 0x11,
  kBadEndpoint = 0x12,
  kEndpointInUse = 0x13,
  kEndpointNotInUse = 0x14,
  kNotSupported = 0x19,
  kUnsupportedConfiguration = 0x29,
  kBadState = 0x31,
  kUnsupportedCodec = 0xc2,
  kUnsupportedRate = 0xc4,
  kUnsupportedChannelMode = 0xc6,
};

struct Message {
  // Ties a response to its command, from 0 to 15.
  uint8_t label = 0;
  Kind kind = Kind::kCommand;
  Signal signal = Signal::kDiscover;
  Bytes body;
};

// The packets a message takes on a channel that carries `most` bytes at once.
inline std::vector<Bytes> pack(const Message &message, size_t most) {
  auto header = [&message](unsigned part) {
    return static_cast<uint8_t>((message.label << 4) | (part << 2) |
                                static_cast<unsigned>(message.kind));
  };
  auto signal = static_cast<uint8_t>(message.signal);
  const auto &body = message.body;
  std::vector<Bytes> packets;
  if (body.size() + 2 <= most) {
    Bytes packet{header(0), signal};
    packet.insert(packet.end(), body.begin(), body.end());
    packets.push_back(std::move(packet));
    return packets;
  }
  // A start packet, whose header is a byte longer and counts the packets, then the rest.
  auto first = most - 3;
  auto each = most - 1;
  auto count = 1 + (body.size() - first + each - 1) / each;
  Bytes packet{header(1), static_cast<uint8_t>(count), signal};
  packet.insert(packet.end(), body.begin(), body.begin() + static_cast<ptrdiff_t>(first));
  packets.push_back(std::move(packet));
  for (size_t at = first; at < body.size(); at += each) {
    auto end = std::min(at + each, body.size());
    Bytes next{header(end == body.size() ? 3 : 2)};
    next.insert(next.end(), body.begin() + static_cast<ptrdiff_t>(at),
                body.begin() + static_cast<ptrdiff_t>(end));
    packets.push_back(std::move(next));
  }
  return packets;
}

// Puts messages back together from the packets a channel receives. A fragment that does not follow
// the ones before it drops them all.
class Unpacker {
public:
  std::optional<Message> add(std::span<const uint8_t> packet) {
    if (packet.empty()) {
      return std::nullopt;
    }
    auto label = static_cast<uint8_t>(packet[0] >> 4);
    auto part = (packet[0] >> 2) & 3;
    auto kind = static_cast<Kind>(packet[0] & 3);
    if (part <= 1) {
      partial_.reset();
      size_t header = part ? 3 : 2;
      if (packet.size() < header) {
        return std::nullopt;
      }
      Message message{label, kind, static_cast<Signal>(packet[header - 1] & 0x3f),
                      Bytes(packet.begin() + static_cast<ptrdiff_t>(header), packet.end())};
      if (!part) {
        return message;
      }
      partial_ = std::move(message);
      return std::nullopt;
    }
    if (!partial_ || (partial_->label != label) || (partial_->kind != kind) ||
        (partial_->body.size() + packet.size() > kMostBody)) {
      partial_.reset();
      return std::nullopt;
    }
    partial_->body.insert(partial_->body.end(), packet.begin() + 1, packet.end());
    return part == 3 ? std::exchange(partial_, std::nullopt) : std::nullopt;
  }

private:
  // Far more than any message this side takes.
  static constexpr size_t kMostBody = 4096;
  std::optional<Message> partial_;
};

// A stream endpoint, as a peer's Discover response lists it.
struct Endpoint {
  uint8_t id = 0;
  bool inUse = false;
  bool audio = false;
  bool sink = false;
};

inline std::vector<Endpoint> readEndpoints(std::span<const uint8_t> body) {
  std::vector<Endpoint> endpoints;
  for (size_t at = 0; at + 2 <= body.size(); at += 2) {
    endpoints.push_back({static_cast<uint8_t>(body[at] >> 2), (body[at] & 2) != 0,
                         (body[at + 1] >> 4) == 0, (body[at + 1] & 8) != 0});
  }
  return endpoints;
}

// The service categories an endpoint's capabilities or configuration are made of.
enum class Category : uint8_t {
  kMediaTransport = 1,
  kMediaCodec = 7,
  kDelayReporting = 8,
};

struct Codec {
  static constexpr uint8_t kSbc = 0, kAac = 2;

  uint8_t type = 0xff;
  Bytes information;
};

// What an endpoint can do, or is configured to do. `other` is the first category in it that this
// side does not know, or zero.
struct Capabilities {
  bool transport = false;
  bool delayReporting = false;
  std::optional<Codec> codec{};
  uint8_t other = 0;
};

// Nothing for a list that does not add up.
inline std::optional<Capabilities> readCapabilities(std::span<const uint8_t> body) {
  Capabilities read;
  while (!body.empty()) {
    if ((body.size() < 2) || (body.size() - 2 < body[1])) {
      return std::nullopt;
    }
    auto content = body.subspan(2, body[1]);
    switch (static_cast<Category>(body[0])) {
    case Category::kMediaTransport:
      read.transport = true;
      break;
    case Category::kDelayReporting:
      read.delayReporting = true;
      break;
    case Category::kMediaCodec:
      if (content.size() < 2) {
        return std::nullopt;
      }
      // Audio is media type 0; an endpoint for video is never asked for.
      read.codec = Codec{static_cast<uint8_t>(content[0] >> 4 ? 0xff : content[1]),
                         Bytes(content.begin() + 2, content.end())};
      break;
    default:
      if (!read.other) {
        read.other = body[0];
      }
      break;
    }
    body = body.subspan(2 + content.size());
  }
  return read;
}

inline Bytes writeCapabilities(const Capabilities &capabilities) {
  Bytes body;
  if (capabilities.transport) {
    body.insert(body.end(), {static_cast<uint8_t>(Category::kMediaTransport), 0});
  }
  if (capabilities.codec) {
    const auto &information = capabilities.codec->information;
    body.insert(body.end(),
                {static_cast<uint8_t>(Category::kMediaCodec),
                 static_cast<uint8_t>(information.size() + 2), 0, capabilities.codec->type});
    body.insert(body.end(), information.begin(), information.end());
  }
  if (capabilities.delayReporting) {
    body.insert(body.end(), {static_cast<uint8_t>(Category::kDelayReporting), 0});
  }
  return body;
}

// The rate of everything this side sends, which every sink takes as SBC.
inline constexpr uint32_t kRate = 48000;

// SBC as this side sends it: in joint stereo with 16 blocks, 8 subbands and loudness
// allocation. The bitpool, which sets the quality, is as high as the sink takes, up to what A2DP
// recommends for high quality at that rate: 345 kbit/s.
struct Sbc {
  static constexpr unsigned kFrameSamples = 128;
  static constexpr uint8_t kRateBit = 0x10, kJointStereoBit = 0x01;
  static constexpr uint8_t kParameters = 0x10 | 0x04 | 0x01;
  static constexpr uint8_t kLeastBitpool = 2, kMostBitpool = 51;

  uint8_t bitpool = kMostBitpool;

  // The lowest bitpool the sink takes, which a configuration also names.
  uint8_t least = kLeastBitpool;

  // The bytes each frame takes: a header, scale factors, a joint bit for each subband, and samples.
  size_t frameSize() const { return 4 + 8 + (8 + 16u * bitpool + 7) / 8; }

  // What this side offers a sink that configures it.
  static Codec offered() {
    return {Codec::kSbc, {kRateBit | kJointStereoBit, kParameters, kLeastBitpool, kMostBitpool}};
  }

  // The parameters to configure a sink with these capabilities to, or nothing for one that lacks
  // them.
  static std::optional<Sbc> choose(const Codec &codec) {
    const auto &can = codec.information;
    if ((codec.type != Codec::kSbc) || (can.size() < 4) || !(can[0] & kRateBit) ||
        !(can[0] & kJointStereoBit) || ((can[1] & kParameters) != kParameters)) {
      return std::nullopt;
    }
    auto bitpool = std::min(can[3], kMostBitpool);
    auto least = std::max(can[2], kLeastBitpool);
    if (bitpool < least) {
      return std::nullopt;
    }
    return Sbc{bitpool, least};
  }

  Codec configured() const {
    return {Codec::kSbc, {kRateBit | kJointStereoBit, kParameters, least, bitpool}};
  }

  // Reads a configuration the peer sets, or why it is refused.
  static std::pair<std::optional<Sbc>, Error> read(const Codec &codec) {
    if ((codec.type != Codec::kSbc) || (codec.information.size() < 4)) {
      return {std::nullopt, Error::kUnsupportedCodec};
    }
    const auto &set = codec.information;
    if ((set[0] & 0xf0) != kRateBit) {
      return {std::nullopt, Error::kUnsupportedRate};
    }
    if ((set[0] & 0x0f) != kJointStereoBit) {
      return {std::nullopt, Error::kUnsupportedChannelMode};
    }
    if ((set[1] != kParameters) || (set[2] < kLeastBitpool) || (set[3] < set[2]) ||
        (set[3] > kMostBitpool)) {
      return {std::nullopt, Error::kUnsupportedConfiguration};
    }
    return {Sbc{set[3], set[2]}, Error{}};
  }
};

// AAC-LC as this side sends it, in stereo, at a constant rate as high as the sink takes, up to 256
// kbit/s. A sink need take only 44.1 kHz, and one that does not take 48 is sent SBC.
struct Aac {
  static constexpr unsigned kFrameSamples = 1024;
  static constexpr uint8_t kMpeg2Lc = 0x80, kRateBit = 0x80, kStereoBit = 0x04, kVariableBit = 0x80;

  // SBC sounds better than AAC below the least.
  static constexpr uint32_t kLeastBitRate = 128'000, kMostBitRate = 256'000;

  // In bits per second, as configured, where zero leaves it open; and whether the sink was told it
  // may vary, which a constant one also satisfies.
  uint32_t bitRate = kMostBitRate;
  bool variable = false;

  // The rate to encode at.
  uint32_t rate() const { return bitRate ? std::min(bitRate, kMostBitRate) : kMostBitRate; }

  static Codec offered() { return Aac{}.configured(); }

  static std::optional<Aac> choose(const Codec &codec) {
    const auto &can = codec.information;
    if ((codec.type != Codec::kAac) || (can.size() < 6) || !(can[0] & kMpeg2Lc) ||
        !(can[2] & kRateBit) || !(can[2] & kStereoBit)) {
      return std::nullopt;
    }
    Aac chosen{Aac{bitRateIn(can)}.rate()};
    return chosen.bitRate < kLeastBitRate ? std::nullopt : std::optional(chosen);
  }

  Codec configured() const {
    return {Codec::kAac,
            {kMpeg2Lc, 0, kRateBit | kStereoBit,
             static_cast<uint8_t>((variable ? kVariableBit : 0) | (bitRate >> 16)),
             static_cast<uint8_t>(bitRate >> 8), static_cast<uint8_t>(bitRate)}};
  }

  static std::pair<std::optional<Aac>, Error> read(const Codec &codec) {
    if ((codec.type != Codec::kAac) || (codec.information.size() < 6)) {
      return {std::nullopt, Error::kUnsupportedCodec};
    }
    const auto &set = codec.information;
    if (set[1] || ((set[2] & 0xf0) != kRateBit)) {
      return {std::nullopt, Error::kUnsupportedRate};
    }
    if ((set[2] & 0x0c) != kStereoBit) {
      return {std::nullopt, Error::kUnsupportedChannelMode};
    }
    Aac read{bitRateIn(set), (set[3] & kVariableBit) != 0};
    if ((set[0] != kMpeg2Lc) || (read.rate() < kLeastBitRate)) {
      return {std::nullopt, Error::kUnsupportedConfiguration};
    }
    return {read, Error{}};
  }

private:
  static uint32_t bitRateIn(const Bytes &information) {
    return (uint32_t{information[3] & 0x7fu} << 16) | (uint32_t{information[4]} << 8) |
           information[5];
  }
};

// How a stream carries its sound.
using Format = std::variant<Sbc, Aac>;

// The parameters to configure a sink with these capabilities to, or nothing for one this side has
// no codec for.
inline std::optional<Format> choose(const Codec &codec) {
  if (auto aac = Aac::choose(codec)) {
    return *aac;
  }
  if (auto sbc = Sbc::choose(codec)) {
    return *sbc;
  }
  return std::nullopt;
}

// The headers of a stream's RTP packets. The timestamp counts samples and the sequence number
// packets, both across packets that were never sent, so the sink sees what it missed.
class Rtp {
public:
  static constexpr size_t kHeader = 12;

  // Fills in the header a packet of `frames` samples begins with. `marked` says that it ends a
  // unit that could have been split over several, as AAC's payload format asks.
  void stamp(std::span<uint8_t> packet, unsigned frames, bool marked) {
    packet[0] = 0x80;
    packet[1] = static_cast<uint8_t>((marked ? 0x80 : 0) | 96);
    packet[2] = static_cast<uint8_t>(sequence_ >> 8);
    packet[3] = static_cast<uint8_t>(sequence_);
    for (unsigned byte = 0; byte < 4; ++byte) {
      packet[4 + byte] = static_cast<uint8_t>(timestamp_ >> (24 - 8 * byte));
      packet[8 + byte] = byte == 3;
    }
    ++sequence_;
    timestamp_ += frames;
  }

private:
  uint16_t sequence_ = 0;
  uint32_t timestamp_ = 0;
};

// This side's endpoints, a source of AAC and one of SBC, of which one at a time plays to one sink.
// Either side may set the stream up and control it: `answer` replies to what the peer asks, and the
// `set`, `opened` and other calls record what the peer accepted.
class Source {
public:
  static constexpr uint8_t kSbcId = 1, kAacId = 2;

  enum class State : uint8_t { kIdle, kConfigured, kOpen, kStreaming };

  State state() const { return state_; }

  // Configured and opened, so it plays once it is started, and has the peer's endpoint.
  bool open() const { return state_ >= State::kOpen; }
  bool streaming() const { return state_ == State::kStreaming; }
  uint8_t peer() const { return peer_; }
  const Format &codec() const { return codec_; }

  // This side's endpoint for that codec.
  uint8_t id() const { return std::holds_alternative<Aac>(codec_) ? kAacId : kSbcId; }

  // How long the peer said its sound takes from arriving to being heard, in tenths of a
  // millisecond, if it did.
  std::optional<uint16_t> delay() const { return delay_; }

  // Whether the peer suspended the stream itself since it was last started.
  bool suspendedByPeer() const { return suspendedByPeer_; }

  // What the peer accepted of this side's commands.
  void set(uint8_t peer, Format codec, bool delayReporting) {
    state_ = State::kConfigured;
    peer_ = peer;
    codec_ = codec;
    delayReporting_ = delayReporting;
    delay_.reset();
  }
  void opened() { state_ = State::kOpen; }
  void started() {
    state_ = State::kStreaming;
    suspendedByPeer_ = false;
  }
  void suspended() {
    if (state_ == State::kStreaming) {
      state_ = State::kOpen;
    }
  }
  void reset() { *this = Source(); }

  // The configuration as SetConfiguration carries it.
  Bytes configuration() const {
    Capabilities set{.transport = true, .delayReporting = delayReporting_};
    set.codec = std::visit([](const auto &codec) { return codec.configured(); }, codec_);
    return writeCapabilities(set);
  }

  // Answers a command of the peer's, changing the stream as it asks.
  Message answer(const Message &command) {
    switch (command.signal) {
    case Signal::kDiscover: {
      // Both are in use when either is. A sink that chooses for itself may take the first.
      auto used = state_ != State::kIdle ? 2 : 0;
      return accept(command, {static_cast<uint8_t>((kAacId << 2) | used), 0,
                              static_cast<uint8_t>((kSbcId << 2) | used), 0});
    }
    case Signal::kGetCapabilities:
    case Signal::kGetAllCapabilities: {
      if (auto error = wrong(command); error) {
        return reject(command, {code(*error)});
      }
      // Only the later command may list delay reporting.
      Capabilities can{.transport = true,
                       .delayReporting = command.signal == Signal::kGetAllCapabilities};
      can.codec = (command.body[0] >> 2) == kAacId ? Aac::offered() : Sbc::offered();
      return accept(command, writeCapabilities(can));
    }
    case Signal::kSetConfiguration:
      return configure(command);
    case Signal::kGetConfiguration:
      if (auto error = wrongStream(command); error || (state_ == State::kIdle)) {
        return reject(command, {code(error.value_or(Error::kEndpointNotInUse))});
      }
      return accept(command, configuration());
    case Signal::kReconfigure:
      return reconfigure(command);
    case Signal::kOpen:
      if (auto error = wrongStream(command); error || (state_ != State::kConfigured)) {
        return reject(command, {code(error.value_or(Error::kBadState))});
      }
      opened();
      return accept(command);
    case Signal::kStart:
    case Signal::kSuspend: {
      auto start = command.signal == Signal::kStart;
      auto error = wrongStream(command);
      if (error || (state_ != (start ? State::kOpen : State::kStreaming))) {
        // These name the endpoint that failed, since they can carry several.
        auto endpoint = command.body.empty() ? uint8_t{0} : command.body[0];
        return reject(command, {endpoint, code(error.value_or(Error::kBadState))});
      }
      if (start) {
        started();
      } else {
        suspended();
        suspendedByPeer_ = true;
      }
      return accept(command);
    }
    case Signal::kClose:
      if (auto error = wrongStream(command); error || !open()) {
        return reject(command, {code(error.value_or(Error::kBadState))});
      }
      reset();
      return accept(command);
    case Signal::kAbort:
      if (!wrongStream(command)) {
        reset();
      }
      return accept(command);
    case Signal::kDelayReport:
      if (command.body.size() != 3) {
        return reject(command, {code(Error::kBadLength)});
      }
      if (auto error = namedStream(command); error || (state_ == State::kIdle)) {
        return reject(command, {code(error.value_or(Error::kBadState))});
      }
      delay_ = static_cast<uint16_t>((command.body[1] << 8) | command.body[2]);
      return accept(command);
    case Signal::kSecurityControl:
      return reject(command, {code(Error::kNotSupported)});
    }
    return {command.label, Kind::kGeneralReject, command.signal, {}};
  }

private:
  static uint8_t code(Error error) { return static_cast<uint8_t>(error); }
  static Message accept(const Message &command, Bytes body = {}) {
    return {command.label, Kind::kAccept, command.signal, std::move(body)};
  }
  static Message reject(const Message &command, Bytes body) {
    return {command.label, Kind::kReject, command.signal, std::move(body)};
  }

  // Why the endpoint a command starts with is not one of this side's, and for `wrong`, or it is not
  // all the command carries. The other two are for a command about the stream, which must name the
  // endpoint it uses.
  static std::optional<Error> named(const Message &command) {
    if (command.body.empty()) {
      return Error::kBadLength;
    }
    auto id = command.body[0] >> 2;
    return (id == kSbcId) || (id == kAacId) ? std::nullopt : std::optional(Error::kBadEndpoint);
  }
  static std::optional<Error> wrong(const Message &command) {
    return command.body.size() == 1 ? named(command) : std::optional(Error::kBadLength);
  }
  std::optional<Error> namedStream(const Message &command) const {
    if (auto error = named(command)) {
      return error;
    }
    return (state_ == State::kIdle) || ((command.body[0] >> 2) == id())
               ? std::nullopt
               : std::optional(Error::kBadEndpoint);
  }
  std::optional<Error> wrongStream(const Message &command) const {
    return command.body.size() == 1 ? namedStream(command) : std::optional(Error::kBadLength);
  }

  // The configuration the endpoint `id` is given, or why it is refused.
  static std::pair<std::optional<Format>, Error> read(uint8_t id, const Codec &codec) {
    auto as = [](const auto &read) -> std::pair<std::optional<Format>, Error> {
      return {read.first ? std::optional<Format>(*read.first) : std::nullopt, read.second};
    };
    return id == kAacId ? as(Aac::read(codec)) : as(Sbc::read(codec));
  }

  // A refused configuration names the category at fault.
  static Message refuse(const Message &command, uint8_t category, Error error) {
    return reject(command, {category, code(error)});
  }

  Message configure(const Message &command) {
    if (command.body.size() < 2) {
      return refuse(command, 0, Error::kBadLength);
    }
    if (auto error = named(command); error || (state_ != State::kIdle)) {
      return refuse(command, 0, error.value_or(Error::kEndpointInUse));
    }
    auto wanted = readCapabilities(std::span(command.body).subspan(2));
    if (!wanted) {
      return refuse(command, 0, Error::kBadLength);
    }
    if (wanted->other || !wanted->transport || !wanted->codec) {
      return refuse(command, wanted->other, Error::kUnsupportedConfiguration);
    }
    auto [codec, error] = read(static_cast<uint8_t>(command.body[0] >> 2), *wanted->codec);
    if (!codec) {
      return refuse(command, static_cast<uint8_t>(Category::kMediaCodec), error);
    }
    set(static_cast<uint8_t>(command.body[1] >> 2), *codec, wanted->delayReporting);
    return accept(command);
  }

  // Only the codec's parameters may change, and only while the stream is open and not playing.
  Message reconfigure(const Message &command) {
    auto error = namedStream(command);
    if (error || (state_ != State::kOpen)) {
      return refuse(command, 0, error.value_or(Error::kBadState));
    }
    auto wanted = readCapabilities(std::span(command.body).subspan(1));
    if (!wanted || !wanted->codec || wanted->other || wanted->transport) {
      return refuse(command, wanted ? wanted->other : 0, Error::kUnsupportedConfiguration);
    }
    auto [codec, why] = read(id(), *wanted->codec);
    if (!codec) {
      return refuse(command, static_cast<uint8_t>(Category::kMediaCodec), why);
    }
    codec_ = *codec;
    return accept(command);
  }

  State state_ = State::kIdle;
  uint8_t peer_ = 0;
  Format codec_;
  bool delayReporting_ = false;
  bool suspendedByPeer_ = false;
  std::optional<uint16_t> delay_;
};
} // namespace desktop::bluetooth::avdtp
