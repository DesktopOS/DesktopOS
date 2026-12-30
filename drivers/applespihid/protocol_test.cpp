/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple's HID over SPI test
 *   Desktop Drivers
 **********************************************************/
// The packets, messages and touch reports of Apple's keyboard and touchpad, on the build machine.
#include "protocol.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace desktop::apple_spi_hid {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

void put(std::vector<uint8_t> &bytes, size_t at, int value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
}

void seal(Packet &packet) {
  auto sum = checksum(std::span(packet).first(kPacketSize - 2));
  packet[kPacketSize - 2] = static_cast<uint8_t>(sum);
  packet[kPacketSize - 1] = static_cast<uint8_t>(sum >> 8);
}

// A message as the device sends it, in as many packets as it takes.
std::vector<Packet> sent(uint8_t flags, uint8_t channel, uint16_t type,
                         const std::vector<uint8_t> &body) {
  std::vector<uint8_t> message(8);
  put(message, 0, type);
  message[2] = channel;
  message[3] = 7;
  put(message, 6, static_cast<int>(body.size()));
  message.insert(message.end(), body.begin(), body.end());
  auto sum = checksum(message);
  message.push_back(static_cast<uint8_t>(sum));
  message.push_back(static_cast<uint8_t>(sum >> 8));

  constexpr size_t kData = 246;
  std::vector<Packet> packets;
  for (size_t at = 0; at < message.size(); at += kData) {
    auto length = std::min(kData, message.size() - at);
    std::vector<uint8_t> packet(kPacketSize);
    packet[0] = flags;
    packet[1] = channel;
    put(packet, 2, static_cast<int>(at));
    put(packet, 4, static_cast<int>(message.size() - at - length));
    put(packet, 6, static_cast<int>(length));
    std::copy_n(message.begin() + static_cast<ptrdiff_t>(at), length, packet.begin() + 8);
    Packet whole;
    std::copy(packet.begin(), packet.end(), whole.begin());
    seal(whole);
    packets.push_back(whole);
  }
  return packets;
}

