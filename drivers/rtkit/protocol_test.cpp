/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple coprocessor protocol test
 *   Desktop Drivers
 **********************************************************/
// What Apple's coprocessors say and are answered, on the build machine.
#include "protocol.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace desktop::rtkit {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

constexpr uint64_t kMemory = 0x10000400000;

// The memory a coprocessor is given, in the order it asks for it.
struct Memory {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(0x40000);
  size_t used = 0;
  std::vector<std::string> lines;

  Host host() {
    Host host;
    host.allocate = [this](size_t size) -> std::optional<uint64_t> {
      if (size > bytes.size() - used) {
        return std::nullopt;
      }
      auto at = kMemory + used;
      used += size;
      return at;
    };
    host.find = [this](uint64_t address, size_t size) { return find(address, size); };
    host.log = [this](const std::string &line) { lines.push_back(line); };
    return host;
  }

  const volatile uint8_t *find(uint64_t address, size_t size) const {
    if ((address < kMemory) || (address - kMemory > bytes.size()) ||
        (size > bytes.size() - (address - kMemory))) {
      return nullptr;
    }
    return bytes.data() + (address - kMemory);
  }

  void put(size_t at, uint32_t value) { std::memcpy(bytes.data() + at, &value, sizeof(value)); }
  void put(size_t at, const char *text) { std::memcpy(bytes.data() + at, text, std::strlen(text)); }
};

using Messages = std::vector<Message>;

constexpr uint64_t management(uint32_t kind, uint64_t rest) {
  return (uint64_t{kind} << 52) | rest;
}

void wakes() {
  Memory memory;
  Protocol protocol(memory.host());
  check("asleep at first", protocol.asleep() && !protocol.awake() && !protocol.joined());
  check("woken by its power", protocol.wake() == Message{0x0060000000000220, 0});

  check("the newest version both speak", protocol.take({management(1, (12 << 16) | 11), 0}) ==
                                             Messages{{management(2, (12 << 16) | 12), 0}});

  // Endpoints 0 to 4 and 8, then 32 and 33.
  check("more endpoints asked for",
        protocol.take({management(8, 0x11f), 0}) == Messages{{management(8, 1), 0}});
  constexpr uint64_t kLast = uint64_t{1} << 51;
  constexpr uint64_t kGroup = uint64_t{1} << 32;
  auto answers = protocol.take({management(8, kLast | kGroup | 3), 0});
  Messages expected{{management(8, kLast | kGroup), 0}};
  for (uint64_t endpoint : {1, 2, 3, 4, 8}) {
    expected.push_back({management(5, (endpoint << 32) | 2), 0});
  }
  check("the endpoints of every coprocessor started", answers == expected);
  check("its own known", protocol.has(32) && protocol.has(33) && !protocol.has(34));
  check("its own started when asked",
        Protocol::start(32) == Message{management(5, (uint64_t{32} << 32) | 2), 0});

  check("no answer to its power", protocol.take({management(7, 0x20), 0}).empty());
  check("awake", protocol.awake() && !protocol.joined());
  check("joined", protocol.join() == Message{management(11, 0x20), 0});
  protocol.take({management(11, 0x20), 0});
  check("both awake", protocol.joined() && protocol.failure().empty());

  check("left", protocol.leave() == Message{management(11, 0x10), 0});
  protocol.take({management(11, 0x10), 0});
  check("this side quiet", protocol.left() && !protocol.asleep());
  check("sent to sleep", protocol.sleep() == Message{management(6, 1), 0});
  protocol.take({management(7, 1), 0});
  check("asleep again", protocol.asleep());
}

void refusesOtherVersions() {
  Memory memory;
  Protocol protocol(memory.host());
  check("no answer to a version too new",
        protocol.take({management(1, (20 << 16) | 13), 0}).empty() && !protocol.failure().empty());
  protocol.reset();
  check("forgotten", protocol.failure().empty());
  check("no answer to a version too old",
        protocol.take({management(1, (10 << 16) | 9), 0}).empty() && !protocol.failure().empty());
}

void givesMemory() {
  Memory memory;
  Protocol protocol(memory.host());

  // Two pages, then what is given: the same with an address.
  auto request = management(1, uint64_t{2} << 44);
  check("memory for a crash report",
        protocol.take({request, 1}) == Messages{{request | kMemory, 1}});
  check("memory for its reports",
        protocol.take({request, 4}) == Messages{{request | (kMemory + 0x2000), 4}});

  // The other log counts bytes, and is told a page.
  constexpr uint64_t kLog = (uint64_t{1} << 56) | (uint64_t{0x3000} << 36);
  check("memory for its other log",
        protocol.take({kLog, 8}) == Messages{{kLog | ((kMemory + 0x4000) >> 12), 8}});

  check("memory of its own is left alone",
        protocol.take({management(1, (uint64_t{1} << 44) | 0x91e00000), 2}).empty());
  check("the reports it waits on",
        protocol.take({management(8, 5), 4}) == Messages{{management(8, 5), 4}});
  check("nothing wrong", protocol.failure().empty());

  check("no more than there is", protocol.take({management(1, uint64_t{0xff} << 44), 2}).empty() &&
                                     !protocol.failure().empty());
}

void keepsItsLog() {
  Memory memory;
  Protocol protocol(memory.host());
  protocol.take({management(1, uint64_t{1} << 44), 2});
  protocol.take({management(8, (uint64_t{64} << 24) | 4), 2});

  constexpr size_t kEntry = 32 + 64;
  memory.put(3 * kEntry + 8, "power");
  memory.put(3 * kEntry + 32, "Ready.  \n");
  check("an entry answered",
        protocol.take({management(5, 3), 2}) == Messages{{management(5, 3), 2}});
  check("an entry read", memory.lines == std::vector<std::string>{"power: Ready."});

  protocol.take({management(5, 4), 2});
  check("no entry past the last", memory.lines.size() == 1);
}

void readsItsCrash() {
  Memory memory;
  Protocol protocol(memory.host());
  auto request = management(1, uint64_t{1} << 44);
  protocol.take({request, 1});
  check("no crash yet", protocol.failure().empty());

  // A header, a version, a section nothing reads, and messages.
  memory.put(0, 0x434c4845);
  memory.put(8, 32 + 48 + 32 + 64);
  memory.put(32, 0x43766572);
  memory.put(32 + 12, 48);
  memory.put(32 + 32, "RTKit-1");
  memory.put(80, 0x43726738);
  memory.put(80 + 12, 32);
  memory.put(112, 0x43737472);
  memory.put(112 + 12, 64);
  memory.put(112 + 20, "assert failed\nat line 5\n");
  check("a crash is not answered", protocol.take({request, 1}).empty());
  check("a crash is a failure", protocol.failure() == "it crashed");
  check("what it says",
        protocol.report() == std::vector<std::string>{"RTKit-1", "assert failed", "at line 5"});

  // One whose sections run past its end is read no further.
  Memory damaged;
  Protocol other(damaged.host());
  other.take({request, 1});
  damaged.put(0, 0x434c4845);
  damaged.put(8, 0xffffffff);
  damaged.put(32, 0x43737472);
  damaged.put(32 + 12, 0xfffffff0);
  other.take({request, 1});
  check("a damaged report", !other.failure().empty() && other.report().empty());
}
} // namespace
} // namespace desktop::rtkit

int main() {
  using namespace desktop::rtkit;
  wakes();
  refusesOtherVersions();
  givesMemory();
  keepsItsLog();
  readsItsCrash();
  if (!failures) {
    std::printf("All checks passed.\n");
  }
  return failures ? 1 : 0;
}
