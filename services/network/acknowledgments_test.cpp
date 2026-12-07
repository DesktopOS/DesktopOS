/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Merging TCP acknowledgments
 *   Desktop Network Service
 **********************************************************/
#include "acknowledgments.h"

#include <cstdio>
#include <vector>

// Which frames waiting to be sent a TCP acknowledgment makes needless, on the build machine. See
// services/network.md#the-network-service.
namespace {
using namespace desktop::network;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

struct Wanted {
  bool ipv6 = false;
  uint16_t port = 50000;
  uint32_t acknowledged = 1000;
  uint8_t flags = 0x10;
  uint8_t options = 0;
  uint16_t data = 0;
  uint8_t peer = 9;
  uint8_t router = 1;
  uint8_t protocol = 6;
  size_t padding = 0;
};

std::vector<uint8_t> frameOf(const Wanted &wanted) {
  std::vector<uint8_t> frame;
  auto put16 = [&](size_t value) {
    frame.push_back(static_cast<uint8_t>(value >> 8));
    frame.push_back(static_cast<uint8_t>(value));
  };
  frame = {2, 0, 0, 0, 0, wanted.router, 2, 0, 0, 0, 0, 7};
  put16(wanted.ipv6 ? 0x86dd : 0x0800);
  size_t tcp = 20u + wanted.options + wanted.data;
  if (wanted.ipv6) {
    frame.insert(frame.end(), {0x60, 0, 0, 0});
    put16(tcp);
    frame.insert(frame.end(), {wanted.protocol, 64});
    for (auto last : {uint8_t{5}, wanted.peer}) {
      frame.insert(frame.end(), 15, 0x20);
      frame.push_back(last);
    }
  } else {
    frame.insert(frame.end(), {0x45, 0});
    put16(20 + tcp);
    // A different identifier in every packet, as lwIP gives them.
    static uint16_t identifier = 0;
    put16(++identifier);
    frame.insert(frame.end(), {0, 0, 64, wanted.protocol, 0, 0, 10, 0, 0, 5, 10, 0, 0});
    frame.push_back(wanted.peer);
  }
  put16(wanted.port);
  put16(443);
  frame.insert(frame.end(), {0, 0, 0, 77});
  put16(wanted.acknowledged >> 16);
  put16(wanted.acknowledged & 0xffff);
  frame.push_back(static_cast<uint8_t>((20 + wanted.options) / 4 << 4));
  frame.push_back(wanted.flags);
  frame.insert(frame.end(), {1, 2, 3, 4, 0, 0});
  frame.insert(frame.end(), wanted.options + wanted.data + wanted.padding, 1);
  return frame;
}

Supersedes after(const Wanted &older, const Wanted &newer) {
  return supersedes(frameOf(newer), frameOf(older));
}
} // namespace

int main() {
  for (auto ipv6 : {false, true}) {
    Wanted first{.ipv6 = ipv6};
    auto second = first;
    second.acknowledged += 2920;

    check(isPlainAcknowledgment(frameOf(first)), "an acknowledgment is one");
    check(after(first, second) == Supersedes::kYes, "a later acknowledgment replaces one");
    check(after(second, first) == Supersedes::kNo, "an earlier one does not replace a later one");
    check(after(first, first) == Supersedes::kNo, "duplicate acknowledgments are all sent");

    auto wrapped = first;
    wrapped.acknowledged = 0xffffff00;
    check(after(wrapped, first) == Supersedes::kYes, "acknowledgment numbers wrap");

    auto padded = first;
    padded.padding = 6;
    check(isPlainAcknowledgment(frameOf(padded)), "padding is not data");

    for (auto [change, what] : std::initializer_list<std::pair<void (*)(Wanted &), const char *>>{
             {[](Wanted &wanted) { wanted.data = 10; }, "data is kept"},
             {[](Wanted &wanted) { wanted.options = 12; }, "a selective acknowledgment is kept"},
             {[](Wanted &wanted) { wanted.flags = 0x11; }, "a close is kept"},
             {[](Wanted &wanted) { wanted.flags = 0x50; }, "a congestion echo is kept"},
         }) {
      auto changed = first;
      change(changed);
      check(!isPlainAcknowledgment(frameOf(changed)), what);
      check(after(changed, second) == Supersedes::kNo, what);
    }

    for (auto [change, what] : std::initializer_list<std::pair<void (*)(Wanted &), const char *>>{
             {[](Wanted &wanted) { wanted.port = 50001; }, "another port is another connection"},
             {[](Wanted &wanted) { wanted.peer = 10; }, "another peer is another connection"},
             {[](Wanted &wanted) { wanted.protocol = 17; }, "a datagram is unrelated"},
             {[](Wanted &wanted) { wanted.ipv6 = !wanted.ipv6; }, "another family is unrelated"},
         }) {
      auto changed = first;
      change(changed);
      check(after(changed, second) == Supersedes::kUnrelated, what);
    }

    auto moved = first;
    moved.router = 2;
    check(after(moved, second) == Supersedes::kNo, "a frame to another router is kept");

    auto whole = frameOf(first);
    for (size_t length = 0; length < whole.size(); ++length) {
      check(!isPlainAcknowledgment(std::span(whole).first(length)), "a cut frame is none");
    }
  }

  if (failures) {
    printf("%d acknowledgment check(s) failed.\n", failures);
  }
  return failures ? 1 : 0;
}
