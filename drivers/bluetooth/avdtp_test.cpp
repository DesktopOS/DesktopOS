/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth audio stream tests
 *   Desktop Drivers
 **********************************************************/
#include "avdtp.h"

#include <cstdio>
#include <cstdlib>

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
  check(ask(source, Signal::kDiscover).body == Bytes({0x08, 0x00, 0x04, 0x00}),
        "the sources are free, AAC's first");
  auto can = ask(source, Signal::kGetCapabilities, {0x04});
  auto all = ask(source, Signal::kGetAllCapabilities, {0x04});
  check((can.kind == Kind::kAccept) && (can.label == 5) &&
            !readCapabilities(can.body)->delayReporting &&
            readCapabilities(all.body)->delayReporting,
        "only the later command lists delay reporting");
  check(readCapabilities(ask(source, Signal::kGetCapabilities, {0x08}).body)->codec->type ==
                Codec::kAac &&
            readCapabilities(can.body)->codec->type == Codec::kSbc,
        "each source has its codec");
  check(ask(source, Signal::kGetCapabilities, {0x0c}).body == Bytes({0x12}) &&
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
  check(ask(source, Signal::kSetConfiguration, wrong).body == Bytes({7, 0xc2}),
        "AAC is refused where SBC is sent");
  wrong = set;
  wrong.insert(wrong.end(), {4, 2, 2, 0});
  check(ask(source, Signal::kSetConfiguration, wrong).body == Bytes({4, 0x29}),
        "content protection is refused");
  check(source.state() == State::kIdle, "a refused configuration changes nothing");

  check((ask(source, Signal::kSetConfiguration, set).kind == Kind::kAccept) &&
            (source.state() == State::kConfigured) && (source.peer() == 7) &&
            (std::get<Sbc>(source.codec()).bitpool == 51),
        "a configuration is taken");
  check(ask(source, Signal::kSetConfiguration, set).body == Bytes({0, 0x13}) &&
            ask(source, Signal::kDiscover).body == Bytes({0x0a, 0x00, 0x06, 0x00}),
        "the sources are then in use");
  check(ask(source, Signal::kGetConfiguration, {0x08}).body == Bytes({0x12}) &&
            ask(source, Signal::kOpen, {0x08}).body == Bytes({0x12}) &&
            ask(source, Signal::kDelayReport, {0x08, 0, 1}).body == Bytes({0x12}),
        "the stream is not the other source's");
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
            (std::get<Sbc>(source.codec()).bitpool == 35),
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

// The same with AAC, whose parameters a sink sets.
void peerSetsUpAac() {
  Source source;
  Bytes set{0x08, 0x1c, 1, 0, 7, 8, 0, 2, 0x80, 0, 0x84, 0x84, 0xe2, 0};
  auto refused = [&](size_t at, uint8_t value) {
    auto wrong = set;
    wrong[at] = value;
    return ask(source, Signal::kSetConfiguration, wrong).body;
  };
  check(refused(7, 0) == Bytes({7, 0xc2}), "SBC is refused where AAC is sent");
  check(refused(8, 0x40) == Bytes({7, 0x29}), "another object type is refused");
  check((refused(9, 1) == Bytes({7, 0xc4})) && (refused(10, 0x44) == Bytes({7, 0xc4})),
        "another rate is refused");
  check(refused(10, 0x88) == Bytes({7, 0xc6}), "mono is refused");
  check(refused(11, 0x80) == Bytes({7, 0x29}), "a bit rate SBC betters is refused");
  check((ask(source, Signal::kSetConfiguration, set).kind == Kind::kAccept) && (source.id() == 2) &&
            (std::get<Aac>(source.codec()).bitRate == 320'000) &&
            (std::get<Aac>(source.codec()).rate() == Aac::kMostBitRate),
        "a configuration is taken, and its rate to at most this side's");
  check(ask(source, Signal::kGetConfiguration, {0x08}).body == Bytes(set.begin() + 2, set.end()),
        "the configuration reads back as it was set");
  check(ask(source, Signal::kGetConfiguration, {0x04}).body == Bytes({0x12}),
        "the stream is not SBC's");
}

void chosenHere() {
  auto aac = [](Bytes information) { return choose({Codec::kAac, std::move(information)}); };
  auto rate = [](const std::optional<Format> &format) {
    return format && std::holds_alternative<Aac>(*format) ? std::get<Aac>(*format).bitRate : 0;
  };
  check(rate(aac({0x80, 0x01, 0x8c, 0x84, 0xe2, 0x00})) == 256'000, "AAC is chosen");
  check(rate(aac({0xc0, 0xff, 0xfc, 0x02, 0xee, 0x00})) == 192'000,
        "at no more than the sink takes");
  check(rate(aac({0x80, 0x01, 0x8c, 0x00, 0x00, 0x00})) == 256'000,
        "or at the most if it leaves it");
  check(!aac({0x80, 0x01, 0x0c, 0x84, 0xe2, 0x00}) && !aac({0x80, 0x01, 0x88, 0x84, 0xe2, 0x00}) &&
            !aac({0x40, 0x01, 0x8c, 0x84, 0xe2, 0x00}) &&
            !aac({0x80, 0x01, 0x8c, 0x01, 0x00, 0x00}) && !aac({0x80, 0x01, 0x8c}),
        "AAC without 48 kHz, stereo, MPEG-2 or a rate worth having is not");
  auto sbc = choose({Codec::kSbc, {0x3f, 0xff, 2, 53}});
  check(sbc && std::holds_alternative<Sbc>(*sbc) && (std::get<Sbc>(*sbc).bitpool == 51),
        "SBC is chosen");
  check(!choose({0xff, {0, 0, 0, 0, 0, 0}}), "another codec is not");

  Source source;
  source.set(3, *aac({0x80, 0x01, 0x8c, 0x84, 0xe2, 0x00}), false);
  check((source.id() == Source::kAacId) &&
            (source.configuration() == Bytes({1, 0, 7, 8, 0, 2, 0x80, 0, 0x84, 0x03, 0xe8, 0x00})),
        "AAC is configured at a constant rate from its own source");
}

void setUpHere() {
  Source source;
  source.set(3, Sbc{35, 10}, true);
  check(source.id() == Source::kSbcId, "SBC has its own source");
  check(source.configuration() == Bytes({1, 0, 7, 6, 0, 0, 0x11, 0x15, 10, 35, 8, 0}),
        "the configuration names the sink's limits");
  source.opened();
  source.started();
  check(source.streaming(), "an accepted start plays");
  source.suspended();
  check(source.open() && !source.streaming(), "an accepted suspend rests");
}
} // namespace

int main() {
  messages();
  capabilities();
  peerSetsUp();
  peerSetsUpAac();
  setUpHere();
  chosenHere();
  if (!failures) {
    printf("bluetooth audio stream: all passed\n");
  }
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
