/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth audio stream tests
 *   Desktop Drivers
 **********************************************************/
#include "avdtp.h"
#include "libsbc.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>

using namespace desktop::bluetooth::avdtp;

namespace {
int failures = 0;

void check(bool passed, const char *what) {
  if (!passed) {
    printf("FAILED: %s\n", what);
    ++failures;
  }
}

Bytes sequence(size_t size) {
  Bytes bytes(size);
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<uint8_t>(i * 7);
  }
  return bytes;
}

// What `source` answers a command whose body is `body`.
Message ask(Source &source, Signal signal, Bytes body = {}) {
  return source.answer({5, Kind::kCommand, signal, std::move(body)});
}

void messages() {
  for (size_t size : {0u, 1u, 46u, 47u, 48u, 92u, 93u, 200u}) {
    Message message{9, Kind::kAccept, Signal::kGetAllCapabilities, sequence(size)};
    auto packets = pack(message, 48);
    Unpacker unpacker;
    std::optional<Message> whole;
    for (size_t i = 0; i < packets.size(); ++i) {
      check(packets[i].size() <= 48, "a packet fits its channel");
      whole = unpacker.add(packets[i]);
      check(whole.has_value() == (i + 1 == packets.size()), "a message ends with its last packet");
    }
    check(whole && (whole->label == 9) && (whole->kind == Kind::kAccept) &&
              (whole->signal == Signal::kGetAllCapabilities) && (whole->body == message.body),
          "a message comes back as it was sent");
    check((size + 2 <= 48) == (packets.size() == 1), "a message is split only when it must be");
  }

  // Fragments out of place end the message they interrupt.
  auto packets = pack({1, Kind::kCommand, Signal::kDiscover, sequence(120)}, 48);
  Unpacker unpacker;
  check(!unpacker.add(packets[1]) && !unpacker.add(packets[2]), "a message needs its start");
  check(!unpacker.add(packets[0]) && unpacker.add(Bytes{0x20, 0x01}).has_value() &&
            !unpacker.add(packets[1]) && !unpacker.add(packets[2]),
        "a new message drops an unfinished one");
  check(!unpacker.add(Bytes{}) && !unpacker.add(Bytes{0x10}) && !unpacker.add(Bytes{0x14, 2}),
        "short packets are dropped");
}

void capabilities() {
  // What headphones answer: transport, content protection, SBC with everything, delay reporting.
  Bytes body{1, 0, 4, 2, 2, 0, 7, 6, 0, 0, 0xff, 0xff, 2, 53, 8, 0};
  auto read = readCapabilities(body);
  check(read && read->transport && read->delayReporting && (read->other == 4) && read->codec &&
            (read->codec->type == Codec::kSbc),
        "capabilities are read");
  auto chosen = Sbc::choose(*read->codec);
  check(chosen && (chosen->bitpool == 51) && (chosen->least == 2) && (chosen->frameSize() == 115),
        "high quality is chosen");
  check(Sbc::choose({Codec::kSbc, {0xff, 0xff, 10, 35}})->bitpool == 35 &&
            Sbc::choose({Codec::kSbc, {0xff, 0xff, 10, 35}})->least == 10,
        "a sink's own limits are kept");
  check(!Sbc::choose({Codec::kSbc, {0x2f, 0xff, 2, 53}}) &&
            !Sbc::choose({Codec::kSbc, {0xf8, 0xff, 2, 53}}) &&
            !Sbc::choose({Codec::kSbc, {0xff, 0xff, 52, 80}}) &&
            !Sbc::choose({2, {0xff, 0xff, 2, 53}}) && !Sbc::choose({Codec::kSbc, {0xff}}),
        "a sink that lacks the parameters is not chosen");
  check(!readCapabilities(Bytes{7, 6, 0, 0}) && !readCapabilities(Bytes{1}) &&
            !readCapabilities(Bytes{7, 1, 0}),
        "a list that does not add up is refused");

  auto endpoints = readEndpoints(Bytes{0x04, 0x08, 0x0a, 0x08, 0x0c, 0x18, 0x10, 0x00});
  check((endpoints.size() == 4) && (endpoints[0].id == 1) && endpoints[0].sink &&
            endpoints[0].audio && !endpoints[0].inUse && endpoints[1].inUse &&
            !endpoints[2].audio && !endpoints[3].sink,
        "endpoints are read");
}

