/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Mac display coprocessor test
 *   Desktop Drivers
 **********************************************************/
// How a Mac's display coprocessor and its driver call each other, what it says of its display and
// how the panel's light is given, and what the panel is said to be, on the build machine.
#include "attributes.h"
#include "calls.h"
#include "light.h"
#include "panel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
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

// Where a call is: its context, where in that context's part, and that part.
struct Context {
  unsigned number;
  size_t part;
};
constexpr Context kCallback{0, 0x60000};
constexpr Context kNotice{3, 0x40000};

constexpr uint64_t called(unsigned context, size_t offset, size_t length) {
  return 2 | (uint64_t{context} << 8) | (uint64_t{offset} << 16) | (uint64_t{length} << 32);
}
constexpr uint64_t returned(unsigned context) { return 2 | 0x40 | (uint64_t{context} << 8); }

// The coprocessor's side of the memory.
struct Shared {
  Bytes memory = Bytes(kSharedSize);
  std::vector<uint64_t> sent;
  std::vector<unsigned> asked;
  bool answers = true;
  Calls calls{memory.data(), [this](uint64_t message) { sent.push_back(message); },
              [this](unsigned number, std::span<const uint8_t> input, std::span<uint8_t> output) {
                asked.push_back(number);
                if (!output.empty() && !input.empty()) {
                  output[0] = input[0];
                }
                return answers;
              }};

  // Writes a call of the coprocessor's and returns its message.
  uint64_t put(Context context, size_t offset, const char *name, const Bytes &input,
               uint32_t outputSize) {
    auto *at = memory.data() + context.part + offset;
    auto inputSize = static_cast<uint32_t>(input.size());
    for (size_t i = 0; i < 4; ++i) {
      at[i] = static_cast<uint8_t>(name[3 - i]);
    }
    std::memcpy(at + 4, &inputSize, sizeof(inputSize));
    std::memcpy(at + 8, &outputSize, sizeof(outputSize));
    std::copy(input.begin(), input.end(), at + 12);
    std::memset(at + 12 + input.size(), 0xff, outputSize);
    return called(context.number, offset, 12 + input.size() + outputSize);
  }

  bool holds(size_t at, const char *name, uint32_t inputSize, uint32_t outputSize) const {
    uint32_t sizes[2];
    std::memcpy(sizes, memory.data() + at + 4, sizeof(sizes));
    return (memory[at] == name[3]) && (memory[at + 3] == name[0]) && (sizes[0] == inputSize) &&
           (sizes[1] == outputSize);
  }

  std::vector<uint64_t> take() { return std::exchange(sent, {}); }
};

using Messages = std::vector<uint64_t>;

void commands() {
  Shared shared;
  check("where the memory is", Calls::introduce(0x1230000) == 0x12300000040);
  check("not ready at first", !shared.calls.ready());
  check("ready once it says so", shared.calls.take(1) && shared.calls.ready());

  std::vector<Bytes> outputs;
  auto keep = [&](bool whole, std::span<const uint8_t> output) {
    check("a call that returns", whole);
    outputs.emplace_back(output.begin(), output.end());
  };
  shared.calls.call("A407", {7, 8}, 3, keep);
  shared.calls.call("A408", {}, 1, keep);
  check("one call at a time", shared.take() == Messages{called(2, 0, 17)});
  check("a call as it is written", shared.holds(0, "A407", 2, 3) && (shared.memory[12] == 7) &&
                                       (shared.memory[13] == 8) && !shared.memory[14]);

  // Called while the first runs, in the part such calls have.
  auto inner = shared.put(kCallback, 0, "D123", {9}, 2);
  check("a call it makes meanwhile", shared.calls.take(inner) &&
                                         (shared.asked == std::vector<unsigned>{123}) &&
                                         (shared.take() == Messages{returned(0)}));
  check("its output, cleared before it is written",
        (shared.memory[0x60000 + 13] == 9) && !shared.memory[0x60000 + 14]);

  shared.memory[14] = 5;
  check("the output, then the next call", shared.calls.take(returned(2)) &&
                                              (outputs == std::vector<Bytes>{{5, 0, 0}}) &&
                                              (shared.take() == Messages{called(2, 0, 13)}));
  check("the last return",
        shared.calls.take(returned(2)) && (outputs.size() == 2) && shared.take().empty());
  check("no return from nothing",
        !shared.calls.take(returned(2)) && !shared.calls.failure().empty());
}

