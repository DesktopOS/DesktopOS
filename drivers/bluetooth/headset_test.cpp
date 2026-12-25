/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth headset tests
 *   Desktop Drivers
 **********************************************************/
#include "hfp.h"
#include "rfcomm.h"
#include "voice.h"

#include <cmath>
#include <cstdio>
#include <numbers>
#include <numeric>
#include <string>

using namespace desktop::bluetooth;
using Bytes = std::vector<uint8_t>;

namespace {
int failures = 0;

void check(bool passed, const char *what) {
  if (!passed) {
    printf("FAILED: %s\n", what);
    ++failures;
  }
}

// Carries packets between two ends until neither has more, adding what each end made of them.
void exchange(Rfcomm &near, Rfcomm &far, std::vector<Bytes> toFar, Rfcomm::Outcome &atNear,
              Rfcomm::Outcome &atFar) {
  auto carry = [](Rfcomm &to, std::vector<Bytes> &packets, Rfcomm::Outcome &at) {
    std::vector<Bytes> answers;
    for (const auto &packet : packets) {
      auto outcome = to.receive(packet);
      at.data.insert(at.data.end(), outcome.data.begin(), outcome.data.end());
      at.opened |= outcome.opened;
      at.closed |= outcome.closed;
      answers.insert(answers.end(), outcome.send.begin(), outcome.send.end());
    }
    return answers;
  };
  for (int turn = 0; !toFar.empty() && (turn < 1000); ++turn) {
    auto toNear = carry(far, toFar, atFar);
    toFar = carry(near, toNear, atNear);
  }
  check(toFar.empty(), "the two ends settle");
}

void serialOpens() {
  Rfcomm near(1, 672), far(5, 128);
  auto first = near.connect(5);
  check(first == std::vector<Bytes>{{0x03, 0x3f, 0x01, 0x1c}}, "a session is asked for");
  auto agreed = far.receive(first[0]);
  check(agreed.send == std::vector<Bytes>{{0x03, 0x73, 0x01, 0xd7}}, "a session is agreed to");

  Rfcomm::Outcome atNear, atFar;
  exchange(near, far, near.receive(agreed.send[0]).send, atNear, atFar);
  check(near.open() && far.open() && atNear.opened && atFar.opened, "the channel opens");

  // More than the far end takes in one packet, and more packets than it grants at first.
  Bytes sent(5000);
  std::iota(sent.begin(), sent.end(), uint8_t{0});
  auto packets = near.write(sent);
  check(packets.size() == 7, "no more is sent than was granted");
  for (const auto &packet : packets) {
    check(packet.size() <= 128, "a packet fits the shorter of the two ends");
  }
  exchange(near, far, packets, atNear, atFar);
  check(atFar.data == sent, "the far end reads what was written");
  exchange(far, near, far.write(sent), atFar, atNear);
  check(atNear.data == sent, "the near end reads what was written");
}

void serialRefuses() {
  Rfcomm near(1, 672), far(5, 672);
  Rfcomm::Outcome atNear, atFar;
  exchange(near, far, near.connect(6), atNear, atFar);
  check(!near.open() && atNear.closed && !far.open(), "a channel that is not there is refused");

  Rfcomm caller(9, 672), called(1, 672);
  Rfcomm::Outcome atCaller, atCalled;
  exchange(caller, called, caller.connect(1), atCaller, atCalled);
  auto packet = caller.write(Bytes{1, 2, 3})[0];
  auto damaged = packet;
  damaged[0] ^= 0x80;
  check(called.receive(damaged).data.empty(), "a damaged packet is dropped");
  for (size_t length = 0; length < packet.size(); ++length) {
    check(called.receive(std::span(packet).first(length)).data.empty(),
          "a short packet is dropped");
  }
  check(called.receive(packet).data == Bytes{1, 2, 3}, "a whole one is read");
  // A disconnection of the session, which is answered and said once.
  const Bytes over{0x03, 0x53, 0x01, 0xfd};
  auto ended = called.receive(over);
  check(ended.closed && (ended.send.size() == 1) && !called.open(), "the caller ends the session");
  check(!called.receive(over).closed, "an ended session ends once");
}

std::string say(hfp::Gateway &gateway, std::string_view text,
                hfp::Gateway::Outcome *made = nullptr) {
  auto outcome = gateway.receive({reinterpret_cast<const uint8_t *>(text.data()), text.size()});
  if (made) {
    *made = outcome;
  }
  return outcome.send;
}

const std::string kOk = "\r\nOK\r\n", kError = "\r\nERROR\r\n";

// What a headset says as it connects.
void introduce(hfp::Gateway &gateway, const std::string &features, const std::string &codecs) {
  hfp::Gateway::Outcome made;
  check(say(gateway, "AT+BRSF=" + features + "\r") == "\r\n+BRSF: 2560\r\n" + kOk,
        "the features are told");
  if (!codecs.empty()) {
    check(say(gateway, "AT+BAC=" + codecs + "\r") == kOk, "the codecs are taken");
  }
  check(say(gateway, "AT+CIND=?\r").ends_with(kOk), "the indicators are named");
  check(say(gateway, "AT+CIND?\r") == "\r\n+CIND: 1,0,0,0,5,0,5\r\n" + kOk, "no call is told of");
  check(!gateway.ready(), "the headset is not ready before it asks to be told of changes");
  // In two parts, as a serial line may bring it.
  check(say(gateway, "AT+CMER=3,0").empty(), "half a command is not answered");
  check((say(gateway, ",0,1\r", &made) == kOk) && made.ready && gateway.ready(),
        "the headset is ready");
}

void gatewayServes() {
  using hfp::Codec;
  hfp::Gateway wide;
  hfp::Gateway::Outcome made;
  introduce(wide, "191", "1,2");
  check(wide.negotiates() && (wide.codecs() == std::vector{Codec::kMsbc, Codec::kCvsd}),
        "a headset with mSBC is offered it first");
  check(wide.offer(Codec::kMsbc) == "\r\n+BCS: 2\r\n", "a codec is offered");
  check((say(wide, "at+bcs=2\r", &made) == kOk) && (made.taken == true), "a codec is taken");
  (void)wide.offer(Codec::kMsbc);
  check((say(wide, "AT+BAC=1\r", &made) == kOk) && (made.taken == false), "a codec is refused");
  check(wide.codecs() == std::vector{Codec::kCvsd}, "a headset may stop having mSBC");
  check(say(wide, "AT+BCS=2\r") == kError, "a codec that was not offered is refused");

  check(wide.call(true) == "\r\n+CIEV: 2,1\r\n", "a call is told of");
  check(wide.call(true).empty(), "and once");
  check(say(wide, "AT+CIND?\r").starts_with("\r\n+CIND: 1,1,"), "the call is an indicator");
  check(say(wide, "AT+CLCC\r").starts_with("\r\n+CLCC: 1,"), "the call is listed");
  check(wide.call(false) == "\r\n+CIEV: 2,0\r\n", "its end is told of");
  check(say(wide, "AT+BIA=1,0,1\r") == kOk, "a headset may not want to be told");
  check(wide.call(true).empty(), "and is not");

  check(!wide.volume(), "a volume that was not said is not known");
  check((say(wide, "AT+VGS=9\r", &made) == kOk) && made.volumeChanged && (wide.volume() == 9),
        "a volume is told");
  check(wide.setVolume(9).empty() && (wide.setVolume(200) == "\r\n+VGS: 15\r\n"),
        "a volume is set, no louder than there is");
  check(say(wide, "ATD5551234;\r") == kError, "there is no dialing");
  check(say(wide, "\r\r nonsense\r").empty(), "what is no command is not answered");

  hfp::Gateway narrow;
  introduce(narrow, "0", "");
  check(!narrow.negotiates() && (narrow.codecs() == std::vector{Codec::kCvsd}),
        "a plain headset is given CVSD");
  (void)say(narrow, "AT+VGS=9\r");
  check(!narrow.volume() && narrow.setVolume(3).empty(), "a volume that cannot be set is not");
}

using Samples = std::vector<int16_t>;

Samples tone(double frequency, uint32_t rate, unsigned channels, size_t frames) {
  Samples samples(frames * channels);
  for (size_t at = 0; at < samples.size(); ++at) {
    auto turn = 2 * std::numbers::pi * frequency / rate;
    samples[at] = static_cast<int16_t>(12000 * std::sin(turn * static_cast<double>(at / channels)));
  }
  return samples;
}

// How loud `frequency` is in samples, by Goertzel's method, as the amplitude of its sine.
double loudness(std::span<const int16_t> samples, double frequency, uint32_t rate) {
  auto step = 2 * std::cos(2 * std::numbers::pi * frequency / rate);
  double last = 0, before = 0;
  for (auto sample : samples) {
    auto next = sample + (step * last) - before;
    before = last;
    last = next;
  }
  auto power = (last * last) + (before * before) - (step * last * before);
  return 2 * std::sqrt(std::max(power, 0.0)) / static_cast<double>(samples.size());
}

double level(std::span<const int16_t> samples) {
  double sum = 0;
  for (auto sample : samples) {
    sum += static_cast<double>(sample) * sample;
  }
  return std::sqrt(2 * sum / static_cast<double>(std::max<size_t>(samples.size(), 1)));
}

// A second of a tone played into one end and heard at the other, over a link whose packets hold
// `packet` bytes, each `lose`th of them lost.
Samples carried(hfp::Codec codec, size_t packet, size_t lose, uint32_t frequency = 1000) {
  auto near = Voice::create(codec), far = Voice::create(codec);
  constexpr size_t kFrames = 480;
  auto played = tone(frequency, Voice::kPlayedRate, 2, Voice::kPlayedRate);
  Samples heard;
  auto hear = [&heard](std::span<const int16_t> samples) {
    heard.insert(heard.end(), samples.begin(), samples.end());
  };
  size_t due = 0, count = 0;
  for (size_t at = 0; at < played.size() / 2; at += kFrames) {
    near->play(std::span(played).subspan(at * 2, kFrames * 2));
    for (due += near->bytesPerSecond() / 100; due >= packet; due -= packet) {
      Bytes bytes(packet);
      near->send(bytes);
      if (lose && (++count % lose == 0)) {
        far->lost(packet, hear);
      } else {
        far->receive(bytes, hear);
      }
    }
  }
  check(near->queued() < Voice::kPlayedRate / 20, "what plays leaves as fast as it comes");
  return heard;
}

void voiceCarries() {
  struct Link {
    hfp::Codec codec;
    size_t packet;
    const char *name;
  };
  for (auto link :
       {Link{hfp::Codec::kMsbc, 60, "mSBC"}, Link{hfp::Codec::kMsbc, 24, "mSBC, short"},
        Link{hfp::Codec::kCvsd, 48, "CVSD"}, Link{hfp::Codec::kCvsd, 51, "CVSD, odd"}}) {
    auto whole = carried(link.codec, link.packet, 0);
    check((whole.size() > 15000) && (whole.size() <= 16000), "a second is a second");
    // Past the start, where the codecs and the filters fill.
    auto steady = std::span<const int16_t>(whole).subspan(2000, 12000);
    auto loud = loudness(steady, 1000, Voice::kRate);
    check((loud > 11000) && (loud < 13000), "a tone is as loud as it was");
    check(std::abs(level(steady) - loud) < loud * 0.05, "and is all there is");

    auto broken = carried(link.codec, link.packet, 20);
    check((broken.size() > 14500) && (broken.size() <= 16000), "a lossy link keeps the time");
    check(loudness(std::span<const int16_t>(broken).subspan(2000, 12000), 1000, Voice::kRate) >
              5000,
          "a lossy link is heard");
    if (failures) {
      printf("  over %s: %zu samples, %.0f loud; %zu with losses\n", link.name, whole.size(), loud,
             broken.size());
      return;
    }
  }
  // Nothing played is silence.
  auto quiet = Voice::create(hfp::Codec::kMsbc), other = Voice::create(hfp::Codec::kMsbc);
  Bytes bytes(6000);
  quiet->send(bytes);
  Samples heard;
  other->receive(bytes, [&heard](std::span<const int16_t> samples) {
    heard.insert(heard.end(), samples.begin(), samples.end());
  });
  check((heard.size() == 12000) && (level(heard) < 1), "nothing played is silence");
}

} // namespace

int main() {
  serialOpens();
  serialRefuses();
  gatewayServes();
  voiceCarries();
  if (failures) {
    printf("%d failed.\n", failures);
    return 1;
  }
  return 0;
}
