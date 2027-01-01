/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Mac HDMI port test
 *   Desktop Drivers
 **********************************************************/
// How a Mac's display coprocessor and its driver use each other's services, and what they say of
// the HDMI port, on the build machine.
#include "port.h"
#include "services.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace desktop::apple_dcp {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

using Bytes = std::vector<uint8_t>;
using Messages = std::vector<uint64_t>;

template <typename Value> void append(Bytes &bytes, Value value) {
  auto *at = reinterpret_cast<const uint8_t *>(&value);
  bytes.insert(bytes.end(), at, at + sizeof(value));
}

template <typename Value> Value valueAt(const Bytes &bytes, size_t at) {
  Value value{};
  if (at + sizeof(value) <= bytes.size()) {
    std::memcpy(&value, bytes.data() + at, sizeof(value));
  }
  return value;
}

// An entry of a ring: its channel, its kind, and what it is about.
struct Entry {
  uint32_t channel = 0;
  uint32_t kind = 0;
  uint8_t category = 0;
  uint16_t subject = 0;
  uint16_t tag = 0;
  Bytes payload;
};

constexpr uint64_t kMessage = uint64_t{1} << 48;
constexpr size_t kRingHeader = 0xc0;
constexpr size_t kPayload = 16 + 40;

// The coprocessor's side: what it asks for, its rings and what it finds in them.
struct Coprocessor {
  static constexpr uint64_t kAddress = 0x10000000;
  static constexpr size_t kUnits = 0x40;
  static constexpr uint16_t kTag = 0x1234;

  // The driver sends in the first half of the memory and receives in the second.
  static constexpr size_t kRing = kUnits / 2 * 64;
  static constexpr size_t kEntries = kRing - kRingHeader;

  std::map<uint64_t, std::unique_ptr<Bytes>> memory;
  bool more = true;
  Messages sent;
  std::vector<Services::Service> announced;
  std::vector<uint32_t> withdrawn;
  std::vector<std::pair<uint32_t, Bytes>> asked;
  uint32_t wait = 0;
  std::vector<std::function<void()>> held;
  Services services{{
      .allocate = [this](size_t size) -> std::optional<Services::Shared> {
        if (!more) {
          return std::nullopt;
        }
        auto address = kAddress * (memory.size() + 1);
        auto &bytes = memory[address] = std::make_unique<Bytes>(size);
        return Services::Shared{bytes->data(), address};
      },
      .send = [this](uint64_t message) { sent.push_back(message); },
      .fence = [] {},
      .announced = [this](const Services::Service &service) { announced.push_back(service); },
      .withdrawn = [this](uint32_t channel) { withdrawn.push_back(channel); },
      .asked =
          [this](uint32_t, uint32_t function, std::span<const uint8_t> input,
                 std::span<uint8_t> output) {
            asked.emplace_back(function, Bytes(input.begin(), input.end()));
            std::reverse_copy(input.begin(), input.end(), output.begin());
            return wait;
          },
      .later = [this](uint32_t, std::function<void()> then) { held.push_back(std::move(then)); },
  }};

  uint8_t *ring(bool driversOwn) { return memory[kAddress]->data() + (driversOwn ? 0 : kRing); }
  uint32_t &word(bool driversOwn, size_t at) {
    return *reinterpret_cast<uint32_t *>(ring(driversOwn) + at);
  }

  static uint64_t placed(uint64_t kind, size_t at, uint16_t tag = kTag) {
    return kind * kMessage | (uint64_t{at / 64} << 32) | (uint64_t{kRing / 64} << 16) | tag;
  }

  bool start() {
    services.start();
    auto begun =
        services.take(0xa0 * kMessage) && services.take(0x89 * kMessage | (kUnits << 16) | kTag);
    if (!begun) {
      return false;
    }
    word(true, 0) = word(false, 0) = kEntries;
    return services.take(placed(0x8a, 0)) && services.take(placed(0x8b, kRing)) &&
           services.take(0x86 * kMessage);
  }

  // Writes an entry as the coprocessor does and says so.
  bool put(const Entry &entry) {
    Bytes bytes;
    append(bytes, uint32_t{0x20504f49});
    append(bytes, static_cast<uint32_t>(40 + entry.payload.size()));
    append(bytes, entry.channel);
    append(bytes, entry.kind);
    bytes.resize(bytes.size() + 16);
    append(bytes, static_cast<uint32_t>(entry.payload.size()));
    append(bytes, uint8_t{4});
    append(bytes, entry.category);
    append(bytes, entry.subject);
    append(bytes, uint64_t{0});
    append(bytes, entry.tag);
    append(bytes, uint16_t{0});
    append(bytes, uint32_t{0});
    bytes.insert(bytes.end(), entry.payload.begin(), entry.payload.end());

    auto at = word(false, 0x80);
    if (at + bytes.size() > kEntries) {
      std::memcpy(ring(false) + kRingHeader + at, bytes.data(), 16);
      at = 0;
    }
    std::memcpy(ring(false) + kRingHeader + at, bytes.data(), bytes.size());
    word(false, 0x80) = static_cast<uint32_t>((at + bytes.size() + 63) / 64 * 64 % kEntries);
    return services.take(0x85 * kMessage);
  }