// A call of the coprocessor's that takes one of the driver's to answer.
void callsWithin() {
  Shared shared;
  shared.answers = false;
  check("a call not answered yet",
        shared.calls.take(shared.put(kCallback, 0, "D120", {1}, 4)) && shared.take().empty());
  auto within = false;
  shared.calls.callWhileAnswering("A000", {1, 0, 0, 0}, 4,
                                  [&](bool whole, std::span<const uint8_t>) { within = whole; });

  // It is written among the driver's calls, past where the one it answers is among the other's.
  check("one made while answering it",
        (shared.take() == Messages{called(0, 0x40, 20)}) && shared.holds(0x40, "A000", 4, 4));

  // Which the coprocessor calls back during.
  shared.answers = true;
  check("one it makes during that", shared.calls.take(shared.put(kCallback, 0x80, "D001", {}, 1)) &&
                                        (shared.take() == Messages{returned(0)}) && !within);
  check("each returns in turn", shared.calls.take(returned(0)) && within && shared.take().empty());
  shared.calls.answered();
  check("and then the first is answered", shared.take() == Messages{returned(0)});
  shared.calls.answered();
  check("nothing is answered twice", shared.take().empty());

  check("a notice, which is a part of its own",
        shared.calls.take(shared.put(kNotice, 0, "D589", {1, 0, 0, 0}, 0)) &&
            (shared.take() == Messages{returned(3)}) && (shared.asked.back() == 589));
}

void nonsense() {
  auto refuses = [](const char *what, auto &&message) {
    Shared shared;
    check(what, !shared.calls.take(message(shared)) && !shared.calls.failure().empty() &&
                    shared.asked.empty());
  };
  refuses("a message of another kind", [](Shared &) { return uint64_t{5}; });
  refuses("a context there is none of", [](Shared &) { return called(9, 0, 12); });
  refuses("a context it makes no calls in", [](Shared &) { return called(2, 0, 12); });
  refuses("a call past its part", [](Shared &) { return called(0, 0x7ff8, 12); });
  refuses("a call without a header", [](Shared &) { return called(0, 0, 8); });
  refuses("a call longer than it says", [](Shared &shared) {
    return shared.put(kCallback, 0, "D001", {1, 2, 3}, 4) - (uint64_t{1} << 32);
  });
  refuses("a call of a function of the coprocessor's",
          [](Shared &shared) { return shared.put(kCallback, 0, "A401", {}, 4); });
  refuses("a call of no number",
          [](Shared &shared) { return shared.put(kCallback, 0, "D4x1", {}, 4); });

  Shared shared;
  auto lost = 0;
  auto count = [&](bool whole, std::span<const uint8_t>) { lost += !whole; };
  shared.calls.call("A407", {}, 4, count);
  shared.calls.call("A408", {}, 4, count);
  shared.calls.abandon();
  check("those who wait are told when nothing will return", lost == 2);
  shared.calls.call("A408", Bytes(kSharedSize), 4, count);
  check("a call there is no room for", lost == 3);
}

// Writes values as the coprocessor does.
struct Writer {
  Bytes bytes = {0xd3, 0, 0, 0};

  void head(uint32_t kind, size_t length) {
    bytes.resize((bytes.size() + 3) & ~size_t{3});
    word((kind << 24) | static_cast<uint32_t>(length));
  }
  void word(uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
      bytes.push_back(static_cast<uint8_t>(value >> shift));
    }
  }
  Writer &named(size_t count) {
    head(1, count);
    return *this;
  }
  Writer &listed(size_t count) {
    head(2, count);
    return *this;
  }
  Writer &name(const char *text) {
    head(9, std::strlen(text));
    bytes.insert(bytes.end(), text, text + std::strlen(text));
    return *this;
  }
  Writer &number(int64_t value) {
    head(4, 64);
    word(static_cast<uint32_t>(value));
    word(static_cast<uint32_t>(value >> 32));
    return *this;
  }
  Writer &flag(bool value) {
    head(11, value);
    return *this;
  }

  // A mode with one way to send colors, or the three given.
  struct Color {
    int64_t identifier;
    int64_t score;
    int64_t curve;
    int64_t encoding;
  };
  void mode(int64_t identifier, int64_t width, int64_t height, int64_t rate, bool preferred,
            std::initializer_list<Color> colors) {
    named(6);
    name("ID").number(identifier);
    name("IsPreferred").flag(preferred);
    name("Score").number(1);
    name("HorizontalAttributes").named(1).name("Active").number(width);
    name("VerticalAttributes").named(2).name("Active").number(height);
    name("PreciseSyncRate").number(rate);
    name("ColorModes").listed(colors.size());
    for (const auto &color : colors) {
      named(6).name("ID").number(color.identifier).name("Score").number(color.score);
      name("EOTF").number(color.curve).name("PixelEncoding").number(color.encoding);
      name("Depth").number(10).name("IsVirtual").flag(false);
    }
  }
};

