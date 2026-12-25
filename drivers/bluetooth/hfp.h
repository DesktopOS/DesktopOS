/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The hands-free protocol, as a phone speaks it
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The Hands-Free Profile 1.8, whose audio gateway this computer is: a headset's microphone is
// reached as a phone reaches it, for a call. The headset sends AT commands, and this answers them
// and says what call there is. It holds no channel, so the build machine tests it; headset.h
// carries it. See drivers/bluetooth.md#a-headsets-microphone.
namespace desktop::bluetooth::hfp {
// The codecs voice travels in, by the profile's numbers: CVSD at 8 kHz, which every headset has,
// and mSBC at 16 kHz.
enum class Codec : uint8_t { kCvsd = 1, kMsbc = 2 };

// The volume a headset's speakers have in a call, from 0 to 15.
constexpr uint8_t kLoudest = 15;

class Gateway {
public:
  struct Outcome {
    std::string send = {};
    // The headset knows all it needs to, and voice may be set up.
    bool ready = false;
    // Whether the headset took the codec last offered.
    std::optional<bool> taken = {};
    // The headset said what volume its speakers have.
    bool volumeChanged = false;
  };

  Outcome receive(std::span<const uint8_t> bytes) {
    Outcome outcome;
    for (auto byte : bytes) {
      if (byte == '\r') {
        if (!line_.empty()) {
          answer(line_, outcome);
          line_.clear();
        }
      } else if ((byte > ' ') && (byte < 0x7f) && (line_.size() < kLongest)) {
        line_ += static_cast<char>(byte);
      }
    }
    return outcome;
  }

  bool ready() const { return ready_; }

  // The codecs to try, the best first. A headset that negotiates none takes CVSD without being
  // offered it.
  std::vector<Codec> codecs() const {
    return wide_ && negotiates_ ? std::vector{Codec::kMsbc, Codec::kCvsd}
                                : std::vector{Codec::kCvsd};
  }
  bool negotiates() const { return negotiates_; }
  std::string offer(Codec codec) {
    offered_ = codec;
    return result("+BCS: " + std::to_string(static_cast<int>(codec)));
  }

  // A call begins or ends. Some headsets are silent outside one.
  std::string call(bool active) {
    if (active == calling_) {
      return {};
    }
    calling_ = active;
    return told_ && callTold_ ? result(active ? "+CIEV: 2,1" : "+CIEV: 2,0") : std::string();
  }

  // The volume of a headset that lets it be set, once it has said it.
  std::optional<uint8_t> volume() const { return adjustable_ ? volume_ : std::nullopt; }
  std::string setVolume(uint8_t volume) {
    volume = std::min(volume, kLoudest);
    if (!adjustable_ || (volume == volume_)) {
      return {};
    }
    volume_ = volume;
    return result("+VGS: " + std::to_string(volume));
  }

private:
  static constexpr size_t kLongest = 512;

  // What a headset can do, and what this can: negotiate the codec, and the last of the profile's
  // sets of parameters for CVSD.
  static constexpr unsigned kHeadsetVolume = 1 << 4, kHeadsetNegotiates = 1 << 7;
  static constexpr unsigned kNegotiates = 1 << 9, kLastParameters = 1 << 11;

  static std::string result(std::string_view text) { return "\r\n" + std::string(text) + "\r\n"; }

  static std::vector<unsigned> numbers(std::string_view text) {
    std::vector<unsigned> found;
    for (size_t at = 0; at <= text.size();) {
      auto end = std::min(text.find(',', at), text.size());
      unsigned value = 0;
      (void)std::from_chars(text.data() + at, text.data() + end, value);
      found.push_back(value);
      at = end + 1;
    }
    return found;
  }

  void answer(std::string line, Outcome &outcome) {
    auto equals = line.find('=');
    std::ranges::transform(
        line.begin(),
        equals == std::string::npos ? line.end() : line.begin() + static_cast<ptrdiff_t>(equals),
        line.begin(), [](unsigned char each) { return std::toupper(each); });
    std::string_view command = line;
    if (!command.starts_with("AT")) {
      return;
    }
    command.remove_prefix(2);
    auto is = [&command](std::string_view name) {
      auto same = command.starts_with(name);
      if (same) {
        command.remove_prefix(name.size());
      }
      return same;
    };

    auto accepted = true;
    if (is("+BRSF=")) {
      auto features = numbers(command)[0];
      negotiates_ = (features & kHeadsetNegotiates) != 0;
      adjustable_ = (features & kHeadsetVolume) != 0;
      outcome.send += result("+BRSF: " + std::to_string(kNegotiates | kLastParameters));
    } else if (is("+BAC=")) {
      auto has = numbers(command);
      wide_ = std::ranges::find(has, static_cast<unsigned>(Codec::kMsbc)) != has.end();
      if (offered_) {
        // In place of the codec it was offered.
        offered_.reset();
        outcome.taken = false;
      }
    } else if (is("+BCS=")) {
      accepted = offered_ && (numbers(command)[0] == static_cast<unsigned>(*offered_));
      outcome.taken = accepted;
      offered_.reset();
    } else if (is("+CIND=?")) {
      outcome.send += result("+CIND: (\"service\",(0,1)),(\"call\",(0,1)),(\"callsetup\",(0-3)),"
                             "(\"callheld\",(0-2)),(\"signal\",(0-5)),(\"roam\",(0,1)),"
                             "(\"battchg\",(0-5))");
    } else if (is("+CIND?")) {
      outcome.send += result(calling_ ? "+CIND: 1,1,0,0,5,0,5" : "+CIND: 1,0,0,0,5,0,5");
    } else if (is("+CMER=")) {
      // The mode, two that mean nothing here, and whether to tell of changes.
      auto has = numbers(command);
      told_ = (has.size() >= 4) && (has[0] == 3) && (has[3] == 1);
      outcome.ready = told_ && !ready_;
      ready_ = ready_ || told_;
    } else if (is("+BIA=")) {
      // Which indicators to tell of, in their order; one left out stays as it was.
      auto comma = command.find(',');
      if ((comma != std::string_view::npos) && (comma + 1 < command.size()) &&
          (command[comma + 1] != ',')) {
        callTold_ = command[comma + 1] != '0';
      }
    } else if (is("+CHLD=?")) {
      outcome.send += result("+CHLD: 0");
    } else if (is("+CLCC")) {
      if (calling_) {
        outcome.send += result("+CLCC: 1,1,0,0,0");
      }
    } else if (is("+COPS?")) {
      outcome.send += result("+COPS: 0");
    } else if (is("+VGS=")) {
      auto volume = std::min<unsigned>(numbers(command)[0], kLoudest);
      outcome.volumeChanged = volume_ != volume;
      volume_ = static_cast<uint8_t>(volume);
    } else {
      // The microphone's gain, which the headset keeps, and settings and buttons of a phone's
      // that change nothing here. Any other is refused, dialing among them.
      accepted = is("+VGM=") || is("+NREC=") || is("+CMEE=") || is("+CLIP=") || is("+CCWA=") ||
                 is("+COPS=") || is("+CHUP") || is("+CNUM") || (command == "A") || command.empty();
    }
    outcome.send += result(accepted ? "OK" : "ERROR");
  }

  std::string line_;
  bool ready_ = false, negotiates_ = false, wide_ = false, adjustable_ = false;
  // Whether the headset is to be told of changes, and of calls among them.
  bool told_ = false, callTold_ = true;
  bool calling_ = false;
  std::optional<Codec> offered_;
  std::optional<uint8_t> volume_;
};
} // namespace desktop::bluetooth::hfp