void peerSetsUp() {
  using State = Source::State;
  Source source;
  check(ask(source, Signal::kDiscover).body == Bytes({0x04, 0x00}), "the source is free");
  auto can = ask(source, Signal::kGetCapabilities, {0x04});
  auto all = ask(source, Signal::kGetAllCapabilities, {0x04});
  check((can.kind == Kind::kAccept) && (can.label == 5) &&
            !readCapabilities(can.body)->delayReporting &&
            readCapabilities(all.body)->delayReporting,
        "only the later command lists delay reporting");
  check(ask(source, Signal::kGetCapabilities, {0x08}).body == Bytes({0x12}) &&
            ask(source, Signal::kGetCapabilities).body == Bytes({0x11}),
        "another endpoint is refused");
  check(ask(source, Signal::kOpen, {0x04}).kind == Kind::kReject, "nothing opens unconfigured");

  Bytes set{0x04, 0x1c, 1, 0, 7, 6, 0, 0, 0x11, 0x15, 2, 51, 8, 0};
  auto wrong = set;
  wrong[8] = 0x21;
  check(ask(source, Signal::kSetConfiguration, wrong).body == Bytes({7, 0xc4}),
        "44.1 kHz is refused");
  wrong = set;
  wrong[8] = 0x12;
  check(ask(source, Signal::kSetConfiguration, wrong).body == Bytes({7, 0xc6}),
        "stereo is refused");
  wrong = set;
  wrong[7] = 2;
  check(ask(source, Signal::kSetConfiguration, wrong).body == Bytes({7, 0xc2}), "AAC is refused");
  wrong = set;
  wrong.insert(wrong.end(), {4, 2, 2, 0});
  check(ask(source, Signal::kSetConfiguration, wrong).body == Bytes({4, 0x29}),
        "content protection is refused");
  check(source.state() == State::kIdle, "a refused configuration changes nothing");

  check((ask(source, Signal::kSetConfiguration, set).kind == Kind::kAccept) &&
            (source.state() == State::kConfigured) && (source.peer() == 7) &&
            (source.codec().bitpool == 51),
        "a configuration is taken");
  check(ask(source, Signal::kSetConfiguration, set).body == Bytes({0, 0x13}) &&
            ask(source, Signal::kDiscover).body == Bytes({0x06, 0x00}),
        "the source is then in use");
  check(ask(source, Signal::kGetConfiguration, {0x04}).body == Bytes(set.begin() + 2, set.end()),
        "the configuration reads back");
  check((ask(source, Signal::kDelayReport, {0x04, 0x07, 0xd0}).kind == Kind::kAccept) &&
            (source.delay() == 2000),
        "the delay is kept");
  check(ask(source, Signal::kStart, {0x04}).body == Bytes({0x04, 0x31}),
        "a start names what was not open");
  check((ask(source, Signal::kOpen, {0x04}).kind == Kind::kAccept) && source.open() &&
            !source.streaming(),
        "it opens");
  check((ask(source, Signal::kStart, {0x04}).kind == Kind::kAccept) && source.streaming(),
        "it starts");
  check(ask(source, Signal::kReconfigure, {0x04, 7, 6, 0, 0, 0x11, 0x15, 2, 35}).kind ==
            Kind::kReject,
        "a playing stream is not reconfigured");
  check((ask(source, Signal::kSuspend, {0x04}).kind == Kind::kAccept) && source.open() &&
            !source.streaming(),
        "it suspends");
  check((ask(source, Signal::kReconfigure, {0x04, 7, 6, 0, 0, 0x11, 0x15, 2, 35}).kind ==
         Kind::kAccept) &&
            (source.codec().bitpool == 35),
        "a suspended stream is reconfigured");
  check((ask(source, Signal::kClose, {0x04}).kind == Kind::kAccept) &&
            (source.state() == State::kIdle) && !source.delay(),
        "it closes");

  (void)ask(source, Signal::kSetConfiguration, set);
  check((ask(source, Signal::kAbort, {0x08}).kind == Kind::kAccept) &&
            (source.state() == State::kConfigured) &&
            (ask(source, Signal::kAbort, {0x04}).kind == Kind::kAccept) &&
            (source.state() == State::kIdle),
        "only its own abort ends it");
  check(ask(source, static_cast<Signal>(0x3f)).kind == Kind::kGeneralReject,
        "an unknown signal gets a general reject");
  check(ask(source, Signal::kSecurityControl, {0x04}).kind == Kind::kReject,
        "content protection is not controlled");
}