void attributes() {
  Writer writer;
  writer.named(3).name("one").number(-5).name("yes").flag(true).name("more").listed(2);
  writer.name("text").number(1);
  auto whole = parseAttributes(writer.bytes);
  check("values by name", whole && (whole->numberOf("one", 0) == -5) &&
                              (whole->numberOf("yes", 0) == 1) &&
                              (whole->numberOf("none", 7) == 7));
  auto more = whole ? whole->find("more") : nullptr;
  check("values in order", more && (more->listed.size() == 2) && (more->listed[0].text == "text"));

  for (size_t length = 0; length < writer.bytes.size(); ++length) {
    if (parseAttributes(std::span(writer.bytes).first(length))) {
      check("values cut short", false);
      break;
    }
  }
  auto wrong = writer.bytes;
  wrong[0] = 0xd4;
  check("values that start otherwise", !parseAttributes(wrong));

  Writer deep;
  for (int level = 0; level < 100; ++level) {
    deep.listed(1);
  }
  deep.number(1);
  check("values too deep", !parseAttributes(deep.bytes));

  Writer many;
  many.listed(0xffffff);
  check("a count of more than there are", !parseAttributes(many.bytes));
}

void modes() {
  constexpr int64_t kRate = 1 << 16;
  Writer writer;
  writer.listed(5);
  writer.mode(1, 3456, 2234, 60 * kRate, true, {{3, 9, 0, 0}});
  writer.mode(2, 3456, 2234, 120 * kRate, false, {{1, 5, 0, 0}, {2, 50, 2, 0}, {4, 20, 0, 1}});
  writer.mode(3, 1920, 1080, 240 * kRate, false, {{1, 5, 0, 0}});
  writer.mode(4, 0, 1080, 60 * kRate, false, {{1, 5, 0, 0}});
  writer.mode(5, 3456, 2234, 48 * kRate, false, {});
  auto whole = parseAttributes(writer.bytes);
  auto found = whole ? parseModes(*whole) : std::vector<Mode>();
  check("the modes that are whole", found.size() == 3);
  check("the fastest of the display's own size first",
        (found.size() == 3) && (found[0].timing == 2) && (found[1].timing == 1) &&
            (found[2].timing == 3) && (found[0].refreshMillihertz == 120000));
  check("colors sent as RGB for an ordinary picture", !found.empty() && (found[0].color == 1));
}

void light() {
  // As the coprocessor has them: 2 to 500 cd/m², as powers of two and what is beyond them.
  check("the dimmest", lightFor(0) == 0x00000000);
  check("the brightest", lightFor(UINT16_MAX) == 0x7f400000);
  auto even = true;
  auto rising = true;
  for (uint32_t level = 0; level <= UINT16_MAX; ++level) {
    auto given = lightFor(static_cast<uint16_t>(level));
    auto nits =
        std::ldexp(1 + std::ldexp(given & 0xfffffff, -28), static_cast<int>(given >> 28) + 1);
    even &=
        std::abs(nits - (kDimmest + level * double{kBrightest - kDimmest} / UINT16_MAX)) < 0.001;
    rising &= !level || (given >= lightFor(static_cast<uint16_t>(level - 1)));
  }
  check("light that rises evenly", even && rising);
  check("the levels of its ends", !levelOf(0) && !levelOf(kDimmest) &&
                                      (levelOf(kBrightest) == UINT16_MAX) &&
                                      (levelOf(1600) == UINT16_MAX));
}

void panel() {
  auto bytes = panelEdid(346, 223);
  auto edid = display::parseEdid(bytes);
  check("an EDID that parses", edid.has_value());
  if (!edid) {
    return;
  }
  auto shows = display::color::characterize(&edid->color, false, std::nullopt);
  check("a panel that shows Display P3",
        display::color::wide(shows) && (shows.source == display::color::Source::kEdid) &&
            (display::color::coverage(shows.primaries, display::color::kDisplayP3) > 0.99));
  check("in ten bits", edid->color.bitsPerComponent == 10);
  check("of its size", (edid->widthMillimeters == 350) && (edid->heightMillimeters == 220));
  check("with no timing, name or serial number",
        edid->timings.empty() && edid->name.empty() && !edid->hasSerial());
}
} // namespace
} // namespace desktop::apple_dcp

int main() {
  desktop::apple_dcp::commands();
  desktop::apple_dcp::callsWithin();
  desktop::apple_dcp::nonsense();
  desktop::apple_dcp::attributes();
  desktop::apple_dcp::modes();
  desktop::apple_dcp::light();
  desktop::apple_dcp::panel();
  return desktop::apple_dcp::failures ? 1 : 0;
}