  // Takes what the driver wrote.
  std::vector<Entry> take() {
    std::vector<Entry> taken;
    while (word(true, 0x40) != word(true, 0x80)) {
      auto at = word(true, 0x40);
      auto size = [&] {
        uint32_t value;
        std::memcpy(&value, ring(true) + kRingHeader + at + 4, sizeof(value));
        return value;
      };
      if (at + 16 + size() > kEntries) {
        at = 0;
      }
      auto *from = ring(true) + kRingHeader + at;
      Bytes bytes(from, from + 16 + size());
      Entry entry{.channel = valueAt<uint32_t>(bytes, 8),
                  .kind = valueAt<uint32_t>(bytes, 12),
                  .category = bytes[16 + 21],
                  .subject = valueAt<uint16_t>(bytes, 16 + 22),
                  .tag = valueAt<uint16_t>(bytes, 16 + 32),
                  .payload = Bytes(bytes.begin() + kPayload, bytes.end())};
      check("a length that is said twice",
            (valueAt<uint32_t>(bytes, 0) == 0x20504f49) &&
                (valueAt<uint32_t>(bytes, 16 + 16) == entry.payload.size()));
      taken.push_back(std::move(entry));
      word(true, 0x40) = static_cast<uint32_t>((at + 16 + size() + 63) / 64 * 64 % kEntries);
    }
    return taken;
  }

  // Answers the driver's call with what `from` makes of its input.
  bool answer(const Entry &call, uint32_t failure, const Bytes &output) {
    auto &to = *memory[valueAt<uint64_t>(call.payload, 4)];
    auto &from = *memory[valueAt<uint64_t>(call.payload, 12)];
    std::copy_n(from.begin(), 64, to.begin());
    std::copy(output.begin(), output.end(), to.begin() + 64);
    Entry reply{.channel = call.channel,
                .kind = 4,
                .category = 0x20,
                .subject = 0xc0,
                .tag = call.tag,
                .payload = call.payload};
    std::memcpy(reply.payload.data(), &failure, sizeof(failure));
    return put(reply);
  }
};

// What a service is announced with: its name, and what else is said of it.
Bytes named(const char *name) {
  Bytes bytes(32);
  std::strncpy(reinterpret_cast<char *>(bytes.data()), name, bytes.size());
  return bytes;
}

