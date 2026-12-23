/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth audio remote control tests
 *   Desktop Drivers
 **********************************************************/
#include "avrcp.h"

#include <cstdio>

using namespace desktop::bluetooth::avrcp;
using namespace std::chrono_literals;

namespace {
int failures = 0;
const Remote::Time kNow{};

void check(bool passed, const char *what) {
  if (!passed) {
    printf("FAILED: %s\n", what);
    ++failures;
  }
}

// A device's vendor dependent packet, answering or asking under `label`.
Bytes vendor(uint8_t label, bool response, uint8_t kind, uint8_t pdu, Bytes parameters) {
  Bytes bytes{static_cast<uint8_t>((label << 4) | (response ? 2 : 0)),
              0x11,
              0x0e,
              kind,
              0x48,
              0x00,
              0x00,
              0x19,
              0x58,
              pdu,
              0,
              0,
              static_cast<uint8_t>(parameters.size())};
  bytes.insert(bytes.end(), parameters.begin(), parameters.end());
  return bytes;
}

uint8_t labelOf(const Bytes &packet) { return static_cast<uint8_t>(packet[0] >> 4); }

// A remote whose device keeps a volume, `volume` now.
Remote connected(uint8_t volume, uint8_t &label) {
  Remote remote;
  auto asked = remote.begin();
  auto events =
      remote.receive(vendor(labelOf(asked[0]), true, 0xc, 0x10, {3, 2, 0x01, 0x0d}), kNow);
  check(events.send.size() == 1 && !events.noVolume, "a device that tells of its volume is asked");
  label = labelOf(events.send[0]);
  check(events.send[0] == vendor(label, false, 0x3, 0x31, {0x0d, 0, 0, 0, 0}),
        "the volume is asked for as a notification");
  auto first = remote.receive(vendor(label, true, 0xf, 0x31, {0x0d, volume}), kNow);
  check(first.volumeChanged && first.send.empty() && (remote.volume() == volume),
        "the first answer is the volume as it stands");
  return remote;
}

void buttons() {
  Remote remote;
  // Play, pressed and let go, as a real one's frame looks.
  const Bytes pressed{0x30, 0x11, 0x0e, 0x00, 0x48, 0x7c, 0x44, 0x00};
  auto outcome = remote.receive(pressed, kNow);
  check(outcome.pressed == Button::kPlay, "a press is a button");
  check(outcome.send == std::vector<Bytes>{{0x32, 0x11, 0x0e, 0x09, 0x48, 0x7c, 0x44, 0x00}},
        "a press is accepted under its label");
  const Bytes released{0x40, 0x11, 0x0e, 0x00, 0x48, 0x7c, 0xc4, 0x00};
  outcome = remote.receive(released, kNow);
  check(!outcome.pressed && outcome.send.size() == 1 && outcome.send[0][3] == 0x09,
        "letting go is accepted, and is no press");
  const Bytes unknown{0x50, 0x11, 0x0e, 0x00, 0x48, 0x7c, 0x35, 0x00};
  outcome = remote.receive(unknown, kNow);
  check(!outcome.pressed && outcome.send.size() == 1 && outcome.send[0][3] == 0x08,
        "a button nothing here answers is not implemented");
}

void playback() {
  Remote remote;
  auto outcome = remote.receive(vendor(6, false, 0x3, 0x31, {0x01, 0, 0, 0, 0}), kNow);
  check(outcome.send == std::vector<Bytes>{vendor(6, true, 0xf, 0x31, {0x01, 0})},
        "a device is told nothing plays");
  check(remote.setPlayback(Playback::kPlaying) ==
            std::vector<Bytes>{vendor(6, true, 0xd, 0x31, {0x01, 1})},
        "and when something does, under the label it asked with");
  check(remote.setPlayback(Playback::kPaused).empty(), "it is told once for each time it asks");
  outcome = remote.receive(vendor(7, false, 0x1, 0x30, {}), kNow);
  check(outcome.send.size() == 1 && outcome.send[0].back() == 2, "it can ask at any time");
  outcome = remote.receive(vendor(8, false, 0x1, 0x10, {3}), kNow);
  check(outcome.send == std::vector<Bytes>{vendor(8, true, 0xc, 0x10, {3, 2, 1, 2})},
        "it is told what it can be told of");
  outcome = remote.receive(vendor(9, false, 0x0, 0x50, {10}), kNow);
  check(outcome.send == std::vector<Bytes>{vendor(9, true, 0xa, 0x50, {0})},
        "this side has no volume for a device to set");
  outcome = remote.receive(vendor(9, false, 0x3, 0x31, {0x0d, 0, 0, 0, 0}), kNow);
  check(outcome.send.size() == 1 && outcome.send[0][3] == 0xa, "nor one to follow");
}

void volume() {
  uint8_t label = 0;
  auto remote = connected(64, label);
  auto changed = remote.receive(vendor(label, true, 0xd, 0x31, {0x0d, 70}), kNow);
  check(changed.volumeChanged && (remote.volume() == 70) && changed.send.size() == 1,
        "a change made on the device is told, and asked for again");
  label = labelOf(changed.send[0]);
  auto again = remote.receive(vendor(label, true, 0xf, 0x31, {0x0d, 70}), kNow);
  check(!again.volumeChanged, "the same volume is no change");

  // A slider's three places: the first is sent, and the last once that is answered.
  auto first = remote.setVolume(80, kNow);
  check(first.size() == 1 && first[0] == vendor(labelOf(first[0]), false, 0x0, 0x50, {80}),
        "the volume is set");
  check(labelOf(first[0]) != label, "not under the label the device answers changes with");
  check(remote.setVolume(85, kNow).empty() && remote.setVolume(90, kNow).empty(),
        "one command is under way at a time");
  auto echo = remote.receive(vendor(label, true, 0xd, 0x31, {0x0d, 80}), kNow);
  check(!echo.volumeChanged && echo.send.size() == 1,
        "what this side set is not told back as a change");
  label = labelOf(echo.send[0]);
  auto answered = remote.receive(vendor(labelOf(first[0]), true, 0x9, 0x50, {80}), kNow);
  check(answered.send.size() == 1 && answered.send[0].back() == 90, "then the last place is set");
  auto rounded = remote.receive(vendor(labelOf(answered.send[0]), true, 0x9, 0x50, {88}), kNow);
  check(!rounded.volumeChanged && (remote.volume() == 88), "a device may round it");
  check(!remote.receive(vendor(label, true, 0xf, 0x31, {0x0d, 88}), kNow).volumeChanged,
        "which is no change either");

  // Notifications keep their label while others go round.
  for (int i = 0; i < 40; ++i) {
    auto sent = remote.setVolume(static_cast<uint8_t>(i), kNow + i * 2s);
    check(sent.size() == 1 && labelOf(sent[0]) != label, "a waiting label is not used again");
  }

  Remote silent;
  auto asked = silent.begin();
  auto none = silent.receive(vendor(labelOf(asked[0]), true, 0xc, 0x10, {3, 1, 0x01}), kNow);
  check(none.noVolume && none.send.empty() && silent.setVolume(3, kNow).empty(),
        "a device that keeps no volume is not given one");
  Remote refusing;
  asked = refusing.begin();
  check(refusing.receive(vendor(labelOf(asked[0]), true, 0x8, 0x10, {}), kNow).noVolume,
        "nor one that does not know the question");

  check(volumeOf(0) == 127 && volumeOf(-25) == 64 && volumeOf(-60) == 0 &&
            volumeOf(decibelsOf(33)) == 33 && std::isinf(decibelsOf(0)),
        "volumes are places on the master volume's scale");
}

// Whatever a device sends, no more is read than came.
void nonsense() {
  uint32_t seed = 1;
  Remote remote;
  for (int i = 0; i < 200000; ++i) {
    Bytes packet(seed % 24);
    for (auto &byte : packet) {
      seed = seed * 1664525 + 1013904223;
      byte = static_cast<uint8_t>(seed >> 24);
    }
    seed = seed * 1664525 + 1013904223;
    if ((packet.size() > 6) && (seed & 1)) {
      const Bytes start{static_cast<uint8_t>(packet[0] & 0xf2),        0x11, 0x0e, packet[3], 0x48,
                        static_cast<uint8_t>((seed & 2) ? 0x00 : 0x7c)};
      std::ranges::copy(start, packet.begin());
    }
    (void)remote.receive(packet, kNow);
  }
}
} // namespace

int main() {
  buttons();
  playback();
  volume();
  nonsense();
  if (failures) {
    printf("%d check(s) failed.\n", failures);
    return 1;
  }
  printf("The Bluetooth remote control's checks passed.\n");
  return 0;
}