void setUpHere() {
  Source source;
  source.set(3, Sbc{35, 10}, true);
  check(source.configuration() == Bytes({1, 0, 7, 6, 0, 0, 0x11, 0x15, 10, 35, 8, 0}),
        "the configuration names the sink's limits");
  source.opened();
  source.started();
  check(source.streaming(), "an accepted start plays");
  source.suspended();
  check(source.open() && !source.streaming(), "an accepted suspend rests");
}

// A tone through the encoder and packets comes back out of the decoder.
void sound() {
  constexpr unsigned kFrames = 70, kSamples = Sbc::kFrameSamples;
  Sbc codec;
  sbc_frame frame{};
  frame.freq = SBC_FREQ_48K;
  frame.mode = SBC_MODE_JOINT_STEREO;
  frame.bam = SBC_BAM_LOUDNESS;
  frame.nblocks = 16;
  frame.nsubbands = 8;
  frame.bitpool = codec.bitpool;
  check(sbc_get_frame_size(&frame) == codec.frameSize(), "the frame size agrees with libsbc");

  check(Packer::framesPerPacket(672, 115) == 5 && Packer::framesPerPacket(1017, 115) == 8 &&
            Packer::framesPerPacket(100, 115) == 0 && Packer::framesPerPacket(65535, 115) == 15,
        "packets hold whole frames");
  auto tone = [](unsigned sample, unsigned channel) {
    auto hertz = channel ? 1000.0 : 440.0;
    return std::sin(2 * std::numbers::pi * hertz * sample / Sbc::kRate);
  };
  sbc_t encoder, decoder;
  sbc_reset(&encoder);
  sbc_reset(&decoder);
  Packer packer;
  std::vector<int16_t> heard;
  uint16_t packets = 0;
  for (unsigned at = 0; at < kFrames; ++at) {
    std::array<int16_t, 2 * kSamples> block;
    for (unsigned i = 0; i < kSamples; ++i) {
      for (unsigned channel = 0; channel < 2; ++channel) {
        block[2 * i + channel] = static_cast<int16_t>(12000 * tone(at * kSamples + i, channel));
      }
    }
    auto out = packer.frame(codec.frameSize());
    check(!sbc_encode(&encoder, block.data(), 2, block.data() + 1, 2, &frame, out.data(),
                      static_cast<unsigned>(out.size())),
          "a frame encodes");
    if (packer.frames() < 7) {
      continue;
    }
    auto packet = packer.take();
    auto timestamp = (uint32_t{packet[4]} << 24) | (uint32_t{packet[5]} << 16) |
                     (uint32_t{packet[6]} << 8) | packet[7];
    check((packet.size() == 13 + 7 * codec.frameSize()) && (packet[0] == 0x80) &&
              (((packet[2] << 8) | packet[3]) == packets) &&
              (timestamp == packets * 7u * kSamples) && (packet[12] == 7),
          "a packet says what it holds");
    ++packets;
    for (unsigned i = 0; i < 7; ++i) {
      std::array<int16_t, 2 * kSamples> decoded;
      sbc_frame described{};
      check(!sbc_decode(&decoder, packet.data() + 13 + i * codec.frameSize(),
                        static_cast<unsigned>(codec.frameSize()), &described, decoded.data(), 2,
                        decoded.data() + 1, 2) &&
                (described.mode == SBC_MODE_JOINT_STEREO) && (described.bitpool == 51),
            "a frame decodes");
      heard.insert(heard.end(), decoded.begin(), decoded.end());
    }
  }
  check(packets == 10, "every frame left in a packet");

  // Against the tone, at the delay that fits it best, once the codec has settled.
  double best = -100;
  unsigned delay = 0;
  for (unsigned lag = 0; lag < 200; ++lag) {
    double error = 0, power = 0;
    for (unsigned i = 1000; i < heard.size() / 2; ++i) {
      for (unsigned channel = 0; channel < 2; ++channel) {
        auto sent = 12000 * tone(i - lag, channel);
        error += std::pow(heard[2 * i + channel] - sent, 2);
        power += sent * sent;
      }
    }
    if (auto ratio = 10 * std::log10(power / error); ratio > best) {
      best = ratio;
      delay = lag;
    }
  }
  printf("signal to noise through SBC: %.1f dB, %u samples late\n", best, delay);
  check(best > 30, "the tone survives the codec");
}
} // namespace

int main() {
  messages();
  capabilities();
  peerSetsUp();
  setUpHere();
  sound();
  if (!failures) {
    printf("bluetooth audio stream: all passed\n");
  }
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