Bytes described(const char *name, int64_t unit, const char *provider) {
  constexpr uint32_t kNames = 1 << 24;
  constexpr uint32_t kNumber = 4 << 24;
  constexpr uint32_t kText = 9 << 24;
  auto bytes = named("short");
  auto text = [&](const std::string &value) {
    append(bytes, kText | static_cast<uint32_t>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
    bytes.resize((bytes.size() + 3) & ~size_t{3});
  };
  append(bytes, uint32_t{0xd3});
  append(bytes, kNames | 3);
  text("EPICName");
  text(name);
  text("EPICProviderClass");
  text(provider);
  text("EPICUnit");
  append(bytes, kNumber | 64);
  append(bytes, unit);
  return bytes;
}

Entry announcement(uint32_t channel, Bytes payload) {
  return {.channel = channel,
          .kind = 4,
          .category = 0,
          .subject = 0x30,
          .tag = 0,
          .payload = std::move(payload)};
}

void starting() {
  Coprocessor coprocessor;
  check("a start", coprocessor.start() && coprocessor.services.ready());
  check("what is said to start",
        coprocessor.sent ==
            Messages{0x80 * kMessage, 0xa1 * kMessage | Coprocessor::kAddress, 0xa3 * kMessage});

  Coprocessor none;
  none.more = false;
  check("no memory", !none.start() && !none.services.failure().empty());

  Coprocessor other;
  check("rings of other memory",
        other.services.take(0x89 * kMessage | (Coprocessor::kUnits << 16) | Coprocessor::kTag) &&
            !other.services.take(Coprocessor::placed(0x8a, 0, 1)));
  check("a ring past the memory's end",
        !other.services.take(Coprocessor::placed(0x8a, Coprocessor::kRing + 64)));
  check("a ring of no size", !other.services.take(Coprocessor::placed(0x8a, 0)));
  check("an entry before the ring", !other.services.take(0x85 * kMessage));
  check("a message there is not", !other.services.take(0x12 * kMessage));
  check("no call before it is ready",
        !other.services.call(1, 0, 0, {}, 16, [](bool, std::span<const uint8_t>) {}));
}

void announcing() {
  Coprocessor coprocessor;
  check("services", coprocessor.start() &&
                        coprocessor.put(announcement(3, named("dcpav-controller-epic"))) &&
                        coprocessor.put(announcement(5, described("a-much-longer-name-than-fits-"
                                                                  "in-what-is-said-first",
                                                                  1, "AppleDCPDPTXRemotePort"))));
  const auto &announced = coprocessor.announced;
  check("a service by its name alone", (announced.size() == 2) && (announced[0].channel == 3) &&
                                           (announced[0].name == "dcpav-controller-epic") &&
                                           !announced[0].unit);
  check("a service described",
        (announced.size() == 2) && (announced[1].channel == 5) &&
            (announced[1].name == "a-much-longer-name-than-fits-in-what-is-said-first") &&
            (announced[1].provider == "AppleDCPDPTXRemotePort") && (announced[1].unit == 1));
  check("a service said twice", coprocessor.put(announcement(3, named("dcpav-controller-epic"))) &&
                                    (announced.size() == 2));

  auto gone = announcement(3, {});
  gone.kind = 0;
  gone.subject = 0x32;
  check("a service withdrawn", coprocessor.put(gone) && coprocessor.put(gone) &&
                                   (coprocessor.withdrawn == std::vector<uint32_t>{3}));
  check("nothing said back", coprocessor.take().empty());
}

void calling() {
  Coprocessor coprocessor;
  check("a start to call", coprocessor.start());
  coprocessor.sent.clear();

  Bytes got;
  auto returns = 0;
  auto refusals = 0;
  auto done = [&](bool returned, std::span<const uint8_t> output) {
    (returned ? returns : refusals) += 1;
    got.assign(output.begin(), output.end());
  };
  const Bytes input{1, 2, 3};
  check("a call", coprocessor.services.call(7, 1, 9, input, 8, done));
  check("one call at a time", !coprocessor.services.call(7, 1, 9, input, 8, done));
  auto calls = coprocessor.take();
  check("a call as it is written",
        (coprocessor.sent == Messages{0xa2 * kMessage | 128}) && (calls.size() == 1) &&
            (calls[0].channel == 7) && (calls[0].kind == 3) && (calls[0].category == 0x30) &&
            (calls[0].subject == 0xc0) && (calls[0].payload.size() == 30) &&
            (valueAt<uint32_t>(calls[0].payload, 20) == 64 + 8) &&
            (valueAt<uint32_t>(calls[0].payload, 24) == 64 + 8));
  if (calls.size() != 1) {
    return;
  }
  auto &given = *coprocessor.memory[valueAt<uint64_t>(calls[0].payload, 12)];
  check("what a call is given", (valueAt<uint16_t>(given, 2) == 1) &&
                                    (valueAt<uint32_t>(given, 4) == 9) &&
                                    (valueAt<uint32_t>(given, 8) == 8) && (given[64] == 1) &&
                                    (given[66] == 3) && !given[67]);
  check("what a call returns", coprocessor.answer(calls[0], 0, {8, 7, 6, 5, 4, 3, 2, 1}) &&
                                   (returns == 1) && (got == Bytes{8, 7, 6, 5, 4, 3, 2, 1}));
  check("an answer to nothing", !coprocessor.answer(calls[0], 0, {}));

  check("a call that is refused", coprocessor.services.call(7, 0, 1, {}, 4, done));
  calls = coprocessor.take();
  check("a refusal", (calls.size() == 1) && coprocessor.answer(calls[0], 0xe00002c2, {}) &&
                         (refusals == 1) && got.empty());
  check("a call of more than fits",
        !coprocessor.services.call(7, 0, 1, {}, Services::kLargestCall + 1, done));

  // Often enough to go around both rings several times.
  auto whole = true;
  for (uint32_t i = 0; i < 100; ++i) {
    whole &= coprocessor.services.call(7, 2, i, {}, 4, done);
    calls = coprocessor.take();
    whole &= (calls.size() == 1) && coprocessor.answer(calls[0], 0, {static_cast<uint8_t>(i)}) &&
             (got == Bytes{static_cast<uint8_t>(i), 0, 0, 0});
  }
  check("a hundred calls", whole && (returns == 101));
}

Entry question(uint32_t channel, uint16_t tag, uint32_t function, const Bytes &input) {
  Entry entry{
      .channel = channel, .kind = 0, .category = 0x10, .subject = 0xc0, .tag = tag, .payload = {}};
  append(entry.payload, uint32_t{0});
  append(entry.payload, uint32_t{0});
  append(entry.payload, function);
  append(entry.payload, static_cast<uint32_t>(input.size()));
  append(entry.payload, uint32_t{0x69706378});
  entry.payload.resize(68);
  entry.payload.insert(entry.payload.end(), input.begin(), input.end());
  return entry;
}

void answering() {
  Coprocessor coprocessor;
  check("a start to answer", coprocessor.start());
  check("a question", coprocessor.put(question(4, 0x77, 8, {1, 2, 3, 4})) &&
                          (coprocessor.asked.size() == 1) && (coprocessor.asked[0].first == 8) &&
                          (coprocessor.asked[0].second == Bytes{1, 2, 3, 4}));
  auto answers = coprocessor.take();
  check("its answer", (answers.size() == 1) && (answers[0].channel == 4) &&
                          (answers[0].kind == 8) && (answers[0].category == 0x20) &&
                          (answers[0].subject == 0xc0) && (answers[0].tag == 0x77) &&
                          (answers[0].payload.size() == 72) &&
                          (valueAt<uint32_t>(answers[0].payload, 8) == 8) &&
                          (Bytes(answers[0].payload.begin() + 68, answers[0].payload.end()) ==
                           Bytes{4, 3, 2, 1}));

  coprocessor.wait = 10;
  check("a question to think about", coprocessor.put(question(4, 0x78, 6, {1})) &&
                                         coprocessor.take().empty() &&
                                         (coprocessor.held.size() == 1));
  coprocessor.held.front()();
  answers = coprocessor.take();
  check("its answer, later",
        (answers.size() == 1) && (answers[0].tag == 0x78) && (answers[0].payload.size() == 69));

  auto cut = question(4, 0x79, 6, {1, 2});
  cut.payload.pop_back();
  check("a question cut short", !coprocessor.put(cut));
  coprocessor.wait = 0;

  // With nothing read, the ring fills: 128 bytes each, less what tells full from empty.
  auto room = 0u;
  while ((room < 100) && coprocessor.put(question(4, 1, 8, {}))) {
    ++room;
  }
  check("a ring that is full",
        (room == Coprocessor::kEntries / 128) || (room == Coprocessor::kEntries / 128 - 1));
}

void entries() {
  Coprocessor coprocessor;
  check("a start for entries", coprocessor.start());
  auto *at = coprocessor.ring(false) + kRingHeader;
  coprocessor.word(false, 0x80) = 64;
  check("an entry that is none", !coprocessor.services.take(0x85 * kMessage));
  const uint32_t magic = 0x20504f49;
  const uint32_t size = Coprocessor::kEntries;
  std::memcpy(at, &magic, sizeof(magic));
  std::memcpy(at + 4, &size, sizeof(size));
  check("an entry larger than its ring", !coprocessor.services.take(0x85 * kMessage));
  const uint32_t little = 8;
  std::memcpy(at + 4, &little, sizeof(little));
  check("an entry with nothing in it", !coprocessor.services.take(0x85 * kMessage));
}

// A call about the port: its numbers begin after 16 bytes.
Bytes numbers(std::vector<uint32_t> values) {
  Bytes bytes(16);
  for (auto value : values) {
    append(bytes, value);
  }
  bytes.resize(48);
  return bytes;
}

void port() {
  struct : Lanes {
    bool setRate(uint32_t rate) override {
      rates.push_back(rate);
      return rate <= 0x1e;
    }
    std::vector<uint32_t> rates;
  } lanes;
  Link link(lanes);
  Bytes output;
  auto ask = [&](uint32_t function, const Bytes &input) {
    output.assign(input.size(), 0);
    return link.answer(function, input, output);
  };
  auto first = [&] { return valueAt<uint32_t>(output, 16); };
  auto failed = [&] { return valueAt<uint32_t>(output, 0); };

  check("no lanes at first", !link.up());
  ask(7, numbers({}));
  check("the fastest rate", first() == 0x1e);
  ask(10, numbers({}));
  check("the most lanes", first() == 4);
  ask(9, numbers({0x14}));
  check("a rate", !failed() && (first() == 0x14) && (link.rate() == 0x14) &&
                      (lanes.rates == std::vector<uint32_t>{0x14}));
  ask(8, numbers({}));
  check("the rate there is", first() == 0x14);
  ask(9, numbers({0x28}));
  check("a rate the PHY does not have", failed() && !first() && !link.rate());
  ask(9, numbers({0}));
  check("no rate, which the PHY is not told", !failed() && (lanes.rates.size() == 2));

  ask(12, numbers({4}));
  check("four lanes", !failed() && (first() == 4) && link.up() && (link.count() == 4));
  ask(12, numbers({3}));
  check("three lanes", failed() && !link.up());
  ask(12, numbers({2}));
  link.forget();
  check("lanes forgotten", !link.up());

  check("a change that is waited for", !ask(5, numbers({})) && ask(6, numbers({})));
  ask(3, numbers({9, 9, 9, 9, 1, 9, 2}));
  ask(4, numbers({}));
  check("how strongly lanes send",
        (valueAt<uint32_t>(output, 32) == 1) && (valueAt<uint32_t>(output, 40) == 2));
  ask(99, numbers({5, 6}));
  check("what is only told", !failed() && (first() == 5));

  // A call too short for what it is about is answered with what there is room for.
  auto shortened = true;
  for (uint32_t function = 0; function < 20; ++function) {
    for (size_t size = 0; size < 48; size += 4) {
      ask(function, Bytes(size));
      shortened &= output.size() == size;
    }
  }
  check("calls with too little in them", shortened);
}

void requests() {
  auto connect = connectTo(4);
  check("a PHY to connect to", !connect.group && (connect.command == 11) && (connect.size == 32) &&
                                   (valueAt<uint32_t>(connect.input, 4) == 0x8040));
  Bytes back(32);
  check("another PHY", !connectedTo(4, back) && !connectedTo(4, {}));
  std::copy(connect.input.begin(), connect.input.end(), back.begin());
  check("the same PHY", connectedTo(4, back));

  auto wanted = readEdid();
  check("an EDID to ask for", (wanted.group == 1) && (wanted.command == 7) &&
                                  (wanted.size <= Services::kLargestCall) &&
                                  (valueAt<uint32_t>(wanted.input, 0) == 0x8008));
  Bytes output(wanted.size);
  auto give = [&](uint32_t size, uint8_t extensions) {
    std::memcpy(output.data() + 32, &size, sizeof(size));
    for (size_t i = 0; i < 256; ++i) {
      output[56 + i] = static_cast<uint8_t>(i);
    }
    output[56 + 126] = extensions;
    return edidIn(output);
  };
  auto edid = give(8 + 256, 1);
  check("an EDID", (edid.size() == 256) && (edid[0] == 0) && (edid[255] == 255));
  check("one block of it", give(8 + 128, 0).size() == 128);
  check("an EDID cut short", give(8 + 128, 1).empty());
  check("no EDID", give(0, 0).empty() && give(8, 0).empty() && edidIn({}).empty());
  check("an EDID past what there is", give(0xffffffff, 255).empty());
}

void crossbar() {
  struct : CrossbarRegisters {
    uint32_t read(uint32_t at) override { return values[at]; }
    void write(uint32_t at, uint32_t value) override { values[at] = value; }
    void pause(uint32_t) override { paused = !(values[0x20] & 1); }
    std::map<uint32_t, uint32_t> values;
    bool paused = false;
  } registers;

  // As a boot loader that connected another display leaves it, and with others' bits set.
  registers.values = {{0x000, 0x6}, {0x004, 0x10}, {0x060, 0xf00f0f}, {0x050, 0x4}};
  connectCrossbar(registers);
  auto &values = registers.values;
  check("the crossbar's tuning", values[0xc00] == 5);
  check("the display's clocks on", (values[0x000] == 7) && (values[0x020] == 1) &&
                                       (values[0x008] == 1) && (values[0x02c] == 1) &&
                                       (values[0x004] == 0x10) && !values[0x028]);
  check("the PHY's on", (values[0x040] == 0x100) && (values[0x04c] == 0x100) && !values[0x048] &&
                            (values[0x070] == 0x100));
  check("the display connected", (values[0x050] == 5) && (values[0x060] == 0xf));
  check("its clock off for a moment", registers.paused);
}
} // namespace
} // namespace desktop::apple_dcp

int main() {
  desktop::apple_dcp::starting();
  desktop::apple_dcp::announcing();
  desktop::apple_dcp::calling();
  desktop::apple_dcp::answering();
  desktop::apple_dcp::entries();
  desktop::apple_dcp::port();
  desktop::apple_dcp::requests();
  desktop::apple_dcp::crossbar();
  return desktop::apple_dcp::failures ? 1 : 0;
}