void requests() {
  const uint8_t text[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  check("the checksum's check value", checksum(text) == 0xbb3d);

  const uint8_t body[] = {2, 1};
  auto packet = request(Device::kTouchpad, 2, kSetTouchpadMode, 9, body, 2);
  Assembler assembler;
  Message message;
  check("a request is a whole message",
        assembler.add(packet, message) == Assembler::Result::kMessage);
  check("a request's fields", (message.type == kSetTouchpadMode) && (message.channel == 2) &&
                                  (message.device == 2) && (message.identifier == 9) &&
                                  message.answer && (message.body == std::vector<uint8_t>{2, 1}));
}

void assembly() {
  using Result = Assembler::Result;
  Assembler assembler;
  Message message;
  check("nothing to send", assembler.add(Packet{}, message) == Result::kEmpty);

  // The rest is the device's product and version.
  Packet idle = {0x80, 0x11, 0x00, 0x01, 0x43, 0x03, 0x52, 0x03};
  seal(idle);
  check("a packet that says so", assembler.add(idle, message) == Result::kEmpty);

  std::vector<uint8_t> body(600);
  for (size_t i = 0; i < body.size(); ++i) {
    body[i] = static_cast<uint8_t>(i * 7);
  }
  auto parts = sent(0x20, 2, kTouchpadReport, body);
  check("a long message's packets", parts.size() == 3);
  check("its parts", (assembler.add(parts[0], message) == Result::kPartial) &&
                         (assembler.add(idle, message) == Result::kEmpty) &&
                         (assembler.add(parts[1], message) == Result::kPartial) &&
                         (assembler.add(parts[2], message) == Result::kMessage));
  check("what it held", !message.answer && (message.body == body));

  check("a part with no start", assembler.add(parts[1], message) == Result::kInvalid);
  (void)assembler.add(parts[0], message);
  check("a part missing", assembler.add(parts[2], message) == Result::kInvalid);
  (void)assembler.add(parts[0], message);
  auto keys = sent(0x20, 1, kKeyboardReport, {1, 0, 0, 4});
  check("a message that starts over another",
        (assembler.add(keys[0], message) == Result::kMessage) && (message.channel == 1));

  auto damaged = keys[0];
  damaged[20] ^= 1;
  check("a damaged packet", assembler.add(damaged, message) == Result::kInvalid);
  damaged = keys[0];
  damaged[8 + 9] ^= 1;
  seal(damaged);
  check("a damaged message", assembler.add(damaged, message) == Result::kInvalid);
  damaged = keys[0];
  damaged[6] = 255;
  seal(damaged);
  check("a part longer than a packet", assembler.add(damaged, message) == Result::kInvalid);
  damaged = keys[0];
  damaged[8 + 6] = 200;
  seal(damaged);
  check("a body longer than its message", assembler.add(damaged, message) == Result::kInvalid);
}

Dimensions surface() {
  std::vector<uint8_t> body(17);
  put(body, 1, 16000);
  put(body, 5, 9900);
  put(body, 9, -8000);
  put(body, 11, -200);
  put(body, 13, 8000);
  put(body, 15, 9700);
  auto read = readDimensions(body);
  check("the surface", read && (read->widthMicrometers == 160000) &&
                           (read->heightMicrometers == 99000) && (read->left == -8000) &&
                           (read->top == 9700));
  check("too little of one", !readDimensions(std::span(body).first(16)));
  put(body, 13, -8000);
  check("one with no width", !readDimensions(body));
  return read.value_or(Dimensions{});
}

struct Place {
  int x;
  int y;
  int length;
};

std::vector<uint8_t> report(bool button, const std::vector<Place> &places) {
  std::vector<uint8_t> body(46 + 30 * places.size());
  body[0] = 2;
  body[31] = button;
  for (size_t i = 0; i < places.size(); ++i) {
    put(body, 48 + 30 * i + 2, places[i].x);
    put(body, 48 + 30 * i + 4, places[i].y);
    put(body, 48 + 30 * i + 16, places[i].length);
  }
  return body;
}

void touches() {
  TouchReader reader(surface());
  auto first = reader.read(report(false, {{-8000, 9700, 300}, {4000, 5000, 300}}));
  check("two contacts", first && (first->touches.size() == 2) && !first->button);
  if (!first || (first->touches.size() != 2)) {
    return;
  }
  check("the far left corner is the origin", !first->touches[0].x && !first->touches[0].y);
  check("down is toward the user", first->touches[1].y == 4700);
  auto left = first->touches[0].identifier;
  auto right = first->touches[1].identifier;
  check("their identities differ", left != right);

  // In the other order, each a little further on.
  auto moved = reader.read(report(true, {{4100, 4900, 300}, {-7900, 9600, 300}}));
  check("identities follow the contacts", moved && moved->button && (moved->touches.size() == 2) &&
                                              (moved->touches[0].identifier == right) &&
                                              (moved->touches[1].identifier == left));

  auto lifted = reader.read(report(false, {{4100, 4900, 0}, {-7900, 9600, 300}}));
  check("a contact that ended", lifted && (lifted->touches.size() == 1) &&
                                    (lifted->lifted.size() == 1) &&
                                    (lifted->lifted[0].identifier == right));
  auto far = reader.read(report(false, {{7000, 0, 300}}));
  check("one too far off is another", far && (far->touches.size() == 1) &&
                                          (far->touches[0].identifier != left) &&
                                          (far->lifted.size() == 1));
  auto empty = reader.read(report(false, {}));
  check("the last one lifts once", empty && empty->touches.empty() && (empty->lifted.size() == 1));
  empty = reader.read(report(false, {}));
  check("and not again", empty && empty->lifted.empty());
  check("a report that is too short", !reader.read(std::vector<uint8_t>(40)));
}
} // namespace
} // namespace desktop::apple_spi_hid

int main() {
  using namespace desktop::apple_spi_hid;
  requests();
  assembly();
  touches();
  if (!failures) {
    std::printf("Apple's HID over SPI: every check passed.\n");
  }
  return failures ? 1 : 0;
}
